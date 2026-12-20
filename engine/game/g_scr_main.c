// libcod1 engine: the game's script side (g_scr_main_mp.c, 0x2002e330..0x20035490): the gametype
// list, loading the gametype and level scripts, the VM's callbacks (Scr_FarHook 0x2003fb40: get
// function / method, set / get field) and the builtin functions (table 0x20069770).
#include "g_local.h"
#include "server.h"
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

scr_const_t scr_const;
scr_handles_t g_scr;

// -- the gametype list (Scr_ParseGameTypeList 0x20034e90): maps/mp/gametypes/*.gsc but _*, each
// with its .txt: the display name, then "team" for team-based ones

static struct {
	char *name, *display;
	int team_based;
} gametypes[32];
static int num_gametypes;

void GScr_LoadGameTypeList(void)
{
	for (int i = 0; i < num_gametypes; i++) {
		if (gametypes[i].display != gametypes[i].name)
			free(gametypes[i].display);
		free(gametypes[i].name);
	}
	memset(gametypes, 0, sizeof gametypes);
	num_gametypes = 0;
	int count;
	char **list = FS_ListFiles("maps/mp/gametypes", "gsc", &count);
	for (char **f = list; f && *f; f++) {
		const char *name = strrchr(*f, '/') ? strrchr(*f, '/') + 1 : *f;
		if (*name == '_')
			continue;
		if (num_gametypes == 32) {
			G_Printf("Too many game type scripts found! Only loading the first %i\n", 31);
			break;
		}
		char base[MAX_QPATH];
		SDL_strlcpy(base, name, sizeof base);
		size_t n = strlen(base);
		if (n >= 4 && !Q_stricmp(base + n - 4, ".gsc"))
			base[n - 4] = 0;
		char *lower = CopyString(base);
		for (char *c = lower; *c; c++)
			*c = (char)tolower((unsigned char)*c);
		gametypes[num_gametypes].name = lower;
		char path[MAX_QPATH];
		snprintf(path, sizeof path, "maps/mp/gametypes/%s.txt", base);
		char *text;
		int len = FS_ReadFile(path, (void **)&text);
		if (len < 1 || len > 0x3ff) {
			if (len < 1)
				G_Printf("WARNING: Could not load GameType description file %s for gametype %s\n", path, base);
			else
				G_Printf("WARNING: GameType description file %s is too big to load.\n", path);
			gametypes[num_gametypes].display = gametypes[num_gametypes].name;
			gametypes[num_gametypes].team_based = 0;
		} else {
			const char *p = text;
			gametypes[num_gametypes].display = CopyString(Com_Parse(&p));
			const char *t = Com_Parse(&p);
			gametypes[num_gametypes].team_based = *t && !Q_stricmp(t, "team");
		}
		if (len >= 0)
			FS_FreeFile(text);
		num_gametypes++;
	}
	FS_FreeFileList(list);
}

// Scr_IsValidGameType 0x200351d0
const char *Scr_IsValidGameType(const char *name)
{
	for (int i = 0; i < num_gametypes; i++)
		if (gametypes[i].name && name && !Q_stricmp(gametypes[i].name, name))
			return gametypes[i].display;
	return NULL;
}

int GScr_NumGameTypes(void) { return num_gametypes; }
const char *GScr_GameTypeName(int i) { return gametypes[i].name; }

// -- loading

static int load_label(const char *file, const char *label)
{
	if (!Scr_LoadScript(file))
		G_Error("Could not find script '%s'", file);
	int h = Scr_GetFunctionHandle(file, label);
	if (!h)
		G_Error("Could not find label '%s' in script '%s'", label, file);
	return h;
}

// GScr_LoadGameTypeScript 0x2002ed70
static void GScr_LoadGameTypeScript(void)
{
	char path[MAX_QPATH];
	snprintf(path, sizeof path, "maps/mp/gametypes/%s", g_gametype.string);
	g_scr.gametype_main = load_label(path, "main");
	g_scr.gametype_startup = load_label("maps/mp/gametypes/_callbacksetup", "CodeCallback_StartGameType");
	g_scr.gametype_player_connect = load_label("maps/mp/gametypes/_callbacksetup", "CodeCallback_PlayerConnect");
	g_scr.gametype_player_disconnect = load_label("maps/mp/gametypes/_callbacksetup", "CodeCallback_PlayerDisconnect");
	g_scr.gametype_player_damage = load_label("maps/mp/gametypes/_callbacksetup", "CodeCallback_PlayerDamage");
	g_scr.gametype_player_killed = load_label("maps/mp/gametypes/_callbacksetup", "CodeCallback_PlayerKilled");
}

// GScr_LoadLevelScript 0x2002efd0: maps/mp/<mapname>'s main, when there is one
static void GScr_LoadLevelScript(void)
{
	vmcvar_t mapname;
	G_CvarRegister(&mapname, "mapname", "", CVAR_SERVERINFO | CVAR_ROM);
	char path[MAX_QPATH];
	snprintf(path, sizeof path, "maps/mp/%s", mapname.string);
	Scr_LoadScript(path);
	g_scr.level_main = Scr_GetFunctionHandle(path, "main");
}

static class_map_t class_map[2] = {{0, 0, "entity"}, {0, 0, "hudelem"}};

// GScr_LoadScripts 0x2002f0d0
void GScr_LoadScripts(void)
{
	GScr_Install();
	Scr_BeginLoadScripts();
	GScr_LoadGameTypeScript();
	GScr_LoadLevelScript();
	Scr_SetClassMap(class_map, 2);
	g_entity_class_id = class_map[0].id;
	g_hudelem_class_id = class_map[1].id;
	GScr_AddFieldsForEntity();
	GScr_AddFieldsForHudElems();
	Scr_AddFields("radiant", ".txt"); // the map keys the scripts read (radiant/keys.txt)
	Scr_EndLoadScripts();
	BG_LoadAnimTrees();
}

void GScr_FreeScripts(void) { Scr_FreeScripts(); }

// GScr_LoadConsts 0x2002e340
void GScr_LoadConsts(void)
{
#define SCR_CONST_LOAD(n, s) scr_const.n = SL_GetString(s, 1);
	SCR_CONSTS(SCR_CONST_LOAD)
}

// -- entity parameters

// GetEntity 0x200376e0's twin for methods: the entity a method runs on
gentity_t *GScr_GetEntity(int entref)
{
	if ((entref >> 16) == 0 && (unsigned)(entref & 0xffff) < MAX_GENTITIES)
		return &g_entities[entref & 0xffff];
	Scr_ObjectError("not an entity");
}

// GetPlayerEntity 0x2002f1c0
gentity_t *GScr_GetPlayerEntity(int entref)
{
	gentity_t *ent = GScr_GetEntity(entref);
	if (!ent->client)
		Scr_Error("only valid on players; called on entity %i at %.0f %.0f %.0f classname %s targetname %s\n", ent->s.number,
			  ent->r.current_origin[0], ent->r.current_origin[1], ent->r.current_origin[2],
			  SL_ConvertToString(ent->classname), ent->targetname ? SL_ConvertToString(ent->targetname) : "<undefined>");
	return ent;
}

// -- messages (Scr_ConstructMessageString 0x2002f2d0): the parameters from `first` joined; a
// localized string is \x14 + its reference, plain text \x15 + the text, a player's name its name^7

static const char *const message_types[] = {"Game Message", "Cvar Value", "Hint String", "Announcement String",
					     "Client Cvar Value", "Client Chat Message"};

void Scr_ConstructMessageString(int first, char *out, int max, int type)
{
	const char *what = type >= 0 && type < 6 ? message_types[type] : "BAD";
	int len = 0, prev_localized = 1, n = 0;
	out[0] = 0;
	int count = Scr_GetNumParam();
	for (int i = first; i < count; i++) {
		const char *s;
		int sep = 0;
		int t = Scr_GetType((unsigned)i);
		if (t == VAR_ISTRING) {
			s = Scr_GetIString((unsigned)i);
			n = (int)strlen(s);
			for (int k = 0; k < n; k++)
				if (!isalnum((unsigned char)s[k]) && s[k] != '_') {
					char msg[1024];
					snprintf(msg, sizeof msg,
						 "Illegal localized string reference: %s (must contain only alpha-numeric characters and underscores",
						 s);
					Scr_ParamError((unsigned)i, msg);
				}
			if (len + n + (len != 0) >= max)
				goto too_long;
			if (len) {
				out[len++] = 0x14;
				out[len] = 0;
			}
			prev_localized = 1;
		} else if (t == VAR_OBJECT && Scr_GetPointerType((unsigned)i) == VAR_ENTITY) {
			gentity_t *ent = Scr_GetEntity((unsigned)i);
			if (!ent->client)
				Scr_ParamError((unsigned)i, "Entity is not a player");
			static char name[64];
			snprintf(name, sizeof name, "%s^7", ent->client->sess.cs.name);
			s = name;
			n = (int)strlen(s);
			sep = prev_localized;
			if (len + sep + n >= max)
				goto too_long;
			if (sep) {
				out[len++] = 0x15;
				out[len] = 0;
			}
			prev_localized = 0;
		} else {
			s = Scr_GetString((unsigned)i);
			n = (int)strlen(s);
			int letters = 0;
			for (int k = 0; k < n; k++) {
				char c = s[k];
				if (c == 0x14 || c == 0x15 || c == 0x16) {
					char msg[128];
					snprintf(msg, sizeof msg, "bad escape character (%i) present in string", c);
					Scr_ParamError((unsigned)i, msg);
				}
				if (isalpha((unsigned char)c)) {
					if (!letters && cl_languagewarnings.integer) {
						if (!cl_languagewarningsaserrors.integer)
							G_Printf("^3WARNING: Non-localized %s string is not allowed to have letters in it. Must be changed over to a localized string: \"%s\"\n",
								 what, s);
						else
							G_Error("non-localized %s strings are not allowed to have letters in them: \"%s\"", what, s);
					}
					letters = 1;
				}
			}
			if (!letters) {
				if (prev_localized)
					sep = 1;
			} else if (len)
				sep = 1;
			if (len + n + sep >= max)
				goto too_long;
			if (sep) {
				out[len++] = letters ? 0x14 : 0x15;
				out[len] = 0;
			}
			prev_localized = 0;
		}
		for (int k = 0; k < n; k++) {
			unsigned char c = (unsigned char)s[k];
			if ((c && c < 0x20) || c > 0x7e) {
				char msg[1024];
				snprintf(msg, sizeof msg, "Illegal character '%c'(ascii %i) in %s: %s\n", (char)c, c, s, what);
				Scr_ParamError((unsigned)i, msg);
			}
		}
		memcpy(out + len, s, (size_t)n + 1);
		len += n;
		continue;
too_long : {
		char msg[128];
		snprintf(msg, sizeof msg, "%s is too long. Max length is %i\n", what, max);
		Scr_ParamError((unsigned)i, msg);
	}
	}
	if (count > first && !prev_localized)
		return;
	out[len] = 0x15;
	out[len + 1] = 0;
}

// 0x2002f730: the message to a client (-1 everyone) as "<cmd> \"<text>\""
void Scr_MakeGameMessage(int client, const char *cmd)
{
	char text[1024];
	Scr_ConstructMessageString(0, text, sizeof text, 0);
	SV_SendServerCommand(client < 0 ? NULL : &sv.clients[client], 0, "%s \"%s\"", cmd, text);
}

// -- builtins

static void GScr_print(void) // 0x2002f260
{
	if (g_no_script_spam.integer)
		return;
	for (int i = 0; i < Scr_GetNumParam(); i++)
		G_Printf("%s", Scr_GetDebugString((unsigned)i));
}

static void GScr_println(void) // 0x2002f2a0
{
	if (g_no_script_spam.integer)
		return;
	GScr_print();
	G_Printf("\n");
}

static void GScr_iprintln(void) { Scr_MakeGameMessage(-1, "f"); }
static void GScr_iprintlnbold(void) { Scr_MakeGameMessage(-1, "g"); }

// print3d(origin, text [, color [, alpha [, scale]]]) 0x2002f7c0: a debug string (developer views)
static void GScr_print3d(void)
{
	float origin[3], color[4] = {1, 1, 1, 1}, scale = 1;
	switch (Scr_GetNumParam()) {
	default:
		scale = Scr_GetFloat(4);
		// fall through
	case 4:
		color[3] = Scr_GetFloat(3);
		// fall through
	case 3:
		Scr_GetVector(2, color);
		// fall through
	case 2:
		break;
	}
	const char *text = Scr_GetString(1);
	Scr_GetVector(0, origin);
	(void)text, (void)scale; // ponytail: AddDebugString has no viewer in our engine
}

// line(start, end [, color [, alpha [, depthtest]]]) 0x2002f880
static void GScr_line(void)
{
	float start[3], end[3], color[4] = {1, 1, 1, 1};
	switch (Scr_GetNumParam()) {
	default:
		Scr_GetInt(4);
		// fall through
	case 4:
		color[3] = Scr_GetFloat(3);
		// fall through
	case 3:
		Scr_GetVector(2, color);
		// fall through
	case 2:
		break;
	}
	Scr_GetVector(1, end);
	Scr_GetVector(0, start); // ponytail: AddDebugLine has no viewer in our engine
}

static void GScr_assert(void) {} // 0x2002f940: compiled out in the release DLL

static void GScr_isdefined(void) // 0x2002f950: an object only while alive
{
	int t = Scr_GetType(0);
	if (t == VAR_OBJECT)
		Scr_AddInt(Scr_GetPointerType(0) < VAR_DEADTHREAD);
	else
		Scr_AddInt(t != VAR_UNDEFINED);
}

static void GScr_isalive(void) // 0x2002f990
{
	if (Scr_GetType(0) == VAR_OBJECT && Scr_GetPointerType(0) == VAR_ENTITY)
		Scr_AddInt(Scr_GetEntity(0)->health > 0);
	else
		Scr_AddInt(0);
}

static void GScr_getcvar(void) // 0x2002f9f0
{
	cvar_t *v = Cvar_Find(Scr_GetString(0));
	char buf[1024];
	SDL_strlcpy(buf, v ? v->string : "", sizeof buf);
	Scr_AddString(buf);
}

static void GScr_getcvarint(void) { Scr_AddInt(Cvar_VariableIntegerValue(Scr_GetString(0))); }
static void GScr_getcvarfloat(void) { Scr_AddFloat(Cvar_VariableValue(Scr_GetString(0))); }

// setcvar(name, value) 0x2002faa0: a localized value as a message string. The DLL also builds a
// copy with quotes and high characters replaced, then sets the original (quirks.md)
static void GScr_setcvar(void)
{
	char buf[1024];
	const char *name = Scr_GetString(0);
	const char *value;
	if (Scr_GetType(1) == VAR_ISTRING) {
		Scr_ConstructMessageString(1, buf, sizeof buf, 1);
		value = buf;
	} else
		value = Scr_GetString(1);
	Cvar_Get(name, value, 0x1000);
	Cvar_Set(name, value);
}

static void GScr_gettime(void) { Scr_AddInt(level.time); }

static void GScr_getentbynum(void) // 0x2002fb90
{
	unsigned n = (unsigned)Scr_GetInt(0);
	if (n < MAX_GENTITIES && g_entities[n].inuse)
		Scr_AddEntity(&g_entities[n]);
}

static void GScr_getweaponmodel(void) // 0x2002fbd0
{
	const char *name = Scr_GetString(0);
	int w = BG_FindWeaponIndexForName(name);
	if (!w) {
		if (*name && Q_stricmp(name, "none"))
			G_Printf("unknown weapon '%s' in getWeaponModel\n", name);
		Scr_AddString("");
		return;
	}
	Scr_AddString(bg_weapons[w].world_model);
}

// getweaponclassname 0x2002fc50: the first of its alt chain with a classname
static void GScr_getweaponclassname(void)
{
	const char *name = Scr_GetString(0);
	int w = BG_FindWeaponIndexForName(name);
	if (!w) {
		if (*name && Q_stricmp(name, "none"))
			G_Printf("unknown weapon '%s' in getWeaponClassname\n", name);
		Scr_AddUndefined();
		return;
	}
	int i = w;
	do {
		if (bg_weapons[i].classname[0]) {
			Scr_AddString(bg_weapons[i].classname);
			return;
		}
		i = bg_weapons[i].alt_weapon_index;
	} while (i && i != w);
	G_Printf("^3WARNING^7: no Radiant name found for weapon '%s' in getWeaponClassname\n", name);
	Scr_AddUndefined();
}

static void GScr_getanimlength(void) // 0x2002fd00
{
	scr_animtree_t *tree;
	unsigned anim = Scr_GetAnim(0, &tree);
	scr_animtree_t *t = Scr_GetAnims((int)(anim >> 16));
	int node = (int)(anim & 0xffff);
	if (t->entries[node].child_count)
		Scr_ParamError(0, "non-primitive animation has no concept of length");
	const xanim_t *a = t->entries[node].anim;
	Scr_AddFloat(a && a->framerate > 0 ? (float)((double)(a->keys - 1) / (double)a->framerate) : 0);
}

static void GScr_animhasnotetrack(void) // 0x2002fd60
{
	scr_animtree_t *tree;
	unsigned anim = Scr_GetAnim(0, &tree);
	const char *name = SL_ConvertToString((uint16_t)Scr_GetConstString(1));
	scr_animtree_t *t = Scr_GetAnims((int)(anim >> 16));
	int node = (int)(anim & 0xffff);
	const xanim_t *a = t->entries[node].child_count ? NULL : t->entries[node].anim;
	int found = 0;
	for (int i = 0; a && i < a->num_notes && !found; i++)
		found = !strcmp(a->notes[i].name, name);
	Scr_AddBool(found);
}

static void GScr_getbrushmodelcenter(void) // 0x2002fda0
{
	gentity_t *e = Scr_GetEntity(0);
	float c[3];
	for (int i = 0; i < 3; i++)
		c[i] = (float)(((double)e->r.absmin[i] + e->r.absmax[i]) * 0.5);
	Scr_AddVector(c);
}

// spawn(classname, origin [, spawnflags]) 0x2002fe40
static void GScr_spawn(void)
{
	uint16_t classname = (uint16_t)Scr_GetConstString(0);
	float origin[3];
	Scr_GetVector(1, origin);
	int flags = Scr_GetNumParam() > 2 ? Scr_GetInt(2) : 0;
	gentity_t *e = G_Spawn();
	Scr_SetString(&e->classname, classname);
	VectorCopy(origin, e->r.current_origin);
	e->spawnflags = flags;
	if (G_CallSpawnEntity(e))
		Scr_AddEntity(e);
	else
		Scr_Error("unable to spawn \"%s\" entity", SL_ConvertToString(classname));
}

static void GScr_spawnstruct(void) { Scr_AddStruct(); }
static void GScr_resettimeout(void) { Scr_ResetTimeout(); }

// -- objectives (level.objectives; sent to each client's playerstate every frame)

// G_UpdateObjectiveToClients 0x200267c0: each player gets the objectives for everyone or his team
void G_UpdateObjectiveToClients(void)
{
	for (int i = 0; i < level.maxclients; i++) {
		gentity_t *e = &g_entities[i];
		if (!e->inuse)
			continue;
		gclient_t *c = e->client;
		for (int j = 0; j < MAX_OBJECTIVES; j++) {
			const objective_t *o = &level.objectives[j];
			if (o->state == OBJST_EMPTY || (o->team_num && o->team_num != c->sess.cs.team))
				c->ps.objectives[j].state = OBJST_EMPTY;
			else
				c->ps.objectives[j] = *o;
		}
	}
}

static int objective_index(unsigned param)
{
	int i = Scr_GetInt(param);
	if (i < 0 || i >= MAX_OBJECTIVES) {
		char msg[128];
		snprintf(msg, sizeof msg, "index %i is an illegal objective index. Valid indexes are 0 to %i\n", i, MAX_OBJECTIVES - 1);
		Scr_ParamError(param, msg);
	}
	return i;
}

static void objective_clear_entity(objective_t *o)
{
	if (o->ent_num == ENTITYNUM_NONE)
		return;
	if (g_entities[o->ent_num].inuse)
		g_entities[o->ent_num].r.svflags &= ~SVF_OBJECTIVE;
	o->ent_num = ENTITYNUM_NONE;
}

static int objective_state(unsigned param)
{
	uint16_t s = (uint16_t)Scr_GetConstString(param);
	if (s == scr_const.empty)
		return OBJST_EMPTY;
	if (s == scr_const.invisible)
		return OBJST_INVISIBLE;
	if (s == scr_const.current)
		return OBJST_CURRENT;
	char msg[256];
	snprintf(msg, sizeof msg, "Illegal objective state \"%s\". Valid states are \"empty\", \"invisible\", \"current\"\n",
		 SL_ConvertToString(s));
	Scr_ParamError(param, msg);
}

// 0x20031470
static void objective_icon(objective_t *o, unsigned param)
{
	const char *s = Scr_GetString(param);
	int n = 0;
	for (; s[n]; n++)
		if (s[n] < ' ' || s[n] > '~') {
			char msg[256];
			snprintf(msg, sizeof msg, "Illegal character '%c'(ascii %i) in objective icon name: %s\n", s[n], s[n], s);
			Scr_ParamError(3, msg);
		}
	if (n > 63) {
		char msg[256];
		snprintf(msg, sizeof msg, "Objective icon name is too long (> %i): %s\n", 63, s);
		Scr_ParamError(3, msg);
	}
	o->icon = G_ShaderIndex(s);
}

static void objective_position(objective_t *o, unsigned param)
{
	Scr_GetVector(param, o->origin);
	for (int i = 0; i < 3; i++)
		o->origin[i] = (float)(int)o->origin[i];
}

// objective_add(index, state [, position [, icon]]) 0x200314f0
static void GScr_objective_add(void)
{
	int n = Scr_GetNumParam();
	if (n < 2)
		Scr_Error("objective_add needs at least the first two parameters out of its parameter list of: index state [string] [position]\n");
	objective_t *o = &level.objectives[objective_index(0)];
	objective_clear_entity(o);
	o->state = objective_state(1);
	if (n > 2) {
		objective_position(o, 2);
		o->ent_num = ENTITYNUM_NONE;
		if (n > 3)
			objective_icon(o, 3);
	}
	o->team_num = 0;
}

static void GScr_objective_delete(void) // 0x20031640
{
	objective_t *o = &level.objectives[objective_index(0)];
	objective_clear_entity(o);
	memset(o, 0, sizeof *o);
	o->ent_num = ENTITYNUM_NONE;
}

static void GScr_objective_state(void) // 0x200316c0
{
	objective_t *o = &level.objectives[objective_index(0)];
	o->state = objective_state(1);
	if (o->state == OBJST_EMPTY || o->state == OBJST_INVISIBLE)
		objective_clear_entity(o);
}

static void GScr_objective_icon(void) { objective_icon(&level.objectives[objective_index(0)], 1); }

static void GScr_objective_position(void) // 0x200317e0
{
	objective_t *o = &level.objectives[objective_index(0)];
	objective_clear_entity(o);
	objective_position(o, 1);
}

static void GScr_objective_onentity(void) // 0x200318a0
{
	objective_t *o = &level.objectives[objective_index(0)];
	objective_clear_entity(o);
	gentity_t *e = Scr_GetEntity(1);
	e->r.svflags |= SVF_OBJECTIVE;
	o->ent_num = e->s.number;
}

// objective_current(index...) 0x20031960: these current, the formerly current ones active
static void GScr_objective_current(void)
{
	int on[MAX_OBJECTIVES] = {0};
	for (int i = 0; i < Scr_GetNumParam(); i++)
		on[objective_index((unsigned)i)] = 1;
	for (int i = 0; i < MAX_OBJECTIVES; i++)
		if (on[i])
			level.objectives[i].state = OBJST_CURRENT;
		else if (level.objectives[i].state == OBJST_CURRENT)
			level.objectives[i].state = OBJST_ACTIVE;
}

static void GScr_objective_team(void) // 0x200319f0
{
	objective_t *o = &level.objectives[objective_index(0)];
	uint16_t t = (uint16_t)Scr_GetConstString(1);
	if (t == scr_const.allies)
		o->team_num = TEAM_ALLIES;
	else if (t == scr_const.axis)
		o->team_num = TEAM_AXIS;
	else if (t == scr_const.none)
		o->team_num = TEAM_FREE;
	else {
		char msg[256];
		snprintf(msg, sizeof msg, "Illegal team string '%s'. Must be allies, axis, or none.", SL_ConvertToString(t));
		Scr_ParamError(1, msg);
	}
}

// -- script randomness: its own generator (0x2006ad50), seeded with the clock at G_InitGame

static unsigned scr_rand_seed;
void GScr_SeedRandom(unsigned seed) { scr_rand_seed = seed; }
unsigned scr_rand(void) // also fire_grenade's spin (0x2002a6a4)
{
	scr_rand_seed = scr_rand_seed * 214013u + 2531011u;
	return scr_rand_seed >> 17;
}

static void GScr_randomint(void) // 0x20032460
{
	int n = Scr_GetInt(0);
	if (n < 1) {
		G_Printf("RandomInt parm: %d  ", n);
		Scr_Error("RandomInt parm must be positive integer.\n");
	}
	Scr_AddInt((int)(scr_rand() * (unsigned)n) >> 15);
}

static void GScr_randomfloat(void) // 0x200324c0
{
	float max = Scr_GetFloat(0);
	unsigned k = scr_rand();
	Scr_AddFloat((float)((double)k * max / 32768.0));
}

static void GScr_randomintrange(void) // 0x20032520
{
	int lo = Scr_GetInt(0), hi = Scr_GetInt(1);
	if (hi <= lo) {
		G_Printf("RandomIntRange parms: %d %d ", lo, hi);
		Scr_Error("RandomIntRange range must be positive integer.\n");
	}
	Scr_AddInt(((int)(scr_rand() * (unsigned)(hi - lo)) >> 15) + lo);
}

static void GScr_randomfloatrange(void) // 0x20032590
{
	float lo = Scr_GetFloat(0), hi = Scr_GetFloat(1);
	if (hi <= lo) {
		G_Printf("Scr_RandomFloatRange parms: %f %f ", lo, hi);
		Scr_Error("Scr_RandomFloatRange range must be positive float.\n");
	}
	float k = (float)scr_rand();
	Scr_AddFloat((float)(((double)hi - lo) * k / 32768.0 + lo));
}

// -- math: angles in degrees (x87: the radians and results in double, stored as floats)

// the DLL's float constants: degrees * pi * (1 / 180), radians * 180 * (1 / pi), all in double
static const float scr_pi = 3.14159274f, scr_inv_180 = 0.00555555569f, scr_inv_pi = 0.318309873f;
static double deg_to_rad(float deg) { return (double)deg * scr_pi * scr_inv_180; }
static float rad_to_deg(double rad) { return (float)(rad * 180.0 * scr_inv_pi); }

static void GScr_sin(void) { Scr_AddFloat((float)sin(deg_to_rad(Scr_GetFloat(0)))); }
static void GScr_cos(void) { Scr_AddFloat((float)cos(deg_to_rad(Scr_GetFloat(0)))); }

static void GScr_tan(void) // 0x200326a0: the radians stored as a float
{
	float r = (float)deg_to_rad(Scr_GetFloat(0));
	float c = (float)cos(r), s = (float)sin(r);
	if (c == 0)
		Scr_Error("divide by 0");
	Scr_AddFloat(s / c);
}

static void scr_arc(double (*f)(double)) // asin / acos 0x20032720: [-1, 1], degrees
{
	float x = Scr_GetFloat(0);
	if (x < -1 || x > 1)
		Scr_Error("%g out of range", x);
	Scr_AddFloat(rad_to_deg(f(x)));
}
static void GScr_asin(void) { scr_arc(asin); }
static void GScr_acos(void) { scr_arc(acos); }
static void GScr_atan(void) { Scr_AddFloat(rad_to_deg(atan(Scr_GetFloat(0)))); }

// distance 0x20032830: the differences as floats, z y x squared and summed in double
static double dist_sq(const float a[3], const float b[3])
{
	float d[3] = {a[0] - b[0], a[1] - b[1], a[2] - b[2]};
	return (double)d[2] * d[2] + (double)d[1] * d[1] + (double)d[0] * d[0];
}

static void GScr_distance(void)
{
	float a[3], b[3];
	Scr_GetVector(0, a), Scr_GetVector(1, b);
	Scr_AddFloat((float)sqrt(dist_sq(a, b)));
}

static void GScr_distancesquared(void)
{
	float a[3], b[3];
	Scr_GetVector(0, a), Scr_GetVector(1, b);
	Scr_AddFloat((float)dist_sq(a, b));
}

static void GScr_length(void)
{
	float v[3];
	Scr_GetVector(0, v);
	Scr_AddFloat((float)sqrt((double)v[0] * v[0] + (double)v[1] * v[1] + (double)v[2] * v[2]));
}

static void GScr_lengthsquared(void)
{
	float v[3];
	Scr_GetVector(0, v);
	Scr_AddFloat((float)((double)v[0] * v[0] + (double)v[1] * v[1] + (double)v[2] * v[2]));
}

// closer(ref, a, b) 0x200329a0: a nearer to ref than b (in double)
static void GScr_closer(void)
{
	float r[3], a[3], b[3];
	Scr_GetVector(0, r), Scr_GetVector(1, a), Scr_GetVector(2, b);
	double da = 0, db = 0;
	for (int i = 0; i < 3; i++) {
		da += ((double)r[i] - a[i]) * ((double)r[i] - a[i]);
		db += ((double)r[i] - b[i]) * ((double)r[i] - b[i]);
	}
	Scr_AddInt(da < db);
}

static void GScr_vectordot(void)
{
	float a[3], b[3];
	Scr_GetVector(0, a), Scr_GetVector(1, b);
	Scr_AddFloat((float)((double)b[0] * a[0] + (double)b[1] * a[1] + (double)b[2] * a[2]));
}

static void GScr_vectornormalize(void)
{
	float v[3];
	Scr_GetVector(0, v);
	VectorNormalize(v);
	Scr_AddVector(v);
}

static void GScr_vectortoangles(void)
{
	float v[3], a[3];
	Scr_GetVector(0, v);
	G_VecToAngles(v, a);
	Scr_AddVector(a);
}

static void GScr_anglestoup(void)
{
	float a[3], up[3];
	Scr_GetVector(0, a);
	BG_AngleVectors(a, NULL, NULL, up);
	Scr_AddVector(up);
}

static void GScr_anglestoright(void)
{
	float a[3], right[3];
	Scr_GetVector(0, a);
	BG_AngleVectors(a, NULL, right, NULL);
	Scr_AddVector(right);
}

static void GScr_anglestoforward(void)
{
	float a[3], f[3];
	Scr_GetVector(0, a);
	BG_AngleVectors(a, f, NULL, NULL);
	Scr_AddVector(f);
}

// bullettrace(start, end, hitcharacters, ignoreentity) 0x20032280: a struct of fraction,
// position, entity, normal, surfacetype; no hit: the direction as the normal, surface "none"
static void GScr_bullettrace(void)
{
	float start[3], end[3];
	Scr_GetVector(0, start), Scr_GetVector(1, end);
	int mask = Scr_GetBool(2) ? 0x2802031 : 0x802031, ignore = ENTITYNUM_NONE;
	if (Scr_GetType(3) == VAR_OBJECT && Scr_GetPointerType(3) == VAR_ENTITY)
		ignore = Scr_GetEntity(3)->s.number;
	trace_t tr;
	SV_Trace(&tr, start, NULL, NULL, end, ignore, mask, 0, 1, g_bullet_priority_map, 1);
	Scr_MakeArray();
	Scr_AddFloat(tr.fraction);
	Scr_AddArrayStringIndexed(scr_const.fraction);
	Scr_AddVector(tr.endpos);
	Scr_AddArrayStringIndexed(scr_const.position);
	if (tr.entity_num == ENTITYNUM_NONE || tr.entity_num == ENTITYNUM_WORLD)
		Scr_AddUndefined();
	else
		Scr_AddEntity(&g_entities[tr.entity_num]);
	Scr_AddArrayStringIndexed(scr_const.entity);
	if (tr.fraction < 1) {
		Scr_AddVector(tr.normal);
		Scr_AddArrayStringIndexed(scr_const.normal);
		Scr_AddString(SurfaceTypeToName(tr.surface_flags >> 20 & 0x1f));
	} else {
		float dir[3] = {end[0] - start[0], end[1] - start[1], end[2] - start[2]};
		VectorNormalize(dir);
		Scr_AddVector(dir);
		Scr_AddArrayStringIndexed(scr_const.normal);
		Scr_AddConstString(scr_const.none);
	}
	Scr_AddArrayStringIndexed(scr_const.surfacetype);
}

// -- music and ambient sound

static int fade_ms(unsigned param) { return (int)lrint((double)(Scr_GetFloat(param) * 1000.0f) + 0x1p-30); }

static void GScr_musicplay(void) // 0x20032d70
{
	SV_SendServerCommand(NULL, 1, "o %s", Scr_GetString(0));
}

static void GScr_musicstop(void) // 0x20032da0
{
	int ms = 0, n = Scr_GetNumParam();
	if (n == 1) {
		ms = fade_ms(0);
		if (ms < 0)
			Scr_Error("musicStop: fade time must be >= 0\n");
	} else if (n)
		Scr_Error("USAGE: musicStop([fadetime]);\n");
	SV_SendServerCommand(NULL, 1, "p %i", ms);
}

static void GScr_soundfade(void) // 0x20032e40
{
	float frac = Scr_GetFloat(0);
	int ms = Scr_GetNumParam() > 1 ? (int)(Scr_GetFloat(1) * 1000.0f) : 0;
	SV_SendServerCommand(NULL, 1, "q %f %i\n", frac, ms);
}

static void GScr_ambientplay(void) // 0x20033000
{
	int ms = 0, n = Scr_GetNumParam();
	if (n == 2)
		ms = fade_ms(1);
	else if (n != 1)
		Scr_Error("USAGE: ambientPlay(alias_name, <fadetime>);\n");
	const char *alias = Scr_GetString(0);
	if (!*alias)
		Scr_Error("ambientPlay: alias name cannot be the empty string... use stop or fade version\n");
	if (ms < 0)
		Scr_Error("ambientPlay: fade time must be >= 0\n");
	char buf[MAX_STRING_CHARS];
	snprintf(buf, sizeof buf, "n\\%s\\t\\%i", alias, level.time + ms);
	SV_SetConfigstring(CS_MUSIC, buf);
}

static void GScr_ambientstop(void) // 0x200330d0
{
	int ms = 0, n = Scr_GetNumParam();
	if (n == 1) {
		ms = fade_ms(0);
		if (ms < 0)
			Scr_Error("ambientStop: fade time must be >= 0\n");
	} else if (n)
		Scr_Error("USAGE: ambientStop(<fadetime>);\n");
	char buf[64];
	snprintf(buf, sizeof buf, "t\\%i", level.time + ms);
	SV_SetConfigstring(CS_MUSIC, buf);
}

// -- precaching: only while the level initializes (before any wait)

static void precache_check(const char *what)
{
	if (!level.initializing)
		Scr_Error("%s must be called before any wait statements in the gametype or level script\n", what);
}

static void GScr_precachemodel(void)
{
	precache_check("precacheModel");
	G_ModelIndex(Scr_GetString(0));
}

static void GScr_precacheshellshock(void)
{
	precache_check("precacheShellShock");
	G_ShellShockIndex(Scr_GetString(0));
}

static void GScr_precacheitem(void) // 0x20032f00
{
	precache_check("precacheItem");
	const char *name = Scr_GetString(0);
	gitem_t *item = BG_FindItem(name);
	if (!item) {
		char msg[256];
		snprintf(msg, sizeof msg, "unknown item '%s'", name);
		Scr_ParamError(0, msg);
	}
	G_RegisterItem((int)(item - bg_itemlist), 1);
}

static void GScr_precacheshader(void)
{
	precache_check("precacheShader");
	const char *s = Scr_GetString(0);
	if (!*s)
		Scr_ParamError(0, "Shader name string is empty");
	G_ShaderIndex(s);
}

static void GScr_precachestring(void)
{
	precache_check("precacheString");
	const char *s = Scr_GetIString(0);
	if (*s)
		G_LocalizedStringIndex(s);
}

// -- effects

static void GScr_loadfx(void) // 0x20033520
{
	int i = G_EffectIndex(Scr_GetString(0));
	if (!i && !level.initializing)
		Scr_Error("loadFx must be called before any wait statements in the gametype or level script, or on an already loaded effect\n");
	Scr_AddInt(i);
}

static void effect_name(int id, char *buf, int size)
{
	if (id)
		SV_GetConfigstring(CS_EFFECT_NAMES + id, buf, size);
	else
		SDL_strlcpy(buf, "not successfully loaded", (size_t)size);
}

// playfx(id, origin [, forward]) 0x20033560: an event entity, the direction as a byte
static void GScr_playfx(void)
{
	int n = Scr_GetNumParam();
	if (n < 2 || n > 3)
		Scr_Error("USAGE: playFx <effect id from loadFx> <vector position of effect> <optional forward vector>");
	int id = Scr_GetInt(0);
	float origin[3];
	Scr_GetVector(1, origin);
	if (Scr_GetNumParam() == 3) {
		float fwd[3];
		Scr_GetVector(2, fwd);
		if (VectorNormalize(fwd) == 0) {
			char name[1024];
			effect_name(id, name, sizeof name);
			Scr_Error("playFx called with (0 0 0) forward direction (effect = %s)\n", name);
		}
		gentity_t *e = G_TempEntity(origin, EV_PLAY_FX_DIR);
		e->s.event_parm = id & 0xff;
		e->s.scale = G_DirToByte(fwd);
	} else
		G_TempEntity(origin, EV_PLAY_FX)->s.event_parm = id & 0xff;
}

// playfxontag(id, entity, tag) 0x200336a0: "<id 2 digits><tag>" in a configstring, sent as an event
static void GScr_playfxontag(void)
{
	if (Scr_GetNumParam() != 3)
		Scr_Error("USAGE: playFxOnTag <effect id from loadFx> <entity> <tag name>");
	int id = Scr_GetInt(0);
	if (id < 1 || id > 63) {
		char msg[64];
		snprintf(msg, sizeof msg, "effect id %i is invalid\n", id);
		Scr_ParamError(0, msg);
	}
	gentity_t *e = Scr_GetEntity(1);
	if (!e->model)
		Scr_ParamError(1, "cannot play fx on entity with no model");
	const char *tag = Scr_GetString(2);
	if (strchr(tag, '"'))
		Scr_ParamError(2, "cannot use \" characters in tag names\n");
	if (SV_DObjGetBoneIndex(e->s.number, tag) < 0) {
		char msg[256];
		snprintf(msg, sizeof msg, "tag '%s' does not exist on entity with model '%s'", tag, G_ModelName(e->model));
		Scr_ParamError(2, msg);
	}
	char key[256];
	snprintf(key, sizeof key, "%02d%s", id, tag);
	G_AddEvent(e, EV_PLAY_FX_ON_TAG, G_FindConfigstringIndex(key, CS_EFFECT_TAGS, 256, 1, NULL));
}

// playloopedfx(id, delay, origin [, cull distance [, forward]]) 0x20033860: an ET_LOOP_FX entity
static void GScr_playloopedfx(void)
{
	int n = Scr_GetNumParam();
	if (n < 3 || n > 5)
		Scr_Error("USAGE: playLoopedFx <effect id from loadFx> <repeat delay> <vector position of effect> <optional cull distance (0 = never cull)> <optional forward vector>");
	float fwd[3] = {0, 0, 0}, cull = 0, origin[3];
	int id = Scr_GetInt(0);
	if (n == 5) {
		Scr_GetVector(4, fwd);
		if (VectorNormalize(fwd) == 0) {
			char name[1024];
			effect_name(id, name, sizeof name);
			Scr_Error("playLoopedFx called with (0 0 0) forward direction (effect = %s)\n", name);
		}
	}
	if (n >= 4)
		cull = Scr_GetFloat(3);
	Scr_GetVector(2, origin);
	int delay = fade_ms(1);
	gentity_t *e = G_Spawn();
	e->r.svflags |= SVF_BROADCAST;
	e->s.etype = ET_LOOP_FX;
	e->s.scale = id & 0xff;
	G_SetOrigin(e, origin);
	VectorCopy(fwd, e->s.origin2);
	e->s.angles2[0] = cull;
	e->s.angles2[1] = (float)delay;
	SV_LinkEntity((sv_gentity_t *)e);
	Scr_AddEntity(e);
}

// -- fog (configstring 12; G_setfog 0x2001d630 keeps the distance where cull fog is opaque)

void G_SetFog(const char *fog)
{
	SV_SetConfigstring(CS_FOGVARS, fog);
	level.fog_opaque_dist = level.fog_opaque_dist_sqrd = 3.40282347e38f;
	float near, far, density, r, g, b, t;
	if (sscanf(fog, "%f %f %f %f %f %f %f", &near, &far, &density, &r, &g, &b, &t) == 7 && density >= 1) {
		level.fog_opaque_dist = far * 0.828f;
		level.fog_opaque_dist_sqrd = level.fog_opaque_dist * level.fog_opaque_dist;
	}
}

// 0x20033a60
static void set_fog(const char *who, float near, float far, float density, float r, float g, float b, float time)
{
	if (near < 0)
		Scr_Error("%s: near distance must be >= 0", who);
	if (far <= near)
		Scr_Error("%s: near distance must be less than far distance", who);
	if (r < 0 || r > 1 || g < 0 || g > 1 || b < 0 || b > 1)
		Scr_Error("%s: red/green/blue color components must be in the range [0, 1]", who);
	if (time < 0)
		Scr_Error("%s: transition time must be >= 0 seconds", who);
	char buf[256];
	snprintf(buf, sizeof buf, "%s %s %s %s %s %s %s", Q_MsvcFloat(near, 6, 1), Q_MsvcFloat(far, 6, 1), Q_MsvcFloat(density, 6, 1),
		 Q_MsvcFloat(r, 6, 1), Q_MsvcFloat(g, 6, 1), Q_MsvcFloat(b, 6, 1), Q_MsvcFloat(time * 1000.0f, 0, 0));
	G_SetFog(buf);
}

static void GScr_setcullfog(void) // 0x20033bb0
{
	if (Scr_GetNumParam() != 6)
		Scr_Error("USAGE: setCullFog(near distance, far distance, red, green, blue, transition time);\n");
	float v[6];
	for (int i = 0; i < 6; i++)
		v[i] = Scr_GetFloat((unsigned)i);
	set_fog("setCullFog", v[0], v[1], 1, v[2], v[3], v[4], v[5]);
}

static void GScr_setexpfog(void) // 0x20033c50
{
	if (Scr_GetNumParam() != 5)
		Scr_Error("USAGE: setExpFog(density, red, green, blue, transition time);\nDensity must be greater than 0 and less than 1, and typically less than .001.  For example, .0002 means the fog gets .02%% more dense for every 1 unit of distance (about 1%% thicker every 50 units of distance)\n");
	float v[5];
	for (int i = 0; i < 5; i++)
		v[i] = Scr_GetFloat((unsigned)i);
	if (v[0] <= 0 || v[0] >= 1)
		Scr_Error("setExpFog: distance must be greater than 0 and less than 1");
	set_fog("setExpFog", 0, 1, v[0], v[1], v[2], v[3], v[4]);
}

// -- damage, parts, earthquakes

// radiusdamage(origin, range, max, min) 0x200332a0: from the world, players skipped after
// setplayerignoreradiusdamage(1)
static int scr_ignore_players;
static void GScr_radiusdamage(void)
{
	float origin[3];
	Scr_GetVector(0, origin);
	float range = Scr_GetFloat(1), max = Scr_GetFloat(2), min = Scr_GetFloat(3);
	level.radius_damage_ignore_players = scr_ignore_players;
	G_RadiusDamage(origin, &g_entities[ENTITYNUM_WORLD], &g_entities[ENTITYNUM_WORLD], max, min, range, NULL, MOD_EXPLOSIVE);
	level.radius_damage_ignore_players = 0;
}

static void GScr_setplayerignoreradiusdamage(void) { scr_ignore_players = Scr_GetBool(0); }

static void GScr_getnumparts(void) // 0x20034360
{
	Scr_AddInt(XModel_NumBones(SV_XModelGet(Scr_GetString(0))));
}

static void GScr_getpartname(void) // 0x20034390
{
	const xmodel_t *m = SV_XModelGet(Scr_GetString(0));
	int i = Scr_GetInt(1), n = XModel_NumBones(m);
	if ((unsigned)i >= (unsigned)n) {
		char msg[64];
		snprintf(msg, sizeof msg, "index out of range (0 - %d)", n - 1);
		Scr_ParamError(1, msg);
	}
	uint16_t name = SL_GetString(XModel_BoneName(m, i), 0);
	if (!name)
		Scr_ParamError(0, "bad model");
	Scr_AddConstString(name);
	SL_RemoveRefToString(name);
}

// earthquake(scale, duration, origin, radius) 0x20034410
static void GScr_earthquake(void)
{
	float scale = Scr_GetFloat(0), origin[3];
	int ms = fade_ms(1);
	Scr_GetVector(2, origin);
	float radius = Scr_GetFloat(3);
	gentity_t *e = G_TempEntity(origin, EV_EARTHQUAKE);
	e->s.angles2[0] = scale;
	e->s.time = ms;
	e->s.angles2[1] = radius;
}

// 0x20029e00: the explosion's light entity, freed once its delay has passed
static void G_ExplodeLightThink(gentity_t *e)
{
	if (e->delay < (float)level.time)
		e->think = G_FreeEntity;
	e->nextthink = level.time + 100;
}

// grenadeexplosioneffect(origin) 0x20033180: the explosion event on the surface under it, then a
// dlight entity for a moment
static void GScr_grenadeexplosioneffect(void)
{
	float origin[3];
	Scr_GetVector(0, origin);
	origin[2] += 1;
	gentity_t *e = G_TempEntity(origin, EV_GRENADE_EXPLODE);
	static const float up[3] = {0, 0, 1}, zero[3] = {0, 0, 0};
	e->s.event_parm = G_DirToByte(up);
	float below[3] = {origin[0], origin[1], origin[2] - 17.0f};
	trace_t tr;
	SV_Trace(&tr, origin, zero, zero, below, ENTITYNUM_NONE, 0x11, 0, 0, NULL, 0);
	e->s.surf_type = tr.surface_flags >> 20 & 0x1f;
	gentity_t *light = G_Spawn();
	VectorCopy(origin, light->r.current_origin);
	light->think = G_ExplodeLightThink;
	light->nextthink = level.time + 100;
	light->delay = (float)level.time + 500.0f;
}

static void GScr_isplayer(void) // 0x20033d10
{
	Scr_AddInt(Scr_GetType(0) == VAR_OBJECT && Scr_GetPointerType(0) == VAR_ENTITY && Scr_GetEntity(0)->client);
}

static void GScr_isplayernumber(void)
{
	int n = Scr_GetInt(0);
	Scr_AddInt(n >= 0 && n < MAX_CLIENTS);
}

// "winner" in configstring 20, set only when it changes (0x20033d90, 0x20033e80)
static void set_winner(int v)
{
	char cs[MAX_STRING_CHARS], s[16];
	SV_GetConfigstring(CS_SCORES, cs, sizeof cs);
	snprintf(s, sizeof s, "%i", v);
	const char *old = Info_ValueForKey(cs, "winner");
	if (*old && !Q_stricmp(old, s))
		return;
	Info_SetValueForKey(cs, "winner", s);
	SV_SetConfigstring(CS_SCORES, cs);
}

static void GScr_setwinningplayer(void) { set_winner(Scr_GetEntity(0)->s.number + 1); }

static int team_param(unsigned param, int allow_none)
{
	uint16_t t = (uint16_t)Scr_GetConstString(param);
	if (t == scr_const.allies)
		return TEAM_ALLIES;
	if (t == scr_const.axis)
		return TEAM_AXIS;
	if (allow_none && t == scr_const.none)
		return TEAM_FREE;
	char msg[256];
	if (allow_none) {
		snprintf(msg, sizeof msg, "Illegal team string '%s'. Must be allies, axis, or none.", SL_ConvertToString(t));
		Scr_ParamError(param, msg);
	}
	Scr_Error("Illegal team string '%s'. Must be allies, or axis.", SL_ConvertToString(t));
}

static void GScr_setwinningteam(void) // allies -2, axis -1, none 0
{
	int t = team_param(0, 1);
	set_winner(t == TEAM_ALLIES ? -2 : t == TEAM_AXIS ? -1 : 0);
}

// announcement(text...) 0x20033f80 / clientannouncement(player, text...) 0x20033ff0
static void GScr_announcement(void)
{
	char text[1024];
	Scr_ConstructMessageString(0, text, sizeof text, 3);
	SV_SendServerCommand(NULL, 0, "c \"%s\" 2", text);
}

static void GScr_clientannouncement(void)
{
	gentity_t *e = Scr_GetEntity(0);
	char text[1024];
	Scr_ConstructMessageString(1, text, sizeof text, 3);
	SV_SendServerCommand(&sv.clients[e->s.number], 0, "c \"%s\" 2", text);
}

static void GScr_getteamscore(void) { Scr_AddInt(level.team_scores[team_param(0, 0)]); }

// setteamscore(team, score) 0x20034110: configstring 5 (axis) / 6 (allies)
static void GScr_setteamscore(void)
{
	int t = team_param(0, 0);
	int score = Scr_GetInt(1);
	level.team_scores[t] = score;
	char s[16];
	snprintf(s, sizeof s, "%i", score);
	SV_SetConfigstring(t == TEAM_ALLIES ? CS_SCORES_ALLIES : CS_SCORES_AXIS, s);
	level.update_scoreboard = 1;
}

static void GScr_setclientnamemode(void) // 0x200341a0
{
	uint16_t m = (uint16_t)Scr_GetConstString(0);
	if (m == scr_const.auto_change)
		level.client_name_mode = 0;
	else if (m == scr_const.manual_change)
		level.client_name_mode = 1;
	else
		Scr_Error("Unknown mode");
}

// updateclientnames 0x200341e0: in manual mode the names change only here
static void GScr_updateclientnames(void)
{
	if (!level.client_name_mode)
		Scr_Error("Only works in [manual_change] mode");
	for (int i = 0; i < level.maxclients; i++) {
		client_session_t *s = &g_clients[i].sess;
		if (s->connected != CON_CONNECTED || !strcmp(s->cs.name, s->netname))
			continue;
		strncpy(s->cs.name, s->netname, 31);
		s->cs.name[31] = 0;
		ClientUserinfoChanged(i);
	}
}

static void GScr_getteamplayersalive(void) // 0x200342c0
{
	int t = team_param(0, 0), n = 0;
	for (int i = 0; i < sv_maxclients.integer; i++)
		if (g_entities[i].inuse && g_entities[i].client->sess.cs.team == t && g_entities[i].health > 0)
			n++;
	Scr_AddInt(n);
}

// logprint(text...) 0x20031a90: joined up to 1023 chars. The DLL passes the text as the format (quirks.md)
static void GScr_logprint(void)
{
	char buf[1024] = "";
	int len = 0;
	for (int i = 0; i < Scr_GetNumParam(); i++) {
		const char *s = Scr_GetString((unsigned)i);
		int n = (int)strlen(s);
		if (len + n > 1023)
			break;
		memcpy(buf + len, s, (size_t)n + 1);
		len += n;
	}
	G_LogPrintf("%s", buf);
}

static void GScr_worldentnumber(void) { Scr_AddInt(ENTITYNUM_WORLD); }

// obituary(victim, attacker, weapon, mod) 0x20031b50: an event to everyone
static void GScr_obituary(void)
{
	int weapon = BG_FindWeaponIndexForName(Scr_GetString(2));
	int mod = G_IndexForMeansOfDeath(Scr_GetString(3));
	static const float zero[3];
	gentity_t *e = G_TempEntity(zero, EV_OBITUARY);
	e->s.other_entity_num = Scr_GetEntity(0)->s.number;
	if (Scr_GetType(1) == VAR_OBJECT && Scr_GetPointerType(1) == VAR_ENTITY)
		e->s.attacker_entity_num = Scr_GetEntity(1)->s.number;
	else
		e->s.attacker_entity_num = ENTITYNUM_WORLD;
	e->r.svflags = SVF_BROADCAST;
	if (mod == MOD_MELEE || mod == MOD_HEAD_SHOT || mod == MOD_SUICIDE || mod == MOD_FALLING || mod == MOD_CRUSH ||
	    mod == MOD_WATER || mod == MOD_SLIME)
		e->s.event_parm = mod | 0x80;
	else
		e->s.event_parm = weapon & 0xff;
}

// positionwouldtelefrag(origin) 0x20031c50: a living player's box there
static void GScr_positionwouldtelefrag(void)
{
	float o[3], mins[3], maxs[3];
	Scr_GetVector(0, o);
	for (int i = 0; i < 3; i++)
		mins[i] = g_player_mins[i] + o[i], maxs[i] = g_player_maxs[i] + o[i];
	int list[MAX_GENTITIES];
	int n = CM_AreaEntities(mins, maxs, list, MAX_GENTITIES, CONTENTS_BODY);
	for (int i = 0; i < n; i++)
		if (g_entities[list[i]].client && g_entities[list[i]].client->ps.ps.pm_type < PM_DEAD) {
			Scr_AddInt(1);
			return;
		}
	Scr_AddInt(0);
}

static void GScr_getstarttime(void) { Scr_AddInt(level.start_time); }

// precached names in a configstring range: a repeat is only a warning, developer only (a
// map_restart precaches again; 0x20031d50, 0x20031f00, 0x200320c0)
static void precache_named(int start, int max, const char *what, const char *too_many)
{
	const char *name = Scr_GetString(0);
	char buf[1024];
	for (int i = 0; i < max; i++) {
		SV_GetConfigstring(start + i, buf, sizeof buf);
		if (!Q_stricmp(buf, name)) {
			G_DPrintf("Script tried to precache the %s '%s' more than once\n", what, name);
			return;
		}
	}
	int i = 0;
	for (; i < max; i++) {
		SV_GetConfigstring(start + i, buf, sizeof buf);
		if (!buf[0])
			break;
	}
	if (i == max)
		Scr_Error(too_many, max);
	SV_SetConfigstring(start + i, name);
}

static void GScr_precachemenu(void) { precache_named(CS_SCRIPT_MENUS, 32, "menu", "Too many menus precached. Max allowed menus is %i"); }
static void GScr_precachestatusicon(void)
{
	precache_named(CS_STATUS_ICONS, 8, "player status icon", "Too many player status icons precached. Max allowed is %i");
}
static void GScr_precacheheadicon(void)
{
	precache_named(CS_HEADICONS + 1, 15, "player head icon", "Too many player head icons precached. Max allowed is %i");
}

// the precached indexes (0x20031e50, 0x20031ff0, 0x200321b0)
static int named_index(int start, int max, const char *name, const char *err, int base)
{
	char buf[1024];
	for (int i = 0; i < max; i++) {
		SV_GetConfigstring(start + i, buf, sizeof buf);
		if (!Q_stricmp(buf, name))
			return i + base;
	}
	Scr_Error(err, name);
}

int GScr_GetScriptMenuIndex(const char *name) { return named_index(CS_SCRIPT_MENUS, 32, name, "Menu '%s' was not precached\n", 0); }
int GScr_GetStatusIconIndex(const char *name)
{
	return *name ? named_index(CS_STATUS_ICONS, 8, name, "Status icon '%s' was not precached\n", 1) : 0;
}
int GScr_GetHeadIconIndex(const char *name)
{
	return *name ? named_index(CS_HEADICONS + 1, 15, name, "Head icon '%s' was not precached\n", 1) : 0;
}

// -- the level's end

// map_restart([persist]) 0x20034a00 / exitlevel([persist]) 0x20034a70
static void exit_request(int kind)
{
	if (level.exit_request)
		Scr_Error(level.exit_request == 1 ? "map_restart already called" : "exitlevel already called");
	level.exit_request = kind;
	level.savepersist = Scr_GetNumParam() ? Scr_GetInt(0) : 0;
}

static void GScr_map_restart(void)
{
	exit_request(1);
	Cbuf_AddText("map_restart\n");
}

static void GScr_exitlevel(void)
{
	exit_request(2);
	Cbuf_AddText("map_rotate\n");
	level.team_scores[TEAM_AXIS] = level.team_scores[TEAM_ALLIES] = 0;
	for (int i = 0; i < sv_maxclients.integer; i++)
		if (g_clients[i].sess.connected == CON_CONNECTED)
			g_clients[i].sess.score = 0;
	for (int i = 0; i < sv_maxclients.integer; i++)
		if (g_clients[i].sess.connected == CON_CONNECTED)
			g_clients[i].sess.connected = CON_CONNECTING;
	G_LogPrintf("ExitLevel: executed\n");
}

static void GScr_addtestclient(void) // 0x20034ad0
{
	int n = SV_AddTestClient();
	if (n >= 0)
		Scr_AddEntity(&g_entities[n]);
}

// makecvarserverinfo(name, default) 0x20034b00: a configstring cvar (the same value cleaning as
// setcvar, unused)
static void GScr_makecvarserverinfo(void)
{
	char buf[1024];
	const char *name = Scr_GetString(0), *value;
	if (Scr_GetType(1) == VAR_ISTRING) {
		Scr_ConstructMessageString(1, buf, sizeof buf, 1);
		value = buf;
	} else
		value = Scr_GetString(1);
	Cvar_Get(name, value, CVAR_CONFIGSTRING);
}

static void GScr_setarchive(void) { sv.archive = Scr_GetBool(0); }

// -- entity methods (table 0x20069c68)

static void ScrCmd_attach(int entref) // 0x2002ff00
{
	gentity_t *e = GScr_GetEntity(entref);
	const char *model = Scr_GetString(0), *tag = Scr_GetNumParam() > 1 ? Scr_GetString(1) : "";
	if (G_EntDetach(e, model, tag))
		Scr_Error("model '%s' already attached to tag '%s'", model, tag);
	if (!G_EntAttach(e, model, tag))
		Scr_Error("maximum attached models exceeded");
}

static void ScrCmd_detach(int entref) // 0x2002ffa0
{
	gentity_t *e = GScr_GetEntity(entref);
	const char *model = Scr_GetString(0), *tag = Scr_GetNumParam() > 1 ? Scr_GetString(1) : "";
	if (G_EntDetach(e, model, tag))
		return;
	G_Printf("Current attachments:\n");
	for (int i = 0; i < MAX_ATTACHED; i++)
		if (e->attach_model_index[i] && e->attach_tag_name[i])
			G_Printf("model: '%s', tag: '%s'\n", G_ModelName(e->attach_model_index[i]), SL_ConvertToString(e->attach_tag_name[i]));
	Scr_Error("failed to detach model '%s' from tag '%s'", model, tag);
}

static void ScrCmd_detachall(int entref) { G_EntDetachAll(GScr_GetEntity(entref)); }

static void ScrCmd_getattachsize(int entref)
{
	gentity_t *e = GScr_GetEntity(entref);
	int i = 0;
	while (i < MAX_ATTACHED && e->attach_model_index[i])
		i++;
	Scr_AddInt(i);
}

static int attach_index(gentity_t *e)
{
	unsigned i = (unsigned)Scr_GetInt(0);
	if (i >= MAX_ATTACHED || !e->attach_model_index[i])
		Scr_ParamError(0, "bad index");
	return (int)i;
}

static void ScrCmd_getattachmodelname(int entref)
{
	gentity_t *e = GScr_GetEntity(entref);
	Scr_AddString(G_ModelName(e->attach_model_index[attach_index(e)]));
}

static void ScrCmd_getattachtagname(int entref)
{
	gentity_t *e = GScr_GetEntity(entref);
	Scr_AddConstString(e->attach_tag_name[attach_index(e)]);
}

// linkto 0x20030240: (parent, [tag], [offset, angles]); without the offset the entity keeps its place
static void ScrCmd_linkto(int entref)
{
	gentity_t *e = GScr_GetEntity(entref);
	if (Scr_GetType(0) != VAR_OBJECT || Scr_GetPointerType(0) != VAR_ENTITY)
		Scr_ParamError(0, "not an entity");
	if (!(e->flags & FL_SUPPORTS_LINKTO)) {
		char msg[256];
		snprintf(msg, sizeof msg, "entity (classname: '%s') does not currently support linkTo", SL_ConvertToString(e->classname));
		Scr_ObjectError(msg);
	}
	gentity_t *parent = Scr_GetEntity(0);
	int n = Scr_GetNumParam();
	const char *tag = n >= 2 ? Scr_GetString(1) : "";
	if (n <= 2) {
		if (G_EntLinkTo(e, parent, tag))
			return;
	} else {
		float offset[3], angles[3];
		Scr_GetVector(2, offset);
		Scr_GetVector(3, angles);
		if (G_EntLinkToWithOffset(e, parent, tag, offset, angles))
			return;
	}
	if (!SV_DObjExists(parent->s.number)) {
		if (!parent->model)
			Scr_Error("failed to link entity since parent has no model");
		Scr_Error("failed to link entity since parent model '%s' is invalid", SV_GetConfigstringConst(CS_MODELS + parent->model));
	}
	if (*tag && SV_DObjGetBoneIndex(parent->s.number, tag) < 0) // ponytail: the DLL dumps the DObj's info first (DObjDumpInfo, a debug print)
		Scr_Error("failed to link entity since tag '%s' does not exist in parent model '%s'", tag,
			  SV_GetConfigstringConst(CS_MODELS + parent->model));
	Scr_Error("failed to link entity due to link cycle");
}

static void ScrCmd_unlink(int entref) { G_EntUnlink(GScr_GetEntity(entref)); }

// enablelinkto 0x20030480: plain entities, or trigger_multiple without think
static void ScrCmd_enablelinkto(int entref)
{
	gentity_t *e = GScr_GetEntity(entref);
	if (e->flags & FL_SUPPORTS_LINKTO)
		Scr_ObjectError("entity already has linkTo enabled");
	if (e->s.etype || e->physics_object ||
	    ((e->nextthink || e->think) && Q_stricmp(SL_ConvertToString(e->classname), "trigger_multiple"))) {
		char msg[256];
		snprintf(msg, sizeof msg, "entity (classname: '%s') does not currently support enableLinkTo", SL_ConvertToString(e->classname));
		Scr_ObjectError(msg);
	}
	e->nextthink = level.time;
	e->think = Think_GeneralLink;
	e->flags |= FL_SUPPORTS_LINKTO;
}

static void ScrCmd_getorigin(int entref) { Scr_AddVector(GScr_GetEntity(entref)->r.current_origin); }

static void ScrCmd_geteye(int entref) // 0x200305c0: 40 above the origin
{
	gentity_t *e = GScr_GetEntity(entref);
	float v[3] = {e->r.current_origin[0], e->r.current_origin[1], e->r.current_origin[2] + 40.0f};
	Scr_AddVector(v);
}

static void ScrCmd_useby(int entref) // 0x20030620
{
	gentity_t *e = GScr_GetEntity(entref), *other = Scr_GetEntity(0);
	Scr_AddEntity(other);
	Scr_NotifyNum(e->s.number, 0, scr_const.trigger, 1);
	if (e->use)
		e->use(e, other, other);
}

// istouching(other) 0x200306d0: a brush model's own box against the other's contact test; two
// brush models: overlapping unless apart on every axis at once (quirks.md)
static void ScrCmd_istouching(int entref)
{
	gentity_t *self = GScr_GetEntity(entref), *other = Scr_GetEntity(0);
	if (self->r.bmodel) {
		gentity_t *t = self;
		self = other, other = t;
	}
	float mins[3], maxs[3];
	for (int i = 0; i < 3; i++)
		mins[i] = self->r.mins[i] + self->r.current_origin[i], maxs[i] = self->r.maxs[i] + self->r.current_origin[i];
	if (self->r.bmodel && other->r.bmodel) {
		float omins[3], omaxs[3];
		for (int i = 0; i < 3; i++)
			omins[i] = other->r.mins[i] + other->r.current_origin[i], omaxs[i] = other->r.maxs[i] + other->r.current_origin[i];
		Scr_AddInt(!(mins[0] >= omaxs[0] && mins[1] >= omaxs[1] && mins[2] >= omaxs[2] && omins[0] >= maxs[0] &&
			     omins[1] >= maxs[1] && omins[2] >= maxs[2]));
		return;
	}
	Scr_AddInt(SV_EntityContact(mins, maxs, (sv_gentity_t *)other, (self->r.svflags & SVF_CAPSULE) != 0));
}

static int is_door(gentity_t *e) { return e->classname == scr_const.func_door || e->classname == scr_const.func_door_rotating; }
static void ScrCmd_lockdoor(int entref)
{
	gentity_t *e = GScr_GetEntity(entref);
	if (is_door(e))
		e->key = 1;
}
static void ScrCmd_unlockdoor(int entref)
{
	gentity_t *e = GScr_GetEntity(entref);
	if (is_door(e))
		e->key = 0;
}
static void ScrCmd_isdoorlocked(int entref)
{
	gentity_t *e = GScr_GetEntity(entref);
	Scr_AddInt(is_door(e) && e->key);
}

// playsound(alias) 0x20030a50: the entity sent to everyone from now on
static void ScrCmd_playsound(int entref)
{
	gentity_t *e = GScr_GetEntity(entref);
	int i = G_SoundAliasIndex(Scr_GetString(0));
	e->r.svflags = (e->r.svflags & ~SVF_NOCLIENT) | SVF_BROADCAST;
	if (i)
		G_AddEvent(e, EV_SOUND_ALIAS, i);
}

static void ScrCmd_playloopsound(int entref)
{
	gentity_t *e = GScr_GetEntity(entref);
	e->s.loop_sound = G_SoundAliasIndex(Scr_GetString(0));
}

static void ScrCmd_stoploopsound(int entref) { GScr_GetEntity(entref)->s.loop_sound = 0; }

// delete 0x20030b50: "death" notified, unlinked, freed 100 ms later
static void ScrCmd_delete(int entref)
{
	gentity_t *e = GScr_GetEntity(entref);
	if (e->client)
		Scr_Error("Cannot delete a client entity");
	Scr_AddEntity(e);
	Scr_NotifyNum(e->s.number, 0, scr_const.death, 1);
	SV_UnlinkEntity((sv_gentity_t *)e);
	e->use = NULL;
	e->touch = NULL;
	e->think = G_FreeEntity;
	e->nextthink = level.time + 100;
}

static void ScrCmd_setmodel(int entref) // 0x20030bf0
{
	gentity_t *e = GScr_GetEntity(entref);
	const char *name = Scr_GetString(0);
	e->model = (uint8_t)(*name ? G_ModelIndex(name) : 0);
	G_DObjUpdate(e);
	SV_LinkEntity((sv_gentity_t *)e);
}

// getnormalhealth 0x20030c70: a player's health over its max, else the entity's
static void ScrCmd_getnormalhealth(int entref)
{
	gentity_t *e = GScr_GetEntity(entref);
	if (e->client)
		Scr_AddFloat(e->health ? (float)e->health / (float)e->client->sess.max_health : 0);
	else
		Scr_AddFloat((float)e->health);
}

static void ScrCmd_setnormalhealth(int entref) // 0x20030cf0
{
	gentity_t *e = GScr_GetEntity(entref);
	float f = Scr_GetFloat(0);
	int h;
	if (e->client)
		h = (int)(f * (float)e->client->sess.max_health);
	else if (e->max_health)
		h = (int)(f * (float)e->max_health);
	else
		h = (int)f;
	if (h < 1) {
		G_Printf("setnormalhealth: health %d < 1\n", h);
		return;
	}
	e->health = h;
}

static void ScrCmd_show(int entref) { GScr_GetEntity(entref)->flags &= ~FL_NOCLIENT; }
static void ScrCmd_hide(int entref) { GScr_GetEntity(entref)->flags |= FL_NOCLIENT; }

static void ScrCmd_setcontents(int entref) // 0x20030e40: returns the old
{
	gentity_t *e = GScr_GetEntity(entref);
	int c = Scr_GetInt(0);
	Scr_AddInt(e->r.contents);
	e->r.contents = c;
	SV_LinkEntity((sv_gentity_t *)e);
}

static const char *const hint_names[] = {NULL, "HINT_NONE", "HINT_ACTIVATE", "HINT_NOACTIVATE", "HINT_DOOR",
					 "HINT_DOOR_LOCKED", "HINT_MG42", "HINT_HEALTH", "HINT_LADDER", "HINT_FRIENDLY"};

const char *G_HintName(int i) { return hint_names[i]; }

// setcursorhint(type) 0x20030ea0 (kept in s.dmgFlags; trigger_use: HINT_INHERIT -1)
static void ScrCmd_setcursorhint(int entref)
{
	gentity_t *e = GScr_GetEntity(entref);
	const char *s = Scr_GetString(0);
	if (e->classname == scr_const.trigger_use && !Q_stricmp(s, "HINT_INHERIT")) {
		e->s.dmg_flags = -1;
		return;
	}
	for (int i = 1; i < (int)(sizeof hint_names / sizeof *hint_names); i++)
		if (!Q_stricmp(s, hint_names[i])) {
			e->s.dmg_flags = i;
			return;
		}
	G_Printf("List of valid hint type strings\n");
	if (e->classname == scr_const.trigger_use)
		G_Printf("HINT_INHERIT (for trigger_use entities only)\n");
	for (int i = 1; i < (int)(sizeof hint_names / sizeof *hint_names); i++)
		G_Printf("%s\n", hint_names[i]);
	Scr_Error("%s is not a valid hint type. See above for list of valid hint types\n", s);
}

// sethintstring(text...) 0x200310d0: trigger_use only; "" none (0xff), else an index into 1212..1243
static void ScrCmd_sethintstring(int entref)
{
	gentity_t *e = GScr_GetEntity(entref);
	if (e->classname != scr_const.trigger_use)
		Scr_Error("The setHintString command only works on trigger_use entities.\n");
	if (Scr_GetType(0) == VAR_STRING && !Q_stricmp(Scr_GetString(0), "")) {
		e->s.scale = 0xff;
		return;
	}
	char text[1024];
	Scr_ConstructMessageString(0, text, sizeof text, 2);
	int i = G_HintStringIndex(text);
	if (i < 0)
		Scr_Error("Too many different hintstring values. Max allowed is %i different strings", 32);
	e->s.scale = i & 0xff;
}

// shellshock(name, duration) 0x200344a0
static void ScrCmd_shellshock(int entref)
{
	gentity_t *e = GScr_GetPlayerEntity(entref);
	if (Scr_GetNumParam() != 2)
		Scr_Error("USAGE: <player> shellshock(<shellshockname>, <duration>)\n");
	const char *name = Scr_GetString(0);
	char buf[1024];
	for (int i = 1; i < 16; i++) {
		SV_GetConfigstring(CS_SHELLSHOCKS + i, buf, sizeof buf);
		if (Q_stricmp(buf, name))
			continue;
		int ms = fade_ms(1);
		if (ms < 0 || ms > 60000) {
			char msg[64];
			snprintf(msg, sizeof msg, "duration %s should be >= 0 and <= 60", Q_MsvcFloat((float)ms * 0.001f, 6, 1));
			Scr_ParamError(1, msg);
		}
		e->client->ps.ps.shellshock_index = i;
		e->client->ps.ps.shellshock_time = level.time;
		e->client->ps.ps.shellshock_duration = ms;
		return;
	}
	Scr_Error("shellshock '%s' was not precached\n", name);
}

static void ScrCmd_stopshellshock(int entref)
{
	gentity_t *e = GScr_GetPlayerEntity(entref);
	if (Scr_GetNumParam())
		Scr_Error("USAGE: <player> stopshellshock()\n");
	e->client->ps.ps.shellshock_index = e->client->ps.ps.shellshock_time = e->client->ps.ps.shellshock_duration = 0;
}

// viewkick(damage, origin) 0x20034640: as damage feedback from that point
static void ScrCmd_viewkick(int entref)
{
	gentity_t *e = GScr_GetPlayerEntity(entref);
	if (Scr_GetNumParam() != 2)
		Scr_Error("USAGE: <player> viewkick <force 0-127> <source position>\n");
	gclient_t *cl = e->client;
	cl->damage_blood = (Scr_GetInt(0) * e->max_health + 50) / 100;
	if (cl->damage_blood < 0)
		Scr_Error("viewkick: damage %g < 0\n", Scr_GetFloat(0));
	float from[3];
	Scr_GetVector(1, from);
	for (int i = 0; i < 3; i++)
		cl->damage_from[i] = cl->ps.ps.origin[i] - from[i];
}

// localtoworldcoords(v) 0x20034720
static void ScrCmd_localtoworldcoords(int entref)
{
	gentity_t *e = GScr_GetEntity(entref);
	float v[3], f[3], r[3], u[3], out[3];
	Scr_GetVector(0, v);
	BG_AngleVectors(e->r.current_angles, f, r, u);
	for (int i = 0; i < 3; i++)
		out[i] = (float)((double)v[1] * -r[i] + (double)f[i] * v[0] + (double)u[i] * v[2] + e->r.current_origin[i]);
	Scr_AddVector(out);
}

static void ScrCmd_getentitynumber(int entref) { Scr_AddInt(GScr_GetEntity(entref)->s.number); }

static void damage_trigger_flag(int entref, int on, int flag)
{
	gentity_t *e = GScr_GetEntity(entref);
	if (e->classname != scr_const.trigger_damage)
		Scr_Error("Currently on supported on damage triggers");
	if (on)
		e->flags |= flag;
	else
		e->flags &= ~flag;
}
static void ScrCmd_enablegrenadetouchdamage(int entref) { damage_trigger_flag(entref, 1, FL_GRENADE_TOUCH_DAMAGE); }
static void ScrCmd_disablegrenadetouchdamage(int entref) { damage_trigger_flag(entref, 0, FL_GRENADE_TOUCH_DAMAGE); }
static void ScrCmd_enablegrenadebounce(int entref) { GScr_GetEntity(entref)->flags &= ~FL_NO_GRENADE_BOUNCE; }
static void ScrCmd_disablegrenadebounce(int entref) { GScr_GetEntity(entref)->flags |= FL_NO_GRENADE_BOUNCE; }

// placespawnpoint 0x20034840: up 128 from the origin, then down onto the ground (player capsule)
static void ScrCmd_placespawnpoint(int entref)
{
	gentity_t *e = GScr_GetEntity(entref);
	trace_t tr;
	float start[3], end[3];
	VectorCopy(e->r.current_origin, start);
	VectorCopy(start, end);
	end[2] += 128.0f;
	SV_Trace(&tr, start, g_player_mins, g_player_maxs, end, e->s.number, MASK_PLAYERSOLID, 1, 0, NULL, 0);
	VectorCopy(tr.endpos, start);
	VectorCopy(tr.endpos, end);
	end[2] -= 262144.0f;
	SV_Trace(&tr, start, g_player_mins, g_player_maxs, end, e->s.number, MASK_PLAYERSOLID, 1, 0, NULL, 0);
	e->s.ground_entity_num = tr.entity_num;
	float pos[3];
	VectorCopy(tr.endpos, pos);
	SV_Trace(&tr, pos, g_player_mins, g_player_maxs, pos, e->s.number, MASK_PLAYERSOLID, 1, 0, NULL, 0);
	if (tr.allsolid)
		G_Printf("WARNING: Spawn point entity %i is in solid at (%i, %i, %i)\n", e->s.number, (int)pos[0], (int)pos[1], (int)pos[2]);
	G_SetOrigin(e, pos);
}

// getmovedelta / getangledelta(anim [, start [, end]]) 0x20033340 / 0x20033430: the clip's
// motion between two fractions of it
static const xanim_t *anim_delta(float rot[2], float trans[3])
{
	float t0 = 0, t1 = 1;
	int n = Scr_GetNumParam();
	if (n != 1) {
		if (n != 2) {
			t1 = Scr_GetFloat(2);
			if (t1 < 0 || t1 > 1)
				Scr_ParamError(2, "end time must be between 0 and 1");
		}
		t0 = Scr_GetFloat(1);
		if (t0 < 0 || t0 > 1)
			Scr_ParamError(1, "start time must be between 0 and 1");
	}
	scr_animtree_t *tree;
	unsigned anim = Scr_GetAnim(0, &tree);
	scr_animtree_t *t = Scr_GetAnims((int)(anim >> 16));
	int node = (int)(anim & 0xffff);
	const xanim_t *a = t->entries[node].child_count ? NULL : t->entries[node].anim;
	XAnim_GetRelDelta(a, rot, trans, t0, t1);
	return a;
}

static void GScr_getmovedelta(void)
{
	float rot[2], trans[3];
	anim_delta(rot, trans);
	Scr_AddVector(trans);
}

// RotationToYaw 0x20015b60: the yaw of a (cos, sin)-half-angle pair
float RotationToYaw(const float rot[2])
{
	float a = rot[0] * rot[0];
	float b = rot[1] * rot[1] + a;
	float s = 2.0f / b;
	return (float)(atan2((double)rot[1] * rot[0] * s, 1.0 - (double)s * a) * 57.2957763671875);
}

static void GScr_getangledelta(void)
{
	float rot[2], trans[3];
	anim_delta(rot, trans);
	Scr_AddFloat(RotationToYaw(rot));
}

// -- the tables and the VM's callbacks

static const scr_function_def_t functions[] = {
	{"print", GScr_print, 1}, {"println", GScr_println, 1}, {"iprintln", GScr_iprintln, 0},
	{"iprintlnbold", GScr_iprintlnbold, 0}, {"print3d", GScr_print3d, 1}, {"line", GScr_line, 1},
	{"getent", Scr_GetEnt, 0}, {"getentarray", Scr_GetEntArray, 0}, {"spawn", GScr_spawn, 0},
	{"spawnstruct", GScr_spawnstruct, 0}, {"assert", GScr_assert, 1}, {"isdefined", GScr_isdefined, 0},
	{"isalive", GScr_isalive, 0}, {"getcvar", GScr_getcvar, 0}, {"getcvarint", GScr_getcvarint, 0},
	{"getcvarfloat", GScr_getcvarfloat, 0}, {"setcvar", GScr_setcvar, 0}, {"gettime", GScr_gettime, 0},
	{"getentbynum", GScr_getentbynum, 1}, {"getweaponmodel", GScr_getweaponmodel, 0},
	{"getweaponclassname", GScr_getweaponclassname, 0}, {"getanimlength", GScr_getanimlength, 0},
	{"animhasnotetrack", GScr_animhasnotetrack, 0}, {"getbrushmodelcenter", GScr_getbrushmodelcenter, 0},
	{"objective_add", GScr_objective_add, 0}, {"objective_delete", GScr_objective_delete, 0},
	{"objective_state", GScr_objective_state, 0}, {"objective_icon", GScr_objective_icon, 0},
	{"objective_position", GScr_objective_position, 0}, {"objective_onentity", GScr_objective_onentity, 0},
	{"objective_current", GScr_objective_current, 0}, {"bullettrace", GScr_bullettrace, 0},
	{"getmovedelta", GScr_getmovedelta, 0}, {"getangledelta", GScr_getangledelta, 0},
	{"randomint", GScr_randomint, 0}, {"randomfloat", GScr_randomfloat, 0}, {"randomintrange", GScr_randomintrange, 0},
	{"randomfloatrange", GScr_randomfloatrange, 0}, {"sin", GScr_sin, 0}, {"cos", GScr_cos, 0}, {"tan", GScr_tan, 0},
	{"asin", GScr_asin, 0}, {"acos", GScr_acos, 0}, {"atan", GScr_atan, 0}, {"distance", GScr_distance, 0},
	{"distancesquared", GScr_distancesquared, 0}, {"length", GScr_length, 0}, {"lengthsquared", GScr_lengthsquared, 0},
	{"closer", GScr_closer, 0}, {"vectordot", GScr_vectordot, 0}, {"vectornormalize", GScr_vectornormalize, 0},
	{"vectortoangles", GScr_vectortoangles, 0}, {"anglestoup", GScr_anglestoup, 0},
	{"anglestoright", GScr_anglestoright, 0}, {"anglestoforward", GScr_anglestoforward, 0},
	{"musicplay", GScr_musicplay, 0}, {"musicstop", GScr_musicstop, 0}, {"soundfade", GScr_soundfade, 0},
	{"ambientplay", GScr_ambientplay, 0}, {"ambientstop", GScr_ambientstop, 0}, {"precachemodel", GScr_precachemodel, 0},
	{"precacheshellshock", GScr_precacheshellshock, 0}, {"precacheitem", GScr_precacheitem, 0},
	{"precacheshader", GScr_precacheshader, 0}, {"precachestring", GScr_precachestring, 0}, {"loadfx", GScr_loadfx, 0},
	{"playfx", GScr_playfx, 0}, {"playfxontag", GScr_playfxontag, 0}, {"playloopedfx", GScr_playloopedfx, 0},
	{"setcullfog", GScr_setcullfog, 0}, {"setexpfog", GScr_setexpfog, 0},
	{"grenadeexplosioneffect", GScr_grenadeexplosioneffect, 0}, {"radiusdamage", GScr_radiusdamage, 0},
	{"setplayerignoreradiusdamage", GScr_setplayerignoreradiusdamage, 0}, {"getnumparts", GScr_getnumparts, 0},
	{"getpartname", GScr_getpartname, 0}, {"earthquake", GScr_earthquake, 0}, {"newhudelem", GScr_NewHudElem, 0},
	{"newclienthudelem", GScr_NewClientHudElem, 0}, {"newteamhudelem", GScr_NewTeamHudElem, 0},
	{"resettimeout", GScr_resettimeout, 0}, {"isplayer", GScr_isplayer, 0}, {"isplayernumber", GScr_isplayernumber, 0},
	{"setwinningplayer", GScr_setwinningplayer, 0}, {"setwinningteam", GScr_setwinningteam, 0},
	{"announcement", GScr_announcement, 0}, {"clientannouncement", GScr_clientannouncement, 0},
	{"getteamscore", GScr_getteamscore, 0}, {"setteamscore", GScr_setteamscore, 0},
	{"setclientnamemode", GScr_setclientnamemode, 0}, {"updateclientnames", GScr_updateclientnames, 0},
	{"getteamplayersalive", GScr_getteamplayersalive, 0}, {"objective_team", GScr_objective_team, 0},
	{"logprint", GScr_logprint, 0}, {"worldentnumber", GScr_worldentnumber, 0}, {"obituary", GScr_obituary, 0},
	{"positionwouldtelefrag", GScr_positionwouldtelefrag, 0}, {"getstarttime", GScr_getstarttime, 0},
	{"precachemenu", GScr_precachemenu, 0}, {"precachestatusicon", GScr_precachestatusicon, 0},
	{"precacheheadicon", GScr_precacheheadicon, 0}, {"map_restart", GScr_map_restart, 0},
	{"exitlevel", GScr_exitlevel, 0}, {"addtestclient", GScr_addtestclient, 0},
	{"makecvarserverinfo", GScr_makecvarserverinfo, 0}, {"setarchive", GScr_setarchive, 0},
};

static const scr_method_def_t entity_methods[] = {
	{"attach", ScrCmd_attach}, {"detach", ScrCmd_detach}, {"detachall", ScrCmd_detachall},
	{"getattachsize", ScrCmd_getattachsize}, {"getattachmodelname", ScrCmd_getattachmodelname},
	{"getattachtagname", ScrCmd_getattachtagname}, {"linkto", ScrCmd_linkto}, {"unlink", ScrCmd_unlink},
	{"enablelinkto", ScrCmd_enablelinkto}, {"getorigin", ScrCmd_getorigin}, {"geteye", ScrCmd_geteye},
	{"useby", ScrCmd_useby}, {"istouching", ScrCmd_istouching}, {"lockdoor", ScrCmd_lockdoor},
	{"unlockdoor", ScrCmd_unlockdoor}, {"isdoorlocked", ScrCmd_isdoorlocked}, {"playsound", ScrCmd_playsound},
	{"playloopsound", ScrCmd_playloopsound}, {"stoploopsound", ScrCmd_stoploopsound}, {"delete", ScrCmd_delete},
	{"setmodel", ScrCmd_setmodel}, {"getnormalhealth", ScrCmd_getnormalhealth},
	{"setnormalhealth", ScrCmd_setnormalhealth}, {"show", ScrCmd_show}, {"hide", ScrCmd_hide},
	{"setcontents", ScrCmd_setcontents}, {"setcursorhint", ScrCmd_setcursorhint},
	{"sethintstring", ScrCmd_sethintstring}, {"shellshock", ScrCmd_shellshock},
	{"stopshellshock", ScrCmd_stopshellshock}, {"viewkick", ScrCmd_viewkick},
	{"localtoworldcoords", ScrCmd_localtoworldcoords}, {"getentitynumber", ScrCmd_getentitynumber},
	{"enablegrenadetouchdamage", ScrCmd_enablegrenadetouchdamage},
	{"disablegrenadetouchdamage", ScrCmd_disablegrenadetouchdamage},
	{"enablegrenadebounce", ScrCmd_enablegrenadebounce}, {"disablegrenadebounce", ScrCmd_disablegrenadebounce},
	{"placespawnpoint", ScrCmd_placespawnpoint},
};

// Scr_GetFunction 0x20034c00: exact names; the canonical one and the developer flag back
static void *GScr_GetFunction(const char **name, int *developer)
{
	for (size_t i = 0; i < sizeof functions / sizeof *functions; i++)
		if (!strcmp(*name, functions[i].name)) {
			*name = functions[i].name;
			*developer = functions[i].developer;
			return (void *)functions[i].fn;
		}
	return NULL;
}

const scr_method_def_t *Scr_FindMethodIn(const scr_method_def_t *t, size_t n, const char **name)
{
	for (size_t i = 0; i < n; i++)
		if (!strcmp(*name, t[i].name)) {
			*name = t[i].name;
			return &t[i];
		}
	return NULL;
}

// Scr_GetMethod 0x20034d00: players', script movers', HUD elements', then any entity's
static void *GScr_GetMethod(const char **name, int *developer)
{
	*developer = 0;
	const scr_method_def_t *m = Player_GetMethod(name);
	if (!m)
		m = ScriptEnt_GetMethod(name);
	if (!m)
		m = HudElem_GetMethod(name);
	if (!m)
		m = Scr_FindMethodIn(entity_methods, sizeof entity_methods / sizeof *entity_methods, name);
	return m ? (void *)m->fn : NULL;
}

// Scr_SetObjectField 0x200373d0 / Scr_GetObjectField 0x200375d0: entities (class 0), HUD elements (1)
static void GScr_SetObjectField(int classnum, int entnum, int offset)
{
	if (classnum == 0)
		Scr_SetGameEntityField(entnum, offset);
	else if (classnum == 1)
		Scr_SetHudElemField(entnum, offset);
}

static void GScr_GetObjectField(int classnum, int entnum, int offset)
{
	if (classnum == 0)
		Scr_GetGameEntityField(entnum, offset);
	else if (classnum == 1)
		Scr_GetHudElemField(entnum, offset);
}

void GScr_Install(void)
{
	scr_game_getfunction = GScr_GetFunction;
	scr_game_getmethod = GScr_GetMethod;
	scr_game_setfield = GScr_SetObjectField;
	scr_game_getfield = GScr_GetObjectField;
}
