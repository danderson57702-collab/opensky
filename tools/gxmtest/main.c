// OpenSKY native renderer test: the world the game had loaded round Riften (dumped by the autotest "drawlist" at a
// few spots, merged by tools/gxmtest_prep.py) drawn with our own sceGxm calls - no vitaGL - with the game's own
// programs (the lean object pair, the land's, the sky's: compiled through vitaGL by the game, as a straight compile
// fails), the game's atmosphere and sky values, and the game's rules for what's drawn (detail levels by distance,
// Skyrim's distant blocks past the loaded cells, the land's three levels). You walk it; the frame times go to
// ux0:data/opensky_gxmtest/log.txt every 5 seconds.
//
// Controls: left stick move, right stick look, hold Cross to run, L1 / R1 down / up, Triangle: flying (the start:
// the walkways aren't solid here) / walking on the ground, Select: frames capped at 60 / uncapped (the GPU's own pace: the default), Start: a timed run here.
//
// Not drawn (as the game draws them): people, water, grass, effects, the far skyline, the hand-over dither.
#include <psp2/ctrl.h>
#include <psp2/display.h>
#include <psp2/gxm.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/power.h>
#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int _newlib_heap_size_user = 32 * 1024 * 1024;

#define DIR "ux0:data/opensky_gxmtest/"
#define W 960
#define H 544
#define STRIDE 960
#define BUFFERS 3
#define PB_SIZE (16 * 1024 * 1024)
#define CELL_M (4096.0f / 70.0f)
#define GRID 33
#define ALIGN(x, a) (((x) + ((a) - 1)) & ~((a) - 1))
#define D2R ((float)M_PI / 180.0f)

// --- Log ------------------------------------------------------------------------------------------------
static SceUID log_fd = -1;
static void say(const char *fmt, ...) {
	char line[512];
	va_list ap;
	va_start(ap, fmt);
	int n = vsnprintf(line, sizeof(line) - 2, fmt, ap);
	va_end(ap);
	if (n < 0)
		return;
	if (n > (int)sizeof(line) - 2)
		n = sizeof(line) - 2;
	line[n++] = '\n';
	sceClibPrintf("%.*s", n, line);
	if (log_fd >= 0)
		sceIoWrite(log_fd, line, n);
}
static void fail(const char *what, int err) {
	say("FAILED: %s (0x%08X)", what, err);
	if (log_fd >= 0)
		sceIoClose(log_fd);
	sceKernelDelayThread(3 * 1000 * 1000);
	sceKernelExitProcess(0);
}

// --- GPU memory -----------------------------------------------------------------------------------------
static void *gpu_try(SceKernelMemBlockType type, unsigned size, SceGxmMemoryAttribFlags attr) {
	size = ALIGN(size, type == SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW ? 256 * 1024 : 4 * 1024);
	SceUID uid = sceKernelAllocMemBlock("gxmtest", type, size, NULL);
	if (uid < 0)
		return NULL;
	void *base;
	sceKernelGetMemBlockBase(uid, &base);
	if (sceGxmMapMemory(base, size, attr) < 0) {
		sceKernelFreeMemBlock(uid);
		return NULL;
	}
	return base;
}
static void *gpu_alloc(SceKernelMemBlockType type, unsigned size, SceGxmMemoryAttribFlags attr) {
	void *p = gpu_try(type, size, attr);
	if (!p)
		fail("GPU memory", (int)size);
	return p;
}
static void *usse_alloc(unsigned size, unsigned *offset, int fragment) {
	size = ALIGN(size, 4096);
	SceUID uid = sceKernelAllocMemBlock("gxmtest usse", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, size, NULL);
	if (uid < 0)
		fail("usse alloc", uid);
	void *base;
	sceKernelGetMemBlockBase(uid, &base);
	int r = fragment ? sceGxmMapFragmentUsseMemory(base, size, offset) : sceGxmMapVertexUsseMemory(base, size, offset);
	if (r < 0)
		fail("usse map", r);
	return base;
}
static void *patcher_alloc(void *user, unsigned size) {
	return malloc(size);
}
static void patcher_free(void *user, void *mem) {
	free(mem);
}

// --- Display --------------------------------------------------------------------------------------------
typedef struct {
	void *address;
} DisplayData;
static volatile int vsync;
static void display_callback(const void *data) {
	const DisplayData *d = data;
	SceDisplayFrameBuf fb = {sizeof(fb), d->address, STRIDE, SCE_DISPLAY_PIXELFORMAT_A8B8G8R8, W, H};
	sceDisplaySetFrameBuf(&fb, SCE_DISPLAY_SETBUF_NEXTFRAME);
	if (vsync)
		sceDisplayWaitVblankStart();
}

// --- The data (tools/gxmtest_prep.py) -------------------------------------------------------------------
typedef struct { // engine/src/objects.c DumpHead
	uint32_t tag, size;
	float cam[3], yaw, pitch, fov_y, aspect, near_m, far_m, fog_end;
	float wvp[16];
	float atmo[32];
	float zenith[4], sun[4], moon[4], stars, view_limit, lod_far_m, fine_units;
	float full_fade[2], mid_fade[2], far_fade[2];
	int32_t detail_radius, large_radius, huge_ring, lod_rings, tex_cap;
	int32_t terrain[3];
	char world[32];
} Head;
typedef struct {
	uint32_t off, size;
	uint16_t w, h;
	uint8_t fmt, mips, clamp, pad;
} TexRec;
typedef struct {
	uint32_t tex;
	uint8_t kind, two_sided, flow, group, level, lod, p0, p1;
	int32_t cx, cy;
	float lo[3], hi[3], pos[4], uv[3];
	uint32_t voff, vcount, ioff, icount, pad[2];
} ObjRec;
typedef struct {
	int32_t cx, cy;
	float water, ymin, ymax;
	uint32_t tex, voff[3], pad[3];
} LandRec;
enum { G_DETAIL, G_LARGE, G_HUGE };
enum { L_FULL, L_MID, L_FAR };

static Head head;
static TexRec *texs;
static ObjRec *objs;
static LandRec *land;
static SceGxmTexture *gtex;
static unsigned ntex, nobj, nland, total_tris;
static uint32_t lists[6], detail_tex;
static uint8_t *tex_mem, *geo_mem; // (the textures; the geometry - in one block when all of it fits in video memory)
static uint32_t geo_at;           // (where the geometry starts in the file's data)
static uint8_t *at(uint32_t off) {
	return off < geo_at ? tex_mem + off : geo_mem + (off - geo_at);
}
static float *heights; // (per land cell: its 33 x 33 heights, row 0 south - for walking on the ground)
static int land_x0, land_y0, land_w, land_h;
static int16_t *land_at; // (land_w x land_h: the cell's index, -1 none)

static void load(void) {
	SceUID fd = sceIoOpen(DIR "riften.gxt", SCE_O_RDONLY, 0);
	if (fd < 0)
		fail("open " DIR "riften.gxt", fd);
	uint8_t top[512];
	sceIoRead(fd, top, sizeof(top));
	uint32_t *u = (uint32_t *)top;
	if (memcmp(top, "OGXT", 4) || u[1] != 2)
		fail("not an OGXT version 2 file (run tools/gxmtest_prep.py)", u[1]);
	ntex = u[2], nobj = u[3], nland = u[4];
	const uint32_t data_off = u[5], data_size = u[6];
	memcpy(&head, top + 32, sizeof(head));
	memcpy(lists, top + 448, 24);
	memcpy(&detail_tex, top + 472, 4);
	texs = malloc(ntex * sizeof(TexRec));
	objs = malloc(nobj * sizeof(ObjRec));
	land = malloc(nland * sizeof(LandRec));
	sceIoRead(fd, texs, ntex * sizeof(TexRec));
	sceIoRead(fd, objs, nobj * sizeof(ObjRec));
	sceIoRead(fd, land, nland * sizeof(LandRec));
	// All of it in the fast video memory if it fits; else the textures there (the GPU's reads of them cost most) and the
	// geometry in main memory
	geo_at = u[7];
	const char *where = "all in video memory (CDRAM)";
	tex_mem = gpu_try(SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, data_size, SCE_GXM_MEMORY_ATTRIB_READ);
	if (tex_mem)
		geo_mem = tex_mem + geo_at;
	else {
		where = "textures in video memory (CDRAM), geometry in main memory (all of it didn't fit)";
		tex_mem = gpu_try(SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, geo_at, SCE_GXM_MEMORY_ATTRIB_READ);
		if (!tex_mem)
			where = "all in main memory (the textures didn't fit in CDRAM either)",
			tex_mem = gpu_alloc(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, geo_at, SCE_GXM_MEMORY_ATTRIB_READ);
		geo_mem = gpu_alloc(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, data_size - geo_at, SCE_GXM_MEMORY_ATTRIB_READ);
	}
	sceIoLseek(fd, data_off, SCE_SEEK_SET);
	const SceUInt64 t0 = sceKernelGetProcessTimeWide();
	for (unsigned done = 0; done < data_size;) {
		unsigned piece = data_size - done > 4 * 1024 * 1024 ? 4 * 1024 * 1024 : data_size - done;
		if (done < geo_at && done + piece > geo_at)
			piece = geo_at - done; // (no read across the two blocks)
		const int r = sceIoRead(fd, at(done), piece);
		if (r <= 0)
			fail("read", r);
		done += r;
	}
	sceIoClose(fd);
	say("data: %u textures (%.1f MB), %u object batches, %u land cells: %.1f MB in all, %s, read in %.1f s", ntex,
	    geo_at / 1048576.0, nobj, nland, data_size / 1048576.0, where, (sceKernelGetProcessTimeWide() - t0) / 1e6);
	gtex = calloc(ntex, sizeof(SceGxmTexture));
	for (unsigned i = 0; i < ntex; i++) {
		const TexRec *t = &texs[i];
		int r = sceGxmTextureInitSwizzled(&gtex[i], at(t->off),
		                                  t->fmt == 1 ? SCE_GXM_TEXTURE_FORMAT_UBC1_ABGR : SCE_GXM_TEXTURE_FORMAT_UBC3_ABGR,
		                                  t->w, t->h, t->mips > 1 ? t->mips - 1 : 0);
		if (r < 0)
			fail("sceGxmTextureInitSwizzled", r);
		sceGxmTextureSetMinFilter(&gtex[i], SCE_GXM_TEXTURE_FILTER_LINEAR);
		sceGxmTextureSetMagFilter(&gtex[i], SCE_GXM_TEXTURE_FILTER_LINEAR);
		sceGxmTextureSetMipFilter(&gtex[i], SCE_GXM_TEXTURE_MIP_FILTER_ENABLED);
		const SceGxmTextureAddrMode a = t->clamp ? SCE_GXM_TEXTURE_ADDR_CLAMP : SCE_GXM_TEXTURE_ADDR_REPEAT;
		sceGxmTextureSetUAddrMode(&gtex[i], a);
		sceGxmTextureSetVAddrMode(&gtex[i], a);
	}
	for (unsigned i = 0; i < nobj; i++)
		total_tris += objs[i].icount / 3;
	// The ground's heights, and a map from cell to land record
	int x1 = -100000, y1 = -100000;
	land_x0 = land_y0 = 100000;
	for (unsigned i = 0; i < nland; i++) {
		land_x0 = land[i].cx < land_x0 ? land[i].cx : land_x0, land_y0 = land[i].cy < land_y0 ? land[i].cy : land_y0;
		x1 = land[i].cx > x1 ? land[i].cx : x1, y1 = land[i].cy > y1 ? land[i].cy : y1;
	}
	land_w = nland ? x1 - land_x0 + 1 : 0, land_h = nland ? y1 - land_y0 + 1 : 0;
	land_at = malloc(land_w * land_h * sizeof(int16_t) + 2);
	for (int i = 0; i < land_w * land_h; i++)
		land_at[i] = -1;
	heights = malloc(nland * GRID * GRID * sizeof(float) + 4);
	for (unsigned i = 0; i < nland; i++) {
		land_at[(land[i].cy - land_y0) * land_w + land[i].cx - land_x0] = i;
		const uint8_t *v = at(land[i].voff[0]);
		for (int k = 0; k < GRID * GRID; k++)
			memcpy(&heights[i * GRID * GRID + k], v + k * 32 + 4, 4);
	}
	say("%s: %u triangles of objects in all (every detail level); land cells %d..%d, %d..%d", head.world, total_tris,
	    land_x0, x1, land_y0, y1);
}

// The ground's height at (x, z) (terrain.c terrain_height_at's triangles: the diagonal v00-v11), or NAN
static float ground_at(float x, float z) {
	const int cx = (int)floorf(x / CELL_M), cy = (int)floorf(-z / CELL_M);
	if (cx < land_x0 || cy < land_y0 || cx >= land_x0 + land_w || cy >= land_y0 + land_h)
		return NAN;
	const int i = land_at[(cy - land_y0) * land_w + cx - land_x0];
	if (i < 0)
		return NAN;
	const float sp = CELL_M / (GRID - 1), fx = (x - cx * CELL_M) / sp, fz = (-cy * CELL_M - z) / sp;
	int gi = (int)fx, gj = (int)fz;
	gi = gi < 0 ? 0 : gi > GRID - 2 ? GRID - 2 : gi, gj = gj < 0 ? 0 : gj > GRID - 2 ? GRID - 2 : gj;
	const float u = fx - gi, v = fz - gj;
	const float *h = &heights[i * GRID * GRID];
	const float h00 = h[gj * GRID + gi], h10 = h[gj * GRID + gi + 1], h01 = h[(gj + 1) * GRID + gi],
	            h11 = h[(gj + 1) * GRID + gi + 1];
	return u >= v ? h00 + (h10 - h00) * u + (h11 - h10) * v : h00 + (h11 - h01) * u + (h01 - h00) * v;
}

// --- The renderer -----------------------------------------------------------------------------------------
static SceGxmContext *ctx;
static SceGxmRenderTarget *rt;
static void *fb[BUFFERS];
static SceGxmSyncObject *fb_sync[BUFFERS];
static SceGxmColorSurface surf[BUFFERS];
static SceGxmDepthStencilSurface depth;
static SceGxmShaderPatcher *patcher;
static unsigned back, front;
static float *sky_verts; // (BUFFERS x 4 corners x 5 floats: this frame's corners, in GPU-visible memory)
static uint16_t *sky_idx;

static void init_gxm(void) {
	SceGxmInitializeParams ip;
	memset(&ip, 0, sizeof(ip));
	ip.displayQueueMaxPendingCount = BUFFERS - 1;
	ip.displayQueueCallback = display_callback;
	ip.displayQueueCallbackDataSize = sizeof(DisplayData);
	ip.parameterBufferSize = PB_SIZE;
	int r = sceGxmInitialize(&ip);
	if (r < 0)
		fail("sceGxmInitialize", r);

	unsigned off;
	SceGxmContextParams cp;
	memset(&cp, 0, sizeof(cp));
	cp.hostMem = malloc(SCE_GXM_MINIMUM_CONTEXT_HOST_MEM_SIZE);
	cp.hostMemSize = SCE_GXM_MINIMUM_CONTEXT_HOST_MEM_SIZE;
	cp.vdmRingBufferMem = gpu_alloc(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, SCE_GXM_DEFAULT_VDM_RING_BUFFER_SIZE,
	                                SCE_GXM_MEMORY_ATTRIB_READ);
	cp.vdmRingBufferMemSize = SCE_GXM_DEFAULT_VDM_RING_BUFFER_SIZE;
	cp.vertexRingBufferMem = gpu_alloc(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, 4 * 1024 * 1024, SCE_GXM_MEMORY_ATTRIB_READ);
	cp.vertexRingBufferMemSize = 4 * 1024 * 1024; // (OpenSK's size: every draw's uniforms go through it)
	cp.fragmentRingBufferMem = gpu_alloc(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, 1024 * 1024, SCE_GXM_MEMORY_ATTRIB_READ);
	cp.fragmentRingBufferMemSize = 1024 * 1024;
	cp.fragmentUsseRingBufferMem = usse_alloc(SCE_GXM_DEFAULT_FRAGMENT_USSE_RING_BUFFER_SIZE, &off, 1);
	cp.fragmentUsseRingBufferMemSize = SCE_GXM_DEFAULT_FRAGMENT_USSE_RING_BUFFER_SIZE;
	cp.fragmentUsseRingBufferOffset = off;
	r = sceGxmCreateContext(&cp, &ctx);
	if (r < 0)
		fail("sceGxmCreateContext", r);

	SceGxmRenderTargetParams tp;
	memset(&tp, 0, sizeof(tp));
	tp.width = W, tp.height = H, tp.scenesPerFrame = 1, tp.multisampleMode = SCE_GXM_MULTISAMPLE_NONE;
	tp.driverMemBlock = -1;
	r = sceGxmCreateRenderTarget(&tp, &rt);
	if (r < 0)
		fail("sceGxmCreateRenderTarget", r);
	for (int i = 0; i < BUFFERS; i++) {
		fb[i] = gpu_alloc(SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, ALIGN(4 * STRIDE * H, 1024 * 1024), SCE_GXM_MEMORY_ATTRIB_RW);
		memset(fb[i], 0, 4 * STRIDE * H);
		sceGxmColorSurfaceInit(&surf[i], SCE_GXM_COLOR_FORMAT_A8B8G8R8, SCE_GXM_COLOR_SURFACE_LINEAR,
		                       SCE_GXM_COLOR_SURFACE_SCALE_NONE, SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT, W, H, STRIDE, fb[i]);
		sceGxmSyncObjectCreate(&fb_sync[i]);
	}
	const unsigned aw = ALIGN(W, SCE_GXM_TILE_SIZEX), ah = ALIGN(H, SCE_GXM_TILE_SIZEY);
	void *dmem = gpu_alloc(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, 4 * aw * ah, SCE_GXM_MEMORY_ATTRIB_RW);
	sceGxmDepthStencilSurfaceInit(&depth, SCE_GXM_DEPTH_STENCIL_FORMAT_S8D24, SCE_GXM_DEPTH_STENCIL_SURFACE_TILED, aw, dmem,
	                              NULL);
	sceGxmDepthStencilSurfaceSetBackgroundDepth(&depth, 1.0f); // (cleared for free; never loaded or stored)

	unsigned voff, foff;
	SceGxmShaderPatcherParams pp;
	memset(&pp, 0, sizeof(pp));
	pp.hostAllocCallback = patcher_alloc, pp.hostFreeCallback = patcher_free;
	pp.bufferMem = gpu_alloc(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, 64 * 1024, SCE_GXM_MEMORY_ATTRIB_READ);
	pp.bufferMemSize = 64 * 1024;
	pp.vertexUsseMem = usse_alloc(64 * 1024, &voff, 0);
	pp.vertexUsseMemSize = 64 * 1024, pp.vertexUsseOffset = voff;
	pp.fragmentUsseMem = usse_alloc(64 * 1024, &foff, 1);
	pp.fragmentUsseMemSize = 64 * 1024, pp.fragmentUsseOffset = foff;
	r = sceGxmShaderPatcherCreate(&pp, &patcher);
	if (r < 0)
		fail("sceGxmShaderPatcherCreate", r);

	sky_verts = gpu_alloc(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, 4096, SCE_GXM_MEMORY_ATTRIB_READ);
	sky_idx = (uint16_t *)(sky_verts + BUFFERS * 20);
	static const uint16_t quad[6] = {0, 1, 2, 0, 2, 3};
	memcpy(sky_idx, quad, sizeof(quad));
}

// --- Programs: the game's, as it compiled them -------------------------------------------------------------
typedef struct {
	const SceGxmProgram *vg, *fg;
	SceGxmVertexProgram *vp;
	SceGxmFragmentProgram *fp;
	unsigned vbytes, fbytes;          // (their default uniform buffers' sizes)
	uint8_t vshared[1024], fshared[512]; // (this frame's uniforms: copied whole into each draw's buffers)
	const SceGxmProgramParameter *u_pos, *u_uv;
	int unit[2]; // (texture units: objects' u_tex; the land's u_color, u_detail)
} Prog;

static const SceGxmProgram *load_gxp(const char *name, char kind) {
	char path[128];
	snprintf(path, sizeof(path), DIR "%s_%c.gxp", name, kind);
	SceUID fd = sceIoOpen(path, SCE_O_RDONLY, 0);
	if (fd < 0)
		fail(path, fd);
	const int size = (int)sceIoLseek(fd, 0, SCE_SEEK_END);
	sceIoLseek(fd, 0, SCE_SEEK_SET);
	SceGxmProgram *p = malloc(size);
	sceIoRead(fd, p, size);
	sceIoClose(fd);
	if (sceGxmProgramCheck(p) < 0)
		fail(path, 0);
	return p;
}

static int resource(const SceGxmProgram *p, const char *name) {
	const SceGxmProgramParameter *a = sceGxmProgramFindParameterByName(p, name);
	return a ? (int)sceGxmProgramParameterGetResourceIndex(a) : -1;
}

static void make_prog(Prog *pr, const char *name, const SceGxmVertexAttribute *attr, const char *const *attr_names,
                      int nattr, unsigned stride, const char *tex0, const char *tex1) {
	pr->vg = load_gxp(name, 'v'), pr->fg = load_gxp(name, 'f');
	SceGxmShaderPatcherId vid, fid;
	sceGxmShaderPatcherRegisterProgram(patcher, pr->vg, &vid);
	sceGxmShaderPatcherRegisterProgram(patcher, pr->fg, &fid);
	SceGxmVertexAttribute at[4];
	for (int i = 0; i < nattr; i++) {
		at[i] = attr[i];
		const int r = resource(pr->vg, attr_names[i]);
		if (r < 0)
			fail(attr_names[i], 0);
		at[i].regIndex = r;
	}
	SceGxmVertexStream st = {stride, SCE_GXM_INDEX_SOURCE_INDEX_16BIT};
	int r = sceGxmShaderPatcherCreateVertexProgram(patcher, vid, at, nattr, &st, 1, &pr->vp);
	if (r < 0)
		fail(name, r);
	r = sceGxmShaderPatcherCreateFragmentProgram(patcher, fid, SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4,
	                                             SCE_GXM_MULTISAMPLE_NONE, NULL, pr->vg, &pr->fp);
	if (r < 0)
		fail(name, r);
	pr->vbytes = sceGxmProgramGetDefaultUniformBufferSize(pr->vg);
	pr->fbytes = sceGxmProgramGetDefaultUniformBufferSize(pr->fg);
	if (pr->vbytes > sizeof(pr->vshared) || pr->fbytes > sizeof(pr->fshared))
		fail("uniforms larger than expected", pr->vbytes);
	pr->u_pos = sceGxmProgramFindParameterByName(pr->vg, "u_pos");
	pr->u_uv = sceGxmProgramFindParameterByName(pr->vg, "u_uv");
	pr->unit[0] = tex0 ? resource(pr->fg, tex0) : -1;
	pr->unit[1] = tex1 ? resource(pr->fg, tex1) : -1;
	say("program %s: %u B of vertex uniforms, %u B of fragment uniforms", name, pr->vbytes, pr->fbytes);
}

// A uniform for the frame, wherever the program has it (vertex or fragment side)
static void shared_set(Prog *pr, const char *name, const float *v, int n) {
	const SceGxmProgramParameter *a = sceGxmProgramFindParameterByName(pr->vg, name);
	if (a)
		sceGxmSetUniformDataF(pr->vshared, a, 0, n, v);
	a = sceGxmProgramFindParameterByName(pr->fg, name);
	if (a)
		sceGxmSetUniformDataF(pr->fshared, a, 0, n, v);
}

static Prog p_solid, p_cut, p_land, p_sky;

static void init_programs(void) {
	static const char *const obj_names[3] = {"position", "texcoord", "color"};
	const SceGxmVertexAttribute obj[3] = {{0, 0, SCE_GXM_ATTRIBUTE_FORMAT_S16, 4, 0},
	                                      {0, 8, SCE_GXM_ATTRIBUTE_FORMAT_S16N, 2, 0},
	                                      {0, 12, SCE_GXM_ATTRIBUTE_FORMAT_U8N, 4, 0}};
	make_prog(&p_solid, "objects_solid", obj, obj_names, 3, 16, "u_tex", NULL);
	make_prog(&p_cut, "objects_cut", obj, obj_names, 3, 16, "u_tex", NULL);
	static const char *const land_names[4] = {"position", "uv0", "uv1", "color"};
	const SceGxmVertexAttribute la[4] = {{0, 0, SCE_GXM_ATTRIBUTE_FORMAT_F32, 3, 0},
	                                     {0, 12, SCE_GXM_ATTRIBUTE_FORMAT_F32, 2, 0},
	                                     {0, 20, SCE_GXM_ATTRIBUTE_FORMAT_F32, 2, 0},
	                                     {0, 28, SCE_GXM_ATTRIBUTE_FORMAT_U8N, 4, 0}};
	make_prog(&p_land, "terrain", la, land_names, 4, 32, "u_color", "u_detail");
	static const char *const sky_names[2] = {"position", "dir"};
	const SceGxmVertexAttribute sa[2] = {{0, 0, SCE_GXM_ATTRIBUTE_FORMAT_F32, 2, 0},
	                                     {0, 8, SCE_GXM_ATTRIBUTE_FORMAT_F32, 3, 0}};
	make_prog(&p_sky, "sky", sa, sky_names, 2, 20, NULL, NULL);
}

// This frame's shared uniforms: the camera's matrix, the atmosphere (the game's values, the camera's position now)
static void frame_uniforms(const float wvp[16], const float cam[3]) {
	Prog *all[4] = {&p_solid, &p_cut, &p_land, &p_sky};
	const float *a = head.atmo; // (AtmoValues: cam 0, fog 3, edge 7, haze 9, sun_dir 12, sun_glow 15, light_tint 19,
	                            //  torch 22, torch_color 26)
	for (int i = 0; i < 4; i++) {
		Prog *p = all[i];
		shared_set(p, "u_wvp", wvp, 16);
		shared_set(p, "u_cam", cam, 3);
		shared_set(p, "u_fog", a + 3, 4);
		shared_set(p, "u_edge", a + 7, 2);
		shared_set(p, "u_haze", a + 9, 3);
		shared_set(p, "u_sunDir", a + 12, 3);
		shared_set(p, "u_sunGlow", a + 15, 4);
		shared_set(p, "u_lightTint", a + 19, 3);
		shared_set(p, "u_torch", a + 22, 4);
		shared_set(p, "u_torchColor", a + 26, 3);
	}
	shared_set(&p_sky, "u_zenith", head.zenith, 3);
	shared_set(&p_sky, "u_sun", head.sun, 4);
	shared_set(&p_sky, "u_moon", head.moon, 4);
	shared_set(&p_sky, "u_stars", &head.stars, 1);
}

static Prog *bound;
static void use(Prog *p) {
	if (bound == p)
		return;
	bound = p;
	sceGxmSetVertexProgram(ctx, p->vp);
	sceGxmSetFragmentProgram(ctx, p->fp);
}
// Each draw's uniform buffers: the frame's copied whole; the caller's own values after
static void *draw_uniforms(Prog *p) {
	void *v = NULL, *f = NULL;
	if (p->vbytes) {
		sceGxmReserveVertexDefaultUniformBuffer(ctx, &v);
		memcpy(v, p->vshared, p->vbytes);
	}
	if (p->fbytes) {
		sceGxmReserveFragmentDefaultUniformBuffer(ctx, &f);
		memcpy(f, p->fshared, p->fbytes);
	}
	return v;
}

// --- Camera -------------------------------------------------------------------------------------------------
// Column-major as OpenGL's: P * Rx(-pitch) * Ry(yaw) * T(-cam), as the game builds it (gluPerspective, glRotatef...)
static void mat_mul(float out[16], const float a[16], const float b[16]) {
	float r[16];
	for (int c = 0; c < 4; c++)
		for (int k = 0; k < 4; k++)
			r[c * 4 + k] = a[k] * b[c * 4] + a[4 + k] * b[c * 4 + 1] + a[8 + k] * b[c * 4 + 2] + a[12 + k] * b[c * 4 + 3];
	memcpy(out, r, sizeof(r));
}
static void make_wvp(float out[16], const float cam[3], float yaw, float pitch) {
	const float f = 1.0f / tanf(head.fov_y * 0.5f * D2R), n = head.near_m, fr = head.far_m;
	const float P[16] = {f / head.aspect, 0, 0, 0, 0, f, 0, 0, 0, 0, (fr + n) / (n - fr), -1, 0, 0, 2 * fr * n / (n - fr), 0};
	const float cp = cosf(-pitch * D2R), sp = sinf(-pitch * D2R), cy = cosf(yaw * D2R), sy = sinf(yaw * D2R);
	const float RX[16] = {1, 0, 0, 0, 0, cp, sp, 0, 0, -sp, cp, 0, 0, 0, 0, 1};
	const float RY[16] = {cy, 0, -sy, 0, 0, 1, 0, 0, sy, 0, cy, 0, 0, 0, 0, 1};
	const float T[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, -cam[0], -cam[1], -cam[2], 1};
	mat_mul(out, P, RX);
	mat_mul(out, out, RY);
	mat_mul(out, out, T);
}
// Whether any part of the box can be in view (objects.c box_visible)
static int box_visible(const float m[16], const float mn[3], const float mx[3]) {
	int out[5] = {0};
	for (int i = 0; i < 8; i++) {
		const float x = i & 1 ? mx[0] : mn[0], y = i & 2 ? mx[1] : mn[1], z = i & 4 ? mx[2] : mn[2];
		const float cx = m[0] * x + m[4] * y + m[8] * z + m[12], cy = m[1] * x + m[5] * y + m[9] * z + m[13];
		const float cw = m[3] * x + m[7] * y + m[11] * z + m[15];
		out[0] += cx < -cw, out[1] += cx > cw, out[2] += cy < -cw, out[3] += cy > cw, out[4] += cw < 0.05f;
	}
	for (int k = 0; k < 5; k++)
		if (out[k] == 8)
			return 0;
	return 1;
}

// --- What's drawn: the game's rules ------------------------------------------------------------------------
static int ring(int cx, int cy, int pcx, int pcy) {
	const int dx = abs(cx - pcx), dy = abs(cy - pcy);
	return dx > dy ? dx : dy;
}
static int level_radius(int g, int l) { // (objects.c variant_radius)
	if (l == L_FULL)
		return g == G_DETAIL ? head.detail_radius : g == G_LARGE ? head.large_radius : head.huge_ring;
	if (l == L_MID)
		return g == G_DETAIL ? -1 : g == G_HUGE ? head.huge_ring : head.large_radius;
	return g == G_HUGE ? head.huge_ring : -1;
}
static void level_band(int l, float b[4]) { // (objects.c variant_band)
	if (l == L_FULL)
		b[0] = -2, b[1] = -1, b[2] = head.full_fade[0], b[3] = head.full_fade[1];
	else if (l == L_MID)
		b[0] = head.full_fade[0], b[1] = head.full_fade[1], b[2] = head.mid_fade[0], b[3] = head.mid_fade[1];
	else
		b[0] = head.mid_fade[0], b[1] = head.mid_fade[1], b[2] = head.far_fade[0], b[3] = head.far_fade[1];
}
static int obj_wanted(const ObjRec *o, const float cam[3], int pcx, int pcy, const float wvp[16]) {
	const int r = ring(o->cx, o->cy, pcx, pcy);
	if (o->lod) { // (Skyrim's distant blocks: past the loaded cells, out to the distance setting)
		if (r <= head.large_radius || r > head.lod_rings)
			return 0;
		const float x0 = o->cx * CELL_M, x1 = x0 + CELL_M, z1 = -o->cy * CELL_M, z0 = z1 - CELL_M;
		const float nx = fmaxf(x0, fminf(cam[0], x1)) - cam[0], nz = fmaxf(z0, fminf(cam[2], z1)) - cam[2];
		if (sqrtf(nx * nx + nz * nz) > head.lod_far_m)
			return 0;
	} else {
		const int lr = level_radius(o->group, o->level);
		if (lr < 0 || r > lr)
			return 0;
		float b[4];
		level_band(o->level, b);
		const float mx = (o->lo[0] + o->hi[0]) * 0.5f - cam[0], mz = (o->lo[2] + o->hi[2]) * 0.5f - cam[2];
		const float d = sqrtf(mx * mx + mz * mz); // (the level whose band holds the batch's middle: draw_shaded's rule)
		if (d < (b[0] + b[1]) * 0.5f || d >= (b[2] + b[3]) * 0.5f)
			return 0;
		const float nx = fmaxf(o->lo[0] - cam[0], fmaxf(0.0f, cam[0] - o->hi[0])),
		            nz = fmaxf(o->lo[2] - cam[2], fmaxf(0.0f, cam[2] - o->hi[2]));
		if (sqrtf(nx * nx + nz * nz) > head.view_limit)
			return 0;
	}
	return box_visible(wvp, o->lo, o->hi);
}

static unsigned frame_draws, frame_tris;
static float now_s;

static void draw_obj(Prog *p, const ObjRec *o) {
	void *u = draw_uniforms(p);
	const float pos[4] = {o->pos[0], o->pos[1], o->pos[2], o->pos[3] / head.fine_units};
	const float scroll = o->flow ? -fmodf(now_s * 0.9f, 1.0f) : 0.0f;
	const float uv[4] = {o->uv[0], o->uv[1] + scroll, o->uv[2], 0.0f};
	sceGxmSetUniformDataF(u, p->u_pos, 0, 4, pos);
	sceGxmSetUniformDataF(u, p->u_uv, 0, 4, uv);
	sceGxmSetFragmentTexture(ctx, p->unit[0], &gtex[o->tex]);
	sceGxmSetVertexStream(ctx, 0, at(o->voff));
	sceGxmDraw(ctx, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, at(o->ioff), o->icount);
	frame_draws++, frame_tris += o->icount / 3;
}

static uint8_t *wanted; // (this frame's choice per object)

static void draw_scene(const float cam[3], float yaw, float pitch) {
	float wvp[16];
	make_wvp(wvp, cam, yaw, pitch);
	frame_uniforms(wvp, cam);
	const int pcx = (int)floorf(cam[0] / CELL_M), pcy = (int)floorf(-cam[2] / CELL_M);
	frame_draws = frame_tris = 0;
	bound = NULL;

	sceGxmBeginScene(ctx, 0, rt, NULL, NULL, fb_sync[back], &surf[back], &depth);
	sceGxmSetViewport(ctx, W * 0.5f, W * 0.5f, H * 0.5f, -H * 0.5f, 0.5f, 0.5f);

	// The sky: the screen's corners' directions (atmosphere.c atmosphere_draw_sky), no depth
	{
		const float ty = tanf(head.fov_y * 0.5f * D2R), tx = ty * head.aspect;
		static const float corners[4][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};
		float *v = sky_verts + back * 20;
		const float cpi = cosf(pitch * D2R), spi = sinf(pitch * D2R), cy = cosf(yaw * D2R), sy = sinf(yaw * D2R);
		for (int i = 0; i < 4; i++) {
			const float ex = corners[i][0] * tx, ey = corners[i][1] * ty, ez = -1.0f;
			const float y = ey * cpi - ez * spi, z = ey * spi + ez * cpi;
			v[i * 5] = corners[i][0], v[i * 5 + 1] = corners[i][1];
			v[i * 5 + 2] = ex * cy - z * sy, v[i * 5 + 3] = y, v[i * 5 + 4] = ex * sy + z * cy;
		}
		sceGxmSetFrontDepthFunc(ctx, SCE_GXM_DEPTH_FUNC_ALWAYS);
		sceGxmSetFrontDepthWriteEnable(ctx, SCE_GXM_DEPTH_WRITE_DISABLED);
		sceGxmSetCullMode(ctx, SCE_GXM_CULL_NONE);
		use(&p_sky);
		draw_uniforms(&p_sky);
		sceGxmSetVertexStream(ctx, 0, v);
		sceGxmDraw(ctx, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, sky_idx, 6);
	}
	sceGxmSetFrontDepthFunc(ctx, SCE_GXM_DEPTH_FUNC_LESS_EQUAL);
	sceGxmSetFrontDepthWriteEnable(ctx, SCE_GXM_DEPTH_WRITE_ENABLED);

	// The land: full detail near, then the coarser grids (terrain.c terrain_draw)
	sceGxmSetCullMode(ctx, SCE_GXM_CULL_CW);
	use(&p_land);
	if (detail_tex != 0xFFFFFFFF && p_land.unit[1] >= 0)
		sceGxmSetFragmentTexture(ctx, p_land.unit[1], &gtex[detail_tex]);
	for (unsigned i = 0; i < nland; i++) {
		const LandRec *c = &land[i];
		const int r = ring(c->cx, c->cy, pcx, pcy);
		const int lv = r <= head.terrain[0] ? 0 : r <= head.terrain[1] ? 1 : r <= head.terrain[2] ? 2 : -1;
		if (lv < 0 || c->tex == 0xFFFFFFFF)
			continue;
		const float mn[3] = {c->cx * CELL_M, c->ymin - 3.0f, -(c->cy + 1) * CELL_M},
		            mx[3] = {(c->cx + 1) * CELL_M, c->ymax, -c->cy * CELL_M};
		if (!box_visible(wvp, mn, mx))
			continue;
		draw_uniforms(&p_land);
		sceGxmSetFragmentTexture(ctx, p_land.unit[0], &gtex[c->tex]);
		sceGxmSetVertexStream(ctx, 0, at(c->voff[lv]));
		sceGxmDraw(ctx, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, at(lists[lv * 2]), lists[lv * 2 + 1]);
		frame_draws++, frame_tris += lists[lv * 2 + 1] / 3;
	}

	// The objects, in the game's order: solid (one-sided, two-sided, distant), then the cut out (two-sided,
	// one-sided, the distant trees with no culling)
	for (unsigned i = 0; i < nobj; i++)
		wanted[i] = obj_wanted(&objs[i], cam, pcx, pcy, wvp);
	for (int pass = 0; pass < 6; pass++) {
		const int kind = pass < 3 ? 0 : 1, lod = pass == 2 || pass == 5, two = pass == 1 || pass == 3;
		Prog *p = kind ? &p_cut : &p_solid;
		use(p);
		int cull = -1;
		for (unsigned i = 0; i < nobj; i++) {
			const ObjRec *o = &objs[i];
			if (!wanted[i] || o->kind != kind || o->lod != lod || (!lod && o->two_sided != two))
				continue;
			const int c = lod ? (kind || o->two_sided) : two;
			if (c != cull) {
				cull = c;
				sceGxmSetCullMode(ctx, c ? SCE_GXM_CULL_NONE : SCE_GXM_CULL_CW);
			}
			draw_obj(p, o);
		}
	}
	sceGxmEndScene(ctx, NULL, NULL);
	sceGxmPadHeartbeat(&surf[back], fb_sync[back]);
	DisplayData dd = {fb[back]};
	sceGxmDisplayQueueAddEntry(fb_sync[front], fb_sync[back], &dd);
	front = back;
	back = (back + 1) % BUFFERS;
}

// --- Walking ------------------------------------------------------------------------------------------------
static float cam[3], yaw, pitch, eye = 1.6f;
static int fly = 1; // (from the game's own camera: on Riften's bridges and walkways, which are no ground here)

static float stick(int v) {
	const float f = (v - 128) / 127.0f;
	return fabsf(f) < 0.15f ? 0.0f : f;
}

// A timed run where you stand: the frames back to back for 5 s, then each one waited out alone (the GPU's whole time)
static void timed_run(const char *why) {
	const int keep = vsync;
	vsync = 0;
	for (int finish = 0; finish < 2; finish++) {
		const SceUInt64 t0 = sceKernelGetProcessTimeWide();
		SceUInt64 prev = t0, worst = 0;
		unsigned frames = 0;
		while (sceKernelGetProcessTimeWide() - t0 < 5000000) {
			draw_scene(cam, yaw, pitch);
			if (finish)
				sceGxmFinish(ctx);
			const SceUInt64 now = sceKernelGetProcessTimeWide();
			if (frames > 2 && now - prev > worst)
				worst = now - prev;
			prev = now, frames++;
		}
		sceGxmFinish(ctx);
		const float ms = (sceKernelGetProcessTimeWide() - t0) / 1000.0f / frames;
		say("%s, %s: %.2f ms a frame (%.0f fps), worst %.1f ms; %u draws, %u triangles", why,
		    finish ? "each frame alone (GPU time)" : "frames back to back", ms, 1000.0f / ms, worst / 1000.0f,
		    frame_draws, frame_tris);
	}
	vsync = keep;
}

int main(void) {
	scePowerSetArmClockFrequency(444);
	scePowerSetBusClockFrequency(222);
	scePowerSetGpuClockFrequency(222);
	scePowerSetGpuXbarClockFrequency(166);
	sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG);
	sceIoMkdir(DIR, 0777);
	log_fd = sceIoOpen(DIR "log.txt", SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
	say("OpenSKY native renderer test 2 (no vitaGL): Riften's loaded world, the game's programs, walkable");
	init_gxm();
	init_programs();
	load();
	wanted = malloc(nobj + 1);

	memcpy(cam, head.cam, sizeof(cam));
	yaw = head.yaw, pitch = head.pitch;
	const float g = ground_at(cam[0], cam[2]);
	if (!isnan(g) && cam[1] - g > 0.5f && cam[1] - g < 3.0f)
		eye = cam[1] - g;
	{ // (our matrix against the game's for the same view: they should agree)
		float m[16], worst = 0;
		make_wvp(m, cam, yaw, pitch);
		for (int i = 0; i < 16; i++)
			worst = fmaxf(worst, fabsf(m[i] - head.wvp[i]));
		say("start %.1f %.1f %.1f, facing %.0f, eye %.2f m above the ground; our view matrix vs the game's: %.5f apart",
		    cam[0], cam[1], cam[2], yaw, eye, worst);
	}
	timed_run("start view");

	SceUInt64 last = sceKernelGetProcessTimeWide(), report = last, t_start = last;
	unsigned frames = 0, worst = 0;
	unsigned long long draws = 0, tris = 0;
	uint32_t held = 0;
	for (;;) {
		SceCtrlData pad;
		sceCtrlPeekBufferPositive(0, &pad, 1);
		const uint32_t pressed = pad.buttons & ~held;
		held = pad.buttons;
		const SceUInt64 now = sceKernelGetProcessTimeWide();
		const float dt = fminf((now - last) / 1e6f, 0.1f);
		const unsigned frame_us = (unsigned)(now - last);
		last = now;
		now_s = (now - t_start) / 1e6f;

		if (pressed & SCE_CTRL_TRIANGLE)
			fly = !fly, say("%s", fly ? "flying (L1 down, R1 up)" : "walking on the ground");
		if (fly)
			;
		else if (pad.buttons & (SCE_CTRL_LTRIGGER | SCE_CTRL_RTRIGGER))
			fly = 1, say("flying (L1 down, R1 up)");
		if (pressed & SCE_CTRL_SELECT)
			vsync = !vsync, say("frames %s", vsync ? "capped at 60" : "uncapped");
		if (pressed & SCE_CTRL_START) {
			char why[96];
			snprintf(why, sizeof(why), "at %.0f %.0f %.0f facing %.0f", cam[0], cam[1], cam[2], yaw);
			timed_run(why);
			last = sceKernelGetProcessTimeWide();
			continue;
		}
		yaw += stick(pad.rx) * 110.0f * dt;
		pitch -= stick(pad.ry) * 80.0f * dt;
		pitch = fmaxf(-85.0f, fminf(85.0f, pitch));
		const float speed = (pad.buttons & SCE_CTRL_CROSS ? 14.0f : 4.5f) * dt;
		const float fx = sinf(yaw * D2R), fz = -cosf(yaw * D2R), rx = cosf(yaw * D2R), rz = sinf(yaw * D2R);
		const float mf = -stick(pad.ly), ms = stick(pad.lx);
		cam[0] += (fx * mf + rx * ms) * speed;
		cam[2] += (fz * mf + rz * ms) * speed;
		if (fly)
			cam[1] += ((pad.buttons & SCE_CTRL_RTRIGGER ? 1.0f : 0.0f) - (pad.buttons & SCE_CTRL_LTRIGGER ? 1.0f : 0.0f)) * speed;
		else {
			const float gy = ground_at(cam[0], cam[2]);
			if (!isnan(gy))
				cam[1] = gy + eye;
		}
		draw_scene(cam, yaw, pitch);

		frames++, draws += frame_draws, tris += frame_tris;
		if (frames > 1 && frame_us > worst)
			worst = frame_us;
		if (now - report >= 5000000) {
			const float ms = (now - report) / 1000.0f / frames;
			say("%5.0f s at %.0f %.0f %.0f: %.2f ms a frame (%.0f fps%s), worst %.1f ms; %llu draws, %llu triangles a frame",
			    now_s, cam[0], cam[1], cam[2], ms, 1000.0f / ms, vsync ? ", capped at 60" : "", worst / 1000.0f,
			    draws / frames, tris / frames);
			report = now, frames = 0, worst = 0, draws = tris = 0;
		}
	}
	return 0;
}
