/*
 * pcsx_player: controllers and rumble. read_pads() reads every controller once per tick (in game and in the
 * menus) into players 1-4 and the light guns (gun.c); input_state() hands them to the core; rumble_update() runs
 * the core's DualShock motors on the GamePad and Pro Controllers. Diag builds also replay a test_input script.
 */
#include <stdio.h>
#include <string.h>

#include "libretro.h"

#include <coreinit/thread.h>
#include <coreinit/time.h>
#include <padscore/kpad.h>
#include <padscore/wpad.h>
#include <vpad/input.h>
#include "player_int.h"
#include "gun.h"
#include "ui/ui.h"

/* ---- input: players 1-4 ----
 * The GamePad is player 1. Wii Remote channels 1-4 with a Pro Controller or a Classic Controller (Pro) are, with
 * padmap=shared (default), players 1-4 (the first one shares player 1 with the GamePad, so one Pro Controller alone
 * plays player 1), or with padmap=separate players 2-4 (GamePad alone is player 1). Players 3-4 need the core's
 * multitap (Controls page / opt.pcsx_rearmed_multitap=port 1): player N is the core's port N-1 either way. */
static uint32_t pad_bits_p[PLAYERS];		/* RETRO_DEVICE_ID_JOYPAD_* bits */
static int16_t pad_axis_p[PLAYERS][2][2];	/* [player][stick][x,y] */
int cfg_padmap;				/* 0 shared, 1 separate */
int cfg_rumble = 1;
unsigned cfg_pad[PLAYERS] = {
	RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_JOYPAD, 0), RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_JOYPAD, 0),
	RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_JOYPAD, 0), RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_JOYPAD, 0),
};

struct map { uint32_t from; int to; };
static const struct map vpad_map[] = {
	{ VPAD_BUTTON_B, RETRO_DEVICE_ID_JOYPAD_B }, { VPAD_BUTTON_A, RETRO_DEVICE_ID_JOYPAD_A },
	{ VPAD_BUTTON_Y, RETRO_DEVICE_ID_JOYPAD_Y }, { VPAD_BUTTON_X, RETRO_DEVICE_ID_JOYPAD_X },
	{ VPAD_BUTTON_UP, RETRO_DEVICE_ID_JOYPAD_UP }, { VPAD_BUTTON_DOWN, RETRO_DEVICE_ID_JOYPAD_DOWN },
	{ VPAD_BUTTON_LEFT, RETRO_DEVICE_ID_JOYPAD_LEFT }, { VPAD_BUTTON_RIGHT, RETRO_DEVICE_ID_JOYPAD_RIGHT },
	{ VPAD_BUTTON_L, RETRO_DEVICE_ID_JOYPAD_L }, { VPAD_BUTTON_R, RETRO_DEVICE_ID_JOYPAD_R },
	{ VPAD_BUTTON_ZL, RETRO_DEVICE_ID_JOYPAD_L2 }, { VPAD_BUTTON_ZR, RETRO_DEVICE_ID_JOYPAD_R2 },
	{ VPAD_BUTTON_STICK_L, RETRO_DEVICE_ID_JOYPAD_L3 }, { VPAD_BUTTON_STICK_R, RETRO_DEVICE_ID_JOYPAD_R3 },
	{ VPAD_BUTTON_PLUS, RETRO_DEVICE_ID_JOYPAD_START }, { VPAD_BUTTON_MINUS, RETRO_DEVICE_ID_JOYPAD_SELECT },
	{ 0, 0 } };
/* Pro Controller and Classic Controller buttons as GamePad bits (same layout), then vpad_map */
static const struct { uint32_t pro, vpad; } pro_vpad[] = {
	{ WPAD_PRO_BUTTON_A, VPAD_BUTTON_A }, { WPAD_PRO_BUTTON_B, VPAD_BUTTON_B }, { WPAD_PRO_BUTTON_X, VPAD_BUTTON_X },
	{ WPAD_PRO_BUTTON_Y, VPAD_BUTTON_Y }, { WPAD_PRO_BUTTON_UP, VPAD_BUTTON_UP }, { WPAD_PRO_BUTTON_DOWN, VPAD_BUTTON_DOWN },
	{ WPAD_PRO_BUTTON_LEFT, VPAD_BUTTON_LEFT }, { WPAD_PRO_BUTTON_RIGHT, VPAD_BUTTON_RIGHT },
	{ WPAD_PRO_BUTTON_L, VPAD_BUTTON_L }, { WPAD_PRO_BUTTON_R, VPAD_BUTTON_R }, { WPAD_PRO_TRIGGER_ZL, VPAD_BUTTON_ZL },
	{ WPAD_PRO_TRIGGER_ZR, VPAD_BUTTON_ZR }, { WPAD_PRO_BUTTON_PLUS, VPAD_BUTTON_PLUS },
	{ WPAD_PRO_BUTTON_MINUS, VPAD_BUTTON_MINUS }, { WPAD_PRO_BUTTON_HOME, VPAD_BUTTON_HOME },
	{ WPAD_PRO_BUTTON_STICK_L, VPAD_BUTTON_STICK_L }, { WPAD_PRO_BUTTON_STICK_R, VPAD_BUTTON_STICK_R },
};
static const struct { uint32_t cl, vpad; } classic_vpad[] = {
	{ WPAD_CLASSIC_BUTTON_A, VPAD_BUTTON_A }, { WPAD_CLASSIC_BUTTON_B, VPAD_BUTTON_B },
	{ WPAD_CLASSIC_BUTTON_X, VPAD_BUTTON_X }, { WPAD_CLASSIC_BUTTON_Y, VPAD_BUTTON_Y },
	{ WPAD_CLASSIC_BUTTON_UP, VPAD_BUTTON_UP }, { WPAD_CLASSIC_BUTTON_DOWN, VPAD_BUTTON_DOWN },
	{ WPAD_CLASSIC_BUTTON_LEFT, VPAD_BUTTON_LEFT }, { WPAD_CLASSIC_BUTTON_RIGHT, VPAD_BUTTON_RIGHT },
	{ WPAD_CLASSIC_BUTTON_L, VPAD_BUTTON_L }, { WPAD_CLASSIC_BUTTON_R, VPAD_BUTTON_R },
	{ WPAD_CLASSIC_BUTTON_ZL, VPAD_BUTTON_ZL }, { WPAD_CLASSIC_BUTTON_ZR, VPAD_BUTTON_ZR },
	{ WPAD_CLASSIC_BUTTON_PLUS, VPAD_BUTTON_PLUS }, { WPAD_CLASSIC_BUTTON_MINUS, VPAD_BUTTON_MINUS },
	{ WPAD_CLASSIC_BUTTON_HOME, VPAD_BUTTON_HOME },
};

static int16_t axis(float v)
{
	int x = (int)(v * 32767.0f);
	return x > 32767 ? 32767 : x < -32767 ? -32767 : (int16_t)x;
}

int quit_hold;	/* frames - and + have been held together */
uint32_t vpad_hold_raw;	/* every controller's buttons as GamePad bits: combos and menus */

#ifdef WIIU_DIAG
/* test_input=<file> (diag builds): a button script for Cemu tests, one tick per read_pads (in game and in the menus):
 *   <tick> <ticks held> <button>[+<button>...]   (a b x y up down left right l r zl zr plus minus home; GamePad,
 *                                                 or p2.<button> .. p4.<button> for players 2-4)
 *   <tick> shot <name>                           (logs "SHOT <name>": the test driver takes a screenshot)
 *   <tick> <ticks held> touch <x> <y>            (GamePad touch at x, y of the 854 x 480 screen: the touch gun)
 *   <tick> <ticks held> remote<N> <x> <y> [<button>[+<button>...]]   (a Wii Remote on channel N pointing at x, y,
 *                                                 buttons b a 1 2 plus minus up down left right home z c; it stays
 *                                                 connected for the rest of the run) */
#define SCRIPT_MAX 256
enum { SCR_BUTTONS, SCR_TOUCH, SCR_REMOTE };
static struct {
	uint32_t tick, len, bits, player;
	char shot[40];
	int kind, x, y;			/* touch / remote lines: kind, point; player = Remote channel, bits = WPAD buttons */
} script[SCRIPT_MAX];
static int n_script;
static uint32_t input_tick;
static const struct { const char *name; uint32_t bit; } script_buttons[] = {
	{ "a", VPAD_BUTTON_A }, { "b", VPAD_BUTTON_B }, { "x", VPAD_BUTTON_X }, { "y", VPAD_BUTTON_Y },
	{ "up", VPAD_BUTTON_UP }, { "down", VPAD_BUTTON_DOWN }, { "left", VPAD_BUTTON_LEFT }, { "right", VPAD_BUTTON_RIGHT },
	{ "l", VPAD_BUTTON_L }, { "r", VPAD_BUTTON_R }, { "zl", VPAD_BUTTON_ZL }, { "zr", VPAD_BUTTON_ZR },
	{ "plus", VPAD_BUTTON_PLUS }, { "minus", VPAD_BUTTON_MINUS }, { "home", VPAD_BUTTON_HOME },
};

void load_test_input(const char *path)
{
	char line[160];
	FILE *f = fopen(path, "r");
	if (!f) {
		plog("test_input: can't open %s", path);
		return;
	}
	while (fgets(line, sizeof(line), f) && n_script < SCRIPT_MAX) {
		unsigned t, len;
		char what[120], *tok, *save;
		if (line[0] == '#' || sscanf(line, "%u %119s", &t, what) != 2)
			continue;
		memset(&script[n_script], 0, sizeof(script[0]));
		script[n_script].tick = t;
		if (!strcmp(what, "shot")) {
			if (sscanf(line, "%*u %*s %39s", script[n_script].shot) == 1)
				n_script++;
			continue;
		}
		if (sscanf(line, "%u %u %119s", &t, &len, what) != 3)
			continue;
		script[n_script].len = len;
		if (!strcmp(what, "touch") || (!strncmp(what, "remote", 6) && what[6] >= '1' && what[6] <= '4')) {
			static const struct { const char *name; uint32_t bit; } wb[] = {
				{ "b", WPAD_BUTTON_B }, { "a", WPAD_BUTTON_A }, { "1", WPAD_BUTTON_1 }, { "2", WPAD_BUTTON_2 },
				{ "plus", WPAD_BUTTON_PLUS }, { "minus", WPAD_BUTTON_MINUS }, { "up", WPAD_BUTTON_UP },
				{ "down", WPAD_BUTTON_DOWN }, { "left", WPAD_BUTTON_LEFT }, { "right", WPAD_BUTTON_RIGHT },
				{ "home", WPAD_BUTTON_HOME }, { "z", WPAD_BUTTON_Z }, { "c", WPAD_BUTTON_C },
			};
			char btn[80] = "";
			script[n_script].kind = what[0] == 't' ? SCR_TOUCH : SCR_REMOTE;
			script[n_script].player = what[0] == 't' ? 0 : what[6] - '1';
			if (sscanf(line, "%*u %*u %*s %d %d %79s", &script[n_script].x, &script[n_script].y, btn) < 2)
				continue;
			for (tok = strtok_r(btn, "+", &save); tok; tok = strtok_r(NULL, "+", &save)) {
				unsigned i;
				for (i = 0; i < sizeof(wb) / sizeof(wb[0]); i++)
					if (!strcmp(tok, wb[i].name))
						script[n_script].bits |= wb[i].bit;
			}
			n_script++;
			continue;
		}
		for (tok = strtok_r(what, "+", &save); tok; tok = strtok_r(NULL, "+", &save)) {
			unsigned i;
			if (tok[0] == 'p' && tok[1] >= '1' && tok[1] <= '4' && tok[2] == '.') {
				script[n_script].player = tok[1] - '1';
				tok += 3;
			}
			for (i = 0; i < sizeof(script_buttons) / sizeof(script_buttons[0]); i++)
				if (!strcmp(tok, script_buttons[i].name))
					script[n_script].bits |= script_buttons[i].bit;
		}
		n_script++;
	}
	fclose(f);
	plog("test_input: %d lines from %s", n_script, path);
}

/* the scripted GamePad-style bits for player p at tick t (p 0 is the GamePad); logs the shot points once */
static uint32_t script_bits(uint32_t t, unsigned p)
{
	uint32_t b = 0;
	int i;
	for (i = 0; i < n_script; i++) {
		if (script[i].kind != SCR_BUTTONS)
			continue;	/* script_guns */
		if (script[i].shot[0]) {
			if (p == 0 && script[i].tick == t) {
				plog("SHOT %s", script[i].shot);
				OSSleepTicks(OSMillisecondsToTicks(2500));	/* hold still while the driver grabs the screen */
			}
		} else if (script[i].player == p && t >= script[i].tick && t < script[i].tick + script[i].len)
			b |= script[i].bits;
	}
	return b;
}

/* the scripted touch and Remote lines active at tick t, fed to the guns */
static void script_guns(uint32_t t)
{
	int i;
	for (i = 0; i < n_script; i++)
		if (script[i].kind != SCR_BUTTONS && t >= script[i].tick && t < script[i].tick + script[i].len) {
			if (script[i].kind == SCR_TOUCH)
				gun_feed_script_touch(script[i].x, script[i].y);
			else
				gun_feed_script_remote(script[i].player, script[i].x, script[i].y, script[i].bits);
		}
}

static void script_feed(void);
#else
#define script_feed() do { } while (0)
#endif

/* GamePad-style bits and sticks into a player's state */
static void add_player(unsigned p, uint32_t bits, float lx, float ly, float rx, float ry)
{
	const struct map *m;
	if (p >= PLAYERS)
		return;
	for (m = vpad_map; m->from; m++)
		if (bits & m->from)
			pad_bits_p[p] |= 1u << m->to;
	if (!pad_axis_p[p][0][0] && !pad_axis_p[p][0][1]) {
		pad_axis_p[p][0][0] = axis(lx);
		pad_axis_p[p][0][1] = axis(-ly);
	}
	if (!pad_axis_p[p][1][0] && !pad_axis_p[p][1][1]) {
		pad_axis_p[p][1][0] = axis(rx);
		pad_axis_p[p][1][1] = axis(-ry);
	}
}

/* the player a Wii Remote channel plays */
static unsigned channel_player(unsigned ch)
{
	return cfg_padmap ? ch + 1 : ch;
}

static int chan_type[4] = { -1, -1, -1, -1 };	/* last seen extension, for the log */

#ifdef WIIU_DIAG
/* read_pads: this tick's scripted buttons on top of the real ones, and the scripted guns */
static void script_feed(void)
{
	unsigned p;
	if (n_script) {
		for (p = 0; p < PLAYERS; p++) {
			uint32_t s = script_bits(input_tick, p);
			if (p == 0)
				vpad_hold_raw |= s;
			add_player(p, s, 0, 0, 0, 0);
			if (p == 0)
				gun_feed_gamepad(s);
			else
				gun_feed_pad_start(!!(s & VPAD_BUTTON_PLUS));
		}
		script_guns(input_tick);
	}
	input_tick++;
}
#endif

void read_pads(void)
{
	/* the last sample of each controller stands until a new one comes or it disconnects: a read can find no new
	 * sample (the menus poll faster than the controllers send), and taking that as "nothing held" would turn a
	 * held button into repeated presses (a held HOME would open and close the menu) */
	static VPADStatus vs;
	static int vs_ok;
	static KPADStatus last_ks[4];
	static int ks_ok[4];
	VPADStatus fresh;
	VPADReadError ve;
	unsigned ch;
	memset(pad_bits_p, 0, sizeof(pad_bits_p));
	memset(pad_axis_p, 0, sizeof(pad_axis_p));
	vpad_hold_raw = 0;
	gun_begin();
	if (VPADRead(VPAD_CHAN_0, &fresh, 1, &ve) == 1 && ve == VPAD_READ_SUCCESS) {
		vs = fresh;
		vs_ok = 1;
	} else if (ve != VPAD_READ_NO_SAMPLES)
		vs_ok = 0;	/* GamePad gone */
	if (vs_ok) {
		vpad_hold_raw = vs.hold;
		add_player(0, vs.hold, vs.leftStick.x, vs.leftStick.y, vs.rightStick.x, vs.rightStick.y);
		gun_feed_touch(&vs);
		gun_feed_gamepad(vs.hold);
	}
	for (ch = 0; ch < 4; ch++) {
		KPADStatus k1, ks;
		KPADError ke = KPAD_ERROR_OK;
		uint32_t bits = 0;
		unsigned i;
		int type = -1, ext = -1;
		if (KPADReadEx((WPADChan)ch, &k1, 1, &ke) == 1 && ke == KPAD_ERROR_OK) {
			last_ks[ch] = k1;
			ks_ok[ch] = 1;
		} else if (ke != KPAD_ERROR_NO_SAMPLES)
			ks_ok[ch] = 0;	/* disconnected */
		if (ks_ok[ch]) {
			ks = last_ks[ch];
			ext = ks.extensionType;
			if (ext == WPAD_EXT_CORE || ext == WPAD_EXT_NUNCHUK || ext == WPAD_EXT_MPLUS || ext == WPAD_EXT_MPLUS_NUNCHUK) {
				/* a bare Wii Remote (+ Nunchuk): never a pad; a light gun in gun games, upright buttons in the menus */
				type = 0;
				gun_feed_remote(ch, &ks);
				vpad_hold_raw |= gun_remote_menu_bits(ks.hold);
			} else if (ext == WPAD_EXT_PRO_CONTROLLER) {
				type = 1;
				for (i = 0; i < sizeof(pro_vpad) / sizeof(pro_vpad[0]); i++)
					if (ks.pro.hold & pro_vpad[i].pro)
						bits |= pro_vpad[i].vpad;
				add_player(channel_player(ch), bits, ks.pro.leftStick.x, ks.pro.leftStick.y, ks.pro.rightStick.x,
					   ks.pro.rightStick.y);
			} else if (ext == WPAD_EXT_CLASSIC || ext == WPAD_EXT_MPLUS_CLASSIC) {
				type = 2;
				for (i = 0; i < sizeof(classic_vpad) / sizeof(classic_vpad[0]); i++)
					if (ks.classic.hold & classic_vpad[i].cl)
						bits |= classic_vpad[i].vpad;
				add_player(channel_player(ch), bits, ks.classic.leftStick.x, ks.classic.leftStick.y,
					   ks.classic.rightStick.x, ks.classic.rightStick.y);
			} else
				type = 3;
		}
		if (type != 0)
			gun_feed_remote_gone(ch);	/* no bare Remote on this channel (gone, or another extension) */
		vpad_hold_raw |= bits;
		gun_feed_pad_start(!!(bits & VPAD_BUTTON_PLUS));
		if (type != chan_type[ch]) {
			if (type == 1 || type == 2)
				plog("controllers: channel %u %s Controller (ext 0x%x, player %u)", ch + 1, type == 1 ? "Pro" : "Classic",
				     ext & 0xff, channel_player(ch) + 1);
			else if (type >= 0 || chan_type[ch] >= 0)
				plog("controllers: channel %u %s (ext 0x%x)", ch + 1,
				     type == 0 ? "Wii Remote (pointer / light gun, not a pad)" : type == 3 ? "other extension (not used)" : "gone",
				     ext & 0xff);
			chan_type[ch] = type;
		}
	}
	script_feed();
	gun_end();
	if ((vpad_hold_raw & (VPAD_BUTTON_MINUS | VPAD_BUTTON_PLUS)) == (VPAD_BUTTON_MINUS | VPAD_BUTTON_PLUS))
		quit_hold++;
	else
		quit_hold = 0;
}

/* the menus' buttons: every controller (+ the test script in diag builds), the left sticks as the d-pad */
uint32_t player_poll_ui(void)
{
	static const struct { uint32_t vpad, ui; } m[] = {
		{ VPAD_BUTTON_UP, UI_B_UP }, { VPAD_BUTTON_DOWN, UI_B_DOWN }, { VPAD_BUTTON_LEFT, UI_B_LEFT },
		{ VPAD_BUTTON_RIGHT, UI_B_RIGHT }, { VPAD_BUTTON_A, UI_B_A }, { VPAD_BUTTON_B, UI_B_B }, { VPAD_BUTTON_X, UI_B_X },
		{ VPAD_BUTTON_Y, UI_B_Y }, { VPAD_BUTTON_L, UI_B_L }, { VPAD_BUTTON_R, UI_B_R }, { VPAD_BUTTON_ZL, UI_B_ZL },
		{ VPAD_BUTTON_ZR, UI_B_ZR }, { VPAD_BUTTON_PLUS, UI_B_PLUS }, { VPAD_BUTTON_MINUS, UI_B_MINUS },
		{ VPAD_BUTTON_HOME, UI_B_HOME },
	};
	uint32_t b = 0;
	unsigned i, p;
	read_pads();
	for (i = 0; i < sizeof(m) / sizeof(m[0]); i++)
		if (vpad_hold_raw & m[i].vpad)
			b |= m[i].ui;
	for (p = 0; p < PLAYERS; p++) {
		if (pad_axis_p[p][0][1] < -16000)
			b |= UI_B_UP;
		if (pad_axis_p[p][0][1] > 16000)
			b |= UI_B_DOWN;
		if (pad_axis_p[p][0][0] < -16000)
			b |= UI_B_LEFT;
		if (pad_axis_p[p][0][0] > 16000)
			b |= UI_B_RIGHT;
	}
	return b;
}

void input_poll(void) {}

int16_t input_state(unsigned port, unsigned device, unsigned index, unsigned id)
{
	if (port >= PLAYERS)
		return 0;
	if (device == RETRO_DEVICE_JOYPAD) {
		if (id == RETRO_DEVICE_ID_JOYPAD_MASK)
			return (int16_t)pad_bits_p[port];
		return (pad_bits_p[port] >> id) & 1;
	}
	if (device == RETRO_DEVICE_ANALOG && index < 2 && id < 2)
		return pad_axis_p[port][index][id];
	if (device == RETRO_DEVICE_LIGHTGUN)
		return gun_state(port, id);
	return 0;
}

/* ---- rumble: the core's DualShock motors (SET_RUMBLE_STATE) on the player's controllers ----
 * GamePad (player 1): VPADControlMotor plays a 120 Hz bit pattern of up to 1 s, so a running motor is renewed
 * every half second. Pro Controller: WPADControlMotor on/off. Classic Controllers have no motor. */
static uint16_t rumble_strength[PLAYERS][2];	/* [player][strong, weak] from the core */
static int rumble_on[PLAYERS], rumble_left[PLAYERS];
static unsigned rumble_changes;

bool set_rumble_state(unsigned port, enum retro_rumble_effect effect, uint16_t strength)
{
	if (port >= PLAYERS || effect > RETRO_RUMBLE_WEAK)
		return false;
	rumble_strength[port][effect] = strength;
	return true;
}

static void motors(unsigned p, int on)
{
	static const uint8_t pattern[15] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
					     0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
	unsigned ch;
	if (p == 0) {
		if (on)
			VPADControlMotor(VPAD_CHAN_0, pattern, 120);
		else
			VPADStopMotor(VPAD_CHAN_0);
	}
	for (ch = 0; ch < 4; ch++)
		if (channel_player(ch) == p && chan_type[ch] == 1)
			WPADControlMotor((WPADChan)ch, on);
}

/* each frame, and with stop=1 when the game pauses or ends */
void rumble_update(int stop)
{
	unsigned p;
	for (p = 0; p < PLAYERS; p++) {
		int on = !stop && cfg_rumble && (rumble_strength[p][0] > 0x2000 || rumble_strength[p][1] > 0x2000);
		if (on != rumble_on[p]) {
			motors(p, on);
			rumble_on[p] = on;
			rumble_left[p] = 30;
			if (++rumble_changes <= 20 || stop)
				plog("rumble: player %u %s", p + 1, on ? "on" : "off");
		} else if (on && --rumble_left[p] <= 0) {
			motors(p, 1);	/* renew the GamePad's 1 s pattern */
			rumble_left[p] = 30;
		}
	}
}
