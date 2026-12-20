// libcod1 engine: snapshots to the clients (Q3's sv_snapshot.c; CoDMP.exe 1.1 0x45bf20..0x45de80).
// A frame per client per netchan sequence in the wire form our client reads (snapshot_t), so
// Snap_Write (byte-exact against the original server's captures) writes the deltas.
// A killcam viewer's (archiveTime > 0) snapshots come from the killcam archive below.
#include "server.h"
#include "cm.h"
#include "game_api.h"
#include <stdlib.h>
#include <string.h>

// the game's entityState_t (the start of its gentity, or an archived copy) in entity_fields order
void SV_GentityToWire(const void *es, entity_wire_t *w)
{
	memset(w, 0, sizeof *w);
	memcpy(&w->number, es, 4);
	for (int i = 0; i < ENTITY_FIELDS; i++)
		memcpy(&w->f[i], (const char *)es + entity_fields[i].offset, 4);
}

/*
The killcam archive (SV_ArchiveSnapshot 0x45de80, once per server frame): the time, the archived
entities (linked, not svFlags 1, always sent (0x18) or in a cluster) and every connected client's
clientState and playerstate (GetFollowPlayerState), 1200 frames (0x4b0) back. A killcam viewer's
snapshots and GetArchivedPlayerState use the frame its archiveTime back (0x45d400), times rebased.
The original writes each frame delta-compressed into a 32 MB ring (a full frame once the last one is
more than sv_fps frames old, else a delta from it; entities from their baselines) and decodes old
ones into a cache (0x45cb00). Ours: the words that differ from the key frame (a key frame: from
zeros), the same key frame rule (a frame whose key frame fell out of the 1200 is gone).
ponytail: the original's messages carry only the net fields (the rest of a decoded frame comes from
the baselines/key frame); ours keeps every word. No 32 MB cap: kept by frame count.
*/
#define ARCHIVE_FRAMES 1200
typedef struct {
	int32_t s[60]; // entityState_t
	int32_t svflags, single_client;
	float absmin[3], absmax[3];
} arch_ent_t; // 0x110
typedef struct {
	int32_t exists; // GetFollowPlayerState's answer
	int32_t cs[23]; // clientState_t
	uint8_t ps[0x20d0];
} arch_client_t; // 0x2130
typedef struct {
	int32_t time;
	uint8_t ent_present[MAX_GENTITIES], client_present[SV_MAX_CLIENTS];
	arch_ent_t ents[MAX_GENTITIES];
	arch_client_t clients[SV_MAX_CLIENTS];
} arch_frame_t;
#define ARCH_WORDS ((int)(sizeof(arch_frame_t) / 4))

static struct {
	int key, size, cap;
	uint8_t *data;
} arch[ARCHIVE_FRAMES];
static int arch_next, arch_key = -1;            // the next frame's number, the last key frame
static arch_frame_t arch_keybuf, arch_cur, arch_dec[2]; // the writer's key frame and new frame; decoded
static int arch_dec_num[2] = {-1, -1};

void SV_ArchiveReset(void) // SpawnServer 0x458760, map_restart 0x451e20
{
	sv.archive = 0;
	arch_next = 0, arch_key = arch_dec_num[0] = arch_dec_num[1] = -1;
}

static uint8_t *put_varint(uint8_t *p, uint32_t v)
{
	for (; v >= 0x80; v >>= 7)
		*p++ = (uint8_t)(v | 0x80);
	*p++ = (uint8_t)v;
	return p;
}

static const uint8_t *get_varint(const uint8_t *p, uint32_t *v)
{
	*v = 0;
	for (int sh = 0;; sh += 7) {
		*v |= (uint32_t)(*p & 0x7f) << sh;
		if (!(*p++ & 0x80))
			return p;
	}
}

// runs of (equal words, differing words + the words); base NULL: zeros
static int arch_encode(const uint32_t *base, const uint32_t *cur, uint8_t *out)
{
	static const uint32_t zero[1];
	uint8_t *p = out;
	for (int i = 0; i < ARCH_WORDS;) {
		int z = i, l;
		while (z < ARCH_WORDS && cur[z] == (base ? base[z] : zero[0]))
			z++;
		for (l = z; l < ARCH_WORDS && cur[l] != (base ? base[l] : zero[0]); l++)
			;
		p = put_varint(p, (uint32_t)(z - i));
		p = put_varint(p, (uint32_t)(l - z));
		memcpy(p, cur + z, (size_t)(l - z) * 4);
		p += (l - z) * 4;
		i = l;
	}
	return (int)(p - out);
}

static void arch_decode(const arch_frame_t *base, int frame, arch_frame_t *out)
{
	if (base)
		memcpy(out, base, sizeof *out);
	else
		memset(out, 0, sizeof *out);
	const uint8_t *p = arch[frame % ARCHIVE_FRAMES].data, *end = p + arch[frame % ARCHIVE_FRAMES].size;
	uint32_t *w = (uint32_t *)out, pos = 0, z, l;
	while (p < end) {
		p = get_varint(p, &z);
		p = get_varint(p, &l);
		memcpy(w + pos + z, p, l * 4);
		p += l * 4, pos += z + l;
	}
}

// 0x45cb00: a frame (one of the last 1200), NULL once its key frame is older
static const arch_frame_t *arch_frame(int f)
{
	if (arch_dec_num[1] == f)
		return &arch_dec[1];
	int k = arch[f % ARCHIVE_FRAMES].key;
	if (k < arch_next - ARCHIVE_FRAMES)
		return NULL;
	const arch_frame_t *base = NULL;
	if (k != f) {
		if (arch_dec_num[0] != k)
			arch_decode(NULL, k, &arch_dec[0]), arch_dec_num[0] = k;
		base = &arch_dec[0];
	}
	arch_decode(base, f, &arch_dec[1]);
	arch_dec_num[1] = f;
	return &arch_dec[1];
}

// 0x45d400: the frame *t ms back (sv_fps frames a second), *t clamped to what the archive holds;
// the first one still held from there on, else NULL and *t 0
static const arch_frame_t *SV_ArchivedFrame(int *t)
{
	if (!sv.archive || *t < 1)
		return NULL;
	int fps = Cvar_VariableIntegerValue("sv_fps"), min = arch_next - ARCHIVE_FRAMES;
	int f = arch_next - fps * *t / 1000;
	if (f < min)
		*t = (arch_next - min) * 1000 / fps, f = min;
	if (f < 0)
		f = 0, *t = arch_next * 1000 / fps;
	for (; f < arch_next; f++) {
		const arch_frame_t *a = arch_frame(f);
		if (a)
			return a;
	}
	*t = 0;
	return NULL;
}

void SV_ArchiveSnapshot(void)
{
	if (!sv.running || !sv.archive)
		return;
	int fps = Cvar_VariableIntegerValue("sv_fps");
	int key = arch_key >= 0 && arch_key >= arch_next - fps ? arch_key : arch_next;
	arch_frame_t *f = key == arch_next ? &arch_keybuf : &arch_cur;
	memset(f, 0, sizeof *f);
	f->time = sv.time;
	for (int i = 0; i < sv.max_clients; i++) {
		if (sv.clients[i].state < CS_CONNECTED)
			continue;
		arch_client_t *c = &f->clients[i];
		f->client_present[i] = 1;
		memcpy(c->cs, game->client_state(i), sizeof c->cs);
		c->exists = game->get_follow_playerstate(i, c->ps);
	}
	for (int i = 0; i < sv.num_entities; i++) {
		const sv_gentity_t *ent = SV_GentityNum(i);
		if (!ent->linked || ent->svflags & 1)
			continue;
		if (ent->number < 0 || ent->number >= MAX_GENTITIES)
			Com_Error("\x15SV_SvEntityForGentity: bad gEnt");
		if (!(ent->svflags & 0x18) && !SV_EntityClusters(ent->number))
			continue;
		arch_ent_t *a = &f->ents[ent->number];
		f->ent_present[ent->number] = 1;
		memcpy(a->s, ent, sizeof a->s);
		a->svflags = ent->svflags, a->single_client = ent->single_client;
		memcpy(a->absmin, ent->absmin, 12), memcpy(a->absmax, ent->absmax, 12);
	}
	static uint8_t buf[ARCH_WORDS * 5 + 16];
	int size = arch_encode(key == arch_next ? NULL : (const uint32_t *)&arch_keybuf, (const uint32_t *)f, buf);
	typeof(arch[0]) *slot = &arch[arch_next % ARCHIVE_FRAMES];
	if (slot->cap < size)
		slot->data = realloc(slot->data, (size_t)(slot->cap = size));
	memcpy(slot->data, buf, (size_t)size);
	slot->size = size, slot->key = key;
	arch_key = key;
	arch_next++;
}

// GetArchivedPlayerState 0x45d500: the client's playerstate *t ms back, its times moved to now;
// live (the game's) when nothing is archived that far back and *t < 1
int SV_GetArchivedPlayerState(int n, int *t, void *ps)
{
	const arch_frame_t *a = SV_ArchivedFrame(t);
	if (!a)
		return *t < 1 && n >= 0 && n < sv.max_clients && sv.clients[n].state == CS_ACTIVE
			       ? game->get_follow_playerstate(n, ps)
			       : 0;
	int32_t shift = sv.time - a->time;
	for (int i = 0; i < SV_MAX_CLIENTS; i++) {
		const arch_client_t *c = &a->clients[i];
		if (!a->client_present[i] || c->cs[0] != n)
			continue;
		if (!c->exists)
			return 0;
		memcpy(ps, c->ps, sizeof c->ps);
		int32_t *w = ps;
		static const int times[] = {0, 4, 0xe, 0x19, 0x35, 0xf8};
		for (int k = 0; k < 6; k++)
			if (w[times[k]])
				w[times[k]] += shift;
		for (int h = 0; h < MAX_HUDELEMS; h++) { // the archived HUD elements (0x1338)
			int32_t *e = w + 0x4ce + h * 28;
			static const int ht[] = {0x17, 9, 0x11, 0x15};
			for (int k = 0; k < 4; k++)
				if (e[ht[k]])
					e[ht[k]] += shift;
		}
		w[0x833] += shift;
		return 1;
	}
	return 0;
}

// 0x45c8c0's test for an archived entity (from its box, not its clusters): a leaf in an area
// connected to the eye's, a leaf's cluster in the eye's PVS
static int box_visible(const float mins[3], const float maxs[3], int area, const uint8_t *pvs)
{
	int leafs[128], last, n = CM_BoxLeafnums(mins, maxs, leafs, 128, &last), i;
	for (i = 0; i < n; i++) {
		int a = CM_LeafArea(leafs[i]);
		if (a >= 0 && CM_AreasConnected(area, a))
			break;
	}
	if (i == n)
		return 0;
	for (i = 0; i < n; i++) {
		int c = CM_LeafCluster(leafs[i]);
		if (c != -1 && pvs[c >> 3] & 1 << (c & 7))
			return 1;
	}
	return 0;
}

// SV_CreateBaseline 0x458060: every linked entity but the world's first, numbered
void SV_CreateBaseline(void)
{
	memset(sv.baselines, 0, sizeof sv.baselines);
	for (int i = 1; i < sv.num_entities; i++) {
		sv_gentity_t *ent = SV_GentityNum(i);
		if (!ent->linked)
			continue;
		ent->number = i;
		SV_GentityToWire(ent, &sv.baselines[i]);
	}
}

// the game's playerState_t (the start of its gclient, 0x20d0 bytes): the fields, then stats
// (0xf4), ammo (0x10c), ammoclip (0x20c), objectives (0x3e8, 28 each), the current HUD elements
// (0x5a8) and the archived ones (0x1338), 112 each, counted to the first free one
static void ps_to_wire(const uint8_t *ps, playerstate_wire_t *w)
{
	memset(w, 0, sizeof *w);
	for (int i = 0; i < PS_FIELDS; i++)
		memcpy(&w->f[i], ps + player_fields[i].offset, 4);
	memcpy(w->stats, ps + 0xf4, sizeof w->stats);
	for (int i = 0; i < 64; i++) {
		int32_t a, c;
		memcpy(&a, ps + 0x10c + i * 4, 4);
		memcpy(&c, ps + 0x20c + i * 4, 4);
		w->ammo[i] = (int16_t)a, w->ammoclip[i] = (int16_t)c;
	}
	for (int i = 0; i < MAX_OBJECTIVES; i++) {
		const uint8_t *o = ps + 0x3e8 + i * 28;
		memcpy(&w->objectives[i].state, o, 4);
		for (int k = 0; k < 6; k++)
			memcpy(&w->objectives[i].f[k], o + objective_fields[k].offset, 4);
	}
	static const int hud[2] = {0x1338, 0x5a8}; // the wire's order: archived, current
	for (int a = 0; a < 2; a++) {
		int n = 0;
		for (; n < MAX_HUDELEMS; n++) {
			const uint8_t *e = ps + hud[a] + n * 112;
			int32_t type;
			memcpy(&type, e, 4);
			if (!type)
				break;
			for (int k = 0; k < HUDELEM_FIELDS; k++)
				memcpy(&w->hud[a][n].f[k], e + objective_fields[6 + k].offset, 4);
		}
		w->hud_count[a] = n;
	}
}

// SV_BuildClientSnapshot 0x45d650: the playerstate, the entities seen from the eye (the view
// height and lean added) and every connected client's clientState
static void SV_BuildClientSnapshot(sv_client_t *cl, snapshot_t *f)
{
	int n = SV_ClientNum(cl);
	int t = game->get_archive_time(n);
	const arch_frame_t *a = SV_ArchivedFrame(&t);
	game->set_archive_time(n, t);
	int32_t shift = a ? sv.time - a->time : 0;
	const uint8_t *ps = (const uint8_t *)sv.gclients + (size_t)n * sv.gclient_size;
	const playerstate_t *p = (const playerstate_t *)ps;
	f->server_time = sv.time;
	ps_to_wire(ps, &f->ps);
	memset(f->ent_present, 0, sizeof f->ent_present);
	memset(f->client_present, 0, sizeof f->client_present);
	int view = p->client_num;
	if (view < 0 || view >= MAX_GENTITIES)
		Com_Error("\x15SV_BuildClientSnapshot: bad gEnt");
	float org[3] = {p->origin[0], p->origin[1], p->origin[2] + p->view_height_current};
	BG_AddLeanToPosition(org, p->viewangles[1], p->leanf, 16, 20);
	// SV_AddEntitiesVisibleFromPoint 0x45c6b0: an eye in a solid leaf (area -1) sees nothing
	int leaf = CM_PointLeafnum(org), area = CM_LeafArea(leaf), count = 0;
	if (area >= 0 && a) { // 0x45c8c0: the archived frame's entities, their times moved to now
		const uint8_t *pvs = CM_ClusterPVS(CM_LeafCluster(leaf));
		for (int e = 0; e < MAX_GENTITIES; e++) {
			const arch_ent_t *x = &a->ents[e];
			if (!a->ent_present[e] || count == 0x400)
				continue;
			if (x->svflags & 0x800 && x->single_client != view)
				continue;
			if (x->svflags & 0x2000 && x->single_client == view)
				continue;
			if (x->s[0] == view && p->pm_flags & 0x10000)
				continue;
			if (!(x->svflags & 0x18) && !box_visible(x->absmin, x->absmax, area, pvs))
				continue;
			int32_t s[60];
			memcpy(s, x->s, sizeof s);
			static const int times[] = {4, 0xd, 0x15, 0x16};
			for (int k = 0; k < 4; k++)
				if (s[times[k]])
					s[times[k]] += shift;
			f->ent_present[e] = 1;
			SV_GentityToWire(s, &f->ents[e]);
			count++;
		}
	} else if (area >= 0) {
		const uint8_t *pvs = CM_ClusterPVS(CM_LeafCluster(leaf));
		for (int e = 0; e < sv.num_entities && count < 0x400; e++) {
			const sv_gentity_t *ent = SV_GentityNum(e);
			if (!ent->linked || ent->svflags & 1 || e == view)
				continue;
			if (ent->svflags & 0x800 && ent->single_client != view)
				continue;
			if (ent->svflags & 0x2000 && ent->single_client == view)
				continue;
			if (!(ent->svflags & 0x18) && !SV_EntityVisible(e, area, pvs))
				continue;
			f->ent_present[e] = 1;
			SV_GentityToWire(ent, &f->ents[e]);
			count++;
		}
	}
	for (int i = 0; i < (a ? SV_MAX_CLIENTS : sv.max_clients); i++) {
		const uint8_t *cs;
		if (a) { // the archived frame's clients
			if (!a->client_present[i])
				continue;
			cs = (const uint8_t *)a->clients[i].cs;
		} else if (sv.clients[i].state < CS_CONNECTED)
			continue;
		else
			cs = (const uint8_t *)game->client_state(i);
		int num;
		memcpy(&num, cs, 4); // clientState_t.clientNum: the wire's index
		if (num < 0 || num >= MAX_CLIENTS)
			continue;
		f->client_present[num] = 1;
		f->client_marks[num] = 0;
		for (int k = 0; k < CLIENT_FIELDS; k++)
			memcpy(&f->clients[num][k], cs + client_fields[k].offset, 4);
	}
}

// SV_RateMsec 0x45da80
static int rate_msec(const sv_client_t *cl, int size)
{
	if (size > 1500)
		size = 1500;
	int rate = cl->rate, max = Cvar_VariableIntegerValue("sv_maxRate");
	if (max) {
		if (max < 1000)
			Cvar_Set("sv_MaxRate", "1000"), max = 1000;
		if (max < rate)
			rate = max;
	}
	return (size + 48) * 1000 / rate;
}

// SV_SendMessageToClient 0x45dae0: [reliableAcknowledge][Huffman block], the block scrambled
// with the challenge, the sequence and the client's last command
void SV_SendMessageToClient(msg_t *m, sv_client_t *cl)
{
	static uint8_t out[MAX_MSGLEN];
	memcpy(out, m->data, 4);
	int len = 4 + Huff_EncodeBlock(m->data + 4, m->cursize - 4, out + 4, sizeof out - 4);
	if (cl->drop_reason)
		SV_DropClient(cl, cl->drop_reason);
	int slot = cl->chan.outgoing_sequence & (PACKET_BACKUP - 1);
	cl->frame_size[slot] = len, cl->frame_sent[slot] = sv.time, cl->frame_acked[slot] = -1;
	Net_Scramble(out + 4, len - 4, cl->challenge ^ (int)cl->chan.outgoing_sequence, cl->last_client_command_string);
	Netchan_Transmit(&cl->chan, out, len);
	const uint8_t *ip = (const uint8_t *)&cl->chan.remote.ip;
	if (ip[0] == 127 || ip[0] == 10 || (ip[0] == 192 && ip[1] == 168) || (ip[0] == 172 && (ip[1] & 0xf0) == 16)) {
		cl->next_snapshot_time = sv.time - 1; // a LAN client gets one every server frame
		return;
	}
	int msec = rate_msec(cl, len);
	if (msec < cl->snapshot_msec)
		msec = cl->snapshot_msec, cl->rate_delayed = 0;
	else
		cl->rate_delayed = 1;
	cl->next_snapshot_time = sv.time + msec;
	if (cl->state != CS_ACTIVE && cl->next_snapshot_time < sv.time + 1000)
		cl->next_snapshot_time = sv.time + 1000;
}

// SV_SendClientSnapshot 0x45dc70 with SV_WriteSnapshotToClient 0x45c2b0
void SV_SendClientSnapshot(sv_client_t *cl)
{
	static uint8_t buf[MAX_MSGLEN];
	int seq = (int)cl->chan.outgoing_sequence;
	snapshot_t *f = &cl->frames[seq & (PACKET_BACKUP - 1)];
	int active = cl->state == CS_ACTIVE || cl->state == CS_ZOMBIE;
	if (active)
		SV_BuildClientSnapshot(cl, f);
	msg_t m;
	MSG_Init(&m, buf, sizeof buf);
	MSG_WriteLong(&m, cl->last_client_command);
	if (active) {
		for (int i = cl->reliable_acknowledge + 1; i <= cl->reliable_sequence; i++) {
			MSG_WriteByte(&m, svc_serverCommand);
			MSG_WriteLong(&m, i);
			MSG_WriteString(&m, cl->cmds[i & (SV_RELIABLE_COMMANDS - 1)].text);
		}
		cl->reliable_sent = cl->reliable_sequence;
		const snapshot_t *from = NULL;
		if (cl->delta_message > 0 && cl->state == CS_ACTIVE && seq - cl->delta_message < PACKET_BACKUP - 3) {
			from = &cl->frames[cl->delta_message & (PACKET_BACKUP - 1)];
			if (from->message_num != cl->delta_message)
				from = NULL;
		}
		f->message_num = seq;
		f->snap_flags = sv.snap_flag_server_bit | (cl->rate_delayed ? 1 : 0);
		if (cl->state == CS_ACTIVE)
			cl->send_as_active = 1;
		else if (cl->state != CS_ZOMBIE)
			cl->send_as_active = 0;
		if (!cl->send_as_active)
			f->snap_flags |= 2;
		MSG_WriteByte(&m, svc_snapshot);
		Snap_Write(&m, from, f, sv.baselines);
		for (int i = Cvar_VariableIntegerValue("sv_padPackets"); i > 0; i--)
			MSG_WriteByte(&m, svc_nop);
	}
	if (cl->state != CS_ZOMBIE)
		SV_WriteDownloadToClient(cl, &m);
	MSG_WriteByte(&m, svc_EOF);
	if (m.overflowed) {
		Com_Printf("WARNING: client disconnected for msg overflow: %s\n", cl->name);
		NET_ServerOutOfBandPrint(cl->chan.remote, "disconnect");
		SV_DropClient(cl, "EXE_SERVERMESSAGEOVERFLOW");
	}
	SV_SendMessageToClient(&m, cl);
}

// SV_SendClientMessages 0x45de80
void SV_SendClientMessages(void)
{
	for (int i = 0; i < sv.max_clients; i++) {
		sv_client_t *cl = &sv.clients[i];
		if (cl->state == CS_FREE || sv.time < cl->next_snapshot_time)
			continue;
		if (cl->chan.unsent) { // a big message still going out: its next fragment instead (0x45e860)
			cl->next_snapshot_time = sv.time + rate_msec(cl, cl->chan.unsent_length - cl->chan.unsent_start);
			Netchan_TransmitNextFragment(&cl->chan);
		} else
			SV_SendClientSnapshot(cl);
	}
}
