/*
 * unai split rendering (Wii U port): the two-instance hazard tracking used by renderer_do_cmd_list.
 * Included by gpulib_if.cpp (so also by gpulib_if_b.cpp, the second instance); not a public header.
 */
/* ---- split rendering (gpu_async split mode, two instances of this file) ----
 * Each instance draws every command but only its own lines (inn.split_phase). Destination reads (blending, mask)
 * are on its own lines, so the only cross-instance hazard is a textured command reading VRAM the other instance
 * may not have drawn yet: anything drawn since the last barrier (the union of the drawing areas used, plus
 * fills). Such a command stops the list (last_cmd SPLIT_HAZARD); the GPU threads meet there and call
 * renderer_split_sync(1), which lets the command through. Both instances see the same commands, so they stop at
 * the same places. */
#define SPLIT_HAZARD 0x100
static int split_cleared;
/* since the last meeting of the instances: what was drawn (D) and what was read as texture (R). A read of D is a
 * read-after-write hazard (the other instance may not have drawn it yet), a write into R a write-after-read one
 * (the other may not have read it yet). Rects are [x0,x1) x [y0,y1); empty when x1 <= x0. */
struct srect { s32 x0, y0, x1, y1; };
/* a few rects, not one bounding box: textures, CLUT rows and the frame buffer sit in different corners of VRAM,
 * and one box around them all would cover the frame buffer (Tekken 3: a meeting every few commands) */
#define SSET_N 8
struct sset { int n; struct srect r[SSET_N]; };
static struct sset sD, sR;

static inline void sr_add(struct sset &s, s32 x0, s32 y0, s32 x1, s32 y1)
{
  int i, best = 0;
  s32 best_cost = 0x7fffffff;
  if (x1 > 1024 || y1 > 512)	/* wraps: the whole of VRAM */
    x0 = 0, y0 = 0, x1 = 1024, y1 = 512;
  if (x1 <= x0 || y1 <= y0)
    return;
  for (i = 0; i < s.n; i++) {
    struct srect &r = s.r[i];
    if (x0 >= r.x0 && y0 >= r.y0 && x1 <= r.x1 && y1 <= r.y1)
      return;	/* already covered */
  }
  if (s.n < SSET_N) {
    struct srect &r = s.r[s.n++];
    r.x0 = x0; r.y0 = y0; r.x1 = x1; r.y1 = y1;
    return;
  }
  for (i = 0; i < s.n; i++) {	/* full: grow the rect that grows least */
    const struct srect &r = s.r[i];
    s32 bx0 = x0 < r.x0 ? x0 : r.x0, by0 = y0 < r.y0 ? y0 : r.y0;
    s32 bx1 = x1 > r.x1 ? x1 : r.x1, by1 = y1 > r.y1 ? y1 : r.y1;
    s32 cost = (bx1 - bx0) * (by1 - by0) - (r.x1 - r.x0) * (r.y1 - r.y0);
    if (cost < best_cost) {
      best_cost = cost;
      best = i;
    }
  }
  {
    struct srect &r = s.r[best];
    if (x0 < r.x0) r.x0 = x0;
    if (y0 < r.y0) r.y0 = y0;
    if (x1 > r.x1) r.x1 = x1;
    if (y1 > r.y1) r.y1 = y1;
  }
}

static inline int sr_hit(const struct sset &s, s32 x0, s32 y0, s32 x1, s32 y1)
{
  int i;
  if (x1 > 1024 || y1 > 512)
    x0 = 0, y0 = 0, x1 = 1024, y1 = 512;
  if (x1 <= x0 || y1 <= y0)
    return 0;
  for (i = 0; i < s.n; i++) {
    const struct srect &r = s.r[i];
    if (x0 < r.x1 && r.x0 < x1 && y0 < r.y1 && r.y0 < y1)
      return 1;
  }
  return 0;
}

static inline int sr_overlap(const struct srect &a, const struct srect &b)
{
  return a.x1 > a.x0 && b.x1 > b.x0 && a.x0 < b.x1 && b.x0 < a.x1 && a.y0 < b.y1 && b.y0 < a.y1;
}

/* one command drawn by a single instance (see the solo case in renderer_do_cmd_list): instance A (phase 0) draws
 * every line, instance B (phase 1) an empty drawing area, so its state changes (texture page) still happen */
static int split_solo;
static u16 split_solo_area[4];
static void split_solo_begin(void)
{
  split_solo = 1;
  if (gpu_unai.inn.split_phase == 0) {
    gpu_unai.inn.split_li = 0;
    gpu_unai.inn.ilace_mask = 0;
  } else {
    memcpy(split_solo_area, gpu_unai.DrawingArea, sizeof(split_solo_area));
    gpu_unai.DrawingArea[2] = gpu_unai.DrawingArea[0];
    gpu_unai.DrawingArea[3] = gpu_unai.DrawingArea[1];
  }
}
static void split_solo_end(void)
{
  split_solo = 0;
  if (gpu_unai.inn.split_phase == 0) {
    gpu_unai.inn.split_li = 1;
    gpu_unai.inn.ilace_mask = 1;
  } else
    memcpy(gpu_unai.DrawingArea, split_solo_area, sizeof(split_solo_area));
}

/* what a drawing command writes (d: its bounding box in the drawing area) and, if textured, reads (t: the part of
 * the texture page its UVs cover, c: its CLUT). Coarser when unsure: the whole drawing area, the whole page. */
static int split_prim_rects(u32 cmd, const le32_t *list, struct srect *d, struct srect *t, struct srect *c)
{
  static const u8 xy3f[] = { 1, 2, 3 }, xy4f[] = { 1, 2, 3, 4 }, xy3ft[] = { 1, 3, 5 }, xy4ft[] = { 1, 3, 5, 7 };
  static const u8 xy3gt[] = { 1, 4, 7 }, xy4gt[] = { 1, 4, 7, 10 }, uv3ft[] = { 2, 4, 6 }, uv4ft[] = { 2, 4, 6, 8 };
  static const u8 uv3gt[] = { 2, 5, 8 }, uv4gt[] = { 2, 5, 8, 11 }, xyl[] = { 1, 2 }, xylg[] = { 1, 3 };
  const u16 *da = gpu_unai.DrawingArea;
  const u8 *xy = NULL, *uv = NULL;
  int n = 0, tex = 0, i;
  s32 x0 = 0, y0 = 0, x1 = 0, y1 = 0;
  u32 tp = gpu_unai.GPU_GP1, clut = 0;

  d->x0 = da[0]; d->y0 = da[1]; d->x1 = da[2]; d->y1 = da[3];
  switch (cmd & 0xfc) {
    case 0x20: xy = xy3f; n = 3; break;
    case 0x24: xy = xy3ft; uv = uv3ft; n = 3; tex = 1; tp = le32_to_u32(list[4]) >> 16; break;
    case 0x28: xy = xy4f; n = 4; break;
    case 0x2c: xy = xy4ft; uv = uv4ft; n = 4; tex = 1; tp = le32_to_u32(list[4]) >> 16; break;
    case 0x30: xy = xy3ft; n = 3; break;
    case 0x34: xy = xy3gt; uv = uv3gt; n = 3; tex = 1; tp = le32_to_u32(list[5]) >> 16; break;
    case 0x38: xy = xy4ft; n = 4; break;
    case 0x3c: xy = xy4gt; uv = uv4gt; n = 4; tex = 1; tp = le32_to_u32(list[5]) >> 16; break;
    case 0x40: xy = xyl; n = 2; break;
    case 0x50: xy = xylg; n = 2; break;
    case 0x60: case 0x64: case 0x68: case 0x6c: case 0x70: case 0x74: case 0x78: case 0x7c: {
      u32 p = le32_to_u32(list[1]), wh;
      s32 w, h;
      tex = (cmd & 4) != 0;
      switch (cmd & 0x18) {
        case 0x00: wh = le32_to_u32(list[tex ? 3 : 2]); w = wh & 0x3ff; h = (wh >> 16) & 0x1ff; break;
        case 0x08: w = h = 1; break;
        case 0x10: w = h = 8; break;
        default:   w = h = 16; break;
      }
      x0 = GPU_EXPANDSIGN((s16)(p & 0xffff) + gpu_unai.DrawingOffset[0]);
      y0 = GPU_EXPANDSIGN((s16)(p >> 16) + gpu_unai.DrawingOffset[1]);
      if (x0 > d->x0) d->x0 = x0;
      if (y0 > d->y0) d->y0 = y0;
      if (x0 + w < d->x1) d->x1 = x0 + w;
      if (y0 + h < d->y1) d->y1 = y0 + h;
      if (tex) {
        u32 u = le32_to_u32(list[2]) & 0xff, v = (le32_to_u32(list[2]) >> 8) & 0xff;
        s32 tx = (tp & 0xf) * 64, ty = (tp & 0x10) * 16, mode = (tp >> 7) & 3, sh = mode == 0 ? 2 : mode == 1;
        /* lowest texel read: a flipped rectangle walks down from (u | 1) / v (gpuDrawS) */
        s32 tu = (gpu_unai.inn.spr_flip & 1) ? (s32)(u | 1) - w + 1 : (s32)u;
        s32 tv = (gpu_unai.inn.spr_flip & 2) ? (s32)v - h + 1 : (s32)v;
        clut = le32_to_u32(list[2]) >> 16;
        if ((gpu_unai.TextureWindowCur & 0xfffff) || tu < 0 || tv < 0 || tu + w > 256 || tv + h > 256) {
          t->x0 = tx; t->y0 = ty; t->x1 = tx + (256 >> sh); t->y1 = ty + 256;
        } else {
          t->x0 = tx + (tu >> sh); t->x1 = tx + ((u32)(tu + w - 1) >> sh) + 1;
          t->y0 = ty + tv; t->y1 = ty + tv + h;
        }
        goto clut_rect;
      }
      return 0;
    }
    default:
      return 0;	/* polylines: the whole drawing area */
  }
  for (i = 0; i < n; i++) {
    u32 p = le32_to_u32(list[xy[i]]);
    s32 vx = GPU_EXPANDSIGN((s16)(p & 0xffff)) + gpu_unai.DrawingOffset[0];
    s32 vy = GPU_EXPANDSIGN((s16)(p >> 16)) + gpu_unai.DrawingOffset[1];
    if (!i || vx < x0) x0 = vx;
    if (!i || vy < y0) y0 = vy;
    if (!i || vx > x1) x1 = vx;
    if (!i || vy > y1) y1 = vy;
  }
  /* inclusive ends plus a pixel of margin; clipped to the drawing area (what the rasterizer clips to) */
  if (x0 - 1 > d->x0) d->x0 = x0 - 1;
  if (y0 - 1 > d->y0) d->y0 = y0 - 1;
  if (x1 + 2 < d->x1) d->x1 = x1 + 2;
  if (y1 + 2 < d->y1) d->y1 = y1 + 2;
  if (!tex)
    return 0;
  {
    s32 tx = (tp & 0xf) * 64, ty = (tp & 0x10) * 16, mode = (tp >> 7) & 3, sh = mode == 0 ? 2 : mode == 1;
    u32 umin = 255, umax = 0, vmin = 255, vmax = 0;
    clut = le32_to_u32(list[2]) >> 16;
    for (i = 0; i < n; i++) {
      u32 q = le32_to_u32(list[uv[i]]), u = q & 0xff, v = (q >> 8) & 0xff;
      if (u < umin) umin = u;
      if (u > umax) umax = u;
      if (v < vmin) vmin = v;
      if (v > vmax) vmax = v;
    }
    if (gpu_unai.TextureWindowCur & 0xfffff) {
      umin = vmin = 0;
      umax = vmax = 255;
    }
    t->x0 = tx + (umin >> sh); t->x1 = tx + (umax >> sh) + 1;
    t->y0 = ty + vmin; t->y1 = ty + vmax + 1;
  }
clut_rect:
  {
    s32 mode = (tp >> 7) & 3;
    c->x0 = c->y0 = c->x1 = c->y1 = 0;
    if (mode < 2) {
      c->x0 = (clut & 0x3f) * 16; c->y0 = (clut >> 6) & 0x1ff;
      c->x1 = c->x0 + (mode ? 256 : 16); c->y1 = c->y0 + 1;
    }
  }
  return 1;
}

/* on: draw only lines with (y & 1) == phase. Needs ilace_mask 0 otherwise (no downscale, no ilace_force). */
extern "C" void renderer_split_setup(int on, int phase)
{
  split_on = on;
  gpu_unai.inn.split_phase = on ? phase : 0;
  gpu_unai.inn.split_li = on;
  gpu_unai.inn.ilace_mask = on ? 1 : gpu_unai.config.ilace_force;
  sD.n = sR.n = 0;
  split_cleared = 0;
}

/* split needs every line drawn by the C renderer: not the old renderer, not ilace_force, not the ARM fill and
 * sprite asm (none of them skip the other instance's lines) */
extern "C" int renderer_split_ok(void)
{
#ifdef __arm__
  return 0;
#else
  return !IS_OLD_RENDERER() && !gpu_unai.config.ilace_force;
#endif
}

/* the instances met: nothing drawn or read is outstanding; hazard: let the stopped command through */
extern "C" void renderer_split_sync(int hazard)
{
  sD.n = sR.n = 0;
  split_cleared = hazard;
}

/* gpulib's own VRAM operations (uploads, VRAM copies), split by rows like drawing: read rect s (w 0: none), write
 * rect d. check: 1 = the instances must meet first (consumes the pass a meeting gave); note: record them. */
extern "C" int renderer_split_check(int sx, int sy, int sw, int sh, int dx, int dy, int dw, int dh)
{
  if (split_cleared) {
    split_cleared = 0;
    return 0;
  }
  return (sw && sr_hit(sD, sx, sy, sx + sw, sy + sh)) || sr_hit(sR, dx, dy, dx + dw, dy + dh);
}

extern "C" void renderer_split_note(int sx, int sy, int sw, int sh, int dx, int dy, int dw, int dh)
{
  if (sw)
    sr_add(sR, sx, sy, sx + sw, sy + sh);
  sr_add(sD, dx, dy, dx + dw, dy + dh);
}
