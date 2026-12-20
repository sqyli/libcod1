// libcod1 engine: drawable objects. The base model's skeleton comes first; an attached model's bones
// that share a name with one already there are that bone (a head carries its own copy of the
// neck chain, a helmet roots at "bip01 head"), the others are appended under their mapped
// parent, and with a tag its root bone is the tag. Animations key bones by name and blend by
// weight (rotations replace the base, translations are added to its position). The cgame
// then sets tag_origin's local transform and turns the spine/neck/head bones (controllers).
// Vertices are stored in their bones' spaces (xmodel.c), so skinning is the posed bone
// transform applied per weight, no inverse bind.
#include "dobj.h"
#include "common.h"
#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

static unsigned bone_hash(const char *s)
{
	unsigned h = 2166136261u;
	for (; *s; s++)
		h = (h ^ (unsigned char)tolower((unsigned char)*s)) * 16777619u;
	return h;
}

int DObj_Bone(const dobj_t *d, const char *name)
{
	for (unsigned h = bone_hash(name);; h++) {
		int i = d->lookup[h % (2 * DOBJ_BONES)] - 1;
		if (i < 0)
			return -1;
		if (!Q_stricmp(d->bones[i].name, name))
			return i;
	}
}

static int add_bone(dobj_t *d, const xbone_t *b, int parent)
{
	if (d->num_bones == DOBJ_BONES)
		return 0;
	int i = d->num_bones++;
	SDL_strlcpy(d->bones[i].name, b->name, sizeof d->bones[i].name);
	d->bones[i].parent = parent;
	unsigned h = bone_hash(d->bones[i].name);
	while (d->lookup[h % (2 * DOBJ_BONES)])
		h++;
	d->lookup[h % (2 * DOBJ_BONES)] = (int16_t)(i + 1);
	memcpy(d->bones[i].q, b->q, sizeof b->q);
	memcpy(d->bones[i].t, b->t, sizeof b->t);
	return i;
}

void DObj_Free(dobj_t *d)
{
	for (int i = 0; i < DOBJ_TRACK_MAPS; i++)
		free(d->tracks[i].bones);
	memset(d->tracks, 0, sizeof d->tracks);
	d->next_tracks = 0;
}

// an anim's track -> bone map for this skeleton, so a pose matches no names
static const int16_t *track_map(dobj_t *d, const xanim_t *a)
{
	for (int i = 0; i < DOBJ_TRACK_MAPS; i++)
		if (d->tracks[i].anim == a && d->tracks[i].serial == a->serial)
			return d->tracks[i].bones;
	int i = d->next_tracks;
	d->next_tracks = (i + 1) % DOBJ_TRACK_MAPS;
	free(d->tracks[i].bones);
	d->tracks[i].anim = a, d->tracks[i].serial = a->serial;
	d->tracks[i].bones = malloc((a->num_tracks ? a->num_tracks : 1) * sizeof *d->tracks[i].bones);
	for (int k = 0; k < a->num_tracks; k++)
		d->tracks[i].bones[k] = (int16_t)DObj_Bone(d, a->tracks[k].name);
	return d->tracks[i].bones;
}

void DObj_Create(dobj_t *d, const xmodel_t *const *models, const char *const *tags, int n)
{
	DObj_Free(d);
	d->num_models = 0;
	d->num_bones = 0;
	memset(d->lookup, 0, sizeof d->lookup);
	for (int m = 0; m < n && m < DOBJ_MODELS; m++) {
		const xmodel_t *x = models[m];
		int tag = m && tags && tags[m] && *tags[m] ? DObj_Bone(d, tags[m]) : -1;
		d->models[d->num_models] = x;
		for (int i = 0; i < x->num_bones && i < 128; i++) {
			const xbone_t *b = &x->bones[i];
			int at = m ? DObj_Bone(d, b->name) : -1;
			if (b->parent < 0 && tag >= 0)
				at = tag;
			if (at < 0)
				at = add_bone(d, b, b->parent < 0 ? -1 : d->map[d->num_models][b->parent]);
			d->map[d->num_models][i] = (uint8_t)at;
		}
		d->num_models++;
	}
	d->root = DObj_Bone(d, "tag_origin");
	DObj_PoseTree(d, NULL, NULL, 0);
}

void Quat_FromAngles(const float angles[3], float q[4])
{
	float h[3][2]; // sin, cos of each half angle
	for (int i = 0; i < 3; i++) {
		double a = angles[i] * (M_PI / 360);
		h[i][0] = (float)sin(a), h[i][1] = (float)cos(a);
	}
	float yaw[4] = {0, 0, h[1][0], h[1][1]}, pitch[4] = {0, h[0][0], 0, h[0][1]}, roll[4] = {h[2][0], 0, 0, h[2][1]}, yp[4];
	Quat_Mul(yaw, pitch, yp);
	Quat_Mul(yp, roll, q);
}

static void compose(dobj_t *d, float (*q)[4], float (*t)[3], const dobj_ctrl_t *ctrls, int nctrl);

static const int16_t *map_cb(void *d, const xanim_t *a) { return track_map(d, a); }

// the tree's pose (XAnimCalc, the cgame's DObj): keyed bones get the blend (the rotation
// normalized, the translation added to the base), the others keep the base pose
void DObj_PoseTree(dobj_t *d, const xanim_tree_t *tree, const dobj_ctrl_t *ctrls, int nctrl)
{
	static xanim_mat_t m[DOBJ_BONES];
	static uint8_t posed[DOBJ_BONES];
	static float q[DOBJ_BONES][4], t[DOBJ_BONES][3];
	if (tree)
		XAnim_Calc(tree, d->num_bones, map_cb, d, m, posed);
	for (int i = 0; i < d->num_bones; i++) {
		memcpy(q[i], d->bones[i].q, sizeof q[i]);
		memcpy(t[i], d->bones[i].t, sizeof t[i]);
		if (!tree || !posed[i])
			continue;
		float len = sqrtf(m[i].q[0] * m[i].q[0] + m[i].q[1] * m[i].q[1] + m[i].q[2] * m[i].q[2] + m[i].q[3] * m[i].q[3]);
		for (int c = 0; c < 4 && len > 0; c++)
			q[i][c] = m[i].q[c] / len;
		for (int c = 0; c < 3; c++)
			t[i][c] += m[i].t[c];
	}
	compose(d, q, t, ctrls, nctrl);
}

// the model-space pose from the local one, the controllers applied
static void compose(dobj_t *d, float (*q)[4], float (*t)[3], const dobj_ctrl_t *ctrls, int nctrl)
{
	float cq[DOBJ_BONES][4];
	int8_t has[DOBJ_BONES];
	memset(has, 0, sizeof has);
	for (int c = 0; c < nctrl; c++) {
		int b = DObj_Bone(d, ctrls[c].bone);
		if (b < 0)
			continue;
		if (ctrls[c].local) {
			Quat_FromAngles(ctrls[c].angles, q[b]);
			memcpy(t[b], ctrls[c].trans, sizeof t[b]);
		} else {
			Quat_FromAngles(ctrls[c].angles, cq[b]);
			has[b] = 1;
		}
	}
	int root = d->root;
	for (int i = 0; i < d->num_bones; i++) { // parents come first
		int p = d->bones[i].parent;
		// a controller turns the bone (and what hangs from it) about itself in tag_origin's frame:
		// the legs' frame, so torso yaw is about the body's up (matched against the original's
		// view; turning in the bone's own frame tilts the Biped spine instead)
		if (has[i] && root >= 0 && p >= 0) {
			float rq[4], inv[4] = {-d->q[root][0], -d->q[root][1], -d->q[root][2], d->q[root][3]}, tmp[4], lw[4];
			Quat_Mul(d->q[root], cq[i], tmp);
			Quat_Mul(tmp, inv, rq);
			Quat_Rotate(d->q[p], t[i], d->t[i]);
			for (int c = 0; c < 3; c++)
				d->t[i][c] += d->t[p][c];
			Quat_Mul(d->q[p], q[i], lw);
			Quat_Mul(rq, lw, d->q[i]);
			continue;
		}
		if (p < 0) {
			memcpy(d->q[i], q[i], sizeof q[i]);
			memcpy(d->t[i], t[i], sizeof t[i]);
			continue;
		}
		Quat_Rotate(d->q[p], t[i], d->t[i]);
		for (int c = 0; c < 3; c++)
			d->t[i][c] += d->t[p][c];
		Quat_Mul(d->q[p], q[i], d->q[i]);
	}
}

void DObj_SkinVertex(const dobj_t *d, int model, const xvert_t *v, float pos[3], float normal[3])
{
	pos[0] = pos[1] = pos[2] = 0;
	for (int w = 0; w < v->num_weights; w++) {
		int b = d->map[model][v->bone[w]];
		float p[3];
		Quat_Rotate(d->q[b], v->bone_pos[w], p);
		for (int c = 0; c < 3; c++)
			pos[c] += v->weight[w] * (p[c] + d->t[b][c]);
	}
	Quat_Rotate(d->q[d->map[model][v->bone[0]]], v->bone_normal, normal);
}
