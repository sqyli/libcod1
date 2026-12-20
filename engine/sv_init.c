// libcod1 engine: server start and configstrings (Q3's sv_init.c; CoDMP.exe 1.1 0x457be0..)
#include "server.h"
#include "game_api.h"
#include "cm.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <SDL3/SDL_timer.h>

server_t sv;

// 0x457be0; clients get "d <index> <value>", or x/y/z pieces of 999 chars past 999
void SV_SetConfigstring(int index, const char *value)
{
	if (index < 0 || index >= MAX_CONFIGSTRINGS)
		Com_Error("SV_SetConfigstring: bad index %i", index);
	if (!value)
		value = "";
	if (sv.configstrings[index] && !strcmp(value, sv.configstrings[index]))
		return;
	free(sv.configstrings[index]);
	sv.configstrings[index] = CopyString(value);
	// 0x457cb0: to the clients from CS_PRIMED: "d i text", past 999 chars x/y/z pieces of 999; none
	// while a map loads (the new gamestate brings them)
	if (sv.loading)
		return;
	int len = (int)strlen(value);
	for (int c = 0; c < sv.max_clients; c++) {
		sv_client_t *cl = &sv.clients[c];
		if (cl->state < CS_PRIMED)
			continue;
		if (len < 1000) {
			SV_SendServerCommand(cl, 1, "d %i %s", index, value);
			continue;
		}
		for (int at = 0, left = len; left > 0; at += 999, left -= 999)
			SV_SendServerCommand(cl, 1, "%s %i %.999s", !at ? "x" : left > 999 ? "y" : "z", index, value + at);
	}
}

// 0x457e10
void SV_GetConfigstring(int index, char *buf, int size)
{
	if (size < 1)
		Com_Error("SV_GetConfigstring: bufferSize == %i", size);
	if (index < 0 || index >= MAX_CONFIGSTRINGS)
		Com_Error("SV_GetConfigstring: bad index %i", index);
	SDL_strlcpy(buf, sv.configstrings[index] ? sv.configstrings[index] : "", (size_t)size);
}

const char *SV_GetConfigstringConst(int index)
{
	return sv.configstrings[index] ? sv.configstrings[index] : "";
}

static void SV_SpawnServer(const char *map)
{
	int savepersist = 0;
	if (sv.running) { // 0x458798: the clients told, the old game shut down
		savepersist = game->get_savepersist();
		for (int i = 0; i < sv.max_clients; i++)
			if (sv.clients[i].state >= CS_PRIMED)
				NET_ServerOutOfBandPrint(sv.clients[i].chan.remote, "loadingnewmap\n%s\n%s", map, Cvar_VariableString("g_gametype"));
		SDL_Delay(250);
	}
	SV_ShutdownGameProgs();
	Com_Printf("------ Server Initialization ------\n");
	Com_Printf("Server: %s\n", map);
	Com_Printf("Hunk_Clear: reset the hunk ok\n"); // ours has no hunk: its line only
	FS_Restart(); // new paks are seen at a map change, as the original's FS_Restart
	sv.loading = 1; // 0x4324b0 clears sv (its state 0, then 1 at the game's load, 2 at the end)
	for (int i = 0; i < MAX_CONFIGSTRINGS; i++) {
		free(sv.configstrings[i]);
		sv.configstrings[i] = CopyString("");
	}
	char path[256];
	snprintf(path, sizeof path, Com_IsSingleplayer() ? "maps/%s.bsp" : "maps/mp/%s.bsp", map);
	if (!CM_LoadMap(path)) // SV_Map_f found it
		Com_Error("Couldn't load %s", path);
	// 0x458760: before the game starts (the map's level script is maps/mp/<mapname>)
	int serverid = sv.server_id; // 0x14073dc: high nibble per map, low per map_restart
	Cvar_Set("nextmap", "map_restart");
	Cvar_Set("cl_paused", "0");
	Cvar_Set("mapname", map);
	serverid = (serverid + 0x10) & 0xff; // ponytail: the low nibble kept (the original's exact rule unchecked)
	if (!(serverid & 0xf0))
		serverid += 0x10;
	char id[16];
	snprintf(id, sizeof id, "%i", serverid);
	Cvar_Set("sv_serverid", id);
	Cvar_Set("sv_serverRestarting", "1");
	sv.server_id = serverid;
	sv.snap_flag_server_bit ^= 4; // 0x458cfe (and map_restart 0x451f7e)
	// 0x4589c7: seeded from the clock (LIBCOD1_SV_SEED: a fixed seed, for tests comparing servers)
	const char *seed = SDL_getenv("LIBCOD1_SV_SEED");
	Com_SRand(seed ? (unsigned)atoi(seed) : (unsigned)SDL_GetTicks());
	sv.checksum_feed = (Com_Rand() << 16 ^ Com_Rand()) ^ (int)SDL_GetTicks();
	sv.max_clients = Cvar_VariableIntegerValue("sv_maxclients");
	sv.max_clients = sv.max_clients < 1 ? 1 : sv.max_clients > SV_MAX_CLIENTS ? SV_MAX_CLIENTS : sv.max_clients;
	if (!NET_OpenServer(Cvar_VariableIntegerValue("net_port")))
		Com_Printf("WARNING: the server takes no network clients\n");
	sv.running = 1;
	SV_ArchiveReset();
	SV_ClearWorld(); // the original in CM_LoadMap (0x419c90): the sector tree, the static models
	SV_InitGameProgs(savepersist);
	for (int i = 0; i < 3; i++) { // 0x458dfe: settle frames
		sv.time += 100;
		SV_RunGameFrame();
	}
	SV_CreateBaseline();
	for (int i = 0; i < sv.max_clients; i++) { // 0x458ee0: the last map's clients connect again
		sv_client_t *cl = &sv.clients[i];
		if (cl->state < CS_CONNECTED)
			continue;
		const char *denied = game->client_connect(i, cl->script_pers);
		if (denied)
			SV_DropClient(cl, denied);
		else
			cl->state = CS_CONNECTED;
	}
	if (Cvar_VariableIntegerValue("sv_pure")) { // 0x458f3d
		const char *p = FS_PurePaks(PURE_CHECKSUMS, 0);
		Cvar_Set("sv_paks", p);
		if (!*p)
			Com_Printf("WARNING: sv_pure set but no PK3 files loaded\n");
		Cvar_Set("sv_pakNames", FS_PurePaks(PURE_NAMES, 0));
	} else
		Cvar_Set("sv_paks", ""), Cvar_Set("sv_pakNames", "");
	Cvar_Set("sv_referencedPaks", FS_LoadedPakChecksums()); // 0x458fc6
	Cvar_Set("sv_referencedPakNames", FS_LoadedPakNames());
	SV_SetConfigstring(1, Cvar_InfoString(CVAR_SYSTEMINFO)); // CS_SYSTEMINFO, CS_SERVERINFO
	cvar_modified_flags &= ~CVAR_SYSTEMINFO;
	SV_SetConfigstring(0, Cvar_InfoString(CVAR_SERVERINFO));
	cvar_modified_flags &= ~CVAR_SERVERINFO;
	SV_SetCvarConfigstrings(); // 0x4590b0
	sv.next_heartbeat_time = HEARTBEAT_SOON; // 0x4590f8
	Cvar_Set("sv_serverRestarting", "0");
	Cvar_Set("sv_running", "1");
	sv.loading = 0;
	Com_Printf("-----------------------------------\n");
#ifndef DEDICATED
	CL_MapLoading(); // 0x458760's end
#endif
}

// 0x457ef0: the cvar's slot among the 64 (its name, else the first empty one), its value 64 on
void SV_SetCvarConfigstring(const char *name, const char *value)
{
	int i = 0;
	for (; i < 64; i++) {
		const char *cs = SV_GetConfigstringConst(140 + i);
		if (!*cs) {
			SV_SetConfigstring(140 + i, name);
			break;
		}
		if (!Q_stricmp(name, cs))
			break;
	}
	if (i == 64)
		Com_Error("SV_SetConfigValueForKey: overflow");
	SV_SetConfigstring(140 + 64 + i, value);
}

void SV_SetCvarConfigstrings(void) // 0x43a5b0 with flag 0x800
{
	for (cvar_t *v = Cvar_First(); v; v = v->next)
		if (v->flags & CVAR_CONFIGSTRING)
			SV_SetCvarConfigstring(v->name, v->string);
	cvar_modified_flags &= ~CVAR_CONFIGSTRING;
}

// map <name>, devmap <name>
void SV_Map_f(void)
{
	// 0x451c60: the map must exist ("mp/name" or "mp\\name" names maps/mp/ itself: the map name
	// without it); the one already running is restarted instead. No usage line: "" can't be found
	char path[256], map[64];
	const char *arg = Cmd_Argv(1);
	int mp = !Q_stricmpn(arg, "mp/", 3) || !Q_stricmpn(arg, "mp\\", 3);
	snprintf(path, sizeof path, Com_IsSingleplayer() || mp ? "maps/%s.bsp" : "maps/mp/%s.bsp", arg);
	if (FS_ReadFile(path, NULL) == -1) {
		Com_Printf("Can't find map %s\n", path);
		return;
	}
	int cheats = !Q_stricmp(Cmd_Argv(0), "devmap");
	SDL_strlcpy(map, mp ? arg + 3 : arg, mp ? 61 : 64);
	if (sv.running && !Q_stricmp(map, Cvar_VariableString("mapname")))
		SV_MapRestart_f();
	else
		SV_SpawnServer(map);
	Cvar_Set("sv_cheats", cheats ? "1" : "0"); // 0x451df7
}

// SV_MapRestart_f 0x451e20: the game restarted on the same map (rounds); a changed g_gametype or
// sv_maxclients loads the map again unless the game keeps its state (savepersist)
void SV_MapRestart_f(void)
{
	if (sv.restarted)
		return;
	if (!sv.running) {
		Com_Printf("Server is not running.\n");
		return;
	}
	int persist = game->get_savepersist();
	if (!persist) {
		cvar_t *gt = Cvar_Find("g_gametype"), *mc = Cvar_Find("sv_maxclients");
		if (gt && gt->latched_string && Q_stricmp(gt->latched_string, gt->string)) {
			Com_Printf("g_gametype variable change -- restarting.\n");
			char map[64];
			SDL_strlcpy(map, Cvar_VariableString("mapname"), sizeof map);
			SV_SpawnServer(map);
			return;
		}
		if (mc && mc->latched_string) {
			Com_Printf("sv_maxclients variable change -- restarting.\n");
			char map[64];
			SDL_strlcpy(map, Cvar_VariableString("mapname"), sizeof map);
			SV_SpawnServer(map);
			return;
		}
	}
	sv.server_id = ((sv.server_id + 1) & 0xf) + (sv.server_id & 0xf0);
	sv.snap_flag_server_bit ^= 4;
	char id[16];
	snprintf(id, sizeof id, "%i", sv.server_id);
	Cvar_Set("sv_serverid", id);
	sv.restarted = 1;
	SV_ArchiveReset();
	Cvar_Set("sv_serverRestarting", "1");
	SV_RestartGameProgs(persist);
	for (int i = 0; i < 3; i++) {
		sv.time += 100;
		SV_RunGameFrame();
	}
	for (int i = 0; i < sv.max_clients; i++) {
		sv_client_t *cl = &sv.clients[i];
		if (cl->state < CS_CONNECTED)
			continue;
		SV_SendServerCommand(cl, 1, "map_restart");
		const char *denied = game->client_connect(i, cl->script_pers);
		if (denied) {
			SV_DropClient(cl, denied);
			Com_Printf("SV_MapRestart_f: dropped client %i - denied!\n", i);
		} else if (cl->state == CS_ACTIVE)
			SV_ClientEnterWorld(cl, &cl->last_usercmd);
	}
	Cvar_Set("sv_serverRestarting", "0");
}

// SV_Init 0x459130: the server's cvars, registered at startup (clients too)
void SV_Init(void)
{
	static const struct {
		const char *name, *value;
		int flags;
	} cvars[] = {
		{"g_gametype", "dm", 0x24}, {"sv_keywords", "", 4}, {"protocol", "1", 0x44}, {"mapname", "nomap", 0x44},
		{"sv_privateClients", "0", 4}, {"sv_hostname", "CoDHost", 5}, {"sv_maxclients", "20", 0x24},
		{"sv_maxRate", "0", 5}, {"sv_minPing", "0", 5}, {"sv_maxPing", "0", 5}, {"sv_floodProtect", "1", 5},
		{"sv_allowAnonymous", "0", 4}, {"sv_showCommands", "0", 0}, {"sv_cheats", "1", 0x48}, {"sv_serverid", "0", 0x48},
		{"sv_pure", "1", 0xc}, {"sv_paks", "", 0x48}, {"sv_pakNames", "", 0x48}, {"sv_referencedPaks", "", 0x48},
		{"sv_referencedPakNames", "", 0x48}, {"rconPassword", "", 0x100}, {"sv_privatePassword", "", 0x100},
		{"sv_fps", "20", 0x100}, {"sv_timeout", "240", 0x100}, {"sv_zombietime", "2", 0x100}, {"nextmap", "", 0x100},
		{"sv_allowDownload", "1", 1}, {"sv_master1", "codmaster.activision.com", 0}, {"sv_master2", "", 1},
		{"sv_master3", "", 1}, {"sv_master4", "", 1}, {"sv_master5", "", 1}, {"sv_reconnectlimit", "3", 0},
		{"sv_showloss", "0", 0}, {"sv_padPackets", "0", 0}, {"sv_killserver", "0", 0}, {"sv_onlyVisibleClients", "0", 0},
		{"sv_showAverageBPS", "0", 0}, {"g_complaintlimit", "3", 1}, {"sv_mapRotation", "", 0},
		{"sv_mapRotationCurrent", "", 0},
	};
	for (size_t i = 0; i < sizeof cvars / sizeof *cvars; i++)
		Cvar_Get(cvars[i].name, cvars[i].value, cvars[i].flags);
	Cvar_Get("net_port", "28960", CVAR_LATCH); // NET_Init: the server's port
	Cvar_Set("sv_cheats", "0"); // Com_Init 0x437623
	SV_AddOperatorCommands();
}
