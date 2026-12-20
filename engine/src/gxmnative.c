#include "gxmnative.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <psp2/gxm.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/clib.h>
#ifndef OPENSKY_NATIVE
#include <vitashark.h>
#endif
#include <vitaGL.h>

#include "gamelog.h"
#include "objects.h"

#ifdef OPENSKY_NATIVE // (the native build: no vitaGL frame to draw inside - this file's drawing off; its compiles skygl's)
static SceGxmContext *vglNativeContext(void) { return NULL; }
static SceGxmShaderPatcher *vglNativePatcher(void) { return NULL; }
static SceGxmMultisampleMode vglNativeMsaa(void) { return SCE_GXM_MULTISAMPLE_NONE; }
static void vglNativeBegin(void) {}
static void vglNativeEnd(void) {}
static void *vglNativeBuffer(unsigned id) { return NULL; }
static SceGxmTexture *vglNativeTexture(unsigned id) { return NULL; }
static void *vglNativeUniforms(uint32_t size) { return NULL; }
#define vglNativeShaderProgram skygl_shader_program
#else
// vitaGL's side (the patch: third_party/vitaGL/source/native.c)
SceGxmContext *vglNativeContext(void);
SceGxmShaderPatcher *vglNativePatcher(void);
SceGxmMultisampleMode vglNativeMsaa(void);
void vglNativeBegin(void);
void vglNativeEnd(void);
void *vglNativeBuffer(unsigned id);
SceGxmTexture *vglNativeTexture(unsigned id);
void *vglNativeUniforms(uint32_t size);
const SceGxmProgram *vglNativeShaderProgram(GLuint handle);
#endif

#define MAX_VERT_UNIFORM_FLOATS 256

struct NativeProg {
	SceGxmShaderPatcherId vid, fid;
	const SceGxmProgram *vgxp, *fgxp;
	SceGxmVertexProgram *vp;
	SceGxmFragmentProgram *fp;
	uint32_t vbytes;                           // (its default uniform buffer's size)
	const SceGxmProgramParameter *u_pos, *u_uv; // (per draw)
	const SceGxmProgramParameter *u_wvp, *atmo[9];
	float shared[MAX_VERT_UNIFORM_FLOATS]; // (this pass's uniforms: copied whole into each draw's buffer)
};

static int available, enabled = 1;
static SceGxmContext *ctx;
static unsigned draws_this_frame;

int gxn_available(void) {
	return available;
}

void gxn_set_enabled(int on) {
	enabled = on;
}

int gxn_enabled(void) {
	return available && enabled;
}

// The ladder (a crash on the real Vita's GPU ends the game with no word of why, and Vita3K runs what the Vita won't):
// native drawing added back a piece a start. Each start notes its rung in ux0:data/opensky_native.txt and marks it good
// once the world has been drawn ~20 s; the next start climbs one rung. A start that finds its rung never marked good
// (the GPU crashed) goes back to the last good rung and stays there (delete the file to climb again)
// Dec 15: our own sceGxm draw calls crashed the Vita's GPU even with vitaGL's very shaders (rung 1 of the first
// ladder), so they're off; the ladder now climbs the GPU's savings drawn through vitaGL (the frame waits on the GPU)
//   0 off - the former shaders
//   1 the lean vertex shader (only the values the pixels use: the GPU stores them for every corner of the frame)
//   2 + half-precision pixel sums
//   3 + the light and fog handed on at half precision
#define LADDER_FILE "ux0:data/opensky_lean.txt"
#define RUNG_TOP 3
static const char *const RUNG_NAME[RUNG_TOP + 1] = {
    "off (the former shaders)", "1: the lean vertex shader", "2: + half-precision pixel sums",
    "3: + half-precision light and fog"};
static int rung = 1, best = 0, stay, ladder_frames;

static void ladder_write(int good) {
	SceUID fd = sceIoOpen(LADDER_FILE, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
	if (fd >= 0) {
		char text[96];
		const int n = snprintf(text, sizeof(text), "rung=%d\ngood=%d\nbest=%d\nstay=%d\n", rung, good, best, stay);
		sceIoWrite(fd, text, n), sceIoClose(fd);
	}
}

static int key(const char *text, const char *name, int dflt) {
	const char *a = strstr(text, name);
	return a ? atoi(a + strlen(name)) : dflt;
}

static void ladder_start(void) {
#ifdef OPENSKY_NATIVE // (the native build: the lean shaders' top rung, always - the ladder is the vitaGL build's)
	rung = best = RUNG_TOP, stay = 1;
	game_log("gxm: lean shaders, rung %s (the native build's)", RUNG_NAME[rung]);
	return;
#endif
	char text[128] = {0};
	SceUID fd = sceIoOpen(LADDER_FILE, SCE_O_RDONLY, 0);
	if (fd >= 0)
		sceIoRead(fd, text, sizeof(text) - 1), sceIoClose(fd);
	if (strstr(text, "rung=")) {
		const int last = key(text, "rung=", 1), good = key(text, "good=", 1);
		best = key(text, "best=", 0), stay = key(text, "stay=", 0);
		if (!good && last > 0) {
			game_log("gxm: the last start (rung %s) never ran its first 20 s - a GPU crash; back to rung %s, to stay",
			         RUNG_NAME[last], RUNG_NAME[best]);
			rung = best, stay = 1;
		} else
			rung = stay || last >= RUNG_TOP ? last : last + 1;
	}
	rung = rung < 0 ? 0 : rung > RUNG_TOP ? RUNG_TOP : rung;
	game_log("gxm: lean shaders, rung %s (best so far %d)", RUNG_NAME[rung], best);
	ladder_write(rung == 0);
}

int gxn_rung(void) {
	return rung;
}

void gxn_frame_drawn(void) { // (a world frame drawn: after ~20 s of them, this rung is good)
#ifdef OPENSKY_NATIVE
	return;
#endif
	if (rung > 0 && ++ladder_frames == 600) {
		if (rung > best)
			best = rung;
		ladder_write(1);
		game_log("gxm: rung %s ran 600 frames: marked good", RUNG_NAME[rung]);
	}
}

int gxn_init(void) {
	ladder_start();
	ctx = vglNativeContext();
	available = ctx && vglNativePatcher();
	game_log(available ? "gxm: native drawing ready" : "gxm: native drawing unavailable (vitaGL's context missing)");
	return available;
}

// Compiled through vitaGL (its calls to the Vita's own compiler, libshacccg, and its shader cache on the card - a
// compile straight from here fails under Vita3K) and used with our own calls. Fragment programs with the compiler's
// fast (half) precision: the GPU does twice the half-precision sums per clock, and an 8-bit screen can't tell
static const SceGxmProgram *compile(const char *name, const char *prefix, const char *src, int fragment, int fast) {
	const size_t n = (prefix ? strlen(prefix) : 0) + strlen(src) + 1;
	char *text = malloc(n);
	if (!text)
		return NULL;
	snprintf(text, n, "%s%s", prefix ? prefix : "", src);
	const GLuint sh = glCreateShader(fragment ? GL_CG_FRAGMENT_SHADER_EXT : GL_CG_VERTEX_SHADER_EXT);
	const char *t = text;
	glShaderSource(sh, 1, &t, NULL);
	if (fast)
		vglSetupRuntimeShaderCompiler(SHARK_OPT_FAST, GL_TRUE, GL_TRUE, GL_TRUE);
	glCompileShader(sh);
	if (fast)
		vglSetupRuntimeShaderCompiler(SHARK_OPT_FAST, GL_TRUE, GL_FALSE, GL_TRUE); // (vitaGL's own settings again)
	free(text);
	const SceGxmProgram *p = vglNativeShaderProgram(sh); // (kept: the shader object holds it)
	if (!p)
		game_log("gxm: the %s %s shader didn't compile", name, fragment ? "fragment" : "vertex");
	return p;
}

// A program as the game builds it (prefix + vertex source, fragment source; vitaGL's compiler settings), compiled
// through vitaGL and written for the native test program: ux0:data/opensky_gxmtest/<name>_v.gxp and _f.gxp
void gxn_export_program(const char *name, const char *prefix, const char *vs, const char *fs) {
	for (int f = 0; f < 2; f++) {
		char path[96];
		snprintf(path, sizeof(path), "ux0:data/opensky_gxmtest/%s_%c.gxp", name, f ? 'f' : 'v');
		const SceGxmProgram *p = compile(name, f ? NULL : prefix, f ? fs : vs, f, 0);
		SceUID fd = p ? sceIoOpen(path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666) : -1;
		if (fd >= 0) {
			sceIoWrite(fd, p, sceGxmProgramGetSize(p));
			sceIoClose(fd);
		}
		game_log("gxm: %s %s", path, fd >= 0 ? "written" : "FAILED");
	}
}

static const SceGxmProgramParameter *param(const SceGxmProgram *p, const char *name) {
	return sceGxmProgramFindParameterByName(p, name);
}

static const char *const ATMO_NAMES[9] = {"u_cam",       "u_fog",   "u_edge",       "u_haze", "u_sunDir",
                                          "u_sunGlow",   "u_lightTint", "u_torch", "u_torchColor"};

NativeProg *gxn_object_program(const char *name, const char *vs, const char *fs, int fast) {
	if (!available)
		return NULL;
	NativeProg *np = calloc(1, sizeof(NativeProg));
	if (!np)
		return NULL;
	np->vgxp = compile(name, ATMO_CG, vs, 0, 0);
	np->fgxp = compile(name, NULL, fs, 1, fast);
	SceGxmShaderPatcher *sp = vglNativePatcher();
	if (!np->vgxp || !np->fgxp || sceGxmShaderPatcherRegisterProgram(sp, np->vgxp, &np->vid) < 0 ||
	    sceGxmShaderPatcherRegisterProgram(sp, np->fgxp, &np->fid) < 0)
		goto fail;
	const SceGxmProgramParameter *pp = param(np->vgxp, "position"), *pt = param(np->vgxp, "texcoord"),
	                             *pc = param(np->vgxp, "color");
	if (!pp || !pt || !pc)
		goto fail;
	SceGxmVertexAttribute at[3] = {
	    {0, offsetof(ObjectVertex, x), SCE_GXM_ATTRIBUTE_FORMAT_S16, 4, sceGxmProgramParameterGetResourceIndex(pp)},
	    {0, offsetof(ObjectVertex, u), SCE_GXM_ATTRIBUTE_FORMAT_S16N, 2, sceGxmProgramParameterGetResourceIndex(pt)},
	    {0, offsetof(ObjectVertex, r), SCE_GXM_ATTRIBUTE_FORMAT_U8N, 4, sceGxmProgramParameterGetResourceIndex(pc)},
	};
	const SceGxmVertexStream st = {sizeof(ObjectVertex), SCE_GXM_INDEX_SOURCE_INDEX_16BIT};
	int r = sceGxmShaderPatcherCreateVertexProgram(sp, np->vid, at, 3, &st, 1, &np->vp);
	if (r < 0) {
		game_log("gxm: %s: vertex program not made (0x%08x)", name, r);
		goto fail;
	}
	// (the scene's target: 8-bit RGBA, the boot's multisampling; no blending - solid and cut out)
	r = sceGxmShaderPatcherCreateFragmentProgram(sp, np->fid, SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4, vglNativeMsaa(), NULL,
	                                             np->vgxp, &np->fp);
	if (r < 0) {
		game_log("gxm: %s: fragment program not made (0x%08x)", name, r);
		goto fail;
	}
	np->vbytes = sceGxmProgramGetDefaultUniformBufferSize(np->vgxp);
	if (np->vbytes > sizeof(np->shared)) {
		game_log("gxm: %s: %u bytes of uniforms - too many", name, (unsigned)np->vbytes);
		goto fail;
	}
	np->u_pos = param(np->vgxp, "u_pos"), np->u_uv = param(np->vgxp, "u_uv"), np->u_wvp = param(np->vgxp, "u_wvp");
	for (int i = 0; i < 9; i++)
		np->atmo[i] = param(np->vgxp, ATMO_NAMES[i]);
	game_log("gxm: %s ready (%u bytes of uniforms a draw, fragment uniforms %u)", name, (unsigned)np->vbytes,
	         (unsigned)sceGxmProgramGetDefaultUniformBufferSize(np->fgxp));
	return np;
fail:
	game_log("gxm: %s: not native - drawn through vitaGL", name);
	free(np);
	return NULL;
}

static void set(void *buf, const SceGxmProgramParameter *p, int n, const float *v) {
	if (p)
		sceGxmSetUniformDataF(buf, p, 0, n, v);
}

void gxn_begin(NativeProg *p, const float wvp[16], const AtmoValues *a) {
	vglNativeBegin();
	memset(p->shared, 0, p->vbytes);
	set(p->shared, p->u_wvp, 16, wvp);
	const float *v[9] = {a->cam, a->fog, a->edge, a->haze, a->sun_dir, a->sun_glow, a->light_tint, a->torch, a->torch_color};
	static const int n[9] = {3, 4, 2, 3, 3, 4, 3, 4, 3};
	for (int i = 0; i < 9; i++)
		set(p->shared, p->atmo[i], n[i], v[i]);
	sceGxmSetVertexProgram(ctx, p->vp);
	sceGxmSetFragmentProgram(ctx, p->fp);
}

void gxn_draw(NativeProg *p, unsigned vbo, unsigned ibo, unsigned tex, const float pos[4], const float uv[4],
              int index_count) {
	void *vdata = vglNativeBuffer(vbo), *idata = vglNativeBuffer(ibo);
	SceGxmTexture *t = vglNativeTexture(tex);
	if (!vdata || !idata || !t)
		return; // (not ready: skipped this frame)
	void *u = vglNativeUniforms(p->vbytes);
	if (!u)
		return;
	memcpy(u, p->shared, p->vbytes);
	set(u, p->u_pos, 4, pos);
	set(u, p->u_uv, 4, uv);
	sceGxmSetVertexDefaultUniformBuffer(ctx, u);
	sceGxmSetFragmentTexture(ctx, 0, t);
	sceGxmSetVertexStream(ctx, 0, vdata);
	sceGxmDraw(ctx, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, idata, index_count);
	draws_this_frame++;
}

void gxn_end(void) {
	vglNativeEnd();
}
