// libcod1 engine: player body angles, from cgame 1.1 (CG_PlayerAngles 0x300040e0, its swing
// 0x30003ec0) and the shared BG_Player_DoControllers (cod_lnxded 1.1d game module, symbols).
// The legs and torso swing toward the view: the legs keep their yaw within 40 degrees while
// standing still, the torso follows the view (with 0.3 of the movement direction when moving),
// the torso pitch is 0.6 of the view's. The model is drawn at the view yaw; tag_origin turns the
// legs back by their offset, the spine bones spread the torso's offset from the legs (yaw
// 0.4/0.4/0.2, pitch 0.2/0.3/0.5), neck and head 0.3/0.7 of the view's offset from the torso.
// Leaning rolls the torso and head and shifts tag_origin sideways.
#include "cg_player.h"
#include "common.h"
#include "q_math.h"
#include "xanim.h"
#include <math.h>
#include <string.h>

#define EF_DEAD 0x1
#define EF_CROUCHING 0x20
#define EF_PRONE 0x40
#define EF_FIRING 0x400
#define EF_MOUNTED 0xc000
#define MT_IDLE (1 << 1 | 1 << 2) // idle, idlecr
#define MT_CLIMBING (1 << 16 | 1 << 17) // climbup, climbdown

static float angle_short(float a) // through ANGLE2SHORT and back: [0, 360)
{
	return (float)((int)lrintf(a * (65536.0f / 360)) & 65535) * (360.0f / 65536);
}


static float angle_normalize180(float a)
{
	a = angle_short(a);
	return a > 180 ? a - 360 : a;
}

static void swing(float target, float tolerance, float clamp, float speed, float *angle, int *swinging, int frametime)
{
	if (!*swinging) {
		float d = AngleSubtract(*angle, target);
		if (d <= tolerance && d >= -tolerance)
			return;
		*swinging = 1;
	}
	float d = AngleSubtract(target, *angle), scale = fabsf(d) * 0.05f;
	if (scale < 0.5f)
		scale = 0.5f;
	float move = frametime * scale * speed;
	if (d < 0) {
		move = -move;
		*swinging = move > d;
		if (move <= d)
			move = d;
	} else {
		*swinging = move < d;
		if (move >= d)
			move = d;
	}
	*angle = angle_short(*angle + move);
	d = AngleSubtract(target, *angle);
	if (d > clamp)
		*angle = angle_short(target - (clamp - 1));
	else if (d < -clamp)
		*angle = angle_short(target + (clamp - 1));
}

void CG_PlayerAngles(player_angles_t *a, const player_pose_t *p, int frametime)
{
	float speed = Cvar_Get("bg_swingSpeed", "0.2", CVAR_CHEAT)->value;
	float head = angle_short(p->angles[1]), md = p->movement_dir, moving = head + md;
	// the movetypes of the last legs clip that had any (ci+0x410: set after this, 0x30004380)
	int f = p->eflags, mt = a->movetype, climbing = (mt & MT_CLIMBING) != 0;
	if (f & EF_MOUNTED || climbing || !(mt & MT_IDLE))
		a->legs_yawing = 1, a->torso_yawing = a->torso_pitching = 1;
	else if (f & EF_FIRING)
		a->torso_yawing = a->torso_pitching = 1;

	float target = head, clamp = 90, legs = moving;
	if (f & EF_DEAD)
		legs = head;
	else if (climbing)
		target = moving, clamp = 0;
	else if (f & EF_PRONE)
		;
	else if (f & EF_FIRING)
		clamp = 45;
	else if (!(f & 0x200))
		target = md * 0.3f + head;
	swing(target, 0, clamp, speed, &a->torso_yaw, &a->torso_yawing, frametime);

	if (f & EF_DEAD) {
		swing(legs, 0, 150, speed, &a->legs_yaw, &a->legs_yawing, frametime);
	} else if (f & EF_PRONE) {
		a->legs_yawing = 0;
		a->legs_yaw = moving;
	} else if (XAnim_PlayerAnimStrafe(p->legs_anim)) { // the clip turns the legs itself: toward the view
		a->legs_yawing = 0;
		swing(head, 0, 150, speed, &a->legs_yaw, &a->legs_yawing, frametime);
	} else
		swing(legs, a->legs_yawing ? 0 : 40, 150, speed, &a->legs_yaw, &a->legs_yawing, frametime);
	if (f & EF_MOUNTED)
		a->torso_yaw = a->legs_yaw = head;
	else if (climbing)
		a->torso_yaw = a->legs_yaw = moving;

	float pitch = 0;
	if (!(f & (EF_DEAD | EF_MOUNTED)) && !climbing) {
		pitch = p->angles[0];
		if (pitch > 180)
			pitch -= 360;
		pitch *= 0.6f;
	}
	swing(pitch, 0, 45, 0.15f, &a->torso_pitch, &a->torso_pitching, frametime);
	if (XAnim_PlayerAnimMovetypes(p->legs_anim))
		a->movetype = XAnim_PlayerAnimMovetypes(p->legs_anim);
}

static int ctrl(dobj_ctrl_t *out, int n, const char *bone, float pitch, float yaw, float roll)
{
	out[n] = (dobj_ctrl_t){.angles = {pitch, yaw, roll}};
	SDL_strlcpy(out[n].bone, bone, sizeof out[n].bone);
	return n + 1;
}

int CG_PlayerControllers(const player_angles_t *a, const player_pose_t *p, dobj_ctrl_t *out, float *yaw)
{
	int f = p->eflags, n = 0, prone = f & EF_PRONE, crouch = f & EF_CROUCHING;
	*yaw = p->angles[1];
	if (f & EF_MOUNTED)
		return 0;
	float head[3] = {p->angles[0], p->angles[1], p->angles[2]}, torso[3] = {0, a->torso_yaw, 0},
	      legs[3] = {0, a->legs_yaw, 0}, trans[3] = {0, 0, p->torso_height};
	if (!(a->movetype & MT_CLIMBING)) {
		torso[0] = a->torso_pitch;
		if (prone) {
			float t = angle_normalize180(torso[0]);
			torso[0] = t * (t > 0 ? 0.5f : 0.25f);
		}
	}
	for (int k = 0; k < 3; k++)
		head[k] = AngleSubtract(head[k], torso[k]);
	for (int k = 0; k < 3; k++)
		torso[k] = AngleSubtract(torso[k], legs[k]);
	float lean = (2 - fabsf(p->leanf)) * p->leanf; // GetLeanFraction
	head[2] = torso[2] = 0;
	if (lean != 0) {
		float r = lean * 50 * 0.925f;
		torso[2] = head[2] = crouch ? r * (lean > 0 ? 1.5f : 1.8f) : r;
		if (!crouch && prone)
			head[2] = r * 0.5f;
		trans[1] = prone ? -lean * 2.5f : crouch ? -lean * 1.5f : -lean;
	}
	if (!(f & EF_DEAD))
		legs[1] = AngleSubtract(a->legs_yaw, p->angles[1]);
	if (!prone)
		legs[2] += lean * 50 * 0.075f;
	else
		legs[0] += p->torso_pitch;
	out[n] = (dobj_ctrl_t){.bone = "tag_origin", .angles = {legs[0], legs[1], legs[2]}, .local = 1};
	memcpy(out[n++].trans, trans, sizeof trans);
	float waist = p->torso_pitch != 0 || p->waist_pitch != 0 ? AngleSubtract(p->torso_pitch, p->waist_pitch) : 0;
	if (!prone) {
		n = ctrl(out, n, "back_low", torso[0] * 0.2f + waist, torso[1] * 0.4f, torso[2] * 0.5f);
		n = ctrl(out, n, "back_mid", torso[0] * 0.3f, torso[1] * 0.4f, torso[2] * 0.5f);
		n = ctrl(out, n, "back_up", torso[0] * 0.5f, torso[1] * 0.2f, torso[2] * -0.6f);
	} else {
		n = ctrl(out, n, "back_low", waist, torso[2] * -1.2f, torso[2] * 0.3f);
		n = ctrl(out, n, "back_mid", 0, torso[1] * 0.1f - torso[2] * 0.2f, torso[2] * 0.2f);
		n = ctrl(out, n, "back_up", torso[0], torso[1] * 0.8f + torso[2], torso[2] * -0.2f);
	}
	n = ctrl(out, n, "neck", head[0] * 0.3f, head[1] * 0.3f, 0);
	n = ctrl(out, n, "head", head[0] * 0.7f, head[1] * 0.7f, head[2] * -0.3f);
	if (p->waist_pitch != 0 || p->torso_pitch != 0)
		n = ctrl(out, n, "pelvis", AngleSubtract(p->waist_pitch, p->torso_pitch), 0, 0);
	return n;
}

// ---- the view weapon's motion. Sway (0x30012ef0): the gun lags the view's turning: the turn since
// the last frame (clamped to swayMaxAngle) scaled into angle and side/up offsets the gun eases
// toward at swayLerpSpeed (the ads* set at the sight fraction; none while aiming a scoped
// weapon). Move (0x300362c0): above the stance's min speed the gun shifts by the stance's
// *Move (scaled by the speed fraction, plus cg_gun_move_*), crouched/prone by *Ofs (plus
// cg_gun_ofs_*), eased at posMoveRate/posProneMoveRate (plus cg_gun_move_rate); gone while
// aiming. Lean (0x30036990): the gun drops toward the lean, gone while aiming.

// eases *v toward target by d * rate * frametime, all the way when that would overshoot
static void ease(float *v, float target, float rate, float frametime)
{
	float d = target - *v, step = frametime * 0.001f * d * rate;
	*v = fabsf(d) > 0.001f && fabsf(step) <= fabsf(d) ? *v + step : target;
}

// moves *v toward target at d * rate per second, at least 0.0001 per ms, never past it
static void ease_move(float *v, float target, float rate, float frametime)
{
	if (*v == target)
		return;
	float step = (target - *v) * rate * frametime * 0.001f;
	if (target <= *v) {
		step = step > frametime * -0.0001f ? frametime * -0.0001f : step;
		*v = *v + step < target ? target : *v + step;
	} else {
		step = step < frametime * 0.0001f ? frametime * 0.0001f : step;
		*v = *v + step > target ? target : *v + step;
	}
}

void CG_ViewWeaponMotion(view_motion_t *m, const playerstate_t *ps, const weapon_info_t *w, int time, int frametime,
			 float offset[3], float angles[2])
{
	float frac = w->aim_down_sight ? ps->weapon_pos_frac : 0;
	if (!m->started)
		m->last_angles[0] = ps->viewangles[0], m->last_angles[1] = ps->viewangles[1], m->started = 1;
	// sway
	if (!(frac > 0 && w->aim_down_sight && w->ads_overlay_reticle)) {
		float s[6];
		for (int k = 0; k < 6; k++)
			s[k] = w->aim_down_sight ? w->sway[k] + (w->ads_sway[k] - w->sway[k]) * frac : w->sway[k];
		float shock = CG_ShockSwayScale(w, time); // the targets' scale (0x300361f0)
		for (int k = 2; k < 6; k++)
			s[k] *= shock;
		float d[2];
		for (int k = 0; k < 2; k++) {
			d[k] = AngleSubtract(ps->viewangles[k], m->last_angles[k]);
			d[k] = d[k] < -s[0] ? -s[0] : d[k] > s[0] ? s[0] : d[k];
		}
		ease(&m->sway_pos[0], d[1] * s[4], s[1], frametime);
		ease(&m->sway_pos[1], d[0] * s[5], s[1], frametime);
		float target[2] = {d[0] * s[2], d[1] * s[3]};
		for (int k = 0; k < 2; k++) {
			while (target[k] - m->sway_angles[k] > 180)
				target[k] -= 360;
			ease(&m->sway_angles[k], target[k], s[1], frametime);
			m->sway_angles[k] = angle_normalize180(m->sway_angles[k]);
		}
	}
	m->last_angles[0] = ps->viewangles[0], m->last_angles[1] = ps->viewangles[1];

	// move
	int prone = ps->eflags & EF_PRONE, crouch = ps->eflags & EF_CROUCHING;
	float min = Cvar_Get("cg_gun_move_minspeed", "0", CVAR_CHEAT)->value +
		    (prone ? w->prone_move_min_speed : crouch ? w->ducked_move_min_speed : w->stand_move_min_speed);
	float speed = CG_XYSpeed(ps, time), target[3] = {0};
	static const char *const move_cvars[3] = {"cg_gun_move_f", "cg_gun_move_r", "cg_gun_move_u"},
				 *const ofs_cvars[3] = {"cg_gun_ofs_f", "cg_gun_ofs_r", "cg_gun_ofs_u"};
	if (speed > min && ps->weapon_state != 5) { // not in WEAPON_RELOADING (that state only)
		float f = (speed - min) / ((float)ps->speed - min);
		f = f < 0 ? 0 : f > 1 ? 1 : f;
		const float *mv = prone ? w->prone_move : crouch ? w->ducked_move : w->stand_move;
		for (int k = 0; k < 3; k++)
			target[k] = f * mv[k] + Cvar_Get(move_cvars[k], "0", CVAR_CHEAT)->value * f;
	}
	const float *ofs = ps->view_height_target == ps->crouch_view_height ? w->ducked_ofs
			   : ps->view_height_target == ps->prone_view_height ? w->prone_ofs : NULL;
	for (int k = 0; k < 3 && ofs; k++)
		target[k] += ofs[k] + Cvar_Get(ofs_cvars[k], "0", CVAR_CHEAT)->value;
	float rate = Cvar_Get("cg_gun_move_rate", "0", CVAR_CHEAT)->value +
		     (ps->view_height_current == (float)ps->prone_view_height ? w->pos_prone_move_rate : w->pos_move_rate);
	for (int k = 0; k < 3; k++)
		ease_move(&m->move[k], target[k], rate, frametime);
	float keep = frac == 0 ? 1 : frac < 0.5f ? 1 - 2 * frac : 0;
	for (int k = 0; k < 3; k++)
		offset[k] = m->move[k] * keep;

	// lean: toward the lean's side and down
	if (ps->leanf != 0 && frac < 1) {
		float lean = (2 - fabsf(ps->leanf)) * ps->leanf, r = (1 - frac) * lean * 1.6f;
		float a = lean * -2 * (float)(M_PI / 180);
		offset[1] += -cosf(a) * r;
		offset[2] += -sinf(a) * r;
	}
	offset[1] -= m->sway_pos[0];
	offset[2] += m->sway_pos[1];
	angles[0] = m->sway_angles[0], angles[1] = m->sway_angles[1];
}

// ---- the first-person view's offsets (CG_OffsetFirstPersonView 0x30032ae0, after the damage kick).
// Bob: the playerstate's bobCycle as a phase, scaled by the speed (cg_bobAmplitude* by the target
// stance, at most cg_bobMax), up as sin 2p + 0.2 sin(4p + pi/2), sideways along the view's right
// as sin p; aiming, the angles bob the same way by adsViewBobMult (0x30012dc0, fixed amplitudes,
// at most 45). Landing (EV_LANDING_HARD/DAMAGE, our own only) drops the eye by the event's kick
// over 150 ms and brings it back over 300; a step up (EV_STEP) is smoothed over 100 ms; leaning
// moves the eye along the right of (0, yaw, lean * 16) by lean * 20 (AddLeanToPosition). No roll.
static int land_time, step_time;
static float land_change, step_change;

float CG_XYSpeed(const playerstate_t *ps, int time)
{
	if (ps->pm_flags & PMF_LADDER)
		return time - ps->jump_time < 500 ? 0 : ps->velocity[2];
	return sqrtf(ps->velocity[0] * ps->velocity[0] + ps->velocity[1] * ps->velocity[1]);
}

// EV_LANDING_HARD's parm is the kick; EV_LANDING_DAMAGE's the damage, back to the fall height
void CG_Landing(int time, int parm, int damage)
{
	if (damage) {
		float h = (float)parm * 0.01f * (480.0f - 256.0f) + 256.0f; // bg_fallDamageMax/MinHeight
		if (h <= 12)
			return;
		parm = (int)(((h - 12) * 0.03846154f + 1) * 4);
		if (parm > 24)
			parm = 24;
		else if (parm < 1)
			return;
	}
	land_time = time;
	land_change = -(float)parm;
}

void CG_ClearViewBob(void) { land_time = step_time = 0, land_change = step_change = 0; }

void CG_Step(int time, int parm)
{
	float left = time - step_time < 100 ? (float)(100 - (time - step_time)) * step_change * 0.01f * 0.9f : 0;
	step_change = (float)(parm - 128) + left;
	step_change = step_change > 24 ? 24 : step_change < -16 ? -16 : step_change;
	step_time = time;
}

// the gun's own share of the landing (CG_CalculateWeaponPosition)
float CG_LandGunDip(int time)
{
	int t = time - land_time;
	return t < 150 ? (float)t * land_change * 0.25f / 150 : t < 450 ? (float)(450 - t) * land_change * 0.25f / 300 : 0;
}

static float bob_amp(const playerstate_t *ps, float speed, float prone, float ducked, float standing, float max)
{
	float a = speed * (ps->view_height_target == ps->prone_view_height ? prone
			   : ps->view_height_target == ps->crouch_view_height ? ducked : standing);
	return a > max ? max : a;
}

static float bob_up(float phase, float amp)
{
	return (sinf(phase + phase) + sinf(phase * 4 + 1.5707964f) * 0.2f) * amp * 0.75f;
}

void CG_OffsetFirstPersonView(const playerstate_t *ps, int time, float org[3], float ang[3])
{
	const weapon_info_t *w = &bg_weapons[ps->weapon > 0 && ps->weapon <= bg_num_weapons ? ps->weapon : 0];
	float speed = CG_XYSpeed(ps, time);
	if (!(ps->eflags & EF_MOUNTED) && ps->weapon_pos_frac != 0 && w->ads_view_bob_mult != 0) {
		float p = (float)(ps->bob_cycle & 255) * 0.024639944f + 6.2831855f, a = bob_amp(ps, speed, 0.03f, 0.0075f, 0.007f, 45);
		ang[0] -= bob_up(p, a) * w->ads_view_bob_mult * ps->weapon_pos_frac;
		ang[1] -= sinf(p) * a * w->ads_view_bob_mult * ps->weapon_pos_frac;
	}
	org[2] += ps->view_height_current;
	if (ps->eflags & EF_MOUNTED)
		return;
	float phase = (float)(ps->bob_cycle & 255) / 255 * 6.2831855f + 6.2831855f;
	float max = Cvar_Get("cg_bobMax", "8", CVAR_CHEAT)->value;
	float a = bob_amp(ps, speed, Cvar_Get("cg_bobAmplitudeProne", "0.03", CVAR_CHEAT)->value,
			  Cvar_Get("cg_bobAmplitudeDucked", "0.0075", CVAR_CHEAT)->value,
			  Cvar_Get("cg_bobAmplitudeStanding", "0.007", CVAR_CHEAT)->value, max);
	org[2] += bob_up(phase, a);
	float right[3], side = sinf(phase) * a;
	BG_AngleVectors(ang, NULL, right, NULL);
	for (int k = 0; k < 3; k++)
		org[k] += right[k] * side;
	// landing
	int t = time - land_time;
	if (t < 0)
		land_time = time - 450;
	float ft = (float)t;
	if (ft < 150)
		org[2] += land_change * ft / 150;
	else if (ft < 450)
		org[2] += land_change * (1 - (ft - 150) / 300);
	// step
	t = time - step_time;
	if (t < 0)
		step_time = time;
	if (t < 100)
		org[2] -= (float)(100 - t) * step_change * 0.01f;
	// lean
	BG_AddLeanToPosition(org, ang[1], ps->leanf, 16, 20);
	if (org[2] < ps->origin[2] + 8)
		org[2] = ps->origin[2] + 8;
}

// ---- recoil, the view kick. On a shot (0x30038850): pitch and yaw speeds from the weapon's hip
// ViewKick ranges, or the ads ones when fully aimed (MSVC rand: (max - min) * rand / 32768 + min),
// roll -0.5 of the yaw. Each frame (0x300328b0, in steps of at most 5 ms) the angles move by their
// speed (0.06 of it while heading back to 0), the speed pulls them home at ViewKickCenterSpeed (hip
// up to half aimed, 2400 without a weapon), and they stay within 10 degrees
static float kick_rand(view_kick_t *k, const float *range)
{
	k->seed = k->seed * 214013 + 2531011;
	return (range[1] - range[0]) * (float)(k->seed >> 16 & 0x7fff) * (1.0f / 32768) + range[0];
}

void CG_ViewKickFire(view_kick_t *k, const weapon_info_t *w, float weapon_pos_frac)
{
	const float *r = weapon_pos_frac == 1 ? w->ads_view_kick : w->hip_view_kick;
	float pitch = kick_rand(k, r), yaw = kick_rand(k, r + 2);
	k->avel[0] = -pitch, k->avel[1] = yaw, k->avel[2] = yaw * -0.5f;
}

void CG_ViewKickFrame(view_kick_t *k, int msec, const weapon_info_t *w, float weapon_pos_frac)
{
	float center = !w ? 2400 : weapon_pos_frac <= 0.5f ? w->hip_view_kick[4] : w->ads_view_kick[4];
	for (; msec >= 1; msec -= 5) {
		float dt = (msec < 5 ? msec : 5) * 0.001f;
		for (int i = 0; i < 3; i++) {
			float *v = &k->avel[i], *a = &k->angles[i];
			if (*a != 0)
				*v += (*a > 0 ? -1 : 1) * center * dt;
			else if (*v == 0)
				continue;
			float d = dt * *v;
			if (d * *a < 0)
				d *= 0.06f;
			d += *a;
			if (d * *a < 0)
				*a = 0;
			else {
				*a = d;
				if (d != 0 && fabsf(d) <= 10)
					continue;
				if (d != 0)
					*a = d <= 0 ? -10 : 10;
			}
			*v = 0;
		}
	}
}

// ---- the gun's aim: where it points while aiming, for the crosshair and the sight overlay
// (CG_AddViewWeapon 0x300371f0 runs 0x30012bf0 on a copy of this state each frame, then turns the
// result into the view's frame; only the projection of it is used, the model is placed apart)

// a shot's gun kick: the spring's speeds get the weapon's hip ranges, or the ads ones once aiming
// at all (0x30038850 after the view kick: same random sequence)
void CG_GunKickFire(gun_aim_t *g, view_kick_t *k, const weapon_info_t *w, float weapon_pos_frac)
{
	const float *r = weapon_pos_frac <= 0 ? w->hip_gun_kick : w->ads_gun_kick;
	float pitch = kick_rand(k, r);
	g->kick_vel[0] += pitch;
	g->kick_vel[1] += kick_rand(k, r + 2);
}

// one axis of the kick spring over dt: position by the speed (held within max), the speed pulled
// back by accel, slowed by speed decay and static decay, held within speed max (0x30012910)
static void kick_spring(float *vel, float *pos, float dt, float max, float accel, float speed_max, float decay,
			float static_decay)
{
	*pos += dt * *vel;
	if (*pos > max) {
		*pos = max;
		if (*vel > 0)
			*vel = 0;
	} else if (*pos < -max) {
		*pos = -max;
		if (*vel < 0)
			*vel = 0;
	}
	if (*pos > 0)
		*vel -= dt * accel;
	else if (*pos < 0)
		*vel += dt * accel;
	*vel -= dt * *vel * decay;
	if (*vel > 0) {
		*vel -= dt * static_decay;
		if (*vel < 0)
			*vel = 0;
	} else {
		*vel += dt * static_decay;
		if (*vel > 0)
			*vel = 0;
	}
	*vel = *vel > speed_max ? speed_max : *vel < -speed_max ? -speed_max : *vel;
}

static float move_toward(float cur, float target, float rate, float dt) // 0x300120c0's easing
{
	if (target == cur)
		return cur;
	float d = (target - cur) * rate * dt;
	if (target <= cur) {
		if (d > dt * -0.1f)
			d = dt * -0.1f;
		cur += d;
		return cur < target ? target : cur;
	}
	if (d < dt * 0.1f)
		d = dt * 0.1f;
	cur += d;
	return cur > target ? target : cur;
}

static float bob_scale(const playerstate_t *ps, float speed) // the bob's amplitude by the target stance
{
	float k = ps->view_height_target == ps->prone_view_height ? 0.03f
		  : ps->view_height_target == ps->crouch_view_height ? 0.0075f : 0.007f;
	float a = speed * k;
	return a > 10 ? 10 : a;
}

void CG_GunAim(gun_aim_t *g, const playerstate_t *ps, const weapon_info_t *w, int time, int idle_time, float dt,
	       float xyspeed, const float sway_angles[2], float out[3])
{
	const float frac = ps->weapon_pos_frac;
	int prone = ps->eflags & EF_PRONE, crouch = ps->eflags & EF_CROUCHING;
	out[0] = out[1] = out[2] = 0;
	if (ps->leanf != 0)
		out[2] = (2 - fabsf(ps->leanf)) * ps->leanf * -2;
	if (w->aim_down_sight)
		out[0] = w->ads_aim_pitch * frac;
	// turns while moving (0x300120c0)
	int st = prone ? 2 : crouch ? 1 : 0;
	float min = w->rot_min_speed[st], target[3] = {0};
	if (xyspeed > min && ps->weapon_state != 5) {
		float f = (xyspeed - min) / ((float)ps->speed - min);
		f = f < 0 ? 0 : f > 1 ? 1 : f;
		const float *rot = st == 2 ? w->prone_rot : st == 1 ? w->ducked_rot : w->stand_rot;
		for (int k = 0; k < 3; k++)
			target[k] = f * rot[k];
	}
	if (frac != 0)
		for (int k = 0; k < 3; k++)
			target[k] *= 1 - frac;
	float rate = (float)ps->prone_view_height == ps->view_height_current ? w->pos_prone_rot_rate : w->pos_rot_rate;
	for (int k = 0; k < 3; k++)
		g->move_rot[k] = move_toward(g->move_rot[k], target[k], rate, dt);
	float keep = frac == 0 ? 1 : frac < 0.5f ? 1 - (frac + frac) : 0;
	for (int k = 0; k < 3; k++)
		out[k] += keep * g->move_rot[k];
	// idle sway (0x30012500)
	float amount = w->aim_down_sight ? (w->ads_idle_amount - w->hip_idle_amount) * frac + w->hip_idle_amount
		       : w->hip_idle_amount != 0 ? w->hip_idle_amount : 80;
	float idle = prone ? w->idle_prone_factor : crouch ? w->idle_crouch_factor : 1;
	if (idle != g->idle) {
		if (idle <= g->idle) {
			g->idle -= dt * 0.5f;
			if (g->idle < idle)
				g->idle = idle;
		} else {
			g->idle += dt * 0.5f;
			if (g->idle > idle)
				g->idle = idle;
		}
	}
	amount *= g->idle;
	out[2] += sinf(idle_time * 0.0005f) * amount * 0.04f;
	out[1] += sinf(idle_time * 0.0007f) * amount * 0.01f;
	out[0] += sinf(idle_time * 0.001f) * amount * 0.01f;
	// bob (0x30012610)
	float p = (float)(ps->bob_cycle & 0xff) * 0.024639944f + 6.2831855f + 7.0685835f, speed = xyspeed * 0.16f;
	float a = bob_scale(ps, speed);
	float bob[3] = {(sinf(p + p) + sinf(p * 4 + 1.5707964f) * 0.2f) * a * 0.75f * -1, sinf(p) * a * -1, 0};
	float b = bob_scale(ps, speed * 1.5f), v = sinf(p - 0.47123894f);
	if (v * b < 0)
		bob[2] = b * v;
	if (frac != 0) {
		float m = 1 - (1 - w->ads_bob_factor) * frac;
		for (int k = 0; k < 3; k++)
			bob[k] *= m;
	}
	for (int k = 0; k < 3; k++)
		out[k] += bob[k];
	CG_DamageKickGun(ps, time, out); // 0x300127e0
	// the kick spring in steps of at most 5 ms (0x30012a60)
	if (w->aim_down_sight) {
		float s[4];
		const float *hip = w->hip_gun_kick + 4, *ads = w->ads_gun_kick + 4;
		for (int k = 0; k < 4; k++)
			s[k] = (ads[k] - hip[k]) * frac + hip[k];
		for (float left = dt; left > 0;) {
			float step = left > 0.005f ? 0.005f : left;
			left = left > 0.005f ? left - 0.005f : 0;
			kick_spring(&g->kick_vel[0], &g->kick_pos[0], step, w->gun_max[0], s[0], s[1], s[2], s[3]);
			kick_spring(&g->kick_vel[1], &g->kick_pos[1], step, w->gun_max[1], s[0], s[1], s[2], s[3]);
		}
		for (int k = 0; k < 3; k++)
			out[k] += g->kick_pos[k];
	}
	out[0] = angle_normalize180(out[0] - sway_angles[0]);
	out[1] = angle_normalize180(out[1] - sway_angles[1]);
}

void CG_GunAimClear(gun_aim_t *g) { memset(g, 0, sizeof *g); } // 0x30028a70's part

// ---- earthquakes (0x30017d40..0x30018040): 4 slots, a new one takes a free slot or the weakest
// weaker than it; each frame the strongest shakes the view angles (not in demos: the caller)
static struct quake {
	int start;
	float scale, duration, radius, origin[3], strength, amp; // strength, amp: this frame's (0x30017d40)
} quakes[4];
static float quake_phase, quake_eye[3]; // quake_eye: the last view origin (cg.refdef.vieworg)
static unsigned quake_seed;

// 0x30017d40: active at time? strength = (1 - distance / radius) x amp, amp = scale x the time
// left's fraction; outside the radius strength / amp instead (an fdiv, negative: never the max)
static int quake_active(struct quake *q, int time)
{
	if (time - q->start < 0 || !((float)(time - q->start) < q->duration))
		return 0;
	float elapsed = (float)(time - q->start), d[3];
	for (int k = 0; k < 3; k++)
		d[k] = quake_eye[k] - q->origin[k];
	float near = (float)(1.0 - sqrt((double)d[0] * d[0] + (double)d[1] * d[1] + (double)d[2] * d[2]) / q->radius);
	double amp = (1.0 - (double)elapsed / q->duration) * q->scale;
	q->strength = (float)(near >= 0 ? near * amp : near / amp);
	q->amp = (float)amp;
	return 1;
}

// 0x30017dd0 (EV_EARTHQUAKE, EV_FIRE_WEAPON_MG42's 0.05 / 100 ms / 100 units)
void CG_Earthquake(float scale, int duration, float radius, const float origin[3], int time)
{
	if (!(scale > 0))
		return;
	struct quake n = {.start = time, .scale = scale, .duration = (float)duration, .radius = radius};
	memcpy(n.origin, origin, sizeof n.origin);
	quake_active(&n, time);
	int i = 0;
	while (i < 4 && !(time < quakes[i].start || (float)quakes[i].start + quakes[i].duration <= (float)time))
		i++;
	if (i == 4) {
		float weakest = n.strength;
		for (int k = 0; k < 4; k++)
			if (quakes[k].strength < weakest)
				i = k, weakest = quakes[k].strength;
		if (i == 4)
			return;
	}
	quakes[i] = n;
}

// 0x30017f00, after CG_CalcViewValues: pitch/yaw/roll += sin(t x 8pi/15pi/12pi + phase) x strength
// x amp x 18/16/10, t in units of 600 ms, strength at most 1; with none the phase is rerolled
// every frame. ponytail: the phase from our own MSVC-style rand, not the cgame's shared one
void CG_EarthquakeView(const float eye[3], float angles[3], int time)
{
	memcpy(quake_eye, eye, sizeof quake_eye);
	float t = (float)time * 0.0016666667f, strength = 0, amp = 0;
	for (int i = 0; i < 4; i++)
		if (quake_active(&quakes[i], time) && strength < quakes[i].strength)
			strength = quakes[i].strength, amp = quakes[i].amp;
	if (!(strength > 0)) {
		quake_seed = quake_seed * 214013 + 2531011;
		float r = (float)(quake_seed >> 16 & 0x7fff);
		quake_phase = (r * 3.0517578e-05f + r * 3.0517578e-05f - 1.0f) * 3.1415927f;
		return;
	}
	if (strength > 1)
		strength = 1;
	static const float freq[3] = {25.132741928100586f, 47.1238899230957f, 37.69911193847656f}, mag[3] = {18, 16, 10};
	for (int k = 0; k < 3; k++)
		angles[k] = (float)(sin((double)t * freq[k] + quake_phase) * strength * amp * mag[k] + angles[k]);
}
