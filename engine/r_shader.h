// libcod1 engine: materials from the shader scripts (scripts/*.shader), Quake 3's language with CoD's
// additions. See r_shader.c.
#pragma once
#include "r_water.h"

#define MAX_STAGES 8
#define MAX_BUNDLES 3
#define MAX_TCMODS 4
#define MAX_ANIM_FRAMES 8

enum { WAVE_SIN, WAVE_TRIANGLE, WAVE_SQUARE, WAVE_SAWTOOTH, WAVE_INVSAWTOOTH, WAVE_NOISE };
typedef struct {
	int func;
	float base, amp, phase, freq;
} wave_t;

enum { TCMOD_SCROLL, TCMOD_SCALE, TCMOD_ROTATE, TCMOD_STRETCH, TCMOD_TURB, TCMOD_TRANSFORM, TCMOD_SWAP,
       TCMOD_ENTITY_TRANSLATE };
typedef struct {
	int type;
	float p[6]; // scroll s t, scale s t, rotate deg/s, transform m00 m01 m10 m11 t0 t1
	wave_t wave; // stretch, turb (base unused)
} tcmod_t;

enum { MAP_IMAGE, MAP_LIGHTMAP, MAP_WHITE, MAP_WATER }; // MAP_WATER: the stage's waterMap image
enum { TCGEN_TEXTURE, TCGEN_LIGHTMAP, TCGEN_ENVIRONMENT, TCGEN_VECTOR };
enum { COMBINE_MODULATE, COMBINE_ADD, COMBINE_DECAL, COMBINE_ENV }; // how a later bundle joins the ones before
// texEnvCombine (COMBINE_ENV, 0x4f2630/0x4f20a0): env[0] rgb, env[1] alpha = function | arg0 << 4 |
// arg1 << 9 | arg2 << 14 | log2(scale) << 19; an arg: source (0 previous, 1 texture, 2 fragment
// color, 3 the bundle's constant) | 4 its alpha | 8 one minus it
enum { ENV_REPLACE, ENV_MODULATE, ENV_ADD, ENV_ADD_SIGNED, ENV_INTERPOLATE, ENV_SUBTRACT, ENV_DOT3_RGB, ENV_DOT3_RGBA };

typedef struct {
	int map;
	char images[MAX_ANIM_FRAMES][64];
	int num_images;
	float anim_freq;
	int clamp_s, clamp_t, nomip;
	int picmip;     // its image reduced by 0 none, 1 r_picmip, 2 r_picmip2 (texture quality, latched)
	int picmip_opt; // the map line's own: 0 none, 1 picmip, 2 nopicmip
	int tcgen;
	float tcgen_vec[2][3];
	tcmod_t tcmods[MAX_TCMODS];
	int num_tcmods;
	int combine;
	int env[2];
	float env_const[4]; // "const = ( r g b [a] ) [* identityLighting]", default 1 1 1 1
	void *tex[MAX_ANIM_FRAMES]; // the renderer's textures for images[], valid while tex_gen is its generation
	int tex_gen;
} bundle_t;

enum { RGBGEN_IDENTITY, RGBGEN_IDENTITY_LIGHTING, RGBGEN_VERTEX, RGBGEN_EXACT_VERTEX, RGBGEN_ONE_MINUS_VERTEX,
       RGBGEN_WAVE, RGBGEN_CONST, RGBGEN_ENTITY, RGBGEN_LIGHTING_DIFFUSE };
enum { ALPHAGEN_IDENTITY, ALPHAGEN_VERTEX, ALPHAGEN_ONE_MINUS_VERTEX, ALPHAGEN_WAVE, ALPHAGEN_CONST, ALPHAGEN_ENTITY };
enum { ALPHAFUNC_NONE, ALPHAFUNC_GT0, ALPHAFUNC_LT128, ALPHAFUNC_GE128 };
// blend factors (GL's)
enum { BLEND_ZERO, BLEND_ONE, BLEND_SRC_COLOR, BLEND_ONE_MINUS_SRC_COLOR, BLEND_DST_COLOR, BLEND_ONE_MINUS_DST_COLOR,
       BLEND_SRC_ALPHA, BLEND_ONE_MINUS_SRC_ALPHA, BLEND_DST_ALPHA, BLEND_ONE_MINUS_DST_ALPHA, BLEND_SRC_ALPHA_SATURATE };

typedef struct {
	bundle_t bundles[MAX_BUNDLES];
	int num_bundles;
	int blend_src, blend_dst; // ONE, ZERO: not blended
	int alpha_func, depth_write, depth_equal;
	int rgbgen, alphagen;
	wave_t rgb_wave, alpha_wave;
	float color[3], alpha;
	int per_light; // "perLight": drawn in the dynamic light pass only, once per light (stage flag 0x80)
	// a "waterMap" stage (the 4-unit card's water): bundle 0 the wave normal map (its tcGen and
	// tcMods), lit by two cube maps: the water's color along the normal, the reflection (alpha:
	// how much of it) along the reflected view; times the vertex color
	int water, water_alpha; // water_alpha: the reflection's alpha (the combiners' "out.a = tex3.a"), else the color's
	water_parms_t water_parms;
	char cube[2][64]; // <name>_rt .. _dn
} stage_t;

// deformVertexes (0x4f9d20; at most 3): wave and flap move vertices along their normals by the wave
// (flap times the s or t coordinate), syncNormal bends the normals by the wave before it
// (amplitude scaled), autosprite/autosprite2 turn quads to the view, bulge waves along the normal
// by s, move shifts along a vector, normal stirs the normals with noise, text0-7 (never set) hides
// the surface. projectionShadow is parsed and not applied
enum { DEFORM_WAVE = 1, DEFORM_FLAP_S, DEFORM_FLAP_T, DEFORM_NORMAL, DEFORM_SYNC_NORMAL, DEFORM_BULGE, DEFORM_MOVE,
       DEFORM_PROJECTION_SHADOW, DEFORM_AUTOSPRITE, DEFORM_AUTOSPRITE2, DEFORM_TEXT };
#define MAX_DEFORMS 3
typedef struct {
	int type;
	wave_t wave;
	float spread; // 1 / div
	float vec[3]; // move: the vector; bulge: width height speed
} deform_t;

enum { CULL_FRONT, CULL_BACK, CULL_NONE }; // Q3's names: "front" (the default) hides back faces
#define MF_SKY 1
#define MF_NODRAW 2
#define MF_POLYGON_OFFSET 4
#define MF_IMPLICIT 8 // no script: texture times lightmap or vertex colors
#define MF_NOFOG 16
#define MF_PER_LIGHT 64 // a stage is perLight (shader flag 0x80)

// sorts (CoD's values, R_ParseSort 0x4fa5b0)
#define SORT_PORTAL 1
#define SORT_SKY 2
#define SORT_OPAQUE 5
#define SORT_SEE_THROUGH 7
#define SORT_BLEND 15
#define SORT_NEAREST 22

// how a surface uses its material: picks the implicit material and the shader type directory
enum { MAT_LIGHTMAP, MAT_VERTEX, MAT_MODEL, MAT_2D };

typedef struct material_s {
	char name[64];
	int usage;
	float sort;
	int cull, flags;
	stage_t stages[MAX_STAGES];
	int num_stages;
	deform_t deforms[MAX_DEFORMS];
	int num_deforms;
	char sky_box[64]; // skyParms' far box: <name>_rt .. _dn
	char sunfile[64]; // a sky's sun: scripts/<sunfile>.sun (0x4faeb5)
	int images_gen; // the renderer's texture generation + 1 its images were loaded in (0: not yet)
	unsigned source_hash; // of the text it was built from (0: none): built again when that changes
} material_t;

void R_InitMaterials(void); // reads every scripts/*.shader
void R_ParseShaderText(const char *text); // adds the materials in a script (the first definition wins)
// the script's material; else for "dir/<type>@<image>" the shader type
// shadertypes/{world,model,2d}/<type>.stype with $texturename = the whole name; else the
// implicit one for the image
const material_t *R_FindMaterial(const char *name, int usage);
void R_FreeMaterials(void);
