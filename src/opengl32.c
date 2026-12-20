// OPENGL32: wgl on SDL3, gl* through stdcall -> cdecl thunks to the host driver
#define _GNU_SOURCE
#include "win.h"
#include <SDL3/SDL.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

SDL_Window *gdi_sdl_window(HDC dc);
void sdl_init(void);

static const struct {
	const char *name;
	int bytes;
} glargs[] = {
#include "glargs.h"
};

// Windows callers push args and expect the callee to pop them; host GL is cdecl.
// push ebp; mov ebp,esp; and esp,-16; sub esp,pad; push args...; call fn; mov esp,ebp; pop ebp; ret N
void *stdcall_thunk(void *fn, int n)
{
	static uint8_t *page;
	static size_t used = 4096;
	size_t size = 3 + 3 + 3 + (n / 4) * 6 + 5 + 2 + 1 + 3;
	if (used + size > 4096) {
		page = mmap(NULL, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		used = 0;
	}
	uint8_t *p = page + used, *c = p;
	*c++ = 0x55, *c++ = 0x89, *c++ = 0xe5;		   // push ebp; mov ebp, esp
	*c++ = 0x83, *c++ = 0xe4, *c++ = 0xf0;		   // and esp, -16
	*c++ = 0x83, *c++ = 0xec, *c++ = (16 - n % 16) % 16; // sub esp, pad
	for (int i = n / 4 - 1; i >= 0; i--) {		   // push dword [ebp + 8 + 4i]
		int32_t disp = 8 + 4 * i;
		*c++ = 0xff, *c++ = 0xb5;
		memcpy(c, &disp, 4), c += 4;
	}
	*c++ = 0xe8; // call fn
	int32_t rel = (int32_t)((uint8_t *)fn - (c + 4));
	memcpy(c, &rel, 4), c += 4;
	*c++ = 0x89, *c++ = 0xec; // mov esp, ebp
	*c++ = 0x5d;		  // pop ebp
	*c++ = 0xc2;		  // ret n
	*c++ = n & 0xff, *c++ = n >> 8;
	used += c - p;
	return p;
}

// ---- GL_EXTENSIONS: the 2003 renderer copies the string into a fixed buffer,
// so only report extensions it knows about

static const char *const known_ext[] = {
	"GL_ARB_multitexture", "GL_ARB_texture_compression", "GL_ARB_texture_cube_map", "GL_ARB_texture_env_add",
	"GL_ARB_texture_env_combine", "GL_ARB_texture_env_dot3", "GL_EXT_compiled_vertex_array",
	"GL_EXT_draw_range_elements", "GL_EXT_rescale_normal", "GL_EXT_texture_compression_s3tc",
	"GL_EXT_texture_env_add", "GL_EXT_texture_filter_anisotropic", "GL_NV_fog_distance", "GL_NV_register_combiners",
	"GL_NV_texture_shader", NULL,
};

static const BYTE *(*real_glGetString)(DWORD);

static const BYTE *WINAPI glGetString(DWORD name)
{
	static char ext[1024];
	if (name != 0x1f03) // GL_EXTENSIONS
		return real_glGetString(name);
	if (!ext[0]) {
		const char *all = (const char *)real_glGetString(name);
		for (const char *const *e = known_ext; *e; e++) {
			size_t n = strlen(*e);
			for (const char *p = all; p && (p = strstr(p, *e)); p += n)
				if ((p == all || p[-1] == ' ') && (p[n] == ' ' || !p[n])) {
					strcat(ext, *e);
					strcat(ext, " ");
					break;
				}
		}
		strcat(ext, "WGL_EXT_swap_control");
		trace("GL_EXTENSIONS: %s\n", ext);
	}
	return (const BYTE *)ext;
}

// ---- wgl

static SDL_Window *cur_window;
static SDL_GLContext cur_ctx;

static HANDLE WINAPI wglCreateContext(HDC dc)
{
	SDL_Window *w = gdi_sdl_window(dc);
	SDL_GLContext ctx = w ? SDL_GL_CreateContext(w) : NULL;
	if (!ctx)
		fprintf(stderr, "SDL_GL_CreateContext: %s\n", SDL_GetError());
	else {
		trace("GL: %s / %s\n", glGetString(0x1f01), glGetString(0x1f02));
		cur_window = w, cur_ctx = ctx;
	}
	return ctx;
}

static BOOL WINAPI wglMakeCurrent(HDC dc, HANDLE ctx)
{
	SDL_Window *w = dc ? gdi_sdl_window(dc) : cur_window;
	cur_window = w, cur_ctx = ctx;
	return SDL_GL_MakeCurrent(w, ctx);
}

static BOOL WINAPI wglDeleteContext(HANDLE ctx)
{
	if (ctx == cur_ctx)
		cur_ctx = NULL;
	return SDL_GL_DestroyContext(ctx);
}

static HANDLE WINAPI wglGetCurrentContext(void) { return cur_ctx; }
static HDC WINAPI wglGetCurrentDC(void) { return NULL; }
static BOOL WINAPI wglShareLists(HANDLE a, HANDLE b) { (void)a, (void)b; return TRUE; }
static BOOL WINAPI wglSwapIntervalEXT(int n) { return SDL_GL_SetSwapInterval(n); }
static const char *WINAPI wglGetExtensionsStringEXT(void) { return "WGL_EXT_swap_control"; }

static void *gl_resolve(const char *name);

static void *WINAPI wglGetProcAddress(LPCSTR name) { return gl_resolve(name); }

static const struct export wgl[] = {
	EXPORT(wglCreateContext), EXPORT(wglMakeCurrent), EXPORT(wglDeleteContext), EXPORT(wglGetCurrentContext),
	EXPORT(wglGetCurrentDC), EXPORT(wglShareLists), EXPORT(wglSwapIntervalEXT),
	EXPORT(wglGetExtensionsStringEXT), EXPORT(wglGetProcAddress), {0}};

// glReadPixels: the game's screenshots read the last frame between frames (gamma.c)
int gamma_read_frame(int x, int y, int w, int h, unsigned format, unsigned type, void *out);
static void (*real_glReadPixels)(int, int, int, int, unsigned, unsigned, void *);
static void WINAPI glReadPixels(int x, int y, int w, int h, unsigned format, unsigned type, void *out)
{
	if (!gamma_read_frame(x, y, w, h, format, type, out))
		real_glReadPixels(x, y, w, h, format, type, out);
}

static void *gl_resolve(const char *name)
{
	static struct cached {
		struct cached *next;
		char *name;
		void *thunk;
	} *cache;
	for (const struct export *e = wgl; e->name; e++)
		if (!strcmp(e->name, name))
			return e->fn;
	if (strncmp(name, "gl", 2))
		return NULL;
	for (struct cached *c = cache; c; c = c->next)
		if (!strcmp(c->name, name))
			return c->thunk;

	sdl_init();
	void *fn = (void *)SDL_GL_GetProcAddress(name);
	if (!fn)
		return NULL;
	int bytes = -1;
	for (size_t i = 0; i < sizeof glargs / sizeof *glargs; i++)
		if (!strcmp(glargs[i].name, name))
			bytes = glargs[i].bytes;
	if (bytes < 0)
		return NULL;

	void *thunk;
	if (!strcmp(name, "glGetString")) {
		real_glGetString = fn;
		thunk = (void *)glGetString;
	} else if (!strcmp(name, "glReadPixels")) {
		real_glReadPixels = fn;
		thunk = (void *)glReadPixels;
	} else
		thunk = stdcall_thunk(fn, bytes);
	struct cached *c = malloc(sizeof *c);
	*c = (struct cached){cache, strdup(name), thunk};
	cache = c;
	return thunk;
}

static const struct export none[] = {{0}};
const struct module_def opengl32_module = {"opengl32.dll", none, gl_resolve, NULL};
