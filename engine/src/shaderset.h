#ifndef SHADERSET_H
#define SHADERSET_H

// The shader set: every program the game compiles, kept by a hash of its source, for the native build (no compiler).
// The vitaGL build records each one it compiles (shaderset.c: ux0:data/opensky_shaderset/<hash>.gxp); the native
// build's skygl looks them up - in its VPK (app0:shaderset/, from engine/shaderset/) first, then on the card.

#include <stddef.h>
#include <stdint.h>

#define SHADERSET_CARD_DIR "ux0:data/opensky_shaderset"
#define SHADERSET_APP_DIR "app0:shaderset"

// FNV-1a 64 over the source as glShaderSource joins it; run on over each piece
static inline uint64_t shaderset_hash_more(uint64_t h, const char *s, size_t n) {
	for (size_t i = 0; i < n; i++)
		h = (h ^ (uint8_t)s[i]) * 0x100000001B3ULL;
	return h;
}
#define SHADERSET_HASH_START 0xCBF29CE484222325ULL

#endif
