// libcod1 engine: models (xmodel/, xmodelparts/, xmodelsurfs/, version 14). See xmodel.c.
#pragma once
#include <stdint.h>

#define XMODEL_LODS 3

#define XVERT_WEIGHTS 4

typedef struct {
	float pos[3], normal[3], uv[2]; // model space, the bones' base pose applied
	// skinning: per weight a bone, the position in its space and the weight; the normal is in
	// the first bone's space
	int num_weights;
	uint8_t bone[XVERT_WEIGHTS];
	float weight[XVERT_WEIGHTS], bone_pos[XVERT_WEIGHTS][3], bone_normal[3];
} xvert_t;

typedef struct {
	char name[32];
	int parent;        // -1 for a root bone
	float q[4], t[3];  // the base pose relative to the parent (x y z w)
	float wq[4], wt[3]; // the same in model space
	int16_t qs[4];      // the base rotation as the game keeps it (non-roots; w rebuilt, 0x489de0)
	// the hit box in the bone's space (0x48ac80): bounds, centre, |maxs - centre|^2 (0: none)
	float hit[2][3], hit_centre[3], hit_radius2;
	uint8_t hitloc; // the hit location class (the game's priority table indexes it)
} xbone_t;

typedef struct {
	char material[64];
	xvert_t *verts;
	uint16_t *indices; // triangles
	int num_verts, num_indices;
} xsurf_t;

typedef struct {
	char name[64]; // xmodelsurfs/<name>, xmodelparts/<name>
	float dist;    // used up to this distance (Q3-style LOD switch)
	xsurf_t *surfs;
	int num_surfs;
} xlod_t;

typedef struct xmodel_s {
	char name[64];
	float mins[3], maxs[3];
	xlod_t lods[XMODEL_LODS];
	int num_lods;
	xbone_t *bones; // LOD 0's skeleton: the roots first, parents before children
	int num_bones, num_roots;
	struct xcoll_s {
		float (*tris)[12];  // plane (normal, dist), then the two edge planes (s, t: 0..1 inside)
		int num_tris;
		float bounds[2][3]; // the file's, 0.001 out each way (0x48b0e0)
		int bone, contents, flags; // flags: the surface flags a hit reports
	} *coll; // collision surfaces, in their bone's space
	int num_coll, contents; // contents: the surfaces' ORed (& 0xdfff7ffb)
} xmodel_t;
static inline int XModel_NumBones(const xmodel_t *m) { return m->num_bones; }
static inline const char *XModel_BoneName(const xmodel_t *m, int i) { return m->bones[i].name; }

void Quat_Rotate(const float q[4], const float v[3], float out[3]);
void Quat_Mul(const float a[4], const float b[4], float out[4]);

// the game's skeleton maths (CoDMP.exe 1.1, x87 at 53 bits, stored as floats): a quaternion's
// rotation (0x480e20 / 0x489eb0: s = 2 / |q|^2, the last column 0, origin untouched), the base
// pose's bone matrices in model space (0x48bde0), and a line through the collision triangles
// (0x48c070, the bone matrices in model space: the bone hit or -1, the normal in model space)
void XModel_QuatToMatrix(const float q[4], float m[16]);
void XModel_BasePose(const xmodel_t *m, float (*mats)[16]);
struct trace_s;
int XModel_TraceTris(const xmodel_t *m, const float (*mats)[16], const float start[3], const float end[3], int mask,
		     struct trace_s *tr);

// loads xmodel/<name> and its LODs' parts and surfaces; NULL when missing or bad
xmodel_t *XModel_Load(const char *name);
void XModel_Free(xmodel_t *m);
