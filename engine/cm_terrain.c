// libcod1 engine: terrain collision. Terrain pieces are triangle lists without brushes; a capsule
// (a box is faked as one) collides as the one sphere of its two that faces the terrain: against
// each triangle's face, then against the spheres on its corners and the cylinders on its outer
// edges (edges between near-coplanar triangles are dropped). Behaviour of CoDMP.exe 1.1:
// CM_GenerateTerrainCollide 0x420030, the sphere trace 0x420ec0 and position test 0x4216b0.
#include "cm_local.h"
#include "common.h"
#include "q_math.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define MAX_TERRAIN_EDGES 65536
#define FRACTION_EPSILON 9.99999974738e-06f

typedef struct {
	int checkcount;
	float origin[3];
} tvert_t;

typedef struct {
	int checkcount;
	float origin[3], radial[2][3], axis[3], length;
} tedge_t;

typedef struct {
	float normal[3], dist;
	float edge[2][4]; // barycentric planes: edge[0] is 1 at the second corner, edge[1] at the third
	tvert_t *verts[3];
	tedge_t *edges[3]; // opposite corners 0, 1, 2
} tfacet_t;

struct terrain_collide_s {
	int num_facets, downward; // downward: faces only point down (a ceiling): test the upper sphere
	tfacet_t *facets;
	tvert_t *verts;
	tedge_t *edges;
};


static void plane_from_points(float plane[4], const float a[3], const float b[3], const float c[3])
{
	float d1[3], d2[3];
	for (int i = 0; i < 3; i++)
		d1[i] = b[i] - a[i], d2[i] = c[i] - a[i];
	plane[0] = (float)((double)d2[1] * d1[2] - (double)d2[2] * d1[1]);
	plane[1] = (float)((double)d2[2] * d1[0] - (double)d2[0] * d1[2]);
	plane[2] = (float)((double)d2[0] * d1[1] - (double)d2[1] * d1[0]);
	if (VectorNormalize(plane) != 0.0f)
		plane[3] = (float)((double)plane[0] * a[0] + (double)a[1] * plane[1] + (double)plane[2] * a[2]);
}

static void perpendicular(float dst[3], const float src[3])
{
	int pos = 0;
	float min = 1.0f, t[3] = {0, 0, 0};
	for (int i = 0; i < 3; i++)
		if (min > fabsf(src[i]))
			pos = i, min = fabsf(src[i]);
	t[pos] = 1.0f;
	// ProjectPointOnPlane 0x430b90: n * inv stored, its product with d in a register
	float inv = 1.0f / (float)((double)src[0] * src[0] + (double)src[1] * src[1] + (double)src[2] * src[2]);
	float d = src[pos] * inv;
	for (int i = 0; i < 3; i++)
		dst[i] = (float)(t[i] - (double)(src[i] * inv) * d);
	VectorNormalize(dst);
}

typedef struct {
	int16_t a, b, opposite;
} edge_t;

static edge_t edges[MAX_TERRAIN_EDGES];

static int find_edge(int n, int a, int b)
{
	for (int i = 0; i < n; i++)
		if ((edges[i].a == b && edges[i].b == a) || (edges[i].a == a && edges[i].b == b))
			return i;
	return -1;
}

terrain_collide_t *CM_GenerateTerrainCollide(int num_indices, const int16_t *idx, int num_verts, const float (*v)[3],
					     float bounds[2][3])
{
	if (num_indices % 3 || num_verts > 0xffff)
		return NULL;
	for (int i = 0; i < num_indices; i++)
		if (idx[i] < 0 || idx[i] >= num_verts)
			return NULL;

	// outer edges: each triangle edge once; an edge shared with a nearly coplanar triangle
	// that bends away is dropped
	int n = 0;
	for (int t = 0; t < num_indices; t += 3)
		for (int k = 0; k < 3; k++) {
			int a = idx[t + k], b = idx[t + (k + 1) % 3], c = idx[t + (k + 2) % 3];
			if (a == b)
				return NULL;
			int e = find_edge(n, a, b);
			if (e < 0) {
				if (n == MAX_TERRAIN_EDGES)
					return NULL;
				edges[n++] = (edge_t){a, b, c};
				continue;
			}
			const float *pa = v[a], *pb = v[b], *pc = v[c], *po = v[edges[e].opposite];
			float nx = (pb[1] - pc[1]) * (pa[2] - pc[2]) - (pb[2] - pc[2]) * (pa[1] - pc[1]);
			float ny = (pb[2] - pc[2]) * (pa[0] - pc[0]) - (pb[0] - pc[0]) * (pa[2] - pc[2]);
			float nz = (pb[0] - pc[0]) * (pa[1] - pc[1]) - (pb[1] - pc[1]) * (pa[0] - pc[0]);
			if (nx * (po[0] - pc[0]) + ny * (po[1] - pc[1]) + nz * (po[2] - pc[2]) > 0.0f) {
				float da = (po[0] - pa[0]) * (po[0] - pa[0]) + (po[1] - pa[1]) * (po[1] - pa[1]) +
					   (po[2] - pa[2]) * (po[2] - pa[2]);
				float m = (po[0] - pb[0]) * (po[0] - pb[0]) + (po[1] - pb[1]) * (po[1] - pb[1]) +
					  (po[2] - pb[2]) * (po[2] - pb[2]);
				if (m < da)
					m = da;
				if (nx * nx + ny * ny + nz * nz < m * 6.4000000854e-09f)
					edges[e] = edges[--n];
			}
		}

	// corner spheres: the ends of the outer edges
	int16_t *slot = malloc(num_verts * sizeof *slot + 2);
	for (int i = 0; i < num_verts; i++)
		slot[i] = -1;
	int nv = 0;
	for (int e = 0; e < n; e++) {
		if (slot[edges[e].a] < 0)
			slot[edges[e].a] = nv++;
		if (slot[edges[e].b] < 0)
			slot[edges[e].b] = nv++;
	}

	terrain_collide_t *tc = calloc(1, sizeof *tc);
	tc->num_facets = num_indices / 3;
	tc->facets = calloc(tc->num_facets + 1, sizeof *tc->facets);
	tc->verts = calloc(nv + 1, sizeof *tc->verts);
	tc->edges = calloc(n + 1, sizeof *tc->edges);
	int down = 0, up = 0;
	for (int t = 0; t < tc->num_facets; t++) {
		tfacet_t *f = &tc->facets[t];
		int i0 = idx[t * 3], i1 = idx[t * 3 + 1], i2 = idx[t * 3 + 2];
		const float *p0 = v[i0], *p1 = v[i1], *p2 = v[i2];
		float plane[4] = {0, 0, 0, 0};
		plane_from_points(plane, p0, p1, p2);
		memcpy(f->normal, plane, 12);
		f->dist = plane[3];
		if (f->normal[2] < -0.001f)
			down = 1;
		else if (f->normal[2] > 0.001f)
			up = 1;

		// barycentric planes: e1, e2 normalized, then the dual basis scaled by their lengths
		float e1[3], e2[3];
		for (int i = 0; i < 3; i++)
			e1[i] = p1[i] - p0[i], e2[i] = p2[i] - p0[i];
		float len1 = VectorNormalize(e1), len2 = VectorNormalize(e2);
		float d = (float)((double)e2[2] * e1[2] + (double)e2[1] * e1[1] + (double)e2[0] * e1[0]);
		float s = (float)(1.0 / (1.0 - (double)d * d));
		for (int i = 0; i < 3; i++)
			e1[i] = s * e1[i], e2[i] = s * e2[i];
		float nd = -d, il1 = 1.0f / len1, il2 = 1.0f / len2;
		for (int i = 0; i < 3; i++) {
			f->edge[0][i] = (float)(((double)nd * e2[i] + e1[i]) * il1);
			f->edge[1][i] = (float)(((double)nd * e1[i] + e2[i]) * il2);
		}
		for (int k = 0; k < 2; k++)
			f->edge[k][3] = (float)((double)f->edge[k][0] * p0[0] + (double)f->edge[k][2] * p0[2] +
						(double)f->edge[k][1] * p0[1]);

		int c[3] = {i0, i1, i2};
		for (int k = 0; k < 3; k++)
			f->verts[k] = slot[c[k]] < 0 ? NULL : &tc->verts[slot[c[k]]];
		int e;
		f->edges[0] = (e = find_edge(n, i2, i1)) < 0 ? NULL : &tc->edges[e];
		f->edges[1] = (e = find_edge(n, i0, i2)) < 0 ? NULL : &tc->edges[e];
		f->edges[2] = (e = find_edge(n, i1, i0)) < 0 ? NULL : &tc->edges[e];
	}
	tc->downward = down && !up;

	for (int k = 0; k < 3; k++) {
		bounds[0][k] = 262144.0f;
		bounds[1][k] = -262144.0f;
	}
	for (int i = 0; i < num_verts; i++) {
		for (int k = 0; k < 3; k++) {
			if (v[i][k] < bounds[0][k])
				bounds[0][k] = v[i][k];
			if (bounds[1][k] < v[i][k])
				bounds[1][k] = v[i][k];
		}
		if (slot[i] >= 0)
			memcpy(tc->verts[slot[i]].origin, v[i], 12);
	}
	free(slot);

	for (int e = 0; e < n; e++) {
		tedge_t *te = &tc->edges[e];
		const float *pa = v[edges[e].a], *pb = v[edges[e].b];
		memcpy(te->origin, pa, 12);
		for (int i = 0; i < 3; i++)
			te->axis[i] = pb[i] - pa[i];
		te->length = VectorNormalize(te->axis);
		perpendicular(te->radial[0], te->axis);
		const float *ax = te->axis, *r0 = te->radial[0];
		te->radial[1][0] = (float)((double)ax[1] * r0[2] - (double)ax[2] * r0[1]);
		te->radial[1][1] = (float)((double)ax[2] * r0[0] - (double)ax[0] * r0[2]);
		te->radial[1][2] = (float)((double)ax[0] * r0[1] - (double)ax[1] * r0[0]);
	}
	return tc;
}

void CM_FreeTerrainCollide(terrain_collide_t *tc)
{
	if (tc) {
		free(tc->facets);
		free(tc->verts);
		free(tc->edges);
		free(tc);
	}
}

/*
==============================================================================
traces
==============================================================================
*/

// barycentrics of p in the facet's triangle: 0 inside; bit 0 beyond the far edge, bits 1/2 behind
// the edges from corner 0
static int outside_mask(const tfacet_t *f, const float p[3])
{
	float b1 = p[2] * f->edge[0][2] + p[0] * f->edge[0][0] + p[1] * f->edge[0][1] - f->edge[0][3];
	float b2 = p[0] * f->edge[1][0] + p[1] * f->edge[1][1] + p[2] * f->edge[1][2] - f->edge[1][3];
	return (1.0f < b1 + b2) | (b1 < 0.0f) << 1 | (b2 < 0.0f) << 2;
}

// outside_mask for the face sweep's hit point, which stays in registers (0x4211a2): b1 is stored,
// b2 and the sum are not
static int face_mask(const tfacet_t *f, const double p[3])
{
	float b1 = (float)(((p[1] * f->edge[0][1] + p[0] * f->edge[0][0]) + p[2] * f->edge[0][2]) - f->edge[0][3]);
	double b2 = ((p[2] * f->edge[1][2] + p[1] * f->edge[1][1]) + p[0] * f->edge[1][0]) - f->edge[1][3];
	return (1.0 < b1 + b2) | (b1 < 0.0f) << 1 | (b2 < 0) << 2;
}

// the start sphere is behind the face but the other sphere of the capsule may reach through:
// does the capsule's axis cross the triangle?
static int axis_crosses(const tfacet_t *f, const float start[3], float d_start, float other, float r, float axis_len,
			int strict)
{
	float t = (-r - d_start) * (1.0f / f->normal[2]);
	float b1 = f->edge[0][2] * start[2] + f->edge[0][0] * start[0] + f->edge[0][1] * start[1] - f->edge[0][3];
	float b2 = f->edge[1][2] * start[2] + f->edge[1][0] * start[0] + f->edge[1][1] * start[1] - f->edge[1][3];
	float q1 = t * f->edge[0][2] + b1, q2;
	if (q1 >= 0.0f && (q2 = t * f->edge[1][2] + b2) >= 0.0f && (strict ? q1 + q2 < 1.0f : q1 + q2 <= 1.0f))
		return 1;
	t = r <= other ? (r - d_start) * (1.0f / f->normal[2]) : axis_len;
	q1 = t * f->edge[0][2] + b1;
	return q1 >= 0.0f && (q2 = t * f->edge[1][2] + b2) >= 0.0f && q1 + q2 <= 1.0f;
}

static void solid(work_t *tw, const float normal[3])
{
	memcpy(tw->trace.normal, normal, 12);
	tw->trace.fraction = 0.0f;
	tw->trace.startsolid = 1;
}

// The corner and edge sweeps follow the original's x87 code store by store (0x421522,
// 0x421286): values it keeps on the FPU stack are double here, its float stores are floats.
// They return 1 when the trace ends (start solid); solid_hit tells whether the facet's normal goes
// into the trace.
enum { SOLID_NONE, SOLID_FACE, SOLID_KEEP };
static int solid_hit;

static int sweep_corner(work_t *tw, tvert_t *v, float r)
{
	solid_hit = SOLID_NONE;
	if (!v || v->checkcount == cm_checkcount)
		return 0;
	v->checkcount = cm_checkcount;
	float d[3] = {tw->start[0] - v->origin[0], tw->start[1] - v->origin[1], tw->start[2] - v->origin[2]};
	float c = (float)((double)d[2] * d[2] + (double)d[1] * d[1] + (double)d[0] * d[0] - (double)r * r);
	if (c <= 0.0f) { // starts inside the sphere
		tw->trace.fraction = 0.0f;
		tw->trace.startsolid = 1;
		solid_hit = SOLID_FACE;
		return 1;
	}
	float b = (float)((double)d[1] * tw->delta[1] + (double)d[0] * tw->delta[0] + (double)d[2] * tw->delta[2]);
	if (!(b < 0.0f))
		return 0;
	double disc = (double)b * b - (double)tw->delta_len2 * c;
	if (disc < 0)
		return 0;
	double t = (-sqrt(disc) - b) / tw->delta_len2;
	if (!(t < tw->trace.fraction))
		return 0;
	double ir = 1.0 / r;
	for (int i = 0; i < 3; i++)
		tw->trace.normal[i] = (float)((t * tw->delta[i] + d[i]) * ir);
	if (tw->trace.fraction <= FRACTION_EPSILON) { // sic: the fraction before this hit
		tw->trace.fraction = 0.0f;
		tw->trace.startsolid = 1;
		solid_hit = SOLID_KEEP;
		return 1;
	}
	tw->trace.fraction = (float)(t - FRACTION_EPSILON);
	return 0;
}

static int sweep_edge(work_t *tw, tedge_t *e, float r)
{
	solid_hit = SOLID_NONE;
	if (!e || e->checkcount == cm_checkcount)
		return 0;
	e->checkcount = cm_checkcount;
	double dx = (double)tw->start[0] - e->origin[0], dy = (double)tw->start[1] - e->origin[1],
	   dz = (double)tw->start[2] - e->origin[2];
	const float *r0 = e->radial[0], *r1 = e->radial[1], *ax = e->axis, *dl = tw->delta;
	float a = (float)(dx * r0[0] + dz * r0[2] + dy * r0[1]);
	float bb = (float)(dx * r1[0] + dz * r1[2] + dy * r1[1]);
	float along = (float)(dz * ax[2] + dy * ax[1] + dx * ax[0]);
	float c = (float)((double)bb * bb + (double)a * a - (double)r * r);
	if (!(c > 0.0f)) { // inside the cylinder
		if (along >= 0.0f && along <= e->length) {
			tw->trace.fraction = 0.0f;
			tw->trace.startsolid = 1;
			solid_hit = SOLID_FACE;
			return 1;
		}
		return 0;
	}
	float da = (float)((double)r0[0] * dl[0] + (double)dl[1] * r0[1] + (double)r0[2] * dl[2]);
	float db = (float)((double)dl[1] * r1[1] + (double)dl[0] * r1[0] + (double)r1[2] * dl[2]);
	float B = (float)((double)bb * db + (double)a * da);
	if (!(B < 0.0f))
		return 0;
	double A = (double)db * db + (double)da * da;
	double disc = (double)B * B - A * c;
	if (!(disc > 0))
		return 0;
	double tx = (-sqrt(disc) - B) / A; // compared unrounded, stored as t
	float t = (float)tx;
	if (!(tx < tw->trace.fraction))
		return 0;
	double at = ((double)ax[2] * dl[2] + (double)dl[0] * ax[0] + (double)ax[1] * dl[1]) * t + along;
	if (at < 0 || at > e->length)
		return 0;
	double ir = 1.0 / r;
	double u = ((double)da * t + a) * ir;
	float w = (float)(((double)db * t + bb) * ir);
	for (int i = 0; i < 3; i++)
		tw->trace.normal[i] = (float)(u * r0[i]);
	for (int i = 0; i < 3; i++)
		tw->trace.normal[i] = (float)((double)w * r1[i] + tw->trace.normal[i]);
	if (tw->trace.fraction <= FRACTION_EPSILON) { // sic: the fraction before this hit
		tw->trace.fraction = 0.0f;
		tw->trace.startsolid = 1;
		solid_hit = SOLID_KEEP;
		return 1;
	}
	tw->trace.fraction = (float)((double)t - FRACTION_EPSILON);
	return 0;
}

// the one-sided sphere sweep; tw's start/end z are moved to the sphere and restored by the caller
static void trace_sphere(work_t *tw, const terrain_collide_t *tc)
{
	float h = tw->halfheight - tw->radius, axis_len;
	if (!tc->downward) { // the lower sphere
		axis_len = h + h;
		tw->start[2] = tw->start[2] - h;
		tw->end[2] = tw->end[2] - h;
	} else {
		axis_len = -2.0f * h;
		tw->start[2] = h + tw->start[2];
		tw->end[2] = h + tw->end[2];
	}
	float r = tw->radius + SURFACE_CLIP_EPSILON;
	for (int fi = 0; fi < tc->num_facets; fi++) {
		const tfacet_t *f = &tc->facets[fi];
		const float *n = f->normal;
		// x87 (0x420f50): dot products sum z, y, x; d_end stays in a register, d_start and dd are
		// stored but dd comes from the unrounded d_start
		double d_end = ((double)n[2] * tw->end[2] + (double)n[1] * tw->end[1]) + (double)n[0] * tw->end[0] - f->dist;
		if (!(d_end < r))
			continue;
		double d_start_x = ((double)n[2] * tw->start[2] + (double)n[1] * tw->start[1]) + (double)n[0] * tw->start[0] -
				   f->dist;
		float d_start = (float)d_start_x, dd = (float)(d_start_x - d_end);
		if (!(dd > 0.0f)) // not moving in
			continue;
		if (!(d_start > -r)) { // deep behind the face
			float other = (float)(axis_len * n[2] + d_start);
			if (other > -r && axis_crosses(f, tw->start, (float)d_start, other, r, axis_len, 1)) {
				solid(tw, n);
				return;
			}
			continue;
		}
		// the hit fraction and point stay in registers
		double frac, p[3];
		if (r <= d_start) {
			frac = ((double)d_start - r) / dd;
			if (tw->trace.fraction < frac)
				continue;
			for (int i = 0; i < 3; i++)
				p[i] = frac * tw->delta[i] + tw->start[i];
		} else {
			for (int i = 0; i < 3; i++)
				p[i] = tw->start[i];
			frac = 0;
		}
		int mask = face_mask(f, p);
		if (!mask) { // the face itself
			memcpy(tw->trace.normal, n, 12);
			if (frac <= FRACTION_EPSILON) {
				tw->trace.fraction = 0.0f;
				tw->trace.startsolid = 1;
				return;
			}
			tw->trace.fraction = (float)(frac - FRACTION_EPSILON);
			continue;
		}
		for (int k = 0; k < 3; k++)
			if (!(mask & 1 << k) ? sweep_corner(tw, f->verts[k], r) : sweep_edge(tw, f->edges[k], r)) {
				if (solid_hit == SOLID_FACE)
					memcpy(tw->trace.normal, n, 12);
				return;
			}
	}
}

// a point (bullets): crosses a face's front from outside its triangle's borders, padded by 0.001
// (0x420d50). The fraction keeps SURFACE_CLIP_EPSILON off the face like brushes; the hit point
// comes from the exact one, its z unrounded.
static void trace_point(work_t *tw, const terrain_collide_t *tc)
{
	const float *s = tw->start, *e = tw->end;
	for (int fi = 0; fi < tc->num_facets; fi++) {
		const tfacet_t *f = &tc->facets[fi];
		const float *n = f->normal;
		float d_end = (float)(((double)n[1] * e[1] + (double)n[0] * e[0]) + (double)n[2] * e[2] - f->dist);
		if (!(d_end < 0.0f))
			continue;
		float d_start = (float)(((double)n[2] * s[2] + (double)n[1] * s[1]) + (double)n[0] * s[0] - f->dist);
		if (!(d_start > 0.0f))
			continue;
		double denom = (double)d_start - d_end, frac = ((double)d_start - SURFACE_CLIP_EPSILON) / denom;
		if (!(frac < tw->trace.fraction))
			continue;
		double t = d_start / denom, pz = t * tw->delta[2] + s[2];
		float px = (float)(t * tw->delta[0] + s[0]), py = (float)(t * tw->delta[1] + s[1]);
		float b1 = (float)((pz * f->edge[0][2] + (double)py * f->edge[0][1]) + (double)px * f->edge[0][0] - f->edge[0][3]);
		if (b1 < -0.001f || b1 > 1.001f)
			continue;
		float fz = (float)pz;
		double b2 = ((double)fz * f->edge[1][2] + (double)py * f->edge[1][1]) + (double)px * f->edge[1][0] - f->edge[1][3];
		if (b2 < -0.001f || b1 + b2 > 1.001f)
			continue;
		tw->trace.fraction = (float)frac;
		memcpy(tw->trace.normal, n, 12);
	}
}

void CM_TraceThroughTerrainCollide(work_t *tw, const terrain_collide_t *tc)
{
	if (tw->is_point) {
		trace_point(tw, tc);
		return;
	}
	float sz = tw->start[2], ez = tw->end[2], radius = tw->radius;
	if (!tw->capsule) // a box is faked as a capsule as wide as the box
		tw->radius = tw->maxs[0];
	trace_sphere(tw, tc);
	tw->start[2] = sz;
	tw->end[2] = ez;
	tw->radius = radius;
}

int CM_PositionTestInTerrainCollide(const work_t *tw0, const terrain_collide_t *tc)
{
	if (tw0->is_point)
		return 0;
	work_t tw = *tw0;
	float h = tw.halfheight - tw.radius, axis_len;
	if (!tc->downward) {
		axis_len = h + h;
		tw.start[2] = tw.start[2] - h;
	} else {
		axis_len = -2.0f * h;
		tw.start[2] = h + tw.start[2];
	}
	float r = tw.radius;
	for (int fi = 0; fi < tc->num_facets; fi++) {
		const tfacet_t *f = &tc->facets[fi];
		const float *n = f->normal;
		float d = tw.start[0] * n[0] + tw.start[1] * n[1] + n[2] * tw.start[2] - f->dist;
		if (!(d < r))
			continue;
		if (!(d > -r)) {
			float other = axis_len * n[2] + d;
			if (other > -r && axis_crosses(f, tw.start, d, other, r, axis_len, 0))
				return 1;
			continue;
		}
		float p[3];
		for (int i = 0; i < 3; i++)
			p[i] = -d * n[i] + tw.start[i];
		int mask = outside_mask(f, p);
		if (!mask)
			return 1;
		for (int k = 0; k < 3; k++) {
			if (!(mask & 1 << k)) {
				const tvert_t *v = f->verts[k];
				if (!v)
					continue;
				float x = tw.start[0] - v->origin[0], y = tw.start[1] - v->origin[1], z = tw.start[2] - v->origin[2];
				if (x * x + y * y + z * z < r * r)
					return 1;
			} else {
				const tedge_t *e = f->edges[k];
				if (!e)
					continue;
				float x = tw.start[0] - e->origin[0], y = tw.start[1] - e->origin[1], z = tw.start[2] - e->origin[2];
				float along = x * e->axis[0] + y * e->axis[1] + z * e->axis[2];
				if (!(0.0f <= along && along <= e->length))
					continue;
				x = -along * e->axis[0] + x;
				y = -along * e->axis[1] + y;
				z = -along * e->axis[2] + z;
				if (x * x + y * y + z * z < r * r)
					return 1;
			}
		}
	}
	return 0;
}
