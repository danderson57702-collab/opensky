// Skyrim's grass (converter/extract_grass.py): the clumps of the cells around you, each cell's merged into one GPU
// buffer a texture when it's read in, drawn out to a short reach (the detail setting's), dithered out over its edge
#include "grass.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fileio.h"
#include "gamelog.h"
#include "objects.h"
#include "skmesh.h"
#include "stream.h"
#include "terrain.h"
#include "worlds.h"

#define GRASS_KINDS 96
#define GRASS_CELLS 16 // (3x3 about you, and a ring to spare)
#define GRASS_BUCKETS 160 // (a texture a block: 4 x 4 blocks a cell)
#define GRASS_BLOCKS 4
#define GRASS_DRAWS 384
#define GRASS_LIGHT 0.85f // (its colour: as modelled, a little under - the land's lit the same)

typedef struct {
	char name[96];
	int state; // 0 not tried, 1 loaded, -1 none
	SkmMesh mesh;
	unsigned tex[8];
} Kind;

typedef struct {
	unsigned tex, vbo, ibo;
	int vcount, icount, alpha;
	float uv_c[2], uv_e;
	float x0, z0, x1, z1; // (its block)
} Bucket;

typedef struct {
	int cx, cy, state; // state 0 free, 1 reading, 2 ready
	float origin[3], extent;
	Bucket b[GRASS_BUCKETS];
	int nb, clumps;
} Cell;

typedef struct {
	uint16_t kind;
	uint8_t turn, scale;
	float p[3];
} __attribute__((packed)) Clump;

static char pack[160];
static Kind kinds[GRASS_KINDS];
static int kind_count, have_grass;
static Cell cells[GRASS_CELLS];
static float reach_m = 26.0f;
static int half; // (Graphics' Grass: Half - every other clump)

void grass_init(const char *pack_dir) {
	snprintf(pack, sizeof(pack), "%s", pack_dir);
	char path[256];
	snprintf(path, sizeof(path), "%sgrass/models.txt", pack);
	long size = 0;
	char *txt = file_read_all(path, &size);
	if (!txt)
		return;
	for (long i = 0, start = 0; i <= size && kind_count < GRASS_KINDS; i++)
		if (i == size || txt[i] == '\n') {
			const long n = i - start;
			if (n > 0 && n < (long)sizeof(kinds[0].name))
				memcpy(kinds[kind_count].name, txt + start, (size_t)n), kinds[kind_count++].name[n] = 0;
			start = i + 1;
		}
	free(txt);
	have_grass = kind_count > 0;
	game_log("grass: %d kinds", kind_count);
}

void grass_set_reach(float m) {
	reach_m = m;
}

static Kind *kind_get(int k) {
	if (k < 0 || k >= kind_count)
		return NULL;
	Kind *kd = &kinds[k];
	if (!kd->state) {
		char path[256];
		snprintf(path, sizeof(path), "%smeshes/%s.skmesh", pack, kd->name);
		kd->state = skmesh_load(path, &kd->mesh) == 0 ? 1 : -1;
		for (int s = 0; kd->state == 1 && s < kd->mesh.submesh_count && s < 8; s++)
			kd->tex[s] = objects_texture(kd->mesh.submeshes[s].texture);
	}
	return kd->state == 1 ? kd : NULL;
}

static void cell_free(Cell *c) {
	for (int i = 0; i < c->nb; i++)
		objects_buffer_free(c->b[i].vbo), objects_buffer_free(c->b[i].ibo);
	memset(c, 0, sizeof(*c));
}

// A cell's clumps into buckets, a texture each (a new bucket past 65535 vertices): their vertices turned, scaled, placed
static float blk_x0, blk_z0, blk_x1, blk_z1;

static int flush(Cell *c, unsigned tex, int alpha, ObjectVertex *vb, int nv, uint16_t *ib, int ni, const float uvc[2], float uve) {
	if (!nv || c->nb >= GRASS_BUCKETS)
		return 0;
	Bucket *bk = &c->b[c->nb];
	bk->vbo = objects_buffer(0, 0, vb, (int)(sizeof(ObjectVertex) * (size_t)nv));
	bk->ibo = objects_buffer(0, 1, ib, (int)(sizeof(uint16_t) * (size_t)ni));
	if (!bk->vbo || !bk->ibo) {
		objects_buffer_free(bk->vbo), objects_buffer_free(bk->ibo);
		bk->vbo = bk->ibo = 0;
		return 0;
	}
	bk->tex = tex, bk->alpha = alpha, bk->vcount = nv, bk->icount = ni / 3 * 3;
	bk->uv_c[0] = uvc[0], bk->uv_c[1] = uvc[1], bk->uv_e = uve;
	bk->x0 = blk_x0, bk->z0 = blk_z0, bk->x1 = blk_x1, bk->z1 = blk_z1;
	c->nb++;
	return 1;
}

static void cell_build(Cell *c, const Clump *cl, int n) {
	float lo[3] = {1e9f, 1e9f, 1e9f}, hi[3] = {-1e9f, -1e9f, -1e9f};
	for (int i = 0; i < n; i++)
		for (int k = 0; k < 3; k++)
			lo[k] = fminf(lo[k], cl[i].p[k]), hi[k] = fmaxf(hi[k], cl[i].p[k]);
	for (int k = 0; k < 3; k++)
		c->origin[k] = (lo[k] + hi[k]) * 0.5f;
	c->extent = fmaxf(fmaxf(hi[0] - lo[0], hi[1] - lo[1]), hi[2] - lo[2]) * 0.5f + 4.0f;
	const float q = 32767.0f / c->extent;
	ObjectVertex *vb = malloc(sizeof(ObjectVertex) * 65536);
	uint16_t *ib = malloc(sizeof(uint16_t) * 196608);
	if (!vb || !ib) {
		free(vb), free(ib);
		return;
	}
	const float bs = CELL_SIZE_M / GRASS_BLOCKS, cx0 = c->cx * CELL_SIZE_M, cz1 = -c->cy * CELL_SIZE_M;
	for (int blk = 0; blk < GRASS_BLOCKS * GRASS_BLOCKS; blk++) {
	const int bx = blk % GRASS_BLOCKS, by = blk / GRASS_BLOCKS; // (by: north from the cell's south edge)
	blk_x0 = cx0 + bx * bs, blk_x1 = blk_x0 + bs, blk_z1 = cz1 - by * bs, blk_z0 = blk_z1 - bs;
	unsigned done_tex[64];
	int ndone = 0;
	for (;;) {
		unsigned tex = 0; // (the next texture not done yet, and its uv range over every submesh that has it)
		int alpha = 0;
		float umin[2] = {1e9f, 1e9f}, umax[2] = {-1e9f, -1e9f};
		for (int k = 0; k < kind_count; k++) {
			const Kind *kd = kinds[k].state == 1 ? &kinds[k] : NULL;
			for (int s = 0; kd && s < kd->mesh.submesh_count && s < 8; s++) {
				int done = !kd->tex[s];
				for (int d = 0; d < ndone; d++)
					done |= done_tex[d] == kd->tex[s];
				if (done || (tex && kd->tex[s] != tex))
					continue;
				tex = kd->tex[s], alpha = (kd->mesh.submeshes[s].flags & SKMESH_ALPHA_TEST) != 0;
				const SkmSubmesh *sm = &kd->mesh.submeshes[s];
				for (uint32_t v = 0; v < sm->vertex_count; v++)
					for (int a = 0; a < 2; a++)
						umin[a] = fminf(umin[a], sm->vertices[v].uv[a]), umax[a] = fmaxf(umax[a], sm->vertices[v].uv[a]);
			}
		}
		if (!tex || ndone >= 64)
			break;
		done_tex[ndone++] = tex;
		const float uvc[2] = {(umin[0] + umax[0]) * 0.5f, (umin[1] + umax[1]) * 0.5f};
		const float uve = fmaxf(fmaxf(umax[0] - umin[0], umax[1] - umin[1]) * 0.5f, 1e-3f);
		int nv = 0, ni = 0;
		for (int i = 0; i < n; i++) {
			const Kind *kd = &kinds[cl[i].kind < kind_count ? cl[i].kind : 0];
			if (kd->state != 1 || cl[i].p[0] < blk_x0 || cl[i].p[0] >= blk_x1 || cl[i].p[2] <= blk_z0 || cl[i].p[2] > blk_z1 ||
			    (half && (i & 1)))
				continue;
			const float a = cl[i].turn * (6.2831853f / 256.0f), ca = cosf(a), sa = sinf(a), sc = cl[i].scale / 128.0f;
			for (int s = 0; s < kd->mesh.submesh_count && s < 8; s++) {
				const SkmSubmesh *sm = &kd->mesh.submeshes[s];
				if (kd->tex[s] != tex)
					continue;
				if (nv + (int)sm->vertex_count > 65535 || ni + (int)sm->index_count > 196608) {
					flush(c, tex, alpha, vb, nv, ib, ni, uvc, uve);
					nv = ni = 0;
				}
				for (uint32_t ix = 0; ix < sm->index_count; ix++)
					ib[ni++] = (uint16_t)(sm->indices[ix] + nv);
				for (uint32_t v = 0; v < sm->vertex_count; v++) {
					const SkmVertex *sv = &sm->vertices[v];
					const float x = (sv->pos[0] * ca + sv->pos[2] * sa) * sc, z = (-sv->pos[0] * sa + sv->pos[2] * ca) * sc;
					const float w[3] = {cl[i].p[0] + x - c->origin[0], cl[i].p[1] + sv->pos[1] * sc - c->origin[1],
					                    cl[i].p[2] + z - c->origin[2]};
					ObjectVertex *o = &vb[nv++];
					o->x = (int16_t)fmaxf(-32767.0f, fminf(32767.0f, w[0] * q));
					o->y = (int16_t)fmaxf(-32767.0f, fminf(32767.0f, w[1] * q));
					o->z = (int16_t)fmaxf(-32767.0f, fminf(32767.0f, w[2] * q));
					o->pad = 0;
					o->u = (int16_t)((sv->uv[0] - uvc[0]) / uve * 32767.0f);
					o->v = (int16_t)((sv->uv[1] - uvc[1]) / uve * 32767.0f);
					o->r = (uint8_t)(sv->col[0] * GRASS_LIGHT), o->g = (uint8_t)(sv->col[1] * GRASS_LIGHT);
					o->b = (uint8_t)(sv->col[2] * GRASS_LIGHT), o->a = sv->col[3];
				}
			}
		}
		flush(c, tex, alpha, vb, nv, ib, ni, uvc, uve);
	}
	}
	free(vb), free(ib);
}

typedef struct {
	StreamJob job;
	int slot, cx, cy;
	char path[200];
	uint8_t *data;
	long size;
} GrassRead;

static void read_work(StreamJob *j) {
	GrassRead *r = (GrassRead *)j;
	r->data = file_read_all(r->path, &r->size);
}

static int read_finish(StreamJob *j, unsigned long long deadline_us) {
	(void)deadline_us;
	GrassRead *r = (GrassRead *)j;
	Cell *c = &cells[r->slot];
	if (c->state != 1 || c->cx != r->cx || c->cy != r->cy)
		return 1;
	c->state = 2;
	static int told_none;
	if (!r->data && told_none++ < 3)
		game_log("grass: no %s", r->path);
	if (r->data && r->size >= 20 && !memcmp(r->data, "SKGR", 4)) {
		uint32_t n;
		memcpy(&n, r->data + 16, 4);
		if ((long)(20 + n * sizeof(Clump)) <= r->size) {
			c->clumps = (int)n;
			const Clump *cl = (const Clump *)(r->data + 20);
			for (uint32_t i = 0; i < n; i++) // (the kinds it uses: their meshes and textures)
				kind_get(cl[i].kind);
			cell_build(c, cl, (int)n);
			static int told;
			if (told++ < 6)
				game_log("grass: cell %d,%d: %d clumps in %d batches (reach %.0f m)", c->cx, c->cy, c->clumps, c->nb, reach_m);
		}
	}
	return 1;
}

static void read_discard(StreamJob *j) {
	GrassRead *r = (GrassRead *)j;
	free(r->data);
	free(r);
}

static int read_priority(StreamJob *j) {
	(void)j;
	return STREAM_PRIORITY(1, 1);
}

void grass_set_density(int is_half) {
	if (!!is_half == half)
		return;
	half = !!is_half;
	for (int i = 0; i < GRASS_CELLS; i++) // (built again as they're read in)
		if (cells[i].state == 2)
			cell_free(&cells[i]);
}

void grass_update(float x, float z, int outdoors) {
	if (!have_grass)
		return;
	const int pcx = terrain_cell_x(x), pcy = terrain_cell_y(z);
	const int on = outdoors && reach_m > 1.0f && !strcmp(worlds_prefix(pcx, pcy), "tamriel");
	for (int i = 0; i < GRASS_CELLS; i++) // (out of reach: let go)
		if (cells[i].state == 2 && (!on || abs(cells[i].cx - pcx) > 2 || abs(cells[i].cy - pcy) > 2))
			cell_free(&cells[i]);
	if (!on)
		return;
	for (int dy = -1; dy <= 1; dy++)
		for (int dx = -1; dx <= 1; dx++) {
			const int cx = pcx + dx, cy = pcy + dy;
			int found = 0, free_slot = -1;
			for (int i = 0; i < GRASS_CELLS; i++) {
				if (cells[i].state && cells[i].cx == cx && cells[i].cy == cy)
					found = 1;
				if (!cells[i].state && free_slot < 0)
					free_slot = i;
			}
			if (found || free_slot < 0)
				continue;
			GrassRead *r = calloc(1, sizeof(*r));
			if (!r)
				return;
			Cell *c = &cells[free_slot];
			c->cx = cx, c->cy = cy, c->state = 1;
			r->slot = free_slot, r->cx = cx, r->cy = cy;
			snprintf(r->path, sizeof(r->path), "%sgrass/tamriel_%d_%d.skgrs", pack, cx, cy);
			r->job.work = read_work, r->job.finish = read_finish, r->job.discard = read_discard;
			r->job.priority = read_priority, r->job.what = "grass";
			stream_submit(&r->job);
			return; // (a cell a frame)
		}
}

void grass_draw(float cam_x, float cam_z) {
	if (!have_grass || reach_m <= 1.0f)
		return;
	static ObjectsDynamic draws[GRASS_DRAWS];
	int nd = 0;
	for (int i = 0; i < GRASS_CELLS; i++) {
		const Cell *c = &cells[i];
		if (c->state != 2)
			continue;
		for (int b = 0; b < c->nb && nd < GRASS_DRAWS; b++) {
			const Bucket *bk = &c->b[b];
			const float ddx = fmaxf(fmaxf(bk->x0 - cam_x, cam_x - bk->x1), 0.0f), ddz = fmaxf(fmaxf(bk->z0 - cam_z, cam_z - bk->z1), 0.0f);
			if (hypotf(ddx, ddz) > reach_m) // (the blocks within reach)
				continue;
			ObjectsDynamic *d = &draws[nd++];
			memset(d, 0, sizeof(*d));
			d->vbo = bk->vbo, d->ibo = bk->ibo;
			d->vertex_count = bk->vcount, d->index_count = bk->icount;
			d->tex = bk->tex, d->alpha = bk->alpha;
			d->pos[0] = c->origin[0], d->pos[1] = c->origin[1], d->pos[2] = c->origin[2], d->pos[3] = c->extent;
			d->uv[0] = bk->uv_c[0], d->uv[1] = bk->uv_c[1], d->uv[2] = bk->uv_e;
			d->reach = reach_m;
		}
	}
	if (nd)
		objects_draw_dynamic(draws, nd);
}
