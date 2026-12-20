#include "bodyart.h"

#include <math.h>
#include <string.h>

#include "actors.h"
#include "creatures.h"
#include "fxmodel.h"
#include "gamelog.h"

#define MAX_ART 24

typedef struct {
	int used, h, effect, who, kind, tag;
	float left, t;       // its time left (it ends at 0); time in the sequence playing
	float scale;         // (a dual cast's: larger)
	int ending, once;    // in its mEnd; played through once (no mLoop: a heal's mIdle)
	const char *seq[3];  // its begin, loop and end sequences (a ward's: mCastStart, mCast, mCastEnd)
	const char *flash;   // a moment of another sequence, then back to its loop
} Art;

static Art arts[MAX_ART];
static float next_scale = 1.0f;
static const char *const TAG_NAMES[BA_TAGS] = {"cloak", "armour", "invisible", "muffle", "light", "ward", "heal", "mind", "raised"};

static int place(const Art *a, float an[12], int *hands) {
	float at[3], heading;
	int first = 0;
	if (a->who == BODYART_PLAYER) {
		if (!actors_player_body_at(at, &heading, &first))
			return 0;
	} else if (!creatures_body_at(a->who, a->kind, at, &heading)) {
		return 0;
	}
	const float f[3] = {-sinf(heading), 0.0f, -cosf(heading)}; // (where it faces: the art's own forward)
	fxm_anchor_dir(an, at, f, a->scale);
	*hands = first;
	return 1;
}

static Art *find(int who, int tag) {
	for (int i = 0; i < MAX_ART; i++)
		if (arts[i].used && arts[i].who == who && arts[i].tag == tag)
			return &arts[i];
	return NULL;
}

static void end(Art *a) {
	if (a->ending)
		return;
	a->ending = 1, a->flash = NULL;
	if (a->seq[2] && fxm_has_seq(a->effect, a->seq[2]))
		fxm_set_seq(a->h, a->seq[2]), a->t = 0.0f;
	else
		fxm_stop(a->h);
}

int bodyart_on(int effect, int who, int tag, float seconds) {
	const float scale = next_scale;
	next_scale = 1.0f;
	if (effect < 0 || tag < 0 || tag >= BA_TAGS)
		return 0;
	Art *a = find(who, tag);
	if (a && a->effect == effect && !a->ending && !a->once) { // (the same on the same body: its time renewed)
		a->left = seconds;
		if (scale > a->scale)
			a->scale = scale;
		return 1;
	}
	if (a) // (another art for the same thing - a frost cloak after a flame cloak: the old one ends)
		end(a), a->tag = -1;
	a = NULL;
	for (int i = 0; i < MAX_ART && !a; i++)
		if (!arts[i].used)
			a = &arts[i];
	if (!a)
		return 0;
	memset(a, 0, sizeof(*a));
	a->effect = effect, a->who = who, a->tag = tag, a->left = seconds, a->scale = scale;
	a->kind = who == BODYART_PLAYER ? -1 : creatures_kind_of(who);
	if (tag == BA_WARD && fxm_has_seq(effect, "mCastStart"))
		a->seq[0] = "mCastStart", a->seq[1] = "mCast", a->seq[2] = "mCastEnd";
	else
		a->seq[0] = "mBegin", a->seq[1] = "mLoop", a->seq[2] = "mEnd";
	a->once = seconds <= 0.0f || !fxm_has_seq(effect, a->seq[1]);
	float an[12];
	int hands = 0;
	if (!place(a, an, &hands))
		return 0;
	const char *first = fxm_has_seq(effect, a->seq[0]) ? a->seq[0] : fxm_has_seq(effect, a->seq[1]) ? a->seq[1] : NULL;
	a->h = fxm_play(effect, first, an, 1.0f, hands);
	if (!a->h)
		return 0;
	a->used = 1;
	game_log("bodyart: effect %d on %d (%s) for %.1f s, from %s%s", effect, who, TAG_NAMES[tag], seconds, first ? first : "-",
	         hands ? ", with the arms" : "");
	return 1;
}

void bodyart_next_scale(float scale) {
	next_scale = scale > 0.0f ? scale : 1.0f;
}

void bodyart_off(int who, int tag) {
	Art *a = find(who, tag);
	if (a)
		end(a);
}

int bodyart_playing(int who, int tag) {
	const Art *a = find(who, tag);
	return a && !a->ending;
}

void bodyart_break(int who, int tag, const char *seq) {
	Art *a = find(who, tag);
	if (!a || a->ending)
		return;
	if (!fxm_has_seq(a->effect, seq)) {
		end(a);
		return;
	}
	a->ending = 1, a->flash = NULL; // (its own ending instead of its mEnd: a ward's mWardBreak)
	fxm_set_seq(a->h, seq), a->t = 0.0f;
}
void bodyart_flash(int who, int tag, const char *seq) {
	Art *a = find(who, tag);
	if (a && !a->ending && fxm_has_seq(a->effect, seq))
		fxm_restart(a->h, seq), a->flash = seq, a->t = 0.0f;
}

void bodyart_clear(void) {
	for (int i = 0; i < MAX_ART; i++)
		if (arts[i].used)
			fxm_kill(arts[i].h), arts[i].used = 0;
}

void bodyart_update(float dt) {
	for (int i = 0; i < MAX_ART; i++) {
		Art *a = &arts[i];
		if (!a->used)
			continue;
		if (!fxm_alive(a->h)) {
			a->used = 0;
			continue;
		}
		float an[12];
		int hands = 0;
		if (!place(a, an, &hands)) { // (its body gone, or dead: the art fades where it was)
			fxm_stop(a->h), a->used = 0;
			continue;
		}
		fxm_move(a->h, an);
		fxm_set_hands(a->h, hands);
		float dur = 0.0f;
		fxm_time(a->h, &dur);
		a->t += dt;
		if (a->once) { // (played through: a one-play model lets itself go, one with more sequences waits on its last)
			if (a->t >= dur && dur > 0.0f)
				fxm_stop(a->h);
			continue;
		}
		if (a->ending) {
			if (a->t >= dur)
				fxm_stop(a->h);
			continue;
		}
		if ((a->left -= dt) <= 0.0f) {
			end(a);
			continue;
		}
		const char *playing = a->flash ? a->flash : a->seq[0];
		if (fxm_playing(a->h, playing) && a->t >= dur) // (begun, or the flash over: on into its loop)
			fxm_set_seq(a->h, a->seq[1]), a->t = 0.0f, a->flash = NULL;
	}
}
