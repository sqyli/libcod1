// libcod1 engine: the animation engine behind DObjs and script anim trees. See xanim_tree.c.
#pragma once
#include "xanim.h"
#include "scr_local.h"

// root motion: acc = yaw (2), weight, translation (3), added to
void XAnim_AddRelDelta(const xanim_t *a, float weight, float t0, float t1, float acc[6]);
void XAnim_AddAbsDelta(const xanim_t *a, float weight, float time, float acc[6]);
// one clip: yaw pair ((0, 1) none) and translation, from t0 to t1 / at time (0..1 of the clip)
void XAnim_GetRelDelta(const xanim_t *a, float rot[2], float trans[3], float t0, float t1);
void XAnim_GetAbsDelta(const xanim_t *a, float rot[2], float trans[3], float time);

// a tree instance: per node of its anim tree the info (weights, times) once it has been played
typedef struct xanim_tree_s {
	const scr_animtree_t *anims;
	uint16_t info[]; // 0: none
} xanim_tree_t;

// the side whose weights and times calls use and update: 0 client, 1 server (XAnimSetUser);
// every info keeps both (one tree is only ever played by one side)
void XAnim_SetUser(int user);
xanim_tree_t *XAnim_CreateTree(const scr_animtree_t *anims);
void XAnim_FreeTree(xanim_tree_t *t);
void XAnim_ClearTree(xanim_tree_t *t); // every info released
// the anim tree's sync groups: loopsync / nonloopsync passed down to the groups below, the
// clips' looping checked (XAnimCheckSyncNodes_r 0x489110, on every built tree)
void XAnim_SetupSyncNodes(scr_animtree_t *anims);

// goal weights: blend is the seconds a full change of weight takes; notify a script string
// (the name the notetracks are sent under, server only), restart: the clip's time back to 0
void XAnim_ClearGoalWeight(xanim_tree_t *t, int node, float blend);
void XAnim_ClearTreeGoalWeights(xanim_tree_t *t, int node, float blend);       // the node and its subtree
void XAnim_ClearTreeGoalWeightsStrict(xanim_tree_t *t, int node, float blend); // only the subtree below it
// the ancestors without an info get one at weight 0
int XAnim_SetGoalWeight(xanim_tree_t *t, int node, float goal, float blend, float rate, uint16_t notify, int restart);
// the ancestors at goal 0 set to 1
int XAnim_SetCompleteGoalWeight(xanim_tree_t *t, int node, float goal, float blend, float rate, uint16_t notify, int restart);
// knobs: the node's siblings cleared first
int XAnim_SetGoalWeightKnob(xanim_tree_t *t, int node, float goal, float blend, float rate, uint16_t notify, int restart);
int XAnim_SetCompleteGoalWeightKnob(xanim_tree_t *t, int node, float goal, float blend, float rate, uint16_t notify,
				    int restart);
// and every ancestor below root a knob at 1 among its siblings
int XAnim_SetCompleteGoalWeightKnobAll(xanim_tree_t *t, int node, int root, float goal, float blend, float rate,
				       uint16_t notify, int restart);
void XAnim_SetAnimRate(xanim_tree_t *t, int node, float rate);
void XAnim_SetTime(xanim_tree_t *t, int node, float time);
float XAnim_GetTime(const xanim_tree_t *t, int node);
float XAnim_GetWeight(const xanim_tree_t *t, int node);
void XAnim_CalcAbsDelta(const xanim_tree_t *t, int node, float rot[2], float trans[3]); // by the goal weights
int XAnim_TreeIsLooped(const scr_animtree_t *t, int node);
int XAnim_TreeLengthMs(const scr_animtree_t *t, int node);
int XAnim_HasFinished(const xanim_tree_t *t, int node); // ended or wrapped in the last update (or never played)

// the server's frame: weights blended by dtime, times kept as the frame's start
// (DObjInitServerTime 0x487de0); then the times advanced by dtime, sending the notetracks
// passed to the script object notify_obj (0: none) under each node's notify name. With
// stop_at_note, only up to the next notetrack: 1 when it stopped there (the caller runs the
// woken threads and calls again), 0 when the whole step is done (DObjUpdateServerInfo 0x487e50)
void XAnim_InitServerTime(xanim_tree_t *t, float dtime);
int XAnim_UpdateServerTime(xanim_tree_t *t, uint16_t notify_obj, float dtime, int stop_at_note);

// the pose (XAnimCalc 0x486ec0): per bone of a skeleton, the side's (XAnim_SetUser) blend of the
// tree's clips at their times: the summed rotation (stored shorts / 32767, length about the
// weight), translation offset and weight. map: a clip's track -> bone (-1 none); posed: bones a
// clip keyed. Rotations want normalizing, unposed bones keep their base pose
#define DOBJ_MAX_BONES 256
typedef struct {
	float q[4], weight, t[3];
} xanim_mat_t;
typedef const int16_t *(*xanim_map_fn)(void *ctx, const xanim_t *a);
void XAnim_Calc(const xanim_tree_t *t, int bones, xanim_map_fn map, void *ctx, xanim_mat_t *out, uint8_t *posed);

// the client's frame (DObjUpdateClientInfo 0x487e10): weights blended and times advanced by dtime
// seconds; the notetracks passed by nodes set with a notify type, in the order they came
typedef struct {
	const char *name;
	float frac; // when in the step
	uint16_t type;
} xanim_note_t;
void XAnim_UpdateClientTime(xanim_tree_t *t, float dtime);
int XAnim_ClientNotes(const xanim_note_t **notes); // the last update's
void XAnim_CloneTree(const xanim_tree_t *from, xanim_tree_t *to); // same anims

const scr_animtree_t *XAnim_PlayerAnimTree(void); // the client's player anims (xanim.c)

// XAnimDisplay: the played part of the tree printed (g_dumpAnims), as the current user sees it
void XAnim_Display(const xanim_tree_t *t);
