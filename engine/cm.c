// libcod1 engine: collision model. Written against CoDMP.exe 1.1 (Ghidra): CMod_Load* 0x418ff0-0x419c90,
// CM_PointContents 0x421f00, CM_TestBoxInBrush 0x422630, CM_PositionTest 0x422d30,
// CM_TraceThroughBrush 0x4230c0, CM_TraceThroughTree 0x424230, CM_Trace 0x424530.
// Float operations keep the original's order: player movement must match it exactly.
// Curved patches: cm_patch.c, terrain: cm_terrain.c. Entities: temp box/capsule models and
// transformed traces (CM_TempBoxModel 0x41a420, CM_TransformedBoxTrace 0x424b80). Sight traces at the end.
#include "cm_local.h"
#include "common.h"
#include "q_math.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define MAX_POSITION_LEAFS 1024

enum { L_MATERIALS = 0, L_PLANES = 2, L_BRUSHSIDES = 3, L_BRUSHES = 4, L_NODES = 20, L_LEAFS = 21,
       L_LEAFBRUSHES = 22, L_LEAFSURFACES = 23, L_COLLISION_SURFACES = 24, L_COLLISION_VERTS = 25,
       L_COLLISION_INDICES = 26, L_MODELS = 27, L_VISIBILITY = 28, L_ENTITIES = 29, NUM_LUMPS = 33 };

typedef struct {
	int surface_flags, contents;
} material_t;

typedef struct {
	const cplane_t *plane;
	int material;
} side_t;

typedef struct {
	int contents;
	float mins[3], maxs[3]; // the six axial sides
	int num_sides;          // the others
	const side_t *sides;
	int checkcount;
	int16_t axial_material[6]; // mins x,y,z then maxs x,y,z
} brush_t;

typedef struct {
	int first_brush, num_brushes; // into cm.leafbrushes
	int first_surface, num_surfaces; // into cm.leafsurfaces
	int cluster, area; // -1: none
} leaf_t;

// a curved patch or a piece of terrain (lump 24)
typedef struct {
	int checkcount, material, contents;
	float bounds[2][3];
	patch_collide_t *pc; // a curve, or
	terrain_collide_t *tc; // terrain
} cpatch_t;

typedef struct {
	const cplane_t *plane;
	int children[2]; // < 0: leaf -1-child
} node_t;

typedef struct {
	float mins[3], maxs[3];
	leaf_t leaf; // submodels: one leaf holding all their brushes
} cmodel_t;

static struct {
	material_t *materials;
	cplane_t *planes;
	side_t *sides;
	brush_t *brushes;
	node_t *nodes;
	leaf_t *leafs;
	int *leafbrushes, *leafsurfaces;
	cpatch_t *patches;
	cmodel_t *models;
	int num_materials, num_planes, num_brushes, num_nodes, num_leafs, num_leafbrushes, num_leafsurfaces,
	    num_patches, num_models;
	leaf_t box_leaf; // the temp box/capsule model: one brush, cm.brushes[num_brushes]
	float box_mins[3], box_maxs[3];
	char *entity_string; // lump 29, NUL-terminated copy; the server parses it (GetEntityToken)
	uint8_t *vis; // lump 28: num_clusters rows of cluster_bytes, bit c of row r: c seen from r
	int num_clusters, cluster_bytes;
	// areas (0x419560: the leafs' highest + 1): open portal counts between two areas (both ways),
	// each area's flood number (areas joined through open portals share one) and its flood pass
	int num_areas, *area_portals, flood_valid;
	struct { int num, valid; } *areas;
} cm;
int cm_checkcount;
cvar_t *cm_player_curve_clip, *cm_no_curves;



/*
==============================================================================
loading
==============================================================================
*/

static const void *lump(const uint8_t *f, int len, int i, int rec, int *count)
{
	uint32_t l, o;
	memcpy(&l, f + 8 + i * 8, 4);
	memcpy(&o, f + 12 + i * 8, 4);
	if (o > (uint32_t)len || l > (uint32_t)len - o || l % rec)
		return NULL;
	*count = l / rec;
	return f + o;
}

static void flood_area_r(int area, int num) // 0x422110
{
	if (cm.areas[area].valid == cm.flood_valid) {
		if (cm.areas[area].num == num)
			return;
		Com_Error("FloodArea_r: reflooded");
	}
	cm.areas[area].num = num, cm.areas[area].valid = cm.flood_valid;
	for (int i = 0; i < cm.num_areas; i++)
		if (cm.area_portals[area * cm.num_areas + i] > 0)
			flood_area_r(i, num);
}

static void flood_area_connections(void) // 0x422190: a new pass, each unflooded area a new number
{
	cm.flood_valid++;
	for (int i = 0, num = 0; i < cm.num_areas; i++)
		if (cm.areas[i].valid != cm.flood_valid)
			flood_area_r(i, ++num);
}

// n areas, every portal closed: each its own flood
void CM_InitAreas(int n)
{
	free(cm.area_portals);
	free(cm.areas);
	cm.num_areas = n;
	cm.area_portals = calloc((size_t)n * n + 1, sizeof *cm.area_portals);
	cm.areas = calloc((size_t)n + 1, sizeof *cm.areas);
	flood_area_connections();
}

static char cm_path[256]; // the map loaded, and the paks it came from
static int cm_pak_gen;
static void *cm_file; // its file, kept for the renderer (CM_TakeMapFile)
static int cm_file_len;

void CM_FreeMap(void)
{
	cm_path[0] = 0;
	FS_FreeFile(cm_file);
	cm_file = NULL, cm_file_len = 0;
	free(cm.materials);
	free(cm.planes);
	free(cm.sides);
	free(cm.brushes);
	free(cm.nodes);
	free(cm.leafs);
	free(cm.leafbrushes);
	free(cm.leafsurfaces);
	for (int i = 0; i < cm.num_patches; i++) {
		CM_FreePatchCollide(cm.patches[i].pc);
		CM_FreeTerrainCollide(cm.patches[i].tc);
	}
	free(cm.patches);
	free(cm.models);
	free(cm.entity_string);
	free(cm.vis);
	free(cm.area_portals);
	free(cm.areas);
	memset(&cm, 0, sizeof cm);
}

// curved patches and terrain, and the leafs' lists of them
static int load_patches(const uint8_t *f, int len)
{
	int n = 0, nverts = 0, nindices = 0;
	const int32_t *ls = lump(f, len, L_LEAFSURFACES, 4, &cm.num_leafsurfaces);
	const uint8_t *in = lump(f, len, L_COLLISION_SURFACES, 16, &n);
	const float(*verts)[3] = lump(f, len, L_COLLISION_VERTS, 12, &nverts);
	const int16_t *indices = lump(f, len, L_COLLISION_INDICES, 2, &nindices);
	if (!ls || !in || !verts || !indices)
		return 0;
	cm.leafsurfaces = calloc(cm.num_leafsurfaces + 1, sizeof *cm.leafsurfaces);
	for (int i = 0; i < cm.num_leafsurfaces; i++) {
		if ((uint32_t)ls[i] >= (uint32_t)n)
			return 0;
		cm.leafsurfaces[i] = ls[i];
	}
	cm.patches = calloc(n + 1, sizeof *cm.patches);
	cm.num_patches = n;
	for (int i = 0; i < n; i++, in += 16) {
		int16_t material, a, b; // terrain: a = vertex count, b = index count; curve: width, height
		int32_t first, second; // terrain: first vertex, first index; curve: max error, first vertex
		memcpy(&material, in, 2);
		memcpy(&a, in + 4, 2);
		memcpy(&b, in + 6, 2);
		memcpy(&first, in + 8, 4);
		memcpy(&second, in + 12, 4);
		cpatch_t *p = &cm.patches[i];
		if (material < 0 || material >= cm.num_materials)
			return 0;
		p->material = material;
		p->contents = cm.materials[material].contents;
		if (in[2]) { // terrain: indices relative to its first vertex
			if (first < 0 || a < 0 || second < 0 || (int64_t)first + a > nverts ||
			    (int64_t)second + (uint16_t)b > nindices)
				return 0;
			p->tc = CM_GenerateTerrainCollide((uint16_t)b, indices + second, a, verts + first, p->bounds);
			if (!p->tc)
				return 0;
			continue;
		}
		if (second < 0 || a < 0 || b < 0 || (int64_t)second + a * b > nverts)
			return 0;
		p->pc = CM_GeneratePatchCollide(a, b, first, verts + second, p->bounds);
		if (!p->pc)
			return 0;
	}
	return 1;
}

static int load(const uint8_t *f, int len)
{
	int n = 0, nsides = 0, nbrushes = 0;
	const uint8_t *in;

	if (!(in = lump(f, len, L_MATERIALS, 72, &n)) || !n)
		return 0;
	cm.materials = calloc(n, sizeof *cm.materials);
	cm.num_materials = n;
	for (int i = 0; i < n; i++)
		memcpy(&cm.materials[i], in + i * 72 + 64, 8);

	const float *pl = lump(f, len, L_PLANES, 16, &n);
	if (!pl || !n)
		return 0;
	cm.planes = calloc(n, sizeof *cm.planes);
	cm.num_planes = n;
	for (int i = 0; i < n; i++, pl += 4) {
		cplane_t *p = &cm.planes[i];
		memcpy(p->normal, pl, 12);
		p->dist = pl[3];
		p->signbits = (p->normal[0] < 0) | (p->normal[1] < 0) << 1 | (p->normal[2] < 0) << 2;
		p->type = p->normal[0] == 1.0f ? 0 : p->normal[1] == 1.0f ? 1 : p->normal[2] == 1.0f ? 2 : 3;
	}

	// brushes: num_sides + material; their sides run on in order, the first six axial
	// (min then max per axis, an f32 coordinate in place of the plane index)
	const uint16_t *br = lump(f, len, L_BRUSHES, 4, &nbrushes);
	const uint32_t *bs = lump(f, len, L_BRUSHSIDES, 8, &nsides);
	if (!br || !bs || nsides < 6 * nbrushes)
		return 0;
	const uint32_t *bs_end = bs + 2 * nsides;
	cm.brushes = calloc(nbrushes + 1, sizeof *cm.brushes); // +1: the temp box (entities)
	cm.sides = calloc(nsides - 6 * nbrushes + 1, sizeof *cm.sides);
	cm.num_brushes = nbrushes;
	side_t *side = cm.sides;
	for (int i = 0; i < nbrushes; i++, br += 2) {
		brush_t *b = &cm.brushes[i];
		if (br[0] < 6 || bs + 2 * br[0] > bs_end ||
		    br[1] >= cm.num_materials)
			return 0;
		for (int axis = 0; axis < 3; axis++)
			for (int end = 0; end < 2; end++, bs += 2) {
				memcpy(end ? &b->maxs[axis] : &b->mins[axis], bs, 4);
				if (bs[1] >= (uint32_t)cm.num_materials)
					return 0;
				b->axial_material[end * 3 + axis] = bs[1];
			}
		b->num_sides = br[0] - 6;
		b->sides = side;
		for (int s = 0; s < b->num_sides; s++, side++, bs += 2) {
			if (bs[0] >= (uint32_t)cm.num_planes || bs[1] >= (uint32_t)cm.num_materials)
				return 0;
			side->plane = &cm.planes[bs[0]];
			side->material = bs[1];
		}
		b->contents = cm.materials[br[1]].contents & 0xdfff7ffb;
	}

	const int32_t *nd = lump(f, len, L_NODES, 36, &n);
	if (!nd || !n)
		return 0;
	cm.nodes = calloc(n, sizeof *cm.nodes);
	cm.num_nodes = n;
	const int32_t *lf = lump(f, len, L_LEAFS, 36, &cm.num_leafs);
	const int32_t *lb = lump(f, len, L_LEAFBRUSHES, 4, &cm.num_leafbrushes);
	if (!lf || !cm.num_leafs || !lb)
		return 0;
	for (int i = 0; i < n; i++, nd += 9) {
		if ((uint32_t)nd[0] >= (uint32_t)cm.num_planes)
			return 0;
		cm.nodes[i].plane = &cm.planes[nd[0]];
		for (int j = 0; j < 2; j++) {
			int c = nd[1 + j];
			if (c >= n || -1 - c >= cm.num_leafs)
				return 0;
			cm.nodes[i].children[j] = c;
		}
	}

	cm.leafs = calloc(cm.num_leafs, sizeof *cm.leafs);
	for (int i = 0; i < cm.num_leafs; i++, lf += 9) {
		if (lf[4] < 0 || lf[5] < 0 || (int64_t)lf[4] + lf[5] > cm.num_leafbrushes || lf[2] < 0 || lf[3] < 0)
			return 0;
		cm.leafs[i] = (leaf_t){lf[4], lf[5], lf[2], lf[3], (int16_t)lf[0], (int16_t)lf[1]};
		if (cm.leafs[i].area >= cm.num_areas)
			cm.num_areas = cm.leafs[i].area + 1;
	}
	CM_InitAreas(cm.num_areas);
	cm.leafbrushes = calloc(cm.num_leafbrushes + 1, sizeof *cm.leafbrushes);
	for (int i = 0; i < cm.num_leafbrushes; i++) {
		if ((uint32_t)lb[i] >= (uint32_t)nbrushes)
			return 0;
		cm.leafbrushes[i] = lb[i];
	}

	if (!load_patches(f, len))
		return 0;
	for (int i = 0; i < cm.num_leafs; i++)
		if ((int64_t)cm.leafs[i].first_surface + cm.leafs[i].num_surfaces > cm.num_leafsurfaces)
			return 0;

	// models: bounds grown by 1; submodels collide as one leaf over their brush range,
	// which the leafbrush list doesn't hold: append it
	const int32_t *md = lump(f, len, L_MODELS, 48, &n);
	if (!md || !n)
		return 0;
	cm.models = calloc(n, sizeof *cm.models);
	cm.num_models = n;
	int extra = 0;
	for (int i = 1; i < n; i++)
		extra += md[i * 12 + 11];
	cm.leafbrushes = realloc(cm.leafbrushes, (cm.num_leafbrushes + extra + 1) * sizeof *cm.leafbrushes);
	int next = cm.num_leafbrushes;
	for (int i = 0; i < n; i++, md += 12) {
		cmodel_t *m = &cm.models[i];
		float b[6];
		memcpy(b, md, sizeof b);
		for (int k = 0; k < 3; k++) {
			m->mins[k] = b[k] - 1.0f;
			m->maxs[k] = b[3 + k] + 1.0f;
		}
		if (!i)
			continue;
		if (md[10] < 0 || md[11] < 0 || (int64_t)md[10] + md[11] > nbrushes)
			return 0;
		if (md[8] < 0 || md[9] < 0 || (int64_t)md[8] + md[9] > cm.num_leafsurfaces)
			return 0;
		m->leaf = (leaf_t){next, md[11], md[8], md[9], -1, -1}; // the original reads 8/9 as leaf surfaces
		for (int j = 0; j < md[11]; j++)
			cm.leafbrushes[next++] = md[10] + j;
	}
	// CM_InitBoxHull: the spare brush and leaf brush slot become the temp box model
	brush_t *box = &cm.brushes[nbrushes];
	box->contents = -1;
	for (int i = 0; i < 6; i++)
		box->axial_material[i] = -1;
	cm.leafbrushes[next] = nbrushes;
	cm.box_leaf = (leaf_t){next, 1, 0, 0, -1, -1};

	int ents = 0; // the entity string: own NUL-terminated copy (the lump isn't the file's end)
	const char *es = lump(f, len, L_ENTITIES, 1, &ents);
	int vis_len = 0; // the PVS: the server's snapshot cull (mp_neuville has none: all visible)
	const int32_t *vis = lump(f, len, L_VISIBILITY, 1, &vis_len);
	if (vis && vis_len >= 8 && vis[0] > 0 && vis[1] > 0 && (int64_t)vis[0] * vis[1] + 8 <= vis_len) {
		cm.num_clusters = vis[0], cm.cluster_bytes = vis[1];
		cm.vis = malloc((size_t)vis[0] * vis[1]);
		memcpy(cm.vis, vis + 2, (size_t)vis[0] * vis[1]);
	}
	cm.entity_string = malloc(ents + 1);
	if (es)
		memcpy(cm.entity_string, es, ents);
	cm.entity_string[ents] = 0;
	return 1;
}

const char *CM_EntityString(void) { return cm.entity_string ? cm.entity_string : ""; }

int CM_LoadMap(const char *path)
{
	CM_FreeMap();
	cm_no_curves = Cvar_Get("cm_noCurves", "0", CVAR_CHEAT);
	cm_player_curve_clip = Cvar_Get("cm_playerCurveClip", "1", CVAR_ARCHIVE | CVAR_CHEAT);
	void *buf;
	int len = FS_ReadFile(path, &buf);
	if (len < 0)
		return 0;
	uint32_t version;
	int ok = len >= 8 + NUM_LUMPS * 8 && !memcmp(buf, "IBSP", 4) &&
		 (memcpy(&version, (char *)buf + 4, 4), version == 59) && load(buf, len);
	if (!ok) {
		FS_FreeFile(buf);
		Com_Printf("CM_LoadMap: %s: bad file\n", path);
		CM_FreeMap();
	} else
		SDL_strlcpy(cm_path, path, sizeof cm_path), cm_pak_gen = FS_PakGeneration(), cm_file = buf, cm_file_len = len;
#ifdef DEDICATED
	FS_FreeFile(cm_file), cm_file = NULL; // no renderer
#endif
	return ok;
}

void *CM_TakeMapFile(int *len)
{
	void *f = cm_file;
	*len = cm_file_len;
	cm_file = NULL, cm_file_len = 0;
	return f;
}

int CM_LoadMapCached(const char *path)
{
	return (cm_path[0] && !strcmp(cm_path, path) && cm_pak_gen == FS_PakGeneration()) || CM_LoadMap(path);
}

int CM_NumInlineModels(void) { return cm.num_models; }

void CM_ModelBounds(int model, float mins[3], float maxs[3])
{
	memcpy(mins, cm.models[model].mins, 12);
	memcpy(maxs, cm.models[model].maxs, 12);
}

/*
==============================================================================
point and box queries
==============================================================================
*/

static int point_leaf(const float p[3])
{
	int num = 0;
	while (num >= 0) {
		const node_t *n = &cm.nodes[num];
		const cplane_t *pl = n->plane;
		float d = pl->type < 3 ? p[pl->type] - pl->dist : DotProduct(pl->normal, p) - pl->dist;
		num = n->children[d < 0];
	}
	return -1 - num;
}

static const leaf_t *model_leaf(int model)
{
	if (model == CM_BOX_MODEL || model == CM_CAPSULE_MODEL)
		return &cm.box_leaf;
	if (model < 0 || model >= cm.num_models)
		Com_Error("CM: bad model handle %d", model);
	return &cm.models[model].leaf;
}

int CM_PointContents(const float p[3], int model)
{
	const leaf_t *leaf = model ? model_leaf(model) : &cm.leafs[point_leaf(p)];
	int contents = 0;
	for (int k = 0; k < leaf->num_brushes; k++) {
		const brush_t *b = &cm.brushes[cm.leafbrushes[leaf->first_brush + k]];
		int i;
		for (i = 0; i < 3; i++)
			if (p[i] < b->mins[i] || p[i] > b->maxs[i])
				break;
		if (i < 3)
			continue;
		for (i = 0; i < b->num_sides; i++)
			if (DotProduct(p, b->sides[i].plane->normal) - b->sides[i].plane->dist > 0)
				break;
		if (i == b->num_sides)
			contents |= b->contents;
	}
	return contents;
}

// 1: box in front of the plane, 2: behind, 3: both
static int box_on_plane_side(const float mins[3], const float maxs[3], const cplane_t *p)
{
	float front[3], back[3];
	for (int i = 0; i < 3; i++) {
		int neg = p->signbits >> i & 1;
		front[i] = neg ? mins[i] : maxs[i];
		back[i] = neg ? maxs[i] : mins[i];
	}
	return (DotProduct(p->normal, front) >= p->dist) | (DotProduct(p->normal, back) < p->dist) << 1;
}

typedef struct {
	int count;
	int list[MAX_POSITION_LEAFS];
	float bounds[2][3];
} leaflist_t;

static void box_leafs(leaflist_t *ll, int num)
{
	while (num >= 0) {
		const node_t *n = &cm.nodes[num];
		int s = box_on_plane_side(ll->bounds[0], ll->bounds[1], n->plane);
		if (s == 1)
			num = n->children[0];
		else if (s == 2)
			num = n->children[1];
		else {
			box_leafs(ll, n->children[0]);
			num = n->children[1];
		}
	}
	if (ll->count < MAX_POSITION_LEAFS)
		ll->list[ll->count++] = -1 - num;
}

typedef struct {
	int count, max, *list, last;
	float mins[3], maxs[3];
} boxleafs_t;

static void boxleafs_r(boxleafs_t *bl, int num)
{
	while (num >= 0) {
		const node_t *n = &cm.nodes[num];
		int s = box_on_plane_side(bl->mins, bl->maxs, n->plane);
		if (s == 1)
			num = n->children[0];
		else if (s == 2)
			num = n->children[1];
		else {
			boxleafs_r(bl, n->children[0]);
			num = n->children[1];
		}
	}
	int leaf = -1 - num; // CM_StoreLeafs 0x421ca0
	if (cm.leafs[leaf].cluster != -1)
		bl->last = leaf;
	if (bl->count < bl->max)
		bl->list[bl->count++] = leaf;
}

// the leafs the box touches, up to max (CM_BoxLeafnums 0x421e10); *last: the last of them with a
// cluster, also past max
int CM_BoxLeafnums(const float mins[3], const float maxs[3], int *list, int max, int *last)
{
	boxleafs_t bl = {0, max, list, 0, {mins[0], mins[1], mins[2]}, {maxs[0], maxs[1], maxs[2]}};
	boxleafs_r(&bl, 0);
	*last = bl.last;
	return bl.count;
}

int CM_LeafCluster(int leaf) { return cm.leafs[leaf].cluster; }
int CM_LeafArea(int leaf) { return cm.leafs[leaf].area; }

// the leaf p is in (Q3's CM_PointLeafnum_r: the back child when behind a plane)
// ponytail: float plane distance; the original's precision at a point exactly on a plane unchecked
int CM_PointLeafnum(const float p[3])
{
	if (!cm.num_nodes)
		return 0;
	int num = 0;
	while (num >= 0) {
		const node_t *n = &cm.nodes[num];
		const cplane_t *pl = n->plane;
		float d = pl->normal[0] * p[0] + pl->normal[1] * p[1] + pl->normal[2] * p[2] - pl->dist;
		num = n->children[d < 0];
	}
	return -1 - num;
}

// the PVS row of cluster (Q3's CM_ClusterPVS): a row of all bits set without a PVS or for -1
const uint8_t *CM_ClusterPVS(int cluster)
{
	static uint8_t all[4096];
	if (!cm.vis || cluster < 0 || cluster >= cm.num_clusters) {
		if (!all[0])
			memset(all, 0xff, sizeof all);
		return all;
	}
	return cm.vis + (size_t)cluster * cm.cluster_bytes;
}

// SV_InPVS's lookup (0x455a40): no vis data: NULL (all visible); a cluster out of range: the first row
const uint8_t *CM_ClusterPVSRow(int cluster)
{
	if (!cm.vis)
		return NULL;
	return cluster >= 0 && cluster < cm.num_clusters ? cm.vis + (size_t)cluster * cm.cluster_bytes : cm.vis;
}

// 0x4222b0: the same flood (no portal state check against num_areas, as the original)
int CM_AreasConnected(int a1, int a2)
{
	return a1 >= 0 && a2 >= 0 && cm.areas[a1].num == cm.areas[a2].num;
}

// AdjustAreaPortalState 0x4221e0: a door's two areas, its open count up or down, then refloods
void CM_AdjustAreaPortalState(int a1, int a2, int open)
{
	if (a1 < 0 || a2 < 0)
		return;
	if (a1 >= cm.num_areas || a2 >= cm.num_areas)
		Com_Error("CM_AdjustAreaPortalState: bad area number");
	int *p12 = &cm.area_portals[a1 * cm.num_areas + a2], *p21 = &cm.area_portals[a2 * cm.num_areas + a1];
	if (open)
		++*p12, ++*p21;
	else if (*p21) {
		--*p12, --*p21;
		if (*p21 < 0)
			Com_Error("CM_AdjustAreaPortalState: negative reference count");
	}
	flood_area_connections();
}

/*
==============================================================================
traces
==============================================================================
*/

// Brush planes follow CM_TraceThroughBrush's x87 code (Windows, 53-bit): d1 is stored as a float,
// d2 stays in a register; the capsule's start point and the pushed-out plane distance too.
// Dot products sum z, y, then x. See docs/quirks.md "Floating point".
static double dot_zyx(const double v[3], const float n[3])
{
	return v[2] * n[2] + v[1] * n[1] + v[0] * n[0];
}

// signed distances of the trace's start and end from a brush plane, the shape pushed out
static void side_dists(const work_t *tw, const cplane_t *pl, float *d1, double *d2)
{
	const float *n = pl->normal;
	double s[3], e[3];
	if (tw->capsule) { // test the end cap facing the plane
		double dist = (double)pl->dist + tw->radius;
		int down = (double)tw->sphere_offset[2] * n[2] + (double)tw->sphere_offset[1] * n[1] +
				   (double)tw->sphere_offset[0] * n[0] > 0;
		for (int i = 0; i < 3; i++) {
			s[i] = down ? (double)tw->start[i] - tw->sphere_offset[i] : (double)tw->start[i] + tw->sphere_offset[i];
			e[i] = (float)(down ? (double)tw->end[i] - tw->sphere_offset[i] : (double)tw->end[i] + tw->sphere_offset[i]);
		}
		*d1 = (float)(dot_zyx(s, n) - dist);
		*d2 = dot_zyx(e, n) - dist;
	} else { // the pushed-out distance and d2 in registers, d1 stored (0x423650)
		const float *o = tw->offsets[pl->signbits], *a = tw->start, *b = tw->end;
		double dist = pl->dist - (((double)o[2] * n[2] + (double)o[0] * n[0]) + (double)o[1] * n[1]);
		*d1 = (float)((((double)a[1] * n[1] + (double)a[0] * n[0]) + (double)n[2] * a[2]) - dist);
		*d2 = (((double)b[1] * n[1] + (double)n[2] * b[2]) + (double)b[0] * n[0]) - dist;
	}
}

typedef struct {
	float enter, leave;
	int end_inside; // the end point is behind every plane so far
	int clipped;    // a plane where the trace enters was found
	float normal[3];
	int material;
} clip_t;

// one brush plane against the move; 0 when the move can't touch the brush
static int clip_plane(clip_t *c, float d1, double d2, const float normal[3], int material)
{
	if (d1 > 0.0f) {
		float denom = (float)(d1 - d2);
		if (d2 > 0) {
			if (denom <= 0.0f || d2 >= SURFACE_CLIP_EPSILON)
				return 0;
			c->end_inside = 0;
		}
		double lim = (double)d1 - SURFACE_CLIP_EPSILON;
		if ((double)c->enter * denom < lim) {
			c->enter = (float)(lim / denom);
			if (c->leave <= c->enter)
				return 0;
		} else if (c->clipped)
			return 1;
		c->clipped = 1;
		memcpy(c->normal, normal, sizeof c->normal);
		c->material = material;
	} else if (d2 > 0) {
		double denom = d1 - d2;
		c->end_inside = 0;
		if (c->leave * denom < d1) {
			c->leave = (float)(d1 / denom);
			if (c->leave <= c->enter)
				return 0;
		}
	}
	return 1;
}

static void trace_brush(work_t *tw, const brush_t *b)
{
	clip_t c = {.enter = 0.0f, .leave = tw->trace.fraction, .end_inside = 1};
	const float *ext = tw->capsule ? tw->sphere_extents : tw->maxs;
	for (int pass = 0; pass < 2; pass++) {
		float sign = pass ? 1.0f : -1.0f;
		const float *bound = pass ? b->maxs : b->mins;
		for (int axis = 0; axis < 3; axis++) {
			float d1 = (float)(((double)tw->start[axis] - bound[axis]) * sign - ext[axis]);
			double d2 = ((double)tw->end[axis] - bound[axis]) * sign - ext[axis];
			float n[3] = {0, 0, 0};
			n[axis] = sign;
			if (!clip_plane(&c, d1, d2, n, b->axial_material[pass * 3 + axis]))
				return;
		}
	}
	for (int i = 0; i < b->num_sides; i++) {
		float d1;
		double d2;
		side_dists(tw, b->sides[i].plane, &d1, &d2);
		if (!clip_plane(&c, d1, d2, b->sides[i].plane->normal, b->sides[i].material))
			return;
	}
	tw->trace.contents = b->contents;
	if (!c.clipped) {
		tw->trace.startsolid = 1;
		if (c.end_inside) {
			tw->trace.allsolid = 1;
			tw->trace.fraction = 0.0f;
		}
		return;
	}
	tw->trace.fraction = c.enter;
	memcpy(tw->trace.normal, c.normal, sizeof c.normal);
	tw->trace.material = c.material;
	tw->trace.surface_flags = c.material >= 0 ? cm.materials[c.material].surface_flags : 0;
}

// can the swept volume touch the box? Point traces also get a separating-axis test.
static int may_intersect_box(const work_t *tw, const float mins[3], const float maxs[3])
{
	for (int i = 0; i < 3; i++)
		if (maxs[i] < tw->bounds[0][i] || tw->bounds[1][i] < mins[i])
			return 0;
	if (!tw->is_point)
		return 1;
	float size[3], cdelta[3], tsize[3];
	for (int i = 0; i < 3; i++) {
		size[i] = maxs[i] - mins[i];
		cdelta[i] = (tw->end[i] + tw->start[i]) - (maxs[i] + mins[i]);
		tsize[i] = tw->bounds[1][i] - tw->bounds[0][i];
	}
	for (int a = 0; a < 3; a++) {
		int b = (a + 1) % 3, c = (a + 2) % 3;
		float cr = tw->delta[b] * cdelta[c] - tw->delta[c] * cdelta[b];
		float proj = size[b] * tsize[c] + size[c] * tsize[b];
		if (proj * proj < cr * cr)
			return 0;
	}
	return 1;
}

static void trace_leaf(work_t *tw, const leaf_t *leaf)
{
	for (int i = 0; i < leaf->num_brushes; i++) {
		brush_t *b = &cm.brushes[cm.leafbrushes[leaf->first_brush + i]];
		if (b->checkcount == cm_checkcount)
			continue;
		b->checkcount = cm_checkcount;
		if (!(tw->contents & b->contents))
			continue;
		trace_brush(tw, b);
		if (tw->trace.fraction == 0.0f)
			return;
	}
	for (int i = 0; i < leaf->num_surfaces && !cm_no_curves->integer; i++) {
		cpatch_t *p = &cm.patches[cm.leafsurfaces[leaf->first_surface + i]];
		if (p->checkcount == cm_checkcount)
			continue;
		p->checkcount = cm_checkcount;
		if (!(tw->contents & p->contents) || !may_intersect_box(tw, p->bounds[0], p->bounds[1]))
			continue;
		float old = tw->trace.fraction;
		if (p->pc)
			CM_TraceThroughPatchCollide(tw, p->pc);
		else
			CM_TraceThroughTerrainCollide(tw, p->tc);
		if (tw->trace.fraction < old) {
			tw->trace.surface_flags = cm.materials[p->material].surface_flags;
			tw->trace.contents = p->contents;
			tw->trace.material = p->material;
		}
		if (tw->trace.fraction == 0.0f)
			return;
	}
}

static void trace_tree(work_t *tw, int num, float p1f, float p2f, const float p1[3], const float p2[3])
{
	if (tw->trace.fraction <= p1f)
		return;
	if (num < 0) {
		trace_leaf(tw, &cm.leafs[-1 - num]);
		return;
	}
	const node_t *node = &cm.nodes[num];
	const cplane_t *pl = node->plane;
	float t1, t2, offset;
	if (pl->type < 3) {
		t1 = p1[pl->type] - pl->dist;
		t2 = p2[pl->type] - pl->dist;
		offset = tw->maxs[pl->type];
	} else {
		t1 = DotProduct(pl->normal, p1) - pl->dist;
		t2 = DotProduct(pl->normal, p2) - pl->dist;
		offset = tw->is_point ? 0.0f : 2048.0f;
	}
	if (t1 >= offset + 1.0f && t2 >= offset + 1.0f) {
		trace_tree(tw, node->children[0], p1f, p2f, p1, p2);
		return;
	}
	if (t1 < -1.0f - offset && t2 < -1.0f - offset) {
		trace_tree(tw, node->children[1], p1f, p2f, p1, p2);
		return;
	}
	// split into a near part up to frac and a far part from frac2, overlapping by the shape
	int side;
	float frac, frac2;
	if (t1 < t2) {
		float idist = 1.0f / (t1 - t2);
		side = 1;
		frac2 = (t1 + offset + SURFACE_CLIP_EPSILON) * idist;
		frac = (t1 - offset + SURFACE_CLIP_EPSILON) * idist;
	} else if (t2 < t1) {
		float idist = 1.0f / (t1 - t2);
		side = 0;
		frac2 = (t1 - offset - SURFACE_CLIP_EPSILON) * idist;
		frac = (t1 + offset + SURFACE_CLIP_EPSILON) * idist;
	} else {
		side = 0;
		frac = 1.0f;
		frac2 = 0.0f;
	}
	float mid[3];
	frac = frac < 0.0f ? 0.0f : frac > 1.0f ? 1.0f : frac;
	for (int i = 0; i < 3; i++)
		mid[i] = p1[i] + (p2[i] - p1[i]) * frac;
	trace_tree(tw, node->children[side], p1f, p1f + (p2f - p1f) * frac, p1, mid);
	frac2 = frac2 < 0.0f ? 0.0f : frac2 > 1.0f ? 1.0f : frac2;
	for (int i = 0; i < 3; i++)
		mid[i] = p1[i] + (p2[i] - p1[i]) * frac2;
	trace_tree(tw, node->children[side ^ 1], p1f + (p2f - p1f) * frac2, p2f, mid, p2);
}

// start position inside the brush? (its axial sides are covered by the bounds test)
static void test_brush(work_t *tw, const brush_t *b)
{
	for (int i = 0; i < 3; i++)
		if (tw->bounds[0][i] > b->maxs[i] || b->mins[i] > tw->bounds[1][i])
			return;
	for (int i = 0; i < b->num_sides; i++) {
		float d1;
		double d2;
		side_dists(tw, b->sides[i].plane, &d1, &d2);
		if (d1 > 0.0f)
			return;
	}
	tw->trace.allsolid = tw->trace.startsolid = 1;
	tw->trace.fraction = 0.0f;
	tw->trace.contents = b->contents;
}

static void test_leaf(work_t *tw, const leaf_t *leaf)
{
	for (int i = 0; i < leaf->num_brushes; i++) {
		brush_t *b = &cm.brushes[cm.leafbrushes[leaf->first_brush + i]];
		if (b->checkcount == cm_checkcount)
			continue;
		b->checkcount = cm_checkcount;
		if (!(tw->contents & b->contents))
			continue;
		test_brush(tw, b);
		if (tw->trace.allsolid)
			return;
	}
	for (int i = 0; i < leaf->num_surfaces && !cm_no_curves->integer; i++) {
		cpatch_t *p = &cm.patches[cm.leafsurfaces[leaf->first_surface + i]];
		if (p->checkcount == cm_checkcount)
			continue;
		p->checkcount = cm_checkcount;
		if (!(tw->contents & p->contents))
			continue;
		if (p->pc ? CM_PositionTestInPatchCollide(tw, p->pc) : CM_PositionTestInTerrainCollide(tw, p->tc)) {
			tw->trace.allsolid = tw->trace.startsolid = 1;
			tw->trace.fraction = 0.0f;
			return;
		}
	}
}

static void position_test(work_t *tw)
{
	leaflist_t ll;
	ll.count = 0;
	for (int i = 0; i < 3; i++) {
		ll.bounds[0][i] = tw->start[i] + tw->mins[i] - 1.0f;
		ll.bounds[1][i] = tw->start[i] + tw->maxs[i] + 1.0f;
	}
	cm_checkcount++;
	box_leafs(&ll, 0);
	cm_checkcount++;
	for (int i = 0; i < ll.count && !tw->trace.allsolid; i++)
		test_leaf(tw, &cm.leafs[ll.list[i]]);
}

// ---- entities: the temp box/capsule model (players, items), capsule against capsule

int CM_TempBoxModel(const float mins[3], const float maxs[3], int contents, int capsule)
{
	brush_t *box = &cm.brushes[cm.num_brushes];
	memcpy(cm.box_mins, mins, 12);
	memcpy(cm.box_maxs, maxs, 12);
	memcpy(box->mins, mins, 12);
	memcpy(box->maxs, maxs, 12);
	box->contents = contents;
	return capsule ? CM_CAPSULE_MODEL : CM_BOX_MODEL;
}

static const brush_t *box_brush(void) { return &cm.brushes[cm.num_brushes]; }

static float normalize2(const float v[3], float out[3])
{
	float len = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
	if (len == 0.0f) {
		out[0] = out[1] = out[2] = 0;
		return 0;
	}
	float il = 1.0f / len;
	for (int i = 0; i < 3; i++)
		out[i] = v[i] * il;
	return len;
}

// the other capsule (the temp box model) as center, radius and the half height of its cylinder
static void box_capsule(float center[3], float *radius, float *halfheight)
{
	float half[3];
	for (int i = 0; i < 3; i++) {
		center[i] = (cm.box_mins[i] + cm.box_maxs[i]) * 0.5f;
		half[i] = cm.box_maxs[i] - center[i];
	}
	*radius = half[0] > half[2] ? half[2] : half[0];
	*halfheight = half[2] - *radius;
}

static void start_solid(work_t *tw)
{
	tw->trace.allsolid = tw->trace.startsolid = 1;
	tw->trace.fraction = 0.0f;
}

static float dist2(const float a[3], const float b[3])
{
	float d[3] = {a[0] - b[0], a[1] - b[1], a[2] - b[2]};
	return DotProduct(d, d);
}

static void test_capsule_in_capsule(work_t *tw)
{
	float top[3], bottom[3], center[3], p[3], radius, hh;
	for (int i = 0; i < 3; i++) {
		top[i] = tw->start[i] + tw->sphere_offset[i];
		bottom[i] = tw->start[i] - tw->sphere_offset[i];
	}
	box_capsule(center, &radius, &hh);
	float r2 = (tw->radius + radius) * (tw->radius + radius);
	memcpy(p, center, 12);
	for (int end = 0; end < 2; end++) { // the other capsule's two end spheres against ours
		p[2] = end ? center[2] - hh : center[2] + hh;
		if (dist2(p, top) < r2)
			start_solid(tw);
		if (dist2(p, bottom) < r2)
			start_solid(tw);
	}
	float z = tw->start[2] - center[2], ch = hh + tw->halfheight - tw->radius;
	if (z <= ch && z >= -ch) { // the cylinders side by side
		p[2] = 0;
		top[2] = 0;
		if (dist2(top, p) < r2)
			start_solid(tw);
	}
}

// a box trace against a capsule: swap the roles, the capsule moves against our box
static void flip_box_capsule(work_t *tw)
{
	float center[3], radius, hh;
	box_capsule(center, &radius, &hh);
	for (int i = 0; i < 3; i++) {
		tw->start[i] -= center[i];
		tw->end[i] -= center[i];
	}
	tw->capsule = 1;
	tw->radius = radius;
	tw->halfheight = hh + radius;
	tw->sphere_offset[0] = tw->sphere_offset[1] = 0;
	tw->sphere_offset[2] = hh;
	tw->sphere_extents[0] = tw->sphere_extents[1] = radius;
	tw->sphere_extents[2] = tw->halfheight;
	CM_TempBoxModel(tw->mins, tw->maxs, box_brush()->contents, 0);
}

// 1: no hit, go on
static int trace_sphere_sphere(work_t *tw, const float start[3], const float end[3], const float origin[3], float radius)
{
	float delta[3], normal[3];
	for (int i = 0; i < 3; i++)
		delta[i] = start[i] - origin[i];
	float r2 = (radius + tw->radius) * (radius + tw->radius), start_dist = DotProduct(delta, delta) - r2;
	if (start_dist <= 0.0f) {
		tw->trace.fraction = 0.0f;
		tw->trace.startsolid = 1;
		normalize2(delta, tw->trace.normal);
		tw->trace.contents = box_brush()->contents;
		if (dist2(end, origin) <= r2)
			tw->trace.allsolid = 1;
		return 0;
	}
	float dd = DotProduct(tw->delta, delta);
	if (dd >= 0.0f)
		return 1;
	float disc = dd * dd - tw->delta_len2 * start_dist;
	if (disc < 0.0f)
		return 1;
	float dist = normalize2(delta, normal);
	float enter = (-dd - (float)sqrt(disc)) / tw->delta_len2 + (dist * SURFACE_CLIP_EPSILON) / dd;
	if (enter < tw->trace.fraction) {
		tw->trace.fraction = enter > 0.0f ? enter : 0.0f;
		memcpy(tw->trace.normal, normal, 12);
		tw->trace.contents = box_brush()->contents;
		return 0;
	}
	return 1;
}

static int trace_cylinder_cylinder(work_t *tw, const float origin[3], float ch, float cr)
{
	float delta[3], normal[3];
	for (int i = 0; i < 3; i++)
		delta[i] = tw->start[i] - origin[i];
	float r2 = (cr + tw->radius) * (cr + tw->radius);
	float start_dist = delta[0] * delta[0] + delta[1] * delta[1] - r2;
	float hh = tw->halfheight - tw->radius + ch;
	if (start_dist <= 0.0f) {
		if (delta[2] > hh || delta[2] < -hh)
			return 1;
		tw->trace.fraction = 0.0f;
		tw->trace.startsolid = 1;
		delta[2] = 0;
		normalize2(delta, tw->trace.normal);
		tw->trace.contents = box_brush()->contents;
		float z = tw->end[2] - origin[2];
		if (z <= hh && z >= -hh)
			tw->trace.allsolid = 1;
		return 0;
	}
	float dd = tw->delta[0] * delta[0] + tw->delta[1] * delta[1];
	if (dd >= 0.0f)
		return 1;
	float len2 = tw->delta[0] * tw->delta[0] + tw->delta[1] * tw->delta[1], disc = dd * dd - len2 * start_dist;
	if (disc < 0.0f)
		return 1;
	delta[2] = 0;
	float dist = normalize2(delta, normal), eps = (dist * SURFACE_CLIP_EPSILON) / dd;
	float hit = (-dd - (float)sqrt(disc)) / len2 + eps;
	if (!(tw->trace.fraction > hit))
		return 1;
	float z = ((hit - eps) * tw->delta[2] + tw->start[2]) - origin[2];
	if (z > hh || z < -hh)
		return 1;
	tw->trace.fraction = hit > 0.0f ? hit : 0.0f;
	memcpy(tw->trace.normal, normal, 12);
	tw->trace.contents = box_brush()->contents;
	return 0;
}

static void trace_capsule_capsule(work_t *tw)
{
	for (int i = 0; i < 3; i++)
		if (tw->bounds[0][i] > cm.box_maxs[i] + 1.0f || cm.box_mins[i] - 1.0f > tw->bounds[1][i])
			return;
	float st[3], sb[3], et[3], eb[3], center[3], top[3], bottom[3], radius, hh;
	for (int i = 0; i < 3; i++) {
		st[i] = tw->start[i] + tw->sphere_offset[i];
		sb[i] = tw->start[i] - tw->sphere_offset[i];
		et[i] = tw->end[i] + tw->sphere_offset[i];
		eb[i] = tw->end[i] - tw->sphere_offset[i];
	}
	box_capsule(center, &radius, &hh);
	memcpy(top, center, 12);
	memcpy(bottom, center, 12);
	top[2] += hh;
	bottom[2] -= hh;
	if (top[2] < sb[2]) { // we start above it: our bottom sphere against its top one
		if (!trace_sphere_sphere(tw, sb, eb, top, radius) || tw->delta[2] >= 0.0f)
			return;
	} else if (st[2] < bottom[2]) {
		if (!trace_sphere_sphere(tw, st, et, bottom, radius) || tw->delta[2] <= 0.0f)
			return;
	}
	if (trace_cylinder_cylinder(tw, center, hh, radius)) {
		if (top[2] < eb[2]) {
			if (sb[2] <= top[2])
				trace_sphere_sphere(tw, sb, eb, top, radius);
		} else if (et[2] < bottom[2] && bottom[2] <= st[2])
			trace_sphere_sphere(tw, st, et, bottom, radius);
	}
}

// the work for a trace of the box [mins,maxs] (or its capsule) centered on its middle
static void setup_work(work_t *w, const float start[3], const float end[3], const float mins[3], const float maxs[3],
		       int mask, int capsule, const float *sphere_offset)
{
	static const float zero[3];
	if (!mins)
		mins = zero;
	if (!maxs)
		maxs = zero;
	cm_checkcount++;
	work_t tw;
	memset(&tw, 0, sizeof tw);
	tw.trace.fraction = 1.0f;
	tw.trace.material = -1;
	tw.contents = mask;
	for (int i = 0; i < 3; i++) {
		float offset = (mins[i] + maxs[i]) * 0.5f;
		tw.mins[i] = mins[i] - offset;
		tw.maxs[i] = maxs[i] - offset;
		tw.start[i] = start[i] + offset;
		tw.end[i] = end[i] + offset;
		// x87: the original subtracts the stored start from end + offset still in a register
		tw.delta[i] = (float)(((double)end[i] + offset) - tw.start[i]);
	}
	tw.delta_len2 = DotProduct(tw.delta, tw.delta);
	tw.capsule = capsule;
	tw.radius = tw.maxs[0] <= tw.maxs[2] ? tw.maxs[0] : tw.maxs[2];
	tw.halfheight = tw.maxs[2];
	tw.sphere_offset[2] = tw.maxs[2] - tw.radius;
	if (sphere_offset) // a rotated entity's frame (CM_TransformedBoxTrace)
		memcpy(tw.sphere_offset, sphere_offset, 12);
	for (int k = 0; k < 8; k++)
		for (int i = 0; i < 3; i++)
			tw.offsets[k][i] = k >> i & 1 ? tw.maxs[i] : tw.mins[i];
	for (int i = 0; i < 3; i++) {
		int fwd = tw.start[i] < tw.end[i];
		const float *lo = fwd ? tw.start : tw.end, *hi = fwd ? tw.end : tw.start;
		if (capsule) {
			float t = fabsf(tw.sphere_offset[i]);
			tw.bounds[0][i] = lo[i] - t - tw.radius;
			tw.bounds[1][i] = t + hi[i] + tw.radius;
		} else {
			tw.bounds[0][i] = lo[i] + tw.mins[i];
			tw.bounds[1][i] = hi[i] + tw.maxs[i];
		}
	}
	*w = tw;
}

static void trace_model(trace_t *tr, const float start[3], const float end[3], const float mins[3], const float maxs[3],
			int model, int mask, int capsule, const float *sphere_offset)
{
	work_t tw;
	setup_work(&tw, start, end, mins, maxs, mask, capsule, sphere_offset);
	if (start[0] == end[0] && start[1] == end[1] && start[2] == end[2]) {
		if (model == CM_CAPSULE_MODEL) {
			if (tw.contents & box_brush()->contents) {
				if (capsule)
					test_capsule_in_capsule(&tw);
				else {
					flip_box_capsule(&tw);
					test_brush(&tw, box_brush());
				}
			}
		} else if (model)
			test_leaf(&tw, model_leaf(model));
		else
			position_test(&tw);
	} else {
		tw.is_point = tw.maxs[0] + tw.maxs[1] + tw.maxs[2] == 0.0f;
		if (capsule)
			for (int i = 0; i < 3; i++)
				tw.sphere_extents[i] = tw.radius + fabsf(tw.sphere_offset[i]);
		if (model == CM_CAPSULE_MODEL) {
			if (tw.contents & box_brush()->contents) {
				if (capsule)
					trace_capsule_capsule(&tw);
				else {
					flip_box_capsule(&tw);
					trace_brush(&tw, box_brush());
				}
			}
		} else if (model)
			trace_leaf(&tw, model_leaf(model));
		else
			trace_tree(&tw, 0, 0.0f, tw.trace.fraction, tw.start, tw.end);
	}
	for (int i = 0; i < 3; i++)
		tw.trace.endpos[i] = (float)(start[i] + (double)tw.delta[i] * tw.trace.fraction);
	*tr = tw.trace;
}

void CM_BoxTrace(trace_t *tr, const float start[3], const float end[3], const float mins[3], const float maxs[3],
		 int model, int mask, int capsule)
{
	trace_model(tr, start, end, mins, maxs, model, mask, capsule, NULL);
}

// a model placed at origin, turned by angles (doors, other players): the move in its frame, the
// box centered, the capsule's sphere offset turned along. Returns whether it is rotated (m).
static int model_frame(const float start[3], const float end[3], const float *mins, const float *maxs, int model,
		       const float origin[3], const float angles[3], float s[3], float e[3], float smins[3],
		       float smaxs[3], float off[3], float m[3][3])
{
	static const float zero[3];
	off[0] = off[1] = off[2] = 0;
	if (!mins)
		mins = zero;
	if (!maxs)
		maxs = zero;
	for (int i = 0; i < 3; i++) {
		float o = (mins[i] + maxs[i]) * 0.5f;
		smins[i] = mins[i] - o;
		smaxs[i] = maxs[i] - o;
		s[i] = start[i] + o - origin[i];
		e[i] = end[i] + o - origin[i];
	}
	int rotated = model != CM_BOX_MODEL && (angles[0] != 0.0f || angles[1] != 0.0f || angles[2] != 0.0f);
	float radius = smaxs[2] < smaxs[0] ? smaxs[2] : smaxs[0], cyl = smaxs[2] - radius;
	if (rotated) { // CreateRotationMatrix: forward, -right, up
		const float d2r = (float)M_PI * 2 / 360;
		float sy = sinf(angles[1] * d2r), cy = cosf(angles[1] * d2r), sp = sinf(angles[0] * d2r),
		      cp = cosf(angles[0] * d2r), sr = sinf(angles[2] * d2r), cr = cosf(angles[2] * d2r);
		float f[3] = {cp * cy, cp * sy, -sp};
		float r[3] = {-1 * sr * sp * cy + -1 * cr * -sy, -1 * sr * sp * sy + -1 * cr * cy, -1 * sr * cp};
		float u[3] = {cr * sp * cy + -sr * -sy, cr * sp * sy + -sr * cy, cr * cp};
		for (int i = 0; i < 3; i++)
			m[0][i] = f[i], m[1][i] = -r[i], m[2][i] = u[i];
		float t[3];
		memcpy(t, s, 12);
		for (int i = 0; i < 3; i++)
			s[i] = m[i][0] * t[0] + m[i][1] * t[1] + m[i][2] * t[2];
		memcpy(t, e, 12);
		for (int i = 0; i < 3; i++)
			e[i] = m[i][0] * t[0] + m[i][1] * t[1] + m[i][2] * t[2];
		off[0] = m[0][2] * cyl;
		off[1] = -m[1][2] * cyl;
		off[2] = m[2][2] * cyl;
	} else
		off[2] = cyl;
	return rotated;
}

void CM_TransformedBoxTrace(trace_t *tr, const float start[3], const float end[3], const float mins[3],
			    const float maxs[3], int model, int mask, const float origin[3], const float angles[3],
			    int capsule)
{
	float s[3], e[3], smins[3], smaxs[3], off[3], m[3][3];
	int rotated = model_frame(start, end, mins, maxs, model, origin, angles, s, e, smins, smaxs, off, m);
	trace_t t;
	trace_model(&t, s, e, smins, smaxs, model, mask, capsule, off);
	if (rotated && t.fraction < 1.0f) { // the normal back to the world: the transposed matrix
		float n[3];
		memcpy(n, t.normal, 12);
		for (int i = 0; i < 3; i++)
			t.normal[i] = m[0][i] * n[0] + m[1][i] * n[1] + m[2][i] * n[2];
	}
	for (int i = 0; i < 3; i++)
		t.endpos[i] = start[i] + (end[i] - start[i]) * t.fraction;
	*tr = t;
}

/*
==============================================================================
sight traces: is anything in the way? (CM_BoxSightTrace 0x426130)
Brushes (0x4250c0) mirror the original's x87 code store by store: d1 is stored, d2 and the
crossing fractions stay in registers (double), enter/leave are stored.
==============================================================================
*/

// one plane against the move: 1 when the move misses the brush. The d1 > 0 side stores
// d1 - d2 and compares the unrounded fraction with leave; the other side keeps d1 - d2 unrounded
// and compares enter with the stored leave
static int sight_plane(float d1, double d2, float *enter, float *leave)
{
	if (d1 > 0.0f) {
		if (d2 > 0.0)
			return 1;
		float diff = (float)(d1 - d2);
		if (!((double)diff * *enter < d1))
			return 0;
		double q = (double)d1 / diff;
		*enter = (float)q;
		return !(q < *leave);
	}
	if (!(d2 > 0.0))
		return 0;
	double diff = d1 - d2;
	if (!(*leave * diff < d1))
		return 0;
	*leave = (float)(d1 / diff);
	return !(*enter < *leave);
}

// the brush's number + 1 when the move passes through it, else 0. No surface epsilon.
static int sight_brush(const work_t *tw, const brush_t *b)
{
	float enter = 0.0f, leave = 1.0f;
	const float *ext = tw->capsule ? tw->sphere_extents : tw->maxs, *s = tw->start, *e = tw->end;
	for (int side = 0; side < 2; side++) { // mins as (p - min) * -1, then maxs
		const float *m = side ? b->maxs : b->mins;
		double sign = side ? 1.0 : -1.0;
		for (int i = 0; i < 3; i++) {
			float d1 = (float)(((double)s[i] - m[i]) * sign - ext[i]);
			double d2 = ((double)e[i] - m[i]) * sign - ext[i];
			if (sight_plane(d1, d2, &enter, &leave))
				return 0;
		}
	}
	for (int i = 0; i < b->num_sides; i++) {
		const cplane_t *pl = b->sides[i].plane;
		const float *n = pl->normal;
		float d1;
		double d2;
		if (tw->capsule) { // the sphere nearer the plane
			const float *so = tw->sphere_offset;
			double dist = (double)pl->dist + tw->radius, p[3];
			double sgn = ((double)n[0] * so[0] + (double)so[1] * n[1]) + (double)so[2] * n[2] <= 0.0 ? 1.0 : -1.0;
			float q[3];
			for (int k = 0; k < 3; k++)
				p[k] = s[k] + sgn * so[k], q[k] = (float)(e[k] + sgn * so[k]);
			d1 = (float)(((p[0] * n[0] + p[2] * n[2]) + p[1] * n[1]) - dist);
			d2 = (((double)q[0] * n[0] + (double)q[2] * n[2]) + (double)q[1] * n[1]) - dist;
		} else {
			const float *o = tw->offsets[pl->signbits];
			double dist = pl->dist - (((double)o[2] * n[2] + (double)o[1] * n[1]) + (double)o[0] * n[0]);
			d1 = (float)((((double)s[1] * n[1] + (double)n[0] * s[0]) + (double)s[2] * n[2]) - dist);
			d2 = (((double)n[0] * e[0] + (double)e[1] * n[1]) + (double)e[2] * n[2]) - dist;
		}
		if (sight_plane(d1, d2, &enter, &leave))
			return 0;
	}
	return (int)(b - cm.brushes) + 1;
}

// patches and terrain: 0 when blocked (terrain: the trace on a copy, 0x421b80)
static int sight_collide(const work_t *tw, const cpatch_t *p)
{
	work_t t = *tw;
	if (p->pc)
		return CM_SightTraceThroughPatchCollide(&t, p->pc);
	t.trace.fraction = 1.0f;
	CM_TraceThroughTerrainCollide(&t, p->tc);
	return t.trace.fraction == 1.0f;
}

// 0x4255e0: brushes first, then curves and terrain (numbered after the brushes)
static int sight_leaf(const work_t *tw, const leaf_t *leaf)
{
	for (int i = 0; i < leaf->num_brushes; i++) {
		brush_t *b = &cm.brushes[cm.leafbrushes[leaf->first_brush + i]];
		if (b->checkcount == cm_checkcount)
			continue;
		b->checkcount = cm_checkcount;
		int hit;
		if (tw->contents & b->contents && (hit = sight_brush(tw, b)))
			return hit;
	}
	for (int i = 0; i < leaf->num_surfaces && !cm_no_curves->integer; i++) {
		int num = cm.leafsurfaces[leaf->first_surface + i];
		cpatch_t *p = &cm.patches[num];
		if (p->checkcount == cm_checkcount)
			continue;
		p->checkcount = cm_checkcount;
		if (tw->contents & p->contents && may_intersect_box(tw, p->bounds[0], p->bounds[1]) && !sight_collide(tw, p))
			return cm.num_brushes + num + 1;
	}
	return 0;
}

// 0x425e30: trace_tree without a fraction to stop at
static int sight_tree(const work_t *tw, int num, const float p1[3], const float p2[3])
{
	if (num < 0)
		return sight_leaf(tw, &cm.leafs[-1 - num]);
	const node_t *node = &cm.nodes[num];
	const cplane_t *pl = node->plane;
	float t1, t2, offset;
	if (pl->type < 3) {
		t1 = p1[pl->type] - pl->dist;
		t2 = p2[pl->type] - pl->dist;
		offset = tw->maxs[pl->type];
	} else {
		t1 = (p1[0] * pl->normal[0] + p1[2] * pl->normal[2] + p1[1] * pl->normal[1]) - pl->dist;
		t2 = (pl->normal[0] * p2[0] + p2[2] * pl->normal[2] + p2[1] * pl->normal[1]) - pl->dist;
		offset = tw->is_point ? 0.0f : 2048.0f;
	}
	if (t1 >= offset + 1.0f && t2 >= offset + 1.0f)
		return sight_tree(tw, node->children[0], p1, p2);
	if (t1 < -offset - 1.0f && t2 < -offset - 1.0f)
		return sight_tree(tw, node->children[1], p1, p2);
	int side = t1 < t2;
	float frac = 1.0f, frac2 = 0.0f;
	if (t1 != t2) {
		float idist = 1.0f / (t1 - t2);
		frac2 = side ? (offset + t1 + SURFACE_CLIP_EPSILON) * idist : ((t1 - offset) - SURFACE_CLIP_EPSILON) * idist;
		frac = side ? ((t1 - offset) + SURFACE_CLIP_EPSILON) * idist : (offset + t1 + SURFACE_CLIP_EPSILON) * idist;
	}
	float mid[3];
	frac = frac < 0.0f ? 0.0f : frac > 1.0f ? 1.0f : frac;
	for (int i = 0; i < 3; i++)
		mid[i] = (p2[i] - p1[i]) * frac + p1[i];
	int hit = sight_tree(tw, node->children[side], p1, mid);
	if (hit)
		return hit;
	frac2 = frac2 < 0.0f ? 0.0f : frac2 > 1.0f ? 1.0f : frac2;
	for (int i = 0; i < 3; i++)
		mid[i] = (p2[i] - p1[i]) * frac2 + p1[i];
	return sight_tree(tw, node->children[side ^ 1], mid, p2);
}

static int sight_model(int hint, const float start[3], const float end[3], const float mins[3], const float maxs[3],
		       int model, int mask, int capsule, const float *sphere_offset)
{
	work_t tw;
	setup_work(&tw, start, end, mins, maxs, mask, capsule, sphere_offset);
	tw.is_point = tw.maxs[0] + tw.maxs[1] + tw.maxs[2] == 0.0f;
	if (capsule)
		for (int i = 0; i < 3; i++)
			tw.sphere_extents[i] = tw.radius + fabsf(tw.sphere_offset[i]);
	if (model == CM_CAPSULE_MODEL) {
		if (!(mask & box_brush()->contents))
			return 0;
		if (!capsule) {
			flip_box_capsule(&tw);
			return sight_brush(&tw, box_brush());
		}
		// ponytail: capsule against capsule through the full trace (0x4259c0 has its own
		// tests without the surface epsilon); only differs right at the edge
		trace_capsule_capsule(&tw);
		return tw.trace.fraction < 1.0f ? -1 : 0;
	}
	if (model)
		return sight_leaf(&tw, model_leaf(model));
	if (hint > 0) { // the last hit first
		int hit = 0, n = hint - 1;
		if (n < cm.num_brushes)
			hit = sight_brush(&tw, &cm.brushes[n]);
		else if (n - cm.num_brushes < cm.num_patches) {
			const cpatch_t *p = &cm.patches[n - cm.num_brushes];
			if (!may_intersect_box(&tw, p->bounds[0], p->bounds[1]))
				return 1; // sic: "blocked" (by brush 0)
			hit = sight_collide(&tw, p); // sic: 1 means clear, read as blocked
		}
		if (hit)
			return hit;
	}
	return sight_tree(&tw, 0, tw.start, tw.end);
}

int CM_BoxSightTrace(int hint, const float start[3], const float end[3], const float mins[3], const float maxs[3],
		     int model, int mask, int capsule)
{
	return sight_model(hint, start, end, mins, maxs, model, mask, capsule, NULL);
}

// CM_TransformedBoxSightTrace 0x426750
int CM_TransformedBoxSightTrace(int hint, const float start[3], const float end[3], const float mins[3],
				const float maxs[3], int model, int mask, const float origin[3], const float angles[3],
				int capsule)
{
	float s[3], e[3], smins[3], smaxs[3], off[3], m[3][3];
	model_frame(start, end, mins, maxs, model, origin, angles, s, e, smins, smaxs, off, m);
	return sight_model(hint, s, e, smins, smaxs, model, mask, capsule, off);
}
