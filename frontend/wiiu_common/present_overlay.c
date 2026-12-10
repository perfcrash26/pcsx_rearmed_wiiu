/*
 * GX2 present, the overlays over the game picture: one line of on-screen text (present_osd), the menu overlay
 * (present_ui_show) and the light gun crosshairs (present_cursor). Callers on any thread hand over text, pictures
 * and positions; the GX2 thread (present_gx2.c) uploads them (*_serve) and draws them over the game (overlay_draw).
 */
#ifdef __WIIU__
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <coreinit/memdefaultheap.h>
#include <coreinit/mutex.h>
#include <coreinit/time.h>
#include <gx2/mem.h>
#include <gx2/registers.h>
#include <gx2/surface.h>
#include <gx2/texture.h>
#include <gx2r/buffer.h>
#include <whb/gfx.h>
#include "present_gx2.h"
#include "present_int.h"

/* ---- on-screen text (present_osd): one line in a 5x7 font, top left of the picture, for OSD_SECS ---- */
#define OSD_W 256	/* 42 characters */
#define OSD_H 16
#define OSD_SECS 2
static const uint8_t osd_font[][8] = {	/* char, then 7 rows of 5 bits (bit 4 = left) */
	{ 'A', 0x0e, 0x11, 0x11, 0x1f, 0x11, 0x11, 0x11 }, { 'B', 0x1e, 0x11, 0x11, 0x1e, 0x11, 0x11, 0x1e },
	{ 'C', 0x0e, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0e }, { 'D', 0x1e, 0x11, 0x11, 0x11, 0x11, 0x11, 0x1e },
	{ 'E', 0x1f, 0x10, 0x10, 0x1e, 0x10, 0x10, 0x1f }, { 'F', 0x1f, 0x10, 0x10, 0x1e, 0x10, 0x10, 0x10 },
	{ 'G', 0x0e, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0f }, { 'H', 0x11, 0x11, 0x11, 0x1f, 0x11, 0x11, 0x11 },
	{ 'I', 0x0e, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0e }, { 'J', 0x07, 0x02, 0x02, 0x02, 0x02, 0x12, 0x0c },
	{ 'K', 0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11 }, { 'L', 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1f },
	{ 'M', 0x11, 0x1b, 0x15, 0x15, 0x11, 0x11, 0x11 }, { 'N', 0x11, 0x11, 0x19, 0x15, 0x13, 0x11, 0x11 },
	{ 'O', 0x0e, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0e }, { 'P', 0x1e, 0x11, 0x11, 0x1e, 0x10, 0x10, 0x10 },
	{ 'Q', 0x0e, 0x11, 0x11, 0x11, 0x15, 0x12, 0x0d }, { 'R', 0x1e, 0x11, 0x11, 0x1e, 0x14, 0x12, 0x11 },
	{ 'S', 0x0f, 0x10, 0x10, 0x0e, 0x01, 0x01, 0x1e }, { 'T', 0x1f, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04 },
	{ 'U', 0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0e }, { 'V', 0x11, 0x11, 0x11, 0x11, 0x11, 0x0a, 0x04 },
	{ 'W', 0x11, 0x11, 0x11, 0x15, 0x15, 0x15, 0x0a }, { 'X', 0x11, 0x11, 0x0a, 0x04, 0x0a, 0x11, 0x11 },
	{ 'Y', 0x11, 0x11, 0x0a, 0x04, 0x04, 0x04, 0x04 }, { 'Z', 0x1f, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1f },
	{ '0', 0x0e, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0e }, { '1', 0x04, 0x0c, 0x04, 0x04, 0x04, 0x04, 0x0e },
	{ '2', 0x0e, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1f }, { '3', 0x1f, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0e },
	{ '4', 0x02, 0x06, 0x0a, 0x12, 0x1f, 0x02, 0x02 }, { '5', 0x1f, 0x10, 0x1e, 0x01, 0x01, 0x11, 0x0e },
	{ '6', 0x06, 0x08, 0x10, 0x1e, 0x11, 0x11, 0x0e }, { '7', 0x1f, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08 },
	{ '8', 0x0e, 0x11, 0x11, 0x0e, 0x11, 0x11, 0x0e }, { '9', 0x0e, 0x11, 0x11, 0x0f, 0x01, 0x02, 0x0c },
	{ ':', 0x00, 0x0c, 0x0c, 0x00, 0x0c, 0x0c, 0x00 }, { '-', 0x00, 0x00, 0x00, 0x1f, 0x00, 0x00, 0x00 },
	{ '_', 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1f },
};
static GX2Texture osd_tex;
static GX2RBuffer osd_pos_buf, osd_uv_buf;
static char osd_text[OSD_W / 6 + 1];
static OSMutex osd_lock;	/* osd_text and osd_req */
__attribute__((constructor)) static void osd_lock_init(void)
{
	OSInitMutex(&osd_lock);	/* before main: present_osd may come from any thread, before present_init */
}
static volatile unsigned osd_req, osd_done;	/* requests from the emulation thread, served on the GX2 thread */
static OSTime osd_until;
static int osd_ok;

/* the box: top left of the 4:3 picture, the texture at 3x on the TV, cut to the text's width (w texels) */
static void osd_set_width(unsigned w)
{
	float x1 = -0.72f + 1.20f * w / OSD_W, u1 = (float)w / OSD_W;
	float pos[] = { -0.72f, 0.80f, x1, 0.80f, x1, 0.93f, -0.72f, 0.93f };
	float uv[] = { 0.0f, 1.0f, u1, 1.0f, u1, 0.0f, 0.0f, 0.0f };
	memcpy(GX2RLockBufferEx(&osd_pos_buf, 0), pos, sizeof(pos));
	GX2RUnlockBufferEx(&osd_pos_buf, 0);
	memcpy(GX2RLockBufferEx(&osd_uv_buf, 0), uv, sizeof(uv));
	GX2RUnlockBufferEx(&osd_uv_buf, 0);
}

void osd_init(void)
{
	memset(&osd_tex, 0, sizeof(osd_tex));
	osd_tex.surface.width = OSD_W;
	osd_tex.surface.height = OSD_H;
	osd_tex.surface.depth = 1;
	osd_tex.surface.mipLevels = 1;
	osd_tex.surface.dim = GX2_SURFACE_DIM_TEXTURE_2D;
	osd_tex.surface.format = GX2_SURFACE_FORMAT_UNORM_R5_G6_B5;
	osd_tex.surface.tileMode = GX2_TILE_MODE_LINEAR_ALIGNED;
	osd_tex.surface.use = GX2_SURFACE_USE_TEXTURE;
	osd_tex.viewNumSlices = 1;
	osd_tex.viewNumMips = 1;
	osd_tex.compMap = 0x02010005;
	GX2CalcSurfaceSizeAndAlignment(&osd_tex.surface);
	GX2InitTextureRegs(&osd_tex);
	osd_tex.surface.image = MEMAllocFromDefaultHeapEx(osd_tex.surface.imageSize, osd_tex.surface.alignment);
	if (!osd_tex.surface.image)
		return;
	osd_pos_buf.flags = osd_uv_buf.flags = GX2R_RESOURCE_BIND_VERTEX_BUFFER | GX2R_RESOURCE_USAGE_CPU_READ |
					       GX2R_RESOURCE_USAGE_CPU_WRITE | GX2R_RESOURCE_USAGE_GPU_READ;
	osd_pos_buf.elemSize = osd_uv_buf.elemSize = 8;
	osd_pos_buf.elemCount = osd_uv_buf.elemCount = 4;
	if (!GX2RCreateBuffer(&osd_pos_buf) || !GX2RCreateBuffer(&osd_uv_buf))
		return;
	osd_set_width(OSD_W);
	osd_ok = 1;
}

/* GX2 thread: render a requested line into the texture */
void osd_serve(void)
{
	uint16_t *img = osd_tex.surface.image;
	unsigned pitch = osd_tex.surface.pitch, x, y, i, k, n;
	char text[sizeof(osd_text)];
	if (!osd_ok || osd_done == osd_req)
		return;
	OSLockMutex(&osd_lock);
	osd_done = osd_req;
	memcpy(text, osd_text, sizeof(text));
	OSUnlockMutex(&osd_lock);
	memset(img, 0, osd_tex.surface.imageSize);	/* black box */
	n = strlen(text);
	for (i = 0; i < n; i++)
		for (k = 0; k < sizeof(osd_font) / sizeof(osd_font[0]); k++)
			if (osd_font[k][0] == (uint8_t)text[i]) {
				for (y = 0; y < 7; y++)
					for (x = 0; x < 5; x++)
						if (osd_font[k][1 + y] & (0x10 >> x))
							img[(y + 4) * pitch + 2 + i * 6 + x] = 0xffff;
				break;
			}
	GX2Invalidate(GX2_INVALIDATE_MODE_CPU_TEXTURE, img, osd_tex.surface.imageSize);
	osd_set_width(n && 4 + n * 6 < OSD_W ? 4 + n * 6 : OSD_W);
	osd_until = OSGetSystemTime() + OSSecondsToTicks(OSD_SECS);
}

/* show one line (upper case, digits, : - _) on the TV and GamePad for OSD_SECS; any thread */
void present_osd(const char *text)
{
	OSLockMutex(&osd_lock);
	snprintf(osd_text, sizeof(osd_text), "%s", text);
	osd_req++;
	OSUnlockMutex(&osd_lock);
	present_redraw();
}

/* ---- menu overlay (present_ui_show): a PRESENT_UI_W x PRESENT_UI_H RGBA picture over the whole screen, alpha
 * blended over the game. The caller's buffer is copied into a staging buffer at once; the GX2 thread moves it into
 * the texture before its next draw. ---- */
static GX2Texture ui_tex;
static GX2RBuffer ui_pos_buf, ui_uv_buf;
static uint32_t *ui_stage;
static OSMutex ui_lock;
static volatile unsigned ui_req, ui_done;
static volatile int ui_on;
static int ui_ok;

void ui_init(void)
{
	static const float pos[] = { -1.0f, -1.0f, 1.0f, -1.0f, 1.0f, 1.0f, -1.0f, 1.0f };
	static const float uv[] = { 0.0f, 1.0f, 1.0f, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f };
	OSInitMutex(&ui_lock);
	memset(&ui_tex, 0, sizeof(ui_tex));
	ui_tex.surface.width = PRESENT_UI_W;
	ui_tex.surface.height = PRESENT_UI_H;
	ui_tex.surface.depth = 1;
	ui_tex.surface.mipLevels = 1;
	ui_tex.surface.dim = GX2_SURFACE_DIM_TEXTURE_2D;
	ui_tex.surface.format = GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8;
	ui_tex.surface.tileMode = GX2_TILE_MODE_LINEAR_ALIGNED;
	ui_tex.surface.use = GX2_SURFACE_USE_TEXTURE;
	ui_tex.viewNumSlices = 1;
	ui_tex.viewNumMips = 1;
	ui_tex.compMap = 0x00010203;
	GX2CalcSurfaceSizeAndAlignment(&ui_tex.surface);
	GX2InitTextureRegs(&ui_tex);
	ui_tex.surface.image = MEMAllocFromDefaultHeapEx(ui_tex.surface.imageSize, ui_tex.surface.alignment);
	ui_stage = MEMAllocFromDefaultHeapEx(PRESENT_UI_W * PRESENT_UI_H * 4, 64);
	if (!ui_tex.surface.image || !ui_stage)
		return;
	ui_pos_buf.flags = ui_uv_buf.flags = GX2R_RESOURCE_BIND_VERTEX_BUFFER | GX2R_RESOURCE_USAGE_CPU_READ |
					     GX2R_RESOURCE_USAGE_CPU_WRITE | GX2R_RESOURCE_USAGE_GPU_READ;
	ui_pos_buf.elemSize = ui_uv_buf.elemSize = 8;
	ui_pos_buf.elemCount = ui_uv_buf.elemCount = 4;
	if (!GX2RCreateBuffer(&ui_pos_buf) || !GX2RCreateBuffer(&ui_uv_buf))
		return;
	memcpy(GX2RLockBufferEx(&ui_pos_buf, 0), pos, sizeof(pos));
	GX2RUnlockBufferEx(&ui_pos_buf, 0);
	memcpy(GX2RLockBufferEx(&ui_uv_buf, 0), uv, sizeof(uv));
	GX2RUnlockBufferEx(&ui_uv_buf, 0);
	ui_ok = 1;
}

/* GX2 thread: take a new overlay picture */
void ui_serve(void)
{
	unsigned y, pitch = ui_tex.surface.pitch;
	if (!ui_ok || ui_done == ui_req)
		return;
	OSLockMutex(&ui_lock);
	ui_done = ui_req;
	for (y = 0; y < PRESENT_UI_H; y++)
		memcpy((uint32_t *)ui_tex.surface.image + y * pitch, ui_stage + y * PRESENT_UI_W, PRESENT_UI_W * 4);
	OSUnlockMutex(&ui_lock);
	GX2Invalidate(GX2_INVALIDATE_MODE_CPU_TEXTURE, ui_tex.surface.image, ui_tex.surface.imageSize);
}

void present_ui_show(const uint32_t *rgba)
{
	if (!ui_ok)
		return;
	if (rgba) {
		OSLockMutex(&ui_lock);
		memcpy(ui_stage, rgba, PRESENT_UI_W * PRESENT_UI_H * 4);
		ui_req++;
		OSUnlockMutex(&ui_lock);
	}
	ui_on = rgba != NULL;
	present_redraw();
}

/* ---- cursors (present_cursor): small crosshairs over the picture, one colour each (light gun aim). Positions are
 * picture coordinates; the GX2 thread moves the quads after its swap wait, when the GPU is done with them. ---- */
#define CUR_TEX 16
#define CUR_HALF_X 0.022f	/* half size on screen, NDC: about 28 x 28 pixels on a 1280 x 720 TV */
#define CUR_HALF_Y 0.039f
static GX2Texture cur_tex[PRESENT_CURSORS];
static GX2RBuffer cur_pos_buf[PRESENT_CURSORS], cur_uv_buf;
static volatile float cur_x[PRESENT_CURSORS], cur_y[PRESENT_CURSORS];
static volatile int cur_on[PRESENT_CURSORS];
static int cur_shown[PRESENT_CURSORS];	/* GX2 thread: cur_on as of cursor_serve, whose quads are written */
static int cur_ok;

void cursor_init(void)
{
	static const float uv[] = { 0.0f, 1.0f, 1.0f, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f };
	static const uint32_t colour[PRESENT_CURSORS] = { 0xff3030ff, 0x30a0ffff };	/* gun 1 red, gun 2 blue */
	int i, x, y;
	cur_uv_buf.flags = GX2R_RESOURCE_BIND_VERTEX_BUFFER | GX2R_RESOURCE_USAGE_CPU_READ | GX2R_RESOURCE_USAGE_CPU_WRITE |
			   GX2R_RESOURCE_USAGE_GPU_READ;
	cur_uv_buf.elemSize = 8;
	cur_uv_buf.elemCount = 4;
	if (!GX2RCreateBuffer(&cur_uv_buf))
		return;	/* no cursors */
	memcpy(GX2RLockBufferEx(&cur_uv_buf, 0), uv, sizeof(uv));
	GX2RUnlockBufferEx(&cur_uv_buf, 0);
	for (i = 0; i < PRESENT_CURSORS; i++) {
		GX2Texture *t = &cur_tex[i];
		uint32_t *img;
		memset(t, 0, sizeof(*t));
		t->surface.width = t->surface.height = CUR_TEX;
		t->surface.depth = 1;
		t->surface.mipLevels = 1;
		t->surface.dim = GX2_SURFACE_DIM_TEXTURE_2D;
		t->surface.format = GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8;
		t->surface.tileMode = GX2_TILE_MODE_LINEAR_ALIGNED;
		t->surface.use = GX2_SURFACE_USE_TEXTURE;
		t->viewNumSlices = 1;
		t->viewNumMips = 1;
		t->compMap = 0x00010203;
		GX2CalcSurfaceSizeAndAlignment(&t->surface);
		GX2InitTextureRegs(t);
		img = t->surface.image = MEMAllocFromDefaultHeapEx(t->surface.imageSize, t->surface.alignment);
		if (!img)
			return;
		/* a cross with a gap in the middle, coloured, with a black outline so it shows on light and dark scenes */
		memset(img, 0, t->surface.imageSize);
		for (y = 0; y < CUR_TEX; y++)
			for (x = 0; x < CUR_TEX; x++) {
				int on_v = (x == 7 || x == 8) && (y < 6 || y > 9), on_h = (y == 7 || y == 8) && (x < 6 || x > 9);
				int near_v = x >= 6 && x <= 9 && (y < 7 || y > 8), near_h = y >= 6 && y <= 9 && (x < 7 || x > 8);
				if (on_v || on_h)
					img[y * t->surface.pitch + x] = colour[i];
				else if (near_v || near_h)
					img[y * t->surface.pitch + x] = 0x000000c0;
			}
		GX2Invalidate(GX2_INVALIDATE_MODE_CPU_TEXTURE, img, t->surface.imageSize);
		cur_pos_buf[i].flags = cur_uv_buf.flags;
		cur_pos_buf[i].elemSize = 8;
		cur_pos_buf[i].elemCount = 4;
		if (!GX2RCreateBuffer(&cur_pos_buf[i]))
			return;
	}
	cur_ok = 1;
}

void present_cursor(int i, int on, float x, float y)
{
	if (i < 0 || i >= PRESENT_CURSORS)
		return;
	if (on == cur_on[i] && (!on || (x == cur_x[i] && y == cur_y[i])))
		return;
	cur_x[i] = x;
	cur_y[i] = y;
	cur_on[i] = on;
	present_redraw();
}

/* GX2 thread, after the swap wait: the quads at the current positions (the picture spans x -0.75..0.75 in NDC) */
void cursor_serve(void)
{
	int i;
	if (!cur_ok)
		return;
	for (i = 0; i < PRESENT_CURSORS; i++) {
		float cx = cur_x[i] * 0.75f, cy = -cur_y[i];
		float pos[] = { cx - CUR_HALF_X, cy - CUR_HALF_Y, cx + CUR_HALF_X, cy - CUR_HALF_Y,
				cx + CUR_HALF_X, cy + CUR_HALF_Y, cx - CUR_HALF_X, cy + CUR_HALF_Y };
		cur_shown[i] = cur_on[i];
		if (!cur_shown[i])
			continue;
		memcpy(GX2RLockBufferEx(&cur_pos_buf[i], 0), pos, sizeof(pos));
		GX2RUnlockBufferEx(&cur_pos_buf[i], 0);
	}
}

/* the on-screen text while it's up, then the crosshairs and the menu overlay alpha blended (draw_tex, GX2 thread) */
void overlay_draw(WHBGfxShaderGroup *blit, GX2Sampler *linear, GX2Sampler *point)
{
	if (osd_ok && osd_until && OSGetSystemTime() < osd_until)
		present_draw_quad(&osd_tex, &osd_pos_buf, &osd_uv_buf, blit, point);
	if ((ui_ok && ui_on) || (cur_ok && (cur_shown[0] || cur_shown[1]))) {
		int i;
		GX2SetColorControl(GX2_LOGIC_OP_COPY, 1, FALSE, TRUE);
		GX2SetBlendControl(GX2_RENDER_TARGET_0, GX2_BLEND_MODE_SRC_ALPHA, GX2_BLEND_MODE_INV_SRC_ALPHA,
				   GX2_BLEND_COMBINE_MODE_ADD, FALSE, GX2_BLEND_MODE_SRC_ALPHA, GX2_BLEND_MODE_INV_SRC_ALPHA,
				   GX2_BLEND_COMBINE_MODE_ADD);
		for (i = 0; cur_ok && !ui_on && i < PRESENT_CURSORS; i++)	/* no aim while a menu is up */
			if (cur_shown[i])
				present_draw_quad(&cur_tex[i], &cur_pos_buf[i], &cur_uv_buf, blit, point);
		if (ui_ok && ui_on)
			present_draw_quad(&ui_tex, &ui_pos_buf, &ui_uv_buf, blit, linear);
		GX2SetColorControl(GX2_LOGIC_OP_COPY, 0, FALSE, TRUE);
	}
}

/* the GX2 thread: the text's time is up (it needs a redraw to come off), and the redraw that takes it off */
int osd_expired(void)
{
	return osd_until && OSGetSystemTime() >= osd_until;
}

void osd_off(void)
{
	osd_until = 0;
}
#endif
