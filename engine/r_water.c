// libcod1 engine: the "waterMap" stage image, as the original's (0x5077f0 and below): a wave height
// field from a Phillips-like spectrum, animated each frame and brought back by a 2D FFT, its
// slopes written as a normal map (RGBA8, z up). Faithful to the original's arithmetic, quirks
// included (docs/quirks.md): the amplitude applied twice, gravity unsquared in the damping, the
// "cosine" read 255 entries ahead in the 1024-entry sine table, the height the magnitude of the
// complex result, both FFT passes sized by the width. The random numbers (MSVC rand from the
// game's state at load in the original) start from MSVC's default seed here.
#include "r_water.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define MAX_WATERS 16

struct water_s {
	water_parms_t p;
	float (*h0)[2]; // the spectrum, w * h
	float *omega;   // its angular frequencies (0: none)
	float (*work)[2];
	int last_time;
};

static water_t waters[MAX_WATERS];
static int num_waters;
static float sin_table[1024], twiddle[256][2];
static uint8_t bit_rev[256];
static unsigned rand_state = 1;

static int msvc_rand(void)
{
	rand_state = rand_state * 214013 + 2531011;
	return (int)(rand_state >> 16 & 0x7fff);
}

static void tables(void)
{
	if (sin_table[1] != 0)
		return;
	for (int i = 0; i < 1024; i++) // the renderer's FUNCTABLE (Q3: 360 / 1023 degrees a step)
		sin_table[i] = sinf((float)i * 360.0f / 1023.0f * (float)(M_PI / 180));
	for (int i = 0; i < 256; i++) { // 0x506ee0
		int r = 0;
		for (int b = 0; b < 8; b++)
			r |= (i >> b & 1) << (7 - b);
		bit_rev[i] = (uint8_t)r;
		float a = (float)i * 0.024543693f; // 2 pi / 256
		twiddle[i][0] = cosf(a), twiddle[i][1] = sinf(a);
	}
}

// two normal deviates (0x5071d0: Marsaglia's polar method)
static void gauss(float *a, float *b)
{
	float x, y, s;
	do {
		int r = msvc_rand();
		x = ((float)r * 3.0517578e-05f + (float)r * 3.0517578e-05f) - 1;
		r = msvc_rand();
		y = (float)(((double)r * 3.0517578e-05 + (double)r * 3.0517578e-05) - 1);
		s = x * x + y * y;
	} while (s > 1);
	double f = sqrt(log((double)s) * -2.0 / s);
	*a = (float)(x * f), *b = (float)(f * y);
}

// the spectrum (0x507270): rows by k along x (h of them), columns by k along y
static void spectrum(water_t *w)
{
	const water_parms_t *p = &w->p;
	float v2 = p->wind * p->wind, fx = 6.2831855f / ((float)p->height * p->world_w),
	      fy = 6.2831855f / ((float)p->width * p->world_h);
	int i = 0;
	for (int a = -(p->height / 2); a < p->height / 2; a++) {
		float kx = (float)a * fx;
		for (int c = -(p->width / 2); c < p->width / 2; c++, i++) {
			float ky = (float)c * fy, g0, g1;
			gauss(&g0, &g1);
			double k2 = (double)ky * ky + (double)(kx * kx), kw = (double)kx * p->dir[0] + (double)ky * p->dir[1];
			if (kw > 0) {
				double e = exp(-1.0 / (k2 * ((v2 / p->gravity) * v2)));
				double amp = sqrt(kw * kw * ((e * p->amplitude) / (k2 * k2 * k2)) * 0.5) * p->amplitude;
				w->h0[i][0] = (float)(g0 * amp), w->h0[i][1] = (float)(g1 * amp);
				w->omega[i] = sqrtf((float)(sqrt(k2) * p->gravity));
			} else
				w->h0[i][0] = w->h0[i][1] = w->omega[i] = 0;
		}
	}
}

// in-place FFT of n = 2^log2n complex values `stride` apart (0x506fb0): bit reversal, a first
// pass of 4-point butterflies, then radix 2 with the 256-entry twiddles
static void fft(int log2n, float (*d)[2], int s)
{
	int n = 1 << log2n;
	for (int i = 0; i < n; i++) {
		int j = bit_rev[i] >> (8 - log2n);
		if (j < i) {
			float t0 = d[i * s][0], t1 = d[i * s][1];
			d[i * s][0] = d[j * s][0], d[i * s][1] = d[j * s][1];
			d[j * s][0] = t0, d[j * s][1] = t1;
		}
	}
	for (int g = 0; g < n / 4; g++) {
		float *a0 = d[g * 4 * s], *a1 = d[(g * 4 + 1) * s], *a2 = d[(g * 4 + 2) * s], *a3 = d[(g * 4 + 3) * s];
		float r0 = a0[0], i0 = a0[1], r2 = a2[0], i2 = a2[1];
		a0[0] = r2 + a3[0] + r0 + a1[0];
		a2[0] = (r0 + a1[0]) - (r2 + a3[0]);
		float i1 = a1[1], i3 = a3[1];
		a0[1] = i2 + i3 + i0 + i1;
		a2[1] = (i0 + i1) - (i2 + i3);
		float r1 = a1[0], r3 = a3[0];
		a1[0] = (r1 - r0) - (i3 - i2);
		a3[0] = (r1 - r0) + (i3 - i2);
		a1[1] = (i1 - i0) + (r3 - r2);
		a3[1] = (i1 - i0) - (r3 - r2);
	}
	for (int half = 4, shift = 5; half < n; half *= 2, shift--)
		for (int k = 0; k < half; k++) {
			float wr = twiddle[k << shift][0], wi = twiddle[k << shift][1];
			for (int u = k * s; u < n * s; u += half * 2 * s) {
				float *p = d[u + half * s], *q = d[u];
				float tr = wr * p[0] - wi * p[1], ti = wi * p[0] + wr * p[1];
				p[0] = q[0] - tr, p[1] = q[1] - ti;
				q[0] = tr + q[0], q[1] = ti + q[1];
			}
		}
}

water_t *R_WaterGet(const water_parms_t *p)
{
	tables();
	for (int i = 0; i < num_waters; i++) // ponytail: exact match (0x5076f0 allows small differences)
		if (!memcmp(&waters[i].p, p, sizeof *p))
			return &waters[i];
	if (num_waters == MAX_WATERS || p->width < 4 || p->height < 4 || p->width > 256 || p->height > 256 ||
	    p->width & (p->width - 1) || p->height & (p->height - 1))
		return NULL;
	water_t *w = &waters[num_waters++];
	w->p = *p;
	int n = p->width * p->height;
	w->h0 = calloc(n, sizeof *w->h0), w->omega = calloc(n, sizeof *w->omega), w->work = calloc(n, sizeof *w->work);
	w->last_time = -1;
	spectrum(w);
	return w;
}

const water_parms_t *R_WaterParms(const water_t *w) { return &w->p; }

int R_WaterUpdate(water_t *w, int time, uint32_t *out)
{
	if (w->last_time == time)
		return 0;
	w->last_time = time;
	const water_parms_t *p = &w->p;
	int n = p->width * p->height;
	float t = (float)time * 0.001f;
	for (int i = 0; i < n; i++) { // 0x507430
		if (w->omega[i] == 0) {
			w->work[i][0] = w->work[i][1] = 0;
			continue;
		}
		unsigned idx = (unsigned)lrintf(t * w->omega[i] * 162.97466f) & 1023;
		w->work[i][0] = sin_table[(idx + 255) & 1023] * w->h0[i][0];
		w->work[i][1] = sin_table[idx] * w->h0[i][1];
	}
	int log2w = 0; // 0x507520: both passes by the width's size
	while (1 << log2w < p->width)
		log2w++;
	for (int y = 0; y < p->height; y++)
		fft(log2w, w->work + y * p->width, 1);
	for (int x = 0; x < p->width; x++)
		fft(log2w, w->work + x, p->width);
	float *m = malloc(n * sizeof *m); // 0x5075b0: heights, then their slopes to the left and up
	for (int i = 0; i < n; i++)
		m[i] = sqrtf(w->work[i][0] * w->work[i][0] + w->work[i][1] * w->work[i][1]);
	for (int y = 0; y < p->height; y++) {
		int cur = y * p->width, left = cur + p->width - 1, up = (cur - p->width + n) & (n - 1);
		for (int x = 0; x < p->width; x++, left = cur, cur++, up++) {
			float dx = m[left] - m[cur], dy = m[up] - m[cur];
			float s = 127.0f / sqrtf(dx * dx + (float)(n * n) + dy * dy);
			*out++ = (uint32_t)((((int)lrintf((float)n * s) + 0xff7f) * 0x100 + 0x7f + (int)lrintf(dy * s)) * 0x100 + 0x7f +
					    (int)lrintf(s * dx));
		}
	}
	free(m);
	return 1;
}
