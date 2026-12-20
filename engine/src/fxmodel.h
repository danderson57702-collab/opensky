#ifndef FXMODEL_H
#define FXMODEL_H

#include <stdint.h>

// Skyrim's magic effect models, played (pack magicfx/*.skfx: converter/magicfx.py, from the
// player's own files): the glowing, scrolling meshes and the particle systems of a spell in the
// hands, its projectile, its explosion, a summons' portal - each animated as the game animates
// it (its sequences: mIntro, mIdle, mCharge, mReady, mCast on the hands; a portal's one play).
//
// An effect is placed by an anchor: 12 floats, a 3 x 3 rotation (row by row, any scale in it)
// then the position (metres, the world's).

void fxm_init(const char *pack_dir);

// An effect model by its key ("magic_summontargetfx", as magicfx/spells.txt names them);
// loaded on first use. -1: none
int fxm_effect(const char *key);
// The effects the engine plays by name (magicfx/extra.txt: "summon_portal", ...); -1: none
int fxm_named(const char *name);

// A spell's own art (magicfx/spells.txt), by its key (magic.c's: "Flames", "ConjureFamiliar")
typedef struct {
	int cast, proj, expl, hit; // effect models, -1 none (the engine's own look there)
	uint8_t light[3];          // its light's colour
} FxmSpellArt;
const FxmSpellArt *fxm_spell_art(const char *spell_key);
void fxm_warm_spell(const char *spell_key); // (its effects read in now: put in a hand, not first cast)

// Plays an effect's sequence (NULL: its first) at anchor, scaled; returns a handle (0: none).
// hands: drawn with the first-person arms (over the world) rather than in it; FXM_SHOWCASE: the Magic menu's
#define FXM_SHOWCASE 2
int fxm_play(int effect, const char *seq, const float anchor[12], float scale, int hands);
int fxm_has_seq(int effect, const char *seq);
void fxm_set_seq(int h, const char *seq);     // another of its sequences, from its start
void fxm_restart(int h, const char *seq);     // ... even the one it's in
void fxm_move(int h, const float anchor[12]); // (an effect held in a hand: each frame)
void fxm_set_rate(int h, float rate);          // its time this much faster (a test's slow look: 0.25)
void fxm_set_hands(int h, int hands);          // drawn with the first-person arms, or in the world
void fxm_stop(int h);                         // no new particles; gone when the last fade
void fxm_kill(int h);                         // gone at once
int fxm_alive(int h);
int fxm_playing(int h, const char *seq);
// 1 once, when the playing sequence has passed this text key ("PlaceActor": a summons stands)
int fxm_key(int h, const char *name);
// Seconds into its sequence, and how long that sequence is
float fxm_time(int h, float *duration);

void fxm_update(float dt);
void fxm_update_showcase(float dt); // (the Magic menu's: on in its own time, the game paused)
// The camera (position; yaw and pitch, degrees): billboards turn to it, edges fade by it
void fxm_draw_world(const float cam[3], float yaw_deg, float pitch_deg);
void fxm_draw_hands(const float cam[3], float yaw_deg, float pitch_deg);
void fxm_draw_showcase(const float cam[3], float yaw_deg, float pitch_deg); // (the Magic menu's spell, over its backdrop)
// At most this many particles at once (the performance setting)
void fxm_set_particle_cap(int n);
// Builds an anchor: rotation from a forward direction (unit; up is the world's), scale, position
void fxm_anchor_dir(float out[12], const float pos[3], const float fwd[3], float scale);
// ... facing a yaw (degrees), upright
void fxm_anchor_yaw(float out[12], const float pos[3], float yaw_deg, float scale);

void fxm_disable(int off); // (a test's: Skyrim's effects off - the engine's own instead)
void fxm_debug(int frames); // (a test's: where each part lands, logged for this many draws)

#endif
