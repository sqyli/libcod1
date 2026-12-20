// libcod1 engine: the world's cells and portals, as the original's R_AddWorldSurfaces (0x4e4c10). The
// map is split into cells (lump 17) joined by portals (18, their windings in 11); each cell keeps
// its surfaces in an AABB tree (16) and in cull groups (9, 10). From the camera's cell
// (R_CellForCamera 0x4e2be0: the render nodes down to a leaf, its cell) the recursive portal walk
// (0x4e44d0) marks the cell's surfaces inside the current planes (tree 0x4e3210, cull groups
// 0x4e4120), then goes through each portal the camera is behind that is not on the path, not outside
// a plane: the portal's winding clipped to the planes gives the next cell's planes (R_PortalClipPlanes
// 0x4e2ee0: one through the camera and each edge, r_portalbevels' from its screen rectangle). A
// portal hidden behind one of the cell's occluders (lumps 12-15, 0x4e2860/0x4e2cc0) is skipped;
// with the camera within a unit of a portal's plane the walk goes through with the current planes.
// Outside every cell everything in the frustum is visible.
#include "r_cells.h"
#include "common.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

enum { L_PLANES = 2, L_SOUPS = 6, L_VERTS = 7, L_CULL_GROUPS = 9, L_CULL_GROUP_INDEXES = 10, L_PORTAL_VERTS = 11,
       L_OCCLUDERS = 12, L_OCCLUDER_PLANES = 13, L_OCCLUDER_EDGES = 14, L_OCCLUDER_INDEXES = 15, L_AABB_TREES = 16, L_CELLS = 17, L_PORTALS = 18, L_NODES = 20, L_LEAFS = 21 };

typedef struct {
	float mins[3], maxs[3];
	int first_surf, num_surfs, num_children, children; // children: the first child's index
	int done; // the frame its whole box was inside the planes: every surface marked
} tree_t;

typedef struct {
	float normal[3], dist;
	int cell, first_vert, num_verts, open; // open: on the walk's path
	float mins[3], maxs[3]; // its winding's
} portal_t;

typedef struct {
	float mins[3], maxs[3];
	int tree, first_portal, num_portals, first_group, num_groups, first_occluder, num_occluders;
	int planes_id; // the planes it was last walked with (an id per set made this frame)
} cell_t;

typedef struct { // a convex body: its planes (into w.occ_planes), edges (two planes, two verts) and verts (portal verts)
	int first_plane, num_planes, first_edge, num_edges, first_vert, num_verts;
} occluder_t;

typedef struct {
	float mins[3], maxs[3];
	int first_surf, num_surfs;
} group_t;

// bots playing carentan/dawnville/harbor/depot/hurtgen/brecourt peak at 289 visits a frame
enum { MAX_VISITS = 512 };

static struct {
	const float *planes; // the BSP's: normal, dist
	const int32_t *nodes, *leafs;
	int num_nodes, num_leafs;
	tree_t *trees;
	cell_t *cells;
	portal_t *portals;
	float (*verts)[3];
	group_t *groups;
	int *group_index;
	occluder_t *occluders;
	float (*occ_planes)[4];
	const uint8_t *occ_edges; // 4 bytes each: plane a, plane b, vert a, vert b (the occluder's)
	const int16_t *occ_index; // a cell's occluders
	int num_occluders, num_occ_planes, num_occ_edges, num_occ_index;
	float stack[6144][4]; // the occluder planes of the cells being visited (0x1800 like the original)
	int top;
	float bevels; // r_portalbevels
	float far; // the far plane's distance along forward, 0 none
	const float (*axis)[3]; // the camera's forward, left, up
	int num_trees, num_cells, num_portals, num_verts, num_groups, num_group_index, num_surfs;
	float (*surf_bounds)[2][3];
	float (*surf_ce)[2][3]; // the same boxes as center, half extents
	int frame, visits, planes_id;
} w;

void R_FreeCells(void)
{
	free(w.trees), free(w.cells), free(w.portals), free(w.verts), free(w.groups), free(w.group_index), free(w.surf_bounds);
	free(w.surf_ce), free(w.occluders), free(w.occ_planes);
	memset(&w, 0, sizeof w);
}

static void add_bounds(float mins[3], float maxs[3], const float bmins[3], const float bmaxs[3])
{
	for (int k = 0; k < 3; k++)
		mins[k] = bmins[k] < mins[k] ? bmins[k] : mins[k], maxs[k] = bmaxs[k] > maxs[k] ? bmaxs[k] : maxs[k];
}

// a tree node's bounds from its surfaces or children; returns the index after its subtree (0x4dc760)
static int tree_bounds(int i, int next)
{
	tree_t *t = &w.trees[i];
	t->mins[0] = t->mins[1] = t->mins[2] = 262144, t->maxs[0] = t->maxs[1] = t->maxs[2] = -262144;
	if (t->num_children) {
		t->children = next;
		int after = next + t->num_children;
		for (int c = 0; c < t->num_children && next + c < w.num_trees; c++) {
			after = tree_bounds(next + c, after);
			add_bounds(t->mins, t->maxs, w.trees[next + c].mins, w.trees[next + c].maxs);
		}
		return after;
	}
	for (int s = t->first_surf; s < t->first_surf + t->num_surfs && s < w.num_surfs; s++)
		add_bounds(t->mins, t->maxs, w.surf_bounds[s][0], w.surf_bounds[s][1]);
	return next;
}

void R_LoadCells(const bsp_t *b)
{
	R_FreeCells();
	const int32_t *tr, *ce, *po, *gr, *gi;
	const float *pv;
	int n_tr, n_ce, n_po, n_pv, n_gr, n_gi, n_pl;
	tr = Bsp_Lump(b, L_AABB_TREES, 12, &n_tr), ce = Bsp_Lump(b, L_CELLS, 52, &n_ce), po = Bsp_Lump(b, L_PORTALS, 16, &n_po);
	pv = Bsp_Lump(b, L_PORTAL_VERTS, 12, &n_pv), gr = Bsp_Lump(b, L_CULL_GROUPS, 32, &n_gr);
	gi = Bsp_Lump(b, L_CULL_GROUP_INDEXES, 4, &n_gi), w.planes = Bsp_Lump(b, L_PLANES, 16, &n_pl);
	w.nodes = Bsp_Lump(b, L_NODES, 36, &w.num_nodes), w.leafs = Bsp_Lump(b, L_LEAFS, 36, &w.num_leafs);
	if (!tr || !ce || !po || !pv || !gr || !gi || !w.planes || !w.nodes || !w.leafs || !n_ce || !w.num_nodes)
		return;
	// the world's surfaces (model 0's soups) and their bounds
	w.num_surfs = b->num_models ? (int)b->models[0].num_soups : 0;
	w.surf_bounds = calloc(w.num_surfs + 1, sizeof *w.surf_bounds);
	for (int s = 0; s < w.num_surfs; s++) {
		const bsp_soup_t *sp = &b->soups[b->models[0].first_soup + s];
		float (*bd)[3] = w.surf_bounds[s];
		bd[0][0] = bd[0][1] = bd[0][2] = 262144, bd[1][0] = bd[1][1] = bd[1][2] = -262144;
		for (uint32_t v = sp->first_vertex; v < sp->first_vertex + sp->vertex_count && v < (uint32_t)b->num_verts; v++)
			add_bounds(bd[0], bd[1], b->verts[v].pos, b->verts[v].pos);
	}
	w.surf_ce = calloc(w.num_surfs + 1, sizeof *w.surf_ce);
	for (int s = 0; s < w.num_surfs; s++)
		for (int k = 0; k < 3; k++)
			w.surf_ce[s][0][k] = (w.surf_bounds[s][0][k] + w.surf_bounds[s][1][k]) * 0.5f,
			w.surf_ce[s][1][k] = (w.surf_bounds[s][1][k] - w.surf_bounds[s][0][k]) * 0.5f;
	w.num_trees = n_tr, w.trees = calloc(n_tr + 1, sizeof *w.trees);
	for (int i = 0; i < n_tr; i++)
		w.trees[i].first_surf = tr[i * 3], w.trees[i].num_surfs = tr[i * 3 + 1], w.trees[i].num_children = tr[i * 3 + 2];
	for (int i = 0; i < n_tr;)
		i = tree_bounds(i, i + 1);
	w.num_verts = n_pv, w.verts = malloc((n_pv + 1) * sizeof *w.verts);
	memcpy(w.verts, pv, n_pv * sizeof *w.verts);
	w.num_portals = n_po, w.portals = calloc(n_po + 1, sizeof *w.portals);
	for (int i = 0; i < n_po; i++) {
		portal_t *p = &w.portals[i];
		int pl = po[i * 4];
		if (pl >= 0 && pl < n_pl)
			memcpy(p->normal, &w.planes[pl * 4], 12), p->dist = w.planes[pl * 4 + 3] - 0.001f; // 0x4dca80: minus 0x568e6c
		p->cell = po[i * 4 + 1], p->first_vert = po[i * 4 + 2], p->num_verts = po[i * 4 + 3];
		p->mins[0] = p->mins[1] = p->mins[2] = 262144, p->maxs[0] = p->maxs[1] = p->maxs[2] = -262144;
		for (int v = p->first_vert; v < p->first_vert + p->num_verts && v >= 0 && v < n_pv; v++)
			add_bounds(p->mins, p->maxs, &pv[v * 3], &pv[v * 3]);
	}
	w.num_cells = n_ce, w.cells = calloc(n_ce, sizeof *w.cells);
	for (int i = 0; i < n_ce; i++) {
		const int32_t *c = &ce[i * 13];
		cell_t *o = &w.cells[i];
		memcpy(o->mins, c, 24);
		o->tree = c[6], o->first_portal = c[7], o->num_portals = c[8], o->first_group = c[9], o->num_groups = c[10];
		o->first_occluder = c[11], o->num_occluders = c[12];
	}
	// occluders (0x4dcd00: 20 bytes; planes - 0.001 like the portals'; counts in shorts)
	const int32_t *oc = Bsp_Lump(b, L_OCCLUDERS, 20, &w.num_occluders), *op = Bsp_Lump(b, L_OCCLUDER_PLANES, 4, &w.num_occ_planes);
	w.occ_edges = Bsp_Lump(b, L_OCCLUDER_EDGES, 4, &w.num_occ_edges), w.occ_index = Bsp_Lump(b, L_OCCLUDER_INDEXES, 2, &w.num_occ_index);
	if (!oc || !op || !w.occ_edges || !w.occ_index)
		w.num_occluders = w.num_occ_planes = w.num_occ_edges = w.num_occ_index = 0;
	w.occluders = calloc(w.num_occluders + 1, sizeof *w.occluders), w.occ_planes = calloc(w.num_occ_planes + 1, sizeof *w.occ_planes);
	for (int i = 0; i < w.num_occ_planes; i++)
		if (op[i] >= 0 && op[i] < n_pl)
			memcpy(w.occ_planes[i], &w.planes[op[i] * 4], 16), w.occ_planes[i][3] -= 0.001f;
	for (int i = 0; i < w.num_occluders; i++) {
		const int32_t *r = &oc[i * 5];
		occluder_t *o = &w.occluders[i];
		o->first_plane = r[0], o->num_planes = (int16_t)r[1], o->num_edges = (int16_t)(r[1] >> 16);
		o->first_edge = r[2], o->first_vert = r[3], o->num_verts = (int16_t)r[4];
		if (o->first_plane < 0 || o->first_plane + o->num_planes > w.num_occ_planes || o->first_edge < 0 ||
		    o->first_edge + o->num_edges > w.num_occ_edges || o->first_vert < 0 || o->first_vert + o->num_verts > n_pv)
			o->num_planes = o->num_verts = 0; // broken: never hides anything
	}
	w.num_groups = n_gr, w.groups = calloc(n_gr + 1, sizeof *w.groups);
	for (int i = 0; i < n_gr; i++) {
		memcpy(w.groups[i].mins, &gr[i * 8], 24);
		w.groups[i].first_surf = gr[i * 8 + 6], w.groups[i].num_surfs = gr[i * 8 + 7];
	}
	w.num_group_index = n_gi, w.group_index = malloc((n_gi + 1) * sizeof *w.group_index);
	memcpy(w.group_index, gi, n_gi * sizeof *gi);
}

int R_NumCells(void) { return w.num_cells; }

// a box in front of every plane (its corner furthest along the normal)
static int box_in_planes(const float mins[3], const float maxs[3], const float (*planes)[4], int n)
{
	for (int p = 0; p < n; p++) {
		float d = 0;
		for (int k = 0; k < 3; k++)
			d += planes[p][k] * (planes[p][k] >= 0 ? maxs[k] : mins[k]);
		if (d < planes[p][3])
			return 0;
	}
	return 1;
}

// a mask with n planes (n <= 63)
static int64_t all_planes(int n) { return n >= 63 ? INT64_MAX : ((int64_t)1 << n) - 1; }

static void mark_all(int i, uint8_t *surf_vis)
{
	tree_t *t = &w.trees[i];
	t->done = w.frame;
	if (!t->num_children) {
		for (int s = t->first_surf; s < t->first_surf + t->num_surfs && s < w.num_surfs; s++)
			surf_vis[s] = 1;
		return;
	}
	for (int c = 0; c < t->num_children && t->children + c < w.num_trees; c++)
		mark_all(t->children + c, surf_vis);
}

// the planes in mask a box (its center, half extents) is not entirely in front of; -1 behind one:
// outside. Branch-free: the box's reach along the normal is |n| . extents
static int64_t box_planes_ce(const float c[3], const float e[3], const float (*planes)[4], int n, int64_t mask)
{
	for (int p = 0; p < n; p++) {
		if (!(mask & (int64_t)1 << p))
			continue;
		const float *pl = planes[p];
		float d = pl[0] * c[0] + pl[1] * c[1] + pl[2] * c[2] - pl[3];
		float r = fabsf(pl[0]) * e[0] + fabsf(pl[1]) * e[1] + fabsf(pl[2]) * e[2];
		if (d + r < 0)
			return -1;
		if (d - r >= 0)
			mask &= ~((int64_t)1 << p); // the whole box is in front: its contents need not test it again
	}
	return mask;
}

static int64_t box_planes(const float mins[3], const float maxs[3], const float (*planes)[4], int n, int64_t mask)
{
	float c[3], e[3];
	for (int k = 0; k < 3; k++)
		c[k] = (mins[k] + maxs[k]) * 0.5f, e[k] = (maxs[k] - mins[k]) * 0.5f;
	return box_planes_ce(c, e, planes, n, mask);
}

static void mark_surfs(int first, int count, const float (*planes)[4], int n, int64_t mask, uint8_t *surf_vis)
{
	for (int s = first; s < first + count && s < w.num_surfs; s++)
		if (!surf_vis[s] && (!mask || box_planes_ce(w.surf_ce[s][0], w.surf_ce[s][1], planes, n, mask) >= 0))
			surf_vis[s] = 1;
}

static void mark_tree(int i, const float (*planes)[4], int n, int64_t mask, uint8_t *surf_vis)
{
	const tree_t *t = &w.trees[i];
	if (t->done == w.frame || (mask = box_planes(t->mins, t->maxs, planes, n, mask)) < 0)
		return; // already all marked this frame, or outside
	if (!mask) { // inside every plane: all its surfaces are
		mark_all(i, surf_vis);
		return;
	}
	if (!t->num_children) {
		mark_surfs(t->first_surf, t->num_surfs, planes, n, mask, surf_vis);
		return;
	}
	for (int c = 0; c < t->num_children && t->children + c < w.num_trees; c++)
		mark_tree(t->children + c, planes, n, mask, surf_vis);
}

#define MAX_WINDING 63 // a plane per edge: within the 63 of a plane mask

// the winding's part in front of the plane (Sutherland-Hodgman)
static int clip_winding(float (*in)[3], int n, const float plane[4], float (*out)[3])
{
	int m = 0;
	for (int i = 0; i < n && m < MAX_WINDING - 1; i++) {
		const float *a = in[i], *b = in[(i + 1) % n];
		float da = a[0] * plane[0] + a[1] * plane[1] + a[2] * plane[2] - plane[3];
		float db = b[0] * plane[0] + b[1] * plane[1] + b[2] * plane[2] - plane[3];
		if (da >= 0)
			memcpy(out[m++], a, 12);
		if ((da >= 0) != (db >= 0) && m < MAX_WINDING) {
			float t = da / (da - db);
			for (int k = 0; k < 3; k++)
				out[m][k] = a[k] + (b[k] - a[k]) * t;
			m++;
		}
	}
	return m;
}

// a winding's part in front of a plane as the original clips portals (0x4e2d20): within 0.001 of
// it counts as on it (kept); nothing in front: 0; nothing behind: as it is
static int clip_winding_eps(const float (*in)[3], int n, const float plane[4], float (*out)[3])
{
	float d[MAX_WINDING + 1];
	int side[MAX_WINDING + 1], front = 0, back = 0, m = 0;
	for (int i = 0; i < n; i++) {
		d[i] = in[i][0] * plane[0] + in[i][1] * plane[1] + in[i][2] * plane[2] - plane[3];
		side[i] = d[i] > 0.001f ? 0 : d[i] < -0.001f ? 1 : 2;
		front += side[i] == 0, back += side[i] == 1;
	}
	if (!front)
		return 0;
	if (!back) {
		memcpy(out, in, n * sizeof *in);
		return n;
	}
	d[n] = d[0], side[n] = side[0];
	for (int i = 0; i < n && m < MAX_WINDING - 1; i++) {
		if (side[i] != 1)
			memcpy(out[m++], in[i], 12);
		if (side[i] != 2 && side[i + 1] != 2 && side[i + 1] != side[i]) {
			float t = d[i] / (d[i] - d[i + 1]);
			const float *b = in[(i + 1) % n];
			for (int k = 0; k < 3; k++)
				out[m][k] = (b[k] - in[i][k]) * t + in[i][k];
			m++;
		}
	}
	return m;
}

static float dot_d(const float n[4], const float p[3]) { return n[0] * p[0] + n[1] * p[1] + n[2] * p[2] - n[3]; }

// the cell's occluders seen from origin as volumes on w.stack (0x4e2860): those with a vert in front
// of the near plane (0.1 behind the camera) and inside every plane, each as its planes facing the
// camera and one through the camera and each silhouette edge; their (first, count) in occ
static int cell_occluders(const cell_t *c, const float origin[3], const float (*planes)[4], int n, int (*occ)[2], int max)
{
	int no = 0;
	for (int i = c->first_occluder; i < c->first_occluder + c->num_occluders && i < w.num_occ_index && no < max; i++) {
		int oi = w.occ_index[i];
		if (oi < 0 || oi >= w.num_occluders)
			continue;
		const occluder_t *o = &w.occluders[oi];
		const float (*v)[3] = (const float (*)[3])w.verts[o->first_vert];
		int ok = 0;
		for (int k = 0; k < o->num_verts && !ok; k++) {
			float d[3] = {v[k][0] - origin[0], v[k][1] - origin[1], v[k][2] - origin[2]};
			ok = w.axis[0][0] * d[0] + w.axis[0][1] * d[1] + w.axis[0][2] * d[2] > -0.101f;
		}
		for (int p = 0; p < n && ok; p++) { // not wholly behind one of the planes
			ok = 0;
			for (int k = 0; k < o->num_verts && !ok; k++)
				ok = dot_d(planes[p], v[k]) > 0;
		}
		if (!ok || o->num_planes > 256 || w.top + o->num_planes + o->num_edges > (int)(sizeof w.stack / sizeof *w.stack))
			continue;
		int first = w.top;
		uint8_t facing[256] = {0};
		for (int k = 0; k < o->num_planes; k++)
			if ((facing[k] = dot_d(w.occ_planes[o->first_plane + k], origin) > 0))
				memcpy(w.stack[w.top++], w.occ_planes[o->first_plane + k], 16);
		float center[3] = {0, 0, 0};
		for (int k = 0; k < o->num_verts; k++)
			for (int j = 0; j < 3; j++)
				center[j] += v[k][j] / o->num_verts;
		int broken = 0;
		for (int e = 0; e < o->num_edges && !broken; e++) {
			// the verts as the compiler wrote them: the map's index in a byte (docs/quirks.md)
			const uint8_t *ed = &w.occ_edges[(o->first_edge + e) * 4];
			int va = (ed[2] - o->first_vert) & 255, vb = (ed[3] - o->first_vert) & 255;
			if (ed[0] >= o->num_planes || ed[1] >= o->num_planes || va >= o->num_verts || vb >= o->num_verts) {
				broken = 1; // a volume left open would hide what it shouldn't
				break;
			}
			if (facing[ed[0]] == facing[ed[1]])
				continue; // not on the silhouette
			const float *a = v[facing[ed[0]] ? va : vb], *b = v[facing[ed[0]] ? vb : va];
			float u[3] = {a[0] - origin[0], a[1] - origin[1], a[2] - origin[2]}, t[3] = {b[0] - origin[0], b[1] - origin[1], b[2] - origin[2]};
			float nr[3] = {t[1] * u[2] - t[2] * u[1], t[2] * u[0] - t[0] * u[2], t[0] * u[1] - t[1] * u[0]};
			float l = sqrtf(nr[0] * nr[0] + nr[1] * nr[1] + nr[2] * nr[2]);
			if (l < 1e-6f)
				continue;
			float *pl = w.stack[w.top++];
			for (int j = 0; j < 3; j++)
				pl[j] = nr[j] / l;
			pl[3] = pl[0] * origin[0] + pl[1] * origin[1] + pl[2] * origin[2];
			if (dot_d(pl, center) > 0) // the body behind it
				for (int j = 0; j < 4; j++)
					pl[j] = -pl[j];
			pl[3] -= 0.001f;
		}
		if (broken) {
			w.top = first;
			continue;
		}
		occ[no][0] = first, occ[no][1] = w.top - first, no++;
	}
	return no;
}

// every point behind every plane of a volume (0x4e2cc0)
static int hidden(const float (*pts)[3], int np, const float (*pl)[4], int n)
{
	for (int k = 0; k < n; k++)
		for (int i = 0; i < np; i++)
			if (dot_d(pl[k], pts[i]) > 0)
				return 0;
	return n > 0;
}

// r_portalbevels (0x4e19b0): the planes through the camera and the sides of the winding's screen
// rectangle, each unless an edge plane is within that cosine of it (it would add little); into
// np after its nn edge planes, returns how many
static int bevel_planes(const float (*win)[3], int m, const float origin[3], float (*np)[4], int nn)
{
	if (w.bevels <= 0 || !w.axis || nn + 4 > 63)
		return 0;
	const float (*ax)[3] = w.axis;
	float lo[2] = {1e9f, 1e9f}, hi[2] = {-1e9f, -1e9f};
	for (int i = 0; i < m; i++) {
		float d[3] = {win[i][0] - origin[0], win[i][1] - origin[1], win[i][2] - origin[2]};
		float z = ax[0][0] * d[0] + ax[0][1] * d[1] + ax[0][2] * d[2];
		if (z < 1e-3f)
			return 0; // at the camera: no rectangle
		for (int k = 0; k < 2; k++) {
			float s = (ax[k + 1][0] * d[0] + ax[k + 1][1] * d[1] + ax[k + 1][2] * d[2]) / z;
			lo[k] = s < lo[k] ? s : lo[k], hi[k] = s > hi[k] ? s : hi[k];
		}
	}
	float corner[4][3], mid[3];
	const float st[4][2] = {{lo[0], lo[1]}, {hi[0], lo[1]}, {hi[0], hi[1]}, {lo[0], hi[1]}};
	for (int c = 0; c < 4; c++)
		for (int j = 0; j < 3; j++)
			corner[c][j] = ax[0][j] + st[c][0] * ax[1][j] + st[c][1] * ax[2][j];
	for (int j = 0; j < 3; j++)
		mid[j] = ax[0][j] + (lo[0] + hi[0]) * 0.5f * ax[1][j] + (lo[1] + hi[1]) * 0.5f * ax[2][j];
	int added = 0;
	for (int c = 0; c < 4; c++) {
		const float *u = corner[c], *v = corner[(c + 1) & 3];
		float nr[3] = {u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]};
		float l = sqrtf(nr[0] * nr[0] + nr[1] * nr[1] + nr[2] * nr[2]);
		if (l < 1e-6f)
			continue; // a flat rectangle
		if (nr[0] * mid[0] + nr[1] * mid[1] + nr[2] * mid[2] < 0)
			l = -l;
		for (int j = 0; j < 3; j++)
			nr[j] /= l;
		int near = 0;
		for (int k = 0; k < nn && !near; k++)
			near = np[k][0] * nr[0] + np[k][1] * nr[1] + np[k][2] * nr[2] > w.bevels;
		if (near)
			continue;
		float *pl = np[nn + added++];
		memcpy(pl, nr, 12);
		pl[3] = nr[0] * origin[0] + nr[1] * origin[1] + nr[2] * origin[2] - 0.001f;
	}
	return added;
}

static void walk(int cell, const float origin[3], const float (*planes)[4], int n, int planes_id, uint8_t *surf_vis,
		 uint8_t *cell_vis, int depth)
{
	const cell_t *c = &w.cells[cell];
	w.cells[cell].planes_id = planes_id;
	cell_vis[cell] = 1;
	int occ[64][2], top = w.top, no = w.axis ? cell_occluders(c, origin, planes, n, occ, 64) : 0;
	if (c->tree >= 0 && c->tree < w.num_trees)
		mark_tree(c->tree, planes, n, all_planes(n), surf_vis);
	for (int g = c->first_group; g < c->first_group + c->num_groups && g < w.num_group_index; g++) {
		int gi = w.group_index[g];
		if (gi >= 0 && gi < w.num_groups && box_in_planes(w.groups[gi].mins, w.groups[gi].maxs, planes, n))
			mark_surfs(w.groups[gi].first_surf, w.groups[gi].num_surfs, planes, n, all_planes(n), surf_vis);
	}
	if (depth > 64) {
		w.top = top;
		return;
	}
	for (int i = c->first_portal; i < c->first_portal + c->num_portals && i < w.num_portals; i++) {
		portal_t *p = &w.portals[i];
		if (p->open || p->cell < 0 || p->cell >= w.num_cells || p->num_verts < 3 || p->first_vert < 0 ||
		    p->first_vert + p->num_verts > w.num_verts ||
		    origin[0] * p->normal[0] + origin[1] * p->normal[1] + origin[2] * p->normal[2] > p->dist)
			continue; // on the path, or facing away
		int64_t mask = box_planes(p->mins, p->maxs, planes, n, all_planes(n));
		if (mask < 0)
			continue; // its box is outside a plane: the whole winding is
		int behind = 0;
		for (int k = 0; k < no && !behind; k++)
			behind = hidden((const float (*)[3])w.verts[p->first_vert], p->num_verts, (const float (*)[4])w.stack[occ[k][0]], occ[k][1]);
		if (behind)
			continue;
		// first the view's near plane, 0.1 behind the camera (0x4e2ee0 with 0x4e4610's plane): a portal
		// wholly behind it leads nowhere, even with the camera on its plane
		float wa[MAX_WINDING][3], wb[MAX_WINDING][3], (*cur)[3] = wa, (*nxt)[3] = wb;
		int m = p->num_verts < MAX_WINDING ? p->num_verts : MAX_WINDING;
		if (w.axis) {
			const float *f = w.axis[0];
			float near[4] = {f[0], f[1], f[2], f[0] * origin[0] + f[1] * origin[1] + f[2] * origin[2] - 0.1f - 0.001f};
			m = clip_winding_eps((const float (*)[3])w.verts[p->first_vert], m, near, cur);
			if (!m)
				continue;
		} else
			memcpy(cur, w.verts[p->first_vert], m * 12);
		if (p->dist - (origin[0] * p->normal[0] + origin[1] * p->normal[1] + origin[2] * p->normal[2]) < 1) {
			// a cell walked with these same planes already marked all this one would: where many
			// portals share the camera's plane (mp_carentan's roof at z 268: 98 of them between
			// cells 0, 1, 6, 7, 13, 15) the original goes on through every path between them
			if (w.cells[p->cell].planes_id == planes_id)
				continue;
			if (++w.visits > MAX_VISITS)
				break;
			p->open = 1; // the camera on its plane: through it with these planes (0x4e2ee0)
			walk(p->cell, origin, planes, n, planes_id, surf_vis, cell_vis, depth + 1);
			p->open = 0;
			continue;
		}
		if (w.axis && w.far > 0) { // the far plane (0x4e4610: r_zfar or a cull fog's end)
			const float *f = w.axis[0];
			float fp[4] = {-f[0], -f[1], -f[2], -(f[0] * origin[0] + f[1] * origin[1] + f[2] * origin[2]) - w.far - 0.001f};
			m = clip_winding_eps((const float (*)[3])cur, m, fp, nxt);
			float (*t)[3] = cur;
			cur = nxt, nxt = t;
		}
		for (int k = 0; k < n && m >= 3; k++) {
			if (!(mask & (int64_t)1 << k))
				continue; // wholly in front of it: clipping changes nothing
			m = clip_winding(cur, m, planes[k], nxt);
			float (*t)[3] = cur;
			cur = nxt, nxt = t;
		}
		if (m < 3)
			continue;
		if (++w.visits > MAX_VISITS)
			break;
		float center[3] = {0, 0, 0}, np[MAX_WINDING + 5][4];
		for (int k = 0; k < m; k++)
			for (int j = 0; j < 3; j++)
				center[j] += cur[k][j] / m;
		int nn = 0;
		for (int k = 0; k < m; k++) { // through the camera and each edge, facing the winding
			const float *a = cur[k], *b = cur[(k + 1) % m];
			float u[3] = {a[0] - origin[0], a[1] - origin[1], a[2] - origin[2]}, v[3] = {b[0] - origin[0], b[1] - origin[1], b[2] - origin[2]};
			float nr[3] = {u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]};
			float l = sqrtf(nr[0] * nr[0] + nr[1] * nr[1] + nr[2] * nr[2]);
			if (l < 1e-4f)
				continue; // a degenerate edge
			for (int j = 0; j < 3; j++)
				nr[j] /= l;
			float d = nr[0] * origin[0] + nr[1] * origin[1] + nr[2] * origin[2];
			if (nr[0] * center[0] + nr[1] * center[1] + nr[2] * center[2] < d)
				for (int j = 0; j < 3; j++)
					nr[j] = -nr[j];
			np[nn][0] = nr[0], np[nn][1] = nr[1], np[nn][2] = nr[2];
			np[nn][3] = nr[0] * origin[0] + nr[1] * origin[1] + nr[2] * origin[2] - 0.001f;
			nn++;
		}
		if (nn < 3)
			continue; // a sliver left of the portal: nothing to see through it
		nn += bevel_planes(cur, m, origin, np, nn);
		if (w.far > 0 && n > 0) // the far plane goes on into every cell: the caller's last
			memcpy(np[nn++], planes[n - 1], sizeof np[0]);
		p->open = 1;
		walk(p->cell, origin, (const float (*)[4])np, nn, ++w.planes_id, surf_vis, cell_vis, depth + 1);
		p->open = 0;
	}
	w.top = top;
}

static int camera_cell(const float origin[3])
{
	int num = 0;
	for (int guard = 0; num >= 0 && num < w.num_nodes && guard < 4096; guard++) {
		const int32_t *nd = &w.nodes[num * 9];
		const float *pl = &w.planes[nd[0] * 4];
		num = origin[0] * pl[0] + origin[1] * pl[1] + origin[2] * pl[2] - pl[3] <= 0 ? nd[2] : nd[1];
	}
	int leaf = -1 - num;
	return leaf >= 0 && leaf < w.num_leafs ? w.leafs[leaf * 9 + 6] : -1;
}

int R_CellsMark(const float origin[3], const float (*axis)[3], const float (*planes)[4], int n, float far, uint8_t *surf_vis,
		uint8_t *cell_vis)
{
	if (!w.num_cells || Cvar_Get("r_noportals", "0", 0)->integer == 2) // 2: everything (a test knob)
		return 0;
	int cell = camera_cell(origin);
	if (cell < 0 || cell >= w.num_cells)
		return 0;
	memset(surf_vis, 0, w.num_surfs);
	memset(cell_vis, 0, w.num_cells);
	w.frame++, w.visits = 0, w.top = 0, w.axis = axis, w.far = far;
	w.bevels = Cvar_Get("r_portalbevels", "0.7", CVAR_ARCHIVE)->value;
	if (Cvar_Get("r_noportals", "0", 0)->integer) { // only the camera's cell
		cell_vis[cell] = 1;
		if (w.cells[cell].tree >= 0)
			mark_tree(w.cells[cell].tree, planes, n, all_planes(n), surf_vis);
		return 1;
	}
	walk(cell, origin, planes, n, ++w.planes_id, surf_vis, cell_vis, 0);
	// the walk follows every path through the portals; from some spots (a camera grazing carentan's
	// roof portals) they number in the millions, and the original grinds through them. Past
	// MAX_VISITS ours stops and the frame draws everything in the frustum instead (the depth buffer
	// hides the rest): cheaper there than the walk
	return w.visits <= MAX_VISITS;
}

int R_CellsInBox(const float mins[3], const float maxs[3], int *out, int max)
{
	int n = 0;
	for (int i = 0; i < w.num_cells && n < max; i++) {
		const cell_t *c = &w.cells[i];
		if (mins[0] <= c->maxs[0] && maxs[0] >= c->mins[0] && mins[1] <= c->maxs[1] && maxs[1] >= c->mins[1] &&
		    mins[2] <= c->maxs[2] && maxs[2] >= c->mins[2])
			out[n++] = i;
	}
	return n;
}
