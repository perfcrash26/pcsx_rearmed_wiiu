/*
 * pcsx_player menus: the launcher, the in-game menu (HOME) and the settings pages, all drawn with ui/ui.c on the
 * GX2 overlay, plus the settings files and multi-disc sets.
 *
 * Settings: three layers over the core defaults and config.txt. sd:/wiiu/pcsx/settings.txt (all games) and
 * sd:/wiiu/pcsx/gamecfg/<game>.txt (one game, shared by its discs) hold key=value lines: opt.<core option> and the
 * frontend keys (filter, pad1-4, padmap, rumble, gun, gun_swap, gpu). The game file wins over settings.txt, which
 * wins over config.txt. A setting changed in a menu applies at once where it can (core options through
 * GET_VARIABLE_UPDATE, filter, controller type); the renderer applies at the next game start.
 *
 * Discs: files named "... (Disc N) ..." in the same place form a set: the launcher lists the set once, and after
 * the game loads the other discs are added to the core's disc list (no .m3u needed). .m3u and multi-disc PBP
 * files are listed by the core itself.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <coreinit/thread.h>
#include <coreinit/time.h>
#include <whb/proc.h>
#include "player_int.h"
#include "gun.h"
#include "present_gx2.h"
#include "ui/ui.h"

/* ---- disc sets ---- */
#define MAX_DISCS 8	/* the core holds up to 8 disc images */

static int disc_number(const char *s)
{
	const char *p = strstr(s, "(Disc ");
	return p && p[6] >= '1' && p[6] <= '9' ? p[6] - '0' : 0;
}

/* the path with every "(Disc N)" made "(Disc #)": equal for all discs of a set */
static void disc_key(const char *path, char *out, size_t n)
{
	size_t i;
	snprintf(out, n, "%s", path);
	for (i = 0; out[i]; i++)
		if (!strncmp(out + i, "(Disc ", 6) && out[i + 6] >= '1' && out[i + 6] <= '9')
			out[i + 6] = '#';
}

/* the first MAX_DISCS discs of g's set in disc order (just g if it has no disc number); returns the count */
static int disc_set(int g, int *out)
{
	char key[300], k2[300];
	int i, n = 0, j;
	if (!disc_number(names[g])) {
		out[0] = g;
		return 1;
	}
	disc_key(games[g], key, sizeof(key));
	for (i = 0; i < n_games; i++) {
		disc_key(games[i], k2, sizeof(k2));
		if (strcmp(key, k2) || !disc_number(names[i]))
			continue;
		/* insertion by disc number; past MAX_DISCS discs the highest drops out */
		j = n < MAX_DISCS ? n++ : MAX_DISCS;
		for (; j > 0 && disc_number(names[i]) < disc_number(names[out[j - 1]]); j--)
			if (j < MAX_DISCS)
				out[j] = out[j - 1];
		if (j < MAX_DISCS)
			out[j] = i;
	}
	return n ? n : (out[0] = g, 1);
}

int game_disc_count(int g)
{
	int set[MAX_DISCS];
	return disc_set(g, set);
}

/* the file name without the extension and the " (Disc N)" or " (Disc N of M)" part */
static void display_name(int g, char *out, size_t n)
{
	char *p, *q;
	snprintf(out, n, "%s", names[g]);
	if ((p = strrchr(out, '.')))
		*p = 0;
	if ((p = strstr(out, " (Disc ")) && p[7] >= '1' && p[7] <= '9' && (q = strchr(p, ')')))
		memmove(p, q + 1, strlen(q + 1) + 1);
}

/* the core's disc list after load: index -> label (Disc N) */
static char dc_label[MAX_DISCS][16];
static int dc_count, lid_close_in;

void discs_setup(int g)
{
	int set[MAX_DISCS], n, i, k = 0;
	dc_count = 0;
	if (!dc_ok)
		return;
	n = disc_set(g, set);
	if (dc.get_num_images() <= 1 && n > 1) {
		/* image 0 is the disc that was loaded; the others follow in disc order */
		snprintf(dc_label[k++], sizeof(dc_label[0]), "Disc %d", disc_number(names[g]));
		for (i = 0; i < n && k < MAX_DISCS; i++) {
			struct retro_game_info gi;
			if (set[i] == g)
				continue;
			memset(&gi, 0, sizeof(gi));
			gi.path = games[set[i]];
			if (!dc.add_image_index() || !dc.replace_image_index(dc.get_num_images() - 1, &gi))
				break;	/* a failed replace leaves an empty image at the end: not offered (dc_count = k) */
			snprintf(dc_label[k++], sizeof(dc_label[0]), "Disc %d", disc_number(names[set[i]]));
		}
		plog("discs: %d in the set, %u in the core's list", n, dc.get_num_images());
	} else
		for (k = 0; k < (int)dc.get_num_images() && k < MAX_DISCS; k++)
			snprintf(dc_label[k], sizeof(dc_label[0]), "Disc %d", k + 1);
	dc_count = k;
}

void discs_tick(void)
{
	if (lid_close_in > 0 && --lid_close_in == 0 && dc_ok) {
		dc.set_eject_state(false);
		plog("discs: lid closed, image %u", dc.get_image_index());
	}
}

/* eject, switch, and close the lid a second into play (games poll the lid) */
static void disc_change(int idx)
{
	if (!dc_ok || idx < 0 || idx >= dc_count)
		return;
	dc.set_eject_state(true);
	dc.set_image_index(idx);
	lid_close_in = 60;
	plog("discs: lid open, image %d (%s)", idx, dc_label[idx]);
}

/* ---- settings layers ---- */
#define KV_MAX 160
typedef struct {
	int n, dirty;
	char key[KV_MAX][72], val[KV_MAX][64];
} kvs;
static kvs st_global, st_game, st_base;
static char game_cfg_path[400], game_title[256];

static int kv_find(const kvs *s, const char *k)
{
	int i;
	for (i = 0; i < s->n; i++)
		if (!strcmp(s->key[i], k))
			return i;
	return -1;
}

static const char *kv_get(const kvs *s, const char *k)
{
	int i = kv_find(s, k);
	return i < 0 ? NULL : s->val[i];
}

static void kv_set(kvs *s, const char *k, const char *v)
{
	int i = kv_find(s, k);
	if (i < 0) {
		if (s->n >= KV_MAX)
			return;
		i = s->n++;
		snprintf(s->key[i], sizeof(s->key[0]), "%s", k);
	}
	snprintf(s->val[i], sizeof(s->val[0]), "%s", v);
	s->dirty = 1;
}

static void kv_load(kvs *s, const char *path)
{
	char line[200];
	FILE *f = fopen(path, "r");
	s->n = s->dirty = 0;
	if (!f)
		return;
	while (fgets(line, sizeof(line), f)) {
		char *eq = strchr(line, '='), *e;
		if (line[0] == '#' || !eq)
			continue;
		*eq++ = 0;
		for (e = eq + strlen(eq); e > eq && (e[-1] == '\n' || e[-1] == '\r' || e[-1] == ' '); e--)
			e[-1] = 0;
		kv_set(s, line, eq);
	}
	fclose(f);
	s->dirty = 0;
}

/* written next to the old file, then renamed over it; a failed write keeps the old file */
static void kv_save(kvs *s, const char *path)
{
	char tmp[420];
	FILE *f;
	int i, bad;
	if (!s->dirty)
		return;
	snprintf(tmp, sizeof(tmp), "%s.new", path);
	if (!(f = fopen(tmp, "w"))) {
		plog("settings: can't write %s", tmp);
		return;
	}
	fprintf(f, "# pcsx_player settings (written by the menu)\n");
	for (i = 0; i < s->n; i++)
		fprintf(f, "%s=%s\n", s->key[i], s->val[i]);
	bad = ferror(f);
	if (fclose(f) || bad) {
		remove(tmp);
		plog("settings: writing %s failed, the old file stays", tmp);
		return;
	}
	remove(path);	/* rename doesn't replace a file on FAT */
	if (rename(tmp, path))
		plog("settings: rename to %s failed", path);
	else
		plog("settings: saved %s (%d)", path, s->n);
	s->dirty = 0;
}

static const char *const pad_names[] = { "standard", "dualshock", "analog" };
static const char *const pad_labels[] = { "Standard (digital)", "DualShock", "Analog joystick" };
static const unsigned pad_devs[] = {
	RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_JOYPAD, 0), RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_ANALOG, 1),
	RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_ANALOG, 0),
};

/* the value a key has right now */
static void live_value(const char *k, char *out, size_t n)
{
	int i;
	out[0] = 0;
	if (!strncmp(k, "opt.", 4))
		snprintf(out, n, "%s", get_opt(k + 4) ? get_opt(k + 4) : "");
	else if (!strcmp(k, "filter"))
		snprintf(out, n, "%s", present_filter_name(present_filter));
	else if (!strcmp(k, "gpu"))
		snprintf(out, n, "%s", cfg_unai ? "unai" : "peops");
	else if (!strncmp(k, "pad", 3) && k[3] >= '1' && k[3] <= '4' && !k[4]) {
		for (i = 0; i < 3; i++)
			if (cfg_pad[k[3] - '1'] == pad_devs[i])
				snprintf(out, n, "%s", pad_names[i]);
	} else if (!strcmp(k, "padmap"))
		snprintf(out, n, "%s", cfg_padmap ? "separate" : "shared");
	else if (!strcmp(k, "rumble"))
		snprintf(out, n, "%s", cfg_rumble ? "on" : "off");
	else
		gun_setting_get(k, out, n);
}

static void apply_key(const char *k, const char *v)
{
	int i;
	char cur[64];
	live_value(k, cur, sizeof(cur));
	if (strcmp(cur, v))
		plog("settings: %s = %s", k, v);
	if (!strncmp(k, "opt.", 4)) {
		const char *old = get_opt(k + 4);
		if (!old || strcmp(old, v)) {
			set_opt(k + 4, v);
			vars_updated = 1;
		}
	} else if (!strcmp(k, "filter"))
		present_filter_set(present_filter_parse(v));
	else if (!strcmp(k, "gpu"))
		cfg_unai = strcmp(v, "peops") != 0;
	else if (!strncmp(k, "pad", 3) && k[3] >= '1' && k[3] <= '4' && !k[4]) {
		int p = k[3] - '1';
		for (i = 0; i < 3; i++)
			if (!strcmp(v, pad_names[i]) && cfg_pad[p] != pad_devs[i]) {
				cfg_pad[p] = pad_devs[i];
				if (game_loaded && !(gun_ports() & 1u << p))	/* a gun port keeps its gun */
					retro_set_controller_port_device(p, cfg_pad[p]);
			}
	} else if (!strcmp(k, "padmap"))
		cfg_padmap = !strcmp(v, "separate");
	else if (!strcmp(k, "rumble"))
		cfg_rumble = atoi(v) || !strcmp(v, "on");
	else
		gun_setting(k, v);
}

/* before a layer first overrides a key, remember what it was (the core default or config.txt) */
static void base_remember(const char *k)
{
	char v[64];
	if (kv_find(&st_base, k) >= 0)
		return;
	live_value(k, v, sizeof(v));
	kv_set(&st_base, k, v);
}

static const char *effective(const char *k)
{
	const char *v = kv_get(&st_game, k);
	if (!v)
		v = kv_get(&st_global, k);
	if (!v)
		v = kv_get(&st_base, k);
	return v;
}

void settings_apply(void)
{
	int i;
	for (i = 0; i < st_global.n; i++)
		base_remember(st_global.key[i]);
	for (i = 0; i < st_game.n; i++)
		base_remember(st_game.key[i]);
	for (i = 0; i < st_base.n; i++)
		apply_key(st_base.key[i], effective(st_base.key[i]));
}

void settings_load_global(void)
{
	kv_load(&st_global, HOME_DIR "/settings.txt");
	plog("settings: %d in settings.txt", st_global.n);
}

void settings_load_game(int g)
{
	char name[256];
	display_name(g, name, sizeof(name));
	snprintf(game_title, sizeof(game_title), "%s", name);
	mkdir(HOME_DIR "/gamecfg", 0777);
	snprintf(game_cfg_path, sizeof(game_cfg_path), HOME_DIR "/gamecfg/%s.txt", name);
	kv_load(&st_game, game_cfg_path);
	plog("settings: %d for this game", st_game.n);
	settings_apply();
}

static void setting_change(kvs *scope, const char *k, const char *v)
{
	base_remember(k);
	kv_set(scope, k, v);
	apply_key(k, effective(k));
}

static void scope_reset(kvs *scope)
{
	int i;
	char keys[KV_MAX][72];
	int n = scope->n;
	for (i = 0; i < n; i++)
		snprintf(keys[i], sizeof(keys[0]), "%s", scope->key[i]);
	scope->n = 0;
	scope->dirty = 1;
	for (i = 0; i < n; i++)
		if (effective(keys[i]))
			apply_key(keys[i], effective(keys[i]));
}

/* ---- menu loop helper ---- */
#define MENU_KEYS (UI_B_A | UI_B_B | UI_B_X | UI_B_Y | UI_B_LEFT | UI_B_RIGHT | UI_B_HOME | UI_B_PLUS | UI_B_MINUS)
static int app_quit;	/* the system is closing the app */

/* draws m and waits for a key it doesn't handle itself (moving the selection redraws) */
static uint32_t menu_wait(ui_menu *m, int dim)
{
	int sel = -1, top = -1;
	for (;;) {
		uint32_t pressed;
		if (!WHBProcIsRunning()) {
			app_quit = 1;
			return UI_B_HOME;
		}
		pressed = ui_menu_nav(m, ui_input(player_poll_ui()));
		if (m->sel != sel || m->top != top) {
			ui_draw_menu(m, dim);
			ui_show();
			sel = m->sel;
			top = m->top;
		}
		if (pressed & MENU_KEYS)
			return pressed;
		OSSleepTicks(OSMillisecondsToTicks(16));
	}
}

static void menu_redraw(ui_menu *m, int dim)
{
	ui_draw_menu(m, dim);
	ui_show();
}

/* ---- settings pages ---- */
#define MAX_ROWS 48
#define MAX_VALS RETRO_NUM_CORE_OPTION_VALUES_MAX
typedef struct {
	char key[72];
	const char *label, *help;
	int nval, global_only;
	const char *vals[MAX_VALS], *labels[MAX_VALS];
	const char *def;	/* the default value: the step start when the live value isn't in vals */
} srow;

static const struct retro_core_option_v2_definition *core_def(const char *key)
{
	const struct retro_core_option_v2_definition *d;
	for (d = core_opt_defs; d && d->key; d++)
		if (!strcmp(d->key, key))
			return d;
	return NULL;
}

/* a row for a core option; 0 if the core doesn't have it */
static int row_core(srow *r, const struct retro_core_option_v2_definition *d, int categorized)
{
	int i;
	if (!d)
		return 0;
	memset(r, 0, sizeof(*r));
	snprintf(r->key, sizeof(r->key), "opt.%s", d->key);
	r->label = categorized && d->desc_categorized ? d->desc_categorized : d->desc;
	r->help = categorized && d->info_categorized ? d->info_categorized : d->info;
	for (i = 0; i < MAX_VALS && d->values[i].value; i++) {
		r->vals[i] = d->values[i].value;
		r->labels[i] = d->values[i].label ? d->values[i].label : d->values[i].value;
	}
	r->nval = i;
	r->def = d->default_value;
	return r->nval > 0;
}

static void row_frontend(srow *r, const char *key, const char *label, const char *help, int n, const char *const *vals,
			 const char *const *labels, int global_only)
{
	int i;
	memset(r, 0, sizeof(*r));
	snprintf(r->key, sizeof(r->key), "%s", key);
	r->label = label;
	r->help = help;
	r->global_only = global_only;
	for (i = 0; i < n && i < MAX_VALS; i++) {
		r->vals[i] = vals[i];
		r->labels[i] = labels[i];
	}
	r->nval = i;
	r->def = vals[0];
}

static const char *const filter_vals[] = { "bilinear", "nearest", "dedither", "xbr", "xbr_hi", "raa" };
static const char *const filter_labels[] = { "Bilinear (smooth)", "Nearest (sharp pixels)", "De-dither",
					      "xBR (smooth edges)", "xBR, strong edges only", "Reverse AA" };
static const char *const gpu_vals[] = { "unai", "peops" };
static const char *const gpu_labels[] = { "unai (fast)", "P.E.Op.S. (reference)" };

static int value_index(const srow *r, const char *v)
{
	int i;
	for (i = 0; v && i < r->nval; i++)
		if (!strcmp(r->vals[i], v))
			return i;
	return -1;
}

/* the row's live value in vals, -1 if it isn't one of them (e.g. a value typed into config.txt) */
static int row_index(const srow *r, char *v, size_t n)
{
	live_value(r->key, v, n);
	return value_index(r, v);
}

/* one page of rows; returns 1 if the app is closing */
static int rows_page(const char *title, kvs *scope, srow *rows, int n)
{
	ui_item items[MAX_ROWS + 1];
	ui_menu m;
	char v[64];
	int i, cur;
	memset(&m, 0, sizeof(m));
	m.title = title;
	m.subtitle = scope == &st_game ? game_title : "All games";
	m.items = items;
	m.footer = "Left/Right: change   B: back";
	for (;;) {
		for (i = 0; i < n; i++) {
			memset(&items[i], 0, sizeof(items[i]));
			items[i].label = rows[i].label;
			items[i].help = rows[i].help;
			items[i].kind = UI_ITEM_CHOICE;
			items[i].disabled = rows[i].global_only && scope == &st_game;
			cur = row_index(&rows[i], v, sizeof(v));
			snprintf(items[i].value, sizeof(items[i].value), "%s", cur >= 0 ? rows[i].labels[cur] : v);
			if (items[i].disabled)
				items[i].help = "Set under Settings (all games); applies at the next game start.";
		}
		memset(&items[n], 0, sizeof(items[n]));
		items[n].label = "Back";
		items[n].kind = UI_ITEM_ACTION;
		m.n = n + 1;
		menu_redraw(&m, game_loaded);
		{
			uint32_t k = menu_wait(&m, game_loaded);
			if (app_quit)
				return 1;
			if ((k & (UI_B_B | UI_B_HOME)) || ((k & UI_B_A) && m.sel == n))
				return 0;
			if (m.sel < n && (k & (UI_B_LEFT | UI_B_RIGHT | UI_B_A)) && !items[m.sel].disabled) {
				srow *r = &rows[m.sel];
				int nx;
				cur = row_index(r, v, sizeof(v));
				if (cur < 0 && (cur = value_index(r, r->def)) < 0)
					cur = 0;
				nx = (k & UI_B_LEFT) ? cur - 1 : cur + 1;
				nx = (nx + r->nval) % r->nval;
				setting_change(scope, r->key, r->vals[nx]);
			}
		}
	}
}

static srow rows_buf[MAX_ROWS];

static int page_display(kvs *scope)
{
	int n = 0;
	row_frontend(&rows_buf[n++], "filter", "Display filter",
		     "How the PS1 picture is scaled to the screen. Also in game: hold - and press ZR / ZL.", 6, filter_vals,
		     filter_labels, 0);
	n += row_core(&rows_buf[n], core_def("pcsx_rearmed_dithering"), 0);
	if (n > 1)
		rows_buf[1].help = "The PS1's dither pattern: off removes the grain (gradients may band). Also in game: hold - and press Y.";
	return rows_page("Display", scope, rows_buf, n);
}

static const char *const padmap_vals[] = { "shared", "separate" };
static const char *const padmap_labels[] = { "GamePad + controller 1", "GamePad alone" };
static const char *const onoff_vals[] = { "on", "off" };
static const char *const onoff_labels[] = { "On", "Off" };
static const char *const offon_vals[] = { "off", "on" };
static const char *const offon_labels[] = { "Off", "On" };
static const char *const gun_vals[] = { "auto", "off", "guncon", "justifier" };
static const char *const gun_labels[] = { "Auto (gun games)", "Off", "GunCon (Namco)", "Justifier (Konami)" };

static int page_controls(kvs *scope)
{
	static const char *const pad_keys[] = { "pad1", "pad2", "pad3", "pad4" };
	static const char *const pad_rows[] = { "Player 1", "Player 2", "Player 3", "Player 4" };
	int n = 0, p;
	for (p = 0; p < 4; p++)
		row_frontend(&rows_buf[n++], pad_keys[p], pad_rows[p],
			     "Controller type: DualShock for games that use the analog sticks (Ape Escape and others), Standard for the rest. Applies at once.",
			     3, pad_names, pad_labels, 0);
	row_frontend(&rows_buf[n++], "padmap", "Player 1 is",
		     "GamePad + controller 1: one Pro or Classic Controller alone plays player 1; the next ones are players 2-4. GamePad alone: Wii Remote controllers 1-3 are players 2-4.",
		     2, padmap_vals, padmap_labels, 0);
	if (row_core(&rows_buf[n], core_def("pcsx_rearmed_multitap"), 0)) {
		rows_buf[n].help = "Players 3 and 4 need a multitap on port 1 (only games that support one). Applies at the next game start or reset.";
		n++;
	}
	row_frontend(&rows_buf[n++], "rumble", "Rumble",
		     "DualShock vibration on the GamePad and Pro Controllers (Classic Controllers have no motor). Needs the DualShock controller type.",
		     2, onoff_vals, onoff_labels, 0);
	row_frontend(&rows_buf[n++], "gun", "Light gun",
		     "Auto: known gun games get light guns (Wii Remotes by number, then GamePad touch). Applies at once.",
		     4, gun_vals, gun_labels, 0);
	row_frontend(&rows_buf[n++], "gun_swap", "Swap guns 1 and 2",
		     "For example to play alone on GamePad touch while a Wii Remote is on: touch becomes gun 1.",
		     2, offon_vals, offon_labels, 0);
	return rows_page("Controls", scope, rows_buf, n);
}

static int page_system(kvs *scope)
{
	int n = 0;
	n += row_core(&rows_buf[n], core_def("pcsx_rearmed_bios"), 0);
	n += row_core(&rows_buf[n], core_def("pcsx_rearmed_region"), 0);
	row_frontend(&rows_buf[n++], "gpu", "Renderer",
		     "unai is faster; P.E.Op.S. is the reference renderer. Applies at the next game start.", 2, gpu_vals, gpu_labels, 1);
	return rows_page("System", scope, rows_buf, n);
}

/* every core option of one category (cat NULL: the ones without a category) */
static int page_category(kvs *scope, const struct retro_core_option_v2_category *cat)
{
	const struct retro_core_option_v2_definition *d;
	int n = 0;
	for (d = core_opt_defs; d && d->key && n < MAX_ROWS; d++) {
		int in = cat ? d->category_key && !strcmp(d->category_key, cat->key) : !d->category_key;
		if (in)
			n += row_core(&rows_buf[n], d, cat != NULL);
	}
	return rows_page(cat ? cat->desc : "Other", scope, rows_buf, n);
}

static int page_advanced(kvs *scope)
{
	ui_item items[24];
	const struct retro_core_option_v2_category *cats[24];
	ui_menu m;
	int n = 0, i;
	memset(&m, 0, sizeof(m));
	m.title = "Advanced: all core options";
	m.subtitle = scope == &st_game ? game_title : "All games";
	m.footer = "A: open   B: back";
	m.items = items;
	for (i = 0; core_opt_cats && core_opt_cats[i].key && n < 22; i++) {
		static char lab[22][64];
		const struct retro_core_option_v2_definition *d;
		int used = 0;
		for (d = core_opt_defs; d && d->key && !used; d++)
			used = d->category_key && !strcmp(d->category_key, core_opt_cats[i].key);
		if (!used)
			continue;	/* e.g. the NEON renderer's options: not in this build */
		memset(&items[n], 0, sizeof(items[n]));
		/* the renderers' categories share one name: add which */
		snprintf(lab[n], sizeof(lab[n]), "%s%s", core_opt_cats[i].desc,
			 !strcmp(core_opt_cats[i].key, "gpu_unai") ? " - unai" :
			 !strcmp(core_opt_cats[i].key, "gpu_peops") ? " - P.E.Op.S." : "");
		items[n].label = lab[n];
		items[n].help = core_opt_cats[i].info;
		items[n].kind = UI_ITEM_PAGE;
		cats[n++] = &core_opt_cats[i];
	}
	memset(&items[n], 0, sizeof(items[n]));
	items[n].label = "Other";
	items[n].help = "Options without a category.";
	items[n].kind = UI_ITEM_PAGE;
	cats[n++] = NULL;
	memset(&items[n], 0, sizeof(items[n]));
	items[n].label = "Back";
	m.n = n + 1;
	if (!core_opt_defs) {
		items[0].label = "The core gave no option descriptions";
		items[0].kind = UI_ITEM_INFO;
		m.n = 2;
		items[1] = items[n];
		n = 1;
	}
	for (;;) {
		uint32_t k;
		menu_redraw(&m, game_loaded);
		k = menu_wait(&m, game_loaded);
		if (app_quit)
			return 1;
		if ((k & (UI_B_B | UI_B_HOME)) || ((k & UI_B_A) && m.sel == m.n - 1))
			return 0;
		if ((k & UI_B_A) && core_opt_defs && page_category(scope, cats[m.sel]))
			return 1;
	}
}

/* the settings start page for one layer; saves the layer on the way out */
static int page_settings(kvs *scope)
{
	ui_item items[8];
	ui_menu m;
	int quit = 0;
	memset(&m, 0, sizeof(m));
	memset(items, 0, sizeof(items));
	m.title = scope == &st_game ? "Settings for this game" : "Settings for all games";
	m.subtitle = scope == &st_game ? game_title : "Saved in sd:/wiiu/pcsx/settings.txt";
	m.footer = "A: open   B: back";
	m.items = items;
	items[0].label = "Display";
	items[0].help = "Display filter and dithering.";
	items[1].label = "Controls";
	items[1].help = "Controller types for players 1-4, which controller is player 1, multitap, rumble, light guns.";
	items[2].label = "System";
	items[2].help = "BIOS, region and renderer.";
	items[3].label = "Advanced";
	items[3].help = "Every core option, grouped by category.";
	items[0].kind = items[1].kind = items[2].kind = items[3].kind = UI_ITEM_PAGE;
	items[4].label = scope == &st_game ? "Clear this game's settings" : "Reset all-games settings";
	items[4].help = scope == &st_game ? "Back to the all-games settings for this game."
					   : "Back to the defaults (and config.txt). Game settings stay.";
	items[5].label = "Back";
	m.n = 6;
	for (;;) {
		uint32_t k;
		menu_redraw(&m, game_loaded);
		k = menu_wait(&m, game_loaded);
		if (app_quit) {
			quit = 1;
			break;
		}
		if ((k & (UI_B_B | UI_B_HOME)) || ((k & UI_B_A) && m.sel == 5))
			break;
		if (!(k & UI_B_A))
			continue;
		if (m.sel == 0)
			quit = page_display(scope);
		else if (m.sel == 1)
			quit = page_controls(scope);
		else if (m.sel == 2)
			quit = page_system(scope);
		else if (m.sel == 3)
			quit = page_advanced(scope);
		else if (m.sel == 4)
			scope_reset(scope);
		if (quit)
			break;
	}
	if (scope == &st_game)
		kv_save(&st_game, game_cfg_path);
	else
		kv_save(&st_global, HOME_DIR "/settings.txt");
	return quit;
}

/* ---- launcher ---- */
static int launcher_order[MAX_GAMES], launcher_n;
static char launcher_names[MAX_GAMES][256];

static int cmp_launcher(const void *a, const void *b)
{
	return strcasecmp(launcher_names[*(const int *)a], launcher_names[*(const int *)b]);
}

static void launcher_build(void)
{
	int i, set[MAX_DISCS];
	launcher_n = 0;
	for (i = 0; i < n_games; i++) {
		int n = disc_set(i, set), first = set[0];
		if (n > 1 && first != i)
			continue;	/* the set is listed under its first disc */
		display_name(i, launcher_names[i], sizeof(launcher_names[i]));
		launcher_order[launcher_n++] = i;
	}
	qsort(launcher_order, launcher_n, sizeof(launcher_order[0]), cmp_launcher);
}

#ifdef WIIU_DIAG
int menu_autostart(int n, const char *name)
{
	int i;
	launcher_build();
	if (n > 0 && n <= launcher_n)
		return launcher_order[n - 1];
	if (name && name[0])
		for (i = 0; i < launcher_n; i++)
			if (strstr(launcher_names[launcher_order[i]], name))
				return launcher_order[i];
	return -1;
}
#endif

int menu_launcher(void)
{
	static ui_item items[MAX_GAMES + 2];
	ui_menu m;
	char last[300] = "", sub[120];
	FILE *f;
	int i, chosen = -1;
	launcher_build();
	memset(&m, 0, sizeof(m));
	m.title = "PCSX ReARMed Upscaled";
	m.items = items;
	m.footer = "A: play   X: settings   HOME: quit";
	if ((f = fopen(HOME_DIR "/last.txt", "r"))) {
		if (fgets(last, sizeof(last), f))
			last[strcspn(last, "\r\n")] = 0;
		fclose(f);
	}
	for (i = 0; i < launcher_n; i++) {
		int g = launcher_order[i], nd = game_disc_count(g);
		memset(&items[i], 0, sizeof(items[i]));
		items[i].label = launcher_names[g];
		items[i].kind = UI_ITEM_ACTION;
		items[i].help = names[g];
		if (nd > 1)
			snprintf(items[i].value, sizeof(items[i].value), "%d discs", nd);
		if (!strcmp(games[g], last))
			m.sel = i;
	}
	m.n = launcher_n;
	if (!launcher_n) {
		memset(&items[0], 0, sizeof(items[0]));
		items[0].label = "No games found.";
		items[0].kind = UI_ITEM_INFO;
		memset(&items[1], 0, sizeof(items[1]));
		items[1].label = "Put .cue/.chd/.pbp/.iso/.ccd/.m3u/.exe files in sd:/wiiu/pcsx/games/ (one folder level).";
		items[1].kind = UI_ITEM_INFO;
		m.n = 2;
	}
	snprintf(sub, sizeof(sub), "%d game%s   version %s", launcher_n, launcher_n == 1 ? "" : "s", PLAYER_VERSION);
	m.subtitle = sub;
	ui_input_reset(player_poll_ui());
	while (chosen < 0) {
		uint32_t k;
		menu_redraw(&m, 0);
		k = menu_wait(&m, 0);
		if (app_quit || (k & UI_B_HOME))
			break;
		if ((k & UI_B_X) && page_settings(&st_global))
			break;
		if ((k & UI_B_A) && launcher_n)
			chosen = launcher_order[m.sel];
	}
	if (chosen >= 0 && (f = fopen(HOME_DIR "/last.txt", "w"))) {
		fprintf(f, "%s\n", games[chosen]);
		fclose(f);
	}
	ui_clear(0x000000ffu);	/* black until the game's first frame */
	ui_show();
	ui_hide();
	return chosen;
}

/* ---- in-game menu ---- */
enum { IG_RESUME, IG_SAVE, IG_LOAD, IG_SLOT, IG_DISC, IG_GAME_SET, IG_ALL_SET, IG_RESET, IG_QUIT, IG_N };

int menu_ingame(void)
{
	static int slot = 1;
	ui_item items[IG_N];
	ui_menu m;
	char sub[200], msg[80] = "Paused";
	int disc_sel = dc_ok && dc_count > 1 ? (int)dc.get_image_index() : 0, quit_armed = 0, ret = 0;
	memset(&m, 0, sizeof(m));
	m.title = game_title[0] ? game_title : "Paused";
	m.subtitle = sub;
	m.items = items;
	m.n = IG_N;
	m.footer = "A: select   Left/Right: change   B or HOME: resume";
	ui_input_reset(player_poll_ui());
	plog("menu: open");
	for (;;) {
		uint32_t k;
		int i;
		memset(items, 0, sizeof(items));
		items[IG_RESUME].label = "Resume";
		items[IG_SAVE].label = "Save state";
		items[IG_SAVE].help = "Saves to the slot below (also in game: hold - and press L, slot 1).";
		items[IG_LOAD].label = "Load state";
		items[IG_LOAD].disabled = !state_slot_used(slot);
		items[IG_LOAD].help = "Loads the slot below (also in game: hold - and press R, slot 1).";
		items[IG_SLOT].label = "State slot";
		items[IG_SLOT].kind = UI_ITEM_CHOICE;
		snprintf(items[IG_SLOT].value, sizeof(items[IG_SLOT].value), "%d%s", slot, state_slot_used(slot) ? "" : " (empty)");
		items[IG_DISC].label = "Disc";
		items[IG_DISC].kind = UI_ITEM_CHOICE;
		if (dc_ok && dc_count > 1) {
			snprintf(items[IG_DISC].value, sizeof(items[IG_DISC].value), "%s of %d%s", dc_label[disc_sel], dc_count,
				 disc_sel == (int)dc.get_image_index() ? " (in)" : "");
			items[IG_DISC].help = "Left/Right picks a disc, A puts it in (the lid opens for a second, as on a PS1).";
		} else {
			snprintf(items[IG_DISC].value, sizeof(items[IG_DISC].value), "1 of 1");
			items[IG_DISC].disabled = 1;
			items[IG_DISC].help = "Multi-disc games: name the files \"... (Disc 1)\", \"... (Disc 2)\" or use a .m3u.";
		}
		items[IG_GAME_SET].label = "Settings for this game";
		items[IG_GAME_SET].kind = UI_ITEM_PAGE;
		items[IG_ALL_SET].label = "Settings for all games";
		items[IG_ALL_SET].kind = UI_ITEM_PAGE;
		items[IG_RESET].label = "Reset game";
		items[IG_RESET].help = "Restarts the game, as the PS1's reset button.";
		items[IG_QUIT].label = quit_armed ? "Quit: press A again" : "Quit to the Wii U Menu";
		items[IG_QUIT].help = "Memory cards are saved; take a save state first if you want this exact spot.";
		snprintf(sub, sizeof(sub), "%s", msg);
		for (i = 0; i < IG_N; i++)
			if (items[i].kind == UI_ITEM_ACTION && !items[i].help)
				items[i].help = "";
		menu_redraw(&m, 1);
		k = menu_wait(&m, 1);
		if (app_quit) {
			ret = 1;
			break;
		}
		if (k & (UI_B_B | UI_B_HOME))
			break;
		if (m.sel != IG_QUIT)
			quit_armed = 0;
		if (m.sel == IG_SLOT && (k & (UI_B_LEFT | UI_B_RIGHT | UI_B_A)))
			slot = (k & UI_B_LEFT) ? (slot + 2) % 4 + 1 : slot % 4 + 1;
		if (m.sel == IG_DISC && dc_ok && dc_count > 1) {
			if (k & UI_B_LEFT)
				disc_sel = (disc_sel + dc_count - 1) % dc_count;
			if (k & UI_B_RIGHT)
				disc_sel = (disc_sel + 1) % dc_count;
			if (k & UI_B_A) {
				disc_change(disc_sel);
				break;
			}
		}
		if (!(k & UI_B_A))
			continue;
		if (m.sel == IG_RESUME)
			break;
		if (m.sel == IG_SAVE)
			snprintf(msg, sizeof(msg), state_save_slot(slot) ? "Saved to slot %d" : "Saving to slot %d FAILED", slot);
		if (m.sel == IG_LOAD) {
			if (state_load_slot(slot))
				break;
			snprintf(msg, sizeof(msg), "Loading slot %d FAILED", slot);
		}
		if ((m.sel == IG_GAME_SET && page_settings(&st_game)) || (m.sel == IG_ALL_SET && page_settings(&st_global))) {
			ret = 1;
			break;
		}
		if (m.sel == IG_RESET) {
			retro_reset();
			plog("menu: reset");
			break;
		}
		if (m.sel == IG_QUIT) {
			if (quit_armed) {
				ret = 1;
				break;
			}
			quit_armed = 1;
		}
	}
	ui_hide();
	ui_input_reset(player_poll_ui());
	plog("menu: %s", ret ? "quit" : "resume");
	return ret;
}
