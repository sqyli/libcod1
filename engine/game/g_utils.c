// libcod1 engine: the game's entity and index helpers (g_utils_mp.c, 0x2003a800..0x2003c7c0).
#include "g_local.h"
#include "server.h"
#include "xmodel.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// the DLL's own CRT rand (srand by G_InitGame): MSVC's
static unsigned g_holdrand = 1;
void G_SRand(unsigned seed) { g_holdrand = seed; }
int G_Rand(void)
{
	g_holdrand = g_holdrand * 214013u + 2531011u;
	return (int)(g_holdrand >> 16 & 0x7fff);
}

// -- configstring indexes (G_FindConfigstringIndex, inlined per kind in the DLL): 1 up, the name
// compared case-insensitively; a new one only while the level initializes (where errname says so)

static int find_index(const char *name, int start, int max, int create, const char *errname)
{
	if (!name || !*name)
		return 0;
	int i = 1;
	for (; i < max; i++) {
		const char *s = SV_GetConfigstringConst(start + i);
		if (!*s)
			break;
		if (!Q_stricmp(s, name))
			return i;
	}
	if (!create) {
		Scr_Error("%s \"%s\" not precached", errname, name);
		return 0;
	}
	if (i == max)
		G_Error("G_FindConfigstringIndex: overflow");
	SV_SetConfigstring(start + i, name);
	return i;
}

int G_FindConfigstringIndex(const char *name, int start, int max, int create, const char *errname)
{
	return find_index(name, start, max, create, errname);
}

int G_LocalizedStringIndex(const char *s) { return find_index(s, CS_LOCALIZED, 256, level.initializing, "localized string"); }
int G_ShaderIndex(const char *s) { return find_index(s, CS_SHADERS, 128, level.initializing, "shader"); }
int G_TagIndex(const char *s) { return find_index(s, CS_TAGS, 32, 1, NULL); }
int G_EffectIndex(const char *s) { return find_index(s, CS_EFFECT_NAMES, 64, level.initializing, "effect"); }
int G_ShellShockIndex(const char *s) { return find_index(s, CS_SHELLSHOCKS, 16, 1, NULL); }
int G_SoundAliasIndex(const char *s) { return find_index(s, CS_SOUNDALIASES, 256, 1, NULL) & 0xff; }

// 0x20031000: a hint string's index in 1212..1243, added at the first empty slot; -1 when all 32 are taken
int G_HintStringIndex(const char *s)
{
	char buf[1024];
	for (int i = 0; i < 32; i++) {
		SV_GetConfigstring(CS_HINTSTRINGS + i, buf, sizeof buf);
		if (!buf[0])
			SV_SetConfigstring(CS_HINTSTRINGS + i, s);
		if (!buf[0] || !strcmp(s, buf))
			return i;
	}
	return -1;
}

// models (0x2003a9e0): loaded on first use; after the level's init only precached ones
static const struct xmodel_s *g_models[256];

int G_ModelIndex(const char *name)
{
	if (!*name)
		return 0;
	int i = 1;
	for (; i < 256; i++) {
		const char *s = SV_GetConfigstringConst(CS_MODELS + i);
		if (!*s)
			break;
		if (!Q_stricmp(s, name))
			return i;
	}
	if (!level.initializing)
		Scr_Error("model '%s' not precached", name);
	if (i == 256)
		G_Error("G_ModelIndex: overflow");
	g_models[i] = SV_XModelGet(name);
	SV_SetConfigstring(CS_MODELS + i, name);
	return i;
}

const char *G_ModelName(int index) { return SV_GetConfigstringConst(CS_MODELS + index); }

// -- the entity's server DObj: its model and the attached ones (G_DObjUpdate 0x2003aca0)

static void G_UpdateTagInfoOfChildren(gentity_t *parent, int bones);

void G_DObjUpdate(gentity_t *ent)
{
	if (ent->client)
		return;
	SV_DObjFree(ent->s.number);
	int model = ent->model;
	if (!model) {
		G_UpdateTagInfoOfChildren(ent, 0);
		return;
	}
	unsigned notify = Scr_GetEntityId(ent->s.number, 0);
	sv_dobj_model_t models[1 + MAX_ATTACHED];
	int n = 0;
	models[n++] = (sv_dobj_model_t){g_models[model], NULL, (int16_t)-model};
	if (ent->s.etype == ET_GENERAL || ent->s.etype == ET_SCRIPTMOVER || ent->s.etype == ET_TURRET)
		ent->s.index = model;
	for (int i = 0; i < MAX_ATTACHED; i++)
		if (ent->attach_model_index[i])
			models[n++] = (sv_dobj_model_t){g_models[ent->attach_model_index[i]], SL_ConvertToString(ent->attach_tag_name[i]),
							(int16_t)-ent->attach_model_index[i]};
	SV_DObjCreate(models, n, NULL, ent->s.number, (uint16_t)notify);
	G_UpdateTagInfoOfChildren(ent, 1);
}

// G_EntAttach 0x2003ade0: the first free of 6 slots
int G_EntAttach(gentity_t *ent, const char *model, const char *tag)
{
	for (int i = 0; i < MAX_ATTACHED; i++) {
		if (ent->attach_model_index[i])
			continue;
		ent->attach_model_index[i] = (uint8_t)G_ModelIndex(model);
		ent->attach_tag_name[i] = SL_GetLowercaseString(tag, 0);
		G_DObjUpdate(ent);
		return 1;
	}
	return 0;
}

// G_EntDetach 0x2003ae40: the model at that tag; the slots after it move down
int G_EntDetach(gentity_t *ent, const char *model, const char *tag)
{
	uint16_t name = SL_FindLowercaseString(tag);
	if (!name)
		return 0;
	for (int i = 0; i < MAX_ATTACHED; i++) {
		if (ent->attach_tag_name[i] != name || Q_stricmp(G_ModelName(ent->attach_model_index[i]), model))
			continue;
		ent->attach_model_index[i] = 0;
		Scr_SetString(&ent->attach_tag_name[i], 0);
		for (; i < MAX_ATTACHED - 1; i++) {
			ent->attach_model_index[i] = ent->attach_model_index[i + 1];
			ent->attach_tag_name[i] = ent->attach_tag_name[i + 1];
		}
		ent->attach_model_index[i] = 0;
		ent->attach_tag_name[i] = 0;
		G_DObjUpdate(ent);
		return 1;
	}
	return 0;
}

void G_EntDetachAll(gentity_t *ent)
{
	for (int i = 0; i < MAX_ATTACHED; i++) {
		ent->attach_model_index[i] = 0;
		Scr_SetString(&ent->attach_tag_name[i], 0);
	}
	G_DObjUpdate(ent);
}

// -- links to a parent's tag (linkto): tag_info_t in our memory (the DLL: MT_Alloc 0x70)

// G_EntUnlink 0x2003b0d0: the entity stays where it is now, out of its parent's child list
void G_EntUnlink(gentity_t *ent)
{
	tag_info_t *ti = ent->tag_info;
	if (!ti)
		return;
	G_SetOrigin(ent, ent->r.current_origin);
	G_SetAngle(ent, ent->r.current_angles);
	gentity_t **p = &ti->parent->first_child;
	while (*p != ent)
		p = &(*p)->tag_info->next;
	*p = ti->next;
	ent->tag_info = NULL;
	Scr_SetString(&ti->name, 0);
	free(ti);
}

// 0x2003b250: the children's tag indexes again after the parent's DObj changed (bones 0: no DObj)
static void G_UpdateTagInfoOfChildren(gentity_t *parent, int bones)
{
	for (gentity_t *e = parent->first_child; e;) {
		tag_info_t *ti = e->tag_info;
		gentity_t *next = ti->next;
		if (!ti->name)
			ti->index = -1;
		else if (!bones || (ti->index = SV_DObjGetBoneIndex(ti->parent->s.number, SL_ConvertToString(ti->name))) < 0)
			G_EntUnlink(e);
		e = next;
	}
}

// G_DObjCalcPose 0x2003b960: the full skeleton, the controller between anim and skeleton
void G_DObjCalcPose(gentity_t *ent)
{
	uint32_t bits[4] = {~0u, ~0u, ~0u, ~0u};
	if (SV_DObjCreateSkelForBones(ent->s.number, bits))
		return;
	SV_DObjCalcAnim(ent->s.number, bits);
	if (ent->controller)
		ent->controller(ent, bits);
	SV_DObjCalcSkel(ent->s.number, bits);
}

// G_DObjCalcBone 0x2003b9d0: the bone and its parents, unless this frame's skeleton has it
static void G_DObjCalcBone(gentity_t *ent, int bone)
{
	uint32_t bits[4];
	if (SV_DObjCreateSkelForBone(ent->s.number, bone))
		return;
	SV_DObjGetHierarchyBits(ent->s.number, bone, bits);
	SV_DObjCalcAnim(ent->s.number, bits);
	if (ent->controller)
		ent->controller(ent, bits);
	SV_DObjCalcSkel(ent->s.number, bits);
}

// MatrixMultiply43 0x200149e0: out = b * a (rows of 3, the 4th the origin), the DLL's sum orders
void MatrixMultiply43(const float b[4][3], const float a[4][3], float out[4][3])
{
	const float *B = b[0], *A = a[0];
	float *o = out[0];
#define P(i, j) ((double)B[i] * A[j])
	o[0] = (float)((P(0, 0) + P(1, 3)) + P(2, 6));
	o[3] = (float)((P(4, 3) + P(3, 0)) + P(5, 6));
	o[6] = (float)((P(7, 3) + P(6, 0)) + P(8, 6));
	o[1] = (float)((P(1, 4) + P(2, 7)) + P(0, 1));
	o[4] = (float)((P(5, 7) + P(4, 4)) + P(3, 1));
	o[7] = (float)((P(8, 7) + P(7, 4)) + P(6, 1));
	o[2] = (float)((P(0, 2) + P(1, 5)) + P(2, 8));
	o[5] = (float)((P(5, 8) + P(4, 5)) + P(3, 2));
	o[8] = (float)((P(8, 8) + P(7, 5)) + P(6, 2));
	o[9] = (float)(((P(10, 3) + P(9, 0)) + P(11, 6)) + A[9]);
	o[10] = (float)(((P(11, 7) + P(10, 4)) + P(9, 1)) + A[10]);
	o[11] = (float)(((P(11, 8) + P(10, 5)) + P(9, 2)) + A[11]);
#undef P
}

// MatrixTransformVector43 0x200155f0
void MatrixTransformVector43(const float in[3], const float m[4][3], float out[3])
{
	const float *M = m[0];
	out[0] = (float)((((double)M[3] * in[1] + (double)M[6] * in[2]) + (double)in[0] * M[0]) + M[9]);
	out[1] = (float)((((double)M[1] * in[0] + (double)M[4] * in[1]) + (double)M[7] * in[2]) + M[10]);
	out[2] = (float)((((double)M[2] * in[0] + (double)M[5] * in[1]) + (double)M[8] * in[2]) + M[11]);
}

// MatrixMultiply 0x20014b10: a bone's 4x4 (rows of 4) times a 4x3 axis, the DLL's sum orders
static void MatrixMultiply44_43(const float *c, const float a[4][3], float out[4][3])
{
	const float *A = a[0];
	float *o = out[0];
#define P(i, j) ((double)c[i] * A[j])
	o[0] = (float)((P(0, 0) + P(1, 3)) + P(2, 6));
	o[3] = (float)((P(5, 3) + P(4, 0)) + P(6, 6));
	o[6] = (float)((P(9, 3) + P(8, 0)) + P(10, 6));
	o[1] = (float)((P(1, 4) + P(2, 7)) + P(0, 1));
	o[4] = (float)((P(6, 7) + P(5, 4)) + P(4, 1));
	o[7] = (float)((P(10, 7) + P(9, 4)) + P(8, 1));
	o[2] = (float)((P(0, 2) + P(1, 5)) + P(2, 8));
	o[5] = (float)((P(6, 8) + P(5, 5)) + P(4, 2));
	o[8] = (float)((P(10, 8) + P(9, 5)) + P(8, 2));
	o[9] = (float)(((P(13, 3) + P(12, 0)) + P(14, 6)) + A[9]);
	o[10] = (float)(((P(14, 7) + P(13, 4)) + P(12, 1)) + A[10]);
	o[11] = (float)(((P(14, 8) + P(13, 5)) + P(12, 2)) + A[11]);
#undef P
}

// MatrixInverse43 0x20014ee0: of an orthonormal axis: the transpose, the origin turned back
static void MatrixInverse43(const float in[4][3], float out[4][3])
{
	const float *I = in[0];
	float *o = out[0];
	o[0] = I[0], o[1] = I[3], o[2] = I[6];
	o[3] = I[1], o[4] = I[4], o[5] = I[7];
	o[6] = I[2], o[7] = I[5], o[8] = I[8];
	float t0 = 0 - I[9], t1 = 0 - I[10], t2 = 0 - I[11];
	o[9] = (float)(((double)t1 * o[3] + (double)t2 * o[6]) + (double)t0 * o[0]);
	o[10] = (float)(((double)t1 * o[4] + (double)t2 * o[7]) + (double)t0 * o[1]);
	o[11] = (float)(((double)t2 * o[8] + (double)t0 * o[2]) + (double)t1 * o[5]);
}

// G_CalcTagParentAxis 0x2003b2c0: the parent's tag (or origin) in the world
static void G_CalcTagParentAxis(gentity_t *ent, float out[4][3])
{
	tag_info_t *ti = ent->tag_info;
	gentity_t *parent = ti->parent;
	if (ti->index < 0) {
		AnglesToAxis(parent->r.current_angles, out);
		VectorCopy(parent->r.current_origin, out[3]);
		return;
	}
	float a[4][3];
	AnglesToAxis(parent->r.current_angles, a);
	VectorCopy(parent->r.current_origin, a[3]);
	G_DObjCalcBone(parent, ti->index);
	MatrixMultiply44_43(SV_DObjGetMatrixArray(parent->s.number) + ti->index * 16, a, out);
}

// G_CalcTagParentRelAxis 0x2003b400 (its rotation-only mode has no caller): where the entity is
// now, in the tag's frame
static void G_CalcTagParentRelAxis(gentity_t *ent)
{
	float p[4][3], e[4][3], inv[4][3];
	G_CalcTagParentAxis(ent, p);
	AnglesToAxis(ent->r.current_angles, e);
	MatrixInverse43(p, inv);
	VectorCopy(ent->r.current_origin, e[3]);
	MatrixMultiply43(e, inv, ent->tag_info->axis);
}

// 0x2003af50: into the parent's child list (unlinked first); fails without the tag or on a cycle
static int G_EntLinkToInternal(gentity_t *ent, gentity_t *parent, const char *tag)
{
	G_EntUnlink(ent);
	int index = -1;
	if (*tag) {
		if (!SV_DObjExists(parent->s.number))
			return 0;
		if ((index = SV_DObjGetBoneIndex(parent->s.number, tag)) < 0)
			return 0;
	}
	for (gentity_t *p = parent;; p = p->tag_info->parent) {
		if (p == ent)
			return 0;
		if (!p->tag_info)
			break;
	}
	tag_info_t *ti = calloc(1, sizeof *ti); // the DLL's MT_Alloc'd 0x70 bytes, the axes cleared
	ti->parent = parent;
	ti->name = *tag ? SL_GetString(tag, 0) : 0;
	ti->index = index;
	ti->next = parent->first_child;
	parent->first_child = ent;
	ent->tag_info = ti;
	return 1;
}

// G_EntLinkTo 0x2003b030: kept where it is relative to the tag
int G_EntLinkTo(gentity_t *ent, gentity_t *parent, const char *tag)
{
	if (!G_EntLinkToInternal(ent, parent, tag))
		return 0;
	G_CalcTagParentRelAxis(ent);
	return 1;
}

// G_EntLinkToWithOffset 0x2003b050: at offset/angles in the tag's frame
int G_EntLinkToWithOffset(gentity_t *ent, gentity_t *parent, const char *tag, const float offset[3], const float angles[3])
{
	if (!G_EntLinkToInternal(ent, parent, tag))
		return 0;
	tag_info_t *ti = ent->tag_info;
	AnglesToAxis(angles, ti->axis);
	VectorCopy(offset, ti->axis[3]);
	return 1;
}

// a linked entity's trajectories: where it is, interpolated by the clients
static void link_trajectories(gentity_t *ent)
{
	ent->s.pos = (trajectory_t){TR_INTERPOLATE, 0, 0, {0}, {0}};
	VectorCopy(ent->r.current_origin, ent->s.pos.base);
	ent->s.apos = (trajectory_t){TR_INTERPOLATE, 0, 0, {0}, {0}};
	VectorCopy(ent->r.current_angles, ent->s.apos.base);
	SV_LinkEntity((sv_gentity_t *)ent);
}

// G_GeneralLink 0x2003b610: the entity follows its parent's tag
void G_GeneralLink(gentity_t *ent)
{
	float p[4][3], m[4][3];
	G_CalcTagParentAxis(ent, p);
	MatrixMultiply43(ent->tag_info->axis, p, m);
	VectorCopy(m[3], ent->r.current_origin);
	G_AxisToAngles(m, ent->r.current_angles);
	link_trajectories(ent);
}

// Think_GeneralLink 0x2003b710: linked plain entities and triggers, every 50 ms
void Think_GeneralLink(gentity_t *ent)
{
	ent->nextthink = level.time + 50;
	if (ent->tag_info)
		G_GeneralLink(ent);
}

// G_RunClient's linked half (0x20018200): a player only moves with the tag, his angles stay his
void G_LinkedPlayerFollow(gentity_t *ent)
{
	float p[4][3];
	G_CalcTagParentAxis(ent, p);
	MatrixTransformVector43(ent->tag_info->axis[3], p, ent->r.current_origin);
	link_trajectories(ent);
}

// G_DObjGetWorldTagMatrix 0x2003ba80, its origin row only: the bone's matrix (64 bytes) times the
// entity's axis (forward, left, up, origin), the x87 sums in the DLL's order
// G_DObjGetLocalTagMatrix 0x2003ba40
const float *G_DObjGetLocalTagMatrix(gentity_t *ent, const char *tag)
{
	int bone = SV_DObjGetBoneIndex(ent->s.number, tag);
	if (bone < 0)
		return NULL;
	G_DObjCalcBone(ent, bone);
	const float *m = SV_DObjGetMatrixArray(ent->s.number);
	return m ? m + bone * 16 : NULL;
}

int G_DObjGetWorldTagPos(gentity_t *ent, const char *tag, float pos[3])
{
	int bone = SV_DObjGetBoneIndex(ent->s.number, tag);
	if (bone < 0)
		return 0;
	G_DObjCalcBone(ent, bone);
	const float *m = SV_DObjGetMatrixArray(ent->s.number);
	if (!m)
		return 0;
	m += bone * 16;
	float a[4][3], right[3];
	BG_AngleVectors(ent->r.current_angles, a[0], right, a[2]);
	a[1][0] = 0 - right[0], a[1][1] = 0 - right[1], a[1][2] = 0 - right[2];
	VectorCopy(ent->r.current_origin, a[3]);
	double x = m[12], y = m[13], z = m[14];
	pos[0] = (float)(((x * a[0][0] + a[2][0] * z) + y * a[1][0]) + a[3][0]);
	pos[1] = (float)(((a[2][1] * z + a[1][1] * y) + a[0][1] * x) + a[3][1]);
	pos[2] = (float)(((x * a[0][2] + z * a[2][2]) + y * a[1][2]) + a[3][2]);
	return 1;
}

// 0x2003d060: the eye (origin + view height, leaned), truncated to whole units
void G_GetPlayerViewOrigin(const gentity_t *ent, float origin[3])
{
	const playerstate_t *ps = &ent->client->ps.ps;
	VectorCopy(ent->r.current_origin, origin);
	origin[2] += ps->view_height_current;
	BG_AddLeanToPosition(origin, ps->viewangles[1], ps->leanf, 16, 20);
	for (int i = 0; i < 3; i++)
		origin[i] = (float)(int)origin[i];
}

// 0x2003d0f0: the aim's axis (the fire angles, the view's roll) and the eye
void G_GetPlayerViewDirection(const gentity_t *ent, float forward[3], float right[3], float up[3], float origin[3])
{
	const gclient_t *c = ent->client;
	float angles[3] = {c->fire_angles[0], c->fire_angles[1], c->ps.ps.viewangles[2]};
	BG_AngleVectors(angles, forward, right, up);
	G_GetPlayerViewOrigin(ent, origin);
}

void G_SafeDObjFree(gentity_t *ent) { SV_DObjFree(ent->s.number); }

// -- spawning and freeing

void G_LocateGameData(void)
{
	sv.gentities = g_entities;
	sv.num_entities = level.num_entities;
	sv.gentity_size = sizeof(gentity_t);
	sv.gclients = g_clients;
	sv.gclient_size = sizeof(gclient_t);
	CM_SetEntities((char *)g_entities + offsetof(gentity_t, r.contents), sizeof(gentity_t));
}

// G_InitGentity 0x2003bea0
void G_InitGentity(gentity_t *e)
{
	e->inuse = 1;
	Scr_SetString(&e->classname, scr_const.noclass);
	e->s.number = (int)(e - g_entities);
	e->r.owner_num = ENTITYNUM_NONE;
	e->event_time = 0;
	e->free_after_event = 0;
}

// G_Spawn 0x2003bf00: the free list first (entities freed by G_FreeEntity, oldest first), else a new number
gentity_t *G_Spawn(void)
{
	gentity_t *e = level.first_free;
	if (e) {
		level.first_free = e->next_free;
		if (!level.first_free)
			level.last_free = NULL;
		e->next_free = NULL;
	} else {
		if (level.num_entities == ENTITYNUM_WORLD) {
			for (int i = 0; i < level.num_entities; i++)
				G_Printf("%4i: '%s', origin: %f %f %f\n", i,
					 g_entities[i].classname ? SL_ConvertToString(g_entities[i].classname) : "",
					 g_entities[i].r.current_origin[0], g_entities[i].r.current_origin[1],
					 g_entities[i].r.current_origin[2]);
			G_Error("G_Spawn: no free entities");
		}
		e = &g_entities[level.num_entities++];
		G_LocateGameData();
	}
	G_InitGentity(e);
	return e;
}

// G_SpawnPlayerClone 0x2003c040: the 8 body-queue slots in turn; the teleport bit flips
gentity_t *G_SpawnPlayerClone(void)
{
	gentity_t *e = &g_entities[MAX_CLIENTS + level.current_player_clone];
	level.current_player_clone = (level.current_player_clone + 1) % BODY_QUEUE_SIZE;
	int flags = e->s.eflags;
	if (e->inuse)
		G_FreeEntity(e);
	G_InitGentity(e);
	e->s.eflags = ~flags & EF_TELEPORT_BIT;
	return e;
}

// G_FreeEntityRefs 0x2003c090: nothing points at the entity any more
static void G_FreeEntityRefs(gentity_t *ent)
{
	for (int i = 0; i < level.num_entities; i++) {
		gentity_t *e = &g_entities[i];
		if (!e->inuse)
			continue;
		if (e->parent == ent)
			e->parent = NULL;
		if (e->r.owner_num == ent->s.number) {
			e->r.owner_num = ENTITYNUM_NONE;
			if (e->s.etype == ET_TURRET)
				e->active = 0;
		}
		if (e->s.ground_entity_num == ent->s.number)
			e->s.ground_entity_num = ENTITYNUM_NONE;
	}
	for (int i = 0; i < MAX_CLIENTS; i++)
		if (g_entities[i].inuse && g_entities[i].client->lookat_ent == ent)
			g_entities[i].client->lookat_ent = NULL;
}

// G_FreeEntity 0x2003c1e0: the spawn count survives (notify watches check it); numbers past the
// clients and the body queue go to the free list's end
void G_FreeEntity(gentity_t *ent)
{
	G_EntUnlink(ent);
	while (ent->first_child)
		G_EntUnlink(ent->first_child);
	SV_UnlinkEntity((sv_gentity_t *)ent);
	SV_DObjFree(ent->s.number);
	G_FreeEntityRefs(ent);
	if (ent->turret) {
		if (g_entities[ent->r.owner_num].client)
			G_ClientStopUsingTurret(ent);
		ent->active = 0;
		ent->turret->inuse = 0;
		ent->turret = NULL;
	}
	Scr_FreeEntityConstStrings(ent);
	Scr_FreeEntityNum(ent->s.number, 0);
	int spawn_count = ent->spawn_count;
	memset(ent, 0, sizeof *ent);
	if (ent - g_entities >= MAX_CLIENTS + BODY_QUEUE_SIZE) {
		if (level.last_free)
			level.last_free->next_free = ent;
		else
			level.first_free = ent;
		level.last_free = ent;
		ent->next_free = NULL;
	}
	ent->spawn_count = spawn_count + 1;
}

// G_TempEntity 0x2003c300: an event entity at the origin truncated to integers, freed after the event
gentity_t *G_TempEntity(const float origin[3], int event)
{
	gentity_t *e = G_Spawn();
	e->s.etype = ET_EVENTS + event;
	Scr_SetString(&e->classname, scr_const.tempEntity);
	e->event_time = level.time;
	e->r.event_time = level.time;
	e->free_after_event = 1;
	float snapped[3] = {(float)(int)origin[0], (float)(int)origin[1], (float)(int)origin[2]};
	G_SetOrigin(e, snapped);
	SV_LinkEntity((sv_gentity_t *)e);
	return e;
}

// G_AddPredictableEvent 0x2003c4c0: a client's own (event and parm as bytes)
void G_AddPredictableEvent(gentity_t *ent, int event, int parm)
{
	if (!ent->client || !event)
		return;
	playerstate_t *ps = &ent->client->ps.ps;
	ps->events[ps->event_sequence & 3] = event & 0xff;
	ps->event_parms[ps->event_sequence & 3] = parm & 0xff;
	ps->event_sequence++;
}

// G_AddEvent 0x2003c500
void G_AddEvent(gentity_t *ent, int event, int parm)
{
	if (ent->client) {
		playerstate_t *ps = &ent->client->ps.ps;
		ps->events[ps->event_sequence & 3] = event;
		ps->event_parms[ps->event_sequence & 3] = parm;
		ps->event_sequence++;
	} else {
		ent->s.events[ent->s.event_sequence & 3] = event;
		ent->s.event_parms[ent->s.event_sequence & 3] = parm;
		ent->s.event_sequence++;
	}
	ent->event_time = level.time;
	ent->r.event_time = level.time;
}

// G_SetOrigin 0x2003c610 / G_SetAngle 0x2003c650: stationary there
void G_SetOrigin(gentity_t *ent, const float origin[3])
{
	VectorCopy(origin, ent->s.pos.base);
	ent->s.pos.type = TR_STATIONARY;
	ent->s.pos.time = ent->s.pos.duration = 0;
	VectorClear(ent->s.pos.delta);
	VectorCopy(origin, ent->r.current_origin);
}

void G_SetAngle(gentity_t *ent, const float angles[3])
{
	VectorCopy(angles, ent->s.apos.base);
	ent->s.apos.type = TR_STATIONARY;
	ent->s.apos.time = ent->s.apos.duration = 0;
	VectorClear(ent->s.apos.delta);
	VectorCopy(angles, ent->r.current_angles);
}

void G_AngleVectorsForward(const float angles[3], float forward[3]) { BG_AngleVectors(angles, forward, NULL, NULL); }

// vectoangles 0x20014110: the double atan2s scaled by the float pi; the pitch's horizontal length
// rounded to a float first
void G_VecToAngles(const float v[3], float angles[3])
{
	float yaw, pitch;
	if (v[1] == 0 && v[0] == 0) {
		yaw = 0;
		pitch = v[2] > 0 ? 270 : 90;
	} else {
		const double pi = (double)(float)M_PI;
		yaw = (float)(atan2(v[1], v[0]) * 180.0 / pi);
		if (yaw < 0)
			yaw += 360;
		float forward = (float)sqrt((double)v[0] * v[0] + (double)v[1] * v[1]);
		pitch = (float)(atan2(v[2], forward) * -180.0 / pi);
		if (pitch < 0)
			pitch += 360;
	}
	angles[0] = pitch, angles[1] = yaw, angles[2] = 0;
}

// G_SetMovedir 0x2003bd60: the editor's angles as a direction (-1 0 0 up, -2 0 0 down), then cleared
void G_SetMovedir(float angles[3], float movedir[3])
{
	static const float up[3] = {0, -1, 0}, down[3] = {0, -2, 0}, dir_up[3] = {0, 0, 1}, dir_down[3] = {0, 0, -1};
	if (VectorCompare(angles, up))
		VectorCopy(dir_up, movedir);
	else if (VectorCompare(angles, down))
		VectorCopy(dir_down, movedir);
	else
		G_AngleVectorsForward(angles, movedir);
	VectorClear(angles);
}

// the first entity after `from` whose string field at `offset` is `match` (G_Find)
gentity_t *G_Find(gentity_t *from, size_t offset, uint16_t match)
{
	for (gentity_t *e = from ? from + 1 : g_entities; e < g_entities + level.num_entities; e++)
		if (e->inuse && *(uint16_t *)((char *)e + offset) == match)
			return e;
	return NULL;
}

// vtos 0x2003bcc0: "(x y z)" truncated, 8 buffers in turn
const char *vtos(const float v[3])
{
	static char bufs[8][32];
	static int index;
	char *s = bufs[index];
	index = (index + 1) & 7;
	snprintf(s, 32, "(%i %i %i)", (int)v[0], (int)v[1], (int)v[2]);
	return s;
}

// -- player bone controllers (0x2003b790): the angles' quaternion (yaw * pitch * roll, half angles
// through fsincos) and the translation into the DObj's rot/trans array

static void quat_mul(const float a[4], const float b[4], float out[4]) // 0x200157f0, x87 sums then stored
{
	double a0 = a[0], a1 = a[1], a2 = a[2], a3 = a[3], b0 = b[0], b1 = b[1], b2 = b[2], b3 = b[3];
	out[0] = (float)(a3 * b0 + a1 * b2 + b3 * a0 - a2 * b1);
	out[1] = (float)(a3 * b1 - a0 * b2 + a2 * b0 + b3 * a1);
	out[2] = (float)(b1 * a0 + a3 * b2 - b0 * a1 + b3 * a2);
	out[3] = (float)(a3 * b3 - b0 * a0 - b1 * a1 - a2 * b2);
}

void G_DObjSetRotTrans(int entnum, int bone, const float angles[3], const float trans[3])
{
	float *rt = (float *)SV_DObjGetRotTransArray(entnum) + bone * 8;
	float h[3];
	for (int i = 0; i < 3; i++)
		h[i] = angles[i] * 0.0087266462f; // DEG2RAD / 2
	float yaw[4] = {0, 0, (float)sin(h[1]), (float)cos(h[1])}, pitch[4] = {0, (float)sin(h[0]), 0, (float)cos(h[0])},
	      roll[4] = {(float)sin(h[2]), 0, 0, (float)cos(h[2])}, t[4];
	quat_mul(yaw, pitch, t);
	quat_mul(t, roll, rt);
	rt[4] = 0;
	rt[5] = trans[0], rt[6] = trans[1], rt[7] = trans[2];
}

// -- anim script sounds: the alias names a script command plays (BG_ParseCommands keeps the
// alias as Com_SoundAliasString gives it; stock playeranim.script has none)
static char *anim_sounds[64];
static int num_anim_sounds;

int G_AnimSoundName(const char *alias)
{
	for (int i = 0; i < num_anim_sounds; i++)
		if (!strcmp(anim_sounds[i], alias))
			return i + 1;
	if (num_anim_sounds == 64)
		G_Error("too many player animation sounds");
	anim_sounds[num_anim_sounds++] = CopyString(alias);
	return num_anim_sounds;
}

void G_AnimScriptSound(int client, int sound)
{
	int index = G_SoundAliasIndex(anim_sounds[sound - 1]);
	if (index)
		G_AddEvent(&g_entities[client], EV_SOUND_ALIAS, index);
}

// -- axes (0x200162e0, 0x200146b0, 0x20016380): x87 sums in the DLL's order, each element stored

// AnglesToAxis 0x200162e0: forward, left (the right negated), up
void AnglesToAxis(const float angles[3], float axis[3][3])
{
	float right[3];
	BG_AngleVectors(angles, axis[0], right, axis[2]);
	axis[1][0] = 0 - right[0], axis[1][1] = 0 - right[1], axis[1][2] = 0 - right[2];
}

// MatrixMultiply 0x200146b0: out = a x b; each element's three products summed as the DLL does
void G_MatrixMultiply(const float a[3][3], const float b[3][3], float out[3][3])
{
	const float *A = &a[0][0], *B = &b[0][0];
	float *o = &out[0][0];
#define K(i, k, j) ((double)A[(i) * 3 + (k)] * B[(k) * 3 + (j)])
	o[0] = (float)(K(0, 0, 0) + K(0, 1, 0) + K(0, 2, 0));
	o[1] = (float)(K(0, 1, 1) + K(0, 2, 1) + K(0, 0, 1));
	o[2] = (float)(K(0, 1, 2) + K(0, 2, 2) + K(0, 0, 2));
	o[3] = (float)(K(1, 1, 0) + K(1, 0, 0) + K(1, 2, 0));
	o[4] = (float)(K(1, 2, 1) + K(1, 1, 1) + K(1, 0, 1));
	o[5] = (float)(K(1, 2, 2) + K(1, 1, 2) + K(1, 0, 2));
	o[6] = (float)(K(2, 0, 0) + K(2, 2, 0) + K(2, 1, 0));
	o[7] = (float)(K(2, 2, 1) + K(2, 1, 1) + K(2, 0, 1));
	o[8] = (float)(K(2, 2, 2) + K(2, 1, 2) + K(2, 0, 2));
#undef K
}

// 0x20014070: the pitch of v, down positive (x -180 / pi), in degrees (a float)
static float vectosignedpitch(const float v[3])
{
	if (v[1] == 0 && v[0] == 0)
		return v[2] > 0 ? -90.0f : 90.0f;
	float f = (float)sqrt((double)v[0] * v[0] + (double)v[1] * v[1]);
	return (float)(atan2(v[2], f) * -180.0 / (double)(float)M_PI);
}

// AxisToAngles 0x20016380: yaw and pitch from the forward axis, roll from the left axis turned back
void G_AxisToAngles(const float axis[3][3], float angles[3])
{
	const double pi = (double)(float)M_PI;
	G_VecToAngles(axis[0], angles);
	float r = (float)(-(double)angles[1] * pi / 180.0f);
	float c = (float)cos(r), s = (float)sin(r);
	float x = axis[1][0], y = axis[1][1], z = axis[1][2];
	float tx = (float)((double)c * x - (double)s * y);
	float ty = (float)((double)c * y + (double)s * x);
	r = (float)(-(double)angles[0] * pi / 180.0f);
	c = (float)cos(r), s = (float)sin(r);
	float v[3] = {(float)((double)tx * c + (double)s * z), ty, (float)((double)c * z - (double)tx * s)};
	float roll = vectosignedpitch(v);
	if (ty < 0)
		angles[2] = (roll >= 0 ? -180.0f : 180.0f) + roll;
	else
		angles[2] = -roll;
}

// g_dumpAnims: an entity's animation tree printed every frame (0x20026900: syscall 119)
void G_DObjDumpAnims(gentity_t *ent) { SV_DObjDisplayAnim(ent->s.number); }
