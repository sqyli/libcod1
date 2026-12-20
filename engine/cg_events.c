// libcod1 engine: what the cgame plays from snapshots: entity and playerstate events, sounds,
// effects, marks, tracers, recoil, damage feedback. Shared client state: cl_local.h.
#include "cl_local.h"

// ---- sounds: what the cgame plays (CG_EntityEvent 0x3001dc10, CG_EntityPreEvent 0x3001e820,
// CG_FireWeapon, CG_EntityEffects' loop sounds, the listener in CG_DrawActiveFrame). Aliases by
// name from the game set; entity events fire when a snapshot brings them (no interpolation here:
// the original's pre-events, a snapshot early, fire with them)

enum {
	EV_FOLIAGE_SOUND = 139, EV_WATER_TOUCH = 144, EV_WATER_LEAVE, EV_ITEM_PICKUP, EV_ITEM_PICKUP_QUIET, EV_AMMO_PICKUP,
	EV_NOAMMO, EV_EMPTYCLIP, EV_RELOAD, EV_RELOAD_FROM_EMPTY, EV_RELOAD_START, EV_RELOAD_END, EV_RAISE_WEAPON,
	EV_PUTAWAY_WEAPON, EV_WEAPON_ALT, EV_PULLBACK_WEAPON, EV_FIRE_WEAPON, EV_FIRE_WEAPONB, EV_FIRE_WEAPON_LASTSHOT,
	EV_RECHAMBER_WEAPON, EV_EJECT_BRASS, EV_MELEE_SWIPE, EV_FIRE_MELEE, EV_MELEE_HIT, EV_MELEE_MISS,
	EV_FIRE_WEAPON_MG42, EV_FIRE_QUADBARREL_1, EV_FIRE_QUADBARREL_2, EV_BULLET_TRACER, EV_SOUND_ALIAS,
	EV_BULLET_HIT_SMALL, EV_BULLET_HIT_LARGE, EV_BULLET_HIT_CLIENT_SMALL, EV_BULLET_HIT_CLIENT_LARGE, EV_GRENADE_BOUNCE,
	EV_GRENADE_EXPLODE, EV_ROCKET_EXPLODE, EV_ROCKET_EXPLODE_NOMARKS, EV_PLAY_FX = 191, EV_PLAY_FX_DIR, EV_PLAY_FX_ON_TAG,
	EV_EARTHQUAKE = 195, EV_DROPWEAPON = 196, EV_OBITUARY = 201
};

typedef struct { // what the events read of the entity
	int num, type, weapon, parm, surf, other, scale, time; // time: EV_EARTHQUAKE's duration
	float origin[3], base[3], angles2[2]; // now (lerpOrigin), pos.trBase; EV_EARTHQUAKE's scale, radius
} sound_ev_t;

// CG_PlaySoundAliasByName 0x30021bf0 (ponytail: no subtitles)
// CG_PlaySoundAlias 0x30021bf0: played; one that played with a subtitle shows it for its length,
// at least cg_subtitleMinTime seconds
void play_sound(const char *name, int ent, const float origin[3])
{
	if (!name || !*name)
		return;
	const snd_alias_t *a = S_PickAlias(name, SND_GAME);
	int ms = S_PlayAlias(a, ent, origin, 0);
	if (ms && a && a->subtitle && *a->subtitle) {
		float min = Cvar_Get("cg_subtitleMinTime", "3", CVAR_ARCHIVE)->value * 1000;
		int dur = ms < (int)lrint(min + 0x1p-30) ? (int)min : ms;
		Con_Subtitle(CL_RealTime(), a->subtitle, dur, Cvar_Get("cg_subtitleWidth", "80", CVAR_ARCHIVE)->integer);
	}
}

static void play_surface(const char *base, int surf, int ent, const float origin[3])
{
	char name[96];
	// fix: the aliases spell surface 22 "asphault" (the original looks up "asphalt": silent)
	snprintf(name, sizeof name, "%s_%s", base, surf == 22 ? "asphault" : SurfaceTypeToName(surf));
	play_sound(name, ent, origin);
}

// the weapon file's alias when it exists, else the cgame's fallback (CG_RegisterWeapon)
static const char *weapon_sound(const char *name, const char *fallback)
{
	return S_FindAlias(name, SND_GAME) ? name : fallback;
}

// ---- effects: what the cgame plays through the FX system (fx.c): configstring effects
// (CG_RegisterGraphics 0x30020da0), impacts by surface from fx/*.csv (0x3001a7e0), the weapons'
// (CG_RegisterWeapon 0x30034cf0), the events', muzzle flashes (CG_AddPlayerWeapon 0x30036cf0)

enum {
	IMPACT_SMALL_NORMAL, IMPACT_SMALL_REFLECT, IMPACT_LARGE_NORMAL, IMPACT_LARGE_REFLECT, IMPACT_GRENADE_BOUNCE,
	IMPACT_GRENADE_EXPLODE, IMPACT_ROCKET_EXPLODE, IMPACT_MOLOTOV_NORMAL, IMPACT_MOLOTOV_REFLECT, IMPACT_TYPES
};
enum { WFX_VIEW_FLASH, WFX_WORLD_FLASH, WFX_SHELL_EJECT, WFX_LAST_SHOT_EJECT, WFX_PROJ_EXPLOSION, WFX_PROJ_TRAIL, WFX_TYPES };

static struct {
	int names[64], impacts[IMPACT_TYPES][23], flesh_noblood, weapon[BG_MAX_WEAPONS][WFX_TYPES];
	uint8_t flash[MAX_GENTITIES]; // a shot to flash at the weapon's next draw (CG_FireWeapon's cent->bMuzzleFlash)
	int loop_time[MAX_GENTITIES]; // ET_LOOP_FX: the last play
} cgfx;


// ---- marks (decal primitives: CG_ImpactMark 0x30023560, CG_AddMarks 0x300238f0): the world's
// fragments under the mark, kept for their life (20 s by default) in 1024 slots (the oldest goes
// first), fading over the second half

#define MAX_MARKS 1024
static struct {
	const char *material; // NULL: free
	int time, life, lightmap, n;
	uint8_t rgba[4];
	poly_vert_t v[10];
} marks[MAX_MARKS];
static int next_mark;

static void impact_mark(const char *material, const float origin[3], const float dir[3], float rotation,
			const float rgba[4], float radius, int life)
{
	if (!Cvar_Get("cg_marks", "1", CVAR_ARCHIVE)->integer || radius <= 0)
		return;
	if (life < 0)
		life = 20000;
	float axis[3][3], p[3];
	memcpy(axis[0], dir, 12);
	float l = sqrtf(axis[0][0] * axis[0][0] + axis[0][1] * axis[0][1] + axis[0][2] * axis[0][2]);
	if (!l)
		return;
	for (int k = 0; k < 3; k++)
		axis[0][k] /= l;
	// axis[1] perpendicular, turned by rotation around the normal into axis[2]; axis[1] = axis[2] x axis[0]
	int m = fabsf(axis[0][0]) < fabsf(axis[0][1]) ? (fabsf(axis[0][0]) < fabsf(axis[0][2]) ? 0 : 2) : fabsf(axis[0][1]) < fabsf(axis[0][2]) ? 1 : 2;
	float t[3] = {m == 0, m == 1, m == 2}, d = t[0] * axis[0][0] + t[1] * axis[0][1] + t[2] * axis[0][2];
	for (int k = 0; k < 3; k++)
		p[k] = t[k] - d * axis[0][k];
	l = sqrtf(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]);
	float a = rotation * (float)M_PI / 180, c = cosf(a), s = sinf(a), x[3];
	for (int k = 0; k < 3; k++)
		p[k] /= l;
	x[0] = axis[0][1] * p[2] - axis[0][2] * p[1], x[1] = axis[0][2] * p[0] - axis[0][0] * p[2], x[2] = axis[0][0] * p[1] - axis[0][1] * p[0];
	for (int k = 0; k < 3; k++)
		axis[2][k] = p[k] * c + x[k] * s;
	axis[1][0] = axis[2][1] * axis[0][2] - axis[2][2] * axis[0][1];
	axis[1][1] = axis[2][2] * axis[0][0] - axis[2][0] * axis[0][2];
	axis[1][2] = axis[2][0] * axis[0][1] - axis[2][1] * axis[0][0];
	static poly_vert_t pts[1024];
	static mark_frag_t frags[384];
	int n = R_MarkFragments(origin, (const float(*)[3])axis, radius, pts, 1024, frags, 384);
	uint8_t col[4];
	for (int k = 0; k < 4; k++)
		col[k] = (uint8_t)(rgba[k] < 0 ? 0 : rgba[k] > 1 ? 255 : rgba[k] * 255);
	for (int f = 0; f < n; f++) {
		typeof(marks[0]) *mk = &marks[next_mark];
		next_mark = (next_mark + 1) % MAX_MARKS;
		mk->material = material, mk->time = cl.server_time, mk->life = life, mk->lightmap = frags[f].lightmap;
		mk->n = frags[f].count;
		memcpy(mk->rgba, col, 4);
		for (int i = 0; i < mk->n; i++) {
			poly_vert_t *v = &mk->v[i];
			*v = pts[frags[f].first + i];
			float dd[3] = {v->xyz[0] - origin[0], v->xyz[1] - origin[1], v->xyz[2] - origin[2]};
			v->st[0] = 0.5f + (dd[0] * axis[1][0] + dd[1] * axis[1][1] + dd[2] * axis[1][2]) * 0.5f / radius;
			v->st[1] = 0.5f + (dd[0] * axis[2][0] + dd[1] * axis[2][1] + dd[2] * axis[2][2]) * 0.5f / radius;
			memcpy(v->rgba, col, 4);
		}
	}
}

static void add_marks(int time)
{
	if (!Cvar_Get("cg_marks", "1", CVAR_ARCHIVE)->integer)
		return;
	for (int i = 0; i < MAX_MARKS; i++) {
		typeof(marks[0]) *mk = &marks[i];
		if (!mk->material)
			continue;
		int left = mk->time + mk->life - time;
		if (left < 0) {
			mk->material = NULL;
			continue;
		}
		if (left < mk->life * 0.5f) // fading (decals ask for alphaFade: the alpha only)
			for (int v = 0; v < mk->n; v++)
				mk->v[v].rgba[3] = (uint8_t)(left * 255 / (mk->life * 0.5f));
		R_AddPoly(mk->material, mk->n, mk->v, mk->lightmap, 0);
	}
}

static void byte_dir(int b, float out[3]) // ByteToDir 0x300399b0
{
	static const float zero[3];
	memcpy(out, b >= 0 && b < 162 ? bytedirs[b] : zero, 12);
}

static int cmp_name(const void *a, const void *b) { return Q_stricmp(*(char *const *)a, *(char *const *)b); }

// fx/*.csv in name order, later files overriding: "<impact type>,<surface>,<effect file>" (an empty
// file plays nothing); an impact type and surface no file names is reported
static void load_impacts(void)
{
	static const char *const types[IMPACT_TYPES] = {"bullet_small_normal", "bullet_small_reflect", "bullet_large_normal",
							"bullet_large_reflect", "grenade_bounce", "grenade_explode",
							"rocket_explode", "molotov_explode_normal", "molotov_explode_reflect"};
	static char names[IMPACT_TYPES][23][64];
	static uint8_t set[IMPACT_TYPES][23];
	memset(names, 0, sizeof names);
	memset(set, 0, sizeof set);
	int n;
	char **files = FS_ListFiles("fx", ".csv", &n);
	if (!n)
		Com_Printf("No CSV files in the fx directory to identify impact effects\n");
	qsort(files, n, sizeof *files, cmp_name);
	for (int f = 0; f < n; f++) {
		char *text;
		if (FS_ReadFile(files[f], (void **)&text) < 0)
			continue;
		for (char *line = text; line && *line;) {
			char *next = strchr(line, '\n'), field[3][64] = {{0}};
			if (next)
				*next++ = 0;
			const char *c = line;
			for (int i = 0; i < 3 && c; i++) { // comma separated, quotes dropped
				int len = 0;
				while (*c && *c != ',' && *c != '\r') {
					if (*c != '"' && len < 63)
						field[i][len++] = *c;
					c++;
				}
				c = *c == ',' ? c + 1 : NULL;
			}
			line = next;
			if (!field[0][0] || field[0][0] == '#')
				continue;
			int t = 0, sf = 0;
			while (t < IMPACT_TYPES && Q_stricmp(types[t], field[0]))
				t++;
			while (sf < 23 && Q_stricmp(SurfaceTypeToName(sf), field[1]))
				sf++;
			if (t == IMPACT_TYPES || sf == 23) {
				Com_Printf("%s: unknown impact type '%s' or surface '%s'\n", files[f], field[0], field[1]);
				continue;
			}
			SDL_strlcpy(names[t][sf], field[2], sizeof names[0][0]);
			set[t][sf] = 1;
		}
		FS_FreeFile(text);
	}
	FS_FreeFileList(files);
	for (int t = 0; t < IMPACT_TYPES; t++)
		for (int sf = 0; sf < 23; sf++) {
			if (!set[t][sf])
				Com_Printf("no entry for effect type '%s' on surface type '%s'\n", types[t], SurfaceTypeToName(sf));
			cgfx.impacts[t][sf] = FX_Register(names[t][sf]);
		}
}

void register_effects(void)
{
	FX_Init();
	FX_SetMarkHandler(impact_mark);
	memset(marks, 0, sizeof marks);
	memset(&cgfx, 0, sizeof cgfx);
	for (int i = 1; i < 64 && CL_ConfigString(CS_EFFECT_NAMES + i)[0]; i++)
		cgfx.names[i] = FX_Register(CL_ConfigString(CS_EFFECT_NAMES + i));
	load_impacts();
	cgfx.flesh_noblood = FX_Register("fx/impacts/flesh_hit_noblood.efx");
	for (int w = 1; w <= bg_num_weapons; w++) {
		const weapon_info_t *wi = &bg_weapons[w];
		const char *names[WFX_TYPES] = {wi->view_flash_effect, wi->world_flash_effect, wi->shell_eject_effect,
						wi->last_shot_eject_effect, wi->proj_explosion_effect, wi->proj_trail_effect};
		for (int k = 0; k < WFX_TYPES; k++)
			cgfx.weapon[w][k] = names[k][0] ? FX_Register(names[k]) : 0;
	}
}

// the shooter is the one whose view it is (playing or following)
static int is_view(int ent)
{
	return cl.predicted_valid && cl.predicted.pm_flags & (PMF_PLAYING | PMF_FOLLOW) && ent == cl.predicted.client_num;
}

// CG_EjectBrass 0x30038a30: the (last shot) shell eject effect on tag_brass, the view weapon's
// for the one whose view it is
static void eject_brass(const sound_ev_t *ev, int event)
{
	if (!Cvar_Get("cg_brass", "1", CVAR_ARCHIVE)->integer || ev->type > 11 || ev->weapon <= 0 || ev->weapon > bg_num_weapons)
		return;
	const int *w = cgfx.weapon[ev->weapon];
	int id = w[WFX_LAST_SHOT_EJECT] && event == EV_FIRE_WEAPON_LASTSHOT ? w[WFX_LAST_SHOT_EJECT] : w[WFX_SHELL_EJECT];
	if (id)
		FX_PlayBolted(id, &(fx_bolt_t){.ent = ev->num, .first_person = is_view(ev->num), .tag = "tag_brass"});
}

// CG_BulletHitEvent 0x30039640: the surface's normal and reflected impact effects (flesh without
// blood: its own); the sound plays with them
static void bullet_impact(const sound_ev_t *ev, int event)
{
	int large = event == EV_BULLET_HIT_LARGE, s = ev->surf > 0 && ev->surf < 23 ? ev->surf : 0;
	int normal = cgfx.impacts[large ? IMPACT_LARGE_NORMAL : IMPACT_SMALL_NORMAL][s],
	    reflect = cgfx.impacts[large ? IMPACT_LARGE_REFLECT : IMPACT_SMALL_REFLECT][s];
	if (!Cvar_Get("cg_blood", "1", CVAR_ARCHIVE)->integer && s == 7)
		normal = cgfx.flesh_noblood, reflect = 0;
	float n[3], r[3];
	byte_dir(ev->parm, n);
	byte_dir(ev->scale, r);
	if (normal)
		FX_PlayDir(normal, ev->origin, n);
	if (reflect)
		FX_PlayDir(reflect, ev->origin, r);
}

// ---- tracers: a moving streak (a local entity, 0x30038f30) or, on flesh, one frame of one (CG_Tracer)

static struct {
	float base[3], delta[3];
	int time, end; // trTime, endTime
} tracers[64]; // ponytail: 64 at once, a new one replaces the oldest (the original's local entities: 512)
static int num_tracers, last_tracer, effects_frametime;
static float view_org[3], view_axis[3][3]; // the last frame's camera (CL_EffectsFrame)

// a camera-facing quad from start to end, cg_tracerwidth each side (0x300390c0, Q3's CG_Tracer)
static void draw_tracer(const float start[3], const float end[3], const float axis[3][3])
{
	float d[3] = {end[0] - start[0], end[1] - start[1], end[2] - start[2]}, right[3];
	float l0 = d[0] * axis[1][0] + d[1] * axis[1][1] + d[2] * axis[1][2], l1 = d[0] * axis[2][0] + d[1] * axis[2][1] + d[2] * axis[2][2];
	for (int k = 0; k < 3; k++)
		right[k] = axis[1][k] * l1 - axis[2][k] * l0;
	float len = sqrtf(right[0] * right[0] + right[1] * right[1] + right[2] * right[2]);
	if (len == 0)
		return;
	float w = Cvar_Get("cg_tracerwidth", "0.8", CVAR_CHEAT)->value / len;
	poly_vert_t v[4] = {{.st = {1, 1}}, {.st = {1, 0}}, {.st = {0, 0}}, {.st = {0, 1}}};
	for (int k = 0; k < 3; k++) {
		v[0].xyz[k] = end[k] + right[k] * w, v[1].xyz[k] = end[k] - right[k] * w;
		v[2].xyz[k] = start[k] - right[k] * w, v[3].xyz[k] = start[k] + right[k] * w;
	}
	for (int i = 0; i < 4; i++)
		memset(v[i].rgba, 255, 4);
	R_AddPoly("gfx/misc/tracer", 4, v, -1, 0);
}

// the bullet passed close: "whizby" where it came nearest the eye (0x30038dc0): at least 64 units
// along it from the muzzle and 64 short of the hit, within 140 units
static void whizby(const float start[3], const float end[3])
{
	float d[3] = {end[0] - start[0], end[1] - start[1], end[2] - start[2]}, eye[3], c[3];
	float len = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
	if (len == 0)
		return;
	memcpy(eye, view_org, sizeof eye);
	for (int k = 0; k < 3; k++)
		d[k] /= len;
	float along = (eye[0] - start[0]) * d[0] + (eye[1] - start[1]) * d[1] + (eye[2] - start[2]) * d[2];
	if (along < 64 || along + 64 > len)
		return;
	for (int k = 0; k < 3; k++)
		c[k] = start[k] + d[k] * along;
	if (sqrtf((c[0] - eye[0]) * (c[0] - eye[0]) + (c[1] - eye[1]) * (c[1] - eye[1]) + (c[2] - eye[2]) * (c[2] - eye[2])) > 140)
		return;
	for (int k = 0; k < 3; k++)
		c[k] -= d[k] * 16;
	play_sound("whizby", ENTITYNUM_WORLD, c);
}

// a bullet hit's tracer (0x30039590) from the shooter's (otherEntityNum) tag_flash, by
// cg_tracerchance unless it is the view's own shot; no muzzle (not posed): nothing. ponytail: the
// tag is last frame's pose of a drawn entity, the original poses an undrawn one on demand
// (CG_CalcMuzzlePoint 0x30039440): a shooter out of view makes no tracer
static void bullet_tracer(const sound_ev_t *ev)
{
	float chance = Cvar_Get("cg_tracerchance", "0.4", CVAR_CHEAT)->value, start[3];
	if (chance <= 0 || is_view(ev->other) || !R_EntityTag(ev->other, 0, "tag_flash", start, NULL))
		return;
	if ((rand() & 0x7fff) < chance * 32768) {
		float d[3] = {ev->origin[0] - start[0], ev->origin[1] - start[1], ev->origin[2] - start[2]};
		float dist = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]), length = Cvar_Get("cg_tracerlength", "160", CVAR_CHEAT)->value;
		if (dist > 0)
			for (int k = 0; k < 3; k++)
				d[k] /= dist;
		if (ev->surf == 7) { // flesh: one frame of it, somewhere along the way (0x30039340)
			if (dist >= 100) {
				float b = (rand() & 0x7fff) * (1 / 32768.0f) * (dist - 60) + 50, e = b + length > dist ? dist : b + length, p[3], q[3];
				for (int k = 0; k < 3; k++)
					p[k] = start[k] + d[k] * b, q[k] = start[k] + d[k] * e;
				draw_tracer(p, q, (const float(*)[3])view_axis);
			}
			whizby(start, ev->origin);
			return;
		}
		// flying from the muzzle at cg_tracerSpeed; its head reaches the hit at the end
		float speed = Cvar_Get("cg_tracerSpeed", "4500", CVAR_CHEAT)->value, tail[3];
		for (int k = 0; k < 3; k++)
			tail[k] = ev->origin[k] - d[k] * length - start[k];
		float travel = sqrtf(tail[0] * tail[0] + tail[1] * tail[1] + tail[2] * tail[2]);
		int jitter = effects_frametime ? rand() % effects_frametime / 2 : 0, i = num_tracers < 64 ? num_tracers++ : last_tracer;
		last_tracer = (i + 1) % 64;
		tracers[i].time = cl.server_time - jitter;
		tracers[i].end = tracers[i].time - (int)(travel * -1000 / speed);
		for (int k = 0; k < 3; k++)
			tracers[i].base[k] = start[k], tracers[i].delta[k] = d[k] * speed;
	}
	whizby(start, ev->origin);
}

// the flying tracers (the local entity's draw 0x3001ffe0): from where it is now cg_tracerlength ahead
static void add_tracers(int time, const float axis[3][3])
{
	float length = Cvar_Get("cg_tracerlength", "160", CVAR_CHEAT)->value;
	for (int i = 0; i < num_tracers;) {
		if (time >= tracers[i].end) {
			tracers[i] = tracers[--num_tracers];
			last_tracer = num_tracers;
			continue;
		}
		float p[3], q[3], t = (time - tracers[i].time) * 0.001f, *v = tracers[i].delta;
		float n = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
		for (int k = 0; k < 3; k++)
			p[k] = tracers[i].base[k] + v[k] * t, q[k] = p[k] + (n ? v[k] / n : 0) * length;
		draw_tracer(p, q, axis);
		i++;
	}
}

// the impact type's effect for the surface, toward eventParm's direction; explosions also the weapon's
static void surface_effect(const sound_ev_t *ev, int type, int weapon_fx)
{
	float d[3];
	byte_dir(ev->parm, d);
	int id = cgfx.impacts[type][ev->surf > 0 && ev->surf < 23 ? ev->surf : 0];
	if (id)
		FX_PlayDir(id, ev->origin, d);
	if (weapon_fx && ev->weapon > 0 && ev->weapon <= bg_num_weapons && cgfx.weapon[ev->weapon][WFX_PROJ_EXPLOSION])
		FX_PlayDir(cgfx.weapon[ev->weapon][WFX_PROJ_EXPLOSION], ev->origin, d);
}

// EV_PLAY_FX (CG_PlayFx 0x3001db20: up, or toward the "scale" byte), EV_PLAY_FX_ON_TAG (0x3001db80)
static void play_fx(const sound_ev_t *ev, int event)
{
	if (event == EV_PLAY_FX_ON_TAG) {
		const char *cs = CL_ConfigString(CS_EFFECT_TAGS + ev->parm);
		if (strlen(cs) < 3)
			return;
		int id = (cs[0] - '0') * 10 + cs[1] - '0';
		fx_bolt_t b = {.ent = ev->num};
		SDL_strlcpy(b.tag, cs + 2, sizeof b.tag);
		if (id > 0 && id < 64)
			FX_PlayBolted(cgfx.names[id], &b);
		return;
	}
	if (ev->parm <= 0 || ev->parm >= 64) {
		Com_DPrintf("ERROR: CG_PlayFx called with invalid effect id %i\n", ev->parm);
		return;
	}
	if (event == EV_PLAY_FX_DIR) {
		float d[3];
		byte_dir(ev->scale, d);
		FX_PlayDir(cgfx.names[ev->parm], ev->origin, d);
	} else
		FX_Play(cgfx.names[ev->parm], ev->origin, NULL);
}

void fxinfo_f(void) { Com_Printf("fx: %d live, %d spawned\n", FX_Active(), FX_Spawned()); }

// once a frame before the view is drawn: muzzle flashes of last frame's shots (CG_AddPlayerWeapon:
// the view weapon's for the one whose view it is), looping effect entities (CG_LoopFx 0x3001cf20),
// then every effect moves and is added to the scene
// an entity's dynamic lights: its constantLight (CG_EntityEffects 0x3001af20: red, green, blue
// bytes from the bottom, intensity / 4 in the top one) and a missile's (CG_Missile 0x3001b3f0: its weapon's
// projectileDLight when it has a model)
static void entity_lights(const entity_wire_t *e, int num)
{
	static int f_light = -1, f_type, f_flags, f_weapon;
	if (f_light < 0)
		f_light = efield("constantLight"), f_type = efield("eType"), f_flags = efield("eFlags"), f_weapon = efield("weapon");
	unsigned cl = (unsigned)e->f[f_light];
	int w = e->f[f_weapon];
	const weapon_info_t *wd = w > 0 && w <= bg_num_weapons ? &bg_weapons[w] : NULL;
	int missile = e->f[f_type] == ET_MISSILE && !(e->f[f_flags] & EF_NODRAW) && wd && wd->projectile_dlight != 0 &&
		      wd->projectile_model[0];
	if (!cl && !missile)
		return;
	float o[3];
	entity_lerp(e, num, "pos", o);
	if (cl)
		R_AddLight(o, (float)((cl >> 24) << 2), (cl & 0xff) / 255.0f, (cl >> 8 & 0xff) / 255.0f, (cl >> 16 & 0xff) / 255.0f);
	if (missile)
		R_AddLight(o, wd->projectile_dlight, wd->projectile_color[0], wd->projectile_color[1], wd->projectile_color[2]);
}

void CL_EffectsFrame(const float origin[3], const float angles[3])
{
	static int f_type = -1, f_scale, f_a2[2], f_o2[3], f_weapon_num, f_flags;
	if (f_type < 0) {
		f_type = efield("eType"), f_scale = efield("scale"), f_a2[0] = efield("angles2[0]"), f_a2[1] = efield("angles2[1]");
		f_flags = efield("eFlags");
		f_weapon_num = efield("weapon");
		for (int k = 0; k < 3; k++) {
			char n[32];
			snprintf(n, sizeof n, "origin2[%d]", k);
			f_o2[k] = efield(n);
		}
	}
	if (!cl.cg_snap)
		return;
	int time = cl.server_time;
	for (int i = 0; i < MAX_GENTITIES; i++) {
		if (cgfx.flash[i]) {
			cgfx.flash[i] = 0;
			int w = cl.cg_snap->ent_present[i] ? cl.cg_snap->ents[i].f[f_weapon_num] : 0, view = is_view(i);
			int flags = cl.cg_snap->ent_present[i] ? cl.cg_snap->ents[i].f[f_flags] : 0;
			if (view && cl.predicted_valid)
				w = cl.predicted.weapon, flags = cl.predicted.eflags;
			// a gunner's weapon isn't drawn (the gun flashes itself: fire_weapon)
			if (!(flags & EF_MOUNTED) && w > 0 && w <= bg_num_weapons && cgfx.weapon[w][view ? WFX_VIEW_FLASH : WFX_WORLD_FLASH])
				FX_PlayBolted(cgfx.weapon[w][view ? WFX_VIEW_FLASH : WFX_WORLD_FLASH],
					      &(fx_bolt_t){.ent = i, .first_person = view, .tag = "tag_flash"});
		}
		if (!cl.cg_snap->ent_present[i])
			continue;
		const entity_wire_t *e = &cl.cg_snap->ents[i];
		entity_lights(e, i);
		if (e->f[f_type] != ET_LOOP_FX)
			continue;
		int period = (int)efloat(e, f_a2[1]);
		if (cgfx.loop_time[i] < time) {
			if (time - cgfx.loop_time[i] < period)
				continue;
			do
				cgfx.loop_time[i] += period;
			while (period < time - cgfx.loop_time[i]);
		} else
			cgfx.loop_time[i] = time;
		float o[3], cull = efloat(e, f_a2[0]), dir[3] = {efloat(e, f_o2[0]), efloat(e, f_o2[1]), efloat(e, f_o2[2])};
		evaluate_trajectory(e, "pos", time, o);
		float d[3] = {o[0] - origin[0], o[1] - origin[1], o[2] - origin[2]};
		if (cull != 0 && d[0] * d[0] + d[1] * d[1] + d[2] * d[2] > cull * cull)
			continue;
		int id = e->f[f_scale];
		if (id <= 0 || id >= 64)
			continue;
		if (dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2] != 0)
			FX_PlayDir(cgfx.names[id], o, dir);
		else
			FX_Play(cgfx.names[id], o, NULL);
	}
	float axis[3][3];
	R_AnglesToAxis(angles, axis);
	static int last_time;
	memcpy(view_org, origin, sizeof view_org);
	memcpy(view_axis, axis, sizeof view_axis);
	effects_frametime = time - last_time > 0 ? time - last_time : 0;
	last_time = time;
	add_marks(time); // decals first: under the effects that sort with them (smoke)
	add_tracers(time, (const float(*)[3])axis);
	FX_Frame(time, origin, (const float(*)[3])axis);
}

// ---- recoil (CG_ViewKick*, cg_player.c): the engine adds the kick to the usercmd's angles
static view_kick_t kick;
gun_aim_t gun_aim;

const float *view_kick_frame(void)
{
	int msec = cl.server_time - kick.time;
	kick.time = cl.server_time;
	if (!cl.snap || !(cl.snap->ps.f[PS_PM_FLAGS] & PMF_PLAYING)) { // cleared unless playing
		memset(kick.avel, 0, sizeof kick.avel), memset(kick.angles, 0, sizeof kick.angles);
		CG_GunAimClear(&gun_aim);
		return kick.angles;
	}
	const playerstate_t *ps = &cl.predicted;
	CG_ViewKickFrame(&kick, msec < 0 ? 0 : msec > 200 ? 200 : msec,
			 ps->weapon > 0 && ps->weapon <= bg_num_weapons ? &bg_weapons[ps->weapon] : NULL, ps->weapon_pos_frac);
	return kick.angles;
}

// CG_FireWeapon 0x30038b70: the fire (last shot) sound at the muzzle: the view weapon's tag_flash
// for the player whose view it is (playing or followed), else the entity's; without one, where
// the entity is. Ours from the last frame's pose (the original's DObj is the last drawn too).
// A mounted gun (ET_TURRET) flashes at once on its barrel's tag (0x30036c90: the world flash;
// quad barrels fire two barrels an event)
static void fire_weapon(const sound_ev_t *ev, int event, int barrel)
{
	if (ev->weapon <= 0 || ev->weapon > bg_num_weapons)
		return;
	const weapon_info_t *w = &bg_weapons[ev->weapon];
	const char *snd = event == EV_FIRE_WEAPON_LASTSHOT && S_FindAlias(w->last_shot_sound, SND_GAME) ? w->last_shot_sound
												    : w->fire_sound;
	float at[3];
	int view = cl.predicted_valid && cl.predicted.pm_flags & (PMF_PLAYING | PMF_FOLLOW) && ev->num == cl.predicted.client_num;
	if (view) {
		CG_ViewKickFire(&kick, w, cl.predicted.weapon_pos_frac);
		CG_GunKickFire(&gun_aim, &kick, w, cl.predicted.weapon_pos_frac);
	}
	if (!R_TagFlash(ev->num, view, at))
		memcpy(at, ev->origin, sizeof at);
	play_sound(snd, ev->num, at);
	if (ev->type == ET_TURRET) {
		static const char *const tags[4] = {"tag_flash", "tag_flash_11", "tag_flash_2", "tag_flash_22"};
		fx_bolt_t bolt = {.ent = ev->num};
		SDL_strlcpy(bolt.tag, tags[barrel], sizeof bolt.tag);
		if (cgfx.weapon[ev->weapon][WFX_WORLD_FLASH])
			FX_PlayBolted(cgfx.weapon[ev->weapon][WFX_WORLD_FLASH], &bolt);
	} else if (ev->num >= 0 && ev->num < MAX_GENTITIES)
		cgfx.flash[ev->num] = 1;
	if (!w->bolt_action)
		eject_brass(ev, event);
}

static void fire_events(const sound_ev_t *ev, int event) // the quad barrels: two shots (0x3001e820)
{
	if (event == EV_FIRE_QUADBARREL_1 || event == EV_FIRE_QUADBARREL_2) {
		int b = event == EV_FIRE_QUADBARREL_1 ? 0 : 2;
		fire_weapon(ev, event, b);
		fire_weapon(ev, event, b + 1);
	} else
		fire_weapon(ev, event, 0);
}

static void entity_event(const sound_ev_t *ev, int event, int predicted)
{
	const weapon_info_t *w = ev->weapon > 0 && ev->weapon <= bg_num_weapons ? &bg_weapons[ev->weapon] : &bg_weapons[0];
	int n = ev->num, steps = Cvar_Get("cg_footsteps", "1", CVAR_CHEAT)->integer;
	const float *at = ev->base; // CG_PlayEntitySoundAliasByName: the entity's pos.trBase
	if (event >= 1 && event < 70) { // run, walk, prone steps: the surface's, and the gear
		static const char *const kind[3] = {"step_run", "step_walk", "step_prone"};
		if (steps)
			play_surface(kind[(event - 1) / 23], (event - 1) % 23, n, at);
		play_sound(event < 24 ? "gear_rattle_run" : "gear_rattle_walk", n, at);
	} else if (event >= 70 && event < 93) { // jump
		play_surface("step_run", event - 70, n, at);
		play_sound("gear_rattle_run", n, at);
	} else if (event >= 93 && event < 139) { // landing, landing hurt
		play_surface("land", (event - 93) % 23, n, at);
		if (event >= 116)
			play_sound("land_damage", n, at);
		if (predicted) // the eye's dip: our own landings only
			CG_Landing(CL_ServerTime(), ev->parm, event >= 116);
	} else if (event == 143 && predicted && !Cvar_Get("cg_nopredict", "0", 0)->integer) // EV_STEP
		CG_Step(CL_ServerTime(), ev->parm);
	switch (event) {
	case EV_FOLIAGE_SOUND: play_sound("movement_foliage", n, at); break;
	case EV_WATER_TOUCH: play_sound("player_water_in", n, at); break;
	case EV_WATER_LEAVE: play_sound("player_water_out", n, at); break;
	case EV_ITEM_PICKUP: case EV_AMMO_PICKUP: // the item's sound (0x30036080), weapons' from CG_RegisterWeapon
		// CG_ItemPickup: a weapon picked up with nothing selected becomes the selection
		if (event == EV_ITEM_PICKUP && cl.snap && n == cl.client_num && cl.snap->ps.f[PS_PM_FLAGS] & PMF_PLAYING &&
		    !cl.weapon_select && ev->parm >= 1 && ev->parm <= bg_num_weapons)
			cl.weapon_select = ev->parm;
		if (ev->parm >= 1 && ev->parm <= bg_num_weapons) {
			const weapon_info_t *iw = &bg_weapons[ev->parm];
			play_sound(event == EV_ITEM_PICKUP ? weapon_sound(iw->pickup_sound, "weap_pickup")
							   : weapon_sound(iw->ammo_pickup_sound, "weap_ammo_pickup"), n, at);
		} else if (ev->parm >= FIRST_FIXED_ITEM && ev->parm < FIRST_FIXED_ITEM + 5) // pickup = ammo sound
			play_sound(fixed_item_sounds[ev->parm - FIRST_FIXED_ITEM], n, at);
		break;
	case EV_NOAMMO:
		if (!w->clip_only)
			play_sound("player_out_of_ammo", n, at);
		if (predicted && cl.snap && cl.snap->ps.f[PS_PM_FLAGS] & PMF_PLAYING)
			out_of_ammo(ev->weapon);
		break;
	case EV_DROPWEAPON: case EV_PUTAWAY_WEAPON:
		play_sound(weapon_sound(w->putaway_sound, "weap_putaway"), n, at);
		if (event == EV_DROPWEAPON && predicted && cl.snap && cl.snap->ps.f[PS_PM_FLAGS] & PMF_PLAYING)
			out_of_ammo(ev->weapon);
		break;
	case EV_RELOAD: play_sound(S_FindAlias(w->reload_sound, SND_GAME) ? w->reload_sound : w->reload_empty_sound, n, at); break;
	case EV_RELOAD_FROM_EMPTY:
		play_sound(S_FindAlias(w->reload_empty_sound, SND_GAME) ? w->reload_empty_sound : w->reload_sound, n, at);
		break;
	case EV_RELOAD_START: play_sound(w->reload_start_sound, n, at); break;
	case EV_RELOAD_END: play_sound(w->reload_end_sound, n, at); break;
	case EV_RAISE_WEAPON: play_sound(weapon_sound(w->raise_sound, "weap_raise"), n, at); break;
	case EV_WEAPON_ALT: play_sound(w->alt_switch_sound, n, at); break;
	case EV_PULLBACK_WEAPON: play_sound(w->pullback_sound, n, at); break;
	case EV_FIRE_WEAPON: case EV_FIRE_WEAPONB: case EV_FIRE_WEAPON_LASTSHOT: case EV_FIRE_WEAPON_MG42:
	case EV_FIRE_QUADBARREL_1: case EV_FIRE_QUADBARREL_2: // others' come as pre-events
		if (predicted)
			fire_events(ev, event);
		break;
	case EV_RECHAMBER_WEAPON:
		if (predicted)
			play_sound(w->rechamber_sound, n, at);
		break;
	case EV_EJECT_BRASS:
		if (predicted)
			eject_brass(ev, event);
		break;
	case EV_PLAY_FX: case EV_PLAY_FX_DIR: case EV_PLAY_FX_ON_TAG: play_fx(ev, event); break;
	case EV_MELEE_SWIPE: play_sound(w->rifle_bullet ? "melee_swing_large" : "melee_swing_small", n, at); break;
	case EV_MELEE_HIT: {
		float o[3] = {0, 0, 0};
		CL_EntityOrigin(ev->other, o);
		play_sound("melee_hit", ev->other, o);
		break;
	}
	case EV_SOUND_ALIAS: play_sound(CL_ConfigString(CS_SOUNDALIASES + ev->parm), n, at); break;
	case EV_GRENADE_BOUNCE:
		play_surface("grenade_bounce", ev->surf, ENTITYNUM_WORLD, ev->origin);
		surface_effect(ev, IMPACT_GRENADE_BOUNCE, 0);
		break;
	case EV_GRENADE_EXPLODE: case EV_ROCKET_EXPLODE: case EV_ROCKET_EXPLODE_NOMARKS:
		play_surface(event == EV_GRENADE_EXPLODE ? "grenade_explode" : "rocket_explode", ev->surf, ENTITYNUM_WORLD, ev->origin);
		surface_effect(ev, event == EV_GRENADE_EXPLODE ? IMPACT_GRENADE_EXPLODE : IMPACT_ROCKET_EXPLODE, 1);
		play_sound(w->proj_explosion_sound, ENTITYNUM_WORLD, ev->origin);
		break;
	}
}

static void pre_event(const sound_ev_t *ev, int event)
{
	switch (event) {
	case EV_BULLET_HIT_SMALL: case EV_BULLET_HIT_CLIENT_SMALL: // CG_BulletHitEvent / CG_BulletHitClientEvent
		play_surface("bullet_small", ev->surf, ENTITYNUM_WORLD, ev->origin);
		if (event == EV_BULLET_HIT_SMALL) // hits on players play no effect
			bullet_impact(ev, event);
		bullet_tracer(ev);
		break;
	case EV_BULLET_HIT_LARGE: case EV_BULLET_HIT_CLIENT_LARGE:
		play_surface("bullet_large", ev->surf, ENTITYNUM_WORLD, ev->origin);
		if (event == EV_BULLET_HIT_LARGE)
			bullet_impact(ev, event);
		bullet_tracer(ev);
		break;
	case EV_FIRE_WEAPON: case EV_FIRE_WEAPONB: case EV_FIRE_WEAPON_LASTSHOT: case EV_FIRE_WEAPON_MG42:
	case EV_FIRE_QUADBARREL_1: case EV_FIRE_QUADBARREL_2:
		if (event == EV_FIRE_WEAPON_MG42) // a small quake at the gunner
			CG_Earthquake(0.05f, 100, 100, ev->origin, cl.server_time);
		fire_events(ev, event);
		break;
	case EV_EARTHQUAKE: CG_Earthquake(ev->angles2[0], ev->time, ev->angles2[1], ev->origin, cl.server_time); break;
	case EV_RECHAMBER_WEAPON:
		if (ev->weapon > 0 && ev->weapon <= bg_num_weapons)
			play_sound(bg_weapons[ev->weapon].rechamber_sound, ev->num, ev->base);
		break;
	case EV_EJECT_BRASS: eject_brass(ev, event); break;
	}
}

// a snapshot's events (CG_CheckEvents 0x3001ea10, at the transition to it) or pre-events
// (CG_CheckPreEvents 0x3001eb10, as it becomes the next: shots, hits, tracers, brass a snapshot
// early), each with its own last sequence (centity +0x1e8 / +0x1ec): event entities (eType
// ET_EVENTS + event) fire once when they appear; others their events[] since the last
// eventSequence seen (at most 4). An entity that appears starts from its sequence (CG_ResetEntity
// 0x3002f840), but general entities, missiles and posed corpses from 0
void entity_events(const snapshot_t *s, const snapshot_t *prev, int pre)
{
	static int f_type = -1, f_other, f_attacker, f_parm, f_seq, f_events[4], f_parms[4], f_weapon, f_surf, f_flags, f_base[3],
		   f_scale, f_time, f_angles2[2];
	static int last_seq[2][MAX_GENTITIES];
	int *prev_seq = last_seq[pre];
	if (f_type < 0) {
		f_type = efield("eType"), f_other = efield("otherEntityNum"), f_attacker = efield("attackerEntityNum");
		f_parm = efield("eventParm"), f_seq = efield("eventSequence"), f_weapon = efield("weapon");
		f_surf = efield("surfType"), f_flags = efield("eFlags"), f_scale = efield("scale");
		f_time = efield("time"), f_angles2[0] = efield("angles2[0]"), f_angles2[1] = efield("angles2[1]");
		for (int k = 0; k < 4; k++) {
			char n[32];
			snprintf(n, sizeof n, "events[%d]", k);
			f_events[k] = efield(n);
			snprintf(n, sizeof n, "eventParms[%d]", k);
			f_parms[k] = efield(n);
			snprintf(n, sizeof n, "pos.trBase[%d]", k);
			if (k < 3)
				f_base[k] = efield(n);
		}
	}
	for (int i = 0; i < MAX_GENTITIES; i++) {
		const entity_wire_t *e = &s->ents[i];
		if (!s->ent_present[i])
			continue;
		int type = e->f[f_type], seq = e->f[f_seq],
		    appeared = !(prev && prev->ent_present[i]) || (prev->ents[i].f[f_flags] ^ e->f[f_flags]) & EF_TELEPORT_BIT;
		sound_ev_t ev = {.num = i, .type = type, .weapon = e->f[f_weapon], .parm = e->f[f_parm], .surf = e->f[f_surf],
				 .other = e->f[f_other], .scale = e->f[f_scale], .time = e->f[f_time],
				 .angles2 = {efloat(e, f_angles2[0]), efloat(e, f_angles2[1])}};
		evaluate_trajectory(e, "pos", s->server_time, ev.origin);
		for (int k = 0; k < 3; k++)
			ev.base[k] = efloat(e, f_base[k]);
		if (type > ET_EVENTS) {
			if (!appeared)
				continue;
			if (pre)
				pre_event(&ev, type - ET_EVENTS);
			else if (type - ET_EVENTS == EV_OBITUARY)
				CG_Obituary(cl.realtime, e->f[f_other], e->f[f_attacker], e->f[f_parm]);
			else
				entity_event(&ev, type - ET_EVENTS, 0);
			continue;
		}
		if (appeared)
			prev_seq[i] = type == ET_GENERAL || type == ET_MISSILE || (type == ET_PLAYER_CORPSE && e->f[f_flags] & EF_CORPSE_POSE) ? 0 : seq;
		if (!seq) {
			prev_seq[i] = 0;
			continue;
		}
		if (seq < prev_seq[i]) // 8 bits on the wire
			prev_seq[i] -= 256;
		if (seq - prev_seq[i] > 4)
			prev_seq[i] = seq - 4;
		for (int k = prev_seq[i]; k < seq; k++) {
			ev.parm = e->f[f_parms[k & 3]];
			if (pre)
				pre_event(&ev, e->f[f_events[k & 3]]);
			else
				entity_event(&ev, e->f[f_events[k & 3]], 0);
		}
		prev_seq[i] = seq;
	}
}

// our own events, as prediction makes them (CG_CheckPlayerstateEvents): each sequence number once
void playerstate_events(void)
{
	static int fired, client = -1;
	const playerstate_t *ps = &cl.predicted;
	if (!cl.predicted_valid)
		return;
	if (ps->client_num != client || ps->event_sequence < fired) // someone else followed, a restart
		client = ps->client_num, fired = ps->event_sequence;
	sound_ev_t ev = {.num = ps->client_num, .type = ET_PLAYER, .weapon = ps->weapon, .other = ENTITYNUM_NONE};
	memcpy(ev.origin, ps->origin, sizeof ev.origin);
	memcpy(ev.base, ps->origin, sizeof ev.base);
	for (int k = fired > ps->event_sequence - 4 ? fired : ps->event_sequence - 4; k < ps->event_sequence; k++) {
		ev.parm = ps->event_parms[k & 3];
		entity_event(&ev, ps->events[k & 3], 1);
	}
	fired = ps->event_sequence;
}

// where an entity is now, for its sounds (the cgame's callback 13): our own at the prediction
int sound_entity(int ent, float origin[3], float axis[3][3])
{
	float angles[3] = {0, 0, 0};
	if (ent == cl.client_num && cl.predicted_valid) {
		memcpy(origin, cl.predicted.origin, 12);
		angles[1] = cl.predicted.viewangles[1];
	} else if (!cl.cg_snap || ent < 0 || ent >= ENTITYNUM_WORLD || !cl.cg_snap->ent_present[ent])
		return 0;
	else {
		entity_lerp(&cl.cg_snap->ents[ent], ent, "pos", origin);
		entity_lerp(&cl.cg_snap->ents[ent], ent, "apos", angles);
	}
	R_AnglesToAxis(angles, axis);
	return 1;
}

// CG_StartAmbient: configstring 3 "n\<alias>\t\<start time>": faded in over what is left of it
void start_ambient(void)
{
	const char *cs = CL_ConfigString(CS_AMBIENT);
	char alias[64];
	SDL_strlcpy(alias, Info_ValueForKey(cs, "n"), sizeof alias);
	int t = atoi(Info_ValueForKey(cs, "t")) - cl.server_time;
	S_PlayAmbient(S_PickAlias(alias, SND_GAME), t < 0 || !cl.snap ? 0 : t);
}

// once a frame in a game (CG_DrawActiveFrame): the listener at the view, our events, the entities'
// loop sounds (CG_EntityEffects), then loops nobody played stop
void CL_SoundFrame(const float origin[3], const float angles[3])
{
	static int f_loop = -1, f_solid, f_index, f_type, f_weapon, f_flags, f_blend_a, f_blend_b, f_blend;
	if (f_loop < 0)
		f_loop = efield("loopSound"), f_solid = efield("solid"), f_index = efield("index"), f_type = efield("eType"),
		f_weapon = efield("weapon"), f_flags = efield("eFlags"), f_blend_a = efield("eventParm"),
		f_blend_b = efield("scale"), f_blend = efield("leanf");
	if (!cl.cg_snap)
		return;
	float axis[3][3];
	R_AnglesToAxis(angles, axis);
	S_SetListener(cl.predicted_valid ? cl.predicted.client_num : cl.client_num, origin, axis);
	playerstate_events();
	static uint8_t trail_started[MAX_GENTITIES]; // centity +0x1f0 (CG_ResetEntity clears it)
	for (int i = 0; i < MAX_GENTITIES; i++) {
		const entity_wire_t *e = &cl.cg_snap->ents[i];
		if (!cl.cg_snap->ent_present[i] || e->f[f_type] != ET_MISSILE)
			trail_started[i] = 0;
		if (!cl.cg_snap->ent_present[i])
			continue;
		float o[3];
		entity_lerp(e, i, "pos", o);
		// CG_SoundBlend 0x3001ce40 (ET_SOUND_BLEND): two aliases (configstrings 524 + eventParm and
		// + scale) looped as one, blended by leanf between the snapshots around the time
		// ponytail: the engine's check that the two aliases can blend (0x44d800) not done
		if (e->f[f_type] == ET_SOUND_BLEND && e->f[f_blend_a] && e->f[f_blend_b]) {
			const snapshot_t *p, *n;
			snapshots_around(cl.server_time, &p, &n);
			float blend = efloat(e, f_blend);
			if (p && n && p->ent_present[i] && n->ent_present[i] && n->server_time > p->server_time) {
				float a = efloat(&p->ents[i], f_blend), f = (float)(cl.server_time - p->server_time) / (n->server_time - p->server_time);
				blend = (efloat(&n->ents[i], f_blend) - a) * f + a;
			}
			const snd_alias_t *sa = S_PickAlias(CL_ConfigString(CS_SOUNDALIASES + e->f[f_blend_a]), SND_GAME);
			const snd_alias_t *sb = S_PickAlias(CL_ConfigString(CS_SOUNDALIASES + e->f[f_blend_b]), SND_GAME);
			if (sa && sb)
				S_PlayBlended(sa, sb, blend, i, o);
		}
		int w = e->f[f_weapon];
		if (e->f[f_type] == ET_MISSILE && !(e->f[f_flags] & EF_NODRAW) && w > 0 && w <= bg_num_weapons) { // CG_Missile
			play_sound(bg_weapons[w].projectile_sound, i, o);
			// its projTrailEffect, once, on the projectile model's tag_origin (followed from there).
			// The original marks it started even without the bone; ours waits for the tag, recorded
			// from the frame after it is first asked for
			float to[3];
			if (!trail_started[i] && cgfx.weapon[w][WFX_PROJ_TRAIL] && R_EntityTag(i, 0, "tag_origin", to, NULL)) {
				FX_PlayBolted(cgfx.weapon[w][WFX_PROJ_TRAIL], &(fx_bolt_t){.ent = i, .tag = "tag_origin"});
				trail_started[i] = 1;
			}
		}
		if (!e->f[f_loop])
			continue;
		if ((e->f[f_solid] & 0xffffff) == SOLID_BMODEL && e->f[f_index] > 0 && e->f[f_index] < CM_NumInlineModels()) {
			float mins[3], maxs[3]; // the inline model's middle
			CM_ModelBounds(e->f[f_index], mins, maxs);
			for (int k = 0; k < 3; k++)
				o[k] += (mins[k] + maxs[k]) * 0.5f;
		}
		play_sound(CL_ConfigString(CS_SOUNDALIASES + e->f[f_loop]), i, o);
	}
	S_UpdateLoopingSounds();
}

// a new hit (CG_TransitionPlayerState 0x30028d00): damage feedback; none across a client change (a respawn)
void damage_events(const snapshot_t *s, const snapshot_t *prev)
{
	playerstate_t a, b;
	if (!prev)
		return;
	Snap_ToPlayerState(&prev->ps, &a);
	Snap_ToPlayerState(&s->ps, &b);
	if (b.damage_event != a.damage_event && b.damage_count && a.client_num == b.client_num)
		CG_DamageFeedback(b.damage_yaw, b.damage_pitch, b.damage_count, s->server_time, CL_ServerTime());
}

