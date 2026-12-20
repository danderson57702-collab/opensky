#ifndef BODYART_H
#define BODYART_H

// Spells' art on a body: Skyrim's hit art models (a cloak's flames, a ward's shield, Oakflesh's glow, the light
// of a calmed man, a paralysed one's crackle - magicfx: each spell's "hit"), hung where the game hangs them (their
// AttachT: MagicEffectsNode, on the spine) and played as it plays them: mBegin, mLoop while it lasts, mEnd (a
// heal's one mIdle, played out; a ward's mCastStart, mCast, mCastEnd)

#define BODYART_PLAYER (-1) // (who: the player, else a creature's live index)

// What the art is for: one of each on a body at once (a new cloak's art ends the old's)
enum { BA_CLOAK, BA_ARMOUR, BA_INVISIBLE, BA_MUFFLE, BA_LIGHT, BA_WARD, BA_HEAL, BA_MIND, BA_RAISED, BA_TAGS };

// Starts (or, the same art there, renews) effect on who for seconds (<= 0: played through once); a handle, 0 none
int bodyart_on(int effect, int who, int tag, float seconds);
void bodyart_next_scale(float scale);         // (the next art started this much larger: a dual cast's)
void bodyart_off(int who, int tag);            // ends it (its mEnd), if on
int bodyart_playing(int who, int tag);         // (1: on, not ending)
void bodyart_flash(int who, int tag, const char *seq); // a moment of another of its sequences (a ward struck)
void bodyart_break(int who, int tag, const char *seq); // ends it with another of its sequences (a ward broken: mWardBreak)
void bodyart_clear(void);                      // all gone at once (a game loaded)
void bodyart_update(float dt);

#endif
