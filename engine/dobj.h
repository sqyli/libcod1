// libcod1 engine: a drawable object: models sharing one skeleton (a player: body, head, helmet,
// gear, weapon), posed by animations. See dobj.c.
#pragma once
#include "xanim_tree.h"
#include "xmodel.h"

#define DOBJ_MODELS 8
#define DOBJ_BONES 256
#define DOBJ_TRACK_MAPS 24

typedef struct {
	int num_models;
	const xmodel_t *models[DOBJ_MODELS];
	uint8_t map[DOBJ_MODELS][128]; // a model's bone -> the skeleton's
	int num_bones;
	struct {
		char name[32];
		int parent; // -1: a root
		float q[4], t[3]; // base pose relative to the parent
	} bones[DOBJ_BONES];
	int16_t lookup[2 * DOBJ_BONES]; // the bones by name (case-insensitive hash, open addressing): index + 1, 0 empty
	float q[DOBJ_BONES][4], t[DOBJ_BONES][3]; // the current pose in model space
	int root; // tag_origin, -1 without one
	struct {
		const xanim_t *anim;
		int serial; // the anim's: its address alone may be a freed one's
		int16_t *bones; // the anim's track -> bone, -1: not in this skeleton
	} tracks[DOBJ_TRACK_MAPS]; // built on an anim's first pose, the oldest replaced
	int next_tracks;
} dobj_t;

typedef struct dobj_ctrl_s {
	char bone[32];
	float angles[3]; // pitch yaw roll: Qz(yaw) Qy(pitch) Qx(roll) (cgame 0x3001c0a0)
	float trans[3];
	int local; // 1: replaces the bone's local transform (tag_origin), 0: turns the animated bone
} dobj_ctrl_t;

// models[0] is the base; the others hang at the bone named tags[i], or with tags[i] NULL or ""
// share the base's bones by name (their roots included). d: zeroed, or made by DObj_Create
// (rebuilt; DObj_Free releases it)
void DObj_Free(dobj_t *d);
void DObj_Create(dobj_t *d, const xmodel_t *const *models, const char *const *tags, int n);
// the pose from an anim tree's blend (the side set by XAnim_SetUser; XAnim_Calc), then the
// controllers; tree NULL: the base pose
void DObj_PoseTree(dobj_t *d, const xanim_tree_t *tree, const dobj_ctrl_t *ctrls, int nctrl);
void Quat_FromAngles(const float angles[3], float q[4]);
// a vertex of models[model] in model space, skinned to the current pose
void DObj_SkinVertex(const dobj_t *d, int model, const xvert_t *v, float pos[3], float normal[3]);
int DObj_Bone(const dobj_t *d, const char *name); // -1 when missing
