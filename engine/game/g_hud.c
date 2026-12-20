// libcod1 engine: script HUD elements (g_hud_mp.c, 0x20021440..0x20022a00): a pool of 1024, each for
// everyone, a team or one client; each frame every client's playerstate gets the first 31 of its
// archived and current ones (HudElem_UpdateClient 0x20022760). Script class "hudelem" (classnum 1).
#include "g_local.h"
#include "server.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

#define MAX_G_HUDELEMS 1024
#define HUDELEM_ALL_CLIENTS 0x3ff

typedef struct {
	hudelem_t elem;
	int client_num; // HUDELEM_ALL_CLIENTS: everyone's
	int team;	// 0: any team
	int archived;	// archived elements go to the killcam's copy (hud_archival)
} game_hudelem_t;
_Static_assert(sizeof(game_hudelem_t) == 0x7c, "game_hudelem_t");

enum { HE_TYPE_FREE, HE_TYPE_TEXT, HE_TYPE_VALUE, HE_TYPE_MATERIAL, HE_TYPE_TIMER_DOWN, HE_TYPE_TIMER_UP,
       HE_TYPE_TENTHS_TIMER_DOWN, HE_TYPE_TENTHS_TIMER_UP, HE_TYPE_CLOCK_DOWN, HE_TYPE_CLOCK_UP };

static game_hudelem_t g_hudelems[MAX_G_HUDELEMS];
int g_hudelem_class_id;

static int elem_num(const game_hudelem_t *h) { return (int)(h - g_hudelems); }

// HudElem_SetDefaults 0x20021440 (the "reset" method too). The move fields (from_x, from_y,
// move_start_time, move_time) stay as they were, in a freed slot too (docs/quirks.md).
static void HudElem_SetDefaults(game_hudelem_t *h)
{
	hudelem_t *e = &h->elem;
	e->type = HE_TYPE_TEXT;
	e->x = e->y = 0;
	e->font_scale = 1.0f;
	e->font = e->align_x = e->align_y = 0;
	memset(e->color, 0xff, 4);
	memset(e->from_color, 0, 4);
	e->fade_start_time = e->fade_time = e->label = 0;
	e->sort = 0;
	h->archived = 1;
	e->width = e->height = e->material = e->from_width = e->from_height = e->scale_start_time = e->scale_time = 0;
	e->time = e->duration = 0;
	e->value = 0;
	e->text = 0;
}

// HudElem_Alloc 0x200214a0: the first free slot
static game_hudelem_t *HudElem_Alloc(int client_num, int team)
{
	for (int i = 0; i < MAX_G_HUDELEMS; i++) {
		game_hudelem_t *h = &g_hudelems[i];
		if (h->elem.type)
			continue;
		HudElem_SetDefaults(h);
		h->client_num = client_num;
		h->team = team;
		return h;
	}
	return NULL;
}

// the table's F_LSTRING fields freed (none in 1.1's table: 0x20021c70 loops over nothing)
static void HudElem_Free(game_hudelem_t *h)
{
	Scr_FreeEntityNum(elem_num(h), 1);
	h->elem.type = HE_TYPE_FREE;
}

// HudElem_ClientDisconnect 0x20021580: the client's own elements
void HudElem_ClientDisconnect(gentity_t *ent)
{
	for (int i = 0; i < MAX_G_HUDELEMS; i++)
		if (g_hudelems[i].elem.type && g_hudelems[i].client_num == ent->s.number)
			HudElem_Free(&g_hudelems[i]);
}

// HudElem_DestroyAll 0x20021610
void HudElem_DestroyAll(void)
{
	for (int i = 0; i < MAX_G_HUDELEMS; i++)
		if (g_hudelems[i].elem.type)
			HudElem_Free(&g_hudelems[i]);
	memset(g_hudelems, 0, sizeof g_hudelems);
}

// -- fields (table 0x200558d0)

static int to_byte(float v) // clamped to 0..1, *255 as float, + 2^-30, fistp
{
	if (v > 1.0f)
		v = 1.0f;
	else if (v < 0.0f)
		v = 0.0f;
	return G_RoundBias(v * 255.0f, 0x1p-30);
}

typedef struct {
	const char *name;
	int ofs, type; // F_INT 0, F_FLOAT 1 (Scr_SetGenericField's)
	void (*set)(game_hudelem_t *h, int field);
	void (*get)(game_hudelem_t *h, int field);
} hud_field_t;

static const char *const font_names[] = {"default", "bigfixed", "smallfixed"};
static const char *const alignx_names[] = {"left", "center", "right"};
static const char *const aligny_names[] = {"top", "middle", "bottom"};

// HudElem_SetEnumString 0x200216a0: the value must be one of the names
static void set_enum(game_hudelem_t *h, const char *field, int *to, const char *const *names, int count)
{
	const char *s = Scr_GetString(0);
	for (int i = 0; i < count; i++)
		if (names[i] && !Q_stricmp(s, names[i])) {
			*to = i;
			return;
		}
	char msg[2048];
	int n = snprintf(msg, sizeof msg, "\"%s\" is not a valid value for hudelem field \"%s\"\nShould be one of:", s, field);
	for (int i = 0; i < count && n < (int)sizeof msg; i++)
		n += snprintf(msg + n, sizeof msg - (size_t)n, " %s", names[i]);
	(void)h;
	Scr_Error("%s", msg);
}

static void set_font(game_hudelem_t *h, int f) { (void)f, set_enum(h, "font", &h->elem.font, font_names, 3); }
static void set_alignx(game_hudelem_t *h, int f) { (void)f, set_enum(h, "alignx", &h->elem.align_x, alignx_names, 3); }
static void set_aligny(game_hudelem_t *h, int f) { (void)f, set_enum(h, "aligny", &h->elem.align_y, aligny_names, 3); }
static void get_font(game_hudelem_t *h, int f) { (void)f, Scr_AddString(font_names[h->elem.font]); }
static void get_alignx(game_hudelem_t *h, int f) { (void)f, Scr_AddString(alignx_names[h->elem.align_x]); }
static void get_aligny(game_hudelem_t *h, int f) { (void)f, Scr_AddString(aligny_names[h->elem.align_y]); }

// 0x20021820 / 0x20021970: the rgb bytes as a 0..1 vector
static void set_color(game_hudelem_t *h, int f)
{
	(void)f;
	float v[3];
	Scr_GetVector(0, v);
	for (int i = 0; i < 3; i++)
		h->elem.color[i] = (uint8_t)to_byte(v[i]);
}

static void get_color(game_hudelem_t *h, int f)
{
	(void)f;
	float v[3];
	for (int i = 0; i < 3; i++)
		v[i] = (float)h->elem.color[i] * (1.0f / 255);
	Scr_AddVector(v);
}

// 0x200219d0 / 0x20021a50
static void set_alpha(game_hudelem_t *h, int f) { (void)f, h->elem.color[3] = (uint8_t)to_byte(Scr_GetFloat(0)); }
static void get_alpha(game_hudelem_t *h, int f) { (void)f, Scr_AddFloat((float)h->elem.color[3] * (1.0f / 255)); }

// 0x20021a80
static void set_fontscale(game_hudelem_t *h, int f)
{
	(void)f;
	float s = Scr_GetFloat(0);
	if (s <= 0)
		Scr_Error("font scale was %s; should be > 0", Q_MsvcFloat(s, 6, 1));
	h->elem.font_scale = s;
}

static void set_label(game_hudelem_t *h, int f) { (void)f, h->elem.label = G_LocalizedStringIndex(Scr_GetIString(0)); }
static void set_archived(game_hudelem_t *h, int f) { (void)f, h->archived = Scr_GetBool(0); }

#define HOFS(x) (int)offsetof(game_hudelem_t, x)
static const hud_field_t hud_fields[] = {
	{"x", HOFS(elem.x), 0, NULL, NULL},
	{"y", HOFS(elem.y), 0, NULL, NULL},
	{"fontscale", HOFS(elem.font_scale), 1, set_fontscale, NULL},
	{"font", HOFS(elem.font), 0, set_font, get_font},
	{"alignx", HOFS(elem.align_x), 0, set_alignx, get_alignx},
	{"aligny", HOFS(elem.align_y), 0, set_aligny, get_aligny},
	{"color", HOFS(elem.color), 0, set_color, get_color},
	{"alpha", HOFS(elem.color), 0, set_alpha, get_alpha},
	{"label", HOFS(elem.label), 0, set_label, NULL},
	{"sort", HOFS(elem.sort), 1, NULL, NULL},
	{"archived", HOFS(archived), 0, set_archived, NULL},
};
#define NUM_HUD_FIELDS (int)(sizeof hud_fields / sizeof *hud_fields)

// GScr_AddFieldsForHudElems
void GScr_AddFieldsForHudElems(void)
{
	for (int i = 0; i < NUM_HUD_FIELDS; i++)
		Scr_AddClassField((unsigned)g_hudelem_class_id, hud_fields[i].name, (unsigned)i);
}

void Scr_SetHudElemField(int num, int offset)
{
	game_hudelem_t *h = &g_hudelems[num];
	const hud_field_t *f = &hud_fields[offset];
	if (f->set)
		f->set(h, offset);
	else
		Scr_SetGenericField((char *)h + f->ofs, f->type);
}

void Scr_GetHudElemField(int num, int offset)
{
	game_hudelem_t *h = &g_hudelems[num];
	const hud_field_t *f = &hud_fields[offset];
	if (f->get)
		f->get(h, offset);
	else
		Scr_GetGenericField((const char *)h + f->ofs, f->type);
}

// -- constructors

static void add_new(game_hudelem_t *h)
{
	if (!h)
		Scr_Error("out of hudelems");
	Scr_AddEntityNum(elem_num(h), 1);
}

// newhudelem() 0x20021cb0
void GScr_NewHudElem(void) { add_new(HudElem_Alloc(HUDELEM_ALL_CLIENTS, 0)); }

// newclienthudelem(player) 0x20021d00
void GScr_NewClientHudElem(void)
{
	gentity_t *ent = Scr_GetEntity(0);
	if (!ent->client)
		Scr_ParamError(0, "not a client");
	add_new(HudElem_Alloc(ent->s.number, 0));
}

// newteamhudelem(team) 0x20021db0
void GScr_NewTeamHudElem(void)
{
	unsigned t = Scr_GetConstString(0);
	int team;
	if (t == scr_const.allies)
		team = TEAM_ALLIES;
	else if (t == scr_const.axis)
		team = TEAM_AXIS;
	else if (t == scr_const.spectator)
		team = TEAM_SPECTATOR;
	else {
		char msg[256];
		snprintf(msg, sizeof msg, "team \"%s\" should be \"allies\", \"axis\", or \"spectator\"", Scr_GetString(0));
		Scr_ParamError(0, msg);
	}
	add_new(HudElem_Alloc(HUDELEM_ALL_CLIENTS, team));
}

// -- methods (table 0x200559c0)

static game_hudelem_t *elem_of(int entref) { return &g_hudelems[entref & 0xffff]; }

// each content setter clears the other kinds' fields (width..text, time..)
static void clear_content(hudelem_t *e)
{
	e->width = e->height = e->material = e->from_width = e->from_height = e->scale_start_time = e->scale_time = 0;
	e->time = e->duration = 0;
	e->value = 0;
	e->text = 0;
}

static void HECmd_SetText(int entref) // 0x20021ee0
{
	hudelem_t *e = &elem_of(entref)->elem;
	const char *s = Scr_GetIString(0);
	clear_content(e);
	e->type = HE_TYPE_TEXT;
	e->text = G_LocalizedStringIndex(s);
}

static void HECmd_SetShader(int entref) // 0x20021f60
{
	hudelem_t *e = &elem_of(entref)->elem;
	int n = Scr_GetNumParam();
	if (n != 1 && n != 3)
		Scr_Error("USAGE: <hudelem> setShader(\"shadername\"[, optional_width, optional_height]);");
	int material = G_ShaderIndex(Scr_GetString(0));
	int w = 0, h = 0;
	if (n != 1) {
		char msg[64];
		w = Scr_GetInt(1);
		if (w < 0) {
			snprintf(msg, sizeof msg, "width %i < 0", w);
			Scr_ParamError(1, msg);
		}
		h = Scr_GetInt(2);
		if (h < 0) {
			snprintf(msg, sizeof msg, "height %i < 0", h);
			Scr_ParamError(2, msg);
		}
	}
	clear_content(e);
	e->width = w;
	e->height = h;
	e->type = HE_TYPE_MATERIAL;
	e->material = material;
}

static int time_ms(unsigned param) { return G_RoundBias(Scr_GetFloat(param) * 1000.0f, 0x1.fffffffp-2); }

// 0x20022040: a count from now; only setTimerUp may start at 0
static void set_timer(int entref, int type, const char *name)
{
	hudelem_t *e = &elem_of(entref)->elem;
	if (Scr_GetNumParam() != 1)
		Scr_Error("USAGE: <hudelem> %s(time_in_seconds);\n", name);
	int t = time_ms(0);
	if (t <= 0 && type != HE_TYPE_TIMER_UP) {
		char msg[64];
		snprintf(msg, sizeof msg, "time %s should be > 0", Q_MsvcFloat((float)t * 0.001f, 6, 1));
		Scr_ParamError(0, msg);
	}
	clear_content(e);
	e->type = type;
	e->time = level.time + t;
}

// 0x20022120: a clock face (a material) counting over `duration`
static void set_clock(int entref, int type, const char *name)
{
	hudelem_t *e = &elem_of(entref)->elem;
	int n = Scr_GetNumParam();
	if (n != 3 && n != 5)
		Scr_Error("USAGE: <hudelem> %s(time_in_seconds, total_clock_time_in_seconds, shadername[, width, height]);\n", name);
	char msg[64];
	int t = time_ms(0);
	if (t <= 0 && type != HE_TYPE_CLOCK_UP) {
		snprintf(msg, sizeof msg, "time %s should be > 0", Q_MsvcFloat((float)t * 0.001f, 6, 1));
		Scr_ParamError(0, msg);
	}
	int duration = time_ms(1);
	if (duration <= 0) {
		snprintf(msg, sizeof msg, "duration %s should be > 0", Q_MsvcFloat((float)duration * 0.001f, 6, 1));
		Scr_ParamError(1, msg);
	}
	int material = G_ShaderIndex(Scr_GetString(2));
	int w = 0, h = 0;
	if (n != 3) {
		w = Scr_GetInt(3);
		if (w < 0) {
			snprintf(msg, sizeof msg, "width %i < 0", w);
			Scr_ParamError(3, msg);
		}
		h = Scr_GetInt(4);
		if (h < 0) {
			snprintf(msg, sizeof msg, "height %i < 0", h);
			Scr_ParamError(4, msg);
		}
	}
	e->type = type;
	e->time = level.time + t;
	e->height = h;
	e->from_width = e->from_height = e->scale_start_time = e->scale_time = 0;
	e->value = 0;
	e->text = 0;
	e->width = w;
	e->duration = duration;
	e->material = material;
}

static void HECmd_SetTimer(int r) { set_timer(r, HE_TYPE_TIMER_DOWN, "setTimer"); }
static void HECmd_SetTimerUp(int r) { set_timer(r, HE_TYPE_TIMER_UP, "setTimerUp"); }
static void HECmd_SetTenthsTimer(int r) { set_timer(r, HE_TYPE_TENTHS_TIMER_DOWN, "setTenthsTimer"); }
static void HECmd_SetTenthsTimerUp(int r) { set_timer(r, HE_TYPE_TENTHS_TIMER_UP, "setTenthsTimerUp"); }
static void HECmd_SetClock(int r) { set_clock(r, HE_TYPE_CLOCK_DOWN, "setClock"); }
static void HECmd_SetClockUp(int r) { set_clock(r, HE_TYPE_CLOCK_UP, "setClockUp"); }

static void HECmd_SetValue(int entref) // 0x200223a0
{
	hudelem_t *e = &elem_of(entref)->elem;
	float v = Scr_GetFloat(0);
	clear_content(e);
	e->value = v;
	e->type = HE_TYPE_VALUE;
}

// the ...OverTime methods: 0 < seconds <= 60 (else an error), the start state taken from now
static int over_time(const char *what)
{
	float t = Scr_GetFloat(0);
	if (t <= 0 || t > 60) {
		char msg[64];
		snprintf(msg, sizeof msg, t <= 0 ? "%s time %s <= 0" : "%s time %s > 60", what, Q_MsvcFloat(t, 6, 1));
		Scr_ParamError(0, msg);
	}
	return G_RoundBias(t * 1000.0f, 0x1p-30);
}

static void HECmd_FadeOverTime(int entref) // 0x20022410
{
	hudelem_t *e = &elem_of(entref)->elem;
	int ms = over_time("fade");
	e->fade_start_time = level.time;
	e->fade_time = ms;
	memcpy(e->from_color, e->color, 4);
}

static void HECmd_ScaleOverTime(int entref) // 0x200224d0
{
	hudelem_t *e = &elem_of(entref)->elem;
	if (Scr_GetNumParam() != 3)
		Scr_Error("hudelem scaleOverTime(time_in_seconds, new_width, new_height)");
	int ms = over_time("scale");
	int w = Scr_GetInt(1), h = Scr_GetInt(2);
	e->scale_start_time = level.time;
	e->scale_time = ms;
	e->from_width = e->width;
	e->width = w;
	e->from_height = e->height;
	e->height = h;
}

static void HECmd_MoveOverTime(int entref) // 0x200225c0
{
	hudelem_t *e = &elem_of(entref)->elem;
	int ms = over_time("move");
	e->move_start_time = level.time;
	e->move_time = ms;
	e->from_x = e->x;
	e->from_y = e->y;
}

static void HECmd_Reset(int entref) { HudElem_SetDefaults(elem_of(entref)); } // 0x20022680
static void HECmd_Destroy(int entref) { HudElem_Free(elem_of(entref)); }      // 0x200226a0

static const scr_method_def_t hudelem_methods[] = {
	{"settext", HECmd_SetText}, {"setshader", HECmd_SetShader}, {"settimer", HECmd_SetTimer},
	{"settimerup", HECmd_SetTimerUp}, {"settenthstimer", HECmd_SetTenthsTimer},
	{"settenthstimerup", HECmd_SetTenthsTimerUp}, {"setclock", HECmd_SetClock}, {"setclockup", HECmd_SetClockUp},
	{"setvalue", HECmd_SetValue}, {"fadeovertime", HECmd_FadeOverTime}, {"scaleovertime", HECmd_ScaleOverTime},
	{"moveovertime", HECmd_MoveOverTime}, {"reset", HECmd_Reset}, {"destroy", HECmd_Destroy},
};

// HudElem_GetMethod 0x200226f0
const scr_method_def_t *HudElem_GetMethod(const char **name)
{
	return Scr_FindMethodIn(hudelem_methods, sizeof hudelem_methods / sizeof *hudelem_methods, name);
}

// -- to the clients

// HudElem_UpdateClient 0x20022760: the client's (and its team's, and everyone's) elements in pool
// order, the first 31 of each kind; `which` 1: archived, 2: current
void HudElem_UpdateClient(gclient_t *client, int client_num, int which)
{
	g_playerstate_t *ps = &client->ps;
	if (which & 1)
		memset(ps->hud_archival, 0, sizeof ps->hud_archival);
	if (which & 2)
		memset(ps->hud_current, 0, sizeof ps->hud_current);
	int n_arch = 0, n_cur = 0;
	for (int i = 0; i < MAX_G_HUDELEMS; i++) {
		const game_hudelem_t *h = &g_hudelems[i];
		if (!h->elem.type || (h->team && h->team != client->sess.cs.team) ||
		    (h->client_num != HUDELEM_ALL_CLIENTS && h->client_num != client_num))
			continue;
		if (h->archived) {
			if ((which & 1) && ++n_arch <= MAX_HUDELEMS)
				ps->hud_archival[n_arch - 1] = h->elem;
		} else if ((which & 2) && ++n_cur <= MAX_HUDELEMS)
			ps->hud_current[n_cur - 1] = h->elem;
	}
}

// G_UpdateHudElemsToClients 0x20026860: both kinds, every client in use
void G_UpdateHudElemsToClients(void)
{
	for (int i = 0; i < level.maxclients; i++)
		if (g_entities[i].inuse)
			HudElem_UpdateClient(g_entities[i].client, g_entities[i].s.number, 3);
}
