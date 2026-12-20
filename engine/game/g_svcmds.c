// libcod1 engine: server console commands for the game (g_svcmds_mp.c 0x20037e80..0x20038740):
// entitylist, the IP filter list (addip/removeip/listip, kept in g_banIPs; MP 1.1 never checks
// connections against it), and a dedicated server's chat.
#include "g_local.h"
#include "server.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_IPFILTERS 1024
typedef struct {
	uint32_t mask, compare; // compare -1: a free slot
} ipfilter_t;
static ipfilter_t ipfilters[MAX_IPFILTERS];
static int num_ipfilters;

// StringToFilter 0x20037e80: "a.b.c.d", missing or zero parts match anything
static int StringToFilter(const char *s, ipfilter_t *f)
{
	uint8_t b[4] = {0}, m[4] = {0};
	for (int i = 0; i < 4; i++) {
		if (*s < '0' || *s > '9') {
			G_Printf("Bad filter address: %s\n", s);
			return 0;
		}
		char num[128];
		int j = 0;
		while (*s >= '0' && *s <= '9')
			num[j++] = *s++;
		num[j] = 0;
		b[i] = (uint8_t)atoi(num);
		if (b[i])
			m[i] = 255;
		if (!*s)
			break;
		s++;
	}
	memcpy(&f->mask, m, 4);
	memcpy(&f->compare, b, 4);
	return 1;
}

// UpdateIPBans 0x20037f40: the list back into g_banIPs
static void UpdateIPBans(void)
{
	char list[1024] = "";
	for (int i = 0; i < num_ipfilters; i++) {
		uint32_t c = ipfilters[i].compare;
		if (c == 0xffffffff)
			continue;
		size_t n = strlen(list);
		snprintf(list + n, sizeof list - n, "%i.%i.%i.%i ", c & 0xff, c >> 8 & 0xff, c >> 16 & 0xff, c >> 24);
	}
	Cvar_Set("g_banIPs", list);
}

// AddIP 0x200380d0: into the first free slot (a bad address leaves it free)
static void AddIP(const char *s)
{
	int i;
	for (i = 0; i < num_ipfilters; i++)
		if (ipfilters[i].compare == 0xffffffff)
			break;
	if (i == num_ipfilters) {
		if (num_ipfilters == MAX_IPFILTERS) {
			G_Printf("IP filter list is full\n");
			return;
		}
		num_ipfilters++;
	}
	if (!StringToFilter(s, &ipfilters[i]))
		ipfilters[i].compare = 0xffffffff;
	UpdateIPBans();
}

// G_ProcessIPBans 0x20038140: g_banIPs' space-ended addresses (split in the cvar copy itself, as the DLL)
void G_ProcessIPBans(void)
{
	num_ipfilters = 0;
	char *s = g_banIPs.string, *t;
	while (*s && (t = strchr(s, ' '))) {
		while (*t == ' ')
			*t++ = 0;
		if (*s)
			AddIP(s);
		s = t;
	}
}

static void Svcmd_AddIP_f(void) // 0x200381f0
{
	if (Cmd_Argc() < 2) {
		G_Printf("Usage:  addip <ip-mask>\n");
		return;
	}
	char ip[1024];
	SDL_strlcpy(ip, Cmd_Argv(1), sizeof ip);
	AddIP(ip);
}

static void Svcmd_RemoveIP_f(void) // 0x20038280
{
	if (Cmd_Argc() < 2) {
		G_Printf("Usage:  sv removeip <ip-mask>\n");
		return;
	}
	char ip[1024];
	SDL_strlcpy(ip, Cmd_Argv(1), sizeof ip);
	ipfilter_t f;
	if (!StringToFilter(ip, &f))
		return;
	for (int i = 0; i < num_ipfilters; i++)
		if (ipfilters[i].mask == f.mask && ipfilters[i].compare == f.compare) {
			ipfilters[i].compare = 0xffffffff;
			G_Printf("Removed.\n");
			UpdateIPBans();
			return;
		}
	G_Printf("Didn't find %s.\n", ip);
}

// Svcmd_EntityList_f 0x20038380
static void Svcmd_EntityList_f(void)
{
	static const char *const types[] = {"ET_GENERAL          ", "ET_PLAYER           ", NULL, "ET_ITEM             ",
					    "ET_MISSILE          ", "ET_MOVER            ", "ET_PORTAL           ",
					    "ET_INVISIBLE        ", "ET_SCRIPTMOVER      "};
	for (int i = 1; i < level.num_entities; i++) {
		const gentity_t *e = &g_entities[i];
		if (!e->inuse)
			continue;
		G_Printf("%3i:", i);
		int t = e->s.etype;
		if (t >= 0 && t < (int)(sizeof types / sizeof *types) && types[t])
			G_Printf("%s", types[t]);
		else
			G_Printf("%3i                 ", t);
		if (e->classname)
			G_Printf("%s", SL_ConvertToString(e->classname));
		G_Printf("\n");
	}
}

// ConsoleCommand 0x20038590: 1 when the game took the command
int ConsoleCommand(void)
{
	char cmd[1024];
	SDL_strlcpy(cmd, Cmd_Argv(0), sizeof cmd);
	if (!Q_stricmp(cmd, "entitylist")) {
		Svcmd_EntityList_f();
		return 1;
	}
	if (!Q_stricmp(cmd, "addip")) {
		Svcmd_AddIP_f();
		return 1;
	}
	if (!Q_stricmp(cmd, "removeip")) {
		Svcmd_RemoveIP_f();
		return 1;
	}
	if (!Q_stricmp(cmd, "listip")) {
		Cbuf_InsertText("g_banIPs\n");
		return 1;
	}
	if (dedicated.integer) {
		SV_SendServerCommand(NULL, 0, "e \"GAME_SERVER\x15: %s\"", ConcatArgs(!Q_stricmp(cmd, "say")));
		return 1;
	}
	return 0;
}
