// libcod1 engine: trajectories (BG_EvaluateTrajectory 0x200051e0, ...Delta 0x20005500), shared by the
// game module and the client as the original's bg code: the cgame's copy (0x30005470) compiles to the
// same x87 code as the game DLL's. Float operations as that code (53-bit, so double here) with its
// float stores.
#include "bg.h"
#include "common.h"
#include "q_math.h"
#include <math.h>

// VectorNormalize2 0x20013a60: the squared length stored as a float, its root too; 1/len a float
float G_VectorNormalize2(const float v[3], float out[3])
{
	float len2 = (float)((double)v[0] * v[0] + (double)v[1] * v[1] + (double)v[2] * v[2]);
	float len = (float)sqrt(len2);
	if (len != 0) {
		float il = (float)(1.0 / len);
		out[0] = il * v[0], out[1] = il * v[1], out[2] = il * v[2];
	} else
		out[0] = out[1] = out[2] = 0;
	return len;
}

// BG_EvaluateTrajectory 0x200051e0
void BG_EvaluateTrajectory(const trajectory_t *tr, int time, float result[3])
{
	double f;
	switch (tr->type) {
	case TR_STATIONARY:
	case TR_INTERPOLATE:
	case 8:
		result[0] = tr->base[0], result[1] = tr->base[1], result[2] = tr->base[2];
		return;
	case TR_LINEAR:
		f = (double)(time - tr->time) * 0.001f;
		break;
	case TR_LINEAR_STOP:
		if (time > tr->time + tr->duration)
			time = tr->time + tr->duration;
		f = (double)(time - tr->time) * 0.001f;
		if (f < 0)
			f = 0;
		break;
	case TR_SINE:
		f = sin((double)(time - tr->time) / tr->duration * (double)6.28318548f);
		break;
	case TR_GRAVITY:
	case TR_GRAVITY_LOW:
	case TR_GRAVITY_LINEAR: {
		f = (double)(time - tr->time) * 0.001f;
		result[0] = (float)(f * tr->delta[0] + tr->base[0]);
		result[1] = (float)(f * tr->delta[1] + tr->base[1]);
		double z = f * tr->delta[2] + tr->base[2];
		if (tr->type == TR_GRAVITY)
			z -= f * f * 400.0f; // half of 800
		else if (tr->type == TR_GRAVITY_LOW)
			z -= f * f * 0x1.e00002p+6f; // 120 and a bit (0x42f00001)
		else
			z -= f * 80.0f;
		result[2] = (float)z;
		return;
	}
	case TR_ACCELERATE:
	case TR_DECELERATE: {
		if (time > tr->time + tr->duration)
			time = tr->time + tr->duration;
		float t = (float)((double)(time - tr->time) * 0.001f);
		double len = sqrt((double)tr->delta[2] * tr->delta[2] + (double)tr->delta[1] * tr->delta[1] + (double)tr->delta[0] * tr->delta[0]);
		float speed = (float)(len / ((double)tr->duration * 0.001f));
		G_VectorNormalize2(tr->delta, result);
		if (tr->type == TR_ACCELERATE) {
			double k = (double)speed * t * t * 0.5f;
			result[0] = (float)(k * result[0] + tr->base[0]);
			result[1] = (float)(k * result[1] + tr->base[1]);
			result[2] = (float)(k * result[2] + tr->base[2]);
			return;
		}
		// x uses the spring term from its register, y and z its stored copy; z's sum is stored too
		double a = (double)t * tr->delta[0] + tr->base[0], b = (double)t * tr->delta[1] + tr->base[1];
		float c = (float)((double)t * tr->delta[2] + tr->base[2]);
		double k = (double)speed * t * t * -0.5f;
		float kf = (float)k;
		result[0] = (float)(k * result[0] + a);
		result[1] = (float)((double)kf * result[1] + b);
		result[2] = (float)((double)kf * result[2] + c);
		return;
	}
	default:
		Com_Error("BG_EvaluateTrajectory: unknown trType: %i", tr->time);
	}
	result[0] = (float)(f * tr->delta[0] + tr->base[0]);
	result[1] = (float)(f * tr->delta[1] + tr->base[1]);
	result[2] = (float)(f * tr->delta[2] + tr->base[2]);
}

// BG_EvaluateTrajectoryDelta 0x20005500. Kept from the DLL: the accelerating mover's delta is the
// delta times t^2, the decelerating one's times t
void BG_EvaluateTrajectoryDelta(const trajectory_t *tr, int time, float result[3])
{
	double f;
	switch (tr->type) {
	case TR_LINEAR:
		result[0] = tr->delta[0], result[1] = tr->delta[1], result[2] = tr->delta[2];
		return;
	case TR_LINEAR_STOP:
		if (time > tr->time + tr->duration)
			break;
		result[0] = tr->delta[0], result[1] = tr->delta[1], result[2] = tr->delta[2];
		return;
	case TR_SINE:
		f = cos((double)(time - tr->time) / tr->duration * (double)6.28318548f) * 0.5f;
		goto scaled;
	case TR_GRAVITY:
	case TR_GRAVITY_LOW:
	case TR_GRAVITY_LINEAR: {
		f = (double)(time - tr->time) * 0.001f;
		float g = tr->type == TR_GRAVITY ? 800.0f : tr->type == TR_GRAVITY_LOW ? 0x1.e00002p+7f : 160.0f;
		result[0] = tr->delta[0], result[1] = tr->delta[1];
		result[2] = (float)(tr->delta[2] - f * g);
		return;
	}
	case TR_ACCELERATE:
		if (time > tr->time + tr->duration)
			break;
		f = (double)(time - tr->time) * 0.001f;
		f = f * f;
		goto scaled;
	case TR_DECELERATE:
		if (time > tr->time + tr->duration)
			break;
		f = (double)(time - tr->time) * 0.001f;
		goto scaled;
	case TR_STATIONARY:
	case TR_INTERPOLATE:
		break;
	default:
		Com_Error("BG_EvaluateTrajectoryDelta: unknown trType: %i", tr->time);
	}
	result[0] = result[1] = result[2] = 0;
	return;
scaled:
	result[0] = (float)(f * tr->delta[0]);
	result[1] = (float)(f * tr->delta[1]);
	result[2] = (float)(f * tr->delta[2]);
}
