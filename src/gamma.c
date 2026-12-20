// End of frame, at SwapBuffers:
// - the finished frame is copied to a texture. The game's screenshot/levelshot commands run
//   between frames and glReadPixels the back buffer after the swap: on Windows that still held
//   the last frame (before hardware gamma), here it's undefined (black on Xvfb). Their reads are
//   served from this copy (they are the only glReadPixels callers).
// - hardware gamma, emulated: the game sets a gamma ramp (r_gamma, r_overBrightBits) through
//   SetDeviceGammaRamp, which on Windows changes the whole display. SDL3 has no gamma API, so
//   the copy is drawn back through a 256-entry lookup texture. Skipped while the ramp is the
//   identity.
// The game's GL state is saved and restored around both.
#include "win.h"
#include <SDL3/SDL.h>
#include <stdlib.h>
#include <string.h>

#define GL_TEXTURE_2D 0x0de1
#define GL_TEXTURE0 0x84c0
#define GL_TEXTURE1 0x84c1
#define GL_ACTIVE_TEXTURE 0x84e0
#define GL_TEXTURE_BINDING_2D 0x8069
#define GL_CURRENT_PROGRAM 0x8b8d
#define GL_RGB 0x1907
#define GL_RGBA 0x1908
#define GL_UNSIGNED_BYTE 0x1401
#define GL_NEAREST 0x2600
#define GL_LINEAR 0x2601
#define GL_TEXTURE_MIN_FILTER 0x2801
#define GL_TEXTURE_MAG_FILTER 0x2800
#define GL_TEXTURE_WRAP_S 0x2802
#define GL_TEXTURE_WRAP_T 0x2803
#define GL_CLAMP_TO_EDGE 0x812f
#define GL_ALL_ATTRIB_BITS 0x000fffff
#define GL_CLIENT_ALL_ATTRIB_BITS 0xffffffff
#define GL_QUADS 0x0007
#define GL_VERTEX_SHADER 0x8b31
#define GL_FRAGMENT_SHADER 0x8b30
#define GL_COMPILE_STATUS 0x8b81
#define GL_LINK_STATUS 0x8b82
#define GL_UNPACK_ALIGNMENT 0x0cf5
#define GL_BACK 0x0405

static WORD ramp[3][256];
static int active; // the ramp isn't the identity
static int ready, failed;
static unsigned program, scene_tex, lut_tex, lut_dirty = 1;
static int scene_w, scene_h;

static struct {
	void (*GetIntegerv)(unsigned, int *);
	void (*PushAttrib)(unsigned), (*PopAttrib)(void), (*PushClientAttrib)(unsigned), (*PopClientAttrib)(void);
	void (*Disable)(unsigned), (*Viewport)(int, int, int, int), (*ReadBuffer)(unsigned);
	void (*GenTextures)(int, unsigned *), (*BindTexture)(unsigned, unsigned), (*ActiveTexture)(unsigned);
	void (*TexParameteri)(unsigned, unsigned, int), (*PixelStorei)(unsigned, int);
	void (*TexImage2D)(unsigned, int, int, int, int, int, unsigned, unsigned, const void *);
	void (*TexSubImage2D)(unsigned, int, int, int, int, int, unsigned, unsigned, const void *);
	void (*CopyTexSubImage2D)(unsigned, int, int, int, int, int, int, int);
	void (*Begin)(unsigned), (*End)(void), (*TexCoord2f)(float, float), (*Vertex2f)(float, float);
	unsigned (*CreateShader)(unsigned), (*CreateProgram)(void);
	void (*ShaderSource)(unsigned, int, const char *const *, const int *), (*CompileShader)(unsigned);
	void (*AttachShader)(unsigned, unsigned), (*LinkProgram)(unsigned), (*UseProgram)(unsigned);
	void (*GetShaderiv)(unsigned, unsigned, int *), (*GetProgramiv)(unsigned, unsigned, int *);
	int (*GetUniformLocation)(unsigned, const char *);
	void (*GetTexImage)(unsigned, int, unsigned, unsigned, void *);
	void (*Uniform1i)(int, int);
} gl;

static const char *vs = "#version 110\n"
			"void main() { gl_Position = gl_Vertex; gl_TexCoord[0] = gl_MultiTexCoord0; }\n";
static const char *fs = "#version 110\n"
			"uniform sampler2D scene, lut;\n"
			"void main() {\n"
			"	vec3 c = texture2D(scene, gl_TexCoord[0].xy).rgb * (255.0 / 256.0) + 0.5 / 256.0;\n"
			"	gl_FragColor = vec4(texture2D(lut, vec2(c.r, 0.5)).r, texture2D(lut, vec2(c.g, 0.5)).g,\n"
			"		texture2D(lut, vec2(c.b, 0.5)).b, 1.0);\n"
			"}\n";

static unsigned shader(unsigned type, const char *src)
{
	unsigned s = gl.CreateShader(type);
	int ok = 0;
	gl.ShaderSource(s, 1, &src, NULL);
	gl.CompileShader(s);
	gl.GetShaderiv(s, GL_COMPILE_STATUS, &ok);
	return ok ? s : 0;
}

static int init(void)
{
#define GET(f) (*(void **)&gl.f = (void *)SDL_GL_GetProcAddress("gl" #f))
	GET(GetIntegerv), GET(PushAttrib), GET(PopAttrib), GET(PushClientAttrib), GET(PopClientAttrib), GET(Disable);
	GET(Viewport), GET(ReadBuffer), GET(GenTextures), GET(BindTexture), GET(ActiveTexture), GET(TexParameteri);
	GET(PixelStorei), GET(TexImage2D), GET(TexSubImage2D), GET(CopyTexSubImage2D), GET(Begin), GET(End);
	GET(TexCoord2f), GET(Vertex2f), GET(CreateShader), GET(CreateProgram), GET(ShaderSource), GET(CompileShader);
	GET(AttachShader), GET(LinkProgram), GET(UseProgram), GET(GetShaderiv), GET(GetProgramiv);
	GET(GetUniformLocation), GET(Uniform1i), GET(GetTexImage);
#undef GET
	void **p = (void **)&gl;
	for (size_t i = 0; i < sizeof gl / sizeof *p; i++)
		if (!p[i])
			return 0;
	unsigned v = shader(GL_VERTEX_SHADER, vs), f = shader(GL_FRAGMENT_SHADER, fs);
	if (!v || !f)
		return 0;
	program = gl.CreateProgram();
	gl.AttachShader(program, v);
	gl.AttachShader(program, f);
	gl.LinkProgram(program);
	int ok = 0;
	gl.GetProgramiv(program, GL_LINK_STATUS, &ok);
	if (!ok)
		return 0;
	gl.UseProgram(program);
	gl.Uniform1i(gl.GetUniformLocation(program, "scene"), 0);
	gl.Uniform1i(gl.GetUniformLocation(program, "lut"), 1);
	gl.UseProgram(0);
	unsigned t[2];
	gl.GenTextures(2, t);
	scene_tex = t[0], lut_tex = t[1];
	for (int i = 0; i < 2; i++) {
		gl.BindTexture(GL_TEXTURE_2D, t[i]);
		gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
		gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
		gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	}
	return 1;
}

void gamma_set(const WORD *r)
{
	memcpy(ramp, r, sizeof ramp);
	active = 0;
	for (int c = 0; c < 3; c++)
		for (int i = 0; i < 256; i++)
			active |= ramp[c][i] >> 8 != i;
	lut_dirty = 1;
}

void gamma_get(WORD *r)
{
	if (!ramp[0][255]) // never set: identity
		for (int c = 0; c < 3; c++)
			for (int i = 0; i < 256; i++)
				ramp[c][i] = i * 257;
	memcpy(r, ramp, sizeof ramp);
}

// call with the game's context current, just before the swap; w x h = drawable size
void gamma_apply(int w, int h)
{
	if (failed)
		return;
	if (!ready && !(ready = init())) {
		failed = 1;
		SDL_Log("gamma: no GLSL, gamma ramp and screenshots read the GL buffers directly");
		return;
	}
	int old_program, old_active, old_tex[2];
	gl.GetIntegerv(GL_CURRENT_PROGRAM, &old_program);
	gl.GetIntegerv(GL_ACTIVE_TEXTURE, &old_active);
	gl.PushAttrib(GL_ALL_ATTRIB_BITS);
	gl.PushClientAttrib(GL_CLIENT_ALL_ATTRIB_BITS);
	for (int u = 0; u < 2; u++) {
		gl.ActiveTexture(GL_TEXTURE0 + u);
		gl.GetIntegerv(GL_TEXTURE_BINDING_2D, &old_tex[u]);
	}

	gl.ActiveTexture(GL_TEXTURE1);
	gl.BindTexture(GL_TEXTURE_2D, lut_tex);
	gl.PixelStorei(GL_UNPACK_ALIGNMENT, 1);
	if (lut_dirty) {
		unsigned char lut[256][3];
		for (int i = 0; i < 256; i++)
			for (int c = 0; c < 3; c++)
				lut[i][c] = ramp[c][i] >> 8;
		gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGB, 256, 1, 0, GL_RGB, GL_UNSIGNED_BYTE, lut);
		lut_dirty = 0;
	}
	gl.ActiveTexture(GL_TEXTURE0);
	gl.BindTexture(GL_TEXTURE_2D, scene_tex);
	if (w != scene_w || h != scene_h) {
		gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
		scene_w = w, scene_h = h;
	}
	gl.ReadBuffer(GL_BACK);
	gl.CopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, w, h);
	if (!active)
		goto restore;

	static const unsigned off[] = {0x0b71, 0x0be2, 0x0bc0, 0x0c11, 0x0b90, 0x0b44, 0x0b60, 0x0b50, 0x0de1, 0x8642};
	for (size_t i = 0; i < sizeof off / sizeof *off; i++) // depth, blend, alpha, scissor, stencil, cull, fog,
		gl.Disable(off[i]);			      // lighting, fixed texturing, vertex program point size
	gl.Viewport(0, 0, w, h);
	gl.UseProgram(program);
	gl.Begin(GL_QUADS);
	gl.TexCoord2f(0, 0), gl.Vertex2f(-1, -1);
	gl.TexCoord2f(1, 0), gl.Vertex2f(1, -1);
	gl.TexCoord2f(1, 1), gl.Vertex2f(1, 1);
	gl.TexCoord2f(0, 1), gl.Vertex2f(-1, 1);
	gl.End();

restore:
	gl.UseProgram(old_program);
	for (int u = 1; u >= 0; u--) {
		gl.ActiveTexture(GL_TEXTURE0 + u);
		gl.BindTexture(GL_TEXTURE_2D, old_tex[u]);
	}
	gl.PopClientAttrib();
	gl.PopAttrib();
	gl.ActiveTexture(old_active);
}

// glReadPixels (screenshots, between frames): served from the copy of the last frame, made
// before the gamma pass. 0: not handled, read normally.
int gamma_read_frame(int x, int y, int w, int h, unsigned format, unsigned type, void *out)
{
	int align, bpp = format == GL_RGB ? 3 : format == GL_RGBA || format == 0x80e1 ? 4 : 0; // 0x80e1 BGRA
	if (!ready || !scene_w || type != GL_UNSIGNED_BYTE || !bpp || x < 0 || y < 0 || x + w > scene_w ||
	    y + h > scene_h)
		return 0;
	gl.GetIntegerv(0x0d05, &align); // GL_PACK_ALIGNMENT
	int stride = (scene_w * bpp + align - 1) / align * align, out_stride = (w * bpp + align - 1) / align * align;
	unsigned char *all = malloc((size_t)stride * scene_h);
	int old_active, old_tex;
	gl.GetIntegerv(GL_ACTIVE_TEXTURE, &old_active);
	gl.ActiveTexture(GL_TEXTURE0);
	gl.GetIntegerv(GL_TEXTURE_BINDING_2D, &old_tex);
	gl.BindTexture(GL_TEXTURE_2D, scene_tex);
	gl.GetTexImage(GL_TEXTURE_2D, 0, format, type, all);
	gl.BindTexture(GL_TEXTURE_2D, old_tex);
	gl.ActiveTexture(old_active);
	for (int r = 0; r < h; r++)
		memcpy((unsigned char *)out + (size_t)r * out_stride, all + (size_t)(y + r) * stride + (size_t)x * bpp,
		       (size_t)w * bpp);
	free(all);
	return 1;
}
