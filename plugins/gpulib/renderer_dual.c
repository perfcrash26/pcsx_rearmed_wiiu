/* BUILTIN_GPU=dual: peops and unai linked together, chosen at renderer_init (one per loaded game) from
 * gpu_dual_unai, which a frontend sets before loading a game.
 *
 * Split rendering (unai only, turned on by the frontend through gpulib_split): a second unai instance (unaib,
 * gpulib_if_b.cpp) draws the odd lines on its own thread (gpu_async.c) while the first draws the even ones.
 * gpu_async runs the two command streams; the calls made here from anywhere else (the emu thread while the GPU
 * threads are idle, setup) go to both instances, except from inside the first GPU thread (renderer_split_in_a),
 * where unaib's own thread does its share. */
#include <stdint.h>
#include "gpu.h"

#define DECL(p) \
	int  p##_renderer_do_cmd_list(uint32_t *list, int count, uint32_t *ex_regs, int *cycles_sum, \
				      int *cycles_last, int *last_cmd); \
	int  p##_renderer_init(void); \
	void p##_renderer_finish(void); \
	void p##_renderer_sync_ecmds(uint32_t *ecmds); \
	void p##_renderer_update_caches(int x, int y, int w, int h, int state_changed); \
	void p##_renderer_flush_queues(void); \
	void p##_renderer_set_interlace(int enable, int is_odd); \
	void p##_renderer_set_config(const struct rearmed_cbs *config); \
	void p##_renderer_notify_screen_change(const struct psx_gpu_screen *screen);
DECL(peops)
DECL(unai)
DECL(unaib)
void unai_renderer_split_setup(int on, int phase);
void unaib_renderer_split_setup(int on, int phase);
void unai_renderer_split_sync(int hazard);
void unaib_renderer_split_sync(int hazard);
int unai_renderer_split_ok(void);

int gpu_dual_unai;		/* requested: 0 peops, 1 unai */
int renderer_split_on;		/* split active (set by gpu_async via renderer_split_enable) */
int renderer_split_in_a;	/* set by the first GPU thread around its own renderer calls */
static int active, inited;

static int sel(void)
{
	return inited ? active : gpu_dual_unai;
}

#define BOTH() (renderer_split_on && !renderer_split_in_a)
#define CALL2(f, ...) do { if (sel()) { unai_##f(__VA_ARGS__); if (BOTH()) unaib_##f(__VA_ARGS__); } \
			   else peops_##f(__VA_ARGS__); } while (0)

/* gpu_async: can split (unai, no line skipping of its own); turn on/off (both instances idle) */
int renderer_split_possible(void)
{
	return sel() && gpu.state.downscale_enable == 0 && unai_renderer_split_ok();
}

void renderer_split_enable(int on)
{
	renderer_split_on = on;
	unai_renderer_split_setup(on, 0);
	unaib_renderer_split_setup(on, 1);
}

void renderer_split_sync_a(int hazard) { unai_renderer_split_sync(hazard); }
void renderer_split_sync_b(int hazard) { unaib_renderer_split_sync(hazard); }

/* the second GPU thread's instance */
int renderer_b_do_cmd_list(uint32_t *list, int count, uint32_t *ex_regs, int *cycles_sum, int *cycles_last,
			   int *last_cmd)
{
	return unaib_renderer_do_cmd_list(list, count, ex_regs, cycles_sum, cycles_last, last_cmd);
}
void renderer_b_notify_screen_change(const struct psx_gpu_screen *s) { unaib_renderer_notify_screen_change(s); }
void renderer_b_set_interlace(int enable, int is_odd) { unaib_renderer_set_interlace(enable, is_odd); }

int renderer_do_cmd_list(uint32_t *list, int count, uint32_t *ex_regs, int *cycles_sum, int *cycles_last,
			 int *last_cmd)
{
	int r;
	if (!sel())
		return peops_renderer_do_cmd_list(list, count, ex_regs, cycles_sum, cycles_last, last_cmd);
	if (BOTH()) {	/* emu thread, GPU threads idle: state commands into both instances */
		uint32_t ex_b[8];
		int cs = 0, cl = *cycles_last, lc;
		for (r = 0; r < 8; r++)
			ex_b[r] = ex_regs[r];
		unaib_renderer_do_cmd_list(list, count, ex_b, &cs, &cl, &lc);
	}
	return unai_renderer_do_cmd_list(list, count, ex_regs, cycles_sum, cycles_last, last_cmd);
}

int renderer_init(void)
{
	active = gpu_dual_unai;
	inited = 1;
	if (!active)
		return peops_renderer_init();
	unaib_renderer_init();
	return unai_renderer_init();
}

void renderer_finish(void)
{
	if (sel()) {
		unai_renderer_finish();
		unaib_renderer_finish();
	} else
		peops_renderer_finish();
	inited = 0;
}

void renderer_sync_ecmds(uint32_t *ecmds) { CALL2(renderer_sync_ecmds, ecmds); }
void renderer_update_caches(int x, int y, int w, int h, int sc) { CALL2(renderer_update_caches, x, y, w, h, sc); }
void renderer_flush_queues(void) { CALL2(renderer_flush_queues); }
void renderer_set_interlace(int enable, int is_odd) { CALL2(renderer_set_interlace, enable, is_odd); }
/* set_config: both always (B must have the same options before it is ever used) */
void renderer_set_config(const struct rearmed_cbs *config)
{
	if (sel()) {
		unai_renderer_set_config(config);
		unaib_renderer_set_config(config);
	} else
		peops_renderer_set_config(config);
}
void renderer_notify_screen_change(const struct psx_gpu_screen *s) { CALL2(renderer_notify_screen_change, s); }

/* gpulib's split VRAM operations (gpu_async.c): per instance */
int unai_renderer_split_check(int sx, int sy, int sw, int sh, int dx, int dy, int dw, int dh);
int unaib_renderer_split_check(int sx, int sy, int sw, int sh, int dx, int dy, int dw, int dh);
void unai_renderer_split_note(int sx, int sy, int sw, int sh, int dx, int dy, int dw, int dh);
void unaib_renderer_split_note(int sx, int sy, int sw, int sh, int dx, int dy, int dw, int dh);
int renderer_split_check_ab(int b, int sx, int sy, int sw, int sh, int dx, int dy, int dw, int dh)
{
	return b ? unaib_renderer_split_check(sx, sy, sw, sh, dx, dy, dw, dh)
		 : unai_renderer_split_check(sx, sy, sw, sh, dx, dy, dw, dh);
}
void renderer_split_note_ab(int b, int sx, int sy, int sw, int sh, int dx, int dy, int dw, int dh)
{
	if (b)
		unaib_renderer_split_note(sx, sy, sw, sh, dx, dy, dw, dh);
	else
		unai_renderer_split_note(sx, sy, sw, sh, dx, dy, dw, dh);
}
