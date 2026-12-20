// libcod1 engine: damage and death (g_combat_mp.c 0x2001ffb0..0x20020fdb; names from the 1.1d Linux
// module). Players' damage goes to the gametype script (CodeCallback_PlayerDamage), which applies
// it through finishPlayerDamage; other entities lose health here and get "damage"/"death" notifies.
#include "g_local.h"
#include "server.h"
#include "bytedirs.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

_Static_assert(EV_BULLET_HIT_SMALL == 0xad && EV_BULLET_HIT_CLIENT_SMALL == 0xaf, "blood events");
_Static_assert(MOD_FALLING == 21 && MOD_TRIGGER_HURT == 23 && MOD_NUM == 25, "means of death");

// -- hit locations (0x2006a498) and their damage multipliers (info/mp_lochit_dmgtable)

static const char *const hitloc_names[HITLOC_NUM] = {"none", "helmet", "head", "neck", "torso_upper", "torso_lower",
	"right_arm_upper", "left_arm_upper", "right_arm_lower", "left_arm_lower", "right_hand", "left_hand",
	"right_leg_upper", "left_leg_upper", "right_leg_lower", "left_leg_lower", "right_foot", "left_foot", "gun"};
uint16_t g_hitloc_strings[HITLOC_NUM]; // script strings of the names (0x20089708)
static float hitloc_mult[HITLOC_NUM];  // 0x2014f940

// G_ParseHitLocDmgTable 0x2001ffb0: all 1 but the gun's 0, then "LOCDMGTABLE\name\value..."
void G_ParseHitLocDmgTable(void)
{
	static const char header[] = "LOCDMGTABLE", path[] = "info/mp_lochit_dmgtable";
	for (int i = 0; i < HITLOC_NUM; i++) {
		hitloc_mult[i] = 1;
		g_hitloc_strings[i] = SL_GetString(hitloc_names[i], 1);
	}
	hitloc_mult[HITLOC_GUN] = 0;
	char *buf;
	int len = FS_ReadFile(path, (void **)&buf);
	if (len < 1)
		G_Error("\x15" "Could not load hitloc damage table %s\n", path);
	int hl = (int)sizeof header - 1;
	if (len < hl || strncmp(buf, header, (size_t)hl)) {
		FS_FreeFile(buf);
		G_Error("\x15\"%s\" does not appear to be a hitloc damage table\n", path);
	}
	if (len - hl >= 0x2000) {
		FS_FreeFile(buf);
		G_Error("\x15\"%s\" Is too long of a hitloc damage table to parse\n", path);
	}
	char text[0x2000];
	memcpy(text, buf + hl, (size_t)(len - hl));
	text[len - hl] = 0;
	FS_FreeFile(buf);
	if (strchr(text, '"') || strchr(text, ';'))
		G_Error("\x15\"%s\" is not a valid hitloc damage table\n", path);
	for (int i = 0; i < HITLOC_NUM; i++) { // Info_ParseFields 0x2003f070, float fields
		const char *v = Info_ValueForKey(text, hitloc_names[i]);
		if (*v)
			hitloc_mult[i] = (float)atof(v);
	}
}

// -- means of death (0x2006a510)

static const char *const mod_names[MOD_NUM] = {"MOD_UNKNOWN", "MOD_PISTOL_BULLET", "MOD_RIFLE_BULLET", "MOD_GRENADE",
	"MOD_GRENADE_SPLASH", "MOD_PROJECTILE", "MOD_PROJECTILE_SPLASH", "MOD_MELEE", "MOD_HEAD_SHOT", "MOD_MORTAR",
	"MOD_MORTAR_SPLASH", "MOD_KICKED", "MOD_GRABBER", "MOD_DYNAMITE", "MOD_DYNAMITE_SPLASH", "MOD_AIRSTRIKE",
	"MOD_WATER", "MOD_SLIME", "MOD_LAVA", "MOD_CRUSH", "MOD_TELEFRAG", "MOD_FALLING", "MOD_SUICIDE",
	"MOD_TRIGGER_HURT", "MOD_EXPLOSIVE"};

static const char *mod_name(int mod) { return mod < 0 || mod >= MOD_NUM ? "badMOD" : mod_names[mod]; }

// G_IndexForMeansOfDeath 0x20020270
int G_IndexForMeansOfDeath(const char *name)
{
	for (int i = 0; i < MOD_NUM; i++)
		if (name && !Q_stricmp(mod_names[i], name))
			return i;
	G_DPrintf("Unknown means of death string '%s'\n", name);
	return 0;
}

// OnSameTeam 0x200396d0 (g_team): two clients on the same team, never in free-for-all
int OnSameTeam(const gentity_t *a, const gentity_t *b)
{
	if (!a->client || !b->client || !a->client->sess.cs.team)
		return 0;
	return a->client->sess.cs.team == b->client->sess.cs.team;
}

// vectoyaw 0x20013ef0: atan2 in degrees (pi as a float), 0..360
static float vectoyaw(const float v[3])
{
	if (v[1] == 0 && v[0] == 0)
		return 0;
	float yaw = (float)(atan2(v[1], v[0]) * 180.0 / (double)3.14159265f);
	if (yaw < 0)
		yaw += 360;
	return yaw;
}

// LookAtKiller 0x200201c0: the dead view's yaw toward the attacker, else the inflictor
static void LookAtKiller(gentity_t *self, gentity_t *attacker, gentity_t *inflictor)
{
	gentity_t *k = attacker && attacker != self ? attacker : inflictor && inflictor != self ? inflictor : NULL;
	int *yaw = &self->client->ps.ps.stats[STAT_DEAD_YAW];
	if (!k) {
		*yaw = (int)self->r.current_angles[1];
		return;
	}
	float d[3];
	for (int i = 0; i < 3; i++)
		d[i] = k->r.current_origin[i] - self->r.current_origin[i];
	*yaw = (int)vectoyaw(d);
}

static void add_ent_or_undefined(gentity_t *e)
{
	if (e)
		Scr_AddEntity(e);
	else
		Scr_AddUndefined();
}

// Scr_PlayerKilled 0x200353b0: CodeCallback_PlayerKilled(eInflictor, eAttacker, iDamage,
// sMeansOfDeath, sWeapon, vDir, sHitLoc)
static void Scr_PlayerKilled(gentity_t *self, gentity_t *inflictor, gentity_t *attacker, int damage, int mod, int weapon,
			     const float *dir, int hit_loc)
{
	Scr_AddConstString(g_hitloc_strings[hit_loc]);
	if (dir)
		Scr_AddVector(dir);
	else
		Scr_AddUndefined();
	Scr_AddString(bg_weapons[weapon].name);
	Scr_AddString(mod_name(mod));
	Scr_AddInt(damage);
	add_ent_or_undefined(attacker);
	add_ent_or_undefined(inflictor);
	Scr_FreeThread(Scr_ExecEntThreadNum(self->s.number, 0, g_scr.gametype_player_killed, 7));
}

// Scr_PlayerDamage 0x200352b0: CodeCallback_PlayerDamage(eInflictor, eAttacker, iDamage, iDFlags,
// sMeansOfDeath, sWeapon, vPoint, vDir, sHitLoc)
static void Scr_PlayerDamage(gentity_t *self, gentity_t *inflictor, gentity_t *attacker, int damage, int dflags, int mod,
			     int weapon, const float *point, const float *dir, int hit_loc)
{
	Scr_AddConstString(g_hitloc_strings[hit_loc]);
	if (dir)
		Scr_AddVector(dir);
	else
		Scr_AddUndefined();
	if (point)
		Scr_AddVector(point);
	else
		Scr_AddUndefined();
	Scr_AddString(bg_weapons[weapon].name);
	Scr_AddString(mod_name(mod));
	Scr_AddInt(dflags);
	Scr_AddInt(damage);
	add_ent_or_undefined(attacker);
	add_ent_or_undefined(inflictor);
	Scr_FreeThread(Scr_ExecEntThreadNum(self->s.number, 0, g_scr.gametype_player_damage, 9));
}

// player_die 0x200202b0: "death" notify, a cooked grenade dropped, the death anim, EV_DEATH,
// the gametype callback (a turret's gunner: the turret's weapon), followers' scoreboards, then a
// corpse: CONTENTS_CORPSE, view toward the killer, maxs z 30
void player_die(gentity_t *self, gentity_t *inflictor, gentity_t *attacker, int damage, int mod, int weapon, const float *dir,
		int hit_loc)
{
	gclient_t *c = self->client;
	if (c->ps.ps.pm_type >= PM_DEAD)
		return;
	Scr_AddEntity(attacker);
	Scr_NotifyNum(self->s.number, 0, scr_const.death, 1);
	if (weapon && attacker->client && attacker->client->ps.ps.eflags & EF_TURRET_STANCES) {
		gentity_t *t = &g_entities[attacker->s.other_entity_num];
		if (t->s.etype == ET_TURRET)
			weapon = t->s.weapon;
	}
	self->enemy = attacker;
	if (c->ps.ps.grenade_time_left) {
		float v[3], start[3];
		int r0 = G_Rand(), r1 = G_Rand(), r2 = G_Rand();
		float x = (float)((double)r0 * (1.0f / 32768) * 2 - 1), y = (float)((double)r1 * (1.0f / 32768) * 2 - 1);
		v[0] = (float)((double)x * 160), v[1] = (float)((double)y * 160);
		v[2] = (float)((double)r2 * (1.0f / 32768) * 160);
		VectorCopy(self->r.current_origin, start);
		start[2] += 40;
		fire_grenade(self, start, v, self->s.weapon);
	}
	BG_AnimScriptEvent(&c->ps.ps, ANIM_ET_DEATH, 0, 1);
	G_AddEvent(self, EV_DEATH, 0);
	Scr_PlayerKilled(self, inflictor, attacker, damage, mod, weapon, dir, hit_loc);
	for (int i = 0; i < level.maxclients; i++) {
		gclient_t *o = &level.clients[i];
		if (o->sess.connected == CON_CONNECTED && o->sess.session_state == SESS_STATE_SPECTATOR &&
		    o->spectator_client == self->s.number)
			DeathmatchScoreboardMessage(&g_entities[i]);
	}
	self->takedamage = 1;
	self->r.contents = CONTENTS_CORPSE;
	self->r.current_angles[2] = 0;
	LookAtKiller(self, attacker, inflictor);
	VectorCopy(self->r.current_angles, c->ps.ps.viewangles);
	self->s.loop_sound = 0;
	SV_UnlinkEntity((sv_gentity_t *)self);
	self->r.maxs[2] = 30;
	SV_LinkEntity((sv_gentity_t *)self);
	self->health = 0;
	self->die = NULL;
	SV_LinkEntity((sv_gentity_t *)self);
}

// G_DamageClient 0x20020590: a player's damage times the hit location's multiplier, to the script
static void G_DamageClient(gentity_t *targ, gentity_t *inflictor, gentity_t *attacker, const float *dir, const float *point,
			   int damage, int dflags, int mod, int hit_loc)
{
	gclient_t *c = targ->client;
	if (!targ->takedamage || c->noclip || c->ufo || c->sess.connected != CON_CONNECTED)
		return;
	damage = (int)((double)damage * hitloc_mult[hit_loc]);
	int weapon = inflictor ? inflictor->s.weapon : attacker ? attacker->s.weapon : 0;
	Scr_PlayerDamage(targ, inflictor, attacker, damage, dflags, mod, weapon, point, dir, hit_loc);
}

// G_Damage 0x20020620: players through the script; a mover's use (closed or open doors only);
// else at least 1 off the health, "damage" then "death" notifies, die or pain. The DLL normalizes
// dir unchecked (a NULL dir crashes it, quirks.md): ours takes it as none.
void G_Damage(gentity_t *targ, gentity_t *inflictor, gentity_t *attacker, const float *dir, const float *point, int damage,
	      int dflags, int mod, int hit_loc)
{
	if (targ->client) {
		G_DamageClient(targ, inflictor, attacker, dir, point, damage, dflags, mod, hit_loc);
		return;
	}
	if (!targ->takedamage)
		return;
	if (!inflictor)
		inflictor = &g_entities[ENTITYNUM_WORLD];
	if (!attacker)
		attacker = &g_entities[ENTITYNUM_WORLD];
	if (targ->s.etype == ET_MOVER) {
		if (targ->use && !targ->mover_state) {
			Scr_AddEntity(attacker);
			Scr_NotifyNum(targ->s.number, 0, scr_const.trigger, 1);
			targ->use(targ, inflictor, attacker);
		}
		return;
	}
	float ldir[3] = {0, 0, 0};
	if (dir)
		G_VectorNormalize2(dir, ldir);
	if (targ->flags & FL_GODMODE)
		return;
	if (damage < 1)
		damage = 1;
	if (g_debugDamage.integer)
		G_Printf("target:%i health:%i damage:%i\n", targ->s.number, targ->health, damage);
	targ->health -= damage;
	Scr_AddEntity(attacker);
	Scr_AddInt(damage);
	Scr_NotifyNum(targ->s.number, 0, scr_const.damage, 2);
	if (targ->health <= 0) {
		if (targ->health < -999)
			targ->health = -999;
		Scr_AddEntity(attacker);
		Scr_NotifyNum(targ->s.number, 0, scr_const.death, 1);
		targ->enemy = attacker;
		if (targ->die)
			targ->die(targ, inflictor, attacker, damage, mod, inflictor->s.weapon, ldir, hit_loc);
	} else if (targ->pain) {
		if (dir && point) { // the DLL copies point unchecked
			VectorCopy(ldir, targ->rotate);
			VectorCopy(point, targ->pos3);
		} else {
			VectorClear(targ->rotate);
			VectorClear(targ->pos3);
		}
		targ->pain(targ, attacker, damage, point, mod, ldir, hit_loc);
	}
}

static int trace_clear(const float start[3], const float end[3], int pass)
{
	trace_t tr;
	SV_Trace(&tr, start, NULL, NULL, end, pass, 0x2802091, 0, 1, g_flat_priority_map, 1);
	return tr.fraction == 1.0;
}

// CanDamage 0x20020890: the share of 5 points the blast sees (locational traces): a player's
// body center and +-15 to its sides at the eye's and the feet's height (1/3 each, 4 or more: all);
// other entities: their box center and 4 corners +-15, any clear point is enough
static double CanDamage(gentity_t *targ, const float origin[3])
{
	float p[5][3];
	gclient_t *c = targ->client;
	const float *o = targ->r.current_origin;
	if (!c) {
		float cx = (targ->r.absmax[0] + targ->r.absmin[0]) * 0.5f, cy = (targ->r.absmax[1] + targ->r.absmin[1]) * 0.5f;
		float cz = (targ->r.absmax[2] + targ->r.absmin[2]) * 0.5f;
		static const float sx[5] = {0, 15, 15, -15, -15}, sy[5] = {0, 15, -15, 15, -15};
		for (int i = 0; i < 5; i++) {
			p[i][0] = i ? cx + sx[i] : cx, p[i][1] = i ? cy + sy[i] : cy, p[i][2] = cz;
			if (trace_clear(origin, p[i], targ->s.number))
				return 1;
		}
		return 0;
	}
	float eye[3] = {o[0], o[1], c->ps.ps.view_height_current + o[2]};
	BG_AddLeanToPosition(eye, c->ps.ps.viewangles[1], c->ps.ps.leanf, 16, 20);
	float half = (eye[2] - o[2]) * 0.5f;
	float v[3] = {origin[0] - o[0], origin[1] - o[1], 0};
	G_VectorNormalize2(v, v);
	float cx = (eye[0] + o[0]) * 0.5f, cy = (eye[1] + o[1]) * 0.5f, cz = (eye[2] + o[2]) * 0.5f;
	double nvy = -(double)v[1];
	float ax = (float)(15.0f * nvy + cx), ay = (float)((double)v[0] * 15.0f + cy), az = (float)((double)v[2] * 15.0f + cz);
	float bx = (float)(cx - nvy * 15.0f), by = (float)(cy - (double)v[0] * 15.0f), bz = (float)(cz - (double)v[2] * 15.0f);
	VectorSet(p[0], cx, cy, cz);
	VectorSet(p[1], ax, ay, az + half);
	VectorSet(p[2], ax, ay, az - half);
	VectorSet(p[3], bx, by, bz + half);
	VectorSet(p[4], bx, by, bz - half);
	int n = 0;
	for (int i = 0; i < 5; i++)
		n += trace_clear(origin, p[i], targ->s.number);
	if (!n)
		return 0;
	return n > 3 ? 1 : n * (double)0.333333343f;
}

// G_RadiusDamage 0x20020bb0: entities within radius (a brush model: from its box) take
// max..min by the distance, scaled by what the blast sees; one it doesn't see still takes a
// tenth when its center is close (a fifth of the radius) and behind something. Players are
// skipped while level.radius_damage_ignore_players. 1: an enemy player was hit.
int G_RadiusDamage(const float origin[3], gentity_t *inflictor, gentity_t *attacker, float max, float min, float radius,
		   gentity_t *ignore, int mod)
{
	int hit = 0;
	if (!attacker)
		return 0;
	if (radius < 1)
		radius = 1;
	double r2 = radius * (double)1.41421354f;
	float mins[3], maxs[3];
	for (int i = 0; i < 3; i++)
		mins[i] = (float)(origin[i] - r2), maxs[i] = (float)(r2 + origin[i]);
	int list[1024];
	int n = CM_AreaEntities(mins, maxs, list, 1024, -1);
	for (int e = 0; e < n; e++) {
		gentity_t *ent = &g_entities[list[e]];
		if (ent == ignore || !ent->takedamage)
			continue;
		float v[3];
		for (int i = 0; i < 3; i++) {
			if (!ent->r.bmodel)
				v[i] = ent->r.current_origin[i] - origin[i];
			else if (origin[i] < ent->r.absmin[i])
				v[i] = ent->r.absmin[i] - origin[i];
			else if (origin[i] > ent->r.absmax[i])
				v[i] = origin[i] - ent->r.absmax[i];
			else
				v[i] = 0;
		}
		double dist = sqrt(((double)v[2] * v[2] + (double)v[1] * v[1]) + (double)v[0] * v[0]);
		if (dist >= radius)
			continue;
		if (ent->client && level.radius_damage_ignore_players)
			continue;
		float distf = (float)dist;
		float points = (float)((1.0 - (double)distf / radius) * ((double)max - min) + min);
		double frac = CanDamage(ent, origin), dmg;
		if (frac > 0)
			dmg = points * frac;
		else {
			float c[3];
			for (int i = 0; i < 3; i++)
				c[i] = (float)(((double)ent->r.absmax[i] + ent->r.absmin[i]) * 0.5);
			static const float zero[3];
			trace_t tr;
			SV_Trace(&tr, origin, zero, zero, c, ENTITYNUM_NONE, 0x11, 0, 0, NULL, 0);
			if (!(tr.fraction < 1.0))
				continue;
			float d[3] = {c[0] - origin[0], c[1] - origin[1], c[2] - origin[2]};
			if (!((double)radius * 0.2f > sqrt(((double)d[2] * d[2] + (double)d[1] * d[1]) + (double)d[0] * d[0])))
				continue;
			dmg = (double)points * 0.1f;
		}
		if (ent->takedamage && ent != attacker && ent->client && attacker->client &&
		    ent->client->ps.ps.pm_type < PM_DEAD && !OnSameTeam(ent, attacker))
			hit = 1;
		float dir[3] = {ent->r.current_origin[0] - origin[0], ent->r.current_origin[1] - origin[1],
				ent->r.current_origin[2] - origin[2] + 24};
		G_Damage(ent, inflictor, attacker, dir, origin, (int)dmg, DAMAGE_RADIUS, mod, 0);
	}
	return hit;
}

// DirToByte 0x200134b0: the bytedirs normal nearest the direction (0 for none or no positive dot)
int G_DirToByte(const float *dir)
{
	if (!dir)
		return 0;
	float best = 0;
	int b = 0;
	for (int i = 0; i < 162; i++) {
		float d = (float)(((double)bytedirs[i][2] * dir[2] + (double)bytedirs[i][0] * dir[0]) + (double)bytedirs[i][1] * dir[1]);
		if (d > best)
			best = d, b = i;
	}
	return b;
}

// finishPlayerDamage(eInflictor, eAttacker, iDamage, iDFlags, sMeansOfDeath, sWeapon, vPoint,
// vDir, sHitLoc) 0x2001b910: what CodeCallback_PlayerDamage passes on. Knockback by the stance
// (at most 60, x g_knockback / 250, a 50..200 ms knockback time), a bullet's blood events (the
// victim gets its own), the damage feedback, then the health, "damage", death or pain.
void PlayerCmd_finishPlayerDamage(int entref)
{
	gentity_t *self = GScr_GetPlayerEntity(entref);
	gentity_t *inflictor = &g_entities[ENTITYNUM_WORLD], *attacker = &g_entities[ENTITYNUM_WORLD];
	int damage = Scr_GetInt(2);
	if (damage < 1)
		return;
	if (Scr_GetType(0) && Scr_GetPointerType(0) == VAR_ENTITY)
		inflictor = Scr_GetEntity(0);
	if (Scr_GetType(1) && Scr_GetPointerType(1) == VAR_ENTITY)
		attacker = Scr_GetEntity(1);
	int dflags = Scr_GetInt(3);
	int mod = G_IndexForMeansOfDeath(Scr_GetString(4));
	int weapon = G_GetWeaponIndexForName(Scr_GetString(5)) & 0xff;
	float point[3] = {0, 0, 0}, dir[3], ldir[3];
	const float *pp = NULL, *dp = NULL;
	if (Scr_GetType(6))
		Scr_GetVector(6, point), pp = point;
	if (Scr_GetType(7))
		Scr_GetVector(7, dir), dp = dir;
	unsigned hl = Scr_GetConstString(8);
	int hit_loc = 0;
	for (int i = 0; i < HITLOC_NUM; i++)
		if (g_hitloc_strings[i] == hl) {
			hit_loc = i;
			break;
		}
	if (dp)
		G_VectorNormalize2(dp, ldir);
	else
		VectorClear(ldir);
	gclient_t *c = self->client;
	playerstate_t *ps = &c->ps.ps;
	if (!(self->flags & FL_NO_KNOCKBACK) && !(dflags & DAMAGE_NO_KNOCKBACK)) {
		float scale = ps->pm_flags & PMF_PRONE ? 0.02f : ps->pm_flags & PMF_DUCKED ? 0.15f : 0.3f;
		int k = (int)((double)damage * scale);
		if (k > 60)
			k = 60;
		if (k) {
			double f = (double)k * g_knockback.value * 0.004f;
			float vy = (float)(f * ldir[1]), vz = (float)(ldir[2] * f);
			ps->velocity[0] = (float)(ldir[0] * f + ps->velocity[0]);
			ps->velocity[1] = vy + ps->velocity[1];
			ps->velocity[2] = vz + ps->velocity[2];
			if (!ps->pm_time) {
				int t = k * 2;
				ps->pm_time = t < 50 ? 50 : t > 200 ? 200 : t;
				ps->pm_flags |= PMF_TIME_KNOCKBACK;
			}
		}
	}
	if (self->flags & FL_GODMODE)
		return;
	if (weapon && bg_weapons[weapon].weapon_type == WEAPTYPE_BULLET) { // the DLL reads point even when undefined
		int large = bg_weapons[weapon].rifle_bullet != 0;
		gentity_t *t = G_TempEntity(point, EV_BULLET_HIT_SMALL + large);
		t->s.event_parm = G_DirToByte(ldir) & 0xff;
		t->s.scale = G_DirToByte(ldir) & 0xff;
		t->s.surf_type = 7; // flesh
		t->s.other_entity_num = attacker->s.number;
		t->r.svflags |= SVF_NOTSINGLECLIENT;
		t->r.single_client = ps->client_num;
		t = G_TempEntity(point, EV_BULLET_HIT_CLIENT_SMALL + large);
		t->s.surf_type = 7;
		t->s.other_entity_num = attacker->s.number;
		t->s.client_num = ps->client_num;
		t->r.svflags = SVF_SINGLECLIENT;
		t->r.single_client = ps->client_num;
	}
	c->damage_blood += damage;
	if (dp) {
		VectorCopy(ldir, c->damage_from);
		c->damage_from_world = 0;
	} else {
		VectorCopy(self->r.current_origin, c->damage_from);
		c->damage_from_world = 1;
	}
	self->health -= damage;
	Scr_AddEntity(attacker);
	Scr_AddInt(damage);
	Scr_NotifyNum(self->s.number, 0, scr_const.damage, 2);
	if (self->health <= 0) {
		if (self->health < -999)
			self->health = -999;
		self->enemy = attacker;
		if (self->die)
			self->die(self, inflictor, attacker, damage, mod, weapon, ldir, hit_loc);
		if (!self->inuse)
			return;
	} else if (self->pain)
		self->pain(self, attacker, damage, pp, mod, ldir, hit_loc);
	ps->stats[STAT_HEALTH] = self->health;
}
