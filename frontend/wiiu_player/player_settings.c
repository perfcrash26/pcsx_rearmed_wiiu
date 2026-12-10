/*
 * pcsx_player settings files: three layers over the core defaults and config.txt. sd:/wiiu/pcsx/settings.txt (all
 * games) and sd:/wiiu/pcsx/gamecfg/<game>.txt (one game, shared by its discs) hold key=value lines: opt.<core option>
 * and the frontend keys (filter, pad1-4, padmap, rumble, gun, gun_swap, gpu). The game file wins over settings.txt,
 * which wins over config.txt. A changed setting applies at once where it can (core options through
 * GET_VARIABLE_UPDATE, filter, controller type); the renderer applies at the next game start. The pages that change
 * them are in player_menu.c.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "player_int.h"
#include "gun.h"
#include "present_gx2.h"

kvs st_global, st_game;
static kvs st_base;
char game_cfg_path[400], game_title[256];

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
void kv_save(kvs *s, const char *path)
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

const char *const pad_names[3] = { "standard", "dualshock", "analog" };
const char *const pad_labels[3] = { "Standard (digital)", "DualShock", "Analog joystick" };
static const unsigned pad_devs[] = {
	RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_JOYPAD, 0), RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_ANALOG, 1),
	RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_ANALOG, 0),
};

/* the value a key has right now */
void live_value(const char *k, char *out, size_t n)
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

void setting_change(kvs *scope, const char *k, const char *v)
{
	base_remember(k);
	kv_set(scope, k, v);
	apply_key(k, effective(k));
}

void scope_reset(kvs *scope)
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
