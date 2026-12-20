// libcod1 engine: network layer (CoD 1.1 protocol 1). See docs/net.md.
#pragma once
#include "bg.h"
#include "dobj.h"
#include <stdint.h>

// huffman.c
void Huff_Init(void);
int Huff_EncodeBlock(const uint8_t *in, int len, uint8_t *out, int max);	 // static tree, no prefix
int Huff_DecodeBlock(const uint8_t *in, int len, uint8_t *out, int max);	 // until input runs out
int Huff_CompressAdaptive(const uint8_t *in, int len, uint8_t *out, int max); // connect packet
int Huff_DecompressAdaptive(const uint8_t *in, int len, uint8_t *out, int max);

// net.c
#define PORT_SERVER 28960
#define FRAGMENT_BIT 0x80000000u
#define FRAGMENT_SIZE 1300

typedef struct {
	uint32_t ip; // network order
	uint16_t port; // network order
} netadr_t; // ip 0: a test client (NA_BOT), port its number

typedef struct {
	netadr_t remote;
	int qport;
	int server; // the server's end (Netchan_SetupServer)
	uint32_t incoming_sequence, outgoing_sequence;
	uint32_t fragment_sequence;
	int fragment_length;
	uint8_t fragment_buffer[32768];
	int unsent, unsent_start, unsent_length; // a server message going out a fragment at a time
	uint8_t unsent_buffer[16384];
} netchan_t;

void NET_Open(void); // the UDP socket (SDL3_net), once
int NET_StringToAdr(const char *s, netadr_t *a);
const char *NET_AdrToString(netadr_t a);
int NET_CompareAdr(netadr_t a, netadr_t b);
void NET_SendPacket(netadr_t to, const void *data, int len);
int NET_GetPacket(netadr_t *from, uint8_t *buf, int size); // -1: nothing
void NET_OutOfBandPrint(netadr_t to, const char *fmt, ...) PRINTF(2, 3);
void NET_OutOfBandData(netadr_t to, const uint8_t *data, int len);
void Netchan_Setup(netchan_t *c, netadr_t adr, int qport);
void Netchan_SetupServer(netchan_t *c, netadr_t adr, int qport);
int NET_OpenServer(int port); // the server's socket
int NET_GetServerPacket(netadr_t *from, uint8_t *buf, int size);
void NET_ServerOutOfBandPrint(netadr_t to, const char *fmt, ...) PRINTF(2, 3);
void Netchan_TransmitNextFragment(netchan_t *c);
void Netchan_Transmit(netchan_t *c, const uint8_t *data, int len);
int Netchan_Process(netchan_t *c, const uint8_t *pkt, int len, uint8_t *out, uint32_t *seq);

// net_scramble: Quake 3's netchan XOR; key string wraps at its end, '%' and bytes > 127 count as '.'
void Net_Scramble(uint8_t *data, int len, int key, const char *s);

// ui_servers.c: the client's server lists
void LAN_Init(void); // commands, cvars, servercache.dat
// a connectionless packet from anyone ("infoResponse", "getserversResponse"); 1: taken
int LAN_Packet(netadr_t from, const uint8_t *pkt, int len);
void NET_Broadcast(int port, const char *text); // an out-of-band text to the LAN

// cl_main.c
void CL_Init(void);
void CL_MapLoading(void); // a map started on our own server: connect to it
void SV_Init(void); // sv_init.c: map, devmap
void SV_Frame(int msec); // sv_main.c
int SV_Running(void);
void SV_Shutdown(const char *msg); // sv_main.c 0x459600
// cl_input.c
void CL_InitInput(void);
void CL_MouseMove(float dx, float dy);
void CL_SetSensitivity(float scale);	     // the cgame's sensitivity scale (zoom, shell shock)
void CL_SetMaxViewSpeeds(float pitch, float yaw); // degrees a second, 0: none (shell shock)
void CL_SetStunned(int on);		     // shell shocked: wbuttons 0x04
void CL_CreateCmd(usercmd_t *c, int server_time, const playerstate_t *ps); // ps: NULL before a snapshot
void CL_SetAngleDelta(const float delta[3]); // the cgame's angles added to the usercmd's (syscall 0x56: recoil)
void CL_ResetStance(void); // cl_stance 0, cl_run 1 (the cgame on a respawn)
void CL_Frame(int msec);
void CL_FrameTimes(char *out, size_t size); // the last CL_Frame: ms per step (hitch reports)
void CL_Drop(const char *message); // back to the menu with the message
int CL_Active(void); // connecting or connected
int CL_InGame(void);
int CL_TimeDemo(void); // playing a demo back uncapped (benchmark): the frame loop skips the fps cap
float CL_Fov(void);
int CL_TurretWeapon(void); // the weapon of the turret we're on, 0 when none // the view's horizontal fov at 4:3 (cg_fov, the sights' zoom, a mounted gun)
void CL_HeadIcons(const float view_origin[3], const float view_angles[3]); // the players' head sprites
int CL_KeyEvent(int key); // a key down in a game, before its binding: 1 when the cgame took it // a snapshot and a map: the view follows the player
// the UI's connect screen (uiClientState_t): the state as the original numbers it (0 none or in
// the game, 1 awaiting connection, 2 awaiting challenge, 3 connected, 4 loading), the server as
// typed, the packets sent in this state, the server's last print
int CL_ConnectState(const char **server, int *packets, const char **message);
void CL_InputEvent(uint64_t us); // an input event's time (Sys_Micros) for cl_netdebug's latency
// the latest snapshot's eye position and view angles, and the map; 0 without a snapshot
int CL_GetView(float origin[3], float angles[3], char *map, int map_size);
const char *CL_ConfigString(int i); // "" when unset
int CL_ServerTime(void);
// the newest snapshot's HUD elements: the archived ones, then the current ones
#include "snapshot.h"
int CL_HudElems(hudelem_wire_t *out, int max);
// the scoreboard: the server's "b" command (scores, pings, deaths per client) and team scores
typedef struct {
	int client, score, ping, deaths, team, icon; // team from the client states, icon: status icon (cs 20 + n)
} cl_score_t;
typedef struct {
	int num, team_score[4]; // [1] axis, [2] allies; -9999: none
	cl_score_t rows[64];
} cl_scores_t;
const cl_scores_t *CL_Scores(void);
int CL_ShowScores(void); // the board is up (+scores held, or at intermission)
void CL_RequestScores(void); // sends "score"
void CL_AddReliableCommand(const char *cmd);
const char *CL_ClientName(int client); // "" when not present
int CL_ClientNum(void);
int CL_ClientTeam(int client); // 0 when not present
int CL_RealTime(void); // the client's clock, ms
const char *CL_ServerAddress(void); // "ip:port" // the client's estimate of the server's clock, ms
// for the bot (cl_bot.c): our predicted playerstate and team (NULL before the first snapshot)
const playerstate_t *CL_ViewPlayerState(void); // ours, or the followed player's
const playerstate_t *CL_Self(int *team);
// the other players in the newest snapshot: entity number, team, feet origin
typedef struct {
	int num, team, eflags;
	float origin[3], yaw;
} cl_player_t;
int CL_Players(cl_player_t *out, int max);
// the compass: the newest snapshot's playerstate (not the predicted one), its objectives, and an
// entity's origin there (0 when absent)
int CL_CDKeyValidate(const char *key, const char *sum); // sum NULL: any 16 characters pass
void CL_GetCDKey(char key[17], char sum[5]);
void CL_SetCDKey(const char *key, const char *sum); // main/codkey if it validates
const playerstate_t *CL_SnapPlayerState(void); // NULL before the first snapshot
void CL_SoundFrame(const float origin[3], const float angles[3]); // the frame's sounds in a game (listener at the view)
void CL_EffectsFrame(const float origin[3], const float angles[3]); // muzzle flashes, looping effects, then every effect into the scene
typedef struct {
	int state;
	float origin[3];
	int ent, team, icon;
} cl_objective_t;
void CL_Objectives(cl_objective_t out[16]);
int CL_EntityOrigin(int ent, float out[3]);
// the entity a line hits (CG_Trace: world then the snapshot's solids, pass skipped); ENTITYNUM_NONE/WORLD
int CL_TraceEntity(const float start[3], const float end[3], int pass, int mask);
void CL_EscapeMenu(void); // Escape in a game with nothing up: g_scriptMainMenu
int CL_CurrentWeapon(void); // the weapon the client has selected (cg.weaponSelect)
void CL_BotCmd(usercmd_t *c); // cl_bot 1: the bot's input instead of ours
// brush entities of the newest snapshot (doors, script_brushmodels): inline model, origin, angles
int CL_BrushEntities(int *models, float (*origins)[3], float (*angles)[3], int max);
// xmodel entities of the newest snapshot (script_models, items, missiles)
typedef struct {
	int num; // the entity
	const char *model;
	float origin[3], angles[3];
} cl_model_t;
int CL_ModelEntities(cl_model_t *out, int max);
// players and their corpses: models sharing one skeleton, posed by an anim tree
typedef struct {
	const char *models[8], *tags[8]; // tags[i]: the bone models[i] hangs from, "" by bone names
	int num_models;
	const struct xanim_tree_s *tree; // its pose (NULL: the base pose)
	float origin[3], angles[3], lighting_origin[3];
	dobj_ctrl_t ctrls[12]; // body angles (cg_player.c)
	int num_ctrls;
	int ent; // the entity it draws (the view weapon: the player whose view it is)
} cl_dobj_t;
int CL_PlayerEntities(cl_dobj_t *out, int max);
// the first-person weapon (hands + gun) at the view; 0 when none is drawn
int CL_ViewWeapon(cl_dobj_t *out, const float view_origin[3], const float view_angles[3]);
// while aiming down a sight: the gun's aim offsets from the view (pitch yaw roll), else 0
int CL_GunAim(float angles[3]);
