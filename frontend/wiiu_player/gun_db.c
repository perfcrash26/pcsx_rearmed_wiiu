/* Gun games by disc serial (the core's CdromId: boot file name without punctuation, e.g. SLUS00481), for gun=auto.
 * Only serials read from real discs so far; more regions and titles go here as they are checked. */
#include <string.h>
#include "gun.h"

static const struct {
	const char *serial;
	int type;
} gun_games[] = {
	{ "SLUS00481", GUN_GUNCON },	/* Point Blank (USA) */
	{ "SLUS00164", GUN_JUSTIFIER },	/* Area 51 (USA) (Rev 1) */
};

int gun_db_lookup(const char *serial)
{
	unsigned i;
	for (i = 0; serial && i < sizeof(gun_games) / sizeof(gun_games[0]); i++)
		if (!strcmp(serial, gun_games[i].serial))
			return gun_games[i].type;
	return GUN_NONE;
}
