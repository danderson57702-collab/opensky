#include "fxmodel.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fileio.h"
#include <psp2/kernel/processmgr.h>
#include <vitaGL.h>
#include "gamelog.h"
#include "objects.h"
#include "sfx.h"
#include "sktex.h"

#define MAX_EFFECTS 160
#define MAX_INST 28
#define MAX_PARTS 48
#define MAX_SEQS 10
#define MAX_KEYS 24
#define MAX_TEX 16
#define MAX_PARTICLES 900
#define FPS 30.0f
#define VERT_CAP 24000

enum { // the emitter's numbers (converter/fx_bake.py EMITTER_FIELDS)
	E_SHAPE, E_DIM0, E_DIM1, E_DIM2, E_SPEED, E_SPEED_VAR, E_DECL, E_DECL_VAR, E_PLANAR, E_PLANAR_VAR,
	E_R, E_G, E_B, E_A, E_RADIUS, E_RADIUS_VAR, E_LIFE, E_LIFE_VAR, E_BIRTH,
	E_FADE_IN, E_FADE_OUT, E_C1_END, E_C2_START, E_C2_END, E_C3_START,
	E_C1, E_C2 = E_C1 + 4, E_C3 = E_C2 + 4, E_HAS_COLORS = E_C3 + 4, E_SCALE0,
	E_GRAV_X = E_SCALE0 + 16, E_GRAV_Y, E_GRAV_Z, E_GRAV_STRENGTH, E_GRAV_DECAY, E_GRAV_SPHERICAL, E_TURB, E_TURB_SCALE,
	E_GPOS, E_DRAG = E_GPOS + 3, E_ROT_SPEED, E_ROT_SPEED_VAR, E_ROT_ANGLE, E_ROT_ANGLE_VAR, E_ROT_RANDOM,
	E_SUB_START, E_SUB_END, E_SUB_LOOP, E_SUB_FRAMES, E_SUB_FUDGE, E_SPAWN, E_COUNT
};

enum { T_MATRIX = 1, T_LOCAL = 2, T_VIS = 4, T_ALPHA = 8, T_COLOR = 16, T_SCALE = 32, T_UVOFF = 64, T_UVSCALE = 128,
       T_BIRTH = 256, T_ACTIVE = 512, T_BILLBOARD = 0x8000 };

typedef struct {
	float pos[3], uv[2], n[3];
	uint8_t rgba[4];
} Vert;

typedef struct {
	uint8_t kind, blend, billboard, flags;
	int tex; // (the effect's texture index, -1 none)
	float base[4], base_scale, uvo[2], uvs[2], falloff[4];
	int nv, nt;
	Vert *v;
	uint16_t *idx;
	float e[E_COUNT];
	int nrects;
	float (*rects)[4];
} Part;

typedef struct {
	uint16_t mask;
	float *mat, *loc, *alpha, *color, *scale, *uvo, *uvs, *birth;
	uint8_t *vis, *active;
} Track;

typedef struct {
	char name[24];
	int once;
	float dur;
	int frames, nkeys;
	float key_t[MAX_KEYS];
	char key_name[MAX_KEYS][28];
	Track *tracks; // (one a part)
} Seq;

typedef struct {
	char key[56];
	int loaded, failed;
	int ntex;
	GLuint tex[MAX_TEX][4]; // (a gradient's texture at its rows for colours 1, 0.7, 0.45, 0.2: the converter's _r2..4)
	uint8_t pal_color[MAX_TEX]; // (its colour the gradient's: the colour picks the row, not tints it)
	int nparts;
	Part parts[MAX_PARTS];
	int nseq;
	Seq seqs[MAX_SEQS];
	float radius;
} Effect;

typedef struct {
	int used;
	uint8_t gen;
	int effect, seq, hands, stopping;
	float t, scale, rate;
	float anchor[12];
	float acc[MAX_PARTS];
	uint32_t keys_seen;
} Inst;

typedef struct {
	int16_t inst;
	uint8_t part, world;
	float pos[3], vel[3];
	float age, life, size, angle, spin;
	uint8_t frame0;
} Particle;

static char pack[256];
static Effect effects[MAX_EFFECTS];
static int neffects;
static Inst insts[MAX_INST];
static Particle parts_pool[MAX_PARTICLES];
static int nparticles, particle_cap = 600;
static struct {
	char key[48];
	FxmSpellArt art;
} spell_art[160];
static int nspell_art;
static struct {
	char name[24];
	char key[56];
} named[16];
static int nnamed;
static unsigned rng = 0x9e3779b9u;
static int disabled; // (a test's "hud fxoff": none of it - ours instead)
void fxm_disable(int off) {
	disabled = off;
}
static int debug_frames; // (a test's look at where the parts land: logged for this many draws)
void fxm_debug(int frames) {
	debug_frames = frames;
}

static float frand(void) {
	rng = rng * 1664525u + 1013904223u;
	return (rng >> 8) * (1.0f / 16777216.0f);
}
static float srand1(void) {
	return frand() * 2.0f - 1.0f;
}

// --- loading --------------------------------------------------------------------------------------
typedef struct {
	const uint8_t *p, *end;
	int bad;
} Rd;

static int rd_need(Rd *r, size_t n) {
	if (r->bad || (size_t)(r->end - r->p) < n) {
		r->bad = 1;
		return 0;
	}
	return 1;
}
static unsigned rd_u8(Rd *r) {
	return rd_need(r, 1) ? *r->p++ : 0;
}
static unsigned rd_u16(Rd *r) {
	if (!rd_need(r, 2))
		return 0;
	unsigned v = r->p[0] | (r->p[1] << 8);
	r->p += 2;
	return v;
}
static float rd_f32(Rd *r) {
	float f = 0.0f;
	if (rd_need(r, 4))
		memcpy(&f, r->p, 4), r->p += 4;
	return f;
}
static void rd_floats(Rd *r, float *out, int n) {
	if (rd_need(r, (size_t)n * 4))
		memcpy(out, r->p, (size_t)n * 4), r->p += (size_t)n * 4;
	else
		memset(out, 0, (size_t)n * 4);
}
static void rd_str(Rd *r, char *out, int cap) {
	const unsigned n = rd_u8(r);
	if (!rd_need(r, n)) {
		out[0] = 0;
		return;
	}
	const int k = (int)n < cap - 1 ? (int)n : cap - 1;
	memcpy(out, r->p, k);
	out[k] = 0;
	r->p += n;
}

// A track's values: once, or a frame each (animated)
static void *rd_track(Rd *r, int animated, int frames, int stride, int bytes) {
	const int n = (animated ? frames : 1) * stride;
	if (bytes == 1) {
		uint8_t *o = malloc(n);
		if (o && rd_need(r, n))
			memcpy(o, r->p, n), r->p += n;
		return o;
	}
	float *o = malloc(sizeof(float) * n);
	if (o)
		rd_floats(r, o, n);
	return o;
}

static GLuint texture_of(const char *name) {
	static struct {
		char name[64];
		GLuint tex;
	} cache[256];
	static int ncache;
	for (int i = 0; i < ncache; i++)
		if (!strcmp(cache[i].name, name))
			return cache[i].tex;
	char path[320];
	snprintf(path, sizeof(path), "%smagicfx/%s.sktex", pack, name);
	GLuint t = sktex_load(path);
	if (ncache < 256)
		snprintf(cache[ncache].name, sizeof(cache[0].name), "%s", name), cache[ncache++].tex = t;
	return t;
}

static int load(Effect *fx) {
	char path[320];
	snprintf(path, sizeof(path), "%smagicfx/%s.skfx", pack, fx->key);
	long size = 0;
	uint8_t *data = file_read_all(path, &size);
	if (!data || size < 16 || memcmp(data, "SKFX", 4)) {
		free(data);
		game_log("fxmodel: %s missing", fx->key);
		return 0;
	}
	Rd r = {data + 4, data + size, 0};
	const unsigned version = rd_u16(&r), ntex = rd_u16(&r), np = rd_u16(&r), ns = rd_u16(&r);
	fx->radius = rd_f32(&r);
	if (version != 1 || np > MAX_PARTS) {
		free(data);
		game_log("fxmodel: %s: version %u, %u parts - not read", fx->key, version, np);
		return 0;
	}
	fx->ntex = 0;
	for (unsigned i = 0; i < ntex; i++) {
		char name[64];
		rd_str(&r, name, sizeof(name));
		if (fx->ntex < MAX_TEX) {
			GLuint *t = fx->tex[fx->ntex];
			t[0] = t[1] = t[2] = t[3] = texture_of(name);
			const char *g = strstr(name, "__"); // ("fxm_<texture>__<gradient>c|a|ca": one through a gradient)
			if (g) {
				for (int r = 1; r < 4; r++) {
					char row[80];
					snprintf(row, sizeof(row), "%s_r%d", name, r + 1);
					t[r] = texture_of(row);
					if (!t[r])
						t[r] = t[r - 1];
				}
				const size_t n = strlen(name);
				fx->pal_color[fx->ntex] = name[n - 1] == 'c' || (n > 1 && name[n - 2] == 'c');
			}
			fx->ntex++;
		}
	}
	fx->nparts = np;
	for (unsigned i = 0; i < np; i++) {
		Part *p = &fx->parts[i];
		memset(p, 0, sizeof(*p));
		p->kind = rd_u8(&r), p->blend = rd_u8(&r), p->billboard = rd_u8(&r), p->flags = rd_u8(&r);
		const unsigned t = rd_u16(&r);
		rd_u16(&r);
		p->tex = t < (unsigned)fx->ntex ? (int)t : -1;
		rd_floats(&r, p->base, 4);
		p->base_scale = rd_f32(&r);
		rd_floats(&r, p->uvo, 2);
		rd_floats(&r, p->uvs, 2);
		rd_floats(&r, p->falloff, 4);
		if (p->kind == 0) {
			p->nv = rd_u16(&r), p->nt = rd_u16(&r);
			p->v = malloc(sizeof(Vert) * (p->nv ? p->nv : 1));
			p->idx = malloc(sizeof(uint16_t) * 3 * (p->nt ? p->nt : 1));
			if (!p->v || !p->idx)
				return free(data), 0;
			for (int k = 0; k < p->nv; k++) {
				Vert *v = &p->v[k];
				rd_floats(&r, v->pos, 3);
				rd_floats(&r, v->uv, 2);
				for (int c = 0; c < 3; c++)
					v->n[c] = (int8_t)rd_u8(&r) / 127.0f;
				rd_u8(&r);
				for (int c = 0; c < 4; c++)
					v->rgba[c] = (uint8_t)rd_u8(&r);
			}
			for (int k = 0; k < p->nt * 3; k++) {
				p->idx[k] = (uint16_t)rd_u16(&r);
				if (p->idx[k] >= p->nv)
					p->idx[k] = 0;
			}
			if ((p->nt * 6) % 4)
				rd_u16(&r);
		} else {
			const unsigned count = rd_u16(&r), nrects = rd_u16(&r);
			float tmp[E_COUNT + 32];
			const unsigned keep = count < E_COUNT ? count : E_COUNT;
			rd_floats(&r, tmp, (int)keep);
			for (unsigned k = keep; k < count; k++)
				rd_f32(&r);
			memset(p->e, 0, sizeof(p->e));
			memcpy(p->e, tmp, sizeof(float) * keep);
			p->nrects = nrects;
			p->rects = malloc(sizeof(float) * 4 * (nrects ? nrects : 1));
			if (!p->rects)
				return free(data), 0;
			rd_floats(&r, &p->rects[0][0], (int)nrects * 4);
			if (!nrects)
				p->rects[0][0] = 0, p->rects[0][1] = 0, p->rects[0][2] = 1, p->rects[0][3] = 1, p->nrects = 1;
		}
	}
	fx->nseq = 0;
	for (unsigned s = 0; s < ns && !r.bad; s++) {
		Seq tmp, *q = fx->nseq < MAX_SEQS ? &fx->seqs[fx->nseq] : &tmp;
		memset(q, 0, sizeof(*q));
		rd_str(&r, q->name, sizeof(q->name));
		q->once = rd_u8(&r) != 0;
		rd_u8(&r);
		q->dur = rd_f32(&r);
		q->frames = rd_u16(&r);
		const unsigned nk = rd_u16(&r);
		for (unsigned k = 0; k < nk; k++) {
			float kt = rd_f32(&r);
			char kn[64];
			rd_str(&r, kn, sizeof(kn));
			if (q->nkeys < MAX_KEYS)
				q->key_t[q->nkeys] = kt, snprintf(q->key_name[q->nkeys++], sizeof(q->key_name[0]), "%s", kn);
		}
		q->tracks = calloc(np ? np : 1, sizeof(Track));
		if (!q->tracks)
			break;
		for (unsigned i = 0; i < np; i++) {
			Track *tr = &q->tracks[i];
			tr->mask = (uint16_t)rd_u16(&r);
			const int F = q->frames;
			tr->mat = rd_track(&r, tr->mask & T_MATRIX, F, 12, 4);
			if (tr->mask & T_BILLBOARD)
				tr->loc = rd_track(&r, tr->mask & T_LOCAL, F, 12, 4);
			tr->vis = rd_track(&r, tr->mask & T_VIS, F, 1, 1);
			tr->alpha = rd_track(&r, tr->mask & T_ALPHA, F, 1, 4);
			tr->color = rd_track(&r, tr->mask & T_COLOR, F, 3, 4);
			tr->scale = rd_track(&r, tr->mask & T_SCALE, F, 1, 4);
			tr->uvo = rd_track(&r, tr->mask & T_UVOFF, F, 2, 4);
			tr->uvs = rd_track(&r, tr->mask & T_UVSCALE, F, 2, 4);
			tr->birth = rd_track(&r, tr->mask & T_BIRTH, F, 1, 4);
			tr->active = rd_track(&r, tr->mask & T_ACTIVE, F, 1, 1);
		}
		if (q != &tmp)
			fx->nseq++;
	}
	free(data);
	if (r.bad) {
		game_log("fxmodel: %s: cut short", fx->key);
		return 0;
	}
	return 1;
}

static int effect_slot(const char *key) {
	if (!key || !key[0])
		return -1;
	for (int i = 0; i < neffects; i++)
		if (!strcmp(effects[i].key, key))
			return i;
	if (neffects >= MAX_EFFECTS)
		return -1;
	Effect *fx = &effects[neffects];
	memset(fx, 0, sizeof(*fx));
	snprintf(fx->key, sizeof(fx->key), "%s", key);
	return neffects++;
}

int fxm_effect(const char *key) {
	const int i = effect_slot(key);
	if (i < 0)
		return -1;
	Effect *fx = &effects[i];
	if (!fx->loaded && !fx->failed) {
		const SceUInt64 t0 = sceKernelGetProcessTimeWide();
		if (load(fx))
			fx->loaded = 1;
		else
			fx->failed = 1;
		game_log("fxmodel: %s read in (%u ms)", fx->key, (unsigned)((sceKernelGetProcessTimeWide() - t0) / 1000));
	}
	return fx->loaded ? i : -1;
}

int fxm_named(const char *name) {
	for (int i = 0; i < nnamed; i++)
		if (!strcmp(named[i].name, name))
			return fxm_effect(named[i].key);
	return -1;
}

static void read_lines(const char *file, void (*each)(char **f, int n)) {
	char path[320];
	snprintf(path, sizeof(path), "%smagicfx/%s", pack, file);
	long size = 0;
	char *text = file_read_all(path, &size), *buf = text ? realloc(text, size + 1) : NULL;
	if (!buf) {
		free(text);
		return;
	}
	buf[size] = 0;
	for (char *line = buf; line && *line;) {
		char *nl = strchr(line, '\n');
		if (nl)
			*nl = 0;
		char *f[8];
		int n = 0;
		for (char *p = line; n < 8;) {
			f[n++] = p;
			char *bar = strchr(p, '|');
			if (!bar)
				break;
			*bar = 0, p = bar + 1;
		}
		each(f, n);
		line = nl ? nl + 1 : NULL;
	}
	free(buf);
}

static int lazy_key(const char *key) { // (registered now, read when first played)
	return key && key[0] ? effect_slot(key) : -1;
}

static void each_spell(char **f, int n) {
	if (n < 6 || nspell_art >= (int)(sizeof(spell_art) / sizeof(spell_art[0])))
		return;
	snprintf(spell_art[nspell_art].key, sizeof(spell_art[0].key), "%s", f[0]);
	FxmSpellArt *a = &spell_art[nspell_art++].art;
	a->cast = lazy_key(f[1]), a->proj = lazy_key(f[2]), a->expl = lazy_key(f[3]), a->hit = lazy_key(f[4]);
	int r = 255, g = 255, b = 255;
	sscanf(f[5], "%d %d %d", &r, &g, &b);
	a->light[0] = (uint8_t)r, a->light[1] = (uint8_t)g, a->light[2] = (uint8_t)b;
}

static void each_named(char **f, int n) {
	if (n < 2 || nnamed >= 16)
		return;
	snprintf(named[nnamed].name, sizeof(named[0].name), "%s", f[0]);
	snprintf(named[nnamed++].key, sizeof(named[0].key), "%s", f[1]);
}

void fxm_init(const char *pack_dir) {
	snprintf(pack, sizeof(pack), "%s", pack_dir);
	read_lines("spells.txt", each_spell);
	read_lines("extra.txt", each_named);
	game_log("fxmodel: the art of %d spells, %d effect models known, %d named", nspell_art, neffects, nnamed);
}

// A spell's effects read in now - its cast, shot, burst and hit models and their textures - not the first frame one
// plays (each a file read and texture uploads in that frame: the stutter the first time each spell was readied)
void fxm_warm_spell(const char *spell_key) {
	const FxmSpellArt *art = spell_key ? fxm_spell_art(spell_key) : NULL;
	if (!art || disabled)
		return;
	const int e[4] = {art->cast, art->proj, art->expl, art->hit};
	for (int k = 0; k < 4; k++)
		if (e[k] >= 0 && e[k] < neffects && !effects[e[k]].loaded && !effects[e[k]].failed)
			fxm_effect(effects[e[k]].key);
}

const FxmSpellArt *fxm_spell_art(const char *spell_key) {
	for (int i = 0; i < nspell_art; i++)
		if (!strcmp(spell_art[i].key, spell_key))
			return &spell_art[i].art;
	return NULL;
}

// --- instances ------------------------------------------------------------------------------------
static int seq_of(const Effect *fx, const char *name) {
	if (!name)
		return 0;
	for (int i = 0; i < fx->nseq; i++)
		if (!strcmp(fx->seqs[i].name, name))
			return i;
	return -1;
}

int fxm_has_seq(int effect, const char *seq) {
	if (effect < 0 || effect >= neffects)
		return 0;
	if (!effects[effect].loaded && fxm_effect(effects[effect].key) < 0)
		return 0;
	return seq_of(&effects[effect], seq) >= 0;
}

static Inst *inst_of(int h) {
	const int slot = (h & 0xff) - 1;
	if (slot < 0 || slot >= MAX_INST || !insts[slot].used || insts[slot].gen != ((h >> 8) & 0xff))
		return NULL;
	return &insts[slot];
}

int fxm_play(int effect, const char *seq, const float anchor[12], float scale, int hands) {
	if (disabled || effect < 0 || effect >= neffects)
		return 0;
	if (!effects[effect].loaded && fxm_effect(effects[effect].key) < 0)
		return 0;
	const Effect *fx = &effects[effect];
	int s = seq_of(fx, seq);
	if (s < 0)
		s = 0;
	if (!fx->nseq)
		return 0;
	for (int i = 0; i < MAX_INST; i++) {
		Inst *in = &insts[i];
		if (in->used)
			continue;
		const uint8_t gen = (uint8_t)(in->gen + 1 ? in->gen + 1 : 1);
		memset(in, 0, sizeof(*in));
		in->used = 1, in->gen = gen, in->effect = effect, in->seq = s, in->scale = scale, in->hands = hands, in->rate = 1.0f;
		memcpy(in->anchor, anchor, sizeof(in->anchor));
		return (i + 1) | (gen << 8);
	}
	return 0;
}

void fxm_set_seq(int h, const char *seq) {
	Inst *in = inst_of(h);
	if (!in)
		return;
	const int s = seq_of(&effects[in->effect], seq);
	if (s >= 0 && s != in->seq)
		in->seq = s, in->t = 0.0f, in->keys_seen = 0;
}

void fxm_restart(int h, const char *seq) {
	Inst *in = inst_of(h);
	if (!in)
		return;
	const int s = seq_of(&effects[in->effect], seq);
	if (s >= 0)
		in->seq = s, in->t = 0.0f, in->keys_seen = 0, in->stopping = 0;
}

int fxm_playing(int h, const char *seq) {
	const Inst *in = inst_of(h);
	return in && !strcmp(effects[in->effect].seqs[in->seq].name, seq);
}

void fxm_set_rate(int h, float rate) {
	Inst *in = inst_of(h);
	if (in)
		in->rate = rate;
}

void fxm_set_hands(int h, int hands) {
	Inst *in = inst_of(h);
	if (in)
		in->hands = hands;
}

void fxm_move(int h, const float anchor[12]) {
	Inst *in = inst_of(h);
	if (in)
		memcpy(in->anchor, anchor, sizeof(in->anchor));
}

void fxm_stop(int h) {
	Inst *in = inst_of(h);
	if (in)
		in->stopping = 1;
}

static void free_inst(int slot) {
	insts[slot].used = 0;
	int n = 0;
	for (int i = 0; i < nparticles; i++)
		if (parts_pool[i].inst != slot)
			parts_pool[n++] = parts_pool[i];
	nparticles = n;
}

void fxm_kill(int h) {
	if (inst_of(h))
		free_inst((h & 0xff) - 1);
}

int fxm_alive(int h) {
	return inst_of(h) != NULL;
}

int fxm_key(int h, const char *name) {
	Inst *in = inst_of(h);
	if (!in)
		return 0;
	const Seq *q = &effects[in->effect].seqs[in->seq];
	for (int k = 0; k < q->nkeys && k < 32; k++)
		if (!strcmp(q->key_name[k], name) && in->t >= q->key_t[k] && !(in->keys_seen & (1u << k))) {
			in->keys_seen |= 1u << k;
			return 1;
		}
	return 0;
}

float fxm_time(int h, float *duration) {
	const Inst *in = inst_of(h);
	if (!in) {
		if (duration)
			*duration = 0.0f;
		return 0.0f;
	}
	if (duration)
		*duration = effects[in->effect].seqs[in->seq].dur;
	return in->t;
}

void fxm_set_particle_cap(int n) {
	particle_cap = n < 60 ? 60 : n > MAX_PARTICLES ? MAX_PARTICLES : n;
}

// --- maths ----------------------------------------------------------------------------------------
static void mat_mul(float out[12], const float a[12], const float b[12]) { // out = a then b inside it (a o b)
	float o[12];
	for (int i = 0; i < 3; i++) {
		for (int j = 0; j < 3; j++)
			o[i * 3 + j] = a[i * 3] * b[j] + a[i * 3 + 1] * b[3 + j] + a[i * 3 + 2] * b[6 + j];
		o[9 + i] = a[i * 3] * b[9] + a[i * 3 + 1] * b[10] + a[i * 3 + 2] * b[11] + a[9 + i];
	}
	memcpy(out, o, sizeof(o));
}
static void xform(const float m[12], const float p[3], float out[3]) {
	for (int i = 0; i < 3; i++)
		out[i] = m[i * 3] * p[0] + m[i * 3 + 1] * p[1] + m[i * 3 + 2] * p[2] + m[9 + i];
}
static void rotate(const float m[12], const float p[3], float out[3]) {
	for (int i = 0; i < 3; i++)
		out[i] = m[i * 3] * p[0] + m[i * 3 + 1] * p[1] + m[i * 3 + 2] * p[2];
}

void fxm_anchor_dir(float out[12], const float pos[3], const float fwd[3], float scale) {
	// (the effect's own forward is Skyrim's +Y: the engine's -Z)
	float f[3] = {fwd[0], fwd[1], fwd[2]};
	const float fl = sqrtf(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]);
	if (fl < 1e-5f)
		f[0] = 0, f[1] = 0, f[2] = -1;
	else
		f[0] /= fl, f[1] /= fl, f[2] /= fl;
	float up[3] = {0, 1, 0};
	if (fabsf(f[1]) > 0.98f)
		up[0] = 0, up[1] = 0, up[2] = 1;
	float x[3] = {up[1] * -f[2] - up[2] * -f[1], up[2] * -f[0] - up[0] * -f[2], up[0] * -f[1] - up[1] * -f[0]}; // up x back
	const float xl = sqrtf(x[0] * x[0] + x[1] * x[1] + x[2] * x[2]);
	x[0] /= xl, x[1] /= xl, x[2] /= xl;
	const float z[3] = {-f[0], -f[1], -f[2]};
	const float y[3] = {z[1] * x[2] - z[2] * x[1], z[2] * x[0] - z[0] * x[2], z[0] * x[1] - z[1] * x[0]};
	for (int i = 0; i < 3; i++) // (columns: the effect's x, y, z axes in the world)
		out[i * 3] = x[i] * scale, out[i * 3 + 1] = y[i] * scale, out[i * 3 + 2] = z[i] * scale;
	out[9] = pos[0], out[10] = pos[1], out[11] = pos[2];
}

void fxm_anchor_yaw(float out[12], const float pos[3], float yaw_deg, float scale) {
	const float y = yaw_deg * 3.14159265f / 180.0f;
	const float f[3] = {sinf(y), 0.0f, -cosf(y)};
	fxm_anchor_dir(out, pos, f, scale);
}

// A track's value at the instance's time: between its two frames
static void sample(const float *base, int animated, int frames, int stride, float ft, float *out) {
	if (!base) {
		memset(out, 0, sizeof(float) * stride);
		return;
	}
	if (!animated || frames <= 1) {
		memcpy(out, base, sizeof(float) * stride);
		return;
	}
	int i0 = (int)ft;
	if (i0 < 0)
		i0 = 0;
	if (i0 > frames - 1)
		i0 = frames - 1;
	const int i1 = i0 + 1 < frames ? i0 + 1 : i0;
	const float f = ft - i0 > 1.0f ? 1.0f : ft - i0 < 0.0f ? 0.0f : ft - i0;
	for (int k = 0; k < stride; k++)
		out[k] = base[i0 * stride + k] + (base[i1 * stride + k] - base[i0 * stride + k]) * f;
}
static int sample_b(const uint8_t *base, int animated, int frames, float ft) {
	if (!base)
		return 1;
	if (!animated)
		return base[0];
	int i = (int)ft;
	return base[i < 0 ? 0 : i > frames - 1 ? frames - 1 : i];
}

// --- particles ------------------------------------------------------------------------------------
static void part_matrix(const Inst *in, const Part *p, const Track *tr, const Seq *q, float ft, float out[12]);

// One particle: em places the emitter in the effect (or, under a billboard, in the world: then
// the particle is the world's)
static void spawn(int slot, const Inst *in, int pi, const Part *p, const float em[12], int em_world) {
	if (nparticles >= particle_cap)
		return;
	const float *e = p->e;
	float lp[3] = {0, 0, 0};
	switch ((int)e[E_SHAPE]) {
	case 0: // box (Skyrim's width, height, depth: x, y, z - the engine's x, -z, y)
		lp[0] = srand1() * e[E_DIM0] * 0.5f, lp[2] = -srand1() * e[E_DIM1] * 0.5f, lp[1] = srand1() * e[E_DIM2] * 0.5f;
		break;
	case 1: { // sphere
		float d[3];
		do
			d[0] = srand1(), d[1] = srand1(), d[2] = srand1();
		while (d[0] * d[0] + d[1] * d[1] + d[2] * d[2] > 1.0f);
		for (int k = 0; k < 3; k++)
			lp[k] = d[k] * e[E_DIM0];
		break;
	}
	case 2: { // cylinder about the up axis
		const float a = frand() * 6.2831853f, rr = sqrtf(frand()) * e[E_DIM0];
		lp[0] = cosf(a) * rr, lp[2] = sinf(a) * rr, lp[1] = srand1() * e[E_DIM1] * 0.5f;
		break;
	}
	default: { // a mesh's surface: a sphere about it
		float d[3] = {srand1(), srand1(), srand1()};
		const float l = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]) + 1e-5f;
		for (int k = 0; k < 3; k++)
			lp[k] = d[k] / l * e[E_DIM0];
	}
	}
	const float decl = e[E_DECL] + srand1() * e[E_DECL_VAR], planar = e[E_PLANAR] + srand1() * e[E_PLANAR_VAR];
	float dir[3] = {sinf(decl) * cosf(planar), cosf(decl), -sinf(decl) * sinf(planar)};
	if ((int)e[E_SHAPE] == 3) { // (from a mesh: outward)
		const float l = sqrtf(lp[0] * lp[0] + lp[1] * lp[1] + lp[2] * lp[2]);
		if (l > 1e-5f)
			dir[0] = lp[0] / l, dir[1] = lp[1] / l, dir[2] = lp[2] / l;
	}
	const float speed = e[E_SPEED] + srand1() * e[E_SPEED_VAR] * 0.5f;
	Particle *q = &parts_pool[nparticles++];
	memset(q, 0, sizeof(*q));
	q->inst = (int16_t)slot, q->part = (uint8_t)pi, q->world = (p->flags & 2) != 0 || em_world;
	float wp[3], wd[3];
	xform(em, lp, wp);
	rotate(em, dir, wd);
	if (em_world) {
		memcpy(q->pos, wp, sizeof(wp));
	} else if (q->world) { // (left where it was made: the effect moves on without it)
		xform(in->anchor, wp, q->pos);
		rotate(in->anchor, wd, dir);
		memcpy(wd, dir, sizeof(wd));
	} else {
		memcpy(q->pos, wp, sizeof(wp));
	}
	for (int k = 0; k < 3; k++)
		q->vel[k] = wd[k] * speed;
	q->life = fmaxf(0.05f, e[E_LIFE] + srand1() * e[E_LIFE_VAR] * 0.5f);
	q->size = fmaxf(0.001f, e[E_RADIUS] + srand1() * e[E_RADIUS_VAR] * 0.5f);
	q->angle = e[E_ROT_ANGLE] + srand1() * e[E_ROT_ANGLE_VAR];
	q->spin = e[E_ROT_SPEED] + srand1() * e[E_ROT_SPEED_VAR];
	if (e[E_ROT_RANDOM] > 0.5f && frand() < 0.5f)
		q->spin = -q->spin;
	q->frame0 = (uint8_t)(frand() * 255.0f);
}

// An effect's sound at its mark (a text key "SoundPlay.<Skyrim's sound>"): the pack's sound for it
static void key_sound(const char *key, const float at[3]) {
	static const char *const map[][2] = {
		{"MAGConjurePortal", "mag_conjure_portal"},
		{"NPCConjurePortalOpen2DSD", "mag_portal_open"},
		{"NPCConjurePortalClose2DSD", "mag_portal_close"},
	};
	if (strncmp(key, "SoundPlay.", 10))
		return;
	for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++)
		if (!strcmp(key + 10, map[i][0])) {
			sfx_play_at(map[i][1], at, 30.0f);
			return;
		}
}

// (layer: the world's and the arms' instances (-1), or only those of one layer - the Magic menu's showcase, on while the
// game's paused)
static void update(float dt, int layer) {
	if (dt <= 0.0f)
		return;
	for (int s = 0; s < MAX_INST; s++) {
		Inst *in = &insts[s];
		if (!in->used || (layer < 0 ? in->hands == FXM_SHOWCASE : in->hands != layer))
			continue;
		const Effect *fx = &effects[in->effect];
		const Seq *q = &fx->seqs[in->seq];
		const float t0 = in->t;
		in->t += dt * in->rate;
		if (!in->stopping)
			for (int k = 0; k < q->nkeys; k++) // (its sounds, as their marks pass)
				if ((q->key_t[k] > t0 || (t0 == 0.0f && q->key_t[k] == 0.0f)) && q->key_t[k] <= in->t)
					key_sound(q->key_name[k], &in->anchor[9]);
		if (q->dur > 0.0f && in->t > q->dur) {
			if (q->once) {
				in->t = q->dur;
				if (fx->nseq <= 1) // (a one-play effect played out - a portal, a burst: its particles fade, nothing
					in->stopping = 1; // more comes; a hand's waits in its last frame for its next sequence)
			} else {
				in->t = fmodf(in->t, q->dur);
				in->keys_seen = 0;
			}
		}
		const float ft = in->t * FPS;
		int alive_parts = 0;
		for (int i = 0; i < fx->nparts; i++) {
			const Part *p = &fx->parts[i];
			if (p->kind != 1)
				continue;
			const Track *tr = &q->tracks[i];
			float birth;
			sample(tr->birth, tr->mask & T_BIRTH, q->frames, 1, ft, &birth);
			if (birth < 0.0f)
				birth = p->e[E_BIRTH];
			const int on = !in->stopping && sample_b(tr->active, tr->mask & T_ACTIVE, q->frames, ft) &&
			               sample_b(tr->vis, tr->mask & T_VIS, q->frames, ft);
			if (!on || birth <= 0.0f) {
				in->acc[i] = 0.0f;
				continue;
			}
			in->acc[i] += birth * dt;
			float em[12];
			const int bb = (tr->mask & T_BILLBOARD) && p->billboard;
			if (bb) // (under a billboard: turned to the camera as last drawn)
				part_matrix(in, p, tr, q, ft, em);
			else
				sample(tr->mat, tr->mask & T_MATRIX, q->frames, 12, ft, em);
			int n = (int)in->acc[i];
			in->acc[i] -= n;
			if (n > 24)
				n = 24;
			while (n--)
				spawn(s, in, i, p, em, bb);
			alive_parts = 1;
		}
		(void)alive_parts;
	}
	// The particles: gravity, drag, a stir; their age
	int n = 0;
	for (int i = 0; i < nparticles; i++) {
		Particle *q = &parts_pool[i];
		const Inst *in = &insts[q->inst];
		if (!in->used)
			continue;
		if (layer < 0 ? in->hands == FXM_SHOWCASE : in->hands != layer) { // (another layer's: as it was)
			parts_pool[n++] = *q;
			continue;
		}
		q->age += dt;
		if (q->age >= q->life)
			continue;
		const float *e = effects[in->effect].parts[q->part].e;
		float g[3] = {e[E_GRAV_X], e[E_GRAV_Y], e[E_GRAV_Z]};
		if (e[E_GRAV_SPHERICAL] > 0.5f) {
			const float c[3] = {e[E_GPOS] - q->pos[0], e[E_GPOS + 1] - q->pos[1], e[E_GPOS + 2] - q->pos[2]};
			const float l = sqrtf(c[0] * c[0] + c[1] * c[1] + c[2] * c[2]) + 1e-4f;
			g[0] = c[0] / l, g[1] = c[1] / l, g[2] = c[2] / l;
		}
		if (q->world) {
			float w[3];
			rotate(in->anchor, g, w);
			const float l = sqrtf(w[0] * w[0] + w[1] * w[1] + w[2] * w[2]) + 1e-6f;
			g[0] = w[0] / l, g[1] = w[1] / l, g[2] = w[2] / l;
		}
		const float gs = e[E_GRAV_STRENGTH];
		for (int k = 0; k < 3; k++) {
			q->vel[k] += (g[k] * gs + srand1() * e[E_TURB]) * dt;
			if (e[E_DRAG] > 0.0f)
				q->vel[k] *= fmaxf(0.0f, 1.0f - e[E_DRAG] * dt);
			q->pos[k] += q->vel[k] * dt;
		}
		q->angle += q->spin * dt;
		parts_pool[n++] = *q;
	}
	nparticles = n;
	// Played out: gone once nothing of it is left
	for (int s = 0; s < MAX_INST; s++) {
		Inst *in = &insts[s];
		if (!in->used || !in->stopping || (layer < 0 ? in->hands == FXM_SHOWCASE : in->hands != layer))
			continue;
		const Seq *q = &effects[in->effect].seqs[in->seq];
		int left = 0;
		for (int i = 0; i < nparticles && !left; i++)
			left = parts_pool[i].inst == s;
		if (!left && (in->t >= q->dur || q->dur <= 0.0f || !q->once))
			in->used = 0;
	}
}

void fxm_update(float dt) {
	update(dt, -1);
}

void fxm_update_showcase(float dt) {
	update(dt, FXM_SHOWCASE);
}

// --- drawing --------------------------------------------------------------------------------------
static ObjectsFxVertex verts[VERT_CAP];
static int nverts;
static float cam_pos[3], cam_r[3], cam_u[3], cam_f[3];

static uint8_t to8(float v) {
	v *= 127.5f; // (the program doubles: 1 is 127)
	return (uint8_t)(v < 0.0f ? 0.0f : v > 255.0f ? 255.0f : v);
}

// A gradient's row nearest a colour (Skyrim looks its gradient up on the row at the colour now)
static int row_of(float v) {
	return v >= 0.85f ? 0 : v >= 0.575f ? 1 : v >= 0.325f ? 2 : 3;
}
static GLuint tex_at(const Effect *fx, int t, int row) {
	return t >= 0 && t < fx->ntex ? fx->tex[t][row] : 0;
}
static int pal_color(const Effect *fx, int t) {
	return t >= 0 && t < fx->ntex && fx->pal_color[t];
}

static void emit_batch(int start, GLuint tex, int over) {
	if (nverts > start)
		objects_fx_tris(&verts[start], nverts - start, tex, over);
}

// A part's place this frame: the anchor, its frame's matrix (a billboard's turned to the camera)
static void part_matrix(const Inst *in, const Part *p, const Track *tr, const Seq *q, float ft, float out[12]) {
	float m[12];
	sample(tr->mat, tr->mask & T_MATRIX, q->frames, 12, ft, m);
	if (!(tr->mask & T_BILLBOARD) || !p->billboard) {
		mat_mul(out, in->anchor, m);
		return;
	}
	float b[12], loc[12];
	mat_mul(b, in->anchor, m); // (the billboard node: where it is, how large)
	sample(tr->loc, tr->mask & T_LOCAL, q->frames, 12, ft, loc);
	const float sc = sqrtf(b[0] * b[0] + b[3] * b[3] + b[6] * b[6]);
	float x[3], y[3], z[3] = {-cam_f[0], -cam_f[1], -cam_f[2]};
	if (p->billboard == 1) { // (turning about the up axis only)
		y[0] = 0, y[1] = 1, y[2] = 0;
		const float l = sqrtf(z[0] * z[0] + z[2] * z[2]) + 1e-6f;
		z[0] /= l, z[1] = 0, z[2] /= l;
		x[0] = z[2], x[1] = 0, x[2] = -z[0];
	} else {
		memcpy(x, cam_r, sizeof(x)), memcpy(y, cam_u, sizeof(y));
	}
	float bb[12];
	for (int i = 0; i < 3; i++)
		bb[i * 3] = x[i] * sc, bb[i * 3 + 1] = y[i] * sc, bb[i * 3 + 2] = z[i] * sc;
	bb[9] = b[9], bb[10] = b[10], bb[11] = b[11];
	mat_mul(out, bb, loc);
}

static int effects_once(const Effect *fx, const Inst *in) { // (a one-play effect's last frame stays as it played)
	return fx->seqs[in->seq].once;
}

static void draw_mesh(const Inst *in, const Effect *fx, int pi, const Seq *q, float ft) {
	const Part *p = &fx->parts[pi];
	const Track *tr = &q->tracks[pi];
	if (!sample_b(tr->vis, tr->mask & T_VIS, q->frames, ft))
		return;
	float alpha, color[3], scale, uvo[2], uvs[2];
	if (in->stopping && fx->nseq > 0 && !effects_once(fx, in)) // (spent - a bolt struck: only its last particles linger)
		return;
	sample(tr->alpha, tr->mask & T_ALPHA, q->frames, 1, ft, &alpha);
	if (alpha <= 0.004f)
		return;
	sample(tr->color, tr->mask & T_COLOR, q->frames, 3, ft, color);
	sample(tr->scale, tr->mask & T_SCALE, q->frames, 1, ft, &scale);
	sample(tr->uvo, tr->mask & T_UVOFF, q->frames, 2, ft, uvo);
	sample(tr->uvs, tr->mask & T_UVSCALE, q->frames, 2, ft, uvs);
	float m[12];
	part_matrix(in, p, tr, q, ft, m);
	if (nverts + p->nt * 3 > VERT_CAP)
		return;
	const int start = nverts;
	float k[3] = {color[0] * scale, color[1] * scale, color[2] * scale};
	// (through a gradient: the colour - the part's, its brightest vertex's - picks the row; the
	// vertices' own only shade it)
	const int palette = pal_color(fx, p->tex);
	float vmax = 1.0f / 255.0f;
	if (palette)
		for (int v = 0; v < p->nv; v++)
			vmax = fmaxf(vmax, p->v[v].rgba[1] / 255.0f);
	const int row = palette ? row_of(color[1] * vmax) : 0;
	if (palette)
		k[0] = k[1] = k[2] = scale / vmax;
	static float wp[2048][3];
	static uint8_t va[2048];
	const int nv = p->nv < 2048 ? p->nv : 2048;
	for (int v = 0; v < nv; v++) {
		xform(m, p->v[v].pos, wp[v]);
		float a = alpha * p->v[v].rgba[3] / 255.0f;
		if (p->flags & 1) { // (Skyrim's falloff: faces seen edge-on fade - a sphere's rim, not a disc)
			float n[3], d[3] = {cam_pos[0] - wp[v][0], cam_pos[1] - wp[v][1], cam_pos[2] - wp[v][2]};
			rotate(m, p->v[v].n, n);
			const float nl = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]) + 1e-6f, dl = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]) + 1e-6f;
			const float c = fabsf(n[0] * d[0] + n[1] * d[1] + n[2] * d[2]) / (nl * dl);
			const float s0 = p->falloff[0], s1 = p->falloff[1];
			float f = s0 - s1 > 1e-4f ? (s0 - c) / (s0 - s1) : (c < s0 ? 1.0f : 0.0f);
			f = f < 0.0f ? 0.0f : f > 1.0f ? 1.0f : f;
			a *= p->falloff[2] + (p->falloff[3] - p->falloff[2]) * f;
		}
		va[v] = (uint8_t)(a < 0.0f ? 0 : a > 1.0f ? 255 : a * 255.0f);
	}
	if (debug_frames > 0 && debug_frames % 40 == 0) {
		float lo[3] = {1e9f, 1e9f, 1e9f}, hi[3] = {-1e9f, -1e9f, -1e9f}, amax = 0;
		for (int v = 0; v < nv; v++) {
			for (int c = 0; c < 3; c++)
				lo[c] = fminf(lo[c], wp[v][c]), hi[c] = fmaxf(hi[c], wp[v][c]);
			amax = fmaxf(amax, va[v]);
		}
		game_log("fxm: t %.2f part %d %s tex %d  x %.2f..%.2f  y %.2f..%.2f  z %.2f..%.2f  alpha %.2f vmax %.0f col %.2f %.2f %.2f uv %.2f %.2f/%.2f %.2f",
		         in->t, pi, p->blend == 1 ? "over" : "add", p->tex, lo[0], hi[0], lo[1], hi[1], lo[2], hi[2], alpha, amax, k[0], k[1], k[2], uvo[0], uvo[1], uvs[0], uvs[1]);
	}
	for (int t = 0; t < p->nt * 3; t++) {
		const int v = p->idx[t];
		if (v >= nv)
			continue;
		ObjectsFxVertex *o = &verts[nverts++];
		o->x = wp[v][0], o->y = wp[v][1], o->z = wp[v][2];
		o->u = p->v[v].uv[0] * uvs[0] + uvo[0], o->v = p->v[v].uv[1] * uvs[1] + uvo[1];
		o->r = to8(k[0] * p->v[v].rgba[0] / 255.0f), o->g = to8(k[1] * p->v[v].rgba[1] / 255.0f),
		o->b = to8(k[2] * p->v[v].rgba[2] / 255.0f), o->a = va[v];
	}
	emit_batch(start, tex_at(fx, p->tex, row), p->blend == 1);
}

static void draw_particles(int slot, const Inst *in, const Effect *fx, int pi, const Seq *q, float ft) {
	const Part *p = &fx->parts[pi];
	const Track *tr = &q->tracks[pi];
	const float *e = p->e;
	float alpha, color[3], scale;
	sample(tr->alpha, tr->mask & T_ALPHA, q->frames, 1, ft, &alpha);
	sample(tr->color, tr->mask & T_COLOR, q->frames, 3, ft, color);
	sample(tr->scale, tr->mask & T_SCALE, q->frames, 1, ft, &scale);
	const float isc = sqrtf(in->anchor[0] * in->anchor[0] + in->anchor[3] * in->anchor[3] + in->anchor[6] * in->anchor[6]);
	int start;
	const float sub_frames = e[E_SUB_FRAMES] > 1.0f ? e[E_SUB_FRAMES] : (float)p->nrects;
	const int palette = pal_color(fx, p->tex);
	for (int row = 0; row < (palette ? 4 : 1); row++) { // (by the gradient row each is at)
		start = nverts;
		for (int i = 0; i < nparticles && nverts + 6 <= VERT_CAP; i++) {
			const Particle *k = &parts_pool[i];
			if (k->inst != slot || k->part != pi)
				continue;
			const float f = k->age / k->life;
			float c[4] = {e[E_R], e[E_G], e[E_B], e[E_A]};
			if (e[E_HAS_COLORS] > 0.5f) { // (Skyrim's colour over a life: one, into the next, into the last)
				const float *c1 = &e[E_C1], *c2 = &e[E_C2], *c3 = &e[E_C3];
				const float *a = c3, *b = c3;
				float w = 0.0f;
				if (f <= e[E_C1_END])
					a = b = c1;
				else if (f < e[E_C2_START])
					a = c1, b = c2, w = (f - e[E_C1_END]) / fmaxf(1e-4f, e[E_C2_START] - e[E_C1_END]);
				else if (f <= e[E_C2_END])
					a = b = c2;
				else if (f < e[E_C3_START])
					a = c2, b = c3, w = (f - e[E_C2_END]) / fmaxf(1e-4f, e[E_C3_START] - e[E_C2_END]);
				for (int j = 0; j < 4; j++)
					c[j] = a[j] + (b[j] - a[j]) * w;
			}
			float fade = 1.0f;
			if (e[E_FADE_IN] > 0.0f && f < e[E_FADE_IN])
				fade = f / e[E_FADE_IN];
			if (f > e[E_FADE_OUT] && e[E_FADE_OUT] < 1.0f)
				fade *= 1.0f - (f - e[E_FADE_OUT]) / (1.0f - e[E_FADE_OUT]);
			const float a = c[3] * fade * alpha;
			if (a <= 0.004f || (palette ? row_of(c[1] * color[1]) : 0) != row)
				continue;
			const int si = (int)(f * 15.0f);
			const float sk = e[E_SCALE0 + si] + (e[E_SCALE0 + (si < 15 ? si + 1 : 15)] - e[E_SCALE0 + si]) * (f * 15.0f - si);
			const float h = k->size * sk * isc;
			float pos[3];
			if (k->world)
				memcpy(pos, k->pos, sizeof(pos));
			else
				xform(in->anchor, k->pos, pos);
			int fr = (int)e[E_SUB_START] + (int)(f * sub_frames);
			if (p->nrects > 1 && sub_frames <= 1.0f)
				fr = k->frame0;
			fr %= p->nrects;
			const float *rc = p->rects[fr];
			const float cs = cosf(k->angle), sn = sinf(k->angle);
			float ax[3], ay[3];
			for (int j = 0; j < 3; j++)
				ax[j] = (cam_r[j] * cs + cam_u[j] * sn) * h, ay[j] = (cam_u[j] * cs - cam_r[j] * sn) * h;
			static const float corner[4][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};
			static const int order[6] = {0, 1, 2, 0, 2, 3};
			const uint8_t r8 = to8(palette ? scale : c[0] * color[0] * scale), g8 = to8(palette ? scale : c[1] * color[1] * scale),
			              b8 = to8(palette ? scale : c[2] * color[2] * scale);
			const uint8_t a8 = (uint8_t)(a > 1.0f ? 255 : a * 255.0f);
			for (int j = 0; j < 6; j++) {
				const float cx = corner[order[j]][0], cy = corner[order[j]][1];
				ObjectsFxVertex *o = &verts[nverts++];
				o->x = pos[0] + ax[0] * cx + ay[0] * cy, o->y = pos[1] + ax[1] * cx + ay[1] * cy, o->z = pos[2] + ax[2] * cx + ay[2] * cy;
				o->u = cx > 0 ? rc[2] : rc[0], o->v = cy > 0 ? rc[1] : rc[3];
				o->r = r8, o->g = g8, o->b = b8, o->a = a8;
			}
		}
		emit_batch(start, tex_at(fx, p->tex, row), p->blend == 1);
	}
}

static void draw(int hands, const float cam[3], float yaw_deg, float pitch_deg) {
	int any = 0;
	for (int s = 0; s < MAX_INST && !any; s++)
		any = insts[s].used && insts[s].hands == hands;
	if (!any)
		return;
	const float y = yaw_deg * 3.14159265f / 180.0f, p = pitch_deg * 3.14159265f / 180.0f;
	cam_r[0] = cosf(y), cam_r[1] = 0.0f, cam_r[2] = sinf(y);
	cam_u[0] = -sinf(y) * sinf(p), cam_u[1] = cosf(p), cam_u[2] = cosf(y) * sinf(p);
	cam_f[0] = sinf(y) * cosf(p), cam_f[1] = sinf(p), cam_f[2] = -cosf(y) * cosf(p);
	memcpy(cam_pos, cam, sizeof(cam_pos));
	nverts = 0;
	objects_fx_begin();
	// (each part in its file's order: Skyrim's portal is an ordered node - the dark first, the light over it)
	for (int s = 0; s < MAX_INST; s++) {
		const Inst *in = &insts[s];
		if (!in->used || in->hands != hands)
			continue;
		const Effect *fx = &effects[in->effect];
		const Seq *q = &fx->seqs[in->seq];
		const float ft = in->t * FPS;
		for (int i = 0; i < fx->nparts; i++) {
			const Part *pt = &fx->parts[i];
			if (pt->kind == 0)
				draw_mesh(in, fx, i, q, ft);
			else
				draw_particles(s, in, fx, i, q, ft);
		}
	}
	objects_fx_end();
}

void fxm_draw_world(const float cam[3], float yaw_deg, float pitch_deg) {
	if (debug_frames > 0 && debug_frames % 40 == 0)
		game_log("fxm: camera %.2f %.2f %.2f yaw %.1f pitch %.1f, %d particles", cam[0], cam[1], cam[2], yaw_deg, pitch_deg, nparticles);
	draw(0, cam, yaw_deg, pitch_deg);
	if (debug_frames > 0)
		debug_frames--;
}

void fxm_draw_hands(const float cam[3], float yaw_deg, float pitch_deg) {
	draw(1, cam, yaw_deg, pitch_deg);
}

void fxm_draw_showcase(const float cam[3], float yaw_deg, float pitch_deg) {
	draw(FXM_SHOWCASE, cam, yaw_deg, pitch_deg);
}
