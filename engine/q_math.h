// libcod1 engine: vector and angle helpers shared by several files, each exactly as the original
// computes it (the call sites that mirror other precisions keep their own: bg_pmove.c, cm.c).
#pragma once
#include <math.h>

static inline float DotProduct(const float a[3], const float b[3]) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

static inline void CrossProduct(const float a[3], const float b[3], float out[3])
{
	out[0] = a[1] * b[2] - a[2] * b[1];
	out[1] = a[2] * b[0] - a[0] * b[2];
	out[2] = a[0] * b[1] - a[1] * b[0];
}

// VectorNormalize 0x42db90: the squares summed in an x87 register (double here), the length stored
static inline float VectorNormalize(float v[3])
{
	float len = sqrtf((float)((double)v[0] * v[0] + (double)v[1] * v[1] + (double)v[2] * v[2]));
	if (len != 0.0f) {
		float il = 1.0f / len;
		v[0] *= il, v[1] *= il, v[2] *= il;
	}
	return len;
}

// a - b wrapped into [-180, 180] (AngleSubtract; the cgame's 0x3003c310)
static inline float AngleSubtract(float a, float b)
{
	float d = a - b;
	while (d > 180)
		d -= 360;
	while (d < -180)
		d += 360;
	return d;
}

// through a truncated 16-bit angle: [0, 360) (AngleNormalize360; the cgame's 0x3003c3d0): the x87
// product (53-bit; a float times a float is exact in a double) truncated, as the DLLs'
static inline float AngleNormalize360(float a) { return (360.0f / 65536) * ((int)((double)a * (double)(65536 / 360.0f)) & 65535); }

// (-180, 180] (AngleNormalize180; the cgame's 0x3003c400)
static inline float AngleNormalize180(float a)
{
	a = AngleNormalize360(a);
	return a > 180.0f ? a - 360.0f : a;
}
