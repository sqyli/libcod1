// libcod1 engine: the map's entities and the entity fields scripts see (g_spawn_mp.c,
// 0x200369e0..0x20037e70). One table (0x20055630) is both the spawn keys and the script fields:
// a field's number is its index; numbers with 0xc000 set are client fields (g_client.c).
#include "g_local.h"
#include "server.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int g_entity_class_id;

// G_SpawnString 0x200369e0: exact (case-sensitive) keys
int G_SpawnString(const char *key, const char *def, const char **out)
{
	if (!level.spawning)
		*out = def;
	for (int i = 0; i < level.num_spawn_vars; i++)
		if (!strcmp(key, level.spawn_vars[i][0])) {
			*out = level.spawn_vars[i][1];
			return 1;
		}
	*out = def;
	return 0;
}

int G_SpawnInt(const char *key, const char *def, int *out)
{
	const char *s;
	int present = G_SpawnString(key, def, &s);
	*out = atoi(s);
	return present;
}

// G_NewString 0x20037120: "\n" becomes a newline; any other backslash pair a lone backslash
static uint16_t G_NewString(const char *s)
{
	static char buf[0x10000];
	int len = (int)strlen(s) + 1;
	if (len > 0x10000)
		G_Error("G_NewString: len = %i > %i\n", len, 0x10000);
	char *o = buf;
	for (int i = 0; i < len; i++, o++) {
		if (s[i] == '\\' && i < len - 1) {
			i++;
			*o = s[i] == 'n' ? '\n' : '\\';
		} else
			*o = s[i];
	}
	return SL_GetString(buf, 0);
}

// -- the field table


typedef struct {
	const char *name;
	size_t ofs;
	int type;
	void (*set)(gentity_t *ent, int field); // NULL: the generic setter
} field_t;

// origin 0x20034d30 / angles 0x20034db0: a stationary trajectory there (linked entities relinked)
static void Scr_SetOrigin(gentity_t *ent, int field)
{
	(void)field;
	float v[3];
	Scr_GetVector(0, v);
	ent->s.pos = (trajectory_t){TR_STATIONARY, 0, 0, {v[0], v[1], v[2]}, {0}};
	VectorCopy(v, ent->r.current_origin);
	if (ent->r.linked)
		SV_LinkEntity((sv_gentity_t *)ent);
}

static void Scr_SetAngles(gentity_t *ent, int field)
{
	(void)field;
	float v[3];
	Scr_GetVector(0, v);
	ent->s.apos = (trajectory_t){TR_STATIONARY, 0, 0, {v[0], v[1], v[2]}, {0}};
	VectorCopy(v, ent->r.current_angles);
}

// health 0x20034e20: a player's shows in his stats, anything else's is also its max
static void Scr_SetHealth(gentity_t *ent, int field)
{
	(void)field;
	int h = Scr_GetInt(0);
	ent->health = h;
	if (ent->client)
		ent->client->ps.ps.stats[STAT_HEALTH] = h;
	else
		ent->max_health = h;
}

static void Scr_ReadOnlyField(gentity_t *ent, int field)
{
	(void)ent, (void)field;
	Scr_Error("Tried to set a read only entity field");
}

#define FOFS(x) offsetof(gentity_t, x)
static const field_t fields[] = {
	{"classname", FOFS(classname), F_STRING, Scr_ReadOnlyField},
	{"origin", FOFS(r.current_origin), F_VECTOR, Scr_SetOrigin},
	{"model", FOFS(model), F_MODEL, Scr_ReadOnlyField},
	{"spawnflags", FOFS(spawnflags), F_INT, Scr_ReadOnlyField},
	{"speed", FOFS(speed), F_FLOAT},
	{"closespeed", FOFS(closespeed), F_FLOAT},
	{"target", FOFS(target), F_STRING},
	{"targetname", FOFS(targetname), F_STRING},
	{"message", FOFS(message), F_STRING},
	{"teamname", FOFS(team), F_STRING},
	{"wait", FOFS(wait), F_FLOAT},
	{"random", FOFS(random), F_FLOAT},
	{"count", FOFS(count), F_INT},
	{"health", FOFS(health), F_INT, Scr_SetHealth},
	{"light", 0, F_IGNORE},
	{"dmg", FOFS(damage), F_INT},
	{"angles", FOFS(r.current_angles), F_VECTOR, Scr_SetAngles},
	{"duration", FOFS(duration), F_FLOAT},
	{"rotate", FOFS(rotate), F_VECTOR},
	{"degrees", FOFS(angle), F_FLOAT},
	{"time", FOFS(speed), F_FLOAT},
	{"_color", FOFS(dl_color), F_VECTOR},
	{"color", FOFS(dl_color), F_VECTOR},
	{"key", FOFS(key), F_INT},
	{"harc", FOFS(harc), F_FLOAT},
	{"varc", FOFS(varc), F_FLOAT},
	{"delay", FOFS(delay), F_FLOAT},
	{"radius", FOFS(radius), F_INT},
	{"missionlevel", FOFS(mission_level), F_INT},
	{"start_size", FOFS(start_size), F_INT},
	{"end_size", FOFS(end_size), F_INT},
	{"shard", FOFS(count), F_INT},
	{"spawnitem", FOFS(spawnitem), F_STRING},
	{"track", FOFS(track), F_STRING},
	{NULL},
};

static const char *field_key, *field_value; // the pair being parsed, for GScr_FieldError

// GScr_FieldError 0x20036b20: while the map spawns, fatal and naming the pair
void GScr_FieldError(const char *error)
{
	if (level.spawning) {
		const char *classname;
		G_SpawnString("classname", "", &classname);
		G_Error("\x15" "classname '%s', key '%s', value '%s': %s", classname, field_key, field_value, error);
	}
	Scr_ObjectError(error);
}

// G_SetEntityScriptVariable 0x20036b80: a key a script declared (the "fields" files)
static void G_SetEntityScriptVariable(const char *key, const char *value, gentity_t *ent)
{
	int type;
	int field = Scr_FindField(key, &type);
	if (!field)
		return;
	if (type == VAR_STRING)
		Scr_AddString(value);
	else if (type == VAR_FLOAT)
		Scr_AddFloat((float)atof(value));
	else if (type == VAR_INTEGER)
		Scr_AddInt(atoi(value));
	else
		return;
	Scr_SetDynamicEntityField(ent->s.number, 0, (unsigned)field);
}

// G_ParseEntityField 0x20036c00
static void G_ParseEntityField(const char *key, const char *value, gentity_t *ent)
{
	field_key = key, field_value = value;
	for (const field_t *f = fields; f->name; f++) {
		if (Q_stricmp(f->name, key))
			continue;
		char *b = (char *)ent + f->ofs;
		float v[3];
		switch (f->type) {
		case F_INT:
			*(int *)b = atoi(value);
			break;
		case F_FLOAT:
			*(float *)b = (float)atof(value);
			break;
		case F_STRING:
			Scr_SetString((uint16_t *)b, 0);
			*(uint16_t *)b = G_NewString(value);
			break;
		case F_VECTOR:
			sscanf(value, "%f %f %f", &v[0], &v[1], &v[2]);
			memcpy(b, v, sizeof v);
			break;
		case F_MODEL:
			if (*value == '*')
				ent->s.index = atoi(value + 1) & 0xffff;
			else
				ent->model = (uint8_t)G_ModelIndex(value);
			break;
		}
		return;
	}
	G_SetEntityScriptVariable(key, value, ent);
}

// G_ParseEntityFields 0x20036d50
static void G_ParseEntityFields(gentity_t *ent)
{
	for (int i = 0; i < level.num_spawn_vars; i++)
		G_ParseEntityField(level.spawn_vars[i][0], level.spawn_vars[i][1], ent);
	G_SetOrigin(ent, ent->r.current_origin);
	G_SetAngle(ent, ent->r.current_angles);
}

// -- spawn functions (0x20069688)

typedef struct {
	const char *name;
	void (*spawn)(gentity_t *ent);
} spawn_t;

static const spawn_t spawns[] = {
	{"info_null", SP_info_null},
	{"info_notnull", SP_info_notnull},
	{"func_door", SP_func_door},
	{"func_static", SP_func_static},
	{"func_rotating", SP_func_rotating},
	{"func_bobbing", SP_func_bobbing},
	{"func_pendulum", SP_func_pendulum},
	{"func_group", SP_info_null},
	{"func_door_rotating", SP_func_door_rotating},
	{"trigger_multiple", SP_trigger_multiple},
	{"trigger_hurt", SP_trigger_hurt},
	{"trigger_once", SP_trigger_once},
	{"target_location", SP_target_location},
	{"mp_target_location", SP_target_location},
	{"light", SP_light},
	{"misc_teleporter_dest", SP_misc_teleporter_dest},
	{"misc_model", SP_misc_model},
	{"misc_mg42", SP_turret},
	{"misc_turret", SP_turret},
	{"misc_spawner", SP_misc_spawner},
	{"corona", SP_corona},
	{"trigger_use", SP_trigger_use},
	{"trigger_damage", SP_trigger_damage},
	{"trigger_lookat", SP_trigger_lookat},
	{"script_brushmodel", SP_script_brushmodel},
	{"script_model", SP_script_model},
	{"script_origin", SP_script_origin},
	{NULL},
};

// G_CallSpawn 0x20036ef0: an item, a spawn function, or just the fields
static void G_CallSpawn(void)
{
	const char *classname;
	G_SpawnString("classname", "", &classname);
	if (!classname) {
		G_Printf("G_CallSpawn: NULL classname\n");
		return;
	}
	for (gitem_t *item = bg_itemlist + 1; item->classname; item++)
		if (!strcmp(item->classname, classname)) {
			gentity_t *ent = G_Spawn();
			G_ParseEntityFields(ent);
			G_SpawnItem(ent, item);
			return;
		}
	for (const spawn_t *s = spawns; s->name; s++)
		if (!strcmp(s->name, classname)) {
			gentity_t *ent = G_Spawn();
			G_ParseEntityFields(ent);
			s->spawn(ent);
			return;
		}
	G_ParseEntityFields(G_Spawn());
}

// G_CallSpawnEntity 0x20037010: a script's spawn() of a known class; 0 when it has none
int G_CallSpawnEntity(gentity_t *ent)
{
	if (!ent->classname) {
		G_Printf("G_CallSpawnEntity: NULL classname\n");
		return 0;
	}
	const char *classname = SL_ConvertToString(ent->classname);
	for (gitem_t *item = bg_itemlist + 1; item->classname; item++)
		if (!strcmp(item->classname, classname)) {
			G_SpawnItem(ent, item);
			return 1;
		}
	for (const spawn_t *s = spawns; s->name; s++)
		if (!strcmp(s->name, classname)) {
			s->spawn(ent);
			return 1;
		}
	G_Printf("%s doesn't have a spawn function\n", classname);
	return 0;
}

// G_ParseSpawnVars 0x20037a60: the next "{ key value ... }"; 0 at the end
static void add_spawn_var_token(const char *s, char **out)
{
	int len = (int)strlen(s) + 1;
	if (level.num_spawn_var_chars + len > MAX_SPAWN_VARS_CHARS)
		G_Error("G_AddSpawnVarToken: MAX_SPAWN_VARS");
	*out = level.spawn_var_chars + level.num_spawn_var_chars;
	memcpy(*out, s, (size_t)len);
	level.num_spawn_var_chars += len;
}

static int G_ParseSpawnVars(void)
{
	char key[1024], value[1024];
	level.num_spawn_vars = 0;
	level.num_spawn_var_chars = 0;
	if (!SV_GetEntityToken(value, sizeof value))
		return 0;
	if (value[0] != '{')
		G_Error("G_ParseSpawnVars: found %s when expecting {", value);
	for (;;) {
		if (!SV_GetEntityToken(key, sizeof key))
			G_Error("G_ParseSpawnVars: EOF without closing brace");
		if (key[0] == '}')
			break;
		if (!SV_GetEntityToken(value, sizeof value))
			G_Error("G_ParseSpawnVars: EOF without closing brace");
		if (value[0] == '}')
			G_Error("G_ParseSpawnVars: closing brace without data");
		if (level.num_spawn_vars == MAX_SPAWN_VARS)
			G_Error("G_ParseSpawnVars: MAX_SPAWN_VARS");
		add_spawn_var_token(key, &level.spawn_vars[level.num_spawn_vars][0]);
		add_spawn_var_token(value, &level.spawn_vars[level.num_spawn_vars][1]);
		level.num_spawn_vars++;
	}
	return 1;
}

// SP_worldspawn 0x20037c80: the first entity sets the level's configstrings
static void SP_worldspawn(void)
{
	const char *s;
	G_SpawnString("classname", "", &s);
	if (!s || Q_stricmp(s, "worldspawn"))
		G_Error("SP_worldspawn: The first entity isn't 'worldspawn'");
	SV_SetConfigstring(CS_GAME_VERSION, "cod");
	char buf[MAX_STRING_CHARS];
	snprintf(buf, sizeof buf, "%i", level.start_time);
	SV_SetConfigstring(CS_LEVEL_START_TIME, buf);
	G_SpawnString("ambienttrack", "", &s);
	if (*s) {
		snprintf(buf, sizeof buf, "n\\%s", s);
		SV_SetConfigstring(CS_MUSIC, buf);
	} else
		SV_SetConfigstring(CS_MUSIC, "");
	G_SpawnString("message", "", &s);
	SV_SetConfigstring(CS_MESSAGE, s);
	SV_SetConfigstring(CS_MOTD, g_motd.string);
	G_SpawnString("gravity", "800", &s);
	Cvar_Set("g_gravity", s);
	G_SpawnString("northyaw", "", &s);
	SV_SetConfigstring(CS_NORTHYAW, *s ? s : "0");
	G_SpawnString("spawnflags", "0", &s);
	gentity_t *world = &g_entities[ENTITYNUM_WORLD];
	world->unused_154 = atoi(s);
	world->s.number = ENTITYNUM_WORLD;
	world->spawnflags = world->unused_154;
	Scr_SetString(&world->classname, scr_const.worldspawn);
	world->inuse = 1;
}

// G_SpawnEntitiesFromString (in G_InitGame)
void G_SpawnEntitiesFromString(void)
{
	level.spawning = 1;
	level.num_spawn_vars = 0;
	if (!G_ParseSpawnVars())
		G_Error("SpawnEntities: no entities");
	SP_worldspawn();
	while (G_ParseSpawnVars())
		G_CallSpawn();
	level.spawning = 0;
}

// -- the scripts' view: Scr_GetObjectField / Scr_SetObjectField for class 0 (entities)

// GScr_AddFieldsForEntity 0x200371d0: the field numbers by table index, then the client's
void GScr_AddFieldsForEntity(void)
{
	for (int i = 0; fields[i].name; i++)
		if (fields[i].type != F_VECTOR_Y && fields[i].type != F_IGNORE)
			Scr_AddClassField((unsigned)g_entity_class_id, fields[i].name, (unsigned)i);
	GScr_AddFieldsForClient();
}

// Scr_GetEntity 0x200376e0: an entity parameter
gentity_t *Scr_GetEntity(unsigned index)
{
	unsigned classnum;
	int n = Scr_GetEntityNum(index, &classnum);
	if (classnum == 0 && (unsigned)n < MAX_GENTITIES)
		return &g_entities[n];
	Scr_ParamError(index, "not an entity");
}

void Scr_AddEntity(gentity_t *ent) { Scr_AddEntityNum(ent->s.number, 0); }

// the generic setter/getter of a typed field at `b` (0x20037300 / Scr_GetGenericField)
void Scr_SetGenericField(char *b, int type)
{
	float v[3];
	switch (type) {
	case F_INT:
		*(int *)b = Scr_GetInt(0);
		break;
	case F_FLOAT:
		*(float *)b = Scr_GetFloat(0);
		break;
	case F_STRING:
		Scr_SetString((uint16_t *)b, (uint16_t)Scr_GetConstString(0));
		break;
	case F_VECTOR:
		Scr_GetVector(0, v);
		memcpy(b, v, sizeof v);
		break;
	case F_ENTITY:
		*(gentity_t **)b = Scr_GetEntity(0);
		break;
	case F_VECTOR_Y:
		Scr_GetVector(0, v);
		*(float *)b = v[1];
		break;
	}
}

void Scr_GetGenericField(const char *b, int type)
{
	switch (type) {
	case F_INT:
		Scr_AddInt(*(const int *)b);
		break;
	case F_FLOAT:
		Scr_AddFloat(*(const float *)b);
		break;
	case F_LSTRING:
		Scr_AddString(b);
		break;
	case F_STRING:
		if (*(const uint16_t *)b)
			Scr_AddConstString(*(const uint16_t *)b);
		break;
	case F_VECTOR:
		Scr_AddVector((const float *)b);
		break;
	case F_ENTITY:
		if (*(gentity_t *const *)b)
			Scr_AddEntity(*(gentity_t *const *)b);
		break;
	case F_VECTOR_Y: {
		float v[3] = {0, *(const float *)b, 0};
		Scr_AddVector(v);
		break;
	}
	case F_OBJECT:
		if (*(const uint16_t *)b)
			Scr_AddObject(*(const uint16_t *)b);
		break;
	case F_MODEL:
		Scr_AddString(G_ModelName(*(const uint8_t *)b));
		break;
	}
}

// Scr_SetEntityField 0x20037270
void Scr_SetGameEntityField(int entnum, int offset)
{
	gentity_t *ent = &g_entities[entnum];
	if ((offset & 0xc000) == 0xc000) {
		if (!ent->client)
			GScr_FieldError("not a client");
		Scr_SetClientField(ent->client, offset & ~0xc000);
		return;
	}
	const field_t *f = &fields[offset];
	if (f->set)
		f->set(ent, offset);
	else
		Scr_SetGenericField((char *)ent + f->ofs, f->type);
}

// Scr_GetEntityField 0x200372b0..: client fields from the client, the rest by type
void Scr_GetGameEntityField(int entnum, int offset)
{
	gentity_t *ent = &g_entities[entnum];
	if ((offset & 0xc000) == 0xc000) {
		if (ent->client)
			Scr_GetClientField(ent->client, offset & ~0xc000);
		return;
	}
	Scr_GetGenericField((const char *)ent + fields[offset].ofs, fields[offset].type);
}

// Scr_FreeEntityConstStrings 0x20037630
void Scr_FreeEntityConstStrings(gentity_t *ent)
{
	for (const field_t *f = fields; f->name; f++)
		if (f->type == F_STRING)
			Scr_SetString((uint16_t *)((char *)ent + f->ofs), 0);
	for (int i = 0; i < MAX_ATTACHED; i++) {
		ent->attach_model_index[i] = 0;
		Scr_SetString(&ent->attach_tag_name[i], 0);
	}
}

// getent(value, key) 0x20037820: the one entity whose string field `key` is `value`
static int string_field_index(const char *key)
{
	int i = Scr_GetOffset((unsigned)g_entity_class_id, key);
	return i >= 0 && i < (int)(sizeof fields / sizeof *fields) - 1 && fields[i].type == F_STRING ? i : -1;
}

void Scr_GetEnt(void)
{
	uint16_t value = (uint16_t)Scr_GetConstString(0);
	int i = string_field_index(Scr_GetString(1));
	if (i < 0)
		return;
	gentity_t *found = NULL;
	for (int n = 0; n < level.num_entities; n++) {
		gentity_t *e = &g_entities[n];
		uint16_t s = *(uint16_t *)((char *)e + fields[i].ofs);
		if (!e->inuse || !s || s != value)
			continue;
		if (found)
			Scr_Error("getent used with more than one entity");
		found = e;
	}
	if (found)
		Scr_AddEntity(found);
}

// getentarray([value, key]) 0x200378d0: every entity, or those whose `key` is `value`
void Scr_GetEntArray(void)
{
	if (!Scr_GetNumParam()) {
		Scr_MakeArray();
		for (int n = 0; n < level.num_entities; n++)
			if (g_entities[n].inuse) {
				Scr_AddEntity(&g_entities[n]);
				Scr_AddArray();
			}
		return;
	}
	uint16_t value = (uint16_t)Scr_GetConstString(0);
	int i = string_field_index(Scr_GetString(1));
	if (i < 0)
		return;
	Scr_MakeArray();
	for (int n = 0; n < level.num_entities; n++) {
		gentity_t *e = &g_entities[n];
		uint16_t s = *(uint16_t *)((char *)e + fields[i].ofs);
		if (e->inuse && s && s == value) {
			Scr_AddEntity(e);
			Scr_AddArray();
		}
	}
}
