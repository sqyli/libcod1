// libcod1 engine: snapshots (svc_snapshot), CoD 1.1 wire format. See snapshot.c.
#pragma once
#include "msg.h"

#define PS_FIELDS ((int)(sizeof player_fields / sizeof *player_fields))
#define CLIENT_FIELDS ((int)(sizeof client_fields / sizeof *client_fields))
#define MAX_CLIENTS 64
#define MAX_OBJECTIVES 16
#define MAX_HUDELEMS 31
#define HUDELEM_FIELDS 28 // objective_fields[6..33]
#undef ENTITYNUM_NONE // cm.h has it as 1023, the same
#define ENTITYNUM_NONE (MAX_GENTITIES - 1)
#define PACKET_BACKUP 32

typedef struct {
	int state; // 3 bits
	int f[6];  // objective_fields[0..5]: origin[3], icon, entNum, teamNum
} objective_wire_t;

typedef struct {
	int f[HUDELEM_FIELDS];
} hudelem_wire_t;

typedef struct {
	int f[103]; // player_fields order
	int stats[6];
	int16_t ammo[64], ammoclip[64];
	objective_wire_t objectives[MAX_OBJECTIVES];
	int hud_count[2]; // archived, current
	hudelem_wire_t hud[2][MAX_HUDELEMS];
} playerstate_wire_t;

typedef struct {
	int valid;
	int message_num, server_time, delta_num, snap_flags;
	playerstate_wire_t ps;
	uint8_t ent_present[MAX_GENTITIES];
	entity_wire_t ents[MAX_GENTITIES];
	uint8_t client_present[MAX_CLIENTS];
	int clients[MAX_CLIENTS][22];
	uint64_t client_marks[MAX_CLIENTS]; // as entity_wire_t.marks
} snapshot_t;

// parses one svc_snapshot (after the op byte) into ring[message_num % PACKET_BACKUP];
// returns it, or NULL when its delta base is missing (the snapshot is then still consumed)
snapshot_t *Snap_Read(msg_t *m, snapshot_t *ring, int message_num, const entity_wire_t *baselines);
// writes the snapshot `to` as a delta from `from` (NULL: uncompressed), after the op byte
void Snap_Write(msg_t *m, const snapshot_t *from, const snapshot_t *to, const entity_wire_t *baselines);

// generic field-table delta (entities, client states): remove bit, no-change bit, lc byte,
// fields. Read returns 0 when removed.
// marks: MSG_ReadDeltaFieldMark's per field (bit i), NULL to drop them
int Delta_Read(msg_t *m, const netfield_t *fields, int n, const int *from, int *to, const uint64_t *from_marks, uint64_t *to_marks);
void Delta_Write(msg_t *m, const netfield_t *fields, int n, const int *from, const int *to, int force, uint64_t from_marks,
		 uint64_t to_marks);
// (force: callers only call it when the record must go out; unchanged = two bits)

// the wire fields of a playerstate into the game's struct (player_fields offsets point into it)
struct playerstate_s;
void Snap_ToPlayerState(const playerstate_wire_t *w, struct playerstate_s *ps);
