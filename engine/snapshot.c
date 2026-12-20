// libcod1 engine: snapshots. Wire layout (CoD 1.1, no areamask):
//   long serverTime, byte deltaNum (0 = none), byte snapFlags,
//   playerState delta, packet entities ([10-bit num][delta]..., 1023 ends),
//   client states ([1][6-bit index][delta]..., a 0 bit ends)
// Entities and clients not mentioned carry over from the delta base frame.
#include "common.h"
#include "snapshot.h"
#include "bg.h"
#include <string.h>

#define FLOAT_INT_BITS 13
#define FLOAT_INT_BIAS (1 << (FLOAT_INT_BITS - 1))
#define NEG_ZERO ((int)0x80000000)

// ---- generic table delta

int Delta_Read(msg_t *m, const netfield_t *fields, int n, const int *from, int *to, const uint64_t *from_marks, uint64_t *to_marks)
{
	if (MSG_ReadBits(m, 1))
		return 0;
	memcpy(to, from, n * sizeof *to);
	uint64_t marks = from_marks ? *from_marks : 0;
	if (MSG_ReadBits(m, 1)) {
		int lc = MSG_ReadByte(m);
		if (lc > n)
			lc = n;
		for (int i = 0; i < lc; i++) {
			int mark = marks >> i & 1;
			to[i] = MSG_ReadDeltaFieldMark(m, from[i], fields[i].bits, &mark);
			marks = (marks & ~(1ull << i)) | (uint64_t)mark << i;
		}
	}
	if (to_marks)
		*to_marks = marks;
	return 1;
}

void Delta_Write(msg_t *m, const netfield_t *fields, int n, const int *from, const int *to, int force, uint64_t from_marks,
		 uint64_t to_marks)
{
	int lc = 0;
	for (int i = 0; i < n; i++)
		if (from[i] != to[i] || (from_marks ^ to_marks) >> i & 1)
			lc = i + 1;
	(void)force; // emitting an unchanged one at all is the caller's call
	MSG_WriteBits(m, 0, 1);
	if (!lc) { // not removed, no delta: two bits, no lc byte (as Q3's MSG_WriteDeltaEntity)
		MSG_WriteBits(m, 0, 1);
		return;
	}
	MSG_WriteBits(m, 1, 1);
	MSG_WriteByte(m, lc);
	for (int i = 0; i < lc; i++)
		MSG_WriteDeltaFieldMark(m, from[i], to[i], fields[i].bits, from_marks >> i & 1, to_marks >> i & 1);
}

// ---- playerstate: changed bit per field up to lc; floats without a zero flag

static int read_ps_float(msg_t *m)
{
	if (!MSG_ReadBits(m, 1)) {
		float f = MSG_ReadPackedBits(m, FLOAT_INT_BITS) - FLOAT_INT_BIAS;
		int i;
		memcpy(&i, &f, 4);
		return i;
	}
	return MSG_ReadLong(m);
}

static void write_ps_float(msg_t *m, int raw)
{
	float f;
	memcpy(&f, &raw, 4);
	int trunc = (int)f;
	if ((float)trunc == f && trunc + FLOAT_INT_BIAS >= 0 && trunc + FLOAT_INT_BIAS < (1 << FLOAT_INT_BITS)) {
		MSG_WriteBits(m, 0, 1);
		MSG_WritePackedBits(m, trunc + FLOAT_INT_BIAS, FLOAT_INT_BITS);
	} else {
		MSG_WriteBits(m, 1, 1);
		MSG_WriteLong(m, raw);
	}
}

static void read_short_group(msg_t *m, int16_t *a)
{
	for (int s = 0; s < 4; s++) {
		if (!MSG_ReadBits(m, 1))
			continue;
		int mask = MSG_ReadShort(m) & 0xffff;
		for (int i = 0; i < 16; i++)
			if (mask & (1 << i))
				a[s * 16 + i] = MSG_ReadShort(m);
	}
}

static void write_short_group(msg_t *m, const int16_t *from, const int16_t *to)
{
	for (int s = 0; s < 4; s++) {
		int mask = 0;
		for (int i = 0; i < 16; i++)
			if (from[s * 16 + i] != to[s * 16 + i])
				mask |= 1 << i;
		MSG_WriteBits(m, mask != 0, 1);
		if (!mask)
			continue;
		MSG_WriteShort(m, mask);
		for (int i = 0; i < 16; i++)
			if (mask & (1 << i))
				MSG_WriteShort(m, to[s * 16 + i]);
	}
}

static void read_hud(msg_t *m, const playerstate_wire_t *from, playerstate_wire_t *to, int a)
{
	static const hudelem_wire_t null;
	int count = MSG_ReadBits(m, 5);
	if (count > MAX_HUDELEMS)
		count = MAX_HUDELEMS;
	to->hud_count[a] = count;
	for (int i = 0; i < count; i++) {
		const hudelem_wire_t *base = i < from->hud_count[a] ? &from->hud[a][i] : &null;
		hudelem_wire_t *e = &to->hud[a][i];
		*e = *base;
		int last = MSG_ReadBits(m, 5);
		for (int k = 0; k <= last && k < HUDELEM_FIELDS; k++)
			e->f[k] = MSG_ReadDeltaField(m, base->f[k], objective_fields[6 + k].bits);
	}
}

static void write_hud(msg_t *m, const playerstate_wire_t *from, const playerstate_wire_t *to, int a)
{
	static const hudelem_wire_t null;
	MSG_WriteBits(m, to->hud_count[a], 5);
	for (int i = 0; i < to->hud_count[a]; i++) {
		const hudelem_wire_t *base = i < from->hud_count[a] ? &from->hud[a][i] : &null;
		int last = 0;
		for (int k = 0; k < HUDELEM_FIELDS; k++)
			if (base->f[k] != to->hud[a][i].f[k])
				last = k;
		MSG_WriteBits(m, last, 5);
		for (int k = 0; k <= last; k++)
			MSG_WriteDeltaField(m, base->f[k], to->hud[a][i].f[k], objective_fields[6 + k].bits);
	}
}

static void read_ps(msg_t *m, const playerstate_wire_t *from, playerstate_wire_t *to)
{
	*to = *from;
	int lc = MSG_ReadByte(m);
	if (lc > PS_FIELDS)
		lc = PS_FIELDS;
	for (int i = 0; i < lc; i++) {
		if (!MSG_ReadBits(m, 1))
			continue;
		if (player_fields[i].bits) {
			to->f[i] = MSG_ReadPackedBits(m, player_fields[i].bits);
			continue;
		}
		int v = read_ps_float(m);
		to->f[i] = v == 0 && to->f[i] == 0 ? NEG_ZERO : v; // changed yet zero: it was -0.0
	}
	// 1: stats, 6-bit mask, per-element widths
	if (MSG_ReadBits(m, 1)) {
		int mask = MSG_ReadBits(m, 6);
		if (mask & 1)
			to->stats[0] = MSG_ReadShort(m);
		if (mask & 2)
			to->stats[1] = MSG_ReadShort(m);
		if (mask & 4)
			to->stats[2] = MSG_ReadShort(m);
		if (mask & 8)
			to->stats[3] = MSG_ReadBits(m, 6);
		if (mask & 16)
			to->stats[4] = MSG_ReadShort(m);
		if (mask & 32)
			to->stats[5] = MSG_ReadByte(m);
	}
	// 2: ammo (group gate + 4 gated sub-blocks), 3: ammoclip (4 gated sub-blocks)
	if (MSG_ReadBits(m, 1))
		read_short_group(m, to->ammo);
	read_short_group(m, to->ammoclip);
	// 4: objectives: state always, the six fields behind a bit
	if (MSG_ReadBits(m, 1))
		for (int i = 0; i < MAX_OBJECTIVES; i++) {
			objective_wire_t *o = &to->objectives[i];
			o->state = MSG_ReadBits(m, 3);
			if (MSG_ReadBits(m, 1))
				for (int k = 0; k < 6; k++)
					o->f[k] = MSG_ReadDeltaField(m, from->objectives[i].f[k], objective_fields[k].bits);
		}
	// 5: hud elements, archived then current
	if (MSG_ReadBits(m, 1)) {
		read_hud(m, from, to, 0);
		read_hud(m, from, to, 1);
	}
}

static void write_ps(msg_t *m, const playerstate_wire_t *from, const playerstate_wire_t *to)
{
	int lc = 0;
	for (int i = 0; i < PS_FIELDS; i++)
		if (from->f[i] != to->f[i])
			lc = i + 1;
	MSG_WriteByte(m, lc);
	for (int i = 0; i < lc; i++) {
		if (from->f[i] == to->f[i]) {
			MSG_WriteBits(m, 0, 1);
			continue;
		}
		MSG_WriteBits(m, 1, 1);
		if (player_fields[i].bits)
			MSG_WritePackedBits(m, to->f[i], player_fields[i].bits);
		else
			write_ps_float(m, to->f[i]);
	}
	int mask = 0;
	for (int i = 0; i < 6; i++)
		if (from->stats[i] != to->stats[i])
			mask |= 1 << i;
	MSG_WriteBits(m, mask != 0, 1);
	if (mask) {
		MSG_WriteBits(m, mask, 6);
		if (mask & 1)
			MSG_WriteShort(m, to->stats[0]);
		if (mask & 2)
			MSG_WriteShort(m, to->stats[1]);
		if (mask & 4)
			MSG_WriteShort(m, to->stats[2]);
		if (mask & 8)
			MSG_WriteBits(m, to->stats[3], 6);
		if (mask & 16)
			MSG_WriteShort(m, to->stats[4]);
		if (mask & 32)
			MSG_WriteByte(m, to->stats[5]);
	}
	int ammo = memcmp(from->ammo, to->ammo, sizeof to->ammo) != 0;
	MSG_WriteBits(m, ammo, 1);
	if (ammo)
		write_short_group(m, from->ammo, to->ammo);
	write_short_group(m, from->ammoclip, to->ammoclip);
	int obj = memcmp(from->objectives, to->objectives, sizeof to->objectives) != 0;
	MSG_WriteBits(m, obj, 1);
	if (obj)
		for (int i = 0; i < MAX_OBJECTIVES; i++) {
			const objective_wire_t *a = &from->objectives[i], *b = &to->objectives[i];
			MSG_WriteBits(m, b->state, 3);
			int changed = memcmp(a->f, b->f, sizeof a->f) != 0;
			MSG_WriteBits(m, changed, 1);
			if (changed)
				for (int k = 0; k < 6; k++)
					MSG_WriteDeltaField(m, a->f[k], b->f[k], objective_fields[k].bits);
		}
	int hud = from->hud_count[0] != to->hud_count[0] || from->hud_count[1] != to->hud_count[1] ||
		  memcmp(from->hud, to->hud, sizeof to->hud) != 0;
	MSG_WriteBits(m, hud, 1);
	if (hud) {
		write_hud(m, from, to, 0);
		write_hud(m, from, to, 1);
	}
}

// ---- snapshot

snapshot_t *Snap_Read(msg_t *m, snapshot_t *ring, int message_num, const entity_wire_t *baselines)
{
	static const playerstate_wire_t null_ps;
	snapshot_t *s = &ring[message_num % PACKET_BACKUP], *old = NULL;
	snapshot_t tmp; // parse into a copy: s may be the delta base's slot... it never is (deltaNum < 32)
	memset(&tmp, 0, sizeof tmp);
	tmp.message_num = message_num;
	tmp.server_time = MSG_ReadLong(m);
	tmp.delta_num = MSG_ReadByte(m);
	tmp.snap_flags = MSG_ReadByte(m);
	int valid = 1;
	if (tmp.delta_num) {
		old = &ring[(message_num - tmp.delta_num) % PACKET_BACKUP];
		if (!old->valid || old->message_num != message_num - tmp.delta_num) {
			old = NULL; // base gone: parse anyway to stay in sync, then drop
			valid = 0;
		}
	}
	read_ps(m, old ? &old->ps : &null_ps, &tmp.ps);

	if (old) {
		memcpy(tmp.ent_present, old->ent_present, sizeof tmp.ent_present);
		memcpy(tmp.ents, old->ents, sizeof tmp.ents);
		memcpy(tmp.client_present, old->client_present, sizeof tmp.client_present);
		memcpy(tmp.client_marks, old->client_marks, sizeof tmp.client_marks);
		memcpy(tmp.clients, old->clients, sizeof tmp.clients);
	}
	for (;;) {
		int num = MSG_ReadBits(m, GENTITYNUM_BITS);
		if (num == ENTITYNUM_NONE || m->overflowed)
			break;
		const entity_wire_t *base = tmp.ent_present[num] ? &tmp.ents[num] : &baselines[num];
		entity_wire_t e;
		e.number = num;
		tmp.ent_present[num] = Delta_Read(m, entity_fields, ENTITY_FIELDS, base->f, e.f, &base->marks, &e.marks);
		if (tmp.ent_present[num])
			tmp.ents[num] = e;
	}
	static const int null_client[22];
	while (MSG_ReadBits(m, 1) && !m->overflowed) {
		int i = MSG_ReadBits(m, 6);
		int c[22];
		uint64_t none = 0, marks;
		tmp.client_present[i] = Delta_Read(m, client_fields, CLIENT_FIELDS, tmp.client_present[i] ? tmp.clients[i] : null_client, c,
						   tmp.client_present[i] ? &tmp.client_marks[i] : &none, &marks);
		if (tmp.client_present[i])
			memcpy(tmp.clients[i], c, sizeof c), tmp.client_marks[i] = marks;
	}
	tmp.valid = valid && !m->overflowed;
	*s = tmp;
	return s->valid ? s : NULL;
}

void Snap_Write(msg_t *m, const snapshot_t *from, const snapshot_t *to, const entity_wire_t *baselines)
{
	static const playerstate_wire_t null_ps;
	static const int null_client[22];
	MSG_WriteLong(m, to->server_time);
	MSG_WriteByte(m, from ? to->message_num - from->message_num : 0);
	MSG_WriteByte(m, to->snap_flags);
	write_ps(m, from ? &from->ps : &null_ps, &to->ps);
	for (int num = 0; num < ENTITYNUM_NONE; num++) {
		int had = from && from->ent_present[num], has = to->ent_present[num];
		if (!had && !has)
			continue;
		if (had && !has) { // removed
			MSG_WriteBits(m, num, GENTITYNUM_BITS);
			MSG_WriteBits(m, 1, 1);
			continue;
		}
		const entity_wire_t *base = had ? &from->ents[num] : &baselines[num];
		if (had && !memcmp(base->f, to->ents[num].f, sizeof to->ents[num].f) && base->marks == to->ents[num].marks)
			continue; // unchanged: carried over
		MSG_WriteBits(m, num, GENTITYNUM_BITS);
		Delta_Write(m, entity_fields, ENTITY_FIELDS, base->f, to->ents[num].f, !had, base->marks, to->ents[num].marks);
	}
	MSG_WriteBits(m, ENTITYNUM_NONE, GENTITYNUM_BITS);
	for (int i = 0; i < MAX_CLIENTS; i++) {
		int had = from && from->client_present[i], has = to->client_present[i];
		if (!had && !has)
			continue;
		const int *base = had ? from->clients[i] : null_client;
		uint64_t base_marks = had ? from->client_marks[i] : 0;
		if (had && has && !memcmp(base, to->clients[i], sizeof to->clients[i]) && base_marks == to->client_marks[i])
			continue;
		MSG_WriteBits(m, 1, 1);
		MSG_WriteBits(m, i, 6);
		if (!has)
			MSG_WriteBits(m, 1, 1);
		else
			Delta_Write(m, client_fields, CLIENT_FIELDS, base, to->clients[i], !had, base_marks, to->client_marks[i]);
	}
	MSG_WriteBits(m, 0, 1);
}

void Snap_ToPlayerState(const playerstate_wire_t *w, playerstate_t *ps)
{
	memset(ps, 0, sizeof *ps);
	for (int i = 0; i < PS_FIELDS; i++)
		if (player_fields[i].offset + 4 <= (int)sizeof *ps)
			memcpy((char *)ps + player_fields[i].offset, &w->f[i], 4);
	memcpy(ps->stats, w->stats, sizeof ps->stats);
	for (int i = 0; i < 64; i++) {
		ps->ammo[i] = w->ammo[i];
		ps->ammoclip[i] = w->ammoclip[i];
	}
}
