// libcod1 engine: the server's clients (Q3's sv_client.c; CoDMP.exe 1.1 0x452da0..0x455a00)
#include "server.h"
#include "game_api.h"
#include "scr_local.h"
#include <SDL3/SDL_endian.h>
#include <SDL3/SDL_iostream.h>
#include <SDL3/SDL_timer.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int SV_ClientNum(const sv_client_t *cl) { return (int)(cl - sv.clients); }

// ---- connectionless

// SV_GetChallenge 0x452da0: an address keeps its challenge until it connects; the oldest goes
// for a new one
// ponytail: answered at once; the original asks codauthorize.activision.com for non-LAN
// addresses and answers after its reply, or after 5 s without one (the master is gone)
static void SV_GetChallenge(netadr_t from)
{
	int oldest = 0, oldest_time = 0x7fffffff, i;
	sv_challenge_t *c = sv.challenges;
	for (i = 0; i < 1024; i++, c++) {
		if (!c->connected && NET_CompareAdr(from, c->adr))
			break;
		if (c->time < oldest_time)
			oldest_time = c->time, oldest = i;
	}
	if (i == 1024) {
		c = &sv.challenges[oldest];
		c->challenge = (Com_Rand() << 16 ^ Com_Rand()) ^ sv.time;
		c->adr = from;
		c->first_time = c->time = sv.time;
		c->first_ping = c->connected = 0;
	}
	c->ping_time = sv.time;
	int visible = Cvar_VariableIntegerValue("sv_onlyVisibleClients");
	if (visible)
		NET_ServerOutOfBandPrint(from, "challengeResponse %i %i", c->challenge, visible);
	else
		NET_ServerOutOfBandPrint(from, "challengeResponse %i", c->challenge);
}

static void free_script_pers(sv_client_t *cl) // SV_FreeClientScriptId
{
	Scr_RemoveRefToObject(cl->script_pers);
	cl->script_pers = 0;
}

// SV_FreeClientScriptPers 0x453cb0 (game syscall 134, at its shutdown): each connected client's
// script array let go and a new empty one made
void SV_FreeClientScriptPers(void)
{
	for (int i = 0; i < sv.max_clients; i++)
		if (sv.clients[i].state >= CS_CONNECTED) {
			free_script_pers(&sv.clients[i]);
			sv.clients[i].script_pers = Scr_AllocArray();
		}
}

static int same_client(netadr_t from, const sv_client_t *cl, int qport)
{
	if (cl->chan.remote.ip != from.ip || (!from.ip && cl->chan.remote.port != from.port)) // 0x4490c0: bots by number
		return 0;
	return cl->chan.qport == qport || cl->chan.remote.port == from.port;
}

// SV_DirectConnect 0x4533a0
// Sys_IsLANAddress 0x464be0 in short: a test client or a private range (the original: 127.0.0.1
// and the host's own interfaces' class A/B/C subnets)
static int is_lan(netadr_t a)
{
	const uint8_t *ip = (const uint8_t *)&a.ip;
	return !a.ip || ip[0] == 127 || ip[0] == 10 || (ip[0] == 192 && ip[1] == 168) || (ip[0] == 172 && (ip[1] & 0xf0) == 16);
}

static void SV_DirectConnect(netadr_t from)
{
	char userinfo[MAX_INFO_STRING];
	SDL_strlcpy(userinfo, Cmd_Argv(1), sizeof userinfo);
	if (atoi(Info_ValueForKey(userinfo, "protocol")) != 1) {
		NET_ServerOutOfBandPrint(from, "error\nEXE_SERVER_IS_DIFFERENT_VER");
		return;
	}
	int challenge = atoi(Info_ValueForKey(userinfo, "challenge"));
	int qport = atoi(Info_ValueForKey(userinfo, "qport"));
	for (int i = 0; i < sv.max_clients; i++) {
		sv_client_t *cl = &sv.clients[i];
		if (same_client(from, cl, qport)) {
			if (sv.time - cl->last_connect_time < 1000 * Cvar_VariableIntegerValue("sv_reconnectlimit")) {
				Com_DPrintf("%s:reconnect rejected : too soon\n", NET_AdrToString(from));
				return;
			}
			break;
		}
	}
	sv_challenge_t *ch = NULL; // a test client has none
	if (from.ip) {
		int c;
		for (c = 0; c < 1024; c++)
			if (NET_CompareAdr(from, sv.challenges[c].adr) && challenge == sv.challenges[c].challenge)
				break;
		if (c == 1024) {
			NET_ServerOutOfBandPrint(from, "error\nEXE_BAD_CHALLENGE");
			return;
		}
		Info_SetValueForKey(userinfo, "ip", NET_AdrToString(from));
		ch = &sv.challenges[c];
		if (!ch->first_ping)
			ch->first_ping = sv.time - ch->ping_time;
		Com_Printf("Client %i connecting with %i challenge ping\n", c, ch->first_ping);
		ch->connected = 1;
		float lo = Cvar_VariableValue("sv_minPing"), hi = Cvar_VariableValue("sv_maxPing");
		if (!is_lan(from) && lo != 0 && ch->first_ping < lo) { // 0x453693
			NET_ServerOutOfBandPrint(from, "error\nEXE_ERR_HIGH_PING_ONLY");
			Com_DPrintf("Client %i rejected on a too low ping\n", c);
			return;
		}
		if (!is_lan(from) && hi != 0 && ch->first_ping > hi) {
			NET_ServerOutOfBandPrint(from, "error\nEXE_ERR_LOW_PING_ONLY");
			Com_DPrintf("Client %i rejected on a too high ping: %i\n", c, ch->first_ping);
			return;
		}
	} else
		Info_SetValueForKey(userinfo, "ip", NET_AdrToString(from));
	sv_client_t *cl = NULL;
	for (int i = 0; i < sv.max_clients; i++)
		if (sv.clients[i].state != CS_FREE && same_client(from, &sv.clients[i], qport)) {
			Com_Printf("%s:reconnect\n", NET_AdrToString(from));
			cl = &sv.clients[i];
			if (cl->state >= CS_CONNECTED)
				free_script_pers(cl);
			break;
		}
	if (!cl) {
		int start = strcmp(Info_ValueForKey(userinfo, "password"), Cvar_VariableString("sv_privatePassword"))
				    ? Cvar_VariableIntegerValue("sv_privateClients")
				    : 0;
		for (int i = start; i < sv.max_clients && !cl; i++)
			if (sv.clients[i].state == CS_FREE)
				cl = &sv.clients[i];
		if (!cl) {
			NET_ServerOutOfBandPrint(from, "error\nEXE_SERVERISFULL");
			return;
		}
	}
	snapshot_t *frames = cl->frames;
	SV_CloseDownload(cl);
	memset(cl, 0, sizeof *cl);
	cl->frames = frames ? frames : calloc(PACKET_BACKUP, sizeof *frames); // ponytail: ~8 MB a slot, kept
	int n = SV_ClientNum(cl);
	cl->script_pers = Scr_AllocArray();
	cl->challenge = challenge;
	Netchan_SetupServer(&cl->chan, from, qport);
	SDL_strlcpy(cl->userinfo, userinfo, sizeof cl->userinfo);
	const char *denied = game->client_connect(n, cl->script_pers);
	if (denied) {
		NET_ServerOutOfBandPrint(from, "error\n%s", denied);
		free_script_pers(cl);
		return;
	}
	SV_UserinfoChanged(cl);
	if (ch)
		ch->first_ping = 0;
	NET_ServerOutOfBandPrint(from, "connectResponse");
	Com_DPrintf("Going from CS_FREE to CS_CONNECTED for %s\n", cl->name);
	cl->state = CS_CONNECTED;
	cl->next_snapshot_time = cl->last_packet_time = cl->last_connect_time = sv.time;
	cl->gamestate_message_num = -1;
	int count = 0; // 0x453c67: the first client or the last slot, a heartbeat
	for (int i = 0; i < sv.max_clients; i++)
		count += sv.clients[i].state >= CS_CONNECTED;
	if (count == 1 || count == sv.max_clients)
		sv.next_heartbeat_time = HEARTBEAT_SOON;
}

static const char *cvar_str(const char *name)
{
	cvar_t *v = Cvar_Find(name);
	return v ? v->string : "";
}

static int cvar_int(const char *name)
{
	cvar_t *v = Cvar_Find(name);
	return v ? v->integer : 0;
}

// SVC_Status 0x459ee0: the serverinfo cvars, then a line per connected client (score from the
// game, ping, name) while 16 KB allow; argv 1 as the challenge. The gameCompleteStatus to the
// masters (0x45a120) is the same under its own header, argv 1 as "hTuV" and no pswrd.
void SV_StatusPacket(netadr_t from, int complete)
{
	char info[MAX_INFO_STRING], players[16384] = "", line[1024];
	SDL_strlcpy(info, Cvar_InfoString(CVAR_SERVERINFO), sizeof info);
	Info_SetValueForKey(info, complete ? "hTuV" : "challenge", Cmd_Argc() > 1 ? Cmd_Argv(1) : "");
	cvar_t *r = Cvar_Find("fs_restrict");
	if (r && r->value != 0) {
		char kw[MAX_INFO_STRING];
		snprintf(kw, sizeof kw, "demo %s", cvar_str("sv_keywords"));
		Info_SetValueForKey(info, "sv_keywords", kw);
	}
	size_t len = 0;
	for (int i = 0; i < sv.max_clients; i++) {
		const sv_client_t *cl = &sv.clients[i];
		if (cl->state < CS_CONNECTED)
			continue;
		int score = sv.gentities ? game->client_score(i) : 0;
		int n = snprintf(line, sizeof line, "%i %i \"%s\"\n", score, cl->ping, cl->name);
		if (len + n > 0x3fff)
			break;
		memcpy(players + len, line, (size_t)n + 1);
		len += n;
	}
	if (complete) {
		NET_ServerOutOfBandPrint(from, "gameCompleteStatus\n%s\n%s", info, players);
		return;
	}
	Info_SetValueForKey(info, "pswrd", *cvar_str("g_password") ? "1" : "0");
	NET_ServerOutOfBandPrint(from, "statusResponse\n%s\n%s", info, players);
}

// SVC_Info 0x45a320: the browser's line
static void SV_Info(netadr_t from)
{
	char info[MAX_INFO_STRING] = "", n[16];
	int priv = cvar_int("sv_privateClients"), max = cvar_int("sv_maxclients"), count = 0;
	for (int i = priv; i < max && i < sv.max_clients; i++)
		count += sv.clients[i].state >= CS_CONNECTED;
	Info_SetValueForKey(info, "challenge", Cmd_Argc() > 1 ? Cmd_Argv(1) : "");
	Info_SetValueForKey(info, "protocol", "1");
	Info_SetValueForKey(info, "hostname", cvar_str("sv_hostname"));
	Info_SetValueForKey(info, "mapname", cvar_str("mapname"));
	snprintf(n, sizeof n, "%i", count), Info_SetValueForKey(info, "clients", n);
	snprintf(n, sizeof n, "%i", max - priv), Info_SetValueForKey(info, "sv_maxclients", n);
	Info_SetValueForKey(info, "gametype", cvar_str("g_gametype"));
	snprintf(n, sizeof n, "%i", cvar_int("sv_pure")), Info_SetValueForKey(info, "pure", n);
	if (cvar_int("sv_minPing"))
		snprintf(n, sizeof n, "%i", cvar_int("sv_minPing")), Info_SetValueForKey(info, "minPing", n);
	if (cvar_int("sv_maxPing"))
		snprintf(n, sizeof n, "%i", cvar_int("sv_maxPing")), Info_SetValueForKey(info, "maxPing", n);
	if (*cvar_str("fs_game"))
		Info_SetValueForKey(info, "game", cvar_str("fs_game"));
	snprintf(n, sizeof n, "%i", cvar_int("sv_allowAnonymous")), Info_SetValueForKey(info, "sv_allowAnonymous", n);
	Info_SetValueForKey(info, "pswrd", *cvar_str("g_password") ? "1" : "0");
	NET_ServerOutOfBandPrint(from, "infoResponse\n%s", info);
}

static netadr_t rcon_from;

static void rcon_flush(const char *text) // 0x45a5a0
{
	if (sv.running) // the original keeps the address in svs: a killserver wipes it, the reply goes nowhere
		NET_ServerOutOfBandPrint(rcon_from, "print\n%s", text);
}

// SVC_RemoteCommand 0x45a5d0: one every 500 ms; with rconPassword right, the words after it run
// as a command, its prints sent back
static void SV_RemoteCommand(netadr_t from, const char *text)
{
	// fix: the original took one rcon every 500 ms from anyone (a spammer locked the admin out);
	// now limited per address and overall before this (rate_limited)
	const char *pw = cvar_str("rconPassword");
	int valid = *pw && !strcmp(Cmd_Argv(1), pw);
	Com_Printf(valid ? "Rcon from %s:\n%s\n" : "Bad rcon from %s:\n%s\n", NET_AdrToString(from), text);
	static char out[16368];
	rcon_from = from;
	Com_BeginRedirect(out, sizeof out, rcon_flush);
	if (!*pw)
		Com_Printf("No rconpassword set on the server.\n");
	else if (!valid)
		Com_Printf("Bad rconpassword.\n");
	else {
		char cmd[1024];
		int n = 0;
		for (int i = 2; i < Cmd_Argc(); i++)
			n += snprintf(cmd + n, sizeof cmd - (size_t)n, "%s ", Cmd_Argv(i)), n = n < (int)sizeof cmd ? n : (int)sizeof cmd - 1;
		cmd[n] = 0;
		Cmd_ExecuteString(cmd);
	}
	Com_EndRedirect();
}

// SV_ConnectionlessPacket 0x45a820; "connect" carries its userinfo adaptive-Huffman coded from byte 12
// rate limits on connectionless packets (fix: the original answered all): per address at most
// `burst` in `period` ms, then also globally, so a spoofed flood can't use the server to
// amplify traffic at someone or try rcon passwords fast.
// Loopback is never limited (local tools, the tests).
typedef struct {
	uint32_t ip;
	uint64_t time; // ms of the last drain
	int count;
} bucket_t;

static int bucket_full(bucket_t *b, int burst, int period)
{
	uint64_t now = SDL_GetTicks();
	int drained = (int)((now - b->time) * (uint64_t)burst / (uint64_t)period);
	if (drained > 0) // ponytail: whole tokens only; the remainder's time is dropped
		b->count = b->count > drained ? b->count - drained : 0, b->time = now;
	if (b->count >= burst)
		return 1;
	b->count++;
	return 0;
}

static int rate_limited(netadr_t from, bucket_t *global, int global_burst, int global_period)
{
	static bucket_t per_ip[1024]; // ponytail: direct-mapped; a colliding address takes the slot over
	if ((SDL_Swap32BE(from.ip) >> 24) == 127)
		return 0;
	uint32_t h = from.ip * 2654435761u >> 22;
	bucket_t *b = &per_ip[h];
	if (b->ip != from.ip)
		memset(b, 0, sizeof *b), b->ip = from.ip, b->time = SDL_GetTicks();
	if (bucket_full(b, 10, 1000)) {
		Com_DPrintf("rate limit from %s exceeded, dropping request\n", NET_AdrToString(from));
		return 1;
	}
	if (global && bucket_full(global, global_burst, global_period)) {
		Com_DPrintf("rate limit exceeded, dropping request\n");
		return 1;
	}
	return 0;
}

static void SV_ConnectionlessPacket(netadr_t from, uint8_t *data, int len)
{
	char text[MAX_MSGLEN + 1];
	int n = len - 4;
	if (len >= 12 && !strncmp((char *)data + 4, "connect", 7)) {
		memcpy(text, data + 4, 8);
		n = 8 + Huff_DecompressAdaptive(data + 12, len - 12, (uint8_t *)text + 8, MAX_MSGLEN - 8);
	} else
		memcpy(text, data + 4, n);
	text[n] = 0;
	char *nl = strchr(text, '\n'); // MSG_ReadStringLine
	if (nl)
		*nl = 0;
	Cmd_TokenizeString(text);
	const char *c = Cmd_Argv(0);
	Com_DPrintf("SV packet %s : %s\n", NET_AdrToString(from), c);
	static bucket_t answers, rcon; // replies to anyone: 100 a second; rcon tries: 10 a second
	int query = !Q_stricmp(c, "getstatus") || !Q_stricmp(c, "getinfo") || !Q_stricmp(c, "getchallenge") ||
		    !Q_stricmp(c, "connect");
	if (query && rate_limited(from, &answers, 10, 100))
		return;
	if (!Q_stricmp(c, "getstatus"))
		SV_StatusPacket(from, 0);
	else if (!Q_stricmp(c, "getinfo"))
		SV_Info(from);
	else if (!Q_stricmp(c, "getchallenge"))
		SV_GetChallenge(from);
	else if (!Q_stricmp(c, "connect"))
		SV_DirectConnect(from);
	else if (!Q_stricmp(c, "rcon")) {
		if (!rate_limited(from, &rcon, 10, 1000))
			SV_RemoteCommand(from, text);
	}
	// ponytail: ipAuthorize (the authorize server) not yet
	else if (Q_stricmp(c, "disconnect"))
		Com_DPrintf("bad connectionless packet from %s:\n%s\n", NET_AdrToString(from), text);
}

// ---- drops, userinfo

// SV_DropClient 0x453d80
void SV_DropClient(sv_client_t *cl, const char *reason)
{
	if (cl->state == CS_ZOMBIE)
		return;
	cl->drop_reason = NULL;
	Com_DPrintf("Going to CS_ZOMBIE for %s\n", cl->name);
	cl->state = CS_ZOMBIE;
	SV_CloseDownload(cl);
	if (!reason || Q_stricmpn(reason, "EXE_DISCONNECTED", 99999))
		SV_SendServerCommand(NULL, 0, "e \"\x15%s^7 \x14%s\"", cl->name, reason ? reason : "");
	Com_Printf("%i:%s %s\n", SV_ClientNum(cl), cl->name, reason ? reason : "");
	game->client_disconnect(SV_ClientNum(cl));
	SV_SendServerCommand(cl, 1, "w \"%s\"", reason ? reason : "");
	cl->userinfo[0] = 0; // SV_SetUserinfo(n, "")
	cl->name[0] = 0;
	free_script_pers(cl);
	int i = 0; // 0x453f64: the last client gone, a heartbeat
	while (i < sv.max_clients && sv.clients[i].state < CS_CONNECTED)
		i++;
	if (i == sv.max_clients)
		sv.next_heartbeat_time = HEARTBEAT_SOON;
}

// SV_UserinfoChanged 0x454d70
void SV_UserinfoChanged(sv_client_t *cl)
{
	SDL_strlcpy(cl->name, Info_ValueForKey(cl->userinfo, "name"), sizeof cl->name);
	const char *v = Info_ValueForKey(cl->userinfo, "rate");
	if (is_lan(cl->chan.remote) && Cvar_VariableIntegerValue("dedicated") != 2)
		cl->rate = 99999;
	else if (*v) {
		cl->rate = atoi(v);
		cl->rate = cl->rate < 1000 ? 1000 : cl->rate > 90000 ? 90000 : cl->rate;
	} else
		cl->rate = 5000;
	v = Info_ValueForKey(cl->userinfo, "handicap");
	if (*v && (atoi(v) <= 0 || atoi(v) > 100 || strlen(v) > 4))
		Info_SetValueForKey(cl->userinfo, "handicap", "100");
	v = Info_ValueForKey(cl->userinfo, "snaps");
	if (*v) {
		int i = atoi(v);
		cl->snapshot_msec = 1000 / (i < 1 ? 1 : i > 30 ? 30 : i);
	} else
		cl->snapshot_msec = 50;
}

// ---- the gamestate, entering the world

// SV_SendClientGameState 0x453fc0
void SV_SendClientGameState(sv_client_t *cl)
{
	static uint8_t buf[MAX_MSGLEN];
	while (cl->state && cl->chan.unsent) // 0x453fd8: what's still going out first
		Netchan_TransmitNextFragment(&cl->chan);
	Com_DPrintf("Going from CS_CONNECTED to CS_PRIMED for %s\n", cl->name);
	cl->state = CS_PRIMED;
	cl->pure_authentic = 0; // 0x454041
	cl->gamestate_message_num = (int)cl->chan.outgoing_sequence;
	msg_t m;
	MSG_Init(&m, buf, sizeof buf);
	MSG_WriteLong(&m, cl->last_client_command);
	for (int i = cl->reliable_acknowledge + 1; i <= cl->reliable_sequence; i++) { // SV_UpdateServerCommandsToClient
		MSG_WriteByte(&m, svc_serverCommand);
		MSG_WriteLong(&m, i);
		MSG_WriteString(&m, cl->cmds[i & (SV_RELIABLE_COMMANDS - 1)].text);
	}
	cl->reliable_sent = cl->reliable_sequence;
	MSG_WriteByte(&m, svc_gamestate);
	MSG_WriteLong(&m, cl->reliable_sequence);
	for (int i = 0; i < MAX_CONFIGSTRINGS; i++) {
		const char *s = SV_GetConfigstringConst(i);
		if (!*s)
			continue;
		MSG_WriteByte(&m, svc_configstring);
		MSG_WriteShort(&m, i);
		MSG_WriteBigString(&m, s);
	}
	static const entity_wire_t null;
	for (int i = 0; i < MAX_GENTITIES; i++) {
		if (!sv.baselines[i].number)
			continue;
		MSG_WriteByte(&m, svc_baseline);
		MSG_WriteBits(&m, i, GENTITYNUM_BITS);
		MSG_WriteDeltaEntity(&m, &null, &sv.baselines[i], 1);
	}
	MSG_WriteByte(&m, svc_EOF);
	MSG_WriteLong(&m, SV_ClientNum(cl));
	MSG_WriteLong(&m, sv.checksum_feed);
	MSG_WriteByte(&m, svc_EOF);
	Com_DPrintf("Sending %i bytes in gamestate to client: %i\n", m.cursize, SV_ClientNum(cl));
	SV_SendMessageToClient(&m, cl);
}

// SV_ClientEnterWorld 0x4542b0
void SV_ClientEnterWorld(sv_client_t *cl, const usercmd_t *cmd)
{
	Com_DPrintf("Going from CS_PRIMED to CS_ACTIVE for %s\n", cl->name);
	cl->state = CS_ACTIVE;
	int n = SV_ClientNum(cl);
	SV_GentityNum(n)->number = n;
	cl->delta_message = -1;
	cl->next_snapshot_time = sv.time;
	cl->last_usercmd = *cmd;
	game->client_begin(n);
}

// ---- client commands

static void SV_UpdateUserinfo_f(sv_client_t *cl) // 0x454f10
{
	SDL_strlcpy(cl->userinfo, Cmd_Argv(1), sizeof cl->userinfo);
	SV_UserinfoChanged(cl);
	game->client_userinfo_changed(SV_ClientNum(cl));
}

static void SV_Disconnect_f(sv_client_t *cl) { SV_DropClient(cl, "EXE_DISCONNECTED"); }
// SV_VerifyPaks_f 0x454b50 ("cp"): the cgame's and the UI's pak first (their pure checksums),
// "@", the other paks (distinct, each one of the server's), last feed ^ their xor ^ their count
static void SV_VerifyPaks_f(sv_client_t *cl)
{
	int cg, ui, paks[1024], n = 0, sums[1024];
	cl->pure_authentic = 2;
	// the module names as the exe hides them (each char shifted by 2 and 5)
	if (FS_FileIsInPAK("cgame_mp_x86.dll", sv.checksum_feed, &cg) != 1 ||
	    FS_FileIsInPAK("ui_mp_x86.dll", sv.checksum_feed, &ui) != 1 || Cmd_Argc() < 6)
		return;
	const char *a = Cmd_Argv(1), *b = Cmd_Argv(2);
	if (*a == '@' || atoi(a) != cg || *b == '@' || atoi(b) != ui || *Cmd_Argv(3) != '@')
		return;
	for (int i = 4; i < Cmd_Argc() && n < 1024; i++)
		paks[n++] = atoi(Cmd_Argv(i));
	n--; // the last is the checksum
	for (int i = 0; i < n; i++)
		for (int k = 0; k < n; k++)
			if (i != k && paks[i] == paks[k])
				return;
	Cmd_TokenizeString(FS_PurePaks(PURE_SUMS, sv.checksum_feed));
	int ns = Cmd_Argc() < 1024 ? Cmd_Argc() : 1024;
	for (int i = 0; i < ns; i++)
		sums[i] = atoi(Cmd_Argv(i));
	for (int i = 0; i < n; i++) {
		int k = 0;
		while (k < ns && sums[k] != paks[i])
			k++;
		if (k == ns)
			return;
	}
	int x = sv.checksum_feed;
	for (int i = 0; i < n; i++)
		x ^= paks[i];
	if ((x ^ n) == paks[n])
		cl->pure_authentic = 1;
}

// SV_ResetPureClient_f 0x454d60 ("vdr": after a vid_restart its cp comes again)
static void SV_ResetPureClient_f(sv_client_t *cl) { cl->pure_authentic = 0; }

// SV_CloseDownload 0x454360
void SV_CloseDownload(sv_client_t *cl)
{
	if (cl->dl.f)
		SDL_CloseIO(cl->dl.f);
	cl->dl.f = NULL;
	cl->dl.name[0] = 0;
	for (int i = 0; i < 8; i++)
		free(cl->dl.block[i]), cl->dl.block[i] = NULL;
}

// SV_BeginDownload_f 0x454560: the file opens at the next snapshot
static void SV_BeginDownload_f(sv_client_t *cl)
{
	SV_CloseDownload(cl);
	SDL_strlcpy(cl->dl.name, Cmd_Argv(1), sizeof cl->dl.name);
}

// SV_NextDownload_f 0x454480: the client got block n; an empty one ends the file
static void SV_NextDownload_f(sv_client_t *cl)
{
	int block = atoi(Cmd_Argv(1));
	if (block != cl->dl.client_block) {
		SV_DropClient(cl, "broken download");
		return;
	}
	Com_DPrintf("clientDownload: %d : client acknowledge of block %d\n", SV_ClientNum(cl), block);
	if (!cl->dl.block_size[block & 7]) {
		Com_Printf("clientDownload: %d : file \"%s\" completed\n", SV_ClientNum(cl), cl->dl.name);
		SV_CloseDownload(cl);
		return;
	}
	cl->dl.send_time = sv.time;
	cl->dl.client_block = block + 1;
}

// 0x454440 ("retransdl n"): a gap at n, sent again from there
static void SV_RetransmitDownload_f(sv_client_t *cl)
{
	if (atoi(Cmd_Argv(1)) == cl->dl.client_block)
		cl->dl.xmit_block = cl->dl.client_block;
}

// SV_StopDownload_f 0x4543c0
static void SV_StopDownload_f(sv_client_t *cl)
{
	if (cl->dl.name[0])
		Com_DPrintf("clientDownload: %d : file \"%s\" aborted\n", SV_ClientNum(cl), cl->dl.name);
	SV_CloseDownload(cl);
}

// SV_DoneDownload_f 0x454410: the gamestate again
static void SV_DoneDownload_f(sv_client_t *cl)
{
	Com_DPrintf("clientDownload: %s Done\n", cl->name);
	SV_SendClientGameState(cl);
}

// SV_WriteDownloadToClient 0x4545a0: svc_download, block (short), the size on block 0 (a long;
// -1 and a message: refused), the length (short), the data. The stock-pak refusal never fires:
// FS_idPak gets "main/pak6.pk3", stock names have no extension (docs/quirks.md)
void SV_WriteDownloadToClient(sv_client_t *cl, msg_t *m)
{
	if (!cl->dl.name[0])
		return;
	if (!cl->dl.f) {
		const char *err;
		int n = SV_ClientNum(cl), id = FS_IdPak(cl->dl.name);
		Com_Printf("clientDownload: %d : begining \"%s\"\n", n, cl->dl.name);
		if (!id && Cvar_VariableIntegerValue("sv_allowDownload") &&
		    (cl->dl.f = FS_SV_OpenPak(cl->dl.name, &cl->dl.size)) && cl->dl.size > 0) {
			cl->dl.client_block = cl->dl.current_block = cl->dl.xmit_block = 0;
			cl->dl.count = cl->dl.eof = 0;
		} else {
			if (cl->dl.f)
				SDL_CloseIO(cl->dl.f), cl->dl.f = NULL;
			if (id) {
				Com_Printf("clientDownload: %d : \"%s\" cannot download id pk3 files\n", n, cl->dl.name);
				err = "EXE_CANTAUTODLGAMEPAK\x15%s";
			} else if (!Cvar_VariableIntegerValue("sv_allowDownload")) {
				Com_Printf("clientDownload: %d : \"%s\" download disabled", n, cl->dl.name);
				err = Cvar_VariableIntegerValue("sv_pure") ? "EXE_AUTODL_SERVERDISABLED_PURE\x15%s"
									     : "EXE_AUTODL_SERVERDISABLED\x15%s";
			} else {
				Com_Printf("clientDownload: %d : \"%s\" file not found on server\n", n, cl->dl.name);
				err = "EXE_AUTODL_FILENOTONSERVER\x15%s";
			}
			char text[256];
			snprintf(text, sizeof text, err, cl->dl.name);
			MSG_WriteByte(m, svc_download);
			MSG_WriteShort(m, 0);
			MSG_WriteLong(m, -1);
			MSG_WriteString(m, text);
			cl->dl.name[0] = 0;
			return;
		}
	}
	// fill the window
	while (cl->dl.current_block - cl->dl.client_block < 8 && cl->dl.size != cl->dl.count) {
		int k = cl->dl.current_block & 7;
		if (!cl->dl.block[k])
			cl->dl.block[k] = calloc(1, 2048);
		int r = (int)SDL_ReadIO(cl->dl.f, cl->dl.block[k], 2048);
		if (r <= 0) {
			cl->dl.count = cl->dl.size; // a read error ends the file
			break;
		}
		cl->dl.block_size[k] = r;
		cl->dl.current_block++;
		cl->dl.count += r;
	}
	if (cl->dl.count == cl->dl.size && !cl->dl.eof && cl->dl.current_block - cl->dl.client_block < 8) {
		cl->dl.block_size[cl->dl.current_block++ & 7] = 0; // the empty block that ends it
		cl->dl.eof = 1;
	}
	// blocks per snapshot by the rate: 2048 bytes each, rounded
	int rate = cl->rate, max = Cvar_VariableIntegerValue("sv_maxRate"), blocks;
	if (max) {
		if (max < 1000)
			Cvar_Set("sv_MaxRate", "1000");
		if (max < rate)
			rate = max;
	}
	if (!rate)
		blocks = 1;
	else if ((blocks = (cl->snapshot_msec * rate / 1000 + 2048) / 2048) < 0)
		blocks = 1;
	else if (!blocks)
		return;
	while (blocks--) {
		if (cl->dl.client_block == cl->dl.current_block)
			return; // all sent and acknowledged
		if (cl->dl.xmit_block == cl->dl.current_block) {
			if (sv.time - cl->dl.send_time <= 1000)
				return;
			cl->dl.xmit_block = cl->dl.client_block; // no answer for a second: again
		}
		int k = cl->dl.xmit_block & 7;
		MSG_WriteByte(m, svc_download);
		MSG_WriteShort(m, cl->dl.xmit_block);
		if (!cl->dl.xmit_block)
			MSG_WriteLong(m, cl->dl.size);
		MSG_WriteShort(m, cl->dl.block_size[k]);
		if (cl->dl.block_size[k])
			MSG_WriteData(m, cl->dl.block[k], cl->dl.block_size[k]);
		Com_DPrintf("clientDownload: %d : writing block %d\n", SV_ClientNum(cl), cl->dl.xmit_block);
		cl->dl.xmit_block++;
		cl->dl.send_time = sv.time;
	}
}

// SV_ExecuteClientCommand 0x454f80: the engine's table, else the game's (when the client may)
static void SV_ExecuteClientCommand(const char *s, sv_client_t *cl, int ok)
{
	static const struct {
		const char *name;
		void (*fn)(sv_client_t *);
	} ucmds[] = {{"userinfo", SV_UpdateUserinfo_f}, {"disconnect", SV_Disconnect_f}, {"cp", SV_VerifyPaks_f},
		     {"vdr", SV_ResetPureClient_f}, {"download", SV_BeginDownload_f}, {"nextdl", SV_NextDownload_f},
		     {"stopdl", SV_StopDownload_f}, {"donedl", SV_DoneDownload_f}, {"retransdl", SV_RetransmitDownload_f}};
	XAnim_SetUser(1);
	Cmd_TokenizeString(s);
	for (size_t i = 0; i < sizeof ucmds / sizeof *ucmds; i++)
		if (!strcmp(Cmd_Argv(0), ucmds[i].name)) {
			ucmds[i].fn(cl);
			return;
		}
	if (ok)
		game->client_command(SV_ClientNum(cl));
}

// SV_ClientCommand 0x455060: 0 when the client got dropped
static int SV_ClientCommand(msg_t *m, sv_client_t *cl)
{
	int seq = MSG_ReadLong(m);
	char s[MAX_STRING_CHARS];
	SDL_strlcpy(s, MSG_ReadString(m), sizeof s);
	if (cl->last_client_command >= seq)
		return 1; // already run
	if (Cvar_VariableIntegerValue("sv_showCommands"))
		Com_Printf("clientCommand: %i : %s\n", seq, s);
	if (seq > cl->last_client_command + 1) {
		Com_Printf("Client %s lost %i clientCommands\n", cl->name, seq - cl->last_client_command + 1);
		SV_DropClient(cl, "EXE_LOSTRELIABLECOMMANDS");
		return 0;
	}
	int flood = strncmp(s, "team ", 5) && strncmp(s, "score ", 6) && strncmp(s, "mr ", 3), ok = 1;
	// not with a client in this process (cl_running: a listen server protects nobody)
	if (!Cvar_VariableIntegerValue("cl_running") && cl->state >= CS_ACTIVE && Cvar_VariableIntegerValue("sv_floodProtect") &&
	    sv.time < cl->next_reliable_time && flood) {
		ok = 0; // the original prints the tokenizer's last Cmd_Argv(0), not this command's
		Com_DPrintf("client text ignored for %s: %s\n", cl->name, Cmd_Argv(0));
	}
	if (flood)
		cl->next_reliable_time = sv.time + 800;
	SV_ExecuteClientCommand(s, cl, ok);
	cl->last_client_command = seq;
	snprintf(cl->last_client_command_string, sizeof cl->last_client_command_string, "%s", s);
	return 1;
}

// ---- usercmds

// MSG_SetDefaultUserCmd 0x445360: the first cmd of a message is a delta from one built out of
// the game's playerstate, as the client builds it from its predicted one
static void default_usercmd(const playerstate_t *ps, usercmd_t *c)
{
	memset(c, 0, sizeof *c);
	c->weapon = (uint8_t)ps->weapon;
	for (int i = 0; i < 2; i++) // float * float is exact in the x87's doubles
		c->angles[i] = ((int)((double)ps->viewangles[i] * (double)182.04445f) - ps->delta_angles[i]) & 0xffff;
	if (!(ps->pm_flags & PMF_PLAYING))
		return;
	if (ps->eflags & 0x40)
		c->wbuttons |= WBUTTON_PRONE, c->up = -127;
	else if (ps->eflags & 0x20)
		c->wbuttons |= WBUTTON_CROUCH, c->up = -127;
	if (ps->leanf > 0)
		c->wbuttons |= WBUTTON_LEANRIGHT;
	else if (ps->leanf < 0)
		c->wbuttons |= WBUTTON_LEANLEFT;
	if (ps->weapon_pos_frac != 0)
		c->buttons |= 0x10;
}

static int read_key(msg_t *m, int key, int bits) { return MSG_ReadBits(m, bits) ^ (key & ((1 << bits) - 1)); }
static int read_delta_key(msg_t *m, int key, int old, int bits) { return MSG_ReadBits(m, 1) ? read_key(m, key, bits) : old; }
static int read_delta_key_short(msg_t *m, int key, int old) { return MSG_ReadBits(m, 1) ? (int16_t)(MSG_ReadShort(m) ^ key) : old; }
static int read_delta_key_byte(msg_t *m, int key, int old) { return MSG_ReadBits(m, 1) ? (uint8_t)(MSG_ReadByte(m) ^ key) : old; }
static int hor_move(int f, int r) { return (f > 10 ? 1 : f < -10 ? 2 : 0) | (r > 10 ? 4 : r < -10 ? 8 : 0); } // 0x445430
static int vert_move(int u) { return u > 10 ? 1 : u < -10 ? 2 : 0; }                                       // 0x445460
static int8_t move_from(int f, int pos, int neg) { return f & pos ? 127 : f & neg ? -127 : 0; }            // 0x445480

// MSG_ReadDeltaUsercmdKey 0x4458e0: an unchanged cmd, a short one (fire, pitch, yaw, moves) or the
// whole one; the second half of the long one keyed with the serverTime too
static void read_delta_usercmd(msg_t *m, int key, const usercmd_t *from, usercmd_t *to)
{
	*to = *from;
	if (MSG_ReadBits(m, 1))
		to->server_time = from->server_time + MSG_ReadByte(m);
	else
		to->server_time = MSG_ReadLong(m);
	if (!read_key(m, key, 1))
		return;
	to->buttons &= ~1u;
	int short_form = !read_key(m, key, 1), k = short_form ? key ^ to->server_time : key;
	to->buttons |= (uint8_t)read_key(m, k, 1);
	to->angles[0] = read_delta_key_short(m, k, from->angles[0]) & 0xffff;
	to->angles[1] = read_delta_key_short(m, k, from->angles[1]) & 0xffff;
	int hor = read_delta_key(m, k, hor_move(from->forward, from->right), 4);
	to->forward = move_from(hor, 1, 2), to->right = move_from(hor, 4, 8);
	if (short_form)
		return;
	k = key ^ to->server_time;
	to->angles[2] = read_delta_key_short(m, k, from->angles[2]) & 0xffff;
	to->buttons &= 1;
	to->buttons |= (uint8_t)(read_delta_key(m, k, from->buttons >> 1, 6) << 1);
	to->wbuttons = (uint8_t)read_delta_key_byte(m, k, from->wbuttons);
	to->up = move_from(read_delta_key(m, k, vert_move(from->up), 2), 1, 2);
	to->weapon = (uint8_t)read_delta_key(m, k, from->weapon, 6);
}

// SV_ClientThink 0x455270
static void SV_ClientThink(sv_client_t *cl, const usercmd_t *cmd)
{
	cl->last_usercmd = *cmd;
	if (cl->state != CS_ACTIVE)
		return;
	XAnim_SetUser(1);
	game->client_think(SV_ClientNum(cl));
}

// SV_AddTestClient 0x4556e0 (game syscall 65): a slot through the usual connect from a bot address
// (bot<n>, n counting up), then its gamestate and the world at once; its number, -1 when full
int SV_AddTestClient(void)
{
	static int bot_port; // 0x14073e0
	int i;
	for (i = 0; i < sv.max_clients && sv.clients[i].state != CS_FREE; i++)
		;
	if (i == sv.max_clients)
		return -1;
	char cmd[MAX_STRING_CHARS];
	snprintf(cmd, sizeof cmd, "connect \"\\cg_predictItems\\1\\cl_anonymous\\0\\handicap\\100\\color\\4\\head\\default"
		 "\\model\\multi\\snaps\\20\\rate\\5000\\name\\bot%d\\protocol\\%d\"", bot_port, 1);
	Cmd_TokenizeString(cmd);
	netadr_t adr = {0, (uint16_t)bot_port++};
	SV_DirectConnect(adr);
	for (i = 0; i < sv.max_clients; i++)
		if (sv.clients[i].state != CS_FREE && NET_CompareAdr(adr, sv.clients[i].chan.remote))
			break;
	if (i == sv.max_clients)
		return -1;
	sv_client_t *cl = &sv.clients[i];
	cl->bot = 1;
	SV_SendClientGameState(cl);
	static const usercmd_t none;
	SV_ClientEnterWorld(cl, &none);
	return i;
}

// SV_BotFrame 0x45b150 (each SV_Frame before the game frames): every test client in the world thinks
// with a random command from the exe's rand (0x45b030): attack and button 0x40 each half the time,
// forward a third, back a third; none in a killcam (archiveTime set); its gun the playerstate's
void SV_BotFrame(void)
{
	if (++sv.frame_count == 0)
		sv.frame_count = 1;
	sv.in_frame = 1;
	for (int i = 0; i < sv.max_clients; i++) {
		sv_client_t *cl = &sv.clients[i];
		if (cl->state != CS_ACTIVE || !cl->bot) // ponytail: CS_ACTIVE for the original's gentity set
			continue;
		usercmd_t cmd = {0};
		cmd.weapon = ((const uint8_t *)sv.gclients + (size_t)i * sv.gclient_size)[0xb0];
		if (!game->get_archive_time(i)) {
			if (Com_Rand() < 16384) // rand() * (1 / 32768.f) < 0.5f
				cmd.buttons |= 1;
			if (Com_Rand() < 16384)
				cmd.buttons |= 0x40;
			if ((double)Com_Rand() * (1.0 / 32768) < (double)0.33f)
				cmd.forward = 127;
			else if (Com_Rand() < 16384)
				cmd.forward = -127;
		}
		cl->delta_message = (int)cl->chan.outgoing_sequence - 1;
		SV_ClientThink(cl, &cmd);
	}
	sv.in_frame = 0;
}

// SV_UserMove 0x4552c0
static void SV_UserMove(sv_client_t *cl, msg_t *m, int delta)
{
	cl->delta_message = delta ? cl->message_acknowledge : -1;
	if (cl->reliable_sequence - cl->reliable_acknowledge >= SV_RELIABLE_COMMANDS)
		return;
	int count = MSG_ReadByte(m);
	if (count < 1) {
		Com_Printf("cmdCount < 1\n");
		return;
	}
	if (count > 32) {
		Com_Printf("cmdCount > MAX_PACKET_USERCMDS\n");
		return;
	}
	int key = sv.checksum_feed ^ cl->message_acknowledge ^
		  Com_HashKey(cl->cmds[cl->reliable_acknowledge & (SV_RELIABLE_COMMANDS - 1)].text, 32);
	const playerstate_t *ps = (const playerstate_t *)((char *)sv.gclients + (size_t)SV_ClientNum(cl) * sv.gclient_size);
	usercmd_t base, cmds[32];
	default_usercmd(ps, &base);
	for (int i = 0; i < count; i++) {
		read_delta_usercmd(m, key, i ? &cmds[i - 1] : &base, &cmds[i]);
		if (!game->weapon_exists(cmds[i].weapon))
			cmds[i].weapon = (uint8_t)ps->weapon;
	}
	cl->frame_acked[cl->message_acknowledge & (PACKET_BACKUP - 1)] = sv.time;
	if (cl->state == CS_PRIMED) {
		XAnim_SetUser(1);
		SV_ClientEnterWorld(cl, &cmds[0]);
	}
	if (Cvar_VariableIntegerValue("sv_pure") && !cl->pure_authentic) {
		SV_DropClient(cl, "EXE_CANNOTVALIDATEPURECLIENT");
		return;
	}
	if (cl->state != CS_ACTIVE) {
		cl->delta_message = -1;
		return;
	}
	for (int i = 0; i < count; i++)
		if (cmds[i].server_time <= cmds[count - 1].server_time && cmds[i].server_time > cl->last_usercmd.server_time)
			SV_ClientThink(cl, &cmds[i]);
}

// SV_ExecuteClientMessage 0x455a00: a stale serverId gets the gamestate again (or, after a
// map_restart, enters the world); then the commands, then the moves
static void SV_ExecuteClientMessage(sv_client_t *cl, const uint8_t *block, int len)
{
	static uint8_t buf[MAX_MSGLEN];
	msg_t m;
	MSG_Init(&m, buf, sizeof buf);
	m.cursize = Huff_DecodeBlock(block, len, buf, sizeof buf);
	if (cl->server_id != sv.server_id) {
		if ((cl->server_id ^ sv.server_id) & 0xf0) {
			if (cl->message_acknowledge > cl->gamestate_message_num) {
				Com_DPrintf("%s : dropped gamestate, resending\n", cl->name);
				SV_SendClientGameState(cl);
			}
		} else if (cl->state == CS_PRIMED) {
			XAnim_SetUser(1);
			SV_ClientEnterWorld(cl, &cl->last_usercmd);
		}
		return;
	}
	int c;
	while ((c = MSG_ReadBits(&m, 2)) == 2) {
		if (!SV_ClientCommand(&m, cl) || cl->state == CS_ZOMBIE)
			return;
	}
	if (Cvar_VariableIntegerValue("sv_pure") && cl->pure_authentic == 2) { // 0x455634: a last snapshot
		cl->next_snapshot_time = -1;
		cl->state = CS_ACTIVE;
		SV_SendClientSnapshot(cl);
		SV_DropClient(cl, "EXE_UNPURECLIENTDETECTED");
	}
	if (c == 0)
		SV_UserMove(cl, &m, 1);
	else if (c == 1)
		SV_UserMove(cl, &m, 0);
	else if (c != 3)
		Com_Printf("WARNING: bad command byte %i for client %i\n", c, SV_ClientNum(cl));
}

// SV_PacketEvent 0x45aa70: [seq][qport][serverId][messageAcknowledge][reliableAcknowledge][block]
void SV_PacketEvent(netadr_t from, uint8_t *data, int len)
{
	static uint8_t msg[MAX_MSGLEN];
	if (len >= 4 && !memcmp(data, "\xff\xff\xff\xff", 4)) {
		SV_ConnectionlessPacket(from, data, len);
		return;
	}
	if (++sv.frame_count == 0) // the DObjs' skeletons are stale from here (0x45aaa6)
		sv.frame_count = 1;
	if (len < 6)
		return;
	int qport = data[4] | data[5] << 8;
	for (int i = 0; i < sv.max_clients; i++) {
		sv_client_t *cl = &sv.clients[i];
		if (cl->state == CS_FREE || cl->chan.remote.ip != from.ip || cl->chan.qport != qport)
			continue;
		if (cl->chan.remote.port != from.port) {
			Com_Printf("SV_ReadPackets: fixing up a translated port\n");
			cl->chan.remote.port = from.port;
		}
		uint32_t seq;
		int n = Netchan_Process(&cl->chan, data, len, msg, &seq);
		if (n < 9)
			return;
		cl->server_id = msg[0];
		memcpy(&cl->message_acknowledge, msg + 1, 4);
		if (cl->message_acknowledge < 0)
			return;
		memcpy(&cl->reliable_acknowledge, msg + 5, 4);
		if (cl->reliable_sequence - cl->reliable_acknowledge >= SV_RELIABLE_COMMANDS) {
			cl->reliable_acknowledge = cl->reliable_sequence;
			return;
		}
		// SV_Netchan_Decode 0x45b600
		Net_Scramble(msg + 9, n - 9, cl->server_id ^ cl->challenge ^ cl->message_acknowledge,
			     cl->cmds[cl->reliable_acknowledge & (SV_RELIABLE_COMMANDS - 1)].text);
		if (cl->state != CS_ZOMBIE) {
			cl->last_packet_time = sv.time;
			SV_ExecuteClientMessage(cl, msg + 9, n - 9);
		}
		return;
	}
	NET_ServerOutOfBandPrint(from, "disconnect");
}
