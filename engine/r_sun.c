// libcod1 engine: the sun (CoDMP.exe 0x4e7be0..0x4e8460, RB_RenderFlares 0x4d9770). A map's sky
// material names a sun file (sunfile <name>: scripts/<name>.sun, the r_sun* cvars); its direction
// is worldspawn's sundirection. Each frame, looking near the sun: a flare (an additive 2D sprite
// at the sun, sized and faded by the angle to it and by how much of it the world hides), the
// blind (the screen darkened) and the glare (lightened), each fading in and out over its times.
#include "common.h"
#include "renderer.h"
#include "bsp.h"
#include "cm.h"
#include "q_math.h"
#include "bg.h"
#include <math.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>

#define SURF_SKY 0x4

static const char *const sun_cvars[20][2] = { // 0x5713c8: what a .sun file may set (R_Register defaults)
	{"r_sunsprite_shader", "sun"}, {"r_sunsprite_size", "16"}, {"r_sunflare_shader", "sunFlareShader"},
	{"r_sunflare_min_size", "0"}, {"r_sunflare_min_angle", "45"}, {"r_sunflare_max_size", "2500"},
	{"r_sunflare_max_angle", "2"}, {"r_sunflare_max_alpha", "1"}, {"r_sunflare_fadein", "1"},
	{"r_sunflare_fadeout", "1"}, {"r_sunblind_min_angle", "30"}, {"r_sunblind_max_angle", "5"},
	{"r_sunblind_max_darken", ".75"}, {"r_sunblind_fadein", ".5"}, {"r_sunblind_fadeout", "3"},
	{"r_sunglare_min_angle", "30"}, {"r_sunglare_max_angle", "5"}, {"r_sunglare_max_lighten", ".75"},
	{"r_sunglare_fadein", ".5"}, {"r_sunglare_fadeout", "3"}};

typedef struct {
	float cos_min, cos_max, max;
	int fadein, fadeout;
} sun_effect_t;

static struct {
	int valid; // a sun file loaded (0x4e7be0 ran)
	float dir[3];
	char flare[64];
	float min_half, max_half, max_alpha; // the flare's half sizes (640 units), its brightness
	float flare_cos_min, flare_cos_max;
	int flare_fadein, flare_fadeout;
	float sprite_size;
	sun_effect_t blind, glare;
	// runtime: the flare's faded visibility and its last test; the blind's and glare's levels
	float intensity, blind_level, glare_level, last_c, last_half; // last_*: the flare as last added
	int flare_time, effect_time, flare_live;
} sun;

static float cvar_value(int i) { return Cvar_Get(sun_cvars[i][0], sun_cvars[i][1], 0)->value; }
static float cos_deg(float a) { return (float)cos(a * (double)(float)M_PI * (double)(1 / 180.0f)); }
static int ms(float seconds) { return (int)lrint(seconds * 1000.0 + 0x1p-30); }

// 0x4e7be0: the cvars into the sun's parameters (as cosines of the angles, fade times in ms)
static void setup(void)
{
	SDL_strlcpy(sun.flare, Cvar_Get(sun_cvars[2][0], sun_cvars[2][1], 0)->string, sizeof sun.flare);
	sun.sprite_size = cvar_value(1);
	sun.min_half = cvar_value(3) * 0.5f, sun.flare_cos_min = cos_deg(cvar_value(4));
	sun.max_half = cvar_value(5) * 0.5f, sun.flare_cos_max = cos_deg(cvar_value(6));
	sun.max_alpha = cvar_value(7), sun.flare_fadein = ms(cvar_value(8)), sun.flare_fadeout = ms(cvar_value(9));
	for (int k = 0; k < 2; k++) {
		sun_effect_t *e = k ? &sun.glare : &sun.blind;
		int b = 10 + k * 5;
		e->cos_min = cos_deg(cvar_value(b)), e->cos_max = cos_deg(cvar_value(b + 1)), e->max = cvar_value(b + 2);
		e->fadein = ms(cvar_value(b + 3)), e->fadeout = ms(cvar_value(b + 4));
	}
	sun.valid = 1;
}

void R_SunClear(void)
{
	memset(&sun, 0, sizeof sun);
	float d[3] = {0.45f, 0.3f, 0.9f}; // 0x4dd040: without a sundirection
	float l = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
	for (int k = 0; k < 3; k++)
		sun.dir[k] = d[k] / l;
}

// at a map load (0x4dd3c0..0x4dd424): the direction, then the sky's sun file: its cvars set and the
// sun set up; a missing file warns and leaves no sun
void R_SunLoad(const bsp_t *b, const char *sunfile)
{
	R_SunClear();
	for (int i = 0; i < 20; i++)
		Cvar_Get(sun_cvars[i][0], sun_cvars[i][1], 0);
	char v[256];
	const char *e = strchr(b->entities, '{'); // worldspawn
	float a[3];
	if (e && Bsp_EntityValue(e, "sundirection", v, sizeof v) && sscanf(v, "%f %f %f", &a[0], &a[1], &a[2]) == 3) {
		float fwd[3];
		BG_AngleVectors(a, fwd, NULL, NULL);
		memcpy(sun.dir, fwd, sizeof fwd);
	}
	if (!sunfile || !*sunfile)
		return;
	char path[128];
	snprintf(path, sizeof path, "scripts/%s.sun", sunfile);
	char *text;
	if (FS_ReadFile(path, (void **)&text) < 0) {
		Com_Printf("^3WARNING: couldn't load sun file '%s'\n", path);
		return;
	}
	// name "value" pairs: only the sun's own cvars (0x16d8964 with the 20 names)
	for (char *p = text; *p;) {
		char name[64], value[256];
		int n = 0;
		if (sscanf(p, " %63s \"%255[^\"]\"%n", name, value, &n) == 2 && n > 0) {
			for (int i = 0; i < 20; i++)
				if (!Q_stricmp(name, sun_cvars[i][0]))
					Cvar_Set(sun_cvars[i][0], value);
			p += n;
		}
		char *nl = strchr(p, '\n');
		if (!nl)
			break;
		p = nl + 1;
	}
	FS_FreeFile(text);
	setup();
}

// 0x4d2d90: towards target by the elapsed ms over the fade's time (none: at once)
static float fade(float cur, float target, int in, int out, int dt)
{
	if (target > cur) {
		if (in > 0 && (cur += (float)dt / in) <= target)
			return cur;
	} else if (target < cur) {
		if (out > 0 && (cur -= (float)dt / out) >= target)
			return cur;
	}
	return target;
}

// 1 inside the max angle, 0 outside the min angle, linear between (dot = cos of the angle)
static float angle_factor(float dot, float cos_min, float cos_max)
{
	if (dot < cos_min)
		return 0;
	return dot >= cos_max ? 1 : (dot - cos_min) / (cos_max - cos_min);
}

// RB_TestFlare 0x4d9310: the fraction of a (2r + 1)^2 pixel square around the sun where nothing
// is nearer than the far plane. Ours: rays through a grid over it, traced against the world: open
// or ending on sky counts (ponytail: entities don't hide the sun, a grid of at most 9 x 9 rays)
static float visibility(const float eye[3], const float axis[3][3], float tx, float ty, int w, int h, float sx, float sy, int r)
{
	int n = r * 2 + 1;
	n = n > 65 ? 65 : n < 1 ? 1 : n;
	int x0 = (int)sx - n / 2, y0 = (int)sy - n / 2, steps = n < 9 ? n : 9, hits = 0, samples = 0;
	for (int j = 0; j < steps; j++)
		for (int i = 0; i < steps; i++) {
			int px = x0 + (steps > 1 ? i * (n - 1) / (steps - 1) : n / 2), py = y0 + (steps > 1 ? j * (n - 1) / (steps - 1) : n / 2);
			samples++;
			if (px < 0 || py < 0 || px >= w || py >= h)
				continue; // off the screen: counted as hidden (the original divides by the whole square)
			float nx = (2.0f * (px + 0.5f) / w - 1) * tx, ny = (1 - 2.0f * (py + 0.5f) / h) * ty, end[3];
			for (int k = 0; k < 3; k++)
				end[k] = eye[k] + (axis[0][k] + axis[1][k] * nx + axis[2][k] * ny) * 65536;
			trace_t tr;
			static const float zero[3];
			CM_BoxTrace(&tr, eye, end, zero, zero, 0, CONTENTS_SOLID, 0);
			hits += tr.fraction >= 1 || tr.surface_flags & SURF_SKY;
		}
	return samples ? (float)hits / samples : 0;
}

// this frame's sun pictures (the 640x480 virtual screen stretched over the window), drawn first
// of the 2D: the glare/blind cover, then the flare. r_drawSun off: no flare; r_flares off: none
int R_SunPics(const float eye[3], const float angles[3], float fov_x, float fov_y, int w, int h, int now, sun_pic_t *out)
{
	static cvar_t *draw_sun, *flares, *suntest;
	if (!draw_sun)
		draw_sun = Cvar_Get("r_drawSun", "1", CVAR_ARCHIVE), flares = Cvar_Get("r_flares", "1", CVAR_CHEAT),
		suntest = Cvar_Get("r_suntest", "0", CVAR_CHEAT);
	if (!sun.valid || !flares->integer)
		return 0;
	if (suntest->integer)
		setup();
	float axis[3][3];
	BG_AngleVectors(angles, axis[0], axis[1], axis[2]);
	float dot = axis[0][0] * sun.dir[0] + axis[0][1] * sun.dir[1] + axis[0][2] * sun.dir[2];
	float tx = tanf(fov_x * (float)M_PI / 360), ty = tanf(fov_y * (float)M_PI / 360);
	// the sun's place on the screen (a point at infinity: the direction alone)
	float fwd = dot, right = axis[1][0] * sun.dir[0] + axis[1][1] * sun.dir[1] + axis[1][2] * sun.dir[2],
	      up = axis[2][0] * sun.dir[0] + axis[2][1] * sun.dir[1] + axis[2][2] * sun.dir[2];
	float sx = 0, sy = 0;
	int on_screen = 0;
	if (fwd > 0) {
		sx = (1 + right / fwd / tx) * 0.5f * w, sy = (1 - up / fwd / ty) * 0.5f * h;
		on_screen = 1;
	}
	// the flare (0x4e81e0): added within its min angle; one already live keeps fading when not
	int r = (int)lrint(w * sun.sprite_size * (1 / 640.0) + 0x1p-30);
	float f = draw_sun->integer && *sun.flare && dot >= 0 ? angle_factor(dot, sun.flare_cos_min, sun.flare_cos_max) : 0;
	int added = f > 0 && on_screen && sx + r >= 0 && sx - r < w && sy + r >= 0 && sy - r < h;
	float vis = 0;
	if (added || sun.flare_live) {
		vis = added ? visibility(eye, axis, tx, ty, w, h, sx, sy, r) : 0;
		int dt = sun.flare_time ? now - sun.flare_time : 0;
		sun.intensity = fade(sun.intensity, vis, sun.flare_fadein, sun.flare_fadeout, dt);
		sun.flare_time = now;
		sun.flare_live = sun.intensity > 0;
	}
	// blind and glare (0x4e8270): by the angle times the sun's visibility this frame
	int dt = sun.effect_time ? now - sun.effect_time : 10;
	sun.effect_time = now;
	float level[2] = {0, 0};
	for (int k = 0; k < 2; k++) {
		const sun_effect_t *e = k ? &sun.glare : &sun.blind;
		float *cur = k ? &sun.glare_level : &sun.blind_level;
		if (!(e->max > 0))
			continue;
		*cur = fade(*cur, angle_factor(dot, e->cos_min, e->cos_max) * vis, e->fadein, e->fadeout, dt);
		level[k] = *cur * e->max;
	}
	int n = 0;
	if (level[0] > 0 || level[1] > 0) // one cover: dst * (1 - blind) + glare (state 0x10062)
		out[n++] = (sun_pic_t){.x = 0, .y = 0, .w = 640, .h = 480, .material = "libcod1/sun_cover",
				       .rgba = {level[1], level[1], level[1], level[0]}};
	if (added)
		sun.last_c = sun.max_alpha * f, sun.last_half = f * sun.max_half + sun.min_half;
	if (sun.intensity > 0 && on_screen && *sun.flare) {
		// 0x4d94b0: identityLight (0.5) * the flare's color in the vertex color (rgbGen vertex applies it
		// once more), its faded visibility as the alpha
		float half = sun.last_half * w / 640.0f, c = sun.last_c * 0.5f;
		out[n++] = (sun_pic_t){.x = (sx - half) * 640 / w, .y = (sy - half) * 480 / h, .w = 2 * half * 640 / w,
				       .h = 2 * half * 480 / h, .material = sun.flare, .rgba = {c, c, c, sun.intensity}};
	}
	return n;
}
