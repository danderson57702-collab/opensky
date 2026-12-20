#ifndef SKYGL_CLEAR_H
#define SKYGL_CLEAR_H

// The native build's clear (engine/skygl/skygl.c: a quad over the target), compiled by the vitaGL build too (main.c) so
// it lands in the shader set (shaderset.h) - the native build has no compiler of its own
static const char *SKYGL_CLEAR_VS __attribute__((unused)) =
	"uniform float u_depth;\n"
	"void main(float2 position, float4 out vPosition : POSITION) {\n"
	"	vPosition = float4(position, u_depth, 1.0f);\n"
	"}\n";
static const char *SKYGL_CLEAR_FS __attribute__((unused)) =
	"uniform float4 u_color;\n"
	"float4 main() {\n"
	"	return u_color;\n"
	"}\n";

#endif
