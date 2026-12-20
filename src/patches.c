// Code patches inside the original DLLs, applied when an image loads. Each patch checks the
// original bytes first, so other versions of the file (SP, 1.5) are left alone.
#include "win.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static int bytes_match(const uint8_t *at, const char *hex)
{
	for (; *hex; hex += 2, at++) {
		if (*hex == ' ')
			hex--, at--; // spaces are for readability
		else if (hex[0] != '?' && strtoul((char[]){hex[0], hex[1], 0}, NULL, 16) != *at)
			return 0;
	}
	return 1;
}

static void write_jump(uint8_t *at, uint8_t op, void *to) // op: 0xe8 call, 0xe9 jmp
{
	int32_t rel = (int32_t)((uint8_t *)to - (at + 5));
	at[0] = op;
	memcpy(at + 1, &rel, 4);
}

// ---- Hor+ field of view (MP 1.1 cgame)
// The game treats cg_fov as the horizontal FOV at any aspect (Vert-: 16:9 loses picture top
// and bottom). We treat the FOV it computes as the 4:3 value and widen the horizontal FOV for
// the real aspect, so the vertical FOV is the same as on 4:3. Zoom sensitivity
// (fov / cg_fov) keeps using the 4:3 value, so the mouse feels unchanged.
// LIBCOD1_HORPLUS=0 disables.

static float (*get_fov)(void);	// cgame +0x32e20: cg_fov clamped, ADS zoom blended
static int *refdef_w, *refdef_h;	// cgame refdef.width / height
float hp_fov43;			// last 4:3 FOV, read by the asm stub below
static float hp_crosshair_fov;	// "fov_x" for the crosshair spread ticks (see horplus)
float *hp_cg_fov, *hp_zoom_sens;

static float horplus_fov(void)
{
	float fov = get_fov();
	hp_fov43 = fov;
	hp_crosshair_fov = fov;
	int w = *refdef_w, h = *refdef_h;
	if (w <= 0 || h <= 0 || w * 3 == h * 4)
		return fov;
	hp_crosshair_fov = fov * ((float)w / h) / (4.0f / 3.0f);
	double half = fov * M_PI / 360.0;
	return (float)(atan(tan(half) * ((double)w / h) / (4.0 / 3.0)) * 360.0 / M_PI);
}

// replaces "fdiv [cg_fov]; fstp [zoomSensitivity]; ret" at the end of CG_CalcFov.
// ST0 holds the (widened) fov_x; eax holds the function's return value, so use ecx.
__attribute__((naked)) static void horplus_zoom_sens(void)
{
	__asm__("fstp %st(0)\n\t"
		"flds hp_fov43\n\t"
		"movl hp_cg_fov, %ecx\n\t"
		"fdivs (%ecx)\n\t"
		"movl hp_zoom_sens, %ecx\n\t"
		"fstps (%ecx)\n\t"
		"ret");
}

// cgame offsets (from the image base): FOV function, its two callers, the zoom sensitivity
// tail of CG_CalcFov, cg_fov value, zoomSensitivity, refdef width/height, and the crosshair's
// "fdiv [refdef.fov_x]" (CG_DrawCrosshair: tick offset = spread * 640 / fov_x * screenXScale,
// which with the widened fov_x and the full-width scale comes out ~10% too wide at 16:9)
struct horplus_offsets {
	uint32_t fov_fn, call1, call2, zoom_tail, cg_fov, zoom_sens, refdef_w, refdef_h, crosshair_fdiv;
};
static const struct horplus_offsets horplus_mp11 = {0x32e20, 0x32f41, 0x338a5, 0x32fe2, 0x298c68,
						    0x20b5f4, 0x209584, 0x209588, 0x16c16};
static const struct horplus_offsets horplus_sp13 = {0x25200, 0x25329, 0x26305, 0x253c8, 0x1e7b48,
						    0x1257ac, 0x12572c, 0x125730, 0x1043a};

static void horplus(uint8_t *b, const struct horplus_offsets *o)
{
	const char *env = getenv("LIBCOD1_HORPLUS");
	if (env && !strcmp(env, "0"))
		return;
	uint8_t *c1 = b + o->call1, *c2 = b + o->call2, *zs = b + o->zoom_tail;
	int32_t rel1, rel2;
	memcpy(&rel1, c1 + 1, 4);
	memcpy(&rel2, c2 + 1, 4);
	uint32_t cg_fov = (uint32_t)(uintptr_t)(b + o->cg_fov), sens = (uint32_t)(uintptr_t)(b + o->zoom_sens);
	if (c1[0] != 0xe8 || c2[0] != 0xe8 || c1 + 5 + rel1 != b + o->fov_fn || c2 + 5 + rel2 != b + o->fov_fn ||
		!bytes_match(zs, "d835") || memcmp(zs + 2, &cg_fov, 4) || !bytes_match(zs + 6, "d91d") ||
		memcmp(zs + 8, &sens, 4) || zs[12] != 0xc3) {
		trace("hor+: cgame bytes differ, not patched\n");
		return;
	}
	get_fov = (float (*)(void))(b + o->fov_fn);
	refdef_w = (int *)(b + o->refdef_w);
	refdef_h = (int *)(b + o->refdef_h);
	hp_cg_fov = (float *)(b + o->cg_fov);
	hp_zoom_sens = (float *)(b + o->zoom_sens);
	write_jump(c1, 0xe8, (void *)horplus_fov);
	write_jump(c2, 0xe8, (void *)horplus_fov);
	write_jump(zs, 0xe9, (void *)horplus_zoom_sens);
	trace("hor+: cgame patched\n");

	// the crosshair spread: the tick offsets get the 4:3 look: fov_x' = fov43 * aspect / (4/3)
	uint8_t *cf = b + o->crosshair_fdiv;
	uint32_t fov_x = (uint32_t)(uintptr_t)(b + o->refdef_w + 8), ours = (uint32_t)(uintptr_t)&hp_crosshair_fov;
	if (bytes_match(cf - 6, "d905") && bytes_match(cf, "d835") && !memcmp(cf + 2, &fov_x, 4) &&
	    bytes_match(cf + 6, "d8c9")) {
		memcpy(cf + 2, &ours, 4);
		trace("hor+: crosshair patched\n");
	} else
		trace("hor+: crosshair bytes differ, not patched\n");
}

// ---- HUD aspect, engine side (MP 1.1 exe): SCR_AdjustFrom640 maps 640x480 layout coords to
// pixels for engine-drawn 2D (text, console, loading). Same rule as the syscall hook in
// hooks.c: full-width stays full-screen, the rest goes into a centered 4:3 area.

static int *vid_w, *vid_h;
int hud_aspect_enabled(void); // hooks.c

// Engine 2D is all pillarboxed, full-width included: cinematics keep their 4:3 aspect.
static void scr_adjust_from_640(float *x, float *y, float *w, float *h)
{
	float sw = *vid_w, sh = *vid_h, xs = sw / 640.0f, ys = sh / 480.0f, off = 0;
	if (hud_aspect_enabled() && sw * 3 > sh * 4) {
		xs = sh * (4.0f / 3.0f) / 640.0f;
		off = (sw - 640.0f * xs) * 0.5f;
	}
	if (x)
		*x = *x * xs + off;
	if (y)
		*y *= ys;
	if (w)
		*w *= xs;
	if (h)
		*h *= ys;
}

// SCR_AdjustFrom640 starts "push ecx; fild [vidWidth]; mov eax,[esp+8]; test eax,eax"
static void hud_engine(uint8_t *f, uint32_t vid_width, uint32_t vid_height)
{
	if (!bytes_match(f, "51db05") || memcmp(f + 3, &vid_width, 4) || !bytes_match(f + 7, "8b442408 85c0")) {
		trace("hud: exe bytes differ, not patched\n");
		return;
	}
	vid_w = (int *)(uintptr_t)vid_width;
	vid_h = (int *)(uintptr_t)vid_height;
	write_jump(f, 0xe9, (void *)scr_adjust_from_640);
	trace("hud: SCR_AdjustFrom640 patched\n");
}

// Stock widescreen fill: outside active play on a screen wider than 4:3, SCR_DrawScreenField
// queues a full-screen pic before the state's content. Cinematics draw immediately
// (RE_StretchRaw), so the queued pic lands on top: black intro videos on wide screens.
// Skip it; window.c blanks the side bars on non-gameplay frames instead.
int *client_state, client_active; // read by window.c

static void no_widescreen_fill(uint8_t *push, uint32_t color, uint8_t *skip, uint32_t state, int active)
{
	int8_t jle = (int8_t)push[-1];
	if (push[-2] != 0x7e || push - 2 + 2 + jle != skip || push[0] != 0x68 || memcmp(push + 1, &color, 4)) {
		trace("widescreen fill: exe bytes differ, not patched\n");
		return;
	}
	write_jump(push, 0xe9, skip);
	client_state = (int *)(uintptr_t)state;
	client_active = active;
	trace("widescreen fill: removed\n");
}

// vidmodes.c: R_GetModeInfo count/table reference sites, stock table and count addresses
void vidmodes_patch(uint8_t *count_ref, uint8_t *table_ref, uint32_t table, uint32_t count);

// ---- per game: MP 1.1 and SP 1.3 (byte checks skip any other version)

static void mp11_cgame(uint8_t *b) { horplus(b, &horplus_mp11); }
static void sp13_cgame(uint8_t *b) { horplus(b, &horplus_sp13); }

static void mp11_exe(uint8_t *b)
{
	hud_engine(b + 0x16810, 0x15ca614, 0x15ca618);
	vidmodes_patch(b + 0xb0ecf, b + 0xb0f0b, 0x5716c0, 0x571790);
	no_widescreen_fill(b + 0x16dff, 0x541950, b + 0x16e47, 0x155f2c0, 6);
}

static void sp13_exe(uint8_t *b)
{
	hud_engine(b + 0xfed0, 0x143942c, 0x1439430);
	vidmodes_patch(b + 0xa561f, b + 0xa565b, 0x564a28, 0x564af8);
	no_widescreen_fill(b + 0x1043f, 0x537930, b + 0x10487, 0x1439260, 2);
}

static const struct {
	const char *module;
	void (*apply)(uint8_t *base);
} patches[] = {
	{"cgame_mp_x86.dll", mp11_cgame},
	{"cgamex86.dll", sp13_cgame},
	{"codmp.exe", mp11_exe},
	{"codsp.exe", sp13_exe},
	{"codsp_drmfree.exe", sp13_exe},
};

void patches_apply(const char *module, HMODULE base)
{
	for (size_t i = 0; i < sizeof patches / sizeof *patches; i++)
		if (!strcasecmp(patches[i].module, module))
			patches[i].apply(base);
}
