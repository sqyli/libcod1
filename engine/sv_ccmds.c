// libcod1 engine: the server operator's commands (Q3's sv_ccmds.c; CoDMP.exe 1.1 0x451a80..0x452c50)
#include "server.h"
#include "scr_local.h"
#include <SDL3/SDL_endian.h>
#include <stdlib.h>
#include <string.h>

// the host's own client can't be kicked or banned. The original's is its loopback client; ours
// reaches a listen server over UDP (STATUS Deferred), so: a local address on a non-dedicated server
static int is_host(const sv_client_t *cl)
{
	return !Cvar_VariableIntegerValue("dedicated") && cl->chan.remote.ip && (SDL_Swap32BE(cl->chan.remote.ip) >> 24) == 127;
}

static int not_running(void)
{
	if (!sv.running)
		Com_Printf("Server is not running.\n");
	return !sv.running;
}

// SV_GetPlayerByName 0x451a80: argv 1 as the whole name, then as the name without colors
static sv_client_t *player_by_name(void)
{
	if (!sv.running)
		return NULL;
	if (Cmd_Argc() < 2) {
		Com_Printf("No player specified.\n");
		return NULL;
	}
	const char *s = Cmd_Argv(1);
	for (int i = 0; i < sv.max_clients; i++) {
		sv_client_t *cl = &sv.clients[i];
		if (!cl->state)
			continue;
		if (!Q_stricmp(cl->name, s))
			return cl;
		char clean[64];
		SDL_strlcpy(clean, cl->name, sizeof clean);
		Q_CleanStr(clean);
		if (!Q_stricmp(clean, s))
			return cl;
	}
	Com_Printf("Player %s is not on the server\n", s);
	return NULL;
}

// SV_GetPlayerByNum 0x451ba0
static sv_client_t *player_by_num(void)
{
	if (!sv.running)
		return NULL;
	if (Cmd_Argc() < 2) {
		Com_Printf("No player specified.\n");
		return NULL;
	}
	const char *s = Cmd_Argv(1);
	for (const char *p = s; *p; p++)
		if (*p < '0' || *p > '9') {
			Com_Printf("Bad slot number: %s\n", s);
			return NULL;
		}
	int n = atoi(s);
	if (n < 0 || n >= sv.max_clients) {
		Com_Printf("Bad client slot: %i\n", n);
		return NULL;
	}
	if (!sv.clients[n].state) {
		Com_Printf("Client %i is not active\n", n);
		return NULL;
	}
	return &sv.clients[n];
}

static void kick(sv_client_t *cl)
{
	SV_DropClient(cl, "EXE_PLAYERKICKED");
	cl->last_packet_time = sv.time; // (+0x10b0c) the zombie's time starts now
}

// SV_Kick_f 0x4523c0: kick <name>, kick all (all but the host)
static void SV_Kick_f(void)
{
	if (not_running())
		return;
	if (Cmd_Argc() != 2) {
		Com_Printf("Usage: kick <player name>\nkick all = kick everyone\n");
		return;
	}
	sv_client_t *cl = player_by_name();
	if (cl) {
		if (is_host(cl))
			SV_SendServerCommand(NULL, 0, "e \"EXE_CANNOTKICKHOSTPLAYER\"");
		else
			kick(cl);
		return;
	}
	if (Q_stricmp(Cmd_Argv(1), "all"))
		return;
	for (int i = 0; i < sv.max_clients; i++)
		if (sv.clients[i].state && !is_host(&sv.clients[i]))
			kick(&sv.clients[i]);
}

// SV_KickNum_f 0x4527b0
static void SV_KickNum_f(void)
{
	if (not_running())
		return;
	if (Cmd_Argc() != 2) {
		Com_Printf("Usage: kicknum <client number>\n");
		return;
	}
	sv_client_t *cl = player_by_num();
	if (!cl)
		return;
	if (is_host(cl))
		SV_SendServerCommand(NULL, 0, "e \"EXE_CANNOTKICKHOSTPLAYER\"");
	else
		kick(cl);
}

// banUser/banClient (inlined in 0x4524d0, 0x452640): the address goes to the authorize server,
// resolved once (a failure is final). Activision's is gone: in practice "Couldn't resolve address"
static void ban(sv_client_t *cl)
{
	static netadr_t authorize;
	static int state; // 0 unresolved, 1 resolved, -1 failed (NA_BAD)
	if (is_host(cl)) {
		SV_SendServerCommand(NULL, 0, "e \"EXE_CANNOTKICKHOSTPLAYER\"");
		return;
	}
	if (!state) {
		Com_Printf("Resolving %s\n", "codauthorize.activision.com");
		if (!NET_StringToAdr("codauthorize.activision.com", &authorize)) {
			state = -1;
			Com_Printf("Couldn't resolve address\n");
			return;
		}
		state = 1;
		authorize.port = SDL_Swap16BE(20500);
		const uint8_t *b = (const uint8_t *)&authorize.ip;
		Com_Printf("%s resolved to %i.%i.%i.%i:%i\n", "codauthorize.activision.com", b[0], b[1], b[2], b[3], 20500);
	}
	if (state < 0)
		return;
	const uint8_t *b = (const uint8_t *)&cl->chan.remote.ip;
	NET_ServerOutOfBandPrint(authorize, "banUser %i.%i.%i.%i", b[0], b[1], b[2], b[3]);
	Com_Printf("%s was banned from coming back\n", cl->name);
}

static void SV_Ban_f(void)
{
	if (not_running())
		return;
	if (Cmd_Argc() != 2) {
		Com_Printf("Usage: banUser <player name>\n");
		return;
	}
	sv_client_t *cl = player_by_name();
	if (cl)
		ban(cl);
}

static void SV_BanNum_f(void)
{
	if (not_running())
		return;
	if (Cmd_Argc() != 2) {
		Com_Printf("Usage: banClient <client number>\n");
		return;
	}
	sv_client_t *cl = player_by_num();
	if (cl)
		ban(cl);
}

static void pad(int n)
{
	for (; n > 0; n--)
		Com_Printf(" ");
}

// SV_Status_f 0x452830
static void SV_Status_f(void)
{
	if (not_running())
		return;
	Com_Printf("map: %s\n", Cvar_VariableString("mapname"));
	Com_Printf("num score ping name            lastmsg address               qport rate\n");
	Com_Printf("--- ----- ---- --------------- ------- --------------------- ----- -----\n");
	for (int i = 0; i < sv.max_clients; i++) {
		sv_client_t *cl = &sv.clients[i];
		if (!cl->state)
			continue;
		Com_Printf("%3i ", i);
		Com_Printf("%5i ", game ? game->client_score(i) : 0);
		if (cl->state == CS_CONNECTED)
			Com_Printf("CNCT ");
		else if (cl->state == CS_ZOMBIE)
			Com_Printf("ZMBI ");
		else
			Com_Printf("%4i ", cl->ping < 9999 ? cl->ping : 9999);
		Com_Printf("%s", cl->name);
		pad(16 - (int)strlen(cl->name));
		Com_Printf("%7i ", sv.time - cl->last_packet_time);
		const char *a = NET_AdrToString(cl->chan.remote);
		Com_Printf("%s", a);
		pad(22 - (int)strlen(a));
		Com_Printf("%5i", cl->chan.qport);
		Com_Printf(" %5i", cl->rate);
		Com_Printf("\n");
	}
	Com_Printf("\n");
}

// SV_ConSay_f 0x452a60 (dedicated only): "console: <text>" as a chat line to everyone
static void SV_ConSay_f(void)
{
	if (not_running() || Cmd_Argc() < 2)
		return;
	char text[1024], args[1024];
	SDL_strlcpy(args, Cmd_Args(), sizeof args);
	char *p = args;
	if (*p == '"') // the quotes off: the last character goes whatever it is
		p++, p[strlen(p) - 1] = 0;
	snprintf(text, sizeof text, "console: %s", p);
	SV_SendServerCommand(NULL, 0, "h \"\x15%s\"", text);
}

// Info_Print 0x436090: each key padded to 20, then its value
static void info_print(const char *s)
{
	if (*s == '\\')
		s++;
	while (*s) {
		char key[512], value[512];
		int n = 0;
		for (; *s && *s != '\\'; s++)
			if (n < (int)sizeof key - 1)
				key[n++] = *s;
		for (; n < 20; n++)
			key[n] = ' ';
		key[n] = 0;
		Com_Printf("%s", key);
		if (!*s) {
			Com_Printf("MISSING VALUE\n");
			return;
		}
		n = 0;
		for (s++; *s && *s != '\\'; s++)
			if (n < (int)sizeof value - 1)
				value[n++] = *s;
		value[n] = 0;
		if (*s)
			s++;
		Com_Printf("%s\n", value);
	}
}

static void SV_Serverinfo_f(void) // 0x452b70
{
	Com_Printf("Server info settings:\n");
	info_print(Cvar_InfoString(CVAR_SERVERINFO));
}

static void SV_Systeminfo_f(void) // 0x452b90
{
	Com_Printf("System info settings:\n");
	info_print(Cvar_InfoString(CVAR_SYSTEMINFO));
}

static void SV_DumpUser_f(void) // 0x452bb0
{
	if (not_running())
		return;
	if (Cmd_Argc() != 2) {
		Com_Printf("Usage: info <userid>\n");
		return;
	}
	sv_client_t *cl = player_by_name();
	if (!cl)
		return;
	Com_Printf("userinfo\n");
	Com_Printf("--------\n");
	info_print(cl->userinfo);
}

// SV_GetMapRotationToken 0x452110: the next token of sv_mapRotationCurrent, which keeps the rest
static const char *rotation_token(void)
{
	static char tok[1024];
	char rest[MAX_STRING_CHARS];
	SDL_strlcpy(rest, Cvar_VariableString("sv_mapRotationCurrent"), sizeof rest);
	const char *p = rest;
	SDL_strlcpy(tok, Com_Parse(&p), sizeof tok);
	if (!tok[0]) { // the end (COM_ParseExt's NULL data)
		Cvar_Set("sv_mapRotationCurrent", "");
		return NULL;
	}
	Cvar_Set("sv_mapRotationCurrent", p);
	return tok;
}

// SV_MapRotate_f 0x4521e0: the next "gametype <type>" and "map <name>" pairs of sv_mapRotation,
// from where sv_mapRotationCurrent left off (the whole list again at its end)
static void SV_MapRotate_f(void)
{
	Com_Printf("map_rotate...\n\n");
	Com_Printf("\"sv_mapRotation\" is:\"%s\"\n\n", Cvar_VariableString("sv_mapRotation"));
	Com_Printf("\"sv_mapRotationCurrent\" is:\"%s\"\n\n", Cvar_VariableString("sv_mapRotationCurrent"));
	if (!Cvar_VariableString("sv_mapRotationCurrent")[0])
		Cvar_Set("sv_mapRotationCurrent", Cvar_VariableString("sv_mapRotation"));
	const char *tok = rotation_token();
	if (!tok) {
		Cvar_Set("sv_mapRotationCurrent", Cvar_VariableString("sv_mapRotation"));
		tok = rotation_token();
	}
	for (; tok; tok = rotation_token()) {
		char word[1024];
		SDL_strlcpy(word, tok, sizeof word);
		if (!Q_stricmp(word, "gametype")) {
			const char *v = rotation_token();
			if (!v) {
				Com_Printf("No gametype specified after 'gametype' keyword in sv_mapRotation - forcing map_restart.\n");
				SV_MapRestart_f();
				return;
			}
			Com_Printf("Setting g_gametype: %s.\n", v);
			if (sv.running && Q_stricmp(Cvar_VariableString("g_gametype"), v))
				game->set_savepersist(0); // vmMain 15
			Cvar_Set("g_gametype", v);
		} else if (!Q_stricmp(word, "map")) {
			const char *v = rotation_token();
			if (!v) {
				Com_Printf("No map specified after 'map' keyword in sv_mapRotation - forcing map_restart.\n");
				SV_MapRestart_f();
				return;
			}
			Com_Printf("Setting map: %s.\n", v);
			char cmd[1100];
			snprintf(cmd, sizeof cmd, "map %s\n", v);
			Cmd_ExecuteString(cmd); // Cbuf_ExecuteText(EXEC_NOW)
			return;
		} else
			Com_Printf("Unknown keyword '%s' in sv_mapRotation.\n", word);
	}
	Com_Printf("No map specified in sv_mapRotation - forcing map_restart.\n");
	SV_MapRestart_f();
}

// SV_AddOperatorCommands 0x452c50
void SV_AddOperatorCommands(void)
{
	Cmd_AddCommand("heartbeat", SV_Heartbeat_f);
	Cmd_AddCommand("kick", SV_Kick_f);
	Cmd_AddCommand("banUser", SV_Ban_f);
	Cmd_AddCommand("banClient", SV_BanNum_f);
	Cmd_AddCommand("clientkick", SV_KickNum_f);
	Cmd_AddCommand("status", SV_Status_f);
	Cmd_AddCommand("serverinfo", SV_Serverinfo_f);
	Cmd_AddCommand("systeminfo", SV_Systeminfo_f);
	Cmd_AddCommand("dumpuser", SV_DumpUser_f);
	Cmd_AddCommand("map_restart", SV_MapRestart_f);
	Cmd_AddCommand("map", SV_Map_f);
	Cmd_AddCommand("map_rotate", SV_MapRotate_f);
	Cmd_AddCommand("gameCompleteStatus", SV_GameCompleteStatus_f);
	Cmd_AddCommand("devmap", SV_Map_f);
	Cmd_AddCommand("killserver", SV_KillServer_f);
	if (Cvar_VariableIntegerValue("dedicated"))
		Cmd_AddCommand("say", SV_ConSay_f);
	Cmd_AddCommand("scriptUsage", Scr_ScriptUsage_f);
	Cmd_AddCommand("stringUsage", SL_StringUsage_f);
}
