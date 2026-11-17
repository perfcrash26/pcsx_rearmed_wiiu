/*
 * pcsx_bench GX2 present (config present=1): uploads each emulated frame to a texture and draws it on the TV
 * and GamePad, as a player would. WHBGfxBeginRender waits for the previous swap, so presenting paces the bench
 * to vsync. GPU time comes from bottom-of-pipe timestamps around the draw, read back a frame later (the GPU has
 * finished it by then), so nothing waits for them. Cemu returns all-ones timestamps: they are counted as invalid.
 * Shader: blit.vert/.frag compiled to blit.gsh (same as the nullDC port's blit shader).
 */
#ifdef __WIIU__
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <coreinit/cache.h>
#include <coreinit/memdefaultheap.h>
#include <coreinit/time.h>
#include <gx2/clear.h>
#include <gx2/context.h>
#include <gx2/draw.h>
#include <gx2/event.h>
#include <gx2/state.h>
#include <gx2/surface.h>
#include <gx2/mem.h>
#include <gx2/registers.h>
#include <gx2/sampler.h>
#include <gx2/shaders.h>
#include <gx2/texture.h>
#include <gx2/utils.h>
#include <gx2r/buffer.h>
#include <gx2r/draw.h>
#include <whb/gfx.h>
#include <coreinit/thread.h>
#include <coreinit/event.h>
#include <coreinit/mutex.h>
#include "present_gx2.h"

extern const uint8_t blit_gsh[];
void GX2SampleBottomGPUCycle(uint64_t *out);

#define TEX_W 1024
#define TEX_H 512

static WHBGfxShaderGroup group;
static GX2RBuffer pos_buf, uv_buf;
static GX2Texture tex;
static GX2Sampler sampler;
static unsigned uv_x, uv_y, uv_w, uv_h;
static uint64_t *ts;		/* 2 frames x {start, end}, MEM2, written by the GPU */
static uint32_t frame;
static int ready;

/* window accumulators, read by present_stats() */
static uint64_t win_cpu_ticks, win_gpu_busy, win_gpu_first, win_gpu_last;
static OSTime win_cpu_first, win_cpu_last;
static uint32_t win_frames, win_valid, win_invalid;

int present_init(void)
{
	static const float pos[] = { -0.75f, -1.0f, 0.75f, -1.0f, 0.75f, 1.0f, -0.75f, 1.0f };   /* 4:3 in 16:9 */
	if (!WHBGfxInit())
		return 0;
	if (!WHBGfxLoadGFDShaderGroup(&group, 0, blit_gsh))
		return 0;
	WHBGfxInitShaderAttribute(&group, "a_pos", 0, 0, GX2_ATTRIB_FORMAT_FLOAT_32_32);
	WHBGfxInitShaderAttribute(&group, "a_uv", 1, 0, GX2_ATTRIB_FORMAT_FLOAT_32_32);
	WHBGfxInitFetchShader(&group);

	pos_buf.flags = uv_buf.flags = GX2R_RESOURCE_BIND_VERTEX_BUFFER | GX2R_RESOURCE_USAGE_CPU_READ |
				       GX2R_RESOURCE_USAGE_CPU_WRITE | GX2R_RESOURCE_USAGE_GPU_READ;
	pos_buf.elemSize = uv_buf.elemSize = 8;
	pos_buf.elemCount = uv_buf.elemCount = 4;
	if (!GX2RCreateBuffer(&pos_buf) || !GX2RCreateBuffer(&uv_buf))
		return 0;
	memcpy(GX2RLockBufferEx(&pos_buf, 0), pos, sizeof(pos));
	GX2RUnlockBufferEx(&pos_buf, 0);

	memset(&tex, 0, sizeof(tex));
	tex.surface.width = TEX_W;
	tex.surface.height = TEX_H;
	tex.surface.depth = 1;
	tex.surface.mipLevels = 1;
	tex.surface.dim = GX2_SURFACE_DIM_TEXTURE_2D;
	tex.surface.format = GX2_SURFACE_FORMAT_UNORM_R5_G6_B5;
	tex.surface.tileMode = GX2_TILE_MODE_LINEAR_ALIGNED;
	tex.surface.use = GX2_SURFACE_USE_TEXTURE;
	tex.viewNumSlices = 1;
	tex.viewNumMips = 1;
	tex.compMap = 0x02010005;	/* the core gives RGB565 with red on top: R<-Z, G<-Y, B<-X, A<-1 */
	GX2CalcSurfaceSizeAndAlignment(&tex.surface);
	GX2InitTextureRegs(&tex);
	tex.surface.image = MEMAllocFromDefaultHeapEx(tex.surface.imageSize, tex.surface.alignment);
	if (!tex.surface.image)
		return 0;
	memset(tex.surface.image, 0, tex.surface.imageSize);
	GX2Invalidate(GX2_INVALIDATE_MODE_CPU_TEXTURE, tex.surface.image, tex.surface.imageSize);
	GX2InitSampler(&sampler, GX2_TEX_CLAMP_MODE_CLAMP, GX2_TEX_XY_FILTER_MODE_LINEAR);

	ts = MEMAllocFromDefaultHeapEx(4 * sizeof(uint64_t), 64);
	memset(ts, 0, 4 * sizeof(uint64_t));
	DCFlushRange(ts, 4 * sizeof(uint64_t));
	ready = 1;
	return 1;
}

/* sample the w x h rectangle at (x, y) of a TEX_W x TEX_H texture. The edges are pulled in by half a texel: with
 * linear filtering, coordinates running to x + w blend in the texel just past the picture (in VRAM: textures or
 * the other frame buffer), which shows as a thin strip on the right edge; the scale changes by under 0.5 % */
static void set_uv_rect(unsigned x, unsigned y, unsigned w, unsigned h)
{
	float u0 = ((float)x + 0.5f) / TEX_W, v0 = ((float)y + 0.5f) / TEX_H;
	float u1 = ((float)(x + w) - 0.5f) / TEX_W, v1 = ((float)(y + h) - 0.5f) / TEX_H;
	float uv[] = { u0, v1, u1, v1, u1, v0, u0, v0 };
	memcpy(GX2RLockBufferEx(&uv_buf, 0), uv, sizeof(uv));
	GX2RUnlockBufferEx(&uv_buf, 0);
	uv_x = x;
	uv_y = y;
	uv_w = w;
	uv_h = h;
}

static void set_uv(unsigned w, unsigned h)
{
	set_uv_rect(0, 0, w, h);
}

static GX2RBuffer status_uv_buf;
static void draw_tex_uv(GX2Texture *t, GX2RBuffer *uvb);
static void draw_tex(GX2Texture *t)
{
	draw_tex_uv(t, &uv_buf);
}

static void draw_tex_uv(GX2Texture *t, GX2RBuffer *uvb)
{
	WHBGfxClearColor(0, 0, 0, 1);
	GX2SetFetchShader(&group.fetchShader);
	GX2SetVertexShader(group.vertexShader);
	GX2SetPixelShader(group.pixelShader);
	GX2RSetAttributeBuffer(&pos_buf, 0, pos_buf.elemSize, 0);
	GX2RSetAttributeBuffer(uvb, 1, uvb->elemSize, 0);
	GX2SetPixelTexture(t, group.pixelShader->samplerVars[0].location);
	GX2SetPixelSampler(&sampler, group.pixelShader->samplerVars[0].location);
	GX2DrawEx(GX2_PRIMITIVE_MODE_QUADS, 4, 0, 1);
}

static void draw(void)
{
	draw_tex(&tex);
}

void present_frame(const void *data, unsigned w, unsigned h, size_t pitch, int rgb565)
{
	OSTime t0 = OSGetSystemTime();
	uint64_t *prev, *cur;
	unsigned y;
	if (!ready || !data || !rgb565 || w > TEX_W || h > TEX_H)
		return;

	/* the previous frame's timestamps: its swap has flipped by now (WHBGfxBeginRender waited for it) */
	prev = &ts[((frame + 1) & 1) * 2];
	DCInvalidateRange(prev, 2 * sizeof(uint64_t));
	if (frame >= 2 && prev[0] && prev[1]) {
		if (prev[0] == ~0ull || prev[1] == ~0ull || prev[1] < prev[0])
			win_invalid++;
		else {
			win_gpu_busy += prev[1] - prev[0];
			if (!win_gpu_first) {
				win_gpu_first = prev[0];
				win_cpu_first = t0;
			}
			win_gpu_last = prev[0];
			win_cpu_last = t0;
			win_valid++;
		}
	}

	/* GX2 reads 16-bit texels little-endian: swap each pixel while copying (lhbrx/sth) */
	for (y = 0; y < h; y++) {
		const uint16_t *src = (const uint16_t *)((const uint8_t *)data + y * pitch);
		uint16_t *dst = (uint16_t *)tex.surface.image + y * tex.surface.pitch;
		unsigned x;
		for (x = 0; x < w; x++)
			dst[x] = __builtin_bswap16(src[x]);
	}
	GX2Invalidate(GX2_INVALIDATE_MODE_CPU_TEXTURE, tex.surface.image, tex.surface.pitch * 2 * h);
	if (uv_x || uv_y || w != uv_w || h != uv_h)
		set_uv(w, h);

	cur = &ts[(frame & 1) * 2];
	cur[0] = cur[1] = 0;
	DCFlushRange(cur, 2 * sizeof(uint64_t));
	WHBGfxBeginRender();
	GX2SampleBottomGPUCycle(&cur[0]);
	GX2SetShaderMode(GX2_SHADER_MODE_UNIFORM_REGISTER);
	WHBGfxBeginRenderTV();
	draw();
	WHBGfxFinishRenderTV();
	WHBGfxBeginRenderDRC();
	draw();
	WHBGfxFinishRenderDRC();
	GX2SampleBottomGPUCycle(&cur[1]);
	WHBGfxFinishRender();
	frame++;
	win_frames++;
	win_cpu_ticks += OSGetSystemTime() - t0;
}

/* ---- threaded present (config present_core=N) ----
 * GX2 lives on its own thread on core N, which does its own init: GX2 is tied to the core that set it up. The
 * emulation thread only copies the frame into a free staging texture and never waits; the GX2 thread draws the
 * newest one each vsync, and older ones are dropped. Four slots: one being written, the newest ready one, and
 * the two the GPU may still read (the one just drawn and the one before, until the next swap has completed).
 * Frames come in two formats: RGB565 from the core's conversion (present=1), or the raw 15-bit PS1 VRAM rows
 * (present=2): GX2 reads 16-bit texels little-endian, as PS1 VRAM is stored, and UNORM_R5_G5_B5_A1 has red in
 * the low 5 bits like a PS1 pixel, so the rows are sampled as they are: no CPU conversion, no byte swap
 * (A1_B5_G5_R5 puts the 1-bit channel at the bottom and scrambles the colours). */
#define SLOTS 4
struct slot {
	GX2Texture t;
	unsigned w, h, raw;
};
static struct slot slots[SLOTS];
static int slot_ready = -1, slot_cur = -1, slot_prev = -1, slot_busy[SLOTS];
static OSMutex slot_lock;
static OSEvent ev_frame, ev_up, ev_may_exit;
static OSThread gx2_thread;
static volatile int thr_stop, thr_ok, thr_done, thr_core = -1;
static volatile uint32_t thr_submitted, thr_drawn, thr_dropped;
static volatile uint64_t thr_draw_ticks, thr_wait_ticks;
uint32_t present_raw_fmt = GX2_SURFACE_FORMAT_UNORM_R5_G5_B5_A1, present_raw_comp = 0x00010203;

/* zero-copy (present=3): one texture whose image IS the core's VRAM (gpulib: 1024x512, 2048-byte lines, 256-byte
 * aligned on Wii U), sampled at the display rectangle. The emulation thread only flushes the displayed rows; no
 * copy, so no pulling of lines the GPU thread (core 2) just wrote into core 1's cache. The core may draw into VRAM
 * while GX2 samples it: PS1 games draw into the other buffer, so a tear means a game drawing into what it shows. */
#define SLOT_Z SLOTS
static GX2Texture ztex;
static const void *z_vram;
static volatile unsigned z_x, z_y, z_w, z_h;
/* zcheck probe: sparse checksum of the displayed rect at the flip vs when the GX2 thread draws it */
int present_zcheck;
/* present_zcap_req=1 (bench): the GX2 thread copies the next zero-copy frame's rectangle into present_zcap_buf
 * (1024 x 512 16-bit) right before it draws it, then sets present_zcap_done */
volatile int present_zcap_req, present_zcap_done;
volatile unsigned present_zcap_w, present_zcap_h;
uint16_t *present_zcap_buf;
volatile uint32_t present_zcheck_draws, present_zcheck_changed;
static volatile uint32_t z_sum;

static uint32_t zsum(const void *vram, unsigned x, unsigned y, unsigned w, unsigned h)
{
	uint32_t s = 0;
	unsigned r, c;
	for (r = 0; r < h; r += 8) {
		const uint16_t *row = (const uint16_t *)vram + (y + r) * TEX_W + x;
		for (c = 0; c < w; c++)
			s = s * 31 + row[c];
	}
	return s;
}

static void ztex_init(const void *vram)
{
	memset(&ztex, 0, sizeof(ztex));
	ztex.surface.width = TEX_W;
	ztex.surface.height = TEX_H;
	ztex.surface.depth = 1;
	ztex.surface.mipLevels = 1;
	ztex.surface.dim = GX2_SURFACE_DIM_TEXTURE_2D;
	ztex.surface.format = (GX2SurfaceFormat)present_raw_fmt;
	ztex.surface.tileMode = GX2_TILE_MODE_LINEAR_ALIGNED;
	ztex.surface.use = GX2_SURFACE_USE_TEXTURE;
	ztex.viewNumSlices = 1;
	ztex.viewNumMips = 1;
	ztex.compMap = present_raw_comp;
	GX2CalcSurfaceSizeAndAlignment(&ztex.surface);
	ztex.surface.image = (void *)vram;
	GX2InitTextureRegs(&ztex);
}

static void slot_set_format(struct slot *sl, int raw)
{
	sl->t.surface.format = raw ? (GX2SurfaceFormat)present_raw_fmt : GX2_SURFACE_FORMAT_UNORM_R5_G6_B5;
	sl->t.compMap = raw ? present_raw_comp : 0x02010005;
	GX2InitTextureRegs(&sl->t);
	sl->raw = raw;
}

static int slots_init(void)
{
	int k;
	for (k = 0; k < SLOTS; k++) {
		GX2Texture *t = &slots[k].t;
		memset(t, 0, sizeof(*t));
		t->surface.width = TEX_W;
		t->surface.height = TEX_H;
		t->surface.depth = 1;
		t->surface.mipLevels = 1;
		t->surface.dim = GX2_SURFACE_DIM_TEXTURE_2D;
		t->surface.format = GX2_SURFACE_FORMAT_UNORM_R5_G6_B5;
		t->surface.tileMode = GX2_TILE_MODE_LINEAR_ALIGNED;
		t->surface.use = GX2_SURFACE_USE_TEXTURE;
		t->viewNumSlices = 1;
		t->viewNumMips = 1;
		GX2CalcSurfaceSizeAndAlignment(&t->surface);
		t->surface.image = MEMAllocFromDefaultHeapEx(t->surface.imageSize, t->surface.alignment);
		if (!t->surface.image || t->surface.pitch != TEX_W)
			return 0;
		memset(t->surface.image, 0, t->surface.imageSize);
		DCFlushRange(t->surface.image, t->surface.imageSize);
		slot_set_format(&slots[k], 0);
	}
	return 1;
}

/* ---- GamePad status screen (bench runs): the TV keeps the game, the GamePad shows progress ----
 * STW x STH RGB565, no font: a box per run (green done, yellow current, grey to come), a bar for the current run's
 * frames, and a square that flips each update (if it stops flipping, the run is stuck). */
#define STW 128
#define STH 32
static uint16_t status_pix[STH][STW];
static volatile int status_dirty, status_on;
static GX2Texture status_tex;

void present_set_status(int run, int nruns, int permille)
{
	static int beat;
	int x, y, bw;
	if (nruns < 1)
		nruns = 1;
	bw = (STW - 4) / nruns;
	if (bw < 1)
		bw = 1;
	for (y = 0; y < STH; y++)
		for (x = 0; x < STW; x++)
			status_pix[y][x] = 0x0841;
	for (x = 0; x < nruns && x * bw < STW - 4; x++) {
		uint16_t c = x < run ? 0x07E0 : x == run ? 0xFFE0 : 0x4208;
		int bx, by;
		for (by = 2; by < 12; by++)
			for (bx = 2 + x * bw; bx < 2 + (x + 1) * bw - (bw > 2); bx++)
				status_pix[by][bx] = c;
	}
	for (x = 2; x < STW - 2; x++) {
		uint16_t c = (x - 2) * 1000 < permille * (STW - 4) ? 0x04DF : 0x2104;
		for (y = 15; y < 23; y++)
			status_pix[y][x] = c;
	}
	beat ^= 1;
	for (y = 25; y < 31; y++)
		for (x = STW - 10; x < STW - 3; x++)
			status_pix[y][x] = beat ? 0xFFFF : 0x0000;
	status_on = 1;
	status_dirty = 1;
	if (thr_ok)
		OSSignalEvent(&ev_frame);
}

static int status_init(void)
{
	static const float uv[] = { 0, 1, 1, 1, 1, 0, 0, 0 };
	GX2Texture *t = &status_tex;
	memset(t, 0, sizeof(*t));
	t->surface.width = STW;
	t->surface.height = STH;
	t->surface.depth = 1;
	t->surface.mipLevels = 1;
	t->surface.dim = GX2_SURFACE_DIM_TEXTURE_2D;
	t->surface.format = GX2_SURFACE_FORMAT_UNORM_R5_G6_B5;
	t->surface.tileMode = GX2_TILE_MODE_LINEAR_ALIGNED;
	t->surface.use = GX2_SURFACE_USE_TEXTURE;
	t->viewNumSlices = 1;
	t->viewNumMips = 1;
	t->compMap = 0x02010005;
	GX2CalcSurfaceSizeAndAlignment(&t->surface);
	GX2InitTextureRegs(t);
	t->surface.image = MEMAllocFromDefaultHeapEx(t->surface.imageSize, t->surface.alignment);
	if (!t->surface.image)
		return 0;
	memset(t->surface.image, 0, t->surface.imageSize);
	DCFlushRange(t->surface.image, t->surface.imageSize);
	status_uv_buf.flags = GX2R_RESOURCE_BIND_VERTEX_BUFFER | GX2R_RESOURCE_USAGE_CPU_READ |
			      GX2R_RESOURCE_USAGE_CPU_WRITE | GX2R_RESOURCE_USAGE_GPU_READ;
	status_uv_buf.elemSize = 8;
	status_uv_buf.elemCount = 4;
	GX2RCreateBuffer(&status_uv_buf);
	memcpy(GX2RLockBufferEx(&status_uv_buf, 0), uv, sizeof(uv));
	GX2RUnlockBufferEx(&status_uv_buf, 0);
	return 1;
}

/* GX2 thread: copy the painted status (GX2 reads 16-bit texels little-endian) */
static void status_upload(void)
{
	uint16_t *dst = status_tex.surface.image;
	int x, y;
	status_dirty = 0;
	for (y = 0; y < STH; y++)
		for (x = 0; x < STW; x++)
			dst[y * status_tex.surface.pitch + x] = __builtin_bswap16(status_pix[y][x]);
	DCFlushRange(dst, status_tex.surface.imageSize);
	GX2Invalidate(GX2_INVALIDATE_MODE_TEXTURE, dst, status_tex.surface.imageSize);
}

/* ---- GPU copy at flip (snapshot flips of single-buffered displays, present_gpu_copy=1) ----
 * The GPU thread (core 2) flushes the displayed rows and asks this thread to copy them into a staging slot with
 * GX2CopySurfaceEx; it waits only for the GPU's copy (a CPU memcpy of a 480i frame costs core 2 about 4 ms).
 * So this thread must not sleep through vsyncs while a copy may be asked for: the
 * wait for the previous swap below polls requests every millisecond instead of GX2WaitForVsync. */
int present_gpu_copy = 1;
volatile uint32_t present_gpu_copies, present_gpu_copy_fallbacks;
enum { GC_NONE, GC_PENDING, GC_BUSY, GC_DONE };
static volatile int gc_state;
static int gc_slot;
static unsigned gc_x, gc_y, gc_w, gc_h;
static const void *gc_vram;
static GX2Surface gc_src;
static OSEvent ev_copied;
static volatile uint64_t gc_ticks;	/* request -> done, for the stats */
static volatile uint32_t gc_timeouts, gc_busy_giveups;
static int gc_abandoned;	/* the requester gave up on a stuck copy: gc_serve releases its slot if it finishes */
static GX2ContextState *gc_ctx;	/* our own context: the copy changes GX2 state, which must not land in WHB's */
static int slot_get(void);
static void slot_put(int k, unsigned w, unsigned h, int flushed);

static void gc_serve(void)
{
	GX2Rect r;
	GX2Point p;
	OSLockMutex(&slot_lock);
	if (gc_state != GC_PENDING) {
		OSUnlockMutex(&slot_lock);
		return;
	}
	gc_state = GC_BUSY;
	OSUnlockMutex(&slot_lock);
	if (gc_src.image != gc_vram) {
		memset(&gc_src, 0, sizeof(gc_src));
		gc_src.width = TEX_W;
		gc_src.height = TEX_H;
		gc_src.depth = 1;
		gc_src.mipLevels = 1;
		gc_src.dim = GX2_SURFACE_DIM_TEXTURE_2D;
		gc_src.format = (GX2SurfaceFormat)present_raw_fmt;
		gc_src.tileMode = GX2_TILE_MODE_LINEAR_ALIGNED;
		gc_src.use = GX2_SURFACE_USE_TEXTURE;
		GX2CalcSurfaceSizeAndAlignment(&gc_src);
		gc_src.image = (void *)gc_vram;
	}
	r.left = gc_x;
	r.top = gc_y;
	r.right = gc_x + gc_w;
	r.bottom = gc_y + gc_h;
	p.x = 0;
	p.y = 0;
	GX2SetContextState(gc_ctx);
	GX2Invalidate(GX2_INVALIDATE_MODE_CPU_TEXTURE, (uint8_t *)gc_vram + gc_y * TEX_W * 2, TEX_W * 2 * gc_h);
	GX2CopySurfaceEx(&gc_src, 0, 0, &slots[gc_slot].t.surface, 0, 0, 1, &r, &p);
	/* the copy writes through the colour-buffer path: flush it to memory for the texture sampler and the CPU */
	GX2Invalidate(GX2_INVALIDATE_MODE_COLOR_BUFFER, slots[gc_slot].t.surface.image, TEX_W * 2 * gc_h);
	{	/* wait for the GPU, bounded (a GX2DrawDone that never returns would stall every thread behind it) */
		OSTime t0 = OSGetSystemTime();
		uint64_t ts;
		GX2Flush();
		ts = GX2GetLastSubmittedTimeStamp();
		while (GX2GetRetiredTimeStamp() < ts) {
			if (OSGetSystemTime() - t0 > OSMillisecondsToTicks(200)) {
				gc_timeouts++;
				break;
			}
			OSSleepTicks(OSMicrosecondsToTicks(100));
		}
	}
	OSLockMutex(&slot_lock);
	if (gc_abandoned) {
		gc_abandoned = 0;
		slot_busy[gc_slot] = 0;
		gc_state = GC_NONE;
	} else
		gc_state = GC_DONE;
	OSUnlockMutex(&slot_lock);
	OSSignalEvent(&ev_copied);
}

/* at start (GX2 thread): copy a pattern between two slots on the GPU and read it back; a mismatch turns the GPU
 * copy off (the CPU copy is used), so a console or emulator where it doesn't work still shows a picture.
 * present_gpu_copy_selftest: -1 not run, 0 failed, 1 ok */
int present_gpu_copy_selftest = -1;

static void gc_selftest(void)
{
	uint16_t *src = slots[0].t.surface.image, *dst = slots[1].t.surface.image;
	const unsigned sx = 8, sy = 2, w = 32, h = 4;
	unsigned x, y, bad = 0;
	for (y = 0; y < 8; y++)
		for (x = 0; x < 64; x++)
			src[y * TEX_W + x] = (uint16_t)(0x1234 + y * 77 + x * 3);
	memset(dst, 0, TEX_W * 2 * h);
	DCFlushRange(src, TEX_W * 2 * 8);
	DCFlushRange(dst, TEX_W * 2 * h);
	slot_set_format(&slots[1], 1);
	gc_vram = src;
	gc_slot = 1;
	gc_x = sx;
	gc_y = sy;
	gc_w = w;
	gc_h = h;
	gc_state = GC_PENDING;
	gc_serve();
	DCInvalidateRange(dst, TEX_W * 2 * h);
	for (y = 0; y < h; y++)
		for (x = 0; x < w; x++)
			bad += dst[y * TEX_W + x] != src[(sy + y) * TEX_W + sx + x];
	gc_state = GC_NONE;
	gc_src.image = NULL;	/* rebuilt for the real VRAM on first use */
	OSResetEvent(&ev_copied);
	present_gpu_copy_selftest = !bad;
	if (bad)
		present_gpu_copy = 0;
	memset(src, 0, TEX_W * 2 * 8);
	memset(dst, 0, TEX_W * 2 * h);
	DCFlushRange(src, TEX_W * 2 * 8);
	DCFlushRange(dst, TEX_W * 2 * h);
}

/* WHBGfxBeginRender waits for the previous swap with GX2WaitForVsync (up to a frame); wait here first, serving
 * copy requests, so WHBGfxBeginRender finds the swap done */
static void wait_swap_serving(void)
{
	int i;
	for (i = 0; i < 200; i++) {
		uint32_t swaps, flips;
		OSTime last_flip, last_vsync;
		GX2GetSwapStatus(&swaps, &flips, &last_flip, &last_vsync);
		if (flips >= swaps)
			break;
		gc_serve();
		OSWaitEventWithTimeout(&ev_frame, 1000000ull);
	}
	gc_serve();
}

/* the GPU thread: copy the display rect into a slot on the GPU; returns 0 (caller copies on the CPU) when it can't */
int present_submit_raw_gpu(const void *vram, int vram_ofs, int w, int h, int sstride)
{
	unsigned x = (vram_ofs & 2047) / 2, y = (vram_ofs >> 11) & 511;
	OSTime t0;
	int k, r, ok;
	if (!thr_ok || !present_gpu_copy || !gc_ctx || ((uintptr_t)vram & 255) || sstride != TEX_W * 2 || x + w > TEX_W ||
	    y + h > TEX_H || gc_state != GC_NONE || (k = slot_get()) < 0)
		return 0;
	if (!slots[k].raw || slots[k].t.surface.format != (GX2SurfaceFormat)present_raw_fmt ||
	    slots[k].t.compMap != present_raw_comp)
		slot_set_format(&slots[k], 1);
	for (r = 0; r < h; r++)	/* our own dirty lines, so the GPU reads what was drawn */
		DCFlushRange((void *)((const uint8_t *)vram + (y + r) * TEX_W * 2 + x * 2), w * 2);
	t0 = OSGetSystemTime();
	OSLockMutex(&slot_lock);
	gc_vram = vram;
	gc_slot = k;
	gc_x = x;
	gc_y = y;
	gc_w = w;
	gc_h = h;
	gc_state = GC_PENDING;
	OSUnlockMutex(&slot_lock);
	OSSignalEvent(&ev_frame);
	/* GPU work is short; the GX2 thread answers within ~1 ms. 100 ms: it is gone or stuck, copy on the CPU.
	 * The state decides, not the event (a late answer to a withdrawn request can leave it set). */
	while (gc_state != GC_DONE && OSGetSystemTime() - t0 < OSMillisecondsToTicks(100))
		OSWaitEventWithTimeout(&ev_copied, 2000000ull);
	OSLockMutex(&slot_lock);
	ok = gc_state == GC_DONE;
	if (gc_state == GC_PENDING)
		gc_state = GC_NONE;	/* not started: withdrawn */
	OSUnlockMutex(&slot_lock);
	if (!ok) {
		int n, stuck;
		for (n = 0; gc_state == GC_BUSY && n < 500; n++)	/* started: it finishes (bounded: 0.5 s) */
			OSSleepTicks(OSMillisecondsToTicks(1));
		OSLockMutex(&slot_lock);
		stuck = gc_state == GC_BUSY;
		if (stuck)
			gc_abandoned = 1;
		OSUnlockMutex(&slot_lock);
		if (stuck) {	/* the GX2 thread is stuck: leave it the slot (freed if it finishes), stop GPU copies */
			gc_busy_giveups++;
			present_gpu_copy = 0;
			present_gpu_copy_fallbacks++;
			return 0;
		}
		if (gc_state != GC_DONE) {
			OSLockMutex(&slot_lock);
			slot_busy[k] = 0;
			OSUnlockMutex(&slot_lock);
			present_gpu_copy_fallbacks++;
			return 0;
		}
	}
	OSLockMutex(&slot_lock);
	gc_state = GC_NONE;
	OSUnlockMutex(&slot_lock);
	gc_ticks += OSGetSystemTime() - t0;
	present_gpu_copies++;
	slot_put(k, w, h, 1);
	return 1;
}

static int gx2_thread_main(int argc, void *argv)
{
	(void)argc; (void)argv;
	thr_ok = present_init() && slots_init() && status_init();
	if (thr_ok && present_gpu_copy) {
		gc_ctx = MEMAllocFromDefaultHeapEx(sizeof(GX2ContextState), GX2_CONTEXT_STATE_ALIGNMENT);
		if (gc_ctx) {
			GX2SetupContextStateEx(gc_ctx, TRUE);
			gc_selftest();
		} else
			present_gpu_copy = 0;
	}
	OSSignalEvent(&ev_up);
	while (thr_ok && !thr_stop) {
		OSTime t0, t1, t2;
		uint64_t *prev, *cur;
		const void *zv = NULL;
		unsigned zx = 0, zy = 0, zw = 0, zh = 0;
		int d, fresh;
		/* a status-only redraw at least every 100 ms, so the GamePad moves in runs without a picture; no sleep while a
		 * frame or a GPU copy is waiting (the event may have been taken by the swap wait) */
		if (slot_ready < 0 && gc_state != GC_PENDING)
			OSWaitEventWithTimeout(&ev_frame, 100000000ull);
		if (thr_stop)
			break;
		gc_serve();
		OSLockMutex(&slot_lock);
		d = slot_ready;
		slot_ready = -1;
		fresh = d >= 0;
		if (fresh) {
			slot_prev = slot_cur;
			slot_cur = d;
		} else
			d = slot_cur;	/* redraw the last frame (or nothing) under a new status */
		if (d == SLOT_Z) {	/* the rectangle with its frame: a new submit may replace it after the unlock */
			zv = z_vram;
			zx = z_x;
			zy = z_y;
			zw = z_w;
			zh = z_h;
		}
		OSUnlockMutex(&slot_lock);
		if (!fresh && !status_dirty)
			continue;
		if (status_dirty)
			status_upload();
		t0 = OSGetSystemTime();
		/* the previous frame's GPU timestamps (its swap completed in the last WHBGfxBeginRender) */
		prev = &ts[((frame + 1) & 1) * 2];
		DCInvalidateRange(prev, 2 * sizeof(uint64_t));
		if (frame >= 2 && prev[0] && prev[1]) {
			if (prev[0] == ~0ull || prev[1] == ~0ull || prev[1] < prev[0])
				win_invalid++;
			else {
				win_gpu_busy += prev[1] - prev[0];
				if (!win_gpu_first) {
					win_gpu_first = prev[0];
					win_cpu_first = t0;
				}
				win_gpu_last = prev[0];
				win_cpu_last = t0;
				win_valid++;
			}
		}
		if (d < 0)
			;	/* no frame yet: the TV stays black */
		else if (d == SLOT_Z) {
			if (ztex.surface.image != zv)
				ztex_init(zv);
			GX2Invalidate(GX2_INVALIDATE_MODE_TEXTURE, (uint8_t *)ztex.surface.image + zy * TEX_W * 2, TEX_W * 2 * zh);
			if (zx != uv_x || zy != uv_y || zw != uv_w || zh != uv_h)
				set_uv_rect(zx, zy, zw, zh);
		} else {
			GX2Invalidate(GX2_INVALIDATE_MODE_TEXTURE, slots[d].t.surface.image, TEX_W * 2 * slots[d].h);
			if (uv_x || uv_y || slots[d].w != uv_w || slots[d].h != uv_h)
				set_uv(slots[d].w, slots[d].h);
		}
		cur = &ts[(frame & 1) * 2];
		cur[0] = cur[1] = 0;
		DCFlushRange(cur, 2 * sizeof(uint64_t));
		wait_swap_serving();
		WHBGfxBeginRender();	/* waits for the previous swap: after this the GPU is done with slot_prev */
		t1 = OSGetSystemTime();
		OSLockMutex(&slot_lock);
		slot_prev = -1;
		OSUnlockMutex(&slot_lock);
		GX2SampleBottomGPUCycle(&cur[0]);
		GX2SetShaderMode(GX2_SHADER_MODE_UNIFORM_REGISTER);
		if (d == SLOT_Z && present_zcap_req && !present_zcap_done && uv_w <= 1024 && uv_h <= 512) {
			/* GPU-time screenshot: the displayed rectangle as the GPU is about to sample it (after the swap wait) */
			unsigned y;
			for (y = 0; y < uv_h; y++)
				memcpy(present_zcap_buf + y * uv_w, (const uint8_t *)ztex.surface.image + (uv_y + y) * TEX_W * 2 + uv_x * 2,
				       uv_w * 2);
			present_zcap_w = uv_w;
			present_zcap_h = uv_h;
			present_zcap_done = 1;
		}
		if (d == SLOT_Z && present_zcheck) {
			present_zcheck_draws++;
			present_zcheck_changed += zsum(ztex.surface.image, uv_x, uv_y, uv_w, uv_h) != z_sum;
		}
		WHBGfxBeginRenderTV();
		if (d >= 0)
			draw_tex(d == SLOT_Z ? &ztex : &slots[d].t);
		else
			WHBGfxClearColor(0, 0, 0, 1);
		WHBGfxFinishRenderTV();
		WHBGfxBeginRenderDRC();
		if (status_on)
			draw_tex_uv(&status_tex, &status_uv_buf);
		else if (d >= 0)
			draw_tex(d == SLOT_Z ? &ztex : &slots[d].t);
		else
			WHBGfxClearColor(0, 0, 0, 1);
		WHBGfxFinishRenderDRC();
		GX2SampleBottomGPUCycle(&cur[1]);
		WHBGfxFinishRender();
		t2 = OSGetSystemTime();
		frame++;
		if (fresh) {
			win_frames++;
			thr_drawn++;
			thr_wait_ticks += t1 - t0;
			thr_draw_ticks += t2 - t1;
		}
	}
	/* GX2 shuts down only after ProcUI has released the foreground; shutting down earlier hangs the exit */
	OSWaitEvent(&ev_may_exit);
	if (thr_ok)
		present_shutdown();
	thr_done = 1;
	return 0;
}

int present_thread_start(int core)
{
	static uint8_t stack[256 * 1024] __attribute__((aligned(16)));
	OSInitMutex(&slot_lock);
	OSInitEvent(&ev_frame, FALSE, OS_EVENT_MODE_AUTO);
	OSInitEvent(&ev_up, FALSE, OS_EVENT_MODE_MANUAL);
	OSInitEvent(&ev_may_exit, FALSE, OS_EVENT_MODE_MANUAL);
	OSInitEvent(&ev_copied, FALSE, OS_EVENT_MODE_AUTO);
	if (!OSCreateThread(&gx2_thread, gx2_thread_main, 0, NULL, stack + sizeof(stack), sizeof(stack),
			    OSGetThreadPriority(OSGetCurrentThread()),
			    core == 2 ? OS_THREAD_ATTRIB_AFFINITY_CPU2 : core == 1 ? OS_THREAD_ATTRIB_AFFINITY_CPU1 :
			    OS_THREAD_ATTRIB_AFFINITY_CPU0))
		return 0;
	OSSetThreadName(&gx2_thread, "pcsx GX2");
	OSResumeThread(&gx2_thread);
	OSWaitEvent(&ev_up);
	thr_core = core;
	return thr_ok;
}

/* the emulation thread: a free slot to write into (never the newest ready one or one the GPU may read) */
static int slot_get(void)
{
	int k;
	OSLockMutex(&slot_lock);
	for (k = 0; k < SLOTS; k++)
		if (k != slot_ready && k != slot_cur && k != slot_prev && !slot_busy[k])
			break;
	if (k < SLOTS)
		slot_busy[k] = 1;	/* two writers since snapshot flips: the GPU thread, and the emu thread (24-bit) */
	OSUnlockMutex(&slot_lock);
	return k < SLOTS ? k : -1;
}

static void slot_put(int k, unsigned w, unsigned h, int flushed)
{
	slots[k].w = w;
	slots[k].h = h;
	if (!flushed)
		DCFlushRange(slots[k].t.surface.image, TEX_W * 2 * h);	/* by the core that wrote it */
	OSLockMutex(&slot_lock);
	slot_busy[k] = 0;
	if (slot_ready >= 0)
		thr_dropped++;
	slot_ready = k;
	OSUnlockMutex(&slot_lock);
	thr_submitted++;
	OSSignalEvent(&ev_frame);
}

void present_submit_rgb565(const void *data, unsigned w, unsigned h, size_t pitch)
{
	unsigned y;
	int k;
	if (!thr_ok || !data || w > TEX_W || h > TEX_H || (k = slot_get()) < 0)
		return;
	for (y = 0; y < h; y++) {
		const uint16_t *src = (const uint16_t *)((const uint8_t *)data + y * pitch);
		uint16_t *dst = (uint16_t *)slots[k].t.surface.image + y * TEX_W;
		unsigned x;
		for (x = 0; x < w; x++)
			dst[x] = __builtin_bswap16(src[x]);
	}
	if (slots[k].raw)
		slot_set_format(&slots[k], 0);
	slot_put(k, w, h, 0);
}

/* raw 15-bit rows (libretro.c pl_vout_raw_cb); 0 = not taken (a row wraps past the VRAM edge: rare) */
int present_submit_raw(const void *vram, int vram_ofs, int w, int h, int sstride, const void **rows, int *pitch)
{
	int y, k;
	if (!thr_ok || w > TEX_W || h > TEX_H || (vram_ofs & 2047) + w * 2 > 2048 || (k = slot_get()) < 0)
		return 0;
	/* flush only the bytes written: a whole-pitch flush is ~1 MB of dcbf per frame */
	for (y = 0; y < h; y++) {
		uint8_t *dst = (uint8_t *)slots[k].t.surface.image + y * TEX_W * 2;
		memcpy(dst, (const uint8_t *)vram + ((vram_ofs + y * sstride) & 0xfffff), w * 2);
		DCFlushRange(dst, w * 2);
	}
	if (!slots[k].raw || slots[k].t.surface.format != (GX2SurfaceFormat)present_raw_fmt ||
	    slots[k].t.compMap != present_raw_comp)
		slot_set_format(&slots[k], 1);
	*rows = slots[k].t.surface.image;
	*pitch = TEX_W * 2;
	slot_put(k, w, h, 1);
	return 1;
}

/* copy at flip time (no zero-copy) for single-buffered displays. 1: the flip shows the same buffer as the previous
 * one (Tekken 3, GT2 start pages, FF7 single-buffered scenes); 2: 480i display that overlaps the drawing area;
 * 0: always zero-copy */
int present_zc_single = 1;
volatile uint32_t present_zc_single_copies;

/* zero-copy: returns 0 (caller falls back) unless the display rectangle lies inside VRAM without wrapping */
int present_submit_vram_f(const void *vram, int vram_ofs, int w, int h, int sstride, int same_buf, int draw2disp)
{
	unsigned x = (vram_ofs & 2047) / 2, y = (vram_ofs >> 11) & 511;
	int r;
	if (!thr_ok || ((uintptr_t)vram & 255) || sstride != TEX_W * 2 || x + w > TEX_W || y + h > TEX_H)
		return 0;
	/* single-buffered display (Tekken 3): the game redraws this buffer right after the flip, and GX2 samples
	 * it later, catching frames with the background redrawn and the characters not yet (they look translucent) */
	if ((present_zc_single == 1 && same_buf) || (present_zc_single == 2 && draw2disp)) {
		present_zc_single_copies++;
		return 0;
	}
	/* flush only what GX2 will read: the displayed bytes of each row (dcbf also takes lines dirty on core 2) */
	for (r = 0; r < h; r++)
		DCFlushRange((void *)((const uint8_t *)vram + (y + r) * TEX_W * 2 + x * 2), w * 2);
	if (present_zcheck)
		z_sum = zsum(vram, x, y, w, h);
	OSLockMutex(&slot_lock);
	z_vram = vram;
	z_x = x;
	z_y = y;
	z_w = w;
	z_h = h;
	if (slot_ready >= 0)
		thr_dropped++;
	slot_ready = SLOT_Z;
	OSUnlockMutex(&slot_lock);
	thr_submitted++;
	OSSignalEvent(&ev_frame);
	return 1;
}

int present_thread_stats(char *out, int size)
{
	int n;
	uint32_t s = thr_submitted, d = thr_drawn, x = thr_dropped;
	if (!thr_ok || !s)
		return 0;
	n = snprintf(out, size, " thr core=%d submitted=%u drawn=%u dropped=%u draw_ms=%.3f vwait_ms=%.3f", thr_core, s, d, x,
		     d ? OSTicksToMicroseconds(thr_draw_ticks) / 1000.0 / d : 0,
		     d ? OSTicksToMicroseconds(thr_wait_ticks) / 1000.0 / d : 0);
	thr_submitted = thr_drawn = thr_dropped = 0;
	thr_draw_ticks = thr_wait_ticks = 0;
	return n;
}

int present_thread_active(void)
{
	return thr_ok;
}

/* after the ProcUI loop: let the GX2 thread shut down, wait up to 3 s (never join: a stuck GX2 thread must not block the exit) */
void present_thread_exit(void)
{
	int i;
	if (thr_core < 0)
		return;
	thr_stop = 1;
	OSSignalEvent(&ev_frame);
	OSSignalEvent(&ev_may_exit);
	for (i = 0; i < 300 && !thr_done; i++)
		OSSleepTicks(OSMillisecondsToTicks(10));
}

/* " gx2 frames=N cpu_ms=x gpu_ms=y gpu_busy=z%" for the stats line, then reset the window */
int present_stats(char *out, int size, uint64_t window_us)
{
	int n;
	if (!ready || !win_frames)
		return 0;
	if (win_valid >= 2 && win_cpu_last > win_cpu_first && win_gpu_last > win_gpu_first) {
		double gpu_per_us = (double)(win_gpu_last - win_gpu_first) / OSTicksToMicroseconds(win_cpu_last - win_cpu_first);
		double busy_us = win_gpu_busy / gpu_per_us;
		n = snprintf(out, size, " gx2 frames=%u cpu_ms=%.3f gpu_ms=%.3f gpu_busy=%.2f%% gpu_mhz=%.2f", win_frames,
			     OSTicksToMicroseconds(win_cpu_ticks) / 1000.0 / win_frames, busy_us / 1000.0 / win_valid,
			     window_us ? busy_us * 100.0 / window_us : 0, gpu_per_us);
	} else
		n = snprintf(out, size, " gx2 frames=%u cpu_ms=%.3f gpu=n/a(invalid=%u)", win_frames,
			     OSTicksToMicroseconds(win_cpu_ticks) / 1000.0 / win_frames, win_invalid);
	win_cpu_ticks = win_gpu_busy = win_gpu_first = win_gpu_last = 0;
	win_cpu_first = win_cpu_last = 0;
	win_frames = win_valid = win_invalid = 0;
	return n;
}

void present_shutdown(void)
{
	if (!ready)
		return;
	ready = 0;
	GX2RDestroyBufferEx(&pos_buf, 0);
	GX2RDestroyBufferEx(&uv_buf, 0);
	WHBGfxShutdown();
}
#endif

uint64_t present_gpu_copy_ticks(int reset)
{
	uint64_t t = gc_ticks;
	if (reset)
		gc_ticks = 0;
	return t;
}

/* frontend stall watchdog: GX2 thread and GPU copy state */
void present_dbg(uint32_t *out)
{
	out[0] = gc_state;
	out[1] = gc_timeouts;
	out[2] = gc_busy_giveups;
	out[3] = thr_submitted;
	out[4] = thr_drawn;
	out[5] = frame;
	out[6] = slot_ready;
	out[7] = slot_cur;
}
