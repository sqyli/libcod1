// libcod1 engine: player movement, shared by client prediction and server (Q3's bg_pmove/bg_slidemove).
// Behaviour of game_mp_x86.dll 1.1 (Pmove 0x2000c7??, PM_* 0x20006ff0-0x2000d97f), checked against the
// 1.1d Linux game.mp.i386.so (PM_/BG_ symbols). Float operations keep the original's order.
// Weapons: the weapon state machine (PM_Weapon 0x2001... in bg_weapon), ADS, aim spread.
// The animation scripts are asked through pm->anim (the server's game sets it; the client's
// prediction runs without).
#include "bg.h"
#include "common.h"
#include "q_math.h"
#include "cm.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

#define MIN_WALK_NORMAL 0.7f
#define STEPSIZE 18.0f
#define PRONE_STEPSIZE 10.0f
#define OVERCLIP 1.001f
#define MAX_CLIP_PLANES 8
#define MAX_CLIENTS 64

#define CONTENTS_BODY 0x2000000
#define SURF_NODAMAGE 0x1
#define SURF_SLICK 0x2
#define SURF_LADDER 0x8
#define SURF_NOSTEPS 0x2000
#define SURF_TYPE(f) ((f) >> 20 & 0x1f)

#define EF_CROUCHING 0x20
#define EF_PRONE 0x40
#define EF_UPDATE_BOUNDS 0x10
#define EF_FIRING 0x400
#define EF_TURRET_PRONE 0x4000
#define EF_TURRET_DUCK 0x8000
#define EF_TURRET (EF_TURRET_PRONE | EF_TURRET_DUCK)
#define EF_TALK 0x40000

#define WBUTTON_NOSTANCEEVENT 0x2

enum {
	EV_FOOTSTEP = 1, EV_SWIM = 21, EV_FOOTSTEP_WALKING = 24, EV_FOOTSTEP_WADE = 44, EV_FOOTSTEP_PRONE = 47,
	EV_SWIM_PRONE = 67, EV_JUMP = 70, EV_JUMP_LADDER = 83, EV_LANDING_HARD = 93, EV_LANDING_DAMAGE = 116,
	EV_FOLIAGE_SOUND = 139, EV_STANCE_FORCE_STAND = 140, EV_STANCE_FORCE_CROUCH = 141, EV_STANCE_FORCE_PRONE = 142, EV_STEP = 143,
	EV_WATER_TOUCH = 144, EV_WATER_LEAVE = 145
};

// movement tunables (.rdata) and the bg_* cvar defaults
static const float pm_stopspeed = 100, pm_ladder_scale = 0.5f, pm_ladder_pushoff = 128;
static const int pm_ladder_jump_time = 300;
static const float pm_water_swim_scale = 0.5f;
static const float pm_prone_accelerate = 19, pm_ducked_accelerate = 12, pm_accelerate = 9, pm_airaccelerate = 1,
		   pm_flyaccelerate = 8;
static const float pm_friction = 5.5f, pm_waterfriction = 1, pm_ladderfriction = 16, pm_spectatorfriction = 5;
static const float pm_shellshock_scale = 0.4f;
// the bg_* cvars, read at each Pmove: the server's own on a server; a client gets the server's
// through configstrings 140+ (CVAR_CONFIGSTRING) and the systeminfo (fall damage), cl_main.c
static struct {
	int viewheight_standing, duck2prone_time, prone2duck_time, ladder_yawcap, prone_yawcap, prone_softyawedge;
	float fall_damage_min_height, fall_damage_max_height;
	int foliagesnd_minspeed, foliagesnd_maxspeed, foliagesnd_slowinterval, foliagesnd_fastinterval,
	    foliagesnd_resetinterval;
} bg;

static void read_bg_cvars(void)
{
	static const struct {
		const char *name, *value;
		int flags;
	} names[13] = {
		{"bg_viewheight_standing", "60", CVAR_CONFIGSTRING}, {"bg_duck2prone_time", "400", CVAR_CONFIGSTRING},
		{"bg_prone2duck_time", "400", CVAR_CONFIGSTRING}, {"bg_ladder_yawcap", "100", CVAR_CONFIGSTRING},
		{"bg_prone_yawcap", "85", CVAR_CONFIGSTRING}, {"bg_prone_softyawedge", "1", CVAR_CONFIGSTRING},
		{"bg_fallDamageMinHeight", "256", CVAR_SYSTEMINFO | CVAR_CHEAT},
		{"bg_fallDamageMaxHeight", "480", CVAR_SYSTEMINFO | CVAR_CHEAT},
		{"bg_foliagesnd_minspeed", "40", CVAR_CONFIGSTRING}, {"bg_foliagesnd_maxspeed", "180", CVAR_CONFIGSTRING},
		{"bg_foliagesnd_slowinterval", "1500", CVAR_CONFIGSTRING},
		{"bg_foliagesnd_fastinterval", "500", CVAR_CONFIGSTRING},
		{"bg_foliagesnd_resetinterval", "500", CVAR_CONFIGSTRING}};
	static cvar_t *c[13];
	if (!c[0])
		for (int i = 0; i < 13; i++)
			c[i] = Cvar_Get(names[i].name, names[i].value, names[i].flags);
	bg.viewheight_standing = c[0]->integer, bg.duck2prone_time = c[1]->integer, bg.prone2duck_time = c[2]->integer;
	bg.ladder_yawcap = c[3]->integer, bg.prone_yawcap = c[4]->integer, bg.prone_softyawedge = c[5]->integer;
	bg.fall_damage_min_height = c[6]->value, bg.fall_damage_max_height = c[7]->value;
	bg.foliagesnd_minspeed = c[8]->integer, bg.foliagesnd_maxspeed = c[9]->integer;
	bg.foliagesnd_slowinterval = c[10]->integer, bg.foliagesnd_fastinterval = c[11]->integer;
	bg.foliagesnd_resetinterval = c[12]->integer;
}

// PM_CorrectAllSolid's jitter order (.rdata)
static const float correct_solid_offsets[26][3] = {
	{0, 0, 1}, {-1, 0, 1}, {0, -1, 1}, {1, 0, 1}, {0, 1, 1}, {-1, 0, 0}, {0, -1, 0}, {1, 0, 0}, {0, 1, 0},
	{0, 0, -1}, {-1, 0, -1}, {0, -1, -1}, {1, 0, -1}, {0, 1, -1}, {-1, -1, 1}, {1, -1, 1}, {1, 1, 1},
	{-1, 1, 1}, {-1, -1, 0}, {1, -1, 0}, {1, 1, 0}, {-1, 1, 0}, {-1, -1, -1}, {1, -1, -1}, {1, 1, -1},
	{-1, 1, -1}};

static pmove_t *pm;
static struct {
	float forward[3], right[3], up[3];
	float frametime;
	int msec, walking, ground_plane;
	trace_t ground_trace;
	float impact_speed;
	float previous_origin[3], previous_velocity[3];
	int previous_waterlevel;
	const weapon_info_t *weapon; // bg_weapons[ps->weapon]
} pml;

/*
==============================================================================
math
==============================================================================
*/

#define PITCH 0
#define YAW 1

static void copy(const float a[3], float out[3]) { out[0] = a[0], out[1] = a[1], out[2] = a[2]; }
static void scale(const float a[3], float s, float out[3]) { out[0] = a[0] * s, out[1] = a[1] * s, out[2] = a[2] * s; }
static float length(const float v[3]) { return sqrtf(DotProduct(v, v)); }

// a dot product summed on the FPU in the order a site does it: a[i]*b[i] + a[j]*b[j] + a[k]*b[k]
static double dot_reg(const float a[3], const float b[3], int i, int j, int k)
{
	return ((double)a[i] * b[i] + (double)a[j] * b[j]) + (double)a[k] * b[k];
}

// VectorNormalize 0x20013830: the squares summed x, y, z on the FPU, stored, then sqrt
static float normalize2(const float v[3], float out[3])
{
	float len = sqrtf((float)((double)v[0] * v[0] + (double)v[1] * v[1] + (double)v[2] * v[2]));
	if (len == 0.0f) {
		out[0] = out[1] = out[2] = 0;
		return 0;
	}
	float il = 1.0f / len;
	scale(v, il, out);
	return len;
}

static float normalize(float v[3]) { return normalize2(v, v); }

// VectorLength as inlined in friction and the walk move: summed z, y, x, the root left in a register
static double length_reg(const float v[3])
{
	return sqrt(((double)v[2] * v[2] + (double)v[1] * v[1]) + (double)v[0] * v[0]);
}


void BG_AngleVectors(const float angles[3], float forward[3], float right[3], float up[3])
{
	// angle * d2r stored as a float, then x87 fsincos on it, each result stored (game 0x20032bc4):
	// the sine/cosine rounded once from (near) exact, which sinf/cosf don't promise
	const float d2r = 0.017453292f;
	float y = angles[1] * d2r, p = angles[0] * d2r, r = angles[2] * d2r;
	float sy = (float)sin(y), cy = (float)cos(y), sp = (float)sin(p), cp = (float)cos(p), sr = (float)sin(r),
	      cr = (float)cos(r);
	if (forward) {
		forward[0] = cp * cy;
		forward[1] = cp * sy;
		forward[2] = -sp;
	}
	if (right) {
		right[0] = -1 * sr * sp * cy + -1 * cr * -sy;
		right[1] = -1 * sr * sp * sy + -1 * cr * cy;
		right[2] = -1 * sr * cp;
	}
	if (up) {
		up[0] = cr * sp * cy + -sr * -sy;
		up[1] = cr * sp * sy + -sr * cy;
		up[2] = cr * cp;
	}
}




static float vectoyaw(const float v[3])
{
	if (v[1] == 0.0f && v[0] == 0.0f)
		return 0;
	float yaw = (float)(180.0 * atan2(v[1], v[0]) / (double)(float)M_PI);
	return yaw < 0.0f ? yaw + 360.0f : yaw;
}

static float vectopitch(const float v[3])
{
	if (v[1] == 0.0f && v[0] == 0.0f)
		return v[2] <= 0.0f ? 90.0f : 270.0f;
	float forward = sqrtf(v[0] * v[0] + v[1] * v[1]);
	float pitch = (float)(-180.0 * atan2(v[2], forward) / (double)(float)M_PI);
	return pitch < 0.0f ? pitch + 360.0f : pitch;
}

// pitch of the yaw direction once laid onto the plane with normal n
static float pitch_along_yaw(float yaw, const float n[3])
{
	float f[3] = {cosf(yaw * 0.017453292f), sinf(yaw * 0.017453292f), 0}, p[3];
	float inv = 1.0f / DotProduct(n, n), d = DotProduct(n, f) * inv;
	for (int i = 0; i < 3; i++)
		p[i] = f[i] - d * (n[i] * inv);
	return vectopitch(p);
}

static float fsign(float f) { return f > 0 ? 1.0f : f < 0 ? -1.0f : 0.0f; }

static void add_event(int ev, int parm)
{
	playerstate_t *ps = pm->ps;
	if (!ev)
		return;
	ps->events[ps->event_sequence & 3] = ev & 0xff;
	ps->event_parms[ps->event_sequence & 3] = parm & 0xff;
	ps->event_sequence++;
}

// PM_ClipVelocity as the Windows compiler emitted it at each site (x87, 53-bit). The dot product
// sums in[a], in[b], in[c] in that order. CLIP_CALL: the real function, backoff in a register.
// CLIP_REG: inlined, backoff in a register, "/ 1.001" turned into "* (float)(1 / 1.001)".
// CLIP_FLOAT: inlined with every value stored as a float. docs/quirks.md "Floating point".
enum { CLIP_CALL, CLIP_REG, CLIP_FLOAT };
// PM_AddTouchEnt 0x20007080: the entities the move ran into, once each (not the world), 32 at most
static void add_touch_ent(int entnum)
{
	if (entnum == ENTITYNUM_WORLD || pm->numtouch == 32)
		return;
	for (int i = 0; i < pm->numtouch; i++)
		if (pm->touchents[i] == entnum)
			return;
	pm->touchents[pm->numtouch++] = entnum;
}

// the animation scripts (the server's only): an event, the move's animation, a condition
static int anim_event(int event, int force)
{
	return pm->anim ? pm->anim->event(pm->ps, event, 0, force) : -1;
}

static int jump_event(int force) { return anim_event(pm->cmd.forward < 0 ? ANIM_ET_JUMPBK : ANIM_ET_JUMP, force); }

static int anim_move(int movetype)
{
	return pm->anim ? pm->anim->animation(pm->ps, AISTATE_COMBAT, movetype, 1) : -1;
}

static void anim_condition(int cond, int value)
{
	if (pm->anim)
		pm->anim->condition(pm->ps->client_num, cond, value, 1);
}

// standing still: idle in the stance the view is at (r: a move animation already played)
static void anim_idle(int r)
{
	const playerstate_t *ps = pm->ps;
	if (ps->view_height_target == ps->prone_view_height)
		r = anim_move(ANIM_MT_IDLEPRONE);
	else if (ps->view_height_target == ps->crouch_view_height)
		r = anim_move(ANIM_MT_IDLECR);
	if (r < 0)
		anim_move(ANIM_MT_IDLE);
}

static void clip_velocity(const float in[3], const float n[3], float out[3], int mode, int a, int b, int c)
{
	double d = ((double)in[a] * n[a] + (double)in[b] * n[b]) + (double)in[c] * n[c];
	if (mode == CLIP_FLOAT) {
		float bo = (float)d;
		bo = bo < 0 ? bo * OVERCLIP : (float)((double)bo / OVERCLIP);
		for (int i = 0; i < 3; i++)
			out[i] = in[i] - bo * n[i];
		return;
	}
	d = d < 0 ? d * OVERCLIP : mode == CLIP_CALL ? d / OVERCLIP : d * 0x1.ff7d0ep-1f;
	for (int i = 0; i < 3; i++)
		out[i] = (float)(in[i] - n[i] * d);
}

/*
==============================================================================
stance and view height
==============================================================================
*/

enum { STANCE_STAND, STANCE_PRONE, STANCE_CROUCH };

static int effective_stance(const playerstate_t *ps)
{
	if (ps->pm_flags & PMF_PRONE || ps->view_height_lerp_target == ps->prone_view_height)
		return STANCE_PRONE;
	if (ps->view_height_lerp_time && ps->view_height_lerp_target == ps->crouch_view_height &&
	    !ps->view_height_lerp_down)
		return STANCE_PRONE;
	if (ps->pm_flags & PMF_DUCKED ||
	    (ps->view_height_lerp_time && ps->view_height_lerp_target == ps->crouch_view_height))
		return STANCE_CROUCH;
	return STANCE_STAND;
}

int BG_ViewHeightLerpTime(const playerstate_t *ps, int target, int down)
{
	read_bg_cvars();
	if (target == ps->prone_view_height)
		return ps->pm_flags & PMF_PRONE_DIVE ? 200 : bg.duck2prone_time;
	if (target != ps->crouch_view_height)
		return 200;
	if (down)
		return ps->pm_flags & PMF_PRONE_DIVE ? 100 : 150;
	return bg.prone2duck_time;
}

// 0..1 through the running lerp from `from` to `to` (-1: any), 0 if another lerp runs
static double view_height_lerp(int from, int to) // 0x20009450: the fraction stays in a register
{
	playerstate_t *ps = pm->ps;
	if (!ps->view_height_lerp_time)
		return 0;
	if (from != -1 && to != -1) {
		if (from != ps->view_height_lerp_target)
			return 0;
		if (from == ps->crouch_view_height && !(to == ps->prone_view_height && !ps->view_height_lerp_down) &&
		    !(to == ps->stand_view_height && ps->view_height_lerp_down))
			return 0;
	}
	int duration = BG_ViewHeightLerpTime(ps, ps->view_height_lerp_target, ps->view_height_lerp_down);
	double frac = (double)(pm->cmd.server_time - ps->view_height_lerp_time) / duration;
	return frac < 0 ? 0 : frac > 1 ? 1 : frac;
}

typedef struct {
	int percent;
	float height;
	int origin_adjust;
} lerp_entry_t;

// view height curves by percent of the lerp (.rdata 0x2006b980..)
static const lerp_entry_t lerp_crouch_rising[] = {{0, 60, 0}, {1, 59.5f, 0}, {4, 58.5f, 0}, {30, 56, 0}, {80, 44, 0},
						  {90, 41.5f, 0}, {95, 40.5f, 0}, {100, 40, 0}, {-1, 0, 0}};
static const lerp_entry_t lerp_standing[] = {{0, 40, 0}, {5, 40.5f, 0}, {10, 41.5f, 0}, {20, 44, 0}, {70, 56, 0},
					     {96, 58.5f, 0}, {99, 59.5f, 0}, {100, 60, 0}, {-1, 0, 0}};
static const lerp_entry_t lerp_prone[] = {{0, 40, 0}, {11, 38, 0}, {22, 33, 0}, {34, 25, 0}, {45, 16, 0}, {50, 15, 0},
					  {55, 16, 0}, {70, 18, 0}, {90, 17, 0}, {100, 11, 0}, {-1, 0, 0}};
static const lerp_entry_t lerp_prone_dive[] = {{0, 40, 0}, {100, 11, 0}, {-1, 0, 0}};
static const lerp_entry_t lerp_crouch_falling[] = {{0, 11, 0}, {5, 10, 0}, {30, 21, 0}, {50, 25, 0},
						   {67, 31, 0}, {83, 34, 0}, {100, 40, 0}, {-1, 0, 0}};

static float table_lerp(int percent, float *origin_adjust, const lerp_entry_t *t)
{
	if (percent)
		for (int i = 1; t[i].percent != -1; i++) {
			if (t[i].percent == percent) {
				*origin_adjust = (float)t[i].origin_adjust;
				return t[i].height;
			}
			if (t[i].percent > percent) { // 0x200093c0: the fraction stays in an x87 register (53-bit)
				double frac = (double)(percent - t[i - 1].percent) / (t[i].percent - t[i - 1].percent);
				*origin_adjust = (float)(frac * (t[i].origin_adjust - t[i - 1].origin_adjust) + t[i - 1].origin_adjust);
				return (float)(frac * (double)(t[i].height - t[i - 1].height) + t[i - 1].height);
			}
		}
	*origin_adjust = (float)t[0].origin_adjust;
	return t[0].height;
}

static void step_slide_move(int gravity);

static void view_height_adjust(void)
{
	playerstate_t *ps = pm->ps;
	int target = ps->view_height_target, percent = 0;
	float origin_adjust;
	const lerp_entry_t *table;

	if (!target || ps->view_height_current == 0) {
		ps->view_height_current = ps->pm_type == PM_SPECTATOR ? 0 : (float)target;
		return;
	}
	if ((float)target == ps->view_height_current && !ps->view_height_lerp_time)
		return;
	if (target != ps->prone_view_height && target != ps->crouch_view_height && target != ps->stand_view_height) {
		// not a stance height: a flat 180 units/s
		ps->view_height_lerp_time = 0;
		if ((float)target > ps->view_height_current) {
			ps->view_height_current += pml.frametime * 180.0f;
			if ((float)target <= ps->view_height_current)
				ps->view_height_current = (float)target;
		} else {
			ps->view_height_current -= pml.frametime * 180.0f;
			if ((float)target >= ps->view_height_current)
				ps->view_height_current = (float)target;
		}
		return;
	}

	if (ps->view_height_lerp_time) {
		int lt = ps->view_height_lerp_target;
		int duration = BG_ViewHeightLerpTime(ps, lt, ps->view_height_lerp_down);
		percent = 100 * (pm->cmd.server_time - ps->view_height_lerp_time) / duration;
		percent = percent < 0 ? 0 : percent > 100 ? 100 : percent;
		if (percent == 100) {
			ps->view_height_current = (float)lt;
			ps->view_height_lerp_time = 0;
			ps->view_height_lerp_pos_adj = 0;
		} else {
			if (lt == ps->prone_view_height)
				table = ps->pm_flags & PMF_PRONE_DIVE ? lerp_prone_dive : lerp_prone;
			else if (lt == ps->crouch_view_height)
				table = ps->view_height_lerp_down ? lerp_crouch_rising : lerp_crouch_falling;
			else
				table = lerp_standing;
			ps->view_height_current = table_lerp(percent, &origin_adjust, table);
			// the tables carry no origin shift (all 0), so this never moves in 1.1's data
			if (fabsf(ps->view_height_lerp_pos_adj - origin_adjust) > 0.05f) {
				float save[3], dir[3] = {pml.forward[0], pml.forward[1], 0};
				copy(ps->velocity, save);
				float delta = origin_adjust - ps->view_height_lerp_pos_adj;
				if (ps->ground_entity_num == ENTITYNUM_NONE)
					delta = delta * 0.5f;
				float speed = delta / pml.frametime;
				normalize(dir);
				scale(dir, speed, ps->velocity);
				step_slide_move(1);
				copy(save, ps->velocity);
				ps->view_height_lerp_pos_adj = origin_adjust;
			}
		}
	}

	if (!ps->view_height_lerp_time) { // start a lerp
		if ((float)ps->view_height_target == ps->view_height_current)
			return;
		ps->view_height_lerp_time = pm->cmd.server_time;
		target = ps->view_height_target;
		if (target == ps->prone_view_height) {
			ps->view_height_lerp_down = 1;
			ps->view_height_lerp_target = (float)ps->crouch_view_height >= ps->view_height_current
							      ? ps->prone_view_height
							      : ps->crouch_view_height;
		} else if (target == ps->crouch_view_height) {
			ps->view_height_lerp_down = (float)target < ps->view_height_current;
			ps->view_height_lerp_target = ps->crouch_view_height;
		} else if (target == ps->stand_view_height) {
			ps->view_height_lerp_down = 0;
			ps->view_height_lerp_target = (float)ps->crouch_view_height <= ps->view_height_current
							      ? ps->stand_view_height
							      : ps->crouch_view_height;
		}
		return;
	}

	// the target went the other way mid-lerp: turn around at the mirrored percentage
	if (ps->view_height_target != ps->view_height_lerp_target &&
	    ((ps->view_height_target < ps->view_height_lerp_target && !ps->view_height_lerp_down) ||
	     (ps->view_height_target > ps->view_height_lerp_target && ps->view_height_lerp_down))) {
		ps->view_height_lerp_down ^= 1;
		percent = 100 - percent;
		int lt = ps->view_height_lerp_target;
		if (!ps->view_height_lerp_down) {
			if (lt == ps->prone_view_height)
				ps->view_height_lerp_target = ps->crouch_view_height;
			else if (lt == ps->crouch_view_height)
				ps->view_height_lerp_target = ps->stand_view_height;
		} else {
			if (lt == ps->stand_view_height)
				ps->view_height_lerp_target = ps->crouch_view_height;
			else if (lt == ps->crouch_view_height)
				ps->view_height_lerp_target = ps->prone_view_height;
		}
		if (percent == 100) {
			ps->view_height_current = (float)ps->view_height_lerp_target;
			ps->view_height_lerp_time = 0;
			ps->view_height_lerp_pos_adj = 0;
			return;
		}
		int duration = BG_ViewHeightLerpTime(ps, ps->view_height_lerp_target, ps->view_height_lerp_down);
		// x87 (0x20009965): duration * percent exact, times 0.01f in 53-bit, truncated (a float product
		// rounds 49.999999 up to 50: a 1 ms earlier start)
		ps->view_height_lerp_time = pm->cmd.server_time - (int)((double)duration * percent * (double)0.0099999998f);
		if (ps->view_height_lerp_target == ps->prone_view_height)
			table = lerp_prone;
		else if (ps->view_height_lerp_target == ps->crouch_view_height)
			table = ps->view_height_lerp_down ? lerp_crouch_rising : lerp_crouch_falling;
		else
			table = lerp_standing;
		table_lerp(percent, &origin_adjust, table);
		ps->view_height_lerp_pos_adj = origin_adjust;
	}
}

/*
==============================================================================
prone
==============================================================================
*/

// BG_CheckProneValid: does a prone body (60 long, `radius` wide) fit at origin facing yaw?
// Fills the body's ground offset and pitches when given.
static int check_prone_valid(int client, const float origin[3], float radius, float height, float yaw,
			     float *ground_offset, float *pitch_down, float *pitch_up, int skip_initial, int on_ground,
			     const float ground_normal[3], pm_trace_t trace, pm_trace_t trace_down)
{
	trace_t tr;
	float mins[3], maxs[3], start[3], end[3], fwd[3], delta[3];
	float front[3], middle[3], rear[3];
	float clearance;
	int blocked = 0;
	const int mask = 0x810011;

	if (!skip_initial) {
		float m[3] = {-radius, -radius, 0}, x[3] = {radius, radius, height};
		float up[3] = {origin[0], origin[1], origin[2] + 10};
		trace_down(&tr, origin, m, x, up, client, mask);
		if (tr.allsolid)
			return 0;
	}
	if (on_ground && ground_normal && ground_normal[2] < 0.7f)
		return 0;

	mins[0] = mins[1] = mins[2] = -6;
	maxs[0] = maxs[1] = maxs[2] = 6;
	float angles[3] = {0, yaw - 180, 0};
	BG_AngleVectors(angles, fwd, NULL, NULL);
	height -= 6;

	// the body: 54 along the facing, less the trace radius
	start[0] = origin[0];
	start[1] = origin[1];
	start[2] = origin[2] + height;
	for (int i = 0; i < 3; i++)
		end[i] = start[i] + 54 * fwd[i];
	trace(&tr, start, mins, maxs, end, client, mask);
	if (tr.fraction < 1.0f) {
		if (!on_ground)
			return 0;
		blocked = 1;
		clearance = tr.fraction * 54 + 6;
		if (clearance < radius + 2)
			return 0;
		float min_clearance = height * 0.7f + 24.0f;
		if (clearance < min_clearance) { // try again with the far end lifted
			blocked = 0;
			end[2] = end[2] + 22;
			for (int i = 0; i < 3; i++)
				delta[i] = end[i] - start[i];
			float dist = normalize2(delta, fwd);
			trace(&tr, start, mins, maxs, end, client, mask);
			if (tr.fraction < 1.0f) {
				blocked = 1;
				clearance = tr.fraction * dist + 6;
				if (clearance < min_clearance)
					return 0;
			} else
				clearance = 60;
		}
	} else
		clearance = 60;
	copy(tr.endpos, front);

	if (!on_ground) {
		if (ground_offset)
			*ground_offset = 0;
		if (pitch_down)
			*pitch_down = 0;
		if (pitch_up)
			*pitch_up = 0;
		return 1;
	}

	// middle sample, 24 along
	start[0] = origin[0] + fwd[0] * 24;
	start[1] = origin[1] + fwd[1] * 24;
	start[2] = origin[2] + fwd[2] * 24 + height;
	end[0] = start[0];
	end[1] = start[1];
	float depth = radius * 2.5f + height - 6;
	end[2] = start[2] - depth;
	trace(&tr, start, mins, maxs, end, client, mask);
	if (tr.fraction == 1.0f)
		return 0;
	copy(tr.endpos, middle);

	if (blocked) { // the front rests on what stopped it: re-aim along the connection
		float drop = depth * tr.fraction + 6;
		if (clearance - drop < drop * -0.75f)
			return 0;
		delta[0] = front[0] - middle[0] + fwd[0] * 6;
		delta[1] = front[1] - middle[1] + fwd[1] * 6;
		delta[2] = front[2] - middle[2] + fwd[2] * 6 + 6;
		normalize(delta);
		end[2] = start[2] + delta[2] * 30;
		end[0] = (origin[0] + fwd[0] * 54 + (start[0] + delta[0] * 30)) * 0.5f;
		end[1] = (origin[1] + fwd[1] * 54 + (start[1] + delta[1] * 30)) * 0.5f;
		trace(&tr, start, mins, maxs, end, client, mask);
		if (tr.fraction < 1.0f)
			return 0;
		copy(tr.endpos, front);
	}

	// ground under the front, then under the rear
	copy(front, start);
	end[0] = front[0];
	end[1] = front[1];
	end[2] = front[2] - ((front[2] - middle[2]) * 2 + radius);
	trace(&tr, start, mins, maxs, end, client, mask);
	if (tr.fraction == 1.0f)
		return 0;
	copy(tr.endpos, front);
	start[0] = origin[0];
	start[1] = origin[1];
	start[2] = origin[2] + height;
	end[0] = origin[0];
	end[1] = origin[1];
	end[2] = origin[2] - radius * 1.5f;
	trace(&tr, start, mins, maxs, end, client, mask);
	if (tr.fraction == 1.0f)
		return 0;
	copy(tr.endpos, rear);

	// the body may not fold too much between its halves
	for (int i = 0; i < 3; i++)
		delta[i] = middle[i] - rear[i];
	float rear_pitch = vectopitch(delta);
	for (int i = 0; i < 3; i++)
		delta[i] = front[i] - middle[i];
	float fold = AngleSubtract(vectopitch(delta), rear_pitch);
	if (fold < -50 || fold > 70)
		return 0;

	// point traces along the body, 5 above the ground found
	float zero[3] = {0, 0, 0};
	start[0] = rear[0], start[1] = rear[1], start[2] = rear[2] + 5;
	end[0] = middle[0], end[1] = middle[1], end[2] = middle[2] + 5;
	trace(&tr, start, zero, zero, end, client, mask);
	if (tr.fraction < 1.0f)
		return 0;
	copy(end, start);
	end[0] = front[0], end[1] = front[1], end[2] = front[2] + 5;
	trace(&tr, start, zero, zero, end, client, mask);
	if (tr.fraction < 1.0f)
		return 0;

	// the body's pose for the clients: the ground under the origin, the pitches of its two halves
	if (ground_offset)
		*ground_offset = (float)((double)rear[2] - origin[2] - 6.0f);
	if (pitch_down) {
		for (int i = 0; i < 3; i++)
			delta[i] = rear[i] - middle[i];
		*pitch_down = AngleNormalize180(vectopitch(delta));
	}
	if (pitch_up) {
		for (int i = 0; i < 3; i++)
			delta[i] = middle[i] - front[i];
		*pitch_up = AngleNormalize180(vectopitch(delta));
	}
	return 1;
}

static void check_duck(void)
{
	playerstate_t *ps = pm->ps;
	trace_t tr;

	if (ps->pm_type == PM_SPECTATOR) {
		pm->mins[0] = pm->mins[1] = pm->mins[2] = -8;
		pm->maxs[0] = pm->maxs[1] = 8;
		pm->maxs[2] = 16;
		ps->pm_flags &= ~(PMF_PRONE | PMF_DUCKED);
		if (pm->cmd.wbuttons & WBUTTON_PRONE) {
			pm->cmd.wbuttons &= ~WBUTTON_PRONE;
			add_event(EV_STANCE_FORCE_STAND, 0);
		}
		ps->eflags |= EF_UPDATE_BOUNDS;
		ps->view_height_target = 0;
		ps->view_height_current = 0;
		return;
	}

	int was_prone = ps->pm_flags & PMF_PRONE, was_standing = !(ps->pm_flags & (PMF_PRONE | PMF_DUCKED));
	pm->mins[0] = ps->mins[0];
	pm->mins[1] = ps->mins[1];
	pm->maxs[0] = ps->maxs[0];
	pm->maxs[1] = ps->maxs[1];
	pm->mins[2] = ps->mins[2];

	if (ps->pm_type >= PM_DEAD) {
		pm->maxs[2] = ps->maxs[2];
		ps->view_height_target = ps->dead_view_height;
		goto done;
	}

	if (ps->eflags & EF_TURRET) { // a mounted gun sets the stance
		ps->pm_flags &= ~(PMF_PRONE | PMF_DUCKED);
		if ((ps->eflags & EF_TURRET) == EF_TURRET_PRONE)
			ps->pm_flags |= PMF_PRONE;
		else if ((ps->eflags & EF_TURRET) == EF_TURRET_DUCK)
			ps->pm_flags |= PMF_DUCKED;
	} else if (!(ps->pm_flags & PMF_IGNORE_INPUT)) {
		int quiet = pm->cmd.wbuttons & WBUTTON_NOSTANCEEVENT;
		if (ps->pm_flags & PMF_LADDER && pm->cmd.wbuttons & (WBUTTON_PRONE | WBUTTON_CROUCH)) {
			pm->cmd.wbuttons &= ~(WBUTTON_PRONE | WBUTTON_CROUCH);
			add_event(EV_STANCE_FORCE_STAND, 0);
		}
		if (pm->cmd.wbuttons & WBUTTON_PRONE) {
			if (ps->pm_flags & PMF_PRONE ||
			    check_prone_valid(ps->client_num, ps->origin, pm->maxs[0], 30.0f, ps->viewangles[YAW],
					      &ps->torso_height, &ps->torso_pitch, &ps->waist_pitch, 0,
					      ps->ground_entity_num != ENTITYNUM_NONE, NULL, pm->trace, pm->trace))
				ps->pm_flags |= PMF_PRONE;
			else {
				ps->pm_flags |= PMF_PRONE_BLOCKED;
				ps->pm_flags &= ~PMF_PRONE_DIVE;
				if (!quiet)
					add_event(ps->pm_flags & PMF_DUCKED ? EV_STANCE_FORCE_CROUCH : EV_STANCE_FORCE_STAND, 0);
			}
		} else if (pm->cmd.wbuttons & WBUTTON_CROUCH) {
			ps->pm_flags &= ~PMF_PRONE_DIVE;
			if (!(ps->pm_flags & PMF_PRONE))
				ps->pm_flags |= PMF_DUCKED;
			else {
				pm->maxs[2] = 50;
				pm->trace(&tr, ps->origin, pm->mins, pm->maxs, ps->origin, ps->client_num, pm->tracemask);
				if (!tr.allsolid) {
					ps->pm_flags &= ~PMF_PRONE;
					ps->pm_flags |= PMF_DUCKED;
				} else if (!quiet)
					add_event(EV_STANCE_FORCE_PRONE, 0);
			}
		} else {
			ps->pm_flags &= ~PMF_PRONE_DIVE;
			if (ps->pm_flags & PMF_PRONE) { // stand up if there's room, else crouch
				pm->maxs[2] = ps->maxs[2];
				pm->trace(&tr, ps->origin, pm->mins, pm->maxs, ps->origin, ps->client_num, pm->tracemask);
				if (!tr.allsolid)
					ps->pm_flags &= ~(PMF_PRONE | PMF_DUCKED);
				else {
					pm->maxs[2] = 50;
					pm->trace(&tr, ps->origin, pm->mins, pm->maxs, ps->origin, ps->client_num,
						  pm->tracemask);
					if (!tr.allsolid) {
						ps->pm_flags &= ~PMF_PRONE;
						ps->pm_flags |= PMF_DUCKED;
					} else if (!quiet)
						add_event(EV_STANCE_FORCE_PRONE, 0);
				}
			} else if (ps->pm_flags & PMF_DUCKED) {
				pm->maxs[2] = ps->maxs[2];
				pm->trace(&tr, ps->origin, pm->mins, pm->maxs, ps->origin, ps->client_num, pm->tracemask);
				if (!tr.allsolid)
					ps->pm_flags &= ~PMF_DUCKED;
				else if (!quiet)
					add_event(EV_STANCE_FORCE_CROUCH, 0);
			}
		}
	}

	if (ps->pm_flags & PMF_PRONE) {
		ps->eflags |= EF_PRONE;
		ps->eflags &= ~EF_CROUCHING;
		ps->view_height_target = ps->prone_view_height;
		pm->maxs[2] = ps->view_height_current == (float)ps->view_height_target || view_height_lerp(-1, -1) > 0.5f
				      ? 30
				      : 50;
		if (!was_prone) { // just went down: dive, settle the body, pick its direction
			if (pm->cmd.forward || pm->cmd.right) {
				ps->pm_flags &= ~PMF_PRONE_MOVEOVERRIDE;
				ps->pm_flags &= ~PMF_ADS;
			}
			if (!(ps->pm_flags & PMF_ADS) && pm->cmd.forward) {
				ps->pm_flags |= PMF_PRONE_DIVE;
				if (ps->ground_entity_num != ENTITYNUM_NONE) {
					float h = was_standing ? 34.0f : 24.0f;
					ps->velocity[2] = sqrtf((h + h) * (float)ps->gravity);
					pml.ground_plane = pml.walking = 0;
					ps->ground_entity_num = ENTITYNUM_NONE;
				}
				ps->aim_spread_scale = 255.0f;
			}
			float start[3] = {ps->origin[0], ps->origin[1], ps->origin[2] + 10.0f}, end[3];
			pm->trace(&tr, ps->origin, pm->mins, pm->maxs, start, ps->client_num, pm->tracemask);
			copy(tr.endpos, start);
			pm->trace(&tr, start, pm->mins, pm->maxs, ps->origin, ps->client_num, pm->tracemask);
			copy(tr.endpos, ps->origin);
			ps->prone_direction = ps->viewangles[YAW];
			end[0] = ps->origin[0];
			end[1] = ps->origin[1];
			end[2] = ps->origin[2] - 0.25f;
			pm->trace(&tr, ps->origin, pm->mins, pm->maxs, end, ps->client_num, pm->tracemask);
			ps->prone_direction_pitch =
			    tr.startsolid || tr.fraction >= 1.0f ? 0 : pitch_along_yaw(ps->prone_direction, tr.normal);
			float pitch = AngleNormalize180(ps->prone_direction_pitch - ps->viewangles[PITCH]);
			if (pitch < -45.0f)
				ps->prone_torso_pitch = ps->viewangles[PITCH] - 45.0f;
			else if (pitch > 45.0f)
				ps->prone_torso_pitch = ps->viewangles[PITCH] + 45.0f;
			else
				ps->prone_torso_pitch = ps->prone_direction_pitch;
		}
	} else if (ps->pm_flags & PMF_DUCKED) {
		ps->eflags |= EF_CROUCHING;
		ps->eflags &= ~EF_PRONE;
		pm->maxs[2] = 50;
		ps->view_height_target = ps->crouch_view_height;
	} else {
		ps->eflags &= ~(EF_CROUCHING | EF_PRONE);
		pm->maxs[2] = ps->maxs[2];
		ps->view_height_target = ps->stand_view_height;
	}
done:
	ps->eflags |= EF_UPDATE_BOUNDS;
	view_height_adjust();
}

// a prone body that ends a move where it doesn't fit goes back
static int verify_prone_position(const float old_origin[3], const float old_velocity[3])
{
	playerstate_t *ps = pm->ps;
	if (!(ps->pm_flags & PMF_PRONE))
		return 1;
	if (check_prone_valid(ps->client_num, ps->origin, ps->maxs[0], 30.0f, ps->prone_direction, &ps->torso_height,
			      &ps->torso_pitch, &ps->waist_pitch, 1, 1, NULL, pm->trace, pm->trace))
		return 1;
	copy(old_origin, ps->origin);
	copy(old_velocity, ps->velocity);
	return 0;
}

/*
==============================================================================
slide moves
==============================================================================
*/

// 1 if the velocity was clipped
static int slide_move(int gravity)
{
	playerstate_t *ps = pm->ps;
	float planes[MAX_CLIP_PLANES][3], primal[3], clip[3], end_clip[3], end_vel[3] = {0}, end[3], dir[3];
	int numplanes = 0, bump;
	trace_t tr;

	copy(ps->velocity, primal);
	if (gravity) {
		copy(ps->velocity, end_vel);
		end_vel[2] = (float)(end_vel[2] - (double)(float)ps->gravity * pml.frametime);
		ps->velocity[2] = (float)(((double)end_vel[2] + ps->velocity[2]) * 0.5f);
		primal[2] = end_vel[2];
		if (pml.ground_plane)
			clip_velocity(ps->velocity, pml.ground_trace.normal, ps->velocity, CLIP_CALL, 1, 2, 0);
	}
	float time_left = pml.frametime;
	if (pml.ground_plane) // never turn against the ground plane
		copy(pml.ground_trace.normal, planes[numplanes++]);
	normalize2(ps->velocity, planes[numplanes++]); // nor against the original velocity

	for (bump = 0; bump < 4; bump++) {
		for (int i = 0; i < 3; i++) // one rounding, as on the x87
			end[i] = (float)(ps->origin[i] + (double)time_left * ps->velocity[i]);
		pm->trace(&tr, ps->origin, pm->mins, pm->maxs, end, ps->client_num, pm->tracemask);
		if (tr.allsolid) { // trapped: no falling damage build-up
			ps->velocity[2] = 0;
			return 1;
		}
		if (tr.fraction > 0)
			copy(tr.endpos, ps->origin);
		if (tr.fraction == 1)
			break;
		add_touch_ent(tr.entity_num);
		time_left = (float)(time_left - (double)tr.fraction * time_left); // x87: the product stays in a register
		if (numplanes >= MAX_CLIP_PLANES) {
			ps->velocity[0] = ps->velocity[1] = ps->velocity[2] = 0;
			return 1;
		}
		// the same plane again: nudge out along it (non-axial epsilon issues)
		int i;
		for (i = 0; i < numplanes; i++)
			if (dot_reg(tr.normal, planes[i], 2, 0, 1) > 0.99900001f) {
				for (int k = 0; k < 3; k++)
					ps->velocity[k] = tr.normal[k] + ps->velocity[k];
				break;
			}
		if (i < numplanes)
			continue;
		copy(tr.normal, planes[numplanes++]);

		// clip the velocity to every plane it enters; x87 (0x2000cc19): only "into" and the crease
		// projections are stored, the other plane tests compare unrounded sums
		for (i = 0; i < numplanes; i++) {
			float into = (float)dot_reg(planes[i], ps->velocity, 0, 2, 1);
			if (into >= 0.1)
				continue;
			if (-into > pml.impact_speed)
				pml.impact_speed = -into;
			clip_velocity(ps->velocity, planes[i], clip, CLIP_FLOAT, 1, 0, 2);
			clip_velocity(end_vel, planes[i], end_clip, CLIP_FLOAT, 0, 2, 1);
			for (int j = 0; j < numplanes; j++) {
				if (j == i || dot_reg(clip, planes[j], 2, 1, 0) >= 0.1)
					continue;
				clip_velocity(clip, planes[j], clip, CLIP_FLOAT, 2, 1, 0);
				clip_velocity(end_clip, planes[j], end_clip, CLIP_FLOAT, 2, 1, 0);
				if (dot_reg(clip, planes[i], 0, 2, 1) >= 0)
					continue;
				// slide along the crease
				const float *a = planes[i], *b = planes[j];
				dir[0] = (float)((double)a[1] * b[2] - (double)a[2] * b[1]);
				dir[1] = (float)((double)a[2] * b[0] - (double)a[0] * b[2]);
				dir[2] = (float)((double)a[0] * b[1] - (double)a[1] * b[0]);
				normalize(dir);
				scale(dir, (float)dot_reg(dir, ps->velocity, 2, 1, 0), clip);
				scale(dir, (float)dot_reg(dir, end_vel, 2, 1, 0), end_clip);
				for (int k = 0; k < numplanes; k++)
					if (k != i && k != j && dot_reg(clip, planes[k], 2, 0, 1) < 0.1) { // a third plane: stop dead
						ps->velocity[0] = ps->velocity[1] = ps->velocity[2] = 0;
						return 1;
					}
			}
			copy(clip, ps->velocity);
			copy(end_clip, end_vel);
			break;
		}
	}
	if (gravity)
		copy(end_vel, ps->velocity);
	if (ps->pm_time) // don't change velocity in a timer
		copy(primal, ps->velocity);
	return bump != 0;
}

static int should_make_footsteps(void)
{
	int stance = effective_stance(pm->ps);
	return stance != STANCE_PRONE && stance != STANCE_CROUCH && !(pm->ps->pm_flags & PMF_WALKING);
}

static int footstep_for_surface(void)
{
	int f = pml.ground_trace.surface_flags;
	if (f & SURF_NOSTEPS || !SURF_TYPE(f))
		return 0;
	if (pm->ps->pm_flags & PMF_PRONE)
		return EV_FOOTSTEP_PRONE + SURF_TYPE(f);
	if (pm->ps->pm_flags & PMF_WALKING)
		return EV_FOOTSTEP_WALKING + SURF_TYPE(f);
	return EV_FOOTSTEP + SURF_TYPE(f);
}

static void footstep_event(int old_bob, int new_bob, int footstep)
{
	playerstate_t *ps = pm->ps;
	if (!(((new_bob + 64) ^ (old_bob + 64)) & 128))
		return;
	if (!pm->waterlevel) {
		if (ps->ground_entity_num != ENTITYNUM_NONE) {
			if (footstep)
				add_event(footstep_for_surface(), 0);
		} else if (footstep && ps->pm_flags & PMF_LADDER) { // what's the ladder made of
			trace_t tr;
			float mins[3] = {pm->mins[0] + 6.0f, pm->mins[1] + 6.0f, 8.0f};
			float maxs[3] = {pm->maxs[0] - 6.0f, pm->maxs[1] - 6.0f, pm->maxs[2] < 8.0f ? 8.0f : pm->maxs[2]};
			float end[3];
			for (int i = 0; i < 3; i++)
				end[i] = ps->origin[i] - ps->ladder_vec[i] * 31.0f;
			pm->trace(&tr, ps->origin, mins, maxs, end, ps->client_num, pm->tracemask & ~0x2010000);
			int surf = SURF_TYPE(tr.surface_flags);
			add_event(EV_FOOTSTEP + (tr.fraction == 1.0f || !surf ? 13 : surf), 0);
		}
	} else if (pm->waterlevel <= 2)
		add_event(ps->pm_flags & PMF_PRONE     ? EV_SWIM_PRONE
			  : ps->pm_flags & PMF_WALKING ? EV_FOOTSTEP_WADE
						       : EV_SWIM,
			  0);
}

static void step_slide_move(int gravity)
{
	playerstate_t *ps = pm->ps;
	float start_o[3], start_v[3], down_o[3], down_v[3], up[3], down[3];
	trace_t tr;
	float step_up = 0;
	int jump_step = 0, step_down = pml.ground_plane && !(ps->pm_flags & PMF_LADDER);

	copy(ps->origin, start_o);
	copy(ps->velocity, start_v);
	int slid = slide_move(gravity);
	float step_size = ps->pm_flags & PMF_PRONE ? PRONE_STEPSIZE : STEPSIZE;

	if (slid && (ps->jump_origin_z < -0.001f || ps->jump_origin_z > 0.001f) &&
	    ps->ground_entity_num == ENTITYNUM_NONE && start_o[2] < ps->jump_origin_z) {
		// a jump stopped by a ledge: step onto it, never above the jump's peak
		step_size = STEPSIZE;
		if (ps->jump_origin_z < start_o[2] + STEPSIZE) {
			step_size = ps->jump_origin_z - start_o[2];
			if (step_size < 1.0f)
				return;
		}
		jump_step = 1;
	} else if (ps->ground_entity_num == ENTITYNUM_NONE && (!(ps->pm_flags & PMF_LADDER) || ps->velocity[2] <= 0))
		return;

	copy(ps->origin, down_o);
	copy(ps->velocity, down_v);
	float dx = down_o[0] - start_o[0], dy = down_o[1] - start_o[1];

	if (slid) { // how much headroom is there really?
		up[0] = start_o[0];
		up[1] = start_o[1];
		up[2] = start_o[2] + step_size + 1.0f;
		pm->trace(&tr, start_o, pm->mins, pm->maxs, up, ps->client_num, pm->tracemask);
		step_up = (step_size + 1.0f) * tr.fraction - 1.0f;
		if (step_up < 1.0f)
			step_up = 0;
		else {
			ps->origin[0] = up[0];
			ps->origin[1] = up[1];
			ps->origin[2] = step_up + start_o[2];
			copy(start_v, ps->velocity);
			slide_move(gravity);
		}
	}

	if (step_down || step_up != 0) { // push down the final amount
		down[0] = ps->origin[0];
		down[1] = ps->origin[1];
		down[2] = ps->origin[2] - step_up;
		if (step_down)
			down[2] -= step_size * 0.5f;
		pm->trace(&tr, ps->origin, pm->mins, pm->maxs, down, ps->client_num, pm->tracemask);
		if (tr.entity_num < MAX_CLIENTS) { // never onto another player
			copy(down_o, ps->origin);
			copy(down_v, ps->velocity);
			return;
		}
		if (tr.fraction < 1.0f) {
			copy(tr.endpos, ps->origin);
			clip_velocity(ps->velocity, tr.normal, ps->velocity, CLIP_CALL, 1, 2, 0);
		} else if (step_up != 0)
			ps->origin[2] -= step_up;
	}

	// keep the step only if it got further along the way the plain move went
	if ((ps->origin[0] - start_o[0]) * ps->velocity[0] + (ps->origin[1] - start_o[1]) * ps->velocity[1] <=
		ps->velocity[0] * dx + ps->velocity[1] * dy + 0.001f ||
	    (jump_step && ps->origin[2] >= ps->jump_origin_z)) {
		copy(down_o, ps->origin);
		copy(down_v, ps->velocity);
		if (step_down) {
			down[0] = ps->origin[0];
			down[1] = ps->origin[1];
			down[2] = ps->origin[2] - step_size * 0.5f;
			pm->trace(&tr, ps->origin, pm->mins, pm->maxs, down, ps->client_num, pm->tracemask);
			if (tr.fraction < 1.0f) {
				copy(tr.endpos, ps->origin);
				clip_velocity(ps->velocity, tr.normal, ps->velocity, CLIP_CALL, 1, 2, 0);
			}
		}
	}
	if (jump_step && ps->origin[2] - down_o[2] > 0) {
		// the step ate part of the jump: cap the upward speed so the peak stays
		float remaining = ps->jump_origin_z - ps->origin[2];
		if (remaining < 0.1f)
			ps->velocity[2] = 0;
		else {
			float v = sqrtf((float)ps->gravity * (remaining + remaining));
			if (v < ps->velocity[2])
				ps->velocity[2] = v;
		}
	}

	if (ps->pm_type >= PM_DEAD || !verify_prone_position(start_o, start_v))
		return;
	float dz = ps->origin[2] - down_o[2];
	if (fabsf(dz) <= 0.5f)
		return;
	// ponytail: Windows rounds with Q_ftol (nearest, ties up); lrintf ties to even
	int step = (int)lrintf(dz);
	if (!step)
		return;
	add_event(EV_STEP, (step < -16 ? -16 : step > 24 ? 24 : step) + 128);
	// bleed off speed by the share of the step used
	float f = (1.0f - fabsf(ps->origin[2] - start_o[2]) / step_size) * 0.80000001f + 0.19999999f;
	scale(ps->velocity, f, ps->velocity);
	int mag = abs(step);
	if (mag <= 3 || ps->ground_entity_num == ENTITYNUM_NONE || !should_make_footsteps())
		return;
	int add = mag / 2 > 4 ? 4 : mag / 2, old = ps->bob_cycle;
	ps->bob_cycle = (int)lrintf((float)add * 1.25f + 7.0f + (float)old) & 255;
	footstep_event(old, ps->bob_cycle, 1);
}

/*
==============================================================================
moves
==============================================================================
*/

// 0x20007170: everything in registers until the velocity stores
static void friction(void)
{
	playerstate_t *ps = pm->ps;
	float *vel = ps->velocity, v[3];
	copy(vel, v);
	if (pml.walking)
		v[2] = 0; // ignore slope movement
	double speed = length_reg(v);
	if (speed < 1) {
		vel[0] = vel[1] = 0; // allow sinking underwater
		return;
	}
	double drop = 0;
	if (pm->waterlevel <= 1 && pml.walking && !(pml.ground_trace.surface_flags & SURF_SLICK) &&
	    !(ps->pm_flags & PMF_TIME_KNOCKBACK)) {
		double control = speed < pm_stopspeed ? pm_stopspeed : speed;
		if (ps->pm_flags & PMF_TIME_LAND)
			control = control * 0.3f;
		else if (ps->pm_flags & PMF_TIME_HARDLAND)
			control = control + control;
		drop = control * ((double)pml.frametime * pm_friction);
	}
	if (pm->waterlevel)
		drop += (double)pm->waterlevel * pm_waterfriction * pml.frametime * speed;
	if (ps->pm_type == PM_SPECTATOR)
		drop += (double)pm_spectatorfriction * pml.frametime * speed;
	double newspeed = speed - drop;
	if (newspeed < 0)
		newspeed = 0;
	newspeed /= speed;
	for (int i = 0; i < 3; i++)
		vel[i] = (float)(newspeed * vel[i]);
}

static void accelerate(const float wishdir[3], float wishspeed, float accel)
{
	playerstate_t *ps = pm->ps;
	// 0x200072a0: addspeed stored, accelspeed in a register
	const float *v = ps->velocity;
	float addspeed = (float)(wishspeed - (((double)v[2] * wishdir[2] + (double)v[1] * wishdir[1]) + (double)wishdir[0] * v[0]));
	if (addspeed <= 0)
		return;
	double control = wishspeed < pm_stopspeed ? pm_stopspeed : wishspeed;
	double accelspeed = control * pml.frametime * accel;
	if (accelspeed > addspeed)
		accelspeed = addspeed;
	if (ps->ground_entity_num != ENTITYNUM_NONE)
		accelspeed *= 1.0 / ps->friction;
	if (accelspeed > addspeed)
		accelspeed = addspeed;
	for (int i = 0; i < 3; i++)
		ps->velocity[i] = (float)(ps->velocity[i] + (double)accelspeed * wishdir[i]);
}

// command scale for flying/air moves: axial -127..127 values without a sqrt(2) distortion
static float cmd_scale(const usercmd_t *cmd)
{
	const playerstate_t *ps = pm->ps;
	int max = abs(cmd->forward);
	if (abs(cmd->right) > max)
		max = abs(cmd->right);
	if (abs(cmd->up) > max)
		max = abs(cmd->up);
	if (!max)
		return 0;
	// 0x20007360: in registers, stored by the caller
	double total = sqrt((double)(cmd->forward * cmd->forward + cmd->right * cmd->right + cmd->up * cmd->up));
	double s = (double)ps->speed * max / (total * 127.0f);
	s *= ps->pm_flags & PMF_WALKING ? ps->walk_speed_scale : ps->run_speed_scale;
	if (ps->pm_type == PM_NOCLIP)
		s *= 3.0f;
	if (ps->pm_type == PM_UFO)
		s *= 6.0f;
	return (float)s;
}

// on the ground: per-axis, stance, water, weapon and shellshock scales, no upmove
static float cmd_scale_walk(const usercmd_t *cmd)
{
	const playerstate_t *ps = pm->ps;
	// 0x20007420: the forward term in a register, the strafe term stored; s stored after the
	// walk/run/lean scales, the rest in registers until the caller stores it
	int f = cmd->forward, r = cmd->right;
	double fterm = fabs(f < 0 ? (double)f * ps->back_speed_scale : (double)f);
	float rterm = fabsf(r * ps->strafe_speed_scale);
	double mag = fterm <= rterm ? rterm : fterm;
	if (mag == 0)
		return 0;
	double sx = (double)ps->speed * mag / (sqrt((double)(f * f + r * r)) * 127.0f);
	float s1 = (float)(sx * (ps->pm_flags & PMF_WALKING ? ps->walk_speed_scale : ps->run_speed_scale));
	if (!(ps->pm_flags & PMF_WALKING) && ps->leanf != 0)
		s1 = s1 * ps->lean_speed_scale;
	double s = s1;
	if (ps->pm_type == PM_NOCLIP)
		s *= 3.0f;
	else if (ps->pm_type == PM_UFO)
		s *= 6.0f;
	else {
		int stance = effective_stance(ps);
		double lerp = view_height_lerp(ps->prone_view_height, ps->crouch_view_height);
		if (lerp != 0)
			s = ((1.0 - lerp) * ps->crouch_speed_scale + lerp * ps->prone_speed_scale) * s;
		else if ((lerp = view_height_lerp(ps->crouch_view_height, ps->prone_view_height)) != 0)
			s = ((1.0 - lerp) * ps->prone_speed_scale + lerp * ps->crouch_speed_scale) * s;
		else if (stance == STANCE_PRONE)
			s *= ps->prone_speed_scale;
		else if (stance == STANCE_CROUCH)
			s *= ps->crouch_speed_scale;
		if (pm->waterlevel)
			s *= 1.0 - (double)pm->waterlevel * 0.33333334f * (1.0 - (double)pm_water_swim_scale);
	}
	if (ps->weapon > 0 && ps->weapon < BG_MAX_WEAPONS && bg_weapons[ps->weapon].move_speed_scale > 0)
		s *= bg_weapons[ps->weapon].move_speed_scale;
	if (cmd->wbuttons & WBUTTON_STUNNED)
		s *= pm_shellshock_scale;
	return s;
}

// legs direction relative to the view, clamped to +-90
static void set_movement_dir(void)
{
	playerstate_t *ps = pm->ps;
	int dir;
	if (ps->pm_flags & PMF_PRONE && !(ps->eflags & EF_TURRET))
		dir = (int)AngleNormalize180(ps->prone_direction - ps->viewangles[YAW]);
	else if (ps->pm_flags & PMF_LADDER)
		dir = (int)AngleNormalize180(vectoyaw(ps->ladder_vec) + 180.0f - ps->viewangles[YAW]);
	else {
		float moved[3], n[3], angles[3];
		if ((!pm->cmd.forward && !pm->cmd.right) || ps->ground_entity_num == ENTITYNUM_NONE) {
			ps->movement_dir = 0;
			return;
		}
		for (int i = 0; i < 3; i++)
			moved[i] = ps->origin[i] - pml.previous_origin[i];
		float len = length(moved);
		if (len == 0 || pml.frametime * 5.0f >= len) {
			ps->movement_dir = 0;
			return;
		}
		normalize2(moved, n);
		angles[YAW] = vectoyaw(n);
		dir = (int)AngleNormalize180(angles[YAW] - ps->viewangles[YAW]);
		if (pm->cmd.forward < 0)
			dir = (int)AngleNormalize180((float)dir + 180.0f);
	}
	if (abs(dir) > 90)
		dir = dir > 0 ? 90 : -90;
	ps->movement_dir = (int8_t)dir;
}

static int check_jump(void)
{
	playerstate_t *ps = pm->ps;
	if (pm->cmd.server_time - ps->jump_time < 500 || ps->pm_flags & (PMF_RESPAWNED | PMF_TIME_HARDLAND) ||
	    effective_stance(ps) || pm->cmd.up < 10)
		return 0;
	if (ps->pm_flags & PMF_JUMP_HELD) { // wait for jump to be released
		pm->cmd.up = 0;
		return 0;
	}
	pml.ground_plane = pml.walking = 0;
	ps->pm_flags |= PMF_JUMP_HELD;
	ps->ground_entity_num = ENTITYNUM_NONE;
	ps->velocity[2] = sqrtf((float)ps->gravity * 78.0f);
	ps->jump_origin_z = ps->origin[2] + 39.0f;
	if (ps->pm_flags & PMF_LADDER) { // push away from the ladder
		float flat[3] = {pml.forward[0], pml.forward[1], 0}, push[3];
		ps->velocity[2] *= 0.75f;
		normalize(flat);
		if (DotProduct(pml.forward, ps->ladder_vec) >= 0)
			copy(flat, push);
		else {
			float d = DotProduct(flat, ps->ladder_vec) * -2.0f;
			for (int i = 0; i < 3; i++)
				push[i] = d * ps->ladder_vec[i] + flat[i];
			normalize(push);
		}
		ps->velocity[0] = pm_ladder_pushoff * push[0];
		ps->velocity[1] = pm_ladder_pushoff * push[1];
		ps->pm_flags &= ~PMF_LADDER;
		add_event(EV_JUMP_LADDER, 0);
	} else {
		int f = pml.ground_trace.surface_flags;
		add_event(f & SURF_NOSTEPS || !SURF_TYPE(f) ? 0 : EV_JUMP + SURF_TYPE(f), 0);
	}
	ps->aim_spread_scale += 64.0f;
	if (ps->aim_spread_scale > 255.0f)
		ps->aim_spread_scale = 255.0f;
	jump_event(1);
	return 1;
}

static void fly_move(void)
{
	float wishvel[3] = {0, 0, 0}, wishdir[3];
	friction();
	float s = cmd_scale(&pm->cmd);
	if (s) {
		for (int i = 0; i < 3; i++)
			wishvel[i] = s * pml.forward[i] * pm->cmd.forward + s * pml.right[i] * pm->cmd.right;
		wishvel[2] += s * pm->cmd.up;
	}
	wishvel[2] = wishvel[2] - (float)((pm->cmd.wbuttons & WBUTTON_LEANRIGHT) << 4) +
		     (float)((pm->cmd.wbuttons & WBUTTON_LEANLEFT) << 4);
	float wishspeed = normalize2(wishvel, wishdir);
	accelerate(wishdir, wishspeed, pm_flyaccelerate);
	step_slide_move(0);
}

static void air_move(void)
{
	float wishvel[3], wishdir[3];
	friction();
	float fmove = pm->cmd.forward, smove = pm->cmd.right;
	usercmd_t cmd = pm->cmd;
	float s = cmd_scale(&cmd);
	pml.forward[2] = pml.right[2] = 0;
	normalize(pml.forward);
	normalize(pml.right);
	for (int i = 0; i < 2; i++) // summed in a register (0x20007cb8)
		wishvel[i] = (float)((double)pml.right[i] * smove + (double)pml.forward[i] * fmove);
	wishvel[2] = 0;
	float wishspeed = normalize2(wishvel, wishdir);
	wishspeed *= s;
	accelerate(wishdir, wishspeed, pm_airaccelerate);
	// a ground plane too steep to stand on: slide along it
	if (pml.ground_plane)
		clip_velocity(pm->ps->velocity, pml.ground_trace.normal, pm->ps->velocity, CLIP_REG, 1, 2, 0);
	step_slide_move(1);
	set_movement_dir();
}

static void walk_move(void)
{
	playerstate_t *ps = pm->ps;
	float wishvel[3], wishdir[3], old[3];
	if (check_jump()) {
		air_move();
		ps->jump_time = pm->cmd.server_time;
		return;
	}
	friction();
	float fmove = pm->cmd.forward, smove = pm->cmd.right;
	usercmd_t cmd = pm->cmd;
	float s = cmd_scale_walk(&cmd);
	pml.forward[2] = pml.right[2] = 0;
	// project the directions onto the ground plane
	clip_velocity(pml.forward, pml.ground_trace.normal, pml.forward, CLIP_REG, 1, 0, 2);
	clip_velocity(pml.right, pml.ground_trace.normal, pml.right, CLIP_REG, 1, 0, 2);
	normalize(pml.forward);
	normalize(pml.right);
	for (int i = 0; i < 3; i++) // summed in a register (0x20007f25)
		wishvel[i] = (float)((double)pml.right[i] * smove + (double)pml.forward[i] * fmove);
	float wishspeed = normalize2(wishvel, wishdir);
	wishspeed *= s;

	int stance = effective_stance(ps), slick = pml.ground_trace.surface_flags & SURF_SLICK ||
						   ps->pm_flags & PMF_TIME_KNOCKBACK;
	float acc = slick			? pm_airaccelerate
		    : stance == STANCE_PRONE	? pm_prone_accelerate
		    : stance == STANCE_CROUCH	? pm_ducked_accelerate
						: pm_accelerate;
	if (ps->pm_flags & PMF_TIME_LAND)
		acc = acc * 0.25f;
	accelerate(wishdir, wishspeed, acc);
	if (slick)
		ps->velocity[2] = (float)(ps->velocity[2] - (double)ps->gravity * pml.frametime);

	float vel = (float)length_reg(ps->velocity);
	copy(ps->velocity, old);
	clip_velocity(ps->velocity, pml.ground_trace.normal, ps->velocity, CLIP_REG, 1, 2, 0);
	// keep the speed along slopes unless the clip turned the move around
	if (DotProduct(old, ps->velocity) > 0) {
		normalize(ps->velocity);
		scale(ps->velocity, vel, ps->velocity);
	}
	if (ps->velocity[0] != 0 || ps->velocity[1] != 0)
		step_slide_move(0);
	set_movement_dir();
}

static void dead_move(void)
{
	if (!pml.walking)
		return;
	float f = length(pm->ps->velocity) - 20; // extra friction
	if (f <= 0)
		pm->ps->velocity[0] = pm->ps->velocity[1] = pm->ps->velocity[2] = 0;
	else {
		normalize(pm->ps->velocity);
		scale(pm->ps->velocity, f, pm->ps->velocity);
	}
}

// noclip and ufo: friction x1.5, no collision; ufo moves vertically with the lean buttons
static void noclip_move(int ufo)
{
	playerstate_t *ps = pm->ps;
	float wishvel[3], wishdir[3], speed;
	ps->view_height_target = bg.viewheight_standing;
	ps->stand_view_height = bg.viewheight_standing;
	if (ufo) {
		pm->cmd.up = (int8_t)(pm->cmd.up + -127 * (pm->cmd.wbuttons & WBUTTON_LEANRIGHT));
		pm->cmd.up = (int8_t)(pm->cmd.up + 127 * (pm->cmd.wbuttons & WBUTTON_LEANLEFT));
		if (!pm->cmd.forward && !pm->cmd.right) { // straight up and down: velocity is the command
			ps->velocity[0] = ps->velocity[1] = 0;
			ps->velocity[2] = pm->cmd.up;
			speed = pm->cmd.up ? 127.0f : 0;
		} else if ((speed = length(ps->velocity)) < 1) {
			ps->velocity[0] = ps->velocity[1] = ps->velocity[2] = 0;
			speed = 0;
		}
	} else if ((speed = length(ps->velocity)) < 1) {
		ps->velocity[0] = ps->velocity[1] = ps->velocity[2] = 0;
		speed = 0;
	}
	if (speed != 0) {
		float control = speed < pm_stopspeed ? pm_stopspeed : speed;
		float newspeed = speed - control * (pm_friction * 1.5f) * pml.frametime;
		if (newspeed < 0)
			newspeed = 0;
		scale(ps->velocity, newspeed / speed, ps->velocity);
	}
	float s = cmd_scale(&pm->cmd), fmove = pm->cmd.forward, smove = pm->cmd.right;
	if (ufo) { // forward is world up x right: the pitch doesn't drive the move
		float up[3] = {0, 0, 1}, fwd[3];
		CrossProduct(up, pml.right, fwd);
		for (int i = 0; i < 3; i++)
			wishvel[i] = pml.right[i] * smove + fwd[i] * fmove;
		wishvel[2] = wishvel[2] + (float)pm->cmd.up + (float)pm->cmd.up;
	} else {
		for (int i = 0; i < 3; i++)
			wishvel[i] = pml.forward[i] * fmove + pml.right[i] * smove;
		wishvel[2] += pm->cmd.up;
	}
	float wishspeed = normalize2(wishvel, wishdir) * s;
	accelerate(wishdir, wishspeed, pm_accelerate);
	for (int i = 0; i < 3; i++)
		ps->origin[i] = ps->origin[i] + pml.frametime * ps->velocity[i];
}

static void check_ladder_move(void)
{
	playerstate_t *ps = pm->ps;
	float flat[3], spot[3];
	trace_t tr;
	if (ps->pm_time)
		return;
	float dist = pml.walking ? 8.0f : 30.0f;
	if (ps->pm_flags & PMF_LADDER && ps->ground_entity_num == ENTITYNUM_NONE) // keep facing our ladder
		scale(ps->ladder_vec, -1, flat);
	else {
		flat[0] = pml.forward[0];
		flat[1] = pml.forward[1];
		flat[2] = 0;
		normalize(flat);
	}
	ps->pm_flags &= ~PMF_LADDER;
	if (ps->pm_type >= PM_DEAD) {
		ps->ground_entity_num = ENTITYNUM_NONE;
		pml.ground_plane = pml.walking = 0;
		return;
	}
	if (effective_stance(ps) == STANCE_PRONE || pm->cmd.server_time - ps->jump_time < pm_ladder_jump_time)
		return;
	float mins[3] = {pm->mins[0] + 6.0f, pm->mins[1] + 6.0f, 8.0f};
	float maxs[3] = {pm->maxs[0] - 6.0f, pm->maxs[1] - 6.0f, pm->maxs[2] < 8.0f ? 8.0f : pm->maxs[2]};
	for (int i = 0; i < 3; i++)
		spot[i] = ps->origin[i] + dist * flat[i];
	pm->trace(&tr, ps->origin, mins, maxs, spot, ps->client_num, pm->tracemask);
	if (tr.fraction < 1.0f && tr.surface_flags & SURF_LADDER && (!pml.walking || pm->cmd.forward > 0)) {
		copy(tr.normal, ps->ladder_vec);
		ps->pm_flags |= PMF_LADDER;
	}
}

static void ladder_move(void)
{
	playerstate_t *ps = pm->ps;
	float wishvel[3] = {0, 0, 0}, wishdir[3], lright[3], rt[3];
	if (check_jump()) {
		air_move();
		ps->jump_time = pm->cmd.server_time;
		return;
	}
	float upscale = (pml.forward[2] + 0.25f) * 2.5f;
	upscale = upscale > 1.0f ? 1.0f : upscale < -1.0f ? -1.0f : upscale;
	pml.forward[2] = 0;
	normalize(pml.forward);
	pml.right[2] = 0;
	normalize2(pml.right, lright);
	{ // strafe axis: the part of right in the ladder plane
		float inv = 1.0f / DotProduct(ps->ladder_vec, ps->ladder_vec), d = DotProduct(ps->ladder_vec, lright) * inv;
		for (int i = 0; i < 3; i++)
			pml.right[i] = lright[i] - d * (ps->ladder_vec[i] * inv);
	}
	float s = cmd_scale(&pm->cmd);
	if (pm->cmd.forward)
		wishvel[2] = (float)pm->cmd.forward * pm_ladder_scale * s * upscale;
	if (pm->cmd.right) { // strafe, to jump off
		float d = (float)pm->cmd.right * s * 0.2f;
		wishvel[0] = d * pml.right[0];
		wishvel[1] = d * pml.right[1];
		wishvel[2] = d * pml.right[2] + wishvel[2];
	}
	float wishspeed = normalize2(wishvel, wishdir);
	accelerate(wishdir, wishspeed, pm_accelerate);
	if (!pm->cmd.forward) {
		if (ps->velocity[2] > 0) {
			ps->velocity[2] -= (float)ps->gravity * pml.frametime;
			if (ps->velocity[2] < 0)
				ps->velocity[2] = 0;
		} else {
			ps->velocity[2] += (float)ps->gravity * pml.frametime;
			if (ps->velocity[2] > 0)
				ps->velocity[2] = 0;
		}
	}
	if (!pm->cmd.right) { // sideways friction along the ladder
		rt[0] = pml.right[0];
		rt[1] = pml.right[1];
		float len = sqrtf(rt[0] * rt[0] + rt[1] * rt[1]);
		if (len != 0.0f) {
			float il = 1.0f / len;
			rt[0] *= il;
			rt[1] *= il;
		}
		float d = rt[0] * ps->velocity[0] + rt[1] * ps->velocity[1];
		if (d != 0) {
			ps->velocity[0] += -d * rt[0];
			ps->velocity[1] += -d * rt[1];
			float drop = pm_ladderfriction * pml.frametime * d;
			if (fabsf(d) > fabsf(drop)) {
				if (fabsf(drop) < 1.0f)
					drop = fsign(drop);
				ps->velocity[0] += (d - drop) * rt[0];
				ps->velocity[1] += (d - drop) * rt[1];
			}
		}
	}
	if (!pml.walking) { // hold on to the ladder
		float d = ps->ladder_vec[0] * ps->velocity[0] + ps->ladder_vec[1] * ps->velocity[1];
		ps->velocity[0] += -d * ps->ladder_vec[0];
		ps->velocity[1] += -d * ps->ladder_vec[1];
		float push = wishvel[2] > 0 ? -500.0f : -250.0f;
		ps->velocity[0] += push * ps->ladder_vec[0];
		ps->velocity[1] += push * ps->ladder_vec[1];
	}
	step_slide_move(0); // no gravity going up a ladder
	int dir = (int)AngleNormalize180(vectoyaw(ps->ladder_vec) + 180.0f - ps->viewangles[YAW]);
	if (abs(dir) > 75)
		dir = dir <= 0 ? -75 : 75;
	ps->movement_dir = (int8_t)dir;
}

/*
==============================================================================
ground and water
==============================================================================
*/

static void crash_land(void)
{
	playerstate_t *ps = pm->ps;
	if (pm->waterlevel == 3)
		return;
	if (!ps->legs_timer && pml.previous_velocity[2] < -220.0f)
		anim_event(ANIM_ET_LAND, 1);
	// the exact velocity on landing
	float vel = pml.previous_velocity[2], gravity = (float)ps->gravity, acc = -gravity;
	float a = acc / 2, b = vel, c = pml.previous_origin[2] - ps->origin[2];
	float den = b * b - 4 * a * c;
	if (den < 0)
		return;
	float t = (-b - sqrtf(den)) / (2 * a);
	float delta = -(vel + t * acc);
	float height = delta * delta / (2 * gravity);
	int damage = 0;
	int surf = pml.ground_trace.surface_flags;
	if (height > bg.fall_damage_min_height && !(surf & SURF_NODAMAGE) && ps->pm_type < PM_DEAD) {
		if (height >= bg.fall_damage_max_height)
			damage = 100;
		else {
			damage = (int)((height - bg.fall_damage_min_height) /
				       (bg.fall_damage_max_height - bg.fall_damage_min_height) * 100.0f);
			damage = damage < 0 ? 0 : damage > 100 ? 100 : damage;
		}
	}
	if (pm->waterlevel == 2)
		damage = (int)((float)damage * 0.5f);
	int kick = 0;
	if (height > 12.0f) {
		kick = (int)(((height - 12.0f) * 0.038461540f + 1.0f) * 4.0f);
		if (kick > 24)
			kick = 24;
	}
	if (ps->jump_origin_z < -0.001f || ps->jump_origin_z > 0.001f) {
		ps->pm_time = 200;
		ps->pm_flags |= PMF_TIME_HARDLAND;
	}
	int type = surf & SURF_NOSTEPS ? 0 : SURF_TYPE(surf);
	if (damage) {
		if (damage >= 100 || surf & SURF_SLICK)
			scale(ps->velocity, 0.67000002f, ps->velocity);
		else {
			int stun = 35 * damage + 500;
			float mult;
			if (stun > 2000) {
				stun = 2000;
				mult = 0.2f;
			} else if (stun <= 500)
				mult = 0.5f;
			else if (stun >= 1500)
				mult = 0.2f;
			else
				mult = 0.5f - ((float)stun - 500.0f) * 0.001f * 0.30000001f;
			ps->pm_time = stun;
			ps->pm_flags |= PMF_TIME_LAND;
			scale(ps->velocity, mult, ps->velocity);
		}
		add_event(EV_LANDING_DAMAGE + type, damage);
		return;
	}
	if (height > 4.0f) {
		if (height < 8.0f)
			add_event(type ? EV_FOOTSTEP_WALKING + type : 0, 0);
		else if (height < 12.0f)
			add_event(type ? EV_FOOTSTEP + type : 0, 0);
		else {
			scale(ps->velocity, 0.67000002f, ps->velocity);
			add_event(EV_LANDING_HARD + type, kick);
		}
	}
}

static int correct_all_solid(trace_t *tr)
{
	playerstate_t *ps = pm->ps;
	for (int i = 0; i < 26; i++) { // jitter around
		float p[3];
		for (int k = 0; k < 3; k++)
			p[k] = ps->origin[k] + correct_solid_offsets[i][k];
		pm->trace(tr, p, pm->mins, pm->maxs, p, ps->client_num, pm->tracemask);
		if (!tr->startsolid) {
			copy(p, ps->origin);
			p[2] = ps->origin[2] - 1.0f;
			pm->trace(tr, ps->origin, pm->mins, pm->maxs, p, ps->client_num, pm->tracemask);
			pml.ground_trace = *tr;
			copy(tr->endpos, ps->origin);
			return 1;
		}
	}
	ps->ground_entity_num = ENTITYNUM_NONE;
	pml.ground_plane = pml.walking = 0;
	ps->jump_origin_z = 0;
	return 0;
}

static void ground_trace(void)
{
	playerstate_t *ps = pm->ps;
	float start[3] = {ps->origin[0], ps->origin[1]}, point[3] = {ps->origin[0], ps->origin[1]};
	trace_t tr;
	if (ps->eflags & EF_TURRET) {
		start[2] = ps->origin[2];
		point[2] = ps->origin[2] - 1.0f;
	} else {
		start[2] = ps->origin[2] + 0.25f;
		point[2] = ps->origin[2] - 0.25f;
	}
	pm->trace(&tr, start, pm->mins, pm->maxs, point, ps->client_num, pm->tracemask);
	pml.ground_trace = tr;
	if (tr.allsolid && !correct_all_solid(&tr))
		return;
	if (tr.startsolid) {
		start[2] = ps->origin[2] - 0.001f;
		pm->trace(&tr, start, pm->mins, pm->maxs, point, ps->client_num, pm->tracemask);
		if (tr.startsolid) {
			ps->ground_entity_num = ENTITYNUM_NONE;
			pml.ground_plane = pml.walking = 0;
			return;
		}
		pml.ground_trace = tr;
	}
	if (tr.fraction == 1.0f) { // free fall; leaving the ground with nothing 64 below: a jump's animation
		if (ps->ground_entity_num != ENTITYNUM_NONE && pm->anim) {
			trace_t down;
			float below[3] = {ps->origin[0], ps->origin[1], ps->origin[2] - 64.0f};
			pm->trace(&down, ps->origin, pm->mins, pm->maxs, below, ps->client_num, pm->tracemask);
			if (down.fraction == 1.0f)
				jump_event(1);
		}
		ps->ground_entity_num = ENTITYNUM_NONE;
		pml.ground_plane = pml.walking = 0;
		return;
	}
	ps->jump_origin_z = 0;
	// thrown off the ground?
	if (!(ps->pm_flags & PMF_LADDER) && ps->velocity[2] > 0 && DotProduct(ps->velocity, tr.normal) > 10) {
		jump_event(0);
		ps->ground_entity_num = ENTITYNUM_NONE;
		pml.ground_plane = pml.walking = 0;
		return;
	}
	if (tr.normal[2] < MIN_WALK_NORMAL) { // too steep to stand on
		ps->ground_entity_num = ENTITYNUM_NONE;
		pml.walking = 0;
		pml.ground_plane = 1;
		return;
	}
	pml.ground_plane = pml.walking = 1;
	if (ps->ground_entity_num == ENTITYNUM_NONE)
		crash_land();
	ps->ground_entity_num = tr.entity_num;
	add_touch_ent(tr.entity_num);
}

static void set_water_level(void)
{
	playerstate_t *ps = pm->ps;
	float p[3] = {ps->origin[0], ps->origin[1], ps->origin[2] + ps->mins[2] + 1};
	pm->waterlevel = pm->watertype = 0;
	int cont = pm->pointcontents(p, ps->client_num, CONTENTS_WATER);
	if (!cont)
		return;
	int sample2 = (int)(ps->view_height_current - ps->mins[2]), sample1 = sample2 / 2;
	pm->watertype = cont & 0xff;
	pm->waterlevel = 1;
	p[2] = ps->origin[2] + ps->mins[2] + sample1;
	if (!pm->pointcontents(p, ps->client_num, CONTENTS_WATER))
		return;
	pm->waterlevel = 2;
	p[2] = ps->origin[2] + ps->mins[2] + sample2;
	if (pm->pointcontents(p, ps->client_num, CONTENTS_WATER))
		pm->waterlevel = 3;
}

/*
==============================================================================
view, lean, timers
==============================================================================
*/

static void update_lean(playerstate_t *ps, const usercmd_t *cmd)
{
	int leaning = 0;
	if (cmd->wbuttons & (WBUTTON_LEANLEFT | WBUTTON_LEANRIGHT) && !(ps->pm_flags & PMF_IGNORE_INPUT) &&
	    ps->pm_type < PM_DEAD && (ps->ground_entity_num != ENTITYNUM_NONE || ps->pm_type == PM_NORMAL_LINKED)) {
		if (cmd->wbuttons & WBUTTON_LEANLEFT)
			leaning = -1;
		if (cmd->wbuttons & WBUTTON_LEANRIGHT)
			leaning++;
	}
	if (ps->eflags & EF_TURRET)
		leaning = 0;
	int stance = effective_stance(ps);
	float max = stance == STANCE_PRONE ? 0.25f : stance == STANCE_CROUCH ? 0.5f : 1.0f, f = ps->leanf;
	if (!leaning) {
		if (f > 0) {
			f = f - (float)pml.msec * 0.0035714286f * max;
			if (f < 0)
				f = 0;
		} else if (f < 0) {
			f = f + (float)pml.msec * 0.0035714286f * max;
			if (f > 0)
				f = 0;
		}
	} else if (leaning > 0) {
		if (f < max)
			f = f + (float)pml.msec * 0.0028571428f * max;
		if (f > max)
			f = max;
	} else {
		if (f > -max)
			f = f - (float)pml.msec * 0.0028571428f * max;
		if (f < -max)
			f = -max;
	}
	ps->leanf = f;

	if (ps->leanf != 0 && ps->pm_type != PM_NORMAL_LINKED) {
		// trace to the fully leaned eye; give back what's blocked
		float start[3] = {ps->origin[0], ps->origin[1], ps->origin[2] + ps->view_height_current}, end[3];
		float mins[3] = {-8, -8, -8}, maxs[3] = {8, 8, 8}, right[3];
		float side = fsign(ps->leanf), frac = (2.0f - fabsf(side)) * side; // GetLeanFraction
		float angles[3] = {0, ps->viewangles[YAW], frac * 16.0f};
		BG_AngleVectors(angles, NULL, right, NULL);
		frac = frac * 20.0f;
		for (int i = 0; i < 3; i++)
			end[i] = start[i] + right[i] * frac;
		trace_t tr;
		pm->trace(&tr, start, mins, maxs, end, ps->client_num, MASK_PLAYERSOLID);
		float blocked = 1.0f - sqrtf(1.0f - tr.fraction); // UnGetLeanFraction
		if (blocked < fabsf(ps->leanf))
			ps->leanf = fsign(ps->leanf) * blocked;
	}
}

static void update_view_angles(playerstate_t *ps, const usercmd_t *cmd)
{
	if (ps->pm_type == PM_INTERMISSION)
		return;
	if (ps->pm_type >= PM_DEAD) {
		if (ps->stats[1] == 999)
			ps->stats[1] = (int)SHORT2ANGLE((int16_t)(cmd->angles[YAW] + ps->delta_angles[YAW]));
		update_lean(ps, cmd);
		return;
	}
	for (int i = 0; i < 3; i++) { // circularly clamp the angles with deltas
		int16_t t = (int16_t)(cmd->angles[i] + ps->delta_angles[i]);
		if (i == PITCH) { // no more than 90 up or down
			if (t > 16000) {
				ps->delta_angles[i] = 16000 - cmd->angles[i];
				t = 16000;
			} else if (t < -16000) {
				ps->delta_angles[i] = -16000 - cmd->angles[i];
				t = -16000;
			}
		}
		ps->viewangles[i] = SHORT2ANGLE(t);
	}

	if (ps->pm_flags & PMF_LADDER && ps->ground_entity_num == ENTITYNUM_NONE && bg.ladder_yawcap) {
		float cap = (float)bg.ladder_yawcap, ladder_yaw = vectoyaw(ps->ladder_vec) + 180.0f;
		float diff = AngleNormalize180(ladder_yaw - ps->viewangles[YAW]);
		if (diff > cap || diff < -cap) {
			diff = diff > cap ? diff - cap : cap + diff;
			ps->delta_angles[YAW] += ANGLE2SHORT(diff);
			ps->viewangles[YAW] = AngleNormalize360(diff <= 0 ? ladder_yaw + cap : ladder_yaw - cap);
		}
	}

	if (ps->pm_flags & PMF_PRONE && !(ps->eflags & EF_TURRET)) {
		// the view is capped around the body, which turns toward the view if it fits
		float diff = AngleNormalize180(ps->prone_direction - ps->viewangles[YAW]);
		if ((bg.prone_softyawedge &&
		     (diff > (float)(bg.prone_yawcap - 5) || diff < (float)(5 - bg.prone_yawcap))) ||
		    ((cmd->forward || cmd->right) && diff != 0)) {
			float step = pml.frametime * 55.0f, dir;
			if (step > fabsf(diff))
				dir = ps->viewangles[YAW];
			else if (diff <= 0)
				dir = step + ps->prone_direction;
			else
				dir = ps->prone_direction - step;
			if (check_prone_valid(ps->client_num, ps->origin, ps->maxs[0], 30.0f, dir, &ps->torso_height,
					      &ps->torso_pitch, &ps->waist_pitch, 1,
					      ps->ground_entity_num != ENTITYNUM_NONE, NULL, pm->trace, NULL))
				ps->prone_direction = dir;
			else {
				float limit = (float)bg.prone_yawcap + 0.1f;
				if (diff > limit || -limit > diff)
					ps->pm_flags |= PMF_PRONE_BLOCKED;
			}
		}
		float cap = (float)bg.prone_yawcap;
		if (diff > cap || diff < -cap) {
			diff = diff > cap ? diff - cap : cap + diff;
			ps->delta_angles[YAW] += ANGLE2SHORT(diff);
			ps->viewangles[YAW] =
			    SHORT2ANGLE(ANGLE2SHORT(diff <= 0 ? ps->prone_direction + cap : ps->prone_direction - cap));
		}
		diff = AngleNormalize180(ps->prone_torso_pitch - ps->viewangles[PITCH]);
		if (diff > 45.0f || diff < -45.0f) {
			diff = diff <= 0 ? diff + 45.0f : diff - 45.0f;
			ps->delta_angles[PITCH] += ANGLE2SHORT(diff);
			ps->viewangles[PITCH] =
			    AngleNormalize180(diff <= 0 ? ps->prone_torso_pitch + 45.0f : ps->prone_torso_pitch - 45.0f);
		}
	}
	if (ps->pm_type != PM_UFO && ps->pm_type != PM_NOCLIP && ps->pm_type != PM_SPECTATOR)
		update_lean(ps, cmd);
}

// the ground under a prone body: its pitch and the torso's
static void update_prone_pitch(void)
{
	playerstate_t *ps = pm->ps;
	if (!(ps->pm_flags & PMF_PRONE))
		return;
	if (ps->ground_entity_num == ENTITYNUM_NONE) {
		if (!check_prone_valid(ps->client_num, ps->origin, ps->maxs[0], 30.0f, ps->prone_direction,
				       &ps->torso_height, &ps->torso_pitch, &ps->waist_pitch, 1, 0,
				       pml.ground_plane ? pml.ground_trace.normal : NULL, pm->trace, pm->trace)) {
			add_event(EV_STANCE_FORCE_CROUCH, 0);
			ps->pm_flags |= PMF_PRONE_BLOCKED;
		}
	} else if (pml.ground_plane && pml.ground_trace.normal[2] < MIN_WALK_NORMAL)
		add_event(EV_STANCE_FORCE_CROUCH, 0);

	float *pitch[2] = {&ps->prone_direction_pitch, &ps->prone_torso_pitch};
	float yaw[2] = {ps->prone_direction, ps->viewangles[YAW]};
	for (int k = 0; k < 2; k++) {
		float target = pml.ground_plane ? pitch_along_yaw(yaw[k], pml.ground_trace.normal) : 0;
		float diff = AngleNormalize180(target - *pitch[k]);
		if (diff != 0) {
			float step = pml.frametime * 70.0f;
			if (fabsf(diff) > step)
				diff = fsign(diff) * step;
			*pitch[k] = diff + *pitch[k];
			*pitch[k] = AngleNormalize180(*pitch[k]);
		}
	}
}

// ADS walks (unless prone or reloading)
static void update_walking_flag(void)
{
	playerstate_t *ps = pm->ps;
	ps->pm_flags &= ~PMF_WALKING;
	if (ps->pm_type >= PM_DEAD || !(pm->cmd.buttons & BUTTON_ADS) || ps->pm_flags & PMF_PRONE ||
	    !(ps->pm_flags & PMF_ADS))
		return;
	if (ps->weapon_state >= 5 && ps->weapon_state <= 9) // the reload states
		return;
	ps->pm_flags |= PMF_WALKING;
}

static void update_ads_flag(void);
static int interrupt_weapon_with_prone_move(void);
static void adjust_aim_spread(void);
static void pm_weapon(void);

static void drop_timers(void)
{
	playerstate_t *ps = pm->ps;
	if (ps->pm_time) {
		if (pml.msec >= ps->pm_time) {
			ps->pm_flags &= ~(PMF_TIME_LAND | PMF_TIME_KNOCKBACK | PMF_TIME_HARDLAND);
			ps->pm_time = 0;
		} else
			ps->pm_time -= pml.msec;
	}
	if (ps->legs_timer > 0 && (ps->legs_timer -= pml.msec) < 0)
		ps->legs_timer = 0;
	if (ps->torso_timer > 0 && (ps->torso_timer -= pml.msec) < 0)
		ps->torso_timer = 0;
}

static void footsteps(void)
{
	playerstate_t *ps = pm->ps;
	if (ps->pm_type >= PM_DEAD)
		return;
	pm->xyspeed = sqrtf(ps->velocity[0] * ps->velocity[0] + ps->velocity[1] * ps->velocity[1]);
	if (ps->eflags & EF_TURRET) {
		anim_move(ps->pm_flags & PMF_PRONE ? ANIM_MT_IDLEPRONE : ps->pm_flags & PMF_DUCKED ? ANIM_MT_IDLECR : ANIM_MT_IDLE);
		return;
	}
	int stance = effective_stance(ps), walking = ps->pm_flags & PMF_WALKING;
	float bobmove, speed;
	if (ps->ground_entity_num == ENTITYNUM_NONE && ps->pm_type != PM_NORMAL_LINKED) {
		if (ps->pm_flags & PMF_LADDER && pm->cmd.server_time - ps->jump_time >= pm_ladder_jump_time) {
			speed = pm_ladder_scale * 1.5f * 127.0f; // the bob follows the climb
			bobmove = walking ? ps->velocity[2] / (speed * ps->walk_speed_scale) * 0.34999999f
					  : ps->velocity[2] / (speed * ps->run_speed_scale) * 0.44999999f;
			anim_move(ps->velocity[2] < 0 ? ANIM_MT_CLIMBDOWN : ANIM_MT_CLIMBUP);
			int old = ps->bob_cycle;
			ps->bob_cycle = (int)((float)pml.msec * bobmove + (float)old) & 255;
			footstep_event(old, ps->bob_cycle, 1);
		}
		return;
	}
	if (pm->xyspeed < 10 || ps->pm_type == PM_NORMAL_LINKED) { // standing still
		if (pm->xyspeed < 1)
			ps->bob_cycle = 0;
		anim_idle(-1);
		return;
	}
	// the bob rate follows the speed asked for, not the speed got
	speed = (float)ps->speed;
	if (pm->cmd.forward) {
		if (pm->cmd.right) {
			speed = speed * ((ps->strafe_speed_scale - 1.0f) * 0.75f + 1.0f + 1.0f) * 0.5f;
			if (pm->cmd.forward < 0)
				speed = speed * (ps->back_speed_scale + 1.0f) * 0.5f;
		} else if (pm->cmd.forward < 0)
			speed = speed * ps->back_speed_scale;
	} else if (pm->cmd.right)
		speed = speed * ((ps->strafe_speed_scale - 1.0f) * 0.75f + 1.0f);
	if (pm->cmd.forward || pm->cmd.right)
		anim_condition(ANIM_COND_STRAFING, pm->cmd.forward ? 0 : pm->cmd.right > 0 ? 2 : 1);
	speed = speed * (walking ? ps->walk_speed_scale : ps->run_speed_scale);
	float lerp = view_height_lerp(ps->prone_view_height, ps->crouch_view_height);
	if (lerp != 0)
		speed = ((1.0f - lerp) * ps->crouch_speed_scale + lerp * ps->prone_speed_scale) * speed;
	else if ((lerp = view_height_lerp(ps->crouch_view_height, ps->prone_view_height)) != 0)
		speed = ((1.0f - lerp) * ps->prone_speed_scale + lerp * ps->crouch_speed_scale) * speed;
	else if (stance == STANCE_PRONE)
		speed = speed * ps->prone_speed_scale;
	else if (stance == STANCE_CROUCH)
		speed = speed * ps->crouch_speed_scale;

	bobmove = pm->xyspeed / speed;
	int back = ps->pm_flags & PMF_BACKWARDS_RUN;
	if (stance == STANCE_PRONE)
		bobmove *= walking ? 0.23999999f : 0.25f;
	else if (stance == STANCE_CROUCH)
		bobmove *= walking ? 0.315f : 0.34f;
	else if (back)
		bobmove *= walking ? 0.32499999f : 0.36000001f;
	else
		bobmove *= walking ? 0.30500001f : 0.33500001f;
	int mt;
	if (stance == STANCE_PRONE)
		mt = back ? ANIM_MT_WALKPRONEBK : ANIM_MT_WALKPRONE;
	else if (stance == STANCE_CROUCH)
		mt = back ? (walking ? ANIM_MT_WALKCRBK : ANIM_MT_RUNCRBK) : (walking ? ANIM_MT_WALKCR : ANIM_MT_RUNCR);
	else
		mt = back ? (walking ? ANIM_MT_WALKBK : ANIM_MT_RUNBK) : (walking ? ANIM_MT_WALK : ANIM_MT_RUN);
	int r = anim_move(mt);
	int footstep = should_make_footsteps(), old = ps->bob_cycle;
	ps->bob_cycle = (int)((float)pml.msec * bobmove + (float)old) & 255;
	if (!pm->cmd.forward && !pm->cmd.right) { // sliding to a stop: no footsteps
		if (pm->xyspeed <= 120)
			anim_idle(r);
		return;
	}
	if (r < 0)
		anim_move(ANIM_MT_IDLE);
	footstep_event(old, ps->bob_cycle, footstep);
}

/*
==============================================================================
weapons (bg_weapon's pmove part)
==============================================================================
*/

enum { WEAP_IDLE = 0, WEAP_ATTACK = 2, WEAP_ATTACK_LASTSHOT, WEAP_RECHAMBER, WEAP_ADS_ATTACK, WEAP_ADS_ATTACK_LASTSHOT,
       WEAP_ADS_RECHAMBER, WEAP_MELEE_ATTACK, WEAP_DROP, WEAP_RAISE, WEAP_RELOAD, WEAP_RELOAD_EMPTY,
       WEAP_RELOAD_START, WEAP_RELOAD_END, WEAP_ALTSWITCHFROM, WEAP_ALTSWITCHTO, WEAP_GRENADE_PULLBACK };
enum { EV_NOAMMO = 149, EV_RELOAD = 151, EV_RELOAD_FROM_EMPTY, EV_RELOAD_START, EV_RELOAD_END, EV_RAISE_WEAPON,
       EV_PUTAWAY_WEAPON, EV_WEAPON_ALT, EV_PULLBACK_WEAPON, EV_FIRE_WEAPON, EV_FIRE_WEAPON_LASTSHOT = 161,
       EV_RECHAMBER_WEAPON, EV_EJECT_BRASS, EV_MELEE_SWIPE, EV_FIRE_MELEE };
#define ANIM_TOGGLEBIT 0x200
#define EF_MOUNTED 0xc000
#define PMF_MELEE_LATCH 0x1000

static int has_weapon(const playerstate_t *ps, int w) { return ps->weapons[w >> 5] & 1u << (w & 31); }
static int rechamber(const playerstate_t *ps, int w) { return ps->weapon_rechamber[w >> 5] & 1u << (w & 31); }
static void clear_rechamber(playerstate_t *ps, int w) { ps->weapon_rechamber[w >> 5] &= ~(1u << (w & 31)); }
static int clip_of(const playerstate_t *ps) { return ps->ammoclip[bg_weapons[ps->weapon].clip_index]; }
static int reload_state(int s) { return s >= WEAPON_RELOADING && s <= WEAPON_RELOAD_END; }
static int reload_start_state(int s) { return s == WEAPON_RELOAD_START || s == WEAPON_RELOAD_START_INTERUPT; }

static void start_weapon_anim(int anim)
{
	if (pm->ps->pm_type >= PM_DEAD || !pm->cmd.weapon)
		return;
	pm->ps->weap_anim = (~pm->ps->weap_anim & ANIM_TOGGLEBIT) | anim;
}

static void continue_weapon_anim(int anim)
{
	if (!pm->cmd.weapon || (pm->ps->weap_anim & ~ANIM_TOGGLEBIT) == anim)
		return;
	start_weapon_anim(anim);
}

static void set_prone_move_override(void)
{
	if (pm->ps->pm_flags & PMF_PRONE)
		pm->ps->pm_flags |= PMF_PRONE_MOVEOVERRIDE;
}

static void update_ads_flag(void)
{
	playerstate_t *ps = pm->ps;
	int ws = ps->weapon_state;
	if (ps->pm_type >= PM_DEAD || !(pm->cmd.buttons & BUTTON_ADS) || !pml.weapon->aim_down_sight ||
	    ws == WEAPON_DROPPING || ws == WEAPON_RAISING || ws == WEAPON_MELEE_INIT || ws == WEAPON_MELEE_FIRE ||
	    (!pml.ground_plane && ps->pm_type != PM_NORMAL_LINKED))
		ps->pm_flags &= ~PMF_ADS;
	else if (!(ps->pm_flags & PMF_PRONE))
		ps->pm_flags |= PMF_ADS;
	else if (!(pm->oldcmd.buttons & BUTTON_ADS) || (!pm->cmd.forward && !pm->cmd.right)) {
		ps->pm_flags |= PMF_ADS; // prone: aiming freezes the body
		ps->pm_flags |= PMF_PRONE_MOVEOVERRIDE;
	}
}

static void update_ads_lerp(void)
{
	const weapon_info_t *w = pml.weapon;
	playerstate_t *ps = pm->ps;
	if (!w->aim_down_sight) {
		ps->weapon_pos_frac = 0;
		return;
	}
	int allow = 1, ws = ps->weapon_state;
	if (!w->segmented_reload) {
		if (ws == WEAPON_RELOADING && ps->weapon_time - w->ads_reload_trans_time > 0)
			allow = 0;
	} else if (ws == WEAPON_RELOADING || ws == WEAPON_RELOADING_INTERUPT || reload_start_state(ws) ||
		   (ws == WEAPON_RELOAD_END && ps->weapon_time - w->ads_reload_trans_time > 0))
		allow = 0;
	if ((w->ads_fire && ps->weapon_delay && ws == WEAPON_FIRING) || (allow && ps->pm_flags & PMF_ADS)) {
		if (ps->weapon_pos_frac == 1.0f)
			return;
		ps->weapon_pos_frac = (float)(ps->weapon_pos_frac + (double)pml.msec * w->ads_trans_in_rate);
	} else {
		if (ps->weapon_pos_frac == 0.0f)
			return;
		ps->weapon_pos_frac = (float)(ps->weapon_pos_frac - (double)pml.msec * w->ads_trans_out_rate);
	}
	if (ps->weapon_pos_frac >= 1.0f)
		ps->weapon_pos_frac = 1.0f;
	else if (ps->weapon_pos_frac <= 0.0f)
		ps->weapon_pos_frac = 0.0f;
}

// may a prone stance change go ahead while the weapon is busy?
static int interrupt_weapon_with_prone_move(void)
{
	playerstate_t *ps = pm->ps;
	switch (ps->weapon_state) {
	case WEAPON_FIRING:
	case WEAPON_MELEE_FIRE:
		return 0;
	case WEAPON_RECHAMBERING:
	case WEAPON_MELEE_INIT:
		ps->weapon_time = ps->weapon_delay = 0;
		ps->weapon_state = WEAPON_READY;
		continue_weapon_anim(WEAP_IDLE);
		return 1;
	default:
		return 1;
	}
}

// x87 (Windows, 53-bit): the stance-scaled rate and the increase stay in registers; decay and
// 1/frametime are stored as floats; the turn sum is stored after each axis but used unrounded
static void adjust_aim_spread(void)
{
	const weapon_info_t *w = pml.weapon;
	playerstate_t *ps = pm->ps;
	double rate = w->hip_spread_decay_rate, increase = 0;
	float decay;
	if (rate == 0)
		decay = 1.0f;
	else {
		if (ps->ground_entity_num == ENTITYNUM_NONE && ps->pm_type != PM_NORMAL_LINKED)
			rate = rate * 0.5f;
		else if (ps->eflags & EF_PRONE)
			rate = rate * w->hip_spread_prone_decay;
		else if (ps->eflags & EF_CROUCHING)
			rate = rate * w->hip_spread_ducked_decay;
		decay = (float)(pml.frametime * rate);
		if (ps->weapon_pos_frac != 1.0f) {
			if (w->hip_spread_turn_add != 0.0f) { // turning
				float inv = (float)(1.0 / pml.frametime), sum = 0;
				for (int i = 0; i < 2; i++) {
					increase = fabs((double)AngleSubtract(pm->cmd.angles[i] * 0.0054931641f,
									    pm->oldcmd.angles[i] * 0.0054931641f)) *
							   w->hip_spread_turn_add * 0.01f * inv + sum;
					sum = (float)increase;
				}
			}
			if (w->hip_spread_move_add != 0.0f && (pm->cmd.forward || pm->cmd.right))
				increase = increase + w->hip_spread_move_add;
			if (ps->ground_entity_num == ENTITYNUM_NONE && ps->pm_type != PM_NORMAL_LINKED) {
				increase = increase + 1.28f;
				increase = increase + 1.28f;
			}
			increase = increase * pml.frametime;
		}
	}
	ps->aim_spread_scale = (float)((increase - decay) * 255.0f + ps->aim_spread_scale);
	ps->aim_spread_scale = ps->aim_spread_scale < 0 ? 0 : ps->aim_spread_scale > 255 ? 255 : ps->aim_spread_scale;
}

static void finish_rechamber(void)
{
	continue_weapon_anim(WEAP_IDLE);
	pm->ps->weapon_state = WEAPON_READY;
}

// bolt action: work the bolt after a shot; 1 ends the weapon frame
static int check_rechamber(int delay_expired)
{
	playerstate_t *ps = pm->ps;
	if (!pml.weapon->bolt_action || !rechamber(ps, ps->weapon))
		return 0;
	if (ps->weapon_state == WEAPON_RECHAMBERING && delay_expired) {
		clear_rechamber(ps, ps->weapon);
		add_event(EV_EJECT_BRASS, 0);
		if (ps->weapon_time)
			return 1;
	} else if (ps->weapon_time && (ps->weapon_state == WEAPON_FIRING || ps->weapon_state == WEAPON_RECHAMBERING ||
				       ps->weapon_state == WEAPON_MELEE_INIT || ps->weapon_state == WEAPON_MELEE_FIRE ||
				       ps->weapon_delay))
		return 0;
	if (ps->weapon_state == WEAPON_RECHAMBERING) {
		finish_rechamber();
		return 0;
	}
	if (ps->weapon_state == WEAPON_READY) {
		start_weapon_anim(ps->weapon_pos_frac <= 0.75f ? WEAP_RECHAMBER : WEAP_ADS_RECHAMBER);
		ps->weapon_state = WEAPON_RECHAMBERING;
		ps->weapon_time = pml.weapon->rechamber_time;
		ps->weapon_delay = pml.weapon->rechamber_bolt_time && pml.weapon->rechamber_bolt_time < pml.weapon->rechamber_time
					   ? pml.weapon->rechamber_bolt_time
					   : 1;
		add_event(EV_RECHAMBER_WEAPON, 0);
	}
	return 0;
}

static int reload_delay_time(const playerstate_t *ps)
{
	const weapon_info_t *w = pml.weapon;
	int delay;
	if (reload_start_state(ps->weapon_state)) {
		delay = w->reload_start_add_time;
		if (delay && delay >= w->reload_start_time)
			delay = w->reload_start_time;
	} else {
		delay = clip_of(ps) || w->weapon_type ? w->reload_time : w->reload_empty_time;
		if (w->reload_add_time && w->reload_add_time < delay)
			delay = w->reload_add_time;
	}
	return delay;
}

// when the ammo moves into the clip (the bolt first, for bolt actions)
static void set_reload_delay(void)
{
	playerstate_t *ps = pm->ps;
	int delay = reload_delay_time(ps);
	if (pml.weapon->bolt_action && rechamber(ps, ps->weapon)) {
		if (!delay)
			delay = ps->weapon_time;
		if (pml.weapon->rechamber_bolt_time >= delay || !pml.weapon->rechamber_bolt_time) {
			ps->weapon_delay = 1;
			return;
		}
		delay = pml.weapon->rechamber_bolt_time;
	}
	if (delay)
		ps->weapon_delay = delay;
}

static void set_reloading_state(void)
{
	playerstate_t *ps = pm->ps;
	if (clip_of(ps) || pml.weapon->weapon_type) {
		start_weapon_anim(WEAP_RELOAD);
		ps->weapon_time = pml.weapon->reload_time;
		add_event(EV_RELOAD, 0);
	} else {
		start_weapon_anim(WEAP_RELOAD_EMPTY);
		ps->weapon_time = pml.weapon->reload_empty_time;
		add_event(EV_RELOAD_FROM_EMPTY, 0);
	}
	ps->weapon_state = ps->weapon_state == WEAPON_RELOAD_START_INTERUPT ? WEAPON_RELOADING_INTERUPT : WEAPON_RELOADING;
	set_reload_delay();
}

static void begin_reload(void)
{
	playerstate_t *ps = pm->ps;
	if (ps->weapon_state != WEAPON_READY && ps->weapon_state != WEAPON_FIRING &&
	    ps->weapon_state != WEAPON_RECHAMBERING)
		return;
	if (!ps->weapon || ps->weapon > bg_num_weapons)
		return;
	if (!pml.weapon->clip_only)
		anim_event(ANIM_ET_RELOAD, 1);
	if (!pml.weapon->segmented_reload || !pml.weapon->reload_start_time) {
		set_reloading_state();
		return;
	}
	start_weapon_anim(WEAP_RELOAD_START);
	ps->weapon_time = pml.weapon->reload_start_time;
	ps->weapon_state = WEAPON_RELOAD_START;
	add_event(EV_RELOAD_START, 0);
	set_reload_delay();
}

// BG_TakePlayerWeapon, for thrown-out clip-only weapons (grenades). A stackable weapon's slot goes
// to the first other weapon held in no slot: the original tests the taken weapon's own stackable
// flag and slot kind in that loop instead of the candidate's (docs/quirks.md), so any kind qualifies.
static void take_weapon(playerstate_t *ps, int w)
{
	if (!has_weapon(ps, w))
		return;
	const weapon_info_t *wi = &bg_weapons[w];
	int slot = BG_WeaponInSlot(ps, w, 1), refill = 0;
	if (slot && wi->slot_stackable)
		for (int i = 1; i <= bg_num_weapons && !refill; i++)
			if (has_weapon(ps, i) && !BG_WeaponInSlot(ps, i, 1))
				refill = i;
	if (slot)
		ps->weaponslots[slot] = refill;
	ps->weapons[w >> 5] &= ~(1u << (w & 31));
	for (int a = wi->alt_weapon_index; a && has_weapon(ps, a); a = bg_weapons[a].alt_weapon_index)
		ps->weapons[a >> 5] &= ~(1u << (a & 31));
}

static void begin_weapon_change(int old, int new)
{
	playerstate_t *ps = pm->ps;
	if (new < 0 || new > bg_num_weapons || (new && !has_weapon(ps, new)) || ps->weapon_state == WEAPON_DROPPING)
		return;
	ps->weapon_delay = 0;
	if (!old || !has_weapon(ps, old) || ps->grenade_time_left > 0) {
		ps->weapon_time = 0;
		ps->weapon_state = WEAPON_DROPPING;
		ps->grenade_time_left = 0;
		set_prone_move_override();
		return;
	}
	const weapon_info_t *w = &bg_weapons[old];
	int alt = new && new == w->alt_weapon_index;
	int putaway = !w->clip_only || ps->ammoclip[w->clip_index] != 0;
	ps->grenade_time_left = 0;
	if (alt) {
		add_event(EV_WEAPON_ALT, 0);
		start_weapon_anim(WEAP_ALTSWITCHFROM);
	} else {
		if (putaway) {
			add_event(EV_PUTAWAY_WEAPON, 0);
			start_weapon_anim(WEAP_DROP);
		}
		anim_event(ANIM_ET_DROPWEAPON, 0);
	}
	ps->weapon_state = WEAPON_DROPPING;
	set_prone_move_override();
	ps->weapon_time = alt ? w->alt_drop_time : w->drop_time;
	if (alt) { // the alt weapon takes the old one's slot
		int slot = BG_WeaponInSlot(ps, old, 1);
		if (slot)
			BG_SetWeaponForSlot(ps, slot, new);
	}
}

static int finish_weapon_change(void)
{
	playerstate_t *ps = pm->ps;
	if (ps->weapon_state != WEAPON_DROPPING)
		return 0;
	int new = pm->cmd.weapon;
	if (ps->pm_flags & PMF_LADDER || !has_weapon(ps, new) || new > bg_num_weapons)
		new = 0;
	if (!has_weapon(ps, new))
		new = 0;
	int old = ps->weapon;
	ps->weapon = new;
	pml.weapon = &bg_weapons[ps->weapon];
	if (old == new) {
		ps->weapon_state = WEAPON_READY;
		start_weapon_anim(WEAP_IDLE);
		return 1;
	}
	ps->weapon_state = WEAPON_RAISING;
	set_prone_move_override();
	if (!old) {
		ps->weapon_time = bg_weapons[new].raise_time;
		ps->aim_spread_scale = 255.0f;
		start_weapon_anim(WEAP_RAISE);
		return 1;
	}
	int alt = new && new == bg_weapons[old].alt_weapon_index;
	if (alt)
		ps->weapon_time = bg_weapons[new].alt_raise_time;
	else {
		add_event(EV_RAISE_WEAPON, 0);
		ps->weapon_time = bg_weapons[new].raise_time;
	}
	anim_condition(ANIM_COND_WEAPONS, new);
	anim_condition(ANIM_COND_WEAPONCLASS, bg_weapons[new].weapon_class);
	if (alt) {
		if (ps->aim_spread_scale < 128.0f)
			ps->aim_spread_scale = 128.0f;
		start_weapon_anim(WEAP_ALTSWITCHTO);
		return 1;
	}
	anim_event(ANIM_ET_RAISEWEAPON, 0);
	ps->aim_spread_scale = 255.0f;
	start_weapon_anim(WEAP_RAISE);
	return 1;
}

static int finish_weapon_raise(void)
{
	if (pm->ps->weapon_state != WEAPON_RAISING)
		return 0;
	pm->ps->weapon_state = WEAPON_READY;
	start_weapon_anim(WEAP_IDLE);
	return 1;
}

static int allow_reload(void)
{
	playerstate_t *ps = pm->ps;
	const weapon_info_t *w = &bg_weapons[ps->weapon];
	if (!ps->ammo[w->ammo_index])
		return 0;
	int in_clip = ps->ammoclip[w->clip_index], size = bg_ammo_clip_sizes[w->clip_index];
	if (in_clip >= size)
		return 0;
	if (!pml.weapon->no_partial_reload)
		return 1;
	if (pml.weapon->reload_ammo_add && pml.weapon->reload_ammo_add < size)
		return size - in_clip >= pml.weapon->reload_ammo_add;
	return !in_clip;
}

// one reload step's ammo from the reserve into the clip
static int reload_clip_ammo(void)
{
	playerstate_t *ps = pm->ps;
	if (reload_start_state(ps->weapon_state) && !pml.weapon->reload_start_add)
		return 0;
	const weapon_info_t *w = &bg_weapons[ps->weapon];
	int reserve = ps->ammo[w->ammo_index];
	int add = bg_ammo_clip_sizes[w->clip_index] - ps->ammoclip[w->clip_index];
	if (add > reserve)
		add = reserve;
	int cap = reload_start_state(ps->weapon_state) ? pml.weapon->reload_start_add : pml.weapon->reload_ammo_add;
	if (cap && cap < bg_ammo_clip_sizes[w->clip_index] && add > cap)
		add = cap;
	if (add) {
		ps->ammo[w->ammo_index] = reserve - add;
		ps->ammoclip[w->clip_index] += add;
	}
	return add;
}

static void reload_delayed_action(void)
{
	playerstate_t *ps = pm->ps;
	if (pml.weapon->bolt_action && rechamber(ps, ps->weapon)) {
		clear_rechamber(ps, ps->weapon);
		add_event(EV_EJECT_BRASS, 0);
		if (reload_start_state(ps->weapon_state) && !pml.weapon->reload_start_add_time)
			return;
		if (ps->weapon_time) {
			int delay = reload_delay_time(ps), cap = pml.weapon->rechamber_bolt_time;
			if (cap >= delay)
				cap = 1;
			delay -= cap;
			if (delay >= 1) {
				ps->weapon_delay = delay;
				return;
			}
		}
	}
	reload_clip_ammo();
}

static void end_reload(void)
{
	playerstate_t *ps = pm->ps;
	if (pml.weapon->reload_end_time) {
		ps->weapon_state = WEAPON_RELOAD_END;
		start_weapon_anim(WEAP_RELOAD_END);
		ps->weapon_time = pml.weapon->reload_end_time;
		add_event(EV_RELOAD_END, 0);
	} else {
		ps->weapon_state = WEAPON_READY;
		start_weapon_anim(WEAP_IDLE);
	}
}

static int finish_reload(int delay_expired)
{
	playerstate_t *ps = pm->ps;
	if (reload_start_state(ps->weapon_state)) {
		if (delay_expired)
			reload_delayed_action();
		if (ps->weapon_time)
			return 1;
		if ((ps->weapon_state != WEAPON_RELOAD_START_INTERUPT || !clip_of(ps)) && allow_reload()) {
			set_reloading_state();
			return 1;
		}
		clear_rechamber(ps, ps->weapon);
		end_reload();
		return ps->weapon_state == WEAPON_RELOAD_END;
	}
	if (ps->weapon_state == WEAPON_RELOAD_END) {
		ps->weapon_state = WEAPON_READY;
		start_weapon_anim(WEAP_IDLE);
		return 0;
	}
	if (ps->weapon_state != WEAPON_RELOADING && ps->weapon_state != WEAPON_RELOADING_INTERUPT)
		return 0;
	if (delay_expired) {
		reload_delayed_action();
		if (ps->weapon_time)
			return 1;
	} else if (ps->weapon_time)
		return 0;
	clear_rechamber(ps, ps->weapon);
	if (pml.weapon->segmented_reload) {
		if (ps->weapon_state != WEAPON_RELOADING_INTERUPT && allow_reload()) {
			set_reloading_state();
			return 1;
		}
		if (pml.weapon->reload_end_time) {
			end_reload();
			return 1;
		}
	}
	ps->weapon_state = WEAPON_READY;
	start_weapon_anim(WEAP_IDLE);
	return delay_expired;
}

static void check_for_reload(void)
{
	playerstate_t *ps = pm->ps;
	if (pml.weapon->segmented_reload && (ps->weapon_state == WEAPON_RELOAD_START || ps->weapon_state == WEAPON_RELOADING) &&
	    pm->cmd.buttons & BUTTON_ATTACK && !(pm->oldcmd.buttons & BUTTON_ATTACK)) // fire cuts a shell reload short
		ps->weapon_state = ps->weapon_state == WEAPON_RELOAD_START ? WEAPON_RELOAD_START_INTERUPT
									    : WEAPON_RELOADING_INTERUPT;
	int ws = ps->weapon_state;
	if (ws == WEAPON_RAISING || ws == WEAPON_DROPPING || reload_state(ws) || ws == WEAPON_MELEE_INIT ||
	    ws == WEAPON_MELEE_FIRE)
		return;
	const weapon_info_t *w = &bg_weapons[ps->weapon];
	int want = pm->cmd.wbuttons & WBUTTON_RELOAD && allow_reload();
	if ((!ps->ammoclip[w->clip_index] && ps->ammo[w->ammo_index] && ws != WEAPON_FIRING &&
	     (!(ps->pm_flags & PMF_PRONE) || (!pm->cmd.forward && !pm->cmd.right))) ||
	    want)
		begin_reload();
}

// 1 on the frame the weapon delay runs out
static int weapon_time_adjust(void)
{
	playerstate_t *ps = pm->ps;
	if (ps->weapon_time) {
		ps->weapon_time -= pml.msec;
		if (ps->weapon_time <= 0) {
			if (pml.weapon->semi_auto && pm->cmd.buttons & BUTTON_ATTACK && ps->weapon == pm->cmd.weapon &&
			    clip_of(ps)) { // semi-auto: held fire waits for the release
				ps->weapon_time = 1;
				if (ps->weapon_state == WEAPON_RECHAMBERING)
					finish_rechamber();
				else if (ps->weapon_state == WEAPON_FIRING || ps->weapon_state == WEAPON_MELEE_INIT ||
					 ps->weapon_state == WEAPON_MELEE_FIRE) {
					continue_weapon_anim(WEAP_IDLE);
					ps->weapon_state = WEAPON_READY;
				}
			} else
				ps->weapon_time = 0;
		}
	}
	if (!ps->weapon_delay)
		return 0;
	ps->weapon_delay -= pml.msec;
	if (ps->weapon_delay > 0)
		return 0;
	ps->weapon_delay = 0;
	return 1;
}

static void check_for_change_weapon(void)
{
	playerstate_t *ps = pm->ps;
	if (ps->weapon_time) {
		int ws = ps->weapon_state;
		if (ws == WEAPON_FIRING || ws == WEAPON_MELEE_INIT || ws == WEAPON_MELEE_FIRE)
			return;
		if (!reload_state(ws) && ws != WEAPON_RECHAMBERING && ps->weapon_delay)
			return;
	}
	int w = ps->weapon;
	if (ps->pm_flags & PMF_LADDER) { // no weapon on ladders
		if (w)
			begin_weapon_change(w, 0);
		return;
	}
	int req = (uint8_t)pm->cmd.weapon;
	if (w != req && (!(ps->pm_flags & PMF_IGNORE_INPUT) || !w) && (!req || has_weapon(ps, req))) {
		begin_weapon_change(w, req);
		return;
	}
	if (w && !has_weapon(ps, w))
		begin_weapon_change(w, 0);
}

static int finish_firing(int delay_expired)
{
	if (pm->cmd.buttons & BUTTON_ATTACK || delay_expired)
		return 0;
	if (pm->ps->weapon_state == WEAPON_FIRING)
		continue_weapon_anim(WEAP_IDLE);
	pm->ps->weapon_state = WEAPON_READY;
	return 1;
}

static void start_firing(int delay_expired)
{
	playerstate_t *ps = pm->ps;
	const weapon_info_t *w = pml.weapon;
	if (w->weapon_type == WEAPTYPE_GRENADE) {
		if (!delay_expired) { // pull the pin, cook while held
			if (clip_of(ps)) {
				ps->grenade_time_left = w->fuse_time;
				start_weapon_anim(WEAP_GRENADE_PULLBACK);
				add_event(EV_PULLBACK_WEAPON, 0);
			}
			ps->weapon_delay = w->hold_fire_time;
			ps->weapon_time = 0;
		}
	} else {
		ps->weapon_delay = w->fire_delay;
		ps->weapon_time = w->fire_time;
		if (w->ads_fire)
			ps->weapon_delay = (int)((1.0f - ps->weapon_pos_frac) * (1.0f / w->ads_trans_in_rate));
		anim_event(ANIM_ET_FIREWEAPON, 1);
		if (w->bolt_action)
			ps->weapon_rechamber[ps->weapon >> 5] |= 1u << (ps->weapon & 31);
	}
	ps->weapon_state = WEAPON_FIRING;
	set_prone_move_override();
}

// 0: no shot (a reload began, or the dry click)
static int check_firing_ammo(void)
{
	playerstate_t *ps = pm->ps;
	const weapon_info_t *w = &bg_weapons[ps->weapon];
	if (ps->ammoclip[w->clip_index] >= 1)
		return 1;
	if (ps->ammo[w->ammo_index] >= 1) {
		begin_reload();
		return 0;
	}
	if (pml.weapon->weapon_type != WEAPTYPE_GRENADE)
		add_event(EV_NOAMMO, 0);
	continue_weapon_anim(WEAP_IDLE);
	ps->weapon_time += 500;
	return 0;
}

static void fire_weapon(int delay_expired)
{
	playerstate_t *ps = pm->ps;
	start_firing(delay_expired);
	if (!check_firing_ammo() || ps->weapon_delay)
		return;
	int ci = bg_weapons[ps->weapon].clip_index;
	if (ps->ammoclip[ci] != -1 && !(ps->eflags & EF_MOUNTED))
		ps->ammoclip[ci]--;
	if (pml.weapon->weapon_type == WEAPTYPE_GRENADE)
		ps->weapon_time = pml.weapon->fire_time;
	if (ps->weapon_pos_frac <= 0.75f)
		start_weapon_anim(clip_of(ps) ? WEAP_ATTACK : WEAP_ATTACK_LASTSHOT);
	else
		start_weapon_anim(clip_of(ps) ? WEAP_ADS_ATTACK : WEAP_ADS_ATTACK_LASTSHOT);
	add_event(clip_of(ps) ? EV_FIRE_WEAPON : EV_FIRE_WEAPON_LASTSHOT, 0);
	if (ps->weapon_pos_frac != 1.0f) { // hip fire spreads
		ps->aim_spread_scale = pml.weapon->hip_spread_fire_add * 255.0f + ps->aim_spread_scale;
		if (ps->aim_spread_scale > 255.0f)
			ps->aim_spread_scale = 255.0f;
	}
	const weapon_info_t *w = &bg_weapons[ps->weapon];
	if (w->clip_only && !ps->ammoclip[w->clip_index] && !ps->ammo[w->ammo_index]) { // last grenade gone
		take_weapon(ps, ps->weapon);
		add_event(EV_NOAMMO, 0);
	}
}

static void fire_melee(void)
{
	playerstate_t *ps = pm->ps;
	int t = pml.weapon->melee_time - pml.weapon->melee_delay;
	if (ps->weapon_time < t)
		ps->weapon_time = t;
	add_event(EV_FIRE_MELEE, 0);
	ps->weapon_state = WEAPON_MELEE_FIRE;
	set_prone_move_override();
}

static int finish_melee(void)
{
	if (pm->ps->weapon_state == WEAPON_MELEE_INIT) {
		fire_melee();
		return 1;
	}
	if (pm->ps->weapon_state == WEAPON_MELEE_FIRE) {
		continue_weapon_anim(WEAP_IDLE);
		pm->ps->weapon_state = WEAPON_READY;
		return 1;
	}
	return 0;
}

static void check_for_melee(int delay_expired)
{
	playerstate_t *ps = pm->ps;
	if (!pml.weapon->melee_damage || delay_expired)
		return;
	if (ps->weapon_delay && !reload_state(ps->weapon_state))
		return;
	if (!(pm->cmd.buttons & BUTTON_MELEE)) {
		ps->pm_flags &= ~PMF_MELEE_LATCH;
		return;
	}
	if (ps->pm_flags & PMF_MELEE_LATCH) // one swing per press
		return;
	ps->pm_flags |= PMF_MELEE_LATCH;
	int ws = ps->weapon_state;
	if (ws == WEAPON_RAISING || ws == WEAPON_DROPPING || ws == WEAPON_MELEE_INIT || ws == WEAPON_MELEE_FIRE)
		return;
	anim_event(ANIM_ET_MELEEATTACK, 1);
	start_weapon_anim(WEAP_MELEE_ATTACK);
	add_event(EV_MELEE_SWIPE, 0);
	if (pml.weapon->melee_delay) {
		ps->weapon_time = pml.weapon->melee_time;
		ps->weapon_delay = pml.weapon->melee_delay;
		ps->weapon_state = WEAPON_MELEE_INIT;
		set_prone_move_override();
	} else
		fire_melee();
}

static void pm_weapon(void)
{
	playerstate_t *ps = pm->ps;
	if (ps->pm_flags & PMF_RESPAWNED)
		return;
	if (ps->pm_type >= PM_DEAD) {
		ps->weapon = 0;
		return;
	}
	if (ps->eflags & EF_MOUNTED)
		return;
	update_ads_lerp();
	if (pml.weapon->weapon_type == WEAPTYPE_GRENADE && ps->grenade_time_left > 0) { // a cooking grenade
		if (pml.weapon->cook_off_hold)
			ps->grenade_time_left -= pml.msec;
		if (ps->grenade_time_left <= 50) { // blows up in hand
			ps->grenade_time_left = 50;
			add_event(EV_FIRE_WEAPON, 0);
			ps->weapon_time = 1600;
			return;
		}
		if (pm->cmd.buttons & BUTTON_ATTACK && ps->weapon_delay - pml.msec <= 0)
			ps->weapon_delay = pml.msec + 1;
		if (!(pm->cmd.buttons & BUTTON_ATTACK) && ps->weapon_delay - pml.msec < 1) // the throw
			anim_event(ANIM_ET_FIREWEAPON, 1);
	}
	int delay_expired = weapon_time_adjust();
	check_for_change_weapon();
	check_for_reload();
	check_for_melee(delay_expired);
	if (check_rechamber(delay_expired))
		return;
	if ((ps->pm_flags & PMF_PRONE && (pm->cmd.forward || pm->cmd.right)) || ps->weapon_state == WEAPON_MELEE_INIT ||
	    ps->weapon_state == WEAPON_MELEE_FIRE)
		ps->aim_spread_scale = 255.0f;
	if (!delay_expired && (ps->weapon_time || ps->weapon_delay))
		return;
	if (finish_reload(delay_expired) || finish_melee() || finish_weapon_change() || finish_weapon_raise() ||
	    !ps->weapon || finish_firing(delay_expired))
		return;
	fire_weapon(delay_expired);
}

/*
==============================================================================
entry points
==============================================================================
*/

// PM_FoliageSounds 0x2000ac10: moving through foliage (contents 2) rustles, more often the faster
// (the interval from the slow one at minspeed to the fast one at maxspeed); slower than minspeed
// the timer resets after resetinterval. The fraction and interval on the x87 stack (double),
// truncated (_ftol); the box 3/4 of the player's, its top 0.9 of it.
static void foliage_sounds(void)
{
	playerstate_t *ps = pm->ps;
	if ((double)bg.foliagesnd_minspeed > pm->xyspeed) {
		if (bg.foliagesnd_resetinterval + ps->foliage_sound_time < pm->cmd.server_time)
			ps->foliage_sound_time = 0;
		return;
	}
	double frac = ((double)pm->xyspeed - bg.foliagesnd_minspeed) / (double)(bg.foliagesnd_maxspeed - bg.foliagesnd_minspeed);
	if (frac > 1.0f)
		frac = 1.0f;
	int interval = (int)((double)(bg.foliagesnd_fastinterval - bg.foliagesnd_slowinterval) * frac + bg.foliagesnd_slowinterval);
	if (interval + ps->foliage_sound_time >= pm->cmd.server_time)
		return;
	float mins[3], maxs[3];
	for (int i = 0; i < 3; i++)
		mins[i] = pm->mins[i] * 0.75f, maxs[i] = pm->maxs[i] * 0.75f;
	maxs[2] = pm->maxs[2] * 0.9f;
	trace_t tr;
	pm->trace(&tr, ps->origin, mins, maxs, ps->origin, ps->client_num, 2);
	if (tr.startsolid) {
		add_event(EV_FOLIAGE_SOUND, 0);
		ps->foliage_sound_time = pm->cmd.server_time;
	}
}

void PmoveSingle(pmove_t *pmove)
{
	pm = pmove;
	playerstate_t *ps = pm->ps;
	if (pm->anim)
		pm->anim->ps_conditions(ps, pm->cmd.buttons);
	pm->watertype = pm->waterlevel = 0;

	if (ps->pm_flags & PMF_IGNORE_INPUT) {
		pm->cmd.buttons = 0;
		pm->cmd.wbuttons &= WBUTTON_CROUCH | WBUTTON_PRONE | WBUTTON_NOSTANCEEVENT;
		pm->cmd.forward = pm->cmd.right = pm->cmd.up = 0;
	}
	ps->pm_flags &= ~PMF_PRONE_BLOCKED;
	if (ps->pm_type >= PM_DEAD)
		pm->tracemask &= ~CONTENTS_BODY; // corpses fly through bodies
	if (ps->pm_flags & PMF_PRONE) {
		// pushing harder on the stick than last frame breaks out of what the weapon was doing
		if ((pm->cmd.forward != pm->oldcmd.forward && abs(pm->oldcmd.forward) < abs(pm->cmd.forward)) ||
		    (pm->cmd.right != pm->oldcmd.right && abs(pm->oldcmd.right) < abs(pm->cmd.right))) {
			if (interrupt_weapon_with_prone_move()) {
				ps->pm_flags &= ~PMF_PRONE_MOVEOVERRIDE;
				ps->pm_flags &= ~PMF_ADS;
			}
		} else if (!(ps->pm_flags & PMF_ADS) && (ps->weapon_state <= 2 || ps->weapon_state == 5))
			ps->pm_flags &= ~PMF_PRONE_MOVEOVERRIDE;
	} else
		ps->pm_flags &= ~PMF_PRONE_MOVEOVERRIDE;
	if (ps->pm_flags & PMF_ADS && ps->pm_flags & PMF_PRONE)
		pm->cmd.forward = pm->cmd.right = 0;
	if (pm->cmd.buttons & BUTTON_TALK)
		ps->eflags |= EF_TALK;
	else
		ps->eflags &= ~EF_TALK;
	ps->eflags &= ~EF_FIRING;
	if (ps->pm_type != PM_INTERMISSION && !(ps->pm_flags & PMF_RESPAWNED) && (ps->weapon_state == 0 || ps->weapon_state == 3) &&
	    ps->weapon < BG_MAX_WEAPONS && ps->ammoclip[bg_weapons[ps->weapon].clip_index] &&
	    pm->cmd.buttons & BUTTON_ATTACK && !(pm->cmd.buttons & BUTTON_TALK))
		ps->eflags |= EF_FIRING;
	if (ps->pm_type < PM_DEAD && !(pm->cmd.buttons & BUTTON_ATTACK))
		ps->pm_flags &= ~PMF_RESPAWNED;
	if (pm->cmd.buttons & BUTTON_TALK) { // talking: no input at all
		pm->cmd.buttons = BUTTON_TALK;
		pm->cmd.wbuttons &= WBUTTON_CROUCH | WBUTTON_PRONE | WBUTTON_NOSTANCEEVENT;
		pm->cmd.forward = pm->cmd.right = pm->cmd.up = 0;
	}

	memset(&pml, 0, sizeof pml);
	pml.msec = pm->cmd.server_time - ps->command_time;
	pml.msec = pml.msec < 1 ? 1 : pml.msec > 200 ? 200 : pml.msec;
	ps->command_time = pm->cmd.server_time;
	copy(ps->origin, pml.previous_origin);
	copy(ps->velocity, pml.previous_velocity);
	pml.frametime = pml.msec * 0.001f;
	pml.weapon = &bg_weapons[ps->weapon < BG_MAX_WEAPONS ? ps->weapon : 0];
	adjust_aim_spread();

	update_view_angles(ps, &pm->cmd);
	BG_AngleVectors(ps->viewangles, pml.forward, pml.right, pml.up);
	if (pm->cmd.up < 10)
		ps->pm_flags &= ~PMF_JUMP_HELD;
	if (pm->cmd.forward < 0)
		ps->pm_flags |= PMF_BACKWARDS_RUN;
	else if (pm->cmd.forward > 0 || pm->cmd.right)
		ps->pm_flags &= ~PMF_BACKWARDS_RUN;
	if (ps->pm_type >= PM_DEAD)
		pm->cmd.forward = pm->cmd.right = pm->cmd.up = 0;
	if (ps->pm_flags & PMF_PRONE && ps->pm_flags & PMF_PRONE_MOVEOVERRIDE)
		pm->cmd.forward = pm->cmd.right = 0;

	switch (ps->pm_type) {
	case PM_SPECTATOR:
		update_ads_flag();
		update_walking_flag();
		check_duck();
		fly_move();
		drop_timers();
		return;
	case PM_NOCLIP:
	case PM_UFO:
		update_ads_flag();
		update_walking_flag();
		noclip_move(ps->pm_type == PM_UFO);
		drop_timers();
		return;
	case PM_NORMAL_LINKED:
	case PM_DEAD_LINKED: // a mover owns the origin
		ps->pm_flags &= ~PMF_LADDER;
		ps->ground_entity_num = ENTITYNUM_NONE;
		pml.ground_plane = pml.walking = 0;
		update_ads_flag();
		update_walking_flag();
		check_duck();
		drop_timers();
		footsteps();
		pm_weapon();
		return;
	case PM_INTERMISSION:
		return;
	}
	if (ps->eflags & EF_TURRET) { // a mounted gun holds us in place
		ps->ground_entity_num = ENTITYNUM_NONE;
		pml.ground_plane = pml.walking = 0;
		update_ads_flag();
		update_walking_flag();
		check_duck();
		drop_timers();
		footsteps();
		return;
	}

	set_water_level();
	pml.previous_waterlevel = pm->waterlevel;
	check_duck();
	ground_trace();
	update_ads_flag();
	update_walking_flag();
	update_prone_pitch();
	if (ps->pm_type == PM_DEAD)
		dead_move();
	check_ladder_move();
	drop_timers();
	if (ps->pm_flags & PMF_LADDER)
		ladder_move();
	else if (pml.walking)
		walk_move();
	else
		air_move();
	ground_trace();
	set_water_level();
	pm_weapon();
	footsteps();
	foliage_sounds();
	if (!pml.previous_waterlevel && pm->waterlevel)
		add_event(EV_WATER_TOUCH, 0);
	if (pml.previous_waterlevel && !pm->waterlevel)
		add_event(EV_WATER_LEAVE, 0);

	// a move much shorter than the velocity asked for: take the velocity of the real move
	float delta[3];
	for (int i = 0; i < 3; i++)
		delta[i] = ps->origin[i] - pml.previous_origin[i];
	if (DotProduct(ps->velocity, ps->velocity) * 0.25f > DotProduct(delta, delta) / (pml.frametime * pml.frametime))
		for (int i = 0; i < 3; i++)
			ps->velocity[i] = 1.0f / pml.frametime * delta[i];
	for (int i = 0; i < 3; i++) // SnapVector: nearest integer
		ps->velocity[i] = (float)(int)lrintf(ps->velocity[i]);
}

void Pmove(pmove_t *pmove)
{
	read_bg_cvars();
	int final = pmove->cmd.server_time;
	if (final < pmove->ps->command_time)
		return;
	if (final > pmove->ps->command_time + 1000)
		pmove->ps->command_time = final - 1000;
	pmove->numtouch = 0;
	// chop long moves up, to stay framerate independent
	while (pmove->ps->command_time != final) {
		int msec = final - pmove->ps->command_time;
		if (!pmove->pmove_fixed) {
			if (msec > 66)
				msec = 66;
		} else if (msec > pmove->pmove_msec)
			msec = pmove->pmove_msec;
		pmove->cmd.server_time = pmove->ps->command_time + msec;
		PmoveSingle(pmove);
		if (pmove->ps->pm_flags & PMF_JUMP_HELD)
			pmove->cmd.up = 20;
	}
}

// AddLeanToPosition: org moved along the right of (0, yaw, lean * roll) by lean * dist, the lean
// eased as (2 - |leanf|) * leanf (the view: 16, 20; the server's snapshot eye the same)
void BG_AddLeanToPosition(float org[3], float yaw, float leanf, float roll, float dist)
{
	if (leanf == 0)
		return;
	float lean = (2 - fabsf(leanf)) * leanf, la[3] = {0, yaw, lean * roll}, right[3];
	BG_AngleVectors(la, NULL, right, NULL);
	for (int k = 0; k < 3; k++)
		org[k] += right[k] * lean * dist;
}
