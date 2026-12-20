// libcod1 engine: collision model (Q3's cm_*): map brushes, BSP tree, box/capsule traces.
// Behaviour follows CoDMP.exe 1.1 (CM_* at 0x418ff0-0x426750); see cm.c.
#pragma once
#include <stdint.h>

#define CONTENTS_SOLID 0x1
#define CONTENTS_WATER 0x20
#define CONTENTS_PLAYERCLIP 0x10000
#define MASK_PLAYERSOLID 0x2810011 // ClientThink_real's tracemask

#ifndef ENTITYNUM_NONE
#define ENTITYNUM_NONE 1023
#endif
#define ENTITYNUM_WORLD 1022

typedef struct {
	float normal[3], dist;
	uint8_t type, signbits; // type: 0..2 axial, 3 any
} cplane_t;

typedef struct trace_s {
	float fraction; // 1 = hit nothing
	float endpos[3], normal[3];
	int surface_flags, contents;
	int material; // index into the map's materials, -1 for none
	uint16_t entity_num;
	uint16_t part_name, part_group; // a model part hit (the game's layout: 0x30 bytes, read by it)
	uint8_t allsolid, startsolid;
} trace_t;
_Static_assert(sizeof(trace_t) == 0x30, "trace_t as the game's");

// loads the collision part of a map (maps/mp/<name>.bsp); 0 on a missing or bad file
int CM_LoadMap(const char *path);
// the same, kept when that map is already loaded from the same paks (the client's loads, Q3's
// clientload: the gamestate's, the world's, a listen server's)
int CM_LoadMapCached(const char *path);
// the loaded map's file as read, handed over once (the client's renderer parses it: one read of
// the bsp); NULL if none left (taken, or a dedicated server's)
void *CM_TakeMapFile(int *len);
void CM_FreeMap(void);
const char *CM_EntityString(void); // the map's entity lump, NUL-terminated ("" if none)
int CM_NumInlineModels(void);
void CM_ModelBounds(int model, float mins[3], float maxs[3]);

// sweep [mins,maxs] from start to end through `model` (0 = world); capsule: the box's
// inscribed capsule (players), else the box
void CM_BoxTrace(trace_t *tr, const float start[3], const float end[3], const float mins[3], const float maxs[3],
		 int model, int mask, int capsule);
int CM_PointContents(const float p[3], int model);

// is the line (or box sweep) from start to end blocked? 0: clear, else what blocks it (a brush's
// number + 1, then curves/terrain after the brushes, -1 a capsule entity); pass it back as hint
// next time to test that first
int CM_BoxSightTrace(int hint, const float start[3], const float end[3], const float mins[3], const float maxs[3],
		     int model, int mask, int capsule);

// entities. Temp model: a box, or the capsule inside it (players); one at a time
#define CM_BOX_MODEL 511
#define CM_CAPSULE_MODEL 510
int CM_TempBoxModel(const float mins[3], const float maxs[3], int contents, int capsule);
void CM_TransformedBoxTrace(trace_t *tr, const float start[3], const float end[3], const float mins[3],
			    const float maxs[3], int model, int mask, const float origin[3], const float angles[3],
			    int capsule);
int CM_TransformedBoxSightTrace(int hint, const float start[3], const float end[3], const float mins[3],
				const float maxs[3], int model, int mask, const float origin[3], const float angles[3],
				int capsule);

// leafs: the ones a box touches (*last: the last of them with a cluster), their cluster and area
int CM_BoxLeafnums(const float mins[3], const float maxs[3], int *list, int max, int *last);
int CM_LeafCluster(int leaf);
int CM_LeafArea(int leaf);
int CM_PointLeafnum(const float p[3]);
const uint8_t *CM_ClusterPVS(int cluster);
int CM_AreasConnected(int a1, int a2);
void CM_AdjustAreaPortalState(int a1, int a2, int open);
void CM_InitAreas(int n);
const uint8_t *CM_ClusterPVSRow(int cluster); // NULL without vis; out of range: the first row

// cm_world.c: entities and static models in the sector tree. The tree reads each entity's
// contents and absolute bounds from the game's entities (gentity + 0x118, laid out as cm_entity_t)
#define CM_MAX_ENTITIES 1024
typedef struct {
	int contents;
	float absmin[3], absmax[3];
} cm_entity_t;
typedef struct cm_link_s {
	struct sector_s *sector;
	struct cm_link_s *next;
	int contents;           // when linked
	float mins[2], maxs[2]; // x, y
} cm_link_t;
void CM_SetEntities(const void *contents_of_first, int stride);
cm_link_t *CM_EntityLink(int num);
void CM_ClearWorld(void); // empty, over the world model's bounds
void CM_LoadStaticModels(void); // the map's misc_models with collision, into the tree
void CM_LinkEntity(cm_link_t *l, const float mins[2], const float maxs[2]);
void CM_UnlinkEntity(cm_link_t *l);
int CM_AreaEntities(const float mins[3], const float maxs[3], int *list, int max, int mask);
void CM_DumpWorld(const char *path);
// fn for each linked entity a trace from start to end may meet, in the original's order, while
// the trace's *fraction allows; outside: the moving box's half size + 1, NULL for a point
typedef void (*cm_entity_fn)(void *ctx, int entnum);
void CM_AnglesToAxis(const float angles[3], float axis[3][3]); // the engine's (0x430640)
void CM_TraceStaticModels(trace_t *tr, const float start[3], const float end[3], int mask);
int CM_RayMissesBox(const float start[3], const float end[3], const float mins[3], const float maxs[3], float frac);
void CM_TraceToEntities(void *ctx, const float *fraction, int mask, const float outside[3], const float start[3],
			const float end[3], cm_entity_fn fn);
