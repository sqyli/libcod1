// libcod1 engine: message buffers and delta coding (see msg.c)
#pragma once
#include <stdint.h>
#include "netfields.h"


#define MAX_MSGLEN 32768
#define GENTITYNUM_BITS 10
#define MAX_GENTITIES (1 << GENTITYNUM_BITS)
#define MAX_CONFIGSTRINGS 2048
#define ENTITY_FIELDS ((int)(sizeof entity_fields / sizeof *entity_fields))

// server -> client ops
enum { svc_bad, svc_nop, svc_gamestate, svc_configstring, svc_baseline, svc_serverCommand, svc_download, svc_snapshot, svc_EOF };

typedef struct {
	uint8_t *data;
	int maxsize, cursize;
	int readcount, bit; // byte cursor, bit cursor
	int overflowed;
} msg_t;

// an entity as it travels: raw 32-bit slots in entity_fields order (floats as bit patterns)
typedef struct {
	int number;
	int f[59];
	uint64_t marks; // fields sent "nonzero" with all their bits 0 (MSG_ReadDeltaFieldMark)
} entity_wire_t;

void MSG_Init(msg_t *m, uint8_t *data, int size);
int MSG_ReadBits(msg_t *m, int bits); // negative bits: sign-extend
int MSG_ReadPackedBits(msg_t *m, int bits);
int MSG_ReadByte(msg_t *m);
int MSG_ReadShort(msg_t *m);
int MSG_ReadLong(msg_t *m);
char *MSG_ReadString(msg_t *m);
char *MSG_ReadBigString(msg_t *m);
void MSG_WriteBits(msg_t *m, int value, int bits);
void MSG_WritePackedBits(msg_t *m, int value, int bits);
void MSG_WriteByte(msg_t *m, int c);
void MSG_WriteShort(msg_t *m, int c);
void MSG_WriteLong(msg_t *m, int c);
void MSG_WriteString(msg_t *m, const char *s);
void MSG_WriteBigString(msg_t *m, const char *s);
void MSG_WriteData(msg_t *m, const void *data, int len);
int MSG_ReadDeltaField(msg_t *m, int from, int bits);
void MSG_WriteDeltaField(msg_t *m, int from, int to, int bits);
// the same with an integer field's mark: the server compares the whole 32 bits, so a value with
// only bits above the field's goes out as "nonzero" and 0. It reads as 0 (like the original
// client); *mark (in: from's) says so, for writing it again byte-exact
int MSG_ReadDeltaFieldMark(msg_t *m, int from, int bits, int *mark);
void MSG_WriteDeltaFieldMark(msg_t *m, int from, int to, int bits, int from_mark, int to_mark);
// returns 0 when the entity was removed
int MSG_ReadDeltaEntity(msg_t *m, const entity_wire_t *from, entity_wire_t *to, int number);
void MSG_WriteDeltaEntity(msg_t *m, const entity_wire_t *from, const entity_wire_t *to, int force);
