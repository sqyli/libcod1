// libcod1 engine: the player methods (the 46 at 0x20055a90, 0x2001a890..0x2001d0e0): weapons and ammo,
// weapon slots, buttons, menus, chat, client cvars, clones, spawning.
#include "g_local.h"
#include "server.h"
#include <stdio.h>
#include <string.h>

#define BUTTON_USE_BIT 0x40
#define BUTTON_MELEE_BIT 0x20

// the methods' entity: a player (the DLL takes the plain number)
static gentity_t *player(int n)
{
	if ((unsigned)n >= MAX_GENTITIES)
		Scr_Error("%i is not a valid entity number", n);
	if (!g_entities[n].client)
		Scr_Error("entity %i is not a player", n);
	return &g_entities[n];
}

static playerstate_t *ps_of(gentity_t *e) { return &e->client->ps.ps; }
static int has(const playerstate_t *ps, int w) { return (ps->weapons[w >> 5] >> (w & 31)) & 1; }
static int weapon_param(unsigned i) { return G_GetWeaponIndexForName(Scr_GetString(i)) & 0xff; }

static void PlayerCmd_giveWeapon(int n) // 0x2001a890: with its start ammo (the clip filled when new)
{
	gentity_t *e = player(n);
	playerstate_t *ps = ps_of(e);
	int w = weapon_param(0), had = has(ps, w);
	if (!BG_GetEmptySlotForWeapon(ps, w))
		Scr_ParamError(0, "Can not give player weapon without having an empty weapon slot\n");
	BG_GivePlayerWeapon(ps, w);
	int need = bg_weapons[w].start_ammo - ps->ammo[bg_weapons[w].ammo_index];
	if (need > 0)
		Add_Ammo(e, w, need, !had);
}

static void PlayerCmd_takeWeapon(int n) // 0x2001a990
{
	playerstate_t *ps = ps_of(player(n));
	int w = weapon_param(0);
	ps->ammo[bg_weapons[w].ammo_index] = 0;
	ps->ammoclip[bg_weapons[w].clip_index] = 0;
	BG_TakePlayerWeapon(ps, w);
}

static void PlayerCmd_takeAllWeapons(int n) // 0x2001aa40
{
	playerstate_t *ps = ps_of(player(n));
	ps->weapon = 0;
	for (int i = 1; i <= bg_num_weapons; i++) {
		ps->ammo[bg_weapons[i].ammo_index] = 0;
		ps->ammoclip[bg_weapons[i].clip_index] = 0;
		BG_TakePlayerWeapon(ps, i);
	}
}

static void PlayerCmd_getCurrentWeapon(int n) // 0x2001ab10
{
	playerstate_t *ps = ps_of(player(n));
	Scr_AddString(ps->weapon > 0 ? bg_weapons[ps->weapon].name : "none");
}

static void PlayerCmd_hasWeapon(int n) { Scr_AddBool(has(ps_of(player(n)), weapon_param(0))); } // 0x2001aba0

static void PlayerCmd_switchToWeapon(int n) // 0x2001ac50
{
	gentity_t *e = player(n);
	int w = weapon_param(0);
	if (!has(ps_of(e), w)) {
		Scr_AddBool(0);
		return;
	}
	SV_SendServerCommand(&sv.clients[n], 1, "a %i", w);
	Scr_AddBool(1);
}

static void PlayerCmd_giveStartAmmo(int n) // 0x2001ad30
{
	gentity_t *e = player(n);
	playerstate_t *ps = ps_of(e);
	int w = weapon_param(0);
	if (!has(ps, w))
		return;
	int need = bg_weapons[w].start_ammo - ps->ammo[bg_weapons[w].ammo_index];
	if (need > 0)
		Add_Ammo(e, w, need, 0);
}

static void PlayerCmd_giveMaxAmmo(int n) // 0x2001adf0
{
	gentity_t *e = player(n);
	playerstate_t *ps = ps_of(e);
	int w = weapon_param(0);
	if (!has(ps, w))
		return;
	int a = bg_weapons[w].ammo_index, need = bg_ammo_max[a] - ps->ammo[a];
	if (need > 0)
		Add_Ammo(e, w, need, 0);
}

// 0x2001aeb0 / 0x2001afc0: the reserve over the start / the max ammo; 1 without the weapon or a total
static void fraction(int n, int max)
{
	playerstate_t *ps = ps_of(player(n));
	int w = weapon_param(0);
	if (!has(ps, w)) {
		Scr_AddFloat(1.0f);
		return;
	}
	int a = bg_weapons[w].ammo_index, total = max ? bg_ammo_max[a] : bg_weapons[w].start_ammo, have = ps->ammo[a];
	if (total < 1) {
		Scr_AddFloat(1.0f);
		return;
	}
	Scr_AddFloat(have < 1 ? 0.0f : (float)((double)have / total));
}

static void PlayerCmd_getFractionStartAmmo(int n) { fraction(n, 0); }
static void PlayerCmd_getFractionMaxAmmo(int n) { fraction(n, 1); }

static void PlayerCmd_setOrigin(int n) // 0x2001b0d0: 1 above it, the teleport bit flipped
{
	gentity_t *e = player(n);
	playerstate_t *ps = ps_of(e);
	float v[3];
	Scr_GetVector(0, v);
	SV_UnlinkEntity((sv_gentity_t *)e);
	VectorCopy(v, ps->origin);
	ps->origin[2] += 1.0f;
	ps->eflags ^= EF_TELEPORT_BIT;
	BG_PlayerStateToEntityState(ps, &e->s, 1);
	VectorCopy(ps->origin, e->r.current_origin);
	SV_LinkEntity((sv_gentity_t *)e);
}

static void PlayerCmd_setPlayerAngles(int n) // 0x2001b1d0
{
	gentity_t *e = player(n);
	float a[3];
	Scr_GetVector(0, a);
	SetClientViewAngle(e, a);
}

static void PlayerCmd_useButtonPressed(int n) { Scr_AddInt((player(n)->client->buttons & BUTTON_USE_BIT) != 0); }
static void PlayerCmd_attackButtonPressed(int n) { Scr_AddInt((player(n)->client->buttons & BUTTON_ATTACK) != 0); }
static void PlayerCmd_meleeButtonPressed(int n) { Scr_AddInt((player(n)->client->buttons & BUTTON_MELEE_BIT) != 0); }
static void PlayerCmd_isOnGround(int n) { Scr_AddInt(ps_of(player(n))->ground_entity_num != ENTITYNUM_NONE); }

static void PlayerCmd_pingPlayer(int n) // 0x2001b450: on its team's compass for 3 s
{
	gentity_t *e = player(n);
	ps_of(e)->eflags |= EF_PING;
	e->client->ping_time = level.time + 3000;
}

static void PlayerCmd_setViewModel(int n) { player(n)->client->sess.viewmodel = G_ModelIndex(Scr_GetString(0)); }
static void PlayerCmd_getViewModel(int n)
{
	Scr_AddString(SV_GetConfigstringConst(CS_MODELS + player(n)->client->sess.viewmodel));
}

// sayall 0x2001cf60 / sayteam 0x2001d020: the parameters as a chat message
static void say(int n, int team)
{
	gentity_t *e = player(n);
	char text[1024];
	text[0] = 0x14;
	Scr_ConstructMessageString(0, text + 1, sizeof text - 1, 5);
	G_Say(e, NULL, team, text);
}

static void PlayerCmd_sayAll(int n) { say(n, 0); }
static void PlayerCmd_sayTeam(int n) { say(n, 1); }

// allowcomplaint 0x2001b5d0: the player may complain about other (20.5 s; not about a local client)
static void PlayerCmd_allowComplaint(int n)
{
	gentity_t *e = player(n), *other = Scr_GetEntity(0);
	if (e == other)
		return;
	if (other->client->sess.local_client) {
		SV_SendServerCommand(&sv.clients[n], 1, "m -4");
		return;
	}
	SV_SendServerCommand(&sv.clients[n], 1, "m %i", other->s.number);
	e->client->sess.complaint_client = other->s.client_num;
	e->client->sess.complaint_end_time = level.time + 20500;
}

static void PlayerCmd_showScoreboard(int n) { DeathmatchScoreboardMessage(player(n)); }

static void PlayerCmd_setSpawnWeapon(int n) // 0x2001b780
{
	playerstate_t *ps = ps_of(player(n));
	int w = weapon_param(0);
	if (!has(ps, w))
		return;
	ps->weapon = w;
	ps->weapon_state = 0;
}

static void PlayerCmd_dropItem(int n) // 0x2001b830: a weapon (from [tag], default tag_weapon_right) or an item
{
	gentity_t *e = player(n), *d;
	const char *name = Scr_GetString(0);
	int w = G_GetWeaponIndexForName(name) & 0xff;
	if (!w) {
		gitem_t *it = BG_FindItem(name);
		if (!it) {
			Scr_AddUndefined();
			return;
		}
		d = Drop_Item(e, it, 0, 0);
	} else
		d = Drop_Weapon(e, w, Scr_GetNumParam() < 2 ? "tag_weapon_right" : Scr_GetString(1));
	if (d)
		Scr_AddEntity(d);
	else
		Scr_AddUndefined();
}

static void PlayerCmd_suicide(int n) // 0x2001be40
{
	gentity_t *e = player(n);
	e->flags &= ~FL_GODMODE;
	e->health = 0;
	ps_of(e)->stats[STAT_HEALTH] = 0;
	player_die(e, e, e, 100000, MOD_SUICIDE, 0, NULL, HITLOC_NONE);
}

// openmenu 0x2001bee0 / openmenunomouse 0x2001bf90: a precached menu; 0 while not connected
static void open_menu(int n, const char *fmt)
{
	gentity_t *e = player(n);
	if (e->client->sess.connected != CON_CONNECTED) {
		Scr_AddInt(0);
		return;
	}
	SV_SendServerCommand(&sv.clients[n], 1, fmt, GScr_GetScriptMenuIndex(Scr_GetString(0)));
	Scr_AddInt(1);
}

static void PlayerCmd_openMenu(int n) { open_menu(n, "t %i"); }
static void PlayerCmd_openMenuNoMouse(int n) { open_menu(n, "t %i 1"); }
static void PlayerCmd_closeMenu(int n) { SV_SendServerCommand(&sv.clients[n], 1, "u"); }
static void PlayerCmd_freezeControls(int n) { player(n)->client->frozen = Scr_GetBool(0); }

static void PlayerCmd_setReverb(int n) // 0x2001cd70: (roomtype, [wetlevel 0.5], [fadetime 0])
{
	player(n);
	float wet = 0.5f, fade = 0;
	switch (Scr_GetNumParam()) {
	case 3:
		fade = Scr_GetFloat(2);
		// fallthrough
	case 2:
		wet = Scr_GetFloat(1);
		// fallthrough
	case 1:
		break;
	default:
		Scr_Error("USAGE: player setReverb(\"roomtype\", wetlevel = 0.5, fadetime = 1);\nwetlevel is a float from 0 (no "
			  "effect) to 1 (full effect), fadetime is in sec and just modifies wetlevel\n");
	}
	char cmd[1100];
	snprintf(cmd, sizeof cmd, "r \"%s\" %s %s", Scr_GetString(0), Q_MsvcFloat(wet, 6, 1), Q_MsvcFloat(fade, 6, 1));
	SV_SendServerCommand(&sv.clients[n], 1, "%s", cmd);
}

// a weapon slot by name: primary, primaryb, pistol, grenade, smokegrenade ("none" isn't one)
static const char *const slot_names[WEAPSLOT_COUNT] = {"none", "primary", "primaryb", "pistol", "grenade", "smokegrenade"};

static int slot_param(unsigned i)
{
	uint16_t s = Scr_GetConstString(i);
	const char *name = SL_ConvertToString(s);
	for (int k = 1; k < WEAPSLOT_COUNT; k++)
		if (!Q_stricmp(name, slot_names[k]))
			return k;
	char msg[256];
	snprintf(msg, sizeof msg,
		 "Unknown weaponslot name %s. Valid weaponslots are \"primary\", \"primaryb\", \"pistol\", \"grenade\", and "
		 "\"smokegrenade\"",
		 SL_ConvertToString(s));
	Scr_ParamError(i, msg);
}

static void PlayerCmd_getWeaponSlotWeapon(int n) // 0x2001c080
{
	gentity_t *e = player(n);
	if (e->client->sess.session_state != SESS_STATE_PLAYING) {
		Scr_AddConstString(scr_const.none);
		return;
	}
	int w = ps_of(e)->weaponslots[slot_param(0)];
	if (!w)
		Scr_AddConstString(scr_const.none);
	else
		Scr_AddString(bg_weapons[w].name);
}

// setweaponslotweapon 0x2001c1a0: the slot's weapon replaced ("none": emptied); a primary given
// for primaryb while primary is empty moves over
static void PlayerCmd_setWeaponSlotWeapon(int n)
{
	playerstate_t *ps = ps_of(player(n));
	int slot = slot_param(0), w = 0;
	const char *name = Scr_GetString(1);
	if (!name || Q_stricmp(name, "none")) {
		w = G_GetWeaponIndexForName(name) & 0xff;
		char msg[256];
		if (!w) {
			snprintf(msg, sizeof msg, "Unknown weapon %s.", name);
			Scr_ParamError(1, msg);
		}
		int ws = bg_weapons[w].weapon_slot;
		if (ws != slot && ((ws != WEAPSLOT_PRIMARY && ws != WEAPSLOT_PRIMARYB) ||
				   (slot != WEAPSLOT_PRIMARY && slot != WEAPSLOT_PRIMARYB))) {
			snprintf(msg, sizeof msg, "Weapon %s goes in the %s weaponslot, not the %s weaponslot.", name, slot_names[ws],
				 slot_names[slot]);
			Scr_ParamError(1, msg);
		}
	}
	if (ps->weaponslots[slot])
		BG_TakePlayerWeapon(ps, ps->weaponslots[slot]);
	if (!w)
		return;
	int move = slot == WEAPSLOT_PRIMARYB && !ps->weaponslots[WEAPSLOT_PRIMARY];
	BG_GivePlayerWeapon(ps, w);
	if (move) {
		ps->weaponslots[WEAPSLOT_PRIMARYB] = ps->weaponslots[WEAPSLOT_PRIMARY];
		ps->weaponslots[WEAPSLOT_PRIMARY] = 0;
	}
}

// the slot's ammo: the reserve, a clip-only weapon's clip (0x2001c360 / 0x2001c4a0)
static void PlayerCmd_getWeaponSlotAmmo(int n)
{
	gentity_t *e = player(n);
	if (e->client->sess.session_state != SESS_STATE_PLAYING) {
		Scr_AddInt(0);
		return;
	}
	playerstate_t *ps = ps_of(e);
	int w = ps->weaponslots[slot_param(0)];
	if (!w)
		Scr_AddInt(0);
	else if (bg_weapons[w].clip_only)
		Scr_AddInt(ps->ammoclip[bg_weapons[w].clip_index]);
	else
		Scr_AddInt(ps->ammo[bg_weapons[w].ammo_index]);
}

static void PlayerCmd_setWeaponSlotAmmo(int n)
{
	playerstate_t *ps = ps_of(player(n));
	int slot = slot_param(0), v = Scr_GetInt(1), w = ps->weaponslots[slot];
	if (!w)
		return;
	const weapon_info_t *wi = &bg_weapons[w];
	if (wi->clip_only) {
		if (!wi->clip_index)
			return;
		ps->ammoclip[wi->clip_index] = v < 0 ? 0 : v > bg_ammo_clip_sizes[wi->clip_index] ? bg_ammo_clip_sizes[wi->clip_index] : v;
	} else {
		if (!wi->ammo_index)
			return;
		ps->ammo[wi->ammo_index] = v < 0 ? 0 : v > bg_ammo_max[wi->ammo_index] ? bg_ammo_max[wi->ammo_index] : v;
	}
}

// the slot's clip (0x2001c5f0 / 0x2001c720)
static void PlayerCmd_getWeaponSlotClipAmmo(int n)
{
	gentity_t *e = player(n);
	if (e->client->sess.session_state != SESS_STATE_PLAYING) {
		Scr_AddInt(0);
		return;
	}
	playerstate_t *ps = ps_of(e);
	int w = ps->weaponslots[slot_param(0)];
	Scr_AddInt(w && bg_weapons[w].clip_index ? ps->ammoclip[bg_weapons[w].clip_index] : 0);
}

static void PlayerCmd_setWeaponSlotClipAmmo(int n)
{
	playerstate_t *ps = ps_of(player(n));
	int slot = slot_param(0), v = Scr_GetInt(1), w = ps->weaponslots[slot];
	if (!w)
		return;
	int c = bg_weapons[w].clip_index;
	if (!c)
		return;
	if (v < 0)
		v = 0;
	if (v > bg_ammo_clip_sizes[c])
		v = bg_ammo_clip_sizes[c];
	ps->ammoclip[c] = v;
}

static void PlayerCmd_iprintln(int n) { Scr_MakeGameMessage(n, "f"); }
static void PlayerCmd_iprintlnbold(int n) { Scr_MakeGameMessage(n, "g"); }

static void PlayerCmd_spawn(int n) // 0x2001c870
{
	gentity_t *e = player(n);
	float origin[3], angles[3];
	Scr_GetVector(0, origin);
	Scr_GetVector(1, angles);
	ClientSpawn(e, origin, angles);
}

static void PlayerCmd_setEnterTime(int n) { player(n)->client->sess.enter_time = Scr_GetInt(0); }

static void clone_think(gentity_t *e) { e->s.eflags &= ~EF_CORPSE_POSE; } // 0x2001c970

// cloneplayer 0x2001c980: a corpse in the player's pose falling from where the player is
static void PlayerCmd_clonePlayer(int n)
{
	gentity_t *e = player(n), *body = G_SpawnPlayerClone();
	playerstate_t *ps = ps_of(e);
	body->s.client_num = ps->client_num;
	body->s.eflags = (ps->eflags & ~EF_TELEPORT_BIT) | (body->s.eflags & EF_TELEPORT_BIT) | EF_CORPSE_POSE;
	body->s.pos = (trajectory_t){TR_GRAVITY, level.time, 0, {0}, {0}};
	VectorCopy(e->r.current_origin, body->s.pos.base);
	VectorCopy(ps->velocity, body->s.pos.delta);
	VectorCopy(e->r.current_origin, body->r.current_origin);
	body->s.apos = (trajectory_t){TR_STATIONARY, 0, 0, {0}, {0}};
	VectorCopy(e->r.current_angles, body->s.apos.base);
	VectorCopy(e->r.current_angles, body->r.current_angles);
	body->s.etype = ET_PLAYER_CORPSE;
	body->physics_object = 1;
	body->s.ground_entity_num = ENTITYNUM_NONE;
	body->r.svflags = 0x200;
	VectorCopy(e->r.mins, body->r.mins);
	VectorCopy(e->r.maxs, body->r.maxs);
	VectorCopy(e->r.absmin, body->r.absmin);
	VectorCopy(e->r.absmax, body->r.absmax);
	body->s.legs_anim = ps->legs_anim;
	body->s.torso_anim = ps->torso_anim;
	body->clipmask = 0x10001;
	SV_LinkEntity((sv_gentity_t *)body);
	body->nextthink = level.time + 250;
	body->think = clone_think;
	Scr_AddEntity(body);
}

// setclientcvar 0x2001cbd0: quotes become apostrophes, other non-ASCII a dot
static void PlayerCmd_setClientCvar(int n)
{
	player(n);
	const char *name = Scr_GetString(0), *v;
	char buf[1024], out[1024];
	if (Scr_GetType(1) == VAR_ISTRING) {
		Scr_ConstructMessageString(1, buf, sizeof buf, 4);
		v = buf;
	} else
		v = Scr_GetString(1);
	int i;
	for (i = 0; i < (int)sizeof out - 1 && v[i]; i++) {
		uint8_t c = (uint8_t)v[i];
		if (c == 0x92)
			c = '\'';
		else if (c > 0x7f)
			c = '.';
		out[i] = c == '"' ? '\'' : (char)c;
	}
	out[i] = 0;
	SV_SendServerCommand(&sv.clients[n], 1, "v %s \"%s\"", name, out);
}

static void PlayerCmd_isLookingAt(int n) // 0x2001ce40: the trigger_lookat looked at
{
	gentity_t *e = player(n), *other = Scr_GetEntity(0);
	Scr_AddBool(e->client->lookat_ent == other);
}

static void PlayerCmd_playLocalSound(int n) // 0x2001cef0
{
	player(n);
	SV_SendServerCommand(&sv.clients[n], 0, "s %i", G_SoundAliasIndex(Scr_GetString(0)) & 0xff);
}

static const scr_method_def_t player_methods[] = {
	{"giveweapon", PlayerCmd_giveWeapon}, {"takeweapon", PlayerCmd_takeWeapon},
	{"takeallweapons", PlayerCmd_takeAllWeapons}, {"getcurrentweapon", PlayerCmd_getCurrentWeapon},
	{"hasweapon", PlayerCmd_hasWeapon}, {"switchtoweapon", PlayerCmd_switchToWeapon},
	{"givestartammo", PlayerCmd_giveStartAmmo}, {"givemaxammo", PlayerCmd_giveMaxAmmo},
	{"getfractionstartammo", PlayerCmd_getFractionStartAmmo}, {"getfractionmaxammo", PlayerCmd_getFractionMaxAmmo},
	{"setorigin", PlayerCmd_setOrigin}, {"setplayerangles", PlayerCmd_setPlayerAngles},
	{"usebuttonpressed", PlayerCmd_useButtonPressed}, {"attackbuttonpressed", PlayerCmd_attackButtonPressed},
	{"meleebuttonpressed", PlayerCmd_meleeButtonPressed}, {"isonground", PlayerCmd_isOnGround},
	{"pingplayer", PlayerCmd_pingPlayer}, {"setviewmodel", PlayerCmd_setViewModel},
	{"getviewmodel", PlayerCmd_getViewModel}, {"sayall", PlayerCmd_sayAll}, {"sayteam", PlayerCmd_sayTeam},
	{"allowcomplaint", PlayerCmd_allowComplaint}, {"showscoreboard", PlayerCmd_showScoreboard},
	{"setspawnweapon", PlayerCmd_setSpawnWeapon}, {"dropitem", PlayerCmd_dropItem},
	{"finishplayerdamage", PlayerCmd_finishPlayerDamage}, {"suicide", PlayerCmd_suicide},
	{"openmenu", PlayerCmd_openMenu}, {"openmenunomouse", PlayerCmd_openMenuNoMouse},
	{"closemenu", PlayerCmd_closeMenu}, {"freezecontrols", PlayerCmd_freezeControls},
	{"setreverb", PlayerCmd_setReverb}, {"getweaponslotweapon", PlayerCmd_getWeaponSlotWeapon},
	{"setweaponslotweapon", PlayerCmd_setWeaponSlotWeapon}, {"getweaponslotammo", PlayerCmd_getWeaponSlotAmmo},
	{"setweaponslotammo", PlayerCmd_setWeaponSlotAmmo}, {"getweaponslotclipammo", PlayerCmd_getWeaponSlotClipAmmo},
	{"setweaponslotclipammo", PlayerCmd_setWeaponSlotClipAmmo}, {"iprintln", PlayerCmd_iprintln},
	{"iprintlnbold", PlayerCmd_iprintlnbold}, {"spawn", PlayerCmd_spawn}, {"setentertime", PlayerCmd_setEnterTime},
	{"cloneplayer", PlayerCmd_clonePlayer}, {"setclientcvar", PlayerCmd_setClientCvar},
	{"islookingat", PlayerCmd_isLookingAt}, {"playlocalsound", PlayerCmd_playLocalSound},
};

// Player_GetMethod 0x2001d0e0
const scr_method_def_t *Player_GetMethod(const char **name)
{
	return Scr_FindMethodIn(player_methods, sizeof player_methods / sizeof *player_methods, name);
}
