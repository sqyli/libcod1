// libcod1 engine: the animation engine behind DObjs and script anim trees (retail xanim.cpp and the
// tree half of xmodel.cpp, CoDMP.exe 0x484000-0x48a000): root motion deltas first; tree
// instances, weights, times and notetracks follow as the game needs them. x87 arithmetic is kept
// where the original keeps it (doubles here), stored to float where it stores.
#include "xanim_tree.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

// the key k with frames[k] <= frame < frames[k + 1], keys 0..last (XAnimFindByteKey /
// XAnimFindShortKey 0x484180: the key frames rise strictly, so any search finds the same one)
static int find_key(const uint16_t *frames, int last, int frame)
{
	int lo = 0, hi = last;
	while (hi - lo > 1) {
		int mid = (lo + hi) / 2;
		if (frame >= frames[mid])
			lo = mid;
		else
			hi = mid;
	}
	return lo;
}

// the delta track at time (0..1 of the clip): yaw (z, w as shorts) and translation (XAnimCalcDeltaParts 0x484d90)
static void delta_at(const xanim_t *a, float rot[2], float trans[3], float time)
{
	int frames = a->keys - 1;
	int nr = a->delta_rot.count, nt = a->delta_trans.count;
	const int16_t *zw = a->delta_rot.zw;
	const float *v = a->delta_trans.v;
	if (time != 1.0f && frames) {
		double full = (double)frames * time;
		float t = (float)full;
		int seed = (int)full;
		if (!nr)
			rot[0] = 0, rot[1] = 32767;
		else if (nr == 1)
			rot[0] = zw[0], rot[1] = zw[1];
		else {
			int idx;
			double frac;
			if (nr - 1 >= frames)
				idx = seed, frac = (double)t - seed;
			else {
				const uint16_t *k = a->delta_rot.frame;
				idx = find_key(k, nr - 1, seed);
				frac = ((double)t - k[idx]) / (double)(k[idx + 1] - k[idx]);
			}
			const int16_t *k0 = zw + 2 * idx, *k1 = k0 + 2;
			rot[0] = (float)((double)(k1[0] - k0[0]) * frac + k0[0]);
			rot[1] = (float)((double)(k1[1] - k0[1]) * frac + k0[1]);
		}
		if (!nt)
			trans[0] = trans[1] = trans[2] = 0;
		else if (nt == 1)
			memcpy(trans, v, 3 * sizeof *trans);
		else {
			int idx;
			double frac;
			if (nt - 1 >= frames)
				idx = seed, frac = (double)t - seed;
			else {
				const uint16_t *k = a->delta_trans.frame;
				idx = find_key(k, nt - 1, seed);
				frac = ((double)t - k[idx]) / (double)(k[idx + 1] - k[idx]);
			}
			const float *k0 = v + 3 * idx, *k1 = k0 + 3;
			for (int c = 0; c < 3; c++)
				trans[c] = (float)(((double)k1[c] - k0[c]) * frac + k0[c]);
		}
		return;
	}
	if (nr) // the last key
		rot[0] = zw[2 * (nr - 1)], rot[1] = zw[2 * (nr - 1) + 1];
	else
		rot[0] = 0, rot[1] = 32767;
	if (nt)
		memcpy(trans, v + 3 * (nt - 1), 3 * sizeof *trans);
	else
		trans[0] = trans[1] = trans[2] = 0;
}

// vec turned into the frame of the yaw quaternion (z, w) (TransformToQuatRefFrame 0x485170)
static void to_quat_frame(float *vec, const float *q)
{
	double q0sq = (double)q[0] * q[0];
	double len2 = (double)q[1] * q[1] + q0sq;
	if (len2 == 0.0)
		return;
	double s = 2.0 / len2;
	float sq0sq = (float)(s * q0sq);
	double sq0q1 = (double)q[1] * q[0] * s;
	double v0 = (1.0 - sq0sq) * vec[0] + sq0q1 * vec[1];
	vec[1] = (float)(vec[1] - (sq0q1 * vec[0] + (double)sq0sq * vec[1]));
	vec[0] = (float)v0;
}

// adds the motion from t0 to t1 (a looping clip wraps) into acc: yaw (2), weight, translation (3)
// (XAnimCalcRelDeltaParts 0x4851e0)
void XAnim_AddRelDelta(const xanim_t *a, float weight, float t0, float t1, float acc[6])
{
	float rot0[2], rot1[2], trans0[3], trans1[3];
	delta_at(a, rot0, trans0, t0);
	delta_at(a, rot1, trans1, t1);
	double z1 = trans1[2];
	if (a->looping && !(t1 >= t0) && a->delta_trans.count) { // wrapped: the whole clip's motion on top
		const float *last = a->delta_trans.v + 3 * (a->delta_trans.count - 1);
		trans1[0] = (float)((double)trans1[0] + last[0]);
		trans1[1] = trans1[1] + last[1];
		z1 = (double)trans1[2] + last[2];
	}
	double scale = weight * 9.3137942e-10; // 1 / 32767^2
	acc[0] = (float)(((double)rot0[1] * rot1[0] - (double)rot0[0] * rot1[1]) * scale + acc[0]);
	acc[1] = (float)(((double)rot1[1] * rot0[1] + (double)rot0[0] * rot1[0]) * scale + acc[1]);
	float d[3] = {trans1[0] - trans0[0], trans1[1] - trans0[1], (float)(z1 - trans0[2])};
	to_quat_frame(d, rot1);
	acc[2] = weight + acc[2];
	for (int c = 0; c < 3; c++)
		acc[3 + c] = (float)((double)d[c] * weight + acc[3 + c]);
}

// the position at time (XAnimCalcAbsDeltaParts 0x485330)
void XAnim_AddAbsDelta(const xanim_t *a, float weight, float time, float acc[6])
{
	float rot[2], trans[3];
	delta_at(a, rot, trans, time);
	double scale = weight * 0.000030518509; // 1 / 32767
	acc[0] = (float)(rot[0] * scale + acc[0]);
	acc[1] = (float)(rot[1] * scale + acc[1]);
	acc[2] = weight + acc[2];
	for (int c = 0; c < 3; c++)
		acc[3 + c] = (float)((double)trans[c] * weight + acc[3 + c]);
}

// one clip's motion from t0 to t1: yaw as (sin, cos)-like pair, (0, 1) for none (0x488290)
void XAnim_GetRelDelta(const xanim_t *a, float rot[2], float trans[3], float t0, float t1)
{
	float d[6] = {0};
	if (!a || !a->has_delta) {
		rot[0] = 0, rot[1] = 1;
		trans[0] = trans[1] = trans[2] = 0;
		return;
	}
	XAnim_AddRelDelta(a, 1.0f, t0, t1, d);
	if (d[0] == 0 && d[1] == 0)
		rot[0] = 0, rot[1] = 1;
	else
		rot[0] = d[0], rot[1] = d[1];
	memcpy(trans, d + 3, 3 * sizeof *trans);
}

// the position at time (0x488360)
void XAnim_GetAbsDelta(const xanim_t *a, float rot[2], float trans[3], float time)
{
	float d[6] = {0};
	if (!a || !a->has_delta) {
		rot[0] = 0, rot[1] = 1;
		trans[0] = trans[1] = trans[2] = 0;
		return;
	}
	XAnim_AddAbsDelta(a, 1.0f, time, d);
	if (d[0] == 0 && d[1] == 0)
		rot[0] = 0, rot[1] = 1;
	else
		rot[0] = d[0], rot[1] = d[1];
	memcpy(trans, d + 3, 3 * sizeof *trans);
}

// ---- tree instances (CoDMP.exe 0x485400-0x4896b0, the server's half of xanim.cpp's time update)

#define MAX_INFOS 2048

typedef struct {
	float time, old_time;    // 0..1 of the clip
	uint16_t cycle, old_cycle; // wraps of a looping clip (compared as signed shorts)
	float blend;             // seconds left until weight reaches goal
	float goal, weight, rate;
} xstate_t;

typedef struct {
	uint16_t notify_child; // a sync group's: the leaf whose notetracks it sends
	int16_t notify_index;  // the next notetrack, -1 none
	uint16_t notify_name;  // server: the script string the notetracks go under
	uint16_t notify_type;  // client
	uint16_t next_free;
	xstate_t s[2];
} xinfo_t;

static xinfo_t infos[MAX_INFOS]; // 0: none (its fields read as zero, written by rate on a missing info as retail)
static int free_head = -1, user;

#define NODE(t, n) (&(t)->anims->entries[n])
#define LANE(t, n) (&infos[(t)->info[n]].s[user])

void XAnim_SetUser(int u) { user = u; }

static void init_pool(void)
{
	for (int i = 1; i < MAX_INFOS; i++)
		infos[i].next_free = (uint16_t)(i + 1 < MAX_INFOS ? i + 1 : 0);
	free_head = 1;
}

static xinfo_t *alloc_info(xanim_tree_t *t, int node) // 0x488450
{
	if (free_head < 0)
		init_pool();
	if (!free_head)
		Com_Error("exceeded maximum number of anim info");
	int h = free_head;
	free_head = infos[h].next_free;
	t->info[node] = (uint16_t)h;
	return &infos[h];
}

static void free_info(int h) // 0x485400
{
	if (infos[h].notify_name)
		SL_RemoveRefToString(infos[h].notify_name);
	memset(&infos[h], 0, sizeof infos[h]);
	infos[h].next_free = (uint16_t)free_head;
	free_head = h;
}

static void clear_notify(xinfo_t *in) // 0x4864a0
{
	if (in->notify_name)
		SL_RemoveRefToString(in->notify_name), in->notify_name = 0;
	in->notify_index = -1;
}

xanim_tree_t *XAnim_CreateTree(const scr_animtree_t *anims)
{
	xanim_tree_t *t = calloc(1, sizeof *t + (size_t)anims->num_nodes * sizeof *t->info);
	t->anims = anims;
	return t;
}

static void clear_tree_r(xanim_tree_t *t, int node) // 0x488c80
{
	if (!t->info[node])
		return;
	for (int i = 0; i < NODE(t, node)->child_count; i++)
		clear_tree_r(t, NODE(t, node)->first_child + i);
	free_info(t->info[node]);
	t->info[node] = 0;
}

void XAnim_ClearTree(xanim_tree_t *t) { clear_tree_r(t, 0); }

void XAnim_FreeTree(xanim_tree_t *t)
{
	if (t)
		XAnim_ClearTree(t), free(t);
}

// ---- sync groups

static void setup_sync_r(scr_animtree_t *a, int node, int looping) // 0x489040
{
	int n = a->entries[node].child_count;
	if (!n) {
		const xanim_t *x = a->entries[node].anim;
		if (x && x->looping != looping)
			Com_Error(looping ? "animation '%s' in '%s' cannot be sync looping and nonlooping"
					  : "animation '%s' in '%s' cannot be sync nonlooping and looping",
				  x->name, a->name);
		return;
	}
	if (a->entries[node].flags & 3) {
		int k = node, depth = 0;
		while (a->entries[k].child_count)
			k = a->entries[k].first_child, depth++;
		Com_Error("duplicate specification of animation sync in '%s', %d nodes above '%s'", a->name, depth,
			  SL_ConvertToString(a->entries[k].name));
	}
	a->entries[node].flags |= looping ? 1 : 2;
	for (int i = 0; i < n; i++)
		setup_sync_r(a, a->entries[node].first_child + i, looping);
}

static void check_sync_r(scr_animtree_t *a, int node) // 0x489110
{
	int n = a->entries[node].child_count, sync = a->entries[node].flags & 3;
	if (!n)
		return;
	if (!sync) {
		for (int i = 0; i < n; i++)
			check_sync_r(a, a->entries[node].first_child + i);
		return;
	}
	if (sync == 3)
		Com_Error("animation cannot be sync looping and sync nonlooping");
	a->entries[node].flags |= 4; // the sync root: its subtree shares its time
	for (int i = 0; i < n; i++)
		setup_sync_r(a, a->entries[node].first_child + i, sync == 1);
}

void XAnim_SetupSyncNodes(scr_animtree_t *anims) { check_sync_r(anims, 0); }

// ---- weights

static int parents_weighted(const xanim_tree_t *t, int node) // every ancestor has weight (0x4884d0)
{
	while (node) {
		node = NODE(t, node)->parent;
		if (LANE(t, node)->weight == 0)
			return 0;
	}
	return 1;
}

static int subtree_weighted(const xanim_tree_t *t, int node) // a weighted leaf below (0x488510)
{
	if (!t->info[node] || LANE(t, node)->weight == 0)
		return 0;
	int n = NODE(t, node)->child_count;
	if (!n)
		return 1;
	for (int i = 0; i < n; i++)
		if (subtree_weighted(t, NODE(t, node)->first_child + i))
			return 1;
	return 0;
}

static int active(const xanim_tree_t *t, int node) { return parents_weighted(t, node) && subtree_weighted(t, node); }

static void clear_node(xanim_tree_t *t, int node, float blend) // 0x4885c0
{
	if (!t->info[node])
		return;
	xstate_t *s = LANE(t, node);
	if (!active(t, node))
		s->weight = s->blend = s->goal = 0;
	else if (s->goal != 0)
		s->goal = 0, s->blend = blend;
	else if (s->blend > blend)
		s->blend = blend;
	if (user)
		clear_notify(&infos[t->info[node]]);
}

static void clear_subtree(xanim_tree_t *t, int node, float blend) // 0x488660
{
	if (!t->info[node])
		return;
	clear_node(t, node, blend);
	for (int i = 0; i < NODE(t, node)->child_count; i++)
		clear_subtree(t, NODE(t, node)->first_child + i, blend);
}

static float min_blend(float b) { return b < 0.001f ? 0 : b; }

void XAnim_ClearGoalWeight(xanim_tree_t *t, int node, float blend) { clear_node(t, node, blend); }

void XAnim_ClearTreeGoalWeights(xanim_tree_t *t, int node, float blend) { clear_subtree(t, node, min_blend(blend)); }

void XAnim_ClearTreeGoalWeightsStrict(xanim_tree_t *t, int node, float blend) // 0x4886f0
{
	blend = min_blend(blend);
	for (int i = 0; i < NODE(t, node)->child_count; i++)
		clear_subtree(t, NODE(t, node)->first_child + i, blend);
}

// the node's siblings fade out over blend scaled by the largest weight change among them (0x488750)
static void clear_siblings(xanim_tree_t *t, int node, float goal, float blend)
{
	if (!node)
		return;
	const int parent = NODE(t, node)->parent;
	const int n = NODE(t, parent)->child_count, first = NODE(t, parent)->first_child;
	float most = 0;
	for (int i = 0; i < n; i++) {
		int h = t->info[first + i];
		float w = h ? infos[h].s[user].weight : 0;
		float c = first + i == node ? fabsf(goal - w) : w;
		if (c > most)
			most = c;
	}
	double b = (double)most * blend;
	float fb = b < 0.001f ? 0 : (float)b;
	for (int i = 0; i < n; i++)
		if (first + i != node)
			clear_node(t, first + i, fb);
}

// the leaf below with the largest goal (a sync group's notetracks), 0 none (0x488de0)
static int heaviest_leaf(const xanim_tree_t *t, int node)
{
	int n = NODE(t, node)->child_count;
	if (!n)
		return node;
	float best = 0;
	int leaf = 0;
	for (int i = 0; i < n; i++) {
		int c = NODE(t, node)->first_child + i;
		float g = infos[t->info[c]].s[user].goal;
		if (g > best) {
			int l = heaviest_leaf(t, c);
			if (l)
				best = g, leaf = l;
		}
	}
	return leaf;
}

// one node's goal, blend and rate; an info made when needed (0x488e80). 2: a sync group to notify
// without a weighted leaf
static int set_node(xanim_tree_t *t, int node, float goal, float blend, float rate, int force, uint16_t notify,
		    uint16_t type)
{
	xinfo_t *in;
	if (t->info[node]) {
		in = &infos[t->info[node]];
		if (user && in->notify_name)
			SL_RemoveRefToString(in->notify_name);
	} else {
		if (goal == 0 && !force)
			return 0;
		in = alloc_info(t, node);
		memset(in->s, 0, sizeof in->s);
		in->notify_name = in->notify_child = in->notify_type = 0;
		in->notify_index = -1;
	}
	if (!node)
		goal = 1, blend = 0, rate = 1;
	xstate_t *s = &in->s[user];
	float change = fabsf(goal - s->weight);
	s->goal = goal;
	double b = (double)change * blend;
	s->blend = (float)b;
	if (b < 0.001f)
		s->blend = 0, s->weight = goal;
	else if (s->weight == 0)
		s->weight = goal * 0.001f;
	s->rate = rate;
	if (!user) { // the client keeps the value as a type for its notetracks (the cgame's: 1)
		in->notify_type = type ? type : notify;
		return 0;
	}
	in->notify_name = notify;
	if (notify)
		SL_AddRefToString(notify);
	in->notify_index = -1;
	const scr_animtree_t *a = t->anims;
	if (!notify || !a->entries[node].child_count || !(a->entries[node].flags & 3)) {
		in->notify_child = 0;
		return 0;
	}
	in->notify_child = (uint16_t)heaviest_leaf(t, node);
	return in->notify_child ? 0 : 2;
}

// ---- notetracks

// the first notetrack at or after time (XAnimGetNextNotifyTime 0x4856a0)
static int16_t next_note(const xanim_t *a, float time)
{
	int best = 0;
	float frac = 2.0f;
	for (int i = 0; a && i < a->num_notes; i++)
		if (!(a->notes[i].frac < time) && a->notes[i].frac < frac)
			best = i, frac = a->notes[i].frac;
	return (int16_t)best;
}

static void update_notify_index(xanim_tree_t *t, int node) // 0x489270
{
	xinfo_t *in = &infos[t->info[node]];
	if (!in->notify_name)
		return;
	if (in->s[1].time == 1.0f) {
		in->notify_index = -1;
		return;
	}
	int leaf = node;
	if (NODE(t, node)->child_count) {
		if (!in->notify_child)
			return;
		leaf = in->notify_child;
	}
	in->notify_index = next_note(NODE(t, leaf)->anim, in->s[1].time);
}

static void copy_time(xstate_t *to, const xstate_t *from)
{
	to->time = from->time, to->cycle = from->cycle;
	to->old_time = from->old_time, to->old_cycle = from->old_cycle;
}

static void push_time(xanim_tree_t *t, int node, const xinfo_t *from) // 0x4892d0
{
	for (int i = 0; i < NODE(t, node)->child_count; i++) {
		int c = NODE(t, node)->first_child + i;
		if (!t->info[c])
			continue;
		copy_time(LANE(t, c), &from->s[user]);
		if (user)
			update_notify_index(t, c);
		push_time(t, c, from);
	}
}

// a newly played node's time: from its sync root when it has one, else 0 unless it was playing
// (0x489370)
static void reseed_time(xanim_tree_t *t, int node, int restart)
{
	static const xstate_t zero;
	int root = node;
	if (node)
		for (;;) {
			if (NODE(t, root)->child_count && NODE(t, root)->flags & 4)
				break;
			root = NODE(t, root)->parent;
			if (!root)
				break;
		}
	if (!root || !(NODE(t, root)->child_count && NODE(t, root)->flags & 4)) {
		if (!NODE(t, node)->child_count && (restart || !active(t, node)))
			copy_time(LANE(t, node), &zero);
		return;
	}
	xinfo_t *from = &infos[t->info[root]];
	if (restart || !active(t, root))
		copy_time(&from->s[user], &zero);
	push_time(t, node, from);
	for (int k = node; k != root; k = NODE(t, k)->parent) {
		copy_time(LANE(t, k), &from->s[user]);
		if (user)
			update_notify_index(t, k);
	}
}

// ancestors without an info get one at weight 0, up to the first that has one (0x489570)
static void seed_parents(xanim_tree_t *t, int node, float blend)
{
	while (node) {
		node = NODE(t, node)->parent;
		if (t->info[node])
			break;
		set_node(t, node, 0, blend, 1, 1, 0, 0);
	}
}

static int set_limited(xanim_tree_t *t, int node, float goal, float blend, float rate, uint16_t notify, int restart) // 0x4895c0
{
	int r = set_node(t, node, min_blend(goal), blend, rate, 0, notify, 0);
	seed_parents(t, node, blend);
	reseed_time(t, node, restart);
	if (user)
		update_notify_index(t, node);
	return r;
}

static int set_complete(xanim_tree_t *t, int node, float goal, float blend, float rate, uint16_t notify, int restart) // 0x4896b0
{
	int r = set_node(t, node, min_blend(goal), blend, rate, 0, notify, 0);
	for (int k = node; k;) {
		k = NODE(t, k)->parent;
		if (!t->info[k] || LANE(t, k)->goal == 0)
			set_node(t, k, 1, blend, 1, 0, 0, 0);
	}
	reseed_time(t, node, restart);
	if (user)
		update_notify_index(t, node);
	return r;
}

int XAnim_SetGoalWeight(xanim_tree_t *t, int node, float goal, float blend, float rate, uint16_t notify, int restart)
{
	return set_limited(t, node, goal, blend, rate, notify, restart);
}

int XAnim_SetCompleteGoalWeight(xanim_tree_t *t, int node, float goal, float blend, float rate, uint16_t notify, int restart)
{
	return set_complete(t, node, goal, blend, rate, notify, restart);
}

int XAnim_SetGoalWeightKnob(xanim_tree_t *t, int node, float goal, float blend, float rate, uint16_t notify, int restart) // 0x488bc0
{
	goal = min_blend(goal);
	clear_siblings(t, node, goal, blend);
	return set_limited(t, node, goal, blend, rate, notify, restart);
}

int XAnim_SetCompleteGoalWeightKnob(xanim_tree_t *t, int node, float goal, float blend, float rate, uint16_t notify,
				    int restart) // 0x488a10
{
	goal = min_blend(goal);
	clear_siblings(t, node, goal, blend);
	return set_complete(t, node, goal, blend, rate, notify, restart);
}

int XAnim_SetCompleteGoalWeightKnobAll(xanim_tree_t *t, int node, int root, float goal, float blend, float rate,
				       uint16_t notify, int restart) // 0x488a70
{
	goal = min_blend(goal);
	clear_siblings(t, node, goal, blend);
	int r = set_node(t, node, goal, blend, rate, 0, notify, 0);
	seed_parents(t, node, blend);
	reseed_time(t, node, restart);
	if (user)
		update_notify_index(t, node);
	while (node) {
		node = NODE(t, node)->parent;
		if (node == root)
			return r;
		clear_siblings(t, node, 1, blend);
		set_node(t, node, 1, blend, 1, 0, 0, 0);
		reseed_time(t, node, restart);
		if (user && infos[t->info[node]].notify_name)
			update_notify_index(t, node);
	}
	return 1;
}

void XAnim_SetAnimRate(xanim_tree_t *t, int node, float rate) { LANE(t, node)->rate = rate; } // 0x489630

void XAnim_SetTime(xanim_tree_t *t, int node, float time) // 0x4891f0
{
	if (!t->info[node])
		return;
	xstate_t *s = LANE(t, node);
	s->time = s->old_time = time;
	s->cycle = s->old_cycle = 0;
}

float XAnim_GetTime(const xanim_tree_t *t, int node) { return t->info[node] ? LANE(t, node)->time : 0; }
float XAnim_GetWeight(const xanim_tree_t *t, int node) { return t->info[node] ? LANE(t, node)->weight : 0; }

// XAnimCalcDelta_r 0x4878d0: the root motion of a node: a clip's part, one weighted child's (at the
// node's weight), or several children's blended (yaw normalized to the weight, translation
// averaged by it); the top level only divides the translation by the total. Weights: the goals
// (abs) or the current ones; clips without an info or a delta add nothing.
static void calc_delta_r(const xanim_tree_t *t, int node, float weight, float acc[6], int clear, int nested, int abs)
{
	const __typeof__(t->anims->entries[0]) *e = NODE(t, node);
	if (!e->child_count) {
		if (clear)
			memset(acc, 0, 6 * sizeof *acc);
		if (e->anim && e->anim->has_delta && t->info[node]) {
			const xstate_t *st = LANE(t, node);
			if (abs)
				XAnim_AddAbsDelta(e->anim, weight, st->time, acc);
			else
				XAnim_AddRelDelta(e->anim, weight, st->old_time, st->time, acc);
		}
		return;
	}
	int n = e->child_count, first = e->first_child, i = 0;
	float w0 = 0;
	for (; i < n; i++)
		if (t->info[first + i] && (w0 = abs ? LANE(t, first + i)->goal : LANE(t, first + i)->weight) != 0)
			break;
	if (i == n) {
		if (clear)
			memset(acc, 0, 6 * sizeof *acc);
		return;
	}
	int j = i + 1;
	float w1 = 0;
	for (; j < n; j++)
		if (t->info[first + j] && (w1 = abs ? LANE(t, first + j)->goal : LANE(t, first + j)->weight) != 0)
			break;
	if (j == n) {
		calc_delta_r(t, first + i, weight, acc, clear, nested, abs);
		return;
	}
	float local[6], *d = clear ? acc : local;
	calc_delta_r(t, first + i, w0, d, 1, 1, abs);
	calc_delta_r(t, first + j, w1, d, 0, 1, abs);
	for (j++; j < n; j++) {
		if (!t->info[first + j])
			continue;
		float w = abs ? LANE(t, first + j)->goal : LANE(t, first + j)->weight;
		if (w != 0)
			calc_delta_r(t, first + j, w, d, 0, 1, abs);
	}
	double f;
	if (!nested) {
		if (acc[2] == 0)
			return;
		f = 1.0 / acc[2];
	} else if (!clear) {
		double len2 = (double)d[0] * d[0] + (double)d[1] * d[1];
		if (len2 != 0) {
			f = weight / sqrt(len2);
			acc[0] = (float)(f * d[0] + acc[0]);
			acc[1] = (float)(f * d[1] + acc[1]);
		}
		if (d[2] == 0)
			return;
		f = weight / d[2];
		acc[2] = weight + acc[2];
		for (int k = 3; k < 6; k++)
			acc[k] = (float)(f * d[k] + acc[k]);
		return;
	} else {
		double len2 = (double)acc[0] * acc[0] + (double)acc[1] * acc[1];
		if (len2 != 0) {
			f = weight / sqrt(len2);
			acc[0] = (float)(f * acc[0]);
			acc[1] = (float)(f * acc[1]);
		}
		if (acc[2] == 0)
			return;
		f = weight / acc[2];
		acc[2] = weight;
	}
	for (int k = 3; k < 6; k++)
		acc[k] = (float)(f * acc[k]);
}

// XAnimCalcAbsDelta 0x488210: a node's blended position at its clips' times, by the goal weights
void XAnim_CalcAbsDelta(const xanim_tree_t *t, int node, float rot[2], float trans[3])
{
	float d[6];
	calc_delta_r(t, node, 1.0f, d, 1, 0, 1);
	if (d[0] == 0 && d[1] == 0)
		rot[0] = 0, rot[1] = 1;
	else
		rot[0] = d[0], rot[1] = d[1];
	memcpy(trans, d + 3, 3 * sizeof *trans);
}

int XAnim_HasFinished(const xanim_tree_t *t, int node) // 0x487d10
{
	if (!t->info[node])
		return 1;
	const xstate_t *s = LANE(t, node);
	return s->time < s->old_time || s->time == 1.0f || (int16_t)s->cycle > (int16_t)s->old_cycle;
}

// ---- the server's time update

static struct {
	xanim_tree_t *tree;
	uint16_t obj; // the notetracks' script object
	float end, start; // the step: from start (at start_cycle) to end
	uint16_t start_cycle, end_cycle;
	float now; uint16_t now_cycle; // notetrack search: where the time is now within the step
	float step;
} ev;

#define T ev.tree

// the clips' frequencies weighted by the children's weights and rates (0x485490)
static double avg_frequency(int node)
{
	const int n = NODE(T, node)->child_count;
	if (!n)
		return NODE(T, node)->anim ? NODE(T, node)->anim->frequency : 0;
	float wsum = 0, fsum = 0;
	for (int i = 0; i < n; i++) {
		int c = NODE(T, node)->first_child + i;
		if (!T->info[c])
			continue;
		const xstate_t *s = LANE(T, c);
		float w = s->weight;
		if (w == 0)
			continue;
		double f = avg_frequency(c);
		if (f == 0)
			continue;
		wsum = wsum + w;
		fsum = (float)(f * s->rate * w + fsum);
	}
	return wsum == 0 ? 0 : (double)fsum / wsum;
}

static void free_if_unused(xanim_tree_t *t, int node) // both sides at weight and goal 0
{
	const xinfo_t *in = &infos[t->info[node]];
	if (in->s[0].weight == 0 && in->s[0].goal == 0 && in->s[1].weight == 0 && in->s[1].goal == 0) {
		free_info(t->info[node]);
		t->info[node] = 0;
	}
}

static int settle_unweighted(int node) // weight jumps to goal; 1 while something below still plays (0x4861d0)
{
	if (!T->info[node])
		return 0;
	xstate_t *s = &infos[T->info[node]].s[1];
	s->blend = 0;
	s->weight = s->goal;
	int n = NODE(T, node)->child_count, alive = 0;
	for (int i = 0; i < n; i++)
		alive |= settle_unweighted(NODE(T, node)->first_child + i);
	if (alive)
		return 1;
	free_if_unused(T, node);
	return T->info[node] != 0;
}

static void init_server_time(int node, float dtime) // 0x4862d0
{
	if (!T->info[node])
		return;
	xstate_t *s = &infos[T->info[node]].s[1];
	s->old_time = s->time;
	s->old_cycle = s->cycle;
	if ((double)dtime + 0.001f <= s->blend) {
		double w = ((double)s->goal - s->weight) / s->blend * dtime + s->weight;
		s->weight = (float)w;
		if (w < 1.0000001e-6f)
			s->weight = s->goal * 0.001f;
		s->blend = s->blend - dtime;
	} else {
		s->weight = s->goal;
		s->blend = 0;
	}
	const int n = NODE(T, node)->child_count;
	if (s->weight != 0 || s->goal != 0) {
		for (int i = 0; i < n; i++)
			init_server_time(NODE(T, node)->first_child + i, dtime);
		return;
	}
	int alive = 0;
	for (int i = 0; i < n; i++)
		alive |= settle_unweighted(NODE(T, node)->first_child + i);
	if (!alive)
		free_if_unused(T, node);
}

void XAnim_InitServerTime(xanim_tree_t *t, float dtime)
{
	T = t;
	init_server_time(0, dtime);
}

// the fraction of the step at which the notetrack at frac comes, 1 none (XAnimGetNotifyFracLeaf 0x485700)
static double note_frac(float frac)
{
	int cycles;
	if (ev.now == 1.0f)
		return 1;
	if (ev.end >= ev.now) {
		if (!(ev.end > frac) && ev.end != 1.0f)
			return 1;
		if (ev.now > frac)
			return 1;
		cycles = (int16_t)ev.now_cycle - (int16_t)ev.start_cycle;
	} else if (ev.end > frac)
		cycles = (int16_t)ev.now_cycle - (int16_t)ev.start_cycle + 1;
	else {
		if (ev.now > frac)
			return 1;
		cycles = (int16_t)ev.now_cycle - (int16_t)ev.start_cycle;
	}
	return ((double)frac - ev.start + cycles) / ev.step;
}

static double node_note_frac(const xinfo_t *in, int node) // XAnimGetNotifyFracServer 0x4857e0
{
	if (!ev.obj || !in->notify_name)
		return 1;
	if (NODE(T, node)->child_count) {
		if (!in->notify_child)
			return note_frac(1.0f);
		node = in->notify_child;
	}
	const xanim_t *a = NODE(T, node)->anim;
	if (in->notify_index < 0 || !a || in->notify_index >= a->num_notes)
		return note_frac(1.0f);
	return note_frac(a->notes[in->notify_index].frac);
}

static float sync_note_frac(const xinfo_t *in, int node) // 0x486550
{
	float f = (float)node_note_frac(in, node);
	for (int i = 0; i < NODE(T, node)->child_count; i++) {
		int c = NODE(T, node)->first_child + i;
		if (!T->info[c])
			continue;
		const xinfo_t *ci = &infos[T->info[c]];
		if (ci->s[1].weight == 0 || ci->s[1].goal == 0)
			continue;
		float cf = sync_note_frac(ci, c);
		if (cf < f)
			f = cf;
	}
	return f;
}

// the earliest fraction of dtime with a notetrack to send, 1 none (XAnimFindServerNoteTrack 0x4865f0)
static double find_note(int node, float dtime)
{
	if (!T->info[node])
		return 1;
	const xinfo_t *in = &infos[T->info[node]];
	const xstate_t *s = &in->s[1];
	if (s->weight == 0 || s->goal == 0)
		return 1;
	const int n = NODE(T, node)->child_count;
	const int flags = NODE(T, node)->flags;
	if (n && !(flags & 3)) {
		float step = dtime * s->rate;
		if (step == 0)
			return 1;
		float best = 1;
		for (int i = 0; i < n; i++) {
			double f = find_note(NODE(T, node)->first_child + i, step);
			if (f < best)
				best = (float)f;
		}
		return best;
	}
	float step = (float)((n ? avg_frequency(node) : (NODE(T, node)->anim ? NODE(T, node)->anim->frequency : 0)) *
			     s->rate * dtime);
	if (step == 0)
		return 1;
	double x = (double)step + s->old_time;
	uint16_t cycle = s->old_cycle;
	int looping = n ? !(flags & 2) : NODE(T, node)->anim && NODE(T, node)->anim->looping;
	if (!looping) {
		if (x >= 1)
			x = 1;
	} else
		for (; x >= 1; cycle++)
			x -= 1;
	if (s->time - x > (double)((int16_t)cycle - (int16_t)s->cycle))
		return 1;
	ev.end = (float)x;
	ev.start_cycle = s->old_cycle;
	ev.step = step;
	ev.now = s->time;
	ev.start = s->old_time;
	ev.now_cycle = s->cycle;
	return n ? sync_note_frac(in, node) : node_note_frac(in, node);
}

static void send_note(const char *name, uint16_t notify) // NotifyServerNotetrack 0x486510
{
	uint16_t s = SL_GetString(name, 0);
	Scr_AddConstString(s);
	SL_RemoveRefToString(s);
	Scr_NotifyObject(ev.obj, notify, 1);
}

// sends the notetracks passed from ev.start to ev.end (XAnimProcessServerNotify 0x486870)
static void process_notes(xinfo_t *in, int node)
{
	if (!ev.obj || !in->notify_name)
		return;
	if (ev.start == 1.0f) {
		send_note("end", in->notify_name);
		return;
	}
	if (NODE(T, node)->child_count) {
		if (!in->notify_child) {
			if (ev.end < ev.start || ev.end == 1.0f)
				send_note("end", in->notify_name);
			return;
		}
		node = in->notify_child;
	}
	const xanim_t *a = NODE(T, node)->anim;
	if (!a || in->notify_index < 0 || in->notify_index >= a->num_notes)
		return;
	const struct xnote_s *notes = a->notes, *last = notes + a->num_notes, *c = notes + in->notify_index;
	const float end = ev.end;
	if (end < ev.start) { // wrapped
		if (end <= c->frac) {
			if (ev.start > c->frac)
				return;
			for (; c < last; c++)
				send_note(c->name, in->notify_name);
			for (c = notes; c < last && end > c->frac; c++)
				send_note(c->name, in->notify_name);
		} else
			for (; c < last && (c == notes + in->notify_index || end > c->frac); c++)
				send_note(c->name, in->notify_name);
	} else if (end == 1.0f) {
		if (ev.start <= c->frac)
			for (; c < last; c++)
				send_note(c->name, in->notify_name);
		return;
	} else {
		if (!(end > c->frac) || ev.start > c->frac)
			return;
		for (; c < last && (c == notes + in->notify_index || end > c->frac); c++)
			send_note(c->name, in->notify_name);
	}
	in->notify_index = next_note(a, end);
}

static void process_notes_r(xinfo_t *in, int node) // 0x486b30
{
	process_notes(in, node);
	for (int i = 0; i < NODE(T, node)->child_count; i++) {
		int c = NODE(T, node)->first_child + i;
		if (!T->info[c])
			continue;
		xinfo_t *ci = &infos[T->info[c]];
		if (ci->s[1].weight != 0 && ci->s[1].goal != 0)
			process_notes_r(ci, c);
	}
}

static void stamp_time(int node, float time, uint16_t cycle) // a sync group's time onto its subtree (0x486bb0)
{
	if (!T->info[node])
		return;
	infos[T->info[node]].s[1].time = time;
	infos[T->info[node]].s[1].cycle = cycle;
	for (int i = 0; i < NODE(T, node)->child_count; i++)
		stamp_time(NODE(T, node)->first_child + i, time, cycle);
}

// the times dtime on from the frame's start; notify: send the notetracks passed (0x486c10)
static void update_server_time(int node, float dtime, int notify)
{
	if (!T->info[node])
		return;
	xinfo_t *in = &infos[T->info[node]];
	xstate_t *s = &in->s[1];
	if (s->weight == 0)
		return;
	if (s->goal == 0)
		notify = 0;
	const int n = NODE(T, node)->child_count, flags = NODE(T, node)->flags;
	if (n && !(flags & 3)) {
		float step = dtime * s->rate;
		for (int i = 0; i < n; i++)
			update_server_time(NODE(T, node)->first_child + i, step, notify);
		return;
	}
	const xanim_t *a = n ? NULL : NODE(T, node)->anim;
	double freq = n ? avg_frequency(node) : a ? a->frequency : 0;
	double x = freq * s->rate * dtime + s->old_time;
	uint16_t cycle = s->old_cycle;
	int looping = n ? !(flags & 2) : a && a->looping;
	if (looping) {
		for (; x < 0; cycle--)
			x += 1;
		for (; x >= 1; cycle++)
			x -= 1;
	} else if (x >= 1)
		x = 1;
	else if (x <= 0)
		return;
	if (s->time - x > (double)((int16_t)cycle - (int16_t)s->cycle))
		return;
	ev.end = (float)x;
	if (notify) {
		ev.start = s->time;
		ev.start_cycle = s->cycle;
		if (n)
			process_notes_r(in, node);
		else
			process_notes(in, node);
	}
	if (n)
		stamp_time(node, ev.end, cycle);
	else
		s->cycle = cycle, s->time = (float)x;
}

int XAnim_UpdateServerTime(xanim_tree_t *t, uint16_t notify_obj, float dtime, int stop_at_note)
{
	if (!t)
		return 0;
	T = t;
	ev.obj = notify_obj;
	if (!stop_at_note) {
		update_server_time(0, dtime, 0);
		return 0;
	}
	double f = find_note(0, dtime);
	double part;
	if (f == 1 || (part = f * dtime + 0.001f) > dtime) {
		update_server_time(0, dtime, 1);
		return 0;
	}
	update_server_time(0, (float)part, 1);
	return 1;
}

// ---- the pose: a tree's clips blended per bone (XAnimCalc 0x486ec0 and the part samplers
// 0x484280/0x484670/0x484a60). Per bone the sum of the keys times their weight (rotations as the
// stored shorts / 32767), and the summed weight

static struct {
	const xanim_tree_t *tree;
	int bones;
	xanim_map_fn map;
	void *ctx;
	uint8_t *posed;
} pc;

static void clear_mats(xanim_mat_t *m) { memset(m, 0, (size_t)pc.bones * sizeof *m); } // 0x484c90

// key interpolation within a channel at key position t (seed = (int)t): the key and the blend
static double key_at(const xkeys_t *k, int frames, float t, int seed, int *idx)
{
	if (!k->frame) { // a key per position
		*idx = seed;
		return (double)t - seed;
	}
	int i = find_key(k->frame, k->count - 1, seed);
	*idx = i;
	return ((double)t - k->frame[i]) / (double)(k->frame[i + 1] - k->frame[i]);
	(void)frames;
}

static void add_clip(const xanim_t *a, float time, float weight, xanim_mat_t *mats)
{
	const int16_t *map = pc.map(pc.ctx, a);
	const int frames = a->keys - 1, end = time == 1.0f || !frames;
	const double full = (double)frames * time;
	const float t = (float)full;
	const int seed = (int)full;
	const float rs = weight * 0.000030518509f; // 1 / 32767
	for (int i = 0; i < a->num_tracks; i++) {
		int b = map[i];
		if (b < 0 || b >= pc.bones)
			continue;
		pc.posed[b] = 1;
		const xtrack_t *tr = &a->tracks[i];
		xanim_mat_t *m = &mats[b];
		const int n = tr->simple ? 2 : 4, c0 = tr->simple ? 2 : 0; // simple: z w only
		const xkeys_t *r = &tr->rot;
		if (!r->count)
			m->q[3] += weight;
		else if (r->count == 1 || end) {
			const int16_t *q = r->q + (r->count - 1) * n;
			for (int c = 0; c < n; c++)
				m->q[c0 + c] = (float)(m->q[c0 + c] + (double)q[c] * rs);
		} else {
			int k;
			double f = key_at(r, frames, t, seed, &k);
			const int16_t *q0 = r->q + k * n, *q1 = q0 + n;
			for (int c = 0; c < n; c++)
				m->q[c0 + c] = (float)(m->q[c0 + c] + ((double)(q1[c] - q0[c]) * f + q0[c]) * rs);
		}
		const xkeys_t *tk = &tr->trans;
		if (tk->count == 1 || (tk->count && end)) {
			const float *v = tk->v + (tk->count - 1) * 3;
			for (int c = 0; c < 3; c++) // x87: weight * v + t, rounded once
				m->t[c] = (float)((double)weight * v[c] + m->t[c]);
		} else if (tk->count) {
			int k;
			double f = key_at(tk, frames, t, seed, &k);
			const float *v0 = tk->v + k * 3, *v1 = v0 + 3;
			for (int c = 0; c < 3; c++)
				m->t[c] = (float)(m->t[c] + (((double)v1[c] - v0[c]) * f + v0[c]) * weight);
		}
		m->weight += weight;
	}
}

static float lane_weight(int node) { return LANE(pc.tree, node)->weight; }

static void calc_r(int node, float weight, xanim_mat_t *part, int clear, int normalize)
{
	const xanim_tree_t *tr = pc.tree;
	int first, a = -1, b = -1;
	float wa = 0, wb = 0;
	for (;;) {
		const int n = NODE(tr, node)->child_count;
		if (!n) {
			if (clear)
				clear_mats(part);
			const xanim_t *x = NODE(tr, node)->anim;
			if (x)
				add_clip(x, LANE(tr, node)->time, weight, part);
			return;
		}
		first = NODE(tr, node)->first_child;
		a = b = -1;
		for (int c = 0; c < n && a < 0; c++)
			if (tr->info[first + c] && (wa = lane_weight(first + c)) != 0)
				a = c;
		if (a < 0) {
			if (clear)
				clear_mats(part);
			return;
		}
		for (int c = a + 1; c < n && b < 0; c++)
			if (tr->info[first + c] && (wb = lane_weight(first + c)) != 0)
				b = c;
		if (b >= 0)
			break;
		node = first + a; // one child: it gets the whole weight
	}
	static xanim_mat_t scratch[32][DOBJ_MAX_BONES]; // a level of blending each
	static int depth;
	xanim_mat_t *blend = clear ? part : scratch[depth];
	depth++;
	calc_r(first + a, wa, blend, 1, 1);
	calc_r(first + b, wb, blend, 0, 1);
	for (int c = b + 1; c < NODE(tr, node)->child_count; c++)
		if (tr->info[first + c] && lane_weight(first + c) != 0)
			calc_r(first + c, lane_weight(first + c), blend, 0, 1);
	depth--;
	// x87 (53-bit): len2 ((q3 q3 + q1 q1) + q0 q0) + q2 q2, k = weight / sqrt or / summed weight kept
	// unrounded, each element k * x (+ the sum) rounded once (0x4871d2.., 0x4873f6.., 0x4874c3..)
	for (int i = 0; i < pc.bones; i++) {
		xanim_mat_t *p = &part[i], *s = &blend[i];
		if (!normalize) { // the root: the weighted mean
			if (p->weight != 0) {
				double k = 1.0 / p->weight;
				for (int c = 0; c < 4; c++)
					p->q[c] = (float)(k * p->q[c]);
				for (int c = 0; c < 3; c++)
					p->t[c] = (float)(k * p->t[c]);
			}
			continue;
		}
		const float *q = s->q;
		double len2 = (((double)q[3] * q[3] + (double)q[1] * q[1]) + (double)q[0] * q[0]) + (double)q[2] * q[2];
		if (clear) { // the children were summed in place: to this node's weight
			if (len2 != 0) {
				double k = weight / sqrt(len2);
				for (int c = 0; c < 4; c++)
					p->q[c] = (float)(k * p->q[c]);
			}
			if (p->weight != 0) {
				double k = (double)weight / p->weight;
				p->weight = weight;
				for (int c = 0; c < 3; c++)
					p->t[c] = (float)(k * p->t[c]);
			}
		} else { // added to what the siblings left
			if (len2 != 0) {
				double k = weight / sqrt(len2);
				for (int c = 0; c < 4; c++)
					p->q[c] = (float)(k * s->q[c] + p->q[c]);
			}
			if (s->weight != 0) {
				double k = (double)weight / s->weight;
				p->weight = (float)((double)weight + p->weight);
				for (int c = 0; c < 3; c++)
					p->t[c] = (float)(k * s->t[c] + p->t[c]);
			}
		}
	}
}

void XAnim_Calc(const xanim_tree_t *t, int bones, xanim_map_fn map, void *ctx, xanim_mat_t *out, uint8_t *posed)
{
	memset(posed, 0, (size_t)bones);
	pc.tree = t, pc.bones = bones < DOBJ_MAX_BONES ? bones : DOBJ_MAX_BONES, pc.map = map, pc.ctx = ctx, pc.posed = posed;
	calc_r(0, 1.0f, out, 1, 0);
}

// ---- the client's time update (DObjUpdateClientInfo 0x487e10): the weights blended and the
// times advanced by dtime, the notetracks passed queued by when in the step they came, for nodes
// set with a notify type (the cgame's anims: 1)

static xanim_note_t cnotes[128];
static int num_cnotes;
static float cdt; // the frame's dtime: weights blend by it, unscaled by rates

static void add_client_note(const char *name, float frac, uint16_t type) // 0x485870: sorted by frac
{
	if (num_cnotes == (int)(sizeof cnotes / sizeof *cnotes))
		return;
	int i = num_cnotes - 1;
	for (; i >= 0 && frac < cnotes[i].frac; i--)
		cnotes[i + 1] = cnotes[i];
	cnotes[i + 1] = (xanim_note_t){name, frac, type};
	num_cnotes++;
}

static int settle_client(int node) // XAnimUpdateInfoNoWeightClient 0x4855a0
{
	if (!T->info[node])
		return 0;
	xstate_t *s = &infos[T->info[node]].s[0];
	s->blend = 0;
	s->weight = s->goal;
	int n = NODE(T, node)->child_count, alive = 0;
	for (int i = 0; i < n; i++)
		alive |= settle_client(NODE(T, node)->first_child + i);
	if (alive)
		return 1;
	free_if_unused(T, node);
	return T->info[node] != 0;
}

static void blend_client(xstate_t *s) // the weight toward its goal over the frame
{
	if ((double)cdt + 0.001f <= s->blend) {
		double w = ((double)s->goal - s->weight) / s->blend * cdt + s->weight;
		s->weight = (float)w;
		if (w < 1.0000001e-6f)
			s->weight = s->goal * 0.001f;
		s->blend = s->blend - cdt;
	} else
		s->weight = s->goal, s->blend = 0;
}

// the node's new time from ev.start (start_cycle) to ev.end (end_cycle); the notetracks passed
// (XAnimSetClientTime 0x4858f0)
static void set_client_time(xinfo_t *in, int node, uint16_t type)
{
	xstate_t *s = &in->s[0];
	s->time = ev.end, s->old_time = ev.start;
	s->cycle = ev.end_cycle, s->old_cycle = ev.start_cycle;
	if (!type || ev.step == 0)
		return;
	ev.now = ev.start, ev.now_cycle = ev.start_cycle;
	if (ev.start == 1.0f) {
		add_client_note("end", (float)note_frac(1.0f), type);
		return;
	}
	if (NODE(T, node)->child_count) {
		if (ev.end < ev.start || ev.end == 1.0f)
			add_client_note("end", (float)note_frac(1.0f), type);
		return;
	}
	const xanim_t *a = NODE(T, node)->anim;
	if (!a || !a->num_notes)
		return;
	const struct xnote_s *notes = a->notes, *last = notes + a->num_notes, *c = notes + next_note(a, ev.start);
	const float end = ev.end;
	if (end < ev.start) { // wrapped
		if (end <= c->frac) {
			if (ev.start > c->frac)
				return;
			for (; c < last; c++)
				add_client_note(c->name, (float)note_frac(c->frac), type);
			for (c = notes; c < last && end > c->frac; c++)
				add_client_note(c->name, (float)note_frac(c->frac), type);
		} else
			for (const struct xnote_s *f = c; c < last && (c == f || end > c->frac); c++)
				add_client_note(c->name, (float)note_frac(c->frac), type);
	} else if (end == 1.0f) {
		if (ev.start <= c->frac)
			for (; c < last; c++)
				add_client_note(c->name, (float)note_frac(c->frac), type);
	} else if (end > c->frac && ev.start <= c->frac)
		for (const struct xnote_s *f = c; c < last && (c == f || end > c->frac); c++)
			add_client_note(c->name, (float)note_frac(c->frac), type);
}

static void update_client_sync(int node, int notify) // a sync group's subtree (0x485ba0)
{
	if (!T->info[node])
		return;
	xinfo_t *in = &infos[T->info[node]];
	xstate_t *s = &in->s[0];
	if (s->goal == 0)
		notify = 0;
	blend_client(s);
	const int n = NODE(T, node)->child_count;
	set_client_time(in, node, notify ? in->notify_type : 0);
	if (s->weight != 0 || s->goal != 0) {
		for (int i = 0; i < n; i++)
			update_client_sync(NODE(T, node)->first_child + i, notify);
		return;
	}
	int alive = 0;
	for (int i = 0; i < n; i++)
		alive |= settle_client(NODE(T, node)->first_child + i);
	if (!alive)
		free_if_unused(T, node);
}

static void update_client(int node, float dtime, int notify) // 0x485da0
{
	if (!T->info[node])
		return;
	xinfo_t *in = &infos[T->info[node]];
	xstate_t *s = &in->s[0];
	if (s->goal == 0)
		notify = 0;
	blend_client(s);
	const int n = NODE(T, node)->child_count, flags = NODE(T, node)->flags;
	if (s->weight == 0 && s->goal == 0) {
		int alive = 0;
		for (int i = 0; i < n; i++)
			alive |= settle_client(NODE(T, node)->first_child + i);
		if (!alive)
			free_if_unused(T, node);
		return;
	}
	if (n && !(flags & 3)) {
		float step = dtime * s->rate;
		for (int i = 0; i < n; i++)
			update_client(NODE(T, node)->first_child + i, step, notify);
		return;
	}
	const xanim_t *a = n ? NULL : NODE(T, node)->anim;
	float step = (float)((n ? avg_frequency(node) : a ? a->frequency : 0) * s->rate * dtime);
	double x = (double)step + s->time;
	uint16_t cycle = s->cycle;
	int looping = n ? !(flags & 2) : a && a->looping;
	if (x >= 1) {
		if (looping)
			for (; x >= 1; cycle++)
				x -= 1;
		else
			x = 1;
	}
	ev.end = (float)x, ev.start = s->time, ev.step = step;
	ev.start_cycle = s->cycle, ev.end_cycle = cycle;
	set_client_time(in, node, notify ? in->notify_type : 0);
	if (!n)
		return;
	ev.end = s->time, ev.start = s->old_time, ev.start_cycle = s->old_cycle, ev.end_cycle = s->cycle;
	for (int i = 0; i < n; i++)
		update_client_sync(NODE(T, node)->first_child + i, notify);
}

void XAnim_UpdateClientTime(xanim_tree_t *t, float dtime)
{
	num_cnotes = 0;
	if (!t)
		return;
	T = t;
	cdt = dtime;
	update_client(0, dtime, 1);
}

int XAnim_ClientNotes(const xanim_note_t **notes)
{
	*notes = cnotes;
	return num_cnotes;
}

// a copy of the tree's playing state (XAnimCloneAnimTree 0x489c90: a corpse takes its player's)
void XAnim_CloneTree(const xanim_tree_t *from, xanim_tree_t *to)
{
	XAnim_ClearTree(to);
	for (int i = 0; i < from->anims->num_nodes; i++)
		if (from->info[i]) {
			xinfo_t *in = alloc_info(to, i);
			uint16_t next = in->next_free;
			*in = infos[from->info[i]];
			in->next_free = next;
			if (in->notify_name)
				SL_AddRefToString(in->notify_name);
		}
}

// XAnimIsLooped: a group's loopsync, a clip's looping
int XAnim_TreeIsLooped(const scr_animtree_t *t, int node)
{
	if (t->entries[node].child_count)
		return t->entries[node].flags & 1;
	return t->entries[node].anim ? t->entries[node].anim->looping : 0;
}

// XAnimGetLength: ms, x87 frames / framerate * 1000 truncated
int XAnim_TreeLengthMs(const scr_animtree_t *t, int node)
{
	const xanim_t *a = t->entries[node].anim;
	double sec = a && a->framerate > 0 ? (double)(a->keys - 1) / (double)a->framerate : 0;
	return (int)(sec * 1000.0);
}

// XAnimDisplay 0x4875a0: the played nodes (an info, weight not 0) as an indented tree: clips by name
// with their time step in seconds, groups by index (sync groups with their times); the server's
// notetrack name and the next notetrack's time when one is pending
static void display(const xanim_tree_t *t, int node, int depth)
{
	if (!t->info[node])
		return;
	const xinfo_t *in = &infos[t->info[node]];
	const xstate_t *st = &in->s[user];
	if (st->weight == 0)
		return;
	for (int i = 0; i < depth; i++)
		Com_Printf(" ");
	const __typeof__(t->anims->entries[0]) *e = NODE(t, node);
	if (!e->child_count) {
		const xanim_t *a = e->anim;
		float d = st->time - st->old_time;
		if (d < 0)
			d += 1;
		float real = a && a->frequency != 0 ? d / a->frequency : 0;
		const char *name = a ? a->name : SL_ConvertToString(e->name);
		if (user && in->notify_name) {
			float next = in->notify_index >= 0 && a ? a->notes[in->notify_index].frac : 1;
			Com_Printf("(name) %s: (weight) %f -> %f, (time) %f -> %f, (realtimedelta) %f, '%s' (%f)\n", name,
				   st->weight, st->goal, st->old_time, st->time, real, SL_ConvertToString(in->notify_name), next);
		} else
			Com_Printf("(name) %s: (weight) %f -> %f, (time) %f -> %f, (realtimedelta) %f\n", name, st->weight, st->goal,
				   st->old_time, st->time, real);
		return;
	}
	int timed = e->flags & 3; // sync groups keep a time
	if (user && in->notify_name) {
		const char *note = SL_ConvertToString(in->notify_name);
		if (!timed)
			Com_Printf("(index) %d: (weight) %f -> %f, '%s'\n", node, st->weight, st->goal, note);
		else if (!in->notify_child)
			Com_Printf("(index) %d: (weight) %f -> %f, (time) %f -> %f, '%s'\n", node, st->weight, st->goal,
				   st->old_time, st->time, note);
		else {
			const xanim_t *a = NODE(t, in->notify_child)->anim;
			float next = in->notify_index >= 0 && a ? a->notes[in->notify_index].frac : 1;
			Com_Printf("(index) %d: (weight) %f -> %f, (time) %f -> %f, '%s', (%f)\n", node, st->weight, st->goal,
				   st->old_time, st->time, note, next);
		}
	} else if (timed)
		Com_Printf("(index) %d: (weight) %f -> %f, (time) %f -> %f\n", node, st->weight, st->goal, st->old_time, st->time);
	else
		Com_Printf("(index) %d: (weight) %f -> %f\n", node, st->weight, st->goal);
	for (int i = 0; i < e->child_count; i++)
		display(t, e->first_child + i, depth + 1);
}

void XAnim_Display(const xanim_tree_t *t)
{
	if (!t) {
		Com_Printf("NO TREE\n");
		return;
	}
	display(t, 0, 0);
	Com_Printf("\n");
}
