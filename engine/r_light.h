// libcod1 engine: static lights of a map and the fixed-function lighting of models. See r_light.c.
#pragma once
#include "bsp.h"

#define MAX_ENT_LIGHTS 8

typedef struct {
	int type; // 1 sun, 2..4 point (attenuation variants), 5/7 spot, 8 sky (per entity)
	float color[3], lum; // color / luminance, luminance
	float ambient[3], diffuse[3]; // GL_AMBIENT, GL_DIFFUSE
	float pos[4]; // GL_POSITION: w 0 = direction toward the light
	float spot_dir[3], spot_exp, spot_cutoff; // cutoff in degrees, 180 = no spot
	float att[3]; // constant, linear, quadratic
} light_t;

typedef struct { // lights[] may point into sky[]: don't copy it
	int num;
	const light_t *lights[MAX_ENT_LIGHTS];
	float weights[MAX_ENT_LIGHTS];
	float ambient[3]; // GL_LIGHT_MODEL_AMBIENT
	int fullbright;   // no lighting: identityLight
	light_t sky[2];   // the diffuse sun as lights, when picked
} ent_light_t;

void R_LightInit(void); // commands
// lights, light vis cache and worldspawn sun/ambient of a loaded map
void R_LoadLights(const bsp_t *b);
// which lights reach a model at `center` (its bounds' middle), and how much
void R_SetupStaticModelLighting(const float center[3], ent_light_t *e);
// GL lighting of one vertex (material ambient = diffuse = 1), clamped to 0..1
void R_LightVertex(const ent_light_t *e, const float pos[3], const float normal[3], float out[3]);
// grid corners traced since R_LoadLights: the vis cache lacked them
extern int r_lightvis_misses;
