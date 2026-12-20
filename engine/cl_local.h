// libcod1 engine: the client's shared state and helpers between cl_main.c (connection, parsing,
// prediction, the frame), cg_ents.c (players, anims, head icons, the view weapon) and
// cg_events.c (sounds, effects, marks, tracers, recoil, entity events). Not for other files.
#pragma once
#include "bg.h"
#include "cg_player.h"
#include "bytedirs.h"
#include "cm.h"
#include "common.h"
#include <SDL3/SDL_iostream.h>
#include <SDL3/SDL_stdinc.h>
#include <SDL3/SDL_timer.h>
#include "fx.h"
#include "http.h"
#include "keys.h"
#include "con.h"
#include "cg_hud.h"
#include "localize.h"
#include "msg.h"
#include "net.h"
#include "renderer.h"
#include "ui_menu.h"
#include "snapshot.h"
#include "snd.h"
#include "xanim.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define MAX_RELIABLE_COMMANDS 64
#define CLC_MOVE 0
#define CLC_MOVE_NO_DELTA 1
#define CLC_CLIENT_COMMAND 2
#define CLC_EOF 3

#define CMD_BACKUP 64 // usercmd ring, power of 2
#define MAX_PACKET_USERCMDS 32

enum { CA_DISCONNECTED, CA_CHALLENGING, CA_CONNECTING, CA_CONNECTED, CA_PRIMED };

// configstrings
#define CS_AMBIENT 3
#define CS_WEAPONFILES 7
#define CS_HEADICONS 28 // precacheHeadIcon's materials: iHeadIcon n at CS_HEADICONS + n
#define CS_TAGS 108 // tag n (1..31) at CS_TAGS + n (G_TagIndex)
#define CS_SOUNDALIASES 524 // sound n (1..255): G_SoundAliasIndex
#define CS_EFFECT_NAMES 780 // effect n (1..63): G_EffectIndex
#define CS_EFFECT_TAGS 844  // playFxOnTag's: the effect in two digits, then the tag
#define CS_SHELLSHOCKS 1100 // precacheShellShock's name n (1..15) at CS_SHELLSHOCKS + n

// entity types (entityState eType)
#define ET_GENERAL 0
#define ET_PLAYER 1
#define ET_PLAYER_CORPSE 2
#define ET_ITEM 3
#define ET_MISSILE 4
#define ET_SCRIPTMOVER 8
#define ET_SOUND_BLEND 9
#define ET_LOOP_FX 10
#define ET_TURRET 11
#define ET_EVENTS 12

// entity flags (eFlags)
#define EF_DEAD 0x1
#define EF_NONSOLID_BMODEL 0x2
#define EF_TELEPORT_BIT 0x8 // toggled by the server on a teleport: no lerp across it
#define EF_CAPSULE 0x10
#define EF_CROUCHING 0x20
#define EF_PRONE 0x40
#define EF_NODRAW 0x100
#define EF_CORPSE_POSE 0x800 // a new corpse takes on its client's anims (cloneplayer at death)
#define EF_MOUNTED 0xc000

// player_fields indexes, solid and contents values
#define PS_PM_FLAGS 12 // "pm_flags"
#define PS_WEAPON 46 // "weapon"
#define PS_DELTA_TIME 86 // "deltaTime"
#define SOLID_BMODEL 0xffffff // entityState solid: an inline brush model, else a packed box
#define CONTENTS_BODY 0x2000000

typedef struct {
	int state;
	netadr_t server;
	int challenge, qport;
	int resend_ms, keepalive_ms, quit_after_disconnect;
	netchan_t chan;
	uint32_t server_message_sequence; // last received
	int server_command_sequence;	  // last received reliable server command
	char server_commands[MAX_RELIABLE_COMMANDS][MAX_STRING_CHARS];
	int reliable_sequence, reliable_acknowledge; // our reliable commands, last acked by the server
	char reliable_commands[MAX_RELIABLE_COMMANDS][MAX_STRING_CHARS];
	// gamestate
	char *configstrings[MAX_CONFIGSTRINGS];
	entity_wire_t baselines[MAX_GENTITIES];
	uint8_t baseline_present[MAX_GENTITIES]; // sent in the gamestate (a demo writes them again)
	int client_num, checksum_feed, server_id;
	int server_time;		     // estimate of the server's clock (time sync below)
	int realtime, time_delta, time_set; // server_time = realtime + time_delta once synced
	int extrapolated; // a frame's time reached the newest snapshot since the last one came
	usercmd_t cmds[CMD_BACKUP];	     // one per frame; cmd_number is the newest
	int cmd_number, sent_cmd_number;
	int last_packet; // cl.realtime of the server's last sequenced packet
	char server_message[MAX_STRING_CHARS]; // its last "print" while connecting (the connect screen)
	char server_name[256];			// as given to connect
	int connect_packets;			// getchallenge/connect sent in this state
	struct {
		int cmd_number, realtime;
	} out[32]; // the last move packets (CL_WritePacket's outPackets)
	int num_out;
	// prediction: the origin each command led to in the latest run, to check against snapshots
	int pred_time[CMD_BACKUP];
	float pred_origin[CMD_BACKUP][3];
	playerstate_t predicted;
	int predicted_valid, map_loaded;
	int pred_checks, pred_misses;
	float pred_max_error;
	snapshot_t snapshots[PACKET_BACKUP];
	snapshot_t *snap, *prev_snap; // latest valid, the one before
	// the cgame's (CG_ProcessSnapshots): the snapshot shown, the last at or before the time (cg.snap:
	// the entities' state, their events once it is reached), and the one after it (cg.nextSnap:
	// its pre-events); cg_num tells when the ring overwrote it
	snapshot_t *cg_snap, *cg_next;
	int cg_num;
	int snapshots_received;
	// players' anim trees and their legs/torso lerp frames (the cgame's clientInfo: by entity, a
	// client's at its number, a corpse's at its own), the gun hand from their notetracks
	xanim_tree_t *trees[MAX_GENTITIES];
	struct lerp_frame_s {
		int value; // legsAnim/torsoAnim as last set (toggle included)
		int anim;  // its clip, 0 none
		int blend; // ms
		float old_origin[3], rate; // legs speed: per snapshot, over the clip's move speed
		int old_time;
	} lerp[MAX_GENTITIES][2];
	int gun_left[MAX_GENTITIES]; // the weapon in tag_weapon_left (clientInfo gunHandLeft)
	player_angles_t body[MAX_GENTITIES]; // players' legs/torso swing
	int body_time;
	cl_scores_t scores;
	int show_scores;
	int weapon_select; // cg_weaponSelect: what every command asks for (the server's at a respawn); kept while a ladder puts the weapon away
	int restarted; // a map_restart: the next snapshot is a respawn
	int respawns; // counts CG_Respawn: the view weapon starts over (1.2: no reload anim after a respawn)
	int timedemo; // playing a demo back as fast as possible (one snapshot interval per frame)
} client_t;
extern client_t cl;
// cl_demo.c
typedef struct {
	SDL_IOStream *rec; // recording
	int waiting;	   // recording: no message written until a snapshot that isn't a delta (asked for)
	uint8_t *data;	   // playing: the file
	int size, pos, playing;
	int timedemo_frames, timedemo_base; // timedemo: frames since the first snapshot, its server time
	Uint64 timedemo_start;
} demo_t;
extern demo_t demo;
void CL_DemoInit(void);					// the commands
void CL_DemoWrite(int seq, const uint8_t *data, int len); // a received message, while recording
void CL_DemoStopRecord(void);
void CL_DemoFrame(void);				 // playing: the next messages
void CL_ParseServerMessage(uint8_t *data, int len, uint32_t seq); // cl_main.c
void CL_Disconnect_f(void);				       // cl_main.c: disconnect, the main menu after
// cl_download.c
void CL_InitDownloads(void);	     // the gamestate's paks to fetch, else the cgame starts
void CL_ParseDownload(msg_t *m);     // svc_download
void CL_DownloadFrame(void);	     // HTTP transfers, each frame
void CL_AbortDownload(void);	     // disconnecting
void CL_CheckUserinfo(void);	     // changed userinfo to the server, each frame
int CL_TakeDownloaded(void);	     // 1 once after files were fetched
void CL_DownloadsComplete(void);     // cl_main.c: all fetched, the cgame starts
int CL_DemoPlaying(void);
#define FIRST_FIXED_ITEM 65 // items 65..69: grenades and health, models and pickup sounds fixed in the cgame
extern const char *const fixed_item_sounds[5];
extern int rollbacks; // cl_netdebug: frames a drawn player stepped back

// shared helpers (cl_main.c, cg_ents.c, cg_events.c)
int efield(const char *name);
float efloat(const entity_wire_t *e, int i);
void entity_lerp(const entity_wire_t *e, int i, const char *tr, float out[3]);
void evaluate_trajectory(const entity_wire_t *e, const char *tr, int at, float out[3]);
void turret_aim(int i, float out[2]);
void out_of_ammo(int weapon);
void CL_FreeAnimTrees(void); // every client tree (a new gamestate)
void damage_events(const snapshot_t *s, const snapshot_t *prev);
// a snapshot's entity events (pre 0, at the transition to it) or pre-events (pre 1, as it becomes the next)
void entity_events(const snapshot_t *s, const snapshot_t *prev, int pre);
void CG_ResetEntities(const snapshot_t *next, const snapshot_t *cur); // players' and corpses' anims, as next becomes the next
void CL_ProcessSnapshots(void); // the cgame's snapshot shown and next at cl.server_time, their events
void play_sound(const char *name, int ent, const float origin[3]);
void CG_LoadVoiceChats(void);	     // cg_voice.c: mp/axis_chat.voice, mp/allies_chat.voice
void CG_VoiceChat(int mode);	     // the server commands j/k/l (all, team, tell), tokenized
const char *CG_VoiceIcon(int client); // a speaker's head icon while it lasts, NULL none
int third_person(void);
int sound_entity(int ent, float origin[3], float axis[3][3]);
void fxinfo_f(void);
void start_ambient(void);
void register_effects(void);
void playerstate_events(void);
const float *view_kick_frame(void);
extern gun_aim_t gun_aim; // the gun's aim state (cg_events.c: shots kick it)
int anim_debug(void);
void snapshots_around(int time, const snapshot_t **from, const snapshot_t **to);
