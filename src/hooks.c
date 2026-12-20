// Replacements for functions inside the original DLLs (see struct hook in loader.c)
#include "win.h"
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

struct hook {
	const char *dll, *name;
	void *fn, **real;
};

// ---- Miles: lower output latency; logs the game's preferences; LIBCOD1_MSS_PREF="n=v,n=v" overrides

static LONG(WINAPI *real_set_preference)(UINT, LONG);
static LONG(WINAPI *real_get_preference)(UINT);
static void *(WINAPI *real_open_digital_driver)(DWORD, int, int, DWORD);

static LONG WINAPI set_preference(UINT n, LONG v)
{
	trace("AIL_set_preference(%u, %d)\n", n, v);
	return real_set_preference(n, v);
}

// Miles' waveOut defaults queue ~230 ms (pref 11 = 49152 bytes of output, 50 ms fragments):
// gunshots sound late. 25 ms fragments + a minimal output size give ~80 ms with no underruns
// (measured: tests at 45=10 start underrunning). Pref numbers found by experiment on MSS 6.5e.
#define MSS_FRAGMENT_MS 45
#define MSS_OUTPUT_BYTES 11

static void *WINAPI open_digital_driver(DWORD rate, int bits, int chans, DWORD flags)
{
	real_set_preference(MSS_FRAGMENT_MS, 20);
	real_set_preference(MSS_OUTPUT_BYTES, 4096);
	const char *o = getenv("LIBCOD1_MSS_PREF");
	for (; o && *o; o = strchr(o, ',') ? strchr(o, ',') + 1 : "") {
		unsigned n = strtoul(o, NULL, 10);
		const char *eq = strchr(o, '=');
		if (eq)
			real_set_preference(n, strtol(eq + 1, NULL, 10));
	}
	if (!real_get_preference)
		real_get_preference = module_lookup("mss32.dll", "_AIL_get_preference@4");
	if (real_get_preference)
		for (UINT n = 0; n < 64; n++)
			trace("pref %u = %d\n", n, real_get_preference(n));
	return real_open_digital_driver(rate, bits, chans, flags);
}

const struct hook hooks[] = {
	{"mss32.dll", "_AIL_set_preference@8", (void *)set_preference, (void **)&real_set_preference},
	{"mss32.dll", "_AIL_open_digital_driver@16", (void *)open_digital_driver, (void **)&real_open_digital_driver},
	{0},
};

// ---- engine <-> module syscalls (cgame, ui)
// Quake 3 style: the engine hands each game DLL a syscall function through dllEntry(). Our
// GetProcAddress returns a wrapper dllEntry that gives the DLL our function instead, so every
// engine call from the module passes here. Floats travel as their int bits (PASSFLOAT).

typedef int (*syscall_t)(int cmd, ...);

int window_render_size(int *w, int *h); // window.c
extern int ui_menu_frame;		   // window.c
extern int *client_state, client_active; // patches.c

static float f_of(int i) { union { int i; float f; } u = {i}; return u.f; }
static int i_of(float f) { union { float f; int i; } u = {f}; return u.i; }

// HUD aspect: 2D comes in screen pixels, scaled from a 640x480 layout. On a wide screen it
// goes into a centered 4:3 area so it keeps its shape. Menus (ui) go there entirely, background
// art included, so text and art stay aligned (the bars are cleared black, see window.c).
// In game (cgame) full-width draws (fades, flashes, overlays) stay full-screen.
// LIBCOD1_HUDASPECT=0 disables.
int hud_aspect_enabled(void)
{
	static int enabled = -1;
	if (enabled < 0)
		enabled = !getenv("LIBCOD1_HUDASPECT") || strcmp(getenv("LIBCOD1_HUDASPECT"), "0");
	return enabled;
}

// in game the HUD's pieces keep to their corner instead (LIBCOD1_HUDANCHOR=0: all centered): by
// where they sit on the 640-wide layout, starting near an edge or centered in a side third.
// 0 left (the screen's left edge), 1 centered, 2 right; times the side bar's width
static int hud_anchor(float x640, float w640)
{
	static int enabled = -1;
	if (enabled < 0)
		enabled = !getenv("LIBCOD1_HUDANCHOR") || strcmp(getenv("LIBCOD1_HUDANCHOR"), "0");
	if (!enabled)
		return 1;
	float cx = x640 + w640 * 0.5f;
	if (x640 < 100 && x640 + w640 < 320)
		return 0;
	if (x640 > 540 || (x640 > 320 && cx > 640 * 2.0f / 3))
		return 2;
	return cx < 640 / 3.0f ? 0 : cx > 640 * 2.0f / 3 ? 2 : 1;
}

static void fit_4x3(int *a, int keep_full) // a = x, y, w, h (float bits)
{
	int sw, sh;
	if (!hud_aspect_enabled() || !window_render_size(&sw, &sh) || sw * 3 <= sh * 4)
		return;
	float x = f_of(a[0]), w = f_of(a[2]);
	int playing = !client_state || *client_state == client_active;
	if (x <= 0.5f && x + w >= sw - 0.5f) {
		if (keep_full && playing) // in game: fades, flashes, overlays cover the screen
			return;
		ui_menu_frame = 1; // a menu background: its side bars get blanked before the swap
	}
	float base = sh * 4.0f / 3.0f, s = base / sw;
	int anchor = keep_full && playing ? hud_anchor(x * 640 / sw, w * 640 / sw) : 1;
	float x0 = (sw - base) * 0.5f * anchor + x * s, x1 = x0 + w * s;
	// full-height strips from a screen edge (the scope's side fills) still reach that edge,
	// so nothing outside the scope is visible
	float y = f_of(a[1]), h = f_of(a[3]);
	if (keep_full && playing && y <= 0.5f && y + h >= sh - 0.5f) {
		if (x <= 0.5f)
			x0 = 0;
		if (x + w >= sw - 0.5f)
			x1 = sw;
	}
	a[0] = i_of(x0);
	a[2] = i_of(x1 - x0);
}

// LIBCOD1_SYSCALLS=cg or ui: print that module's syscalls, args as int / float / string
static void trace_syscall(const char *module, int cmd, const int *a)
{
	static const char *want;
	if (!want && !(want = getenv("LIBCOD1_SYSCALLS")))
		want = "";
	if (strcmp(want, module) && strcmp(want, "all"))
		return;
	fprintf(stderr, "%s %#x:", module, cmd);
	for (int i = 0; i < 6; i++) {
		float f = f_of(a[i]);
		if (a[i] > 0x10000 && a[i] < 0x7fffffff && f < 1e-10f) // looks like a pointer
			fprintf(stderr, " %#x", a[i]);
		else if (f != 0 && f > -1e6f && f < 1e6f && (f > 1e-4f || f < -1e-4f))
			fprintf(stderr, " %g", f);
		else
			fprintf(stderr, " %d", a[i]);
	}
	fputc('\n', stderr);
}

// R_DrawQuadPic: 4 points in pixels (the compass). Remap a copy: the caller reuses its buffer.
static void fit_quad_4x3(int *a)
{
	static float pts[8];
	int sw, sh;
	if (!hud_aspect_enabled() || !window_render_size(&sw, &sh) || sw * 3 <= sh * 4)
		return;
	memcpy(pts, (void *)(uintptr_t)a[0], sizeof pts);
	float base = sh * 4.0f / 3.0f, s = base / sw, lo = pts[0], hi = pts[0];
	for (int i = 2; i < 8; i += 2)
		lo = pts[i] < lo ? pts[i] : lo, hi = pts[i] > hi ? pts[i] : hi;
	int playing = !client_state || *client_state == client_active;
	int anchor = playing ? hud_anchor(lo * 640 / sw, (hi - lo) * 640 / sw) : 1;
	for (int i = 0; i < 8; i += 2)
		pts[i] = (sw - base) * 0.5f * anchor + pts[i] * s;
	a[0] = (int)(uintptr_t)pts;
}

// R_DrawText (x, y in 640x480 units; the engine's SCR_AdjustFrom640 centers them): moved by the
// side bar's width to its corner. The width estimated from the length (color codes left out)
static void anchor_text(int *a)
{
	int sw, sh;
	if (!hud_aspect_enabled() || !window_render_size(&sw, &sh) || sw * 3 <= sh * 4 || (client_state && *client_state != client_active))
		return;
	const char *t = (const char *)(uintptr_t)a[5];
	int n = 0;
	for (; t && *t; t++)
		if (*t == '^' && t[1])
			t++;
		else
			n++;
	float x = f_of(a[0]), scale = f_of(a[3]), side = (sw * 480.0f / sh - 640) * 0.5f;
	a[0] = i_of(x + side * (hud_anchor(x, n * 20 * scale) - 1));
}

#define SYSCALL_ARGS 16 // more than any syscall takes; extra stack words are just ignored

#define MODULE_SYSCALLS(prefix, stretchpic, keep_full, quadpic, text)                              \
	static syscall_t prefix##_engine;                                                          \
	static int prefix##_syscall(int cmd, ...)                                                  \
	{                                                                                          \
		int a[SYSCALL_ARGS];                                                                \
		va_list ap;                                                                         \
		va_start(ap, cmd);                                                                  \
		for (int i = 0; i < SYSCALL_ARGS; i++)                                              \
			a[i] = va_arg(ap, int);                                                     \
		va_end(ap);                                                                         \
		trace_syscall(#prefix "-in", cmd, a);                                               \
		if (cmd == stretchpic)                                                              \
			fit_4x3(a, keep_full);                                                      \
		if (cmd == quadpic)                                                                 \
			fit_quad_4x3(a);                                                            \
		if (cmd == text)                                                                    \
			anchor_text(a);                                                             \
		trace_syscall(#prefix, cmd, a);                                                     \
		return prefix##_engine(cmd, a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7], a[8], a[9], \
			a[10], a[11], a[12], a[13], a[14], a[15]);                                  \
	}                                                                                          \
	static void (*prefix##_dll_entry)(syscall_t);                                              \
	static void prefix##_entry(syscall_t engine)                                               \
	{                                                                                          \
		prefix##_engine = engine;                                                           \
		prefix##_dll_entry(prefix##_syscall);                                               \
	}

MODULE_SYSCALLS(cg, 0x49, 1, 0x4c, 0x36) // MP 1.1 cgame: R_DrawStretchPic, R_DrawQuadPic, R_DrawText
MODULE_SYSCALLS(ui, 0x22, 0, -1, -1)      // MP 1.1 ui: R_DrawStretchPic
MODULE_SYSCALLS(cgsp, 0x4b, 1, 0x4e, -1)  // SP 1.3 cgame: R_DrawStretchPic, R_DrawQuadPic (ponytail: text not anchored)
MODULE_SYSCALLS(uisp, 0x23, 0, -1, -1)    // SP 1.3 ui

// GetProcAddress(module, "dllEntry") goes through here
void *export_hook(const char *module, const char *name, void *fn)
{
	if (!fn || !module || strcmp(name, "dllEntry"))
		return fn;
	if (!strcasecmp(module, "cgame_mp_x86.dll")) {
		cg_dll_entry = fn;
		return (void *)cg_entry;
	}
	if (!strcasecmp(module, "ui_mp_x86.dll")) {
		ui_dll_entry = fn;
		return (void *)ui_entry;
	}
	if (!strcasecmp(module, "cgamex86.dll")) {
		cgsp_dll_entry = fn;
		return (void *)cgsp_entry;
	}
	if (!strcasecmp(module, "uix86.dll")) {
		uisp_dll_entry = fn;
		return (void *)uisp_entry;
	}
	return fn;
}
