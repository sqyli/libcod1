// libcod1 engine: weapons (g_weapon_mp.c 0x2003c980..; names from the 1.1d Linux module). Written so
// far: bullets (the spread, Bullet_Fire_Extended's impacts, penetration and recursion).
#include "g_local.h"
#include "server.h"
#include <math.h>

_Static_assert(EV_BULLET_HIT_SMALL == 173 && EV_MELEE_HIT == 166 && EV_MELEE_MISS == 167, "impact events");
#define SURF_SKY_MELEE 0x10

// RandomPointInCircle 0x20013380: two DLL rand() draws, angle then radius (0..1)
static void RandomPointInCircle(float *x, float *y)
{
	float a = (float)G_Rand();
	a = (float)((double)a / 32768.0f * 360.0f);
	float r = (float)G_Rand();
	r = (float)((double)r / 32768.0f);
	a = (float)((double)a * 3.14159274f / 180.0f);
	float c = (float)cos(a), s = (float)sin(a);
	*x = c * r, *y = s * r;
}

// Bullet_Endpos 0x2003c980: 8192 units along the aim, off by a random point in the spread's cone
void Bullet_Endpos(float spread, const weapon_fire_t *wp, float end[3])
{
	float r = (float)(tan((double)spread * 3.14159274f * 0.00555555569f) * 8192.0f);
	float x, y;
	RandomPointInCircle(&x, &y);
	double rx = (double)x * r, ry = (double)y * r;
	for (int i = 0; i < 3; i++)
		end[i] = wp->forward[i] * 8192.0f + wp->muzzle[i];
	for (int i = 0; i < 3; i++)
		end[i] = (float)(rx * wp->right[i] + end[i]);
	for (int i = 0; i < 3; i++)
		end[i] = (float)(ry * wp->up[i] + end[i]);
}

// Bullet_Fire_Extended 0x2003ca70: one segment of a bullet (start is moved along): a locational
// trace, trigger_damage on the way, an impact event (not on players, not on SURF_NOIMPACT), then
// through glass (contents 0x10) again from just past it, or the damage; a rifle bullet goes on
// through a player at half damage. 12 recursions at most.
void Bullet_Fire_Extended(gentity_t *ignore, gentity_t *attacker, float start[3], const float end[3], int damage,
			  int depth, const weapon_fire_t *wp, gentity_t *shooter)
{
	if (depth > 12) {
		G_DPrintf("Bullet_Fire_Extended: Too many resursions, bullet aborted\n");
		return;
	}
	int rifle = wp->weapon->rifle_bullet != 0;
	int mod = rifle ? MOD_RIFLE_BULLET : MOD_PISTOL_BULLET, dflags = rifle ? DAMAGE_RIFLE_BULLET : 0;
	trace_t tr;
	SV_Trace(&tr, start, NULL, NULL, end, ignore->s.number, 0x2802031, 0, 1,
		 rifle ? g_bullet_priority_map : g_flat_priority_map, 1);
	if (g_debugBullets.integer & 1) {
		gentity_t *d = G_TempEntity(start, EV_BULLET_DEBUG);
		VectorCopy(tr.endpos, d->s.origin2);
		d->s.attacker_entity_num = attacker->s.number;
	}
	G_CheckHitTriggerDamage(attacker, start, tr.endpos, damage, mod);
	gentity_t *hit = &g_entities[tr.entity_num];
	if (g_debugBullets.integer < -1) {
		float mins[3], maxs[3];
		for (int i = 0; i < 3; i++)
			mins[i] = hit->r.current_origin[i] + hit->r.mins[i], maxs[i] = hit->r.current_origin[i] + hit->r.maxs[i];
		gentity_t *d = G_TempEntity(mins, EV_BULLET_DEBUG);
		VectorCopy(maxs, d->s.origin2);
		d->s.dmg_flags = 2;
	}
	// the impact's reflected direction
	float v[3] = {end[0] - start[0], end[1] - start[1], end[2] - start[2]};
	G_VectorNormalize2(v, v);
	double k = (((double)tr.normal[2] * v[2] + (double)tr.normal[1] * v[1]) + (double)tr.normal[0] * v[0]) * -2.0f;
	for (int i = 0; i < 3; i++)
		v[i] = (float)(tr.normal[i] * k + v[i]);
	if (!(tr.surface_flags & SURF_NOIMPACT) && !hit->client) {
		gentity_t *t = G_TempEntity(tr.endpos, EV_BULLET_HIT_SMALL + rifle);
		t->s.event_parm = G_DirToByte(tr.normal) & 0xff;
		t->s.scale = G_DirToByte(v) & 0xff;
		t->s.surf_type = (tr.surface_flags >> 20) & 0x1f;
		t->s.other_entity_num = shooter->s.number;
	}
	if (tr.contents & 0x10) { // through: restart a little past the surface
		float d[3] = {end[0] - start[0], end[1] - start[1], end[2] - start[2]};
		G_VectorNormalize2(d, d);
		double dot = -(((double)d[2] * tr.normal[2] + (double)d[1] * tr.normal[1]) + (double)d[0] * tr.normal[0]);
		double s = dot < 0.125f ? 0 : 0.25f / dot;
		for (int i = 0; i < 3; i++)
			start[i] = (float)(d[i] * s + tr.endpos[i]);
		Bullet_Fire_Extended(ignore, attacker, start, end, damage, depth + 1, wp, shooter);
		return;
	}
	if (!hit->takedamage)
		return;
	G_Damage(hit, attacker, attacker, wp->forward, tr.endpos, damage, dflags, mod, tr.part_group);
	if (hit->client && dflags & DAMAGE_RIFLE_BULLET && damage / 2 > 0)
		Bullet_Fire_Extended(hit, attacker, tr.endpos, end, damage / 2, depth + 1, wp, shooter);
}

// Bullet_Fire 0x2003ca30: from the muzzle (moved along by the segments) toward the spread's end
void Bullet_Fire(gentity_t *self, gentity_t *attacker, float spread, int damage, weapon_fire_t *wp)
{
	float end[3];
	Bullet_Endpos(spread, wp, end);
	Bullet_Fire_Extended(self, attacker, wp->muzzle, end, damage, 0, wp, self);
}

// weapon_grenadelauncher_fire 0x2003ce50: projectileSpeed along the aim, projectileSpeedUp up,
// plus the thrower's velocity along the throw
gentity_t *weapon_grenadelauncher_fire(gentity_t *ent, int weapon, weapon_fire_t *wp)
{
	double f = wp->weapon->projectile_speed;
	float v[3] = {(float)(f * wp->forward[0]), (float)(f * wp->forward[1]),
		      (float)(f * wp->forward[2] + wp->weapon->projectile_speed_up)};
	gentity_t *m = fire_grenade(ent, wp->muzzle, v, weapon);
	G_VectorNormalize2(v, v);
	const float *pv = ent->client->ps.ps.velocity;
	double dot = ((double)v[2] * pv[2] + (double)v[1] * pv[1]) + (double)v[0] * pv[0];
	for (int i = 0; i < 3; i++)
		m->s.pos.delta[i] = (float)(v[i] * dot + m->s.pos.delta[i]);
	return m;
}

// Weapon_RocketLauncher_Fire 0x2003cef0: the spread on a 16-unit radius, then a 64 kick back
void Weapon_RocketLauncher_Fire(gentity_t *ent, float spread, weapon_fire_t *wp)
{
	float r = (float)(tan((double)spread * 3.14159274f * 0.00555555569f) * 16.0f);
	float x, y;
	RandomPointInCircle(&x, &y);
	double xr = (double)x * r, yr = (double)y * r;
	double fx = (double)wp->forward[0] * 16.0f, fy = (double)wp->forward[1] * 16.0f;
	float dz = wp->forward[2] * 16.0f;
	float dx1 = (float)(xr * wp->right[0] + fx), dz1 = (float)(xr * wp->right[2] + dz);
	double dy = xr * wp->right[1] + fy;
	float dir[3] = {(float)(yr * wp->up[0] + dx1), (float)(yr * wp->up[1] + dy), (float)(yr * wp->up[2] + dz1)};
	G_VectorNormalize2(dir, dir);
	float start[3];
	VectorCopy(wp->muzzle, start);
	fire_rocket(ent, start, dir);
	if (!ent->client)
		return;
	for (int i = 0; i < 3; i++)
		ent->client->ps.ps.velocity[i] = (float)(ent->client->ps.ps.velocity[i] - (double)wp->forward[i] * 64.0f);
}

// 0x2000f960: the hip spread's floor by stance, eased through a view height change
static double BG_GetMinSpread(const playerstate_t *ps, int time, const weapon_info_t *w)
{
	int target = ps->view_height_lerp_target;
	if ((float)target == ps->view_height_current || !ps->view_height_lerp_time)
		return ps->pm_flags & PMF_PRONE ? w->hip_spread_prone_min
		       : ps->pm_flags & PMF_DUCKED ? w->hip_spread_ducked_min
						   : w->hip_spread_stand_min;
	double f = (double)(time - ps->view_height_lerp_time) /
		   BG_ViewHeightLerpTime(ps, target, ps->view_height_lerp_down);
	f = f < 0 ? 0 : f > 1 ? 1 : f;
	double from, to;
	if (target == ps->prone_view_height)
		to = w->hip_spread_prone_min, from = w->hip_spread_ducked_min;
	else if (target == ps->stand_view_height)
		to = w->hip_spread_stand_min, from = w->hip_spread_ducked_min;
	else if (ps->view_height_lerp_down)
		to = w->hip_spread_ducked_min, from = w->hip_spread_stand_min;
	else
		to = w->hip_spread_ducked_min, from = w->hip_spread_prone_min;
	return (to - from) * f + from;
}

// FireWeapon 0x2003d150 (EV_FIRE_WEAPON*): along the aim (the fire angles) from the eye; the
// spread from the hip floor (or adsSpread fully aimed) to hipSpreadMax by the spread fraction
void FireWeapon(gentity_t *ent)
{
	gclient_t *c = ent->client;
	if (c->ps.ps.eflags & EF_TURRET_STANCES && ent->active)
		return;
	weapon_fire_t wp;
	wp.weapon = &bg_weapons[ent->s.weapon];
	G_GetPlayerViewDirection(ent, wp.forward, wp.right, wp.up, wp.muzzle);
	const weapon_info_t *w = wp.weapon;
	double base = c->ps.ps.weapon_pos_frac == 1.0f ? w->ads_spread : BG_GetMinSpread(&c->ps.ps, level.time, w);
	float spread = (float)(((double)w->hip_spread_max - base) * c->spread_frac + base);
	switch (w->weapon_type) {
	case WEAPTYPE_BULLET: {
		float end[3];
		Bullet_Endpos(spread, &wp, end);
		Bullet_Fire_Extended(ent, ent, wp.muzzle, end, w->damage, 0, &wp, ent);
		break;
	}
	case WEAPTYPE_GRENADE:
		weapon_grenadelauncher_fire(ent, ent->s.weapon, &wp);
		break;
	case WEAPTYPE_PROJECTILE:
		Weapon_RocketLauncher_Fire(ent, spread, &wp);
		break;
	default:
		G_Error("Unknown weapon type %i for %s\n", w->weapon_type, w->name);
	}
}

// Weapon_Melee 0x2003c7e0: 64 units along the aim; a hit (not the sky) marks it (EV_MELEE_HIT on
// players, else MISS) and damages meleeDamage + rand() % 5 at the hit location
static void Weapon_Melee(gentity_t *ent, weapon_fire_t *wp)
{
	float end[3];
	for (int i = 0; i < 3; i++)
		end[i] = wp->forward[i] * 64.0f + wp->muzzle[i];
	trace_t tr;
	SV_Trace(&tr, wp->muzzle, NULL, NULL, end, ent->s.number, 0x2802031, 0, 1, g_flat_priority_map, 1);
	int damage = bg_weapons[ent->s.weapon].melee_damage;
	G_CheckHitTriggerDamage(ent, wp->muzzle, tr.endpos, damage, MOD_MELEE);
	if (tr.surface_flags & SURF_SKY_MELEE || tr.fraction == 1)
		return;
	gentity_t *hit = &g_entities[tr.entity_num];
	gentity_t *t = G_TempEntity(tr.endpos, hit->client ? EV_MELEE_HIT : EV_MELEE_MISS);
	t->s.other_entity_num = tr.entity_num;
	t->s.event_parm = G_DirToByte(tr.normal) & 0xff;
	t->s.weapon = ent->s.weapon;
	if (tr.entity_num == ENTITYNUM_WORLD || !hit->takedamage)
		return;
	G_Damage(hit, ent, ent, wp->forward, tr.endpos, G_Rand() % 5 + damage, 0, MOD_MELEE, tr.part_group);
}

// FireWeaponMelee 0x2003d2e0 (EV_FIRE_MELEE): along the view (not the fire angles)
void FireWeaponMelee(gentity_t *ent)
{
	gclient_t *c = ent->client;
	if (c->ps.ps.eflags & EF_TURRET_STANCES && ent->active)
		return;
	weapon_fire_t wp;
	wp.weapon = &bg_weapons[ent->s.weapon];
	BG_AngleVectors(c->ps.ps.viewangles, wp.forward, wp.right, wp.up);
	G_GetPlayerViewOrigin(ent, wp.muzzle);
	Weapon_Melee(ent, &wp);
}
