/* Light guns for pcsx_player (gun.c): the core's GunCon / Justifier on ports 1-2, aimed with Wii Remote pointers
 * and GamePad touch. Rules: a Wii Remote alone or with a Nunchuk is only ever a gun or a menu pointer, never a pad;
 * gun games are found by disc serial (gun_db.c) and get guns for that game only; Remotes are guns 1-2 by channel,
 * GamePad touch takes the first free gun. */
#ifndef GUN_H
#define GUN_H
#include <stddef.h>
#include <stdint.h>
#include <padscore/kpad.h>
#include <vpad/input.h>

#define GUN_PORTS 2	/* PS1 gun games take two guns, on ports 1 and 2 */

enum { GUN_NONE, GUN_GUNCON, GUN_JUSTIFIER };
int gun_db_lookup(const char *serial);	/* gun_db.c: GUN_GUNCON / GUN_JUSTIFIER for a known gun game, else GUN_NONE */

/* settings keys (config.txt, settings.txt, gamecfg/<game>.txt): gun=auto|off|guncon|justifier (auto: by serial),
 * gun_swap=off|on, gun_cross=on|off (crosshair for Remote aim), gun_bar=auto|both|tv|gamepad (sensor bars powered
 * during gun games). gun_setting: 1 if the key is ours (applied at once, also mid-game); gun_setting_get: its current
 * value, 1 if ours. */
int gun_setting(const char *key, const char *val);
int gun_setting_get(const char *key, char *out, size_t n);

/* after the game loaded: decide the gun ports for this disc and set the core's port devices. pad_dev: the players'
 * pad devices (given back to ports that stop being guns). */
void gun_start(const char *serial, const unsigned *pad_dev);
void gun_stop(void);			/* game ends: Remote LEDs back to their channel numbers, crosshairs off */
unsigned gun_ports(void);		/* bit mask of the ports that are guns now */

/* each input tick, in this order: gun_begin, the feeds, gun_end */
void gun_begin(void);
void gun_feed_remote(unsigned ch, const KPADStatus *ks);	/* a bare Wii Remote (alone or + Nunchuk) sample */
void gun_feed_remote_gone(unsigned ch);				/* no bare Remote on the channel now */
void gun_feed_touch(const VPADStatus *vs);
void gun_feed_gamepad(uint32_t vpad_hold);	/* GamePad buttons (touch gun buttons, + Start), real or scripted */
void gun_feed_pad_start(int plus);		/* + held on another pad (Pro, Classic): Start for gun 1 */
#ifdef WIIU_DIAG
/* tests (test_input, diag builds): a Remote on channel ch pointing at x, y (854 x 480 screen pixels) with WPAD
 * buttons held; a GamePad touch at x, y */
void gun_feed_script_remote(unsigned ch, int x, int y, uint32_t wpad_buttons);
void gun_feed_script_touch(int x, int y);
#endif
void gun_end(void);

/* the core's RETRO_DEVICE_LIGHTGUN queries */
int16_t gun_state(unsigned port, unsigned id);

/* a bare Remote's buttons as GamePad bits for the menus (upright: the D-pad as seen while pointing) */
uint32_t gun_remote_menu_bits(uint32_t wpad_hold);
#endif
