// libcod1 engine: a player's body angles (legs, torso) and the bone controllers they drive. See
// cg_player.c.
#pragma once
#include "bg.h"
#include "dobj.h"

typedef struct { // kept per player between frames
	float legs_yaw, torso_yaw, torso_pitch;
	int legs_yawing, torso_yawing, torso_pitching;
	int movetype; // the movetypes of the last legs clip that had any (ci+0x410)
} player_angles_t;

typedef struct { // from its entityState
	int eflags, legs_anim; // legs_anim: the index (toggle off)
	float angles[3];       // view pitch yaw roll (the trajectory's)
	float movement_dir;    // angles2[1]
	float leanf, torso_height, torso_pitch, waist_pitch; // leanf, fTorsoHeight, fTorsoPitch, fWaistPitch
} player_pose_t;

// swings the legs and torso toward the view (CG_PlayerAngles 0x300040e0) over frametime ms
void CG_PlayerAngles(player_angles_t *a, const player_pose_t *p, int frametime);
// tag_origin and the spine/neck/head controllers (BG_Player_DoControllers); returns how many.
// The entity itself is drawn at the view yaw only (*yaw).
int CG_PlayerControllers(const player_angles_t *a, const player_pose_t *p, dobj_ctrl_t *out, float *yaw);

// ---- the first-person weapon's motion (CG_CalculateWeaponPosition 0x30036990)
typedef struct { // kept between frames
	float last_angles[2]; // the view angles of the last frame
	float sway_angles[2], sway_pos[2]; // pitch yaw; right up
	float move[3]; // forward right up, eased toward its target
	int started;
} view_motion_t;

// offset (forward right up from the eye) and angle offsets (pitch yaw) of the view weapon
// recoil, the view kick: CG_FireWeapon starts it for the player whose view it is (0x30038850),
// each frame springs it back (0x300328b0); the engine adds the angles to the usercmd's (syscall 0x56)
typedef struct {
	float avel[3], angles[3]; // pitch yaw roll, degrees per second and degrees
	int seed, time;
} view_kick_t;
void CG_ViewKickFire(view_kick_t *k, const weapon_info_t *w, float weapon_pos_frac);
void CG_ViewKickFrame(view_kick_t *k, int msec, const weapon_info_t *w, float weapon_pos_frac); // w NULL: no weapon

// the gun's aim (0x30012bf0): pitch yaw roll offsets from the view where the gun points; while
// aiming, the crosshair and the sight overlay go where that is on screen. Kept between frames
typedef struct {
	float move_rot[3]; // eased toward the stance's *Rot by the speed
	float idle;	   // eased toward the stance's idle factor
	float kick_pos[3], kick_vel[3]; // the gun kick spring (pitch, yaw)
} gun_aim_t;
void CG_GunKickFire(gun_aim_t *g, view_kick_t *k, const weapon_info_t *w, float weapon_pos_frac);
// idle_time: the time less the playerstate's deltaTime; dt seconds; sway_angles the view weapon's
void CG_GunAim(gun_aim_t *g, const playerstate_t *ps, const weapon_info_t *w, int time, int idle_time, float dt,
	       float xyspeed, const float sway_angles[2], float out[3]);
void CG_GunAimClear(gun_aim_t *g);
void CG_DamageKickGun(const playerstate_t *p, int time, float angles[3]); // the damage kick on the gun's aim (cg_hud.c)

void CG_ViewWeaponMotion(view_motion_t *m, const playerstate_t *ps, const weapon_info_t *w, int time, int frametime,
			 float offset[3], float angles[2]);
float CG_XYSpeed(const playerstate_t *ps, int time); // cg.xyspeed: the bob's and the gun's
// the first-person eye (CG_OffsetFirstPersonView 0x30032ae0 after the damage kick): view height,
// bob, landing, step, lean; the landing and step events set what they need
void CG_OffsetFirstPersonView(const playerstate_t *ps, int time, float org[3], float ang[3]);
void CG_Landing(int time, int parm, int damage);
void CG_ClearViewBob(void); // a new gamestate
void CG_Step(int time, int parm);
float CG_LandGunDip(int time);
// earthquakes (0x30017dd0, 0x30017f00): start one; shake the view angles, eye: this frame's view origin
void CG_Earthquake(float scale, int duration, float radius, const float origin[3], int time);
void CG_EarthquakeView(const float eye[3], float angles[3], int time);

// shell shock (cg_shock.c)
void CG_InitShock(void);
int CG_RegisterShock(int slot, const char *name); // scripts/<name>.shock; 0 if missing or incomplete
void CG_ShockFrame(const playerstate_t *ps, int time); // ps: the snapshot's (NULL: none)
void CG_ShockView(float angles[3]);		       // the view kick
float CG_ShockSensitivity(void);
float CG_ShockSwayScale(const weapon_info_t *w, int time);
void CG_ShockScreen(int time); // the screen blend, before the frame's R_RenderView
