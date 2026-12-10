/*
 * Light guns for pcsx_player, see gun.h. Sources: bare Wii Remotes (pointer, alone or + Nunchuk) and the GamePad
 * touchscreen. Each tick the sources are given gun slots 1-2 by fixed rules (Remotes by channel; touch takes the
 * first free slot, as gun 1 when no Remote is on, as gun 2 once the screen has been touched; gun_swap swaps the
 * two), and the core reads the slots through RETRO_DEVICE_LIGHTGUN. Port 2 is a gun only while it has a source.
 *
 * Buttons. Wii Remote: B trigger, A gun button A, 1 / D-pad down / Nunchuk Z gun button B, Nunchuk C reload,
 * + Start; reload is also the trigger while pointing off the picture. GamePad touch gun: touch = aim + trigger,
 * D-pad left reload (as does a tap on the black side bars), A / B gun buttons, + Start. Other pads' + is Start for
 * gun 1, so whoever holds a pad can start the game.
 * Start per gun type: the GunCon has no Start button and its A is read as Start (libretro.c update_input_guncon),
 * so + goes to AUX_A there; the Justifier has a real Start (LIGHTGUN_START).
 * Aim: picture coordinates -1..1 (right, down). The picture is 4:3 in the middle 75 % of the 16:9 screen, on the TV
 * and the GamePad alike. The Remote's pointer is -1..1 over the screen around the sensor bar; no per-Remote
 * calibration yet (crosshair on by default so the aim can be seen).
 */
#include <stdio.h>
#include <string.h>
#include <padscore/wpad.h>
#include "gun.h"
#include "libretro.h"
#include "player_int.h"
#include "present_gx2.h"

#define SRC_NONE (-1)
#define SRC_TOUCH 4		/* sources 0-3 are Remote channels */
#define MIN_HOLD 3		/* ticks a touch shot or reload stays held, so the game's next poll sees it */
#define PIC_X0 427.0f		/* the picture in 854 x 480 screen pixels: centre and half width / height */
#define PIC_HW 320.25f
#define PIC_Y0 240.0f
#define PIC_HH 240.0f

enum { MODE_AUTO, MODE_OFF, MODE_GUNCON, MODE_JUSTIFIER };
static const char *const mode_names[] = { "auto", "off", "guncon", "justifier" };
static int set_mode = MODE_AUTO, set_swap, set_cross = 1;
/* sensor bars powered during gun games: the TV's (WPAD) and the GamePad's own IR lights (VPAD); both are off unless
 * an app turns them on. gun_bar=auto (default): both, so Remotes can aim at the TV or the GamePad, except while the
 * GamePad is a touch gun next to a Remote: then the GamePad is in a player's hands and only the TV bar is on.
 * gun_bar=both|tv|gamepad fixes it. */
enum { BAR_OFF, BAR_AUTO, BAR_BOTH, BAR_TV, BAR_GAMEPAD };
static const char *const bar_names[] = { "off", "auto", "both", "tv", "gamepad" };
static int set_bar = BAR_AUTO, bars_on = -1;	/* bars_on: the BAR_* now powered */
static int touch_with_remote;			/* the guns now: GamePad touch next to a Remote */

static void sensor_bars(int want)
{
	if (want == bars_on)
		return;
	WPADSetSensorBar(want == BAR_BOTH || want == BAR_TV);
	VPADSetSensorBar(VPAD_CHAN_0, want == BAR_BOTH || want == BAR_GAMEPAD);
	plog("gun: sensor bars %s", want == BAR_OFF ? "off" : want == BAR_BOTH ? "TV and GamePad" : want == BAR_TV ? "TV only" : "GamePad only");
	bars_on = want;
}

/* the bars for this assignment of gun sources */
static int bars_for(int touch_next_to_remote)
{
	if (set_bar != BAR_AUTO)
		return set_bar;
	return touch_next_to_remote ? BAR_TV : BAR_BOTH;
}

static int started, type;		/* type: GUN_NONE when this game has no guns */
static char serial[16];
static const unsigned *pads;

static struct {
	int connected, valid;
	float x, y;
	uint32_t hold;			/* WPAD_BUTTON_* (Nunchuk Z / C included) */
#ifdef WIIU_DIAG
	int scripted;			/* a test Remote (test_input), stays connected for the run */
#endif
} rem[4];
#ifdef WIIU_DIAG
#define SCRIPTED(ch_) rem[ch_].scripted
#else
#define SCRIPTED(ch_) 0
#endif
static struct {
	int down, shot_left, reload_left;
	int used;			/* touched since the game started */
	float x, y;
	uint32_t hold;			/* GamePad VPAD_BUTTON_* */
} touch;
static int start_gamepad, start_other;

static struct gun {
	int src;
	float x, y;
	int offscreen, trigger, reload, aux_a, aux_b, start;
} guns[GUN_PORTS];
static int shot_logs;

static const char *src_name(int s, char *buf, size_t n)
{
	if (s == SRC_NONE)
		snprintf(buf, n, "-");
	else if (s == SRC_TOUCH)
		snprintf(buf, n, "TOUCH");
	else
		snprintf(buf, n, "REMOTE %d", s + 1);
	return buf;
}

static void set_led(unsigned ch, int led)
{
	WPADControlLed((WPADChan)ch, (WPADLed)led, NULL);
}

/* the ports that are guns (bit 0 port 1, bit 1 port 2) and the core's devices for them. A gun game always has gun
 * 1; port 2 is a gun only while there is a second source (an unaimed second gun makes games wait on it, e.g. Point
 * Blank's "Calibrating GunCon on Port 2"), else it is empty: pads have no port in gun games. Not a gun game: the
 * players' pads. */
static unsigned ports;
static void set_ports(unsigned want)
{
	unsigned p, dev;
	int all = ports == (unsigned)-1;
	for (p = 0; p < GUN_PORTS; p++) {
		if (!all && !((ports ^ want) >> p & 1))
			continue;
		dev = !(want >> p & 1) ? (type ? RETRO_DEVICE_NONE : pads[p]) :
		      type == GUN_GUNCON ? RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_LIGHTGUN, 0) : RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_LIGHTGUN, 1);
		retro_set_controller_port_device(p, dev);
	}
	if (want != ports)
		plog("gun: guns on port%s %s", want == 3 ? "s" : "", want == 3 ? "1-2" : want == 1 ? "1" : "none");
	ports = want;
}

/* the gun type for this disc and setting; on a change, the ports follow */
static void apply_ports(void)
{
	static const char *const tnames[] = { "none", "GunCon", "Justifier" };
	int was = type;
	unsigned p, ch;
	if (!started)
		return;
	type = set_mode == MODE_OFF ? GUN_NONE : set_mode == MODE_GUNCON ? GUN_GUNCON :
	       set_mode == MODE_JUSTIFIER ? GUN_JUSTIFIER : gun_db_lookup(serial);
	if (type == was)
		return;
	ports = (unsigned)-1;	/* every port is set again */
	set_ports(type ? 1 : 0);	/* gun_end adds gun 2 when a second source is there */
	plog("gun: %s -> %s (%s)", serial, tnames[type],
	     set_mode == MODE_AUTO ? (type ? "gun table" : "not in the gun table") : "setting");
	sensor_bars(type ? bars_for(0) : BAR_OFF);	/* gun_end narrows it once sources are known */
	for (ch = 0; ch < 4; ch++)
		if (type && rem[ch].connected)
			KPADEnableDPD((KPADChan)ch);	/* Remotes that connect later: gun_feed_remote */
	for (p = 0; p < GUN_PORTS; p++) {
		guns[p].src = SRC_NONE - 1;	/* force the assignment message on the next tick */
		if (!type)
			present_cursor(p, 0, 0, 0);
	}
	if (!type)
		for (ch = 0; ch < 4; ch++)
			if (rem[ch].connected) {
				set_led(ch, 1 << ch);
				KPADDisableDPD((KPADChan)ch);	/* the IR camera is only for aiming */
			}
}

int gun_setting(const char *key, const char *val)
{
	int i;
	if (!strcmp(key, "gun")) {
		for (i = 0; i < 4; i++)
			if (!strcmp(val, mode_names[i]))
				set_mode = i;
	} else if (!strcmp(key, "gun_swap"))
		set_swap = !strcmp(val, "on") || !strcmp(val, "1");
	else if (!strcmp(key, "gun_cross"))
		set_cross = !strcmp(val, "on") || !strcmp(val, "1");
	else if (!strcmp(key, "gun_bar")) {
		for (i = BAR_AUTO; i <= BAR_GAMEPAD; i++)
			if (!strcmp(val, bar_names[i]))
				set_bar = i;
		if (started && type)
			sensor_bars(bars_for(touch_with_remote));
	} else
		return 0;
	apply_ports();
	return 1;
}

int gun_setting_get(const char *key, char *out, size_t n)
{
	if (!strcmp(key, "gun"))
		snprintf(out, n, "%s", mode_names[set_mode]);
	else if (!strcmp(key, "gun_swap"))
		snprintf(out, n, "%s", set_swap ? "on" : "off");
	else if (!strcmp(key, "gun_cross"))
		snprintf(out, n, "%s", set_cross ? "on" : "off");
	else if (!strcmp(key, "gun_bar"))
		snprintf(out, n, "%s", bar_names[set_bar]);
	else
		return 0;
	return 1;
}

void gun_start(const char *s, const unsigned *pad_dev)
{
	snprintf(serial, sizeof(serial), "%s", s ? s : "");
	pads = pad_dev;
	started = 1;
	type = GUN_NONE;
	apply_ports();
}

void gun_stop(void)
{
	unsigned i;
	for (i = 0; i < GUN_PORTS; i++)
		present_cursor(i, 0, 0, 0);
	for (i = 0; i < 4; i++)
		if (type && rem[i].connected && !SCRIPTED(i)) {
			set_led(i, 1 << i);
			KPADDisableDPD((KPADChan)i);
		}
	if (type)
		sensor_bars(BAR_OFF);
	started = 0;
	type = GUN_NONE;	/* gun_end / gun_state / set_ports do nothing after this */
	ports = 0;
}

unsigned gun_ports(void)
{
	return type ? (1u << GUN_PORTS) - 1 : 0;	/* ports 1-2 belong to the guns, even an empty port 2 */
}

void gun_begin(void)
{
	start_gamepad = start_other = 0;
	touch.down = 0;
	touch.hold = 0;
}

/* screen pixels (854 x 480) to picture coordinates */
static void screen_to_pic(int sx, int sy, float *x, float *y)
{
	*x = (sx - PIC_X0) / PIC_HW;
	*y = (sy - PIC_Y0) / PIC_HH;
}

void gun_feed_remote(unsigned ch, const KPADStatus *ks)
{
	static int pointer_logs;
	int valid = ks->posValid > 0;
	if (ch >= 4 || SCRIPTED(ch))
		return;
	if (!rem[ch].connected && type)
		KPADEnableDPD((KPADChan)ch);	/* the IR camera, for a Remote that connected after the game started */
	if (valid != rem[ch].valid && pointer_logs < 40) {
		pointer_logs++;
		plog("gun: Remote %u pointer %s (posValid %d, pos %.3f %.3f, dist %.2f m)", ch + 1, valid ? "found" : "lost",
		     ks->posValid, ks->pos.x, ks->pos.y, ks->dist);
	}
	rem[ch].connected = 1;
	rem[ch].valid = valid;
	rem[ch].x = ks->pos.x / 0.75f;	/* screen -1..1 -> picture */
	rem[ch].y = ks->pos.y;
	rem[ch].hold = ks->hold;
	if (ks->extensionType == WPAD_EXT_NUNCHUK || ks->extensionType == WPAD_EXT_MPLUS_NUNCHUK)
		rem[ch].hold |= ks->nunchuk.hold & (WPAD_NUNCHUK_BUTTON_Z | WPAD_NUNCHUK_BUTTON_C);
}

void gun_feed_remote_gone(unsigned ch)
{
	if (ch < 4 && !SCRIPTED(ch))
		memset(&rem[ch], 0, sizeof(rem[ch]));
}

#ifdef WIIU_DIAG
void gun_feed_script_remote(unsigned ch, int x, int y, uint32_t wpad_buttons)
{
	if (ch >= 4)
		return;
	rem[ch].connected = rem[ch].scripted = rem[ch].valid = 1;
	screen_to_pic(x, y, &rem[ch].x, &rem[ch].y);
	rem[ch].hold = wpad_buttons;
}
#endif

void gun_feed_touch(const VPADStatus *vs)
{
	VPADTouchData c;
	if (!vs->tpNormal.touched)
		return;
	VPADGetTPCalibratedPointEx(VPAD_CHAN_0, VPAD_TP_854X480, &c, &vs->tpNormal);
	if (c.validity != VPAD_VALID)
		return;
	touch.down = touch.used = 1;
	screen_to_pic(c.x, c.y, &touch.x, &touch.y);
}

#ifdef WIIU_DIAG
void gun_feed_script_touch(int x, int y)
{
	touch.down = touch.used = 1;
	screen_to_pic(x, y, &touch.x, &touch.y);
}
#endif

void gun_feed_gamepad(uint32_t vpad_hold)
{
	touch.hold |= vpad_hold;
	start_gamepad |= !!(vpad_hold & VPAD_BUTTON_PLUS);
}

void gun_feed_pad_start(int plus)
{
	start_other |= plus;
}

static int off_picture(float x, float y)
{
	return x < -1.0f || x > 1.0f || y < -1.0f || y > 1.0f;
}

/* one gun's inputs from its source */
static void read_source(struct gun *g)
{
	memset(&g->offscreen, 0, sizeof(*g) - offsetof(struct gun, offscreen));	/* the buttons; the aim stays */
	if (g->src >= 0 && g->src < 4) {
		uint32_t h = rem[g->src].hold;
		g->x = rem[g->src].x;
		g->y = rem[g->src].y;
		g->offscreen = !rem[g->src].valid || off_picture(g->x, g->y);
		g->trigger = !!(h & WPAD_BUTTON_B);
		g->aux_a = !!(h & WPAD_BUTTON_A);
		g->aux_b = !!(h & (WPAD_BUTTON_1 | WPAD_BUTTON_DOWN | WPAD_BUTTON_Z));
		g->reload = !!(h & WPAD_BUTTON_C);
		g->start = !!(h & WPAD_BUTTON_PLUS);
	} else if (g->src == SRC_TOUCH) {
		/* a tap is held MIN_HOLD ticks at its last point; a tap on the side bars is a reload (off-picture shot) */
		if (touch.down) {
			g->x = touch.x;
			g->y = touch.y;
			touch.shot_left = MIN_HOLD;
		}
		if (touch.shot_left > 0) {
			touch.shot_left -= !touch.down;
			g->trigger = 1;
			g->offscreen = off_picture(g->x, g->y);
		} else
			g->offscreen = 1;	/* not touching: aimed nowhere */
		if (touch.hold & VPAD_BUTTON_LEFT)
			touch.reload_left = MIN_HOLD;
		if (touch.reload_left > 0) {
			touch.reload_left--;
			g->reload = 1;
		}
		g->aux_a = !!(touch.hold & VPAD_BUTTON_A);
		g->aux_b = !!(touch.hold & VPAD_BUTTON_B);
	}
}

void gun_end(void)
{
	static int prev_trigger[GUN_PORTS];
	int order[GUN_PORTS] = { SRC_NONE, SRC_NONE }, n = 0, ch, i, changed = 0, touch_gun = -1;
	if (!type)
		return;
	for (ch = 0; ch < 4 && n < GUN_PORTS; ch++)
		if (rem[ch].connected)
			order[n++] = ch;
	/* touch: gun 1 when no Remote is on; next to a Remote only once someone has touched the screen (an untouched
	 * second gun would have the game wait for it) */
	if (n < GUN_PORTS && (n == 0 || touch.used))
		order[n++] = SRC_TOUCH;
	if (set_swap && n == GUN_PORTS) {	/* with one source there is nothing to swap */
		int t = order[0];
		order[0] = order[1];
		order[1] = t;
	}
	for (i = 0; i < GUN_PORTS; i++) {
		changed |= guns[i].src != order[i];
		guns[i].src = order[i];
		if (order[i] == SRC_TOUCH)
			touch_gun = i;
	}
	if (changed) {
		char a[24], b[24], t[64];
		set_ports(n == GUN_PORTS ? 3 : 1);
		snprintf(t, sizeof(t), "GUN 1: %s  GUN 2: %s", src_name(order[0], a, sizeof(a)), src_name(order[1], b, sizeof(b)));
		present_osd(t);
		plog("gun: gun 1 = %s, gun 2 = %s%s", a, b, set_swap ? " (swapped)" : "");
		for (ch = 0; ch < 4; ch++)
			if (rem[ch].connected && !SCRIPTED(ch))
				set_led(ch, order[0] == ch ? WPAD_LED_ONE : order[1] == ch ? WPAD_LED_TWO : 1 << ch);
		/* Remote + touch: the GamePad is in the touch player's hands, the Remote aims at the TV */
		touch_with_remote = touch_gun >= 0 && n == GUN_PORTS;
		sensor_bars(bars_for(touch_with_remote));
	}
	for (i = 0; i < GUN_PORTS; i++) {
		struct gun *g = &guns[i];
		read_source(g);
		/* Start from pads: the GamePad's + is Start for its own touch gun, otherwise (and other pads') for gun 1 */
		if ((start_gamepad && (touch_gun == i || (touch_gun < 0 && i == 0))) || (start_other && i == 0))
			g->start = 1;
		present_cursor(i, set_cross && g->src >= 0 && g->src < 4 && !g->offscreen, g->x, g->y);
		if (g->trigger && !prev_trigger[i] && shot_logs < 60) {
			shot_logs++;
			plog("gun %d: shot at %.3f %.3f%s%s", i + 1, g->x, g->y, g->offscreen ? " (off the picture)" : "",
			     g->reload ? " reload" : "");
		}
		prev_trigger[i] = g->trigger;
	}
}

int16_t gun_state(unsigned port, unsigned id)
{
	const struct gun *g;
	float v;
	if (port >= GUN_PORTS || !type)
		return 0;
	g = &guns[port];
	switch (id) {
	case RETRO_DEVICE_ID_LIGHTGUN_SCREEN_X:
	case RETRO_DEVICE_ID_LIGHTGUN_SCREEN_Y:
		v = id == RETRO_DEVICE_ID_LIGHTGUN_SCREEN_X ? g->x : g->y;
		v = v < -1.0f ? -1.0f : v > 1.0f ? 1.0f : v;
		return (int16_t)(v * 32767.0f);
	case RETRO_DEVICE_ID_LIGHTGUN_IS_OFFSCREEN:
		return g->offscreen;
	case RETRO_DEVICE_ID_LIGHTGUN_TRIGGER:
		return g->trigger;
	case RETRO_DEVICE_ID_LIGHTGUN_RELOAD:
		return g->reload;
	case RETRO_DEVICE_ID_LIGHTGUN_AUX_A:
		return g->aux_a || (type == GUN_GUNCON && g->start);
	case RETRO_DEVICE_ID_LIGHTGUN_AUX_B:
		return g->aux_b;
	case RETRO_DEVICE_ID_LIGHTGUN_START:
		return g->start;
	default:
		return 0;
	}
}

uint32_t gun_remote_menu_bits(uint32_t h)
{
	static const struct { uint32_t w, v; } m[] = {
		{ WPAD_BUTTON_UP, VPAD_BUTTON_UP }, { WPAD_BUTTON_DOWN, VPAD_BUTTON_DOWN },
		{ WPAD_BUTTON_LEFT, VPAD_BUTTON_LEFT }, { WPAD_BUTTON_RIGHT, VPAD_BUTTON_RIGHT },
		{ WPAD_BUTTON_A, VPAD_BUTTON_A }, { WPAD_BUTTON_B, VPAD_BUTTON_B }, { WPAD_BUTTON_PLUS, VPAD_BUTTON_PLUS },
		{ WPAD_BUTTON_MINUS, VPAD_BUTTON_MINUS }, { WPAD_BUTTON_HOME, VPAD_BUTTON_HOME },
	};
	uint32_t b = 0;
	unsigned i;
	for (i = 0; i < sizeof(m) / sizeof(m[0]); i++)
		if (h & m[i].w)
			b |= m[i].v;
	return b;
}
