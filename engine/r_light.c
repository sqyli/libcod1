// libcod1 engine: model lighting as CoDMP.exe 1.1 does it, with GL fixed-function lights.
// Map data: lights (lump 30, 72-byte records; R_LoadLights 0x4db620), light indexes (lump 19:
// each render leaf lists the lights that reach it, a leading negative entry = the leaf sees the
// sky), render nodes/leafs (lumps 20/21) and the light vis cache (lump 32, 0x300000 bytes: a hash
// of grid corners -> visible lights + sky, R_LoadLightVisCache 0x4b7c00). Worldspawn keys
// (0x4dbf50) give the ambient and the sun's direct and diffuse (sky) colors.
// Per model (R_GetStaticLightContributions 0x4b6210): the leaf at its center lists the lights;
// the 8 corners of the 32x32x64 grid cell around it weight each light by visibility
// (trilinear) and give the sky's share. R_PickFinalLights 0x4b69f0 turns the sky into lights
// (r_diffuseSunQuality) and keeps the brightest r_maxEntLights; RB_EnableHWLights 0x4d64e0 and
// RB_SetupLight 0x4d63a0 load them into GL (ambient and diffuse scaled by the weight).
#include "r_light.h"
#include "cm.h"
#include "common.h"
#include <SDL3/SDL_iostream.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { L_PLANES = 2, L_LIGHT_INDEXES = 19, L_NODES = 20, L_LEAFS = 21, L_LIGHTS = 30, L_LIGHT_VIS = 32 };
#define VIS_BUCKETS 0x2000
#define VIS_BUCKET_SIZE 32
#define VIS_ENTRY 12 // in the file: u32 key, u8 status, u8 sky[5] per r_diffuseSunSteps - 1, u16 lights

int r_lightvis_misses;

static struct {
	light_t *lights;
	int num_lights;
	const light_t *sun;
	const int16_t *indexes;
	int num_indexes;
	const float *planes; // normal, dist
	const int32_t *nodes, *leafs;
	int num_planes, num_nodes, num_leafs;
	struct vis_entry {
		uint32_t key;
		uint8_t status, sky; // status 0 empty, 1 lit, 2 outside the world
		uint16_t lights;     // visible lights of the leaf's list; bit 15: sky
	} *vis; // VIS_BUCKETS x VIS_BUCKET_SIZE
	float ambient[3], sky[3], sky_lum;
} w;

static int sun_steps(void)
{
	int steps = Cvar_Get("r_diffuseSunSteps", "3", CVAR_ARCHIVE)->integer;
	return steps < 1 ? 1 : steps > 5 ? 5 : steps;
}

static const float lum_weights[3] = {0.299f, 0.587f, 0.114f};

static float lum(const float c[3]) { return c[0] * lum_weights[0] + c[1] * lum_weights[1] + c[2] * lum_weights[2]; }

// scales v so its largest component is 1 (0x430fd0); returns that component (0: v = 1 1 1)
static float normalize_max(float v[3])
{
	float m = v[0] > v[1] ? v[0] : v[1];
	m = m > v[2] ? m : v[2];
	if (m == 0) {
		v[0] = v[1] = v[2] = 1;
		return 0;
	}
	for (int i = 0; i < 3; i++)
		v[i] *= 1 / m;
	return m;
}

static void worldspawn(const bsp_t *b, float identity, float sun_direct[3])
{
	float ambient = 0, color[3] = {0, 0, 0}, frac = 0.5f, sun[3] = {0, 0, 0}, diffuse[3], sunlight = 1;
	int has_diffuse = 0;
	char v[1024];
	const char *e = strchr(b->entities, '{');
	if (!e)
		return;
	if (Bsp_EntityValue(e, "ambient", v, sizeof v)) {
		ambient = (float)atof(v);
		if (ambient > 2) {
			Com_Printf("^3WARNING: ambient too big, assuming it uses the old 0-255 scale instead of the proper 0-1 "
				   "scale (value = '%s')\n", v);
			ambient *= 4.0f / 255;
		}
	}
	if (Bsp_EntityValue(e, "_color", v, sizeof v))
		sscanf(v, "%f %f %f", &color[0], &color[1], &color[2]);
	if (Bsp_EntityValue(e, "diffuseFraction", v, sizeof v))
		frac = (float)atof(v);
	if (Bsp_EntityValue(e, "suncolor", v, sizeof v)) {
		sscanf(v, "%f %f %f", &sun[0], &sun[1], &sun[2]);
		normalize_max(sun);
	}
	if (Bsp_EntityValue(e, "sundiffusecolor", v, sizeof v)) {
		sscanf(v, "%f %f %f", &diffuse[0], &diffuse[1], &diffuse[2]);
		normalize_max(diffuse);
		has_diffuse = 1;
	}
	if (Bsp_EntityValue(e, "sunlight", v, sizeof v))
		sunlight = (float)atof(v);
	if (!has_diffuse)
		memcpy(diffuse, sun, sizeof diffuse);
	if (ambient != 0 && normalize_max(color) != 0)
		for (int i = 0; i < 3; i++)
			w.ambient[i] = identity * ambient * color[i];
	float total = (sunlight - ambient) * identity;
	for (int i = 0; i < 3; i++) {
		sun_direct[i] = sun[i] * (1 - frac) * total;
		w.sky[i] = diffuse[i] * frac * total;
	}
}

void R_LoadLights(const bsp_t *b)
{
	free(w.lights);
	free(w.vis);
	memset(&w, 0, sizeof w);
	r_lightvis_misses = 0;
	float identity = 1.0f / (1 << Cvar_Get("r_overBrightBits", "1", CVAR_ARCHIVE | CVAR_LATCH)->integer);
	float sun_direct[3] = {0, 0, 0};
	worldspawn(b, identity, sun_direct);

	int n, vis_len;
	const float *in = Bsp_Lump(b, L_LIGHTS, 72, &n);
	w.indexes = Bsp_Lump(b, L_LIGHT_INDEXES, 2, &w.num_indexes);
	w.planes = Bsp_Lump(b, L_PLANES, 16, &w.num_planes);
	w.nodes = Bsp_Lump(b, L_NODES, 36, &w.num_nodes);
	w.leafs = Bsp_Lump(b, L_LEAFS, 36, &w.num_leafs);
	// the cache as the map ships it, for the current r_diffuseSunSteps; corners it lacks are
	// traced on first use and added (0x4b5420)
	const uint8_t *vis = Bsp_Lump(b, L_LIGHT_VIS, 1, &vis_len);
	int steps = sun_steps();
	w.vis = calloc(VIS_BUCKETS * VIS_BUCKET_SIZE, sizeof *w.vis);
	if (vis && vis_len == VIS_BUCKETS * VIS_BUCKET_SIZE * VIS_ENTRY)
		for (int i = 0; i < VIS_BUCKETS * VIS_BUCKET_SIZE; i++, vis += VIS_ENTRY) {
			memcpy(&w.vis[i].key, vis, 4);
			w.vis[i].status = vis[4];
			w.vis[i].sky = vis[4 + steps];
			w.vis[i].lights = vis[10] | vis[11] << 8;
		}
	for (int i = 0; i < w.num_indexes; i++)
		if (w.indexes[i] >= n)
			w.num_indexes = 0; // ponytail: a bad index drops all lighting rather than per leaf
	w.lights = calloc(n ? n : 1, sizeof *w.lights);
	w.num_lights = n;
	for (int i = 0; i < n; i++, in += 18) {
		light_t *l = &w.lights[i];
		int32_t type;
		memcpy(&type, in, 4);
		float c[3] = {in[1] * identity, in[2] * identity, in[3] * identity};
		l->type = type;
		l->lum = lum(c);
		for (int k = 0; k < 3; k++)
			l->color[k] = l->lum != 0 ? c[k] * (1 / l->lum) : 0;
		l->spot_cutoff = 180;
		if (type == 1) { // the sun: direct part only, the sky is added per model
			memcpy(l->diffuse, sun_direct, sizeof l->diffuse);
			l->lum = lum(l->diffuse);
			w.sky_lum = lum(w.sky);
			memcpy(l->pos, in + 7, 12);
			l->att[0] = 1;
			w.sun = l;
			continue;
		}
		for (int k = 0; k < 3; k++)
			l->ambient[k] = c[k] * 0.1f, l->diffuse[k] = c[k] * 0.8f;
		memcpy(l->pos, in + 4, 12);
		l->pos[3] = 1;
		int32_t ex;
		switch (type) {
		case 2:
			l->att[2] = 1;
			break;
		case 3:
			l->att[1] = in[10];
			break;
		case 4:
			l->att[2] = in[10], l->att[0] = in[11];
			break;
		case 5:
			l->att[2] = 1;
			l->spot_cutoff = acosf(in[10]) * (float)(180 / M_PI);
			memcpy(&ex, in + 11, 4);
			l->spot_exp = (float)ex;
			break;
		case 7:
			l->att[2] = in[10], l->att[0] = in[11];
			l->spot_cutoff = acosf(in[12]) * (float)(180 / M_PI);
			memcpy(&ex, in + 13, 4);
			l->spot_exp = (float)ex;
			break;
		}
		if (type == 5 || type == 7)
			for (int k = 0; k < 3; k++)
				l->spot_dir[k] = -in[7 + k];
	}
}

// `dumplightvis <file>`: the vis cache as the original holds it in memory (0xca28d0, 8-byte
// entries), for tests/lightvis_check.sh
static void dump_light_vis_f(void)
{
	SDL_IOStream *f = Cmd_Argc() == 2 && w.vis ? SDL_IOFromFile(Cmd_Argv(1), "wb") : NULL;
	if (!f) {
		Com_Printf("usage: dumplightvis <file> (with a map loaded)\n");
		return;
	}
	for (int i = 0; i < VIS_BUCKETS * VIS_BUCKET_SIZE; i++) {
		uint8_t e[8];
		memcpy(e, &w.vis[i].key, 4);
		e[4] = w.vis[i].status, e[5] = w.vis[i].sky;
		e[6] = w.vis[i].lights & 0xff, e[7] = w.vis[i].lights >> 8;
		SDL_WriteIO(f, e, 8);
	}
	SDL_CloseIO(f);
}

void R_LightInit(void) { Cmd_AddCommand("dumplightvis", dump_light_vis_f); }

// render tree walk (0x50b390): on the plane goes to the back
static const int32_t *point_leaf(const float p[3])
{
	int n = 0;
	for (int guard = 0; n >= 0 && guard < w.num_nodes; guard++) {
		const int32_t *node = w.nodes + n * 9;
		if ((uint32_t)node[0] >= (uint32_t)w.num_planes)
			return NULL;
		const float *pl = w.planes + node[0] * 4;
		n = pl[0] * p[0] + pl[1] * p[1] + pl[2] * p[2] - pl[3] <= 0 ? node[2] : node[1];
	}
	return n < 0 && -1 - n < w.num_leafs ? w.leafs + (-1 - n) * 9 : NULL;
}

static uint32_t reverse_byte_bits(uint32_t v) // each byte's bits mirrored, byte order kept (0x4b4de0)
{
	uint32_t r = 0;
	for (int i = 0; i < 32; i++)
		if (v & 1u << i)
			r |= 1u << ((i & ~7) | (7 - (i & 7)));
	return r;
}

// Vec3NormalizeFast 0x42dd30: Q3's inverse square root, one Newton step; the x87 sums and
// products run at double (53-bit), stored to floats where the original stores
static void normalize_fast(float v[3])
{
	float d = (float)((double)v[0] * v[0] + (double)v[1] * v[1] + (double)v[2] * v[2]), h = (float)(d * 0.5), r;
	int32_t i;
	memcpy(&i, &d, 4);
	i = 0x5f3759df - (i >> 1);
	memcpy(&r, &i, 4);
	r = (float)((1.5 - (double)r * r * h) * r);
	for (int k = 0; k < 3; k++)
		v[k] = (float)((double)r * v[k]);
}

// a * s + c with the x87's single rounding (fld, fmul, fadd, fstp)
static float madd(float a, float s, float c) { return (float)((double)a * s + c); }

// does the sky (or nothing) end a trace up/out from start? (0x4b4f20, the sky fan)
static int reaches_sky(const float start[3], const float end[3])
{
	static const float zero[3] = {0, 0, 0};
	trace_t tr;
	CM_BoxTrace(&tr, start, end, zero, zero, 0, 0x2001, 0);
	if (tr.startsolid)
		return tr.contents >> 11 & 1;
	return tr.fraction == 1 || tr.surface_flags & 4;
}

// a corner the cache lacks (0x4b5190), seen from the corner's world position: outside unless it
// is in the world and sees `center` (the model asking first: later models get its answer)
static void trace_corner(struct vis_entry *e, const float c[3], const float center[3], int count,
			 const light_t *const *lights, int steps)
{
	static const float zero[3] = {0, 0, 0};
	const int32_t *leaf = point_leaf(c);
	e->status = 2, e->sky = 0, e->lights = 0;
	if (!leaf || leaf[0] < 0)
		return;
	float d[3] = {center[0] - c[0], center[1] - c[1], center[2] - c[2]}, start[3], end[3];
	normalize_fast(d);
	for (int k = 0; k < 3; k++)
		start[k] = madd(d[k], 0.01f, c[k]);
	if (CM_BoxSightTrace(0, center, start, zero, zero, 0, 0x2001, 0)) // sic: from the center to the corner
		return;
	for (int i = 0; i < count; i++) {
		const light_t *l = lights[i];
		if (l->pos[3] == 0) { // a direction: the sky must end the trace
			for (int k = 0; k < 3; k++)
				start[k] = madd(l->pos[k], 0.1f, c[k]), end[k] = madd(l->pos[k], 32768.0f, c[k]);
			if (reaches_sky(start, end))
				e->lights |= 1 << i;
			continue;
		}
		for (int k = 0; k < 3; k++)
			d[k] = l->pos[k] - c[k];
		normalize_fast(d);
		for (int k = 0; k < 3; k++)
			start[k] = madd(d[k], 0.1f, c[k]);
		trace_t tr;
		CM_BoxTrace(&tr, start, l->pos, zero, zero, 0, 0x2001, 0);
		if (!tr.startsolid && tr.fraction >= 1)
			e->lights |= 1 << i;
	}
	if (leaf[8] && w.indexes[leaf[7]] < 0) { // the leaf sees the sky: a fan of traces up (0x4b4ff0)
		float step = steps > 3 ? 16384 : 32768, half = step * 0.5f * (steps - 1);
		for (float dy = -half; dy <= half; dy += step)
			for (float dx = -half; dx <= half; dx += step) {
				start[0] = madd(dx, 6.1035155e-07f, c[0]), start[1] = madd(dy, 6.1035155e-07f, c[1]);
				start[2] = (float)((double)c[2] + 0.1f);
				end[0] = dx + c[0], end[1] = dy + c[1], end[2] = c[2] + 32768.0f;
				if (reaches_sky(start, end))
					e->lights |= 0x8000, e->sky += 2;
			}
	}
	e->status = 1;
}

// light vis cache (0x4b5420): visible light bits of the leaf's list, -1 outside the world. The
// key holds x, y and the cluster; z only picks the bucket
static int corner_vis(const int cell[3], int cluster, const float center[3], int count, const light_t *const *lights,
		      int steps, int *sky)
{
	int x = cell[0], y = cell[1], z = cell[2];
	uint32_t key = ((uint32_t)(x & 0x3ff) | (uint32_t)y << 10) << 12 | ((uint32_t)cluster & 0xfff);
	uint32_t bucket = (reverse_byte_bits((uint32_t)z) + (uint32_t)y * 0xc41 - (uint32_t)x * 0xc3d) & (VIS_BUCKETS - 1);
	struct vis_entry *e = w.vis + bucket * VIS_BUCKET_SIZE;
	int i = 0;
	for (; i < VIS_BUCKET_SIZE && e[i].status; i++)
		if (e[i].key == key) {
			*sky = e[i].sky;
			return e[i].status == 1 ? e[i].lights : -1;
		}
	r_lightvis_misses++;
	if (i == VIS_BUCKET_SIZE) { // full: the oldest goes
		memmove(e + 1, e, (VIS_BUCKET_SIZE - 1) * sizeof *e);
		i = 0;
	}
	float c[3] = {(float)((x - 0x1000) * 32), (float)((y - 0x1000) * 32), (float)((z - 0x800) * 64)};
	e[i].key = key;
	trace_corner(&e[i], c, center, count, lights, steps);
	*sky = e[i].sky;
	return e[i].status == 1 ? e[i].lights : -1;
}

// lights reaching p with their visibility weights, and the sky's share (0x4b6210)
static int static_contributions(const float p[3], const light_t **lights, float *weights, float *sky)
{
	*sky = 0;
	const int32_t *leaf = point_leaf(p);
	if (!leaf || !w.num_indexes)
		return 0;
	int cluster = leaf[0], first = leaf[7], count = leaf[8], sees_sky = 0;
	if (first < 0 || count < 0 || (int64_t)first + count > w.num_indexes)
		return 0;
	if (count && w.indexes[first] < 0)
		first++, count--, sees_sky = 1;
	if (count > 15)
		count = 15;
	if (cluster < 0) { // outside: the sun alone, fully
		if (!w.sun)
			return 0;
		lights[0] = w.sun, weights[0] = 1, *sky = 1;
		return 1;
	}
	if (!count && !sees_sky)
		return 0;
	for (int i = 0; i < count; i++)
		lights[i] = &w.lights[w.indexes[first + i]], weights[i] = 0;

	int steps = sun_steps();
	float sky_scale = 0.5f / (steps * steps);
	int cell[3];
	float frac[3][2];
	for (int k = 0; k < 3; k++) {
		int shift = k == 2 ? 6 : 5;
		float v = p[k] + 131072.0f;
		cell[k] = (int)floor(v) >> shift;
		frac[k][1] = v * (1.0f / (1 << shift)) - (float)cell[k];
		frac[k][0] = 1 - frac[k][1];
	}
	float total = 0;
	for (int c = 0; c < 8; c++) {
		int bx = c & 1, by = c >> 1 & 1, bz = c >> 2 & 1, sky_hits;
		int corner[3] = {cell[0] + bx, cell[1] + by, cell[2] + bz};
		int mask = corner_vis(corner, cluster, p, count, lights, steps, &sky_hits);
		if (mask < 0)
			continue;
		float f = frac[1][by] * frac[2][bz] * frac[0][bx];
		total += f;
		*sky += (float)sky_hits * f * sky_scale;
		for (int i = 0; i < count; i++)
			if (mask & 1 << i)
				weights[i] += f;
	}
	if (total < 0.98f && total != 0) {
		float s = 1 / total;
		if (*sky != 0)
			*sky *= s;
		for (int i = 0; i < count; i++)
			if (weights[i] != 0)
				weights[i] = lights[i] == w.sun ? 1 - total + weights[i] : s * weights[i];
	}
	if (sees_sky && *sky < 0.25f)
		*sky = 0.25f;
	return count;
}

// brightness of l at p for the sort (0x4b5e30)
static float intensity(const light_t *l, const float p[3], int overbright)
{
	float i = l->lum * (float)(1 << overbright);
	if (l->pos[3] == 0)
		return i;
	float a = l->att[0];
	if (l->att[1] != 0 || l->att[2] != 0) {
		float d[3] = {l->pos[0] - p[0], l->pos[1] - p[1], l->pos[2] - p[2]};
		float d2 = d[0] * d[0] + d[1] * d[1] + d[2] * d[2];
		a += d2 * l->att[2];
		if (l->att[1] != 0)
			return i / (sqrtf(d2) * l->att[1] + a);
	}
	return i / a;
}

static void sky_light(light_t *l, float ambient, float diffuse, float up)
{
	*l = (light_t){.type = 8, .lum = w.sky_lum, .pos = {0, 0, up, 0}, .spot_cutoff = 180};
	memcpy(l->color, w.sky, sizeof l->color);
	for (int k = 0; k < 3; k++)
		l->ambient[k] = w.sky[k] * ambient, l->diffuse[k] = w.sky[k] * diffuse;
}

void R_SetupStaticModelLighting(const float center[3], ent_light_t *e)
{
	static cvar_t *fullbright, *sun_quality, *max_lights, *overbright_bits, *min_intensity; // called per entity
	if (!fullbright) {
		fullbright = Cvar_Get("r_entFullbright", "0", CVAR_CHEAT);
		sun_quality = Cvar_Get("r_diffuseSunQuality", "2", CVAR_ARCHIVE);
		max_lights = Cvar_Get("r_maxEntLights", "8", CVAR_ARCHIVE);
		overbright_bits = Cvar_Get("r_overBrightBits", "1", CVAR_ARCHIVE | CVAR_LATCH);
		min_intensity = Cvar_Get("r_minEntLightIntensity", "0.02", CVAR_ARCHIVE);
	}
	memset(e, 0, sizeof *e);
	if (!w.num_indexes || fullbright->integer) {
		e->fullbright = 1; // lighting off: glColor identityLight
		return;
	}
	const light_t *cand[16 + 2];
	float weight[16 + 2], sky;
	int n = static_contributions(center, cand, weight, &sky);

	int quality = sun_quality->integer;
	quality = quality < 0 ? 0 : quality > 2 ? 2 : quality;
	int max = max_lights->integer;
	// ponytail: the original keeps 8 and merges those past r_maxEntLights into one (R_MergeLights
	// 0x4b5ed0); we keep r_maxEntLights. Same with the stock 8
	max = max < quality + 1 ? quality + 1 : max > MAX_ENT_LIGHTS ? MAX_ENT_LIGHTS : max;
	if (sky != 0 && w.sky_lum != 0 && quality) {
		if (quality == 1 || max < n) {
			sky_light(&e->sky[0], 0.5f, 0.5f, 1);
			cand[n] = &e->sky[0], weight[n++] = sky;
		} else { // 0.75 ambient + 0.25 from above, -0.25 from below: 0.5..1 of the sky
			sky_light(&e->sky[0], 0.75f, 0.25f, 1);
			sky_light(&e->sky[1], 0, -0.25f, -1);
			e->sky[1].lum = w.sky_lum * -0.25f; // negative: always kept
			cand[n] = &e->sky[0], weight[n++] = sky;
			cand[n] = &e->sky[1], weight[n++] = sky;
		}
		sky = 0;
	}

	int overbright = overbright_bits->integer;
	float min = min_intensity->value, key[MAX_ENT_LIGHTS];
	for (int i = 0; i < n; i++) {
		if (weight[i] == 0)
			continue;
		float k = 1e19f;
		if (cand[i]->lum >= 0) {
			k = intensity(cand[i], center, overbright) * weight[i];
			if (cand[i]->type == 1 || cand[i]->type == 8)
				k += (float)(1 << overbright) * w.sky_lum * sky;
			if (k < min)
				continue;
		}
		int at = 0; // brightest first, ahead of equal ones
		while (at < e->num && key[at] > k)
			at++;
		if (at >= max)
			continue;
		int last = e->num < max ? e->num : max - 1;
		for (int j = last; j > at; j--)
			key[j] = key[j - 1], e->lights[j] = e->lights[j - 1], e->weights[j] = e->weights[j - 1];
		key[at] = k, e->lights[at] = cand[i], e->weights[at] = weight[i];
		if (e->num < max)
			e->num++;
	}
	for (int k = 0; k < 3; k++)
		e->ambient[k] = w.ambient[k] + w.sky[k] * sky;
}

void R_LightVertex(const ent_light_t *e, const float pos[3], const float normal[3], float out[3])
{
	if (e->fullbright) {
		out[0] = out[1] = out[2] = 1.0f / (1 << Cvar_Get("r_overBrightBits", "1", CVAR_ARCHIVE | CVAR_LATCH)->integer);
		return;
	}
	float c[3] = {e->ambient[0], e->ambient[1], e->ambient[2]};
	for (int i = 0; i < e->num; i++) {
		const light_t *l = e->lights[i];
		float L[3], att = 1;
		if (l->pos[3] == 0) {
			memcpy(L, l->pos, sizeof L);
		} else {
			for (int k = 0; k < 3; k++)
				L[k] = l->pos[k] - pos[k];
			float d = sqrtf(L[0] * L[0] + L[1] * L[1] + L[2] * L[2]);
			att = l->att[0] + l->att[1] * d + l->att[2] * d * d;
			att = att > 0 ? 1 / att : 0;
		}
		float len = sqrtf(L[0] * L[0] + L[1] * L[1] + L[2] * L[2]);
		if (len > 0)
			for (int k = 0; k < 3; k++)
				L[k] /= len;
		if (l->spot_cutoff != 180) {
			const float *s = l->spot_dir;
			float sl = sqrtf(s[0] * s[0] + s[1] * s[1] + s[2] * s[2]);
			float d = sl > 0 ? -(L[0] * s[0] + L[1] * s[1] + L[2] * s[2]) / sl : 0;
			att *= d < cosf(l->spot_cutoff * (float)(M_PI / 180)) ? 0 : powf(d > 0 ? d : 0, l->spot_exp);
		}
		float nl = normal[0] * L[0] + normal[1] * L[1] + normal[2] * L[2];
		nl = nl > 0 ? nl : 0;
		for (int k = 0; k < 3; k++)
			c[k] += att * e->weights[i] * (l->ambient[k] + nl * l->diffuse[k]);
	}
	for (int k = 0; k < 3; k++)
		out[k] = c[k] < 0 ? 0 : c[k] > 1 ? 1 : c[k];
}
