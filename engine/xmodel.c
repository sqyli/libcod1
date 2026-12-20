// libcod1 engine: models, version 14 (CoD 1). Layouts from the loaders in CoDMP.exe 1.1
// (XModelLoad 0x48b290, its header 0x48b020 and collision 0x48b0e0) and cod_lnxded 1.1d
// (xmodelparts 0x80c0c54, xmodelsurfs 0x80c0a00, a surface 0x80c03c8, strips 0x80c02c0):
//   xmodel/<name>: u16 version, float mins[3] maxs[3], 3x (float dist, string lod name),
//     int collision lod, int n collision surfaces (int tris, 48-byte tris, 36 bytes of bounds,
//     bone, contents, flags), then per used LOD u16 n and n material names
//   xmodelparts/<lod 0>: u16 version, u16 bones, u16 root bones; per non-root bone u8 (the
//     parent), float offset[3], s16 quaternion xyz (w = sqrt(1 - |xyz|^2), 32767 = 1); then per
//     bone (roots first) a name and its hit box (6 floats); then a hit location byte per bone
//   xmodelsurfs/<lod>: u16 version, u16 n; per surface u8, u16 verts, u16 tris, u16 strips,
//     s16 bone (-1: weighted: s16 extra weights, s16), strips (u8 n, n u16), verts (normal,
//     uv, then pos[3], or for weighted s16 weights, s16 bone, pos[3], [float weight]), then the
//     extra weights (s16 bone, pos[3], float weight). Vertex positions are in their bone's space.
#include "xmodel.h"
#include "common.h"
#include "cm.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define XMODEL_VERSION 14
#define MAX_BONES 128

typedef struct {
	const uint8_t *p, *end;
	int bad;
} reader_t;

static int rd_need(reader_t *r, size_t n)
{
	if (r->bad || (size_t)(r->end - r->p) < n) {
		r->bad = 1;
		return 0;
	}
	return 1;
}

static int rd_u8(reader_t *r) { return rd_need(r, 1) ? *r->p++ : 0; }

static int rd_s16(reader_t *r)
{
	if (!rd_need(r, 2))
		return 0;
	int16_t v;
	memcpy(&v, r->p, 2);
	r->p += 2;
	return v;
}

static int rd_s32(reader_t *r)
{
	if (!rd_need(r, 4))
		return 0;
	int32_t v;
	memcpy(&v, r->p, 4);
	r->p += 4;
	return v;
}

static float rd_f32(reader_t *r)
{
	if (!rd_need(r, 4))
		return 0;
	float v;
	memcpy(&v, r->p, 4);
	r->p += 4;
	return v;
}

static void rd_str(reader_t *r, char *out, size_t size)
{
	size_t n = 0;
	while (rd_need(r, 1) && *r->p) {
		if (n + 1 < size)
			out[n++] = (char)*r->p;
		r->p++;
	}
	if (rd_need(r, 1))
		r->p++;
	out[n] = 0;
}

static int load_file(const char *dir, const char *name, reader_t *r, void **buf)
{
	char path[128];
	snprintf(path, sizeof path, "%s/%s", dir, name);
	int len = FS_ReadFile(path, buf);
	if (len < 0) {
		Com_DPrintf("XModel: no %s\n", path);
		return 0;
	}
	*r = (reader_t){.p = *buf, .end = (uint8_t *)*buf + len};
	if (rd_s16(r) != XMODEL_VERSION) {
		Com_Printf("XModel: %s: not version %d\n", path, XMODEL_VERSION);
		FS_FreeFile(*buf);
		return 0;
	}
	return 1;
}

// ---- bones: the base pose in model space

void Quat_Rotate(const float q[4], const float v[3], float out[3])
{
	// v + 2w (q x v) + 2 q x (q x v)
	float c[3] = {q[1] * v[2] - q[2] * v[1], q[2] * v[0] - q[0] * v[2], q[0] * v[1] - q[1] * v[0]};
	float cc[3] = {q[1] * c[2] - q[2] * c[1], q[2] * c[0] - q[0] * c[2], q[0] * c[1] - q[1] * c[0]};
	for (int i = 0; i < 3; i++)
		out[i] = v[i] + 2 * (q[3] * c[i] + cc[i]);
}

void Quat_Mul(const float a[4], const float b[4], float out[4])
{
	float r[4] = {a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1],
		      a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0],
		      a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3],
		      a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2]};
	memcpy(out, r, sizeof r);
}

// the skeleton: local and model-space base pose of every bone, and the names; 0 on a bad file
static int load_parts(const char *lod, xmodel_t *m)
{
	reader_t r;
	void *buf;
	if (!load_file("xmodelparts", lod, &r, &buf))
		return 0;
	int bones = rd_s16(&r), roots = rd_s16(&r), n = bones + roots;
	if (bones < 0 || roots < 0 || n > MAX_BONES) {
		FS_FreeFile(buf);
		return 0;
	}
	m->bones = calloc(n ? n : 1, sizeof *m->bones);
	m->num_bones = n, m->num_roots = roots;
	for (int i = 0; i < roots; i++)
		m->bones[i] = (xbone_t){.parent = -1, .q = {0, 0, 0, 1}, .wq = {0, 0, 0, 1}};
	for (int i = roots; i < n; i++) {
		xbone_t *b = &m->bones[i];
		int parent = rd_u8(&r); // the parent bone (the game keeps i - parent in memory)
		for (int k = 0; k < 3; k++)
			b->t[k] = rd_f32(&r);
		for (int k = 0; k < 3; k++) {
			b->qs[k] = (int16_t)rd_s16(&r);
			b->q[k] = b->qs[k] / 32767.0f;
		}
		int w2s = 0x3fff0001 - b->qs[0] * b->qs[0] - b->qs[1] * b->qs[1] - b->qs[2] * b->qs[2];
		b->qs[3] = w2s > 0 ? (int16_t)(int)floor(sqrt((double)w2s) + 0.5) : 0;
		float w2 = 1 - (b->q[0] * b->q[0] + b->q[1] * b->q[1] + b->q[2] * b->q[2]);
		b->q[3] = w2 > 0 ? sqrtf(w2) : 0;
		b->parent = parent < i ? parent : 0;
		// child in model space: parent rotation and offset applied to the local ones
		const xbone_t *p = &m->bones[b->parent];
		Quat_Rotate(p->wq, b->t, b->wt);
		for (int k = 0; k < 3; k++)
			b->wt[k] += p->wt[k];
		Quat_Mul(p->wq, b->q, b->wq);
	}
	for (int i = 0; i < n; i++) { // name, hit box: the centre and radius as the loader rounds them
		xbone_t *b = &m->bones[i];
		rd_str(&r, b->name, sizeof b->name);
		for (int k = 0; k < 6; k++)
			b->hit[k / 3][k % 3] = rd_f32(&r);
		for (int k = 0; k < 3; k++)
			b->hit_centre[k] = (float)(b->hit[1][k] + b->hit[0][k]) * 0.5f;
		double dx = (float)((double)b->hit[1][0] - b->hit_centre[0]), dy = (double)b->hit[1][1] - b->hit_centre[1],
		       dz = (double)b->hit[1][2] - b->hit_centre[2];
		b->hit_radius2 = (float)(dz * dz + dy * dy + dx * dx);
	}
	for (int i = 0; i < n; i++)
		m->bones[i].hitloc = (uint8_t)rd_u8(&r);
	int ok = !r.bad;
	FS_FreeFile(buf);
	return ok;
}

// ---- surfaces

static void bone_point(const xbone_t *b, const float in[3], float out[3])
{
	Quat_Rotate(b->wq, in, out);
	for (int k = 0; k < 3; k++)
		out[k] += b->wt[k];
}

// strips to triangles (0x80c02c0): (a b c), (c b d), (c d e), (e d f) ...; degenerate ones dropped
static int strip_triangles(const uint16_t *s, int n, uint16_t *out)
{
	int k = 0;
	if (n < 3)
		return 0;
	int a = s[0], b = s[1], c = s[2];
	if (a != b && a != c && b != c)
		out[k++] = a, out[k++] = b, out[k++] = c;
	for (int i = 3; i < n; i += 2) {
		int d = s[i];
		if (c != b && c != d && b != d)
			out[k++] = c, out[k++] = b, out[k++] = d;
		if (i + 1 >= n)
			break;
		int e = s[i + 1];
		if (c != d && c != e && d != e)
			out[k++] = c, out[k++] = d, out[k++] = e;
		b = d, c = e;
	}
	return k;
}

static int load_surfs(xlod_t *lod, const xbone_t *pose, int num_bones)
{
	reader_t r;
	void *buf;
	if (!load_file("xmodelsurfs", lod->name, &r, &buf))
		return 0;
	int n = rd_s16(&r);
	if (n < 0 || (lod->num_surfs && n != lod->num_surfs)) {
		FS_FreeFile(buf);
		return 0;
	}
	if (!lod->surfs)
		lod->surfs = calloc(n ? n : 1, sizeof *lod->surfs);
	lod->num_surfs = n;
	for (int s = 0; s < n && !r.bad; s++) {
		xsurf_t *sf = &lod->surfs[s];
		rd_u8(&r);
		int nv = rd_s16(&r), ntris = rd_s16(&r), nstrips = rd_s16(&r), bone = rd_s16(&r), extra = 0;
		if (bone == -1) {
			extra = rd_s16(&r);
			rd_s16(&r);
		}
		if (nv < 0 || ntris < 0 || nstrips < 0) {
			r.bad = 1;
			break;
		}
		// strips into triangles
		sf->indices = malloc(((size_t)ntris + 1) * 3 * sizeof *sf->indices + 1);
		uint16_t strip[256];
		sf->num_indices = 0;
		for (int i = 0; i < nstrips; i++) {
			int count = rd_u8(&r);
			for (int k = 0; k < count; k++)
				strip[k] = (uint16_t)rd_s16(&r);
			int room = (ntris + 1) * 3 - sf->num_indices;
			uint16_t tris[3 * 256];
			int got = strip_triangles(strip, count, tris);
			if (got > room)
				got = room;
			memcpy(sf->indices + sf->num_indices, tris, got * sizeof *tris);
			sf->num_indices += got;
		}
		// vertices: rigid ones in the surface's bone, weighted ones blended over their bones
		sf->verts = calloc(nv ? nv : 1, sizeof *sf->verts);
		sf->num_verts = nv;
		int *weights = calloc(nv ? nv : 1, sizeof *weights);
		float *first_w = malloc((nv ? nv : 1) * sizeof *first_w);
		for (int i = 0; i < nv; i++) {
			xvert_t *v = &sf->verts[i];
			float nrm[3], pos[3];
			for (int k = 0; k < 3; k++)
				nrm[k] = rd_f32(&r);
			v->uv[0] = rd_f32(&r);
			v->uv[1] = rd_f32(&r);
			int b = bone;
			first_w[i] = 1;
			if (bone == -1) {
				weights[i] = rd_s16(&r);
				b = rd_s16(&r);
			}
			for (int k = 0; k < 3; k++)
				pos[k] = rd_f32(&r);
			if (bone == -1 && weights[i])
				first_w[i] = rd_f32(&r);
			if (b < 0 || b >= num_bones)
				b = 0;
			bone_point(&pose[b], pos, v->pos);
			Quat_Rotate(pose[b].wq, nrm, v->normal);
			for (int k = 0; k < 3; k++)
				v->pos[k] *= first_w[i];
			v->num_weights = 1;
			v->bone[0] = (uint8_t)b;
			v->weight[0] = first_w[i];
			memcpy(v->bone_pos[0], pos, sizeof pos);
			memcpy(v->bone_normal, nrm, sizeof nrm);
		}
		for (int i = 0; i < nv && extra > 0; i++) // the extra weights, in vertex order
			for (int w = 0; w < weights[i]; w++) {
				int b = rd_s16(&r);
				float pos[3], out[3];
				for (int k = 0; k < 3; k++)
					pos[k] = rd_f32(&r);
				float wt = rd_f32(&r);
				if (b < 0 || b >= num_bones)
					b = 0;
				bone_point(&pose[b], pos, out);
				xvert_t *v = &sf->verts[i];
				for (int k = 0; k < 3; k++)
					v->pos[k] += wt * out[k];
				if (v->num_weights < XVERT_WEIGHTS) { // ponytail: up to 4 (stock vertices have 3 at most)
					v->bone[v->num_weights] = (uint8_t)b;
					v->weight[v->num_weights] = wt;
					memcpy(v->bone_pos[v->num_weights++], pos, sizeof pos);
				}
			}
		free(weights);
		free(first_w);
		for (int i = 0; i < sf->num_indices; i++)
			if (sf->indices[i] >= nv)
				sf->indices[i] = 0;
	}
	int ok = !r.bad;
	FS_FreeFile(buf);
	return ok;
}

void XModel_Free(xmodel_t *m)
{
	if (!m)
		return;
	for (int l = 0; l < XMODEL_LODS; l++) {
		for (int s = 0; s < m->lods[l].num_surfs; s++) {
			free(m->lods[l].surfs[s].verts);
			free(m->lods[l].surfs[s].indices);
		}
		free(m->lods[l].surfs);
	}
	free(m->bones);
	for (int i = 0; i < m->num_coll; i++)
		free(m->coll[i].tris);
	free(m->coll);
	free(m);
}

xmodel_t *XModel_Load(const char *name)
{
	reader_t r;
	void *buf;
	if (!load_file("xmodel", name, &r, &buf))
		return NULL;
	xmodel_t *m = calloc(1, sizeof *m);
	SDL_strlcpy(m->name, name, sizeof m->name);
	for (int k = 0; k < 3; k++)
		m->mins[k] = rd_f32(&r);
	for (int k = 0; k < 3; k++)
		m->maxs[k] = rd_f32(&r);
	for (int l = 0; l < XMODEL_LODS; l++) {
		m->lods[l].dist = rd_f32(&r);
		rd_str(&r, m->lods[l].name, sizeof m->lods[l].name);
		if (m->lods[l].name[0])
			m->num_lods = l + 1;
	}
	rd_s32(&r); // collision lod
	int ncoll = rd_s32(&r);
	if (ncoll > 0 && ncoll < 4096)
		m->coll = calloc(ncoll, sizeof *m->coll);
	for (int i = 0; i < ncoll && !r.bad; i++) {
		int tris = rd_s32(&r);
		if (tris < 0 || !rd_need(&r, (size_t)tris * 48 + 36))
			break;
		float(*t)[12] = m->coll ? malloc((tris ? tris : 1) * sizeof *t) : NULL;
		for (int k = 0; k < tris * 12; k++) {
			float v = rd_f32(&r);
			if (t)
				t[k / 12][k % 12] = v;
		}
		float b[2][3];
		for (int k = 0; k < 6; k++)
			b[k / 3][k % 3] = (float)((double)rd_f32(&r) + (k < 3 ? -(double)0.001f : (double)0.001f));
		int bone = rd_s32(&r), contents = rd_s32(&r) & 0xdfff7ffb, flags = rd_s32(&r);
		if (m->coll) {
			m->coll[i].tris = t, m->coll[i].num_tris = tris;
			memcpy(m->coll[i].bounds, b, sizeof b);
			m->coll[i].bone = bone, m->coll[i].contents = contents, m->coll[i].flags = flags;
			m->contents |= contents;
			m->num_coll = i + 1;
		}
	}
	for (int l = 0; l < m->num_lods && !r.bad; l++) {
		xlod_t *lod = &m->lods[l];
		int n = rd_s16(&r);
		if (n < 0) {
			r.bad = 1;
			break;
		}
		lod->num_surfs = n;
		lod->surfs = calloc(n ? n : 1, sizeof *lod->surfs);
		for (int s = 0; s < n; s++)
			rd_str(&r, lod->surfs[s].material, sizeof lod->surfs[s].material);
	}
	int ok = !r.bad;
	FS_FreeFile(buf);
	// one skeleton, LOD 0's parts (0x48ac80); every LOD's surfaces in it
	ok = ok && m->num_lods && load_parts(m->lods[0].name, m);
	for (int l = 0; l < m->num_lods && ok; l++)
		ok = load_surfs(&m->lods[l], m->bones, m->num_bones);
	if (!ok) {
		Com_Printf("XModel_Load: %s: bad file\n", name);
		XModel_Free(m);
		return NULL;
	}
	return m;
}

// ---- the game's skeleton maths (CoDMP.exe 1.1; x87 at 53 bits: C double, floats where it stores)

void XModel_QuatToMatrix(const float q[4], float m[16])
{
	float xx = (float)((double)q[0] * q[0]), yy = (float)((double)q[1] * q[1]), zz = (float)((double)q[2] * q[2]);
	double n = (double)q[3] * q[3] + zz + yy + xx;
	if (n == 0) {
		m[0] = 1, m[1] = 0, m[2] = 0, m[3] = 0, m[4] = 0, m[5] = 1, m[6] = 0, m[7] = 0;
		m[8] = 0, m[9] = 0, m[10] = 1, m[11] = 0;
		return;
	}
	double s = 2.0 / n, a = xx * s, b = s * yy, c = s * zz, sx = s * q[0], sy = s * q[1];
	double sxy = sx * q[1], szw = (double)q[3] * q[2] * s;
	float sxz = (float)(sx * q[2]), sxw = (float)(sx * q[3]), syz = (float)(sy * q[2]), syw = (float)(sy * q[3]);
	m[0] = (float)(1.0 - (c + b));
	m[1] = (float)(szw + sxy);
	m[2] = (float)((double)sxz - syw);
	m[4] = (float)(sxy - szw);
	m[5] = (float)(1.0 - (c + a));
	m[6] = (float)((double)syz + sxw);
	m[8] = (float)((double)syw + sxz);
	m[9] = (float)((double)syz - sxw);
	m[10] = (float)(1.0 - (b + a));
	m[3] = m[7] = m[11] = 0;
}

// 0x48bde0: the rotations into model space (the bone's under its parent's), then the matrices,
// each origin the bone's offset through its parent's matrix; roots at the identity
void XModel_BasePose(const xmodel_t *x, float (*mats)[16])
{
	const float k = 3.0518509447574615e-05f; // 1 / 32767
	float q[128][4];
	int n = x->num_bones < 128 ? x->num_bones : 128;
	for (int i = 0; i < n; i++) {
		if (i < x->num_roots) {
			q[i][0] = q[i][1] = q[i][2] = 0, q[i][3] = 1;
			continue;
		}
		const int16_t *s = x->bones[i].qs;
		float a0 = (float)((double)s[0] * k), a1 = (float)((double)s[1] * k), a2 = (float)((double)s[2] * k),
		      a3 = (float)((double)s[3] * k);
		const float *p = q[x->bones[i].parent];
		q[i][0] = (float)((double)a2 * p[1] + (double)a0 * p[3] + (double)a3 * p[0] - (double)a1 * p[2]);
		q[i][1] = (float)((double)a1 * p[3] - (double)a2 * p[0] + (double)a0 * p[2] + (double)a3 * p[1]);
		q[i][2] = (float)((double)a2 * p[3] + (double)a1 * p[0] - (double)a0 * p[1] + (double)a3 * p[2]);
		q[i][3] = (float)((double)a3 * p[3] - (double)a0 * p[0] - (double)a1 * p[1] - (double)a2 * p[2]);
	}
	for (int i = 0; i < n; i++) {
		float *m = mats[i];
		if (i < x->num_roots) {
			static const float id[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0};
			memcpy(m, id, sizeof id);
			continue;
		}
		XModel_QuatToMatrix(q[i], m);
		const float *P = mats[x->bones[i].parent], *t = x->bones[i].t;
		m[12] = (float)((double)P[8] * t[2] + (double)P[4] * t[1] + (double)t[0] * P[0] + P[12]);
		m[13] = (float)((double)P[9] * t[2] + (double)P[5] * t[1] + (double)P[1] * t[0] + P[13]);
		m[14] = (float)((double)P[10] * t[2] + (double)P[6] * t[1] + (double)P[2] * t[0] + P[14]);
		m[15] = 0;
	}
}

// 0x48c070: per surface with the mask's contents, the line into its bone's frame, its bounds
// culled, then each triangle crossed from the front (0.125 short of the plane) inside its edge
// planes (0.001 of slack); a closer crossing takes the fraction, surface flags, contents, normal
int XModel_TraceTris(const xmodel_t *x, const float (*mats)[16], const float start[3], const float end[3], int mask,
		     trace_t *tr)
{
	int hit = -1;
	for (int i = 0; i < x->num_coll; i++) {
		const struct xcoll_s *c = &x->coll[i];
		if (!(c->contents & mask))
			continue;
		const float *M = mats[c->bone];
		float ls[3], le[3], d[3];
		for (int side = 0; side < 2; side++) {
			const float *p = side ? end : start;
			float *l = side ? le : ls;
			double a0 = (double)p[0] - M[12], a1 = (double)p[1] - M[13], a2 = (double)p[2] - M[14];
			l[0] = (float)(a0 * M[0] + a2 * M[2] + a1 * M[1]);
			l[1] = (float)(a2 * M[6] + a1 * M[5] + a0 * M[4]);
			l[2] = (float)(a0 * M[8] + a2 * M[10] + a1 * M[9]);
		}
		for (int k = 0; k < 3; k++)
			d[k] = le[k] - ls[k];
		if (CM_RayMissesBox(ls, le, c->bounds[0], c->bounds[1], tr->fraction))
			continue;
		for (int t = 0; t < c->num_tris; t++) {
			const float *T = c->tris[t];
			double de = (double)le[0] * T[0] + (double)le[2] * T[2] + (double)le[1] * T[1] - T[3];
			if (!(de < 0))
				continue;
			double ds = (double)ls[0] * T[0] + (double)ls[2] * T[2] + (double)ls[1] * T[1] - T[3];
			if (ds <= 0)
				continue;
			float dsf = (float)ds, def = (float)de;
			double den = (double)dsf - def, fr = ((double)dsf - 0.125) / den;
			if (!(fr < tr->fraction))
				continue;
			double f = dsf / den, p2d = d[2] * f + ls[2];
			float p0 = (float)(d[0] * f + ls[0]), p1 = (float)(d[1] * f + ls[1]), p2 = (float)p2d;
			double s = p2d * T[6] + (double)p1 * T[5] + (double)p0 * T[4] - T[7];
			float sf = (float)s;
			if (s < -0.001f || sf > 1.001f)
				continue;
			double u = (double)p2 * T[10] + (double)p1 * T[9] + (double)p0 * T[8] - T[11];
			if (u < -0.001f || sf + u > 1.001f)
				continue;
			tr->startsolid = tr->allsolid = 0;
			tr->fraction = (float)fr;
			tr->surface_flags = c->flags, tr->contents = c->contents;
			tr->normal[0] = T[0], tr->normal[1] = T[1], tr->normal[2] = T[2];
			hit = c->bone;
		}
	}
	if (hit >= 0) { // the normal into model space
		const float *M = mats[hit], *n = tr->normal;
		float n0 = (float)((double)M[8] * n[2] + (double)M[4] * n[1] + (double)M[0] * n[0]);
		float n1 = (float)((double)M[9] * n[2] + (double)M[5] * n[1] + (double)M[1] * n[0]);
		float n2 = (float)((double)M[10] * n[2] + (double)M[6] * n[1] + (double)M[2] * n[0]);
		tr->normal[0] = n0, tr->normal[1] = n1, tr->normal[2] = n2;
	}
	return hit;
}
