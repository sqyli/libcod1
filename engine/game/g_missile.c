// libcod1 engine: grenades and rockets (g_missile_mp.c 0x200295d0..0x2002a980; names from the 1.1d
// Linux module). Grenades bounce (EF_BOUNCE) and spin, settle on the floor and blow up on their
// fuse; rockets explode on impact. The explosion is a broadcast event entity with splash damage.
#include "g_local.h"
#include "server.h"
#include <math.h>

#define EF_BOUNCE 0x2000000
#define EF_BOUNCE_HALF 0x1000000 // with EF_BOUNCE: the 0.75 / -0.3 bounce
#define EF_ROCKET 0x10000
#define EV_GRENADE_BOUNCE 177
#define EV_GRENADE_EXPLODE 178
#define EV_ROCKET_EXPLODE 179 // +1: no marks (a model part or an enemy was hit)
#define EV_FLAMEBARREL_BOUNCE 194
#define CONTENTS_WATER 0x20
#define SURF_TYPE_WATER 20
#define SURF_SKY 0x10

_Static_assert(EV_GRENADE_EXPLODE == EV_GRENADE_BOUNCE + 1 && EV_ROCKET_EXPLODE == 179, "missile events");

// the angle (degrees) to 1/65536 of a turn and back: AngleNormalize360 of a double
static float short_angle(double a) { return (float)((int)(a * (double)182.044449f) & 0xffff) * (360.0f / 65536); }

// the level time a trace's fraction of this frame's step happened at
static int hit_time(float fraction)
{
	float dt = (float)(level.time - level.previous_time);
	return level.previous_time + (int)((double)dt * fraction);
}

// ProjectPointOnPlane 0x20016830
static void ProjectPointOnPlane(float dst[3], const float p[3], const float n[3])
{
	float inv = (float)(1.0 / (float)(((double)n[0] * n[0] + (double)n[1] * n[1]) + (double)n[2] * n[2]));
	float d = (float)((((double)p[2] * n[2] + (double)p[1] * n[1]) + (double)p[0] * n[0]) * inv);
	for (int i = 0; i < 3; i++) {
		float nn = n[i] * inv;
		dst[i] = (float)(p[i] - (double)nn * d);
	}
}

// 0x20017060: the pitch along a plane facing yaw
static float plane_pitch(float yaw, const float normal[3])
{
	float a = yaw * DEG2RAD_F, f[3] = {(float)cos(a), (float)sin(a), 0}, p[3], angles[3];
	ProjectPointOnPlane(p, f, normal);
	G_VecToAngles(p, angles); // 0x20013fb0 is its pitch
	return angles[0];
}

// G_MissileLandAngles 0x200295d0: the spin at the hit; on a floor the pitch eases onto the
// surface (a spin's rate damped and turned back when it's far off); a wall only changes the rate.
// force (resting): no rate changes, the surface's pitch at once.
static void G_MissileLandAngles(gentity_t *ent, const trace_t *tr, float angles[3], int force)
{
	int t = hit_time(tr->fraction);
	BG_EvaluateTrajectory(&ent->s.apos, t, angles);
	float *rate = ent->s.apos.delta;
	if (tr->normal[2] <= 0.1f) {
		if (!force)
			rate[0] = short_angle((float)((float)((G_Rand() & 127) - 63) + rate[0]));
		return;
	}
	float land = plane_pitch(angles[1], tr->normal);
	float d = G_AngleDelta(land, angles[0]), ad = fabsf(d);
	if (!force) {
		VectorCopy(angles, ent->s.apos.base);
		ent->s.apos.time = t;
		float r = (float)G_Rand();
		double k = ((double)r / 32768.0f * 0.3f + 0.85f) * rate[0];
		rate[0] = (float)(ad >= 80 ? k : k * -1.0f);
	}
	float norm = G_AngleNormalize180(angles[0]);
	angles[0] = norm;
	if (!force && ad >= 45) {
		angles[0] = G_AngleNormalize360(ad >= 80 ? norm : (float)((double)d * 0.25f + norm));
		return;
	}
	angles[0] = fabs(norm) > 90.0 ? (float)((int)((double)land * 182.044449f + 32768.0f) & 0xffff) * (360.0f / 65536)
				       : G_AngleNormalize360(land);
}

// G_BounceMissile 0x20029820: reflected at the hit, damped (half; 0.75 and -0.3 with
// EF_BOUNCE_HALF; an eighth in water or off a body), at rest on a floor below 20 units/s; else
// pushed off the surface (never up). 1: a loud bounce (the speed changed by more than 100).
static int G_BounceMissile(gentity_t *ent, const trace_t *tr)
{
	int in_water = SV_PointContents(ent->r.current_origin, -1, CONTENTS_WATER);
	float vel[3];
	BG_EvaluateTrajectoryDelta(&ent->s.pos, hit_time(tr->fraction), vel);
	const float *n = tr->normal;
	double dot = ((double)vel[0] * n[0] + (double)vel[2] * n[2]) + (double)vel[1] * n[1];
	float dotf = (float)dot;
	float *d = ent->s.pos.delta;
	for (int i = 0; i < 3; i++)
		d[i] = (float)(dot * -2.0f * n[i] + vel[i]);
	if (n[2] > 0.7)
		ent->s.ground_entity_num = tr->entity_num;
	if (ent->s.eflags & EF_BOUNCE) {
		if (!in_water && !(tr->contents & CONTENTS_BODY)) {
			if (ent->s.eflags & EF_BOUNCE_HALF) {
				for (int i = 0; i < 3; i++)
					d[i] = (float)((double)dotf * n[i] + d[i]);
				double dx = (double)d[0] * 0.75f, dy = (double)d[1] * 0.75f;
				float dz = d[2] * 0.75f;
				double dot2 = (double)dotf * -0.3f;
				float dot2f = (float)dot2;
				d[0] = (float)(dot2 * n[0] + dx);
				d[1] = (float)((double)dot2f * n[1] + dy);
				d[2] = (float)((double)dot2f * n[2] + dz);
			} else
				for (int i = 0; i < 3; i++)
					d[i] = d[i] * 0.5f;
		} else
			for (int i = 0; i < 3; i++)
				d[i] = d[i] * 0.125f;
		if (n[2] > 0.7 && sqrt(((double)d[2] * d[2] + (double)d[1] * d[1]) + (double)d[0] * d[0]) < 20.0f) {
			float angles[3];
			G_SetOrigin(ent, ent->r.current_origin);
			G_MissileLandAngles(ent, tr, angles, 1);
			G_SetAngle(ent, angles);
			return 0;
		}
	}
	float off[3] = {(float)(n[0] * 0.1f), n[1] * 0.1f, n[2] * 0.1f};
	if (off[2] > 0)
		off[2] = 0;
	float *o = ent->r.current_origin;
	o[0] = (float)((double)n[0] * 0.1f + o[0]);
	o[1] = off[1] + o[1];
	o[2] = off[2] + o[2];
	VectorCopy(o, ent->s.pos.base);
	ent->s.pos.time = level.time;
	float angles[3];
	G_MissileLandAngles(ent, tr, angles, 0);
	VectorCopy(angles, ent->s.apos.base);
	ent->s.apos.time = level.time;
	if (in_water)
		return 0;
	double cx = (double)d[0] - vel[0], cy = (double)d[1] - vel[1], cz = (double)d[2] - vel[2];
	return sqrt((cz * cz + cy * cy) + cx * cx) > 100.0f;
}

// SnapVectorTowards 0x2003c940: whole units, rounded toward to
static void SnapVectorTowards(float v[3], const float to[3])
{
	for (int i = 0; i < 3; i++)
		v[i] = to[i] > v[i] ? (float)ceil(v[i]) : (float)floor(v[i]);
}

// G_MissileImpact 0x20029b30: a bouncing grenade off what can't be hurt bounces (a sound when
// loud); a direct hit does the damage (no damage: it bounces); else it explodes there
static void G_MissileImpact(gentity_t *ent, trace_t *tr)
{
	gentity_t *other = &g_entities[tr->entity_num];
	int no_marks = 0;
	if (!other->takedamage) {
		if (ent->s.eflags & (EF_BOUNCE | EF_BOUNCE_HALF)) {
			if (!G_BounceMissile(ent, tr) || tr->startsolid || ent->classname == scr_const.WP)
				return;
			if (ent->classname == scr_const.flamebarrel)
				G_AddEvent(ent, EV_FLAMEBARREL_BOUNCE, 0);
			else
				G_AddEvent(ent, EV_GRENADE_BOUNCE, tr->surface_flags >> 20 & 0x1f);
			return;
		}
	} else {
		if (!ent->damage) {
			G_BounceMissile(ent, tr);
			return;
		}
		gentity_t *owner = &g_entities[ent->r.owner_num];
		if (other->takedamage && other != owner && other->client && owner->client &&
		    other->client->ps.ps.pm_type < PM_DEAD && !OnSameTeam(other, owner)) // 0x2003d020
			no_marks = 1;
		float v[3];
		BG_EvaluateTrajectoryDelta(&ent->s.pos, level.time, v);
		if (sqrt(((double)v[2] * v[2] + (double)v[1] * v[1]) + (double)v[0] * v[0]) == 0)
			v[2] = 1;
		G_Damage(other, ent, ent->r.owner_num == ENTITYNUM_NONE ? NULL : owner, v, ent->r.current_origin, ent->damage, 0,
			 ent->mod, 0);
	}
	if (ent->damage)
		G_CheckHitTriggerDamage(ent->r.owner_num == ENTITYNUM_NONE ? &g_entities[ENTITYNUM_WORLD]
									  : &g_entities[ent->r.owner_num],
					ent->r.current_origin, tr->endpos, ent->damage, ent->mod);
	if (!no_marks)
		no_marks = tr->part_name != 0;
	G_AddEvent(ent, EV_ROCKET_EXPLODE + no_marks, G_DirToByte(tr->normal) & 0xff);
	ent->s.surf_type = tr->surface_flags >> 20 & 0x1f;
	ent->free_after_event = 1;
	ent->s.etype = ET_GENERAL;
	SnapVectorTowards(tr->endpos, ent->s.pos.base);
	G_SetOrigin(ent, tr->endpos);
	if (ent->splash_damage)
		G_RadiusDamage(tr->endpos, ent, ent->parent, (float)ent->splash_damage, (float)ent->splash_min_damage,
			       (float)ent->splash_radius, other, ent->splash_mod);
	SV_LinkEntity((sv_gentity_t *)ent);
}

// explosive_indicator_think 0x20029e00 / 0x20029e40: an invisible entity for 500 ms at a blast
static void explosive_indicator_think(gentity_t *self)
{
	if ((float)level.time > self->delay)
		self->think = G_FreeEntity;
	self->nextthink = level.time + 100;
}

static void G_ExplosiveIndicator(const float origin[3])
{
	gentity_t *e = G_Spawn();
	VectorCopy(origin, e->r.current_origin);
	e->think = explosive_indicator_think;
	e->nextthink = level.time + 100;
	e->delay = (float)level.time + 500.0f;
}

// G_ExplodeMissile 0x20029e90: in place (whole units), the explosion event with the floor's
// direction 16 below and the surface (water when inside it), the splash damage
static void G_ExplodeMissile(gentity_t *ent)
{
	float o[3];
	BG_EvaluateTrajectory(&ent->s.pos, level.time, o);
	for (int i = 0; i < 3; i++)
		o[i] = (float)(int)o[i];
	ent->s.pos.type = TR_STATIONARY;
	ent->r.svflags |= SVF_BROADCAST;
	ent->s.eflags |= EF_NODRAW;
	ent->flags |= FL_NOCLIENT;
	VectorCopy(o, ent->s.pos.base);
	ent->s.pos.time = ent->s.pos.duration = 0;
	VectorClear(ent->s.pos.delta);
	VectorCopy(o, ent->r.current_origin);
	ent->s.etype = ET_GENERAL;
	if (ent->classname == scr_const.flamebarrel) {
		ent->free_after_event = 1;
		SV_LinkEntity((sv_gentity_t *)ent);
		return;
	}
	static const float zero[3];
	float down[3] = {o[0], o[1], o[2] - 16.0f};
	trace_t tr;
	SV_Trace(&tr, ent->r.current_origin, zero, zero, down, ent->s.number, 0x11, 0, 0, NULL, 0);
	G_AddEvent(ent, EV_GRENADE_EXPLODE, G_DirToByte(tr.normal) & 0xff);
	ent->s.surf_type = SV_PointContents(ent->r.current_origin, -1, CONTENTS_WATER) ? SURF_TYPE_WATER
										     : tr.surface_flags >> 20 & 0x1f;
	ent->free_after_event = 1;
	if (ent->splash_damage)
		G_RadiusDamage(ent->r.current_origin, ent, ent->parent, (float)ent->splash_damage, (float)ent->splash_min_damage,
			       (float)ent->splash_radius, ent, ent->splash_mod);
	SV_LinkEntity((sv_gentity_t *)ent);
	G_ExplosiveIndicator(ent->r.current_origin);
}

// G_RunMissile 0x2002a0a0: the step's locational trace from the owner's side (water stops a
// fast fall: a splash, then on through it), grenades through FL_NO_GRENADE_BOUNCE entities; a
// grenade on a floor (or in the air) snapped 1.5 onto it; grenade trigger_damage; sky frees it,
// else the impact; then the think (the fuse)
void G_RunMissile(gentity_t *ent)
{
	float old[3], origin[3], dir[3];
	VectorCopy(ent->r.current_origin, old);
	BG_EvaluateTrajectory(&ent->s.pos, level.time, origin);
	for (int i = 0; i < 3; i++)
		dir[i] = origin[i] - ent->r.current_origin[i];
	trace_t tr;
	if (!(G_VectorNormalize2(dir, dir) < 0.001f)) {
		int mask = ent->clipmask;
		if (fabs(ent->s.pos.delta[2]) > 30.0 && !SV_PointContents(ent->r.current_origin, -1, CONTENTS_WATER))
			mask |= CONTENTS_WATER;
		SV_Trace(&tr, ent->r.current_origin, NULL, NULL, origin, ent->r.owner_num, mask, 0, 1, g_flat_priority_map, 1);
		if ((tr.surface_flags & 0x1f00000) == SURF_TYPE_WATER << 20) {
			G_VectorNormalize2(ent->s.pos.delta, dir);
			if (dir[2] < 0)
				dir[2] = dir[2] * -1.0f;
			gentity_t *t = G_TempEntity(ent->r.current_origin, EV_BULLET_HIT_SMALL);
			t->s.event_parm = G_DirToByte(tr.normal) & 0xff;
			t->s.scale = G_DirToByte(dir) & 0xff;
			t->s.surf_type = tr.surface_flags >> 20 & 0x1f;
			t->s.other_entity_num = ent->s.number;
			SV_Trace(&tr, ent->r.current_origin, NULL, NULL, origin, ent->r.owner_num, ent->clipmask, 0, 1,
				 g_flat_priority_map, 1);
		}
		if (ent->mod == MOD_GRENADE && g_entities[tr.entity_num].flags & FL_NO_GRENADE_BOUNCE) {
			gentity_t *pass = &g_entities[tr.entity_num];
			int contents = pass->r.contents;
			pass->r.contents = 0;
			SV_Trace(&tr, ent->r.current_origin, NULL, NULL, origin, ent->r.owner_num, ent->clipmask, 0, 1,
				 g_flat_priority_map, 1);
			pass->r.contents = contents;
		}
		VectorCopy(tr.endpos, ent->r.current_origin);
		if (tr.startsolid)
			tr.fraction = 0;
		if (ent->s.eflags & (EF_BOUNCE | EF_BOUNCE_HALF) &&
		    (tr.fraction == 1 || (tr.fraction < 1 && tr.normal[2] > 0.7f))) {
			float e[3] = {tr.endpos[0], tr.endpos[1], tr.endpos[2]}, below[3] = {e[0], e[1], e[2] - 1.5f};
			SV_Trace(&tr, ent->r.current_origin, NULL, NULL, below, ent->r.owner_num, ent->clipmask, 0, 1,
				 g_flat_priority_map, 1);
			if (tr.fraction != 1) {
				double z = (double)tr.endpos[2] + 1.5f;
				ent->r.current_origin[0] = tr.endpos[0], ent->r.current_origin[1] = tr.endpos[1];
				ent->s.pos.base[2] = (float)((z - ent->r.current_origin[2]) + ent->s.pos.base[2]);
				ent->r.current_origin[2] = (float)z;
			}
		}
		SV_LinkEntity((sv_gentity_t *)ent);
		if (ent->mod == MOD_GRENADE)
			G_GrenadeTouchTriggerDamage(ent, old, ent->r.current_origin, ent->splash_damage, MOD_GRENADE);
		if (tr.fraction != 1) {
			if (tr.surface_flags & SURF_SKY) {
				G_FreeEntity(ent);
				return;
			}
			G_MissileImpact(ent, &tr);
			if (ent->s.etype != ET_MISSILE)
				return;
		} else if (sqrt(((double)ent->s.pos.delta[0] * ent->s.pos.delta[0] +
				 (double)ent->s.pos.delta[1] * ent->s.pos.delta[1]) +
				(double)ent->s.pos.delta[2] * ent->s.pos.delta[2]) != 0)
			ent->s.ground_entity_num = ENTITYNUM_NONE;
	}
	if (ent->nextthink > 0 && ent->nextthink <= level.time) {
		ent->nextthink = 0;
		if (!ent->think)
			G_Error("NULL ent->think");
		ent->think(ent);
	}
}

static void missile_damage_from(gentity_t *e, const weapon_info_t *w, int mod)
{
	e->damage = w->damage;
	e->splash_damage = w->explosion_inner_damage;
	e->splash_min_damage = w->explosion_outer_damage;
	e->splash_radius = w->explosion_radius;
	e->mod = mod;
	e->splash_mod = mod + 1;
	e->clipmask = 0x2802091;
}

// fire_grenade 0x2002a500: the cooked fuse (else 2.5 s), thrown along dir (whole units), spinning
// end over end at 720 +-45 and rolling at 360 +-45 degrees a second (the script generator)
gentity_t *fire_grenade(gentity_t *self, const float start[3], const float dir[3], int weapon)
{
	gentity_t *e = G_Spawn();
	int cooked = self->client ? self->client->ps.ps.grenade_time_left : 0;
	e->nextthink = level.time + (cooked ? cooked : 2500);
	if (self->client)
		self->client->ps.ps.grenade_time_left = 0;
	e->s.weapon = weapon;
	e->think = G_ExplodeMissile;
	e->s.etype = ET_MISSILE;
	e->r.svflags = 0x88;
	e->r.owner_num = self->s.number;
	e->parent = self;
	Scr_SetString(&e->classname, scr_const.grenade);
	missile_damage_from(e, &bg_weapons[weapon], MOD_GRENADE);
	e->s.eflags = EF_BOUNCE | EF_BOUNCE_HALF;
	e->s.pos.type = TR_GRAVITY;
	e->s.pos.time = level.time;
	VectorCopy(start, e->s.pos.base);
	for (int i = 0; i < 3; i++)
		e->s.pos.delta[i] = (float)(int)dir[i];
	e->s.apos.type = TR_LINEAR;
	e->s.apos.time = level.time;
	G_VecToAngles(dir, e->s.apos.base);
	e->s.apos.base[0] = short_angle((double)e->s.apos.base[0] - 120.0f);
	float r = (float)(((double)scr_rand() * 90.0f) / 32768.0f - 45.0f);
	e->s.apos.delta[0] = r + 720.0f;
	e->s.apos.delta[1] = 0;
	r = (float)(((double)scr_rand() * 90.0f) / 32768.0f - 45.0f);
	e->s.apos.delta[2] = r + 360.0f;
	VectorCopy(start, e->r.current_origin);
	VectorCopy(e->s.apos.base, e->r.current_angles);
	return e;
}

// fire_rocket 0x2002a7a0: projectileSpeed along dir (normalized in place, whole units), facing it
gentity_t *fire_rocket(gentity_t *self, const float start[3], float dir[3])
{
	G_VectorNormalize2(dir, dir);
	const weapon_info_t *w = &bg_weapons[self->s.weapon];
	gentity_t *e = G_Spawn();
	Scr_SetString(&e->classname, scr_const.rocket);
	e->think = G_ExplodeMissile;
	e->s.etype = ET_MISSILE;
	e->r.svflags = 0x88;
	e->s.eflags |= EF_ROCKET;
	e->nextthink = level.time + 30000;
	e->s.weapon = self->s.weapon;
	e->r.owner_num = self->s.number;
	e->parent = self;
	missile_damage_from(e, w, MOD_PROJECTILE);
	e->s.pos.type = TR_LINEAR;
	e->s.pos.time = level.time - 50;
	VectorCopy(start, e->s.pos.base);
	for (int i = 0; i < 3; i++)
		e->s.pos.delta[i] = (float)(int)(float)((double)w->projectile_speed * dir[i]);
	VectorCopy(start, e->r.current_origin);
	G_VecToAngles(e->s.pos.delta, e->r.current_angles);
	VectorCopy(e->r.current_angles, e->s.apos.base);
	e->s.apos.type = TR_STATIONARY;
	e->s.apos.time = e->s.apos.duration = 0;
	VectorClear(e->s.apos.delta);
	return e;
}
