// libcod1 engine: console variables (Quake 3 semantics)
#include "common.h"
#include <SDL3/SDL_iostream.h>
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#define HASH_SIZE 256

static cvar_t *cvar_list, *hash_table[HASH_SIZE];

static int ms_stricmp(const char *a, const char *b)
{
	for (;; a++, b++) {
		int x = (unsigned char)*a, y = (unsigned char)*b;
		if (x >= 'A' && x <= 'Z')
			x += 32;
		if (y >= 'A' && y <= 'Z')
			y += 32;
		if (x != y || !x)
			return x - y;
	}
}

static unsigned hash_name(const char *name)
{
	unsigned h = 0;
	for (int i = 0; name[i]; i++)
		h += tolower((unsigned char)name[i]) * (i + 119);
	return h & (HASH_SIZE - 1);
}

cvar_t *Cvar_Find(const char *name)
{
	static namecache_t recent; // per-frame callers pass the same literals; cvars are never freed
	cvar_t *c = NameCache_Find(&recent, name, 0);
	if (c)
		return c;
	for (cvar_t *v = hash_table[hash_name(name)]; v; v = v->hash_next)
		if (!Q_stricmp(name, v->name)) {
			NameCache_Add(&recent, name, 0, v);
			return v;
		}
	return NULL;
}

static int valid_name(const char *s)
{
	return s && *s && !strpbrk(s, "\\\";");
}

static void set_string(cvar_t *v, const char *value)
{
	free(v->string);
	v->string = CopyString(value);
	v->value = strtof(value, NULL);
	v->integer = atoi(value);
	v->modified = 1;
	v->modification_count++;
	cvar_modified_flags |= v->flags;
}

static int compare_names(const void *a, const void *b)
{
	return Q_stricmp((*(cvar_t *const *)a)->name, (*(cvar_t *const *)b)->name);
}

cvar_t *Cvar_Get(const char *name, const char *value, int flags)
{
	cvar_t *v = name && value ? Cvar_Find(name) : NULL;
	if (!v && (!valid_name(name) || !value)) // checked when it is made
		Com_Error("Cvar_Get: bad name or value");
	if (v) {
		// a config created it first: the code's registration adopts it
		if ((v->flags & CVAR_USER_CREATED) && !(flags & CVAR_USER_CREATED) && value[0]) {
			v->flags &= ~CVAR_USER_CREATED;
			free(v->reset_string);
			v->reset_string = CopyString(value);
			if (flags & CVAR_ROM)
				set_string(v, value); // ROM values come from the code, never from configs
		}
		v->flags |= flags;
		if (!v->reset_string[0] && value[0]) {
			free(v->reset_string);
			v->reset_string = CopyString(value);
		}
		if (v->latched_string) { // a latched value set before registration takes effect now
			char *l = v->latched_string;
			v->latched_string = NULL;
			set_string(v, l);
			free(l);
		}
		return v;
	}
	v = Z_Malloc(sizeof *v);
	v->name = CopyString(name);
	v->reset_string = CopyString(value);
	v->flags = flags;
	set_string(v, value);
	cvar_t **at = &cvar_list; // sorted by MSVC _stricmp (lowercased, unsigned), as Cvar_Get 0x439350
	while (*at && ms_stricmp(name, (*at)->name) >= 0)
		at = &(*at)->next;
	v->next = *at;
	*at = v;
	cvar_modified_flags |= v->flags;
	unsigned h = hash_name(name);
	v->hash_next = hash_table[h];
	hash_table[h] = v;
	return v;
}

cvar_t *Cvar_Set2(const char *name, const char *value, int force)
{
	if (!valid_name(name)) {
		Com_Printf("invalid cvar name string: %s\n", name);
		value = NULL;
		return NULL;
	}
	cvar_t *v = Cvar_Find(name);
	if (!v)
		return value ? Cvar_Get(name, value, CVAR_USER_CREATED) : NULL;
	if (!value)
		value = v->reset_string;
	if (!force) {
		if (v->flags & CVAR_ROM) {
			Com_Printf("%s is read only.\n", name);
			return v;
		}
		if (v->flags & CVAR_INIT) {
			Com_Printf("%s is write protected.\n", name);
			return v;
		}
		cvar_t *cheats = Cvar_Find("sv_cheats"); // (0x163b408: Com_Init's sv_cheats)
		if ((v->flags & CVAR_CHEAT) && !(cheats && cheats->integer)) {
			Com_Printf("%s is cheat protected.\n", name);
			return v;
		}
		if (v->flags & CVAR_LATCH) {
			if (v->latched_string) {
				if (!strcmp(value, v->latched_string))
					return v;
				free(v->latched_string);
				v->latched_string = NULL;
			} else if (!strcmp(value, v->string))
				return v;
			Com_Printf("%s will be changed upon restarting.\n", name);
			v->latched_string = CopyString(value);
			v->modified = 1;
			return v;
		}
	} else if (v->latched_string) {
		free(v->latched_string);
		v->latched_string = NULL;
	}
	if (!strcmp(value, v->string))
		return v;
	set_string(v, value);
	return v;
}

// Cvar_SetCheatState 0x439bd0: every cheat cvar back to its default (a server without sv_cheats)
void Cvar_SetCheatState(void)
{
	for (cvar_t *v = Cvar_First(); v; v = v->next)
		if (v->flags & CVAR_CHEAT && strcmp(v->reset_string, v->string))
			Cvar_Set2(v->name, v->reset_string, 1);
}

cvar_t *Cvar_Set(const char *name, const char *value) { return Cvar_Set2(name, value, 1); }

void Cvar_SetValue(const char *name, float value)
{
	char s[64];
	if (value == (int)value)
		snprintf(s, sizeof s, "%i", (int)value);
	else
		snprintf(s, sizeof s, "%f", value);
	Cvar_Set(name, s);
}

const char *Cvar_VariableString(const char *name)
{
	cvar_t *v = Cvar_Find(name);
	return v ? v->string : "";
}

float Cvar_VariableValue(const char *name)
{
	cvar_t *v = Cvar_Find(name);
	return v ? v->value : 0;
}

int Cvar_VariableIntegerValue(const char *name)
{
	cvar_t *v = Cvar_Find(name);
	return v ? v->integer : 0;
}

// "name" prints it, "name value" sets it (console, not forced)
int Cvar_Command(void)
{
	cvar_t *v = Cvar_Find(Cmd_Argv(0));
	if (!v)
		return 0;
	if (Cmd_Argc() == 1) {
		Com_Printf("\"%s\" is:\"%s^7\" default:\"%s^7\"\n", v->name, v->string, v->reset_string);
		if (v->latched_string)
			Com_Printf("latched: \"%s\"\n", v->latched_string);
		return 1;
	}
	Cvar_Set2(v->name, Cmd_Argv(1), 0);
	return 1;
}

// ---- console commands

static void set_flagged(int flags)
{
	if (Cmd_Argc() < 3) {
		Com_Printf("usage: %s <variable> <value>\n", Cmd_Argv(0));
		return;
	}
	cvar_t *v = Cvar_Set2(Cmd_Argv(1), Cmd_ArgsFrom(2), 0);
	if (v)
		v->flags |= flags, cvar_modified_flags |= flags;
}

static void Cvar_Set_f(void) { set_flagged(0); }
static void Cvar_SetA_f(void) { set_flagged(CVAR_ARCHIVE); }
static void Cvar_SetS_f(void) { set_flagged(CVAR_SERVERINFO); }
static void Cvar_SetU_f(void) { set_flagged(CVAR_USERINFO); }

static void Cvar_Toggle_f(void)
{
	if (Cmd_Argc() != 2) {
		Com_Printf("usage: toggle <variable>\n");
		return;
	}
	Cvar_Set2(Cmd_Argv(1), Cvar_VariableIntegerValue(Cmd_Argv(1)) ? "0" : "1", 0);
}

static void Cvar_SetFromCvar_f(void) // (0x43a070) a = b's value, "" if b doesn't exist
{
	if (Cmd_Argc() != 3) {
		Com_Printf("usage: setfromcvar <variable> <variablein>\n");
		return;
	}
	Cvar_Set2(Cmd_Argv(1), Cvar_VariableString(Cmd_Argv(2)), 0);
}

static void Cvar_Reset_f(void)
{
	if (Cmd_Argc() != 2) {
		Com_Printf("usage: reset <variable>\n");
		return;
	}
	Cvar_Set2(Cmd_Argv(1), NULL, 0);
}

// every cvar by name (case-insensitive, lower case: '_' before letters), as the original lists and
// writes them; free() it
static cvar_t **sorted_cvars(int *count)
{
	int n = 0;
	for (cvar_t *v = cvar_list; v; v = v->next)
		n++;
	cvar_t **sorted = Z_Malloc((n + 1) * sizeof *sorted);
	n = 0;
	for (cvar_t *v = cvar_list; v; v = v->next)
		sorted[n++] = v;
	qsort(sorted, n, sizeof *sorted, compare_names);
	*count = n;
	return sorted;
}

static void Cvar_List_f(void)
{
	int n;
	cvar_t **sorted = sorted_cvars(&n);
	const char *match = Cmd_Argc() > 1 ? Cmd_Argv(1) : NULL;
	for (int i = 0; i < n; i++) {
		cvar_t *v = sorted[i];
		if (match && Q_stricmpn(v->name, match, strlen(match)))
			continue;
		Com_Printf("%c%c%c%c%c%c%c %s \"%s\"\n", v->flags & CVAR_SERVERINFO ? 'S' : ' ',
			v->flags & CVAR_USERINFO ? 'U' : ' ', v->flags & CVAR_ROM ? 'R' : ' ',
			v->flags & CVAR_INIT ? 'I' : ' ', v->flags & CVAR_ARCHIVE ? 'A' : ' ',
			v->flags & CVAR_LATCH ? 'L' : ' ', v->flags & CVAR_CHEAT ? 'C' : ' ', v->name, v->string);
	}
	Com_Printf("\n%i total cvars\n", n);
	free(sorted);
}

int cvar_modified_flags;

// by name (0x43a100); never the CD key
void Cvar_WriteVariables(SDL_IOStream *f)
{
	int n;
	cvar_t **sorted = sorted_cvars(&n);
	for (int i = 0; i < n; i++)
		if (sorted[i]->flags & CVAR_ARCHIVE && Q_stricmp(sorted[i]->name, "cl_cdkey"))
			SDL_IOprintf(f, "seta %s \"%s\"\n", sorted[i]->name, sorted[i]->latched_string ? sorted[i]->latched_string : sorted[i]->string);
	free(sorted);
}

// every cvar but the read-only, user-created and cheat ones (and the CD key) at its default
void Cvar_WriteDefaults(SDL_IOStream *f)
{
	int n;
	cvar_t **sorted = sorted_cvars(&n);
	for (int i = 0; i < n; i++) {
		const cvar_t *v = sorted[i];
		if (!(v->flags & (CVAR_ROM | CVAR_USER_CREATED | CVAR_CHEAT | 0x1000)) && Q_stricmp(v->name, "cl_cdkey"))
			SDL_IOprintf(f, "set %s \"%s\"\n", v->name, v->reset_string);
	}
	free(sorted);
}

void Cvar_Init(void)
{
	Cmd_AddCommand("set", Cvar_Set_f);
	Cmd_AddCommand("seta", Cvar_SetA_f);
	Cmd_AddCommand("sets", Cvar_SetS_f);
	Cmd_AddCommand("setu", Cvar_SetU_f);
	Cmd_AddCommand("toggle", Cvar_Toggle_f);
	Cmd_AddCommand("reset", Cvar_Reset_f);
	Cmd_AddCommand("setfromcvar", Cvar_SetFromCvar_f);
	Cmd_AddCommand("cvarlist", Cvar_List_f);
}

void Cvar_CommandCompletion(void (*callback)(const char *))
{
	for (cvar_t *v = cvar_list; v; v = v->next)
		callback(v->name);
}

cvar_t *Cvar_First(void) { return cvar_list; }

const char *Cvar_InfoString(int bit)
{
	static char info[MAX_INFO_STRING];
	info[0] = 0;
	for (cvar_t *v = cvar_list; v; v = v->next)
		if (v->flags & bit)
			Info_SetValueForKey(info, v->name, v->string);
	return info;
}
