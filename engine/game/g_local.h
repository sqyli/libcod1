// libcod1 engine: our MP game module (game_mp_x86.dll 1.1: G_*, GScr_*, gametypes run as stock GSC).
// Behaviour of the Windows DLL (0x20000000; Ghidra sets mp11 + re/export/extra), names from the
// 1.1d Linux game.mp.i386.so. The engine reads the start
// of each entity (entityState_t, entityShared_t: sv_gentity_t) and of each client (the playerstate,
// 0x20d0 bytes) at the original's offsets; the rest is ours.
#pragma once
#include "common.h"
#include "bg.h"
#include "cm.h"
#include "msg.h"
#include "q_math.h"
#include "scr_local.h"
#include "g_public.h"
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define MAX_CLIENTS 64
#define BODY_QUEUE_SIZE 8 // entity numbers 64..71: player clones (corpses)
#undef ENTITYNUM_NONE
#define ENTITYNUM_NONE (MAX_GENTITIES - 1)
#define MAX_SPAWN_VARS 64
#define MAX_SPAWN_VARS_CHARS 2048
#define MAX_OBJECTIVES 16
#define MAX_HUDELEMS 31
#define MAX_ATTACHED 6 // models per entity / per client
#define MAX_NOTIFY_WATCHES 256
#define EVENT_VALID_MSEC 300

// configstrings (the game's; the client's in cl_local.h)
#define CS_SERVERINFO 0
#define CS_SYSTEMINFO 1
#define CS_GAME_VERSION 2
#define CS_MUSIC 3
#define CS_MESSAGE 4
#define CS_MOTD 14 // ?
#define CS_WEAPONFILES 7
#define CS_ITEMS 8
#define CS_NORTHYAW 11
#define CS_FOGVARS 12
#define CS_LEVEL_START_TIME 13
#define CS_VOTE_TIME 15
#define CS_SCORES_AXIS 5
#define CS_SCORES_ALLIES 6
#define CS_SCORES 20 // "winner" etc.
#define CS_STATUS_ICONS 21
#define CS_SCRIPT_MENUS 1180
#define CS_HINTSTRINGS 1212
#define CS_HEADICONS 28
#define CS_TAGS 108
#define CS_MODELS 268
#define CS_SOUNDALIASES 524
#define CS_EFFECT_NAMES 780
#define CS_EFFECT_TAGS 844
#define CS_SHELLSHOCKS 1100
#define CS_LOCALIZED 1244
#define CS_SHADERS 1500

// entity types and flags
enum {
	ET_GENERAL, ET_PLAYER, ET_PLAYER_CORPSE, ET_ITEM, ET_MISSILE, ET_MOVER, ET_PORTAL, ET_INVISIBLE, ET_SCRIPTMOVER, ET_SOUND_BLEND, ET_LOOP_FX,
	ET_TURRET = 11, ET_EVENTS = 12
};
#define EF_DEAD 0x1
#define EF_NONSOLID_BMODEL 0x2
#define EF_TELEPORT_BIT 0x8
#define EF_CAPSULE 0x10 // also pmove's EF_UPDATE_BOUNDS on players
#define EF_CROUCHING 0x20
#define EF_PRONE 0x40
#define EF_NODRAW 0x100
#define EF_AIMDOWNSIGHT 0x200
#define EF_FIRING 0x400
#define EF_CORPSE_POSE 0x800 // a corpse keeping its death pose
#define EF_TURRET_STANCES 0xc000 // on a mounted gun (prone / duck)
#define EF_PING 0x80000 // pinged (pingplayer): on its team's compass
#define EF_FRIEND_PING 0x100000 // the compass friend shown is pinged

// gentity_t.flags
#define FL_GODMODE 0x1
#define FL_NOTARGET 0x4
#define FL_TEAMSLAVE 0x4 // movers (G_FindTeams); FL_NOTARGET shares the bit on players
#define FL_NO_KNOCKBACK 0x8
#define FL_NOCLIENT 0x1000
#define FL_SUPPORTS_LINKTO 0x2000
#define FL_NO_XANIM_UPDATE 0x4000 // G_XAnimUpdateEnt skips it
#define FL_GRENADE_TOUCH_DAMAGE 0x8000 // damage triggers
#define FL_NO_GRENADE_BOUNCE 0x10000

#define SVF_NOCLIENT 0x1
#define SVF_BROADCAST 0x8
#define SVF_OBJECTIVE 0x10 // an objective follows it (sent to everyone)
#define SVF_CAPSULE 0x200

// contents
#define CONTENTS_TRIGGER 0x40000000
#define CONTENTS_BODY 0x2000000
#define CONTENTS_CORPSE 0x4000000
#define CONTENTS_ITEM 0x200000 // ? check when items come
#define MASK_SHOT 0x2802831


// entity events (the client's cg_events.c list; pmove's in bg_pmove.c)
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

// means of death (0x2006a510's names)
enum {
	MOD_UNKNOWN, MOD_PISTOL_BULLET, MOD_RIFLE_BULLET, MOD_GRENADE, MOD_GRENADE_SPLASH, MOD_PROJECTILE,
	MOD_PROJECTILE_SPLASH, MOD_MELEE, MOD_HEAD_SHOT, MOD_MORTAR, MOD_MORTAR_SPLASH, MOD_KICKED, MOD_GRABBER,
	MOD_DYNAMITE, MOD_DYNAMITE_SPLASH, MOD_AIRSTRIKE, MOD_WATER, MOD_SLIME, MOD_LAVA, MOD_CRUSH, MOD_TELEFRAG,
	MOD_FALLING, MOD_SUICIDE, MOD_TRIGGER_HURT, MOD_EXPLOSIVE, MOD_NUM
};


// entityState_t (0xf0 bytes; offsets as entity_fields in netfields.h)
typedef struct {
	int number, etype, eflags;
	trajectory_t pos, apos;
	int time, time2;
	float origin2[3], angles2[3];
	int other_entity_num, attacker_entity_num, ground_entity_num;
	int constant_light, loop_sound, surf_type, index, client_num, head_icon, head_icon_team, solid;
	int event_parm, event_sequence, events[4], event_parms[4];
	int weapon, legs_anim, torso_anim;
	float leanf;
	int scale, dmg_flags, anim_movetype;
	float torso_height, torso_pitch, waist_pitch;
} entity_state_t;
_Static_assert(sizeof(entity_state_t) == 0xf0, "entityState_t");

// entityShared_t (0xf0..0x154)
typedef struct {
	int linked, svflags, single_client, bmodel;
	float mins[3], maxs[3];
	int contents;
	float absmin[3], absmax[3];
	float current_origin[3], current_angles[3];
	int owner_num, event_time;
} entity_shared_t;
_Static_assert(sizeof(entity_shared_t) == 0x64, "entityShared_t");

typedef struct gentity_s gentity_t;
typedef struct gclient_s gclient_t;
typedef struct gitem_s gitem_t;

enum { OBJST_EMPTY, OBJST_ACTIVE, OBJST_INVISIBLE, OBJST_DONE, OBJST_CURRENT };
typedef struct {
	int state;
	float origin[3];
	int ent_num, team_num, icon;
} objective_t;

// a HUD element as the client gets it (0x70 bytes; objective_fields[6..] offsets)
typedef struct {
	int type;
	int x, y;
	float font_scale;
	int font, align_x, align_y;
	uint8_t color[4], from_color[4];
	int fade_start_time, fade_time, label, width, height, material, from_width, from_height;
	int scale_start_time, scale_time, from_x, from_y, move_start_time, move_time, time, duration;
	float value;
	int text;
	float sort;
} hudelem_t;
_Static_assert(sizeof(hudelem_t) == 0x70, "hudelem_t");

// the game's playerState_t: bg.h's part (what pmove uses), then the objectives and HUD
typedef struct {
	playerstate_t ps;
	objective_t objectives[MAX_OBJECTIVES];
	hudelem_t hud_current[MAX_HUDELEMS], hud_archival[MAX_HUDELEMS];
	int ping, delta_time;
} g_playerstate_t;
_Static_assert(sizeof(g_playerstate_t) == 0x20d0, "playerState_t");
_Static_assert(offsetof(g_playerstate_t, hud_current) == 0x5a8, "ps.hud");
_Static_assert(offsetof(g_playerstate_t, hud_archival) == 0x1338, "ps.hud archival");

enum { TEAM_FREE, TEAM_AXIS, TEAM_ALLIES, TEAM_SPECTATOR, TEAM_NUM_TEAMS };
enum { SESS_STATE_PLAYING, SESS_STATE_DEAD, SESS_STATE_SPECTATOR, SESS_STATE_INTERMISSION };
enum { CON_DISCONNECTED, CON_CONNECTING, CON_CONNECTED };

// clientState_t: what snapshots carry of each client (client_fields in netfields.h)
typedef struct {
	int client_num, team, model_index;
	int attach_model_index[MAX_ATTACHED], attach_tag_index[MAX_ATTACHED];
	char name[32];
} g_clientstate_t;
_Static_assert(sizeof(g_clientstate_t) == 0x5c, "clientState_t");

// clientSession_t: what survives ClientSpawn (0x2001a050 keeps these 0x104 bytes)
typedef struct {
	int session_state, force_spectator_client, status_icon, archive_time, score, deaths;
	uint16_t pers; // the script's pers object
	int connected;
	usercmd_t cmd, oldcmd;
	int local_client, predict_item_pickup, pmove_fixed;
	char netname[32];
	int handicap, max_health, enter_time;
	int unused_88, vote_count, unused_90, complaints, complaint_client, complaint_end_time, viewmodel, unused_a4;
	g_clientstate_t cs;
} client_session_t;

struct gclient_s { // offsets as the DLL's (0x22c4 bytes)
	g_playerstate_t ps; // the engine reads it
	client_session_t sess;
	int spectator_client; // 0x21d4: the one followed
	int noclip, ufo, frozen;
	int last_cmd_time;
	int buttons, oldbuttons, latched_buttons;
	int wbuttons, oldwbuttons, latched_wbuttons;
	float old_origin[3];
	float fire_angles[2]; // 0x220c: the bullets' pitch and yaw (the view's, the kick's, the gun's while aiming)
	int damage_blood;
	float damage_from[3];
	int damage_from_world;
	int unused_2228[3];
	int inactivity_time, inactivity_warning;
	int unused_223c;
	float spread_frac; // 0x2240
	int unused_2244[2];
	int unused_224c; // cleared each end frame, never read
	int unused_2250[4];
	gentity_t *lookat_ent; // 0x2260: the trigger_lookat looked at
	int compass_last;      // the compass friend shown last (0x3ff none)
	int ping_time;	       // EF_PING until then
	// the view's and the gun's angle state (ClientThink_real hands it to bg_weapon_angles.c)
	int damage_kick_time;
	float damage_kick_roll, damage_kick_pitch;
	float prev_view_angles[3], sway_offsets[3], sway_angles[3], gun_rot[3];
	float idle_scale, recoil[3], recoil_speed[2];
	int recoil_state;
};

#if UINTPTR_MAX == 0xffffffff // the DLL's layout (32-bit builds)
_Static_assert(offsetof(gclient_t, sess.cs) == 0x2178, "gclient cs");
_Static_assert(offsetof(gclient_t, spectator_client) == 0x21d4, "gclient spectator_client");
_Static_assert(offsetof(gclient_t, fire_angles) == 0x220c, "gclient fire_angles");
_Static_assert(offsetof(gclient_t, inactivity_time) == 0x2234, "gclient inactivity");
_Static_assert(offsetof(gclient_t, spread_frac) == 0x2240, "gclient spread_frac");
_Static_assert(offsetof(gclient_t, lookat_ent) == 0x2260, "gclient lookat_ent");
_Static_assert(offsetof(gclient_t, damage_kick_time) == 0x226c, "gclient kick");
_Static_assert(offsetof(gclient_t, recoil_state) == 0x22c0, "gclient recoil_state");
_Static_assert(sizeof(gclient_t) == 0x22c4, "gclient_t");
#endif

#define MAX_TURRETS 32
// a mounted gun (turretInfo_t, 0x40 bytes; the pool of 32 at 0x20089730)
#define TURRET_JUST_USED 0x800 // snap the aim on the next frame
typedef struct {
	int inuse;
	int flags;		// 3 at spawn; TURRET_JUST_USED; 0x100/0x200/0x400 the pitch limit's drop
	int fire_time;		// ms to the next shot
	float arcmin[2], arcmax[2]; // pitch (top negated), yaw (right negated)
	float drop_pitch;	// where it rests unused (turret_think_init's traces)
	int stance;		// the weapon file's: 0 stand, 1 duck, 2 prone
	int prev_stance;	// the user's when it mounted, -1 none
	int fire_sound_time;	// the loop sound's ms left
	float user_origin[3];	// where the user stood (back there when done)
	float pitch_limit;
	uint8_t fire_sound, stop_fire_sound;
} turret_t;
#if UINTPTR_MAX == 0xffffffff
_Static_assert(sizeof(turret_t) == 0x40, "turretInfo_t");
#endif

// a linkto (0x70 bytes in the DLL, MT_Alloc'd)
typedef struct {
	gentity_t *parent;
	gentity_t *next; // the parent's next child
	uint16_t name;	 // the parent's tag (a script string), 0: its origin
	int index;	 // that tag's bone, -1 none
	float axis[4][3];	 // the child in the tag's frame (rows of 3, the 4th the origin)
	float unused_axis[4][3]; // G_CalcTagAxis's (0x2003b3d0, no caller in MP)
} tag_info_t;

struct gentity_s {
	entity_state_t s;
	entity_shared_t r;
	// the game's own
	int unused_154;
	gclient_t *client;
	turret_t *turret;
	uint8_t inuse, physics_object;
	uint8_t sound_close_end, sound_opening, sound_closing, sound_open_end, sound_loop, sound_open_loop,
	    sound_close_loop, sound_locked, sound_opening_quiet, sound_open_quiet_end, sound_closing_quiet,
	    sound_close_quiet_end;
	uint8_t noise_index, watertype, waterlevel, takedamage, active, unused_173, mover_state;
	uint8_t model;
	uint16_t classname;
	int spawnflags, flags, event_time, free_after_event, unlink_after_event;
	float physics_bounce;
	int clipmask, last_frame_num;
	gentity_t *parent, *next_train;
	float pos1[3], pos2[3], pos3[3];
	uint16_t message;
	int timestamp;
	float angle;
	uint16_t target, targetname, team;
	float speed, closespeed;
	float movedir[3];
	int duration_go, duration_back;
	int nextthink;
	void (*think)(gentity_t *self);
	void (*reached)(gentity_t *self);
	void (*blocked)(gentity_t *self, gentity_t *other);
	void (*touch)(gentity_t *self, gentity_t *other, int touch_mode);
	void (*use)(gentity_t *self, gentity_t *other, gentity_t *activator);
	void (*pain)(gentity_t *self, gentity_t *attacker, int damage, const float *point, int mod, const float *dir, int hit_loc);
	void (*die)(gentity_t *self, gentity_t *inflictor, gentity_t *attacker, int damage, int mod, int weapon, const float *dir, int hit_loc);
	void (*controller)(gentity_t *self, uint32_t *part_bits);
	int pain_debounce_time;
	int health, max_health, damage, splash_damage, splash_min_damage, splash_radius, mod, splash_mod;
	int count;
	gentity_t *enemy, *activator, *teamchain, *teammaster;
	float wait, random;
	int radius;
	float delay, duration;
	float rotate[3], target_angles[3];
	gitem_t *item;
	float dl_color[3];
	int key;
	float harc, varc;
	int mission_level, start_size, end_size;
	uint16_t spawnitem, track;
	int clip_count;
	tag_info_t *tag_info;
	gentity_t *first_child; // entities linked to this one (through their tag_info->next)
	uint8_t attach_model_index[MAX_ATTACHED];
	uint16_t attach_tag_name[MAX_ATTACHED];
	int spawn_count;
	gentity_t *next_free;
	int voice_chat_squelch, voice_chat_previous_time;
};
_Static_assert(offsetof(gentity_t, r) == 0xf0, "gentity_t.r");

// level_locals_t (0x202c2920 in the DLL, cleared by G_InitGame)
typedef struct {
	int ent_num, other_ent_num, spawn_count, other_spawn_count;
} notify_watch_t;

typedef struct {
	gclient_t *clients;
	gentity_t *gentities;
	int num_entities;
	gentity_t *first_free, *last_free;
	struct SDL_IOStream *log_file;
	int initializing;
	objective_t objectives[MAX_OBJECTIVES];
	int maxclients, framenum, time, previous_time, frame_time, start_time;
	int team_scores[TEAM_NUM_TEAMS];
	int last_team_location_time, update_scoreboard, client_name_mode, num_connected_clients;
	int sorted_clients[MAX_CLIENTS];
	char vote_string[MAX_STRING_CHARS], vote_display_string[MAX_STRING_CHARS];
	int vote_time, vote_execute_time, vote_yes, vote_no, num_voting_clients;
	int spawning;
	int num_spawn_vars;
	char *spawn_vars[MAX_SPAWN_VARS][2];
	int num_spawn_var_chars;
	char spawn_var_chars[MAX_SPAWN_VARS_CHARS];
	int savepersist;
	int location_linked;
	gentity_t *location_head;
	int body_queue_index;
	float fog_opaque_dist, fog_opaque_dist_sqrd;
	int current_player_clone;
	notify_watch_t notify_watches[MAX_NOTIFY_WATCHES];
	int num_notify_watches;
	int exit_request; // 1 map_restart, 2 exitlevel
	int radius_damage_ignore_players;
	gentity_t *script_ignore_radius_damage;
	int registered_items_dirty;
	int dropped_items[32]; // 0x202c467c: the newest dropped items (G_DroppedItemSlot)
	float bounds_width, bounds_height, viewheight_standing, viewheight_crouched, viewheight_prone; // the cvars as last applied
} level_locals_t;

extern level_locals_t level;
extern gentity_t g_entities[MAX_GENTITIES];
extern gclient_t g_clients[MAX_CLIENTS];

// the game's cvars: vmCvar_t copies, refreshed by G_UpdateCvars each frame (as the DLL's)
typedef struct {
	cvar_t *cvar;
	int modification_count;
	float value;
	int integer;
	char string[256];
} vmcvar_t;
#define G_CVARS(X) \
	X(sv_cheats) X(g_gametype) X(sv_maxclients) X(g_synchronousClients) X(g_intermissionDelay) X(g_log) \
	X(g_logSync) X(g_password) X(g_banIPs) X(dedicated) X(g_speed) X(g_gravity) X(g_knockback) \
	X(g_weaponrespawn) X(g_weaponAmmoPools) X(g_inactivity) X(g_debugMove) X(g_debugProneCheck) \
	X(g_debugProneCheckDepthCheck) X(g_debugDamage) X(g_debugAlloc) X(g_debugBullets) X(g_motd) X(g_allowVote) \
	X(g_listEntity) X(g_complaintlimit) X(g_voiceChatsAllowed) X(developer) X(g_ScoresBanner_Allies) \
	X(g_ScoresBanner_Axis) X(g_ScoresBanner_None) X(g_ScoresBanner_Spectators) X(g_TeamName_Allies) \
	X(g_TeamName_Axis) X(g_TeamColor_Allies) X(g_TeamColor_Axis) X(g_smoothClients) X(pmove_fixed) \
	X(pmove_msec) X(g_scriptMainMenu) X(bg_viewheight_standing) X(bg_viewheight_crouched) X(bg_viewheight_prone) \
	X(bg_duck2prone_time) X(bg_prone2duck_time) X(bg_ladder_yawcap) X(bg_prone_yawcap) X(bg_prone_softyawedge) \
	X(bg_foliagesnd_minspeed) X(bg_foliagesnd_maxspeed) X(bg_foliagesnd_slowinterval) \
	X(bg_foliagesnd_fastinterval) X(bg_foliagesnd_resetinterval) X(bg_fallDamageMinHeight) \
	X(bg_fallDamageMaxHeight) X(bg_debugWeaponAnim) X(bg_debugWeaponState) X(g_bounds_width) \
	X(g_bounds_height_standing) X(g_no_script_spam) X(g_debugShowHit) X(g_debugLocDamage) X(g_debuganim) \
	X(bg_swingSpeed) X(g_useGear) X(cl_languagewarnings) X(cl_languagewarningsaserrors) X(g_dumpAnims)
#define G_CVAR_EXTERN(n) extern vmcvar_t n;
G_CVARS(G_CVAR_EXTERN)
void G_CvarRegister(vmcvar_t *vc, const char *name, const char *value, int flags);
void G_CvarUpdate(vmcvar_t *vc);

#define VectorCopy(a, b) ((b)[0] = (a)[0], (b)[1] = (a)[1], (b)[2] = (a)[2])
#define VectorSubtract(a, b, c) ((c)[0] = (a)[0] - (b)[0], (c)[1] = (a)[1] - (b)[1], (c)[2] = (a)[2] - (b)[2])
#define VectorClear(a) ((a)[0] = (a)[1] = (a)[2] = 0)
#define VectorSet(v, x, y, z) ((v)[0] = (x), (v)[1] = (y), (v)[2] = (z))
static inline int VectorCompare(const float a[3], const float b[3]) { return a[0] == b[0] && a[1] == b[1] && a[2] == b[2]; }
#define DEG2RAD_F 0.0174532924f // the DLL's float pi/180 (0x2005f88c)

// g_main.c
void G_Printf(const char *fmt, ...) PRINTF(1, 2);
void G_DPrintf(const char *fmt, ...) PRINTF(1, 2);
__attribute__((noreturn)) void G_Error(const char *fmt, ...) PRINTF(1, 2);
void G_LogPrintf(const char *fmt, ...) PRINTF(1, 2);
extern float g_player_mins[3], g_player_maxs[3];

// g_utils.c
void G_SRand(unsigned seed);
int G_Rand(void); // the DLL's CRT rand (MSVC)
void GScr_SeedRandom(unsigned seed);
void G_AngleVectorsForward(const float angles[3], float forward[3]);
void G_VecToAngles(const float v[3], float angles[3]);
void G_SetMovedir(float angles[3], float movedir[3]);
gentity_t *G_Find(gentity_t *from, size_t offset, uint16_t match);
const char *vtos(const float v[3]);
gentity_t *G_SpawnPlayerClone(void);
void G_AddPredictableEvent(gentity_t *ent, int event, int parm);
int G_EntAttach(gentity_t *ent, const char *model, const char *tag);
int G_EntDetach(gentity_t *ent, const char *model, const char *tag);
void G_EntDetachAll(gentity_t *ent);
int G_HintStringIndex(const char *s);
int G_FindConfigstringIndex(const char *name, int start, int max, int create, const char *errname);
int G_LocalizedStringIndex(const char *s);
int G_ShaderIndex(const char *s);
int G_ModelIndex(const char *s);
const char *G_ModelName(int index);
int G_TagIndex(const char *s);
int G_EffectIndex(const char *s);
int G_ShellShockIndex(const char *s);
int G_SoundAliasIndex(const char *s);
void G_DObjUpdate(gentity_t *ent);
void G_InitGentity(gentity_t *e);
gentity_t *G_Spawn(void);
void G_FreeEntity(gentity_t *e);
void G_SetOrigin(gentity_t *ent, const float origin[3]);
void G_SetAngle(gentity_t *ent, const float angles[3]);
gentity_t *G_TempEntity(const float origin[3], int event);
void G_AddEvent(gentity_t *ent, int event, int parm);
void G_LocateGameData(void);
void G_EntUnlink(gentity_t *ent);
int G_EntLinkTo(gentity_t *ent, gentity_t *parent, const char *tag);
int G_EntLinkToWithOffset(gentity_t *ent, gentity_t *parent, const char *tag, const float offset[3], const float angles[3]);
void Think_GeneralLink(gentity_t *ent);
void MatrixMultiply43(const float b[4][3], const float a[4][3], float out[4][3]);
void MatrixTransformVector43(const float in[3], const float m[4][3], float out[3]);
void G_SafeDObjFree(gentity_t *ent);
void G_DObjCalcPose(gentity_t *ent);
int G_DObjGetWorldTagPos(gentity_t *ent, const char *tag, float pos[3]);
const float *G_DObjGetLocalTagMatrix(gentity_t *ent, const char *tag); // the bone's 4x4 in the model, NULL none
void G_GetPlayerViewOrigin(const gentity_t *ent, float origin[3]);
void G_GetPlayerViewDirection(const gentity_t *ent, float forward[3], float right[3], float up[3], float origin[3]);

// g_spawn.c
enum { F_INT, F_FLOAT, F_LSTRING, F_STRING, F_VECTOR, F_ENTITY, F_VECTOR_Y, F_OBJECT, F_MODEL, F_IGNORE }; // field types
int G_SpawnString(const char *key, const char *def, const char **out);
int G_SpawnInt(const char *key, const char *def, int *out);
void G_SpawnEntitiesFromString(void);
int G_CallSpawnEntity(gentity_t *ent); // 0: no spawn function
void Scr_SetGameEntityField(int entnum, int offset);
void Scr_GetGameEntityField(int entnum, int offset);
void GScr_AddFieldsForEntity(void);
void Scr_FreeEntityConstStrings(gentity_t *ent);
extern int g_entity_class_id; // the entity class's object (Scr_SetClassMap)

// g_scr_main.c
void GScr_LoadGameTypeList(void);
const char *Scr_IsValidGameType(const char *name); // its display name, NULL when not one
void GScr_LoadScripts(void);
void GScr_FreeScripts(void);
void GScr_LoadConsts(void);
void GScr_Install(void); // the VM's callbacks
typedef struct {
	int main_menu;
	int gametype_main, gametype_startup, gametype_player_connect, gametype_player_disconnect, gametype_player_damage,
	    gametype_player_killed;
	int level_main;
} scr_handles_t;
extern scr_handles_t g_scr;

// script string constants (GScr_LoadConsts)
// GScr_LoadConsts 0x2002e340, its order
#define SCR_CONSTS(X) X(active, "active") X(air_strike, "air strike") X(allies, "allies") \
	X(animdone, "animdone") X(axis, "axis") X(bodyque, "bodyque") X(combat, "combat") X(connected, "connected") \
	X(connecting, "connecting") X(count, "count") X(current, "current") X(crouch, "crouch") X(crowbar, "crowbar") \
	X(damage, "damage") X(death, "death") X(disconnected, "disconnected") X(dlight, "dlight") X(done, "done") \
	X(empty, "empty") X(enemy, "enemy") X(enemyhidden, "enemyhidden") X(enemyvisible, "enemyvisible") \
	X(entity, "entity") X(failed, "failed") X(flamebarrel, "flamebarrel") X(fraction, "fraction") \
	X(func_door, "func_door") X(func_door_rotating, "func_door_rotating") X(func_rotating, "func_rotating") \
	X(func_tramcar, "func_tramcar") X(goal, "goal") X(grenade, "grenade") X(info_notnull, "info_notnull") \
	X(invisible, "invisible") X(key1, "key1") X(key2, "key2") X(killanimscript, "killanimscript") X(left, "left") \
	X(misc_flak, "misc_flak") X(misc_mg42, "misc_mg42") X(misc_tagemitter, "misc_tagemitter") X(mortar, "mortar") \
	X(movedone, "movedone") X(noclass, "noclass") X(noenemy, "noenemy") X(noncombat, "noncombat") \
	X(normal, "normal") X(pistol, "pistol") X(plane_waypoint, "plane_waypoint") X(player, "player") \
	X(position, "position") X(primary, "primary") X(primaryb, "primaryb") X(prone, "prone") X(right, "right") \
	X(rocket, "rocket") X(rotatedone, "rotatedone") X(script_brushmodel, "script_brushmodel") \
	X(script_model, "script_model") X(script_origin, "script_origin") X(scriptcamera, "scriptcamera") \
	X(spawned, "spawned") X(spectator, "spectator") X(stand, "stand") X(surfacetype, "surfacetype") \
	X(tag_engine1, "tag_engine1") X(tag_engine2, "tag_engine2") X(target_location, "target_location") \
	X(target_script_trigger, "target_script_trigger") X(tempEntity, "tempEntity") X(muzzleEntity, "muzzleEntity") \
	X(smokegrenade, "smokegrenade") X(touch, "touch") X(trigger, "trigger") X(trigger_use, "trigger_use") \
	X(trigger_damage, "trigger_damage") X(trigger_lookat, "trigger_lookat") X(truck_cam, "truck_cam") \
	X(worldspawn, "worldspawn") X(xmodel_airborne, "xmodel/airborne") X(xmodel_wehrmacht, "xmodel/wehrmacht") \
	X(begin, "begin") X(dynamite, "dynamite") X(explosive_indicator, "explosive_indicator") \
	X(flamechunk, "flamechunk") X(follow, "follow") X(free, "free") X(freed, "freed") X(func_leaky, "func_leaky") \
	X(info_player_checkpoint, "info_player_checkpoint") X(initialize, "initialize") \
	X(intermission, "intermission") X(item_stamina_brandy, "item_stamina_brandy") X(menuresponse, "menuresponse") \
	X(misc_gunner_gun, "misc_gunner_gun") X(misc_gunner_ring, "misc_gunner_ring") \
	X(mp_info_player_deathmatch, "mp_info_player_deathmatch") \
	X(mp_info_player_intermission, "mp_info_player_intermission") \
	X(mp_team_alliedplayer_respawn, "mp_team_alliedplayer_respawn") \
	X(mp_team_alliedplayer_start, "mp_team_alliedplayer_start") \
	X(mp_team_axisplayer_respawn, "mp_team_axisplayer_respawn") \
	X(mp_team_axisplayer_start, "mp_team_axisplayer_start") X(nail, "nail") X(not, "not") X(playing, "playing") \
	X(prox_mine, "prox_mine") X(reset, "reset") X(script_mover, "script_mover") \
	X(script_multiplayer, "script_multiplayer") X(spear, "spear") X(tag_hand, "tag_hand") \
	X(tag_rider, "tag_rider") X(tag_ring, "tag_ring") X(team_CTF_blueflag, "team_CTF_blueflag") \
	X(team_CTF_redflag, "team_CTF_redflag") X(team_WOLF_checkpoint, "team_WOLF_checkpoint") \
	X(team_WOLF_objective, "team_WOLF_objective") X(trigger_aidoor, "trigger_aidoor") \
	X(trigger_flagonly, "trigger_flagonly") X(trigger_multiple, "trigger_multiple") \
	X(trigger_objective_info, "trigger_objective_info") X(waiting_for_players, "waiting_for_players") X(WP, "WP") \
	X(zombiespit, "zombiespit") X(none, "none") X(dead, "dead") X(auto_change, "auto_change") \
	X(manual_change, "manual_change")
#define SCR_CONST_FIELD(n, s) uint16_t n;
typedef struct {
	SCR_CONSTS(SCR_CONST_FIELD)
} scr_const_t;
extern scr_const_t scr_const;

// builtins
typedef struct {
	const char *name;
	void (*fn)(void);
	int developer;
} scr_function_def_t;
typedef struct {
	const char *name;
	void (*fn)(int entref); // entref: the entity number (classnum in the top 16 bits)
} scr_method_def_t;
gentity_t *GScr_GetEntity(int entref);
gentity_t *Scr_GetEntity(unsigned index);
void Scr_AddEntity(gentity_t *ent);
const scr_method_def_t *Scr_FindMethodIn(const scr_method_def_t *t, size_t n, const char **name);
void Scr_SetGenericField(char *b, int type);
void Scr_GetGenericField(const char *b, int type);
gentity_t *GScr_GetPlayerEntity(int entref);

// x87 float to int as the DLL does it: the float, + a double bias, fistp (round to nearest)
static inline int G_RoundBias(float f, double bias) { return (int)__builtin_lrint((double)f + bias); }

// g_mover.c, g_scr_mover.c
void G_SpawnConstantLight(gentity_t *ent);
void G_RunMover(gentity_t *ent);
void G_FindTeams(void);
void G_TryDoor(gentity_t *ent, gentity_t *activator);

// g_cmds.c
void ClientCommand(int n);
const char *ConcatArgs(int start); // the arguments from start, joined
void G_Say(gentity_t *ent, gentity_t *target, int mode, const char *chat); // mode 0 all, 1 team, 2 tell

// g_items.c, g_misc.c, g_trigger.c, g_spawn.c, g_scr_main.c, g_utils.c
void G_SetupWeaponInfo(void);
void G_ClearRegisteredItems(void);
void G_SaveRegisteredItems(void);
int G_ItemRegistered(int index);
void G_InitTurrets(void);
void G_SetFog(const char *fog);
void G_UpdateObjectiveToClients(void);
void G_DObjDumpAnims(gentity_t *ent);
const char *G_HintName(int i); // HINT_NONE .. HINT_FRIENDLY (1..9)
void Scr_GetEnt(void);
void Scr_GetEntArray(void);
void SP_info_null(gentity_t *ent);
void SP_info_notnull(gentity_t *ent);
void SP_light(gentity_t *ent);
void SP_corona(gentity_t *ent);
void SP_misc_model(gentity_t *ent);
void SP_misc_teleporter_dest(gentity_t *ent);
void SP_misc_spawner(gentity_t *ent);
void SP_turret(gentity_t *ent);
void SP_trigger_multiple(gentity_t *ent);
void SP_trigger_hurt(gentity_t *ent);
void SP_trigger_once(gentity_t *ent);
void SP_trigger_use(gentity_t *ent);
void SP_trigger_damage(gentity_t *ent);
void SP_trigger_lookat(gentity_t *ent);

// g_scr_player.c
const scr_method_def_t *Player_GetMethod(const char **name);
void Scr_ConstructMessageString(int first, char *out, int max, int type);
void Scr_MakeGameMessage(int client, const char *cmd); // -1: everyone
int GScr_GetScriptMenuIndex(const char *name);

// g_svcmds.c
int ConsoleCommand(void);
void G_ProcessIPBans(void);
void StopFollowing(gentity_t *ent);
int Cmd_FollowCycle_f(gentity_t *ent, int dir); // 0: nobody to follow
int Cmd_Activate_f(gentity_t *ent);		// 0: nothing to use

// g_team.c
int Team_GetLocationMsg(gentity_t *ent, char *loc, int size); // the nearest target_location in sight
void SP_target_location(gentity_t *self);
void CheckTeamStatus(void);
void SP_func_door(gentity_t *ent);
void SP_func_door_rotating(gentity_t *ent);
void SP_func_static(gentity_t *ent);
void SP_func_rotating(gentity_t *ent);
void SP_func_bobbing(gentity_t *ent);
void SP_func_pendulum(gentity_t *ent);
void SP_script_brushmodel(gentity_t *ent);
void SP_script_model(gentity_t *ent);
void SP_script_origin(gentity_t *ent);
const scr_method_def_t *ScriptEnt_GetMethod(const char **name);

// g_hud.c
extern int g_hudelem_class_id;
void HudElem_ClientDisconnect(gentity_t *ent);
void HudElem_DestroyAll(void);
void GScr_AddFieldsForHudElems(void);
void Scr_SetHudElemField(int num, int offset);
void Scr_GetHudElemField(int num, int offset);
void GScr_NewHudElem(void);
void GScr_NewClientHudElem(void);
void GScr_NewTeamHudElem(void);
const scr_method_def_t *HudElem_GetMethod(const char **name);
void HudElem_UpdateClient(gclient_t *client, int client_num, int which);
void G_UpdateHudElemsToClients(void);

static inline int tolower_ascii(int c) { c = (signed char)c; return c >= 'A' && c <= 'Z' ? c + 32 : c; } // MSVC's, "C" locale

// the DLL's angle conversions: the x87 product (53-bit) truncated (_ftol2)
#define G_ANGLE2SHORT(a) ((int)((double)(a) * (double)(65536 / 360.0f)) & 0xffff)
static inline float G_AngleNormalize360(float a) { return (float)G_ANGLE2SHORT(a) * (360.0f / 65536); }
// AngleDelta 0x20015e80: a - b in -180..180 (float steps)
static inline float G_AngleDelta(float a, float b)
{
	float d = a - b;
	while (d > 180)
		d -= 360;
	while (d < -180)
		d += 360;
	return d;
}
static inline float G_AngleNormalize180(float a)
{
	a = G_AngleNormalize360(a);
	return a > 180 ? a - 360 : a;
}

// -- bg_animation.c: the player animation scripts (mp/playeranim.script)
#define ANIM_TOGGLEBIT 0x200
#define MAX_MODEL_ANIMATIONS 512
#define MAX_ANIM_COMMANDS 8
#define MAX_ANIM_SCRIPT_ITEMS 128
#define MAX_ANIM_ITEMS 2048
enum { ANIM_BP_UNUSED, ANIM_BP_LEGS, ANIM_BP_TORSO, ANIM_BP_BOTH };
// animation_t.flags
#define ANIMFL_GROUP 0x1
#define ANIMFL_CLIMB 0x2 // a climbing anim that moves
#define ANIMFL_TURRET 0x4
#define ANIMFL_FIRE 0x8
#define ANIMFL_STRAFE_LEFT 0x10
#define ANIMFL_STRAFE_RIGHT 0x20
#define ANIMFL_DEATH 0x40
#define ANIMFL_LOOPED 0x80
#define ANIMFL_UNUSED 0x100

typedef struct {
	char name[64];
	int blend_time; // ms, -1 when the script gives none
	int move_speed; // root motion: units over 1000 ms
	int duration;	// ms, at least 500
	int hash, flags;
	int movetype; // bit n: played in movetype n's block
	int note_type;
} animation_t;
_Static_assert(sizeof(animation_t) == 0x5c, "animation_t");
typedef struct {
	int index; // ANIM_COND_*
	uint32_t value[2];
} anim_cond_t;
typedef struct {
	int16_t body_part[2], anim_index[2], anim_duration[2];
	int sound; // G_AnimSoundName's
} anim_cmd_t;
typedef struct {
	int num_conditions;
	anim_cond_t conditions[ANIM_COND_NUM];
	int num_commands;
	anim_cmd_t commands[MAX_ANIM_COMMANDS];
} anim_item_t;
typedef struct {
	int num_items;
	anim_item_t *items[MAX_ANIM_SCRIPT_ITEMS];
} anim_script_t;
typedef struct {
	animation_t animations[MAX_MODEL_ANIMATIONS];
	int num_animations;
	anim_script_t script_anims[MAX_AISTATES][NUM_ANIM_MOVETYPES];
	anim_script_t script_canned_anims[MAX_AISTATES][NUM_ANIM_MOVETYPES];
	anim_script_t script_state_change[MAX_AISTATES][MAX_AISTATES];
	anim_script_t script_events[NUM_ANIM_EVENTTYPES];
	anim_item_t items[MAX_ANIM_ITEMS];
	int num_items;
	const scr_animtree_t *tree;			  // "multiplayer"
	uint32_t torso_anim, legs_anim, turning_anim; // its nodes (tree << 16 | node)
} bg_anim_t;
typedef struct {
	int time, snapshot_time, frame_time; // 0x200a1a70..78
} bgs_time_t;

// one body part's anim (lerpFrame_t, 0x30 bytes)
typedef struct {
	float yaw;
	int yawing;
	float pitch;
	int pitching;
	int anim_number; // with the toggle bit
	const animation_t *animation;
	int anim_time; // the blend's ms
	float old_pos[3];
	float speed_scale;
	int old_time;
} lerp_frame_t;

// clientInfo_t (0x448 in the DLL): ClientConnect clears it but the tree
typedef struct {
	int info_valid, unused_4, client_num;
	char name[32];
	int team, score, location, health;
	char model[64];
	char attach_models[MAX_ATTACHED][64], attach_tags[MAX_ATTACHED][64];
	lerp_frame_t legs, torso;
	float movement_dir; // es angles2[1]
	float leanf;
	float view_angles[3];
	int gun_hand_left, dobj_update;
	uint32_t conditions[ANIM_COND_NUM][2];
	struct xanim_tree_s *tree;
	int dobj_weapon;
} clientinfo_t;

extern bg_anim_t bgs;
extern bgs_time_t bgs_time;
extern clientinfo_t bg_clientinfo[MAX_CLIENTS];
void BG_LoadAnimTrees(void);
void BG_FreeClientTrees(void);
void BG_AnimClear(void);
void BG_AnimSetTime(int time, int frame_time);
void BG_UpdateConditionValue(int client, int cond, int value, int check_conversion);
int BG_AnimScriptAnimation(playerstate_t *ps, int state, int movetype, int is_continue);
int BG_AnimScriptEvent(playerstate_t *ps, int event, int is_continue, int force);
void BG_AnimUpdatePlayerStateConditions(const playerstate_t *ps, int buttons);
extern const pm_anim_t bg_pm_anim; // the above, for pmove
void BG_PlayerAnimation(clientinfo_t *ci, const entity_state_t *es);
void BG_UpdatePlayerDObj(const entity_state_t *es, clientinfo_t *ci);
void BG_Player_DoControllers(const clientinfo_t *ci, int entnum, const entity_state_t *es, const uint32_t *part_bits);
int G_AnimSoundName(const char *alias);		// a script command's sound
void G_AnimScriptSound(int client, int sound); // G_AnimScriptSound 0x2003c5e0
void G_DObjSetRotTrans(int entnum, int bone, const float angles[3], const float trans[3]);

// g_client.c
#define STAT_HEALTH 0
#define STAT_MAX_HEALTH 2
#define STAT_SPAWN_COUNT 5
#define MASK_PLAYERSOLID 0x2810011
#ifndef MAX_INFO_STRING
#define MAX_INFO_STRING 1024
#endif
void UI_Qsort(int *a, int n, int (*cmp)(const void *, const void *)); // MSVC's qsort (ui_servers.c), the DLL's too
void CalculateRanks(void);
void GScr_AddFieldsForClient(void);
void Scr_SetClientField(gclient_t *c, int i);
void Scr_GetClientField(gclient_t *c, int i);
void SetClientViewAngle(gentity_t *ent, const float angle[3]);
void ClientUserinfoChanged(int n);
const char *ClientConnect(int n, uint16_t pers);
void ClientBegin(int n);
void G_SetClientContents(gentity_t *ent);
void ClientSpawn(gentity_t *ent, const float origin[3], const float angles[3]);
void ClientDisconnect(int n);
void G_AddLean(const gentity_t *ent, float pos[3]);
int G_GetNonPVSFriendlyInfo(const gentity_t *ent, const float origin[3], int last);
int GScr_GetStatusIconIndex(const char *name);
int GScr_GetHeadIconIndex(const char *name);

// bg_weapon_angles.c: the view kick and the gun's angles (the fire direction while aiming)
typedef struct {
	const playerstate_t *ps;
	int kick_time, time;
	float kick_pitch, kick_roll, xyspeed;
} bg_view_state_t;
typedef struct { // pmWeaponAngleState
	const playerstate_t *ps;
	float xyspeed, frametime; // frametime in seconds
	float rot[3];		  // the stance rotation eased toward
	float idle_scale;
	int time, kick_time;
	float kick_pitch, kick_roll;
	float recoil[3], recoil_speed[2];
	int recoil_state;
	float sway_angles[3];
} bg_weapon_state_t;
double BG_GetSpeed(const playerstate_t *ps, int time);
void BG_CalculateViewAngles(const bg_view_state_t *s, float angles[3]);
void BG_CalculateWeaponPosition_Sway(const playerstate_t *ps, float sway_offsets[3], float sway_angles[3], float prev_angles[3],
				     float scale, int msec);
void BG_CalculateWeaponAngles(bg_weapon_state_t *s, float angles[3]);

// bg_misc.c
void BG_AddPredictableEventToPlayerstate(int event, int parm, playerstate_t *ps);
void BG_PlayerStateToEntityState(playerstate_t *ps, entity_state_t *es, int snap_vectors);
void BG_PlayerStateToEntityStateExtrapolate(playerstate_t *ps, entity_state_t *es, int time, int snap_vectors);
int BG_PlayerTouchesItem(const playerstate_t *ps, const entity_state_t *item, int time);
int BG_WeaponAmmoRoom(const playerstate_t *ps, int weapon);
int BG_CanItemBeGrabbed(const entity_state_t *ent, const playerstate_t *ps, int touch_only);

// g_utils.c: axes
void AnglesToAxis(const float angles[3], float axis[3][3]);
void G_MatrixMultiply(const float a[3][3], const float b[3][3], float out[3][3]);
void G_AxisToAngles(const float axis[3][3], float angles[3]);

// g_active.c
#define EV_FALL_FIRST 116 // the fall damage events (parm: percent of the max health)
#define EV_FALL_LAST 138
#define EV_PAIN 187
#define EF_CONNECTION 0x1000 // no usercmd for a second
#define EF_TALK 0x40000
#define SVF_PLAYER 0x2
#define CONTENTS_TRIGGER_ALL 0x405c0008
#define CONTENTS_TRIGGER_HURT CONTENTS_TRIGGER_ALL // trigger_hurt 0x2003a02c
#define CONTENTS_TRIGGER_USE 0x200000
#define CONTENTS_TRIGGER_LOOKAT 0x20000000
#define CONTENTS_CORPSE_BODY 0x4000000
void ClientThink_real(gentity_t *ent, usercmd_t *ucmd);
void ClientThink(int n);
void G_RunClient(gentity_t *ent);
int GetFollowPlayerState(int n, void *out);
void ClientEndFrame(gentity_t *ent);
int StuckInClient(gentity_t *self);
// still to write
void G_LinkedPlayerFollow(gentity_t *ent);   // G_RunClient's linked half (0x2003b2c0, 0x200155f0)
void G_GeneralLink(gentity_t *ent);	     // 0x2003b610: a linked entity follows its parent's tag
void SV_DObjDisplayAnim(int entnum); // g_dumpAnims
void SV_DObjDebugBoxes(int entnum);	     // g_debugLocDamage

// g_turret.c: mounted guns
void turret_ClientEndFrame(gentity_t *turret);
int G_IsTurretUsable(gentity_t *turret, gentity_t *player);
void G_ClientStopUsingTurret(gentity_t *turret);
void turret_think_init(gentity_t *self);
void turret_controller(gentity_t *self, uint32_t *part_bits);
void turret_use(gentity_t *self, gentity_t *other, gentity_t *activator);
// g_misc.c
#define EV_PLAYER_TELEPORT_IN 199
#define EV_PLAYER_TELEPORT_OUT 200
void TeleportPlayer(gentity_t *player, const float origin[3], const float angles[3]);

// g_main.c: what the player looks at
extern const uint8_t g_bullet_priority_map[20], g_flat_priority_map[20]; // LocationalTrace's, by hit location
void G_CheckForCursorHints(gentity_t *ent);
void G_UpdateLookatTrigger(gentity_t *ent);

// g_trigger.c
void G_Trigger(gentity_t *trigger, gentity_t *other);

// g_combat.c
enum { HITLOC_NONE, HITLOC_HELMET, HITLOC_HEAD, HITLOC_GUN = 18, HITLOC_NUM };
#define STAT_DEAD_YAW 1
#define DAMAGE_RADIUS 0x1
#define DAMAGE_NO_KNOCKBACK 0x4
#define DAMAGE_NO_PROTECTION 0x10 // hurt triggers' spawnflags 8
#define EV_DEATH 189
#define SVF_SINGLECLIENT 0x800	  // only to r.single_client
#define SVF_NOTSINGLECLIENT 0x2000 // to all but r.single_client
extern uint16_t g_hitloc_strings[HITLOC_NUM];
void G_ParseHitLocDmgTable(void);
int G_IndexForMeansOfDeath(const char *name);
int OnSameTeam(const gentity_t *a, const gentity_t *b);
void player_die(gentity_t *self, gentity_t *inflictor, gentity_t *attacker, int damage, int mod, int weapon, const float *dir,
		int hit_loc);
void G_Damage(gentity_t *targ, gentity_t *inflictor, gentity_t *attacker, const float *dir, const float *point, int damage,
	      int dflags, int mod, int hit_loc);
int G_RadiusDamage(const float origin[3], gentity_t *inflictor, gentity_t *attacker, float max, float min, float radius,
		   gentity_t *ignore, int mod);
int G_DirToByte(const float *dir);
void PlayerCmd_finishPlayerDamage(int entref);

// g_cmds.c
void DeathmatchScoreboardMessage(gentity_t *ent);

// g_weapon.c
#define DAMAGE_RIFLE_BULLET 0x20 // goes on through players at half damage
#define SURF_NOIMPACT 0x4
#define EV_BULLET_DEBUG 185 // g_debugBullets' lines and boxes
typedef struct { // weaponParms: the aim's axis, the muzzle, the weapon
	float forward[3], right[3], up[3], muzzle[3], gun_forward[3];
	const weapon_info_t *weapon;
} weapon_fire_t;
void Bullet_Fire(gentity_t *self, gentity_t *attacker, float spread, int damage, weapon_fire_t *wp);
void Bullet_Endpos(float spread, const weapon_fire_t *wp, float end[3]);
void Bullet_Fire_Extended(gentity_t *ignore, gentity_t *attacker, float start[3], const float end[3], int damage,
			  int depth, const weapon_fire_t *wp, gentity_t *shooter);
void Weapon_RocketLauncher_Fire(gentity_t *ent, float spread, weapon_fire_t *wp);
gentity_t *weapon_grenadelauncher_fire(gentity_t *ent, int weapon, weapon_fire_t *wp);
void FireWeapon(gentity_t *ent);
void FireWeaponMelee(gentity_t *ent);
void G_CheckHitTriggerDamage(gentity_t *attacker, const float start[3], const float end[3], int damage, int mod);
void G_GrenadeTouchTriggerDamage(gentity_t *grenade, const float start[3], const float end[3], int damage, int mod);

// g_missile.c
void G_RunMissile(gentity_t *ent);
gentity_t *fire_grenade(gentity_t *self, const float start[3], const float dir[3], int weapon);
gentity_t *fire_rocket(gentity_t *self, const float start[3], float dir[3]); // dir normalized in place
unsigned scr_rand(void); // the script generator (0x2006ad50): >> 17 of its MSVC-style LCG

// items (bg_itemlist 0x2006bb68, 0x30 bytes each)
enum { IT_BAD, IT_WEAPON, IT_AMMO, IT_HEALTH };
struct gitem_s {
	const char *classname, *pickup_sound, *world_model, *model2, *icon, *ammo_icon, *pickup_name;
	int quantity, type, tag, ammo_index, clip_index;
};
extern gitem_t bg_itemlist[];
#define CONTENTS_ITEM_SPAWNED 0x407c0108 // spawned and dropped items (G_SpawnItem, LaunchItem)
#define CONTENTS_ITEM_RESPAWNED 0x407c0008 // RespawnItem's (without 0x100)
#define CONTENTS_NODROP 0x80000000
#define FL_DROPPED_ITEM 0x10
#define EV_ITEM_RESPAWN 197
void G_RunThink(gentity_t *ent);
void G_RunItem(gentity_t *ent);
void G_ItemLandAngles(const float normal[3], const float angles[3], float out[3]);
gentity_t *Drop_Item(gentity_t *ent, gitem_t *item, float angle, int no_velocity);
gentity_t *Drop_Weapon(gentity_t *ent, int weapon, const char *tag); // tag: thrown from it (NULL: no)
int BG_GetEmptySlotForWeapon(const playerstate_t *ps, int weapon);
int BG_GivePlayerWeapon(playerstate_t *ps, int weapon);
int Add_Ammo(gentity_t *ent, int weapon, int count, int fill_clip);
void Touch_Item(gentity_t *ent, gentity_t *other, int touch_mode);
gitem_t *BG_FindItem(const char *name);
void G_SpawnItem(gentity_t *ent, gitem_t *item);
int BG_TakePlayerWeapon(playerstate_t *ps, int weapon);
void G_RegisterItem(int index, int dirty);
int BG_FindWeaponIndexForName(const char *name); // 0 none
int G_GetWeaponIndexForName(const char *name);
