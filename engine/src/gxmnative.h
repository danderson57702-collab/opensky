#ifndef GXMNATIVE_H
#define GXMNATIVE_H

// Native sceGxm drawing (the SceGxm switch, step 1): the world's static objects drawn with our own
// programs and calls inside the frame vitaGL has open - no GL state, no per-draw translation. The rest
// of the game still draws through vitaGL. vitaGL's side: third_party/vitaGL/source/native.c (the patch).

#include <stdint.h>
#include "atmosphere.h"

typedef struct NativeProg NativeProg;

// After vitaGL is up. 0: no native drawing (every pass stays on vitaGL)
int gxn_init(void);
int gxn_available(void);

// A program from Cg source (the vertex shader gets the atmosphere's functions first). Compiled once and
// kept on the card (ux0:data/opensky_shaders/native_<hash>.gxp). The vertex layout: the objects' (ObjectVertex)
NativeProg *gxn_object_program(const char *name, const char *vs, const char *fs, int fast);

// Per frame (per pass): the program's shared uniforms - the camera's matrix and the atmosphere's
void gxn_begin(NativeProg *p, const float wvp[16], const AtmoValues *atmo);
// One static batch: its GL buffers and texture (vitaGL's names), dequantization and uv uniforms
void gxn_draw(NativeProg *p, unsigned vbo, unsigned ibo, unsigned tex, const float pos[4], const float uv[4],
              int index_count);
// Back to vitaGL (its uniform buffers bound again)
void gxn_end(void);
void gxn_export_program(const char *name, const char *prefix, const char *vs, const char *fs); // (tools/gxmtest)

// The step-1 test: native drawing on or off (Measure's A/B, the "native" autotest)
void gxn_set_enabled(int on);
int gxn_enabled(void);
// The crash ladder's rung this start (ux0:data/opensky_native.txt): 0 off, 1..4 more of native drawing each
int gxn_rung(void);
void gxn_frame_drawn(void);

#endif
