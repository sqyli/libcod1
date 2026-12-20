// Checks the network code against a capture of the original client talking to the original
// server (LIBCOD1_NETLOG format: "<ms> <send|recv> <ip:port> <hex>").
//  - connect: the adaptive-Huffman userinfo decodes, and re-encodes to the same bytes
//  - gamestate: fragments reassemble, descramble, the static-Huffman block decodes, and
//    re-encodes to the same bytes
//  - session: every snapshot re-encodes byte-exact from its delta base; -play also requires what a
//    playing client's capture carries (ammo and clip moving, objectives, HUD elements, damage)
// Usage: net_capture <capture.log> [-v] [-play]
#define _GNU_SOURCE
#include "../engine/common.h"
#include "../engine/net.h"
#include "../engine/msg.h"
#include "../engine/snapshot.h"
#include "../engine/netfields.h"
#include <stdlib.h>
#include <string.h>

static int failures, checks, verbose, play;
#define CHECK(c) \
	do { \
		checks++; \
		if (!(c)) { \
			failures++; \
			fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
		} \
	} while (0)

typedef struct {
	int send; // from the client
	uint8_t *data;
	int len;
} packet_t;

static packet_t packets[16384];
static int npackets;

static void load(const char *path)
{
	FILE *f = fopen(path, "r");
	if (!f) {
		perror(path);
		exit(2);
	}
	char dir[8], addr[64];
	static char hex[70000];
	long long ms;
	while (npackets < 16384 && fscanf(f, "%lld %7s %63s %69999s", &ms, dir, addr, hex) == 4) {
		if (strncmp(addr, "127.0.0.1", 9))
			continue; // only the local client <-> server session
		packet_t *p = &packets[npackets++];
		p->send = !strcmp(dir, "send");
		p->len = strlen(hex) / 2;
		p->data = Z_Malloc(p->len);
		for (int i = 0; i < p->len; i++)
			sscanf(hex + 2 * i, "%2hhx", &p->data[i]);
	}
	fclose(f);
}

static int oob(const packet_t *p, const char *cmd)
{
	return p->len > 4 && !memcmp(p->data, "\xff\xff\xff\xff", 4) && !strncmp((char *)p->data + 4, cmd, strlen(cmd));
}

static uint8_t buf[65536], buf2[65536];
static void test_gamestate_roundtrip(const uint8_t *plain, int n);

static void test_connect(int *challenge)
{
	for (int i = 0; i < npackets; i++) {
		if (!packets[i].send && oob(&packets[i], "challengeResponse "))
			*challenge = atoi((char *)packets[i].data + 22);
		if (!packets[i].send || !oob(&packets[i], "connect "))
			continue;
		packet_t *p = &packets[i];
		int n = Huff_DecompressAdaptive(p->data + 12, p->len - 12, buf, sizeof buf - 1);
		buf[n] = 0;
		if (verbose)
			printf("connect userinfo (%d bytes): %s\n", n, buf);
		CHECK(n > 20 && buf[0] == '"' && strstr((char *)buf, "\\protocol\\1"));
		int m = Huff_CompressAdaptive(buf, n, buf2, sizeof buf2);
		CHECK(m == p->len - 12 && !memcmp(buf2, p->data + 12, m)); // byte-exact re-encode
		return;
	}
	CHECK(!"no connect packet in the capture");
}

// server -> client netchan: [u32 seq] then either the message, or (seq & FRAG_BIT)
// [u16 start][u16 len][data] fragments ending with one shorter than FRAG_SIZE
#define FRAG_BIT 0x80000000u
#define FRAG_SIZE 1300

static int reassemble(uint32_t want_seq, uint8_t *out)
{
	int len = 0;
	for (int i = 0; i < npackets; i++) {
		packet_t *p = &packets[i];
		if (p->send || p->len < 4 || !memcmp(p->data, "\xff\xff\xff\xff", 4))
			continue;
		uint32_t seq = p->data[0] | p->data[1] << 8 | p->data[2] << 16 | (uint32_t)p->data[3] << 24;
		if ((seq & ~FRAG_BIT) != want_seq)
			continue;
		if (!(seq & FRAG_BIT)) {
			memcpy(out, p->data + 4, p->len - 4);
			return p->len - 4;
		}
		int start = p->data[4] | p->data[5] << 8, n = p->data[6] | p->data[7] << 8;
		CHECK(start == len && n == p->len - 8);
		memcpy(out + len, p->data + 8, n);
		len += n;
		if (n != FRAG_SIZE)
			return len;
	}
	return -1;
}

// the Q3 netchan XOR, keyed on challenge ^ sequence and a command string (here empty)
static void scramble(uint8_t *data, int len, int key, const char *s)
{
	int slen = strlen(s);
	for (int i = 0, idx = 0; i < len; i++, idx++) {
		if (idx >= slen) // wraps at the NUL (the original's slots are zero-filled buffers)
			idx = 0;
		int c = slen ? (unsigned char)s[idx] : 0;
		key ^= (c > 127 || c == '%' ? '.' : c) << (i & 1);
		data[i] ^= key;
	}
}

static void test_gamestate(int challenge)
{
	int len = reassemble(1, buf);
	CHECK(len > 4000);
	int ack = buf[0] | buf[1] << 8 | buf[2] << 16 | buf[3] << 24;
	uint8_t block[32768];
	memcpy(block, buf + 4, len - 4);
	scramble(block, len - 4, challenge ^ 1, ""); // client sent no reliable command yet
	int n = Huff_DecodeBlock(block, len - 4, buf2, sizeof buf2);
	if (verbose) {
		printf("gamestate: %d bytes on the wire, reliableAck %d, %d decoded:\n  ", len, ack, n);
		for (int i = 0; i < 64; i++)
			printf("%02x ", buf2[i]);
		printf("\n");
	}
	buf2[n] = 0;
	CHECK(buf2[0] == 2 || memmem(buf2, n, "\x02", 1)); // svc_gamestate
	CHECK(memmem(buf2, n, "mapname", 7) && memmem(buf2, n, "mp_harbor", 9));
	test_gamestate_roundtrip(buf2, n);
	// re-encode: same compressed block (minus the trailing partial byte's pad symbol)
	int m;
	for (m = n; m > 0; m--) {
		uint8_t again[32768];
		int k = Huff_EncodeBlock(buf2, m, again, sizeof again);
		if (k == len - 4) {
			scramble(again, k, challenge ^ 1, "");
			CHECK(!memcmp(again, buf + 4, k));
			if (verbose)
				printf("re-encoded %d plain bytes into the identical %d-byte block\n", m, k);
			return;
		}
	}
	CHECK(!"gamestate does not re-encode to the captured size");
}

// parse a decoded gamestate message, then write it again with our writer: the plain bytes
// must match (this exercises bits, packed values, floats, -0.0, strings)
static void test_gamestate_roundtrip(const uint8_t *plain, int n)
{
	static char cs[MAX_CONFIGSTRINGS][BIG_INFO_STRING];
	static entity_wire_t base[MAX_GENTITIES];
	static int order[2 * MAX_CONFIGSTRINGS + MAX_GENTITIES], kinds[2 * MAX_CONFIGSTRINGS + MAX_GENTITIES];
	static const entity_wire_t null;
	msg_t m;
	MSG_Init(&m, (uint8_t *)plain, n);
	m.cursize = n;
	int nops = 0, ncs = 0, nbase = 0;
	CHECK(MSG_ReadByte(&m) == svc_gamestate);
	int cmdseq = MSG_ReadLong(&m);
	for (;;) {
		int op = MSG_ReadByte(&m);
		if (op == svc_EOF || m.overflowed)
			break;
		if (op == svc_configstring) {
			int i = MSG_ReadShort(&m);
			CHECK(i >= 0 && i < MAX_CONFIGSTRINGS);
			snprintf(cs[i], sizeof cs[i], "%s", MSG_ReadBigString(&m));
			ncs++;
			kinds[nops] = op, order[nops++] = i;
		} else if (op == svc_baseline) {
			int num = MSG_ReadBits(&m, GENTITYNUM_BITS);
			CHECK(MSG_ReadDeltaEntity(&m, &null, &base[num], num));
			nbase++;
			kinds[nops] = op, order[nops++] = num;
		} else {
			CHECK(!"unexpected op in gamestate");
			return;
		}
	}
	int client = MSG_ReadLong(&m), feed = MSG_ReadLong(&m);
	int eof = MSG_ReadByte(&m);
	CHECK(!m.overflowed && eof == svc_EOF);
	if (verbose)
		printf("gamestate: cmd seq %d, %d configstrings, %d baselines, client %d, checksumFeed %d, "
		       "%d of %d plain bytes used\n  cs0 = %.100s\n  cs1 = %s\n",
			cmdseq, ncs, nbase, client, feed, m.readcount, n, cs[0], cs[1]);
	CHECK(strstr(cs[0], "mp_harbor") != NULL);

	static uint8_t out[MAX_MSGLEN];
	msg_t w;
	MSG_Init(&w, out, sizeof out);
	MSG_WriteByte(&w, svc_gamestate);
	MSG_WriteLong(&w, cmdseq);
	for (int i = 0; i < nops; i++) {
		MSG_WriteByte(&w, kinds[i]);
		if (kinds[i] == svc_configstring) {
			MSG_WriteShort(&w, order[i]);
			MSG_WriteString(&w, cs[order[i]]);
		} else {
			MSG_WriteBits(&w, order[i], GENTITYNUM_BITS);
			MSG_WriteDeltaEntity(&w, &null, &base[order[i]], 1);
		}
	}
	MSG_WriteByte(&w, svc_EOF);
	MSG_WriteLong(&w, client);
	MSG_WriteLong(&w, feed);
	MSG_WriteByte(&w, svc_EOF);
	CHECK(w.cursize == m.readcount && !memcmp(out, plain, w.cursize));
	if (w.cursize != m.readcount || memcmp(out, plain, w.cursize))
		for (int i = 0; i < w.cursize; i++)
			if (out[i] != plain[i]) {
				fprintf(stderr, "  first difference at byte %d: wrote %02x, original %02x\n", i, out[i], plain[i]);
				break;
			}
}

// replays the whole session both ways (each side's descramble key depends on the other's
// commands), parses every server message, and re-encodes every snapshot from its delta base:
// the bytes must equal the original server's
static void test_session(int challenge)
{
	static char server_cmds[64][MAX_STRING_CHARS], client_cmds[64][MAX_STRING_CHARS];
	static snapshot_t ring[PACKET_BACKUP];
	static entity_wire_t baselines[MAX_GENTITIES];
	static netchan_t chan;
	static uint8_t msgbuf[MAX_MSGLEN], plain[MAX_MSGLEN * 2], out[MAX_MSGLEN];
	int snaps = 0, exact = 0, dropped = 0, cmds = 0, client_msgs = 0;
	// what the snapshots exercised: playerstate fields that changed, ammo/clip, objectives, HUD elements
	static uint8_t changed[103];
	static playerstate_wire_t first_ps;
	int stats_changed = 0, have_first = 0, ammo_moves = 0, clip_moves = 0, max_objectives = 0, max_hud = 0, prev_clip = -1, prev_ammo = -1;
	memset(&chan, 0, sizeof chan);
	for (int i = 0; i < npackets; i++) {
		packet_t *p = &packets[i];
		if (p->len < 4 || !memcmp(p->data, "\xff\xff\xff\xff", 4))
			continue;
		if (p->send) { // [seq][qport][serverId][msgAck][relAck][block]
			if (p->len < 15)
				continue;
			int server_id = p->data[6], msg_ack, rel_ack;
			memcpy(&msg_ack, p->data + 7, 4);
			memcpy(&rel_ack, p->data + 11, 4);
			uint8_t block[MAX_MSGLEN];
			memcpy(block, p->data + 15, p->len - 15);
			Net_Scramble(block, p->len - 15, challenge ^ server_id ^ msg_ack, server_cmds[rel_ack & 63]);
			msg_t m;
			MSG_Init(&m, plain, sizeof plain);
			m.cursize = Huff_DecodeBlock(block, p->len - 15, plain, sizeof plain);
			client_msgs++;
			while (MSG_ReadBits(&m, 2) == 2 && !m.overflowed) { // clientCommands come first
				int seq = MSG_ReadLong(&m);
				SDL_strlcpy(client_cmds[seq & 63], MSG_ReadString(&m), MAX_STRING_CHARS);
				cmds++;
				if (verbose)
					printf("client command %d: %s\n", seq, client_cmds[seq & 63]);
			}
			continue;
		}
		uint32_t seq;
		int len = Netchan_Process(&chan, p->data, p->len, msgbuf, &seq);
		if (len < 4)
			continue;
		int ack;
		memcpy(&ack, msgbuf, 4);
		Net_Scramble(msgbuf + 4, len - 4, challenge ^ (int)seq, client_cmds[ack & 63]);
		msg_t m;
		MSG_Init(&m, plain, sizeof plain);
		m.cursize = Huff_DecodeBlock(msgbuf + 4, len - 4, plain, sizeof plain);
		for (int op; (op = MSG_ReadByte(&m)) != svc_EOF && !m.overflowed;) {
			if (op == svc_serverCommand) {
				int n = MSG_ReadLong(&m);
				SDL_strlcpy(server_cmds[n & 63], MSG_ReadString(&m), MAX_STRING_CHARS);
			} else if (op == svc_gamestate) {
				static const entity_wire_t null;
				MSG_ReadLong(&m);
				for (int o; (o = MSG_ReadByte(&m)) != svc_EOF && !m.overflowed;) {
					if (o == svc_configstring) {
						MSG_ReadShort(&m);
						MSG_ReadBigString(&m);
					} else {
						int num = MSG_ReadBits(&m, GENTITYNUM_BITS);
						MSG_ReadDeltaEntity(&m, &null, &baselines[num], num);
					}
				}
				MSG_ReadLong(&m);
				MSG_ReadLong(&m);
			} else if (op == svc_snapshot) {
				int start = m.readcount;
				snapshot_t *s = Snap_Read(&m, ring, seq, baselines);
				snaps++;
				if (!s) {
					dropped++;
					continue;
				}
				if (!have_first)
					first_ps = s->ps, have_first = 1;
				int clip = 0, ammo = 0, objs = 0;
				for (int k = 0; k < 103; k++)
					changed[k] |= s->ps.f[k] != first_ps.f[k];
				for (int k = 0; k < 6; k++)
					stats_changed |= (s->ps.stats[k] != first_ps.stats[k]) << k;
				for (int k = 0; k < 64; k++)
					clip += s->ps.ammoclip[k], ammo += s->ps.ammo[k];
				for (int k = 0; k < MAX_OBJECTIVES; k++)
					objs += s->ps.objectives[k].state != 0;
				clip_moves += prev_clip >= 0 && clip != prev_clip, ammo_moves += prev_ammo >= 0 && ammo != prev_ammo;
				prev_clip = clip, prev_ammo = ammo;
				max_objectives = objs > max_objectives ? objs : max_objectives;
				max_hud = s->ps.hud_count[0] + s->ps.hud_count[1] > max_hud ? s->ps.hud_count[0] + s->ps.hud_count[1] : max_hud;
				const snapshot_t *base = s->delta_num ? &ring[(seq - s->delta_num) % PACKET_BACKUP] : NULL;
				msg_t w;
				MSG_Init(&w, out, sizeof out);
				Snap_Write(&w, base, s, baselines);
				int same = w.cursize == m.readcount - start && !memcmp(out, plain + start, w.cursize);
				exact += same;
				if (!same && verbose && snaps - exact <= 3) {
					int d = 0;
					while (d < w.cursize && out[d] == plain[start + d])
						d++;
					printf("snapshot %u (delta %d): wrote %d bytes, original %d, first difference at %d\n", seq,
						s->delta_num, w.cursize, m.readcount - start, d);
				}
			} else {
				printf("op %d in server message %u: stopping this message\n", op, seq);
				break;
			}
		}
	}
	const snapshot_t *last = NULL;
	for (int i = 0; i < PACKET_BACKUP; i++)
		if (ring[i].valid && (!last || ring[i].message_num > last->message_num))
			last = &ring[i];
	int ents = 0;
	for (int i = 0; last && i < MAX_GENTITIES; i++)
		ents += last->ent_present[i];
	if (verbose && last) {
		float org[3];
		memcpy(org, &last->ps.f[2], 4); // player_fields: commandTime, origin[1], origin[0], origin[2]...
		memcpy(org + 1, &last->ps.f[1], 4);
		memcpy(org + 2, &last->ps.f[3], 4);
		printf("session: %d client messages (%d commands), %d snapshots (%d dropped), last at server time %d: "
		       "commandTime %d, origin %.1f %.1f %.1f, %d entities\n",
			client_msgs, cmds, snaps, dropped, last->server_time, last->ps.f[0], org[0], org[1], org[2], ents);
		printf("snapshots re-encoded byte-exact: %d of %d\n", exact, snaps - dropped);
	}
	int nchanged = 0;
	for (int k = 0; k < 103; k++)
		nchanged += changed[k];
	if (verbose) {
		printf("exercised: %d of 103 playerstate fields changed, clip changed %d times, ammo %d, up to %d objectives, up to %d HUD elements, stats changed %#x\n  changed:",
		       nchanged, clip_moves, ammo_moves, max_objectives, max_hud, stats_changed);
		for (int k = 0; k < 103; k++)
			if (changed[k])
				printf(" %s", player_fields[k].name);
		printf("\n");
	}
	int damage = 0;
	for (int k = 0; k < 103; k++)
		damage += changed[k] && !strncmp(player_fields[k].name, "damage", 6);
	if (play) // a playing client's capture: shots, objectives, HUD elements and hits went over the wire
		CHECK(clip_moves > 3 && ammo_moves > 0 && max_objectives > 0 && max_hud > 0 && nchanged > 30 && damage >= 3);
	CHECK(snaps > 100 && dropped == 0);
	CHECK(exact == snaps - dropped);
	CHECK(last && last->ps.f[0] > 0 && ents > 0);
}

int main(int argc, char **argv)
{
	if (argc < 2) {
		fprintf(stderr, "usage: net_capture <capture.log> [-v] [-play]\n");
		return 2;
	}
	for (int i = 2; i < argc; i++)
		verbose |= !strcmp(argv[i], "-v"), play |= !strcmp(argv[i], "-play");
	load(argv[1]);
	int challenge = 0;
	test_connect(&challenge);
	test_gamestate(challenge);
	test_session(challenge);
	printf("%d/%d checks passed (%d packets, challenge %d)\n", checks - failures, checks, npackets, challenge);
	return failures != 0;
}
