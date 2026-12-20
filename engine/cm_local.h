// libcod1 engine: collision model internals shared by cm.c and cm_patch.c
#pragma once
#include "cm.h"

#define SURFACE_CLIP_EPSILON 0.125f

typedef struct {
	float start[3], end[3], delta[3], delta_len2;
	float mins[3], maxs[3]; // symmetric around the trace's center
	float offsets[8][3];    // box corner by plane signbits
	float bounds[2][3];     // swept volume
	int contents, is_point;
	trace_t trace;
	int capsule;
	float radius, halfheight, sphere_offset[3], sphere_extents[3];
} work_t;

extern int cm_checkcount; // per trace: tests each brush/patch/terrain part once
extern struct cvar_s *cm_player_curve_clip; // 0: point traces pass through curves
extern struct cvar_s *cm_no_curves;         // 1: curves and terrain don't collide

// curved patches (cm_patch.c): facets built from a quadratic control grid
typedef struct patch_collide_s patch_collide_t;
// bounds: filled with the subdivided grid's bounds, grown by 1
patch_collide_t *CM_GeneratePatchCollide(int width, int height, int max_error, const float (*points)[3],
					 float bounds[2][3]);
void CM_FreePatchCollide(patch_collide_t *pc);
void CM_TraceThroughPatchCollide(work_t *tw, const patch_collide_t *pc);
int CM_PositionTestInPatchCollide(const work_t *tw, const patch_collide_t *pc);
int CM_SightTraceThroughPatchCollide(work_t *tw, const patch_collide_t *pc); // 0: blocked

// terrain (cm_terrain.c): triangles collided as one sphere of the capsule
typedef struct terrain_collide_s terrain_collide_t;
terrain_collide_t *CM_GenerateTerrainCollide(int num_indices, const int16_t *indices, int num_verts,
					     const float (*verts)[3], float bounds[2][3]);
void CM_FreeTerrainCollide(terrain_collide_t *tc);
void CM_TraceThroughTerrainCollide(work_t *tw, const terrain_collide_t *tc);
int CM_PositionTestInTerrainCollide(const work_t *tw, const terrain_collide_t *tc);
