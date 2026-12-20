// libcod1 engine: triggers (g_trigger_mp.c 0x20039b30..0x2003a7f8, trigger_use 0x2002e0d0). A touch
// queues a "trigger" notify (G_Trigger: the notify watches G_RunFrame sends); multiple/once/damage
// triggers wait, hurt triggers damage.
#include "g_local.h"
#include "server.h"
#include <stdlib.h>
#include <string.h>

// G_Trigger 0x20039b30: the notify queued until the frame's end (at once when the queue is full)
void G_Trigger(gentity_t *trigger, gentity_t *other)
{
	if (!Scr_IsSystemActive())
		return;
	if (level.num_notify_watches == MAX_NOTIFY_WATCHES) {
		Scr_AddEntity(other);
		Scr_NotifyNum(trigger->s.number, 0, scr_const.trigger, 1);
		return;
	}
	notify_watch_t *w = &level.notify_watches[level.num_notify_watches++];
	w->ent_num = trigger->s.number;
	w->other_ent_num = other->s.number;
	w->spawn_count = trigger->spawn_count;
	w->other_spawn_count = other->spawn_count;
}

// InitTrigger 0x20039bb0: the brush model as a trigger
static void InitTrigger(gentity_t *self)
{
	static const float zero[3];
	if (!VectorCompare(self->r.current_angles, zero))
		G_SetMovedir(self->r.current_angles, self->movedir);
	SV_SetBrushModel((sv_gentity_t *)self);
	self->r.contents = CONTENTS_TRIGGER_ALL;
	self->r.svflags = SVF_NOCLIENT;
	self->s.eflags |= EF_NONSOLID_BMODEL;
}

static void multi_wait(gentity_t *ent) { ent->nextthink = 0; } // 0x20039c80

// the wait in ms, randomized by +-random (the DLL's rand: crandom)
static int trigger_wait_ms(const gentity_t *ent)
{
	double v = ((double)G_Rand() * (double)3.0517578125e-05f * 2.0 - 1.0) * ent->random + ent->wait;
	return (int)(v * -1000.0);
}

// multi_trigger 0x20039c90: waits before the next, or goes (wait < 0)
static void multi_trigger(gentity_t *ent, gentity_t *activator)
{
	ent->activator = activator;
	if (ent->think == Think_GeneralLink || ent->nextthink)
		return;
	if (ent->wait > 0) {
		ent->think = multi_wait;
		ent->nextthink = level.time - trigger_wait_ms(ent);
		return;
	}
	ent->touch = NULL;
	ent->nextthink = level.time + 100;
	ent->think = G_FreeEntity;
}

static void Use_Multi(gentity_t *ent, gentity_t *other, gentity_t *activator)
{
	(void)other;
	multi_trigger(ent, activator);
}

static void Touch_Multi(gentity_t *self, gentity_t *other, int touch_mode)
{
	(void)touch_mode;
	G_Trigger(self, other);
	multi_trigger(self, other);
}

// trigger contents from spawnflags (1, 2, 4: who sets it off; 8: not by players)
static void trigger_contents(gentity_t *ent)
{
	ent->r.contents = 0;
	if (!(ent->spawnflags & 8))
		ent->r.contents = CONTENTS_TRIGGER;
	if (ent->spawnflags & 1)
		ent->r.contents |= 0x40000;
	if (ent->spawnflags & 2)
		ent->r.contents |= 0x80000;
	if (ent->spawnflags & 4)
		ent->r.contents |= 0x100000;
}

// trigger_multiple 0x20039d70. random >= wait sets random = wait - 100 (seconds less ms: quirks.md)
void SP_trigger_multiple(gentity_t *ent)
{
	const char *s;
	G_SpawnString("wait", "0.5", &s);
	ent->wait = (float)atof(s);
	G_SpawnString("random", "0", &s);
	ent->random = (float)atof(s);
	if (ent->random >= ent->wait && ent->wait >= 0) {
		ent->random = ent->wait - 100.0f;
		G_Printf("trigger_multiple has random >= wait\n");
	}
	ent->touch = Touch_Multi;
	ent->use = Use_Multi;
	InitTrigger(ent);
	trigger_contents(ent);
	SV_LinkEntity((sv_gentity_t *)ent);
}

void SP_trigger_once(gentity_t *ent) // 0x2003a080
{
	ent->wait = -1;
	ent->touch = Touch_Multi;
	ent->use = Use_Multi;
	InitTrigger(ent);
	trigger_contents(ent);
	SV_LinkEntity((sv_gentity_t *)ent);
}

// -- trigger_hurt

static void hurt_touch(gentity_t *self, gentity_t *other, int touch_mode) // 0x20039e70
{
	(void)touch_mode;
	if (!other->takedamage || self->timestamp > level.time)
		return;
	G_Trigger(self, other);
	self->timestamp = level.time + (self->spawnflags & 16 ? 1000 : 100);
	if (!(self->spawnflags & 4) && self->noise_index)
		G_TempEntity(other->r.current_origin, EV_SOUND_ALIAS)->s.event_parm = self->noise_index;
	G_Damage(other, self, self, NULL, NULL, self->damage, (self->spawnflags & 8) << 1, MOD_TRIGGER_HURT, 0);
	if (self->spawnflags & 32)
		self->touch = NULL;
}

static void hurt_think(gentity_t *ent) // 0x20039f40: the "life" over
{
	ent->nextthink = level.time + 100;
	if (ent->wait < (float)level.time)
		G_FreeEntity(ent);
}

// hurt_use 0x20039f70: toggles; with "life" it goes after that many seconds
static void hurt_use(gentity_t *self, gentity_t *other, gentity_t *activator)
{
	(void)other, (void)activator;
	self->touch = self->touch ? NULL : hurt_touch;
	if (self->delay != 0) {
		self->nextthink = level.time + 50;
		self->think = hurt_think;
		self->wait = self->delay * 1000.0f + (float)level.time;
	}
}

void SP_trigger_hurt(gentity_t *ent) // 0x20039fe0
{
	InitTrigger(ent);
	const char *s;
	G_SpawnString("sound", "world_hurt_me", &s);
	ent->noise_index = (uint8_t)G_SoundAliasIndex(s);
	if (!ent->damage)
		ent->damage = 5;
	ent->r.contents = CONTENTS_TRIGGER_HURT;
	ent->use = hurt_use;
	if (!(ent->spawnflags & 1))
		ent->touch = hurt_touch;
	G_SpawnString("life", "0", &s);
	ent->delay = (float)atof(s);
}

// -- trigger_use (0x2002e0d0): a use trigger with an optional cursor hint and hint string

// use_trigger_use 0x2002e070: spawnflags 1 toggles at most once a delay (non-clients only)
static void use_trigger_use(gentity_t *self, gentity_t *other, gentity_t *activator)
{
	(void)activator;
	if (self->wait < (float)level.time) {
		self->wait = (float)level.time + self->delay;
		if (!other->client)
			self->spawnflags ^= 1;
	}
}

void SP_trigger_use(gentity_t *ent)
{
	SV_SetBrushModel((sv_gentity_t *)ent);
	SV_LinkEntity((sv_gentity_t *)ent);
	ent->delay *= 1000.0f;
	G_SetOrigin(ent, ent->r.current_origin);
	ent->r.contents = CONTENTS_TRIGGER_USE;
	ent->r.svflags = SVF_NOCLIENT;
	ent->use = use_trigger_use;
	ent->s.dmg_flags = 2; // HINT_ACTIVATE
	const char *s;
	if (G_SpawnString("cursorhint", "", &s)) {
		if (!Q_stricmp(s, "HINT_INHERIT"))
			ent->s.dmg_flags = -1;
		else
			for (int i = 1; i < 10; i++) // the DLL tries an 11th: a NULL entry, never equal
				if (!Q_stricmp(s, G_HintName(i))) {
					ent->s.dmg_flags = i;
					break;
				}
	}
	ent->s.scale = 0xff;
	if (G_SpawnString("hintstring", "", &s)) {
		int i = G_HintStringIndex(s);
		if (i < 0)
			G_Error("\x15Too many different hintstring key values on trigger_use entities. Max allowed is %i", 32);
		ent->s.scale = i & 0xff;
	}
}

// -- trigger_damage (0x2003a390): set off by enough damage of the allowed kinds

// 0x2003a100: spawnflags exclude damage kinds (1 pistol, 2 rifle, 4 grenades and projectiles, 8
// any explosion, 16 splash, 32 melee, 64 lava, 256 everything else)
static int trigger_damage_accepts(const gentity_t *ent, int mod)
{
	int f = ent->spawnflags;
	if ((f & 1 && mod == MOD_PISTOL_BULLET) || (f & 2 && mod == MOD_RIFLE_BULLET) ||
	    (f & 4 && mod >= MOD_GRENADE && mod <= MOD_PROJECTILE_SPLASH))
		return 0;
	if (f & 8)
		switch (mod) {
		case 3: case 4: case 5: case 6: case 9: case 10: case 13: case 14: case 15: case 24:
			return 0;
		}
	if (f & 16)
		switch (mod) {
		case 4: case 6: case 10: case 14:
			return 0;
		}
	if ((f & 32 && mod == MOD_MELEE) || (f & 64 && mod == MOD_LAVA))
		return 0;
	if (f & 256)
		switch (mod) {
		case 0: case 11: case 12: case 16: case 17: case 19: case 20: case 21: case 22: case 23:
			return 0;
		}
	return 1;
}

// Activate_trigger_damage 0x2003a1f0: health counts down from 32000 when accumulating
static void Activate_trigger_damage(gentity_t *self, gentity_t *attacker, int damage, int mod)
{
	if ((self->nextthink && self->think != Think_GeneralLink) || (self->key > 0 && damage < self->key))
		return;
	if (!trigger_damage_accepts(self, mod) || (self->count && self->count > 32000 - self->health))
		return;
	self->activator = attacker;
	if (mod != -1)
		G_Trigger(self, attacker);
	if (self->think != Think_GeneralLink) {
		if (self->wait > 0) {
			self->think = multi_wait;
			self->nextthink = level.time - trigger_wait_ms(self);
		} else {
			self->touch = NULL;
			self->nextthink = level.time + 100;
			self->think = G_FreeEntity;
		}
	}
	self->health = 32000;
}

static void Use_trigger_damage(gentity_t *self, gentity_t *other, gentity_t *activator)
{
	(void)other;
	Activate_trigger_damage(self, activator, self->key, -1);
}

static void Pain_trigger_damage(gentity_t *self, gentity_t *attacker, int damage, const float *point, int mod,
				const float *dir, int hit_loc)
{
	(void)point, (void)dir, (void)hit_loc;
	Activate_trigger_damage(self, attacker, damage, mod);
	if (!self->count)
		self->health = 32000;
}

static void Die_trigger_damage(gentity_t *self, gentity_t *inflictor, gentity_t *attacker, int damage, int mod, int weapon,
			       const float *dir, int hit_loc)
{
	(void)inflictor, (void)weapon, (void)dir, (void)hit_loc;
	Activate_trigger_damage(self, attacker, damage, mod);
	if (!self->count)
		self->health = 32000;
}

// G_CheckHitTriggerDamage 0x2003a4b0: a bullet's path sets off the trigger_damage brushes it
// crosses (their contents 0x400000 in the path's box, then a sight trace against each);
// G_GrenadeTouchTriggerDamage 0x2003a600 the same for a grenade's step, on FL_GRENADE_TOUCH_DAMAGE ones
static void path_trigger_damage(gentity_t *attacker, const float start[3], const float end[3], int damage, int mod,
				int grenade)
{
	static const float zero[3];
	float mins[3], maxs[3];
	for (int i = 0; i < 3; i++) { // AddPointToBounds 0x20016190
		mins[i] = maxs[i] = start[i];
		if (end[i] < mins[i])
			mins[i] = end[i];
		if (end[i] > maxs[i])
			maxs[i] = end[i];
	}
	int list[1024];
	int n = CM_AreaEntities(mins, maxs, list, 1024, 0x400000);
	for (int i = 0; i < n; i++) {
		gentity_t *t = &g_entities[list[i]];
		if (t->classname != scr_const.trigger_damage || (grenade && !(t->flags & FL_GRENADE_TOUCH_DAMAGE)) ||
		    !SV_SightTraceToEntity(start, zero, zero, end, t->s.number, -1))
			continue;
		Scr_AddEntity(attacker);
		Scr_AddInt(damage);
		Scr_NotifyNum(t->s.number, 0, scr_const.damage, 2);
		Activate_trigger_damage(t, attacker, damage, mod);
		if (!t->count)
			t->health = 32000;
	}
}

void G_CheckHitTriggerDamage(gentity_t *attacker, const float start[3], const float end[3], int damage, int mod)
{
	path_trigger_damage(attacker, start, end, damage, mod, 0);
}

void G_GrenadeTouchTriggerDamage(gentity_t *grenade, const float start[3], const float end[3], int damage, int mod)
{
	path_trigger_damage(grenade, start, end, damage, mod, 1);
}

void SP_trigger_damage(gentity_t *ent)
{
	const char *s;
	G_SpawnString("wait", "0.5", &s);
	ent->wait = (float)atof(s);
	G_SpawnString("random", "0", &s);
	ent->random = (float)atof(s);
	if (ent->random >= ent->wait && ent->wait >= 0) {
		ent->random = ent->wait - 100.0f;
		G_Printf("trigger_damage has random >= wait\n");
	}
	G_SpawnString("accumulate", "0", &s);
	ent->count = atoi(s);
	G_SpawnString("threshold", "0", &s);
	ent->key = atoi(s);
	ent->health = 32000;
	ent->takedamage = 1;
	ent->use = Use_trigger_damage;
	ent->pain = Pain_trigger_damage;
	ent->die = Die_trigger_damage;
	InitTrigger(ent);
	SV_LinkEntity((sv_gentity_t *)ent);
}

// trigger_lookat 0x2003a7c0: the scripts test it
void SP_trigger_lookat(gentity_t *ent)
{
	SV_SetBrushModel((sv_gentity_t *)ent);
	ent->r.contents = CONTENTS_TRIGGER_LOOKAT;
	ent->r.svflags = SVF_NOCLIENT;
	ent->s.eflags |= EF_NONSOLID_BMODEL;
	SV_LinkEntity((sv_gentity_t *)ent);
}
