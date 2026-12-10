/* GX2 present internals shared by present_gx2.c (GX2 thread, game picture) and present_overlay.c (on-screen text,
 * menu overlay, crosshairs). Not a public interface. */
#ifndef PRESENT_INT_H
#define PRESENT_INT_H
#include <gx2/sampler.h>
#include <gx2/texture.h>
#include <gx2r/buffer.h>
#include <whb/gfx.h>

/* present_gx2.c */
void present_draw_quad(GX2Texture *t, GX2RBuffer *posb, GX2RBuffer *uvb, WHBGfxShaderGroup *g, GX2Sampler *s);
void present_redraw(void);	/* redraw the last frame (any thread) */

/* present_overlay.c: init (present_init), uploads and draw (GX2 thread) */
void osd_init(void);
void ui_init(void);
void cursor_init(void);
void osd_serve(void);
void ui_serve(void);
void cursor_serve(void);	/* after the swap wait, when the GPU is done with the quads */
int osd_expired(void);
void osd_off(void);
void overlay_draw(WHBGfxShaderGroup *blit, GX2Sampler *linear, GX2Sampler *point);
#endif
