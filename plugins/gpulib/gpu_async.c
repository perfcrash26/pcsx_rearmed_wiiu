/*
 * (C) Gražvydas "notaz" Ignotas, 2025
 *
 * This work is licensed under the terms of any of these licenses
 * (at your option):
 *  - GNU GPL, version 2 or later.
 *  - GNU LGPL, version 2.1 or later.
 * See the COPYING file in the top-level directory.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>
#include "gpu.h"
#include "gpu_async.h"
#include "gpu_timing.h"
#include "../../include/arm_features.h"
#include "../../include/compiler_features.h"
#include "../../frontend/pcsxr-threads.h"
#include "../../libpcsxcore/pcsx_prof.h"

/* diag builds (WIIU_DIAG, pcsx_bench): counters and stress points. STAT(x) runs x only there. */
#ifdef WIIU_DIAG
#define STAT(x_) do { x_; } while (0)
#else
#define STAT(x_) do { } while (0)
#endif

#if defined(PCSX_PROF) && PCSX_PROF > 0
/* profiler: why the next full sync happens: 0 other (GW_SYNC), 1 CPU VRAM transfer (gpu.c, GW_XFER), 2 scan-out
 * (GW_SCANOUT) */
int gpu_async_sync_reason;
#define SYNC_REASON(r_) (gpu_async_sync_reason = (r_))
#else
#define SYNC_REASON(r_) do { } while (0)
#endif

/* what a flip does while the GPU thread may still be drawing the scan-out area (frontend sets it; default 0):
 * 0 wait for that area (upstream), 3 delayed flip as with frameskip (flip at a later vblank once the area is done,
 * or when the game draws again), forced at the next vblank if still pending (no frame is replaced unseen; the GPU
 * thread then had a whole frame, so the wait is short and rare) */
int gpu_async_flip_mode;

//#define agpu_log gpu_log
#define agpu_log(...)

// these constants must be power of 2
#define AGPU_BUF_LEN    (128*1024/4u)
#define AGPU_BUF_MASK   (AGPU_BUF_LEN - 1)
#define AGPU_AREAS_CNT  8u
#define AGPU_AREAS_MASK (AGPU_AREAS_CNT - 1)

#ifndef min
#define min(a, b) ((b) < (a) ? (b) : (a))
#endif

// must be in 0xc0...0xdf range that can't appear in thread's real cmd stream;
// must be at least 3 words due to cmd_lengths[]
#define FAKECMD_SCREEN_CHANGE 0xdfu
#define FAKECMD_SET_INTERLACE 0xdeu
#define FAKECMD_DMA_WRITE     0xddu
#define FAKECMD_BREAK         0xdcu
#define FAKECMD_SNAP          0xdbu

/* BARRIER: the producer's ring writes before its pos_added store. RBARRIER: a reader's pos_added load before its
 * ring reads, and its ring reads before it frees the space (pos_used / a_pos / b_pos). x86 keeps that order by
 * itself; PowerPC (Wii U) reorders loads and stores across cores, so both need a real sync there. */
#if defined(__aarch64__) || defined(HAVE_ARMV7)
#define BARRIER() __asm__ __volatile__ ("dmb ishst" ::: "memory")
#define RBARRIER() __asm__ __volatile__ ("dmb ish" ::: "memory")
#elif defined(HAVE_ARMV6)
#define BARRIER() __asm__ __volatile__ ("mcr p15, 0, %0, c7, c10, 5" :: "r"(0) : "memory")
#define RBARRIER() BARRIER()
#elif defined(__powerpc__) || defined(__PPC__) || defined(__ppc__)
#define BARRIER() __asm__ __volatile__ ("sync" ::: "memory")
#define RBARRIER() BARRIER()
#else
#define BARRIER() __asm__ __volatile__ ("" ::: "memory")
#define RBARRIER() BARRIER()
#endif
#define RDPOS(pos_) *(volatile uint32_t *)&(pos_)
#define WRPOS(pos_, d_) *(volatile uint32_t *)&(pos_) = (d_)

#ifdef WIIU_DIAG
/* stress testing (bench chaos=N): the frontend's hook may yield or sleep at each handshake point, widening the
 * windows between publishing and consuming ring positions; NULL (off) costs one load per point */
void (*gpu_async_chaos_fn)(int point);
#define CHAOS(pt_) do { if (unlikely(gpu_async_chaos_fn != NULL)) gpu_async_chaos_fn(pt_); } while (0)
#else
#define CHAOS(pt_) do { } while (0)
#endif

enum waitmode {
  waitmode_none = 0,
  waitmode_progress,
  waitmode_target,
  waitmode_full,
};

struct pos_drawarea {
  uint32_t pos;
  uint16_t x0, y0;
  uint16_t x1, y1;
};

struct psx_gpu_async
{
  uint32_t pos_added;
  uint32_t pos_used;
  uint32_t pos_target;
  enum waitmode wait_mode;
  uint32_t idle;
  uint32_t exit;
  sthread_t *thread;
  slock_t *lock;
  scond_t *cond_use;
  scond_t *cond_add;
  uint32_t ex_regs[8]; // state at render time, native endian
  uint32_t cmd_buffer[AGPU_BUF_LEN];
  uint32_t pos_area;
  struct pos_drawarea draw_areas[AGPU_AREAS_CNT];
  struct {
    int src_x, src_y;
  } delayed_flip;
};

// cmd_* must be at least 3 words long
union cmd_screen_change
{
  uint32_t u32s[4];
  struct {
    uint32_t cmd;
    short x, y;
    short src_x, src_y;
    short hres, vres;
  };
};

union cmd_set_interlace
{
  uint32_t u32s[3];
  struct {
    uint32_t cmd;
    int enable, is_odd;
  };
};

union cmd_dma_write
{
  uint32_t u32s[3];
  struct {
    uint32_t cmd;
    short x, y, w, h;
  };
};

struct cmd_break
{
  uint32_t u32s[3];
};

// flip taken by the GPU thread at its place in the command stream (frontend snapshot/present)
union cmd_snap
{
  uint32_t u32s[4];
  struct {
    uint32_t cmd;
    int32_t ofs;
    int16_t w, h;
    int16_t sstride, flags;
  };
};

static int noinline do_notify_screen_change(struct psx_gpu *gpu,
    const union cmd_screen_change *cmd);
static int do_set_interlace(struct psx_gpu *gpu,
    const union cmd_set_interlace *cmd);
static int do_dma_write(struct psx_gpu *gpu,
    const union cmd_dma_write *cmd, uint32_t pos);
static int do_snap(struct psx_gpu *gpu, const union cmd_snap *cmd);

#ifdef WIIU_DIAG
/* diag builds (pcsx_bench "agpu" line): 0 kicks (GPU thread woken), 1 GPU thread sleeps,
 * 2 emu-thread waits on the GPU thread, 3 lock acquisitions by the emu thread, 4 by the GPU thread */
unsigned int gpu_async_stats[5];
#endif

static void run_thread_nolock(struct psx_gpu_async *agpu)
{
  if (agpu->idle) {
    agpu->idle = 0;
    STAT(gpu_async_stats[0]++);
    scond_signal(agpu->cond_use);
    //agpu_log(&gpu, "%u/%u kick\n", RDPOS(agpu->pos_used), agpu->pos_added);
  }
}

static void run_thread(struct psx_gpu_async *agpu)
{
  CHAOS(4);	/* published, before the idle check / kick */
  STAT(gpu_async_stats[3]++);
  slock_lock(agpu->lock);
  run_thread_nolock(agpu);
  slock_unlock(agpu->lock);
}

static int calc_space_for_add(struct psx_gpu_async *agpu, uint32_t pos_added)
{
  int space = AGPU_BUF_LEN - (pos_added - RDPOS(agpu->pos_used));
  assert(space >= 0);
  assert(space <= AGPU_BUF_LEN);
  return space;
}

// adds everything or nothing, else we may get incomplete cmd
static int do_add_pos(struct psx_gpu_async *agpu, const void *list, int list_words,
    uint32_t *pos_added_)
{
  int pos, space, left, retval = 0;
  uint32_t pos_added = *pos_added_;

  assert(list_words < AGPU_BUF_LEN);
  space = calc_space_for_add(agpu, pos_added);
  if (space < list_words)
    return 0;

  pos = pos_added & AGPU_BUF_MASK;
  left = AGPU_BUF_LEN - pos;
  if (left < list_words) {
    memset(&agpu->cmd_buffer[pos], 0, left * 4);
    pos_added += left;
    pos = 0;
    space = calc_space_for_add(agpu, pos_added);
  }
  if (space >= list_words) {
    memcpy(&agpu->cmd_buffer[pos], list, list_words * 4);
    pos_added += list_words;
    retval = list_words;
  }
  *pos_added_ = pos_added;
  return retval;
}

static int do_add(struct psx_gpu_async *agpu, const void *list, int list_words)
{
  uint32_t pos_added = agpu->pos_added;
  int ret = do_add_pos(agpu, list, list_words, &pos_added);
  CHAOS(1);	/* ring written, position not yet published */
  BARRIER();
  WRPOS(agpu->pos_added, pos_added);
  return ret;
}

static void do_add_with_wait(struct psx_gpu_async *agpu,
    const void *list, int list_words)
{
  for (;;)
  {
    if (do_add(agpu, list, list_words))
      break;
    STAT(gpu_async_stats[3]++);
    slock_lock(agpu->lock);
    run_thread_nolock(agpu);
    while (list_words > AGPU_BUF_LEN - (agpu->pos_added - RDPOS(agpu->pos_used))) {
      assert(!agpu->idle);
      assert(agpu->wait_mode == waitmode_none);
      agpu->wait_mode = waitmode_progress;
      {
        BP_GWAIT_BEGIN();
        STAT(gpu_async_stats[2]++);
        scond_wait(agpu->cond_add, agpu->lock);
        BP_GWAIT_END(GW_FULL);
      }
    }
    slock_unlock(agpu->lock);
  }
}

static void add_draw_area(struct psx_gpu_async *agpu, uint32_t pos, int force,
    uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1)
{
  uint32_t pos_area = agpu->pos_area;
  if (pos - agpu->draw_areas[pos_area].pos > 1u || force)
    pos_area = agpu->pos_area = (pos_area + 1) & AGPU_AREAS_MASK;
  agpu->draw_areas[pos_area].pos = pos;
  agpu->draw_areas[pos_area].x0 = x0;
  agpu->draw_areas[pos_area].y0 = y0;
  agpu->draw_areas[pos_area].x1 = x1;
  agpu->draw_areas[pos_area].y1 = y1;
}

static void add_draw_area_e(struct psx_gpu_async *agpu, uint32_t pos, int force,
    const uint32_t *ex_regs)
{
  add_draw_area(agpu, pos, force,
       ex_regs[3] & 0x3ff,       (ex_regs[3] >> 10) & 0x1ff,
      (ex_regs[4] & 0x3ff) + 1, ((ex_regs[4] >> 10) & 0x1ff) + 1);
}

#ifdef GPU_DUAL
static void split_sync_ex_b(const struct psx_gpu_async *agpu);
#else
#define split_sync_ex_b(agpu)
#endif

int gpu_async_do_cmd_list(struct psx_gpu *gpu, const uint32_t *list_data, int list_len,
 int *cpu_cycles_sum_out, int *cpu_cycles_last, int *last_cmd, int *vram_dirty)
{
  int cyc_sum = 0, cyc = *cpu_cycles_last;
  struct psx_gpu_async *agpu = gpu->async;
  int pos_handled = 0, dst_can_add = 1;
  int cmd = -1, pos = 0, len;
  int rendered_anything = 0;
  int insert_break = 0;
  uint32_t pos_added;

  assert(agpu);
  pos_added = agpu->pos_added;
  if (RDPOS(agpu->idle) && pos_added == RDPOS(agpu->pos_used)) {
    // do the cheap stuff directly to avoid thread wakeup/sync
    for (; pos < list_len; pos++) {
      uint32_t ecmd = LE32TOH(list_data[pos]);
      cmd = ecmd >> 24;
      if (cmd < 2)
        continue;
      if ((cmd & 0xf8) != 0xe0)
        break;
      if (gpu->ex_regs[cmd & 7] == ecmd)
        continue;
      gpu->ex_regs[cmd & 7] = ecmd;
      if (cmd == 0xe3 || cmd == 0xe4)
        add_draw_area_e(agpu, pos_added, 0, gpu->ex_regs);
    }
    pos_handled = pos;
    if (pos)
      renderer_do_cmd_list((uint32_t *)list_data, pos, agpu->ex_regs, &cyc_sum, &cyc, &cmd);
    split_sync_ex_b(agpu);
  }

  for (; pos < list_len; pos += len)
  {
    const uint32_t *list = list_data + pos;
    const int16_t *slist = (void *)list;
    const struct pos_drawarea *darea;
    int rendered = 1, skip = 0, cyc_tmp;
    int num_vertexes, x, y, w, h;

    cmd = LE32TOH(list[0]) >> 24;
    len = 1 + cmd_lengths[cmd];
    if (pos + len > list_len) {
      cmd = -1;
      break; // incomplete cmd
    }

    switch (cmd) {
      case 0x02:
        x =  (LE16TOH(slist[2]) & 0x3ff) & ~0xf;
        y =   LE16TOH(slist[3]) & 0x1ff;
        w = ((LE16TOH(slist[4]) & 0x3ff) + 0xf) & ~0xf;
        h =   LE16TOH(slist[5]) & 0x1ff;
        darea = &agpu->draw_areas[agpu->pos_area];
        if (x < darea->x0 || x + w > darea->x1 || y < darea->y0 || y + h > darea->y1) {
          // let sync_scanout() know about changes outside of drawing area
          agpu_log(gpu, "agpu: fill %d,%d %dx%d vs area %d,%d %dx%d\n", x, y, w, h,
            darea->x0, darea->y0, darea->x1 - darea->x0, darea->y1 - darea->y0);
          add_draw_area(agpu, pos_added, 1, x, y, x + w, y + h);
          add_draw_area_e(agpu, pos_added + 1, 1, gpu->ex_regs);
        }
        gput_sum(cyc_sum, cyc, gput_fill(w, h));
        break;
      case 0x1f: // irq?
        goto breakloop;
      case 0x20 ... 0x23: gput_sum(cyc_sum, cyc, gput_poly_base());    break;
      case 0x24 ... 0x27: gput_sum(cyc_sum, cyc, gput_poly_base_t());  goto do_texpage;
      case 0x28 ... 0x2b: gput_sum(cyc_sum, cyc, gput_quad_base());    break;
      case 0x2c ... 0x2f: gput_sum(cyc_sum, cyc, gput_quad_base_t());  goto do_texpage;
      case 0x30 ... 0x33: gput_sum(cyc_sum, cyc, gput_poly_base_g());  break;
      case 0x34 ... 0x37: gput_sum(cyc_sum, cyc, gput_poly_base_gt()); goto do_texpage;
      case 0x38 ... 0x3b: gput_sum(cyc_sum, cyc, gput_quad_base_g());  break;
      case 0x3c ... 0x3f: gput_sum(cyc_sum, cyc, gput_quad_base_gt());
      do_texpage:
        gpu->ex_regs[1] &= ~0x1ff;
        gpu->ex_regs[1] |= (LE32TOH(list[4 + ((cmd >> 4) & 1)]) >> 16) & 0x1ff;
        break;
      case 0x40 ... 0x47:
        gput_sum(cyc_sum, cyc, gput_line(0));
        break;
      case 0x48 ... 0x4F:
        for (num_vertexes = 2; ; num_vertexes++)
        {
          gput_sum(cyc_sum, cyc, gput_line(0));
          if (pos + num_vertexes + 1 >= list_len) {
            cmd = -1;
            goto breakloop;
          }
          if ((list[num_vertexes + 1] & LE32TOH(0xf000f000)) == LE32TOH(0x50005000))
            break;
        }
        len += (num_vertexes - 2);
        break;
      case 0x50 ... 0x57:
        gput_sum(cyc_sum, cyc, gput_line(0));
        break;
      case 0x58 ... 0x5f:
        for (num_vertexes = 2; ; num_vertexes++)
        {
          gput_sum(cyc_sum, cyc, gput_line(0));
          if (pos + num_vertexes*2 >= list_len) {
            cmd = -1;
            goto breakloop;
          }
          if ((list[num_vertexes * 2] & LE32TOH(0xf000f000)) == LE32TOH(0x50005000))
            break;
        }
        len += (num_vertexes - 2) * 2;
        break;
      case 0x60 ... 0x63:
        w = LE16TOH(slist[4]) & 0x3FF;
        h = LE16TOH(slist[5]) & 0x1FF;
        gput_sum(cyc_sum, cyc, gput_sprite(w, h));
        break;
      case 0x64 ... 0x67:
        w = LE16TOH(slist[6]) & 0x3FF;
        h = LE16TOH(slist[7]) & 0x1FF;
        gput_sum(cyc_sum, cyc, gput_sprite(w, h));
        break;
      case 0x68 ... 0x6b:
      case 0x6c ... 0x6f: gput_sum(cyc_sum, cyc, gput_sprite(1, 1));   break;
      case 0x70 ... 0x73:
      case 0x74 ... 0x77: gput_sum(cyc_sum, cyc, gput_sprite(8, 8));   break;
      case 0x78 ... 0x7b:
      case 0x7C ... 0x7f: gput_sum(cyc_sum, cyc, gput_sprite(16, 16)); break;
      case 0x80 ... 0x9f: // vid -> vid
        rendered = do_vram_copy_pre(gpu, list, &cyc_tmp);
        gput_sum(cyc_sum, cyc, cyc_tmp);
        if (!rendered) {
          skip = 1;
          break;
        }
        x =   LE16TOH(slist[4]) & 0x3ff;
        y =   LE16TOH(slist[5]) & 0x1ff;
        w = ((LE16TOH(slist[6]) - 1) & 0x3ff) + 1;
        h = ((LE16TOH(slist[7]) - 1) & 0x1ff) + 1;
        darea = &agpu->draw_areas[agpu->pos_area];
        if ((w > 2 || h > 1) &&
            (x < darea->x0 || x + w > darea->x1 || y < darea->y0 || y + h > darea->y1))
        {
          add_draw_area(agpu, pos_added, 1, x, y, x + w, y + h);
          add_draw_area_e(agpu, pos_added + 1, 1, gpu->ex_regs);
        }
        break;
      case 0xa0 ... 0xbf: // sys -> vid
      case 0xc0 ... 0xdf: // vid -> sys
        goto breakloop;
      case 0xe0 ... 0xe2:
      case 0xe5 ... 0xe7:
        gpu->ex_regs[cmd & 7] = LE32TOH(list[0]);
        rendered = 0;
        break;
      case 0xe3:
      case 0xe4:
        rendered = 0;
        if (gpu->ex_regs[cmd & 7] == LE32TOH(list[0])) {
          skip = 1;
          break;
        }
        gpu->ex_regs[cmd & 7] = LE32TOH(list[0]);
        add_draw_area_e(agpu, pos_added, 0, gpu->ex_regs);
        insert_break = 1;
        break;
      default:
        rendered = 0;
        skip = 1;
        break;
    }
    rendered_anything |= rendered;
    if (dst_can_add) {
      if (!skip) {
        int added = dst_can_add = do_add_pos(agpu, list, len, &pos_added);
        pos_handled += added;
      }
      else
        pos_handled += len;
    }
  }
breakloop:
  *cpu_cycles_sum_out += cyc_sum;
  *cpu_cycles_last = cyc;
  *last_cmd = cmd;
  *vram_dirty |= rendered_anything;

  if (unlikely(rendered_anything && agpu->delayed_flip.src_x != -1))
    gpu_async_try_delayed_flip(gpu, 1);
  CHAOS(1);	/* ring written, position not yet published */
  BARRIER();
  WRPOS(agpu->pos_added, pos_added);
  if (pos_handled && (rendered_anything || pos_handled < pos))
    run_thread(agpu);
  if (pos_handled < pos) {
    // note: this is poorly implemented (wrong pos_added for draw_areas)
    int left = pos - pos_handled;
    agpu_log(gpu, "agpu: full %d left %d\n", agpu->pos_added - agpu->pos_used, left);
    do_add_with_wait(agpu, list_data + pos_handled, left);
  }
  if (insert_break) {
    struct cmd_break cmdb = {{ HTOLE32(FAKECMD_BREAK << 24), }};
    do_add(agpu, cmdb.u32s, sizeof(cmdb.u32s) / sizeof(cmdb.u32s[0]));
  }
  return pos;
}

int gpu_async_try_dma(struct psx_gpu *gpu, const uint32_t *data, int words)
{
  struct psx_gpu_async *agpu = gpu->async;
  int used, w = gpu->dma.w, h = gpu->dma.h;
  uint32_t pos_added = agpu->pos_added;
  union cmd_dma_write cmd;
  int bad = 0;

  if (!agpu)
    return 0;
  // avoid double copying
  used = agpu->pos_added - RDPOS(agpu->pos_used);
  if (RDPOS(agpu->idle) && used == 0)
    return 0;
  // only proceed if there is space to avoid messy sync
  if (AGPU_BUF_LEN - used < sizeof(cmd) / 4 + ((w + 1) / 2) * (h + 1)) {
    agpu_log(gpu, "agpu: dma: used %d\n", used);
    return 0;
  }

  cmd.cmd = HTOLE32(FAKECMD_DMA_WRITE << 24);
  cmd.x = gpu->dma.x; cmd.y = gpu->dma.y;
  cmd.w = gpu->dma.w; cmd.h = gpu->dma.h;
  bad |= !do_add_pos(agpu, cmd.u32s, sizeof(cmd) / 4, &pos_added);
  if (w & 1) {
    // align lines to psx dma word units
    const uint16_t *sdata = (const uint16_t *)data;
    for (; h > 0; sdata += w, h--)
      bad |= !do_add_pos(agpu, sdata, w / 2 + 1, &pos_added);
  }
  else {
    for (; h > 0; data += w / 2, h--)
      bad |= !do_add_pos(agpu, data, w / 2, &pos_added);
  }
  assert(!bad); (void)bad;
  BARRIER();	/* the ring writes before pos_added: not every reader takes the lock */

  STAT(gpu_async_stats[3]++);
  slock_lock(agpu->lock);
  agpu->pos_added = pos_added;
  run_thread_nolock(agpu);
  slock_unlock(agpu->lock);

  return 1;
}

/* ---- split rendering (BUILTIN_GPU=dual, unai): two renderer instances on two threads, even/odd lines ----
 * Thread A (this file's GPU thread) and thread B read the same command ring, each at its own position (a_pos,
 * b_pos); the ring is freed up to the slower one (pos_used = min) and the GPU counts as idle only when both are
 * done. Commands gpulib handles itself (VRAM copies, DMA writes, snapshots) are barriers: A waits for B to reach
 * them, executes them, then releases B past them (bar_*). A textured command that may read what the other
 * instance drew stops both renderers (SPLIT_HAZARD): each publishes its position and waits for the other to reach
 * it. Screen/interlace changes go to each instance from its own thread. */
#ifdef GPU_DUAL
#define SPLIT_HAZARD 0x100
extern int renderer_split_on, renderer_split_in_a;
int renderer_split_possible(void);
void renderer_split_enable(int on);
void renderer_split_sync_a(int hazard);
void renderer_split_sync_b(int hazard);
int renderer_b_do_cmd_list(uint32_t *list, int count, uint32_t *ex_regs, int *cycles_sum, int *cycles_last,
			   int *last_cmd);
void renderer_b_notify_screen_change(const struct psx_gpu_screen *s);
void renderer_b_set_interlace(int enable, int is_odd);
static int split_active, b_exit;
static volatile uint32_t a_pos, b_pos, bar_pos, bar_end, bar_seq;
static uint32_t split_ex_b[8];	/* thread B's ex_regs (thread A uses agpu->ex_regs) */
static slock_t *s_lock;
static scond_t *s_cond;
static sthread_t *b_thread;
#ifdef WIIU_DIAG
unsigned int gpu_async_split_stats[4];	/* hazard meets, barriers, A waits for B, B waits for A */
#endif

static void split_publish(volatile uint32_t *p, uint32_t v)
{
  RBARRIER();	/* this reader's ring reads before the space they used can be freed */
  CHAOS(2);
  slock_lock(s_lock);
  *p = v;
  scond_broadcast(s_cond);
  slock_unlock(s_lock);
}

/* wait until *p has reached target (positions wrap: signed difference) */
static void split_wait_pos(volatile uint32_t *p, uint32_t target, int stat)
{
  slock_lock(s_lock);
  if ((int32_t)(*p - target) < 0) {
    BP_GT_BEGIN();
    STAT(gpu_async_split_stats[stat]++);
    while ((int32_t)(*p - target) < 0 && !b_exit)
      scond_wait(s_cond, s_lock);
    BP_GT_END(stat == 3 ? GT_B_WAIT : GT_A_SWAIT);	/* stat 3: thread B waiting for A, else A waiting for B */
  }
  (void)stat;
  slock_unlock(s_lock);
}

/* pos_used = the slower reader; wakes a producer waiting for space or for a position. Both threads call this
 * after publishing their own position; reading a_pos/b_pos under agpu->lock means whichever thread takes the
 * lock last sees both final positions, and pos_used only moves forward, so a thread that read an older
 * position can't pull it back. */
static void split_update_used(struct psx_gpu_async *agpu)
{
  uint32_t u;
  slock_lock(agpu->lock);
  u = (int32_t)(a_pos - b_pos) < 0 ? a_pos : b_pos;
  if ((int32_t)(u - agpu->pos_used) > 0) {
    agpu->pos_used = u;
    switch (agpu->wait_mode) {
      case waitmode_target:
        if ((int32_t)(agpu->pos_used - agpu->pos_target) < 0)
          break;
        // fallthrough
      case waitmode_progress:
        agpu->wait_mode = waitmode_none;
        scond_signal(agpu->cond_add);
        break;
      default:
        break;
    }
  }
  slock_unlock(agpu->lock);
}

int renderer_split_check_ab(int b, int sx, int sy, int sw, int sh, int dx, int dy, int dw, int dh);
void renderer_split_note_ab(int b, int sx, int sy, int sw, int sh, int dx, int dy, int dw, int dh);

/* a DMA write's rows (phase -1: all, else only rows with (y & 1) == phase); returns the words it spans */
static int dma_write_rows(struct psx_gpu *gpu, const union cmd_dma_write *cmd, uint32_t pos, uint32_t r6,
    int phase)
{
  int x = cmd->x, y = cmd->y, w = cmd->w, h = cmd->h;
  struct psx_gpu_async *agpu = gpu->async;
  uint16_t *vram = gpu->vram;
  int stride = (w + 1) / 2;
  int done = 0;

  pos += sizeof(*cmd) / 4u;
  done += sizeof(*cmd) / 4u;
  for (; h > 0; h--, y++) {
    if (stride > AGPU_BUF_LEN - pos) {
      done += AGPU_BUF_LEN - pos;
      pos = 0;
    }
    y &= 511;
    if (phase < 0 || !((y ^ phase) & 1))
      do_vram_line(vram, x, y, (uint16_t *)&agpu->cmd_buffer[pos], w, 0, r6);
    pos += stride;
    done += stride;
  }
  return done;
}

/* a VRAM copy with source and destination apart and not wrapping: each instance copies its destination rows */
static void vram_copy_rows(uint16_t *vram, const uint32_t *ex, int phase,
    uint32_t sx, uint32_t sy, uint32_t dx, uint32_t dy, uint32_t w, uint32_t h)
{
  uint16_t msb = HTOLE16(ex[6] << 15);
  uint32_t x, y;
  for (y = 0; y < h; y++) {
    uint32_t dyy = (dy + y) & 0x1ff;
    uint16_t *dst;
    const uint16_t *src;
    if ((dyy ^ phase) & 1)
      continue;
    dst = VRAM_MEM_XY(vram, dx, dyy);
    src = VRAM_MEM_XY(vram, sx, (sy + y) & 0x1ff);
    if (msb)
      for (x = 0; x < w; x++)
        dst[x] = src[x] | msb;
    else
      memcpy(dst, src, w * 2);
  }
}

/* gpulib's VRAM operation at list for instance b: 1 done (*len words), 0 the instances must meet first,
 * -1 needs the full barrier (thread A does it alone: overlapping or wrapping copies, row order matters) */
static int split_vram_op(struct psx_gpu *gpu, int b, uint32_t *ex, const void *list, uint32_t ringpos, int cmd,
    int *len)
{
  if (cmd == FAKECMD_DMA_WRITE) {
    const union cmd_dma_write *c = list;
    if (renderer_split_check_ab(b, 0, 0, 0, 0, c->x, c->y, c->w, c->h))
      return 0;
    *len = dma_write_rows(gpu, c, ringpos, ex[6] & 3, b);
    renderer_split_note_ab(b, 0, 0, 0, 0, c->x, c->y, c->w, c->h);
    return 1;
  } else {
    const uint32_t *params = list;
    const uint32_t sx =  LE32TOH(params[1]) & 0x3FF;
    const uint32_t sy = (LE32TOH(params[1]) >> 16) & 0x1FF;
    const uint32_t dx =  LE32TOH(params[2]) & 0x3FF;
    const uint32_t dy = (LE32TOH(params[2]) >> 16) & 0x1FF;
    uint32_t w =  ((LE32TOH(params[3]) - 1) & 0x3FF) + 1;
    uint32_t h = (((LE32TOH(params[3]) >> 16) - 1) & 0x1FF) + 1;
    if (sx + w > 1024 || dx + w > 1024 || sy + h > 512 || dy + h > 512 ||
        (sx < dx + w && dx < sx + w && sy < dy + h && dy < sy + h))
      return -1;
    if (renderer_split_check_ab(b, sx, sy, w, h, dx, dy, w, h))
      return 0;
    vram_copy_rows(gpu->vram, ex, b, sx, sy, dx, dy, w, h);
    renderer_split_note_ab(b, sx, sy, w, h, dx, dy, w, h);
    *len = 4;
    return 1;
  }
}

static STRHEAD_RET_TYPE gpu_async_thread_b(void *unused)
{
  struct psx_gpu *gpup = &gpu;
  struct psx_gpu_async *agpu = gpup->async;
  uint32_t seen_seq = bar_seq, bar_at = 0, *ex_b = split_ex_b;
  int pend_hazard = 0, pend_bar = 0;

  while (!b_exit)
  {
    int len, pos, done, cycles_dummy = 0, cmd = -1;
    if (pend_hazard) {
      split_wait_pos(&a_pos, b_pos, 3);
      renderer_split_sync_b(1);
      pend_hazard = 0;
    }
    if (pend_bar) {
      BP_GT_BEGIN();
      slock_lock(s_lock);
      while (!(bar_seq != seen_seq && bar_pos == bar_at) && !b_exit)
        scond_wait(s_cond, s_lock);
      BP_GT_END(GT_B_WAIT);
      seen_seq = bar_seq;
      b_pos = bar_end;
      scond_broadcast(s_cond);
      slock_unlock(s_lock);
      renderer_split_sync_b(0);
      split_update_used(agpu);
      pend_bar = 0;
      continue;
    }
    len = RDPOS(agpu->pos_added) - b_pos;
    if (len <= 0) {
      BP_GT_BEGIN();
      slock_lock(s_lock);
      if (RDPOS(agpu->pos_added) == b_pos && !b_exit)
        scond_wait_timeout(s_cond, s_lock, 2000);	/* A's moves wake B; adds that don't kick A wait for this */
      slock_unlock(s_lock);
      BP_GT_END(GT_B_IDLE);
      continue;
    }
    pos = b_pos & AGPU_BUF_MASK;
    len = min(len, AGPU_BUF_LEN - pos);
    RBARRIER();	/* pos_added read without a lock, then the commands it covers */
    CHAOS(2);
    done = renderer_b_do_cmd_list(agpu->cmd_buffer + pos, len, ex_b, &cycles_dummy, &cycles_dummy, &cmd);
    if (done != len) {
      const void *list = agpu->cmd_buffer + pos + done;
      switch (cmd) {
        case SPLIT_HAZARD:
          pend_hazard = 1;
          break;
        case 0x80 ... 0x9f:
        case FAKECMD_DMA_WRITE: {
          int l, r = split_vram_op(gpup, 1, ex_b, list, pos + done, cmd, &l);
          if (r > 0)
            done += l;
          else if (r == 0)
            pend_hazard = 1;
          else {
            pend_bar = 1;
            bar_at = b_pos + done;
          }
          break;
        }
        case FAKECMD_SNAP:
          pend_bar = 1;
          bar_at = b_pos + done;
          break;
        case FAKECMD_SCREEN_CHANGE: {
          const union cmd_screen_change *c = list;
          struct psx_gpu_screen screen = gpup->screen;
          screen.x = c->x; screen.y = c->y;
          screen.hres = c->hres; screen.vres = c->vres;
          screen.src_x = c->src_x; screen.src_y = c->src_y;
          renderer_b_notify_screen_change(&screen);
          done += sizeof(*c) / 4;
          break;
        }
        case FAKECMD_SET_INTERLACE: {
          const union cmd_set_interlace *c = list;
          renderer_b_set_interlace(c->enable, c->is_odd);
          done += sizeof(*c) / 4;
          break;
        }
        case FAKECMD_BREAK:
          done += sizeof(struct cmd_break) / 4;
          break;
        default:
          assert(0);
          if (!done)
            done = 1;
          break;
      }
    }
    if (done) {
      split_publish(&b_pos, b_pos + done);
      split_update_used(agpu);
    }
  }
  STRHEAD_RETURN();
}

static void gpu_async_split_stop(void)
{
  if (b_thread) {
    b_exit = 1;
    slock_lock(s_lock);
    scond_broadcast(s_cond);
    slock_unlock(s_lock);
    sthread_join(b_thread);
    b_thread = NULL;
  }
  if (split_active)
    renderer_split_enable(0);
  split_active = 0;
}

/* both GPU threads idle (caller synced); on: start B and switch both instances to half the lines, off: stop B */
static void gpu_async_split_set(struct psx_gpu *gpu, int on)
{
  struct psx_gpu_async *agpu = gpu->async;
  if (!agpu || on == split_active)
    return;
  if (!on) {
    gpu_async_split_stop();
    return;
  }
  if (!renderer_split_possible())
    return;
  if (!s_lock) {
    s_lock = slock_new();
    s_cond = scond_new();
  }
  a_pos = b_pos = agpu->pos_used;
  renderer_split_enable(1);	/* renderer_split_on: from here renderer calls outside thread A reach both */
  renderer_sync_ecmds(agpu->ex_regs);
  renderer_notify_screen_change(&gpu->screen);
  memcpy(split_ex_b, agpu->ex_regs, sizeof(split_ex_b));
  split_active = 1;
  if (!b_thread) {
    b_exit = 0;
    b_thread = pcsxr_sthread_create(gpu_async_thread_b, PCSXRT_GPU2);
    if (!b_thread) {
      split_active = 0;
      renderer_split_enable(0);
    }
  }
}

/* the emu thread changed agpu->ex_regs while both GPU threads are idle (pos_used == pos_added, so B has
 * finished with its copy): B's copy follows. B reads it only after its next pos_added load and RBARRIER, and the
 * producer's BARRIER before publishing pos_added orders this copy before that store. */
static void split_sync_ex_b(const struct psx_gpu_async *agpu)
{
  if (split_active)
    memcpy(split_ex_b, agpu->ex_regs, sizeof(split_ex_b));
}
#endif

/* frontend (via gpulib_split): split unai rendering over two GPU threads; 1 when active */
int gpu_async_split(struct psx_gpu *gpu, int on)
{
#ifdef GPU_DUAL
  if (!gpu->async)
    return 0;
  gpu_async_sync(gpu);
  gpu_async_split_set(gpu, on);
  return split_active;
#else
  (void)gpu; (void)on;
  return 0;
#endif
}

static STRHEAD_RET_TYPE gpu_async_thread(void *unused)
{
  struct psx_gpu *gpup = &gpu;
  struct psx_gpu_async *agpu = gpup->async;
  int renderer_dirty = 0;
#ifdef GPU_DUAL
  int pend_hazard = 0;
#else
  const int split_active = 0;
  const uint32_t a_pos = 0;
#endif

  assert(agpu);
  STAT(gpu_async_stats[3]++);
  slock_lock(agpu->lock);
  while (!agpu->exit)
  {
    uint32_t rd = split_active ? a_pos : agpu->pos_used;
    int len = RDPOS(agpu->pos_added) - rd;
    int pos = rd & AGPU_BUF_MASK;
    int done, cycles_dummy = 0, cmd = -1;
    assert(len >= 0);
#ifdef GPU_DUAL
    if (split_active && pend_hazard) {
      slock_unlock(agpu->lock);
      split_wait_pos(&b_pos, a_pos, 2);
      renderer_split_sync_a(1);
      pend_hazard = 0;
      slock_lock(agpu->lock);
      continue;
    }
    if (split_active && len == 0 && !renderer_dirty && b_pos != a_pos) {
      /* B still drawing: the GPU is idle only when both are done */
      slock_unlock(agpu->lock);
      split_wait_pos(&b_pos, a_pos, 2);
      slock_lock(agpu->lock);
      continue;
    }
#endif
    if (len == 0 && !renderer_dirty) {
#ifdef GPU_DUAL
      if (split_active && (int32_t)(a_pos - agpu->pos_used) > 0)
        agpu->pos_used = a_pos;	/* both done (b_pos == a_pos): nothing outstanding */
#endif
      switch (agpu->wait_mode) {
        case waitmode_full:
        case waitmode_target:
        case waitmode_progress:
          agpu->wait_mode = waitmode_none;
          scond_signal(agpu->cond_add);
          break;
        case waitmode_none:
          break;
        default:
          assert(0);
      }
#ifdef GPU_DUAL
      renderer_split_in_a = 0;	/* idle: the emu thread may call the renderers (both instances) */
#endif
      CHAOS(3);	/* about to go idle */
      agpu->idle = 1;
      STAT(gpu_async_stats[1]++);
      //agpu_log(&gpu, "%u/%u sleep\n", agpu->pos_used, RDPOS(agpu->pos_added));
      {
        BP_GT_BEGIN();
        scond_wait(agpu->cond_use, agpu->lock);
        BP_GT_END(GT_A_IDLE);
      }
      continue;
    }
#ifdef GPU_DUAL
    renderer_split_in_a = split_active;
#endif
    slock_unlock(agpu->lock);

    if (len == 0 && renderer_dirty) {
      renderer_flush_queues();
      renderer_dirty = 0;
      STAT(gpu_async_stats[4]++);
      slock_lock(agpu->lock);
      continue;
    }

    len = min(len, AGPU_BUF_LEN - pos);
    RBARRIER();	/* pos_added read above, then the commands it covers */
    CHAOS(2);
    done = renderer_do_cmd_list(agpu->cmd_buffer + pos, len, agpu->ex_regs,
             &cycles_dummy, &cycles_dummy, &cmd);
    renderer_dirty |= done;
    if (done != len) {
      const void *list = agpu->cmd_buffer + pos + done;
#ifdef GPU_DUAL
      uint32_t at = rd + done;
      int barrier = 0, handled = 0;
      if (split_active && (cmd == FAKECMD_DMA_WRITE || (cmd >= 0x80 && cmd <= 0x9f))) {
        /* uploads and VRAM copies split by rows like drawing; a meeting if they touch outstanding work */
        int l, r = split_vram_op(gpup, 0, agpu->ex_regs, list, pos + done, cmd, &l);
        handled = r >= 0;
        if (r > 0)
          done += l;
        else if (r == 0) {
          pend_hazard = 1;
          STAT(gpu_async_split_stats[0]++);
        }
      }
      barrier = split_active && !handled && (cmd == FAKECMD_SNAP || (cmd >= 0x80 && cmd <= 0x9f));
      if (barrier) {	/* B must have drawn everything before it */
        STAT(gpu_async_split_stats[1]++);
        split_wait_pos(&b_pos, at, 2);
      }
      if (!handled)
#endif
      switch (cmd) {
#ifdef GPU_DUAL
        case SPLIT_HAZARD:
          pend_hazard = 1;
          STAT(gpu_async_split_stats[0]++);
          break;
#endif
        case 0x80 ... 0x9f:
          done += do_vram_copy(gpup->vram, agpu->ex_regs, list);
          break;
        case FAKECMD_SCREEN_CHANGE:
          done += do_notify_screen_change(gpup, list);
          break;
        case FAKECMD_SET_INTERLACE:
          done += do_set_interlace(gpup, list);
          renderer_dirty = 0;
          break;
        case FAKECMD_DMA_WRITE:
          done += do_dma_write(gpup, list, pos + done);
          renderer_dirty = 0;
          break;
        case FAKECMD_SNAP:
          done += do_snap(gpup, list);
          renderer_dirty = 0;
          break;
        case FAKECMD_BREAK:
          done += sizeof(struct cmd_break) / 4;
          renderer_flush_queues();
          renderer_dirty = 0;
          break;
        default:
          assert(0);
          if (!done)
            done = 1;
          break;
      }
#ifdef GPU_DUAL
      if (barrier) {	/* release B past it */
        renderer_split_sync_a(0);
        slock_lock(s_lock);
        bar_pos = at;
        bar_end = rd + done;
        bar_seq++;
        scond_broadcast(s_cond);
        slock_unlock(s_lock);
      }
#endif
    }

#ifdef GPU_DUAL
    if (split_active) {
      if (done)
        split_publish(&a_pos, a_pos + done);
      split_update_used(agpu);
      STAT(gpu_async_stats[4]++);
      slock_lock(agpu->lock);
      continue;
    }
#endif
    assert(done > 0);
    RBARRIER();	/* the ring reads before the producer may overwrite them (it reads pos_used without the lock) */
    CHAOS(2);
    STAT(gpu_async_stats[4]++);
    slock_lock(agpu->lock);
    agpu->pos_used += done;
    switch (agpu->wait_mode) {
      case waitmode_target:
        if ((int32_t)(agpu->pos_used - agpu->pos_target) < 0)
          break;
        // fallthrough
      case waitmode_progress:
        agpu->wait_mode = waitmode_none;
        scond_signal(agpu->cond_add);
        break;
      default:
        break;
    }
  }
  slock_unlock(agpu->lock);
  STRHEAD_RETURN();
}

/* snapshot flips: the emu thread queues the flip instead of waiting for the GPU thread to finish drawing the
 * displayed area; the GPU thread hands the display to the frontend (gpu_async_snap_cb) when it gets there, after
 * every earlier command and before any later one. */
void (*gpu_async_snap_cb)(const void *vram, int ofs, int w, int h, int sstride, int flags);
#ifdef WIIU_DIAG
unsigned int gpu_async_snaps;
#endif
int gpu_async_snap_depth = 1;
static uint32_t snap_last_pos;
static int snap_last_valid;
static void do_scanout_wait(struct psx_gpu *gpu, int check_ret, uint32_t target);

int gpu_async_queue_snap(struct psx_gpu *gpu, int ofs, int w, int h, int sstride, int flags)
{
  struct psx_gpu_async *agpu = gpu->async;
  union cmd_snap cmd;

  if (!agpu || !gpu_async_snap_cb)
    return 0;
  // at most gpu_async_snap_depth flips outstanding (1: the previous one taken first), so a busy GPU thread
  // doesn't let the emu thread run frames ahead of the picture (the old flip waited for its own frame instead)
  if (gpu_async_snap_depth > 0 && snap_last_valid &&
      (int32_t)(RDPOS(agpu->pos_used) - snap_last_pos) <= 0)
    do_scanout_wait(gpu, 1, snap_last_pos + 1);
  memset(&cmd, 0, sizeof(cmd));
  cmd.cmd = HTOLE32(FAKECMD_SNAP << 24);
  cmd.ofs = ofs;
  cmd.w = w;
  cmd.h = h;
  cmd.sstride = sstride;
  cmd.flags = flags;
  do_add_with_wait(agpu, cmd.u32s, sizeof(cmd) / 4);
  // position of the snap's first word (do_add may have padded the ring's end before it)
  snap_last_pos = agpu->pos_added - sizeof(cmd) / 4;
  snap_last_valid = 1;
  run_thread(agpu);
  return 1;
}

static int do_snap(struct psx_gpu *gpu, const union cmd_snap *cmd)
{
  renderer_flush_queues();
  STAT(gpu_async_snaps++);
  {
    BP_GT_BEGIN();
    gpu_async_snap_cb(gpu->vram, cmd->ofs, cmd->w, cmd->h, cmd->sstride, cmd->flags);
    BP_GT_END(GT_A_SNAP);
  }
  return sizeof(*cmd) / 4;
}

void gpu_async_notify_screen_change(struct psx_gpu *gpu)
{
  struct psx_gpu_async *agpu = gpu->async;
  union cmd_screen_change cmd;

  if (!agpu)
    return;
  if (RDPOS(agpu->idle) && agpu->pos_added == RDPOS(agpu->pos_used)) {
    renderer_notify_screen_change(&gpu->screen);
    return;
  }
  cmd.cmd = HTOLE32(FAKECMD_SCREEN_CHANGE << 24);
  cmd.x = gpu->screen.x;
  cmd.y = gpu->screen.y;
  cmd.hres = gpu->screen.hres;
  cmd.vres = gpu->screen.vres;
  cmd.src_x = gpu->screen.src_x;
  cmd.src_y = gpu->screen.src_y;
  do_add_with_wait(gpu->async, cmd.u32s, sizeof(cmd) / 4);
}

static int noinline do_notify_screen_change(struct psx_gpu *gpu,
    const union cmd_screen_change *cmd)
{
  struct psx_gpu_screen screen = gpu->screen;
  screen.x = cmd->x;
  screen.y = cmd->y;
  screen.hres = cmd->hres;
  screen.vres = cmd->vres;
  screen.src_x = cmd->src_x;
  screen.src_y = cmd->src_y;
  renderer_notify_screen_change(&screen);
  return sizeof(*cmd) / 4;
}

void gpu_async_set_interlace(struct psx_gpu *gpu, int enable, int is_odd)
{
  struct psx_gpu_async *agpu = gpu->async;
  union cmd_set_interlace cmd;

  if (!agpu)
    return;
  if (RDPOS(agpu->idle) && agpu->pos_added == RDPOS(agpu->pos_used)) {
    renderer_flush_queues();
    renderer_set_interlace(enable, is_odd);
    return;
  }
  cmd.cmd = HTOLE32(FAKECMD_SET_INTERLACE << 24);
  cmd.enable = enable;
  cmd.is_odd = is_odd;
  do_add_with_wait(gpu->async, cmd.u32s, sizeof(cmd) / 4);
}

static int do_set_interlace(struct psx_gpu *gpu,
    const union cmd_set_interlace *cmd)
{
  renderer_flush_queues();
  renderer_set_interlace(cmd->enable, cmd->is_odd);
  return sizeof(*cmd) / 4;
}

static int do_dma_write(struct psx_gpu *gpu,
    const union cmd_dma_write *cmd, uint32_t pos)
{
  int x = cmd->x, y = cmd->y, w = cmd->w, h = cmd->h;
  struct psx_gpu_async *agpu = gpu->async;
  uint32_t r6 = agpu->ex_regs[6] & 3;
  uint16_t *vram = gpu->vram;
  int stride = (w + 1) / 2;
  int done = 0;

  renderer_flush_queues();

  pos += sizeof(*cmd) / 4u;
  done += sizeof(*cmd) / 4u;
  assert(pos <= AGPU_BUF_LEN);
  for (; h > 0; h--, y++) {
    if (stride > AGPU_BUF_LEN - pos) {
      done += AGPU_BUF_LEN - pos;
      pos = 0;
    }

    y &= 511;
    do_vram_line(vram, x, y, (uint16_t *)&agpu->cmd_buffer[pos], w, 0, r6);
    pos += stride;
    done += stride;
  }
  renderer_update_caches(x, cmd->y, w, cmd->h, 0);
  return done;
}

static void gpu_async_sync_nocheck(struct psx_gpu *gpu)
{
  struct psx_gpu_async *agpu = gpu->async;

  if (!agpu || (RDPOS(agpu->idle) && agpu->pos_added == RDPOS(agpu->pos_used)))
    return;
  agpu_log(gpu, "agpu: sync %d\n", agpu->pos_added - agpu->pos_used);
  STAT(gpu_async_stats[3]++);
  slock_lock(agpu->lock);
  if (agpu->idle && agpu->pos_added != RDPOS(agpu->pos_used)) {
    agpu_log(gpu, "agpu: idle %d\n", agpu->pos_added - agpu->pos_used);
    run_thread_nolock(agpu);
  }
  if (!agpu->idle) {
    assert(agpu->wait_mode == waitmode_none);
    agpu->wait_mode = waitmode_full;
    {
      BP_GWAIT_BEGIN();
      STAT(gpu_async_stats[2]++);
      scond_wait(agpu->cond_add, agpu->lock);
      BP_GWAIT_END(gpu_async_sync_reason == 1 ? GW_XFER : gpu_async_sync_reason == 2 ? GW_SCANOUT : GW_SYNC);
    }
  }
  slock_unlock(agpu->lock);
  assert(agpu->pos_added == agpu->pos_used);
  assert(agpu->idle);
}

void gpu_async_sync(struct psx_gpu *gpu)
{
  struct psx_gpu_async *agpu = gpu->async;

  if (!agpu)
    return;
  if (!RDPOS(agpu->idle) || agpu->pos_added != RDPOS(agpu->pos_used))
    gpu_async_sync_nocheck(gpu);

  if (unlikely(agpu->delayed_flip.src_x != -1)) {
    int src_x = agpu->delayed_flip.src_x;
    agpu_log(gpu, "agpu: delayed_flip 2\n");
    agpu->delayed_flip.src_x = -1;
    vout_update(gpu, src_x, agpu->delayed_flip.src_y);
  }
}

static int calc_scanout_wait(struct psx_gpu *gpu, int so_x0, int so_y0,
    uint32_t *pos_to)
{
  struct psx_gpu_async *agpu = gpu->async;
  int so_x1 = so_x0 + gpu->screen.hres, so_y1 = so_y0 + gpu->screen.vres;
  uint32_t pos;
  int c, i;

  pos = RDPOS(agpu->pos_used);
  if (RDPOS(agpu->idle) && agpu->pos_added == pos)
    return 0;
  i = agpu->pos_area;
  if (agpu->idle)
    // unlikely but possible - do a full sync
    return -1;
  if (so_x1 > 1024 || so_y1 > 512) {
    agpu_log(gpu, "agpu: wrap %d,%d %dx%d\n",
      so_x0, so_y0, so_x1 - so_x0, so_y1 - so_y0);
    return -1;
  }
  else if (agpu->draw_areas[(i+1) & AGPU_AREAS_MASK].pos > pos) {
    agpu_log(gpu, "agpu: oldest draw area %d > %d\n",
      agpu->draw_areas[(i+1) & AGPU_AREAS_MASK].pos, pos);
    return -1;
  }

  for (c = 0, i = agpu->pos_area; c < AGPU_AREAS_CNT;
       c++, i = (i - 1) & AGPU_AREAS_MASK)
  {
    int area_x0 = agpu->draw_areas[i].x0, area_y0 = agpu->draw_areas[i].y0;
    int area_x1 = agpu->draw_areas[i].x1, area_y1 = agpu->draw_areas[i].y1;
    if (so_x1 <= area_x0 || area_x1 <= so_x0)
      /* no x intersect */;
    else if (so_y1 <= area_y0 || area_y1 <= so_y0)
      /* no y intersect */;
    else {
      agpu_log(gpu, "agpu: scanout #%d %d,%d %dx%d hit %d,%d %dx%d\n",
        c, so_x0, so_y0, so_x1 - so_x0, so_y1 - so_y0,
        area_x0, area_y0, area_x1 - area_x0, area_y1 - area_y0);
      break;
    }
    pos = RDPOS(agpu->pos_used);
    if (pos >= agpu->draw_areas[i].pos)
      return 0;
  }
  if (c == 0)
    // newest drawing area hits the scanout - full sync
    return -1;

  i = (i + 1) & AGPU_AREAS_MASK;
  *pos_to = agpu->draw_areas[i].pos + 1;
  return 1;
}

static void do_scanout_wait(struct psx_gpu *gpu, int check_ret, uint32_t target)
{
  struct psx_gpu_async *agpu = gpu->async;
  if (check_ret == 1) {
    agpu_log(gpu, "agpu: wait %d/%d @ %u/%u\n",
        target - RDPOS(agpu->pos_used), agpu->pos_added -
        RDPOS(agpu->pos_used), RDPOS(agpu->pos_used), agpu->pos_added);
    STAT(gpu_async_stats[3]++);
    slock_lock(agpu->lock);
    if (!agpu->idle && (int32_t)(agpu->pos_used - target) < 0) {
      assert(agpu->wait_mode == waitmode_none);
      agpu->pos_target = target;
      agpu->wait_mode = waitmode_target;
      {
        BP_GWAIT_BEGIN();
        STAT(gpu_async_stats[2]++);
        scond_wait(agpu->cond_add, agpu->lock);
        BP_GWAIT_END(GW_SCANOUT);
      }
    }
    slock_unlock(agpu->lock);
  }
  else {
    SYNC_REASON(2);	/* scan-out area unknown: full sync, charged to GW_SCANOUT */
    gpu_async_sync_nocheck(gpu);
    SYNC_REASON(0);
  }
}

int gpu_async_sync_scanout(struct psx_gpu *gpu)
{
  struct psx_gpu_async *agpu = gpu->async;
  uint32_t target = 0;
  int ret;

  if (!agpu)
    return 0;
  ret = calc_scanout_wait(gpu, gpu->screen.src_x, gpu->screen.src_y, &target);
  if (ret == 0)
    return 0;
  if (gpu->frameskip.set || gpu_async_flip_mode == 3) {
    // delay. Could do it without fskip also, but that would cause frame/input lag
    if (agpu->delayed_flip.src_x != -1)
      agpu_log(gpu, "agpu: missed delayed_flip?\n");
    agpu->delayed_flip.src_x = gpu->screen.src_x;
    agpu->delayed_flip.src_y = gpu->screen.src_y;
    return 1;
  }
  do_scanout_wait(gpu, ret, target);
  return 0;
}

void gpu_async_try_delayed_flip(struct psx_gpu *gpu, int force)
{
  struct psx_gpu_async *agpu = gpu->async;
  uint32_t target = 0;
  int check_ret = 0;

  if (!agpu || agpu->delayed_flip.src_x == -1)
    return;
  check_ret = calc_scanout_wait(gpu, gpu->screen.src_x, gpu->screen.src_y, &target);
  if (force) {
    do_scanout_wait(gpu, check_ret, target);
    check_ret = 0;
  }
  if (check_ret == 0) {
    int src_x = agpu->delayed_flip.src_x;
    agpu_log(gpu, "agpu: delayed_flip %d\n", force);
    agpu->delayed_flip.src_x = -1;
    vout_update(gpu, src_x, agpu->delayed_flip.src_y);
  }
}

void gpu_async_sync_ecmds(struct psx_gpu *gpu)
{
  struct psx_gpu_async *agpu = gpu->async;
  if (!agpu)
    return;
  if (RDPOS(agpu->idle) && agpu->pos_added == RDPOS(agpu->pos_used)) {
    memcpy(agpu->ex_regs + 1, gpu->ex_regs + 1, 6*4);
    add_draw_area_e(agpu, agpu->pos_added, 0, gpu->ex_regs);
    renderer_sync_ecmds(agpu->ex_regs);
    split_sync_ex_b(agpu);
    return;
  }
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
  uint32_t i, ecmds[8];
  for (i = 1; i <= 6; i++)
    ecmds[i] = HTOLE32(gpu->ex_regs[i]);
#else
  const uint32_t *ecmds = gpu->ex_regs;
#endif
  do_add_with_wait(agpu, ecmds + 1, 6);
}

static void psx_gpu_async_free(struct psx_gpu_async *agpu)
{
  agpu->exit = 1;
  if (agpu->lock) {
    STAT(gpu_async_stats[3]++);
    slock_lock(agpu->lock);
    if (agpu->cond_use)
      scond_signal(agpu->cond_use);
    slock_unlock(agpu->lock);
  }
  if (agpu->thread) {
    sthread_join(agpu->thread);
    agpu->thread = NULL;
  }
  if (agpu->cond_add) { scond_free(agpu->cond_add); agpu->cond_add = NULL; }
  if (agpu->cond_use) { scond_free(agpu->cond_use); agpu->cond_use = NULL; }
  if (agpu->lock)     { slock_free(agpu->lock); agpu->lock = NULL; }
  free(agpu);
}

void gpu_async_stop(struct psx_gpu *gpu)
{
  if (gpu->async) {
    gpu_async_sync(gpu);
#ifdef GPU_DUAL
    gpu_async_split_stop();
#endif
    psx_gpu_async_free(gpu->async);
    gpu->async = NULL;
  }
  snap_last_valid = 0;
}

void gpu_async_enable(struct psx_gpu *gpu, int enable)
{
  struct psx_gpu_async *agpu;
  if (enable < 0)
    enable = pcsxr_sthread_core_count > 1;
  if (!gpu->async == !enable)
    return;
  if (!enable) {
    gpu_async_stop(gpu);
    return;
  }

  assert(AGPU_DMA_MAX <= AGPU_BUF_LEN / 2);

  agpu = calloc(1, sizeof(*agpu));
  snap_last_valid = 0;
  if (agpu) {
    agpu->delayed_flip.src_x = -1;
    agpu->delayed_flip.src_y = -1;
    agpu->lock = slock_new();
    agpu->cond_add = scond_new();
    agpu->cond_use = scond_new();
    if (agpu->lock && agpu->cond_add && agpu->cond_use) {
      gpu->async = agpu;
      agpu->thread = pcsxr_sthread_create(gpu_async_thread, PCSXRT_GPU);
    }
    if (agpu->thread) {
      gpu_async_sync_ecmds(gpu);
      return;
    }
  }

  SysPrintf("gpu thread init failed\n");
  gpu->async = NULL;
  if (agpu)
    psx_gpu_async_free(agpu);
}

#ifdef WIIU_DIAG
/* diag builds (bench stall watchdog): the queue's state (positions, idle, wait mode, snapshot, split) */
int gpu_async_dbg(uint32_t *out)
{
  struct psx_gpu_async *agpu = gpu.async;
  if (!agpu)
    return 0;
  out[0] = agpu->pos_added;
  out[1] = agpu->pos_used;
  out[2] = agpu->idle;
  out[3] = agpu->wait_mode;
  out[4] = snap_last_valid ? snap_last_pos : 0xffffffffu;
#ifdef GPU_DUAL
  out[5] = split_active;
  out[6] = a_pos;
  out[7] = b_pos;
#else
  out[5] = out[6] = out[7] = 0;
#endif
  return 1;
}
#endif

// vim:shiftwidth=2:expandtab
