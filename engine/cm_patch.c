// libcod1 engine: curved patch collision. A patch's quadratic control grid is subdivided until flat
// within its own max error (stored per patch in the map), then every grid cell becomes one or two
// convex facets: a surface plane, border planes and axial/edge bevels, which box and capsule
// traces clip against like brushes. Behaviour of CoDMP.exe 1.1 (CM_GeneratePatchCollide 0x41c940,
// CM_PatchCollideFromGrid 0x41c120, CM_TraceThroughPatchCollide 0x41d210,
// CM_PositionTestInPatchCollide 0x41db90), the same algorithm as Quake 3's cm_patch.
#include "cm_local.h"
#include "common.h"
#include "q_math.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define MAX_GRID_SIZE 129
#define MAX_PATCH_PLANES 4096
#define MAX_FACETS 1024
#define MAX_BORDERS 32 // the original's array holds 26; bevels can't exceed it in practice
#define MAX_WINDING 68
#define PLANE_TRI_EPSILON 0.1f
#define WINDING_HUGE 131072.0f
#define EDGE_PUSH 4.0f
#define BEVEL_MIN_LENGTH 0.5f

typedef struct {
	float plane[4];
	int signbits;
} pplane_t;

typedef struct {
	int surface_plane, num_borders;
	int border_planes[MAX_BORDERS];
	int border_inward[MAX_BORDERS];
	int border_no_adjust[MAX_BORDERS];
} facet_t;

struct patch_collide_s {
	int num_planes, num_facets;
	pplane_t *planes;
	facet_t *facets;
};

typedef struct {
	int width, height, wrap_width, wrap_height;
	float points[MAX_GRID_SIZE][MAX_GRID_SIZE][3]; // [x][y]
} grid_t;

typedef struct {
	int n;
	float p[MAX_WINDING][3];
} winding_t;

// scratch for one patch at a time
static grid_t grid;
static int grid_planes[MAX_GRID_SIZE][MAX_GRID_SIZE][2];
static facet_t facets[MAX_FACETS];
static pplane_t planes[MAX_PATCH_PLANES];
static int num_planes;




/*
==============================================================================
grid
==============================================================================
*/

// x87 compares against double constants: within 0.1 on each axis
static int near(float a, float b) { double d = (double)a - b; return !(d < -0.1 || d > 0.1); }
static int same_point(const float a[3], const float b[3]) { return near(a[0], b[0]) && near(a[1], b[1]) && near(a[2], b[2]); }

// the first and last columns meet: the patch wraps around
static void set_wrap_width(void)
{
	int j;
	for (j = 0; j < grid.height; j++)
		if (!same_point(grid.points[0][j], grid.points[grid.width - 1][j]))
			break;
	grid.wrap_width = j == grid.height;
}

static int needs_subdivision(const float a[3], const float b[3], const float c[3], int max_error)
{
	float d[3];
	for (int i = 0; i < 3; i++)
		d[i] = a[i] + c[i] - (b[i] + b[i]);
	return (double)max_error < sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]) * 0.25;
}

// split every column triple that isn't flat enough in two, until all are
static void subdivide_columns(int max_error)
{
	for (int i = 0; i < grid.width - 2;) {
		int j;
		for (j = 0; j < grid.height; j++)
			if (needs_subdivision(grid.points[i][j], grid.points[i + 1][j], grid.points[i + 2][j], max_error))
				break;
		if (j == grid.height) {
			i += 2;
			continue;
		}
		if (grid.width + 2 > MAX_GRID_SIZE)
			break;
		for (j = 0; j < grid.height; j++) {
			float a[3], b[3], c[3];
			memcpy(a, grid.points[i][j], 12);
			memcpy(b, grid.points[i + 1][j], 12);
			memcpy(c, grid.points[i + 2][j], 12);
			for (int k = grid.width - 1; k > i + 1; k--)
				memcpy(grid.points[k + 2][j], grid.points[k][j], 12);
			for (int k = 0; k < 3; k++) {
				grid.points[i + 1][j][k] = (a[k] + b[k]) * 0.5f;
				grid.points[i + 3][j][k] = (b[k] + c[k]) * 0.5f;
				grid.points[i + 2][j][k] = (grid.points[i + 1][j][k] + grid.points[i + 3][j][k]) * 0.5f;
			}
		}
		grid.width += 2;
	}
}

static void remove_degenerate_columns(void)
{
	for (int i = 0; i < grid.width - 1; i++) {
		int j;
		for (j = 0; j < grid.height; j++)
			if (!same_point(grid.points[i][j], grid.points[i + 1][j]))
				break;
		if (j < grid.height)
			continue;
		for (j = 0; j < grid.height; j++)
			for (int k = i + 2; k < grid.width; k++)
				memcpy(grid.points[k - 1][j], grid.points[k][j], 12);
		grid.width--;
		i--; // check this column again
	}
}

static void transpose(void)
{
	int n = grid.width > grid.height ? grid.width : grid.height;
	for (int i = 0; i < n; i++)
		for (int j = i + 1; j < n; j++) {
			float t[3];
			memcpy(t, grid.points[i][j], 12);
			memcpy(grid.points[i][j], grid.points[j][i], 12);
			memcpy(grid.points[j][i], t, 12);
		}
	int t = grid.width;
	grid.width = grid.height;
	grid.height = t;
	t = grid.wrap_width;
	grid.wrap_width = grid.wrap_height;
	grid.wrap_height = t;
}

/*
==============================================================================
planes
==============================================================================
*/

static int signbits(const float n[3]) { return (n[0] < 0) | (n[1] < 0) << 1 | (n[2] < 0) << 2; }

// 0x41a540: the edges stored, the cross product and the distance summed in registers
static int plane_from_points(float plane[4], const float a[3], const float b[3], const float c[3])
{
	float d1[3], d2[3];
	for (int i = 0; i < 3; i++)
		d1[i] = b[i] - a[i], d2[i] = c[i] - a[i];
	plane[0] = (float)((double)d2[1] * d1[2] - (double)d2[2] * d1[1]);
	plane[1] = (float)((double)d2[2] * d1[0] - (double)d2[0] * d1[2]);
	plane[2] = (float)((double)d2[0] * d1[1] - (double)d2[1] * d1[0]);
	if (VectorNormalize(plane) == 0.0f)
		return 0;
	plane[3] = (float)(((double)plane[0] * a[0] + (double)a[1] * plane[1]) + (double)plane[2] * a[2]);
	return 1;
}

static int plane_equal(const float p[4], const float plane[4], int *flipped)
{
	if (fabs((double)p[0] - plane[0]) < 0.0001 && fabs((double)p[1] - plane[1]) < 0.0001 &&
	    fabs((double)p[2] - plane[2]) < 0.0001 && fabs((double)p[3] - plane[3]) < 0.02) {
		*flipped = 0;
		return 1;
	}
	if (fabs((double)p[0] + plane[0]) < 0.0001 && fabs((double)p[1] + plane[1]) < 0.0001 &&
	    fabs((double)p[2] + plane[2]) < 0.0001 && fabs((double)p[3] + plane[3]) < 0.02) {
		*flipped = 1;
		return 1;
	}
	return 0;
}

static int add_plane(const float plane[4])
{
	if (num_planes == MAX_PATCH_PLANES)
		Com_Error("MAX_PATCH_PLANES");
	memcpy(planes[num_planes].plane, plane, 16);
	planes[num_planes].signbits = signbits(plane);
	return num_planes++;
}

// an existing plane equal to this one (either facing), or a new one
static int find_plane2(const float plane[4], int *flipped)
{
	for (int i = 0; i < num_planes; i++)
		if (plane_equal(planes[i].plane, plane, flipped))
			return i;
	*flipped = 0;
	return add_plane(plane);
}

// the plane through three points; an existing one facing the same way within 0.1 of all three
static int find_plane(const float p1[3], const float p2[3], const float p3[3])
{
	const float *pts[3] = {p1, p2, p3};
	float plane[4];
	if (!plane_from_points(plane, p1, p2, p3))
		return -1;
	for (int i = 0; i < num_planes; i++) { // 0x41b000: sums in registers, compared to doubles
		const float *q = planes[i].plane;
		if (((double)plane[1] * q[1] + (double)plane[2] * q[2]) + (double)plane[0] * q[0] < 0)
			continue;
		int j;
		for (j = 0; j < 3; j++) {
			const float *t = pts[j];
			double d = (((double)t[2] * q[2] + (double)t[1] * q[1]) + (double)q[0] * t[0]) - q[3];
			if (d < -0.1 || d > 0.1)
				break;
		}
		if (j == 3)
			return i;
	}
	return add_plane(plane);
}

enum { SIDE_FRONT, SIDE_BACK, SIDE_ON };

static int point_side(const float p[3], int plane)
{
	if (plane == -1)
		return SIDE_ON;
	float d = DotProduct(p, planes[plane].plane) - planes[plane].plane[3];
	return d > PLANE_TRI_EPSILON ? SIDE_FRONT : d < -PLANE_TRI_EPSILON ? SIDE_BACK : SIDE_ON;
}

static int cell_plane(int i, int j, int tri)
{
	int p = grid_planes[i][j][tri];
	return p != -1 ? p : grid_planes[i][j][!tri];
}

enum { EDGE_BOTTOM, EDGE_RIGHT, EDGE_TOP, EDGE_LEFT, EDGE_DIAG_DESC, EDGE_DIAG_ASC };

// a plane standing on one edge of a grid cell, perpendicular to the cell's surface
static int edge_plane(int i, int j, int edge)
{
	static const struct {
		int tri, a[2], b[2], swap;
	} e[] = {
	    {0, {0, 0}, {1, 0}, 0}, // bottom
	    {0, {1, 0}, {1, 1}, 0}, // right
	    {1, {0, 1}, {1, 1}, 1}, // top: p2, p1
	    {1, {0, 0}, {0, 1}, 1}, // left: p2, p1
	    {0, {1, 1}, {0, 0}, 0}, // descending diagonal
	    {1, {0, 0}, {1, 1}, 0}, // ascending diagonal
	};
	int p = cell_plane(i, j, e[edge].tri);
	if (p < 0)
		return -1;
	const float *p1 = grid.points[i + e[edge].a[0]][j + e[edge].a[1]];
	const float *p2 = grid.points[i + e[edge].b[0]][j + e[edge].b[1]];
	float up[3];
	for (int k = 0; k < 3; k++)
		up[k] = p1[k] + EDGE_PUSH * planes[p].plane[k];
	return e[edge].swap ? find_plane(p2, p1, up) : find_plane(p1, p2, up);
}

enum { FACET_LOWER, FACET_UPPER, FACET_QUAD };

// which side of each border plane the facet's corners are on
static void set_border_inward(facet_t *f, int i, int j, int which)
{
	const float *pts[4];
	int n = 3;
	if (which == FACET_LOWER) {
		pts[0] = grid.points[i][j], pts[1] = grid.points[i + 1][j], pts[2] = grid.points[i + 1][j + 1];
	} else if (which == FACET_UPPER) {
		pts[0] = grid.points[i + 1][j + 1], pts[1] = grid.points[i][j + 1], pts[2] = grid.points[i][j];
	} else {
		pts[0] = grid.points[i][j], pts[1] = grid.points[i + 1][j], pts[2] = grid.points[i + 1][j + 1];
		pts[3] = grid.points[i][j + 1];
		n = 4;
	}
	for (int k = 0; k < f->num_borders; k++) {
		int front = 0, back = 0;
		for (int l = 0; l < n; l++) {
			int s = point_side(pts[l], f->border_planes[k]);
			front += s == SIDE_FRONT;
			back += s == SIDE_BACK;
		}
		if (front && !back)
			f->border_inward[k] = 1;
		else if (back && !front)
			f->border_inward[k] = 0;
		else if (!front && !back)
			f->border_planes[k] = -1;
		else // mixed sides
			f->border_inward[k] = 0;
	}
}

/*
==============================================================================
windings
==============================================================================
*/

static void base_winding(winding_t *w, const float n[3], float dist)
{
	float max = -WINDING_HUGE, org[3], vup[3] = {0, 0, 0}, vright[3];
	int x = -1;
	for (int i = 0; i < 3; i++) {
		float v = fabsf(n[i]);
		if (v > max)
			x = i, max = v;
	}
	if (x == -1)
		Com_Error("CM: no axis for a patch plane");
	vup[x == 2 ? 0 : 2] = 1.0f;
	float v = DotProduct(vup, n);
	for (int i = 0; i < 3; i++)
		vup[i] = vup[i] + -v * n[i];
	VectorNormalize(vup);
	for (int i = 0; i < 3; i++)
		org[i] = n[i] * dist;
	CrossProduct(vup, n, vright);
	for (int i = 0; i < 3; i++) {
		vup[i] *= WINDING_HUGE;
		vright[i] *= WINDING_HUGE;
	}
	w->n = 4;
	for (int i = 0; i < 3; i++) {
		w->p[0][i] = org[i] - vright[i];
		w->p[0][i] = w->p[0][i] + vup[i];
		w->p[1][i] = org[i] + vright[i];
		w->p[1][i] = w->p[1][i] + vup[i];
		w->p[2][i] = org[i] + vright[i];
		w->p[2][i] = w->p[2][i] - vup[i];
		w->p[3][i] = org[i] - vright[i];
		w->p[3][i] = w->p[3][i] - vup[i];
	}
}

// keeps the front side; 0 when nothing is left
static int chop_winding(winding_t *w, const float n[3], float dist, float eps)
{
	float dists[MAX_WINDING + 1];
	int sides[MAX_WINDING + 1], counts[3] = {0, 0, 0};
	for (int i = 0; i < w->n; i++) {
		float d = DotProduct(w->p[i], n) - dist;
		dists[i] = d;
		sides[i] = d > eps ? SIDE_FRONT : d < -eps ? SIDE_BACK : SIDE_ON;
		counts[sides[i]]++;
	}
	sides[w->n] = sides[0];
	dists[w->n] = dists[0];
	if (!counts[SIDE_FRONT])
		return 0;
	if (!counts[SIDE_BACK])
		return 1;
	winding_t f;
	f.n = 0;
	for (int i = 0; i < w->n; i++) {
		const float *p1 = w->p[i];
		if (sides[i] == SIDE_ON) {
			memcpy(f.p[f.n++], p1, 12);
			continue;
		}
		if (sides[i] == SIDE_FRONT)
			memcpy(f.p[f.n++], p1, 12);
		if (sides[i + 1] == SIDE_ON || sides[i + 1] == sides[i])
			continue;
		const float *p2 = w->p[(i + 1) % w->n];
		float t = dists[i] / (dists[i] - dists[i + 1]);
		for (int j = 0; j < 3; j++)
			f.p[f.n][j] = n[j] == 1.0f ? dist : n[j] == -1.0f ? -dist : p1[j] + t * (p2[j] - p1[j]);
		f.n++;
		if (f.n >= MAX_WINDING - 1)
			Com_Error("CM: patch winding overflow");
	}
	*w = f;
	return 1;
}

static void winding_bounds(const winding_t *w, float mins[3], float maxs[3])
{
	mins[0] = mins[1] = mins[2] = 99999;
	maxs[0] = maxs[1] = maxs[2] = -99999;
	for (int i = 0; i < w->n; i++)
		for (int j = 0; j < 3; j++) {
			if (w->p[i][j] < mins[j])
				mins[j] = w->p[i][j];
			if (w->p[i][j] > maxs[j])
				maxs[j] = w->p[i][j];
		}
}

/*
==============================================================================
facets
==============================================================================
*/

// a plane as the facet uses it: inward borders face the other way
static void facet_plane(int p, int inward, float out[4])
{
	for (int i = 0; i < 4; i++)
		out[i] = inward ? planes[p].plane[i] : -planes[p].plane[i];
}

static int validate_facet(const facet_t *f)
{
	float plane[4], bounds[2][3];
	winding_t w;
	if (f->surface_plane == -1)
		return 0;
	facet_plane(f->surface_plane, 1, plane);
	base_winding(&w, plane, plane[3]);
	for (int j = 0; j < f->num_borders; j++) {
		if (f->border_planes[j] == -1)
			return 0;
		facet_plane(f->border_planes[j], f->border_inward[j], plane);
		if (!chop_winding(&w, plane, plane[3], PLANE_TRI_EPSILON))
			return 0;
	}
	winding_bounds(&w, bounds[0], bounds[1]);
	for (int j = 0; j < 3; j++)
		if (bounds[1][j] - bounds[0][j] > WINDING_HUGE || bounds[0][j] >= WINDING_HUGE ||
		    bounds[1][j] <= -WINDING_HUGE)
			return 0; // a winding that couldn't be clipped down
	return 1;
}

static int border_has_plane(const facet_t *f, const float plane[4])
{
	int flipped;
	for (int i = 0; i < f->num_borders; i++)
		if (plane_equal(planes[f->border_planes[i]].plane, plane, &flipped))
			return 1;
	return 0;
}

static void add_border(facet_t *f, const float plane[4])
{
	int flipped;
	if (f->num_borders >= MAX_BORDERS - 1)
		return;
	f->border_planes[f->num_borders] = find_plane2(plane, &flipped);
	f->border_no_adjust[f->num_borders] = 0;
	f->border_inward[f->num_borders] = flipped;
	f->num_borders++;
}

// axial bevels around the facet, then edge bevels, then the surface itself as the last border
static void add_bevels(facet_t *f)
{
	float plane[4], mins[3], maxs[3];
	winding_t w;
	int flipped;

	facet_plane(f->surface_plane, 1, plane);
	base_winding(&w, plane, plane[3]);
	for (int j = 0; j < f->num_borders; j++) {
		if (f->border_planes[j] == f->surface_plane)
			continue;
		facet_plane(f->border_planes[j], f->border_inward[j], plane);
		if (!chop_winding(&w, plane, plane[3], PLANE_TRI_EPSILON))
			return;
	}
	winding_bounds(&w, mins, maxs);

	for (int axis = 0; axis < 3; axis++)
		for (int dir = -1; dir <= 1; dir += 2) {
			memset(plane, 0, sizeof plane);
			plane[axis] = (float)dir;
			plane[3] = dir == 1 ? maxs[axis] : -mins[axis];
			if (plane_equal(planes[f->surface_plane].plane, plane, &flipped) || border_has_plane(f, plane))
				continue;
			add_border(f, plane);
		}

	for (int j = 0; j < w.n; j++) {
		float vec[3];
		int next = (j + 1) % w.n;
		for (int k = 0; k < 3; k++)
			vec[k] = w.p[j][k] - w.p[next][k];
		if (VectorNormalize(vec) < BEVEL_MIN_LENGTH)
			continue;
		for (int k = 0; k < 3; k++) { // snap near-axial edges
			if (fabs((double)vec[k] - 1.0) < 0.0001 || fabs((double)vec[k] + 1.0) < 0.0001) {
				float s = fabs((double)vec[k] - 1.0) < 0.0001 ? 1.0f : -1.0f;
				vec[0] = vec[1] = vec[2] = 0;
				vec[k] = s;
				break;
			}
		}
		int k;
		for (k = 0; k < 3; k++)
			if (vec[k] == -1.0f || vec[k] == 1.0f)
				break;
		if (k < 3)
			continue; // axial edge: the axial bevels cover it
		for (int axis = 0; axis < 3; axis++)
			for (int dir = -1; dir <= 1; dir += 2) {
				float vec2[3] = {0, 0, 0};
				vec2[axis] = (float)dir;
				CrossProduct(vec, vec2, plane);
				if (VectorNormalize(plane) < BEVEL_MIN_LENGTH)
					continue;
				plane[3] = DotProduct(w.p[j], plane);
				// only if the whole winding is behind it
				int l, back = 0;
				for (l = 0; l < w.n; l++) {
					float d = DotProduct(w.p[l], plane) - plane[3];
					if (d > PLANE_TRI_EPSILON)
						break;
					if (d < -PLANE_TRI_EPSILON)
						back = 1;
				}
				if (l != w.n || !back || border_has_plane(f, plane))
					continue;
				if (f->num_borders >= MAX_BORDERS - 1)
					continue;
				int p = find_plane2(plane, &flipped);
				// a bevel that clips the winding away is invalid
				winding_t w2 = w;
				float np[4];
				facet_plane(p, flipped, np);
				if (!chop_winding(&w2, np, np[3], PLANE_TRI_EPSILON))
					continue;
				f->border_planes[f->num_borders] = p;
				f->border_no_adjust[f->num_borders] = 0;
				f->border_inward[f->num_borders] = flipped;
				f->num_borders++;
			}
	}

	f->border_planes[f->num_borders] = f->surface_plane;
	f->border_no_adjust[f->num_borders] = 0;
	f->border_inward[f->num_borders] = 1;
	f->num_borders++;
}

static void finish_facet(facet_t *f, int i, int j, int which, int *num_facets)
{
	set_border_inward(f, i, j, which);
	if (validate_facet(f)) {
		add_bevels(f);
		(*num_facets)++;
	}
}

static void collide_from_grid(patch_collide_t *pc)
{
	int num_facets = 0;
	num_planes = 0;
	for (int i = 0; i < grid.width - 1; i++)
		for (int j = 0; j < grid.height - 1; j++) {
			grid_planes[i][j][0] = find_plane(grid.points[i][j], grid.points[i + 1][j], grid.points[i + 1][j + 1]);
			grid_planes[i][j][1] = find_plane(grid.points[i + 1][j + 1], grid.points[i][j + 1], grid.points[i][j]);
		}

	for (int i = 0; i < grid.width - 1; i++)
		for (int j = 0; j < grid.height - 1; j++) {
			int b[4], noadj[4];
			// each edge borders the neighbouring cell's plane, or a plane standing on it
			b[EDGE_BOTTOM] = j > 0 ? grid_planes[i][j - 1][1]
					 : grid.wrap_height ? grid_planes[i][grid.height - 2][1]
							    : -1;
			noadj[EDGE_BOTTOM] = b[EDGE_BOTTOM] == grid_planes[i][j][0];
			if (b[EDGE_BOTTOM] == -1 || noadj[EDGE_BOTTOM])
				b[EDGE_BOTTOM] = edge_plane(i, j, EDGE_BOTTOM);

			b[EDGE_TOP] = j < grid.height - 2 ? grid_planes[i][j + 1][0]
				      : grid.wrap_height  ? grid_planes[i][0][0]
							  : -1;
			noadj[EDGE_TOP] = b[EDGE_TOP] == grid_planes[i][j][1];
			if (b[EDGE_TOP] == -1 || noadj[EDGE_TOP])
				b[EDGE_TOP] = edge_plane(i, j, EDGE_TOP);

			b[EDGE_LEFT] = i > 0 ? grid_planes[i - 1][j][0]
				       : grid.wrap_width ? grid_planes[grid.width - 2][j][0]
							 : -1;
			noadj[EDGE_LEFT] = b[EDGE_LEFT] == grid_planes[i][j][1];
			if (b[EDGE_LEFT] == -1 || noadj[EDGE_LEFT])
				b[EDGE_LEFT] = edge_plane(i, j, EDGE_LEFT);

			b[EDGE_RIGHT] = i < grid.width - 2 ? grid_planes[i + 1][j][1]
					: grid.wrap_width  ? grid_planes[0][j][1]
							   : -1;
			noadj[EDGE_RIGHT] = b[EDGE_RIGHT] == grid_planes[i][j][0];
			if (b[EDGE_RIGHT] == -1 || noadj[EDGE_RIGHT])
				b[EDGE_RIGHT] = edge_plane(i, j, EDGE_RIGHT);

			if (num_facets == MAX_FACETS)
				Com_Error("MAX_FACETS");
			facet_t *f = &facets[num_facets];
			memset(f, 0, sizeof *f);

			if (grid_planes[i][j][0] == grid_planes[i][j][1]) { // flat cell: one quad facet
				if (grid_planes[i][j][0] == -1)
					continue;
				f->surface_plane = grid_planes[i][j][0];
				f->num_borders = 4;
				static const int order[4] = {EDGE_BOTTOM, EDGE_RIGHT, EDGE_TOP, EDGE_LEFT};
				for (int k = 0; k < 4; k++) {
					f->border_planes[k] = b[order[k]];
					f->border_no_adjust[k] = noadj[order[k]];
				}
				finish_facet(f, i, j, FACET_QUAD, &num_facets);
				continue;
			}

			// two triangles, each bordered by the other's plane
			f->surface_plane = grid_planes[i][j][0];
			f->num_borders = 3;
			f->border_planes[0] = b[EDGE_BOTTOM];
			f->border_no_adjust[0] = noadj[EDGE_BOTTOM];
			f->border_planes[1] = b[EDGE_RIGHT];
			f->border_no_adjust[1] = noadj[EDGE_RIGHT];
			f->border_planes[2] = grid_planes[i][j][1];
			if (f->border_planes[2] == -1 && (f->border_planes[2] = b[EDGE_TOP]) == -1)
				f->border_planes[2] = edge_plane(i, j, EDGE_DIAG_DESC);
			finish_facet(f, i, j, FACET_LOWER, &num_facets);

			if (num_facets == MAX_FACETS)
				Com_Error("MAX_FACETS");
			f = &facets[num_facets];
			memset(f, 0, sizeof *f);
			f->surface_plane = grid_planes[i][j][1];
			f->num_borders = 3;
			f->border_planes[0] = b[EDGE_TOP];
			f->border_no_adjust[0] = noadj[EDGE_TOP];
			f->border_planes[1] = b[EDGE_LEFT];
			f->border_no_adjust[1] = noadj[EDGE_LEFT];
			f->border_planes[2] = grid_planes[i][j][0];
			if (f->border_planes[2] == -1 && (f->border_planes[2] = b[EDGE_BOTTOM]) == -1)
				f->border_planes[2] = edge_plane(i, j, EDGE_DIAG_ASC);
			finish_facet(f, i, j, FACET_UPPER, &num_facets);
		}

	pc->num_planes = num_planes;
	pc->num_facets = num_facets;
	pc->planes = malloc(num_planes * sizeof *pc->planes + 1);
	pc->facets = malloc(num_facets * sizeof *pc->facets + 1);
	memcpy(pc->planes, planes, num_planes * sizeof *pc->planes);
	memcpy(pc->facets, facets, num_facets * sizeof *pc->facets);
}

patch_collide_t *CM_GeneratePatchCollide(int width, int height, int max_error, const float (*points)[3],
					 float bounds[2][3])
{
	if (width <= 2 || height <= 2 || !(width & 1) || !(height & 1) || width > MAX_GRID_SIZE ||
	    height > MAX_GRID_SIZE)
		return NULL;
	grid.width = width;
	grid.height = height;
	grid.wrap_width = grid.wrap_height = 0;
	for (int i = 0; i < width; i++)
		for (int j = 0; j < height; j++)
			memcpy(grid.points[i][j], points[j * width + i], 12);

	// subdivide the columns, then the rows (transposed)
	set_wrap_width();
	subdivide_columns(max_error);
	remove_degenerate_columns();
	transpose();
	set_wrap_width();
	subdivide_columns(max_error);
	remove_degenerate_columns();

	for (int k = 0; k < 3; k++) {
		bounds[0][k] = 262144.0f;
		bounds[1][k] = -262144.0f;
	}
	for (int i = 0; i < grid.width; i++)
		for (int j = 0; j < grid.height; j++)
			for (int k = 0; k < 3; k++) {
				if (grid.points[i][j][k] < bounds[0][k])
					bounds[0][k] = grid.points[i][j][k];
				if (grid.points[i][j][k] > bounds[1][k])
					bounds[1][k] = grid.points[i][j][k];
			}
	patch_collide_t *pc = calloc(1, sizeof *pc);
	collide_from_grid(pc);
	for (int k = 0; k < 3; k++) {
		bounds[0][k] -= 1.0f;
		bounds[1][k] += 1.0f;
	}
	return pc;
}

void CM_FreePatchCollide(patch_collide_t *pc)
{
	if (pc) {
		free(pc->planes);
		free(pc->facets);
		free(pc);
	}
}

/*
==============================================================================
traces
==============================================================================
*/

// the plane pushed out by the trace's shape, and where start/end test against it
static void shape_plane(const work_t *tw, const float in[4], int box_border, int signbits_, float plane[4],
			float start[3], float end[3])
{
	memcpy(plane, in, 16);
	if (tw->capsule) {
		plane[3] += tw->radius;
		int down = DotProduct(plane, tw->sphere_offset) > 0.0f;
		for (int i = 0; i < 3; i++) {
			start[i] = down ? tw->start[i] - tw->sphere_offset[i] : tw->start[i] + tw->sphere_offset[i];
			if (end)
				end[i] = down ? tw->end[i] - tw->sphere_offset[i] : tw->end[i] + tw->sphere_offset[i];
		}
	} else {
		float offset = DotProduct(tw->offsets[signbits_], plane);
		if (box_border)
			plane[3] += fabsf(offset);
		else
			plane[3] -= offset;
		memcpy(start, tw->start, 12);
		if (end)
			memcpy(end, tw->end, 12);
	}
}

// one facet plane against the move; 0 when the move stays in front of it
static int check_facet_plane(const float plane[4], const float start[3], const float end[3], float *enter,
			     float *leave, int *hit)
{
	*hit = 0;
	// x87: the distances stay on the FPU stack
	double d1 = (double)start[0] * plane[0] + (double)start[1] * plane[1] +
			 (double)start[2] * plane[2] - plane[3];
	double d2 = (double)end[0] * plane[0] + (double)end[1] * plane[1] +
			 (double)end[2] * plane[2] - plane[3];
	if (d1 > 0.0f && (d2 >= SURFACE_CLIP_EPSILON || d2 >= d1))
		return 0;
	if (d1 <= 0.0f && d2 <= 0.0f)
		return 1;
	if (d1 > d2) { // entering
		float f = (float)((d1 - SURFACE_CLIP_EPSILON) / (d1 - d2));
		if (f < 0.0f)
			f = 0.0f;
		if (f > *enter) {
			*enter = f;
			*hit = 1;
		}
	} else { // leaving
		float f = (float)((d1 + SURFACE_CLIP_EPSILON) / (d1 - d2));
		if (f > 1.0f)
			f = 1.0f;
		if (f < *leave)
			*leave = f;
	}
	return 1;
}

// a point (bullets) against every plane once, then the facets whose surface it crosses inside the
// borders (CM_TracePointThroughPatchCollide 0x41cbd0); off when cm_playerCurveClip is 0.
// sight (0x41ce60): no fraction to beat, 0 at the first facet hit, else 1
static int trace_point(work_t *tw, const patch_collide_t *pc, int sight)
{
	if (!cm_player_curve_clip->integer)
		return 1;
	int front[MAX_PATCH_PLANES];
	float cross[MAX_PATCH_PLANES];
	const float *s = tw->start, *e = tw->end;
	for (int i = 0; i < pc->num_planes; i++) {
		const float *p = pc->planes[i].plane, *o = tw->offsets[pc->planes[i].signbits];
		double offset = ((double)o[2] * p[2] + (double)o[0] * p[0]) + (double)o[1] * p[1];
		float d1 = (float)((((double)p[0] * s[0] + (double)p[1] * s[1]) + (double)p[2] * s[2] - p[3]) + offset);
		double d2 = (((double)e[2] * p[2] + (double)p[0] * e[0]) + (double)e[1] * p[1] - p[3]) + offset;
		front[i] = d1 > 0.0f;
		if (d1 == d2)
			cross[i] = 99999.0f;
		else if ((cross[i] = (float)(d1 / (d1 - d2))) <= 0.0f)
			cross[i] = 99999.0f;
	}
	const facet_t *f = pc->facets;
	for (int i = 0; i < pc->num_facets; i++, f++) {
		if (!front[f->surface_plane])
			continue;
		float hit = cross[f->surface_plane];
		if (hit < 0.0f || (!sight && hit > tw->trace.fraction))
			continue;
		int j;
		for (j = 0; j < f->num_borders; j++) {
			int k = f->border_planes[j];
			if (front[k] ^ f->border_inward[j] ? cross[k] > hit : cross[k] < hit)
				break;
		}
		if (j < f->num_borders)
			continue;
		const float *p = pc->planes[f->surface_plane].plane, *o = tw->offsets[pc->planes[f->surface_plane].signbits];
		if (sight) {
			double offset = ((double)o[2] * p[2] + (double)o[1] * p[1]) + (double)o[0] * p[0];
			float d1 = (float)((((double)s[1] * p[1] + (double)s[2] * p[2]) + (double)p[0] * s[0] - p[3]) + offset);
			double d2 = (((double)e[0] * p[0] + (double)e[1] * p[1]) + (double)e[2] * p[2] - p[3]) + offset;
			double denom = d1 - d2;
			if (denom > 0 && ((double)d1 - SURFACE_CLIP_EPSILON) / denom < 1.0)
				return 0;
			continue;
		}
		// the hit, pushed off the surface
		double offset = ((double)o[2] * p[2] + (double)o[1] * p[1]) + (double)o[0] * p[0];
		double d1 = (((double)s[1] * p[1] + (double)s[2] * p[2]) + (double)p[0] * s[0] - p[3]) + offset;
		double d2 = (((double)e[0] * p[0] + (double)e[1] * p[1]) + (double)e[2] * p[2] - p[3]) + offset;
		tw->trace.fraction = (float)((d1 - SURFACE_CLIP_EPSILON) / (d1 - d2));
		if (tw->trace.fraction < 0.0f)
			tw->trace.fraction = 0.0f;
		memcpy(tw->trace.normal, p, 12);
	}
	return 1;
}

// CM_SightTraceThroughPatchCollide 0x41d710: 0 when blocked. Boxes never are: the facet loop runs
// with its entry fraction stuck at -1, so its "entered" test always fails (sic).
int CM_SightTraceThroughPatchCollide(work_t *tw, const patch_collide_t *pc)
{
	return tw->is_point ? trace_point(tw, pc, 1) : 1;
}

void CM_TraceThroughPatchCollide(work_t *tw, const patch_collide_t *pc)
{
	if (tw->is_point) {
		trace_point(tw, pc, 0);
		return;
	}
	const facet_t *f = pc->facets;
	for (int i = 0; i < pc->num_facets; i++, f++) {
		float enter = -1.0f, leave = tw->trace.fraction, plane[4], best[4] = {0, 0, 0, 0}, s[3], e[3];
		int hit, hitnum = -1;
		const pplane_t *p = &pc->planes[f->surface_plane];
		shape_plane(tw, p->plane, 0, p->signbits, plane, s, e);
		if (!check_facet_plane(plane, s, e, &enter, &leave, &hit))
			continue;
		if (hit)
			memcpy(best, plane, 16);
		int j;
		for (j = 0; j < f->num_borders; j++) {
			float bp[4];
			p = &pc->planes[f->border_planes[j]];
			for (int k = 0; k < 4; k++)
				bp[k] = f->border_inward[j] ? -p->plane[k] : p->plane[k];
			shape_plane(tw, bp, 1, p->signbits, plane, s, e);
			if (!check_facet_plane(plane, s, e, &enter, &leave, &hit))
				break;
			if (hit) {
				hitnum = j;
				memcpy(best, plane, 16);
			}
		}
		if (j < f->num_borders || hitnum == f->num_borders - 1)
			continue; // missed, or entered through the back of the surface
		if (enter < leave && enter >= 0.0f && enter < tw->trace.fraction) {
			tw->trace.fraction = enter;
			memcpy(tw->trace.normal, best, 12);
		}
	}
}

int CM_PositionTestInPatchCollide(const work_t *tw, const patch_collide_t *pc)
{
	if (tw->is_point)
		return 0;
	const facet_t *f = pc->facets;
	for (int i = 0; i < pc->num_facets; i++, f++) {
		float plane[4], s[3];
		const pplane_t *p = &pc->planes[f->surface_plane];
		shape_plane(tw, p->plane, 0, p->signbits, plane, s, NULL);
		if (s[0] * plane[0] + s[1] * plane[1] + s[2] * plane[2] - plane[3] > 0.0f)
			continue;
		int j;
		for (j = 0; j < f->num_borders; j++) {
			float bp[4];
			p = &pc->planes[f->border_planes[j]];
			for (int k = 0; k < 4; k++)
				bp[k] = f->border_inward[j] ? -p->plane[k] : p->plane[k];
			shape_plane(tw, bp, 1, p->signbits, plane, s, NULL);
			if (s[0] * plane[0] + s[1] * plane[1] + s[2] * plane[2] - plane[3] > 0.0f)
				break;
		}
		if (j == f->num_borders)
			return 1;
	}
	return 0;
}
