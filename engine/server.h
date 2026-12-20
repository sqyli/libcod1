// libcod1 engine: the server (Q3's server.h). Layout and behaviour follow CoDMP.exe 1.1 (server_mp/*
// in the Mac 1.3 dump); SP's differences are noted where they come up.
#pragma once
#include "common.h"
#include "msg.h"
#include "net.h"
#include "bg.h"
#include "snapshot.h"
#include "g_public.h"
#include <stddef.h>
#include <stdint.h>


// the parts of the game's entity (gentity_t, MP 1.1) the engine reads and writes: the start of
// entityState_t (offsets as the delta fields, netfields.h) and entityShared_t (SV_LinkEntity 0x45ece0)
typedef struct {
	int32_t number;              // 0x00 s.number
	uint8_t s_pad0[0x8c - 0x04];
	int32_t index;               // 0x8c s.index: an inline model's number for brush models
	uint8_t s_pad1[0x9c - 0x90];
	int32_t solid;               // 0x9c s.solid: the box packed, 0xffffff for brush models
	uint8_t s_pad2[0xf0 - 0xa0];
	int32_t linked;              // 0xf0 r.linked
	int32_t svflags;             // 0xf4 r.svFlags
	int32_t single_client;       // 0xf8
	int32_t bmodel;              // 0xfc r.bmodel
	float mins[3], maxs[3];      // 0x100
	int32_t contents;            // 0x118 (cm_entity_t from here)
	float absmin[3], absmax[3];  // 0x11c
	float current_origin[3];     // 0x134
	float current_angles[3];     // 0x140
	int32_t owner_num;           // 0x14c r.ownerNum: traces from it pass through this one
} sv_gentity_t;

// a client slot (client_t, 0x5a8fc bytes in the original; ours keeps what the server uses)
enum { CS_FREE, CS_ZOMBIE, CS_CONNECTED, CS_PRIMED, CS_ACTIVE };
#define SV_RELIABLE_COMMANDS 64
#define SV_MAX_CLIENTS 64

typedef struct {
	int state;
	char userinfo[MAX_INFO_STRING];
	char name[32];                     // userinfo's, for messages
	netchan_t chan;
	int challenge;
	struct {
		char text[MAX_STRING_CHARS];
		int time, reliable; // 0: may be dropped when the queue is full (cmdType)
	} cmds[SV_RELIABLE_COMMANDS];      // server commands, by sequence & 63
	int reliable_sequence, reliable_acknowledge, reliable_sent;
	int message_acknowledge;           // the client's last snapshot received
	int last_client_command;           // the client's commands, the last run
	char last_client_command_string[MAX_STRING_CHARS]; // the server -> client scramble's key text
	int server_id;                     // the one in its last message
	int gamestate_message_num, delta_message;
	usercmd_t last_usercmd;
	int next_reliable_time, last_packet_time, last_connect_time, next_snapshot_time, timeout_count;
	int rate, snapshot_msec, rate_delayed, send_as_active;
	int ping; // SV_CalcPings 0x45acb0: 999 without acknowledged snapshots
	int bot;  // a test client (0x5a8f4): no server commands, no timeouts
	int pure_authentic; // 0x528ac: its "cp" unchecked 0 (reset with each gamestate), good 1, bad 2
	struct { // a download (0x10a64): a window of 8 blocks of 2048 bytes
		char name[64];
		struct SDL_IOStream *f;
		int size, count, client_block, current_block, xmit_block, eof, send_time;
		uint8_t *block[8];
		int block_size[8];
	} dl;
	const char *drop_reason;           // a drop delayed to the next message (SV_DelayDropClient)
	uint16_t script_pers;              // the game's per-client script array (ClientConnect's second argument)
	snapshot_t *frames;                // PACKET_BACKUP, by netchan sequence & 31
	int frame_sent[PACKET_BACKUP], frame_acked[PACKET_BACKUP], frame_size[PACKET_BACKUP];
} sv_client_t;

typedef struct {
	netadr_t adr;
	int challenge, time, ping_time, first_time, first_ping, connected;
} sv_challenge_t;

typedef struct {
	int running;
	int server_id; // sv_serverid: the gamestate's; the low nibble counts map_restarts
	int checksum_feed;
	int snap_flag_server_bit; // flips at each map start and map_restart (snapshot flag 4)
	entity_wire_t baselines[MAX_GENTITIES];
	sv_client_t clients[SV_MAX_CLIENTS];
	int max_clients; // sv_maxclients at the map start
	sv_challenge_t challenges[1024];
	char *configstrings[MAX_CONFIGSTRINGS]; // never NULL while running
	// the game module's entity/client arrays (LocateGameData, syscall 24); in the 32-bit rig
	// these point into the game DLL's memory, later into our own arrays
	void *gentities;
	int num_entities, gentity_size;
	void *gclients;
	int gclient_size;
	int time; // svs.time (0x16b2aa4): goes on across maps
	int time_residual; // 0x16515b0
	int next_heartbeat_time; // 0x16b2af4; -9999999: at the next frame
	int frame_count; // 0x163a218
	int in_frame; // 0x14073d8: inside the game's frame
	int restarted; // a map_restart ran this frame (0x16515a8 == com_frameTime)
	int loading;   // SpawnServer before the game state (0x16515a0 != 2, no map_restart): configstrings not sent
	int archive; // SetArchive (0x458640): keep the killcam archive (sv_snapshot.c)
} server_t;

extern server_t sv;

// sv_init.c
void SV_Map_f(void);
void SV_MapRestart_f(void);
void SV_SetConfigstring(int index, const char *value);
void SV_GetConfigstring(int index, char *buf, int size);
const char *SV_GetConfigstringConst(int index);
void SV_SetCvarConfigstrings(void);

// sv_game.c
void SV_InitGameProgs(int savepersist);
void SV_ShutdownGameProgs(void);
void SV_InitGameVM(int restart, int savepersist);
void SV_RestartGameProgs(int savepersist);
extern const game_export_t *game; // the running game module
struct xmodel_s *SV_XModelGet(const char *path); // "xmodel/<name>", loaded once; DEFAULT when missing
void SV_GetConfigstring(int index, char *buf, int size);

// sv_ccmds.c
void SV_AddOperatorCommands(void);

// sv_main.c
void SV_RunGameFrame(void);
void SV_CalcPings(void);
void SV_Frame(int msec);
void SV_MasterHeartbeat(const char *name);
void SV_KillServer_f(void);
void SV_CloseDownload(sv_client_t *cl);
void SV_SendServerCommand(sv_client_t *cl, int reliable, const char *fmt, ...) PRINTF(3, 4);

// sv_client.c
void SV_PacketEvent(netadr_t from, uint8_t *data, int len);
void SV_DropClient(sv_client_t *cl, const char *reason);
void SV_CloseDownload(sv_client_t *cl);
void SV_WriteDownloadToClient(sv_client_t *cl, msg_t *m);
void SV_SendClientSnapshot(sv_client_t *cl);
void SV_Heartbeat_f(void);
void SV_GameCompleteStatus_f(void);
void SV_StatusPacket(netadr_t to, int complete);
#define HEARTBEAT_SOON -9999999
void SV_SendClientGameState(sv_client_t *cl);
void SV_UserinfoChanged(sv_client_t *cl);
int SV_ClientNum(const sv_client_t *cl);
void SV_ClientEnterWorld(sv_client_t *cl, const usercmd_t *cmd);
int SV_AddTestClient(void);
void SV_FreeClientScriptPers(void);
void SV_BotFrame(void);

// sv_snapshot.c
void SV_CreateBaseline(void);
void SV_SendClientMessages(void);
void SV_SendMessageToClient(msg_t *msg, sv_client_t *cl);
void SV_GentityToWire(const void *es, entity_wire_t *w);
void SV_ArchiveReset(void);
void SV_ArchiveSnapshot(void);
int SV_GetArchivedPlayerState(int n, int *t, void *ps);
sv_gentity_t *SV_GentityNum(int num);

// sv_dobj.c: the game's model list entry (DObjModel_s: 12 bytes in the 32-bit game)
typedef struct {
	const struct xmodel_s *model;
	const char *bone; // the base model's bone it hangs at, NULL/"" for none
	int16_t ignore_collision;
} sv_dobj_model_t;
void SV_DObjCreate(const sv_dobj_model_t *models, int n, void *tree, int entnum, uint16_t notify_obj);
void SV_DObjInitServerTime(int entnum, float dtime);
int SV_DObjUpdateServerTime(int entnum, float dtime, int notify);
int SV_DObjExists(int entnum);
void SV_DObjDisplayAnim(int entnum); // g_dumpAnims
void SV_DObjDebugBoxes(int entnum); // g_debugLocDamage's hit boxes (a no-op for now)
void SV_DObjFree(int entnum);
void *SV_DObjTree(int entnum);
int SV_DObjLinkBox(const sv_gentity_t *ent, float mins[2], float maxs[2]);
int SV_DObjCreateSkelForBones(int entnum, const uint32_t bits[4]);
int SV_DObjCreateSkelForBone(int entnum, int bone);
void SV_DObjGetHierarchyBits(int entnum, int bone, uint32_t bits[4]);
void SV_DObjCalcAnim(int entnum, const uint32_t bits[4]);
void SV_DObjCalcSkel(int entnum, const uint32_t bits[4]);
int SV_DObjNumBones(int entnum);
int SV_DObjGetBoneIndex(int entnum, const char *name);
float *SV_DObjGetMatrixArray(int entnum);
void *SV_DObjGetRotTransArray(int entnum);
uint32_t *SV_DObjSkelMasks(int entnum);
int SV_DObjModelLayout(int entnum, int m, int *attach);
int SV_DObjSetRotTransIndex(int entnum, const uint32_t bits[4], int bone, int control);
typedef struct { // the bone trace's result (0x482750), in model space
	float fraction; // in: the best so far
	int surface_flags;
	float normal[3];
	uint16_t part_name, part_group; // the bone's name (a script string), its hit location class
	uint8_t startsolid, allsolid;
} sv_hit_t;
int SV_DObjHasContents(int entnum, int mask);
void SV_DObjBounds(int entnum, float mins[3], float maxs[3]);
void SV_DObjTraceModels(int entnum, const float start[3], const float end[3], int mask, sv_hit_t *res);
void SV_DObjTraceBones(int entnum, const float start[3], const float end[3], const uint8_t *priority, sv_hit_t *res);

// sv_world.c
void SV_ClearWorld(void);
int SV_EntityVisible(int num, int area, const uint8_t *pvs);
int SV_EntityClusters(int num);
void SV_LinkEntity(sv_gentity_t *ent);
void SV_UnlinkEntity(sv_gentity_t *ent);
void SV_SetBrushModel(sv_gentity_t *ent);
struct trace_s;
int SV_PointContents(const float p[3], int pass_entity, int mask);
int SV_InSnapshot(const float point[3], int num);
int SV_InPVS(const float p1[3], const float p2[3]);
void SV_AdjustAreaPortalState(sv_gentity_t *ent, int open);
int SV_GetEntityToken(char *buf, int size); // the map's entity string, a token at a time; 0 at its end
int SV_SightTraceToEntity(const float start[3], const float mins[3], const float maxs[3], const float end[3], int num,
			  int mask);
int SV_EntityContact(const float mins[3], const float maxs[3], const sv_gentity_t *ent, int capsule);
// locational: players' hit boxes by the priority table (LocationalTrace); static_models: the
// map's misc_models too
void SV_Trace(struct trace_s *results, const float start[3], const float mins[3], const float maxs[3], const float end[3],
	      int pass_entity, int mask, int capsule, int locational, const uint8_t *priority, int static_models);

_Static_assert(offsetof(sv_gentity_t, linked) == 0xf0, "entityShared_t");
_Static_assert(offsetof(sv_gentity_t, contents) == 0x118, "r.contents");
_Static_assert(offsetof(sv_gentity_t, current_angles) == 0x140, "r.currentAngles");
_Static_assert(offsetof(sv_gentity_t, owner_num) == 0x14c, "r.ownerNum");
_Static_assert(sizeof(usercmd_t) == 24, "usercmd_t: the game's 24 bytes (GetUsercmd)");
