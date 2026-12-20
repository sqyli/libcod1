// libcod1 engine: the server frame (Q3's sv_main.c; CoDMP.exe 1.1 SV_Frame 0x45b1d0)
#include "server.h"
#include "game_api.h"
#include "net.h"
#include <SDL3/SDL_endian.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ---- server commands (the reliable queue)

// SV_IsFirstTokenEqual: the first space-separated tokens match
static int first_token_equal(const char *a, const char *b)
{
	for (; *b && *a && *b != ' ' && *a != ' '; a++, b++)
		if (*b != *a)
			return 0;
	if (*b && *b != ' ')
		return 0;
	return !*a || *a == ' ';
}

// SV_CanReplaceServerCommand 0x459760: an unsent reliable command this one supersedes: the same
// text, or the same kind for a/b/o/p/q/r/t, or the same first argument for d/v (configstrings,
// cvars); x/y/z (configstring pieces) never. -1: none
static int can_replace(const sv_client_t *cl, const char *cmd)
{
	for (int i = cl->reliable_sent + 1; i <= cl->reliable_sequence; i++) {
		const char *rc = cl->cmds[i & (SV_RELIABLE_COMMANDS - 1)].text;
		if (!cl->cmds[i & (SV_RELIABLE_COMMANDS - 1)].reliable)
			continue;
		char c = cmd[0];
		if (c != rc[0] || (c >= 'x' && c <= 'z'))
			continue;
		if (!strcmp(cmd + 1, rc + 1))
			return i;
		if (strchr("abopqrt", c))
			return i;
		if ((c == 'd' || c == 'v') && first_token_equal(rc + 2, cmd + 2))
			return i;
	}
	return -1;
}

// SV_CullIgnorableServerCommands 0x459870: the unsent unreliable ones go
static void cull_unreliable(sv_client_t *cl)
{
	int keep = cl->reliable_sent + 1;
	for (int i = keep; i <= cl->reliable_sequence; i++) {
		int from = i & (SV_RELIABLE_COMMANDS - 1), to = keep & (SV_RELIABLE_COMMANDS - 1);
		if (!cl->cmds[from].reliable)
			continue;
		if (to != from)
			cl->cmds[to] = cl->cmds[from];
		keep++;
	}
	cl->reliable_sequence = keep - 1;
}

// SV_AddServerCommand 0x4598e0
static void add_server_command(sv_client_t *cl, int reliable, const char *cmd)
{
	if (cl->bot)
		return;
	if (cl->reliable_sequence - cl->reliable_acknowledge >= 32 || cl->state != CS_ACTIVE) {
		cull_unreliable(cl);
		if (!reliable)
			return;
	}
	int r = can_replace(cl, cmd);
	if (r < 0)
		cl->reliable_sequence++;
	else
		for (int i = r + 1; i <= cl->reliable_sequence; i++, r++) // the rest moves up over it
			cl->cmds[r & (SV_RELIABLE_COMMANDS - 1)] = cl->cmds[i & (SV_RELIABLE_COMMANDS - 1)];
	if (cl->reliable_sequence - cl->reliable_acknowledge == SV_RELIABLE_COMMANDS + 1) {
		Com_Printf("===== pending server commands =====\n");
		int j;
		for (j = cl->reliable_acknowledge + 1; j <= cl->reliable_sequence; j++)
			Com_Printf("cmd %5d: %8d: %s\n", j, cl->cmds[j & (SV_RELIABLE_COMMANDS - 1)].time, cl->cmds[j & (SV_RELIABLE_COMMANDS - 1)].text);
		Com_Printf("cmd %5d: %8d: %s\n", j, sv.time, cmd);
		NET_ServerOutOfBandPrint(cl->chan.remote, "disconnect");
		if (cl->state != CS_ZOMBIE && !cl->drop_reason)
			cl->drop_reason = "EXE_SERVERCOMMANDOVERFLOW";
		reliable = 1;
		cmd = "w \"EXE_SERVERCOMMANDOVERFLOW\"";
	}
	// MSG_WriteReliableCommandToBuffer 0x4452d0: cleaned as MSG_WriteString, % as '.'
	char *out = cl->cmds[cl->reliable_sequence & (SV_RELIABLE_COMMANDS - 1)].text;
	size_t len = strlen(cmd);
	if (len >= MAX_STRING_CHARS)
		Com_Printf("WARNING: Reliable command is too long (%zu/%i) and will be truncated: '%s'\n", len, MAX_STRING_CHARS, cmd);
	if (!len)
		Com_Printf("WARNING: Empty reliable command\n");
	size_t i = 0;
	for (; i < MAX_STRING_CHARS - 1 && cmd[i]; i++) {
		unsigned char c = (unsigned char)cmd[i];
		c = c == 0x92 ? '\'' : c > 0x7f ? '.' : c;
		out[i] = c == '%' ? '.' : (char)c;
	}
	out[i] = 0;
	cl->cmds[cl->reliable_sequence & (SV_RELIABLE_COMMANDS - 1)].time = sv.time;
	cl->cmds[cl->reliable_sequence & (SV_RELIABLE_COMMANDS - 1)].reliable = reliable;
}

// SV_ExpandNewlines 0x4596c0: \n as "\\n", the localization markers 0x14/0x15 dropped
static const char *expand_newlines(const char *in)
{
	static char out[1024];
	unsigned n = 0;
	for (; *in && n <= 0x3fc; in++)
		if (*in == '\n')
			out[n++] = '\\', out[n++] = 'n';
		else if (*in != '\x14' && *in != '\x15')
			out[n++] = *in;
	out[n] = 0;
	return out;
}

// SV_SendServerCommand 0x459a90: to one client, or (NULL) every one from CS_PRIMED up
void SV_SendServerCommand(sv_client_t *cl, int reliable, const char *fmt, ...)
{
	char msg[MAX_MSGLEN];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(msg, sizeof msg, fmt, ap);
	va_end(ap);
	if (cl) {
		add_server_command(cl, reliable, msg);
		return;
	}
	if (Cvar_VariableIntegerValue("dedicated") && !strncmp(msg, "print", 5))
		Com_Printf("broadcast: %s\n", expand_newlines(msg));
	for (int i = 0; i < sv.max_clients; i++)
		if (sv.clients[i].state >= CS_PRIMED)
			add_server_command(&sv.clients[i], reliable, msg);
}

// 0x45afd0: the game's cvars, then its frame at svs.time
void SV_RunGameFrame(void)
{
	game->update_cvars();
	if (++sv.frame_count == 0) // 0x163a218, never 0
		sv.frame_count = 1;
	sv.in_frame = 1; // 0x14073d8
	game->run_frame(sv.time);
	sv.in_frame = 0;
}

// SV_CalcPings 0x45acb0: an active client's mean time from a snapshot to its acknowledgement over
// the acknowledged ones (999 with none, at most 999), also into its playerstate (gclient + 0x20c8)
void SV_CalcPings(void)
{
	for (int i = 0; i < sv.max_clients; i++) {
		sv_client_t *cl = &sv.clients[i];
		cl->ping = 999;
		if (cl->state != CS_ACTIVE || !sv.gclients)
			continue;
		int total = 0, count = 0;
		for (int f = 0; f < PACKET_BACKUP; f++)
			if (cl->frame_acked[f] > 0)
				count++, total += cl->frame_acked[f] - cl->frame_sent[f];
		if (count && total / count <= 999)
			cl->ping = total / count;
		*(int32_t *)((char *)sv.gclients + (size_t)i * sv.gclient_size + 0x20c8) = cl->ping;
	}
}

// SV_CheckTimeouts 0x45ae80: a zombie frees after sv_zombietime, a silent client drops after
// sv_timeout (5 frames of it in a row)
static void check_timeouts(void)
{
	int dropped = sv.time - 1000 * Cvar_VariableIntegerValue("sv_timeout");
	int zombie = sv.time - 1000 * Cvar_VariableIntegerValue("sv_zombietime");
	for (int i = 0; i < sv.max_clients; i++) {
		sv_client_t *cl = &sv.clients[i];
		if (cl->last_packet_time > sv.time) // the time wrapped
			cl->last_packet_time = sv.time;
		if (cl->bot)
			continue;
		if (cl->state == CS_ZOMBIE && cl->last_packet_time < zombie) {
			Com_Printf("Going from CS_ZOMBIE to CS_FREE for %s\n", cl->name);
			cl->state = CS_FREE;
		} else if (cl->state >= CS_CONNECTED && cl->last_packet_time < dropped) {
			if (++cl->timeout_count > 5) {
				SV_DropClient(cl, "EXE_TIMEDOUT");
				cl->state = CS_FREE;
			}
		} else
			cl->timeout_count = 0;
	}
}

// the masters sv_master1..5: an address is resolved by whoever first sees the cvar's new name (one
// modified flag), into that caller's own list (heartbeats 0x8e21e0, gameCompleteStatus 0x8e2248):
// the heartbeat at the map start clears the flag, so gameCompleteStatus keeps a zeroed address and
// sends nowhere (docs/quirks.md). Always port 20510. 0: no master in that cvar
typedef struct {
	netadr_t adr[5];
	int valid[5];
} master_list_t;
static master_list_t heartbeat_masters, complete_masters;

static int master_adr(master_list_t *l, int i, const char **name)
{
	static char seen[5][256]; // the name last resolved (the modified flag)
	char var[16], s[256];
	snprintf(var, sizeof var, "sv_master%d", i + 1);
	SDL_strlcpy(s, Cvar_VariableString(var), sizeof s);
	if (!*s)
		return 0;
	if (strcmp(s, seen[i])) {
		SDL_strlcpy(seen[i], s, sizeof seen[i]);
		Com_Printf("Resolving %s\n", s);
		if (!NET_StringToAdr(s, &l->adr[i])) {
			Com_Printf("Couldn't resolve address: %s\n", s);
			Cvar_Set(var, "");
			seen[i][0] = 0;
			return 0;
		}
		l->adr[i].port = SDL_Swap16BE(20510); // even with a port given: strstr(":", name) (docs/quirks.md)
		l->valid[i] = 1;
		const uint8_t *b = (const uint8_t *)&l->adr[i].ip;
		Com_Printf("%s resolved to %i.%i.%i.%i:%i\n", s, b[0], b[1], b[2], b[3], SDL_Swap16BE(l->adr[i].port));
	}
	*name = seen[i];
	return 1;
}

// SV_MasterHeartbeat 0x459ba0: with dedicated 2, every 3 minutes (sooner after a map start, the
// first client or the last slot taken, the last client gone, the heartbeat command), "heartbeat
// <name>" to each master
void SV_MasterHeartbeat(const char *name)
{
	if (Cvar_VariableIntegerValue("dedicated") != 2 || sv.time < sv.next_heartbeat_time)
		return;
	sv.next_heartbeat_time = sv.time + 180000;
	const char *host;
	for (int i = 0; i < 5; i++)
		if (master_adr(&heartbeat_masters, i, &host)) {
			Com_Printf("Sending heartbeat to %s\n", host);
			if (heartbeat_masters.valid[i])
				NET_ServerOutOfBandPrint(heartbeat_masters.adr[i], "heartbeat %s\n", name);
		}
}

// gameCompleteStatus 0x459d20 (operator command): with dedicated 2, the status packet to each master
void SV_GameCompleteStatus_f(void)
{
	const char *host;
	if (Cvar_VariableIntegerValue("dedicated") != 2)
		return;
	for (int i = 0; i < 5; i++)
		if (master_adr(&complete_masters, i, &host)) {
			Com_Printf("Sending gameCompleteStatus to %s\n", host);
			if (complete_masters.valid[i]) // the original sends to its zeroed address: nowhere
				SV_StatusPacket(complete_masters.adr[i], 1);
		}
}

// SV_Heartbeat_f 0x452b60: the next frame sends one
void SV_Heartbeat_f(void) { sv.next_heartbeat_time = HEARTBEAT_SOON; }

// 0x45b1d0: the packets, then game frames of 1000 / sv_fps ms while the residual allows
// (archived between them, 0x45de80) and the messages sent after the last (0x45e860)
void SV_Frame(int msec)
{
	static uint8_t pkt[MAX_MSGLEN];
	netadr_t from;
	int n;
	while ((n = NET_GetServerPacket(&from, pkt, sizeof pkt)) >= 0)
		if (sv.running)
			SV_PacketEvent(from, pkt, n);
	if (Cvar_VariableIntegerValue("sv_killserver")) { // 0x45b1e9
		SV_Shutdown("EXE_SERVERKILLED");
		Cvar_Set("sv_killserver", "0");
		return;
	}
	if (!sv.running)
		return;
	sv.restarted = 0;
	cvar_t *fps = Cvar_Get("sv_fps", "20", 0x100);
	if (fps->integer < 1)
		Cvar_Set("sv_fps", "10");
	int frame = 1000 / fps->integer;
	sv.time_residual += msec;
	if (sv.time_residual < frame)
		return;
	if (sv.time > 0x70000000) { // 0x45b23d: the server time would wrap (~21 days): the map again
		char map[64];
		SDL_strlcpy(map, Cvar_VariableString("mapname"), sizeof map);
		SV_Shutdown("EXE_SERVERRESTARTTIMEWRAP");
		Cbuf_AddText("map ");
		Cbuf_AddText(map);
		Cbuf_AddText("\n");
		return;
	}
	if (cvar_modified_flags & CVAR_SERVERINFO) { // 0x45b45f: changed info cvars to the clients
		SV_SetConfigstring(0, Cvar_InfoString(CVAR_SERVERINFO));
		cvar_modified_flags &= ~CVAR_SERVERINFO;
	}
	if (cvar_modified_flags & CVAR_SYSTEMINFO) {
		SV_SetConfigstring(1, Cvar_InfoString(CVAR_SYSTEMINFO));
		cvar_modified_flags &= ~CVAR_SYSTEMINFO;
	}
	if (cvar_modified_flags & CVAR_CONFIGSTRING)
		SV_SetCvarConfigstrings();
	SV_BotFrame();
	SV_CalcPings();
	for (;;) {
		sv.time_residual -= frame;
		sv.time += frame;
		SV_RunGameFrame();
		if (sv.time_residual < frame)
			break;
		SV_ArchiveSnapshot();
	}
	check_timeouts();
	SV_SendClientMessages();
	SV_ArchiveSnapshot();
	SV_MasterHeartbeat("COD-1");
}

int SV_Running(void)
{
	return sv.running;
}

// SV_Shutdown 0x459600: each connected client told unless an error is being handled (0x4594d0, twice: the message as a game print and
// the disconnect, flushed with a snapshot; test clients get only the snapshot), the masters' last
// heartbeat, the game shut down, the server state cleared (svs too: its time starts again)
void SV_Shutdown(const char *msg)
{
	if (!sv.running)
		return;
	Com_Printf("----- Server Shutdown -----\n");
	for (int k = 0; k < 2 && !Com_ErrorEntered(); k++) // after an error: no last words (the clients time out)
		for (int i = 0; i < sv.max_clients; i++) {
			sv_client_t *cl = &sv.clients[i];
			if (cl->state < CS_CONNECTED)
				continue;
			if (!cl->bot) {
				SV_SendServerCommand(cl, 1, "e \"%s\"", msg);
				SV_SendServerCommand(cl, 1, "w");
			}
			cl->next_snapshot_time = -1;
			SV_SendClientSnapshot(cl);
		}
	sv.next_heartbeat_time = -9999;
	SV_MasterHeartbeat("flatline");
	SV_ShutdownGameProgs();
	for (int i = 0; i < SV_MAX_CLIENTS; i++) {
		SV_CloseDownload(&sv.clients[i]);
		free(sv.clients[i].frames);
	}
	for (int i = 0; i < MAX_CONFIGSTRINGS; i++)
		free(sv.configstrings[i]);
	SV_ArchiveReset();
	memset(&sv, 0, sizeof sv);
	Cvar_Set("sv_running", "0");
	Com_Printf("---------------------------\n");
}

// killserver 0x452c10 (and sv_killserver 1, checked each frame)
void SV_KillServer_f(void) { SV_Shutdown("EXE_SERVERKILLED"); }
