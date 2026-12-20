// libcod1 engine: the game module's entry points, cvars and frame (g_main_mp.c; vmMain 0x20024f40,
// G_InitGame 0x20025dd0, G_RunFrame 0x20026b20).
#include "g_local.h"
#include "server.h"
#include <SDL3/SDL_iostream.h>
#include <SDL3/SDL_timer.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

level_locals_t level;
gentity_t g_entities[MAX_GENTITIES];
gclient_t g_clients[MAX_CLIENTS];
float g_player_mins[3], g_player_maxs[3];

#define G_CVAR_DEFINE(n) vmcvar_t n;
G_CVARS(G_CVAR_DEFINE)

// the DLL's table (0x20069dc8, 71 entries); track: changes announced to everyone
static struct {
	vmcvar_t *vc;
	const char *name, *value;
	int flags, modification_count, track;
} cvar_table[] = {
	{&sv_cheats, "sv_cheats", "", 0},
	{NULL, "gamename", "main", CVAR_SERVERINFO | CVAR_ROM},
	{NULL, "gamedate", "Oct  8 2003", CVAR_ROM},
	{NULL, "sv_mapname", "", CVAR_SERVERINFO | CVAR_ROM},
	{&g_gametype, "g_gametype", "dm", CVAR_SERVERINFO | CVAR_LATCH},
	{&sv_maxclients, "sv_maxclients", "20", CVAR_ARCHIVE | CVAR_SERVERINFO | CVAR_LATCH},
	{&g_synchronousClients, "g_synchronousClients", "0", CVAR_SYSTEMINFO},
	{&g_intermissionDelay, "g_intermissionDelay", "1000", 0},
	{&g_log, "g_log", "games_mp.log", CVAR_ARCHIVE},
	{&g_logSync, "g_logSync", "0", CVAR_ARCHIVE},
	{&g_password, "g_password", "", 0},
	{&g_banIPs, "g_banIPs", "", CVAR_ARCHIVE},
	{&dedicated, "dedicated", "0", 0},
	{&g_speed, "g_speed", "190", 0, 0, 1},
	{&g_gravity, "g_gravity", "800", 0, 0, 1},
	{&g_knockback, "g_knockback", "1000", 0, 0, 1},
	{&g_weaponrespawn, "g_weaponrespawn", "5", 0, 0, 1},
	{&g_weaponAmmoPools, "g_weaponAmmoPools", "0", 0, 0, 1},
	{&g_inactivity, "g_inactivity", "0", 0, 0, 1},
	{&g_debugMove, "g_debugMove", "0", 0},
	{&g_debugProneCheck, "g_debugProneCheck", "0", 0},
	{&g_debugProneCheckDepthCheck, "g_debugProneCheckDepthCheck", "1", 0},
	{&g_debugDamage, "g_debugDamage", "0", CVAR_CHEAT},
	{&g_debugAlloc, "g_debugAlloc", "0", 0},
	{&g_debugBullets, "g_debugBullets", "0", CVAR_CHEAT},
	{&g_motd, "g_motd", "", 0},
	{&g_allowVote, "g_allowVote", "1", 0},
	{&g_listEntity, "g_listEntity", "0", 0},
	{&g_complaintlimit, "g_complaintlimit", "3", CVAR_ARCHIVE, 0, 1},
	{&g_voiceChatsAllowed, "g_voiceChatsAllowed", "4", CVAR_ARCHIVE},
	{&developer, "developer", "0", CVAR_TEMP},
	{&g_ScoresBanner_Allies, "g_ScoresBanner_Allies", "gfx/hud/hud@mpflag_american.tga", CVAR_CONFIGSTRING},
	{&g_ScoresBanner_Axis, "g_ScoresBanner_Axis", "gfx/hud/hud@mpflag_german.tga", CVAR_CONFIGSTRING},
	{&g_ScoresBanner_None, "g_ScoresBanner_None", "gfx/hud/hud@mpflag_none.tga", CVAR_CONFIGSTRING},
	{&g_ScoresBanner_Spectators, "g_ScoresBanner_Spectators", "gfx/hud/hud@mpflag_spectator.tga", CVAR_CONFIGSTRING},
	{&g_TeamName_Allies, "g_TeamName_Allies", "GAME_ALLIES", CVAR_CONFIGSTRING},
	{&g_TeamName_Axis, "g_TeamName_Axis", "GAME_AXIS", CVAR_CONFIGSTRING},
	{&g_TeamColor_Allies, "g_TeamColor_Allies", "0.5 0.5 1", CVAR_CONFIGSTRING},
	{&g_TeamColor_Axis, "g_TeamColor_Axis", "1 0.5 0.5", CVAR_CONFIGSTRING},
	{&g_smoothClients, "g_smoothClients", "1", 0},
	{&pmove_fixed, "pmove_fixed", "0", CVAR_SYSTEMINFO},
	{&pmove_msec, "pmove_msec", "8", CVAR_SYSTEMINFO},
	{&g_scriptMainMenu, "g_scriptMainMenu", "", 0},
	{&bg_viewheight_standing, "bg_viewheight_standing", "60", CVAR_CONFIGSTRING},
	{&bg_viewheight_crouched, "bg_viewheight_crouched", "40", CVAR_CONFIGSTRING},
	{&bg_viewheight_prone, "bg_viewheight_prone", "11", CVAR_CONFIGSTRING},
	{&bg_duck2prone_time, "bg_duck2prone_time", "400", CVAR_CONFIGSTRING},
	{&bg_prone2duck_time, "bg_prone2duck_time", "400", CVAR_CONFIGSTRING},
	{&bg_ladder_yawcap, "bg_ladder_yawcap", "100", CVAR_CONFIGSTRING},
	{&bg_prone_yawcap, "bg_prone_yawcap", "85", CVAR_CONFIGSTRING},
	{&bg_prone_softyawedge, "bg_prone_softyawedge", "1", CVAR_CONFIGSTRING},
	{&bg_foliagesnd_minspeed, "bg_foliagesnd_minspeed", "40", CVAR_CONFIGSTRING},
	{&bg_foliagesnd_maxspeed, "bg_foliagesnd_maxspeed", "180", CVAR_CONFIGSTRING},
	{&bg_foliagesnd_slowinterval, "bg_foliagesnd_slowinterval", "1500", CVAR_CONFIGSTRING},
	{&bg_foliagesnd_fastinterval, "bg_foliagesnd_fastinterval", "500", CVAR_CONFIGSTRING},
	{&bg_foliagesnd_resetinterval, "bg_foliagesnd_resetinterval", "500", CVAR_CONFIGSTRING},
	{&bg_fallDamageMinHeight, "bg_fallDamageMinHeight", "256", CVAR_SYSTEMINFO | CVAR_CHEAT},
	{&bg_fallDamageMaxHeight, "bg_fallDamageMaxHeight", "480", CVAR_SYSTEMINFO | CVAR_CHEAT},
	{&bg_debugWeaponAnim, "bg_debugWeaponAnim", "0", CVAR_CHEAT},
	{&bg_debugWeaponState, "bg_debugWeaponState", "0", CVAR_CHEAT},
	{&g_bounds_width, "g_bounds_width", "30", CVAR_CHEAT},
	{&g_bounds_height_standing, "g_bounds_height_standing", "70", CVAR_CHEAT},
	{&g_no_script_spam, "g_no_script_spam", "0", 0},
	{&g_debugShowHit, "g_debugShowHit", "0", CVAR_CHEAT},
	{&g_debugLocDamage, "g_debugLocDamage", "0", CVAR_CHEAT},
	{&g_debuganim, "g_debuganim", "0", CVAR_CHEAT},
	{&bg_swingSpeed, "bg_swingSpeed", "0.2", CVAR_CHEAT},
	{&g_useGear, "g_useGear", "1", CVAR_ARCHIVE | CVAR_LATCH},
	{&cl_languagewarnings, "cl_languagewarnings", "0", 0},
	{&cl_languagewarningsaserrors, "cl_languagewarningsaserrors", "0", 0},
	{&g_dumpAnims, "g_dumpAnims", "-1", CVAR_CHEAT},
};

// trap_Cvar_Register / trap_Cvar_Update (the engine's 0x439a00 / 0x439a40)
void G_CvarUpdate(vmcvar_t *vc)
{
	cvar_t *v = vc->cvar;
	if (v->modification_count == vc->modification_count)
		return;
	vc->modification_count = v->modification_count;
	if (strlen(v->string) + 1 > sizeof vc->string)
		Com_Error("Cvar_Update: src %s length %zu exceeds MAX_CVAR_VALUE_STRING", v->string, strlen(v->string));
	SDL_strlcpy(vc->string, v->string, sizeof vc->string);
	vc->value = v->value;
	vc->integer = v->integer;
}

void G_CvarRegister(vmcvar_t *vc, const char *name, const char *value, int flags)
{
	cvar_t *v = Cvar_Get(name, value, flags);
	if (!vc)
		return;
	vc->cvar = v;
	vc->modification_count = -1;
	G_CvarUpdate(vc);
}

static void G_RegisterCvars(void)
{
	for (size_t i = 0; i < sizeof cvar_table / sizeof *cvar_table; i++) {
		G_CvarRegister(cvar_table[i].vc, cvar_table[i].name, cvar_table[i].value, cvar_table[i].flags);
		if (cvar_table[i].vc)
			cvar_table[i].modification_count = cvar_table[i].vc->modification_count;
	}
	if (!Scr_IsValidGameType(g_gametype.string)) {
		G_Printf("g_gametype %s is not a valid gametype, defaulting to dm\n", g_gametype.string);
		Cvar_Set("g_gametype", "dm");
		G_CvarUpdate(&g_gametype);
	}
}

static void G_UpdateCvars(void)
{
	for (size_t i = 0; i < sizeof cvar_table / sizeof *cvar_table; i++) {
		vmcvar_t *vc = cvar_table[i].vc;
		if (!vc)
			continue;
		G_CvarUpdate(vc);
		if (cvar_table[i].modification_count == vc->modification_count)
			continue;
		cvar_table[i].modification_count = vc->modification_count;
		if (cvar_table[i].track)
			SV_SendServerCommand(NULL, 0, "e \"GAME_SERVER\x15: %s \x14GAME_CHANGEDTO\x15 %s\"", cvar_table[i].name, vc->string);
	}
}

// -- prints

void G_Printf(const char *fmt, ...)
{
	char text[1024];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(text, sizeof text, fmt, ap);
	va_end(ap);
	Com_Printf("%s", text);
}

// G_DPrintf 0x200262e0: only with developer (the engine's Com_DPrintf)
void G_DPrintf(const char *fmt, ...)
{
	char text[1024];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(text, sizeof text, fmt, ap);
	va_end(ap);
	Com_DPrintf("%s", text);
}

void G_Error(const char *fmt, ...)
{
	char text[1024];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(text, sizeof text, fmt, ap);
	va_end(ap);
	Com_Error("%s", text);
}

// G_LogPrintf 0x20026610: "mmm:ss " then the text, to the log only
void G_LogPrintf(const char *fmt, ...)
{
	char text[1024];
	int sec = level.time / 1000;
	snprintf(text, sizeof text, "%3i:%i%i ", sec / 60, sec % 60 / 10, sec % 60 % 10);
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(text + 7, sizeof text - 7, fmt, ap);
	va_end(ap);
	if (level.log_file) {
		SDL_WriteIO(level.log_file, text, strlen(text));
		if (g_logSync.integer)
			SDL_FlushIO(level.log_file);
	}
}

// -- init / shutdown

static void G_FreeEntities(void)
{
	for (int i = 0; i < level.num_entities; i++)
		if (g_entities[i].inuse)
			G_FreeEntity(&g_entities[i]);
	if (g_entities[ENTITYNUM_WORLD].inuse)
		G_FreeEntity(&g_entities[ENTITYNUM_WORLD]);
}

static void G_UpdatePlayerBounds(void)
{
	g_player_mins[0] = g_player_mins[1] = g_bounds_width.value * -0.5f;
	g_player_maxs[0] = g_player_maxs[1] = g_bounds_width.value * 0.5f;
	g_player_maxs[2] = g_bounds_height_standing.value;
}

static void G_InitGame(int level_time, int random_seed, int restart, int savepersist)
{
	G_Printf("------- Game Initialization -------\n");
	G_Printf("gamename: %s\n", "main");
	G_Printf("gamedate: %s\n", "Oct  8 2003");
	G_SRand((unsigned)random_seed);
	// randomint's generator: the clock (syscall 3); tests' LIBCOD1_PROBE_GAMESEED: LIBCOD1_SV_SEED (tests/probe_seed.gdb on the DLL)
	const char *seed = SDL_getenv("LIBCOD1_PROBE_GAMESEED") ? SDL_getenv("LIBCOD1_SV_SEED") : NULL;
	GScr_SeedRandom(seed ? (unsigned)atoi(seed) : (unsigned)SDL_GetTicks());
	GScr_LoadGameTypeList();
	if (!savepersist)
		G_RegisterCvars();
	G_ProcessIPBans();
	G_UpdatePlayerBounds();
	memset(&level, 0, sizeof level);
	BG_AnimClear();
	level.initializing = 1;
	level.time = level.start_time = level_time;
	if (g_log.string[0]) {
		level.log_file = FS_GameOpenMode(g_log.string, "ab");
		if (!level.log_file)
			G_Printf("WARNING: Couldn't open logfile: %s\n", g_log.string);
		else {
			G_LogPrintf("------------------------------------------------------------\n");
			G_LogPrintf("InitGame: %s\n", Cvar_InfoString(CVAR_SERVERINFO));
		}
	} else
		G_Printf("Not logging to disk.\n");
	G_SetupWeaponInfo();
	GScr_LoadScripts();
	GScr_LoadConsts();
	char cs[MAX_STRING_CHARS];
	SV_GetConfigstring(CS_SCORES, cs, sizeof cs);
	Info_SetValueForKey(cs, "winner", "0");
	SV_SetConfigstring(CS_SCORES, cs);
	memset(g_entities, 0, sizeof g_entities);
	level.gentities = g_entities;
	level.maxclients = sv_maxclients.integer;
	memset(g_clients, 0, sizeof g_clients);
	level.clients = g_clients;
	for (int i = 0; i < level.maxclients; i++)
		g_entities[i].client = &g_clients[i];
	level.num_entities = MAX_CLIENTS + BODY_QUEUE_SIZE;
	level.first_free = level.last_free = NULL;
	G_LocateGameData();
	G_ParseHitLocDmgTable();
	if (!restart)
		G_ClearRegisteredItems();
	G_InitTurrets();
	G_SpawnEntitiesFromString();
	G_FindTeams();
	G_SaveRegisteredItems();
	G_SetFog("0");
	for (int i = 0; i < MAX_OBJECTIVES; i++) {
		memset(&level.objectives[i], 0, sizeof level.objectives[i]);
		level.objectives[i].ent_num = ENTITYNUM_NONE;
	}
	G_Printf("-----------------------------------\n");
	Scr_InitSystem(1, level.time);
	Scr_SetLoading(1);
	Scr_AllocGameVariable();
	Scr_FreeThread(Scr_ExecThread(g_scr.gametype_main, 0));
	if (g_scr.level_main)
		Scr_FreeThread(Scr_ExecThread(g_scr.level_main, 0));
	Scr_FreeThread(Scr_ExecThread(g_scr.gametype_startup, 0));
	level.initializing = 0;
}

// G_ShutdownGame 0x200261b0
static void G_ShutdownGame(int restart)
{
	G_Printf(restart ? "==== RestartGame ====\n" : "==== ShutdownGame ====\n");
	if (level.log_file) {
		G_LogPrintf(restart ? "RestartGame:\n" : "ShutdownGame:\n");
		G_LogPrintf("------------------------------------------------------------\n");
		SDL_CloseIO(level.log_file);
		level.log_file = NULL;
	}
	G_FreeEntities();
	HudElem_DestroyAll();
	if (Scr_IsSystemActive()) {
		if (!level.savepersist)
			SV_FreeClientScriptPers();
		Scr_FreeGameVariable(!level.savepersist);
		Scr_ShutdownSystem();
	}
	Scr_RemoveClassMap();
	BG_FreeClientTrees();
	GScr_FreeScripts();
}

// -- the frame

// CheckVote 0x20026700: a passed vote's command 3 s later; the vote ends at vote_time, early on a majority
static void CheckVote(void)
{
	if (level.vote_execute_time && level.vote_execute_time < level.time) {
		level.vote_execute_time = 0;
		char cmd[MAX_STRING_CHARS + 2];
		snprintf(cmd, sizeof cmd, "%s\n", level.vote_string);
		Cbuf_AddText(cmd);
	}
	if (!level.vote_time)
		return;
	if (level.time - level.vote_time < 0) {
		if (level.vote_yes > level.num_voting_clients / 2) {
			SV_SendServerCommand(NULL, 0, "e \"GAME_VOTEPASSED\"");
			level.vote_execute_time = level.time + 3000;
		} else if (level.vote_no < level.num_voting_clients / 2)
			return;
		else
			SV_SendServerCommand(NULL, 0, "e \"GAME_VOTEFAILED\"");
	} else
		SV_SendServerCommand(NULL, 0, "e \"GAME_VOTEFAILED\"");
	level.vote_time = 0;
	SV_SetConfigstring(CS_VOTE_TIME, "");
}

// 0x200263b0: a scoreboard to everyone at the intermission when the scores changed
static void SendScoreboardMessageToAllIntermissionClients(void)
{
	if (!level.update_scoreboard)
		return;
	for (int i = 0; i < level.maxclients; i++)
		if (g_clients[i].sess.connected == CON_CONNECTED && g_clients[i].ps.ps.pm_type == PM_INTERMISSION)
			DeathmatchScoreboardMessage(&g_entities[i]);
	level.update_scoreboard = 0;
}

// G_XAnimUpdate 0x20026990: every entity's anim time moved on, then each one's notetracks run
// (DObjUpdateServerTime stops at each; the threads run between)
static void G_XAnimUpdate(void)
{
	float dt = (float)((double)level.frame_time * 0.001); // fild * 0.001f on x87
	for (int i = 0; i < level.num_entities; i++)
		if (g_entities[i].inuse)
			SV_DObjInitServerTime(g_entities[i].s.number, dt);
	for (int i = 0; i < level.num_entities; i++) {
		gentity_t *e = &g_entities[i];
		while (e->inuse && !(e->flags & FL_NO_XANIM_UPDATE) && SV_DObjUpdateServerTime(e->s.number, dt, 1))
			Scr_RunCurrentThreads();
	}
}

// G_RunThink 0x200268c0
void G_RunThink(gentity_t *ent)
{
	if (ent->nextthink <= 0 || ent->nextthink > level.time)
		return;
	ent->nextthink = 0;
	if (!ent->think)
		G_Error("NULL ent->think");
	ent->think(ent);
}

// G_RunFrameForEntity 0x20026a10: once a frame
static void G_RunFrameForEntity(gentity_t *ent)
{
	if (ent->last_frame_num == level.framenum)
		return;
	ent->last_frame_num = level.framenum;
	if (!ent->client) {
		if (ent->flags & FL_NOCLIENT)
			ent->s.eflags |= EF_NODRAW;
		else
			ent->s.eflags &= ~EF_NODRAW;
	}
	if (level.time - ent->event_time > EVENT_VALID_MSEC) {
		if (ent->free_after_event) {
			G_FreeEntity(ent);
			return;
		}
		if (ent->unlink_after_event) {
			ent->unlink_after_event = 0;
			SV_UnlinkEntity((sv_gentity_t *)ent);
		}
	}
	if (ent->s.eflags & EF_CAPSULE)
		ent->r.svflags |= SVF_CAPSULE;
	else
		ent->r.svflags &= ~SVF_CAPSULE;
	if (ent->free_after_event)
		return;
	if (ent->s.etype == ET_MISSILE) {
		G_RunMissile(ent);
		return;
	}
	if (ent->s.etype == ET_ITEM) {
		if (ent->tag_info) {
			G_GeneralLink(ent);
			G_RunThink(ent);
		} else
			G_RunItem(ent);
		return;
	}
	if (ent->physics_object) {
		G_RunItem(ent);
		return;
	}
	if (ent->s.etype == ET_SCRIPTMOVER || ent->s.etype == ET_MOVER) {
		G_RunMover(ent);
		return;
	}
	if (ent->client) {
		G_RunClient(ent);
		return;
	}
	G_RunThink(ent);
}

// the triggers' notifies queued by G_TouchTriggers during the frame: each pair notified once a
// pass, threads run between passes until none is left (0x20026b20's first loop)
static void G_RunNotifyWatches(void)
{
	uint8_t marks[MAX_GENTITIES] = {0};
	for (uint8_t pass = 1;; pass++) {
		int again = 0;
		for (int i = 0; i < level.num_notify_watches; i++) {
			notify_watch_t *w = &level.notify_watches[i];
			if (g_entities[w->ent_num].spawn_count == w->spawn_count &&
			    g_entities[w->other_ent_num].spawn_count == w->other_spawn_count) {
				if (marks[w->ent_num] == pass) {
					again = 1;
					continue;
				}
				marks[w->ent_num] = pass;
				Scr_AddEntity(&g_entities[w->other_ent_num]);
				Scr_NotifyNum(w->ent_num, 0, scr_const.trigger, 1);
			}
			*w = level.notify_watches[--level.num_notify_watches]; // done or stale: the last takes its place
			i--;
		}
		Scr_RunCurrentThreads();
		if (!again)
			break;
	}
	level.num_notify_watches = 0;
}

static void G_RunFrame(int level_time)
{
	level.frame_time = level_time - level.time;
	BG_AnimSetTime(level_time, level.frame_time);
	level.framenum++;
	level.previous_time = level.time;
	level.time = level_time;
	G_UpdateCvars();
	G_RunNotifyWatches();
	G_XAnimUpdate();
	Scr_SetTime(level.time);
	if (level.bounds_width != g_bounds_width.value || level.bounds_height != g_bounds_height_standing.value) {
		level.bounds_width = g_bounds_width.value;
		level.bounds_height = g_bounds_height_standing.value;
		G_UpdatePlayerBounds();
		for (int i = 0; i < MAX_CLIENTS; i++) {
			gentity_t *e = &g_entities[i];
			if (!e->inuse)
				continue;
			VectorCopy(g_player_mins, e->r.mins);
			VectorCopy(g_player_maxs, e->r.maxs);
			VectorCopy(e->r.mins, e->client->ps.ps.mins);
			VectorCopy(e->r.maxs, e->client->ps.ps.maxs);
			SV_LinkEntity((sv_gentity_t *)e);
		}
	}
	if (level.viewheight_standing != bg_viewheight_standing.value || level.viewheight_crouched != bg_viewheight_crouched.value ||
	    level.viewheight_prone != bg_viewheight_prone.value) {
		level.viewheight_standing = bg_viewheight_standing.value;
		level.viewheight_crouched = bg_viewheight_crouched.value;
		level.viewheight_prone = bg_viewheight_prone.value;
		for (int i = 0; i < MAX_CLIENTS; i++) {
			gentity_t *e = &g_entities[i];
			if (!e->inuse)
				continue;
			e->client->ps.ps.prone_view_height = bg_viewheight_prone.integer;
			e->client->ps.ps.crouch_view_height = bg_viewheight_crouched.integer;
			e->client->ps.ps.stand_view_height = bg_viewheight_standing.integer;
		}
	}
	for (int i = 0; i < level.num_entities; i++) {
		gentity_t *e = &g_entities[i];
		if (!e->inuse)
			continue;
		if (e->tag_info)
			G_RunFrameForEntity(e->tag_info->parent); // a linked entity follows its parent
		G_RunFrameForEntity(e);
	}
	G_UpdateObjectiveToClients();
	G_UpdateHudElemsToClients();
	for (int i = 0; i < level.maxclients; i++)
		if (g_entities[i].inuse)
			ClientEndFrame(&g_entities[i]);
	CheckTeamStatus();
	CheckVote();
	SendScoreboardMessageToAllIntermissionClients();
	if (g_listEntity.integer) {
		for (int i = 0; i < MAX_GENTITIES; i++)
			G_Printf("%4i: %s\n", i, SL_ConvertToString(g_entities[i].classname));
		Cvar_Set("g_listEntity", "0");
	}
	if (level.registered_items_dirty)
		G_SaveRegisteredItems();
	if (g_dumpAnims.integer >= 0 && g_dumpAnims.integer < MAX_GENTITIES)
		G_DObjDumpAnims(&g_entities[g_dumpAnims.integer]);
}

// -- vmMain's commands

// -- what the player looks at: cursor hints, trigger_lookat

// LocationalTrace priorities by hit location (0x2006a4f8 the bullets', 0x2006a4e4 the flat one)
const uint8_t g_bullet_priority_map[20] = {1, 9, 9, 9, 8, 7, 6, 6, 6, 6, 5, 5, 4, 4, 4, 4, 3, 3};
const uint8_t g_flat_priority_map[20] = {1, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3};

typedef struct {
	gentity_t *ent;
	float score; // lower first
} hint_candidate_t;
static const hint_candidate_t *hint_sort_list;

// 0x200252f0: the score difference truncated, so scores less than 1 apart are equal
static int hint_cmp(const void *a, const void *b)
{
	return (int)((double)hint_sort_list[*(const int *)a].score - hint_sort_list[*(const int *)b].score);
}

// the DLL's qsort of the 8-byte pairs (MSVC's: UI_Qsort over indexes gives the same order)
static void hint_sort(hint_candidate_t *list, int n)
{
	int idx[1024];
	hint_candidate_t tmp[1024];
	for (int i = 0; i < n; i++)
		idx[i] = i, tmp[i] = list[i];
	hint_sort_list = tmp;
	UI_Qsort(idx, n, hint_cmp);
	for (int i = 0; i < n; i++)
		list[i] = tmp[idx[i]];
}

static void abs_center(const gentity_t *e, float c[3])
{
	for (int i = 0; i < 3; i++) {
		c[i] = e->r.absmax[i] + e->r.absmin[i];
		c[i] = c[i] * 0.5f;
	}
}

// G_GetActivateEnt 0x20025310: items and usable entities within 128 units and about 40 degrees of
// the view, nearest and most central first; items the player can't take and those behind a wall
// (a trace to their center, a turret's tag_aim) are moved to the end and not counted
static int G_GetActivateEnt(gentity_t *ent, hint_candidate_t *list)
{
	const playerstate_t *ps = &ent->client->ps.ps;
	float yaw = ps->viewangles[1] * DEG2RAD_F, pitch = ps->viewangles[0] * DEG2RAD_F;
	float sy = (float)sin(yaw), cy = (float)cos(yaw), sp = (float)sin(pitch), cp = (float)cos(pitch);
	float forward[3] = {cp * cy, cp * sy, -sp};
	float eye[3], mins[3], maxs[3];
	G_GetPlayerViewOrigin(ent, eye);
	static const float box[3] = {192, 192, 96};
	for (int i = 0; i < 3; i++)
		mins[i] = eye[i] - box[i], maxs[i] = box[i] + eye[i];
	int touch[1024];
	int num = CM_AreaEntities(mins, maxs, touch, 1024, CONTENTS_ITEM);
	int n = 0, ungrabbable = 0;
	for (int i = 0; i < num; i++) {
		gentity_t *e = &g_entities[touch[i]];
		if (e == ent || (e->s.etype != ET_ITEM && !(e->r.contents & CONTENTS_ITEM)))
			continue;
		float c[3], d[3];
		abs_center(e, c);
		for (int k = 0; k < 3; k++)
			d[k] = c[k] - eye[k];
		float dist = G_VectorNormalize2(d, d);
		if (dist > 128)
			continue;
		float dot = (float)(((double)forward[2] * d[2] + (double)forward[1] * d[1]) + (double)forward[0] * d[0]);
		if (dot <= 0 || dot < 0.76f)
			continue;
		float s = (float)(1.0 - ((double)dot - 0.76f) / 0.24f);
		list[n].score = s * 256;
		if (e->s.etype == ET_ITEM && !BG_CanItemBeGrabbed(&e->s, ps, 0)) {
			ungrabbable++;
			list[n].score += 10000;
		}
		list[n].ent = e;
		list[n].score = dist + list[n].score;
		n++;
	}
	hint_sort(list, n);
	n -= ungrabbable;
	int blocked = 0;
	static const float zero[3];
	for (; blocked < n; blocked++) {
		gentity_t *e = list[blocked].ent;
		float c[3];
		abs_center(e, c);
		if (e->s.etype == ET_TURRET)
			G_DObjGetWorldTagPos(e, "tag_aim", c);
		trace_t tr;
		SV_Trace(&tr, eye, zero, zero, c, ps->client_num, 0x11, 0, 0, NULL, 0);
		if (tr.entity_num != ENTITYNUM_WORLD)
			break;
		list[blocked].score += 100000;
	}
	hint_sort(list, n);
	return n - blocked;
}

// G_CheckForCursorHints 0x20025760: the first candidate with a hint gives it: a trigger_use's own,
// a usable turret, an item (weapon 9 + index or 73 + index when owned, ammo 73 + index, health 7),
// a closed (or swinging-open bit 0x80) door, 5 when it has a key; the entity's setcursorhint
// overrides a found hint. Players stop the search.
void G_CheckForCursorHints(gentity_t *ent)
{
	playerstate_t *ps = &ent->client->ps.ps;
	ps->cursor_hint = ps->cursor_hint_val = 0;
	ps->cursor_hint_ent = ENTITYNUM_NONE;
	if (ent->health <= 0 || ent->active)
		return;
	ps->cursor_hint_string = -1;
	hint_candidate_t list[1024];
	int n = G_GetActivateEnt(ent, list);
	int hint = 0, string = -1;
	for (int i = 0; i < n; i++) {
		gentity_t *e = list[i].ent;
		ps->cursor_hint_ent = e->s.number;
		if (e->s.number == ENTITYNUM_WORLD) { // never: the world isn't a candidate
			if (ps->cursor_hint_surface_flags & 8 && !(ps->pm_flags & PMF_LADDER))
				hint = 8;
			goto done;
		}
		if (e->client)
			goto done;
		switch (e->s.etype) {
		case ET_GENERAL:
			if (e->classname == scr_const.trigger_use && (hint = e->s.dmg_flags) && e->s.scale != 0xff)
				string = e->s.scale;
			break;
		case ET_TURRET:
			if (!G_IsTurretUsable(e, ent))
				continue;
			hint = 6;
			if (bg_weapons[e->s.weapon].use_hint_string[0])
				string = bg_weapons[e->s.weapon].use_hint_index;
			break;
		case ET_ITEM: {
			const gitem_t *it = e->item;
			if (it->type == IT_WEAPON)
				hint = it->tag + (ps->weapons[it->tag >> 5] & 1u << (it->tag & 31) ? 73 : 9);
			else if (it->type == IT_AMMO)
				hint = it->tag + 73;
			else if (it->type == IT_HEALTH)
				hint = 7;
			break;
		}
		case ET_MOVER: {
			int closed, opening;
			if (e->classname == scr_const.func_door_rotating)
				closed = e->mover_state == 7, opening = e->mover_state == 8;
			else if (e->classname == scr_const.func_door)
				closed = e->mover_state == 0, opening = e->mover_state == 1;
			else
				break;
			if (closed || (opening && e->flags & 0x80))
				hint = e->key ? 5 : 4;
			break;
		}
		}
		if (e->s.dmg_flags > 0 && hint)
			hint = e->s.dmg_flags;
	done:
		ps->cursor_hint = hint;
		ps->cursor_hint_val = 0;
		ps->cursor_hint_string = string;
		if (!hint)
			ps->cursor_hint_ent = ENTITYNUM_NONE;
		return;
	}
}

// 0x20025a00 (lnx: G_CheckForPreventFriendlyFire): the trigger_lookat in the aim, 8192 units: a
// locational trace (hit boxes, the bullets' priorities with a rifle bullet weapon) that hits an
// entity, then one through the triggers; the trigger fires
void G_UpdateLookatTrigger(gentity_t *ent)
{
	gclient_t *c = ent->client;
	c->lookat_ent = NULL;
	if (ent->active)
		return;
	float forward[3], right[3], up[3], eye[3], end[3];
	G_GetPlayerViewDirection(ent, forward, right, up, eye);
	const uint8_t *map = c->ps.ps.weapon && bg_weapons[c->ps.ps.weapon].rifle_bullet ? g_bullet_priority_map : g_flat_priority_map;
	for (int i = 0; i < 3; i++)
		end[i] = forward[i] * 8192 + eye[i];
	trace_t tr;
	SV_Trace(&tr, eye, NULL, NULL, end, ent->s.number, 0x20000001, 0, 1, map, 1);
	if (tr.entity_num >= ENTITYNUM_WORLD)
		return;
	SV_Trace(&tr, eye, NULL, NULL, end, ent->s.number, 0x22802001, 0, 1, map, 1);
	if (tr.entity_num >= ENTITYNUM_WORLD)
		return;
	gentity_t *t = &g_entities[tr.entity_num];
	if (t->classname != scr_const.trigger_lookat)
		return;
	c->lookat_ent = t;
	G_Trigger(t, ent);
}

static const char *G_ClientConnect(int client, unsigned pers) { return ClientConnect(client, (uint16_t)pers); }
static int G_GetFollowPlayerState(int client, void *ps) { return GetFollowPlayerState(client, ps); }
static void G_DObjCalcPoseNum(int entnum) { G_DObjCalcPose(&g_entities[entnum]); }
static int G_WeaponExists(int index) { return index >= 0 && index <= bg_num_weapons; }
static void G_SetSavePersist(int v) { level.savepersist = v; }
static int G_GetSavePersist(void) { return level.savepersist; }
static const void *G_ClientState(int client) { return &g_clients[client].sess.cs; }
static int G_GetArchiveTime(int client) { return g_clients[client].sess.archive_time; }
static void G_SetArchiveTime(int client, int t) { g_clients[client].sess.archive_time = t; }
static int G_ClientScore(int client) { return g_clients[client].sess.score; }

const game_export_t g_exports = {
	G_InitGame, G_ShutdownGame, G_ClientConnect, ClientBegin, ClientUserinfoChanged, ClientDisconnect, ClientCommand,
	ClientThink, G_GetFollowPlayerState, G_UpdateCvars, G_RunFrame, ConsoleCommand, G_DObjCalcPoseNum, G_WeaponExists,
	G_SetSavePersist, G_GetSavePersist, G_ClientState, G_GetArchiveTime, G_SetArchiveTime, G_ClientScore,
};
