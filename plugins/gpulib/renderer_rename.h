/* BUILTIN_GPU=dual: force-included into one renderer's objects to give its gpulib interface a prefix
 * (RENDERER_PREFIX=peops -> peops_renderer_init, ...); renderer_dual.c dispatches between the two. */
#ifndef RENDERER_RENAME_H
#define RENDERER_RENAME_H
#define RN2_(p, n) p##_##n
#define RN_(p, n) RN2_(p, n)
#define renderer_do_cmd_list RN_(RENDERER_PREFIX, renderer_do_cmd_list)
#define renderer_init RN_(RENDERER_PREFIX, renderer_init)
#define renderer_finish RN_(RENDERER_PREFIX, renderer_finish)
#define renderer_sync_ecmds RN_(RENDERER_PREFIX, renderer_sync_ecmds)
#define renderer_update_caches RN_(RENDERER_PREFIX, renderer_update_caches)
#define renderer_flush_queues RN_(RENDERER_PREFIX, renderer_flush_queues)
#define renderer_set_interlace RN_(RENDERER_PREFIX, renderer_set_interlace)
#define renderer_set_config RN_(RENDERER_PREFIX, renderer_set_config)
#define renderer_notify_screen_change RN_(RENDERER_PREFIX, renderer_notify_screen_change)
#define renderer_split_setup RN_(RENDERER_PREFIX, renderer_split_setup)
#define renderer_split_sync RN_(RENDERER_PREFIX, renderer_split_sync)
#define renderer_split_check RN_(RENDERER_PREFIX, renderer_split_check)
#define renderer_split_note RN_(RENDERER_PREFIX, renderer_split_note)
#define renderer_split_ok RN_(RENDERER_PREFIX, renderer_split_ok)
#endif
