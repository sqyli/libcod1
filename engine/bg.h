// libcod1 engine: code shared by client and server game logic (Q3's bg_*): usercmds, pmove
#pragma once
#include <stdint.h>

// usercmd input bits
#define BUTTON_ATTACK 0x01
#define BUTTON_TALK 0x02 // console/menu up
#define BUTTON_ADS 0x10
#define BUTTON_MELEE 0x20
#define BUTTON_USE 0x40
#define WBUTTON_STUNNED 0x04 // shell shocked (the cgame's, syscall 0x57): pmove slows the move
#define WBUTTON_RELOAD 0x08
#define WBUTTON_LEANLEFT 0x10
#define WBUTTON_LEANRIGHT 0x20
#define WBUTTON_PRONE 0x40 // stance bits are levels, held while down
#define WBUTTON_CROUCH 0x80

#define ANGLE2SHORT(x) ((int)((x) * 65536 / 360) & 65535)
#define SHORT2ANGLE(x) ((x) * (360.0f / 65536))

typedef struct {
	int server_time;
	uint8_t buttons, wbuttons, weapon, flags;
	int angles[3]; // 16-bit angle units
	int8_t forward, right, up; // up: +127 jump; -127 held while crouched/prone
} usercmd_t;

// playerState_t: field offsets as in the original (the netfield offsets of player_fields
// in netfields.h point into this struct). Only the part pmove and the wire use.
typedef struct playerstate_s {
	int command_time, pm_type, bob_cycle, pm_flags, pm_time;
	float origin[3], velocity[3];
	int weapon_time, weapon_delay, grenade_time_left, foliage_sound_time, gravity;
	float leanf;
	int speed;
	int delta_angles[3]; // short angle units
	int ground_entity_num;
	float ladder_vec[3];
	int jump_time;
	float jump_origin_z; // fJumpPeak on the wire
	int legs_timer, legs_anim, torso_timer, torso_anim, movement_dir, eflags;
	int event_sequence, events[4], event_parms[4], old_event_sequence;
	int client_num, weapon, weapon_state;
	float weapon_pos_frac;
	int viewmodel_index;
	float viewangles[3];
	int view_height_target;
	float view_height_current;
	int view_height_lerp_time, view_height_lerp_target, view_height_lerp_down;
	float view_height_lerp_pos_adj;
	int damage_event, damage_yaw, damage_pitch, damage_count;
	int stats[6], ammo[64], ammoclip[64];
	uint32_t weapons[2];
	uint8_t weaponslots[8];
	uint32_t weapon_rechamber[2];
	float mins[3], maxs[3];
	int prone_view_height, crouch_view_height, stand_view_height, dead_view_height;
	float walk_speed_scale, run_speed_scale, prone_speed_scale, crouch_speed_scale, strafe_speed_scale,
	    back_speed_scale, lean_speed_scale;
	float prone_direction, prone_direction_pitch, prone_torso_pitch;
	int viewlocked, viewlocked_ent;
	float friction;
	int gunfx, cursor_hint, cursor_hint_val, cursor_hint_string;
	// 0x390..0x3bf: game-only, not sent; the hints read two words of it
	uint8_t unused_390[28];
	int cursor_hint_surface_flags; // 8: a ladder hint; nothing writes it in MP 1.1
	uint8_t unused_3b0[8];
	uint16_t cursor_hint_ent; // the entity the hint is about (0x3ff none)
	uint8_t unused_3ba[6];
	int compass_friend_info;
	float torso_height, torso_pitch, waist_pitch;
	int entity_event_sequence, weap_anim;
	float aim_spread_scale;
	int shellshock_index, shellshock_time, shellshock_duration;
} playerstate_t;
_Static_assert(__builtin_offsetof(playerstate_t, ground_entity_num) == 84, "ps");
_Static_assert(__builtin_offsetof(playerstate_t, viewangles) == 192, "ps");
_Static_assert(__builtin_offsetof(playerstate_t, mins) == 804, "ps");
_Static_assert(__builtin_offsetof(playerstate_t, friction) == 892, "ps");
_Static_assert(__builtin_offsetof(playerstate_t, cursor_hint_ent) == 0x3b8, "ps");
_Static_assert(__builtin_offsetof(playerstate_t, shellshock_duration) == 996, "ps");

enum { PM_NORMAL, PM_NORMAL_LINKED, PM_NOCLIP, PM_UFO, PM_SPECTATOR, PM_INTERMISSION, PM_DEAD, PM_DEAD_LINKED };

#define PMF_PRONE 0x1
#define PMF_DUCKED 0x2
#define PMF_PRONE_DIVE 0x4
#define PMF_JUMP_HELD 0x8
#define PMF_LADDER 0x10
#define PMF_ADS 0x20
#define PMF_BACKWARDS_RUN 0x40
#define PMF_WALKING 0x80
#define PMF_TIME_LAND 0x100
#define PMF_TIME_KNOCKBACK 0x200
#define PMF_PRONE_MOVEOVERRIDE 0x400
#define PMF_RESPAWNED 0x800
#define PMF_TIME_HARDLAND 0x2000
#define PMF_IGNORE_INPUT 0x4000
#define PMF_PRONE_BLOCKED 0x8000
#define PMF_FOLLOW 0x10000 // spectating another player: the playerstate is theirs (SpectatorClientEndFrame)
#define PMF_ARCHIVED 0x20000 // followed state from the archive (killcam)
#define PMF_PLAYING 0x40000 // in the game, dead too (ClientEndFrame); cleared for spectators (SpectatorClientEndFrame)

struct trace_s;
typedef void (*pm_trace_t)(struct trace_s *tr, const float start[3], const float mins[3], const float maxs[3],
			   const float end[3], int pass_ent, int mask);

typedef struct {
	playerstate_t *ps;
	usercmd_t cmd, oldcmd;
	int tracemask;
	float mins[3], maxs[3];
	int waterlevel, watertype;
	float xyspeed;
	pm_trace_t trace; // world + entities, capsule
	int (*pointcontents)(const float p[3], int pass_ent, int mask);
	// the server's (the client's prediction leaves them 0)
	int pmove_fixed, pmove_msec; // fixed steps of pmove_msec
	int numtouch, touchents[32]; // entities the move ran into (ClientImpacts)
	const struct pm_anim_s *anim; // the animation scripts (the server's game; NULL: none)
} pmove_t;

// the player animation scripts' states, move types, events and conditions (mp/playeranim.script)
enum { AISTATE_RELAXED, AISTATE_QUERY, AISTATE_ALERT, AISTATE_COMBAT, MAX_AISTATES };
enum {
	ANIM_MT_UNUSED, ANIM_MT_IDLE, ANIM_MT_IDLECR, ANIM_MT_IDLEPRONE, ANIM_MT_WALK, ANIM_MT_WALKBK, ANIM_MT_WALKCR,
	ANIM_MT_WALKCRBK, ANIM_MT_WALKPRONE, ANIM_MT_WALKPRONEBK, ANIM_MT_RUN, ANIM_MT_RUNBK, ANIM_MT_RUNCR, ANIM_MT_RUNCRBK,
	ANIM_MT_TURNRIGHT, ANIM_MT_TURNLEFT, ANIM_MT_CLIMBUP, ANIM_MT_CLIMBDOWN, NUM_ANIM_MOVETYPES
};
enum {
	ANIM_ET_PAIN, ANIM_ET_DEATH, ANIM_ET_FIREWEAPON, ANIM_ET_JUMP, ANIM_ET_JUMPBK, ANIM_ET_LAND, ANIM_ET_DROPWEAPON,
	ANIM_ET_RAISEWEAPON, ANIM_ET_CLIMBMOUNT, ANIM_ET_CLIMBDISMOUNT, ANIM_ET_RELOAD, ANIM_ET_CROUCH_TO_PRONE,
	ANIM_ET_PRONE_TO_CROUCH, ANIM_ET_MELEEATTACK, NUM_ANIM_EVENTTYPES
};
enum {
	ANIM_COND_WEAPONS, ANIM_COND_WEAPONCLASS, ANIM_COND_MOUNTED, ANIM_COND_MOVETYPE, ANIM_COND_UNDERHAND,
	ANIM_COND_CROUCHING, ANIM_COND_FIRING, ANIM_COND_WEAPON_POSITION, ANIM_COND_STRAFING, ANIM_COND_NUM
};
// what pmove asks of the animation scripts (game/bg_animation.c)
typedef struct pm_anim_s {
	int (*animation)(playerstate_t *ps, int state, int movetype, int is_continue);
	int (*event)(playerstate_t *ps, int event, int is_continue, int force);
	void (*condition)(int client, int cond, int value, int check_conversion);
	void (*ps_conditions)(const playerstate_t *ps, int buttons);
} pm_anim_t;

// moves ps from its command_time to cmd.server_time in steps of at most 66 ms
void Pmove(pmove_t *pm);
// ms the view height takes to reach target (down: crouching from standing)
int BG_ViewHeightLerpTime(const playerstate_t *ps, int target, int down);
void BG_AngleVectors(const float angles[3], float forward[3], float right[3], float up[3]); // NULLs allowed
void BG_AddLeanToPosition(float org[3], float yaw, float leanf, float roll, float dist);
void PmoveSingle(pmove_t *pm);

#define BG_MAX_WEAPONS 64
enum { WEAPON_READY, WEAPON_RAISING, WEAPON_DROPPING, WEAPON_FIRING, WEAPON_RECHAMBERING, WEAPON_RELOADING,
       WEAPON_RELOADING_INTERUPT, WEAPON_RELOAD_START, WEAPON_RELOAD_START_INTERUPT, WEAPON_RELOAD_END,
       WEAPON_MELEE_INIT, WEAPON_MELEE_FIRE };
#define BG_MAX_AMMO 64
enum { WEAPTYPE_BULLET, WEAPTYPE_GRENADE, WEAPTYPE_PROJECTILE };
// ps->weaponslots[]: the two primary slots take either primary kind
enum { WEAPSLOT_NONE, WEAPSLOT_PRIMARY, WEAPSLOT_PRIMARYB, WEAPSLOT_PISTOL, WEAPSLOT_GRENADE, WEAPSLOT_SMOKEGRENADE, WEAPSLOT_COUNT };
extern const char *const bg_weapon_slot_names[WEAPSLOT_COUNT];
int BG_WeaponInSlot(const playerstate_t *ps, int weapon, int follow_alt); // the slot holding weapon (or its alt chain), 0 = none
int BG_GetStackSlotForWeapon(const playerstate_t *ps, int weapon, int slot); // a stackable weapon's bar slot, 0 = none
int BG_SetWeaponForSlot(playerstate_t *ps, int slot, int weapon);
typedef struct {
	char name[64];
	char ammo_name[64], clip_name[64], alt_weapon[64], world_model[64], gun_model[64], hand_model[64];
	char view_anims[21][64]; // the view model's clips by node (1 idleAnim .. 20 adsDownAnim; 0 unused)
	char display_name[64], mode_name[64], reticle_center[64], reticle_side[64], kill_icon[64];
	char hud_icon[64], ammo_icon[64]; // cursor hints over weapons/ammo lying around
	char ads_overlay_shader[64], mode_icon[64]; // mode_icon: the HUD's fire mode picture
	// sound aliases (the cgame plays them: CG_RegisterWeapon, CG_EntityEvent)
	char fire_sound[64], last_shot_sound[64], rechamber_sound[64], reload_sound[64], reload_empty_sound[64],
	    reload_start_sound[64], reload_end_sound[64], raise_sound[64], putaway_sound[64], alt_switch_sound[64],
	    pullback_sound[64], pickup_sound[64], ammo_pickup_sound[64], proj_explosion_sound[64], projectile_sound[64];
	char note_sounds[4][64]; // noteTrackSoundA..D: played when the view model passes a notetrack of that name
	// effects (the cgame registers them: CG_RegisterWeapon 0x30034cf0)
	char view_flash_effect[64], world_flash_effect[64], shell_eject_effect[64], last_shot_eject_effect[64],
	    proj_explosion_effect[64], proj_trail_effect[64];
	char projectile_model[64];
	float projectile_dlight, projectile_color[3]; // a missile's light: radius, color (CG_Missile 0x3001b3f0)
	int rifle_bullet;
	float ads_zoom_in_frac, ads_zoom_out_frac;
	float reticle_center_size, reticle_side_size, reticle_min_ofs, hip_reticle_side_pos, ads_crosshair_in_frac,
	    ads_crosshair_out_frac, ads_zoom_fov;
	// view weapon motion: move/offset by stance (forward right up), min speeds, rates, sway (hip, ADS)
	float stand_move[3], ducked_ofs[3], ducked_move[3], prone_ofs[3], prone_move[3];
	float pos_move_rate, pos_prone_move_rate, stand_move_min_speed, ducked_move_min_speed, prone_move_min_speed;
	float ads_view_bob_mult;
	float sway[6], ads_sway[6]; // max angle, lerp speed, pitch scale, yaw scale, horiz scale, vert scale
	float sway_shellshock; // the sway's scale while shell shocked (swayShellShockScale)
	float hip_view_kick[5], ads_view_kick[5]; // recoil: pitch min, max, yaw min, max, center speed
	// the gun's aim (the crosshair and sight overlay while aiming): kick spring (pitch min, max, yaw
	// min, max, accel, speed max, speed decay, static decay), its limits (pitch, yaw), turns by stance
	// (pitch yaw roll) above the min speeds (stand, ducked, prone), idle sway
	float hip_gun_kick[8], ads_gun_kick[8], gun_max[2], ads_aim_pitch, ads_bob_factor;
	float stand_rot[3], ducked_rot[3], prone_rot[3], rot_min_speed[3], pos_rot_rate, pos_prone_rot_rate;
	float ads_idle_amount, hip_idle_amount, idle_crouch_factor, idle_prone_factor;
	int ads_overlay_reticle; // 0 none, 1 crosshair, 2 FG42, 3 Springfield, 4 Gewehr43
	float ads_overlay_width, ads_overlay_height;
	int weapon_type, weapon_class, ammo_index, clip_index, alt_weapon_index;
	int clip_size, max_ammo, melee_damage;
	// times in ms (seconds in the files)
	int fire_delay, melee_delay, fire_time, rechamber_time, rechamber_bolt_time, hold_fire_time, melee_time;
	int reload_time, reload_empty_time, reload_add_time, reload_start_time, reload_start_add_time, reload_end_time;
	int drop_time, raise_time, alt_drop_time, alt_raise_time, fuse_time, ads_trans_in_time, ads_trans_out_time,
	    ads_reload_trans_time;
	int semi_auto, bolt_action, aim_down_sight, clip_only, cook_off_hold, ads_fire, no_partial_reload,
	    segmented_reload, reload_ammo_add, reload_start_add;
	int weapon_slot, slot_stackable; // WEAPSLOT_*
	int wide_kill_icon, wide_list_icon;
	float move_speed_scale, ads_trans_in_rate, ads_trans_out_rate;
	float hip_spread_stand_min, hip_spread_ducked_min, hip_spread_prone_min, hip_spread_max, hip_spread_decay_rate,
	    hip_spread_fire_add, hip_spread_turn_add, hip_spread_move_add, hip_spread_ducked_decay, hip_spread_prone_decay;
	// the game's (server) side
	char classname[64]; // radiantName: the map entity / item name
	char loop_fire_sound[64], stop_fire_sound[64]; // turrets
	char shared_ammo_cap_name[64], use_hint_string[64], script[64];
	int start_ammo, shared_ammo_cap, damage, drop_ammo_min, drop_ammo_max;
	int explosion_radius, explosion_inner_damage, explosion_outer_damage, projectile_speed, projectile_speed_up;
	int proj_explosion_type, proj_impact_explode, two_handed, ads_trans_blend_time;
	float ads_spread;
	// turrets
	float left_arc, right_arc, top_arc, bottom_arc, accuracy, vert_turn_speed, hor_turn_speed, convergence_time,
	    max_range, anim_hor_rotate_inc, player_position_dist, ai_effective_range, ai_miss_range;
	int stance; // stand, duck, prone
	int use_hint_index; // its hint string slot (CS_HINTSTRINGS +), set by the game
	int shared_ammo_cap_index; // -1 none
} weapon_info_t;
extern int bg_ammo_clip_sizes[BG_MAX_AMMO]; // by clip index; 0: "none"
extern int bg_ammo_max[BG_MAX_AMMO];	      // by ammo index: the first weapon's maxAmmo
extern int bg_shared_ammo_caps[BG_MAX_AMMO]; // by shared cap index
extern weapon_info_t bg_weapons[BG_MAX_WEAPONS]; // index = playerstate weapon, 0 = none
extern int bg_num_weapons;
// list: configstring 7, the server's sorted weapon file names
void BG_SetupWeapons(const char *list);

// trajectories (bg_trajectory.c): the game module's and the client's
enum { TR_STATIONARY, TR_INTERPOLATE, TR_LINEAR, TR_LINEAR_STOP, TR_SINE, TR_GRAVITY, TR_GRAVITY_LOW, TR_GRAVITY_LINEAR, TR_STATIONARY_8, TR_ACCELERATE, TR_DECELERATE };
typedef struct {
	int type, time, duration;
	float base[3], delta[3];
} trajectory_t;
float G_VectorNormalize2(const float v[3], float out[3]); // VectorNormalize2 0x20013a60
void BG_EvaluateTrajectory(const trajectory_t *tr, int time, float result[3]);
void BG_EvaluateTrajectoryDelta(const trajectory_t *tr, int time, float result[3]);
