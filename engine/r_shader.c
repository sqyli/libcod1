// libcod1 engine: materials from the shader scripts. Every scripts/*.shader is read at start; a
// material is looked up by name, and a name without a script gets the implicit material (its
// image times the lightmap, or times the vertex colors).
// CoD's additions to Q3's language: "requires <expr>" lines pick a stage by the video card's
// features. A material is first read as on a GeForce with 4 units, cube maps and the NV texture
// shader/register combiner extensions (a modern NVIDIA card's answers), which takes the waterMap
// water; when its stages then need something we don't draw (4+ textures, texEnvCombine with
// constants, scales or dot3, register combiner programs other than the water's, cube maps outside
// it), it is read again as a card with two
// units and no vendor extensions, which every effect has a fallback stage list for.
// "nextbundle" starts another texture in the same stage (multitexture). Names "<type>@<image>"
// without a script use a shader type file (R_LoadShaderType 0x4fc0c0).
#include "r_shader.h"
#include "common.h"
#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

// ---- tokens: whitespace-separated words, // and /* */ comments, "quoted strings"

static const char *text_p;
static const char *texture_name; // what $texturename stands for while a shader type is parsed
static char token[256];
static int new_line; // the last token started a new line

static const char *parse(int same_line)
{
	const char *p = text_p;
	new_line = 0;
	for (;;) {
		while (*p && isspace((unsigned char)*p)) {
			if (*p == '\n')
				new_line = 1;
			p++;
		}
		if (p[0] == '/' && p[1] == '/') {
			while (*p && *p != '\n')
				p++;
		} else if (p[0] == '/' && p[1] == '*') {
			for (p += 2; *p && !(p[0] == '*' && p[1] == '/'); p++)
				if (*p == '\n')
					new_line = 1;
			if (*p)
				p += 2;
		} else
			break;
	}
	token[0] = 0;
	if (same_line && new_line) // stay before the line break: the next line is still to come
		return token;
	if (!*p) {
		text_p = p;
		return token;
	}
	size_t n = 0;
	if (*p == '"') {
		for (p++; *p && *p != '"'; p++)
			if (n < sizeof token - 1)
				token[n++] = *p;
		if (*p)
			p++;
	} else
		while (*p && !isspace((unsigned char)*p))
			if (n < sizeof token - 1)
				token[n++] = *p++;
			else
				p++;
	token[n] = 0;
	text_p = p;
	return token;
}

static void skip_line(void)
{
	while (*parse(1))
		;
}

static void skip_block(void) // after its "{"
{
	for (int depth = 1; depth;) {
		const char *t = parse(0);
		if (!*t)
			return;
		if (!strcmp(t, "{"))
			depth++;
		else if (!strcmp(t, "}"))
			depth--;
	}
}

static float parse_float(void) { return (float)atof(parse(1)); }

// ---- requires: "a || b || ..." of [!] FEATURE, [!] FEATURE <op> number, or cvar NAME <op> number

static int compare(float a, const char *op, float b)
{
	if (!strcmp(op, "<"))
		return a < b;
	if (!strcmp(op, "<="))
		return a <= b;
	if (!strcmp(op, ">"))
		return a > b;
	if (!strcmp(op, ">="))
		return a >= b;
	if (!strcmp(op, "=="))
		return a == b;
	if (!strcmp(op, "!="))
		return a != b;
	return 0;
}

static int card_high; // answering as the 4-unit NVIDIA card
static int unsupported; // a stage taken on it needs what we don't draw: read the material again on the 2-unit card

static float feature(const char *name)
{
	if (!Q_stricmp(name, "GL_MAX_TEXTURE_UNITS_ARB"))
		return card_high ? 4 : 2;
	if (!Q_stricmp(name, "GL_ARB_texture_env_add"))
		return 1;
	static const char *const high[] = {"GL_ARB_texture_cube_map", "GL_NV_texture_shader", "GL_NV_register_combiners",
					   "GL_ARB_texture_env_combine", "GL_ARB_texture_env_dot3"};
	for (size_t i = 0; i < sizeof high / sizeof *high && card_high; i++)
		if (!Q_stricmp(name, high[i]))
			return 1;
	return 0; // ATI_fragment_shader, the rest
}

static int requires_line(void)
{
	int result = 0, term = 1, negate = 0, have = 0;
	for (const char *t; *(t = parse(1));) {
		if (!strcmp(t, "||")) {
			result |= have && term;
			term = 1, negate = 0, have = 0;
		} else if (!strcmp(t, "&&")) {
			// both sides of a term must hold: fold into the current term
		} else if (!strcmp(t, "!"))
			negate = !negate;
		else {
			float v;
			if (!Q_stricmp(t, "cvar")) {
				cvar_t *c = Cvar_Get(parse(1), "0", 0);
				v = !Q_stricmp(c->name, "sys_cpuMHz") && !c->value ? 3000 : c->value; // a modern CPU
			} else
				v = feature(t);
			const char *rest = text_p;
			char op[8];
			SDL_strlcpy(op, parse(1), sizeof op);
			int ok;
			if (strchr("<>=!", op[0]) && op[0] && (op[1] == 0 || op[1] == '='))
				ok = compare(v, op, parse_float());
			else {
				text_p = rest; // no comparison
				ok = v != 0;
			}
			term &= negate ? !ok : ok;
			negate = 0;
			have = 1;
		}
	}
	return result | (have && term);
}

// ---- materials

#define MAX_MATERIALS 4096
static material_t *materials[MAX_MATERIALS];
static nametab_t material_names; // by usage + name
static namecache_t material_cache; // the per-frame callers' names
static const material_t *find_material(const char *name, int usage);
static const char *material_body(const char *key, int usage, int *scripted);
static unsigned body_hash(const char *body);
static void build_material(material_t *m, const char *key, int usage);
static int num_materials;
static char **script_names; // where each script material's text starts (by name: first wins)
static const char **script_bodies;
static int num_scripts;
static char *script_text[256];
static int num_script_files;

static int blend_factor(const char *t)
{
	static const char *names[] = {"GL_ZERO", "GL_ONE", "GL_SRC_COLOR", "GL_ONE_MINUS_SRC_COLOR", "GL_DST_COLOR",
				      "GL_ONE_MINUS_DST_COLOR", "GL_SRC_ALPHA", "GL_ONE_MINUS_SRC_ALPHA", "GL_DST_ALPHA",
				      "GL_ONE_MINUS_DST_ALPHA", "GL_SRC_ALPHA_SATURATE"};
	for (int i = 0; i < (int)(sizeof names / sizeof *names); i++)
		if (!Q_stricmp(t, names[i]))
			return i;
	Com_DPrintf("shader: unknown blend factor %s\n", t);
	return BLEND_ONE;
}

static void parse_wave(wave_t *w)
{
	static const char *names[] = {"sin", "triangle", "square", "sawtooth", "inversesawtooth", "noise"};
	const char *t = parse(1);
	w->func = WAVE_SIN;
	for (int i = 0; i < 6; i++)
		if (!Q_stricmp(t, names[i]))
			w->func = i;
	w->base = parse_float();
	w->amp = parse_float();
	w->phase = parse_float();
	w->freq = parse_float();
}

// CollapseMultitexture (0x4fb530): the first two stages as one with two bundles when the second
// has one image and a pair of blends the texture units can do in one pass (table 0x5404d8): the
// first stage's state but its blend, which becomes the table's. Their rgbGen/alphaGen must match,
// or (modulate) the second's be identity; add needs an identity first
static int collapse_stages(material_t *m)
{
	enum { N = BLEND_ONE | BLEND_ZERO << 4, F = BLEND_DST_COLOR | BLEND_ZERO << 4, G = BLEND_ZERO | BLEND_SRC_COLOR << 4,
	       A = BLEND_ONE | BLEND_ONE << 4, B = BLEND_SRC_ALPHA | BLEND_ONE_MINUS_SRC_ALPHA << 4 };
	static const struct {
		int a, b, combine, blend;
	} table[9] = {{N, G, COMBINE_MODULATE, N}, {N, F, COMBINE_MODULATE, N}, {F, F, COMBINE_MODULATE, F},
		      {G, F, COMBINE_MODULATE, F}, {F, G, COMBINE_MODULATE, F}, {G, G, COMBINE_MODULATE, F},
		      {N, A, COMBINE_ADD, N},	   {A, A, COMBINE_ADD, A},	{N, B, COMBINE_DECAL, N}};
	stage_t *s0 = &m->stages[0], *s1 = &m->stages[1];
	if (m->num_stages < 2 || s1->num_bundles != 1 || s0->num_bundles > 1 || s0->alpha_func != s1->alpha_func ||
	    s0->depth_equal != s1->depth_equal || s0->per_light != s1->per_light)
		return 0;
	int a = s0->blend_src | s0->blend_dst << 4, b = s1->blend_src | s1->blend_dst << 4, i = 0;
	while (i < 9 && (table[i].a != a || table[i].b != b))
		i++;
	if (i == 9)
		return 0;
	int add = table[i].combine == COMBINE_ADD;
	if (add && s0->rgbgen != RGBGEN_IDENTITY)
		return 0;
	if (!(s0->rgbgen == s1->rgbgen && s0->alphagen == s1->alphagen) &&
	    !(table[i].combine == COMBINE_MODULATE && s1->rgbgen == RGBGEN_IDENTITY && s1->alphagen == ALPHAGEN_IDENTITY))
		return 0;
	if (s0->rgbgen == RGBGEN_WAVE && memcmp(&s0->rgb_wave, &s1->rgb_wave, sizeof s0->rgb_wave))
		return 0;
	if (s0->alphagen == ALPHAGEN_WAVE && memcmp(&s0->alpha_wave, &s1->alpha_wave, sizeof s0->alpha_wave))
		return 0;
	if (s0->bundles[0].map == MAP_LIGHTMAP) { // the lightmap goes to the second unit
		s0->bundles[1] = s0->bundles[0];
		s0->bundles[0] = s1->bundles[0];
	} else
		s0->bundles[1] = s1->bundles[0];
	s0->bundles[1].combine = table[i].combine;
	s0->bundles[0].combine = COMBINE_MODULATE;
	s0->num_bundles = 2;
	s0->blend_src = table[i].blend & 15, s0->blend_dst = table[i].blend >> 4;
	memmove(&m->stages[1], &m->stages[2], (m->num_stages - 2) * sizeof *m->stages);
	m->num_stages--;
	return 1;
}

// deformVertexes <type> ... (0x4f9d20)
static void parse_deform(material_t *m)
{
	const char *t = parse(1);
	if (!*t || m->num_deforms == MAX_DEFORMS)
		return;
	deform_t *d = &m->deforms[m->num_deforms];
	memset(d, 0, sizeof *d);
	if (!Q_stricmp(t, "projectionShadow"))
		d->type = DEFORM_PROJECTION_SHADOW;
	else if (!Q_stricmp(t, "autosprite"))
		d->type = DEFORM_AUTOSPRITE;
	else if (!Q_stricmp(t, "autosprite2"))
		d->type = DEFORM_AUTOSPRITE2;
	else if (!Q_stricmpn(t, "text", 4))
		d->type = DEFORM_TEXT;
	else if (!Q_stricmp(t, "bulge")) {
		for (int i = 0; i < 3; i++)
			d->vec[i] = parse_float();
		d->type = DEFORM_BULGE;
	} else if (!Q_stricmp(t, "wave") || !Q_stricmp(t, "flap")) {
		int flap = !Q_stricmp(t, "flap");
		d->type = DEFORM_WAVE;
		if (flap) {
			t = parse(1);
			if (!Q_stricmp(t, "s") || !Q_stricmp(t, "x"))
				d->type = DEFORM_FLAP_S;
			else if (!Q_stricmp(t, "t") || !Q_stricmp(t, "y"))
				d->type = DEFORM_FLAP_T;
			else
				return; // "flap axis must be one of (s, t, x, y)"
		}
		float div = parse_float();
		d->spread = div == 0 ? 100 : 1 / div; // "illegal div value of 0": 100
		parse_wave(&d->wave);
	} else if (!Q_stricmp(t, "normal")) {
		d->wave.amp = parse_float();
		d->wave.freq = parse_float();
		d->type = DEFORM_NORMAL;
	} else if (!Q_stricmp(t, "syncnormal")) { // the wave before it, its amplitude scaled
		if (!m->num_deforms || m->deforms[m->num_deforms - 1].type != DEFORM_WAVE)
			return; // "syncNormal must follow deformVertexes wave"
		*d = m->deforms[m->num_deforms - 1];
		d->wave.amp *= parse_float();
		d->type = DEFORM_SYNC_NORMAL;
	} else if (!Q_stricmp(t, "move")) {
		for (int i = 0; i < 3; i++)
			d->vec[i] = parse_float();
		parse_wave(&d->wave);
		d->type = DEFORM_MOVE;
	} else
		return; // "unknown deformVertexes subtype"
	m->num_deforms++;
}

static void parse_vector(float v[3]) // ( x y z )
{
	parse(1);
	for (int i = 0; i < 3; i++)
		v[i] = parse_float();
	parse(1);
}

static void parse_map(bundle_t *b, const char *t)
{
	b->num_images = 1;
	if (!Q_stricmp(t, "$lightmap")) {
		b->map = MAP_LIGHTMAP;
		b->tcgen = TCGEN_LIGHTMAP;
	} else if (!Q_stricmp(t, "$whiteimage") || !Q_stricmp(t, "*white"))
		b->map = MAP_WHITE;
	else if (!Q_stricmp(t, "$texturename") && texture_name)
		SDL_strlcpy(b->images[0], texture_name, sizeof b->images[0]);
	else
		SDL_strlcpy(b->images[0], t, sizeof b->images[0]);
}

// a texEnvCombine block after its "{" (0x4f2630, functions 0x4f20a0): [const = ( r g b [a] )
// [* identityLighting]], "rgb = FUNC(src, src[, src]) [* 1|2|4]", [alpha = ...] (default
// REPLACE(At)); sources [1 -]{C,A}{p,t,f,c}, no C in an alpha line, the third one an alpha
static int env_arg(const char *a, int alpha, int third)
{
	int inv = !strncmp(a, "1-", 2);
	a += inv * 2;
	if ((a[0] != 'c' && a[0] != 'a') || !strchr("ptfc", a[1]) || !a[1] || a[2] || (alpha && a[0] == 'c') ||
	    (third && (inv || a[0] == 'c')))
		return -1;
	return (int)(strchr("ptfc", a[1]) - "ptfc") | (a[0] == 'a') << 2 | inv << 3;
}

// the block's tokens up to its "}", lower case, with "(", ")", ",", "=" and "*" apart and "1 - src"
// as one "1-src"
static int texenv_tokens(char (*tok)[32], int max)
{
	char text[1024] = "";
	for (const char *t; *(t = parse(0)) && strcmp(t, "}");)
		snprintf(text + strlen(text), sizeof text - strlen(text), "%s ", t);
	int n = 0;
	for (const char *p = text; *p && n < max;) {
		if (*p == ' ') {
			p++;
			continue;
		}
		int len = strchr("(),=*-", *p) ? 1 : (int)strcspn(p, " (),=*-");
		snprintf(tok[n], 32, "%.*s", len < 31 ? len : 31, p);
		for (char *c = tok[n]; *c; c++)
			*c = (char)tolower((unsigned char)*c);
		p += len;
		if (n >= 2 && !strcmp(tok[n - 1], "-") && !strcmp(tok[n - 2], "1")) {
			char src[32];
			memcpy(src, tok[n], sizeof src);
			snprintf(tok[n - 2], 32, "1-%.29s", src);
			n--;
		} else
			n++;
	}
	return n;
}

static int parse_texenv(bundle_t *b)
{
	static const char *const funcs[] = {"replace", "modulate", "add",	   "add_signed",
					    "interpolate", "subtract", "dot3_rgb", "dot3_rgba"};
	char tok[96][32];
	int n = texenv_tokens(tok, 96), i = 0;
	b->env_const[0] = b->env_const[1] = b->env_const[2] = b->env_const[3] = 1;
	b->env[1] = ENV_REPLACE | (1 | 4) << 4; // no alpha line: REPLACE(At)
	if (i < n && !strcmp(tok[i], "const")) { // const = ( r g b [a] ) [* identityLighting]
		if (i + 6 > n || strcmp(tok[i + 1], "=") || strcmp(tok[i + 2], "("))
			return 0;
		i += 3;
		int k = 0;
		for (; k < 4 && i < n && strcmp(tok[i], ")"); k++, i++)
			b->env_const[k] = (float)atof(tok[i]);
		if (k < 3 || i >= n || strcmp(tok[i++], ")"))
			return 0;
		if (i < n && !strcmp(tok[i], "*")) {
			if (i + 1 >= n || strcmp(tok[i + 1], "identitylighting"))
				return 0;
			for (k = 0; k < 3; k++)
				b->env_const[k] *= 0.5f; // identityLight (overbright on)
			i += 2;
		}
	}
	for (int which = 0; which < 2 && i < n; which++) {
		if (strcmp(tok[i], which ? "alpha" : "rgb") || i + 3 > n || strcmp(tok[i + 1], "="))
			return 0;
		char *name = tok[i + 2], *arb = strstr(name, "_arb");
		if (arb && !arb[4])
			*arb = 0;
		int f = 0;
		while (f < 8 && strcmp(name, funcs[f]))
			f++;
		if (f == 8 || (which && f >= ENV_DOT3_RGB) || i + 4 > n || strcmp(tok[i + 3], "("))
			return 0;
		int want = f == ENV_REPLACE ? 1 : f == ENV_INTERPOLATE ? 3 : 2, code = f;
		i += 4;
		for (int a = 0; a < want; a++) {
			int v = i < n ? env_arg(tok[i++], which, a == 2) : -1;
			if (v < 0 || i >= n || strcmp(tok[i++], a == want - 1 ? ")" : ","))
				return 0;
			code |= v << (4 + 5 * a);
		}
		if (i < n && !strcmp(tok[i], "*")) { // a scale of 1, 2 or 4
			float sc = i + 1 < n ? (float)atof(tok[i + 1]) : 0;
			if (sc != 1 && sc != 2 && sc != 4)
				return 0;
			code |= (sc == 4 ? 2 : sc == 2) << 19;
			i += 2;
		}
		b->env[which] = code;
		if (f == ENV_DOT3_RGBA && i < n) // "alpha not allowed in texEnvCombine if rgb is DOT3_RGBA_ARB"
			return 0;
	}
	if (i != n || !n)
		return 0; // "missing 'rgb' equation", or something after
	b->combine = COMBINE_ENV;
	return 1;
}

// one { } stage; 0 when its requires lines rule it out
static int parse_stage(stage_t *s)
{
	int ok = 1, have_blend = 0, depth_write = -1, odd = 0, cubes = 0, texenv = 0; // odd: needs what we don't draw
	bundle_t *b = &s->bundles[0], extra;
	s->num_bundles = 1;
	s->blend_src = BLEND_ONE, s->blend_dst = BLEND_ZERO;
	s->rgbgen = -1;
	s->alphagen = -1;
	s->alpha = 1;
	for (;;) {
		const char *t = parse(0);
		if (!*t)
			return 0;
		if (!strcmp(t, "}"))
			break;
		if (!strcmp(t, "{")) { // texEnvCombine and register combiner blocks
			if (texenv && card_high && !s->water && b != &s->bundles[0]) // the 2-unit card lacks env_combine
				odd |= !parse_texenv(b);
			else {
				odd |= !s->water;
				skip_block();
			}
			texenv = 0;
			continue;
		}
		if (!Q_stricmp(t, "texenvcombine")) {
			texenv = 1;
			continue;
		}
		if (!Q_stricmp(t, "requires"))
			ok &= requires_line();
		else if (!Q_stricmp(t, "nextbundle")) {
			if (s->water) // the water's cube map bundles: in s->cube
				memset(b = &extra, 0, sizeof extra);
			else if (s->num_bundles == (card_high ? MAX_BUNDLES : 2))
				ok = card_high ? (odd = 1) : 0; // more units (on the 2-unit card requires keeps these out)
			else
				b = &s->bundles[s->num_bundles++];
		} else if (!Q_stricmp(t, "watermap")) { // 0x4f3b20: w h world_w world_h wind dir_x dir_y amplitude
			water_parms_t *w = &s->water_parms;
			w->width = atoi(parse(1)), w->height = atoi(parse(1));
			w->world_w = parse_float(), w->world_h = parse_float(), w->wind = parse_float();
			w->dir[0] = parse_float(), w->dir[1] = parse_float(), w->amplitude = parse_float();
			w->gravity = 800;
			float l = sqrtf(w->dir[0] * w->dir[0] + w->dir[1] * w->dir[1]);
			if (l > 0)
				w->dir[0] /= l, w->dir[1] /= l;
			s->water = 1, b->map = MAP_WATER;
		} else if (!Q_stricmp(t, "cubemap")) {
			t = parse(1);
			if (!s->water)
				odd = 1;
			else if (Q_stricmp(t, "$renormalize") && cubes < 2) // the normalization cube: the shader normalizes
				SDL_strlcpy(s->cube[cubes++], t, sizeof s->cube[0]);
		} else if (!Q_stricmp(t, "nvregcombiners") && s->water) { // its alpha line (the block is skipped next)
			const char *a = strstr(text_p, "out.a"), *semi = a ? strchr(a, ';') : NULL;
			char line[64] = "";
			if (semi)
				snprintf(line, sizeof line, "%.*s", (int)(semi - a), a);
			s->water_alpha = strstr(line, "tex3.a") != NULL;
		} else if (!Q_stricmp(t, "nvtexshader") || !Q_stricmp(t, "nvregcombiners") || !Q_stricmp(t, "atifragmentshader"))
			odd |= !s->water;
		else if (!Q_stricmp(t, "map") || !Q_stricmp(t, "clampmap")) {
			if (!Q_stricmp(t, "clampmap"))
				b->clamp_s = b->clamp_t = 1;
			t = parse(1);
			// map [clamp | clampx/clamps | clampy/clampt] [nomip] [noopt | only32bit | only16bit |
			// heightToNormal] <image>; the last four are load hints we don't need (viewhands.stype
			// has noopt)
			for (;; t = parse(1)) {
				if (!Q_stricmp(t, "clamp"))
					b->clamp_s = b->clamp_t = 1;
				else if (!Q_stricmp(t, "clampx") || !Q_stricmp(t, "clamps"))
					b->clamp_s = 1;
				else if (!Q_stricmp(t, "clampy") || !Q_stricmp(t, "clampt"))
					b->clamp_t = 1;
				else if (!Q_stricmp(t, "nomip"))
					b->nomip = 1;
				else if (!Q_stricmp(t, "picmip")) // the image's own options (0x4f34ad)
					b->picmip_opt = 1;
				else if (!Q_stricmp(t, "nopicmip"))
					b->picmip_opt = 2;
				else if (Q_stricmp(t, "noopt") && Q_stricmp(t, "only32bit") && Q_stricmp(t, "only16bit") &&
					 Q_stricmp(t, "heightToNormal"))
					break;
			}
			if (!Q_stricmp(t, "$dlight"))
				ok = 0; // dynamic light passes: later
			parse_map(b, t);
		} else if (!Q_stricmp(t, "animmap")) {
			b->anim_freq = parse_float();
			b->num_images = 0;
			for (const char *f; *(f = parse(1));)
				if (b->num_images < MAX_ANIM_FRAMES)
					SDL_strlcpy(b->images[b->num_images++], f, sizeof b->images[0]);
		} else if (!Q_stricmp(t, "blendfunc")) {
			t = parse(1);
			int src, dst;
			if (!Q_stricmp(t, "add"))
				src = BLEND_ONE, dst = BLEND_ONE;
			else if (!Q_stricmp(t, "filter") || !Q_stricmp(t, "multiply"))
				src = BLEND_DST_COLOR, dst = BLEND_ZERO;
			else if (!Q_stricmp(t, "blend"))
				src = BLEND_SRC_ALPHA, dst = BLEND_ONE_MINUS_SRC_ALPHA;
			else {
				src = blend_factor(t);
				dst = blend_factor(parse(1));
			}
			if (b != &s->bundles[0]) // a later bundle: how it combines with the ones before
				b->combine = src == BLEND_ONE && dst == BLEND_ONE ? COMBINE_ADD
					     : src == BLEND_SRC_ALPHA		? COMBINE_DECAL
										: COMBINE_MODULATE;
			else {
				s->blend_src = src, s->blend_dst = dst;
				have_blend = 1;
			}
		} else if (!Q_stricmp(t, "alphafunc")) {
			t = parse(1);
			s->alpha_func = !Q_stricmp(t, "GT0") ? ALPHAFUNC_GT0 : !Q_stricmp(t, "LT128") ? ALPHAFUNC_LT128 : ALPHAFUNC_GE128;
		} else if (!Q_stricmp(t, "perlight")) {
			if (s->num_bundles == 1) // "not allowed in nextbundle" (0x4f8390)
				s->per_light = 1;
		} else if (!Q_stricmp(t, "depthwrite"))
			depth_write = 1;
		else if (!Q_stricmp(t, "depthfunc"))
			s->depth_equal = !Q_stricmp(parse(1), "equal");
		else if (!Q_stricmp(t, "rgbgen")) {
			t = parse(1);
			if (!Q_stricmp(t, "identity"))
				s->rgbgen = RGBGEN_IDENTITY;
			else if (!Q_stricmp(t, "identitylighting"))
				s->rgbgen = RGBGEN_IDENTITY_LIGHTING;
			else if (!Q_stricmp(t, "vertex"))
				s->rgbgen = RGBGEN_VERTEX;
			else if (!Q_stricmp(t, "exactvertex"))
				s->rgbgen = RGBGEN_EXACT_VERTEX;
			else if (!Q_stricmp(t, "oneminusvertex"))
				s->rgbgen = RGBGEN_ONE_MINUS_VERTEX;
			else if (!Q_stricmp(t, "wave")) {
				s->rgbgen = RGBGEN_WAVE;
				parse_wave(&s->rgb_wave);
			} else if (!Q_stricmp(t, "const") || !Q_stricmp(t, "constant") || !Q_stricmp(t, "constlighting")) {
				int lighting = !Q_stricmp(t, "constlighting");
				s->rgbgen = RGBGEN_CONST;
				parse_vector(s->color);
				if (lighting) // scaled like identityLighting
					for (int i = 0; i < 3; i++)
						s->color[i] *= 0.5f;
			} else if (!Q_stricmp(t, "entity") || !Q_stricmp(t, "oneminusentity"))
				s->rgbgen = RGBGEN_ENTITY;
			else if (!Q_stricmp(t, "lightingdiffuse"))
				s->rgbgen = RGBGEN_LIGHTING_DIFFUSE;
			else if (!Q_stricmp(t, "dot") || !Q_stricmp(t, "oneminusdot") || !Q_stricmp(t, "lightingambient") ||
				 !Q_stricmp(t, "lightingspecular")) {
				s->rgbgen = RGBGEN_IDENTITY_LIGHTING; // paths we don't take
				odd = 1;
			} // else "unknown rgbGen parameter" (0x4f8390): the default below (foliage_detail's lightingPrecalc)
		} else if (!Q_stricmp(t, "alphagen")) {
			t = parse(1);
			if (!Q_stricmp(t, "vertex"))
				s->alphagen = ALPHAGEN_VERTEX;
			else if (!Q_stricmp(t, "oneminusvertex"))
				s->alphagen = ALPHAGEN_ONE_MINUS_VERTEX;
			else if (!Q_stricmp(t, "wave")) {
				s->alphagen = ALPHAGEN_WAVE;
				parse_wave(&s->alpha_wave);
			} else if (!Q_stricmp(t, "const") || !Q_stricmp(t, "constlighting")) {
				s->alphagen = ALPHAGEN_CONST;
				s->alpha = parse_float();
			} else if (!Q_stricmp(t, "entity"))
				s->alphagen = ALPHAGEN_ENTITY;
			else
				s->alphagen = ALPHAGEN_IDENTITY;
		} else if (!Q_stricmp(t, "tcgen") || !Q_stricmp(t, "texgen")) {
			t = parse(1);
			if (!Q_stricmp(t, "environment"))
				b->tcgen = TCGEN_ENVIRONMENT;
			else if (!Q_stricmp(t, "lightmap"))
				b->tcgen = TCGEN_LIGHTMAP;
			else if (!Q_stricmp(t, "vector")) {
				b->tcgen = TCGEN_VECTOR;
				parse_vector(b->tcgen_vec[0]);
				parse_vector(b->tcgen_vec[1]);
			} else { // the water's cube map coordinates (the shader makes them), else paths we don't take
				b->tcgen = TCGEN_TEXTURE;
				odd |= !s->water;
			}
		} else if (!Q_stricmp(t, "tcmod")) {
			t = parse(1);
			if (b->num_tcmods == MAX_TCMODS) {
				skip_line();
				continue;
			}
			tcmod_t *m = &b->tcmods[b->num_tcmods++];
			if (!Q_stricmp(t, "scroll") || !Q_stricmp(t, "scale")) {
				m->type = !Q_stricmp(t, "scroll") ? TCMOD_SCROLL : TCMOD_SCALE;
				m->p[0] = parse_float();
				m->p[1] = parse_float();
			} else if (!Q_stricmp(t, "rotate")) {
				m->type = TCMOD_ROTATE;
				m->p[0] = parse_float();
			} else if (!Q_stricmp(t, "stretch")) {
				m->type = TCMOD_STRETCH;
				parse_wave(&m->wave);
			} else if (!Q_stricmp(t, "turb")) { // turb <base> amp phase freq
				m->type = TCMOD_TURB;
				m->wave.base = parse_float();
				m->wave.amp = parse_float();
				m->wave.phase = parse_float();
				m->wave.freq = parse_float();
			} else if (!Q_stricmp(t, "transform")) {
				m->type = TCMOD_TRANSFORM;
				for (int i = 0; i < 6; i++)
					m->p[i] = parse_float();
			} else if (!Q_stricmp(t, "swap")) // s, t -> t, 1 - s (0x515320)
				m->type = TCMOD_SWAP;
			else if (!Q_stricmp(t, "entitytranslate")) // a scroll by the entity's texture offset (0x515440)
				m->type = TCMOD_ENTITY_TRANSLATE;
			else
				b->num_tcmods--; // ponytail: negate/reverse/bumpmapFrame (cube map coordinates) not taken
		}
		skip_line();
	}
	if (s->water && cubes < 2)
		odd = 1;
	if (ok && odd)
		unsupported = 1;
	if (s->rgbgen < 0) // Q3's default: identityLighting, identity when blended by the destination
		s->rgbgen = s->blend_src == BLEND_ONE || s->blend_src == BLEND_SRC_ALPHA ? RGBGEN_IDENTITY_LIGHTING
											 : RGBGEN_IDENTITY;
	// rgbGen vertex without an alphaGen keeps the vertex alpha (the original's "white" rules and
	// bands of the scoreboard are see-through)
	if (s->alphagen < 0)
		s->alphagen = s->rgbgen == RGBGEN_VERTEX ? ALPHAGEN_VERTEX : ALPHAGEN_IDENTITY;
	// an unblended stage writes depth; a blended one only when asked
	s->depth_write = depth_write >= 0 ? depth_write : !have_blend || (s->blend_src == BLEND_ONE && s->blend_dst == BLEND_ZERO);
	return ok;
}

static void parse_material(material_t *m)
{
	m->sort = 0;
	int nomip = 0, nopicmip = 0, picmip2 = 0;
	for (;;) {
		const char *t = parse(0);
		if (!*t || !strcmp(t, "}"))
			break;
		if (!Q_stricmp(t, "nomipmaps")) { // the whole material's images without mipmaps
			nomip = 1;
			continue;
		}
		// texture quality (0x4fad22): every image may be reduced unless the material says nopicmip;
		// picmip2 takes r_picmip2 instead of r_picmip
		if (!Q_stricmp(t, "nopicmip")) {
			nopicmip = 1;
			continue;
		}
		if (!Q_stricmp(t, "picmip2")) {
			picmip2 = 1;
			continue;
		}
		if (!strcmp(t, "{")) {
			stage_t s;
			memset(&s, 0, sizeof s);
			if (parse_stage(&s) && m->num_stages < MAX_STAGES) {
				m->stages[m->num_stages++] = s;
				m->flags |= s.per_light ? MF_PER_LIGHT : 0;
			}
			continue;
		}
		if (!Q_stricmp(t, "surfaceparm")) {
			t = parse(1);
			if (!Q_stricmp(t, "sky"))
				m->flags |= MF_SKY;
			else if (!Q_stricmp(t, "nodraw"))
				m->flags |= MF_NODRAW;
		} else if (!Q_stricmp(t, "cull")) {
			t = parse(1);
			m->cull = !Q_stricmp(t, "none") || !Q_stricmp(t, "disable") || !Q_stricmp(t, "twosided") ? CULL_NONE
				  : !Q_stricmp(t, "back") || !Q_stricmp(t, "backside") || !Q_stricmp(t, "backsided")
				      ? CULL_BACK
				      : CULL_FRONT;
		} else if (!Q_stricmpn(t, "polygonoffset", 13)) // polygonOffset1/2: stronger in CoD, one level here
			m->flags |= MF_POLYGON_OFFSET;
		else if (!Q_stricmp(t, "nofog"))
			m->flags |= MF_NOFOG;
		else if (!Q_stricmp(t, "skyparms")) {
			t = parse(1);
			if (strcmp(t, "-"))
				SDL_strlcpy(m->sky_box, t, sizeof m->sky_box);
			m->flags |= MF_SKY;
		} else if (!Q_stricmp(t, "sunfile"))
			SDL_strlcpy(m->sunfile, parse(1), sizeof m->sunfile);
		else if (!Q_stricmp(t, "deformvertexes"))
			parse_deform(m);
		else if (!Q_stricmp(t, "sort")) {
			static const struct {
				const char *name;
				float value;
			} sorts[] = {{"portal", 1},	{"sky", 2},	     {"ocean", 3},	{"boathull", 4}, {"opaque", 5},
				     {"decal", 6},	{"seeThrough", 7},   {"banner", 8},	{"underwater", 10}, {"water", 11},
				     {"corona", 12},	{"innerBlend", 13},  {"outerBlend", 14}, {"blend", 15},	 {"blend2", 16},
				     {"blend3", 17},	{"blend4", 18},	     {"additive", 19},	{"nearest", 22}};
			t = parse(1);
			m->sort = (float)atof(t);
			for (size_t i = 0; i < sizeof sorts / sizeof *sorts; i++)
				if (!Q_stricmp(t, sorts[i].name))
					m->sort = sorts[i].value;
		}
		skip_line();
	}
	if (m->flags & MF_SKY)
		m->sort = SORT_SKY;
	if (!m->sort && m->num_stages) { // FinishShader 0x4fba30
		const stage_t *s = &m->stages[0];
		if (s->blend_src != BLEND_ONE || s->blend_dst != BLEND_ZERO)
			m->sort = s->depth_write ? SORT_SEE_THROUGH : SORT_BLEND;
		else if (s->alpha_func)
			m->sort = SORT_SEE_THROUGH;
	}
	if (!m->sort)
		m->sort = SORT_OPAQUE;
	while (m->num_stages > 1 && collapse_stages(m))
		;
	for (int k = 0; k < m->num_stages; k++) // the image flags (0x4f3426): the material's, then the map line's
		for (int b = 0; b < MAX_BUNDLES; b++) {
			bundle_t *bu = &m->stages[k].bundles[b];
			if (nomip)
				bu->nomip = 1;
			int allow = bu->picmip_opt ? bu->picmip_opt == 1 : !nopicmip;
			bu->picmip = allow ? picmip2 ? 2 : 1 : 0;
		}
}

// remember where each material's text starts; parsed on first use
void R_ParseShaderText(const char *text)
{
	char *copy = CopyString(text);
	if (num_script_files < (int)(sizeof script_text / sizeof *script_text))
		script_text[num_script_files++] = copy;
	text_p = copy;
	for (;;) {
		const char *t = parse(0);
		if (!*t)
			break;
		char name[64];
		SDL_strlcpy(name, t, sizeof name);
		for (char *c = name; *c; c++)
			*c = *c == '\\' ? '/' : (char)tolower((unsigned char)*c);
		const char *brace = parse(0);
		if (strcmp(brace, "{"))
			break; // malformed: stop this file
		script_names = realloc(script_names, (num_scripts + 1) * sizeof *script_names);
		script_bodies = realloc(script_bodies, (num_scripts + 1) * sizeof *script_bodies);
		script_names[num_scripts] = CopyString(name);
		script_bodies[num_scripts++] = text_p;
		skip_block();
	}
}

static unsigned text_hash(const char *s, int len)
{
	unsigned h = 2166136261u; // FNV-1a
	for (int i = 0; i < len; i++)
		h = (h ^ (uint8_t)s[i]) * 16777619u;
	return h;
}

static void free_scripts(void)
{
	for (int i = 0; i < num_scripts; i++)
		free(script_names[i]);
	for (int i = 0; i < num_script_files; i++)
		free(script_text[i]);
	free(script_names);
	free(script_bodies);
	script_names = NULL;
	script_bodies = NULL;
	num_scripts = num_script_files = 0;
}

// scripts/ then fxshaders/ (the effects', ScanAndLoadShaderFiles 0x4fd560). Again when the
// visible paks change (a server's downloaded paks show only while it references them): the
// scripts as the paks in use now have them, and a material built already from other text
// (another mod's same-named script or file, or none) built again in place (callers keep their
// pointers). Two mods' paks both have scripts/hitmarker.shader: zzz_hitmarker_v4's
// gfx/hud/hitmarker_x, zzz_revive's HitIndication.
void R_InitMaterials(void)
{
	free_scripts();
	int total = 0;
	for (int d = 0; d < 2; d++) {
		int n;
		char **files = FS_ListFiles(d ? "fxshaders" : "scripts", ".shader", &n);
		for (int i = 0; i < n; i++) {
			void *buf;
			if (FS_ReadFile(files[i], &buf) >= 0) {
				R_ParseShaderText(buf);
				FS_FreeFile(buf);
			}
		}
		FS_FreeFileList(files);
		total += n;
	}
	// ours: the sun's glare/blind cover (r_sun.c), dst * (1 - alpha) + color, the color as given
	// (state 0x10062)
	R_ParseShaderText("libcod1/sun_cover\n{\n\tnopicmip\n\tnomipmaps\n\t{\n\t\tmap $whiteimage\n"
			  "\t\tblendFunc GL_ONE GL_ONE_MINUS_SRC_ALPHA\n\t\trgbGen exactVertex\n\t\talphaGen vertex\n\t}\n}\n");
	int rebuilt = 0;
	for (int i = 0; i < num_materials; i++) {
		material_t *m = materials[i];
		int scripted;
		if (body_hash(material_body(m->name, m->usage, &scripted)) == m->source_hash)
			continue;
		char key[64];
		SDL_strlcpy(key, m->name, sizeof key);
		build_material(m, key, m->usage);
		rebuilt++;
	}
	Com_Printf("R_InitMaterials: %d materials from %d scripts, %d rebuilt\n", num_scripts, total, rebuilt);
}

void R_FreeMaterials(void)
{
	for (int i = 0; i < num_materials; i++)
		free(materials[i]);
	NameTab_Clear(&material_names);
	NameCache_Clear(&material_cache);
	free_scripts();
	num_materials = 0;
}

// the body of shadertypes/<dir>/<type>.stype, read once ("{" ... "}" without a name)
static const char *shader_type(const char *name, int usage)
{
	static struct {
		char key[80];
		char *text;
	} types[256];
	static int num_types;
	const char *at = strrchr(name, '@'), *slash = strrchr(name, '/');
	const char *type = slash ? slash + 1 : name;
	if (!at || at < type)
		return NULL;
	char key[80], path[128];
	snprintf(key, sizeof key, "%s/%.*s", usage == MAT_MODEL ? "model" : usage == MAT_2D ? "2d" : "world", (int)(at - type), type);
	for (int i = 0; i < num_types; i++)
		if (!strcmp(types[i].key, key))
			return types[i].text;
	snprintf(path, sizeof path, "shadertypes/%s.stype", key);
	void *buf;
	char *text = NULL;
	if (FS_ReadFile(path, &buf) >= 0) {
		text = CopyString(buf);
		FS_FreeFile(buf);
	} else
		Com_DPrintf("R_FindMaterial: no shader type %s for %s\n", path, name);
	if (num_types < (int)(sizeof types / sizeof *types)) {
		SDL_strlcpy(types[num_types].key, key, sizeof types[0].key);
		types[num_types++].text = text;
	}
	return text;
}

// Q3's implicit materials: the image times the lightmap, the vertex colors or the light; 2D
// pictures blend by their alpha
static void implicit_material(material_t *m, int usage)
{
	stage_t *s = &m->stages[m->num_stages++];
	m->flags |= MF_IMPLICIT;
	m->sort = SORT_OPAQUE;
	s->blend_src = BLEND_ONE, s->blend_dst = BLEND_ZERO;
	s->depth_write = 1;
	s->alpha = 1;
	s->num_bundles = 1;
	s->bundles[0].num_images = 1;
	SDL_strlcpy(s->bundles[0].images[0], m->name, sizeof s->bundles[0].images[0]);
	s->bundles[0].picmip = 1; // without a script: the default flags, reducible
	switch (usage) {
	case MAT_LIGHTMAP:
		s->rgbgen = RGBGEN_IDENTITY;
		s->num_bundles = 2;
		s->bundles[1].map = MAP_LIGHTMAP;
		s->bundles[1].tcgen = TCGEN_LIGHTMAP;
		break;
	case MAT_VERTEX:
		s->rgbgen = RGBGEN_EXACT_VERTEX;
		break;
	case MAT_MODEL:
		s->rgbgen = RGBGEN_LIGHTING_DIFFUSE;
		break;
	default: // 2D (texture quality leaves it: as the 2d shader types' nopicmip)
		s->bundles[0].picmip = 0;
		s->rgbgen = RGBGEN_VERTEX;
		s->alphagen = ALPHAGEN_VERTEX;
		s->blend_src = BLEND_SRC_ALPHA, s->blend_dst = BLEND_ONE_MINUS_SRC_ALPHA;
		s->depth_write = 0;
		m->cull = CULL_NONE;
		m->sort = SORT_BLEND;
	}
}

const material_t *R_FindMaterial(const char *name, int usage)
{
	material_t *cached = NameCache_Find(&material_cache, name, usage);
	if (cached)
		return cached;
	const material_t *m = find_material(name, usage);
	NameCache_Add(&material_cache, name, usage, (void *)m);
	return m;
}

// the script (or shader type) text a material is built from, NULL: none (implicit)
static const char *material_body(const char *key, int usage, int *scripted)
{
	int i;
	for (i = 0; i < num_scripts && strcmp(script_names[i], key); i++)
		;
	*scripted = i < num_scripts;
	return *scripted ? script_bodies[i] : shader_type(key, usage);
}

static unsigned body_hash(const char *body) // its block, from the "{"
{
	if (!body)
		return 0;
	const char *saved = text_p;
	text_p = body;
	if (!strcmp(parse(0), "{"))
		skip_block();
	unsigned h = text_hash(body, (int)(text_p - body)) | 1;
	text_p = saved;
	return h;
}

static void build_material(material_t *m, const char *key, int usage)
{
	memset(m, 0, sizeof *m);
	SDL_strlcpy(m->name, key, sizeof m->name);
	m->usage = usage;
	int scripted;
	const char *saved = text_p;
	const char *body = material_body(key, usage, &scripted);
	m->source_hash = body_hash(body);
	for (card_high = 1; body; card_high--) { // the 4-unit card, else the 2-unit one
		material_t keep = *m;
		unsupported = 0;
		text_p = body;
		if (scripted)
			parse_material(m);
		else if (!strcmp(parse(0), "{")) {
			texture_name = key;
			parse_material(m);
			texture_name = NULL;
		}
		if (!unsupported || !card_high)
			break;
		Com_DPrintf("R_FindMaterial: %s read as the 2-unit card\n", key);
		*m = keep;
	}
	card_high = 0;
	text_p = saved;
	if (!m->num_stages && !(m->flags & (MF_NODRAW | MF_SKY)))
		implicit_material(m, usage);
}

static const material_t *find_material(const char *name, int usage)
{
	char key[64];
	SDL_strlcpy(key, name, sizeof key);
	for (char *c = key; *c; c++)
		*c = *c == '\\' ? '/' : (char)tolower((unsigned char)*c);
	char *dot = strrchr(key, '.');
	if (dot && (!strcmp(dot, ".tga") || !strcmp(dot, ".jpg") || !strcmp(dot, ".dds")))
		*dot = 0;
	char hkey[68]; // the usage before the name: one table for every usage
	snprintf(hkey, sizeof hkey, "%c%s", '0' + usage, key);
	material_t *found = NameTab_Find(&material_names, hkey);
	if (found)
		return found;
	if (num_materials == MAX_MATERIALS)
		Com_Error("R_FindMaterial: MAX_MATERIALS");
	material_t *m = calloc(1, sizeof *m);
	build_material(m, key, usage);
	materials[num_materials++] = m;
	NameTab_Add(&material_names, hkey, m);
	return m;
}
