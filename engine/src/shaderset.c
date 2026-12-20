// The vitaGL build's recorder of the shader set (shaderset.h): glShaderSource and glCompileShader wrapped (the
// linker's --wrap, engine/CMakeLists.txt) so every compile anywhere in the game - shader.c, gxmnative.c - leaves its
// program at ux0:data/opensky_shaderset/<hash>.gxp once. tools/shaderset_collect.sh copies them into engine/shaderset/.

#include "shaderset.h"

#include <stdio.h>
#include <string.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <vitaGL.h>

void __real_glShaderSource(GLuint shader, GLsizei count, const GLchar *const *string, const GLint *length);
void __real_glCompileShader(GLuint shader);
const SceGxmProgram *vglNativeShaderProgram(GLuint handle); // (patches/vitagl.patch)

#define MAX_HANDLES 4096
static uint64_t hashes[MAX_HANDLES];
static int made_dir;

void __wrap_glShaderSource(GLuint shader, GLsizei count, const GLchar *const *string, const GLint *length) {
	if (shader < MAX_HANDLES) {
		uint64_t h = SHADERSET_HASH_START;
		for (GLsizei i = 0; i < count; i++)
			h = shaderset_hash_more(h, string[i], length && length[i] >= 0 ? (size_t)length[i] : strlen(string[i]));
		hashes[shader] = h;
	}
	__real_glShaderSource(shader, count, string, length);
}

void __wrap_glCompileShader(GLuint shader) {
	__real_glCompileShader(shader);
	if (shader >= MAX_HANDLES || !hashes[shader])
		return;
	const SceGxmProgram *p = vglNativeShaderProgram(shader);
	if (!p)
		return;
	if (!made_dir)
		sceIoMkdir(SHADERSET_CARD_DIR, 0777), made_dir = 1;
	char path[96];
	snprintf(path, sizeof(path), SHADERSET_CARD_DIR "/%016llX.gxp", (unsigned long long)hashes[shader]);
	SceIoStat st;
	if (sceIoGetstat(path, &st) >= 0)
		return; // (recorded before)
	SceUID fd = sceIoOpen(path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
	if (fd >= 0) {
		sceIoWrite(fd, p, sceGxmProgramGetSize(p));
		sceIoClose(fd);
	}
}
