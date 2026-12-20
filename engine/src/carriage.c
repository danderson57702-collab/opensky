// carriage.c: the carriage drivers at the walled cities' stables - a ride to any of the holds' capitals for Skyrim's
// carriage price (its CarriageCost, topics.h), as a fast travel. A tester found no driver at Whiterun's stables: they
// weren't converted (templated characters - converter/actors.py now takes quest-unique ones with their own faces).
//
// No words of the game's here: the cities and their stables are the player's own map markers (worldmap.h: the capitals'
// kinds and the stables', 21), the price their own CarriageCost; the choice reads "<city> (<price> gold)".
#include "carriage.h"

#include <stdio.h>
#include <string.h>

#include "actors.h"
#include "gamelog.h"
#include "items.h"
#include "sfx.h"
#include "topics.h"
#include "ui.h"
#include "worldmap.h"

#define CAPITAL_FIRST 36  // (worldmap kinds - Skyrim's map marker types: the holds' capitals each their own icon, 36 to 52,
#define CAPITAL_LAST 52   //  every other: Riften 36, Windhelm 38, Whiterun 40 ... Dawnstar 52)
#define MARKER_STABLES 21 // (... and a stables)
#define MAX_DEST 9
#define DRIVER_PREFIX "carriagedriver"
#define NEAR_DRIVER_M 400.0f // (the capital the driver serves: the nearest, left off the list)

static int dest_marker[MAX_DEST], dest_n; // (the markers offered this time: the stables, or the city without one)
static char dest_text[MAX_DEST][64];
static int pending = -1;

int carriage_is_driver(int actor) {
	return actor >= 0 && !strncmp(actors_id(actor), DRIVER_PREFIX, strlen(DRIVER_PREFIX));
}

// The stables marker of a city by its name ("<city> Stables"), or the city's own
static int arrival_for(int city) {
	int kind, disc, in_region;
	const char *name, *other;
	float x, z;
	if (!worldmap_marker(city, &kind, &name, &x, &z, &disc, &in_region))
		return city;
	const size_t len = strlen(name);
	for (int k = 0; k < worldmap_count(); k++)
		if (worldmap_marker(k, &kind, &other, &x, &z, &disc, &in_region) && kind == MARKER_STABLES &&
		    !strncmp(other, name, len) && other[len] == ' ')
			return k;
	return city;
}

int carriage_topics(int actor, const char **opts, int max) {
	dest_n = 0;
	if (!carriage_is_driver(actor))
		return 0;
	float at[3];
	actors_where(actor, at);
	const int cost = (int)topics_global("carriagecost");
	for (int k = 0; k < worldmap_count() && dest_n < MAX_DEST && dest_n < max; k++) {
		int kind, disc, in_region;
		const char *name;
		float x, z;
		if (!worldmap_marker(k, &kind, &name, &x, &z, &disc, &in_region) || kind < CAPITAL_FIRST || kind > CAPITAL_LAST ||
		    kind % 2)
			continue;
		if (worldmap_marker_world(k) == 0 && (x - at[0]) * (x - at[0]) + (z - at[2]) * (z - at[2]) < NEAR_DRIVER_M * NEAR_DRIVER_M)
			continue; // (where you are already)
		const int arrive = arrival_for(k);
		{ // (a walled city's own marker is inside it; its stables are near the driver: the city served here)
			float sx, sz;
			int sk, sd, sr;
			const char *sn;
			if (arrive != k && worldmap_marker(arrive, &sk, &sn, &sx, &sz, &sd, &sr) &&
			    (sx - at[0]) * (sx - at[0]) + (sz - at[2]) * (sz - at[2]) < NEAR_DRIVER_M * NEAR_DRIVER_M)
				continue;
		}
		snprintf(dest_text[dest_n], sizeof(dest_text[0]), "%s (%d gold)", name, cost);
		dest_marker[dest_n] = arrive;
		opts[dest_n] = dest_text[dest_n];
		dest_n++;
	}
	return dest_n;
}

void carriage_say(int actor, int k) {
	if (k < 0 || k >= dest_n || !carriage_is_driver(actor))
		return;
	const int cost = (int)topics_global("carriagecost");
	if (items_gold() < cost) {
		ui_notice("You don't have enough gold", 3.0f);
		return;
	}
	items_add(items_find_gold(), -cost);
	sfx_play("itm_gold", 0.7f, 0.0f);
	pending = dest_marker[k];
	game_log("carriage: a ride for %d gold to marker %d", cost, pending);
}

int carriage_take_travel(void) {
	const int m = pending;
	pending = -1;
	return m;
}
