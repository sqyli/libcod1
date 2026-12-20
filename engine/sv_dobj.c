// libcod1 engine: the server's animated models (DObjs) per entity (CoDMP.exe 1.1: the handles at
// 0x894248, a short per entity, into a pool of 0x58-byte DObjs at 0x894b58 shared with the client
// side; DObjCreate 0x4389b0 / 0x481ea0, SafeDObjFree 0x438a70, DObjExists 0x4388b0).
//
// A DObj is its models' bones end to end (the combined index, at most 127): a model hangs either
// at a bone of the ones before it (its roots' parent) or, without a tag, melds into them: its
// bones named like an earlier model's are duplicates, copied from that one. Posing runs per
// frame on a skeleton (DObjCreateSkelForBones 0x456090): per bone a rotation/translation (the
// game writes into it for controllers) and a matrix, three bit sets saying which are done. Only
// the bones asked for (part bits: a bone and its ancestors) are computed. The arithmetic mirrors
// the x87 code (53-bit precision: C double, float stores where it stores).
#include "server.h"
#include "cm.h"
#include "scr_local.h"
#include "xmodel.h"
#include "xanim_tree.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define SV_DOBJ_MODELS 8
#define SKEL_BONES 128

typedef struct {
	uint32_t anim[4], ctrl[4], done[4]; // rotations/translations set, controlled, matrices built
	float mat[SKEL_BONES][16];          // axes in rows 0-2, the origin in 12-14 (model space)
	xanim_mat_t rt[SKEL_BONES];         // rotation (unnormalized), weight, translation offset
} skel_t;

typedef struct {
	int exists;
	int num_models, num_bones;
	const xmodel_t *models[SV_DOBJ_MODELS]; // the base first
	const uint16_t *names[SV_DOBJ_MODELS];  // each model's bone names (script strings)
	uint8_t attach[SV_DOBJ_MODELS];         // +0x48: the bone its roots hang at, 0xff melded/the base
	uint8_t first[SV_DOBJ_MODELS];          // +0x50: its first combined index
	void *tree;                             // the game's anim tree
	uint16_t notify_obj;                    // +0x12: the script object notetracks go to
	int dups_built;                         // +0x14 (a script string in the original)
	uint32_t dup_mask[4];
	uint8_t dups[2 * SKEL_BONES + 1];       // (own + 1, original + 1) by own, then 0
	int skel_frame;                         // +0x08: sv.frame_count of the skeleton
	int skel_valid;                         // +0x04 != 0
	skel_t *skel;                           // kept across frames (the original takes hunk memory each)
	struct {
		const xanim_t *anim;
		int serial;
		int16_t *bones;
	} maps[16]; // track -> combined bone, built on an anim's first pose (0x484080), oldest replaced
	int next_map;
} sv_dobj_t;

static sv_dobj_t sv_dobjs[MAX_GENTITIES];

static int bit(const uint32_t *m, int k) { return m[k >> 5] >> (k & 31) & 1; }
static void set_bit(uint32_t *m, int k) { m[k >> 5] |= 1u << (k & 31); }

// a model's bone names as script strings (the parts loader's, kept with the model)
static const uint16_t *bone_names(const xmodel_t *m)
{
	static struct {
		const xmodel_t *model;
		uint16_t *names;
	} cache[512];
	static int n;
	for (int i = 0; i < n; i++)
		if (cache[i].model == m)
			return cache[i].names;
	if (n == (int)(sizeof cache / sizeof *cache))
		Com_Error("SV_DObj: too many models");
	uint16_t *names = calloc((size_t)m->num_bones + 1, sizeof *names);
	for (int i = 0; i < m->num_bones; i++)
		names[i] = SL_GetString(m->bones[i].name, 0);
	cache[n].model = m, cache[n].names = names;
	return cache[n++].names;
}

static sv_dobj_t *get(int entnum)
{
	return entnum >= 0 && entnum < MAX_GENTITIES && sv_dobjs[entnum].exists ? &sv_dobjs[entnum] : NULL;
}

static void free_maps(sv_dobj_t *d)
{
	for (int i = 0; i < 16; i++)
		free(d->maps[i].bones);
	memset(d->maps, 0, sizeof d->maps);
	d->next_map = 0;
}

// 0x481ea0: a tagged model whose tag no earlier model has is left out (a warning)
void SV_DObjCreate(const sv_dobj_model_t *models, int n, void *tree, int entnum, uint16_t notify_obj)
{
	if (entnum < 0 || entnum >= MAX_GENTITIES)
		Com_Error("SV_DObjCreate: bad entity %d", entnum);
	sv_dobj_t *d = &sv_dobjs[entnum];
	skel_t *keep = d->skel;
	free_maps(d);
	memset(d, 0, sizeof *d);
	d->skel = keep;
	d->exists = 1;
	d->tree = tree;
	d->notify_obj = notify_obj;
	int total = 0;
	for (int i = 0; i < n && d->num_models < SV_DOBJ_MODELS; i++) {
		const xmodel_t *m = models[i].model;
		int k = d->num_models;
		d->models[k] = m;
		d->names[k] = bone_names(m);
		d->attach[k] = 0xff;
		d->first[k] = (uint8_t)total;
		const char *tag = models[i].bone;
		if (i && tag && *tag) {
			uint16_t sl = SL_FindString(tag);
			int at = -1;
			for (int p = 0; sl && p < k && at < 0; p++)
				for (int b = d->models[p]->num_bones - 1; b >= 0; b--)
					if (d->names[p][b] == sl) {
						at = d->first[p] + b;
						break;
					}
			if (at < 0) {
				Com_Printf("WARNING: Part '%s' not found in model '%s' or any of its descendants\n", tag,
					   d->models[0]->name);
				continue;
			}
			d->attach[k] = (uint8_t)at;
		}
		total += m->num_bones;
		if (total > 127)
			Com_Error("dobj for xmodel '%s' has more than %d bones", d->models[0]->name, 127);
		d->num_models++;
	}
	d->num_bones = total;
}

int SV_DObjExists(int entnum) { return get(entnum) != NULL; }

// DObjDisplayAnim 0x456300 (game syscall 119, g_dumpAnims): the entity's server tree
void SV_DObjDisplayAnim(int entnum)
{
	sv_dobj_t *d = get(entnum);
	if (d) {
		XAnim_SetUser(1);
		XAnim_Display(d->tree);
	}
}

void SV_DObjFree(int entnum)
{
	sv_dobj_t *d = get(entnum);
	if (!d)
		return;
	skel_t *keep = d->skel;
	free_maps(d);
	memset(d, 0, sizeof *d);
	d->skel = keep;
}

void *SV_DObjTree(int entnum)
{
	sv_dobj_t *d = get(entnum);
	return d ? d->tree : NULL;
}

// DObjInitServerTime 0x456150: weights blended by dtime, the frame's start times kept
void SV_DObjInitServerTime(int entnum, float dtime)
{
	sv_dobj_t *d = get(entnum);
	if (d && d->tree)
		XAnim_InitServerTime(d->tree, dtime);
}

// DObjUpdateServerTime 0x456120 / 0x487e50: times advanced, notetracks to the DObj's object;
// with notify, 1 when it stopped at a notetrack short of dtime
int SV_DObjUpdateServerTime(int entnum, float dtime, int notify)
{
	sv_dobj_t *d = get(entnum);
	return d ? XAnim_UpdateServerTime(d->tree, d->notify_obj, dtime, notify) : 0;
}

// SV_LinkEntity's box for hit traces, x and y (0x45f0e3): players (svFlags & 2) 64 out each way
// around the origin, others their base model's bounds around it; 0 without a DObj
int SV_DObjLinkBox(const sv_gentity_t *ent, float mins[2], float maxs[2])
{
	sv_dobj_t *d = get(ent->number);
	if (!d)
		return 0;
	const float *o = ent->current_origin;
	if (ent->svflags & 2) {
		mins[0] = -64 + o[0], mins[1] = -64 + o[1], maxs[0] = 64 + o[0], maxs[1] = 64 + o[1];
		return 1;
	}
	const xmodel_t *m = d->models[0];
	if (!m)
		return 0;
	mins[0] = m->mins[0] + o[0], mins[1] = m->mins[1] + o[1];
	maxs[0] = m->maxs[0] + o[0], maxs[1] = m->maxs[1] + o[1];
	return 1;
}

// ---- the skeleton's bones

static int parent_of(const sv_dobj_t *d, int m, int j) // a non-root bone's parent, combined
{
	return d->first[m] + d->models[m]->bones[j].parent;
}

// 0x481230: the first model with a bone of that name (each searched from its last bone), -1 none
static int find_bone(const sv_dobj_t *d, uint16_t sl)
{
	for (int m = 0; m < d->num_models; m++)
		for (int b = d->models[m]->num_bones - 1; b >= 0; b--)
			if (d->names[m][b] == sl)
				return d->first[m] + b;
	return -1;
}

// 0x481290: the melded models' bones named like an earlier bone
static void build_dups(sv_dobj_t *d)
{
	if (d->dups_built)
		return;
	d->dups_built = 1;
	int n = 0;
	for (int m = 1; m < d->num_models; m++) {
		if (d->attach[m] != 0xff)
			continue;
		const xmodel_t *x = d->models[m];
		int root_found = 0;
		for (int j = 0; j < x->num_bones; j++) {
			int own = d->first[m] + j, at = find_bone(d, d->names[m][j]);
			if (at == own)
				continue;
			if (!j)
				root_found = 1;
			set_bit(d->dup_mask, own);
			d->dups[n++] = (uint8_t)(own + 1), d->dups[n++] = (uint8_t)(at + 1);
		}
		if (!root_found)
			Com_Printf("WARNING: Attempting to meld model, but root part '%s' of model '%s' not found in model '%s' or "
				   "any of its descendants\n",
				   x->num_bones ? x->bones[0].name : "", x->name, d->models[0]->name);
	}
	d->dups[n] = 0;
}

// DObjGetHierarchyBits 0x481440: the bone and every bone it hangs from, through duplicates and
// attachments
static void hierarchy_bits(sv_dobj_t *d, int b, uint32_t out[4])
{
	memset(out, 0, 16);
	build_dups(d);
	int m = 0;
	while (m + 1 < d->num_models && b >= d->first[m + 1])
		m++;
	for (;;) {
		set_bit(out, b);
		if (bit(d->dup_mask, b)) {
			const uint8_t *p = d->dups;
			while (b != p[0] - 1)
				p += 2;
			b = p[1] - 1;
		} else {
			int j = b - d->first[m];
			if (j >= d->models[m]->num_roots) {
				b = parent_of(d, m, j);
				continue;
			}
			if (d->attach[m] == 0xff)
				return;
			b = d->attach[m];
		}
		while (b < d->first[m])
			m--;
	}
}

// ---- the skeleton (DObjCreateSkelForBones 0x456090, DObjCalcAnim 0x487f00, DObjCalcSkel 0x481780)

// 1 when this frame's skeleton already has the bones (bits, or with bits NULL the one bone:
// 0x455ff0); else a new one (this frame's) and 0
static int create_skel(sv_dobj_t *d, const uint32_t bits[4], int bone)
{
	if (d->skel_frame == sv.frame_count) {
		if (d->skel_valid) {
			if (!bits)
				return bit(d->skel->done, bone);
			for (int i = 0; i < 4; i++)
				if (~d->skel->done[i] & bits[i])
					return 0;
			return 1;
		}
	} else
		d->skel_frame = sv.frame_count, d->skel_valid = 0;
	if (!d->skel)
		d->skel = calloc(1, sizeof *d->skel);
	memset(d->skel->anim, 0, sizeof d->skel->anim);
	memset(d->skel->ctrl, 0, sizeof d->skel->ctrl);
	memset(d->skel->done, 0, sizeof d->skel->done);
	d->skel_valid = 1;
	return 0;
}

static const int16_t *track_map(void *ctx, const xanim_t *a) // 0x484080: by name, the first bone; -1 none
{
	sv_dobj_t *d = ctx;
	for (int i = 0; i < 16; i++)
		if (d->maps[i].anim == a && d->maps[i].serial == a->serial)
			return d->maps[i].bones;
	int i = d->next_map;
	d->next_map = (i + 1) % 16;
	free(d->maps[i].bones);
	d->maps[i].anim = a, d->maps[i].serial = a->serial;
	d->maps[i].bones = malloc((a->num_tracks ? a->num_tracks : 1) * sizeof *d->maps[i].bones);
	for (int k = 0; k < a->num_tracks; k++) {
		uint16_t sl = SL_FindString(a->tracks[k].name);
		d->maps[i].bones[k] = (int16_t)(sl ? find_bone(d, sl) : -1);
	}
	return d->maps[i].bones;
}

// the bones asked for and not set yet: the tree's blend (bone 127 never), the rest the base pose
// (roots none, others the model's stored rotation)
static void calc_anim(sv_dobj_t *d, const uint32_t bits[4])
{
	skel_t *s = d->skel;
	uint32_t skip[4];
	int any = 0;
	for (int i = 0; i < 4; i++) {
		skip[i] = ~bits[i] | s->anim[i];
		any |= skip[i] != 0xffffffffu;
	}
	if (!any)
		return;
	for (int i = 0; i < 4; i++)
		s->anim[i] |= bits[i];
	uint32_t set[4];
	memcpy(set, skip, sizeof set);
	if (d->tree) {
		static xanim_mat_t m[DOBJ_MAX_BONES];
		static uint8_t posed[DOBJ_MAX_BONES];
		XAnim_Calc(d->tree, d->num_bones, track_map, d, m, posed);
		for (int b = 0; b < d->num_bones && b < 127; b++)
			if (!bit(skip, b) && posed[b]) {
				s->rt[b] = m[b];
				set_bit(set, b);
			}
	}
	const float k = 3.0518509447574615e-05f; // 1 / 32767
	for (int mi = 0, b = 0; mi < d->num_models; mi++) {
		const xmodel_t *x = d->models[mi];
		for (int j = 0; j < x->num_bones; j++, b++) {
			if (bit(set, b))
				continue;
			xanim_mat_t *r = &s->rt[b];
			if (j < x->num_roots)
				r->q[0] = r->q[1] = r->q[2] = 0, r->q[3] = 1;
			else
				for (int c = 0; c < 4; c++)
					r->q[c] = (float)((double)x->bones[j].qs[c] * k);
			r->t[0] = r->t[1] = r->t[2] = 0;
		}
	}
}

// 0x481110: a = a * b (the bone's local rotation under its parent's), 0x4811a0: a = b * a
// (a controller's, turning in the parent's frame); x87 sums at 53 bits, stored as floats
static void quat_mul_local(float a[4], const float b[4])
{
	double r0 = (double)a[3] * b[0] + (double)b[1] * a[2] + (double)b[3] * a[0] - (double)b[2] * a[1];
	double r1 = (double)b[3] * a[1] - (double)b[0] * a[2] + (double)a[3] * b[1] + (double)b[2] * a[0];
	float r2 = (float)((double)b[3] * a[2] + (double)a[1] * b[0] - (double)b[1] * a[0] + (double)a[3] * b[2]);
	double r3 = (double)b[3] * a[3] - (double)a[0] * b[0] - (double)a[1] * b[1] - (double)b[2] * a[2];
	a[0] = (float)r0, a[1] = (float)r1, a[2] = r2, a[3] = (float)r3;
}

static void quat_mul_ctrl(float a[4], const float b[4])
{
	double r0 = (double)b[3] * a[0] + (double)a[1] * b[2] + (double)a[3] * b[0] - (double)a[2] * b[1];
	double r1 = (double)a[3] * b[1] - (double)a[0] * b[2] + (double)b[3] * a[1] + (double)a[2] * b[0];
	float r2 = (float)((double)a[3] * b[2] + (double)b[1] * a[0] - (double)a[1] * b[0] + (double)b[3] * a[2]);
	double r3 = (double)a[3] * b[3] - (double)b[0] * a[0] - (double)b[1] * a[1] - (double)a[2] * b[2];
	a[0] = (float)r0, a[1] = (float)r1, a[2] = r2, a[3] = (float)r3;
}

static void set_origin(float m[16], const float t[3])
{
	m[12] = t[0], m[13] = t[1], m[14] = t[2], m[15] = 0;
}

// the bones asked for and not built yet: pass 1 turns the rotations into model space, pass 2
// builds the matrices (translations moved through the parent's matrix); duplicates copy their
// original, an attached model's roots hang under their bone
static void calc_skel(sv_dobj_t *d, const uint32_t bits[4])
{
	skel_t *s = d->skel;
	uint32_t nd[4], ctl[4], X[4], Y[4];
	int any = 0;
	for (int i = 0; i < 4; i++) {
		nd[i] = ~bits[i] | s->done[i];
		any |= nd[i] != 0xffffffffu;
	}
	if (!any)
		return;
	build_dups(d);
	for (int i = 0; i < 4; i++) {
		s->done[i] |= bits[i];
		ctl[i] = s->ctrl[i] & ~nd[i];
		X[i] = d->dup_mask[i] | ctl[i] | nd[i];
		Y[i] = ctl[i] | ~X[i];
	}
	xanim_mat_t *rt = s->rt;
	const uint8_t *p = d->dups;
	int k = 0;
	for (int m = 0; m < d->num_models; m++) {
		const xmodel_t *x = d->models[m];
		int j = 0;
		if (d->attach[m] == 0xff) {
			for (; j < x->num_roots; j++, k++)
				if (!bit(Y, k) && k == p[0] - 1) {
					p += 2;
					if (!bit(nd, k))
						memcpy(rt[k].q, rt[p[-1] - 1].q, sizeof rt[k].q);
				}
		} else {
			const float *pq = rt[d->attach[m]].q;
			for (; j < x->num_roots; j++, k++)
				if (!bit(X, k))
					quat_mul_local(rt[k].q, pq);
				else if (bit(Y, k))
					quat_mul_ctrl(rt[k].q, pq);
		}
		for (; j < x->num_bones; j++, k++) {
			int par = parent_of(d, m, j);
			if (!bit(X, k))
				quat_mul_local(rt[k].q, rt[par].q);
			else if (bit(Y, k))
				quat_mul_ctrl(rt[k].q, rt[par].q);
			else if (k == p[0] - 1) {
				p += 2;
				if (!bit(nd, k))
					memcpy(rt[k].q, rt[p[-1] - 1].q, sizeof rt[k].q);
			}
		}
	}
	p = d->dups;
	k = 0;
	for (int m = 0; m < d->num_models; m++) {
		const xmodel_t *x = d->models[m];
		int j = 0;
		if (d->attach[m] == 0xff) {
			for (; j < x->num_roots; j++, k++) {
				if (bit(Y, k)) {
					XModel_QuatToMatrix(rt[k].q, s->mat[k]);
					set_origin(s->mat[k], rt[k].t);
				} else if (k == p[0] - 1) {
					p += 2;
					if (!bit(nd, k)) {
						int o = p[-1] - 1;
						memcpy(rt[k].t, rt[o].t, sizeof rt[k].t);
						memcpy(s->mat[k], s->mat[o], sizeof s->mat[k]);
					}
				}
			}
		} else {
			const float *P = s->mat[d->attach[m]];
			for (; j < x->num_roots; j++, k++) {
				if (!bit(Y, k))
					continue;
				XModel_QuatToMatrix(rt[k].q, s->mat[k]);
				const float *t = rt[k].t;
				float n0 = (float)((double)P[8] * t[2] + (double)P[4] * t[1] + (double)P[0] * t[0] + P[12]);
				float n1 = (float)((double)P[9] * t[2] + (double)P[5] * t[1] + (double)P[1] * t[0] + P[13]);
				float n2 = (float)((double)P[10] * t[2] + (double)P[6] * t[1] + (double)P[2] * t[0] + P[14]);
				rt[k].t[0] = n0, rt[k].t[1] = n1, rt[k].t[2] = n2;
				set_origin(s->mat[k], rt[k].t);
			}
		}
		for (; j < x->num_bones; j++, k++) {
			if (bit(Y, k)) {
				XModel_QuatToMatrix(rt[k].q, s->mat[k]);
				float *t = rt[k].t;
				for (int c = 0; c < 3; c++)
					t[c] = x->bones[j].t[c] + t[c];
				const float *P = s->mat[parent_of(d, m, j)];
				float n0 = (float)((double)P[8] * t[2] + (double)P[4] * t[1] + (double)t[0] * P[0] + P[12]);
				float n1 = (float)((double)P[1] * t[0] + (double)P[9] * t[2] + (double)P[5] * t[1] + P[13]);
				float n2 = (float)((double)P[2] * t[0] + (double)P[10] * t[2] + (double)P[6] * t[1] + P[14]);
				t[0] = n0, t[1] = n1, t[2] = n2;
				set_origin(s->mat[k], t);
			} else if (k == p[0] - 1) {
				p += 2;
				if (!bit(nd, k)) {
					int o = p[-1] - 1;
					memcpy(rt[k].t, rt[o].t, sizeof rt[k].t);
					memcpy(s->mat[k], s->mat[o], sizeof s->mat[k]);
				}
			}
		}
	}
}

// ---- the syscalls (SV_GameSystemCalls 0x456800: 107, 110-112, 116-118, 125-127)

static sv_dobj_t *need(int entnum)
{
	sv_dobj_t *d = get(entnum);
	if (!d)
		Com_Error("SV_DObj: entity %d has no model", entnum);
	return d;
}

int SV_DObjCreateSkelForBones(int entnum, const uint32_t bits[4]) { return create_skel(need(entnum), bits, 0); }

int SV_DObjCreateSkelForBone(int entnum, int bone) { return create_skel(need(entnum), NULL, bone); }

void SV_DObjGetHierarchyBits(int entnum, int bone, uint32_t bits[4]) { hierarchy_bits(need(entnum), bone, bits); }

void SV_DObjCalcAnim(int entnum, const uint32_t bits[4]) { calc_anim(need(entnum), bits); }

void SV_DObjCalcSkel(int entnum, const uint32_t bits[4]) { calc_skel(need(entnum), bits); }

int SV_DObjNumBones(int entnum) { return need(entnum)->num_bones; }

int SV_DObjGetBoneIndex(int entnum, const char *name) // 0x456270: the name looked up lowercased
{
	sv_dobj_t *d = get(entnum);
	uint16_t sl = d ? SL_FindLowercaseString(name) : 0;
	return sl ? find_bone(d, sl) : -1;
}

float *SV_DObjGetMatrixArray(int entnum) { return need(entnum)->skel->mat[0]; }

void *SV_DObjGetRotTransArray(int entnum) { return need(entnum)->skel->rt; }

uint32_t *SV_DObjSkelMasks(int entnum) { return need(entnum)->skel->anim; } // anim, ctrl, done (tests)

int SV_DObjModelLayout(int entnum, int m, int *attach) // a model's first bone, its attach (tests)
{
	sv_dobj_t *d = need(entnum);
	*attach = d->attach[m];
	return m < d->num_models ? d->first[m] : -1;
}

// 0x456390 / 0x4563f0: a bone asked for and not built yet takes the game's rotation/translation
// (control: turned in its parent's frame); 0 otherwise
int SV_DObjSetRotTransIndex(int entnum, const uint32_t bits[4], int bone, int control)
{
	skel_t *s = need(entnum)->skel;
	if (!bit(bits, bone) || bit(s->done, bone))
		return 0;
	if (control)
		set_bit(s->ctrl, bone);
	set_bit(s->anim, bone);
	return 1;
}

// ---- hit traces on the bones' boxes (0x482750): the ray in the entity's model space

// the classes a bone inherits (priority 1: its parent's, through duplicates and attachments);
// a box is tested when its priority is at least the best hit's (from 2), first the sphere around
// it, then the box in the bone's frame. Priority 0/1 classes are never hit.
void SV_DObjTraceBones(int entnum, const float start[3], const float end[3], const uint8_t *priority, sv_hit_t *res)
{
	sv_dobj_t *d = need(entnum);
	build_dups(d);
	const float dx = (float)((double)end[0] - start[0]), dy = (float)((double)end[1] - start[1]);
	const double dzd = (double)end[2] - start[2];
	const float dz = (float)dzd;
	const float inv = (float)(1.0 / (dzd * dz + (double)dy * dy + (double)dx * dx));
	res->surface_flags = 0, res->startsolid = res->allsolid = 0, res->part_name = res->part_group = 0;
	res->normal[0] = res->normal[1] = res->normal[2] = 0;
	uint16_t cls_of[SKEL_BONES];
	unsigned best = 2;
	const uint8_t *p = d->dups;
	int k = 0;
	for (int m = 0; m < d->num_models; m++) {
		const xmodel_t *x = d->models[m];
		for (int j = 0; j < x->num_bones; j++, k++) {
			const xbone_t *bn = &x->bones[j];
			const float *M = d->skel->mat[k];
			uint16_t cls = bn->hitloc;
			unsigned pri = priority[cls];
			if (k == p[0] - 1) {
				p += 2;
				if (pri == 1)
					cls = cls_of[p[-1] - 1], pri = priority[cls];
			} else if (pri == 1) {
				if (j < x->num_roots)
					cls = d->attach[m] == 0xff ? 0 : cls_of[d->attach[m]];
				else
					cls = cls_of[parent_of(d, m, j)];
				pri = priority[cls];
			}
			cls_of[k] = cls;
			if (bn->hit_radius2 == 0 || best > pri)
				continue;
			// the closest point of the ray to the box's centre (the x term kept at 53 bits)
			const float *c = bn->hit_centre;
			double wx = (double)c[0] * M[0] + (double)c[2] * M[8] + (double)M[4] * c[1] + M[12];
			float wy = (float)((double)c[2] * M[9] + (double)c[1] * M[5] + (double)c[0] * M[1] + M[13]);
			float wz = (float)((double)c[2] * M[10] + (double)c[1] * M[6] + (double)c[0] * M[2] + M[14]);
			float ox = (float)(start[0] - wx), oy = (float)((double)start[1] - wy);
			double ozd = (double)start[2] - wz;
			float oz = (float)ozd;
			double td = -((ozd * dz + (double)oy * dy + (double)ox * dx) * inv);
			float t = (float)td;
			double dist2;
			if (td >= 1.0) {
				double a = end[0] - wx, b = (double)end[1] - wy, e = (double)end[2] - wz;
				dist2 = e * e + b * b + a * a;
			} else if (t <= 0) {
				dist2 = (double)oz * oz + (double)oy * oy + (double)ox * ox;
			} else {
				double a = (double)t * dx + ox, b = (double)t * dy + oy, e = (double)t * dz + oz;
				dist2 = e * e + b * b + a * a;
			}
			float diff = (float)(bn->hit_radius2 - dist2);
			if (diff <= 0)
				continue;
			if (best == pri && !(t - sqrt((double)diff * inv) < res->fraction))
				continue;
			// the box in the bone's frame
			float ls[3], le[3];
			for (int side = 0; side < 2; side++) {
				const float *q = side ? end : start;
				double a0 = (double)q[0] - M[12], a1 = (double)q[1] - M[13], a2 = (double)q[2] - M[14];
				float *l = side ? le : ls;
				l[0] = (float)(a0 * M[0] + a1 * M[1] + a2 * M[2]);
				l[1] = (float)(a2 * M[6] + a1 * M[5] + a0 * M[4]);
				l[2] = (float)(a2 * M[10] + a1 * M[9] + a0 * M[8]);
			}
			float enter = 0, leave = res->fraction, nsign = 0;
			int axis = 0, start_in = 1, end_in = 1, miss = 0;
			for (int side = 0; side < 2 && !miss; side++) {
				const float sign = side ? 1.0f : -1.0f, *bound = bn->hit[side];
				for (int i = 0; i < 3 && !miss; i++) {
					float e = (float)(((double)ls[i] - bound[i]) * sign);
					double f = ((double)le[i] - bound[i]) * sign;
					if (e > 0) {
						if (f > 0) {
							miss = 1;
							break;
						}
						double den = e - f;
						start_in = 0;
						if (enter * den < e) {
							enter = (float)(e / den);
							if (!(enter < leave))
								miss = 1;
							else
								nsign = sign, axis = i;
						}
					} else if (f > 0) {
						double den = e - f;
						end_in = 0;
						if (leave * den < e) {
							leave = (float)(e / den);
							if (!(enter < leave))
								miss = 1;
						}
					}
				}
			}
			if (miss)
				continue;
			if (start_in) {
				res->startsolid = 1;
				if (!end_in)
					continue;
				res->allsolid = 1;
				res->fraction = 0;
				res->part_name = d->names[m][j];
				res->part_group = cls;
				res->normal[0] = res->normal[1] = res->normal[2] = 0;
				return;
			}
			if (best == pri && !(enter < res->fraction))
				continue;
			best = pri;
			res->fraction = enter;
			res->part_name = d->names[m][j];
			res->part_group = cls;
			for (int i = 0; i < 3; i++)
				res->normal[i] = (float)((double)nsign * M[axis * 4 + i]);
		}
	}
}

// 0x482eb0: does any of its models collide with the mask
int SV_DObjHasContents(int entnum, int mask)
{
	sv_dobj_t *d = need(entnum);
	for (int m = 0; m < d->num_models; m++)
		if (d->models[m]->contents & mask)
			return 1;
	return 0;
}

void SV_DObjBounds(int entnum, float mins[3], float maxs[3]) // 0x482210: the base model's
{
	const xmodel_t *m = need(entnum)->models[0];
	memcpy(mins, m->mins, 12);
	memcpy(maxs, m->maxs, 12);
}

// 0x482dc0 (svFlags 4): each model's collision triangles on its bones' matrices; the part name
// from the last model hit, no class, no solids
void SV_DObjTraceModels(int entnum, const float start[3], const float end[3], int mask, sv_hit_t *res)
{
	sv_dobj_t *d = need(entnum);
	trace_t t = {.fraction = res->fraction};
	res->part_name = res->part_group = 0, res->startsolid = res->allsolid = 0;
	for (int m = 0; m < d->num_models; m++) {
		int b = XModel_TraceTris(d->models[m], (const float(*)[16])d->skel->mat[d->first[m]], start, end, mask, &t);
		if (b >= 0)
			res->part_name = d->names[m][b];
	}
	res->fraction = t.fraction;
	res->surface_flags = t.surface_flags;
	memcpy(res->normal, t.normal, sizeof res->normal);
}

// SV_DObjDebugBoxes: g_debugLocDamage (cheat) draws the bone hit boxes as debug lines.
// ponytail: not drawn (debug only; our client has no debug lines yet; Deferred)
void SV_DObjDebugBoxes(int entnum)
{
	(void)entnum;
}
