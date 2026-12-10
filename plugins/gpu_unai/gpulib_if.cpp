/***************************************************************************
*   Copyright (C) 2010 PCSX4ALL Team                                      *
*   Copyright (C) 2010 Unai                                               *
*   Copyright (C) 2011 notaz                                              *
*   Copyright (C) 2016 Senquack (dansilsby <AT> gmail <DOT> com)          *
*                                                                         *
*   This program is free software; you can redistribute it and/or modify  *
*   it under the terms of the GNU General Public License as published by  *
*   the Free Software Foundation; either version 2 of the License, or     *
*   (at your option) any later version.                                   *
*                                                                         *
*   This program is distributed in the hope that it will be useful,       *
*   but WITHOUT ANY WARRANTY; without even the implied warranty of        *
*   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the         *
*   GNU General Public License for more details.                          *
*                                                                         *
*   You should have received a copy of the GNU General Public License     *
*   along with this program; if not, write to the                         *
*   Free Software Foundation, Inc.,                                       *
*   51 Franklin Street, Fifth Floor, Boston, MA 02111-1307 USA.           *
***************************************************************************/

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "arm_features.h"
#include "../gpulib/gpu.h"
#include "old/if.h"

//#include "port.h"
#include "gpu_unai.h"

// GPU fixed point math
#include "gpu_fixedpoint.h"

// Inner loop driver instantiation file
#include "gpu_inner.h"

// GPU internal image drawing functions
#include "gpu_raster_image.h"

// GPU internal line drawing functions
#include "gpu_raster_line.h"

// GPU internal polygon drawing functions
#include "gpu_raster_polygon.h"

// GPU internal sprite drawing functions
#include "gpu_raster_sprite.h"

// GPU command buffer execution/store
#include "gpu_command.h"

/////////////////////////////////////////////////////////////////////////////

#ifndef GPU_UNAI_NO_OLD
#define IS_OLD_RENDERER() gpu_unai.config.old_renderer
#else
#define IS_OLD_RENDERER() false
#endif

static int split_on;	/* split rendering: see renderer_split_setup */

int renderer_init(void)
{
  memset((void*)&gpu_unai, 0, sizeof(gpu_unai));
  gpu_unai.vram = (le16_t *)gpu.vram;

  // Original standalone gpu_unai initialized TextureWindow[]. I added the
  //  same behavior here, since it seems unsafe to leave [2],[3] unset when
  //  using HLE and Rearmed gpu_neon sets this similarly on init. -senquack
  gpu_unai.TextureWindow[0] = 0;
  gpu_unai.TextureWindow[1] = 0;
  gpu_unai.TextureWindow[2] = 255;
  gpu_unai.TextureWindow[3] = 255;
  //senquack - new vars must be updated whenever texture window is changed:
  //           (used for polygon-drawing in gpu_inner.h, gpu_raster_polygon.h)
  gpu_unai.inn.mask_v00u =
    ((u32)gpu_unai.TextureWindow[3] << 24) | gpu_unai.TextureWindow[2];

  // Configuration options
  gpu_unai.config = gpu_unai_config_ext;
  //senquack - disabled, not sure this is needed and would require modifying
  // sprite-span functions, perhaps unnecessarily. No Abe Oddysey hack was
  // present in latest PCSX4ALL sources we were using.
  //gpu_unai.config.enableAbbeyHack = gpu_unai_config_ext.abe_hack;
  gpu_unai.inn.ilace_mask = gpu_unai.config.ilace_force;

#if defined(GPU_UNAI_USE_INT_DIV_MULTINV) || (!defined(GPU_UNAI_NO_OLD) && !defined(GPU_UNAI_USE_FLOATMATH))
  // s_invTable
  for(int i=1;i<=(1<<TABLE_BITS);++i)
  {
    double v = 1.0 / double(i);
#ifdef GPU_TABLE_10_BITS
    v *= double(0xffffffff>>1);
#else
    v *= double(0x80000000);
#endif
    s_invTable[i-1]=s32(v);
  }
#endif

  SetupLightLUT();
  SetupDitheringConstants();

  return 0;
}

void renderer_finish(void)
{
}

void renderer_notify_screen_change(const struct psx_gpu_screen *screen)
{
  gpu_unai.inn.ilace_mask = gpu_unai.config.ilace_force;

  if (gpu.state.downscale_enable)
  {
    gpu_unai.inn.ilace_mask |= !!(gpu.status & PSX_GPU_STATUS_INTERLACE);
  }
  if (split_on)
    gpu_unai.inn.ilace_mask = 1;	/* split rendering: the phase picks the lines */

  /*
  printf("res change hres: %d   vres: %d   depth: %d   ilace_mask: %d\n",
      gpu.screen.hres, gpu.screen.vres, (gpu.status & PSX_GPU_STATUS_RGB24) ? 24 : 15,
      gpu_unai.ilace_mask);
  */
}

#ifdef USE_GPULIB
// Handles GP0 draw settings commands 0xE1...0xE6
static void gpuGP0Cmd_0xEx(gpu_unai_t &gpu_unai, u32 cmd_word)
{
  // Assume incoming GP0 command is 0xE1..0xE6, convert to 1..6
  u8 num = (cmd_word >> 24) & 7;
  switch (num) {
    case 1: {
      // GP0(E1h) - Draw Mode setting (aka "Texpage")
      u32 cur_texpage = gpu_unai.GPU_GP1 & 0x7FF;
      u32 new_texpage = cmd_word & 0x7FF;
      if (cur_texpage != new_texpage) {
        gpu_unai.GPU_GP1 = (gpu_unai.GPU_GP1 & ~0x7FF) | new_texpage;
        gpuSetTexture(gpu_unai.GPU_GP1);
      }
      gpu_unai.inn.spr_flip = (cmd_word >> 12) & 3;
    } break;

    case 2: {
      // GP0(E2h) - Texture Window setting
      if (cmd_word != gpu_unai.TextureWindowCur) {
        static const u8 TextureMask[32] = {
          255, 7, 15, 7, 31, 7, 15, 7, 63, 7, 15, 7, 31, 7, 15, 7,
          127, 7, 15, 7, 31, 7, 15, 7, 63, 7, 15, 7, 31, 7, 15, 7
        };
        gpu_unai.TextureWindowCur = cmd_word;
        gpu_unai.TextureWindow[0] = ((cmd_word >> 10) & 0x1F) << 3;
        gpu_unai.TextureWindow[1] = ((cmd_word >> 15) & 0x1F) << 3;
        gpu_unai.TextureWindow[2] = TextureMask[(cmd_word >> 0) & 0x1F];
        gpu_unai.TextureWindow[3] = TextureMask[(cmd_word >> 5) & 0x1F];
        gpu_unai.TextureWindow[0] &= ~gpu_unai.TextureWindow[2];
        gpu_unai.TextureWindow[1] &= ~gpu_unai.TextureWindow[3];

        // Inner loop vars must be updated whenever texture window is changed:
        gpu_unai.inn.mask_v00u =
          ((u32)gpu_unai.TextureWindow[3] << 24) | gpu_unai.TextureWindow[2];

        gpuSetTexture(gpu_unai.GPU_GP1);
      }
    } break;

    case 3: {
      // GP0(E3h) - Set Drawing Area top left (X1,Y1)
      gpu_unai.DrawingArea[0] = cmd_word         & 0x3FF;
      gpu_unai.DrawingArea[1] = (cmd_word >> 10) & 0x3FF;
    } break;

    case 4: {
      // GP0(E4h) - Set Drawing Area bottom right (X2,Y2)
      gpu_unai.DrawingArea[2] = (cmd_word         & 0x3FF) + 1;
      gpu_unai.DrawingArea[3] = ((cmd_word >> 10) & 0x3FF) + 1;
    } break;

    case 5: {
      // GP0(E5h) - Set Drawing Offset (X,Y)
      gpu_unai.DrawingOffset[0] = GPU_EXPANDSIGN(cmd_word);
      gpu_unai.DrawingOffset[1] = GPU_EXPANDSIGN(cmd_word >> 11);
    } break;

    case 6: {
      // GP0(E6h) - Mask Bit Setting
      gpu_unai.Masking  = (cmd_word & 0x2) <<  1;
      gpu_unai.PixelMSB = (cmd_word & 0x1) <<  8;
    } break;
  }
}
#endif

#include "../gpulib/gpu_timing.h"

// Strip lower 3 bits of each color and determine if lighting should be used:
static inline bool need_lighting(u32 rgb_raw)
{
  return (rgb_raw & HTOLE32(0xF8F8F8)) != HTOLE32(0x808080);
}

/* poly: a textured quad simplified into sprites; the GP0(E1) texture flip applies to rectangles only */
static inline void textured_sprite(int &cpu_cycles_sum, int &cpu_cycles, bool poly = false)
{
  u32 PRIM = le32_to_u32(gpu_unai.PacketBuffer.U4[0]) >> 24;
  gpuSetCLUT(le32_to_u32(gpu_unai.PacketBuffer.U4[2]) >> 16);
  u32 driver_idx = Blending_Mode | gpu_unai.TEXT_MODE | gpu_unai.Masking | Blending | (gpu_unai.PixelMSB>>1);
  s32 w = 0, h = 0;

  //senquack - Only color 808080h-878787h allows skipping lighting calculation:
  // This fixes Silent Hill running animation on loading screens:
  // (On PSX, color values 0x00-0x7F darken the source texture's color,
  //  0x81-FF lighten textures (ultimately clamped to 0x1F),
  //  0x80 leaves source texture color unchanged, HOWEVER,
  //   gpu_unai uses a simple lighting LUT whereby only the upper
  //   5 bits of an 8-bit color are used, so 0x80-0x87 all behave as
  //   0x80.
  //
  // NOTE: I've changed all textured sprite draw commands here and
  //  elsewhere to use proper behavior, but left poly commands
  //  alone, I don't want to slow rendering down too much. (TODO)
  if (need_lighting(le32_raw(gpu_unai.PacketBuffer.U4[0])))
    driver_idx |= Lighting;
  PS driver = gpuSpriteDrivers[driver_idx];
  PtrUnion packet = { .ptr = (void*)&gpu_unai.PacketBuffer };
  if (poly) {
    u32 flip = gpu_unai.inn.spr_flip;
    gpu_unai.inn.spr_flip = 0;
    gpuDrawS(packet, driver, &w, &h);
    gpu_unai.inn.spr_flip = flip;
  } else
    gpuDrawS(packet, driver, &w, &h);
  gput_sum(cpu_cycles_sum, cpu_cycles, gput_sprite(w, h));
}

extern const unsigned char cmd_lengths[256];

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
int renderer_do_cmd_list(u32 *list_, int list_len, uint32_t *ex_regs,
 int *cycles_sum_out, int *cycles_last, int *last_cmd)
{
  int cpu_cycles_sum = 0, cpu_cycles = *cycles_last;
  u32 cmd = 0, len, i;
  le32_t *list = (le32_t *)list_;
  le32_t *list_start = list;
  le32_t *list_end = list + list_len;

  if (IS_OLD_RENDERER()) {
    return oldunai_do_cmd_list(list_, list_len, ex_regs,
             cycles_sum_out, cycles_last, last_cmd);
  }

  for (; list < list_end; list += 1 + len)
  {
    cmd = le32_to_u32(*list) >> 24;
    len = cmd_lengths[cmd];
    if (list + 1 + len > list_end) {
      cmd = -1;
      break;
    }

    if (split_on) {
      /* stop (SPLIT_HAZARD) before a command that reads what was drawn, or draws where was read, since the
       * instances last met; the meeting resets both rects and lets this command through */
      if (cmd >= 0x20 && cmd < 0x80) {
        struct srect d, t, c;
        int tex = split_prim_rects(cmd, list, &d, &t, &c);
        /* a textured command reading its own destination (a frame buffer effect drawn from the rows below it,
         * MGS's intro) can't be split by lines: each instance would read rows the other is rewriting. It goes solo
         * (split_solo): the instances meet, A draws all the lines in order, B none, and both record its
         * destination as read too, so later work there by B meets A first. */
        int solo = tex && (sr_overlap(t, d) || sr_overlap(c, d));
        if (!split_cleared &&
            (solo || (tex && (sr_hit(sD, t.x0, t.y0, t.x1, t.y1) || sr_hit(sD, c.x0, c.y0, c.x1, c.y1))) ||
             sr_hit(sR, d.x0, d.y0, d.x1, d.y1))) {
          cmd = SPLIT_HAZARD;
          goto breakloop;
        }
        split_cleared = 0;
        sr_add(sD, d.x0, d.y0, d.x1, d.y1);
        if (tex) {
          sr_add(sR, t.x0, t.y0, t.x1, t.y1);
          sr_add(sR, c.x0, c.y0, c.x1, c.y1);
        }
        if (solo) {
          sr_add(sR, d.x0, d.y0, d.x1, d.y1);
          split_solo_begin();
        }
      } else if (cmd == 0x02) {
        u32 xy = le32_to_u32(list[1]), wh = le32_to_u32(list[2]);
        s32 x = xy & 0x3f0, y = (xy >> 16) & 0x1ff;
        s32 x1 = x + (((wh & 0x3ff) + 15) & ~15), y1 = y + ((wh >> 16) & 0x1ff);
        if (!split_cleared && sr_hit(sR, x, y, x1, y1)) {
          cmd = SPLIT_HAZARD;
          goto breakloop;
        }
        split_cleared = 0;
        sr_add(sD, x, y, x1, y1);
      }
    }

    #define PRIM cmd
    gpu_unai.PacketBuffer.U4[0] = list[0];
    for (i = 1; i <= len; i++)
      gpu_unai.PacketBuffer.U4[i] = list[i];

    PtrUnion packet = { .ptr = (void*)&gpu_unai.PacketBuffer };

    switch (cmd)
    {
      case 0x02:
        gpuClearImage(packet);
        gput_sum(cpu_cycles_sum, cpu_cycles,
           gput_fill(le16_to_s16(packet.U2[4]) & 0x3ff, le16_to_s16(packet.U2[5]) & 0x1ff));
        break;

      case 0x20:
      case 0x21:
      case 0x22:
      case 0x23: {          // Monochrome 3-pt poly
        PP driver = gpuPolySpanDrivers[
          Blending_Mode |
          gpu_unai.Masking | Blending | gpu_unai.PixelMSB
        ];
        gpuDrawPolyF(packet, driver, false);
        gput_sum(cpu_cycles_sum, cpu_cycles, gput_poly_base());
      } break;

      case 0x24:
      case 0x25:
      case 0x26:
      case 0x27: {          // Textured 3-pt poly
        gpuSetCLUT   (le32_to_u32(gpu_unai.PacketBuffer.U4[2]) >> 16);
        gpuSetTexture(le32_to_u32(gpu_unai.PacketBuffer.U4[4]) >> 16);

        u32 driver_idx =
          Dithering |
          Blending_Mode | gpu_unai.TEXT_MODE |
          gpu_unai.Masking | Blending | gpu_unai.PixelMSB;

        if (!FastLightingEnabled()) {
          driver_idx |= Lighting;
        } else {
          if (!((gpu_unai.PacketBuffer.U1[0]>0x5F) && (gpu_unai.PacketBuffer.U1[1]>0x5F) && (gpu_unai.PacketBuffer.U1[2]>0x5F)))
            driver_idx |= Lighting;
        }

        PP driver = gpuPolySpanDrivers[driver_idx];
        gpuDrawPolyFT(packet, driver, false);
        gput_sum(cpu_cycles_sum, cpu_cycles, gput_poly_base_t());
      } break;

      case 0x28:
      case 0x29:
      case 0x2A:
      case 0x2B: {          // Monochrome 4-pt poly
        PP driver = gpuPolySpanDrivers[
          Blending_Mode |
          gpu_unai.Masking | Blending | gpu_unai.PixelMSB
        ];
        gpuDrawPolyF(packet, driver, true); // is_quad = true
        gput_sum(cpu_cycles_sum, cpu_cycles, gput_quad_base());
      } break;

      case 0x2C:
      case 0x2D:
      case 0x2E:
      case 0x2F: {          // Textured 4-pt poly
        u32 dithering = Dithering;
        u32 simplified_count;
        gpuSetTexture(le32_to_u32(gpu_unai.PacketBuffer.U4[4]) >> 16);
        if (!dithering &&
            (simplified_count = prim_try_simplify_quad_t(gpu_unai.PacketBuffer.U4,
              gpu_unai.PacketBuffer.U4)))
        {
          for (i = 0;; ) {
            textured_sprite(cpu_cycles_sum, cpu_cycles, true);
            if (++i >= simplified_count)
              break;
            memcpy(&gpu_unai.PacketBuffer.U4[0], &gpu_unai.PacketBuffer.U4[i * 4], 16);
          }
          break;
        }
        gpuSetCLUT(le32_to_u32(gpu_unai.PacketBuffer.U4[2]) >> 16);

        u32 driver_idx =
          dithering |
          Blending_Mode | gpu_unai.TEXT_MODE |
          gpu_unai.Masking | Blending | gpu_unai.PixelMSB;

        if (!FastLightingEnabled()) {
          driver_idx |= Lighting;
        } else {
          if (!((gpu_unai.PacketBuffer.U1[0]>0x5F) && (gpu_unai.PacketBuffer.U1[1]>0x5F) && (gpu_unai.PacketBuffer.U1[2]>0x5F)))
            driver_idx |= Lighting;
        }

        PP driver = gpuPolySpanDrivers[driver_idx];
        gpuDrawPolyFT(packet, driver, true); // is_quad = true
        gput_sum(cpu_cycles_sum, cpu_cycles, gput_quad_base_t());
      } break;

      case 0x30:
      case 0x31:
      case 0x32:
      case 0x33: {          // Gouraud-shaded 3-pt poly
        u32 dithering = Dithering;
        //NOTE: The '129' here is CF_GOURAUD | CF_LIGHT, however
        // this is an untextured poly, so CF_LIGHT (texture blend)
        // shouldn't apply. Until the original array of template
        // instantiation ptrs is fixed, we're stuck with this. (TODO)
        u8 gouraud = 129;
        if (!dithering) {
          u32 xor_ = 0, rgb0 = le32_raw(gpu_unai.PacketBuffer.U4[0]);
          for (i = 1; i < 3; i++)
            xor_ |= rgb0 ^ le32_raw(gpu_unai.PacketBuffer.U4[i * 2]);
          if ((xor_ & HTOLE32(0xf8f8f8)) == 0)
            gouraud = 0;
        }
        PP driver = gpuPolySpanDrivers[
          dithering |
          Blending_Mode |
          gpu_unai.Masking | Blending | gouraud | gpu_unai.PixelMSB
        ];
        if (gouraud)
          gpuDrawPolyG(packet, driver, false);
        else
          gpuDrawPolyF(packet, driver, false, POLYTYPE_G);
        gput_sum(cpu_cycles_sum, cpu_cycles, gput_poly_base_g());
      } break;

      case 0x34:
      case 0x35:
      case 0x36:
      case 0x37: {          // Gouraud-shaded, textured 3-pt poly
        gpuSetCLUT    (le32_to_u32(gpu_unai.PacketBuffer.U4[2]) >> 16);
        gpuSetTexture (le32_to_u32(gpu_unai.PacketBuffer.U4[5]) >> 16);
        u32 dithering = Dithering;
        u8 lighting = Lighting;
        u8 gouraud = lighting ? (1<<7) : 0;
        if (lighting) {
          u32 xor_ = 0, rgb0 = le32_raw(gpu_unai.PacketBuffer.U4[0]);
          for (i = 1; i < 3; i++)
            xor_ |= rgb0 ^ le32_raw(gpu_unai.PacketBuffer.U4[i * 3]);
          if ((xor_ & HTOLE32(0xf8f8f8)) == 0) {
            gouraud = 0;
            if (!dithering && !need_lighting(rgb0))
              lighting = 0;
          }
        }
        PP driver = gpuPolySpanDrivers[
          dithering |
          Blending_Mode | gpu_unai.TEXT_MODE |
          gpu_unai.Masking | Blending | gouraud | lighting | gpu_unai.PixelMSB
        ];
        if (gouraud)
          gpuDrawPolyGT(packet, driver, false); // is_quad = true
        else
          gpuDrawPolyFT(packet, driver, false, POLYTYPE_GT);
        gput_sum(cpu_cycles_sum, cpu_cycles, gput_poly_base_gt());
      } break;

      case 0x38:
      case 0x39:
      case 0x3A:
      case 0x3B: {          // Gouraud-shaded 4-pt poly
        u32 dithering = Dithering;
        // See notes regarding '129' for 0x30..0x33 further above -senquack
        u8 gouraud = 129;
        if (!dithering) {
          u32 xor_ = 0, rgb0 = le32_raw(gpu_unai.PacketBuffer.U4[0]);
          for (i = 1; i < 4; i++)
            xor_ |= rgb0 ^ le32_raw(gpu_unai.PacketBuffer.U4[i * 2]);
          if ((xor_ & HTOLE32(0xf8f8f8)) == 0)
            gouraud = 0;
        }
        PP driver = gpuPolySpanDrivers[
          dithering |
          Blending_Mode |
          gpu_unai.Masking | Blending | gouraud | gpu_unai.PixelMSB
        ];
        if (gouraud)
          gpuDrawPolyG(packet, driver, true); // is_quad = true
        else
          gpuDrawPolyF(packet, driver, true, POLYTYPE_G);
        gput_sum(cpu_cycles_sum, cpu_cycles, gput_quad_base_g());
      } break;

      case 0x3C:
      case 0x3D:
      case 0x3E:
      case 0x3F: {          // Gouraud-shaded, textured 4-pt poly
        u32 dithering = Dithering;
        u32 simplified_count;
        gpuSetTexture(le32_to_u32(gpu_unai.PacketBuffer.U4[5]) >> 16);
        if (!dithering &&
             (simplified_count = prim_try_simplify_quad_gt(gpu_unai.PacketBuffer.U4,
              gpu_unai.PacketBuffer.U4)))
        {
          for (i = 0;; ) {
            textured_sprite(cpu_cycles_sum, cpu_cycles, true);
            if (++i >= simplified_count)
              break;
            memcpy(&gpu_unai.PacketBuffer.U4[0], &gpu_unai.PacketBuffer.U4[i * 4], 16);
          }
          break;
        }
        gpuSetCLUT(le32_to_u32(gpu_unai.PacketBuffer.U4[2]) >> 16);
        u8 lighting = Lighting;
        u8 gouraud = lighting ? (1<<7) : 0;
        if (lighting) {
          u32 xor_ = 0, rgb0 = le32_raw(gpu_unai.PacketBuffer.U4[0]);
          for (i = 1; i < 4; i++)
            xor_ |= rgb0 ^ le32_raw(gpu_unai.PacketBuffer.U4[i * 3]);
          if ((xor_ & HTOLE32(0xf8f8f8)) == 0) {
            gouraud = 0;
            if (!dithering && !need_lighting(rgb0))
              lighting = 0;
          }
        }
        PP driver = gpuPolySpanDrivers[
          dithering |
          Blending_Mode | gpu_unai.TEXT_MODE |
          gpu_unai.Masking | Blending | gouraud | lighting | gpu_unai.PixelMSB
        ];
        if (gouraud)
          gpuDrawPolyGT(packet, driver, true); // is_quad = true
        else
          gpuDrawPolyFT(packet, driver, true, POLYTYPE_GT);
        gput_sum(cpu_cycles_sum, cpu_cycles, gput_quad_base_gt());
      } break;

      case 0x40:
      case 0x41:
      case 0x42:
      case 0x43: {          // Monochrome line
        // Shift index right by one, as untextured prims don't use lighting
        u32 driver_idx = (Blending_Mode | gpu_unai.Masking | Blending | (gpu_unai.PixelMSB>>3)) >> 1;
        PSD driver = gpuPixelSpanDrivers[driver_idx];
        gpuDrawLineF(packet, driver);
        gput_sum(cpu_cycles_sum, cpu_cycles, gput_line(0));
      } break;

      case 0x48 ... 0x4F: { // Monochrome line strip
        u32 num_vertexes = 1;
        le32_t *list_position = &list[2];

        // Shift index right by one, as untextured prims don't use lighting
        u32 driver_idx = (Blending_Mode | gpu_unai.Masking | Blending | (gpu_unai.PixelMSB>>3)) >> 1;
        PSD driver = gpuPixelSpanDrivers[driver_idx];
        gpuDrawLineF(packet, driver);

        while(1)
        {
          gpu_unai.PacketBuffer.U4[1] = gpu_unai.PacketBuffer.U4[2];
          gpu_unai.PacketBuffer.U4[2] = *list_position++;
          gpuDrawLineF(packet, driver);
          gput_sum(cpu_cycles_sum, cpu_cycles, gput_line(0));

          num_vertexes++;
          if(list_position >= list_end) {
            cmd = -1;
            goto breakloop;
          }
          if((le32_raw(*list_position) & HTOLE32(0xf000f000)) == HTOLE32(0x50005000))
            break;
        }

        len += (num_vertexes - 2);
      } break;

      case 0x50:
      case 0x51:
      case 0x52:
      case 0x53: {          // Gouraud-shaded line
        // Shift index right by one, as untextured prims don't use lighting
        u32 driver_idx = (Blending_Mode | gpu_unai.Masking | Blending | (gpu_unai.PixelMSB>>3)) >> 1;
        // Index MSB selects Gouraud-shaded PixelSpanDriver:
        driver_idx |= (1 << 5);
        PSD driver = gpuPixelSpanDrivers[driver_idx];
        gpuDrawLineG(packet, driver);
        gput_sum(cpu_cycles_sum, cpu_cycles, gput_line(0));
      } break;

      case 0x58 ... 0x5F: { // Gouraud-shaded line strip
        u32 num_vertexes = 1;
        le32_t *list_position = &list[2];

        // Shift index right by one, as untextured prims don't use lighting
        u32 driver_idx = (Blending_Mode | gpu_unai.Masking | Blending | (gpu_unai.PixelMSB>>3)) >> 1;
        // Index MSB selects Gouraud-shaded PixelSpanDriver:
        driver_idx |= (1 << 5);
        PSD driver = gpuPixelSpanDrivers[driver_idx];
        gpuDrawLineG(packet, driver);

        while(1)
        {
          gpu_unai.PacketBuffer.U4[0] = gpu_unai.PacketBuffer.U4[2];
          gpu_unai.PacketBuffer.U4[1] = gpu_unai.PacketBuffer.U4[3];
          gpu_unai.PacketBuffer.U4[2] = *list_position++;
          gpu_unai.PacketBuffer.U4[3] = *list_position++;
          gpuDrawLineG(packet, driver);
          gput_sum(cpu_cycles_sum, cpu_cycles, gput_line(0));

          num_vertexes++;
          if(list_position >= list_end) {
            cmd = -1;
            goto breakloop;
          }
          if((le32_raw(*list_position) & HTOLE32(0xf000f000)) == HTOLE32(0x50005000))
            break;
        }

        len += (num_vertexes - 2) * 2;
      } break;

      case 0x60:
      case 0x61:
      case 0x62:
      case 0x63: {          // Monochrome rectangle (variable size)
        PT driver = gpuTileDrivers[(Blending_Mode | gpu_unai.Masking | Blending | (gpu_unai.PixelMSB>>3)) >> 1];
        s32 w = 0, h = 0;
        gpuDrawT(packet, driver, &w, &h);
        gput_sum(cpu_cycles_sum, cpu_cycles, gput_sprite(w, h));
      } break;

      case 0x64:
      case 0x65:
      case 0x66:
      case 0x67:            // Textured rectangle (variable size)
        textured_sprite(cpu_cycles_sum, cpu_cycles);
        break;

      case 0x68:
      case 0x69:
      case 0x6A:
      case 0x6B: {          // Monochrome rectangle (1x1 dot)
        gpu_unai.PacketBuffer.U4[2] = u32_to_le32(0x00010001);
        PT driver = gpuTileDrivers[(Blending_Mode | gpu_unai.Masking | Blending | (gpu_unai.PixelMSB>>3)) >> 1];
        s32 w = 0, h = 0;
        gpuDrawT(packet, driver, &w, &h);
        gput_sum(cpu_cycles_sum, cpu_cycles, gput_sprite(1, 1));
      } break;

      case 0x70:
      case 0x71:
      case 0x72:
      case 0x73: {          // Monochrome rectangle (8x8)
        gpu_unai.PacketBuffer.U4[2] = u32_to_le32(0x00080008);
        PT driver = gpuTileDrivers[(Blending_Mode | gpu_unai.Masking | Blending | (gpu_unai.PixelMSB>>3)) >> 1];
        s32 w = 0, h = 0;
        gpuDrawT(packet, driver, &w, &h);
        gput_sum(cpu_cycles_sum, cpu_cycles, gput_sprite(w, h));
      } break;

      case 0x74:
      case 0x75:
      case 0x76:
      case 0x77: {          // Textured rectangle (8x8)
        gpu_unai.PacketBuffer.U4[3] = u32_to_le32(0x00080008);
        textured_sprite(cpu_cycles_sum, cpu_cycles);
      } break;

      case 0x78:
      case 0x79:
      case 0x7A:
      case 0x7B: {          // Monochrome rectangle (16x16)
        gpu_unai.PacketBuffer.U4[2] = u32_to_le32(0x00100010);
        PT driver = gpuTileDrivers[(Blending_Mode | gpu_unai.Masking | Blending | (gpu_unai.PixelMSB>>3)) >> 1];
        s32 w = 0, h = 0;
        gpuDrawT(packet, driver, &w, &h);
        gput_sum(cpu_cycles_sum, cpu_cycles, gput_sprite(w, h));
      } break;

      case 0x7C:
      case 0x7D:
      case 0x7E:
      case 0x7F: {          // Textured rectangle (16x16)
        gpu_unai.PacketBuffer.U4[3] = u32_to_le32(0x00100010);
        textured_sprite(cpu_cycles_sum, cpu_cycles);
      } break;

#ifdef TEST
      case 0x80:          //  vid -> vid
        gpuMoveImage(packet);
        break;

      case 0xA0:          //  sys -> vid
      {
        u32 load_width = list[2] & 0xffff;
        u32 load_height = list[2] >> 16;
        u32 load_size = load_width * load_height;

        len += load_size / 2;
      } break;

      case 0xC0:
        break;
#else
      case 0x1F:                   //  irq?
      case 0x80 ... 0x9F:          //  vid -> vid
      case 0xA0 ... 0xBF:          //  sys -> vid
      case 0xC0 ... 0xDF:          //  vid -> sys
        // Handled by gpulib
        goto breakloop;
#endif
      case 0xE1 ... 0xE6: { // Draw settings
        u32 cmd_word = le32_to_u32(gpu_unai.PacketBuffer.U4[0]);
        ex_regs[(cmd_word >> 24) & 7] = cmd_word;
        gpuGP0Cmd_0xEx(gpu_unai, cmd_word);
      } break;
    }
    if (split_solo)
      split_solo_end();
  }

breakloop:
  if (split_solo)
    split_solo_end();
  ex_regs[1] &= ~0x1ff;
  ex_regs[1] |= gpu_unai.GPU_GP1 & 0x1ff;

  *cycles_sum_out += cpu_cycles_sum;
  *cycles_last = cpu_cycles;
  *last_cmd = cmd;
  return list - list_start;
}

void renderer_sync_ecmds(u32 *ecmds_)
{
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
  // the funcs below expect LE
  uint32_t i, ecmds[8];
  for (i = 1; i <= 6; i++)
    ecmds[i] = HTOLE32(ecmds_[i]);
#else
  uint32_t *ecmds = ecmds_;
#endif
  if (!IS_OLD_RENDERER()) {
    int dummy;
    renderer_do_cmd_list(&ecmds[1], 6, ecmds, &dummy, &dummy, &dummy);
  }
  else
    oldunai_renderer_sync_ecmds(ecmds);
}

void renderer_update_caches(int x, int y, int w, int h, int state_changed)
{
}

void renderer_flush_queues(void)
{
}

void renderer_set_interlace(int enable, int is_odd)
{
  renderer_notify_screen_change(&gpu.screen);
}

#include "../../frontend/plugin_lib.h"
// Handle any gpulib settings applicable to gpu_unai:
void renderer_set_config(const struct rearmed_cbs *cbs)
{
  gpu_unai.vram = (le16_t *)gpu.vram;
  gpu_unai.config.old_renderer  = cbs->gpu_unai.old_renderer;
  gpu_unai.config.ilace_force   = cbs->gpu_unai.ilace_force;
  gpu_unai.config.lighting      = cbs->gpu_unai.lighting;
  gpu_unai.config.fast_lighting = cbs->gpu_unai.fast_lighting;
  gpu_unai.config.blending      = cbs->gpu_unai.blending;
  gpu_unai.config.dithering     = cbs->dithering != 0;
  gpu_unai.config.force_dithering = cbs->dithering >> 1;

  renderer_notify_screen_change(&gpu.screen);
  oldunai_renderer_set_config(cbs);
}

// vim:shiftwidth=2:expandtab
