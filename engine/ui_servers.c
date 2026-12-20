// libcod1 engine: the server browser. The client's side (CoDMP.exe's CL_*/LAN_*, Q3's cl_main.c and
// cl_ui.c): the local (LAN broadcast), internet (master server) and favorite server lists,
// <fs_homepath>/servercache.dat, pings through "getinfo". The UI module's side (ui_mp_x86.dll,
// Q3 TA's ui_main.c): the filtered and sorted display list, the uiScripts, the list box feeders
// and the browser's ownerdraws.
#include "common.h"
#include <SDL3/SDL_endian.h>
#include <SDL3/SDL_filesystem.h>
#include <SDL3/SDL_iostream.h>
#include <SDL3/SDL_time.h>
#include "keys.h"
#include "localize.h"
#include "net.h"
#include "renderer.h"
#include "ui_menu.h"
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { AS_LOCAL, AS_GLOBAL, AS_FAVORITES };
#define MAX_OTHER 128 // local and favorite servers
#define MAX_GLOBAL 2048
#define MAX_PINGS 16
#define PROTOCOL 1

typedef struct { // serverInfo_t (184 bytes in servercache.dat)
	netadr_t adr;
	char hostname[32], mapname[32], game[32];
	int nettype;
	char gametype[32];
	int clients, maxclients, minping, maxping, ping, visible, anonymous, pswrd;
} server_t;

static struct {
	server_t local[MAX_OTHER], global[MAX_GLOBAL], fav[MAX_OTHER];
	int num_local, num_global, num_fav; // num_global -1: waiting for the master
	netadr_t extra[MAX_GLOBAL];	    // globalServerAddresses: the master's beyond the list
	int num_extra;
	int ping_source; // pingUpdateSource
	struct {
		netadr_t adr; // port 0: a free slot
		int start, time;
		char info[1024];
	} pings[MAX_PINGS];
} lan;

static server_t *lan_list(int source, int *num, int *max)
{
	*max = source == AS_GLOBAL ? MAX_GLOBAL : MAX_OTHER;
	*num = source == AS_LOCAL ? lan.num_local : source == AS_GLOBAL ? lan.num_global : lan.num_fav;
	return source == AS_LOCAL ? lan.local : source == AS_GLOBAL ? lan.global : source == AS_FAVORITES ? lan.fav : NULL;
}

static server_t *lan_server(int source, int n) // 0x417ce0
{
	int num, max;
	server_t *list = lan_list(source, &num, &max);
	return list && n >= 0 && n < max ? &list[n] : NULL;
}

int LAN_GetServerCount(int source)
{
	int num, max;
	return lan_list(source, &num, &max) ? num : 0;
}

// Info_ValueForKey: "" when missing
static const char *info_value(const char *info, const char *key)
{
	static char out[2][256];
	static int which;
	char k[256];
	char *v = out[which ^= 1];
	*v = 0;
	while (*info == '\\') {
		const char *p = ++info;
		while (*info && *info != '\\')
			info++;
		snprintf(k, sizeof k, "%.*s", (int)(info - p), p);
		if (!*info)
			break;
		p = ++info;
		while (*info && *info != '\\')
			info++;
		if (!Q_stricmp(k, key)) {
			snprintf(v, 256, "%.*s", (int)(info - p), p);
			break;
		}
	}
	return v;
}

// CL_SetServerInfo (0x4129f0)
static void set_server_info(server_t *s, const char *info, int ping)
{
	if (info) {
		s->clients = atoi(info_value(info, "clients"));
		SDL_strlcpy(s->hostname, info_value(info, "hostname"), sizeof s->hostname);
		SDL_strlcpy(s->mapname, info_value(info, "mapname"), sizeof s->mapname);
		s->maxclients = atoi(info_value(info, "sv_maxclients"));
		SDL_strlcpy(s->game, info_value(info, "game"), sizeof s->game);
		SDL_strlcpy(s->gametype, info_value(info, "gametype"), sizeof s->gametype);
		s->nettype = atoi(info_value(info, "nettype"));
		s->minping = atoi(info_value(info, "minping"));
		s->maxping = atoi(info_value(info, "maxping"));
		s->anonymous = atoi(info_value(info, "sv_allowAnonymous"));
		s->pswrd = atoi(info_value(info, "pswrd"));
	}
	s->ping = ping;
}

static void set_info_by_address(netadr_t a, const char *info, int ping) // 0x412b30: every slot of every list
{
	for (int i = 0; i < MAX_OTHER; i++)
		if (NET_CompareAdr(lan.local[i].adr, a))
			set_server_info(&lan.local[i], info, ping);
	for (int i = 0; i < MAX_GLOBAL; i++)
		if (NET_CompareAdr(lan.global[i].adr, a))
			set_server_info(&lan.global[i], info, ping);
	for (int i = 0; i < MAX_OTHER; i++)
		if (NET_CompareAdr(lan.fav[i].adr, a))
			set_server_info(&lan.fav[i], info, ping);
}

static void init_server(server_t *s, netadr_t a) // CL_InitServerInfo: the visible flag kept
{
	int visible = s->visible;
	memset(s, 0, sizeof *s);
	s->adr = a, s->ping = -1, s->visible = visible;
}

// fix (1.3, read in 1.5's 0x4151c0/0x4142c0): pings timed by the system clock; 1.1 used the
// frame's time, so an answer read in the frame of the "getinfo" showed ping 1
static int ping_clock(void) { return (int)(Sys_Micros() / 1000); }

// CL_ServerInfoPacket (0x412c30): a ping's answer, or a LAN server answering the broadcast
static void server_info_packet(netadr_t from, const char *info)
{
	int protocol = atoi(info_value(info, "protocol"));
	if (protocol != PROTOCOL) {
		Com_DPrintf("Different protocol info packet: %s\n", info);
		return;
	}
	for (int i = 0; i < MAX_PINGS; i++)
		if (lan.pings[i].adr.port && !lan.pings[i].time && NET_CompareAdr(from, lan.pings[i].adr)) {
			lan.pings[i].time = ping_clock() - lan.pings[i].start + 1;
			Com_DPrintf("ping time %dms from %s\n", lan.pings[i].time, NET_AdrToString(from));
			// the info and its nettype (1: IP), Info_SetValueForKey's way: appended
			SDL_strlcpy(lan.pings[i].info, info, sizeof lan.pings[i].info - 16);
			strcat(lan.pings[i].info, "\\nettype\\1");
			set_info_by_address(from, lan.pings[i].info, lan.pings[i].time);
			return;
		}
	if (lan.ping_source != AS_LOCAL)
		return;
	int i;
	for (i = 0; i < MAX_OTHER && lan.local[i].adr.port; i++)
		if (NET_CompareAdr(lan.local[i].adr, from))
			return; // known: the pings fill it in
	if (i == MAX_OTHER) {
		Com_DPrintf("MAX_OTHER_SERVERS hit, dropping infoResponse\n");
		return;
	}
	lan.num_local = i + 1;
	init_server(&lan.local[i], from);
	lan.local[i].nettype = 4; // the address type (NA_IP); the pings make it the info's 1
	char line[1024];
	snprintf(line, sizeof line, "%s", info);
	if (line[0] && line[strlen(line) - 1] != '\n')
		SDL_strlcpy(line + strlen(line), "\n", sizeof line - strlen(line));
	Com_Printf("%s: %s", NET_AdrToString(from), line);
}

// CL_ServersResponsePacket (0x4107b0): "\" then 4 address bytes and a big-endian port, each; "\EOT" ends
static void servers_response(const uint8_t *p, int len)
{
	netadr_t a[256];
	int n = 0;
	Com_Printf("CL_ServersResponsePacket\n");
	if (lan.num_global == -1)
		lan.num_global = lan.num_extra = 0;
	const uint8_t *end = p + len;
	while (p + 1 < end) {
		while (p < end && *p != '\\')
			p++;
		p++;
		if (p >= end - 6)
			break;
		memcpy(&a[n].ip, p, 4);
		a[n].port = SDL_Swap16BE((uint16_t)(p[4] << 8 | p[5]));
		if (p[6] != '\\')
			break;
		Com_DPrintf("server: %d ip: %d.%d.%d.%d:%d\n", n, p[0], p[1], p[2], p[3], SDL_Swap16BE(a[n].port));
		n++;
		if (n > 255 || (p + 9 < end && p[7] == 'E' && p[8] == 'O' && p[9] == 'T'))
			break;
		if (p + 7 >= end)
			break;
		p += 6;
	}
	int i = 0;
	for (; i < n && lan.num_global < MAX_GLOBAL; i++)
		init_server(&lan.global[lan.num_global++], a[i]);
	for (; i < n && lan.num_extra < MAX_GLOBAL; i++)
		lan.extra[lan.num_extra++] = a[i];
	Com_Printf("%d servers parsed (total %d)\n", n, lan.num_extra + lan.num_global);
}

static void status_response(netadr_t from, const char *p, int len);

int LAN_Packet(netadr_t from, const uint8_t *pkt, int len)
{
	if (len < 4 || memcmp(pkt, "\xff\xff\xff\xff", 4))
		return 0;
	const char *s = (const char *)pkt + 4;
	if (len >= 16 && !strncmp(s, "infoResponse", 12) && (s[12] == '\n' || s[12] == ' ' || !s[12])) {
		char info[1024];
		int n = len - 4 - 13;
		snprintf(info, sizeof info, "%.*s", n > 0 ? n : 0, s + 13);
		server_info_packet(from, info);
		return 1;
	}
	if (len >= 15 && !strncmp(s, "statusResponse", 14) && (s[14] == '\n' || !s[14])) {
		status_response(from, s + 15, len - 4 - 15);
		return 1;
	}
	if (len >= 22 && !strncmp(s, "getserversResponse", 18)) {
		servers_response(pkt, len);
		return 1;
	}
	return 0;
}

// ---- pings

static int ping_count(void) // CL_GetPingQueueCount
{
	int n = 0;
	for (int i = 0; i < MAX_PINGS; i++)
		n += lan.pings[i].adr.port != 0;
	return n;
}

// CL_GetPing (0x4139f0): the time, 0 while waiting (cl_maxPing, at least 100 ms, after that it
// timed out: the elapsed time). The server takes the slot's info and answer time either way: a
// timed-out one gets 0 and the info of the slot's last answer (docs/quirks.md).
static int get_ping(int n)
{
	if (!lan.pings[n].adr.port)
		return 0;
	int t = lan.pings[n].time;
	if (!t) {
		t = ping_clock() - lan.pings[n].start;
		int max = Cvar_VariableIntegerValue("cl_maxPing");
		if (t < (max < 100 ? 100 : max))
			t = 0;
	}
	set_info_by_address(lan.pings[n].adr, lan.pings[n].info, lan.pings[n].time);
	return t;
}

// CL_UpdateVisiblePings_f (0x413de0): visible servers without a ping (-1) get a "getinfo", 16 at
// a time; finished pings free their slot. 1 while pings are out.
static int update_visible_pings(int source)
{
	int status = 0;
	if (source < 0 || source > AS_FAVORITES)
		return 0;
	lan.ping_source = source;
	int slots = ping_count();
	if (slots < MAX_PINGS) {
		int num, max;
		server_t *list = lan_list(source, &num, &max);
		for (int i = 0; i < num; i++) {
			server_t *s = &list[i];
			if (!s->visible)
				continue;
			if (s->ping == -1) {
				if (slots >= MAX_PINGS)
					break;
				int j;
				for (j = 0; j < MAX_PINGS; j++)
					if (lan.pings[j].adr.port && NET_CompareAdr(lan.pings[j].adr, s->adr))
						break;
				if (j < MAX_PINGS)
					continue; // already out
				status = 1;
				for (j = 0; j < MAX_PINGS && lan.pings[j].adr.port; j++)
					;
				lan.pings[j].adr = s->adr;
				lan.pings[j].start = ping_clock();
				lan.pings[j].time = 0;
				NET_Open();
				NET_OutOfBandPrint(s->adr, "getinfo xxx");
				slots++;
			} else if (!s->ping && source == AS_GLOBAL && lan.num_extra > 0)
				init_server(s, lan.extra[--lan.num_extra]); // no answer: the next of the master's
		}
	}
	if (slots)
		status = 1;
	for (int i = 0; i < MAX_PINGS; i++)
		if (lan.pings[i].adr.port && get_ping(i)) {
			lan.pings[i].adr.port = 0; // CL_ClearPing
			status = 1;
		}
	return status;
}

static void mark_visible(int source, int n, int visible) // LAN_MarkServerVisible (0x417ec0); n -1: all
{
	int num, max;
	server_t *list = lan_list(source, &num, &max);
	if (!list)
		return;
	if (n == -1)
		for (int i = 0; i < max; i++)
			list[i].visible = visible;
	else if (n >= 0 && n < max)
		list[n].visible = visible;
}

static void reset_pings(int source) // LAN_ResetPings
{
	int num, max;
	server_t *list = lan_list(source, &num, &max);
	for (int i = 0; list && i < max; i++)
		list[i].ping = -1;
}

// ---- servercache.dat (LAN_LoadCachedServers 0x417490 / LAN_SaveServersToCache 0x417570): the
// counts (global, favorites, the master's extra addresses), 0x64c00, then the global list (2048),
// the favorites (128) as serverInfo_t, the extra addresses (2048 x ip + port)

#define CACHE_SIZE 0x64c00
static const char *cache_path(const char *base) // FS_SV_*: in the home or base directory itself
{
	static char path[1024];
	snprintf(path, sizeof path, "%s/servercache.dat", Cvar_VariableString(base));
	return path;
}

static void put32(uint8_t *p, int v) { p[0] = v, p[1] = v >> 8, p[2] = v >> 16, p[3] = (uint32_t)v >> 24; }
static int get32(const uint8_t *p) { return (int)(p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24); }

// a serverInfo_t: netadr_t (type NA_IP 4, ip, ipx[10], port network order), the strings and ints
static void put_server(uint8_t *p, const server_t *s)
{
	memset(p, 0, 184);
	put32(p, s->adr.port ? 4 : 0);
	memcpy(p + 4, &s->adr.ip, 4);
	memcpy(p + 18, &s->adr.port, 2);
	memcpy(p + 0x14, s->hostname, 32), memcpy(p + 0x34, s->mapname, 32), memcpy(p + 0x54, s->game, 32);
	put32(p + 0x74, s->nettype);
	memcpy(p + 0x78, s->gametype, 32);
	const int v[] = {s->clients, s->maxclients, s->minping, s->maxping, s->ping, s->visible, s->anonymous, s->pswrd};
	for (int i = 0; i < 8; i++)
		put32(p + 0x98 + i * 4, v[i]);
}

static void get_server(const uint8_t *p, server_t *s)
{
	memset(s, 0, sizeof *s);
	memcpy(&s->adr.ip, p + 4, 4);
	memcpy(&s->adr.port, p + 18, 2);
	memcpy(s->hostname, p + 0x14, 31), memcpy(s->mapname, p + 0x34, 31), memcpy(s->game, p + 0x54, 31);
	s->nettype = get32(p + 0x74);
	memcpy(s->gametype, p + 0x78, 31);
	int *v[] = {&s->clients, &s->maxclients, &s->minping, &s->maxping, &s->ping, &s->visible, &s->anonymous, &s->pswrd};
	for (int i = 0; i < 8; i++)
		*v[i] = get32(p + 0x98 + i * 4);
}

static void load_cache(void)
{
	SDL_IOStream *f = SDL_IOFromFile(cache_path("fs_homepath"), "rb"); // FS_SV_FOpenFileRead: home, then base
	if (!f)
		f = SDL_IOFromFile(cache_path("fs_basepath"), "rb");
	uint8_t *b = malloc(16 + CACHE_SIZE);
	if (f && SDL_ReadIO(f, b, 16 + CACHE_SIZE) == 16 + CACHE_SIZE && get32(b + 12) == CACHE_SIZE) {
		lan.num_global = get32(b), lan.num_fav = get32(b + 4), lan.num_extra = get32(b + 8);
		for (int i = 0; i < MAX_GLOBAL; i++)
			get_server(b + 16 + i * 184, &lan.global[i]);
		for (int i = 0; i < MAX_OTHER; i++)
			get_server(b + 16 + MAX_GLOBAL * 184 + i * 184, &lan.fav[i]);
		for (int i = 0; i < MAX_GLOBAL; i++) {
			const uint8_t *a = b + 16 + (MAX_GLOBAL + MAX_OTHER) * 184 + i * 6;
			memcpy(&lan.extra[i].ip, a, 4), memcpy(&lan.extra[i].port, a + 4, 2);
		}
		lan.num_global = lan.num_global < 0 ? 0 : lan.num_global > MAX_GLOBAL ? MAX_GLOBAL : lan.num_global;
		lan.num_fav = lan.num_fav < 0 ? 0 : lan.num_fav > MAX_OTHER ? MAX_OTHER : lan.num_fav;
		lan.num_extra = lan.num_extra < 0 ? 0 : lan.num_extra > MAX_GLOBAL ? MAX_GLOBAL : lan.num_extra;
	}
	if (f)
		SDL_CloseIO(f);
	free(b);
}

static void save_cache(void)
{
	uint8_t *b = calloc(1, 16 + CACHE_SIZE);
	put32(b, lan.num_global < 0 ? 0 : lan.num_global), put32(b + 4, lan.num_fav), put32(b + 8, lan.num_extra);
	put32(b + 12, CACHE_SIZE);
	for (int i = 0; i < MAX_GLOBAL; i++)
		put_server(b + 16 + i * 184, &lan.global[i]);
	for (int i = 0; i < MAX_OTHER; i++)
		put_server(b + 16 + MAX_GLOBAL * 184 + i * 184, &lan.fav[i]);
	for (int i = 0; i < MAX_GLOBAL; i++) {
		uint8_t *a = b + 16 + (MAX_GLOBAL + MAX_OTHER) * 184 + i * 6;
		memcpy(a, &lan.extra[i].ip, 4), memcpy(a + 4, &lan.extra[i].port, 2);
	}
	// a temp file renamed over the cache: an interrupted save leaves the old one whole (1.4: corruption)
	char tmp[1040];
	snprintf(tmp, sizeof tmp, "%s.tmp", cache_path("fs_homepath"));
	SDL_IOStream *f = SDL_IOFromFile(tmp, "wb");
	if (f) {
		int ok = SDL_WriteIO(f, b, 16 + CACHE_SIZE) == 16 + CACHE_SIZE;
		ok &= SDL_CloseIO(f);
		if (!ok || !SDL_RenamePath(tmp, cache_path("fs_homepath")))
			SDL_RemovePath(tmp);
	}
	free(b);
}

// LAN_AddServer (0x417640): 1 added (visible, named), 0 already there, -1 full, -2 a bad address
static int add_server(int source, const char *name, const char *address)
{
	int num, max;
	server_t *list = lan_list(source, &num, &max);
	netadr_t a;
	if (!list || num >= max)
		return -1;
	if (!NET_StringToAdr(address, &a))
		return -2;
	for (int i = 0; i < num; i++)
		if (NET_CompareAdr(list[i].adr, a))
			return 0;
	server_t *s = &list[num];
	s->adr = a;
	SDL_strlcpy(s->hostname, name, sizeof s->hostname);
	s->visible = 1;
	*(source == AS_LOCAL ? &lan.num_local : source == AS_GLOBAL ? &lan.num_global : &lan.num_fav) = num + 1;
	return 1;
}

static void remove_server(int source, const char *address) // LAN_RemoveServer (0x4177d0)
{
	int num, max;
	server_t *list = lan_list(source, &num, &max);
	netadr_t a;
	if (!list || !NET_StringToAdr(address, &a))
		return;
	for (int i = 0; i < num; i++)
		if (NET_CompareAdr(list[i].adr, a)) {
			memmove(&list[i], &list[i + 1], (num - i - 1) * sizeof *list);
			*(source == AS_LOCAL ? &lan.num_local : source == AS_GLOBAL ? &lan.num_global : &lan.num_fav) = num - 1;
			return;
		}
}

// ---- commands

static void localservers_f(void) // 0x413710: twice "getinfo xxx" to the four server ports
{
	Com_Printf("Scanning for servers on the local network...\n");
	lan.num_local = 0;
	lan.ping_source = AS_LOCAL;
	for (int i = 0; i < MAX_OTHER; i++) { // emptied (ping 0), the visible flag kept
		int visible = lan.local[i].visible;
		memset(&lan.local[i], 0, sizeof lan.local[i]);
		lan.local[i].visible = visible;
	}
	for (int pass = 0; pass < 2; pass++)
		for (int i = 0; i < 4; i++)
			NET_Broadcast(PORT_SERVER + i, "getinfo xxx");
}

static void globalservers_f(void) // 0x413890: "getservers <protocol> [keywords]" to the master
{
	if (Cmd_Argc() < 3) {
		Com_Printf("usage: globalservers <master# 0-1> <protocol> [keywords]\n");
		return;
	}
	Com_Printf("Requesting servers from the master...\n");
	netadr_t to;
	NET_Open();
	if (!NET_StringToAdr("codmaster.activision.com:20510", &to))
		return;
	lan.num_global = -1;
	lan.ping_source = AS_GLOBAL;
	char cmd[1024];
	snprintf(cmd, sizeof cmd, "getservers %s", Cmd_Argv(2));
	for (int i = 3; i < Cmd_Argc(); i++)
		snprintf(cmd + strlen(cmd), sizeof cmd - strlen(cmd), " %s", Cmd_Argv(i));
	if (Cvar_VariableValue("fs_restrict") != 0)
		SDL_strlcpy(cmd + strlen(cmd), " demo", sizeof cmd - strlen(cmd));
	NET_OutOfBandPrint(to, "%s", cmd);
}

// ---- the UI's side (ui_main.c as the UI module has it)

static struct {
	int refresh_active, refresh_time, next_display_refresh; // serverStatus
	int display[MAX_GLOBAL], num_display, num_players;
	int current, sort_key, sort_dir;
	struct {
		char name[32], display[64]; // joinGameTypes: "All" (display "" = EXE_ALL), then the gametype scripts
	} gametypes[32];
	int num_gametypes;
} ui;

static int source(void) { return Cvar_VariableIntegerValue("ui_netSource"); }

// Q_stricmpn as CoDMP.exe has it (0x44aa90): signed characters, folded to upper case
static int cod_stricmp(const char *a, const char *b)
{
	for (;; a++, b++) {
		int ca = (signed char)*a, cb = (signed char)*b;
		if (ca != cb) {
			ca -= ca >= 'a' && ca <= 'z' ? 32 : 0;
			cb -= cb >= 'a' && cb <= 'z' ? 32 : 0;
			if (ca != cb)
				return ca < cb ? -1 : 1;
		}
		if (!ca)
			return 0;
	}
}

// letters only (color codes, digits, blanks dropped), then the whole names (1.5's 0x419b80)
static int name_cmp(const char *a, const char *b)
{
	char la[32], lb[32];
	const char *s[2] = {a, b};
	char *d[2] = {la, lb};
	for (int k = 0; k < 2; k++) {
		int n = 0;
		for (const char *p = s[k]; *p && n < 31; p++)
			if (isalpha((unsigned char)*p))
				d[k][n++] = *p;
		d[k][n] = 0;
	}
	int r = cod_stricmp(la, lb);
	return r ? r : cod_stricmp(a, b);
}

// LAN_CompareServers (0x417d40): keys 0 password, 1 host name, 2 map, 3 players, 4 game type,
// 5 ping; sortDir reverses. Fix (1.3, read in 1.5's 0x419c00): host names compare by their
// letters, and a tie goes to ping (ascending whatever sortDir), game type, then the host name;
// 1.1 left equal servers in qsort's order
static int compare_servers(int src, int key, int dir, int n1, int n2)
{
	const server_t *a = lan_server(src, n1), *b = lan_server(src, n2);
	if (!a || !b)
		return 0;
	int r = 0;
	switch (key) {
	case 0: r = a->pswrd == b->pswrd ? 0 : a->pswrd ? 1 : -1; break;
	case 1: r = name_cmp(a->hostname, b->hostname); break;
	case 2: r = cod_stricmp(a->mapname, b->mapname); break;
	case 3: r = a->clients < b->clients ? -1 : a->clients > b->clients; break;
	case 4: r = cod_stricmp(a->gametype, b->gametype); break;
	}
	if (!r) {
		if (key != 5)
			dir = 0;
		r = a->ping < b->ping ? -1 : a->ping > b->ping;
		if (!r)
			r = cod_stricmp(a->gametype, b->gametype);
		if (!r)
			r = name_cmp(a->hostname, b->hostname);
	}
	return dir ? (r < 0 ? 1 : r > 0 ? -1 : 0) : r;
}

static int sort_cmp(const void *a, const void *b)
{
	return compare_servers(source(), ui.sort_key, ui.sort_dir, *(const int *)a, *(const int *)b);
}

static void server_sort(int key, int resort) // UI_ServerSort (0x40009de0)
{
	if (!resort && ui.sort_key == key)
		return;
	ui.sort_key = key;
	UI_Qsort(ui.display, ui.num_display, sort_cmp);
}

static void insert_display(int num, int at) // UI_InsertServerIntoDisplayList (0x4000b6f0)
{
	if (at < 0 || at > ui.num_display)
		return;
	memmove(&ui.display[at + 1], &ui.display[at], (ui.num_display - at) * sizeof *ui.display);
	ui.display[at] = num;
	ui.num_display++;
}

static void remove_display(int num) // UI_RemoveServerFromDisplayList (0x4000b730)
{
	for (int i = 0; i < ui.num_display; i++)
		if (ui.display[i] == num) {
			memmove(&ui.display[i], &ui.display[i + 1], (--ui.num_display - i) * sizeof *ui.display);
			return;
		}
}

static void binary_insert(int num) // UI_BinaryServerInsert (0x4000b780)
{
	int len = ui.num_display, mid = len, offset = 0, res = 0;
	while (mid > 0) {
		mid = len >> 1;
		res = compare_servers(source(), ui.sort_key, ui.sort_dir, num, ui.display[offset + mid]);
		if (!res) {
			insert_display(num, offset + mid);
			return;
		}
		if (res == 1)
			offset += mid, len -= mid;
		else
			len -= mid;
	}
	insert_display(num, offset + (res == 1));
}

// UI_BuildServerDisplayList (0x4000b800): force 1 starts over, 2 rebuilds now without clearing;
// the servers that answered (favorites: all) pass the filters into the sorted list, and once in it
// stop being pinged (invisible)
static void build_display(int force)
{
	if (!force && CL_RealTime() < ui.next_display_refresh)
		return;
	if (force == 2)
		force = 0;
	int src = source();
	if (force) {
		ui.num_display = ui.num_players = 0;
		Menu_SetFeederSelection(NULL, FEEDER_SERVERS, 0);
		mark_visible(src, -1, 1);
	}
	int count = LAN_GetServerCount(src);
	if (count == -1 || (src == AS_LOCAL && !count)) { // waiting for the master / the LAN
		ui.num_display = ui.num_players = 0;
		ui.next_display_refresh = CL_RealTime() + 500;
		return;
	}
	int gt = Cvar_VariableIntegerValue("ui_joinGametype");
	for (int i = 0; i < count; i++) {
		server_t *s = lan_server(src, i);
		if (!s || !s->visible || !(s->ping > 0 || src == AS_FAVORITES))
			continue;
		ui.num_players += s->clients;
		if ((!Cvar_VariableIntegerValue("ui_browserShowEmpty") && !s->clients) ||
		    (!Cvar_VariableIntegerValue("ui_browserShowFull") && s->clients == s->maxclients) ||
		    (!Cvar_VariableIntegerValue("ui_browserShowPassword") && s->pswrd) ||
		    (!Cvar_VariableIntegerValue("ui_browserShowNoPassword") && !s->pswrd) ||
		    (gt > 0 && gt < ui.num_gametypes && ui.gametypes[gt].display[0] && Q_stricmp(s->gametype, ui.gametypes[gt].name))) {
			mark_visible(src, i, 0);
			continue;
		}
		// ponytail: ui_serverFilterType (the game/mod filter, default off) not checked
		if (src == AS_FAVORITES)
			remove_display(i);
		binary_insert(i);
		if (s->ping > 0)
			mark_visible(src, i, 0); // done with it
	}
	ui.refresh_time = CL_RealTime();
}

static void stop_refresh(void) // UI_StopServerRefresh (0x4000e9b0)
{
	if (!ui.refresh_active)
		return;
	ui.refresh_active = 0;
	Com_Printf("%d servers listed in browser with %d players.\n", ui.num_display, ui.num_players);
	int hidden = LAN_GetServerCount(source()) - ui.num_display;
	if (hidden > 0)
		Com_Printf("%d servers not listed (filtered out by game browser settings)\n", hidden);
}

// UI_StartServerRefresh (0x4000ea90): the date in ui_lastServerRefresh_<source>; full: the list
// starts over (local: broadcast, internet: the master), else the shown servers are pinged again
static void start_refresh(int full)
{
	static const char *const months[] = {"EXE_MONTH_ABV_JANUARY", "EXE_MONTH_ABV_FEBRUARY", "EXE_MONTH_ABV_MARCH",
		"EXE_MONTH_ABV_APRIL", "EXE_MONTH_ABV_MAY", "EXE_MONTH_ABV_JUN", "EXE_MONTH_ABV_JULY", "EXE_MONTH_ABV_AUGUST",
		"EXE_MONTH_ABV_SEPTEMBER", "EXE_MONTH_ABV_OCTOBER", "EXE_MONTH_ABV_NOVEMBER", "EXE_MONTH_ABV_DECEMBER"};
	SDL_Time now = 0;
	SDL_DateTime t = {.year = 1970, .month = 1, .day = 1};
	if (SDL_GetCurrentTime(&now))
		SDL_TimeToDateTime(now, &t, true); // local time
	char name[64], date[128];
	int src = source();
	snprintf(date, sizeof date, "%s %i, %i   %i:%02i", Loc_String(months[t.month - 1]), t.day, t.year, t.hour, t.minute);
	snprintf(name, sizeof name, "ui_lastServerRefresh_%i", src);
	Cvar_Set(name, date);
	if (!full) { // UI_UpdatePendingPings
		reset_pings(src);
		ui.refresh_active = 1;
		ui.refresh_time = CL_RealTime() + 1000;
		return;
	}
	ui.next_display_refresh = CL_RealTime() + 1000;
	ui.refresh_active = 1;
	ui.num_display = ui.num_players = 0;
	mark_visible(src, -1, 1);
	reset_pings(src);
	if (src == AS_LOCAL) {
		localservers_f();
		ui.refresh_time = CL_RealTime() + 1000;
		return;
	}
	ui.refresh_time = CL_RealTime() + 5000;
	if (src == AS_GLOBAL) {
		const char *p = Cvar_VariableString("debug_protocol");
		char cmd[256];
		if (*p)
			snprintf(cmd, sizeof cmd, "globalservers 0 %s full empty", p);
		else
			snprintf(cmd, sizeof cmd, "globalservers 0 %d full empty", Cvar_VariableIntegerValue("protocol"));
		Cmd_ExecuteString(cmd); // EXEC_NOW
	}
}

static void do_refresh(void) // UI_DoServerRefresh (0x4000ea00)
{
	if (!ui.refresh_active)
		return;
	int src = source(), wait = 0;
	if (src != AS_FAVORITES)
		wait = src == AS_LOCAL ? !LAN_GetServerCount(src) : LAN_GetServerCount(src) < 0;
	if (CL_RealTime() < ui.refresh_time && wait)
		return;
	if (update_visible_pings(src))
		ui.refresh_time = CL_RealTime() + 1000;
	else if (!wait) {
		build_display(2);
		stop_refresh();
	}
	build_display(0);
}

// UI_AddServerToFavorites (0x4000a4a0): a message in ui_favorite_message either way
static void add_favorite(const char *name, const char *address)
{
	const char *msg = !*name ? "EXE_FAVORITENAMEEMPTY" : !*address ? "EXE_FAVORITEADDRESSEMPTY" : NULL;
	if (!msg) {
		int r = add_server(AS_FAVORITES, name, address);
		msg = r == 0 ? "EXE_FAVORITEINLIST" : r == -1 ? "EXE_FAVORITELISTFULL" : r == -2 ? "EXE_BADSERVERADDRESS" : "EXE_FAVORITEADDED";
		if (r == 1)
			save_cache(); // ponytail: the original saves at shutdown; ours when the favorites change
	}
	char v[64];
	Com_Printf("%s\n", Loc_String(msg));
	snprintf(v, sizeof v, "@%s", msg);
	Cvar_Set("ui_favorite_message", v);
}

static server_t *current_server(void)
{
	return ui.current >= 0 && ui.current < ui.num_display ? lan_server(source(), ui.display[ui.current]) : NULL;
}

// ---- server status (the client's: CL_ServerStatus 0x413260, CL_GetServerStatus 0x4130e0,
// CL_ServerStatusResponse 0x413430): 16 slots of a "getstatus" each

static struct {
	netadr_t adr; // port 0: none
	char str[8192];
	int time, start, pending, retrieved;
} status[16];

static int status_slot(netadr_t a) // the address's slot, a retrieved one, else the oldest
{
	int i, best = -1;
	for (i = 0; i < 16; i++)
		if (NET_CompareAdr(a, status[i].adr))
			return i;
	for (i = 0; i < 16; i++)
		if (status[i].retrieved)
			return i;
	for (i = 0; i < 16; i++)
		if (best == -1 || status[i].start < status[best].start)
			best = i;
	return best;
}

static void status_send(int i, netadr_t a)
{
	status[i].adr = a;
	status[i].pending = 1;
	status[i].retrieved = status[i].time = 0;
	status[i].start = CL_RealTime(); // ponytail: Com_Milliseconds
	NET_Open();
	NET_OutOfBandPrint(a, "getstatus");
}

// 1 with the answer in out (then the slot is free again); a pending one is asked again after
// cl_serverStatusResendTime. address NULL: all slots free; out NULL: this one free.
static int CL_ServerStatus(const char *address, char *out, int size)
{
	netadr_t a;
	if (!address) {
		for (int i = 0; i < 16; i++)
			status[i].adr.port = 0, status[i].retrieved = 1;
		return 0;
	}
	if (!NET_StringToAdr(address, &a))
		return 0;
	int i = status_slot(a);
	if (!out) {
		status[i].retrieved = 1;
		return 0;
	}
	if (NET_CompareAdr(a, status[i].adr)) {
		if (!status[i].pending) {
			SDL_strlcpy(out, status[i].str, size);
			status[i].retrieved = 1;
			status[i].start = 0;
			return 1;
		}
		if (CL_RealTime() - Cvar_VariableIntegerValue("cl_serverStatusResendTime") > status[i].start)
			status_send(i, a);
	} else if (status[i].retrieved)
		status_send(i, a);
	return 0;
}

// the info string, "\", then "\<player line>" each, then "\"
static void status_response(netadr_t from, const char *p, int len)
{
	int i;
	for (i = 0; i < 16 && !NET_CompareAdr(from, status[i].adr); i++)
		;
	if (i == 16)
		return;
	char *out = status[i].str;
	const char *end = p + (len > 0 ? len : 0);
	int n = 0, size = sizeof status[i].str;
	for (int line = 0; p < end && *p; line++) { // MSG_ReadStringLine each
		const char *e = p;
		while (e < end && *e && *e != '\n')
			e++;
		if (line > 0 && e == p)
			break; // an empty line ends the players
		n += snprintf(out + n, n < size ? size - n : 0, line ? "\\%.*s" : "%.*s\\", (int)(e - p), p);
		p = e < end && *e == '\n' ? e + 1 : e;
	}
	if (!n)
		n += snprintf(out, size, "\\");
	if (n < size)
		snprintf(out + n, size - n, "\\");
	status[i].time = CL_RealTime();
	status[i].pending = 0;
}

// ---- the UI's server status popup (UI_GetServerStatusInfo 0x4000bcc0, UI_SortServerStatusInfo
// 0x4000bbb0, UI_BuildServerStatus 0x4000c500): lines of 4 columns, "address", the info keys and
// values, a blank line, the column titles, then "num score ping name" per player

static struct {
	char address[64];
	const char *lines[128][4];
	char text[1024], nums[192];
	int num_lines, next_update;
} sstatus;

static void status_sort(void) // known keys to the top in this order, renamed, 0/1 as no/yes
{
	static const struct {
		const char *key, *name;
		int yesno;
	} keys[] = {{"sv_hostname", "@EXE_SV_INFO_SERVERNAME", 0}, {"address", "@EXE_SV_INFO_ADDRESS", 0},
		{"pswrd", "@EXE_SV_INFO_PASSWORD", 1}, {"gamename", "@EXE_SV_INFO_GAMENAME", 0},
		{"g_gametype", "@EXE_SV_INFO_GAMETYPE", 0}, {"sv_pure", "@EXE_SV_INFO_PURE", 1},
		{"mapname", "@EXE_SV_INFO_MAP", 0}, {"shortversion", "@EXE_SV_INFO_VERSION", 0},
		{"protocol", "@EXE_SV_INFO_PROTOCOL", 0}, {"sv_maxping", "@EXE_SV_INFO_MAXPING", 0},
		{"sv_minping", "@EXE_SV_INFO_MINPING", 0}, {"sv_maxrate", "@EXE_SV_INFO_MAXRATE", 0},
		{"sv_floodprotect", "@EXE_SV_INFO_FLOODPROTECT", 0}, {"sv_allowanonymous", "@EXE_SV_INFO_ALLOWANON", 0},
		{"sv_maxclients", "@EXE_SV_INFO_MAXCLIENTS", 0}, {"sv_privateclients", "@EXE_SV_INFO_PRIVATECLIENTS", 0}};
	int at = 0;
	for (size_t k = 0; k < sizeof keys / sizeof *keys; k++)
		for (int i = 0; i < sstatus.num_lines; i++) {
			const char **l = sstatus.lines[i], **t = sstatus.lines[at];
			if (!l[1] || l[1][0] || Q_stricmp(l[0], keys[k].key))
				continue;
			const char *key = t[0], *value = t[3];
			t[0] = l[0], t[3] = l[3], l[0] = key, l[3] = value;
			if (keys[k].name[0])
				t[0] = keys[k].name;
			if (keys[k].yesno)
				t[3] = atol(t[3]) ? "@EXE_YES" : "@EXE_NO";
			at++;
		}
}

static int status_info(const char *address)
{
	memset(&sstatus.lines, 0, sizeof sstatus.lines);
	sstatus.num_lines = 0;
	memset(sstatus.text, 0, sizeof sstatus.text);
	memset(sstatus.nums, 0, sizeof sstatus.nums);
	if (!CL_ServerStatus(address, sstatus.text, sizeof sstatus.text))
		return 0;
	SDL_strlcpy(sstatus.address, address, sizeof sstatus.address);
	const char **l = sstatus.lines[sstatus.num_lines++];
	l[0] = "address", l[1] = l[2] = "", l[3] = sstatus.address;
	char *p = sstatus.text;
	while (*p && (p = strchr(p, '\\'))) { // key\value pairs up to "\\"
		*p++ = 0;
		if (*p == '\\')
			break;
		l = sstatus.lines[sstatus.num_lines];
		l[0] = p, l[1] = l[2] = "";
		if (!(p = strchr(p, '\\')))
			break;
		*p++ = 0;
		l[3] = p;
		if (++sstatus.num_lines > 127)
			break;
	}
	if (sstatus.num_lines < 125) {
		l = sstatus.lines[sstatus.num_lines++];
		l[0] = l[1] = l[2] = l[3] = "";
		l = sstatus.lines[sstatus.num_lines++];
		l[0] = "@EXE_SV_INFO_NUM", l[1] = "@EXE_SV_INFO_SCORE", l[2] = "@EXE_SV_INFO_PING", l[3] = "@EXE_SV_INFO_NAME";
		int num = 0, len = 0;
		while (p && *p) { // \score ping "name"
			if (*p == '\\')
				*p++ = 0;
			char *ping = strchr(p, ' '), *name;
			if (!ping)
				break;
			*ping++ = 0;
			if (!(name = strchr(ping, ' ')))
				break;
			*name++ = 0;
			char *n = sstatus.nums + len;
			len += snprintf(n, sizeof sstatus.nums - len, "%d", num) + 1;
			l = sstatus.lines[sstatus.num_lines];
			l[0] = n, l[1] = p, l[2] = ping, l[3] = name;
			if (++sstatus.num_lines > 127 || !(p = strchr(name, '\\')))
				break;
			*p++ = 0;
			num++;
		}
	}
	status_sort();
	return 1;
}

static void build_status(int force)
{
	if (!force) {
		if (!sstatus.next_update || sstatus.next_update > CL_RealTime())
			return;
	} else {
		Menu_SetFeederSelection(NULL, FEEDER_SERVERSTATUS, 0);
		sstatus.num_lines = 0;
		CL_ServerStatus(NULL, NULL, 0);
	}
	if (ui.current < 0 || ui.current > ui.num_display || !ui.num_display) // sic: one past the end
		return;
	if (status_info(sstatus.address)) {
		sstatus.next_update = 0;
		CL_ServerStatus(sstatus.address, NULL, 0);
	} else
		sstatus.next_update = CL_RealTime() + 500;
}

// ---- maps (UI_LoadArenas 0x40007400: mp/*.arena) and game types (0x4000cf80)

static struct {
	char map[64], longname[64];
	int typebits, active;
} maps[128];
static int num_maps;

static void load_gametypes(void);

static int num_types(void) { return ui.num_gametypes - 1; } // the game types after "All"
static const char *type_name(int i) { return i >= 0 && i < num_types() ? ui.gametypes[i + 1].name : ""; }

static void load_arenas(void) // { map ... longname ... gametype "dm tdm ..." } blocks
{
	int n;
	char **files = FS_ListFiles("mp", "arena", &n);
	num_maps = 0;
	for (int f = 0; files && files[f] && num_maps < 64; f++) { // UI_ParseInfos: 64 in all
		char *buf;
		if (FS_ReadFile(files[f], (void **)&buf) < 0) { // FS_ListFiles: with the directory
			Com_Printf("^1file not found: %s\n", files[f]);
			continue;
		}
		const char *p = buf;
		while (num_maps < 64) {
			const char *t = Com_Parse(&p);
			if (!*t || strcmp(t, "{"))
				break;
			char map[64] = "", longname[64] = "", types[256] = "";
			for (;;) {
				char key[64];
				SDL_strlcpy(key, Com_Parse(&p), sizeof key);
				if (!key[0] || !strcmp(key, "}"))
					break;
				t = Com_Parse(&p);
				if (!Q_stricmp(key, "map"))
					SDL_strlcpy(map, t, sizeof map);
				else if (!Q_stricmp(key, "longname"))
					SDL_strlcpy(longname, t, sizeof longname);
				else if (!Q_stricmp(key, "gametype"))
					SDL_strlcpy(types, t, sizeof types);
			}
			SDL_strlcpy(maps[num_maps].map, map, sizeof maps[0].map);
			SDL_strlcpy(maps[num_maps].longname, longname, sizeof maps[0].longname);
			maps[num_maps].typebits = types[0] ? 0 : -1;
			for (const char *q = types; *(t = Com_Parse(&q));)
				for (int i = 0; i < num_types(); i++)
					if (!Q_stricmp(t, type_name(i)))
						maps[num_maps].typebits |= 1 << i;
			num_maps++;
		}
		FS_FreeFile(buf);
	}
	if (files)
		FS_FreeFileList(files);
}

static int count_maps(void) // UI_MapCountByGameType (0x4000b5c0): ui_netGametype's maps are active
{
	int n = 0, gt = Cvar_VariableIntegerValue("ui_netGametype");
	for (int i = 0; i < num_maps; i++)
		n += maps[i].active = (maps[i].typebits & 1 << (gt & 31)) != 0;
	return n;
}

static const char *selected_map(int index, int *actual) // UI_SelectedMap (0x4000c6c0)
{
	*actual = 0;
	for (int i = 0, c = 0; i < num_maps; i++)
		if (maps[i].active && c++ == index) {
			*actual = i;
			return maps[i].longname;
		}
	return "";
}

static void set_int(const char *name, int v)
{
	char b[16];
	snprintf(b, sizeof b, "%d", v);
	Cvar_Set(name, b);
}

static void select_current_map(void) // 0x4000b610: in a game, its map in the list
{
	if (!Cvar_VariableIntegerValue("cl_ingame"))
		return;
	char map[64];
	SDL_strlcpy(map, info_value(CL_ConfigString(0), "mapname"), sizeof map);
	for (int i = 0, c = 0; i < num_maps; i++)
		if (maps[i].active) {
			if (!Q_stricmp(maps[i].map, map)) {
				Menu_SetFeederSelection(NULL, FEEDER_ALLMAPS, c);
				return;
			}
			c++;
		}
}

static void net_gametype_from_server(void) // 0x4000b510: ui_netGametype from g_gametype
{
	const char *g = Cvar_VariableString("g_gametype");
	for (int i = 0; i < num_types(); i++)
		if (!Q_stricmp(g, type_name(i))) {
			set_int("ui_netGametype", i);
			Cvar_Set("ui_netGametypeName", type_name(i));
			return;
		}
}

static int map_index(const char *cvar) // ui_currentNetMap / ui_currentMap
{
	int i = Cvar_VariableIntegerValue(cvar);
	if (i < 0 || i > num_maps) { // sic: one past the end passes
		Cvar_Set(cvar, "0");
		i = 0;
	}
	return i;
}

// ---- players (UI_BuildPlayerList 0x40008ed0: the names of the snapshot's clients, cleaned) and
// mods (UI_LoadMods 0x40009e10)

static struct {
	char names[64][32];
	int num, selected, next_refresh;
} players;

static void build_players(void)
{
	players.num = 0;
	int max = atoi(info_value(CL_ConfigString(0), "sv_maxclients"));
	for (int c = 0; c < max && c < 64; c++) {
		const char *n = CL_ClientName(c);
		if (!*n)
			continue;
		char *o = players.names[players.num++];
		int k = 0;
		for (; *n && k < 31; n++) { // Q_CleanStr: ^ colors and non-printables out
			if (n[0] == '^' && n[1] && n[1] != '^') {
				n++;
				continue;
			}
			if (*n >= 0x20 && *n < 0x7f)
				o[k++] = *n;
		}
		o[k] = 0;
	}
}

static struct {
	char buf[2048];
	const char *name[64], *desc[64];
	int num, selected;
} mods;

static void load_mods(void)
{
	int n = FS_GetModList(mods.buf, sizeof mods.buf);
	const char *p = mods.buf;
	for (mods.num = 0; mods.num < n && mods.num < 64; mods.num++) {
		mods.name[mods.num] = p;
		p += strlen(p) + 1;
		mods.desc[mods.num] = p;
		p += strlen(p) + 1;
	}
}

// UI_Update (0x4000a1e0): "uiScript update <cvar>" applies a menu cvar's side effects
static void ui_update(const char *name)
{
	int v = (int)Cvar_VariableValue(name);
	if (!Q_stricmp(name, "ui_SetName"))
		Cvar_Set("name", Cvar_VariableString("ui_Name"));
	else if (!Q_stricmp(name, "ui_setRate")) {
		float rate = Cvar_VariableValue("rate");
		Cvar_Set("cl_maxpackets", rate >= 5000 ? "30" : "15");
		Cvar_Set("cl_packetdup", rate < 5000 && rate >= 4000 ? "2" : "1");
	} else if (!Q_stricmp(name, "ui_GetName"))
		Cvar_Set("ui_Name", Cvar_VariableString("name"));
	else if (!Q_stricmp(name, "r_colorbits")) {
		if (v == 0 || v == 16) {
			Cvar_SetValue("r_depthbits", v);
			Cvar_SetValue("r_stencilbits", 0);
		} else if (v == 32)
			Cvar_SetValue("r_depthbits", 24);
	} else if (!Q_stricmp(name, "r_lodbias")) {
		if (v >= 0 && v <= 2)
			Cvar_SetValue("r_subdivisions", v == 0 ? 4 : v == 1 ? 12 : 20);
	} else if (!Q_stricmp(name, "ui_mousePitch"))
		Cvar_SetValue("m_pitch", v ? -0.022f : 0.022f);
}

int UI_MenuScript(int argc, char argv[][256])
{
	const char *c = argv[0];
	server_t *s;
	if (!Q_stricmp(c, "RefreshServers") || !Q_stricmp(c, "RefreshFilter")) {
		start_refresh(c[7] == 'S' || c[7] == 's');
		build_display(1);
	} else if (!Q_stricmp(c, "closeJoin")) { // stops a refresh, else back to the main menu
		if (ui.refresh_active) {
			stop_refresh();
			ui.next_display_refresh = 0;
			build_display(1);
		} else {
			UI_Close("joinserver");
			UI_Open("main");
		}
	} else if (!Q_stricmp(c, "StopRefresh")) {
		stop_refresh();
		ui.next_display_refresh = 0;
	} else if (!Q_stricmp(c, "UpdateFilter")) {
		if (source() == AS_LOCAL)
			start_refresh(1);
		build_display(1);
		UI_FeederSelection(FEEDER_SERVERS, 0);
	} else if (!Q_stricmp(c, "ServerSort")) { // the same column again flips the order
		if (argc < 2)
			return 1;
		int key = atoi(argv[1]);
		if (key == ui.sort_key)
			ui.sort_dir = !ui.sort_dir;
		server_sort(key, 1);
	} else if (!Q_stricmp(c, "JoinServer")) {
		Cvar_Set("cg_thirdPerson", "0");
		if ((s = current_server())) {
			char cmd[128];
			snprintf(cmd, sizeof cmd, "connect %s\n", NET_AdrToString(s->adr));
			Cbuf_AddText(cmd);
		}
	} else if (!Q_stricmp(c, "addFavorite")) {
		if (source() != AS_FAVORITES && (s = current_server())) {
			char name[32];
			SDL_strlcpy(name, s->hostname, sizeof name);
			add_favorite(name, NET_AdrToString(s->adr));
		}
	} else if (!Q_stricmp(c, "deleteFavorite")) {
		if (source() == AS_FAVORITES && (s = current_server())) {
			remove_server(AS_FAVORITES, NET_AdrToString(s->adr));
			save_cache();
		}
	} else if (!Q_stricmp(c, "createFavorite")) {
		if (source() == AS_FAVORITES) {
			char name[32], address[32];
			SDL_strlcpy(name, Cvar_VariableString("ui_favoriteName"), sizeof name);
			SDL_strlcpy(address, Cvar_VariableString("ui_favoriteAddress"), sizeof address);
			add_favorite(name, address);
		}
	} else if (!Q_stricmp(c, "ServerStatus")) { // the selected server's status popup
		s = current_server();
		SDL_strlcpy(sstatus.address, s ? NET_AdrToString(s->adr) : "", sizeof sstatus.address);
		build_status(1);
	} else if (!Q_stricmp(c, "loadArenas")) {
		load_gametypes();
		load_arenas();
		net_gametype_from_server();
		count_maps();
		Menu_SetFeederSelection(NULL, FEEDER_ALLMAPS, 0);
		select_current_map();
	} else if (!Q_stricmp(c, "StartServer")) { // our server; not dedicated: CL_MapLoading connects us
		Cvar_Set("cg_thirdPerson", "0");
		float d = Cvar_VariableValue("ui_dedicated");
		Cvar_SetValue("dedicated", d < 0 ? 0 : d > 2 ? 2 : d);
		int gt = Cvar_VariableIntegerValue("ui_netGametype"), m = Cvar_VariableIntegerValue("ui_currentNetMap");
		Cvar_Set("g_gametype", type_name(gt));
		char cmd[128];
		snprintf(cmd, sizeof cmd, "wait ; wait ; map %s\n", m >= 0 && m < num_maps ? maps[m].map : "");
		Cbuf_AddText(cmd);
	} else if (!Q_stricmp(c, "voteMap") || !Q_stricmp(c, "voteTypeMap")) {
		int m = Cvar_VariableIntegerValue("ui_currentNetMap");
		char cmd[256];
		if (c[4] == 'T' || c[4] == 't') // sic: no range check
			snprintf(cmd, sizeof cmd, "callvote typemap %s %s\n", type_name(Cvar_VariableIntegerValue("ui_netGametype")),
				 m >= 0 && m < num_maps ? maps[m].map : "");
		else if (m >= 0 && m < num_maps)
			snprintf(cmd, sizeof cmd, "callvote map %s\n", maps[m].map);
		else
			return 1;
		Cbuf_AddText(cmd);
	} else if (!Q_stricmp(c, "voteKick")) {
		if (players.selected >= 0 && players.selected < players.num) {
			char cmd[128];
			snprintf(cmd, sizeof cmd, "callvote kick \"%s\"\n", players.names[players.selected]);
			Cbuf_AddText(cmd);
		}
	} else if (!Q_stricmp(c, "LoadMods")) {
		load_mods();
	} else if (!Q_stricmp(c, "RunMod")) { // ponytail: no file system restart (vid_restart) yet
		if (mods.selected >= 0 && mods.selected < mods.num) {
			Cvar_Set2("fs_game", mods.name[mods.selected], 1);
			Com_Printf("fs_game %s: restart to load it\n", mods.name[mods.selected]);
		}
	} else if (!Q_stricmp(c, "clearError")) // error_popmenu's onClose
		Cvar_Set("com_errorMessage", "");
	else if (!Q_stricmp(c, "loadControls")) { // Controls_GetConfig 0x40014bf0: the bind items' keys, which
		// ours read live (Key_CommandKeys) when painting
	} else if (!Q_stricmp(c, "getCDKey")) { // (0x4000a740): the key in four groups of 4, the checksum
		char key[17], sum[5], part[5] = {0};
		CL_GetCDKey(key, sum);
		static const char *const names[5] = {"cdkey1", "cdkey2", "cdkey3", "cdkey4", "cdkey5"};
		for (int i = 0; i < 5; i++)
			Cvar_Set(names[i], "");
		if (strlen(key) == 16)
			for (int i = 0; i < 4; i++)
				memcpy(part, key + i * 4, 4), Cvar_Set(names[i], part);
		if (strlen(sum) == 4)
			Cvar_Set("cdkey5", sum);
	} else if (!Q_stricmp(c, "verifyCDKey")) { // (0x4000a892): checked, kept if right
		char key[1100] = "", sum[1100];
		for (int i = 1; i <= 4; i++) {
			char n[8];
			snprintf(n, sizeof n, "cdkey%d", i);
			SDL_strlcpy(key + strlen(key), Cvar_VariableString(n), sizeof key - strlen(key));
		}
		SDL_strlcpy(sum, Cvar_VariableString("cdkey5"), sizeof sum);
		int ok = CL_CDKeyValidate(key, sum);
		Cvar_Set("ui_cdkeyvalid", Loc_String(ok ? "EXE_CDKEYVALID" : "EXE_CDKEYINVALID"));
		if (ok)
			CL_SetCDKey(key, sum);
	}
	else if (!Q_stricmp(c, "startSingleplayer")) // (0x4000b418)
		Cbuf_AddText("startSingleplayer\n");
	else if (!Q_stricmp(c, "Quit")) // the quit popup's Yes
		Cbuf_AddText("quit\n");
	else if (!Q_stricmp(c, "update")) {
		if (argc > 1)
			ui_update(argv[1]);
	} else {
		// the UI module's others; ponytail: not done yet (find player, cd key, demos, language...)
		static const char *const known[] = {"resetDefaults", "saveControls",
			"loadGameInfo", "resetScores", "RunSPDemo", "LoadDemos", "LoadMovies",
			"playMovie", "RunDemo", "Quake3", "FoundPlayerServerStatus", "FindPlayer", "FoundPlayerJoinServer",
			"Controls", "Leave", "nextSkirmish", "SkirmishStart", "closeingame", "voteGame", "orders",
			"voiceOrdersTeam", "voiceOrders", "showSpecScores", "getLanguage", "verifyLanguage",
			"updateLanguage", NULL};
		for (int i = 0; known[i]; i++)
			if (!Q_stricmp(c, known[i])) {
				Com_DPrintf("uiScript %s: not done\n", c);
				return 1;
			}
		return 0;
	}
	return 1;
}

// ---- feeders (UI_FeederCount 0x4000c5b0, UI_FeederItemText 0x4000c7a0, UI_FeederSelection 0x4000cc40)

int UI_FeederCount(float feeder)
{
	if (feeder == FEEDER_SERVERS)
		return ui.num_display;
	if (feeder == FEEDER_MAPS || feeder == FEEDER_ALLMAPS)
		return count_maps();
	if (feeder == FEEDER_SERVERSTATUS)
		return sstatus.num_lines;
	if (feeder == FEEDER_PLAYER_LIST) { // rebuilt every 3 s
		if (players.next_refresh < CL_RealTime()) {
			players.next_refresh = CL_RealTime() + 3000;
			build_players();
		}
		return players.num;
	}
	if (feeder == FEEDER_MODS)
		return mods.num;
	return 0;
}

const char *UI_FeederItemText(float feeder, int index, int column, const char **pic)
{
	static char buf[64];
	int actual;
	*pic = NULL;
	if (feeder == FEEDER_MAPS || feeder == FEEDER_ALLMAPS)
		return selected_map(index, &actual);
	if (feeder == FEEDER_SERVERSTATUS) {
		if (index < 0 || index >= sstatus.num_lines || column < 0 || column > 3)
			return "";
		const char *t = sstatus.lines[index][column];
		return !t ? "" : *t == '@' ? Loc_String(t + 1) : t;
	}
	if (feeder == FEEDER_PLAYER_LIST)
		return index >= 0 && index < players.num ? players.names[index] : "";
	if (feeder == FEEDER_MODS) // the description, else the directory
		return index < 0 || index >= mods.num ? "" : *mods.desc[index] ? mods.desc[index] : mods.name[index];
	if (feeder != FEEDER_SERVERS || index < 0 || index >= ui.num_display)
		return "";
	const server_t *s = lan_server(source(), ui.display[index]);
	if (!s)
		return "";
	switch (column) {
	case 0: return s->pswrd ? "X" : "";
	case 1: return s->ping > 0 ? s->hostname : NET_AdrToString(s->adr);
	case 2: return s->mapname;
	case 3: snprintf(buf, sizeof buf, "%i (%i)", s->clients, s->maxclients); return buf;
	case 4: return s->gametype[0] ? s->gametype : "?";
	case 5:
		if (s->ping < 1)
			return "...";
		snprintf(buf, sizeof buf, "%i", s->ping);
		return buf;
	}
	return "";
}

const char *UI_FeederItemImage(float feeder, int index) // ponytail: no image feeders (maps, heads) yet
{
	(void)feeder, (void)index;
	return NULL;
}

void UI_FeederSelection(float feeder, int index)
{
	if (feeder == FEEDER_SERVERS)
		ui.current = index; // ponytail: the map's levelshot for UI_NETMAPPREVIEW (commented out in joinserver.menu)
	else if (feeder == FEEDER_MAPS || feeder == FEEDER_ALLMAPS) { // all maps set both current maps
		int actual;
		selected_map(index, &actual);
		set_int("ui_mapIndex", index);
		if (feeder == FEEDER_ALLMAPS)
			set_int("ui_currentMap", actual);
		set_int(feeder == FEEDER_MAPS ? "ui_currentMap" : "ui_currentNetMap", actual);
	} else if (feeder == FEEDER_PLAYER_LIST)
		players.selected = index;
	else if (feeder == FEEDER_MODS)
		mods.selected = index;
}

// ---- ownerdraws (UI_OwnerDraw 0x400094a0, UI_OwnerDrawVisible 0x40009780, UI_OwnerDrawHandleKey 0x40009c90)

enum {
	UI_NETSOURCE = 220, UI_MAPCINEMATIC = 244, UI_NETGAMETYPE, UI_SERVERREFRESHDATE = 247, UI_SERVERMOTD,
	UI_JOINGAMETYPE = 253, UI_STARTMAPCINEMATIC = 255
};

static void load_gametypes(void) // 0x4000cf80: "All", then maps/mp/gametypes/*.gsc not starting with _
{
	if (ui.num_gametypes)
		return;
	SDL_strlcpy(ui.gametypes[0].name, "All", sizeof ui.gametypes[0].name);
	ui.num_gametypes = 1;
	int n;
	char **files = FS_ListFiles("maps/mp/gametypes", "gsc", &n);
	for (int i = 0; files && files[i] && ui.num_gametypes < 32; i++) {
		const char *base = strrchr(files[i], '/') ? strrchr(files[i], '/') + 1 : files[i]; // FS_ListFiles: full paths
		if (base[0] == '_')
			continue;
		char *g = ui.gametypes[ui.num_gametypes].name, path[128], *buf;
		SDL_strlcpy(g, base, sizeof ui.gametypes[0].name);
		char *dot = strrchr(g, '.');
		if (dot && !Q_stricmp(dot, ".gsc"))
			*dot = 0;
		// the display name: maps/mp/gametypes/<name>.txt's first token, else the name
		SDL_strlcpy(ui.gametypes[ui.num_gametypes].display, g, sizeof ui.gametypes[0].display);
		snprintf(path, sizeof path, "maps/mp/gametypes/%s.txt", g);
		if (FS_ReadFile(path, (void **)&buf) >= 0) {
			char tok[64] = "";
			if (sscanf(buf, " \"%63[^\"]\"", tok) == 1 || sscanf(buf, " %63s", tok) == 1)
				SDL_strlcpy(ui.gametypes[ui.num_gametypes].display, tok, sizeof ui.gametypes[0].display);
			FS_FreeFile(buf);
		}
		ui.num_gametypes++;
	}
	if (files)
		FS_FreeFileList(files);
}

static const char *loc_format(const char *key) // the raw text (Loc_String fills its %s itself)
{
	const char *t = Loc_Find(key);
	return t ? t : key;
}

int UI_OwnerDraw(int id, const float rect[4], float x, float y, int font, float scale, const float color[4], int style)
{
	char text[256], name[64];
	float c[4];
	int src = source();
	memcpy(c, color, sizeof c);
	switch (id) {
	case UI_NETSOURCE: { // "Source:     Local"
		static const char *const sources[] = {"EXE_LOCAL", "EXE_INTERNET", "EXE_FAVORITES"};
		if (src < 0 || src > 2)
			src = 0;
		snprintf(text, sizeof text, "EXE_NETSOURCE\x14%s", sources[src]);
		SDL_strlcpy(text, Loc_Message(text), sizeof text);
		break;
	}
	case UI_JOINGAMETYPE: { // the filter's game type, "All"
		load_gametypes();
		int gt = Cvar_VariableIntegerValue("ui_joinGametype");
		if (gt < 0 || gt > ui.num_gametypes) // sic: one past the end passes
			gt = 0, Cvar_Set("ui_joinGametype", "0");
		const char *d = gt < ui.num_gametypes ? ui.gametypes[gt].display : "";
		SDL_strlcpy(text, Loc_String(*d ? d : "EXE_ALL"), sizeof text);
		break;
	}
	case UI_NETGAMETYPE: { // 0x40008820: the create server/callvote game type
		load_gametypes();
		int gt = Cvar_VariableIntegerValue("ui_netGametype");
		if (gt < 0 || gt > num_types()) { // sic: one past the end passes
			gt = 0;
			Cvar_Set("ui_netGametype", "0");
			Cvar_Set("ui_netGametypeName", type_name(0));
		}
		const char *d = gt < num_types() ? ui.gametypes[gt + 1].display : "";
		SDL_strlcpy(text, Loc_String(*d ? d : "EXE_ALL"), sizeof text);
		break;
	}
	case UI_MAPCINEMATIC:
	case UI_STARTMAPCINEMATIC: { // 0x400089e0: the selected map's levelshot (ui_currentMap / ui_currentNetMap)
		int m = map_index(id == UI_STARTMAPCINEMATIC ? "ui_currentNetMap" : "ui_currentMap");
		char shot[96] = "";
		if (m < num_maps) {
			static const char *const ext[] = {"dds", "jpg", "tga"};
			for (int k = 0; k < 3 && !shot[0]; k++) {
				snprintf(shot, sizeof shot, "levelshots/%s.%s", maps[m].map, ext[k]);
				if (!FS_FileExists(shot))
					shot[0] = 0;
			}
			if (shot[0])
				snprintf(shot, sizeof shot, "levelshots/%s", maps[m].map);
		}
		R_DrawStretchPic(rect[0], rect[1], rect[2], rect[3], 0, 0, 1, 1, shot[0] ? shot : "menu/art/unknownmap", NULL);
		return 1;
	}
	case UI_SERVERMOTD: // drawn by nothing in 1.1 (cl_motdString unused)
		return 1;
	case UI_SERVERREFRESHDATE:
		if (ui.refresh_active) { // pulsing to 0.8 of the color
			float t = (sinf((float)(CL_RealTime() / 75)) + 1) * 0.5f;
			for (int k = 0; k < 4; k++)
				c[k] = color[k] + t * (color[k] * 0.8f - color[k]);
			int n = LAN_GetServerCount(src);
			if (n >= 0)
				snprintf(text, sizeof text, loc_format("EXE_GETTINGINFOFORSERVERS"), n);
			else
				SDL_strlcpy(text, Loc_String("EXE_WAITINGFORMASTERSERVERRESPONSE"), sizeof text);
		} else {
			snprintf(name, sizeof name, "ui_lastServerRefresh_%i", src);
			snprintf(text, sizeof text, loc_format("EXE_REFRESHTIME"), Cvar_VariableString(name));
		}
		break;
	default:
		return 0;
	}
	R_DrawText(x, y, font, scale, c, text, style);
	return 1;
}

int UI_OwnerDrawKey(int id, int key)
{
	if (key != K_MOUSE1 && key != K_MOUSE2 && key != K_ENTER && key != K_KP_ENTER)
		return 0;
	int step = key == K_MOUSE2 ? -1 : 1;
	char v[16];
	if (id == UI_NETSOURCE) { // 0x40009b90: the next source, refreshed unless it's the internet
		int src = source() + step;
		src = src >= 3 ? 0 : src < 0 ? 2 : src;
		snprintf(v, sizeof v, "%d", src);
		Cvar_Set("ui_netSource", v);
		build_display(1);
		if (src != AS_GLOBAL)
			start_refresh(1);
		return 1;
	}
	if (id == UI_NETGAMETYPE) { // 0x40009a60: the next game type, its maps from the first
		load_gametypes();
		int gt = Cvar_VariableIntegerValue("ui_netGametype") + step;
		gt = gt < 0 ? num_types() - 1 : gt >= num_types() ? 0 : gt;
		set_int("ui_netGametype", gt);
		Cvar_Set("ui_netGametypeName", type_name(gt));
		Cvar_Set("ui_currentNetMap", "0");
		count_maps();
		Menu_SetFeederSelection(NULL, FEEDER_ALLMAPS, 0);
		select_current_map();
		return 1;
	}
	if (id == UI_JOINGAMETYPE) { // 0x40009b10
		load_gametypes();
		int gt = Cvar_VariableIntegerValue("ui_joinGametype") + step;
		gt = gt < 0 ? ui.num_gametypes - 1 : gt >= ui.num_gametypes ? 0 : gt;
		snprintf(v, sizeof v, "%d", gt);
		Cvar_Set("ui_joinGametype", v);
		build_display(1);
		return 1;
	}
	return 0;
}

int UI_OwnerDrawVisible(int flags) // UI_SHOW_FAVORITESERVERS 4, UI_SHOW_NOTFAVORITESERVERS 0x1000
{
	// ponytail: the other UI_SHOW_* flags (leader, demos, scores) count as shown
	if ((flags & 4) && source() != AS_FAVORITES)
		return 0;
	if ((flags & 0x1000) && source() == AS_FAVORITES)
		return 0;
	return 1;
}

void LAN_Init(void)
{
	Cmd_AddCommand("localservers", localservers_f);
	Cmd_AddCommand("globalservers", globalservers_f);
	Cvar_Get("cl_maxPing", "800", CVAR_ARCHIVE);
	// the UI's (its cvar table)
	Cvar_Get("ui_netSource", "0", CVAR_ARCHIVE);
	Cvar_Get("ui_joinGametype", "0", CVAR_ARCHIVE);
	Cvar_Get("ui_browserShowFull", "1", CVAR_ARCHIVE);
	Cvar_Get("ui_browserShowEmpty", "1", CVAR_ARCHIVE);
	Cvar_Get("ui_browserShowPassword", "1", CVAR_ARCHIVE);
	Cvar_Get("ui_browserShowNoPassword", "1", CVAR_ARCHIVE);
	Cvar_Get("ui_dedicated", "0", CVAR_ARCHIVE);
	Cvar_Get("ui_netGametype", "0", CVAR_ARCHIVE);
	Cvar_Get("ui_netGametypeName", "", CVAR_ARCHIVE);
	Cvar_Get("ui_mapIndex", "0", CVAR_ARCHIVE);
	Cvar_Get("ui_currentMap", "0", CVAR_ARCHIVE);
	Cvar_Get("ui_currentNetMap", "0", CVAR_ARCHIVE);
	Cvar_Get("ui_serverStatusTimeOut", "7000", CVAR_ARCHIVE);
	Cvar_Get("cl_serverStatusResendTime", "750", 0);
	// SV_Init's (0x459130) and the exe's dedicated: the create server menu shows them
	Cvar_Get("dedicated", "0", CVAR_LATCH);
	Cvar_Get("g_gametype", "dm", CVAR_SERVERINFO | CVAR_LATCH);
	Cvar_Get("sv_hostname", "CoDHost", CVAR_ARCHIVE | CVAR_SERVERINFO);
	Cvar_Get("sv_maxclients", "20", CVAR_SERVERINFO | CVAR_LATCH);
	Cvar_Get("sv_maxRate", "0", CVAR_ARCHIVE | CVAR_SERVERINFO);
	Cvar_Get("sv_minPing", "0", CVAR_ARCHIVE | CVAR_SERVERINFO);
	Cvar_Get("sv_maxPing", "0", CVAR_ARCHIVE | CVAR_SERVERINFO);
	Cvar_Get("sv_floodProtect", "1", CVAR_ARCHIVE | CVAR_SERVERINFO);
	Cvar_Get("sv_allowAnonymous", "0", CVAR_SERVERINFO);
	Cvar_Get("sv_privateClients", "0", CVAR_SERVERINFO);
	Cvar_Get("sv_pure", "1", CVAR_SERVERINFO | CVAR_SYSTEMINFO);
	// UI_Init (0x4000d5d4): the game types and maps, then ui_mousePitch and ui_netGametypeName
	load_gametypes();
	load_arenas();
	Cvar_Set("ui_mousePitch", Cvar_VariableValue("m_pitch") < 0 ? "1" : "0");
	Cvar_Set("ui_netGametypeName", type_name(Cvar_VariableIntegerValue("ui_netGametype")));
	load_cache();
}

void UI_ServersFrame(void) // UI_Refresh's: the browser's refresh, the server status popup's
{
	do_refresh();
	build_status(0);
}

// ---- the connect screen (UI_DrawConnectScreen 0x4000e4e0, UI_DisplayDownloadInfo 0x4000dea0)

static void paint_center(float x, float y, float scale, const float color[4], const char *text, int style)
{
	int size = Menu_Font(0, scale);
	R_DrawText(x - R_TextWidth(size, scale, text) / 2, y, size, scale, color, text, style);
}

static void paint_text(float x, float y, float scale, const float color[4], const char *text, int style)
{
	R_DrawText(x, y, Menu_Font(0, scale), scale, color, text, style);
}

// UI_ReadableSize 0x4000dc10
static void readable_size(char *out, int size, int bytes)
{
	if (bytes > 0x40000000)
		snprintf(out, size, "%d.%02d %s", bytes / 0x40000000, (int)(((bytes & 0xbfffffff) * 100LL) / 0x40000000), Loc_String("EXE_GIGABYTE"));
	else if (bytes > 0x100000)
		snprintf(out, size, "%d.%02d %s", bytes / 0x100000, (bytes & 0xfffff) * 100 / 0x100000, Loc_String("EXE_MEGABYTE"));
	else if (bytes > 0x400)
		snprintf(out, size, "%d %s", bytes / 0x400, Loc_String("EXE_KILOBYTE"));
	else
		snprintf(out, size, "%d %s", bytes, Loc_String("EXE_BYTES"));
}

// UI_PrintTime 0x4000dd90
static void print_time(char *out, int size, int secs)
{
	char a[32], b[32];
	if (secs > 3600) {
		SDL_strlcpy(a, Loc_String("EXE_HOURS"), sizeof a), SDL_strlcpy(b, Loc_String("EXE_MINUTES"), sizeof b);
		snprintf(out, size, "%d %s %d %s", secs / 3600, a, secs % 3600 / 60, b);
	} else if (secs > 60) {
		SDL_strlcpy(a, Loc_String("EXE_MINUTES"), sizeof a), SDL_strlcpy(b, Loc_String("EXE_SECONDS"), sizeof b);
		snprintf(out, size, "%d %s %d %s", secs / 60, a, secs % 60, b);
	} else
		snprintf(out, size, "%d %s", secs, Loc_String("EXE_SECONDS"));
}

static void download_info(const char *name, float cx, float y0, float scale)
{
	static const float black[4] = {0, 0, 0, 0.2f}, red[4] = {1, 0, 0, 0.15f}, grey[4] = {0.75f, 0.75f, 0.75f, 1};
	static int left[80], next; // the last estimates of the time left, averaged
	int size = Cvar_VariableIntegerValue("cl_downloadSize"), count = Cvar_VariableIntegerValue("cl_downloadCount");
	int start = Cvar_VariableIntegerValue("cl_downloadTime");
	R_DrawStretchPic(0, y0 + 184, 640, 85, 0, 0, 1, 1, "white", black);
	R_DrawStretchPic(0, y0 + 185, 640, 83, 0, 0, 1, 1, "white", black);
	R_DrawStretchPic(0, y0 + 186, 640, 81, 0, 0, 1, 1, "white", black);
	if (size > 0) {
		int w = (int)((float)count / size * 640);
		R_DrawStretchPic(0, y0 + 184, w + 2, 85, 0, 0, 1, 1, "white", red);
		R_DrawStretchPic(0, y0 + 185, w + 1, 83, 0, 0, 1, 1, "white", red);
		R_DrawStretchPic(0, y0 + 186, w, 81, 0, 0, 1, 1, "white", red);
	}
	paint_text(24, y0 + 210, scale, grey, Loc_String("EXE_DOWNLOADING"), 3);
	paint_text(24, y0 + 235, scale, grey, Loc_String("EXE_EST_TIME_LEFT"), 3);
	paint_text(24, y0 + 260, scale, grey, Loc_String("EXE_TRANS_RATE"), 3);
	char text[512], got[64], total[64], of[32], copied[32];
	name += strlen(name) > 8 ? 8 : strlen(name); // the original skips 8 characters ("main/z_d" of main/z_x.pk3)
	if (size > 0)
		snprintf(text, sizeof text, "%s (%d%%)", name, (int)(count * 100LL / size));
	else
		SDL_strlcpy(text, name, sizeof text);
	paint_text(192, y0 + 210, scale, grey, text, 3);
	readable_size(got, sizeof got, count), readable_size(total, sizeof total, size);
	SDL_strlcpy(of, Loc_String("EXE_OF"), sizeof of), SDL_strlcpy(copied, Loc_String("EXE_COPIED"), sizeof copied);
	if (count < 4096 || !start) {
		paint_center(cx, y0 + 235, scale, grey, Loc_String("EXE_ESTIMATING"), 0);
		snprintf(text, sizeof text, "(%s %s %s %s)", got, of, total, copied);
		paint_center(cx, y0 + 340, scale, grey, text, 0);
		return;
	}
	int secs = (CL_RealTime() - start) / 1000, rate = secs ? count / secs : 0;
	char rate_text[64];
	readable_size(rate_text, sizeof rate_text, rate);
	if (!size || !rate) {
		paint_center(cx, y0 + 235, scale, grey, Loc_String("EXE_ESTIMATING"), 0);
		if (!size)
			snprintf(text, sizeof text, "(%s %s)", got, copied);
		else
			snprintf(text, sizeof text, "(%s %s %s %s)", got, of, total, copied);
	} else {
		int t = size / rate;
		left[next] = t - (count / 1024) * t / (size / 1024 ? size / 1024 : 1);
		next = (next + 1) % 80;
		int sum = 0;
		for (int i = 0; i < 80; i++)
			sum += left[i];
		print_time(text, sizeof text, sum / 80);
		paint_text(264, y0 + 235, scale, grey, text, 3);
		snprintf(text, sizeof text, "(%s %s %s %s)", got, of, total, copied);
	}
	paint_center(cx, y0 + 320, scale, grey, text, 0);
	if (rate) {
		char line[128];
		snprintf(line, sizeof line, "%s/%s", rate_text, Loc_String("EXE_SECONDS"));
		paint_text(200, y0 + 260, scale, grey, line, 3);
	}
}

// the cgame's loading screen while it has no snapshot (CG_DrawInformation, 0x30018940): the map's
// levelshot over the screen, the progress bar (the original's: hunk use against the last load's;
// ours: before / after the world loads) at 200 470, white 0.25 with a white fill inset by 1
static void draw_loading(const char *map, float frac)
{
	static const float back[4] = {1, 1, 1, 0.25f};
	static const char *const ext[] = {"dds", "jpg", "tga"}; // asked as .tga: the image loader tries them all
	char shot[96];
	int have = 0;
	for (int k = 0; k < 3 && *map && !have; k++) {
		snprintf(shot, sizeof shot, "levelshots/%s.%s", map, ext[k]);
		have = FS_FileExists(shot);
	}
	if (have)
		snprintf(shot, sizeof shot, "levelshots/%s", map);
	R_DrawStretchPic(0, 0, 640, 480, 0, 0, 1, 1, have ? shot : "menu/art/unknownmap", NULL);
	R_DrawStretchPic(200, 470, 240, 10, 0, 0, 0, 1, "white", back);
	if (frac > 0)
		R_DrawStretchPic(201, 471, 238 * frac, 8, 0, 0, 0, 1, "white", NULL);
}

void UI_DrawLoadingScreen(float frac)
{
	draw_loading(info_value(CL_ConfigString(0), "mapname"), frac);
	UI_DrawConnectScreen();
}

void UI_DrawConnectScreen(void)
{
	static const float white[4] = {1, 1, 1, 1}, black[4] = {0, 0, 0, 1}, yellow[4] = {1, 1, 0, 1};
	const char *server, *message;
	int packets, state = CL_ConnectState(&server, &packets, &message);
	if (!state)
		return;
	if (state == 4)
		draw_loading(info_value(CL_ConfigString(0), "mapname"), 0);
	menu_t *connect = Menu_Find("Connect");
	if (connect && state < 4) // loading: over the cgame's loading screen, only the band (the overlay)
		Menu_PaintForced(connect, NULL);
	else
		R_DrawStretchPic(0, 0, 640, 96, 0, 0, 1, 1, "white", black);
	const float cx = 320, y0 = 55, scale = 0.5f;
	char text[1024];
	if (state < 4) {
		char key[512];
		snprintf(key, sizeof key, "EXE_CONNECTINGTO\x15%s", server);
		paint_center(cx, y0, scale, white, Loc_String(key), 0);
	} else { // loading: the game type and the map
		const char *info = CL_ConfigString(0), *gt = info_value(info, "g_gametype");
		const char *display = gt;
		for (int i = 1; i < ui.num_gametypes; i++)
			if (!Q_stricmp(ui.gametypes[i].name, gt) && ui.gametypes[i].display[0])
				display = ui.gametypes[i].display;
		paint_center(cx, y0, scale, white, Loc_String(display), 0);
		paint_center(cx, y0 + 30, scale, white, info_value(info, "mapname"), 0);
	}
	if (state < 3 && *message) { // the server's print, broken into lines (57 at most, at a blank after 41)
		char line[64];
		int n = 0, y = 265, len = (int)strlen(message);
		for (int i = 0; i < len; i++) {
			line[n] = message[i];
			if (n > 40 && i > 0 && message[i] == ' ')
				n = 57; // break here
			if (n >= 57 || i == len - 1) {
				line[n < 57 ? n + 1 : 57] = 0;
				paint_center(cx, (float)y, scale, yellow, line, 0);
				y += 22, n = 0;
				continue;
			}
			n++;
		}
	}
	const char *stage = NULL;
	if (state == 1 || state == 2) {
		// the localized text is a printf format ("Awaiting connection...%i"), va() on it in the original (0x4000e4e0)
		const char *fmt = Loc_String(state == 1 ? "EXE_AWAITINGCONNECTION" : "EXE_AWAITINGCHALLENGE");
		const char *at = strstr(fmt, "%i"); // (by hand: a mod's string is no format to trust)
		if (at)
			snprintf(text, sizeof text, "%.*s%d%s", (int)(at - fmt), fmt, packets, at + 2);
		else
			SDL_strlcpy(text, fmt, sizeof text);
		stage = text;
	} else if (state == 3) {
		const char *dl = Cvar_VariableString("cl_downloadName");
		if (*dl) {
			download_info(dl, cx, y0, scale);
			return;
		}
		stage = Loc_String("EXE_AWAITINGGAMESTATE");
	}
	if (stage)
		paint_center(cx, y0 + 30, scale, white, stage, 0);
}
