/*
 * gpu_async split rendering (Wii U port, BUILTIN_GPU=dual): unai on two GPU threads, even and odd lines.
 * Not compiled on its own: gpu_async.c includes it, as both GPU threads share that file's command ring and state.
 * gpu_async_thread (thread A, in gpu_async.c) calls split_wait_pos / split_publish / split_vram_op at its
 * meeting points; thread B is gpu_async_thread_b below.
 */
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
