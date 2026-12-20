// libcod1 engine: the entity sector tree (cm_world.c in the Mac 1.3 dump; CoDMP.exe 1.1
// 0x426ab0..0x4272e0) and the map's static models in it (0x41f780, 0x41f950, 0x427050).
// Not Q3's fixed tree: sectors are allocated as things are linked (CM_SortNode pushes what lies
// wholly on one side of a sector's split into a child, made then) and freed when empty. Each
// sector keeps the contents of everything under it, so searches skip whole branches. The order
// CM_AreaEntities returns entities in (a sector's own list newest first, then its high side,
// then its low side) is the game's order for touches and box queries.
#include "cm.h"
#include "common.h"
#include "xmodel.h"
#include "q_math.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct cm_smodel_s cm_smodel_t;
typedef struct sector_s sector_t;

struct sector_s {
	int axis; // 0: x, 1: y
	int smodel_contents, smodel_big_contents, contents;
	float dist;
	cm_link_t *ents;
	cm_smodel_t *smodels;
	sector_t *parent; // also the free list's next
	sector_t *tree[2]; // 0: above dist, 1: below; &no_sector for none
};

struct cm_smodel_s { // 0x54 bytes in the original
	xmodel_t *model;
	float origin[3];
	float invaxis[3][3]; // for traces into the model
	cm_smodel_t *next;
	float absmin[3], absmax[3];
	int big; // at least 32 x 32 x 64
};

enum { MAX_SECTORS = 1024 };
static sector_t root, no_sector, pool[MAX_SECTORS], *free_sectors;
static float world_mins[3], world_maxs[3];
static cm_link_t links[CM_MAX_ENTITIES];
static const cm_entity_t *ent_base; // gentity + 0x118 of entity 0
static int ent_stride;
static cm_smodel_t *smodels;
static int num_smodels;

void CM_SetEntities(const void *contents_of_first, int stride)
{
	ent_base = contents_of_first;
	ent_stride = stride;
}

static const cm_entity_t *entity(int num)
{
	return (const cm_entity_t *)((const char *)ent_base + (size_t)num * ent_stride);
}

static int link_num(const cm_link_t *l)
{
	return (int)(l - links);
}

cm_link_t *CM_EntityLink(int num)
{
	return &links[num];
}

// a sector for a child of the one with this cell (0x426ab0): split across the cell's longer
// side at its middle; none past 1024 or for cells under 512 on that side
static sector_t *alloc_sector(const float cell_maxs[2], const float cell_mins[2])
{
	sector_t *s = free_sectors;
	if (!s)
		return NULL;
	float d[2] = {cell_maxs[0] - cell_mins[0], cell_maxs[1] - cell_mins[1]};
	int axis = d[0] <= d[1];
	if (d[axis] < 512)
		return NULL;
	free_sectors = s->parent;
	s->axis = axis;
	s->tree[0] = s->tree[1] = &no_sector;
	s->dist = (cell_mins[axis] + cell_maxs[axis]) * 0.5f;
	return s;
}

// the tree empty, over the world's bounds (CM_ClearWorld 0x426b30)
void CM_ClearWorld(void)
{
	CM_ModelBounds(0, world_mins, world_maxs);
	free_sectors = &pool[0];
	memset(pool, 0, sizeof pool); // the last map's lists
	for (int i = 0; i < MAX_SECTORS; i++)
		pool[i].parent = i + 1 < MAX_SECTORS ? &pool[i + 1] : NULL;
	memset(&root, 0, sizeof root);
	root.axis = world_maxs[0] - world_mins[0] <= world_maxs[1] - world_mins[1];
	root.tree[0] = root.tree[1] = &no_sector;
	root.dist = (world_mins[root.axis] + world_maxs[root.axis]) * 0.5f;
	memset(links, 0, sizeof links);
}

// what lies wholly on one side of s's split moves into that child, made if needed (CM_SortNode
// 0x426d00); the children are made for s's own cell, so a new child splits where s does
static void sort_sector(sector_t *s, const float cell_maxs[2], const float cell_mins[2])
{
	int axis = s->axis;
	float dist = s->dist;
	cm_link_t *prev = NULL;
	for (cm_link_t *l = s->ents, *next; l; l = next) {
		int side;
		if (l->mins[axis] > dist)
			side = 0;
		else if (l->maxs[axis] < dist)
			side = 1;
		else {
			prev = l;
			next = l->next;
			continue;
		}
		sector_t *c = s->tree[side];
		if (c == &no_sector) {
			if (!(c = alloc_sector(cell_maxs, cell_mins)))
				return;
			s->tree[side] = c;
			c->parent = s;
		}
		next = l->next;
		l->sector = c;
		l->next = c->ents;
		c->ents = l;
		c->contents |= entity(link_num(l))->contents;
		if (prev)
			prev->next = next;
		else
			s->ents = next;
	}
	cm_smodel_t *mprev = NULL;
	for (cm_smodel_t *m = s->smodels, *next; m; m = next) {
		int side;
		if (m->absmin[axis] > dist)
			side = 0;
		else if (m->absmax[axis] < dist)
			side = 1;
		else {
			mprev = m;
			next = m->next;
			continue;
		}
		sector_t *c = s->tree[side];
		if (c == &no_sector) {
			if (!(c = alloc_sector(cell_maxs, cell_mins)))
				return;
			s->tree[side] = c;
			c->parent = s;
		}
		next = m->next;
		m->next = c->smodels;
		c->smodels = m;
		c->smodel_contents |= m->model->contents;
		if (m->big)
			c->smodel_big_contents |= m->model->contents;
		if (mprev)
			mprev->next = next;
		else
			s->smodels = next;
	}
}

// out of its sector; sectors left empty go back to the pool, the contents above are redone
// (CM_UnlinkEntity 0x426c10)
void CM_UnlinkEntity(cm_link_t *l)
{
	sector_t *s = l->sector;
	if (!s)
		return;
	l->sector = NULL;
	if (s->ents == l)
		s->ents = l->next;
	else {
		cm_link_t *p = s->ents;
		while (p->next != l)
			p = p->next;
		p->next = l->next;
	}
	while (!s->ents && !s->smodels && s->tree[0] == &no_sector && s->tree[1] == &no_sector) {
		sector_t *parent = s->parent;
		s->contents = 0;
		if (!parent)
			break;
		s->parent = free_sectors;
		free_sectors = s;
		if (parent->tree[0] == s)
			parent->tree[0] = &no_sector;
		else
			parent->tree[1] = &no_sector;
		s = parent;
	}
	do {
		int c = s->tree[1]->contents | s->tree[0]->contents;
		for (const cm_link_t *e = s->ents; e; e = e->next)
			c |= entity(link_num(e))->contents;
		s->contents = c;
		s = s->parent;
	} while (s);
}

// into the deepest sector whose split it straddles (CM_LinkEntity 0x426ee0); mins, maxs: x and y
void CM_LinkEntity(cm_link_t *l, const float mins[2], const float maxs[2])
{
	int contents = entity(link_num(l))->contents;
	for (;;) {
		float cell_maxs[2] = {world_maxs[0], world_maxs[1]}, cell_mins[2] = {world_mins[0], world_mins[1]};
		sector_t *s = &root, *next;
		for (;; s = next) {
			s->contents |= contents;
			int axis = s->axis;
			if (s->dist < mins[axis]) {
				next = s->tree[0];
				cell_mins[axis] = s->dist;
			} else if (s->dist > maxs[axis]) {
				next = s->tree[1];
				cell_maxs[axis] = s->dist;
			} else {
				if (l->sector == s && !(~contents & l->contents)) { // already here: the new box only
					l->contents = contents;
					l->mins[0] = mins[0], l->mins[1] = mins[1], l->maxs[0] = maxs[0], l->maxs[1] = maxs[1];
					return;
				}
				break;
			}
			if (next == &no_sector)
				break;
		}
		if (!l->sector) {
			l->sector = s;
			l->next = s->ents;
			s->ents = l;
		} else if (l->sector != s || (~contents & l->contents)) {
			CM_UnlinkEntity(l);
			continue;
		}
		l->contents = contents;
		l->mins[0] = mins[0], l->mins[1] = mins[1], l->maxs[0] = maxs[0], l->maxs[1] = maxs[1];
		sort_sector(s, cell_maxs, cell_mins);
		return;
	}
}

typedef struct {
	const float *mins, *maxs;
	int *list, count, max, mask;
} area_parms_t;

// CM_AreaEntities_r 0x427150
static void area_entities(const sector_t *s, area_parms_t *ap)
{
	if (!(ap->mask & s->contents))
		return;
	for (;;) {
		for (const cm_link_t *l = s->ents; l; l = l->next) {
			int num = link_num(l);
			const cm_entity_t *e = entity(num);
			if (!(ap->mask & e->contents) || e->absmin[0] > ap->maxs[0] || ap->mins[0] > e->absmax[0] ||
			    e->absmin[1] > ap->maxs[1] || ap->mins[1] > e->absmax[1] || e->absmin[2] > ap->maxs[2] ||
			    ap->mins[2] > e->absmax[2])
				continue;
			if (ap->count == ap->max) {
				Com_Printf("CM_AreaEntities: MAXCOUNT\n");
				return;
			}
			ap->list[ap->count++] = num;
		}
		if (s->dist < ap->maxs[s->axis])
			area_entities(s->tree[0], ap);
		if (s->dist <= ap->mins[s->axis])
			return;
		s = s->tree[1];
		if (!(ap->mask & s->contents))
			return;
	}
}

// the linked entities with any of `mask` whose absolute bounds touch [mins, maxs] (0x4272a0)
int CM_AreaEntities(const float mins[3], const float maxs[3], int *list, int max, int mask)
{
	area_parms_t ap = {mins, maxs, list, 0, max, mask};
	area_entities(&root, &ap);
	return ap.count;
}

// a static model into the tree (CM_LinkStaticModel 0x427050)
static void link_smodel(cm_smodel_t *m)
{
	m->big = m->absmax[2] - m->absmin[2] >= 64 && m->absmax[1] - m->absmin[1] >= 32 && m->absmax[0] - m->absmin[0] >= 32;
	int contents = m->model->contents;
	float cell_maxs[2] = {world_maxs[0], world_maxs[1]}, cell_mins[2] = {world_mins[0], world_mins[1]};
	sector_t *s = &root, *next;
	for (;; s = next) {
		s->smodel_contents |= contents;
		if (m->big)
			s->smodel_big_contents |= contents;
		int axis = s->axis;
		if (m->absmin[axis] > s->dist) {
			next = s->tree[0];
			cell_mins[axis] = s->dist;
		} else if (s->dist <= m->absmax[axis])
			break;
		else {
			next = s->tree[1];
			cell_maxs[axis] = s->dist;
		}
		if (next == &no_sector)
			break;
	}
	m->next = s->smodels;
	s->smodels = m;
	sort_sector(s, cell_maxs, cell_mins);
}

// forward, left, up as the original's AngleVectors (0x42e660) / AnglesToAxis (0x430640): the
// angle * d2r stored as a float, its x87 sine and cosine stored, sr * sp and cr * sp stored, the
// rest at 53 bits; left = 0 - right
void CM_AnglesToAxis(const float angles[3], float axis[3][3])
{
	const float d2r = 0.017453292f;
	float y = angles[1] * d2r, p = angles[0] * d2r, r = angles[2] * d2r;
	float sy = (float)sin(y), cy = (float)cos(y), sp = (float)sin(p), cp = (float)cos(p), sr = (float)sin(r),
	      cr = (float)cos(r);
	axis[0][0] = cp * cy, axis[0][1] = cp * sy, axis[0][2] = -sp;
	float t = sr * sp, right[3];
	right[0] = (float)((double)cr * sy - (double)t * cy);
	right[1] = (float)(-((double)cr * cy) - (double)t * sy);
	right[2] = -(sr * cp);
	for (int i = 0; i < 3; i++)
		axis[1][i] = 0.0f - right[i];
	float u = cr * sp;
	axis[2][0] = (float)((double)u * cy + (double)sr * sy);
	axis[2][1] = (float)((double)u * sy - (double)sr * cy);
	axis[2][2] = cr * cp;
}

// 0x42f130
static void invert(const float m[3][3], float out[3][3])
{
	const float *a = m[0];
	double c0 = (double)a[4] * a[8] - (double)a[7] * a[5], c1 = (double)a[1] * a[8] - (double)a[7] * a[2],
	       c2 = (double)a[1] * a[5] - (double)a[2] * a[4];
	double r = 1.0 / (c2 * a[6] + (c0 * a[0] - c1 * a[3]));
	float *o = out[0];
	o[0] = (float)(c0 * r), o[1] = (float)-(c1 * r), o[2] = (float)(c2 * r);
	o[3] = (float)-(((double)a[3] * a[8] - (double)a[6] * a[5]) * r);
	o[4] = (float)(((double)a[0] * a[8] - (double)a[2] * a[6]) * r);
	o[5] = (float)-(((double)a[0] * a[5] - (double)a[2] * a[3]) * r);
	o[6] = (float)(((double)a[7] * a[3] - (double)a[6] * a[4]) * r);
	o[7] = (float)-(((double)a[7] * a[0] - (double)a[1] * a[6]) * r);
	o[8] = (float)(((double)a[4] * a[0] - (double)a[1] * a[3]) * r);
}

// a misc_model (0x41f780): placed, its collision boxes' corners through the scaled axis for its
// bounds, linked when it has collision
static void add_smodel(cm_smodel_t *m, const char *name, const float origin[3], const float angles[3], const float scale[3])
{
	if (!name[0])
		Com_Error("Invalid static model name\n");
	static const char *const axis_name = "xyz";
	for (int k = 0; k < 3; k++)
		if (scale[k] == 0)
			Com_Error("Static model [%s] has %c scale of 0.0\n", name, axis_name[k]);
	const char *base = Q_stricmpn(name, "xmodel/", 7) ? name : name + 7;
	m->model = NULL;
	for (const cm_smodel_t *o = smodels; o < m && !m->model; o++) // one load per model, not per placement
		if (o->model && !Q_stricmp(o->model->name, base))
			m->model = o->model;
	if (!m->model)
		m->model = XModel_Load(base);
	memcpy(m->origin, origin, sizeof m->origin);
	if (!m->model)
		return; // ponytail: the original falls back to its default model (no collision)
	float axis[3][3];
	CM_AnglesToAxis(angles, axis);
	for (int i = 0; i < 3; i++)
		for (int k = 0; k < 3; k++)
			axis[i][k] = (float)((double)axis[i][k] * scale[i]);
	invert(axis, m->invaxis);
	const xmodel_t *x = m->model;
	if (!x->num_coll) // 0x48c3e0 returns 0: no bounds, not linked
		return;
	const float *a = axis[0];
	for (int k = 0; k < 3; k++)
		m->absmin[k] = 3.4028235e38f, m->absmax[k] = -3.4028235e38f;
	for (int i = 0; i < x->num_coll; i++)
		for (int c = 0; c < 8; c++) {
			const float(*b)[3] = x->coll[i].bounds;
			double px = b[c & 1 ? 0 : 1][0], py = b[c & 2 ? 0 : 1][1], pz = b[c & 4 ? 0 : 1][2];
			float v[3] = {(float)(py * a[3] + pz * a[6] + px * a[0]), (float)(py * a[4] + pz * a[7] + px * a[1]),
				      (float)(px * a[2] + py * a[5] + pz * a[8])};
			for (int k = 0; k < 3; k++) {
				if (v[k] < m->absmin[k])
					m->absmin[k] = v[k];
				if (m->absmax[k] < v[k])
					m->absmax[k] = v[k];
			}
		}
	for (int k = 0; k < 3; k++)
		m->absmin[k] += origin[k], m->absmax[k] += origin[k];
	if (x->contents)
		link_smodel(m);
}

// the map's misc_models (0x41f950): keys as they come, the last of modelscale/modelscale_vec wins
// the static models' base poses (cm_world's traces), by model: they go with the models
static struct {
	const xmodel_t *model;
	float (*mats)[16];
} pose_cache[1024];
static int num_poses;

void CM_LoadStaticModels(void)
{
	for (int i = 0; i < num_poses; i++)
		free(pose_cache[i].mats);
	num_poses = 0;
	for (int i = 0; i < num_smodels; i++) {
		int j = 0;
		while (j < i && smodels[j].model != smodels[i].model)
			j++;
		if (j == i) // its first placement owns it
			XModel_Free(smodels[i].model);
	}
	free(smodels);
	smodels = NULL;
	num_smodels = 0;
	const char *ents = CM_EntityString();
	int count = 0;
	for (const char *p = ents;;) { // the count first
		const char *tok = Com_Parse(&p);
		if (strcmp(tok, "{"))
			break;
		int misc = 0;
		for (;;) {
			tok = Com_Parse(&p);
			if (!*tok || !strcmp(tok, "}"))
				break;
			char key[64];
			SDL_strlcpy(key, tok, sizeof key);
			tok = Com_Parse(&p);
			if (!*tok)
				break;
			if (!Q_stricmp(key, "classname") && !Q_stricmp(tok, "misc_model"))
				misc = 1;
		}
		count += misc;
	}
	if (!count)
		return;
	smodels = calloc(count, sizeof *smodels);
	for (const char *p = ents;;) {
		const char *tok = Com_Parse(&p);
		if (strcmp(tok, "{"))
			break;
		char name[64] = "";
		float origin[3] = {0, 0, 0}, angles[3] = {0, 0, 0}, scale[3] = {1, 1, 1};
		int misc = 0;
		for (;;) {
			tok = Com_Parse(&p);
			if (!*tok || !strcmp(tok, "}"))
				break;
			char key[64];
			SDL_strlcpy(key, tok, sizeof key);
			tok = Com_Parse(&p);
			if (!*tok)
				break;
			if (!Q_stricmp(key, "classname")) {
				if (!Q_stricmp(tok, "misc_model"))
					misc = 1;
			} else if (!Q_stricmp(key, "model"))
				SDL_strlcpy(name, tok, sizeof name);
			else if (!Q_stricmp(key, "origin"))
				sscanf(tok, "%f %f %f", &origin[0], &origin[1], &origin[2]);
			else if (!Q_stricmp(key, "angles"))
				sscanf(tok, "%f %f %f", &angles[0], &angles[1], &angles[2]);
			else if (!Q_stricmp(key, "modelscale_vec"))
				sscanf(tok, "%f %f %f", &scale[0], &scale[1], &scale[2]);
			else if (!Q_stricmp(key, "modelscale"))
				scale[0] = scale[1] = scale[2] = (float)atof(tok);
		}
		if (misc && num_smodels < count)
			add_smodel(&smodels[num_smodels++], name, origin, angles, scale);
	}
}

static void dump_r(FILE *f, const sector_t *s, int depth)
{
	if (s == &no_sector)
		return;
	int ne = 0, nm = 0;
	for (const cm_link_t *l = s->ents; l; l = l->next)
		ne++;
	for (const cm_smodel_t *m = s->smodels; m; m = m->next)
		nm++;
	fprintf(f, "%d %d %.3f c%x s%x b%x e%d m%d", depth, s->axis, s->dist, (unsigned)s->contents, (unsigned)s->smodel_contents,
		(unsigned)s->smodel_big_contents, ne, nm);
	for (const cm_link_t *l = s->ents; l; l = l->next)
		fprintf(f, " %d", link_num(l));
	fputc('\n', f);
	dump_r(f, s->tree[0], depth + 1);
	dump_r(f, s->tree[1], depth + 1);
}

// the tree, a sector a line in preorder: depth, axis, dist, contents, static model contents (all,
// big ones), entities, static models, then the entities' numbers in list order
// (tests/world_check.sh compares it with the original's)
void CM_DumpWorld(const char *path)
{
	FILE *f = fopen(path, "w");
	if (!f)
		return;
	dump_r(f, &root, 0);
	fclose(f);
}

// ---- traces against the linked entities: down the tree along the move, a sector's children
// before its own entities. Splits computed at 53 bits, the pieces' ends stored as floats.

typedef struct {
	void *ctx;
	const float *fraction; // the best so far: a piece starting at or past it is skipped
	int mask;
	const float *outside; // the box's half size + 1 (moves); NULL: a point
	cm_entity_fn fn;
} walk_t;

static void call_ents(const walk_t *w, const sector_t *s)
{
	for (const cm_link_t *l = s->ents; l; l = l->next)
		w->fn(w->ctx, link_num(l));
}

static void lerp3(const float a[3], const float b[3], double f, float out[3])
{
	for (int i = 0; i < 3; i++)
		out[i] = (float)((b[i] - a[i]) * f + a[i]);
}

// CM_ClipMoveToEntities_r 0x427670
static void move_r(const walk_t *w, const sector_t *s, float p1, float p2, const float start[3], const float end[3])
{
	if (*w->fraction <= p1 || !(s->contents & w->mask))
		return;
	int axis = s->axis;
	double t1 = (double)start[axis] - s->dist, t2 = (double)end[axis] - s->dist, offset = w->outside[axis];
	if (t1 >= offset && t2 >= offset)
		move_r(w, s->tree[0], p1, p2, start, end);
	else if (t1 <= -offset && t2 <= -offset)
		move_r(w, s->tree[1], p1, p2, start, end);
	else {
		int side;
		float frac2;
		double frac;
		if (t2 <= t1) {
			side = 0;
			if (t2 < t1) {
				double idist = 1.0 / (t1 - t2);
				frac2 = (float)((t1 - offset) * idist);
				frac = (offset + t1) * idist;
			} else
				frac2 = 0, frac = 1;
		} else {
			side = 1;
			double idist = 1.0 / (t1 - t2);
			frac2 = (float)((offset + t1) * idist);
			frac = (t1 - offset) * idist;
		}
		if (frac > 1)
			frac = 1;
		float mid[3];
		lerp3(start, end, frac, mid);
		move_r(w, s->tree[side], p1, (float)((p2 - p1) * frac + p1), start, mid);
		if (frac2 < 0)
			frac2 = 0;
		lerp3(start, end, frac2, mid);
		move_r(w, s->tree[!side], (float)((p2 - p1) * (double)frac2 + p1), p2, mid, end);
	}
	call_ents(w, s);
}

// CM_PointTraceToEntities_r 0x427b80: split only where the line crosses, its start's side first
static void point_r(const walk_t *w, const sector_t *s, float p1, float p2, const float start[3], const float end[3])
{
	if (*w->fraction <= p1 || !(s->contents & w->mask))
		return;
	int axis = s->axis;
	double t1 = (double)start[axis] - s->dist, t2 = (double)end[axis] - s->dist;
	if (t1 >= 0 && t2 >= 0)
		point_r(w, s->tree[0], p1, p2, start, end);
	else if (t1 <= 0 && t2 <= 0)
		point_r(w, s->tree[1], p1, p2, start, end);
	else {
		double frac = t1 / (t1 - t2);
		float p = (float)((p2 - p1) * frac + p1), mid[3];
		lerp3(start, end, frac, mid);
		int side = t1 < 0;
		point_r(w, s->tree[side], p1, p, start, mid);
		point_r(w, s->tree[!side], p, p2, mid, end);
	}
	call_ents(w, s);
}

void CM_TraceToEntities(void *ctx, const float *fraction, int mask, const float outside[3], const float start[3],
			const float end[3], cm_entity_fn fn)
{
	walk_t w = {ctx, fraction, mask, outside, fn};
	if (outside)
		move_r(&w, &root, 0, *fraction, start, end);
	else
		point_r(&w, &root, 0, *fraction, start, end);
}

// 0x4272e0: does the segment miss the box before frac? Slabs against the mins (sign -1) then
// the maxs (+1), the entry kept from 0 and the exit from frac (x87: the start's side rounded to a
// float, the end's kept at 53 bits)
int CM_RayMissesBox(const float start[3], const float end[3], const float mins[3], const float maxs[3], float frac)
{
	float enter = 0, leave = frac;
	for (int side = 0; side < 2; side++) {
		const float sign = side ? 1.0f : -1.0f, *b = side ? maxs : mins;
		for (int i = 0; i < 3; i++) {
			float e = (float)(((double)start[i] - b[i]) * sign);
			double f = ((double)end[i] - b[i]) * sign;
			if (e > 0) {
				if (f > 0)
					return 1;
				double den = e - f;
				if (enter * den < e) {
					enter = (float)(e / den);
					if (!(enter < leave))
						return 1;
				}
			} else if (f > 0) {
				double den = e - f;
				if (leave * den < e) {
					leave = (float)(e / den);
					if (!(enter < leave))
						return 1;
				}
			}
		}
	}
	return 0;
}

// ---- point traces against the static models (0x4275a0)

typedef struct {
	trace_t trace;
	int mask;
	const float *start, *end;
} smclip_t;

// a model's base pose, built on first use (0x48bde0 runs on every trace in the original)
static const float (*base_pose(const xmodel_t *m))[16]
{
	for (int i = 0; i < num_poses; i++)
		if (pose_cache[i].model == m)
			return (const float(*)[16])pose_cache[i].mats;
	float(*mats)[16] = calloc(m->num_bones ? m->num_bones : 1, sizeof *mats);
	XModel_BasePose(m, mats);
	if (num_poses < (int)(sizeof pose_cache / sizeof *pose_cache))
		pose_cache[num_poses].model = m, pose_cache[num_poses++].mats = mats;
	return (const float(*)[16])mats;
}

// 0x41fe00: the line into the model's frame (its inverse axis), its triangles; a closer hit is the
// world's (1022), the normal back out and normalized
static void trace_smodel(smclip_t *c, const cm_smodel_t *m)
{
	const float(*inv)[3] = m->invaxis;
	float l[2][3];
	for (int side = 0; side < 2; side++) {
		const float *p = side ? c->end : c->start;
		float d[3] = {p[0] - m->origin[0], p[1] - m->origin[1], p[2] - m->origin[2]};
		for (int i = 0; i < 3; i++)
			l[side][i] = (float)((double)d[2] * inv[2][i] + (double)d[1] * inv[1][i] + (double)d[0] * inv[0][i]);
	}
	trace_t t = {.fraction = c->trace.fraction};
	if (XModel_TraceTris(m->model, base_pose(m->model), l[0], l[1], c->mask, &t) < 0)
		return;
	// material and the part fields: never set there (docs/quirks.md); 0 here
	t.entity_num = ENTITYNUM_WORLD;
	for (int i = 0; i < 3; i++) {
		float d = c->end[i] - c->start[i];
		t.endpos[i] = (float)((double)d * t.fraction + c->start[i]);
	}
	float n[3];
	for (int i = 0; i < 3; i++)
		n[i] = (float)((double)t.normal[2] * inv[i][2] + (double)t.normal[1] * inv[i][1] + (double)t.normal[0] * inv[i][0]);
	VectorNormalize(n);
	memcpy(t.normal, n, sizeof n);
	c->trace = t;
}

// 0x4273e0: as the entities' point walk, through the sectors' static model contents (the end's
// side rounded to a float); a model's box culled first
static void smodel_r(smclip_t *c, const sector_t *s, float p1, float p2, const float start[3], const float end[3])
{
	if (c->trace.fraction <= p1 || !(s->smodel_contents & c->mask))
		return;
	int axis = s->axis;
	double t1 = (double)start[axis] - s->dist;
	float t2 = (float)((double)end[axis] - s->dist);
	if (t1 >= 0 && t2 >= 0)
		smodel_r(c, s->tree[0], p1, p2, start, end);
	else if (t1 <= 0 && t2 <= 0)
		smodel_r(c, s->tree[1], p1, p2, start, end);
	else {
		double frac = t1 / (t1 - t2);
		float p = (float)((p2 - p1) * frac + p1), mid[3];
		lerp3(start, end, frac, mid);
		int side = t1 < 0;
		smodel_r(c, s->tree[side], p1, p, start, mid);
		smodel_r(c, s->tree[!side], p, p2, mid, end);
	}
	for (const cm_smodel_t *m = s->smodels; m; m = m->next)
		if (m->model->contents & c->mask &&
		    !CM_RayMissesBox(c->start, c->end, m->absmin, m->absmax, c->trace.fraction))
			trace_smodel(c, m);
}

void CM_TraceStaticModels(trace_t *tr, const float start[3], const float end[3], int mask)
{
	smclip_t c = {.trace = {.fraction = tr->fraction}, .mask = mask, .start = start, .end = end};
	smodel_r(&c, &root, 0, c.trace.fraction, start, end);
	if (!(c.trace.fraction < tr->fraction))
		return;
	for (int i = 0; i < 3; i++)
		c.trace.endpos[i] = (float)(((double)end[i] - start[i]) * c.trace.fraction + start[i]);
	*tr = c.trace;
}
