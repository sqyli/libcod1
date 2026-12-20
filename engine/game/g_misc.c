// libcod1 engine: miscellaneous map entities (g_misc_mp.c 0x20027180..0x200295cc): the ones that only
// mark places, the spawner, turrets (misc_mg42 / misc_turret).
#include "g_local.h"
#include "server.h"
#include <stdlib.h>
#include <string.h>

// info_null, func_group, light, corona, misc_model (0x20027210..): gone at once (lights and static
// models are the map's own)
void SP_info_null(gentity_t *ent) { G_FreeEntity(ent); }
void SP_light(gentity_t *ent) { G_FreeEntity(ent); }
void SP_corona(gentity_t *ent) { G_FreeEntity(ent); }
void SP_misc_model(gentity_t *ent) { G_FreeEntity(ent); }
void SP_info_notnull(gentity_t *ent) { G_SetOrigin(ent, ent->r.current_origin); }
void SP_misc_teleporter_dest(gentity_t *ent) { (void)ent; }

// misc_spawner 0x200294b0: spawns its spawnitem when used
// 0x20029420: the spawn item dropped where the spawner is
static void misc_spawner_drop(gentity_t *ent)
{
	if (!Drop_Item(ent, BG_FindItem(SL_ConvertToString(ent->spawnitem)), 0, 0))
		G_Printf("misc_spawner used at %s failed to drop!\n", vtos(ent->r.current_origin));
}

// misc_spawner_use 0x20029480: drops 100 ms later
static void misc_spawner_use(gentity_t *ent, gentity_t *other, gentity_t *activator)
{
	(void)other, (void)activator;
	ent->think = misc_spawner_drop;
	ent->nextthink = level.time + 100;
	SV_LinkEntity((sv_gentity_t *)ent);
}

void SP_misc_spawner(gentity_t *ent)
{
	if (!ent->spawnitem) {
		G_Printf("misc_spawner at loc %s has no spawnitem!\n", vtos(ent->r.current_origin));
		return;
	}
	ent->use = misc_spawner_use;
	SV_LinkEntity((sv_gentity_t *)ent);
}

// -- turrets: a pool of 32 (0x20089730)

turret_t g_turrets[MAX_TURRETS];

void G_InitTurrets(void) { memset(g_turrets, 0, sizeof g_turrets); }

// G_SpawnTurret 0x20028f00: arcs from the keys, else the weapon file's (right and top negated, each
// clamped to its side of 0)
static void G_SpawnTurret(gentity_t *ent, const char *weapon)
{
	int i = 0;
	while (i < MAX_TURRETS && g_turrets[i].inuse)
		i++;
	if (i == MAX_TURRETS)
		G_Error("\x15G_SpawnTurret: max number of turrets (%d) exceeded", MAX_TURRETS);
	turret_t *t = &g_turrets[i];
	memset(t, 0, sizeof *t);
	ent->turret = t;
	t->inuse = 1;
	ent->s.weapon = BG_FindWeaponIndexForName(weapon) & 0xff;
	if (!ent->s.weapon)
		G_Error("\x15" "bad weaponinfo '%s' specified for turret", weapon);
	const weapon_info_t *w = &bg_weapons[ent->s.weapon];
	if (!level.initializing && !G_ItemRegistered(ent->s.weapon))
		Scr_Error("turret '%s' not precached", weapon);
	G_RegisterItem(ent->s.weapon, 1);
	t->fire_time = 0;
	t->stance = w->stance;
	t->prev_stance = -1;
	t->fire_sound_time = 0;
	t->fire_sound = (uint8_t)(*w->loop_fire_sound ? G_SoundAliasIndex(w->loop_fire_sound) : 0);
	t->stop_fire_sound = (uint8_t)(*w->stop_fire_sound ? G_SoundAliasIndex(w->stop_fire_sound) : 0);
	const char *s;
	t->arcmin[1] = G_SpawnString("rightarc", "", &s) ? (float)atof(s) : w->right_arc;
	t->arcmin[1] *= -1.0f;
	if (t->arcmin[1] > 0)
		t->arcmin[1] = 0;
	t->arcmax[1] = G_SpawnString("leftarc", "", &s) ? (float)atof(s) : w->left_arc;
	if (t->arcmax[1] < 0)
		t->arcmax[1] = 0;
	t->arcmin[0] = G_SpawnString("toparc", "", &s) ? (float)atof(s) : w->top_arc;
	t->arcmin[0] *= -1.0f;
	if (t->arcmin[0] > 0)
		t->arcmin[0] = 0;
	t->arcmax[0] = G_SpawnString("bottomarc", "", &s) ? (float)atof(s) : w->bottom_arc;
	if (t->arcmax[0] < 0)
		t->arcmax[0] = 0;
	t->drop_pitch = -90.0f;
	if (!ent->health)
		ent->health = 100;
	if (!G_SpawnInt("damage", "0", &ent->damage))
		ent->damage = w->damage;
	if (ent->damage < 0)
		ent->damage = 0;
	t->flags = 3;
	ent->clipmask = CONTENTS_SOLID;
	ent->r.contents = 0x200004;
	ent->r.svflags = 0x80;
	ent->s.etype = ET_TURRET;
	ent->flags |= FL_SUPPORTS_LINKTO;
	G_DObjUpdate(ent);
	VectorSet(ent->r.mins, -32, -32, 0);
	VectorSet(ent->r.maxs, 32, 32, 56);
	G_SetOrigin(ent, ent->r.current_origin);
	G_SetAngle(ent, ent->r.current_angles);
	VectorClear(ent->s.angles2);
	ent->think = turret_think_init;
	ent->nextthink = level.time + 100;
	ent->controller = turret_controller;
	ent->use = turret_use;
	ent->s.apos.type = TR_LINEAR_STOP;
	ent->takedamage = 1;
	SV_LinkEntity((sv_gentity_t *)ent);
}

// SP_turret 0x200293e0: misc_mg42 / misc_turret, "weaponinfo" required
void SP_turret(gentity_t *ent)
{
	const char *weapon;
	if (!G_SpawnString("weaponinfo", "", &weapon))
		G_Error("\x15no weaponinfo specified for turret");
	G_SpawnTurret(ent, weapon);
}

// TeleportPlayer 0x20027290: out/in events while playing, the new origin (1 up), the view; the
// DLL's knockback branch tests (eFlags | 0xc000) == 0, never true (quirks.md)
void TeleportPlayer(gentity_t *player, const float origin[3], const float angles[3])
{
	playerstate_t *ps = &player->client->ps.ps;
	if (player->client->sess.session_state == SESS_STATE_PLAYING) {
		G_TempEntity(ps->origin, EV_PLAYER_TELEPORT_OUT)->s.client_num = player->s.client_num;
		G_TempEntity(origin, EV_PLAYER_TELEPORT_IN)->s.client_num = player->s.client_num;
	}
	int linked = player->r.linked;
	SV_UnlinkEntity((sv_gentity_t *)player);
	VectorCopy(origin, ps->origin);
	ps->origin[2] += 1;
	ps->eflags ^= EF_TELEPORT_BIT;
	SetClientViewAngle(player, angles);
	BG_PlayerStateToEntityState(ps, &player->s, 1);
	VectorCopy(ps->origin, player->r.current_origin);
	if (linked)
		SV_LinkEntity((sv_gentity_t *)player);
}
