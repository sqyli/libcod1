// libcod1 engine: the weapon's angles as the game module computes them each think (bg_weapon's
// 0x20011f00..0x20013270): the view's damage kick and aim-down-sight bob, the gun's sway, its
// rotation by speed, idle motion, bob, damage kick and recoil spring. While aiming they turn the
// fire direction (ClientThink_real). x87 code: 53-bit intermediates (double), its float stores kept.
#include "g_local.h"
#include <math.h>

static const float TWO_PI = 6.28318548f;
static const float BOB_PHASE = 0.0246399f; // 2 pi / 255 (0x3cc9d9b5)

static float stance_bob(const playerstate_t *ps) // the bob amplitude per unit of speed by the target stance
{
	return ps->view_height_target == ps->prone_view_height ? 0.03f
	       : ps->view_height_target == ps->crouch_view_height ? 0.0075f : 0.007f;
}

static float fabs_f(float f) { return fabsf(f); }

// BG_GetSpeed 0x2000c7c0: horizontal, or up a ladder (none in the first half second)
double BG_GetSpeed(const playerstate_t *ps, int time)
{
	if (!(ps->pm_flags & PMF_LADDER))
		return sqrt((double)ps->velocity[1] * ps->velocity[1] + (double)ps->velocity[0] * ps->velocity[0]);
	if (time - ps->jump_time < 500)
		return 0;
	return ps->velocity[2];
}

// 0x20011f00 / 0x20011f80: the vertical and horizontal bob by the bob cycle's phase
static double bob_vertical(const playerstate_t *ps, float phase, float speed, float max)
{
	double a = (double)speed * stance_bob(ps);
	float amp = (float)a;
	if (a > max)
		amp = max;
	return (sin((double)phase * 4.0f + (double)1.57079637f) * 0.2f + sin((double)phase + phase)) * amp * 0.75f;
}

static double bob_horizontal(const playerstate_t *ps, float phase, float speed, float max)
{
	double amp = (double)speed * stance_bob(ps);
	if (amp > max)
		amp = max;
	return sin(phase) * amp;
}

// -- the view (BG_CalculateViewAngles 0x20012da0)

// 0x20012bc0: up over 100 ms, back over 400 (less while aiming a scoped weapon)
static void view_damage_kick(const bg_view_state_t *s, float angles[3])
{
	if (!s->kick_time)
		return;
	const playerstate_t *ps = s->ps;
	float half = ps->weapon_pos_frac * 0.5f;
	double scale = 1.0 - half;
	if (ps->weapon_pos_frac != 0 && bg_weapons[ps->weapon].ads_overlay_reticle)
		scale = ((double)half + 1) * scale;
	double t = s->time - s->kick_time, k;
	if (t < 100) {
		double f = t * 0.01f;
		k = (2 - fabs_f((float)f)) * f;
	} else {
		double g = 1 - (t - 100) * 0.0025f;
		if (g <= 0)
			return;
		g = 1 - g;
		k = 1 - (2 - fabs_f((float)g)) * g;
	}
	k = scale * k;
	angles[0] = (float)(k * s->kick_pitch + angles[0]);
	angles[2] = (float)(k * s->kick_roll + angles[2]);
}

// 0x20012cd0: the aiming view bobs by adsViewBobMult
static void view_ads_bob(const bg_view_state_t *s, float angles[3])
{
	const playerstate_t *ps = s->ps;
	const weapon_info_t *w = &bg_weapons[ps->weapon];
	if (ps->eflags & EF_TURRET_STANCES || ps->weapon_pos_frac == 0 || w->ads_view_bob_mult == 0)
		return;
	float phase = (float)((double)(ps->bob_cycle & 0xff) * BOB_PHASE + TWO_PI);
	angles[0] = (float)(angles[0] - bob_vertical(ps, phase, s->xyspeed, 45) * w->ads_view_bob_mult * ps->weapon_pos_frac);
	angles[1] = (float)(angles[1] - bob_horizontal(ps, phase, s->xyspeed, 45) * w->ads_view_bob_mult * ps->weapon_pos_frac);
}

void BG_CalculateViewAngles(const bg_view_state_t *s, float angles[3])
{
	VectorClear(angles);
	view_damage_kick(s, angles);
	view_ads_bob(s, angles);
}

// -- sway (BG_CalculateWeaponPosition_Sway 0x20012e00): the gun lags the view's turn

// eases *v toward target by ft * d * rate unless it is within 0.001 or would overshoot
static void ease(float *v, float target, float ft, float rate)
{
	float d = target - *v;
	float step = (float)((double)ft * d * rate);
	if ((double)fabs_f(d) > (double)0.001f && fabs_f(step) <= fabs_f(d))
		*v = step + *v;
	else
		*v = target;
}

void BG_CalculateWeaponPosition_Sway(const playerstate_t *ps, float sway_offsets[3], float sway_angles[3], float prev_angles[3],
				     float scale, int msec)
{
	const weapon_info_t *w = &bg_weapons[ps->weapon];
	float frac = ps->weapon_pos_frac, s[6];
	if (w->aim_down_sight && frac > 0) {
		if (w->ads_overlay_reticle)
			return;
		for (int i = 0; i < 6; i++)
			s[i] = (float)(((double)w->ads_sway[i] - w->sway[i]) * frac + w->sway[i]);
	} else
		for (int i = 0; i < 6; i++)
			s[i] = w->sway[i];
	// max angle, lerp speed, pitch scale, yaw scale, horizontal scale, vertical scale
	s[2] *= scale, s[3] *= scale, s[4] *= scale, s[5] *= scale;
	float dp = AngleSubtract(ps->viewangles[0], prev_angles[0]), dy = AngleSubtract(ps->viewangles[1], prev_angles[1]);
	float neg = -s[0];
	if (dp < neg)
		dp = neg;
	else if (dp > s[0])
		dp = s[0];
	if (dy < neg)
		dy = neg;
	else if (dy > s[0])
		dy = s[0];
	float horiz = dy * s[4], vert = dp * s[5];
	float ft = (float)msec;
	ft = ft * 0.001f;
	ease(&sway_offsets[1], horiz, ft, s[1]);
	ease(&sway_offsets[2], vert, ft, s[1]);
	float tp = dp * s[2], ty = dy * s[3];
	while (tp - sway_angles[0] > 180)
		tp -= 360;
	while (ty - sway_angles[1] > 180)
		ty -= 360;
	float a0 = sway_angles[0], a1 = sway_angles[1];
	ease(&a0, tp, ft, s[1]);
	sway_angles[0] = a0;
	ease(&a1, ty, ft, s[1]);
	sway_angles[0] = G_AngleNormalize180(a0);
	sway_angles[1] = G_AngleNormalize180(a1);
	VectorCopy(ps->viewangles, prev_angles);
}

// -- the gun (BG_CalculateWeaponAngles 0x20012b00)

// eases *v toward target by (target - v) * rate * ft, at least 0.1 a second, never past it
static void ease_rot(float *v, double target, double rate, float ft)
{
	double step = (target - *v) * rate * ft;
	if (*v < target) {
		float lim = ft * 0.1f;
		if (step < lim)
			step = lim;
		float n = (float)(step + *v);
		*v = n;
		if (n > target)
			*v = (float)target;
	} else {
		float lim = ft * -0.1f;
		if (step > lim)
			step = lim;
		float n = (float)(step + *v);
		*v = n;
		if (n < target)
			*v = (float)target;
	}
}

// 0x20011fd0: the stance's rotation above its min speed (not while reloading), faded out over the
// first half of the aim
static void base_rotation(bg_weapon_state_t *s, float angles[3])
{
	const playerstate_t *ps = s->ps;
	const weapon_info_t *w = &bg_weapons[ps->weapon];
	int prone = ps->eflags & EF_PRONE, crouch = ps->eflags & EF_CROUCHING;
	double min = prone ? w->rot_min_speed[2] : crouch ? w->rot_min_speed[1] : w->rot_min_speed[0];
	double pitch;
	float yaw, roll;
	if (min < s->xyspeed && ps->weapon_state != WEAPON_RELOADING) {
		float f = (float)(((double)s->xyspeed - min) / ((double)ps->speed - min));
		if (0 > f)
			f = 0;
		else if (1 < f)
			f = 1;
		const float *r = prone ? w->prone_rot : crouch ? w->ducked_rot : w->stand_rot;
		pitch = (double)f * r[0];
		yaw = f * r[1];
		roll = f * r[2];
	} else
		pitch = 0, yaw = roll = 0;
	if (ps->weapon_pos_frac != 0) {
		double k = 1.0 - ps->weapon_pos_frac;
		pitch = k * pitch;
		yaw = (float)(yaw * k);
		roll = (float)(k * roll);
	}
	double rate = (float)ps->prone_view_height == ps->view_height_current ? w->pos_prone_rot_rate : w->pos_rot_rate;
	if (pitch != s->rot[0])
		ease_rot(&s->rot[0], pitch, rate, s->frametime);
	if (s->rot[1] != yaw)
		ease_rot(&s->rot[1], yaw, rate, s->frametime);
	if (s->rot[2] != roll)
		ease_rot(&s->rot[2], roll, rate, s->frametime);
	if (ps->weapon_pos_frac == 0) {
		for (int i = 0; i < 3; i++)
			angles[i] = s->rot[i] + angles[i];
	} else if (ps->weapon_pos_frac < 0.5f) {
		double k = 1.0 - ((double)ps->weapon_pos_frac + ps->weapon_pos_frac);
		for (int i = 0; i < 3; i++)
			angles[i] = (float)(k * s->rot[i] + angles[i]);
	}
}

// 0x20012410: the idle sway, by stance (eased at 0.5 a second)
static void idle_angles(bg_weapon_state_t *s, float angles[3])
{
	const playerstate_t *ps = s->ps;
	const weapon_info_t *w = &bg_weapons[ps->weapon];
	double amount = w->aim_down_sight ? ((double)w->ads_idle_amount - w->hip_idle_amount) * ps->weapon_pos_frac + w->hip_idle_amount
			: w->hip_idle_amount != 0 ? w->hip_idle_amount : 80.0f;
	float factor = ps->eflags & EF_PRONE ? w->idle_prone_factor : ps->eflags & EF_CROUCHING ? w->idle_crouch_factor : 1;
	if (factor != s->idle_scale) {
		double step = (double)s->frametime * 0.5f;
		if (factor > s->idle_scale) {
			float n = (float)(step + s->idle_scale);
			s->idle_scale = n;
			if (n > factor)
				s->idle_scale = factor;
		} else {
			float n = (float)(s->idle_scale - step);
			s->idle_scale = n;
			if (n < factor)
				s->idle_scale = factor;
		}
	}
	amount = amount * s->idle_scale;
	angles[2] = (float)(sin((double)s->time * 0.0005f) * amount * 0.04f + angles[2]);
	angles[1] = (float)(sin((double)s->time * 0.0007f) * amount * 0.01f + angles[1]);
	angles[0] = (float)(sin((double)s->time * 0.001f) * amount * 0.01f + angles[0]);
}

// 0x20012520: the gun bobs with the steps (less while aiming, by adsBobFactor)
static void bob_angles(const bg_weapon_state_t *s, float angles[3])
{
	const playerstate_t *ps = s->ps;
	const weapon_info_t *w = &bg_weapons[ps->weapon];
	float phase = (float)((double)(ps->bob_cycle & 0xff) * BOB_PHASE + TWO_PI + 7.06858349f);
	float speed = s->xyspeed * 0.16f;
	double pitch = bob_vertical(ps, phase, speed, 10) * -1.0f;
	double amp = (double)speed * stance_bob(ps);
	if (amp > 10)
		amp = 10;
	float yaw = (float)(sin(phase) * amp * -1.0f);
	float phase2 = phase - 0.471238911f;
	double amp2 = (double)speed * 1.5f;
	double k2 = stance_bob(ps) * amp2;
	if (k2 > 10)
		k2 = 10;
	double sn = sin(phase2);
	float s2 = (float)sn;
	double roll;
	if (!(sn * k2 < 0))
		roll = 0;
	else {
		double k3 = amp2 * stance_bob(ps);
		if (k3 > 10)
			k3 = 10;
		roll = k3 * s2;
	}
	if (ps->weapon_pos_frac != 0) {
		double m = 1 - ps->weapon_pos_frac * (1.0 - w->ads_bob_factor);
		pitch = pitch * m;
		yaw = (float)(yaw * m);
		roll = roll * m;
	}
	angles[0] = (float)(pitch + angles[0]);
	angles[1] = yaw + angles[1];
	angles[2] = (float)(roll + angles[2]);
}

// 0x200126f0: the gun takes the damage kick too (up over 100 ms, back over 400, scaled by the aim)
static void gun_damage_kick(const bg_weapon_state_t *s, float angles[3])
{
	if (!s->kick_time)
		return;
	const playerstate_t *ps = s->ps;
	double f = ((double)ps->weapon_pos_frac + 1) * 0.5f;
	double up = 100.0f * f;
	float down = (float)(f * 400.0f);
	if (ps->weapon_pos_frac != 0 && bg_weapons[ps->weapon].ads_overlay_reticle)
		f = (1 - ps->weapon_pos_frac * 0.75f) * f;
	double t = s->time - s->kick_time, k;
	if (t < up) {
		double x = t / up;
		k = (2 - fabs_f((float)x)) * x;
	} else {
		double g = 1 - (t - up) / down;
		if (g <= 0)
			return;
		g = 1 - g;
		k = 1 - (2 - fabs_f((float)g)) * g;
	}
	k = f * k;
	angles[0] = (float)(k * s->kick_pitch * 0.5f + angles[0]);
	angles[1] = (float)(angles[1] - k * s->kick_roll);
	angles[2] = (float)(k * s->kick_roll * 0.5f + angles[2]);
}

// 0x20012820: one axis of the recoil spring over dt; 1 once it has settled
static int recoil_spring(float *vel, float *pos, float dt, float max, float accel, float speed_max, float decay, float static_decay)
{
	if (fabs_f(*pos) < 0.25 && fabs_f(*vel) < 1.0) {
		*pos = *vel = 0;
		return 1;
	}
	float n = (float)((double)dt * *vel + *pos);
	*pos = n;
	if (n > max) {
		*pos = max;
		if (*vel > 0)
			*vel = 0;
	} else if (n < -max) {
		*pos = -max;
		if (*vel < 0)
			*vel = 0;
	}
	if (*pos > 0)
		*vel = (float)(*vel - (double)dt * accel);
	else if (*pos < 0)
		*vel = (float)((double)dt * accel + *vel);
	double v = *vel - (double)dt * *vel * decay;
	*vel = (float)v;
	if (v > 0) {
		*vel = (float)(v - (double)dt * static_decay);
		if (*vel < 0)
			*vel = 0;
	} else {
		*vel = (float)(v + (double)dt * static_decay);
		if (*vel > 0)
			*vel = 0;
	}
	if (*vel > speed_max)
		*vel = speed_max;
	else if (-speed_max > *vel)
		*vel = -speed_max;
	return 0;
}

// 0x20012970: the recoil, stepped 5 ms at a time until both axes settle; aiming weapons only
static void gun_kick(bg_weapon_state_t *s, float angles[3])
{
	const playerstate_t *ps = s->ps;
	const weapon_info_t *w = &bg_weapons[ps->weapon];
	if (!w->aim_down_sight)
		return;
	float frac = ps->weapon_pos_frac, k[4];
	for (int i = 0; i < 4; i++)
		k[i] = (float)(((double)w->ads_gun_kick[4 + i] - w->hip_gun_kick[4 + i]) * frac + w->hip_gun_kick[4 + i]);
	float left = s->frametime;
	while (left > 0) {
		float dt;
		if (left > 0.005) {
			dt = 0.005f;
			left = (float)((double)left - 0.005);
		} else
			dt = left, left = 0;
		int a = recoil_spring(&s->recoil_speed[0], &s->recoil[0], dt, w->gun_max[0], k[0], k[1], k[2], k[3]);
		int b = recoil_spring(&s->recoil_speed[1], &s->recoil[1], dt, w->gun_max[1], k[0], k[1], k[2], k[3]);
		if (a && b)
			break;
	}
	for (int i = 0; i < 3; i++)
		angles[i] = s->recoil[i] + angles[i];
}

void BG_CalculateWeaponAngles(bg_weapon_state_t *s, float angles[3])
{
	const playerstate_t *ps = s->ps;
	const weapon_info_t *w = &bg_weapons[ps->weapon];
	VectorClear(angles);
	if (ps->leanf != 0)
		angles[2] = (float)((2 - fabs_f(ps->leanf)) * (double)ps->leanf * -2.0f);
	if (w->aim_down_sight)
		angles[0] = w->ads_aim_pitch * ps->weapon_pos_frac;
	base_rotation(s, angles);
	idle_angles(s, angles);
	bob_angles(s, angles);
	gun_damage_kick(s, angles);
	gun_kick(s, angles);
	angles[0] = AngleSubtract(angles[0], s->sway_angles[0]);
	angles[1] = AngleSubtract(angles[1], s->sway_angles[1]);
}
