/* Small menu UI for the Wii U frontends: an RGBA canvas drawn on the CPU and shown by the GX2 present thread as an
 * overlay (present_ui_show), a proportional font (ui/font_roboto.h, Roboto, OFL), a list menu with help lines, and
 * button edges with auto-repeat. Nothing here knows about the emulator. */
#ifndef WIIU_UI_H
#define WIIU_UI_H
#include <stdint.h>

#define UI_W 854
#define UI_H 480

/* colours are 0xRRGGBBAA */
#define UI_BG		0x101820e0u	/* panel */
#define UI_DIM		0x000000a8u	/* over the game picture */
#define UI_TEXT		0xe8eef4ffu
#define UI_FAINT	0x8a98a8ffu
#define UI_ACCENT	0x4fb3ffffu
#define UI_SEL		0x2a5a8cffu
#define UI_WARN		0xffc857ffu

void ui_clear(uint32_t rgba);				/* the whole canvas, no blending */
void ui_rect(int x, int y, int w, int h, uint32_t rgba);	/* alpha "over" */
int ui_text(int x, int y, const char *s, uint32_t rgba, int big);	/* y = top of the line; returns width */
int ui_text_width(const char *s, int big);
int ui_text_fit(int x, int y, int maxw, const char *s, uint32_t rgba, int big);	/* cut with "..." */
int ui_line_h(int big);
void ui_show(void);					/* hand the canvas to the present thread */
void ui_hide(void);

/* buttons (any controller, mapped by the caller) */
enum {
	UI_B_UP = 1 << 0, UI_B_DOWN = 1 << 1, UI_B_LEFT = 1 << 2, UI_B_RIGHT = 1 << 3,
	UI_B_A = 1 << 4, UI_B_B = 1 << 5, UI_B_X = 1 << 6, UI_B_Y = 1 << 7,
	UI_B_L = 1 << 8, UI_B_R = 1 << 9, UI_B_ZL = 1 << 10, UI_B_ZR = 1 << 11,
	UI_B_PLUS = 1 << 12, UI_B_MINUS = 1 << 13, UI_B_HOME = 1 << 14,
};
/* held buttons in, newly pressed out; held directions and L/R repeat (after 0.4 s, every 0.08 s at 60 calls/s).
 * ui_input_reset: the next call sees everything held as already pressed (no stray press when a menu opens). */
uint32_t ui_input(uint32_t held);
void ui_input_reset(uint32_t held);

/* list menu */
enum { UI_ITEM_ACTION, UI_ITEM_CHOICE, UI_ITEM_PAGE, UI_ITEM_INFO };
typedef struct {
	const char *label;
	char value[80];		/* shown on the right (choices: the current value) */
	const char *help;	/* one or two lines under the list for the selected item */
	int kind, id, disabled;
} ui_item;
typedef struct {
	const char *title, *subtitle, *footer;
	ui_item *items;
	int n, sel, top;
} ui_menu;
/* draws the menu as a panel (over a dimmed picture if dim), returns nothing; ui_show() puts it up */
void ui_draw_menu(ui_menu *m, int dim);
/* moves the selection for UP/DOWN/L/R, skipping disabled items; returns the buttons it didn't use */
uint32_t ui_menu_nav(ui_menu *m, uint32_t pressed);
#endif
