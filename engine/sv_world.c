// libcod1 engine: the server's entity world (sv_world_mp.c in the Mac 1.3 dump; CoDMP.exe 1.1
// SV_LinkEntity 0x45ece0, SV_UnlinkEntity 0x45ec40, SV_SetBrushModel 0x455990). The sector tree
// itself is the collision model's (cm_world.c).
#include "server.h"
#include "cm.h"
#include "game_api.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

// svEntity_t past its sector link (0x16539b8 + n * 0x17c in the original)
typedef struct {
	int num_clusters, clusters[16], last_cluster, area, area2;
} sv_entity_t;

static sv_entity_t sv_ents[MAX_GENTITIES];

void SV_ClearWorld(void)
{
	memset(sv_ents, 0, sizeof sv_ents);
	CM_ClearWorld();
	CM_LoadStaticModels();
	if (getenv("LIBCOD1_DUMPWORLD")) // tests/world_check.sh
		CM_DumpWorld(getenv("LIBCOD1_DUMPWORLD"));
}

static int sv_entity_num(const sv_gentity_t *ent) // SV_SvEntityForGentity
{
	if (!ent || ent->number < 0 || ent->number >= MAX_GENTITIES)
		Com_Error("SV_SvEntityForGentity: bad gEnt");
	return ent->number;
}

void SV_UnlinkEntity(sv_gentity_t *ent)
{
	int n = sv_entity_num(ent);
	ent->linked = 0;
	CM_UnlinkEntity(CM_EntityLink(n));
}

// angles within 0.001 of a whole degree become it (0x45ec80): x87 rounding, 2^-30 added
static void snap_angles(float a[3])
{
	for (int i = 0; i < 3; i++) {
		double r = nearbyint((double)a[i] + 9.313225746154785e-10);
		double d = r - a[i];
		if (d * d < (double)1.0000001e-06f)
			a[i] = (float)r;
	}
}

// RadiusFromBounds 0x430450: per axis the larger of |mins|, |maxs|; z, y, x squared summed at 53 bits
static float radius_from_bounds(const float mins[3], const float maxs[3])
{
	float c[3];
	for (int i = 0; i < 3; i++) {
		float a = fabsf(mins[i]), b = fabsf(maxs[i]);
		c[i] = a > b ? a : b;
	}
	return (float)sqrt((double)c[2] * c[2] + (double)c[1] * c[1] + (double)c[0] * c[0]);
}

static int clamp_byte(int v)
{
	return v < 1 ? 1 : v > 255 ? 255 : v;
}

// SV_LinkEntity 0x45ece0
void SV_LinkEntity(sv_gentity_t *ent)
{
	int n = sv_entity_num(ent);
	sv_entity_t *sve = &sv_ents[n];
	if (ent->bmodel)
		ent->solid = 0xffffff; // SOLID_BMODEL
	else if (ent->contents & 0x2000001) // the box packed for the client's prediction
		ent->solid = clamp_byte((int)(ent->maxs[2] + 32)) << 16 | clamp_byte((int)-ent->mins[2]) << 8 |
			     clamp_byte((int)ent->maxs[0]);
	else
		ent->solid = 0;
	float *o = ent->current_origin, *a = ent->current_angles;
	snap_angles(a);
	if (ent->bmodel && (a[0] != 0 || a[1] != 0 || a[2] != 0)) { // rotated: its radius around the origin
		float r = radius_from_bounds(ent->mins, ent->maxs);
		for (int i = 0; i < 3; i++)
			ent->absmin[i] = o[i] - r, ent->absmax[i] = r + o[i];
	} else
		for (int i = 0; i < 3; i++)
			ent->absmin[i] = ent->mins[i] + o[i], ent->absmax[i] = ent->maxs[i] + o[i];
	for (int i = 0; i < 3; i++) // touching a box counts as inside it
		ent->absmin[i] -= 1, ent->absmax[i] += 1;
	sve->num_clusters = sve->last_cluster = 0;
	sve->area = sve->area2 = -1;
	int leafs[128], last;
	int num = CM_BoxLeafnums(ent->absmin, ent->absmax, leafs, 128, &last);
	cm_link_t *link = CM_EntityLink(n);
	if (!num) {
		CM_UnlinkEntity(link);
		return;
	}
	for (int i = 0; i < num; i++) {
		int area = CM_LeafArea(leafs[i]);
		if (area == -1)
			continue;
		if (sve->area != -1 && sve->area != area) {
			if (sve->area2 != -1 && sve->area2 != area && Cvar_VariableIntegerValue("developer") == 1)
				Com_Printf("Object %i touching 3 areas at %f %f %f\n", ent->number, ent->absmin[0], ent->absmin[1],
					    ent->absmin[2]);
			sve->area2 = area;
		} else
			sve->area = area;
	}
	int i = 0;
	for (; i < num; i++) {
		int c = CM_LeafCluster(leafs[i]);
		if (c != -1 && (sve->clusters[sve->num_clusters++] = c, sve->num_clusters == 16))
			break;
	}
	if (i != num)
		sve->last_cluster = CM_LeafCluster(last);
	ent->linked = 1;
	if (!ent->contents) {
		CM_UnlinkEntity(link);
		return;
	}
	float mins[2], maxs[2];
	if (ent->svflags & 6 && SV_DObjLinkBox(ent, mins, maxs))
		CM_LinkEntity(link, mins, maxs);
	else
		CM_LinkEntity(link, ent->absmin, ent->absmax);
}

// an inline model (its number in s.index) as the entity's solid box (0x455990)
void SV_SetBrushModel(sv_gentity_t *ent)
{
	if (ent->index < 0 || ent->index >= CM_NumInlineModels())
		Com_Error("CM_InlineModel: bad number");
	CM_ModelBounds(ent->index, ent->mins, ent->maxs);
	ent->bmodel = 1;
	ent->contents = -1;
	SV_LinkEntity(ent);
}

// ---- traces: the world, then the linked entities (sv_world_mp.c)

typedef struct { // moveclip_t / the point version
	float mins[3], maxs[3], outside[3], start[3], end[3];
	trace_t trace;
	int pass_entity, pass_owner, mask, capsule;
	int locational;           // players' hit boxes (0x15 in the point clip)
	const uint8_t *priority;  // per hit location class (0x16)
} moveclip_t;

static int clip_handle(const sv_gentity_t *ent) // SV_ClipHandleForEntity 0x45ebd0
{
	if (ent->bmodel) {
		if (ent->index < 0 || ent->index >= CM_NumInlineModels())
			Com_Error("CM_InlineModel: bad number");
		return ent->index;
	}
	return CM_TempBoxModel(ent->mins, ent->maxs, ent->contents, (ent->svflags & 0x200) != 0);
}

static int passes(const moveclip_t *clip, const sv_gentity_t *ent, int num)
{
	if (!(clip->mask & ent->contents))
		return 0;
	return clip->pass_entity == ENTITYNUM_NONE ||
	       (num != clip->pass_entity && ent->owner_num != clip->pass_entity && ent->owner_num != clip->pass_owner);
}

static const float vec3_zero[3] = {0, 0, 0};

// SV_ClipMoveToEntity 0x45f1e0: a closer hit takes the entity's number
static void clip_move_to_entity(void *ctx, int num)
{
	moveclip_t *clip = ctx;
	sv_gentity_t *ent = SV_GentityNum(num);
	if (!passes(clip, ent, num))
		return;
	trace_t tr;
	CM_TransformedBoxTrace(&tr, clip->start, clip->end, clip->mins, clip->maxs, clip_handle(ent), clip->mask,
			       ent->current_origin, ent->bmodel ? ent->current_angles : vec3_zero, clip->capsule);
	if (clip->trace.fraction <= tr.fraction) {
		clip->trace.allsolid |= tr.allsolid;
		clip->trace.startsolid |= tr.startsolid;
		return;
	}
	tr.allsolid |= clip->trace.allsolid;
	tr.startsolid |= clip->trace.startsolid;
	tr.entity_num = (uint16_t)ent->number;
	clip->trace = tr;
}

// 0x42f9f0: a point into the axis' frame around origin
static void to_local(const float axis[3][3], const float origin[3], const float p[3], float out[3])
{
	float d[3] = {p[0] - origin[0], p[1] - origin[1], p[2] - origin[2]};
	for (int i = 0; i < 3; i++)
		out[i] = (float)((double)d[2] * axis[i][2] + (double)d[1] * axis[i][1] + (double)d[0] * axis[i][0]);
}

// SV_PointTraceToEntity 0x45f300: a closer hit also takes the entity's contents, no material. A
// locational trace meets a player (svFlags 2 with a server model) on its bones' hit boxes: past
// a box around it the game poses it (G_DObjCalcPose) and the ray goes into its model space
static void point_to_entity(void *ctx, int num)
{
	moveclip_t *clip = ctx;
	sv_gentity_t *ent = SV_GentityNum(num);
	if (!passes(clip, ent, num))
		return;
	trace_t tr;
	if (clip->locational && SV_DObjExists(num) && ent->svflags & 6) {
		static const float lo[3] = {-64, -64, -32}, hi[3] = {64, 64, 72}; // a player's
		const float *o = ent->current_origin;
		float mins[3], maxs[3], axis[3][3], ls[3], le[3];
		if (ent->svflags & 4) { // a model with collision: its models' contents, its base model's box
			if (!SV_DObjHasContents(num, clip->mask))
				return;
			SV_DObjBounds(num, mins, maxs);
		} else
			memcpy(mins, lo, sizeof mins), memcpy(maxs, hi, sizeof maxs);
		for (int i = 0; i < 3; i++)
			mins[i] += o[i], maxs[i] += o[i];
		if (CM_RayMissesBox(clip->start, clip->end, mins, maxs, clip->trace.fraction))
			return;
		game->dobj_calc_pose(num);
		CM_AnglesToAxis(ent->current_angles, axis);
		to_local(axis, o, clip->start, ls);
		to_local(axis, o, clip->end, le);
		sv_hit_t h = {.fraction = clip->trace.fraction};
		if (ent->svflags & 4)
			SV_DObjTraceModels(num, ls, le, clip->mask, &h);
		else
			SV_DObjTraceBones(num, ls, le, clip->priority, &h);
		if (!(h.fraction < clip->trace.fraction)) {
			clip->trace.allsolid |= h.allsolid;
			clip->trace.startsolid |= h.startsolid;
			return;
		}
		memset(&tr, 0, sizeof tr);
		tr.fraction = h.fraction;
		const float *n = h.normal; // 0x42f8b0: back to the world
		tr.normal[0] = (float)((double)axis[1][0] * n[1] + (double)axis[2][0] * n[2] + (double)n[0] * axis[0][0]);
		tr.normal[1] = (float)((double)axis[0][1] * n[0] + (double)axis[1][1] * n[1] + (double)axis[2][1] * n[2]);
		tr.normal[2] = (float)((double)axis[0][2] * n[0] + (double)axis[1][2] * n[1] + (double)axis[2][2] * n[2]);
		for (int i = 0; i < 3; i++)
			tr.endpos[i] = (float)(((double)clip->end[i] - clip->start[i]) * h.fraction + clip->start[i]);
		tr.surface_flags = h.surface_flags;
		tr.part_name = h.part_name, tr.part_group = h.part_group;
		tr.startsolid = h.startsolid;
		tr.allsolid = 0; // never set there: the original ORs an unset stack byte (docs/quirks.md)
	} else {
		CM_TransformedBoxTrace(&tr, clip->start, clip->end, vec3_zero, vec3_zero, clip_handle(ent), clip->mask,
				       ent->current_origin, ent->bmodel ? ent->current_angles : vec3_zero, 0);
		if (clip->trace.fraction <= tr.fraction) {
			clip->trace.allsolid |= tr.allsolid;
			clip->trace.startsolid |= tr.startsolid;
			return;
		}
	}
	tr.allsolid |= clip->trace.allsolid;
	tr.startsolid |= clip->trace.startsolid;
	tr.contents = ent->contents;
	tr.material = 0;
	tr.entity_num = (uint16_t)ent->number;
	clip->trace = tr;
}

// SV_Trace 0x45f8b0: the world (entity_num 1022 on a hit, 1023 none), then the entities when it
// moved at all. A box's entity pass runs centred (mins/maxs made symmetric); a closer entity hit
// gets its end point from the caller's start and end.
void SV_Trace(trace_t *results, const float start[3], const float mins[3], const float maxs[3], const float end[3],
	      int pass_entity, int mask, int capsule, int locational, const uint8_t *priority, int static_models)
{
	if (!mins)
		mins = vec3_zero;
	if (!maxs)
		maxs = vec3_zero;
	trace_t world;
	CM_BoxTrace(&world, start, end, mins, maxs, 0, mask, capsule);
	world.entity_num = world.fraction == 1 ? ENTITYNUM_NONE : ENTITYNUM_WORLD;
	if (world.fraction == 0) {
		*results = world;
		return;
	}
	if (static_models) {
		CM_TraceStaticModels(&world, start, end, mask); // 0x4275a0
		if (world.fraction == 0) {
			*results = world;
			return;
		}
	}
	moveclip_t clip = {.trace = world, .pass_entity = pass_entity, .mask = mask, .capsule = capsule,
			   .locational = locational, .priority = priority};
	clip.pass_owner = pass_entity == ENTITYNUM_NONE ? -1 : SV_GentityNum(pass_entity)->owner_num;
	if (clip.pass_owner == ENTITYNUM_NONE)
		clip.pass_owner = -1;
	if ((((maxs[0] - mins[0]) + maxs[1]) - mins[1]) + maxs[2] - mins[2] == 0) {
		memcpy(clip.start, start, 12);
		memcpy(clip.end, end, 12);
		CM_TraceToEntities(&clip, &clip.trace.fraction, mask, NULL, clip.start, clip.end, point_to_entity);
		*results = clip.trace;
		return;
	}
	float cstart[3], cend[3];
	for (int i = 0; i < 3; i++) {
		float half = (maxs[i] - mins[i]) * 0.5f, centre = (mins[i] + maxs[i]) * 0.5f;
		clip.maxs[i] = half, clip.mins[i] = half * -1.0f, clip.outside[i] = half + 1;
		clip.start[i] = cstart[i] = centre + start[i], clip.end[i] = cend[i] = centre + end[i];
	}
	CM_TraceToEntities(&clip, &clip.trace.fraction, mask, clip.outside, cstart, cend, clip_move_to_entity);
	if (clip.trace.fraction < world.fraction)
		for (int i = 0; i < 3; i++)
			clip.trace.endpos[i] = (float)((double)clip.trace.fraction * ((double)end[i] - start[i]) + start[i]);
	*results = clip.trace;
}

// a linked entity seen from area/pvs (the cluster part of SV_AddEntitiesVisibleFromPoint
// 0x45c6b0): its area connects to the eye's, and a cluster of its link is in the PVS row; past 16
// clusters the range up to the last leaf's is scanned, the last itself never tested (as Q3)
// SV_SightTraceToEntity 0x45ffa0: does the box sweep hit this one entity? A reject on the sweep's
// bounds (+-1, x unrounded) against the entity's absolute box, then a capsule sight trace against
// its clip model. -1 blocked, 0 clear.
int SV_SightTraceToEntity(const float start[3], const float mins[3], const float maxs[3], const float end[3], int num,
			  int mask)
{
	sv_gentity_t *ent = SV_GentityNum(num);
	if (!(mask & ent->contents))
		return 0;
	double lo[3], hi[3];
	for (int i = 0; i < 3; i++) {
		if (end[i] > start[i])
			lo[i] = (double)start[i] + mins[i] - 1, hi[i] = (double)maxs[i] + end[i] + 1;
		else
			lo[i] = (double)mins[i] + end[i] - 1, hi[i] = (double)start[i] + maxs[i] + 1;
		if (i) // y and z stored as floats
			lo[i] = (float)lo[i], hi[i] = (float)hi[i];
	}
	if (hi[0] < ent->absmin[0] || ent->absmin[1] > hi[1] || ent->absmin[2] > hi[2] || lo[0] > ent->absmax[0] ||
	    lo[1] > ent->absmax[1] || lo[2] > ent->absmax[2])
		return 0;
	return CM_TransformedBoxSightTrace(0, start, end, mins, maxs, clip_handle(ent), mask, ent->current_origin,
					   ent->bmodel ? ent->current_angles : vec3_zero, 1)
		       ? -1
		       : 0;
}

// SV_InPVS 0x455a40: p2's cluster in p1's PVS and the two areas connected
int SV_InPVS(const float p1[3], const float p2[3])
{
	int l1 = CM_PointLeafnum(p1), l2 = CM_PointLeafnum(p2);
	const uint8_t *pvs = CM_ClusterPVSRow(CM_LeafCluster(l1));
	int c2 = CM_LeafCluster(l2);
	if (pvs && (c2 < 0 || !(pvs[c2 >> 3] & 1 << (c2 & 7)))) // a solid leaf: area -1 fails below anyway
		return 0;
	return CM_AreasConnected(CM_LeafArea(l1), CM_LeafArea(l2));
}

// AdjustAreaPortalState 0x455cb0: a linked door's two areas opened or closed
void SV_AdjustAreaPortalState(sv_gentity_t *ent, int open)
{
	if (!ent || ent->number < 0 || ent->number >= MAX_GENTITIES)
		Com_Error("SV_SvEntityForGentity: bad gEnt");
	const sv_entity_t *sve = &sv_ents[ent->number];
	if (sve->area != -1)
		CM_AdjustAreaPortalState(sve->area, sve->area2, open);
}

int SV_EntityClusters(int num)
{
	return sv_ents[num].num_clusters;
}

int SV_EntityVisible(int num, int area, const uint8_t *pvs)
{
	const sv_entity_t *e = &sv_ents[num];
	if ((e->area < 0 || !CM_AreasConnected(area, e->area)) && !CM_AreasConnected(area, e->area2))
		return 0;
	if (!e->num_clusters)
		return 0;
	int l = 0;
	for (int i = 0; i < e->num_clusters; i++) {
		l = e->clusters[i];
		if (pvs[l >> 3] & 1 << (l & 7))
			return 1;
	}
	if (!e->last_cluster)
		return 0;
	for (; l <= e->last_cluster; l++)
		if (pvs[l >> 3] & 1 << (l & 7))
			break;
	return l != e->last_cluster;
}

// SV_PointContents 0x460150: the world's, then every entity's at the point but the pass entity's
// (its clip model, the point into its frame: 0x421ff0 turns it unless a box or no angles)
int SV_PointContents(const float p[3], int pass_entity, int mask)
{
	int contents = CM_PointContents(p, 0), list[MAX_GENTITIES];
	int n = CM_AreaEntities(p, p, list, MAX_GENTITIES, mask);
	for (int i = 0; i < n; i++) {
		if (list[i] == pass_entity)
			continue;
		const sv_gentity_t *ent = SV_GentityNum(list[i]);
		int model = clip_handle(ent);
		const float *o = ent->current_origin, *a = ent->current_angles;
		float l[3] = {p[0] - o[0], p[1] - o[1], p[2] - o[2]};
		if (model != CM_BOX_MODEL && (a[0] != 0 || a[1] != 0 || a[2] != 0)) {
			float ax[3][3];
			CM_AnglesToAxis(a, ax); // forward, left (= -right), up
			float l0 = (float)((double)ax[0][2] * l[2] + (double)ax[0][1] * l[1] + (double)ax[0][0] * l[0]);
			float l1 = (float)-((double)-ax[1][0] * l[0] + (double)-ax[1][2] * l[2] + (double)-ax[1][1] * l[1]);
			float l2 = (float)((double)ax[2][1] * l[1] + (double)ax[2][0] * l[0] + (double)ax[2][2] * l[2]);
			l[0] = l0, l[1] = l1, l[2] = l2;
		}
		contents |= CM_PointContents(l, model);
	}
	return contents & mask;
}

// SV_EntityContact 0x455d10: a box at the world origin in the entity's clip model (its origin
// and angles, every content) starts solid
int SV_EntityContact(const float mins[3], const float maxs[3], const sv_gentity_t *ent, int capsule)
{
	trace_t tr;
	CM_TransformedBoxTrace(&tr, vec3_zero, vec3_zero, mins, maxs, clip_handle(ent), -1, ent->current_origin,
			       ent->current_angles, capsule);
	return tr.startsolid;
}

// SV_InSnapshot 0x455af0: would a client at point get the entity (linked, not svFlags 1; svFlags
// 0x18 always; without clusters always; else its areas and PVS as the snapshots')
int SV_InSnapshot(const float point[3], int num)
{
	const sv_gentity_t *ent = SV_GentityNum(num);
	if (!ent->linked || ent->svflags & 1)
		return 0;
	if (ent->svflags & 0x18 || !sv_ents[num].num_clusters)
		return 1;
	int leaf = CM_PointLeafnum(point);
	return SV_EntityVisible(num, CM_LeafArea(leaf), CM_ClusterPVS(CM_LeafCluster(leaf)));
}
