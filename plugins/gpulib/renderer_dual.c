/* BUILTIN_GPU=dual: peops and unai linked together, chosen at renderer_init (one per loaded game) from
 * gpu_dual_unai, which a frontend sets before loading a game. Lets one bench binary A/B the renderers. */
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

int gpu_dual_unai;		/* requested: 0 peops, 1 unai */
static int active, inited;

static int sel(void)
{
	return inited ? active : gpu_dual_unai;
}

#define CALL(f, ...) (sel() ? unai_##f(__VA_ARGS__) : peops_##f(__VA_ARGS__))

int renderer_do_cmd_list(uint32_t *list, int count, uint32_t *ex_regs, int *cycles_sum, int *cycles_last,
			 int *last_cmd)
{
	return CALL(renderer_do_cmd_list, list, count, ex_regs, cycles_sum, cycles_last, last_cmd);
}

int renderer_init(void)
{
	active = gpu_dual_unai;
	inited = 1;
	return active ? unai_renderer_init() : peops_renderer_init();
}

void renderer_finish(void)
{
	if (sel())
		unai_renderer_finish();
	else
		peops_renderer_finish();
	inited = 0;
}

void renderer_sync_ecmds(uint32_t *ecmds) { CALL(renderer_sync_ecmds, ecmds); }
void renderer_update_caches(int x, int y, int w, int h, int sc) { CALL(renderer_update_caches, x, y, w, h, sc); }
void renderer_flush_queues(void) { sel() ? unai_renderer_flush_queues() : peops_renderer_flush_queues(); }
void renderer_set_interlace(int enable, int is_odd) { CALL(renderer_set_interlace, enable, is_odd); }
void renderer_set_config(const struct rearmed_cbs *config) { CALL(renderer_set_config, config); }
void renderer_notify_screen_change(const struct psx_gpu_screen *s) { CALL(renderer_notify_screen_change, s); }
