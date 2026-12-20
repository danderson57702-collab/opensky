// skygl: the native build's drawing - the calls the game makes, done with our own sceGxm calls (no vitaGL). See
// vitaGL.h beside this file. What it keeps of vitaGL's behaviour, on purpose (the picture depends on it):
//  - render targets drawn upside down from the screen (GL's rows: bottom first), so their textures read as GL's do;
//    the cull sense turned over with them
//  - glViewport's mapping onto the screen and onto targets, glDepthRangef's onto z
// What it does its own way: video memory (CDRAM) first for textures and buffers, main memory after; every shader
// precompiled (shaderset.h); a draw's CPU-side vertices and indices copied into a ring per frame in flight; memory
// let go only once the GPU is past the frames that could use it.

#include "vitaGL.h"
#include "../src/shaderset.h"
#include "../src/gamelog.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <psp2/common_dialog.h>
#include <psp2/display.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>

#define DISPLAY_W 960
#define DISPLAY_H 544
#define DISPLAY_STRIDE 960
#define BUFFERS 3                      // (display buffers; frames in flight)
#define RAM_HEAP_SIZE (40u << 20)      // (main memory the GPU reads: depth, rings, overflow from video memory)
#define RING_SIZE (4u << 20)           // (per frame in flight: CPU-side vertices and indices)
#define CDRAM_KEEP (2u << 20)          // (video memory left to the system)
#define MAX_ATTRIBS 16
#define MAX_UNITS 4
#define ALIGN(x, a) (((x) + ((a) - 1)) & ~((a) - 1))

static void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void say(const char *fmt, ...) {
	char line[384];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(line, sizeof(line), fmt, ap);
	va_end(ap);
	game_log("skygl: %s", line);
}

static void trail(const char *fmt, ...);
static int opt[SKYGL_OPT_COUNT] = {1, 1}; // (Measure's switches: skygl_option; one stream and depth in video memory on)
static uint8_t tex_seen[8192], buf_seen[8192]; // (the careful start: drawn yet)
// --- GPU memory ------------------------------------------------------------------------------------------------
typedef struct Free {
	uint32_t off, size;
	struct Free *next;
} Free;
typedef struct {
	const char *name;
	uint8_t *base;
	uint32_t size, used;
	Free *free; // (sorted by offset)
} Heap;
static Heap cdram = {"video memory"}, ram = {"main memory"};

static void *map_block(SceKernelMemBlockType type, uint32_t size, int gpu_write) {
	SceUID uid = sceKernelAllocMemBlock("skygl", type, size, NULL);
	if (uid < 0)
		return NULL;
	void *base;
	sceKernelGetMemBlockBase(uid, &base);
	if (sceGxmMapMemory(base, size, gpu_write ? SCE_GXM_MEMORY_ATTRIB_RW : SCE_GXM_MEMORY_ATTRIB_READ) < 0) {
		sceKernelFreeMemBlock(uid);
		return NULL;
	}
	return base;
}

static void heap_init(Heap *h, void *base, uint32_t size) {
	h->base = base, h->size = size, h->used = 0;
	h->free = malloc(sizeof(Free));
	h->free->off = 0, h->free->size = size, h->free->next = NULL;
}

static void *heap_alloc(Heap *h, uint32_t size, uint32_t align) {
	if (!h->base || !size)
		return NULL;
	size = ALIGN(size, 16);
	for (Free **pp = &h->free; *pp; pp = &(*pp)->next) {
		Free *f = *pp;
		const uint32_t at = ALIGN(f->off, align), lead = at - f->off;
		if (lead + size > f->size)
			continue;
		const uint32_t tail = f->size - lead - size;
		if (lead && tail) { // (both sides left free: a second piece)
			Free *t = malloc(sizeof(Free));
			t->off = at + size, t->size = tail, t->next = f->next;
			f->size = lead, f->next = t;
		} else if (lead)
			f->size = lead;
		else if (tail)
			f->off += size, f->size = tail;
		else
			*pp = f->next, free(f);
		h->used += size;
		return h->base + at;
	}
	return NULL;
}

static void heap_free(Heap *h, void *p, uint32_t size) {
	if (!p)
		return;
	size = ALIGN(size, 16);
	const uint32_t off = (uint32_t)((uint8_t *)p - h->base);
	h->used -= size;
	Free *prev = NULL, *next = h->free;
	while (next && next->off < off)
		prev = next, next = next->next;
	if (prev && prev->off + prev->size == off) { // (joined to the piece before)
		prev->size += size;
		if (next && prev->off + prev->size == next->off)
			prev->size += next->size, prev->next = next->next, free(next);
		return;
	}
	if (next && off + size == next->off) { // (to the piece after)
		next->off = off, next->size += size;
		return;
	}
	Free *f = malloc(sizeof(Free));
	f->off = off, f->size = size, f->next = next;
	if (prev)
		prev->next = f;
	else
		h->free = f;
}

typedef struct {
	Heap *heap;
	void *p;
	uint32_t size;
} Mem;

static int gpu_reclaim(void);

// Video memory first (the GPU reads it fastest); main memory when it's full. When neither has room, what's waiting to
// be let go (a whole area's worth while a load runs between frames: no frame ends to let it go) is first given back
static int gpu_get_once(Mem *m, uint32_t size, uint32_t align, int video_first);
static int gpu_get(Mem *m, uint32_t size, uint32_t align, int video_first) {
	return gpu_get_once(m, size, align, video_first) || (gpu_reclaim() && gpu_get_once(m, size, align, video_first));
}
static int gpu_get_once(Mem *m, uint32_t size, uint32_t align, int video_first) {
	m->size = size, m->heap = NULL, m->p = NULL;
	if (video_first && (m->p = heap_alloc(&cdram, size, align)))
		m->heap = &cdram;
	else if ((m->p = heap_alloc(&ram, size, align)))
		m->heap = &ram;
	else if (!video_first && (m->p = heap_alloc(&cdram, size, align)))
		m->heap = &cdram;
	return m->p != NULL;
}

// Let go once the GPU is past every frame that could still read it
typedef struct {
	Mem m;
	uint32_t frame;
} Late;
static Late *late;
static int late_n, late_cap;
static uint32_t frame_no = 1;                  // (the frame being built)
static volatile unsigned int *done_frame;      // (the last frame the GPU has finished: its notification)

static void gpu_put(Mem *m) {
	if (!m->p)
		return;
	if (late_n == late_cap) {
		late_cap = late_cap ? late_cap * 2 : 256;
		late = realloc(late, late_cap * sizeof(Late));
	}
	late[late_n].m = *m, late[late_n].frame = frame_no;
	late_n++;
	m->p = NULL, m->heap = NULL, m->size = 0;
}

static void late_sweep(void) {
	const uint32_t done = *done_frame;
	int k = 0;
	for (int i = 0; i < late_n; i++)
		if (late[i].frame <= done)
			heap_free(late[i].m.heap, late[i].m.p, late[i].m.size);
		else
			late[k++] = late[i];
	late_n = k;
}

// Out of room: wait for the GPU and give back everything waiting (not while a scene is open: its draws aren't sent yet)
static int scene_open;
static SceGxmContext *ctx;
static int gpu_reclaim(void) {
	if (!late_n || !ctx)
		return 0;
	const int before = late_n;
	if (!scene_open) {
		sceGxmFinish(ctx);
		for (int i = 0; i < late_n; i++)
			heap_free(late[i].m.heap, late[i].m.p, late[i].m.size);
		late_n = 0;
	} else
		late_sweep();
	static int told;
	if (told++ < 8)
		say("out of room: %d pieces waiting to be let go given back%s", before - late_n, scene_open ? " (in a scene)" : "");
	return late_n < before;
}

// --- The context, the display ------------------------------------------------------------------------------------
static SceGxmShaderPatcher *patcher;
static uint32_t pb_size = 16u << 20;
static int inited;

static SceGxmRenderTarget *disp_rt;
static void *disp_mem[BUFFERS];
static SceGxmSyncObject *disp_sync[BUFFERS];
static SceGxmColorSurface disp_surf[BUFFERS];
static SceGxmDepthStencilSurface disp_depth;
static void *disp_depth_mem;
static unsigned back = 0, front = BUFFERS - 1;
static volatile int vsync = 1;

typedef struct {
	void *address;
} DisplayData;
static void display_callback(const void *data) {
	const DisplayData *d = data;
	SceDisplayFrameBuf fb = {sizeof(fb), d->address, DISPLAY_STRIDE, SCE_DISPLAY_PIXELFORMAT_A8B8G8R8, DISPLAY_W,
	                         DISPLAY_H};
	sceDisplaySetFrameBuf(&fb, SCE_DISPLAY_SETBUF_NEXTFRAME);
	if (vsync)
		sceDisplayWaitVblankStart();
}

static void *patcher_host_alloc(void *user, unsigned size) {
	return malloc(size);
}
static void patcher_host_free(void *user, void *mem) {
	free(mem);
}

static void *usse_block(uint32_t size, unsigned *offset, int fragment) {
	SceUID uid = sceKernelAllocMemBlock("skygl usse", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, size, NULL);
	if (uid < 0)
		return NULL;
	void *base;
	sceKernelGetMemBlockBase(uid, &base);
	if ((fragment ? sceGxmMapFragmentUsseMemory(base, size, offset) : sceGxmMapVertexUsseMemory(base, size, offset)) < 0)
		return NULL;
	return base;
}

// --- The per-frame ring: CPU-side vertices and indices for this frame's draws ------------------------------------------
static uint8_t *ring_mem;
static uint32_t ring_at, ring_start, ring_end, ring_peak;
static unsigned ring_full_told;

static void *ring_get(uint32_t size) {
	const uint32_t at = ALIGN(ring_at, 16);
	if (at + size > ring_end) {
		if (ring_full_told++ < 5)
			say("the frame's ring is full (%u bytes asked): a draw left out", (unsigned)size);
		return NULL;
	}
	ring_at = at + size;
	return ring_mem + at;
}

static void ring_frame(void) { // (this frame's part of the ring, once the GPU is done with it)
	const uint32_t part = frame_no % BUFFERS;
	const uint32_t need = frame_no > BUFFERS ? frame_no - BUFFERS : 0; // (the frame that used this part last)
	while (*done_frame < need)
		sceKernelDelayThread(100);
	if (ring_end && ring_at - ring_start > ring_peak)
		ring_peak = ring_at - ring_start;
	ring_start = ring_at = part * RING_SIZE, ring_end = ring_start + RING_SIZE;
}

// --- Matrices ------------------------------------------------------------------------------------------------------
static float mstack[3][32][16];
static int mtop[3];
static int mmode;

static void mat_identity(float m[16]) {
	memset(m, 0, 16 * sizeof(float));
	m[0] = m[5] = m[10] = m[15] = 1.0f;
}
static void mat_mul_right(const float r[16]) { // (current = current * r, column-major)
	float *c = mstack[mmode][mtop[mmode]], o[16];
	for (int col = 0; col < 4; col++)
		for (int row = 0; row < 4; row++)
			o[col * 4 + row] = c[0 * 4 + row] * r[col * 4 + 0] + c[1 * 4 + row] * r[col * 4 + 1] +
			                   c[2 * 4 + row] * r[col * 4 + 2] + c[3 * 4 + row] * r[col * 4 + 3];
	memcpy(c, o, sizeof(o));
}

void glMatrixMode(GLenum mode) {
	mmode = mode == GL_PROJECTION ? 1 : mode == GL_TEXTURE ? 2 : 0;
}
void glLoadIdentity(void) {
	mat_identity(mstack[mmode][mtop[mmode]]);
}
void glPushMatrix(void) {
	if (mtop[mmode] < 31) {
		memcpy(mstack[mmode][mtop[mmode] + 1], mstack[mmode][mtop[mmode]], 16 * sizeof(float));
		mtop[mmode]++;
	}
}
void glPopMatrix(void) {
	if (mtop[mmode] > 0)
		mtop[mmode]--;
}
void glLoadMatrixf(const GLfloat *m) {
	memcpy(mstack[mmode][mtop[mmode]], m, 16 * sizeof(float));
}
void glMultMatrixf(const GLfloat *m) {
	mat_mul_right(m);
}
void glRotatef(GLfloat angle, GLfloat x, GLfloat y, GLfloat z) {
	const float len = sqrtf(x * x + y * y + z * z);
	if (len <= 0.0f)
		return;
	x /= len, y /= len, z /= len;
	const float a = angle * (float)M_PI / 180.0f, c = cosf(a), s = sinf(a), t = 1.0f - c;
	const float r[16] = {t * x * x + c,     t * x * y + s * z, t * x * z - s * y, 0,
	                     t * x * y - s * z, t * y * y + c,     t * y * z + s * x, 0,
	                     t * x * z + s * y, t * y * z - s * x, t * z * z + c,     0,
	                     0,                 0,                 0,                 1};
	mat_mul_right(r);
}
void glTranslatef(GLfloat x, GLfloat y, GLfloat z) {
	const float r[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, x, y, z, 1};
	mat_mul_right(r);
}
void glScalef(GLfloat x, GLfloat y, GLfloat z) {
	const float r[16] = {x, 0, 0, 0, 0, y, 0, 0, 0, 0, z, 0, 0, 0, 0, 1};
	mat_mul_right(r);
}
void gluPerspective(GLdouble fovy, GLdouble aspect, GLdouble zn, GLdouble zf) {
	const double f = 1.0 / tan(fovy * M_PI / 360.0);
	const float r[16] = {(float)(f / aspect), 0, 0, 0, 0, (float)f, 0, 0, 0, 0, (float)((zf + zn) / (zn - zf)), -1,
	                     0, 0, (float)(2.0 * zf * zn / (zn - zf)), 0};
	mat_mul_right(r);
}

// --- Objects by name (GL's ids) ------------------------------------------------------------------------------------
typedef struct {
	void **items;
	unsigned n, cap;
	unsigned *spare; // (ids given back)
	unsigned nspare, capspare;
} Names;

static unsigned name_new(Names *t, void *item) {
	unsigned id;
	if (t->nspare)
		id = t->spare[--t->nspare];
	else {
		if (t->n + 1 >= t->cap) {
			t->cap = t->cap ? t->cap * 2 : 256;
			t->items = realloc(t->items, t->cap * sizeof(void *));
		}
		id = ++t->n;
	}
	t->items[id] = item;
	return id;
}
static void *name_get(Names *t, unsigned id) {
	return id && id <= t->n ? t->items[id] : NULL;
}
static void name_drop(Names *t, unsigned id) {
	if (!id || id > t->n || !t->items[id])
		return;
	t->items[id] = NULL;
	if (t->nspare == t->capspare) {
		t->capspare = t->capspare ? t->capspare * 2 : 256;
		t->spare = realloc(t->spare, t->capspare * sizeof(unsigned));
	}
	t->spare[t->nspare++] = id;
}

// --- Textures ------------------------------------------------------------------------------------------------------
typedef struct {
	SceGxmTexture gxm;
	Mem mem;
	int w, h, levels, have; // (levels the memory holds; levels written)
	SceGxmTextureFormat fmt;
	int swizzled, stride;   // (linear: bytes a row)
	GLenum min, mag, wrap_s, wrap_t;
	int ready;
} Tex;
static Names texs;
static GLuint bound_tex[MAX_UNITS];
static int active_unit;
static Tex white_tex;

static void tex_apply(Tex *t) {
	if (!t->ready)
		return;
	const int mip = t->min == GL_LINEAR_MIPMAP_LINEAR || t->min == GL_NEAREST_MIPMAP_LINEAR ||
	                t->min == GL_LINEAR_MIPMAP_NEAREST || t->min == GL_NEAREST_MIPMAP_NEAREST;
	const int min_lin = t->min == GL_LINEAR || t->min == GL_LINEAR_MIPMAP_LINEAR || t->min == GL_LINEAR_MIPMAP_NEAREST;
	sceGxmTextureSetMinFilter(&t->gxm, min_lin ? SCE_GXM_TEXTURE_FILTER_LINEAR : SCE_GXM_TEXTURE_FILTER_POINT);
	sceGxmTextureSetMagFilter(&t->gxm, t->mag == GL_NEAREST ? SCE_GXM_TEXTURE_FILTER_POINT : SCE_GXM_TEXTURE_FILTER_LINEAR);
	sceGxmTextureSetMipFilter(&t->gxm, mip && t->have > 1 && (t->min == GL_LINEAR_MIPMAP_LINEAR ||
	                                                        t->min == GL_NEAREST_MIPMAP_LINEAR)
	                                       ? SCE_GXM_TEXTURE_MIP_FILTER_ENABLED
	                                       : SCE_GXM_TEXTURE_MIP_FILTER_DISABLED);
	const SceGxmTextureAddrMode u = t->wrap_s == GL_CLAMP_TO_EDGE ? SCE_GXM_TEXTURE_ADDR_CLAMP
	                                : t->wrap_s == GL_MIRRORED_REPEAT ? SCE_GXM_TEXTURE_ADDR_MIRROR
	                                                                  : SCE_GXM_TEXTURE_ADDR_REPEAT;
	const SceGxmTextureAddrMode v = t->wrap_t == GL_CLAMP_TO_EDGE ? SCE_GXM_TEXTURE_ADDR_CLAMP
	                                : t->wrap_t == GL_MIRRORED_REPEAT ? SCE_GXM_TEXTURE_ADDR_MIRROR
	                                                                  : SCE_GXM_TEXTURE_ADDR_REPEAT;
	sceGxmTextureSetUAddrMode(&t->gxm, u);
	sceGxmTextureSetVAddrMode(&t->gxm, v);
}

static Tex *tex_bound(void) {
	return name_get(&texs, bound_tex[active_unit]);
}

void glGenTextures(GLsizei n, GLuint *out) {
	for (int i = 0; i < n; i++) {
		Tex *t = calloc(1, sizeof(Tex));
		t->min = GL_NEAREST_MIPMAP_LINEAR, t->mag = GL_LINEAR, t->wrap_s = t->wrap_t = GL_REPEAT;
		out[i] = name_new(&texs, t);
	}
}

void glDeleteTextures(GLsizei n, const GLuint *ids) {
	for (int i = 0; i < n; i++) {
		Tex *t = name_get(&texs, ids[i]);
		if (!t)
			continue;
		if (ids[i] < 8192)
			tex_seen[ids[i]] = 0; // (the name's next texture written down afresh)
		gpu_put(&t->mem);
		free(t);
		name_drop(&texs, ids[i]);
		for (int u = 0; u < MAX_UNITS; u++)
			if (bound_tex[u] == ids[i])
				bound_tex[u] = 0;
	}
}

void glBindTexture(GLenum target, GLuint id) {
	bound_tex[active_unit] = id;
}

void glActiveTexture(GLenum unit) {
	const int u = (int)unit - GL_TEXTURE0;
	active_unit = u >= 0 && u < MAX_UNITS ? u : 0;
}

void glTexParameteri(GLenum target, GLenum pname, GLint param) {
	Tex *t = tex_bound();
	if (!t)
		return;
	switch (pname) {
	case GL_TEXTURE_MIN_FILTER: t->min = param; break;
	case GL_TEXTURE_MAG_FILTER: t->mag = param; break;
	case GL_TEXTURE_WRAP_S: t->wrap_s = param; break;
	case GL_TEXTURE_WRAP_T: t->wrap_t = param; break;
	default: return;
	}
	tex_apply(t);
}

// Linear (row by row) textures: RGBA8, RGB565; the rows padded to 8 pixels
static void tex_linear(Tex *t, int w, int h, SceGxmTextureFormat fmt, int bpp, const uint8_t *data, int src_bpp,
                       int rgb_to_rgba) {
	const int stride = ALIGN(w, 8) * bpp;
	if (!t->mem.p || t->w != w || t->h != h || t->fmt != fmt || t->swizzled) {
		gpu_put(&t->mem);
		if (!gpu_get(&t->mem, stride * h, 256, 1)) {
			say("no memory for a %dx%d texture", w, h);
			t->ready = 0;
			return;
		}
	}
	uint8_t *dst = t->mem.p;
	if (!data)
		memset(dst, 0, stride * h);
	else
		for (int y = 0; y < h; y++) {
			const uint8_t *s = data + (size_t)y * w * src_bpp;
			uint8_t *d = dst + (size_t)y * stride;
			if (rgb_to_rgba)
				for (int x = 0; x < w; x++)
					d[x * 4] = s[x * 3], d[x * 4 + 1] = s[x * 3 + 1], d[x * 4 + 2] = s[x * 3 + 2], d[x * 4 + 3] = 255;
			else
				memcpy(d, s, (size_t)w * bpp);
		}
	t->w = w, t->h = h, t->fmt = fmt, t->swizzled = 0, t->stride = stride, t->levels = t->have = 1;
	sceGxmTextureInitLinearStrided(&t->gxm, t->mem.p, fmt, w, h, stride);
	t->ready = 1;
	tex_apply(t);
}

void glTexImage2D(GLenum target, GLint level, GLint internalFormat, GLsizei w, GLsizei h, GLint border, GLenum format,
                  GLenum type, const GLvoid *data) {
	Tex *t = tex_bound();
	if (!t || level != 0 || w <= 0 || h <= 0)
		return;
	if (type == GL_UNSIGNED_SHORT_5_6_5)
		tex_linear(t, w, h, SCE_GXM_TEXTURE_FORMAT_U5U6U5_RGB, 2, data, 2, 0);
	else if (format == GL_RGB)
		tex_linear(t, w, h, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, 4, data, 3, 1);
	else
		tex_linear(t, w, h, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, 4, data, 4, 0);
}

void glTexSubImage2D(GLenum target, GLint level, GLint xo, GLint yo, GLsizei w, GLsizei h, GLenum format, GLenum type,
                     const GLvoid *data) {
	Tex *t = tex_bound();
	if (!t || !t->ready || t->swizzled || level || !data)
		return;
	const int bpp = t->fmt == SCE_GXM_TEXTURE_FORMAT_U5U6U5_RGB ? 2 : 4;
	for (int y = 0; y < h && yo + y < t->h; y++)
		memcpy((uint8_t *)t->mem.p + (size_t)(yo + y) * t->stride + xo * bpp, (const uint8_t *)data + (size_t)y * w * bpp,
		       (size_t)w * bpp);
}

// DXT: the GPU's block order (vitaGL's swizzle: x in the odd bits, y in the even, within the square of the smaller
// side; past it the high bits run on); the mip levels one after another
static uint32_t dxt_level_size(int w, int h, int block) {
	const int bw = w > 4 ? (w + 3) / 4 : 1, bh = h > 4 ? (h + 3) / 4 : 1;
	return (uint32_t)bw * bh * block;
}

static void dxt_swizzle(uint8_t *dst, const uint8_t *src, int w, int h, int block) {
	const uint32_t bw = w > 4 ? (w + 3) / 4 : 1, bh = h > 4 ? (h + 3) / 4 : 1;
	const uint32_t tile = bw < bh ? bw : bh, above = ~(tile * tile - 1);
	const uint32_t xm = 0xAAAAAAAAu | above, ym = 0x55555555u | above;
	static uint32_t xs[1024], ys[1024];
	if (bw > 1024 || bh > 1024)
		return;
	uint32_t v = 0;
	for (uint32_t i = 0; i < bw; i++)
		xs[i] = v, v = (v - xm) & xm;
	v = 0;
	for (uint32_t i = 0; i < bh; i++)
		ys[i] = v, v = (v - ym) & ym;
	for (uint32_t y = 0; y < bh; y++)
		for (uint32_t x = 0; x < bw; x++)
			memcpy(dst + (size_t)(xs[x] + ys[y]) * block, src + ((size_t)y * bw + x) * block, block);
}

void glCompressedTexImage2D(GLenum target, GLint level, GLenum internalFormat, GLsizei w, GLsizei h, GLint border,
                            GLsizei imageSize, const GLvoid *data) {
	Tex *t = tex_bound();
	if (!t || w <= 0 || h <= 0)
		return;
	const int dxt1 = internalFormat == GL_COMPRESSED_RGB_S3TC_DXT1_EXT || internalFormat == GL_COMPRESSED_RGBA_S3TC_DXT1_EXT;
	const int block = dxt1 ? 8 : 16;
	const SceGxmTextureFormat fmt = dxt1 ? SCE_GXM_TEXTURE_FORMAT_UBC1_ABGR
	                                : internalFormat == GL_COMPRESSED_RGBA_S3TC_DXT3_EXT ? SCE_GXM_TEXTURE_FORMAT_UBC2_ABGR
	                                                                                     : SCE_GXM_TEXTURE_FORMAT_UBC3_ABGR;
	if (level == 0) { // (the whole chain's memory with the first level, as patched vitaGL did: the rest are written in)
		int levels = 1, lw = w, lh = h;
		uint32_t total = dxt_level_size(w, h, block);
		while (lw > 1 || lh > 1) {
			lw = lw > 1 ? lw / 2 : 1, lh = lh > 1 ? lh / 2 : 1;
			total += dxt_level_size(lw, lh, block), levels++;
		}
		if (!t->mem.p || t->mem.size != total || t->fmt != fmt || !t->swizzled) {
			gpu_put(&t->mem);
			if (!gpu_get(&t->mem, total, 256, 1)) {
				say("no memory for a %dx%d compressed texture", w, h);
				t->ready = 0;
				return;
			}
		}
		t->w = w, t->h = h, t->fmt = fmt, t->swizzled = 1, t->levels = levels, t->have = 0, t->stride = 0;
	}
	if (!t->mem.p || !t->swizzled || level >= t->levels)
		return;
	uint32_t off = 0;
	int lw = t->w, lh = t->h;
	for (int l = 0; l < level; l++) {
		off += dxt_level_size(lw, lh, block);
		lw = lw > 1 ? lw / 2 : 1, lh = lh > 1 ? lh / 2 : 1;
	}
	if ((uint32_t)imageSize < dxt_level_size(lw, lh, block))
		return;
	dxt_swizzle((uint8_t *)t->mem.p + off, data, lw, lh, block);
	if (level + 1 > t->have)
		t->have = level + 1;
	sceGxmTextureInitSwizzled(&t->gxm, t->mem.p, fmt, t->w, t->h, t->have > 1 ? t->have - 1 : 0);
	t->ready = 1;
	tex_apply(t);
}

void glGenerateMipmap(GLenum target) { // (the one linear texture that asks - the face - is drawn from its top level)
}

void *vglGetTexDataPointer(GLenum target) {
	Tex *t = tex_bound();
	return t ? t->mem.p : NULL;
}

// --- Buffers -----------------------------------------------------------------------------------------------------
typedef struct {
	Mem mem;
	uint32_t size;
} Buf;
static Names bufs;
static GLuint bound_array, bound_element;

void glGenBuffers(GLsizei n, GLuint *out) {
	for (int i = 0; i < n; i++)
		out[i] = name_new(&bufs, calloc(1, sizeof(Buf)));
}
void glDeleteBuffers(GLsizei n, const GLuint *ids) {
	for (int i = 0; i < n; i++) {
		Buf *b = name_get(&bufs, ids[i]);
		if (!b)
			continue;
		if (ids[i] < 8192)
			buf_seen[ids[i]] = 0;
		gpu_put(&b->mem);
		free(b);
		name_drop(&bufs, ids[i]);
		if (bound_array == ids[i])
			bound_array = 0;
		if (bound_element == ids[i])
			bound_element = 0;
	}
}
void glBindBuffer(GLenum target, GLuint id) {
	if (target == GL_ARRAY_BUFFER)
		bound_array = id;
	else if (target == GL_ELEMENT_ARRAY_BUFFER)
		bound_element = id;
}
static Buf *buf_bound(GLenum target) {
	return name_get(&bufs, target == GL_ARRAY_BUFFER ? bound_array : bound_element);
}
void glBufferData(GLenum target, GLsizeiptr size, const GLvoid *data, GLenum usage) {
	Buf *b = buf_bound(target);
	if (!b)
		return;
	gpu_put(&b->mem); // (a draw already queued may still read the old)
	b->size = 0;
	if (size <= 0)
		return;
	if (!gpu_get(&b->mem, (uint32_t)size, 16, usage == GL_STATIC_DRAW)) {
		say("no memory for a %u-byte buffer", (unsigned)size);
		return;
	}
	b->size = (uint32_t)size;
	if (data)
		memcpy(b->mem.p, data, size);
}
void glBufferSubData(GLenum target, GLintptr offset, GLsizeiptr size, const GLvoid *data) {
	Buf *b = buf_bound(target);
	if (b && b->mem.p && offset + size <= (GLintptr)b->size)
		memcpy((uint8_t *)b->mem.p + offset, data, size);
}
void *glMapBuffer(GLenum target, GLenum access) {
	Buf *b = buf_bound(target);
	return b ? b->mem.p : NULL;
}
GLboolean glUnmapBuffer(GLenum target) {
	return GL_TRUE;
}

// --- Shaders and programs ----------------------------------------------------------------------------------------
typedef struct {
	GLenum type;
	uint64_t hash;
	SceGxmProgram *prog;
	SceGxmShaderPatcherId id;
	char head[72]; // (the source's start: named in the log when it's missing)
} Shader;
static Names shaders;
static unsigned missing_count;

typedef struct {
	char name[40];
	const SceGxmProgramParameter *vp, *fp;
	int sampler; // (the fragment sampler's index in Program.samp; -1: not a sampler)
} Uniform;

typedef struct {
	uint32_t key[MAX_ATTRIBS * 2 + 1];
	int nkey;
	SceGxmVertexProgram *vp;
} VertVariant;
typedef struct {
	uint32_t key;
	SceGxmFragmentProgram *fp;
} FragVariant;

typedef struct {
	GLuint vs, fs;
	Shader *v, *f;
	int linked;
	char *attr_name[MAX_ATTRIBS];
	int attr_reg[MAX_ATTRIBS]; // (-1: the shader has no such input)
	uint32_t attr_mask;
	int attr_comps[MAX_ATTRIBS];
	Uniform *u;
	int nu, capu;
	uint8_t *vbuf, *fbuf;
	uint32_t vsize, fsize;
	struct {
		int reg, unit;
	} samp[8];
	int nsamp;
	VertVariant *vv;
	int nvv;
	FragVariant *fv;
	int nfv;
} Program;
static Names programs;
static Program *cur_prog;

static char shader_path[2][48];
static int load_program_file(Shader *s) {
	char path[128];
	for (int k = 0; k < 2; k++) {
		snprintf(path, sizeof(path), "%s/%016llX.gxp", shader_path[k], (unsigned long long)s->hash);
		SceUID fd = sceIoOpen(path, SCE_O_RDONLY, 0);
		if (fd < 0)
			continue;
		const int size = (int)sceIoLseek(fd, 0, SCE_SEEK_END);
		sceIoLseek(fd, 0, SCE_SEEK_SET);
		SceGxmProgram *p = size > 0 ? malloc(size) : NULL;
		const int got = p ? sceIoRead(fd, p, size) : 0;
		sceIoClose(fd);
		if (!p || got != size || sceGxmProgramCheck(p) < 0) {
			free(p);
			say("%s: not a program", path);
			continue;
		}
		s->prog = p;
		return 1;
	}
	return 0;
}

GLuint glCreateShader(GLenum type) {
	Shader *s = calloc(1, sizeof(Shader));
	s->type = type;
	return name_new(&shaders, s);
}
void glDeleteShader(GLuint id) { // (programs keep what they were linked with: the shader stays)
}
void glShaderSource(GLuint id, GLsizei count, const GLchar *const *string, const GLint *length) {
	Shader *s = name_get(&shaders, id);
	if (!s)
		return;
	uint64_t h = SHADERSET_HASH_START;
	size_t head = 0;
	for (GLsizei i = 0; i < count; i++) {
		const size_t n = length && length[i] >= 0 ? (size_t)length[i] : strlen(string[i]);
		h = shaderset_hash_more(h, string[i], n);
		for (size_t k = 0; k < n && head < sizeof(s->head) - 1; k++)
			s->head[head++] = string[i][k] == '\n' || string[i][k] == '\t' ? ' ' : string[i][k];
	}
	s->head[head] = 0;
	s->hash = h;
}
void glCompileShader(GLuint id) {
	Shader *s = name_get(&shaders, id);
	if (!s || s->prog)
		return;
	if (load_program_file(s)) {
		sceGxmShaderPatcherRegisterProgram(patcher, s->prog, &s->id);
		return;
	}
	missing_count++;
	say("MISSING %s shader %016llX: \"%s\"", s->type == GL_CG_FRAGMENT_SHADER_EXT || s->type == GL_FRAGMENT_SHADER
	                                         ? "fragment" : "vertex", (unsigned long long)s->hash, s->head);
}
void glGetShaderiv(GLuint id, GLenum pname, GLint *params) {
	Shader *s = name_get(&shaders, id);
	if (pname == GL_COMPILE_STATUS)
		*params = s && s->prog ? GL_TRUE : GL_FALSE;
	else if (pname == GL_INFO_LOG_LENGTH)
		*params = 64;
}
void glGetShaderInfoLog(GLuint id, GLsizei max, GLsizei *len, GLchar *log) {
	Shader *s = name_get(&shaders, id);
	const int n = snprintf(log, max, "not in the native build's shader set (%016llX)",
	                       s ? (unsigned long long)s->hash : 0ULL);
	if (len)
		*len = n;
}
const SceGxmProgram *skygl_shader_program(GLuint id) {
	Shader *s = name_get(&shaders, id);
	return s ? s->prog : NULL;
}

GLuint glCreateProgram(void) {
	Program *p = calloc(1, sizeof(Program));
	for (int i = 0; i < MAX_ATTRIBS; i++)
		p->attr_reg[i] = -1;
	return name_new(&programs, p);
}
void glDeleteProgram(GLuint id) {
}
void glAttachShader(GLuint pid, GLuint sid) {
	Program *p = name_get(&programs, pid);
	Shader *s = name_get(&shaders, sid);
	if (!p || !s)
		return;
	if (s->type == GL_CG_FRAGMENT_SHADER_EXT || s->type == GL_FRAGMENT_SHADER)
		p->fs = sid, p->f = s;
	else
		p->vs = sid, p->v = s;
}
void glBindAttribLocation(GLuint pid, GLuint index, const GLchar *name) {
	Program *p = name_get(&programs, pid);
	if (!p || index >= MAX_ATTRIBS)
		return;
	free(p->attr_name[index]);
	p->attr_name[index] = strdup(name);
}
void glLinkProgram(GLuint pid) {
	Program *p = name_get(&programs, pid);
	if (!p || !p->v || !p->f || !p->v->prog || !p->f->prog)
		return;
	trail("program %u: vertex %016llX, fragment %016llX", (unsigned)pid, (unsigned long long)p->v->hash,
	      (unsigned long long)p->f->hash);
	p->attr_mask = 0;
	for (int i = 0; i < MAX_ATTRIBS; i++) {
		if (!p->attr_name[i])
			continue;
		const SceGxmProgramParameter *a = sceGxmProgramFindParameterByName(p->v->prog, p->attr_name[i]);
		if (!a || sceGxmProgramParameterGetCategory(a) != SCE_GXM_PARAMETER_CATEGORY_ATTRIBUTE)
			continue;
		p->attr_reg[i] = sceGxmProgramParameterGetResourceIndex(a);
		p->attr_comps[i] = sceGxmProgramParameterGetComponentCount(a);
		p->attr_mask |= 1u << i;
	}
	p->vsize = sceGxmProgramGetDefaultUniformBufferSize(p->v->prog);
	p->fsize = sceGxmProgramGetDefaultUniformBufferSize(p->f->prog);
	p->vbuf = p->vsize ? calloc(1, p->vsize) : NULL;
	p->fbuf = p->fsize ? calloc(1, p->fsize) : NULL;
	const unsigned n = sceGxmProgramGetParameterCount(p->f->prog);
	for (unsigned i = 0; i < n && p->nsamp < 8; i++) {
		const SceGxmProgramParameter *a = sceGxmProgramGetParameter(p->f->prog, i);
		if (sceGxmProgramParameterGetCategory(a) == SCE_GXM_PARAMETER_CATEGORY_SAMPLER)
			p->samp[p->nsamp].reg = sceGxmProgramParameterGetResourceIndex(a), p->samp[p->nsamp++].unit = 0;
	}
	p->linked = 1;
}
static GLuint cur_prog_id;
void glUseProgram(GLuint pid) {
	cur_prog = name_get(&programs, pid), cur_prog_id = pid;
}

GLint glGetUniformLocation(GLuint pid, const GLchar *name) {
	Program *p = name_get(&programs, pid);
	if (!p || !p->linked)
		return -1;
	for (int i = 0; i < p->nu; i++)
		if (!strcmp(p->u[i].name, name))
			return i;
	const SceGxmProgramParameter *vp = sceGxmProgramFindParameterByName(p->v->prog, name),
	                             *fp = sceGxmProgramFindParameterByName(p->f->prog, name);
	int sampler = -1;
	if (fp && sceGxmProgramParameterGetCategory(fp) == SCE_GXM_PARAMETER_CATEGORY_SAMPLER) {
		const int reg = sceGxmProgramParameterGetResourceIndex(fp);
		for (int k = 0; k < p->nsamp; k++)
			if (p->samp[k].reg == reg)
				sampler = k;
		fp = NULL;
	}
	if (vp && sceGxmProgramParameterGetCategory(vp) != SCE_GXM_PARAMETER_CATEGORY_UNIFORM)
		vp = NULL;
	if (fp && sceGxmProgramParameterGetCategory(fp) != SCE_GXM_PARAMETER_CATEGORY_UNIFORM)
		fp = NULL;
	if (!vp && !fp && sampler < 0)
		return -1;
	if (p->nu == p->capu) {
		p->capu = p->capu ? p->capu * 2 : 16;
		p->u = realloc(p->u, p->capu * sizeof(Uniform));
	}
	Uniform *u = &p->u[p->nu];
	snprintf(u->name, sizeof(u->name), "%s", name);
	u->vp = vp, u->fp = fp, u->sampler = sampler;
	return p->nu++;
}

static void uniform_set(GLint loc, const float *v, int n) {
	Program *p = cur_prog;
	if (!p || loc < 0 || loc >= p->nu)
		return;
	Uniform *u = &p->u[loc];
	if (u->vp)
		sceGxmSetUniformDataF(p->vbuf, u->vp, 0, n, v);
	if (u->fp)
		sceGxmSetUniformDataF(p->fbuf, u->fp, 0, n, v);
}
void glUniform1i(GLint loc, GLint v0) {
	Program *p = cur_prog;
	if (!p || loc < 0 || loc >= p->nu)
		return;
	if (p->u[loc].sampler >= 0)
		p->samp[p->u[loc].sampler].unit = v0 >= 0 && v0 < MAX_UNITS ? v0 : 0;
	else {
		const float f = (float)v0;
		uniform_set(loc, &f, 1);
	}
}
void glUniform1f(GLint loc, GLfloat v0) {
	uniform_set(loc, &v0, 1);
}
void glUniform2f(GLint loc, GLfloat v0, GLfloat v1) {
	const float v[2] = {v0, v1};
	uniform_set(loc, v, 2);
}
void glUniform3f(GLint loc, GLfloat v0, GLfloat v1, GLfloat v2) {
	const float v[3] = {v0, v1, v2};
	uniform_set(loc, v, 3);
}
void glUniform4f(GLint loc, GLfloat v0, GLfloat v1, GLfloat v2, GLfloat v3) {
	const float v[4] = {v0, v1, v2, v3};
	uniform_set(loc, v, 4);
}
void glUniform1fv(GLint loc, GLsizei n, const GLfloat *v) {
	uniform_set(loc, v, n);
}
void glUniform2fv(GLint loc, GLsizei n, const GLfloat *v) {
	uniform_set(loc, v, 2 * n);
}
void glUniform3fv(GLint loc, GLsizei n, const GLfloat *v) {
	uniform_set(loc, v, 3 * n);
}
void glUniform4fv(GLint loc, GLsizei n, const GLfloat *v) {
	uniform_set(loc, v, 4 * n);
}
void glUniformMatrix4fv(GLint loc, GLsizei n, GLboolean transpose, const GLfloat *v) {
	uniform_set(loc, v, 16 * n);
}

// --- State ---------------------------------------------------------------------------------------------------------
static int depth_test, depth_write = 1, cull_on, blend_on;
static GLenum depth_func = GL_LESS, cull_face = GL_BACK, front_face = GL_CCW, blend_src = GL_ONE, blend_dst = GL_ZERO;
static unsigned color_mask = 0xF;
static GLint vp_x, vp_y, vp_w = DISPLAY_W, vp_h = DISPLAY_H;
static float depth_near = 0.0f, depth_far = 1.0f;
static float clear_rgba[4], clear_depth = 1.0f;
static int dirty = ~0; // (state to set on the GPU before the next draw)
enum { D_VIEWPORT = 1, D_DEPTH = 2, D_CULL = 4, D_PROGRAMS = 8 };
static GLenum last_error;

void glEnable(GLenum cap) {
	switch (cap) {
	case GL_DEPTH_TEST: depth_test = 1, dirty |= D_DEPTH; break;
	case GL_CULL_FACE: cull_on = 1, dirty |= D_CULL; break;
	case GL_BLEND: blend_on = 1; break;
	}
}
void glDisable(GLenum cap) {
	switch (cap) {
	case GL_DEPTH_TEST: depth_test = 0, dirty |= D_DEPTH; break;
	case GL_CULL_FACE: cull_on = 0, dirty |= D_CULL; break;
	case GL_BLEND: blend_on = 0; break;
	}
}
GLboolean glIsEnabled(GLenum cap) {
	switch (cap) {
	case GL_DEPTH_TEST: return depth_test;
	case GL_CULL_FACE: return cull_on;
	case GL_BLEND: return blend_on;
	}
	return GL_FALSE;
}
void glBlendFunc(GLenum s, GLenum d) {
	blend_src = s, blend_dst = d;
}
void glDepthMask(GLboolean flag) {
	depth_write = flag, dirty |= D_DEPTH;
}
void glDepthFunc(GLenum func) {
	depth_func = func, dirty |= D_DEPTH;
}
void glDepthRangef(GLfloat n, GLfloat f) {
	depth_near = n, depth_far = f, dirty |= D_VIEWPORT;
}
void glCullFace(GLenum mode) {
	cull_face = mode, dirty |= D_CULL;
}
void glFrontFace(GLenum mode) {
	front_face = mode, dirty |= D_CULL;
}
void glColorMask(GLboolean r, GLboolean g, GLboolean b, GLboolean a) {
	color_mask = (r ? 1 : 0) | (g ? 2 : 0) | (b ? 4 : 0) | (a ? 8 : 0);
}
void glViewport(GLint x, GLint y, GLsizei w, GLsizei h) {
	vp_x = x, vp_y = y, vp_w = w, vp_h = h, dirty |= D_VIEWPORT;
}
void glClearColor(GLclampf r, GLclampf g, GLclampf b, GLclampf a) {
	clear_rgba[0] = r, clear_rgba[1] = g, clear_rgba[2] = b, clear_rgba[3] = a;
}
void glClearDepthf(GLclampf d) {
	clear_depth = d;
}
GLenum glGetError(void) {
	const GLenum e = last_error;
	last_error = GL_NO_ERROR;
	return e;
}
void glGetFloatv(GLenum pname, GLfloat *data) {
	if (pname == GL_MODELVIEW_MATRIX)
		memcpy(data, mstack[0][mtop[0]], 16 * sizeof(float));
	else if (pname == GL_PROJECTION_MATRIX)
		memcpy(data, mstack[1][mtop[1]], 16 * sizeof(float));
}
void glGetIntegerv(GLenum pname, GLint *data) {
	if (pname == GL_TEXTURE_BINDING_2D)
		*data = (GLint)bound_tex[active_unit];
	else if (pname == GL_VIEWPORT)
		data[0] = vp_x, data[1] = vp_y, data[2] = vp_w, data[3] = vp_h;
}

// (fixed function: the game sets it up at its start, then draws everything with its own programs)
void glAlphaFunc(GLenum func, GLfloat ref) {}
void glTexEnvi(GLenum target, GLenum pname, GLint param) {}
void glTexEnvf(GLenum target, GLenum pname, GLfloat param) {}
void glFogf(GLenum pname, GLfloat param) {}
void glFogi(GLenum pname, GLint param) {}
void glFogfv(GLenum pname, const GLfloat *params) {}
void glEnableClientState(GLenum array) {}
void glDisableClientState(GLenum array) {}
void glVertexPointer(GLint size, GLenum type, GLsizei stride, const GLvoid *pointer) {}
void glTexCoordPointer(GLint size, GLenum type, GLsizei stride, const GLvoid *pointer) {}
void glColorPointer(GLint size, GLenum type, GLsizei stride, const GLvoid *pointer) {}

// --- Render targets and scenes ---------------------------------------------------------------------------------------
typedef struct {
	GLuint tex;
	int w, h, ready;
	SceGxmColorSurface color;
	SceGxmDepthStencilSurface depth;
	Mem depth_mem;
	int depth_vram; // (Measure's switch, as the depth was made)
} Fbo;
static Names fbos;
static GLuint cur_fb;          // (0: the screen)
static int scene_drawn;
static unsigned frame_draws, frame_scenes, last_draws, last_scenes;

typedef struct {
	int w, h;
	SceGxmRenderTarget *rt;
} RtSize;
static RtSize rt_sizes[16];
static int n_rt;

static SceGxmRenderTarget *render_target(int w, int h) {
	for (int i = 0; i < n_rt; i++)
		if (rt_sizes[i].w == w && rt_sizes[i].h == h)
			return rt_sizes[i].rt;
	SceGxmRenderTargetParams tp;
	memset(&tp, 0, sizeof(tp));
	tp.width = w, tp.height = h, tp.scenesPerFrame = 1, tp.multisampleMode = SCE_GXM_MULTISAMPLE_NONE;
	tp.driverMemBlock = -1;
	SceGxmRenderTarget *rt = NULL;
	const int r = sceGxmCreateRenderTarget(&tp, &rt);
	if (r < 0) {
		say("render target %dx%d not made (0x%08X)", w, h, r);
		return NULL;
	}
	if (n_rt < 16)
		rt_sizes[n_rt].w = w, rt_sizes[n_rt].h = h, rt_sizes[n_rt++].rt = rt;
	return rt;
}

static int depth_surface(SceGxmDepthStencilSurface *s, Mem *m, int w, int h) {
	const unsigned aw = ALIGN(w, SCE_GXM_TILE_SIZEX), ah = ALIGN(h, SCE_GXM_TILE_SIZEY);
	if (!gpu_get(m, 4 * aw * ah, SCE_GXM_DEPTHSTENCIL_SURFACE_ALIGNMENT, opt[SKYGL_OPT_DEPTH_VRAM]))
		return 0;
	sceGxmDepthStencilSurfaceInit(s, SCE_GXM_DEPTH_STENCIL_FORMAT_S8D24, SCE_GXM_DEPTH_STENCIL_SURFACE_TILED, aw, m->p,
	                              NULL);
	sceGxmDepthStencilSurfaceSetBackgroundDepth(s, 1.0f); // (a scene starts cleared: never loaded, never kept)
	return 1;
}

void glGenFramebuffers(GLsizei n, GLuint *ids) {
	for (int i = 0; i < n; i++)
		ids[i] = name_new(&fbos, calloc(1, sizeof(Fbo)));
}
static void end_scene(const SceGxmNotification *note);
void glDeleteFramebuffers(GLsizei n, const GLuint *ids) {
	for (int i = 0; i < n; i++) {
		Fbo *f = name_get(&fbos, ids[i]);
		if (!f)
			continue;
		if (cur_fb == ids[i]) {
			if (scene_open)
				end_scene(NULL);
			cur_fb = 0;
		}
		gpu_put(&f->depth_mem);
		free(f);
		name_drop(&fbos, ids[i]);
	}
}
void glBindFramebuffer(GLenum target, GLuint id) {
	if (id == cur_fb)
		return;
	if (scene_open)
		end_scene(NULL);
	cur_fb = id;
	dirty |= D_VIEWPORT | D_CULL;
}
void glFramebufferTexture2D(GLenum target, GLenum attachment, GLenum textarget, GLuint tid, GLint level) {
	Fbo *f = name_get(&fbos, cur_fb);
	Tex *t = name_get(&texs, tid);
	if (!f || !t || !t->ready || t->swizzled || t->fmt != SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR) {
		if (f)
			f->ready = 0;
		return;
	}
	f->tex = tid, f->w = t->w, f->h = t->h;
	sceGxmColorSurfaceInit(&f->color, SCE_GXM_COLOR_FORMAT_U8U8U8U8_ABGR, SCE_GXM_COLOR_SURFACE_LINEAR,
	                       SCE_GXM_COLOR_SURFACE_SCALE_NONE, SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT, t->w, t->h,
	                       t->stride / 4, t->mem.p);
	gpu_put(&f->depth_mem);
	f->ready = depth_surface(&f->depth, &f->depth_mem, t->w, t->h) && render_target(t->w, t->h);
	f->depth_vram = opt[SKYGL_OPT_DEPTH_VRAM];
	if (!f->ready)
		say("a %dx%d render target couldn't be made", t->w, t->h);
}

static int target_w(void) {
	Fbo *f = cur_fb ? name_get(&fbos, cur_fb) : NULL;
	return f ? f->w : DISPLAY_W;
}
static int target_h(void) {
	Fbo *f = cur_fb ? name_get(&fbos, cur_fb) : NULL;
	return f ? f->h : DISPLAY_H;
}

// --- The careful start (on the card: which scene a GPU fault comes in) ----------------------------------------------
// For the first CAREFUL_FRAMES frames every scene is waited for (sceGxmFinish) and written down, before and after,
// to ux0:data/opensky_skygl_trail.txt, each line closed at once: a GPU crash leaves the bad scene last, with no "ok"
#define CAREFUL_FRAMES 300
#define TRAIL_PATH "ux0:data/opensky_skygl_trail.txt"
static int trail_on; // (on when the card asks: ux0:data/opensky_skygl_careful.txt there)
#define CAREFUL_ASK "ux0:data/opensky_skygl_careful.txt"
static char scene_note[1024];
static int scene_note_n, scene_draws, scene_w, scene_h;
static uint32_t scene_progs[24];
static int scene_nprogs;
static void trail(const char *fmt, ...) {
	if (!trail_on)
		return;
	char line[1400];
	va_list ap;
	va_start(ap, fmt);
	int n = vsnprintf(line, sizeof(line) - 2, fmt, ap);
	va_end(ap);
	if (n < 0)
		return;
	if (n > (int)sizeof(line) - 2)
		n = sizeof(line) - 2;
	line[n++] = '\n';
	static SceUID f = -1; // (kept open: each line goes to the system at once, which keeps it through a crash)
	if (f < 0)
		f = sceIoOpen(TRAIL_PATH, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_APPEND, 0777);
	static int lines;
	if (f >= 0) {
		sceIoWrite(f, line, n);
		if (++lines % 32 == 0 || strstr(line, "careful start ends")) // (closed now and then: what's written is kept)
			sceIoClose(f), f = -1;
	}
}
static void scene_noted(const char *fmt, ...) { // (something this scene does: once per scene)
	if (!trail_on || scene_note_n >= (int)sizeof(scene_note) - 64)
		return;
	char item[96];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(item, sizeof(item), fmt, ap);
	va_end(ap);
	if (strstr(scene_note, item))
		return;
	scene_note_n += snprintf(scene_note + scene_note_n, sizeof(scene_note) - scene_note_n, " %s", item);
}

static int begin_scene(void) {
	if (scene_open)
		return 1;
	SceGxmRenderTarget *rt;
	SceGxmColorSurface *color;
	SceGxmDepthStencilSurface *depth;
	SceGxmSyncObject *sync = NULL;
	if (cur_fb) {
		Fbo *f = name_get(&fbos, cur_fb);
		if (!f || !f->ready)
			return 0;
		if (f->depth_vram != opt[SKYGL_OPT_DEPTH_VRAM]) { // (Measure's switch turned: the depth made again where it says)
			gpu_put(&f->depth_mem);
			if (!depth_surface(&f->depth, &f->depth_mem, f->w, f->h))
				return 0;
			f->depth_vram = opt[SKYGL_OPT_DEPTH_VRAM];
		}
		rt = render_target(f->w, f->h), color = &f->color, depth = &f->depth;
	} else {
		static SceGxmDepthStencilSurface disp_depth_v; // (the screen's depth in video memory: Measure's switch)
		static Mem disp_depth_vm;
		if (opt[SKYGL_OPT_DEPTH_VRAM] && !disp_depth_vm.p)
			depth_surface(&disp_depth_v, &disp_depth_vm, DISPLAY_W, DISPLAY_H);
		rt = disp_rt, color = &disp_surf[back], sync = disp_sync[back];
		depth = opt[SKYGL_OPT_DEPTH_VRAM] && disp_depth_vm.p ? &disp_depth_v : &disp_depth;
	}
	const int r = sceGxmBeginScene(ctx, 0, rt, NULL, NULL, sync, color, depth);
	if (r < 0) {
		static int told;
		if (told++ < 5)
			say("a scene didn't begin (0x%08X)", r);
		return 0;
	}
	scene_open = 1, scene_drawn = 0, frame_scenes++;
	if (trail_on) {
		scene_note[0] = 0, scene_note_n = 0, scene_draws = 0, scene_nprogs = 0;
		scene_w = cur_fb ? target_w() : DISPLAY_W, scene_h = cur_fb ? target_h() : DISPLAY_H;
	}
	dirty = ~0;
	return 1;
}

static void end_scene(const SceGxmNotification *note) {
	if (!scene_open)
		return;
	if (trail_on) {
		char progs[200];
		int pn = 0;
		progs[0] = 0;
		for (int i = 0; i < scene_nprogs && pn < 180; i++)
			pn += snprintf(progs + pn, sizeof(progs) - pn, "%s%u", i ? "," : "", (unsigned)scene_progs[i]);
		trail("frame %u scene %d: %s %dx%d, %d draws, programs %s;%s", (unsigned)frame_no, frame_scenes,
		      cur_fb ? "target" : "display", scene_w, scene_h, scene_draws, progs, scene_note);
	}
	sceGxmEndScene(ctx, NULL, note);
	scene_open = 0;
	if (trail_on) {
		sceGxmFinish(ctx);
		trail("  ok");
	}
}

// --- Drawing -------------------------------------------------------------------------------------------------------
typedef struct {
	int on;
	GLint size;
	GLenum type;
	GLboolean norm;
	GLsizei stride;
	const void *ptr;
	GLuint buf; // (the array buffer bound when the pointer was given: 0, the CPU's memory)
} Attrib;
static Attrib attribs[MAX_ATTRIBS];
static uint16_t *linear_idx; // (0, 1, 2 ... for the draws without indices)
static float *zero_attr;     // (a disabled input's value)

void glEnableVertexAttribArray(GLuint i) {
	if (i < MAX_ATTRIBS)
		attribs[i].on = 1;
}
void glDisableVertexAttribArray(GLuint i) {
	if (i < MAX_ATTRIBS)
		attribs[i].on = 0;
}
void glVertexAttribPointer(GLuint i, GLint size, GLenum type, GLboolean norm, GLsizei stride, const GLvoid *ptr) {
	if (i >= MAX_ATTRIBS)
		return;
	Attrib *a = &attribs[i];
	a->size = size, a->type = type, a->norm = norm, a->ptr = ptr, a->buf = bound_array;
	int tsize = type == GL_FLOAT ? 4 : type == GL_SHORT || type == GL_UNSIGNED_SHORT ? 2 : 1;
	a->stride = stride ? stride : size * tsize;
}

static SceGxmAttributeFormat attr_format(GLenum type, GLboolean norm) {
	switch (type) {
	case GL_FLOAT: return SCE_GXM_ATTRIBUTE_FORMAT_F32;
	case GL_SHORT: return norm ? SCE_GXM_ATTRIBUTE_FORMAT_S16N : SCE_GXM_ATTRIBUTE_FORMAT_S16;
	case GL_UNSIGNED_SHORT: return norm ? SCE_GXM_ATTRIBUTE_FORMAT_U16N : SCE_GXM_ATTRIBUTE_FORMAT_U16;
	case GL_BYTE: return norm ? SCE_GXM_ATTRIBUTE_FORMAT_S8N : SCE_GXM_ATTRIBUTE_FORMAT_S8;
	default: return norm ? SCE_GXM_ATTRIBUTE_FORMAT_U8N : SCE_GXM_ATTRIBUTE_FORMAT_U8;
	}
}

static SceGxmBlendFactor blend_factor(GLenum f) {
	switch (f) {
	case GL_ZERO: return SCE_GXM_BLEND_FACTOR_ZERO;
	case GL_SRC_COLOR: return SCE_GXM_BLEND_FACTOR_SRC_COLOR;
	case GL_ONE_MINUS_SRC_COLOR: return SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
	case GL_SRC_ALPHA: return SCE_GXM_BLEND_FACTOR_SRC_ALPHA;
	case GL_ONE_MINUS_SRC_ALPHA: return SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
	case GL_DST_COLOR: return SCE_GXM_BLEND_FACTOR_DST_COLOR;
	case GL_ONE_MINUS_DST_COLOR: return SCE_GXM_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
	case GL_DST_ALPHA: return SCE_GXM_BLEND_FACTOR_DST_ALPHA;
	case GL_ONE_MINUS_DST_ALPHA: return SCE_GXM_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
	default: return SCE_GXM_BLEND_FACTOR_ONE;
	}
}

static SceGxmFragmentProgram *frag_variant(Program *p, int blend, GLenum src, GLenum dst, unsigned mask) {
	const uint32_t key = blend ? 0x80000000u | (uint32_t)(src & 0xFFF) << 12 | (dst & 0xFFF) | mask << 24 : mask << 24;
	for (int i = 0; i < p->nfv; i++)
		if (p->fv[i].key == key)
			return p->fv[i].fp;
	SceGxmBlendInfo bi, *pbi = NULL;
	if (blend || mask != 0xF) {
		memset(&bi, 0, sizeof(bi));
		bi.colorMask = (mask & 1 ? SCE_GXM_COLOR_MASK_R : 0) | (mask & 2 ? SCE_GXM_COLOR_MASK_G : 0) |
		               (mask & 4 ? SCE_GXM_COLOR_MASK_B : 0) | (mask & 8 ? SCE_GXM_COLOR_MASK_A : 0);
		bi.colorFunc = bi.alphaFunc = SCE_GXM_BLEND_FUNC_ADD;
		bi.colorSrc = bi.alphaSrc = blend ? blend_factor(src) : SCE_GXM_BLEND_FACTOR_ONE;
		bi.colorDst = bi.alphaDst = blend ? blend_factor(dst) : SCE_GXM_BLEND_FACTOR_ZERO;
		pbi = &bi;
	}
	SceGxmFragmentProgram *fp = NULL;
	const int r = sceGxmShaderPatcherCreateFragmentProgram(patcher, p->f->id, SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4,
	                                                       SCE_GXM_MULTISAMPLE_NONE, pbi, p->v->prog, &fp);
	if (r < 0) {
		say("fragment program not made (0x%08X)", r);
		return NULL;
	}
	p->fv = realloc(p->fv, (p->nfv + 1) * sizeof(FragVariant));
	p->fv[p->nfv].key = key, p->fv[p->nfv++].fp = fp;
	return fp;
}

// The vertex program for the inputs as given: an input a stream
static int stream_lead[MAX_ATTRIBS]; // (each stream's first input: where its data starts)
static SceGxmVertexProgram *vert_variant(Program *p, int *nstreams) {
	uint32_t key[MAX_ATTRIBS * 2 + 1];
	int nk = 0, ns = 0, nstreams_out = 0;
	SceGxmVertexAttribute at[MAX_ATTRIBS];
	SceGxmVertexStream st[MAX_ATTRIBS];
	for (int i = 0; i < MAX_ATTRIBS; i++) {
		if (!(p->attr_mask >> i & 1))
			continue;
		const Attrib *a = &attribs[i];
		SceGxmAttributeFormat fmt = SCE_GXM_ATTRIBUTE_FORMAT_F32;
		int comps = p->attr_comps[i] > 0 ? p->attr_comps[i] : 4, stride = 0;
		if (a->on)
			fmt = attr_format(a->type, a->norm), comps = a->size, stride = a->stride;
		// (Measure's one-stream switch: inputs from one buffer with one stride read as one stream, at offsets)
		int sidx = -1;
		uint32_t off = 0;
		if (opt[SKYGL_OPT_ONE_STREAM] && a->on && a->buf)
			for (int k = 0; k < nstreams_out; k++) {
				const Attrib *b = &attribs[stream_lead[k]];
				if (b->on && b->buf == a->buf && b->stride == a->stride && (uintptr_t)a->ptr >= (uintptr_t)b->ptr &&
				    (uintptr_t)a->ptr - (uintptr_t)b->ptr < (uintptr_t)a->stride) {
					sidx = k, off = (uint32_t)((uintptr_t)a->ptr - (uintptr_t)b->ptr);
					break;
				}
			}
		if (sidx < 0) {
			sidx = nstreams_out++;
			stream_lead[sidx] = i;
			st[sidx].stride = stride, st[sidx].indexSource = SCE_GXM_INDEX_SOURCE_INDEX_16BIT;
		}
		at[ns].streamIndex = sidx, at[ns].offset = off, at[ns].format = fmt, at[ns].componentCount = comps;
		at[ns].regIndex = p->attr_reg[i];
		key[nk++] = (uint32_t)i | (uint32_t)fmt << 8 | (uint32_t)comps << 16 | (uint32_t)sidx << 24;
		key[nk++] = (uint32_t)stride | off << 16;
		ns++;
	}
	*nstreams = nstreams_out;
	const int nattr = ns;
	for (int v = 0; v < p->nvv; v++)
		if (p->vv[v].nkey == nk && !memcmp(p->vv[v].key, key, nk * sizeof(uint32_t)))
			return p->vv[v].vp;
	SceGxmVertexProgram *vp = NULL;
	const int r = sceGxmShaderPatcherCreateVertexProgram(patcher, p->v->id, at, nattr, st, nstreams_out, &vp);
	if (r < 0) {
		say("vertex program not made (0x%08X)", r);
		return NULL;
	}
	p->vv = realloc(p->vv, (p->nvv + 1) * sizeof(VertVariant));
	memcpy(p->vv[p->nvv].key, key, nk * sizeof(uint32_t));
	p->vv[p->nvv].nkey = nk, p->vv[p->nvv++].vp = vp;
	return vp;
}

// The careful start's checks on a draw: what the GPU will read lies inside what was given; resources the first time
// they're drawn written to the trail. A draw that fails is left out (and written down)
static int max_index(const void *idx, int count, int u32);
static int draw_checked(Program *p, GLenum mode, int count, const void *indices, GLenum itype, int first,
                        const void *gpu_idx, int u32, int vmax) {
	const int isz = u32 ? 4 : 2;
	Buf *eb = (indices || itype) ? name_get(&bufs, bound_element) : NULL;
	if (eb && eb->mem.p) {
		if (bound_element < 8192 && !buf_seen[bound_element] && (buf_seen[bound_element] = 1))
			trail("  first drawn: index buffer %u, %u bytes at %p", (unsigned)bound_element, (unsigned)eb->size, eb->mem.p);
		if ((uintptr_t)indices + (uint32_t)count * isz > eb->size) {
			trail("  BAD draw left out: %d indices from byte %u of index buffer %u (%u bytes), program %u", count,
			      (unsigned)(uintptr_t)indices, (unsigned)bound_element, (unsigned)eb->size, (unsigned)cur_prog_id);
			return 0;
		}
	}
	if (vmax < 0) // (the highest vertex the indices reach)
		vmax = max_index(gpu_idx, count, u32);
	for (int i = 0; i < MAX_ATTRIBS; i++) {
		if (!(p->attr_mask >> i & 1) || !attribs[i].on || !attribs[i].buf)
			continue;
		const Attrib *a = &attribs[i];
		Buf *b = name_get(&bufs, a->buf);
		if (!b)
			continue;
		if (a->buf < 8192 && !buf_seen[a->buf] && (buf_seen[a->buf] = 1))
			trail("  first drawn: vertex buffer %u, %u bytes at %p", (unsigned)a->buf, (unsigned)b->size, b->mem.p);
		const int tsize = a->type == GL_FLOAT ? 4 : a->type == GL_SHORT || a->type == GL_UNSIGNED_SHORT ? 2 : 1;
		const uint32_t need = (uint32_t)(uintptr_t)a->ptr + (uint32_t)vmax * a->stride + a->size * tsize;
		if (need > b->size) {
			trail("  BAD draw left out: vertex %d (input %d, stride %d, from byte %u) past the end of buffer %u (%u bytes), "
			      "program %u, %d indices%s", vmax, i, (int)a->stride, (unsigned)(uintptr_t)a->ptr, (unsigned)a->buf,
			      (unsigned)b->size, (unsigned)cur_prog_id, count, u32 ? " (32-bit)" : "");
			return 0;
		}
	}
	if (vmax > 65535 && !u32)
		trail("  odd: vertex %d with 16-bit indices", vmax);
	for (int k = 0; k < p->nsamp; k++) {
		const GLuint id = bound_tex[p->samp[k].unit];
		Tex *t = name_get(&texs, id);
		if (!t || !t->ready || id >= 8192 || tex_seen[id] || !(tex_seen[id] = 1))
			continue;
		trail("  first drawn: texture %u %dx%d format %08X %s, levels %d of %d, %u bytes at %p (heap end %p)", (unsigned)id,
		      t->w, t->h, (unsigned)t->fmt, t->swizzled ? "swizzled" : "linear", t->have, t->levels, (unsigned)t->mem.size,
		      t->mem.p, t->mem.heap ? t->mem.heap->base + t->mem.heap->size : NULL);
	}
	(void)mode, (void)first;
	return 1;
}

static SceGxmVertexProgram *set_vp;
static SceGxmFragmentProgram *set_fp;

static void apply_state(void) {
	const int fbo = cur_fb != 0;
	if (dirty & D_VIEWPORT) {
		const float xs = vp_w * 0.5f, xo = vp_x + xs;
		float ys = -(vp_h * 0.5f), yo = (fbo ? target_h() : DISPLAY_H) - vp_y + ys;
		if (fbo) // (targets upside down, as vitaGL's: their textures read the right way up)
			yo = target_h() - yo, ys = -ys;
		const float zs = (depth_far - depth_near) * 0.5f, zo = (depth_far + depth_near) * 0.5f;
		sceGxmSetViewport(ctx, xo, xs, yo, ys, zo, zs);
		sceGxmSetViewportEnable(ctx, SCE_GXM_VIEWPORT_ENABLED);
	}
	if (dirty & D_DEPTH) {
		static const SceGxmDepthFunc funcs[8] = {SCE_GXM_DEPTH_FUNC_NEVER, SCE_GXM_DEPTH_FUNC_LESS,
		                                         SCE_GXM_DEPTH_FUNC_EQUAL, SCE_GXM_DEPTH_FUNC_LESS_EQUAL,
		                                         SCE_GXM_DEPTH_FUNC_GREATER, SCE_GXM_DEPTH_FUNC_NOT_EQUAL,
		                                         SCE_GXM_DEPTH_FUNC_GREATER_EQUAL, SCE_GXM_DEPTH_FUNC_ALWAYS};
		const SceGxmDepthFunc f = depth_test ? funcs[(depth_func - GL_NEVER) & 7] : SCE_GXM_DEPTH_FUNC_ALWAYS;
		const SceGxmDepthWriteMode w = depth_test && depth_write ? SCE_GXM_DEPTH_WRITE_ENABLED : SCE_GXM_DEPTH_WRITE_DISABLED;
		sceGxmSetFrontDepthFunc(ctx, f);
		sceGxmSetFrontDepthWriteEnable(ctx, w);
		sceGxmSetBackDepthFunc(ctx, f);
		sceGxmSetBackDepthWriteEnable(ctx, w);
	}
	if (dirty & D_CULL) {
		SceGxmCullMode m = SCE_GXM_CULL_NONE;
		if (cull_on && cull_face != 0x0408 /* GL_FRONT_AND_BACK */) {
			const int cull_cw = (front_face == GL_CCW) == (cull_face == GL_BACK); // (in GL's terms)
			m = (cull_cw != fbo) ? SCE_GXM_CULL_CW : SCE_GXM_CULL_CCW;        // (targets: the sense turned over)
		}
		sceGxmSetCullMode(ctx, m);
	}
	if (dirty & D_PROGRAMS)
		set_vp = NULL, set_fp = NULL;
	dirty = 0;
}

// The highest vertex the indices reach (CPU-side vertices: how many to copy)
static int max_index(const void *idx, int count, int u32) {
	int m = 0;
	if (u32)
		for (int i = 0; i < count; i++)
			m = ((const uint32_t *)idx)[i] > (uint32_t)m ? (int)((const uint32_t *)idx)[i] : m;
	else
		for (int i = 0; i < count; i++)
			m = ((const uint16_t *)idx)[i] > m ? ((const uint16_t *)idx)[i] : m;
	return m;
}

static SceGxmPrimitiveType prim_type(GLenum mode) {
	switch (mode) {
	case GL_TRIANGLE_STRIP: return SCE_GXM_PRIMITIVE_TRIANGLE_STRIP;
	case GL_TRIANGLE_FAN: return SCE_GXM_PRIMITIVE_TRIANGLE_FAN;
	case GL_LINES: return SCE_GXM_PRIMITIVE_LINES;
	case GL_POINTS: return SCE_GXM_PRIMITIVE_POINTS;
	default: return SCE_GXM_PRIMITIVE_TRIANGLES;
	}
}

static void draw(GLenum mode, int count, const void *indices, GLenum itype, int first) {
	Program *p = cur_prog;
	if (!p || !p->linked || count <= 0 || !inited)
		return;
	// Whole triangles only: a list whose count isn't a multiple of 3 (a few of the game's object batches) faults the
	// Vita's GPU when 2 are left over (the card, Dec 16: frame 46, a 161-index batch); the extra can't be a triangle
	if (mode == GL_TRIANGLES && count % 3) {
		static int told;
		if (told++ < 8)
			say("a draw of %d indices: drawn as %d (whole triangles)", count, count - count % 3);
		static int cut_seen[64], ncut; // (each count written down once, not every frame)
		int seen = 0;
		for (int i = 0; i < ncut; i++)
			seen |= cut_seen[i] == count;
		if (!seen && ncut < 64) {
			cut_seen[ncut++] = count;
			trail("  draw of %d indices cut to %d (whole triangles)", count, count - count % 3);
		}
		count -= count % 3;
		if (!count)
			return;
	} else if ((mode == GL_TRIANGLE_STRIP || mode == GL_TRIANGLE_FAN) && count < 3)
		return;
	if (!begin_scene())
		return;
	apply_state();
	const int u32 = itype == GL_UNSIGNED_INT;
	// The indices: the element buffer's, the CPU's (copied), or 0, 1, 2 ...
	const void *gpu_idx;
	int vmax;
	if (indices || itype) {
		Buf *eb = name_get(&bufs, bound_element);
		const int isz = u32 ? 4 : 2;
		if (bound_element && (!eb || !eb->mem.p))
			return; // (an index buffer that got no memory: "indices" is an offset into it, not a place to read)
		if (eb && eb->mem.p) {
			gpu_idx = (const uint8_t *)eb->mem.p + (uintptr_t)indices;
			vmax = -1; // (worked out only if some vertices are the CPU's)
		} else {
			void *r = ring_get(count * isz);
			if (!r)
				return;
			memcpy(r, indices, count * isz);
			gpu_idx = r;
			vmax = max_index(indices, count, u32);
		}
	} else {
		if (first + count > 65536)
			return;
		gpu_idx = linear_idx + first;
		vmax = first + count - 1;
	}
	// The vertices: each input its stream
	int ns;
	SceGxmVertexProgram *vp = vert_variant(p, &ns);
	SceGxmFragmentProgram *fp = frag_variant(p, blend_on, blend_src, blend_dst, color_mask);
	if (!vp || !fp)
		return;
	const void *streams[MAX_ATTRIBS];
	int s = 0;
	for (int k = 0; k < ns; k++) {
		const Attrib *a = &attribs[stream_lead[k]];
		if (!a->on) {
			streams[s++] = zero_attr;
			continue;
		}
		if (a->buf) {
			Buf *b = name_get(&bufs, a->buf);
			if (!b || !b->mem.p)
				return;
			streams[s++] = (const uint8_t *)b->mem.p + (uintptr_t)a->ptr;
			continue;
		}
		if (vmax < 0) // (CPU-side vertices with indices in a buffer: read them to see how far they reach)
			vmax = max_index(gpu_idx, count, u32);
		const int tsize = a->type == GL_FLOAT ? 4 : a->type == GL_SHORT || a->type == GL_UNSIGNED_SHORT ? 2 : 1;
		const uint32_t bytes = (uint32_t)vmax * a->stride + a->size * tsize;
		void *r = ring_get(bytes);
		if (!r)
			return;
		memcpy(r, a->ptr, bytes);
		streams[s++] = r;
	}
	if (trail_on && !draw_checked(p, mode, count, indices, itype, first, gpu_idx, u32, vmax))
		return;
	if (vp != set_vp)
		sceGxmSetVertexProgram(ctx, vp), set_vp = vp;
	if (fp != set_fp)
		sceGxmSetFragmentProgram(ctx, fp), set_fp = fp;
	for (int i = 0; i < ns; i++)
		sceGxmSetVertexStream(ctx, i, streams[i]);
	if (p->vsize) {
		void *u;
		sceGxmReserveVertexDefaultUniformBuffer(ctx, &u);
		memcpy(u, p->vbuf, p->vsize);
	}
	if (p->fsize) {
		void *u;
		sceGxmReserveFragmentDefaultUniformBuffer(ctx, &u);
		memcpy(u, p->fbuf, p->fsize);
	}
	for (int k = 0; k < p->nsamp; k++) {
		Tex *t = name_get(&texs, bound_tex[p->samp[k].unit]);
		const SceGxmTexture *g = t && t->ready ? &t->gxm : &white_tex.gxm;
		SceGxmTexture alt;
		if ((opt[SKYGL_OPT_TEX_SMALLER] || opt[SKYGL_OPT_NO_MIP_BLEND]) && t && t->ready && t->have > 1) {
			alt = t->gxm; // (Measure's switches: a level smaller / no blend between levels)
			if (opt[SKYGL_OPT_TEX_SMALLER]) // (the bias: 31 none, 8 a level - as vitaGL's)
				((uint32_t *)&alt)[0] = (((uint32_t *)&alt)[0] & 0xF81FFFFFu) | (uint32_t)(31 + 8) << 21;
			if (opt[SKYGL_OPT_NO_MIP_BLEND])
				sceGxmTextureSetMipFilter(&alt, SCE_GXM_TEXTURE_MIP_FILTER_DISABLED);
			g = &alt;
		}
		sceGxmSetFragmentTexture(ctx, p->samp[k].reg, g);
	}
	if (trail_on) {
		scene_draws++;
		int seen = 0;
		for (int i = 0; i < scene_nprogs; i++)
			seen |= scene_progs[i] == cur_prog_id;
		if (!seen && scene_nprogs < 24)
			scene_progs[scene_nprogs++] = cur_prog_id;
		if (mode != GL_TRIANGLES)
			scene_noted("prim%X", (unsigned)mode);
		if (u32)
			scene_noted("u32");
		if (!(indices || itype))
			scene_noted("arrays");
		else if (vmax >= 0 && !(name_get(&bufs, bound_element)))
			scene_noted("cpu-idx");
		for (int i = 0; i < MAX_ATTRIBS; i++)
			if (p->attr_mask >> i & 1 && attribs[i].on && !attribs[i].buf)
				scene_noted("cpu-vtx");
		for (int k = 0; k < p->nsamp; k++) {
			Tex *t = name_get(&texs, bound_tex[p->samp[k].unit]);
			if (!t || !t->ready)
				scene_noted("tex-white");
			else
				scene_noted("tex%X%s%dm", (unsigned)t->fmt >> 24, t->swizzled ? "s" : "l", t->have);
		}
		if (blend_on)
			scene_noted("blend");
		if (count > 60000)
			scene_noted("big%d", count);
	}
	sceGxmDraw(ctx, prim_type(mode), u32 ? SCE_GXM_INDEX_FORMAT_U32 : SCE_GXM_INDEX_FORMAT_U16, gpu_idx, count);
	scene_drawn = 1;
	frame_draws++;
}

void glDrawArrays(GLenum mode, GLint first, GLsizei count) {
	draw(mode, count, NULL, 0, first);
}
void glDrawElements(GLenum mode, GLsizei count, GLenum type, const GLvoid *indices) {
	draw(mode, count, indices, type == GL_UNSIGNED_INT ? GL_UNSIGNED_INT : GL_UNSIGNED_SHORT, 0);
}

// --- Clearing: a quad over the whole target (the GPU keeps no clear colour; a scene's depth starts cleared) ---------------
// The quad's program: in the shader set like the game's (the vitaGL build compiles it too: main.c)
#include "../src/skygl_clear.h"
static GLuint clear_prog;
static GLint clear_color_loc, clear_depth_loc;
static float *clear_quad;

void glClear(GLbitfield mask) {
	if (!inited || !begin_scene())
		return;
	const int want_color = (mask & GL_COLOR_BUFFER_BIT) != 0;
	const int want_depth = (mask & GL_DEPTH_BUFFER_BIT) != 0 && (scene_drawn || clear_depth != 1.0f);
	if (!want_color && !want_depth)
		return; // (a scene's depth starts at 1: nothing to do)
	if (!clear_prog)
		return;
	// The quad drawn with the state it needs; the game's own put back after
	Program *keep_prog = cur_prog;
	const int keep_dt = depth_test, keep_dw = depth_write, keep_cull = cull_on, keep_blend = blend_on;
	const GLenum keep_df = depth_func;
	const unsigned keep_mask = color_mask;
	const GLint kx = vp_x, ky = vp_y, kw = vp_w, kh = vp_h;
	const float kn = depth_near, kf = depth_far;
	const Attrib keep_a0 = attribs[0];
	const GLuint keep_ab = bound_array;

	cur_prog = name_get(&programs, clear_prog);
	glUniform4f(clear_color_loc, clear_rgba[0], clear_rgba[1], clear_rgba[2], clear_rgba[3]);
	glUniform1f(clear_depth_loc, 0.0f); // (the depth through the viewport's z: offset the clear depth, no scale)
	depth_test = 1, depth_func = GL_ALWAYS, depth_write = want_depth, cull_on = 0, blend_on = 0;
	color_mask = want_color ? keep_mask : 0;
	vp_x = vp_y = 0, vp_w = target_w(), vp_h = target_h(), depth_near = depth_far = clear_depth;
	dirty |= D_VIEWPORT | D_DEPTH | D_CULL;
	bound_array = 0;
	attribs[0].on = 1;
	glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, clear_quad);
	attribs[0].buf = 0;
	if (color_mask || want_depth) {
		const int was_drawn = scene_drawn;
		draw(GL_TRIANGLE_FAN, 4, NULL, 0, 0);
		scene_drawn = was_drawn || want_color;
		frame_draws--;
	}
	cur_prog = keep_prog;
	depth_test = keep_dt, depth_write = keep_dw, cull_on = keep_cull, blend_on = keep_blend, depth_func = keep_df;
	color_mask = keep_mask;
	vp_x = kx, vp_y = ky, vp_w = kw, vp_h = kh, depth_near = kn, depth_far = kf;
	attribs[0] = keep_a0, bound_array = keep_ab;
	dirty |= D_VIEWPORT | D_DEPTH | D_CULL;
}

// --- Start, the frame's end ---------------------------------------------------------------------------------------------
void vglSetParamBufferSize(uint32_t size) {
	pb_size = size;
}
void vglSetShaderCachePath(const char *path) {
}
void vglSetupRuntimeShaderCompiler(shark_opt opt, int32_t fastmath, int32_t fastprecision, int32_t fastint) {
}
void vglWaitVblankStart(GLboolean enable) {
	vsync = enable;
}

GLboolean vglInitExtended(int legacy_pool_size, int width, int height, int ram_threshold, SceGxmMultisampleMode msaa) {
	snprintf(shader_path[0], sizeof(shader_path[0]), "%s", SHADERSET_APP_DIR);
	snprintf(shader_path[1], sizeof(shader_path[1]), "%s", SHADERSET_CARD_DIR);
	for (int m = 0; m < 3; m++)
		mat_identity(mstack[m][0]);
	if (msaa != SCE_GXM_MULTISAMPLE_NONE)
		say("2x MSAA asked for: not in the native build yet (drawn without)");

	SceGxmInitializeParams ip;
	memset(&ip, 0, sizeof(ip));
	ip.displayQueueMaxPendingCount = BUFFERS - 1;
	ip.displayQueueCallback = display_callback;
	ip.displayQueueCallbackDataSize = sizeof(DisplayData);
	ip.parameterBufferSize = pb_size;
	int r = sceGxmInitialize(&ip);
	if (r < 0) {
		say("sceGxmInitialize failed (0x%08X)", r);
		return GL_TRUE;
	}
	done_frame = sceGxmGetNotificationRegion();
	*done_frame = 0;

	// Main memory the GPU reads (and writes: depth), then video memory: the display, then the rest as one heap
	void *rbase = map_block(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, RAM_HEAP_SIZE, 1);
	if (rbase)
		heap_init(&ram, rbase, RAM_HEAP_SIZE);
	for (int i = 0; i < BUFFERS; i++) {
		disp_mem[i] = map_block(SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW,
		                        ALIGN(4 * DISPLAY_STRIDE * DISPLAY_H, 256 * 1024), 1);
		if (!disp_mem[i]) {
			say("no video memory for the display");
			return GL_TRUE;
		}
		memset(disp_mem[i], 0, 4 * DISPLAY_STRIDE * DISPLAY_H);
		sceGxmColorSurfaceInit(&disp_surf[i], SCE_GXM_COLOR_FORMAT_U8U8U8U8_ABGR, SCE_GXM_COLOR_SURFACE_LINEAR,
		                       SCE_GXM_COLOR_SURFACE_SCALE_NONE, SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT, DISPLAY_W,
		                       DISPLAY_H, DISPLAY_STRIDE, disp_mem[i]);
		sceGxmSyncObjectCreate(&disp_sync[i]);
	}
	for (uint32_t mb = 112; mb >= 8; mb--) { // (as much video memory as there is, less the system's share)
		const uint32_t size = (mb << 20) - CDRAM_KEEP;
		void *base = map_block(SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, ALIGN(size, 256 * 1024), 1);
		if (base) {
			heap_init(&cdram, base, ALIGN(size, 256 * 1024));
			break;
		}
	}
	say("video memory %u MB, main memory %u MB (parameter buffer %u MB)", (unsigned)(cdram.size >> 20),
	    (unsigned)(ram.size >> 20), (unsigned)(pb_size >> 20));

	unsigned off;
	SceGxmContextParams cp;
	memset(&cp, 0, sizeof(cp));
	Mem vdm, vring, fring;
	cp.hostMem = malloc(SCE_GXM_MINIMUM_CONTEXT_HOST_MEM_SIZE);
	cp.hostMemSize = SCE_GXM_MINIMUM_CONTEXT_HOST_MEM_SIZE;
	gpu_get(&vdm, SCE_GXM_DEFAULT_VDM_RING_BUFFER_SIZE, 4096, 0);
	gpu_get(&vring, 4u << 20, 4096, 0);  // (every draw's vertex uniforms)
	gpu_get(&fring, 1u << 20, 4096, 0);
	cp.vdmRingBufferMem = vdm.p, cp.vdmRingBufferMemSize = SCE_GXM_DEFAULT_VDM_RING_BUFFER_SIZE;
	cp.vertexRingBufferMem = vring.p, cp.vertexRingBufferMemSize = 4u << 20;
	cp.fragmentRingBufferMem = fring.p, cp.fragmentRingBufferMemSize = 1u << 20;
	cp.fragmentUsseRingBufferMem = usse_block(SCE_GXM_DEFAULT_FRAGMENT_USSE_RING_BUFFER_SIZE, &off, 1);
	cp.fragmentUsseRingBufferMemSize = SCE_GXM_DEFAULT_FRAGMENT_USSE_RING_BUFFER_SIZE;
	cp.fragmentUsseRingBufferOffset = off;
	r = sceGxmCreateContext(&cp, &ctx);
	if (r < 0) {
		say("sceGxmCreateContext failed (0x%08X)", r);
		return GL_TRUE;
	}

	SceGxmRenderTargetParams tp;
	memset(&tp, 0, sizeof(tp));
	tp.width = DISPLAY_W, tp.height = DISPLAY_H, tp.scenesPerFrame = 1;
	tp.multisampleMode = SCE_GXM_MULTISAMPLE_NONE, tp.driverMemBlock = -1;
	sceGxmCreateRenderTarget(&tp, &disp_rt);
	Mem dm;
	opt[SKYGL_OPT_DEPTH_VRAM] = 0; // (this one in main memory: Measure's "as before"; the screen's usual one made in video
	depth_surface(&disp_depth, &dm, DISPLAY_W, DISPLAY_H); // memory at the first scene)
	opt[SKYGL_OPT_DEPTH_VRAM] = 1;
	disp_depth_mem = dm.p;

	unsigned voff, foff;
	SceGxmShaderPatcherParams pp;
	memset(&pp, 0, sizeof(pp));
	Mem pbuf;
	gpu_get(&pbuf, 1u << 20, 4096, 0);
	pp.hostAllocCallback = patcher_host_alloc, pp.hostFreeCallback = patcher_host_free;
	pp.bufferMem = pbuf.p, pp.bufferMemSize = 1u << 20;
	pp.vertexUsseMem = usse_block(1u << 20, &voff, 0), pp.vertexUsseMemSize = 1u << 20, pp.vertexUsseOffset = voff;
	pp.fragmentUsseMem = usse_block(1u << 20, &foff, 1), pp.fragmentUsseMemSize = 1u << 20, pp.fragmentUsseOffset = foff;
	r = sceGxmShaderPatcherCreate(&pp, &patcher);
	if (r < 0) {
		say("sceGxmShaderPatcherCreate failed (0x%08X)", r);
		return GL_TRUE;
	}

	Mem m;
	gpu_get(&m, BUFFERS * RING_SIZE, 4096, 0);
	ring_mem = m.p;
	gpu_get(&m, 65536 * 2, 16, 0);
	linear_idx = m.p;
	for (int i = 0; i < 65536; i++)
		linear_idx[i] = (uint16_t)i;
	gpu_get(&m, 64, 16, 0);
	zero_attr = m.p;
	memset(zero_attr, 0, 64);
	gpu_get(&m, 8 * sizeof(float), 16, 0);
	clear_quad = m.p;
	static const float quad[8] = {-1, -1, 1, -1, 1, 1, -1, 1};
	memcpy(clear_quad, quad, sizeof(quad));
	gpu_get(&white_tex.mem, 64, 256, 0); // (a draw whose texture is missing reads white, as a 1 x 1 white would)
	memset(white_tex.mem.p, 255, 64);
	sceGxmTextureInitLinear(&white_tex.gxm, white_tex.mem.p, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, 1, 1, 0);
	white_tex.ready = 1;

	if (!ring_mem || !linear_idx || !zero_attr || !clear_quad) {
		say("no main memory for the GPU's rings");
		return GL_TRUE;
	}
	inited = 1;
	ring_frame();

	// The clear quad's program
	const char *const attr[1] = {"position"};
	const GLuint vs = glCreateShader(GL_CG_VERTEX_SHADER_EXT), fs = glCreateShader(GL_CG_FRAGMENT_SHADER_EXT);
	glShaderSource(vs, 1, &SKYGL_CLEAR_VS, NULL);
	glShaderSource(fs, 1, &SKYGL_CLEAR_FS, NULL);
	glCompileShader(vs);
	glCompileShader(fs);
	clear_prog = glCreateProgram();
	glAttachShader(clear_prog, vs);
	glAttachShader(clear_prog, fs);
	glBindAttribLocation(clear_prog, 0, attr[0]);
	glLinkProgram(clear_prog);
	Program *cp_ = name_get(&programs, clear_prog);
	if (!cp_ || !cp_->linked) {
		say("the clear program is missing: screens won't be cleared");
		clear_prog = 0;
	} else {
		clear_color_loc = glGetUniformLocation(clear_prog, "u_color");
		clear_depth_loc = glGetUniformLocation(clear_prog, "u_depth");
	}
	say("up: 960x544, %d display buffers", BUFFERS);
	{
		SceIoStat st;
		trail_on = sceIoGetstat(CAREFUL_ASK, &st) >= 0;
	}
	if (trail_on)
		sceIoRemove(TRAIL_PATH);
	trail("skygl up: video memory %u MB at %p, main memory %u MB at %p", (unsigned)(cdram.size >> 20), cdram.base,
	      (unsigned)(ram.size >> 20), ram.base);
	return GL_FALSE;
}

void vglSwapBuffers(GLboolean has_commondialog) {
	if (!inited)
		return;
	if (cur_fb) { // (the screen is what's shown: a frame that ends on a target still shows its screen)
		if (scene_open)
			end_scene(NULL);
		cur_fb = 0;
		dirty |= D_VIEWPORT | D_CULL;
	}
	begin_scene(); // (a frame that drew nothing on the screen still shows it)
	const SceGxmNotification note = {done_frame, frame_no};
	end_scene(&note);
	sceGxmPadHeartbeat(&disp_surf[back], disp_sync[back]);
	if (has_commondialog) {
		SceCommonDialogUpdateParam up;
		memset(&up, 0, sizeof(up));
		up.renderTarget.colorFormat = SCE_GXM_COLOR_FORMAT_U8U8U8U8_ABGR;
		up.renderTarget.surfaceType = SCE_GXM_COLOR_SURFACE_LINEAR;
		up.renderTarget.width = DISPLAY_W, up.renderTarget.height = DISPLAY_H;
		up.renderTarget.strideInPixels = DISPLAY_STRIDE;
		up.renderTarget.colorSurfaceData = disp_mem[back];
		up.renderTarget.depthSurfaceData = disp_depth_mem;
		up.displaySyncObject = disp_sync[back];
		sceCommonDialogUpdate(&up);
	}
	DisplayData d = {disp_mem[back]};
	sceGxmDisplayQueueAddEntry(disp_sync[front], disp_sync[back], &d);
	front = back, back = (back + 1) % BUFFERS;
	last_draws = frame_draws, last_scenes = frame_scenes;
	frame_draws = frame_scenes = 0;
	frame_no++;
	if (trail_on && frame_no > CAREFUL_FRAMES) {
		trail("%d frames drawn with no GPU fault: the careful start ends", CAREFUL_FRAMES);
		trail_on = 0;
	}
	ring_frame();
	late_sweep();
}

void glFinish(void) {
	if (!inited)
		return;
	if (scene_open)
		end_scene(NULL);
	sceGxmFinish(ctx);
}
void glFlush(void) {
}

void glReadPixels(GLint x, GLint y, GLsizei w, GLsizei h, GLenum format, GLenum type, GLvoid *data) {
	if (!inited || format != GL_RGBA || type != GL_UNSIGNED_BYTE)
		return;
	glFinish(); // (the target's pixels as drawn so far; its scene opens again - loading them - with the next draw)
	const uint8_t *src;
	int stride, th, flipped;
	if (cur_fb) {
		Fbo *f = name_get(&fbos, cur_fb);
		Tex *t = f ? name_get(&texs, f->tex) : NULL;
		if (!t)
			return;
		src = t->mem.p, stride = t->stride, th = t->h, flipped = 0;
	} else
		src = disp_mem[back], stride = DISPLAY_STRIDE * 4, th = DISPLAY_H, flipped = 1;
	for (int row = 0; row < h; row++) { // (GL's rows: the bottom first)
		const int gy = y + row, my = flipped ? th - 1 - gy : gy;
		if (my < 0 || my >= th)
			continue;
		memcpy((uint8_t *)data + (size_t)row * w * 4, src + (size_t)my * stride + x * 4, (size_t)w * 4);
	}
}

size_t vglMemFree(vglMemType type) {
	return type == VGL_MEM_VRAM ? cdram.size - cdram.used : type == VGL_MEM_RAM ? ram.size - ram.used : 0;
}
size_t vglMemTotal(vglMemType type) {
	return type == VGL_MEM_VRAM ? cdram.size : type == VGL_MEM_RAM ? ram.size : 0;
}
void vglSpillStats(uint32_t *out) {
	memset(out, 0, 5 * sizeof(uint32_t));
}

void skygl_option(int which, int on) {
	if (which >= 0 && which < SKYGL_OPT_COUNT)
		opt[which] = on;
}
void skygl_memory_note(char *out, int size) {
	snprintf(out, size, "video memory %u of %u MB used, main memory %u of %u MB used; texture bias read %u",
	         (unsigned)(cdram.used >> 20), (unsigned)(cdram.size >> 20), (unsigned)(ram.used >> 20),
	         (unsigned)(ram.size >> 20), (unsigned)((((const uint32_t *)&white_tex.gxm)[0] >> 21) & 0x3F));
}

void skygl_stats(SkyglStats *out) {
	out->draws = last_draws, out->scenes = last_scenes, out->missing_programs = missing_count;
	out->ring_used = ring_peak, out->ring_size = RING_SIZE;
}
unsigned skygl_missing_shaders(void) {
	return missing_count;
}
