// libcod1 engine: effects. The original's EffectsCore (CoDMP.exe 0x48c000..0x4a3000) is Raven's FX
// system: an effect file (fx/*.efx, GenericParser2 text) lists up to 24 primitives
// (CFxScheduler::ParseEffect 0x4931b0, CPrimitiveTemplate::ParsePrimitive 0x49d8b0), PlayEffect
// 0x493870 spawns `count` of each now or after their delay, CreateEffect 0x494050 rolls one's
// values, and every frame each one moves and fades (CParticle and kin, 0x48dd30..0x491500) until its
// life ends. Ours keeps their behaviour and their order of random rolls, not their layout.
#include "fx.h"
#include "cm.h"
#include "common.h"
#include "q_math.h"
#include "renderer.h"
#include "snd.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { // CFxScheduler::ParseEffect's primitive names
	P_PARTICLE = 1, P_LINE, P_TAIL, P_CYLINDER, P_EMITTER, P_SOUND, P_DECAL, P_ORIENTED, P_ELECTRICITY,
	P_RUNNER, P_LIGHT, P_CAMERA_SHAKE, P_FLASH
};

// interpolation flags of a value group (CPrimitiveTemplate 0x49b3e0): alpha bits 0-3, rgb 4-7,
// size 8-11, length 12-15, size2 16-19
#define G_LINEAR 1
#define G_RAND 2
#define G_NONLINEAR 4
#define G_WAVE 8
#define G_CLAMP 12
#define G_PARM 12
enum { SH_ALPHA = 0, SH_RGB = 4, SH_SIZE = 8, SH_LENGTH = 12, SH_SIZE2 = 16 };
// flags (0x49bb30)
#define F_DEPTH_HACK 0x100000
#define F_RELATIVE 0x200000
#define F_USE_MODEL 0x1000000
#define F_USE_PHYSICS 0x2000000
#define F_USE_ALPHA 0x8000000
#define F_EMIT_FX 0x10000000
#define F_DEATH_FX 0x20000000
#define F_IMPACT_KILLS 0x40000000
#define F_IMPACT_FX 0x80000000u
// spawnFlags (0x49be30)
#define S_ORG_ON_SPHERE 1
#define S_AXIS_FROM_SPHERE 2
#define S_ORG_ON_CYLINDER 4
#define S_ORG2_FROM_TRACE 0x10
#define S_TRACE_IMPACT_FX 0x20
#define S_ORG2_IS_OFFSET 0x40
#define S_CHEAP_ORG 0x100
#define S_CHEAP_ORG2 0x200
#define S_ABSOLUTE_VEL 0x400
#define S_ABSOLUTE_ACCEL 0x800
#define S_RAND_ROT_FWD 0x1000
#define S_EVEN_DISTRIBUTION 0x2000
#define S_RGB_COMPONENTS 0x4000

#define MAX_PRIMS 24 // per effect
#define MAX_LIST 16  // names in a list
#define MAX_LIVE 2048
#define MAX_SCHEDULED 512

typedef struct {
	float min, max;
} range_t;

typedef struct {
	int n;
	char name[MAX_LIST][64];
} names_t;

typedef struct {
	int n, id[MAX_LIST];
} ids_t;

typedef struct {
	int type, cullrange, nonuniform;
	uint32_t flags, spawn;
	range_t delay, count, life, radius, height, rotation, rotation_delta, gravity, density, variance, bounce;
	range_t origin[3], origin2[3], angle[3], angle_delta[3], vel[3], accel[3];
	range_t rgb_start[3], rgb_end[3], rgb_parm, alpha_start, alpha_end, alpha_parm, size_start, size_end, size_parm,
	    size2_start, size2_end, size2_parm, length_start, length_end, length_parm;
	float mins[3], maxs[3];
	names_t shaders, models, sounds;
	ids_t impact_fx, death_fx, emit_fx, play_fx;
} template_t;

typedef struct {
	char name[64]; // lower case, no extension; "" = free
	int num_prims;
	template_t *prims[MAX_PRIMS];
} effect_t;

typedef struct { // one live primitive
	int type;
	uint32_t flags;
	int start, end;
	float org[3], vel[3], accel[3], org2[3], axis[3][3];
	float bounce, mins[3], maxs[3];
	float size_s, size_e, size_p, size2_s, size2_e, size2_p, alpha_s, alpha_e, alpha_p, len_s, len_e, len_p;
	float rgb_s[3], rgb_e[3], rgb_p;
	float rotation, rotation_delta;
	float angles[3], angle_delta[3];
	const char *shader, *model;
	int impact_fx, death_fx, emit_fx;
	float density, variance, step, old_org[3], old_vel[3], bolt_old[3]; // bolt_old: 0x154
	int last_emit, garbage; // garbage: 0x154 holds the stack leftovers (emit)
	int bolted; // relative to bolt: org, vel and accel in its tag's space
	fx_bolt_t bolt;
	// this frame's
	float size, size2, length, rgb[3], alpha, world[3], world2[3];
} prim_t;

typedef struct {
	int time, id, prim;
	float org[3], axis[3][3];
	int bolted;
	fx_bolt_t bolt;
} scheduled_t;

static struct {
	effect_t effects[FX_MAX_EFFECTS];
	prim_t live[MAX_LIVE];
	int num_live;
	scheduled_t sched[MAX_SCHEDULED];
	int num_sched, spawned;
	int time, frame_time; // ms (FX_AdjustTime: mTime, mFrameTime)
	float view[3], view_axis[3][3];
	unsigned seed;
	fx_mark_fn mark;
} fx;

// MSVC's rand(): the original rolls with the C library's
static int fx_rand(void)
{
	fx.seed = fx.seed * 214013 + 2531011;
	return (fx.seed >> 16) & 0x7fff;
}
static float flrand(float min, float max) { return fx_rand() / 32768.0f * (max - min) + min; }
static float crandom(void) { return 2 * (fx_rand() / 32768.0f) - 1; }
// a range's value: its minimum when it has no spread (no roll), else a roll
static float roll(range_t r) { return r.min == r.max ? r.min : flrand(r.min, r.max); }
static int pick(int n) { return n ? (int)(fx_rand() * n) >> 15 : -1; } // FUN_00492780

static float normalize(float v[3])
{
	float l = sqrtf(DotProduct(v, v));
	if (l) {
		float i = 1 / l;
		v[0] *= i, v[1] *= i, v[2] *= i;
	}
	return l;
}
// Q3's MakeNormalVectors (0x42e1b0)
static void normal_vectors(const float fwd[3], float right[3], float up[3])
{
	right[1] = -fwd[0], right[2] = fwd[1], right[0] = fwd[2];
	float d = -DotProduct(right, fwd);
	for (int k = 0; k < 3; k++)
		right[k] += d * fwd[k];
	normalize(right);
	CrossProduct(right, fwd, up);
}
// Q3's RotatePointAroundVector (0x42df30): point turned degrees around dir
static void rotate_around(float out[3], const float dir[3], const float point[3], float degrees)
{
	float a = degrees * (float)M_PI / 180, c = cosf(a), s = sinf(a), d = DotProduct(dir, point), x[3];
	CrossProduct(dir, point, x);
	for (int k = 0; k < 3; k++)
		out[k] = point[k] * c + x[k] * s + dir[k] * d * (1 - c);
}
static void angles_axis(const float angles[3], float axis[3][3]) { R_AnglesToAxis(angles, axis); }
// Q3's vectoangles (0x42e470)
static void vec_angles(const float v[3], float angles[3])
{
	float yaw = 0, pitch = v[2] > 0 ? 90 : 270;
	if (v[0] || v[1]) {
		yaw = atan2f(v[1], v[0]) * 180 / (float)M_PI;
		yaw += yaw < 0 ? 360 : 0;
		pitch = atan2f(v[2], sqrtf(v[0] * v[0] + v[1] * v[1])) * 180 / (float)M_PI;
		pitch += pitch < 0 ? 360 : 0;
	}
	angles[0] = -pitch, angles[1] = yaw, angles[2] = 0;
}

// ---- parsing (GenericParser2 text: "key value" lines, "name { }" groups, "name [ ]" lists)

enum { IT_END, IT_VALUE, IT_GROUP, IT_LIST };

static void skip_space(const char **p)
{
	for (;;) {
		while (**p && (unsigned char)**p <= ' ')
			(*p)++;
		if ((*p)[0] == '/' && (*p)[1] == '/')
			while (**p && **p != '\n')
				(*p)++;
		else
			return;
	}
}

// the next item of a group: its key and value (the rest of its line), or a group or list that
// opens on the same or a later line
static int next_item(const char **p, char *key, int ksize, char *val, int vsize)
{
	skip_space(p);
	if (!**p || **p == '}' || **p == ']') {
		if (**p)
			(*p)++;
		return IT_END;
	}
	int n = 0;
	while (**p && (unsigned char)**p > ' ' && **p != '{' && **p != '[')
		key[n < ksize - 1 ? n++ : n] = *(*p)++;
	key[n] = 0;
	while (**p == ' ' || **p == '\t' || **p == '\r')
		(*p)++;
	*val = 0;
	if (**p && **p != '\n' && **p != '{' && **p != '[' && !((*p)[0] == '/' && (*p)[1] == '/')) {
		n = 0;
		while (**p && **p != '\n')
			val[n < vsize - 1 ? n++ : n] = *(*p)++;
		while (n && (unsigned char)val[n - 1] <= ' ')
			n--;
		val[n] = 0;
		return IT_VALUE;
	}
	const char *q = *p;
	skip_space(&q);
	if (*q == '{' || *q == '[') {
		*p = q + 1;
		return *q == '{' ? IT_GROUP : IT_LIST;
	}
	return IT_VALUE;
}

// a list's next entry (one per line); 0 at its end
static int next_entry(const char **p, char *out, int size)
{
	skip_space(p);
	if (!**p || **p == ']') {
		if (**p)
			(*p)++;
		return 0;
	}
	int n = 0;
	while (**p && **p != '\n' && **p != ']')
		out[n < size - 1 ? n++ : n] = *(*p)++;
	while (n && (unsigned char)out[n - 1] <= ' ')
		n--;
	out[n] = 0;
	return 1;
}

static void skip_block(const char **p, int type)
{
	char k[64], v[256];
	if (type == IT_LIST)
		while (next_entry(p, v, sizeof v))
			;
	else if (type == IT_GROUP)
		for (int t; (t = next_item(p, k, sizeof k, v, sizeof v)) != IT_END;)
			skip_block(p, t);
}

// "min [max]"
static void parse_range(const char *s, range_t *r)
{
	float a, b;
	int n = sscanf(s, "%f %f", &a, &b);
	if (n >= 1)
		r->min = a, r->max = n == 2 ? b : a;
}

// "x y z [x2 y2 z2]" (0x49b360)
static void parse_vec(const char *s, range_t r[3])
{
	float v[6];
	int n = sscanf(s, "%f %f %f %f %f %f", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]);
	if (n != 3 && n != 6)
		return;
	for (int k = 0; k < 3; k++)
		r[k].min = v[k], r[k].max = v[n == 6 ? k + 3 : k];
}

static uint32_t parse_interp(const char *s)
{
	static const struct {
		const char *name;
		uint32_t bits;
	} names[] = {{"linear", G_LINEAR}, {"nonlinear", G_NONLINEAR}, {"wave", G_WAVE}, {"random", G_RAND}, {"clamp", G_CLAMP}};
	uint32_t f = 0;
	char w[4][32] = {{0}};
	int n = sscanf(s, "%31s %31s %31s %31s", w[0], w[1], w[2], w[3]);
	for (int i = 0; i < n; i++)
		for (size_t j = 0; j < sizeof names / sizeof *names; j++)
			if (!Q_stricmp(w[i], names[j].name))
				f |= names[j].bits;
	return f;
}

static uint32_t parse_flags(const char *s, int spawn)
{
	static const struct {
		const char *name;
		uint32_t bits;
	} flags[] = {{"useModel", F_USE_MODEL}, {"useBBox", 0x4000000}, {"usePhysics", F_USE_PHYSICS}, {"impactKills", F_IMPACT_KILLS},
		     {"impactFx", F_IMPACT_FX}, {"deathFx", F_DEATH_FX}, {"useAlpha", F_USE_ALPHA}, {"emitFx", F_EMIT_FX},
		     {"depthHack", F_DEPTH_HACK}, {"relative", F_RELATIVE}, {"setShaderTime", 0x400000}, {"continualLighting", 0x800000}},
	  spawns[] = {{"org2fromTrace", S_ORG2_FROM_TRACE}, {"traceImpactFx", S_TRACE_IMPACT_FX}, {"org2isOffset", S_ORG2_IS_OFFSET},
		      {"cheapOrgCalc", S_CHEAP_ORG}, {"cheapOrg2Calc", S_CHEAP_ORG2}, {"absoluteVel", S_ABSOLUTE_VEL},
		      {"absoluteAccel", S_ABSOLUTE_ACCEL}, {"orgOnSphere", S_ORG_ON_SPHERE}, {"orgOnCylinder", S_ORG_ON_CYLINDER},
		      {"axisFromSphere", S_AXIS_FROM_SPHERE}, {"randrotaroundfwd", S_RAND_ROT_FWD}, {"evenDistribution", S_EVEN_DISTRIBUTION},
		      {"rgbComponentInterpolation", S_RGB_COMPONENTS}, {"affectedByWind", 0x10000}, {"lessAttenuation", 0x20000}};
	uint32_t f = 0;
	char w[64];
	for (int n; sscanf(s, "%63s%n", w, &n) == 1; s += n)
		for (size_t j = 0; j < (spawn ? sizeof spawns / sizeof *spawns : sizeof flags / sizeof *flags); j++)
			if (!Q_stricmp(w, spawn ? spawns[j].name : flags[j].name))
				f |= spawn ? spawns[j].bits : flags[j].bits;
	return f;
}

// start/end/parm/flags of a value group; vec: rgb's three channels
static void parse_group(const char **p, template_t *t, range_t *start, range_t *end, range_t *parm, int shift, int vec)
{
	char k[64], v[256];
	for (int type; (type = next_item(p, k, sizeof k, v, sizeof v)) != IT_END;) {
		if (type != IT_VALUE)
			skip_block(p, type);
		else if (!Q_stricmp(k, "start"))
			vec ? parse_vec(v, start) : parse_range(v, start);
		else if (!Q_stricmp(k, "end"))
			vec ? parse_vec(v, end) : parse_range(v, end);
		else if (!Q_stricmp(k, "parm") || !Q_stricmp(k, "parms"))
			parse_range(v, parm);
		else if (!Q_stricmp(k, "flags") || !Q_stricmp(k, "flag"))
			t->flags |= parse_interp(v) << shift;
	}
}

static void parse_names(const char **p, names_t *l)
{
	char v[256];
	while (next_entry(p, v, sizeof v))
		if (l->n < MAX_LIST)
			SDL_strlcpy(l->name[l->n++], v, sizeof l->name[0]);
}

static void parse_ids(const char **p, ids_t *l)
{
	char v[256];
	while (next_entry(p, v, sizeof v)) {
		int id = FX_Register(v);
		if (id && l->n < MAX_LIST)
			l->id[l->n++] = id;
	}
}

// CPrimitiveTemplate's defaults (0x49a460)
static void template_defaults(template_t *t)
{
	memset(t, 0, sizeof *t);
	t->count = t->life = t->radius = t->height = t->variance = (range_t){1, 1};
	t->density = (range_t){10, 10};
	for (int k = 0; k < 3; k++)
		t->rgb_start[k] = t->rgb_end[k] = (range_t){1, 1};
	t->alpha_start = t->alpha_end = t->size_start = t->size_end = t->size2_start = t->size2_end = t->length_start =
	    t->length_end = (range_t){1, 1};
}

static void parse_primitive(const char **p, template_t *t)
{
	char k[64], v[256];
	for (int type; (type = next_item(p, k, sizeof k, v, sizeof v)) != IT_END;) {
		if (type == IT_LIST) {
			if (!Q_stricmp(k, "shaders") || !Q_stricmp(k, "shader"))
				parse_names(p, &t->shaders);
			else if (!Q_stricmp(k, "models") || !Q_stricmp(k, "model")) {
				parse_names(p, &t->models);
				t->flags |= F_USE_MODEL;
			} else if (!Q_stricmp(k, "sounds") || !Q_stricmp(k, "sound"))
				parse_names(p, &t->sounds);
			else if (!Q_stricmp(k, "impactfx"))
				parse_ids(p, &t->impact_fx);
			else if (!Q_stricmp(k, "deathfx"))
				parse_ids(p, &t->death_fx);
			else if (!Q_stricmp(k, "emitfx"))
				parse_ids(p, &t->emit_fx);
			else if (!Q_stricmp(k, "playfx"))
				parse_ids(p, &t->play_fx);
			else
				skip_block(p, type);
		} else if (type == IT_GROUP) {
			if (!Q_stricmp(k, "rgb"))
				parse_group(p, t, t->rgb_start, t->rgb_end, &t->rgb_parm, SH_RGB, 1);
			else if (!Q_stricmp(k, "alpha"))
				parse_group(p, t, &t->alpha_start, &t->alpha_end, &t->alpha_parm, SH_ALPHA, 0);
			else if (!Q_stricmp(k, "size") || !Q_stricmp(k, "width"))
				parse_group(p, t, &t->size_start, &t->size_end, &t->size_parm, SH_SIZE, 0);
			else if (!Q_stricmp(k, "size2") || !Q_stricmp(k, "width2"))
				parse_group(p, t, &t->size2_start, &t->size2_end, &t->size2_parm, SH_SIZE2, 0);
			else if (!Q_stricmp(k, "length") || !Q_stricmp(k, "height"))
				parse_group(p, t, &t->length_start, &t->length_end, &t->length_parm, SH_LENGTH, 0);
			else
				skip_block(p, type);
		} else {
			static const struct {
				const char *key;
				size_t ofs;
				int vec;
			} keys[] = {
#define K(name, field, vec) {name, offsetof(template_t, field), vec}
			    K("count", count, 0), K("life", life, 0), K("delay", delay, 0), K("bounce", bounce, 0),
			    K("intensity", bounce, 0), K("angle", angle, 1), K("angles", angle, 1), K("angleDelta", angle_delta, 1),
			    K("velocity", vel, 1), K("vel", vel, 1), K("acceleration", accel, 1), K("accel", accel, 1),
			    K("gravity", gravity, 0), K("density", density, 0), K("variance", variance, 0), K("origin", origin, 1),
			    K("origin2", origin2, 1), K("radius", radius, 0), K("height", height, 0), K("rotation", rotation, 0),
			    K("rotationDelta", rotation_delta, 0),
#undef K
			};
			size_t j = 0;
			while (j < sizeof keys / sizeof *keys && Q_stricmp(k, keys[j].key))
				j++;
			if (j < sizeof keys / sizeof *keys) {
				range_t *r = (range_t *)((char *)t + keys[j].ofs);
				keys[j].vec ? parse_vec(v, r) : parse_range(v, r);
			} else if (!Q_stricmp(k, "cullrange"))
				t->cullrange = atoi(v);
			else if (!Q_stricmp(k, "flags") || !Q_stricmp(k, "flag"))
				t->flags |= parse_flags(v, 0);
			else if (!Q_stricmp(k, "spawnFlags") || !Q_stricmp(k, "spawnFlag"))
				t->spawn |= parse_flags(v, 1);
			else if (!Q_stricmp(k, "nonUniformScale"))
				t->nonuniform = atoi(v) != 0;
			else if (!Q_stricmp(k, "min"))
				sscanf(v, "%f %f %f", &t->mins[0], &t->mins[1], &t->mins[2]);
			else if (!Q_stricmp(k, "max"))
				sscanf(v, "%f %f %f", &t->maxs[0], &t->maxs[1], &t->maxs[2]);
			else if (Q_stricmp(k, "name") && Q_stricmp(k, "materialImpact"))
				Com_DPrintf("Unknown key parsing an effect primitive: %s\n", k);
		}
	}
}

static void effect_name(const char *path, char *out, int size)
{
	int n = 0;
	for (; path[n] && path[n] != '.' && n < size - 1; n++)
		out[n] = (char)((unsigned char)path[n] >= 'A' && path[n] <= 'Z' ? path[n] + 32 : path[n]);
	out[n] = 0;
}

int FX_Register(const char *name)
{
	char key[64], path[80];
	if (!name || !*name)
		return 0;
	effect_name(name, key, sizeof key);
	int id = 1;
	for (; id < FX_MAX_EFFECTS && fx.effects[id].name[0]; id++)
		if (!strcmp(fx.effects[id].name, key))
			return id;
	if (id == FX_MAX_EFFECTS) {
		Com_Printf("FxScheduler: too many effects\n");
		return 0;
	}
	snprintf(path, sizeof path, "%s.efx", key);
	char *text;
	int len = FS_ReadFile(path, (void **)&text);
	if (len < 1) {
		Com_Printf("Effect file load failed: %s: file not found\n", path);
		return 0;
	}
	effect_t *e = &fx.effects[id];
	snprintf(e->name, sizeof e->name, "%s", key); // first: effects naming themselves end here
	const char *p = text;
	char k[64], v[256];
	static const char *const types[] = {"particle", "line", "tail", "cylinder", "emitter", "sound", "decal",
					    "orientedparticle", "electricity", "fxrunner", "light", "cameraShake", "flash"};
	for (int type; (type = next_item(&p, k, sizeof k, v, sizeof v)) != IT_END || *p;) {
		if (type != IT_GROUP) {
			skip_block(&p, type);
			continue;
		}
		size_t j = 0;
		while (j < sizeof types / sizeof *types && Q_stricmp(k, types[j]))
			j++;
		if (j == sizeof types / sizeof *types) {
			skip_block(&p, type);
			continue;
		}
		template_t *t = malloc(sizeof *t);
		template_defaults(t);
		t->type = (int)j + 1;
		parse_primitive(&p, t);
		if (e->num_prims < MAX_PRIMS)
			e->prims[e->num_prims++] = t;
		else {
			Com_Printf("FxScheduler:  Error--too many primitives in an effect\n");
			free(t);
		}
	}
	FS_FreeFile(text);
	return id;
}

const char *FX_Name(int id) { return id > 0 && id < FX_MAX_EFFECTS ? fx.effects[id].name : ""; }

void FX_Init(void)
{
	for (int i = 1; i < FX_MAX_EFFECTS; i++)
		for (int j = 0; j < fx.effects[i].num_prims; j++)
			free(fx.effects[i].prims[j]);
	fx_mark_fn mark = fx.mark;
	memset(&fx, 0, sizeof fx);
	fx.mark = mark;
	fx.seed = 1;
}

void FX_SetMarkHandler(fx_mark_fn fn) { fx.mark = fn; }

// ---- spawning

static int bolt_frame(const fx_bolt_t *b, float org[3], float axis[3][3])
{
	return R_EntityTag(b->ent, b->first_person, b->tag, org, axis);
}

static void to_local(float v[3], const float axis[3][3], const float *org)
{
	float d[3] = {v[0] - (org ? org[0] : 0), v[1] - (org ? org[1] : 0), v[2] - (org ? org[2] : 0)};
	for (int k = 0; k < 3; k++)
		v[k] = DotProduct(d, axis[k]);
}

static void to_world(const float v[3], const float axis[3][3], const float *org, float out[3])
{
	for (int k = 0; k < 3; k++)
		out[k] = (org ? org[k] : 0) + v[0] * axis[0][k] + v[1] * axis[1][k] + v[2] * axis[2][k];
}

static void play(int id, const float org[3], const float axis[3][3], const fx_bolt_t *bolt);

// a time parm: wave's per-ms angle, else a time into the life (the primitives' constructors)
static float time_parm(uint32_t flags, int shift, float parm, int start, int life)
{
	uint32_t g = flags >> shift & G_PARM;
	return g == G_WAVE ? parm * 0.0031415901f : g ? start + life * parm * 0.01f : parm;
}

// CreateEffect 0x494050: one primitive of template t at org with axis (forward, right, up)
static void create(const template_t *t, const float origin[3], const float axis_in[3][3], const fx_bolt_t *bolt, int late)
{
	float ax[3][3], org[3], vel[3] = {0}, accel[3] = {0}, org2[3] = {0}, rgb_s[3], rgb_e[3];
	memcpy(ax, axis_in, sizeof ax);
	if (t->spawn & S_RAND_ROT_FWD) {
		rotate_around(ax[1], ax[0], axis_in[1], fx_rand() / 32768.0f * 360);
		CrossProduct(ax[0], ax[1], ax[2]);
	}
	if (!(t->spawn & S_CHEAP_ORG)) {
		float z = roll(t->origin[2]), y = roll(t->origin[1]), x = roll(t->origin[0]);
		for (int k = 0; k < 3; k++)
			org[k] = z * ax[2][k] + y * ax[1][k] + x * ax[0][k];
	} else
		for (int k = 0; k < 3; k++)
			org[k] = roll(t->origin[k]);
	for (int k = 0; k < 3; k++)
		org[k] += origin[k];
	if (t->spawn & S_ORG_ON_SPHERE) {
		float yaw = fx_rand() / 32768.0f * 360 * (float)M_PI / 180, pitch = fx_rand() / 32768.0f * 180 * (float)M_PI / 180;
		float r = roll(t->radius) * sinf(pitch), h = roll(t->height);
		float ofs[3] = {r * sinf(yaw), r * cosf(yaw), h * cosf(pitch)};
		for (int k = 0; k < 3; k++)
			org[k] += ofs[k];
		if (t->spawn & S_AXIS_FROM_SPHERE) {
			memcpy(ax[0], ofs, sizeof ofs);
			normalize(ax[0]);
			normal_vectors(ax[0], ax[1], ax[2]);
		}
	} else if (t->spawn & S_ORG_ON_CYLINDER) {
		float along = (2 * (fx_rand() / 32768.0f) - 1) * roll(t->height) * 0.5f, r = roll(t->radius), p[3], out[3];
		for (int k = 0; k < 3; k++)
			p[k] = ax[0][k] * along + ax[1][k] * r;
		rotate_around(out, ax[0], p, fx_rand() / 32768.0f * 360);
		for (int k = 0; k < 3; k++)
			org[k] += out[k];
		if (t->spawn & S_AXIS_FROM_SPHERE) { // out from the cylinder's axis
			memcpy(ax[0], out, sizeof out);
			normalize(ax[0]);
			float up[3] = {0, 0, 1};
			if (ax[0][2] == 1)
				up[1] = 1, up[2] = 0;
			CrossProduct(up, ax[0], ax[1]);
			CrossProduct(ax[0], ax[1], ax[2]);
		}
	}
	int t_ = t->type;
	if (t_ == P_PARTICLE || t_ == P_ORIENTED || t_ == P_TAIL || t_ == P_EMITTER) {
		if (!(t->spawn & S_ABSOLUTE_VEL)) {
			float z = roll(t->vel[2]), y = roll(t->vel[1]), x = roll(t->vel[0]);
			for (int k = 0; k < 3; k++)
				vel[k] = x * ax[0][k] + z * ax[2][k] + y * ax[1][k];
		} else
			for (int k = 0; k < 3; k++)
				vel[k] = roll(t->vel[k]);
		if (!(t->spawn & S_ABSOLUTE_ACCEL)) {
			float z = roll(t->accel[2]), y = roll(t->accel[1]), x = roll(t->accel[0]);
			for (int k = 0; k < 3; k++)
				accel[k] = x * ax[0][k] + z * ax[2][k] + y * ax[1][k];
		} else
			for (int k = 0; k < 3; k++)
				accel[k] = roll(t->accel[k]);
		accel[2] += roll(t->gravity);
		if (late > 0) { // spawned late: where it would be by now (quirk: vel already advanced)
			float s = late * 0.001f, f = s * s * 0.5f + s;
			for (int k = 0; k < 3; k++)
				vel[k] += s * accel[k], org[k] += f * vel[k];
		}
	}
	if (t_ == P_LINE || t_ == P_ELECTRICITY) {
		if (!(t->spawn & S_ORG2_FROM_TRACE)) {
			if (!(t->spawn & S_CHEAP_ORG2)) {
				float z = roll(t->origin2[2]), y = roll(t->origin2[1]), x = roll(t->origin2[0]);
				for (int k = 0; k < 3; k++)
					org2[k] = x * ax[0][k] + z * ax[2][k] + y * ax[1][k];
			} else
				for (int k = 0; k < 3; k++)
					org2[k] = roll(t->origin2[k]);
			for (int k = 0; k < 3; k++)
				org2[k] += origin[k];
		} else {
			float end[3];
			for (int k = 0; k < 3; k++)
				end[k] = ax[0][k] * 16384 + org[k];
			if (t->spawn & S_ORG2_IS_OFFSET) {
				float o[3];
				if (!(t->spawn & S_CHEAP_ORG2)) {
					float z = roll(t->origin2[2]), y = roll(t->origin2[1]), x = roll(t->origin2[0]);
					for (int k = 0; k < 3; k++)
						o[k] = x * ax[0][k] + y * ax[1][k] + z * ax[2][k];
				} else
					for (int k = 0; k < 3; k++)
						o[k] = roll(t->origin2[k]);
				for (int k = 0; k < 3; k++)
					end[k] += o[k];
			}
			trace_t tr;
			static const float zero[3];
			CM_BoxTrace(&tr, org, end, zero, zero, 0, CONTENTS_SOLID, 0);
			memcpy(org2, tr.endpos, sizeof org2);
			if (t->spawn & S_TRACE_IMPACT_FX) {
				int i = pick(t->impact_fx.n);
				float a[3][3];
				memcpy(a[0], tr.normal, sizeof a[0]);
				normal_vectors(a[0], a[1], a[2]);
				play(i < 0 ? 0 : t->impact_fx.id[i], tr.endpos, (const float(*)[3])a, NULL);
			}
		}
	}
	if (t_ != P_SOUND && t_ != P_RUNNER && t_ != P_CAMERA_SHAKE) {
		if (!(t->spawn & S_RGB_COMPONENTS)) {
			for (int k = 0; k < 3; k++)
				rgb_s[k] = roll(t->rgb_start[k]);
			for (int k = 0; k < 3; k++)
				rgb_e[k] = roll(t->rgb_end[k]);
		} else {
			float f = fx_rand() / 32768.0f;
			for (int k = 0; k < 3; k++)
				rgb_s[k] = (t->rgb_start[k].max - t->rgb_start[k].min) * f + t->rgb_start[k].min;
			for (int k = 0; k < 3; k++)
				rgb_e[k] = (t->rgb_end[k].max - t->rgb_end[k].min) * f + t->rgb_end[k].min;
		}
	}
	float bolt_org[3], bolt_axis[3][3];
	int relative = t->flags & F_RELATIVE && bolt;
	if (relative && !bolt_frame(bolt, bolt_org, bolt_axis))
		return;
	if (t_ == P_SOUND) {
		int i = pick(t->sounds.n);
		if (i >= 0)
			S_PlayAlias(S_PickAlias(t->sounds.name[i], SND_GAME), ENTITYNUM_NONE, org, 0);
		return;
	}
	if (t_ == P_RUNNER) {
		int i = pick(t->play_fx.n);
		play(i < 0 ? 0 : t->play_fx.id[i], org, (const float(*)[3])ax, relative ? bolt : NULL);
		return;
	}
	if (t_ == P_DECAL) {
		float rot = roll(t->rotation), a = roll(t->alpha_start), size = roll(t->size_start);
		int life = (int)roll(t->life), i = pick(t->shaders.n);
		float rgba[4] = {rgb_s[0], rgb_s[1], rgb_s[2], a};
		if (fx.mark && i >= 0)
			fx.mark(t->shaders.name[i], org, ax[0], rot, rgba, size, life);
		return;
	}
	if (t_ == P_CAMERA_SHAKE || t_ == P_FLASH || t_ == P_ELECTRICITY)
		return; // CoD's camera shake rolls its values and does nothing; no flash or electricity in stock files
	if (fx.num_live == MAX_LIVE)
		return;
	prim_t *e = &fx.live[fx.num_live++];
	memset(e, 0, sizeof *e);
	fx.spawned++;
	e->type = t_;
	e->flags = t->flags;
	int life = (int)roll(t->life);
	e->start = fx.time;
	e->end = fx.time + life;
	memcpy(e->org, org, sizeof org);
	memcpy(e->vel, vel, sizeof vel);
	memcpy(e->accel, accel, sizeof accel);
	memcpy(e->org2, org2, sizeof org2);
	memcpy(e->axis, ax, sizeof ax);
	memcpy(e->rgb_s, rgb_s, sizeof rgb_s);
	memcpy(e->rgb_e, rgb_e, sizeof rgb_e);
	memcpy(e->mins, t->mins, sizeof e->mins);
	memcpy(e->maxs, t->maxs, sizeof e->maxs);
	e->bounce = roll(t->bounce);
	e->rotation_delta = roll(t->rotation_delta);
	e->rotation = roll(t->rotation);
	e->rgb_p = time_parm(e->flags, SH_RGB, roll(t->rgb_parm), e->start, life);
	e->alpha_p = time_parm(e->flags, SH_ALPHA, roll(t->alpha_parm), e->start, life);
	e->alpha_e = roll(t->alpha_end);
	e->alpha_s = roll(t->alpha_start);
	e->size2_p = roll(t->size2_parm), e->size2_e = roll(t->size2_end), e->size2_s = roll(t->size2_start);
	e->size_p = time_parm(e->flags, SH_SIZE, roll(t->size_parm), e->start, life);
	e->size_e = roll(t->size_end), e->size_s = roll(t->size_start);
	e->len_p = time_parm(e->flags, SH_LENGTH, roll(t->length_parm), e->start, life);
	e->len_e = roll(t->length_end), e->len_s = roll(t->length_start);
	// size2: its own values with nonUniformScale, else size's (CParticle's constructor 0x49f360; its
	// wave test compares the wrong mask, so size2's wave parm is taken as a time: quirks.md)
	if (!t->nonuniform && (t_ == P_PARTICLE || t_ == P_ORIENTED)) {
		e->flags = (e->flags & ~(0xfu << SH_SIZE2)) | (e->flags >> SH_SIZE & 0xf) << SH_SIZE2;
		e->size2_s = e->size_s, e->size2_e = e->size_e, e->size2_p = e->size_p;
	} else if (e->flags >> SH_SIZE2 & G_PARM)
		e->size2_p = e->start + life * e->size2_p * 0.01f;
	int i = pick(t->shaders.n);
	e->shader = i >= 0 ? t->shaders.name[i] : NULL;
	i = pick(t->models.n);
	e->model = i >= 0 ? t->models.name[i] : NULL;
	i = pick(t->impact_fx.n);
	e->impact_fx = i >= 0 ? t->impact_fx.id[i] : 0;
	i = pick(t->death_fx.n);
	e->death_fx = i >= 0 ? t->death_fx.id[i] : 0;
	i = pick(t->emit_fx.n);
	e->emit_fx = i >= 0 ? t->emit_fx.id[i] : 0;
	if (t_ == P_CYLINDER)
		e->len_s = roll(t->length_start); // the cylinder's height along the axis
	if (t_ == P_EMITTER) {
		float base[3];
		vec_angles(ax[0], base);
		for (int k = 0; k < 3; k++)
			e->angles[k] = roll(t->angle[k]) + base[k];
		for (int k = 0; k < 3; k++)
			e->angle_delta[k] = roll(t->angle_delta[k]);
		e->variance = roll(t->variance);
		e->density = roll(t->density);
		e->step = e->density + crandom() * e->variance;
		memcpy(e->old_org, org, sizeof org);
		memcpy(e->old_vel, vel, sizeof vel);
		e->last_emit = e->start;
		if (!e->model)
			e->flags &= ~F_USE_MODEL;
	}
	if (relative) { // kept in the tag's space
		e->bolted = 1;
		e->bolt = *bolt;
		to_local(e->org, bolt_axis, bolt_org);
		to_local(e->org2, bolt_axis, bolt_org);
		to_local(e->vel, bolt_axis, NULL);
		to_local(e->accel, bolt_axis, NULL);
		to_local(e->old_org, bolt_axis, bolt_org);
		to_local(e->old_vel, bolt_axis, NULL);
		memcpy(e->bolt_old, bolt_org, sizeof bolt_org); // the bolt's origin at spawn (0x4a02c0)
		for (int k = 0; k < 3; k++)
			to_local(e->axis[k], bolt_axis, NULL);
	}
}

// PlayEffect 0x493870: each primitive's count now, or later after its delay
static void play(int id, const float org_in[3], const float axis_in[3][3], const fx_bolt_t *bolt)
{
	static cvar_t *enable;
	if (!enable)
		enable = Cvar_Get("fx_enable", "1", CVAR_CHEAT); // 0: nothing new spawns (PlayEffect 0x4936c0)
	if (!enable->integer)
		return;
	if (id <= 0 || id >= FX_MAX_EFFECTS || !fx.effects[id].name[0])
		id = FX_Register("fx/error.efx");
	if (!id)
		return;
	float org[3] = {0}, axis[3][3] = {{0, 0, 1}, {1, 0, 0}, {0, 1, 0}};
	if (bolt) {
		if (!bolt_frame(bolt, org, axis))
			return;
	} else {
		if (org_in)
			memcpy(org, org_in, sizeof org);
		if (axis_in)
			memcpy(axis, axis_in, sizeof axis);
	}
	const effect_t *e = &fx.effects[id];
	for (int p = 0; p < e->num_prims; p++) {
		const template_t *t = e->prims[p];
		if (t->cullrange) {
			float d[3] = {fx.view[0] - org[0], fx.view[1] - org[1], fx.view[2] - org[2]};
			if (DotProduct(d, d) > (float)(t->cullrange * t->cullrange))
				continue;
		}
		int count = (int)roll(t->count);
		for (int c = 0; c < count; c++) {
			float factor = t->spawn & S_EVEN_DISTRIBUTION ? (float)c : t->delay.min != t->delay.max ? fx_rand() / 32768.0f : 0;
			int delay = (int)(t->spawn & S_EVEN_DISTRIBUTION && count ? t->delay.min + (t->delay.max - t->delay.min) / count * factor
										    : roll(t->delay));
			if (delay < 1) {
				create(t, org, (const float(*)[3])axis, bolt, -delay);
				continue;
			}
			if (fx.num_sched == MAX_SCHEDULED)
				continue;
			scheduled_t *s = &fx.sched[fx.num_sched++];
			s->time = fx.time + delay, s->id = id, s->prim = p, s->bolted = bolt != NULL;
			if (bolt)
				s->bolt = *bolt;
			memcpy(s->org, org, sizeof org);
			memcpy(s->axis, axis, sizeof axis);
		}
	}
}

void FX_Play(int id, const float origin[3], const float axis[3][3]) { play(id, origin, axis, NULL); }

void FX_PlayDir(int id, const float origin[3], const float dir[3])
{
	float axis[3][3];
	memcpy(axis[0], dir, sizeof axis[0]);
	normal_vectors(axis[0], axis[1], axis[2]);
	play(id, origin, (const float(*)[3])axis, NULL);
}

void FX_PlayBolted(int id, const fx_bolt_t *bolt) { play(id, NULL, NULL, bolt); }

// ---- updating

// a value group's blend toward its start (CParticle::UpdateSize 0x48e3a0 and kin)
static float perc(uint32_t g, const prim_t *e, float parm)
{
	float t = (float)fx.time, lin = g & G_LINEAR ? 1 - (t - e->start) / (e->end > e->start ? e->end - e->start : 1) : 1, p;
	switch (g & G_PARM) {
	case G_NONLINEAR:
		p = parm < t ? 1 - (t - parm) / (e->end - parm) : 1;
		return g & G_LINEAR ? (p + lin) * 0.5f : p;
	case G_WAVE: return cosf((t - e->start) * parm) * lin;
	case G_CLAMP:
		p = parm > t ? (parm - t) / (parm - e->start) : 0;
		return g & G_LINEAR ? (p + lin) * 0.5f : p;
	}
	return lin;
}

static float blend(const prim_t *e, int shift, float s, float end, float parm)
{
	uint32_t g = e->flags >> shift & 0xf;
	float p = perc(g, e, parm);
	if (g & G_RAND)
		p *= fx_rand() * 3.0517578e-05f;
	return p * s + (1 - p) * end;
}

static void update_values(prim_t *e)
{
	e->size = blend(e, SH_SIZE, e->size_s, e->size_e, e->size_p);
	e->size2 = blend(e, SH_SIZE2, e->size2_s, e->size2_e, e->size2_p);
	uint32_t g = e->flags >> SH_RGB & 0xf;
	float p = perc(g, e, e->rgb_p);
	if (g & G_RAND)
		p *= fx_rand() * 3.0517578e-05f;
	for (int k = 0; k < 3; k++)
		e->rgb[k] = p * e->rgb_s[k] + (1 - p) * e->rgb_e[k];
	// alpha (0x48e7d0): clamped, its random after; without useAlpha it scales the color
	g = e->flags >> SH_ALPHA & 0xf;
	p = perc(g, e, e->alpha_p);
	float a = p * e->alpha_s + (1 - p) * e->alpha_e;
	a = a < 0 ? 0 : a > 1 ? 1 : a;
	if (g & G_RAND)
		a *= fx_rand() * 3.0517578e-05f;
	e->alpha = a;
}

// position of a bolted primitive's local point
static int world_point(const prim_t *e, const float local[3], float out[3])
{
	if (!e->bolted) {
		memcpy(out, local, 12);
		return 1;
	}
	float o[3], a[3][3];
	if (!bolt_frame(&e->bolt, o, a))
		return 0;
	to_world(local, (const float(*)[3])a, o, out);
	return 1;
}

// UpdateOrigin 0x48df20: moves by its velocity and acceleration; with physics, a hit plays the
// impact effect, kills or bounces (stopping on a floor when slow). 0: dead
static int update_origin(prim_t *e)
{
	float s = fx.frame_time * 0.001f, h = s * s * 0.5f, n[3];
	for (int k = 0; k < 3; k++)
		e->vel[k] += s * e->accel[k];
	for (int k = 0; k < 3; k++)
		n[k] = s * e->vel[k] + h * e->accel[k] + e->org[k];
	if (e->flags & F_USE_PHYSICS) {
		float a[3], b[3], bo[3], ba[3][3];
		if (e->bolted) {
			if (!bolt_frame(&e->bolt, bo, ba))
				return 0;
			to_world(e->org, (const float(*)[3])ba, bo, a);
			to_world(n, (const float(*)[3])ba, bo, b);
		} else
			memcpy(a, e->org, 12), memcpy(b, n, 12);
		trace_t tr;
		static const float zero[3];
		CM_BoxTrace(&tr, a, b, zero, zero, 0, CONTENTS_SOLID, 0);
		if (tr.fraction < 1 && !tr.startsolid && !tr.allsolid) {
			if (e->flags & F_IMPACT_FX)
				FX_PlayDir(e->impact_fx, tr.endpos, tr.normal);
			if (e->flags & F_IMPACT_KILLS)
				return 0;
			float nrm[3];
			memcpy(nrm, tr.normal, 12);
			if (e->bolted)
				to_local(nrm, (const float(*)[3])ba, NULL);
			float f = tr.fraction * s;
			for (int k = 0; k < 3; k++) // quirk: the acceleration again, for the fraction
				e->vel[k] += f * e->accel[k];
			float d = DotProduct(e->vel, nrm) * -2;
			for (int k = 0; k < 3; k++)
				e->vel[k] = (d * nrm[k] + e->vel[k]) * e->bounce;
			if (tr.normal[2] > 0 && e->vel[2] < 4) { // resting
				memset(e->vel, 0, 12);
				memset(e->accel, 0, 12);
				e->flags &= ~(F_USE_PHYSICS | F_IMPACT_FX);
			}
			for (int k = 0; k < 3; k++)
				e->org[k] += (n[k] - e->org[k]) * tr.fraction;
			return 1;
		}
	}
	memcpy(e->org, n, 12);
	return 1;
}

static void rotate(prim_t *e) // 0x48e9c0: slows down over time
{
	e->rotation += fx.frame_time * e->rotation_delta * 0.01f;
	e->rotation_delta *= 1 - fx.frame_time * 0.00065f;
}

// the emitter's trail: an effect every density (+- variance) units along its path, the path
// walked in 12 ms steps from the last emission (0x48f9e0). The distance is taken from 0x154 (bolt_old)
// plus the local path. Bolted with useModel: the path gets the bolt's move since the last emission
// times the elapsed seconds (quirk: times, not divided by), 0x154 starts at the bolt's world origin
// (mixed spaces), so it emits every 12 ms step at its tag, whatever its density. Otherwise the
// original never sets that move: it adds whatever an earlier update left on the stack (docs/quirks.md;
// seen: a NaN or a huge y). Unbolted: the first emission keeps the density, then 0x154 is NaN or huge
// and every 12 ms step emits. Bolted without useModel: the positions get it too, nothing visible
// (ponytail: not spawned at all; the original's land off the map and still take live slots).
// The effects a bolted emitter plays are bolted to the same tag.
static void emit(prim_t *e)
{
	if (!(e->flags & F_EMIT_FX))
		return;
	float bv[3] = {0}, bo[3], ba[3][3];
	if (e->bolted) {
		if (!bolt_frame(&e->bolt, bo, ba))
			return;
		if (!(e->flags & F_USE_MODEL))
			e->garbage = 1;
		else if (e->last_emit < fx.time) {
			float dt = (fx.time - e->last_emit) * 0.001f;
			for (int k = 0; k < 3; k++)
				bv[k] = dt * (bo[k] - e->bolt_old[k]);
		}
	}
	int t = e->last_emit, dif = 0;
	float step2 = e->step * e->step;
	while (t < fx.time) {
		dif += 12;
		float s = (float)dif * 0.001f, h = (float)((double)s * s * 0.5), p[3], d[3];
		for (int k = 0; k < 3; k++) {
			p[k] = (float)((double)s * e->old_vel[k] + (double)h * e->accel[k] + e->old_org[k]);
			if (e->bolted)
				p[k] = (float)((double)s * bv[k] + p[k]);
			d[k] = (float)((float)((double)e->bolt_old[k] + e->old_org[k]) - (double)p[k]);
		}
		// with leftovers in 0x154 the distance is NaN or huge: every step emits
		if (!e->garbage && (double)d[2] * d[2] + (double)d[1] * d[1] + (double)d[0] * d[0] < step2) {
			t += 12;
			continue;
		}
		float w[3], axis[3][3];
		if (e->bolted) {
			to_world(p, (const float(*)[3])ba, bo, w);
			for (int k = 0; k < 3; k++)
				to_world(e->axis[k], (const float(*)[3])ba, NULL, axis[k]);
		} else
			memcpy(w, p, 12), memcpy(axis, e->axis, sizeof axis);
		if (!e->bolted || !e->garbage)
			play(e->emit_fx, w, (const float(*)[3])axis, e->bolted ? &e->bolt : NULL);
		if (!e->bolted)
			e->garbage = 1; // 0x154 += s * leftovers
		// the emission's time pulled back to where the path crossed the step: one Newton step on
		// |path(s)|^2 - step^2 (no earlier than the step before), the point redone without the bolt's move
		const float *v = e->old_vel, *a = e->accel;
		float vv = (float)((double)v[0] * v[0] + (double)v[1] * v[1] + (double)v[2] * v[2]);
		float va = (float)((double)v[2] * a[2] + (double)v[1] * a[1] + (double)v[0] * a[0]);
		float aa = (float)((double)a[0] * a[0] + (double)a[1] * a[1] + (double)a[2] * a[2]);
		float s2 = s * s, s3 = s2 * s, s4 = s3 * s;
		float slope = (float)((double)s3 * aa + (double)s2 * va * 3 + (double)s * vv * 2);
		if (slope != 0.0f) {
			float f = (float)((double)s4 * aa * 0.25 + (double)s3 * va + (double)s2 * vv - step2);
			f = (float)((double)f / slope * 1000);
			int back = (int)lrint((double)f + 9.313225746154785e-10); // fistp: to nearest, ties even
			dif = dif - back < t - e->last_emit ? t - e->last_emit : dif - back;
			s = (float)dif * 0.001f;
			h = (float)((double)s * s * 0.5);
			for (int k = 0; k < 3; k++)
				p[k] = (float)((double)s * v[k] + (double)h * a[k] + e->old_org[k]);
		}
		for (int k = 0; k < 3; k++)
			e->old_vel[k] = (float)((double)s * a[k] + v[k]);
		for (int k = 0; k < 3; k++)
			e->bolt_old[k] = (float)((double)s * bv[k] + e->bolt_old[k]);
		memcpy(e->old_org, p, 12);
		e->last_emit += dif;
		t = e->last_emit;
		dif = 0;
		e->step = e->density + crandom() * e->variance;
		step2 = e->step * e->step;
	}
}

// one frame of a primitive (the classes' Update); 0: dead
static int update(prim_t *e)
{
	if (fx.time < e->start)
		return 1;
	switch (e->type) {
	case P_PARTICLE:
	case P_ORIENTED:
		if (!update_origin(e) || !world_point(e, e->org, e->world))
			return 0;
		update_values(e);
		rotate(e);
		return 1;
	case P_TAIL: {
		float last[3];
		memcpy(last, e->org, 12);
		if (!update_origin(e) || !world_point(e, e->org, e->world))
			return 0;
		update_values(e);
		e->length = blend(e, SH_LENGTH, e->len_s, e->len_e, e->len_p);
		// the tail trails back along the last move (0x48f550)
		float d[3] = {last[0] - e->org[0], last[1] - e->org[1], last[2] - e->org[2]}, end[3];
		normalize(d);
		for (int k = 0; k < 3; k++)
			end[k] = d[k] * e->length + e->org[k];
		return world_point(e, end, e->world2);
	}
	case P_LINE:
		update_values(e);
		return world_point(e, e->org, e->world) && world_point(e, e->org2, e->world2);
	case P_CYLINDER: {
		update_values(e);
		float end[3];
		for (int k = 0; k < 3; k++)
			end[k] = e->axis[0][k] * e->len_s + e->org[k];
		return world_point(e, e->org, e->world) && world_point(e, end, e->world2);
	}
	case P_EMITTER: {
		float before[3];
		memcpy(before, e->org, 12);
		if (!update_origin(e))
			return 0;
		if (!memcmp(before, e->org, 12)) // not moving: the spin dies down
			for (int k = 0; k < 3; k++)
				e->angle_delta[k] *= 0.7f;
		for (int k = 0; k < 3; k++)
			e->angles[k] += fx.frame_time * 0.01f * e->angle_delta[k];
		angles_axis(e->angles, e->axis);
		e->size = blend(e, SH_SIZE, e->size_s, e->size_e, e->size_p);
		if (!world_point(e, e->org, e->world))
			return 0;
		emit(e);
		return 1;
	}
	case P_LIGHT:
		update_values(e);
		return world_point(e, e->org, e->world);
	}
	return 0;
}

// the deathFx of a primitive that dies (0x48dda0): in a random direction
static void die(prim_t *e)
{
	if ((e->flags & (F_DEATH_FX | F_IMPACT_KILLS)) != F_DEATH_FX)
		return;
	float d[3] = {crandom(), crandom(), crandom()};
	normalize(d);
	FX_PlayDir(e->death_fx, e->world, d);
}

// ---- drawing

static void color_bytes(const prim_t *e, uint8_t out[4])
{
	float c[4] = {e->rgb[0], e->rgb[1], e->rgb[2], 1};
	if (e->flags & F_USE_ALPHA)
		c[3] = e->alpha;
	else
		for (int k = 0; k < 3; k++)
			c[k] *= e->alpha;
	for (int k = 0; k < 4; k++)
		out[k] = (uint8_t)(c[k] < 0 ? 0 : c[k] > 1 ? 255 : c[k] * 255);
}

static void add_poly(const prim_t *e, poly_vert_t *v, int n)
{
	color_bytes(e, v[0].rgba);
	for (int i = 1; i < n; i++)
		memcpy(v[i].rgba, v[0].rgba, 4);
	R_AddPoly(e->shader, n, v, -1, (e->flags & F_DEPTH_HACK) != 0);
}

// a quad around org spanned by left and up, rotated by degrees (RB_SurfaceSprite and the oriented quad)
static void quad(const prim_t *e, const float org[3], const float l[3], const float u[3], float radius)
{
	float left[3], up[3];
	if (!e->rotation)
		for (int k = 0; k < 3; k++)
			left[k] = l[k] * radius, up[k] = u[k] * radius;
	else {
		float a = (float)M_PI * e->rotation / 180, s = sinf(a), c = cosf(a);
		for (int k = 0; k < 3; k++) {
			left[k] = l[k] * c * radius - u[k] * s * radius;
			up[k] = u[k] * c * radius + l[k] * s * radius;
		}
	}
	poly_vert_t v[4] = {{.st = {0, 0}}, {.st = {1, 0}}, {.st = {1, 1}}, {.st = {0, 1}}};
	for (int k = 0; k < 3; k++) {
		v[0].xyz[k] = org[k] + left[k] + up[k];
		v[1].xyz[k] = org[k] - left[k] + up[k];
		v[2].xyz[k] = org[k] - left[k] - up[k];
		v[3].xyz[k] = org[k] + left[k] - up[k];
	}
	add_poly(e, v, 4);
}

// a beam from a to b facing the camera, width each side (RB_SurfaceLine)
static void line(const prim_t *e, const float a[3], const float b[3], float width)
{
	float v1[3], v2[3], right[3];
	poly_vert_t v[4] = {{.st = {0, 0}}, {.st = {0, 1}}, {.st = {1, 1}}, {.st = {1, 0}}};
	for (int k = 0; k < 3; k++)
		v1[k] = a[k] - fx.view[k], v2[k] = b[k] - fx.view[k];
	CrossProduct(v1, v2, right);
	normalize(right);
	for (int k = 0; k < 3; k++) {
		v[0].xyz[k] = a[k] + right[k] * width;
		v[1].xyz[k] = a[k] - right[k] * width;
		v[2].xyz[k] = b[k] - right[k] * width;
		v[3].xyz[k] = b[k] + right[k] * width;
	}
	add_poly(e, v, 4);
}

// a frustum from world (radius size) to world2 (radius size2) in 16 sides (RB_SurfaceCylinder)
static void cylinder(const prim_t *e)
{
	float dir[3] = {e->world2[0] - e->world[0], e->world2[1] - e->world[1], e->world2[2] - e->world[2]}, r[3], u[3];
	if (!normalize(dir))
		return;
	normal_vectors(dir, r, u);
	for (int i = 0; i < 16; i++) {
		float a0 = i * 2 * (float)M_PI / 16, a1 = (i + 1) * 2 * (float)M_PI / 16;
		poly_vert_t v[4] = {{.st = {i / 16.0f, 0}}, {.st = {(i + 1) / 16.0f, 0}}, {.st = {(i + 1) / 16.0f, 1}},
				    {.st = {i / 16.0f, 1}}};
		for (int k = 0; k < 3; k++) {
			float d0 = r[k] * cosf(a0) + u[k] * sinf(a0), d1 = r[k] * cosf(a1) + u[k] * sinf(a1);
			v[0].xyz[k] = e->world[k] + d0 * e->size;
			v[1].xyz[k] = e->world[k] + d1 * e->size;
			v[2].xyz[k] = e->world2[k] + d1 * e->size2;
			v[3].xyz[k] = e->world2[k] + d0 * e->size2;
		}
		add_poly(e, v, 4);
	}
}

static void draw(const prim_t *e)
{
	switch (e->type) {
	case P_PARTICLE:
		if (e->shader)
			quad(e, e->world, fx.view_axis[1], fx.view_axis[2], e->size);
		break;
	case P_ORIENTED:
		if (e->shader) {
			float a[3][3];
			if (e->bolted) {
				float o[3], b[3][3];
				if (!bolt_frame(&e->bolt, o, b))
					break;
				for (int k = 1; k < 3; k++)
					to_world(e->axis[k], (const float(*)[3])b, NULL, a[k]);
			} else
				memcpy(a, e->axis, sizeof a);
			quad(e, e->world, a[1], a[2], e->size);
		}
		break;
	case P_LINE:
	case P_TAIL:
		if (e->shader)
			line(e, e->world, e->world2, e->size);
		break;
	case P_CYLINDER:
		if (e->shader)
			cylinder(e);
		break;
	case P_EMITTER:
		if (e->flags & F_USE_MODEL) {
			float axis[3][3];
			if (e->bolted) {
				float o[3], b[3][3];
				if (!bolt_frame(&e->bolt, o, b))
					break;
				for (int k = 0; k < 3; k++)
					to_world(e->axis[k], (const float(*)[3])b, NULL, axis[k]);
			} else
				memcpy(axis, e->axis, sizeof axis);
			R_AddScaledModel(e->model, e->world, axis, e->size);
		}
		break;
	case P_LIGHT: // CLight::Draw 0x490600
		R_AddLight(e->world, e->size, e->rgb[0], e->rgb[1], e->rgb[2]);
		break;
	}
}

static void spawn_scheduled(void)
{
	for (int i = 0; i < fx.num_sched;) {
		scheduled_t *s = &fx.sched[i];
		if (s->time > fx.time) {
			i++;
			continue;
		}
		scheduled_t c = *s;
		*s = fx.sched[--fx.num_sched];
		const effect_t *e = &fx.effects[c.id];
		if (c.prim >= e->num_prims)
			continue;
		float org[3], axis[3][3];
		memcpy(org, c.org, sizeof org);
		memcpy(axis, c.axis, sizeof axis);
		if (c.bolted && !bolt_frame(&c.bolt, org, axis))
			continue;
		create(e->prims[c.prim], org, (const float(*)[3])axis, c.bolted ? &c.bolt : NULL, fx.time - c.time);
	}
}

void FX_Frame(int time, const float view_origin[3], const float view_axis[3][3])
{
	fx.frame_time = fx.time ? time - fx.time : 0;
	if (fx.frame_time < 0) // a new map's clock
		fx.frame_time = 0;
	fx.time = time;
	memcpy(fx.view, view_origin, sizeof fx.view);
	memcpy(fx.view_axis, view_axis, sizeof fx.view_axis);
	spawn_scheduled();
	static cvar_t *draw_fx;
	if (!draw_fx)
		draw_fx = Cvar_Get("fx_draw", "1", CVAR_CHEAT); // 0: they run unseen (0x49f275)
	for (int i = 0; i < fx.num_live;) {
		prim_t *e = &fx.live[i];
		if (e->end < fx.time || !update(e)) {
			die(e);
			*e = fx.live[--fx.num_live];
			continue;
		}
		if (draw_fx->integer)
			draw(e);
		i++;
	}
}

int FX_Active(void) { return fx.num_live + fx.num_sched; }
int FX_Spawned(void) { return fx.spawned; }
