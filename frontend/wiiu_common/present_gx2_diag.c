/*
 * Diag builds (WIIU_DIAG) only: included at the end of present_gx2.c, not compiled on its own. What the bench
 * (pcsx_bench) measures and shows: GPU time per frame, present counters, a GamePad progress screen and the
 * unthreaded present path (present=1).
 * GPU time comes from bottom-of-pipe timestamps around the draw, read back a frame later (the GPU has finished it by
 * then), so nothing waits for them. Cemu returns all-ones timestamps: they are counted as invalid.
 */
void GX2SampleBottomGPUCycle(uint64_t *out);

static GX2Texture tex;		/* the unthreaded path's frame */
static uint64_t *ts;		/* 2 frames x {start, end}, MEM2, written by the GPU */
static uint64_t *ts_cur;	/* this frame's pair */
static uint32_t frame;

/* window accumulators, read by present_stats() */
static uint64_t win_cpu_ticks, win_gpu_busy, win_gpu_first, win_gpu_last;
static OSTime win_cpu_first, win_cpu_last;
static uint32_t win_frames, win_valid, win_invalid;

static int status_init(void);

static int diag_init(void)
{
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
	ts = MEMAllocFromDefaultHeapEx(4 * sizeof(uint64_t), 64);
	if (!ts)
		return 0;
	memset(ts, 0, 4 * sizeof(uint64_t));
	DCFlushRange(ts, 4 * sizeof(uint64_t));
	return status_init();
}

/* the previous frame's GPU timestamps (its swap completed in the last WHBGfxBeginRender), then this frame's pair */
static void diag_frame_begin(OSTime t0)
{
	uint64_t *prev = &ts[((frame + 1) & 1) * 2];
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
	ts_cur = &ts[(frame & 1) * 2];
	ts_cur[0] = ts_cur[1] = 0;
	DCFlushRange(ts_cur, 2 * sizeof(uint64_t));
}

static void diag_gpu_sample(int end)
{
	GX2SampleBottomGPUCycle(&ts_cur[end]);
}

static void diag_frame_end(int fresh, OSTime t0, OSTime t1)
{
	OSTime t2 = OSGetSystemTime();
	frame++;
	if (fresh) {
		win_frames++;
		thr_drawn++;
		thr_wait_ticks += t1 - t0;
		thr_draw_ticks += t2 - t1;
	}
}

/* ---- the unthreaded path (bench present=1): uploads each frame and draws it on the calling thread ---- */
static void draw(void)
{
	draw_tex(&tex);
}

void present_frame(const void *data, unsigned w, unsigned h, size_t pitch, int rgb565)
{
	OSTime t0 = OSGetSystemTime();
	unsigned y;
	if (!ready || !data || !rgb565 || w > TEX_W || h > TEX_H)
		return;

	/* the previous frame's timestamps: its swap has flipped by now (WHBGfxBeginRender waited for it) */
	diag_frame_begin(t0);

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

	WHBGfxBeginRender();
	diag_gpu_sample(0);
	GX2SetShaderMode(GX2_SHADER_MODE_UNIFORM_REGISTER);
	WHBGfxBeginRenderTV();
	draw();
	WHBGfxFinishRenderTV();
	WHBGfxBeginRenderDRC();
	draw();
	WHBGfxFinishRenderDRC();
	diag_gpu_sample(1);
	WHBGfxFinishRender();
	frame++;
	win_frames++;
	win_cpu_ticks += OSGetSystemTime() - t0;
}

static GX2RBuffer status_uv_buf;
static void draw_quad(GX2Texture *t, GX2RBuffer *posb, GX2RBuffer *uvb, WHBGfxShaderGroup *g, GX2Sampler *s);
static void draw_tex_uv(GX2Texture *t, GX2RBuffer *uvb)
{
	WHBGfxClearColor(0, 0, 0, 1);
	draw_quad(t, &pos_buf, uvb, &group, &sampler);
}

/* ---- GamePad progress screen (bench runs): the TV keeps the game, the GamePad shows progress ----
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

static int diag_status_dirty(void)
{
	return status_dirty;
}

static void diag_status_serve(void)
{
	if (status_dirty)
		status_upload();
}

static int diag_status_draw(void)
{
	if (!status_on)
		return 0;
	draw_tex_uv(&status_tex, &status_uv_buf);
	return 1;
}

/* ---- stats lines and the stall watchdog's state ---- */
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
