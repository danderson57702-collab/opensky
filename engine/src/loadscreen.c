// Skyrim's loading screens (its LSCR records, from the player's own files: converter/loadscreens.py): one picked
// at random as a place loads - its model alone on the black, turned as Skyrim shows it and drifting slowly round,
// and its line of lore under it (ui.c draws the words, this the model)
#include "loadscreen.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vitaGL.h>

#include "atmosphere.h"
#include "fileio.h"
#include "objects.h"
#include "skmesh.h"

#define MAX_SCREENS 512
#define FIT_RADIUS_M 0.78f // the model is scaled to this (its widest; its height no more than FIT_HALF_H_M)...
#define FIT_HALF_H_M 0.62f
#define VIEW_DIST 3.6f     // ...this far in front of the camera...
#define VIEW_Y 0.16f       // ...a little over the middle (the words under it)
#define DRIFT_RAD_S 0.09f  // its slow turn (radians a second), from Skyrim's own angle...
#define DRIFT_MAX_RAD 0.6f //  ...and back, never far from it
#define QUANT_M 2.0f
#define OVERLAY_DEPTH 0.002f

typedef struct {
	int model;
	float scale, m[9];
	char *text;
} Screen;

static Screen screens[MAX_SCREENS];
static int count, current = -1, loaded = -1;
static char pack[128];
static SkmMesh mesh;
static unsigned tex[8];
static ObjectVertex *verts[8];
static float centre[3], fit = 1.0f, uv_c[2], uv_e = 1.0f;
static unsigned seed = 12345u;

void loadscreen_init(const char *pack_dir) {
	snprintf(pack, sizeof(pack), "%s", pack_dir);
	char path[256];
	snprintf(path, sizeof(path), "%sui/loadscreens.txt", pack);
	long size = 0;
	char *text = file_read_all(path, &size), *buf = text ? realloc(text, size + 1) : NULL;
	if (!buf) {
		free(text);
		return;
	}
	buf[size] = 0;
	for (char *line = buf, *next; line && *line && count < MAX_SCREENS; line = next) {
		next = strchr(line, '\n');
		if (next)
			*next++ = 0;
		char *tab = strchr(line, '\t');
		if (!tab)
			continue;
		*tab = 0;
		Screen *s = &screens[count];
		float *m = s->m;
		if (sscanf(line, "%d %f %f %f %f %f %f %f %f %f %f", &s->model, &s->scale, &m[0], &m[1], &m[2], &m[3], &m[4], &m[5],
		           &m[6], &m[7], &m[8]) != 11)
			continue;
		s->text = strdup(tab + 1);
		if (s->text)
			count++;
	}
	free(buf);
}

static void unload(void) {
	for (int s = 0; s < 8; s++)
		free(verts[s]), verts[s] = NULL;
	if (loaded >= 0)
		skmesh_free(&mesh);
	memset(&mesh, 0, sizeof(mesh));
	loaded = -1;
}

void loadscreen_pick(unsigned salt) {
	if (!count)
		return;
	seed = seed * 1103515245u + 12345u + salt * 2654435761u;
	int k = (int)((seed >> 8) % (unsigned)count);
	if (k == current && count > 1) // (not the one just shown)
		k = (k + 1) % count;
	current = k;
}

void loadscreen_end(void) {
	unload();
}

const char *loadscreen_text(void) {
	return current >= 0 ? screens[current].text : NULL;
}

static int load(void) {
	unload();
	const Screen *sc = &screens[current];
	const char *name = objects_model_name(sc->model);
	if (!name)
		return 0;
	char path[400];
	snprintf(path, sizeof(path), "%smeshes/%s.skmesh", pack, name);
	if (skmesh_load(path, &mesh) != 0) {
		memset(&mesh, 0, sizeof(mesh));
		return 0;
	}
	float lo[3] = {1e9f, 1e9f, 1e9f}, hi[3] = {-1e9f, -1e9f, -1e9f}, umin[2] = {1e9f, 1e9f}, umax[2] = {-1e9f, -1e9f};
	const float *m = sc->m;
	for (int s = 0; s < mesh.submesh_count && s < 8; s++) {
		SkmSubmesh *sm = &mesh.submeshes[s];
		tex[s] = objects_texture(sm->texture);
		verts[s] = malloc(sm->vertex_count * sizeof(ObjectVertex));
		if (!verts[s]) {
			unload();
			return 0;
		}
		for (uint32_t v = 0; v < sm->vertex_count; v++) { // (turned as Skyrim's screen turns it)
			SkmVertex *x = &sm->vertices[v];
			const float p[3] = {x->pos[0], x->pos[1], x->pos[2]}, n[3] = {x->n[0], x->n[1], x->n[2]};
			for (int k = 0; k < 3; k++) {
				x->pos[k] = m[k * 3] * p[0] + m[k * 3 + 1] * p[1] + m[k * 3 + 2] * p[2];
				x->n[k] = (int8_t)fmaxf(-127.0f, fminf(127.0f, m[k * 3] * n[0] + m[k * 3 + 1] * n[1] + m[k * 3 + 2] * n[2]));
				lo[k] = fminf(lo[k], x->pos[k]), hi[k] = fmaxf(hi[k], x->pos[k]);
			}
			for (int k = 0; k < 2; k++)
				umin[k] = fminf(umin[k], x->uv[k]), umax[k] = fmaxf(umax[k], x->uv[k]);
		}
	}
	float r = 0.0f;
	for (int k = 0; k < 3; k++)
		centre[k] = (lo[k] + hi[k]) * 0.5f, r = fmaxf(r, (hi[k] - lo[k]) * 0.5f);
	fit = r > 1e-4f ? FIT_RADIUS_M / r : 1.0f;
	if ((hi[1] - lo[1]) * 0.5f * fit > FIT_HALF_H_M) // (a tall one - the dragon sign: kept between the name and the words)
		fit = FIT_HALF_H_M / ((hi[1] - lo[1]) * 0.5f);
	uv_c[0] = (umin[0] + umax[0]) * 0.5f, uv_c[1] = (umin[1] + umax[1]) * 0.5f;
	uv_e = fmaxf(fmaxf(umax[0] - umin[0], umax[1] - umin[1]) * 0.5f, 1e-3f);
	loaded = current;
	return 1;
}

void loadscreen_draw(float t, float alpha) {
	if (current < 0 || alpha <= 0.0f)
		return;
	if (loaded != current && !load()) {
		current = -1;
		return;
	}
	// Turning slowly to and fro about the upright, lit from the front left as Skyrim's are, out of the dark
	const float a = sinf(t * DRIFT_RAD_S / DRIFT_MAX_RAD) * DRIFT_MAX_RAD, ca = cosf(a), sa = sinf(a);
	const float light[3] = {-0.5f, 0.45f, 0.74f}, q = 32767.0f / QUANT_M;
	static ObjectsDynamic draws[8];
	int nd = 0;
	for (int s = 0; s < mesh.submesh_count && s < 8; s++) {
		const SkmSubmesh *sm = &mesh.submeshes[s];
		for (uint32_t v = 0; v < sm->vertex_count; v++) {
			const SkmVertex *src = &sm->vertices[v];
			const float p[3] = {(src->pos[0] - centre[0]) * fit, (src->pos[1] - centre[1]) * fit, (src->pos[2] - centre[2]) * fit};
			const float x = p[0] * ca + p[2] * sa, z = -p[0] * sa + p[2] * ca, y = p[1];
			const float n0 = src->n[0] / 127.0f, n1 = src->n[1] / 127.0f, n2 = src->n[2] / 127.0f;
			const float nx = n0 * ca + n2 * sa, nz = -n0 * sa + n2 * ca;
			const float lit = (0.45f + 0.95f * fmaxf(0.0f, nx * light[0] + n1 * light[1] + nz * light[2])) * alpha;
			ObjectVertex *o = &verts[s][v];
			o->x = (int16_t)fmaxf(-32767.0f, fminf(32767.0f, x * q));
			o->y = (int16_t)fmaxf(-32767.0f, fminf(32767.0f, y * q));
			o->z = (int16_t)fmaxf(-32767.0f, fminf(32767.0f, z * q));
			o->pad = 0;
			o->u = (int16_t)((src->uv[0] - uv_c[0]) / uv_e * 32767.0f);
			o->v = (int16_t)((src->uv[1] - uv_c[1]) / uv_e * 32767.0f);
			o->r = (uint8_t)fminf(255.0f, src->col[0] * lit * 0.8f);
			o->g = (uint8_t)fminf(255.0f, src->col[1] * lit * 0.8f);
			o->b = (uint8_t)fminf(255.0f, src->col[2] * lit * 0.8f);
			o->a = src->col[3];
		}
		ObjectsDynamic *d = &draws[nd++];
		memset(d, 0, sizeof(*d));
		d->vertices = verts[s];
		d->vertex_count = (int)sm->vertex_count;
		d->indices = sm->indices;
		d->index_count = (int)sm->index_count;
		d->tex = tex[s];
		d->pos[0] = 0.0f, d->pos[1] = VIEW_Y, d->pos[2] = -VIEW_DIST, d->pos[3] = QUANT_M;
		d->uv[0] = uv_c[0], d->uv[1] = uv_c[1], d->uv[2] = uv_e;
		d->alpha = (sm->flags & SKMESH_ALPHA_TEST) != 0;
	}
	glClear(GL_DEPTH_BUFFER_BIT);
	glMatrixMode(GL_PROJECTION);
	glPushMatrix();
	glLoadIdentity();
	gluPerspective(38.0, 960.0 / 544.0, 0.1, 20.0);
	glMatrixMode(GL_MODELVIEW);
	glPushMatrix();
	glLoadIdentity();
	atmosphere_set_camera(0.0f, 0.0f, 0.0f);
	atmosphere_set_torch(NULL, 0.0f, NULL);
	atmosphere_set_clear(1);
	glDisable(GL_CULL_FACE);
	glDepthRangef(0.0f, OVERLAY_DEPTH);
	objects_draw_dynamic(draws, nd);
	glDepthRangef(0.0f, 1.0f);
	glEnable(GL_CULL_FACE);
	atmosphere_set_clear(0);
	glMatrixMode(GL_PROJECTION);
	glPopMatrix();
	glMatrixMode(GL_MODELVIEW);
	glPopMatrix();
}
