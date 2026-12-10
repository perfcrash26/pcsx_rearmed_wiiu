/* GX2 present for the Wii U frontends, see present_gx2.c */
#ifndef PRESENT_GX2_H
#define PRESENT_GX2_H
#include <stddef.h>
#include <stdint.h>
/* display filter for the game picture: 0 bilinear (default), 1 nearest, 2 dedither, 3 xbr (xBR-lv2), 4 xbr_hi (xBR on
 * strong edges only), 5 raa (reverse AA); shaders in filters/. present_filter_set redraws the last frame with it. */
#define PRESENT_FILTERS 6
extern volatile int present_filter;
void present_filter_set(int f);
int present_filter_parse(const char *name);	/* by name; unknown -> 0 */
const char *present_filter_name(int f);
/* one line of text (upper case, digits, : - _) over the picture for 2 s */
void present_osd(const char *text);
/* menu overlay: PRESENT_UI_W x PRESENT_UI_H RGBA8 (0xRRGGBBAA, alpha blended over the game, whole screen on TV and
 * GamePad); the buffer is copied at once. NULL hides it. */
#define PRESENT_UI_W 854
#define PRESENT_UI_H 480
void present_ui_show(const uint32_t *rgba);
/* crosshair cursor i (0 red, 1 blue) at picture coordinates x, y in -1..1 (right, down), hidden while a menu is up */
#define PRESENT_CURSORS 2
void present_cursor(int i, int on, float x, float y);
/* GX2 on its own thread on core N (0-2) */
int present_thread_start(int core);
void present_submit_rgb565(const void *data, unsigned w, unsigned h, size_t pitch);
int present_submit_raw(const void *vram, int vram_ofs, int w, int h, int sstride, const void **rows, int *pitch);
/* the same copy done by the GPU (GX2 thread), for single-buffered flips: 0 = not taken, copy on the CPU */
int present_submit_raw_gpu(const void *vram, int vram_ofs, int w, int h, int sstride);
extern int present_gpu_copy;
extern int present_gpu_copy_selftest;
void present_thread_exit(void);

#ifdef WIIU_DIAG
/* diag builds (pcsx_bench): present_gx2_diag.c */
int present_init(void);		/* the unthreaded path (present=1): GX2 on the calling thread */
void present_frame(const void *data, unsigned w, unsigned h, size_t pitch, int rgb565);
void present_shutdown(void);
int present_stats(char *out, int size, uint64_t window_us);
int present_thread_stats(char *out, int size);
int present_thread_active(void);
extern uint32_t present_raw_fmt, present_raw_comp;
extern volatile uint32_t present_gpu_copies, present_gpu_copy_fallbacks;
uint64_t present_gpu_copy_ticks(int reset);
/* zero-copy present of the display rectangle in VRAM (0 = not taken), with the flip's single-buffer tests passed
 * in (snapshot flips: taken on the GPU thread); bench present=3 */
int present_submit_vram_f(const void *vram, int vram_ofs, int w, int h, int sstride, int same_buf, int draw2disp);
extern int present_zc_single;
extern volatile uint32_t present_zc_single_copies;
extern int present_zcheck;
extern volatile uint32_t present_zcheck_draws, present_zcheck_changed;
extern volatile int present_zcap_req, present_zcap_done;
extern volatile unsigned present_zcap_w, present_zcap_h;
extern uint16_t *present_zcap_buf;
void present_set_status(int run, int nruns, int permille);	/* GamePad progress screen */
#endif
#endif
