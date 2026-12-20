// libcod1 engine: UDP (SDL3_net: one datagram socket, broadcast allowed) and the netchan (sequence
// numbers, fragment reassembly). Addresses stay IPv4 + port in network order (netadr_t), as the
// protocol and servercache.dat have them; SDL3_net's are made from their numeric text once each.
#include "common.h"
#include "msg.h"
#include "net.h"
#include <SDL3/SDL_endian.h>
#include <SDL3_net/SDL_net.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static NET_DatagramSocket *sock, *server_sock; // the client's (any port), the server's (net_port)
static uint16_t server_port; // network order

// the loopback (the original's NA_LOOPBACK): a client sending to 127.0.0.1:<our server's port> while
// that server runs in this process reaches it through memory, from 127.0.0.1:0, and the server's
// answers to 127.0.0.1:0 come back the same way; other players and processes use UDP
#define LOOP_PACKETS 64
#define LOOP_PACKET_SIZE 16384
typedef struct {
	struct {
		int len;
		netadr_t from;
		uint8_t data[LOOP_PACKET_SIZE];
	} p[LOOP_PACKETS];
	unsigned get, send;
} loop_t;
static loop_t *loops; // [0] the client's queue, [1] the server's
static const netadr_t loop_client = {0x0100007f, 0}; // 127.0.0.1:0 (network order)

static int loop_put(int to_server, netadr_t from, const void *data, int len)
{
	if (len > LOOP_PACKET_SIZE)
		return 0;
	if (!loops && !(loops = calloc(2, sizeof *loops)))
		return 0;
	loop_t *l = &loops[to_server];
	if (l->send - l->get >= LOOP_PACKETS) // full: the oldest goes, as a lost datagram would
		l->get++;
	int i = l->send++ % LOOP_PACKETS;
	l->p[i].len = len, l->p[i].from = from;
	memcpy(l->p[i].data, data, len);
	return 1;
}

static int loop_get(int server, netadr_t *from, uint8_t *buf, int size)
{
	loop_t *l = loops ? &loops[server] : NULL;
	if (!l || l->get == l->send)
		return -1;
	int i = l->get++ % LOOP_PACKETS, n = l->p[i].len < size ? l->p[i].len : size;
	*from = l->p[i].from;
	memcpy(buf, l->p[i].data, n);
	return n;
}

void NET_Open(void)
{
	if (sock)
		return;
	if (!NET_Init())
		Com_Error("NET_Open: %s", SDL_GetError());
	SDL_PropertiesID props = SDL_CreateProperties();
	SDL_SetBooleanProperty(props, NET_PROP_DATAGRAM_SOCKET_ALLOW_BROADCAST_BOOLEAN, true); // localservers
	sock = NET_CreateDatagramSocket(NULL, 0, props);
	SDL_DestroyProperties(props);
	if (!sock)
		Com_Error("NET_Open: %s", SDL_GetError());
}

static int from_address(NET_Address *addr, uint16_t port, netadr_t *a);

// the server's socket on port; 0 when it is taken
int NET_OpenServer(int port)
{
	if (server_sock)
		return 1;
	if (!NET_Init())
		Com_Error("NET_OpenServer: %s", SDL_GetError());
	Com_Printf("Opening IP socket: localhost:%i\n", port);
	server_sock = NET_CreateDatagramSocket(NULL, (Uint16)port, 0);
	if (!server_sock) {
		Com_Printf("NET_OpenServer: port %d: %s\n", port, SDL_GetError());
		return 0;
	}
	server_port = SDL_Swap16BE((Uint16)port);
	int n = 0;
	NET_Address **local = NET_GetLocalAddresses(&n);
	for (int i = 0; local && i < n; i++) {
		netadr_t a;
		if (from_address(local[i], 0, &a)) {
			const uint8_t *b = (const uint8_t *)&a.ip;
			if (b[0] != 127)
				Com_Printf("IP: %i.%i.%i.%i\n", b[0], b[1], b[2], b[3]);
		}
	}
	if (local)
		NET_FreeLocalAddresses(local);
	return 1;
}

// ours from SDL3_net's numeric text (its bytes are an opaque sockaddr): "a.b.c.d" or an
// IPv4-mapped "::ffff:a.b.c.d"; 0 for other IPv6
static int from_address(NET_Address *addr, uint16_t port, netadr_t *a)
{
	const char *text = NET_GetAddressString(addr);
	if (!text)
		return 0;
	if (!SDL_strncasecmp(text, "::ffff:", 7))
		text += 7;
	unsigned b[4];
	char end;
	if (sscanf(text, "%u.%u.%u.%u%c", &b[0], &b[1], &b[2], &b[3], &end) != 4 || b[0] > 255 || b[1] > 255 || b[2] > 255 ||
	    b[3] > 255)
		return 0;
	uint8_t *ip = (uint8_t *)&a->ip;
	for (int i = 0; i < 4; i++)
		ip[i] = (uint8_t)b[i];
	a->port = SDL_Swap16BE(port);
	return 1;
}

// SDL3_net's for ours, resolved once (from its numeric text) and kept
// ponytail: never freed, one per address ever sent to (a master list's servers at most)
static NET_Address *to_address(netadr_t a)
{
	static struct entry {
		uint32_t ip;
		NET_Address *addr;
		struct entry *next;
	} *table[1024];
	uint32_t h = (a.ip * 2654435761u) >> 22;
	for (struct entry *e = table[h]; e; e = e->next)
		if (e->ip == a.ip)
			return e->addr;
	const uint8_t *b = (const uint8_t *)&a.ip;
	char text[16];
	snprintf(text, sizeof text, "%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
	NET_Address *addr = NET_ResolveHostname(text);
	if (!addr || NET_WaitUntilResolved(addr, -1) != NET_SUCCESS) {
		if (addr)
			NET_UnrefAddress(addr);
		return NULL;
	}
	struct entry *e = malloc(sizeof *e);
	*e = (struct entry){a.ip, addr, table[h]};
	table[h] = e;
	return addr;
}

void NET_Broadcast(int port, const char *text)
{
	NET_Open();
	NET_OutOfBandPrint((netadr_t){0xffffffff, SDL_Swap16BE((uint16_t)port)}, "%s", text);
}

// "host[:port]": a name or numeric address (blocks while a name resolves, like getaddrinfo)
// ponytail: a name whose first address is IPv6 fails (the protocol is IPv4)
int NET_StringToAdr(const char *s, netadr_t *a)
{
	char host[256];
	int port = PORT_SERVER;
	SDL_strlcpy(host, s, sizeof host);
	char *colon = strrchr(host, ':');
	if (colon) {
		*colon = 0;
		port = atoi(colon + 1);
	}
	if (!NET_Init())
		return 0;
	NET_Address *addr = NET_ResolveHostname(host);
	int ok = addr && NET_WaitUntilResolved(addr, -1) == NET_SUCCESS && from_address(addr, (uint16_t)port, a);
	if (addr)
		NET_UnrefAddress(addr);
	NET_Quit(); // NET_Init's count
	return ok;
}

const char *NET_AdrToString(netadr_t a)
{
	static char s[64];
	if (!a.ip)
		return "bot";
	const uint8_t *b = (const uint8_t *)&a.ip;
	// the port as the original's BigShort, signed: past 32767 negative (quirks.md; NET_StringToAdr
	// takes it back)
	snprintf(s, sizeof s, "%i.%i.%i.%i:%i", b[0], b[1], b[2], b[3], (int16_t)SDL_Swap16BE(a.port));
	return s;
}

static void send_packet(NET_DatagramSocket *s, netadr_t to, const void *data, int len)
{
	if (!to.ip) // a test client
		return;
	if (s == sock && server_sock && to.ip == loop_client.ip && to.port == server_port && loop_put(1, loop_client, data, len))
		return;
	if (s == server_sock && NET_CompareAdr(to, loop_client))
		loop_put(0, (netadr_t){loop_client.ip, server_port}, data, len);
	if (NET_CompareAdr(to, loop_client))
		return;
	NET_Address *addr = to.ip == 0xffffffff ? NULL : to_address(to); // NULL: the broadcast
	if (s && (addr || to.ip == 0xffffffff) && !NET_SendDatagram(s, addr, SDL_Swap16BE(to.port), data, len))
		Com_Printf("NET_SendPacket: %s\n", SDL_GetError());
}

void NET_SendPacket(netadr_t to, const void *data, int len) { send_packet(sock, to, data, len); }

static int get_packet(NET_DatagramSocket *s, netadr_t *from, uint8_t *buf, int size)
{
	for (;;) {
		NET_Datagram *d = NULL;
		if (!s || !NET_ReceiveDatagram(s, &d) || !d)
			return -1;
		int n = d->buflen < size ? d->buflen : size, ok = from_address(d->addr, d->port, from);
		memcpy(buf, d->buf, n);
		NET_DestroyDatagram(d);
		if (ok)
			return n;
	}
}

int NET_GetPacket(netadr_t *from, uint8_t *buf, int size)
{
	int n = loop_get(0, from, buf, size);
	return n >= 0 ? n : get_packet(sock, from, buf, size);
}

int NET_GetServerPacket(netadr_t *from, uint8_t *buf, int size)
{
	int n = loop_get(1, from, buf, size);
	return n >= 0 ? n : get_packet(server_sock, from, buf, size);
}

void NET_ServerOutOfBandPrint(netadr_t to, const char *fmt, ...)
{
	char buf[MAX_MSGLEN] = "\xff\xff\xff\xff";
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf + 4, sizeof buf - 4, fmt, ap);
	va_end(ap);
	send_packet(server_sock, to, buf, 4 + (int)strlen(buf + 4));
}

void NET_OutOfBandPrint(netadr_t to, const char *fmt, ...)
{
	char buf[MAX_MSGLEN] = "\xff\xff\xff\xff";
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf + 4, sizeof buf - 4, fmt, ap);
	va_end(ap);
	NET_SendPacket(to, buf, 4 + strlen(buf + 4));
}

void NET_OutOfBandData(netadr_t to, const uint8_t *data, int len)
{
	uint8_t buf[MAX_MSGLEN] = {0xff, 0xff, 0xff, 0xff};
	memcpy(buf + 4, data, len);
	NET_SendPacket(to, buf, len + 4);
}

int NET_CompareAdr(netadr_t a, netadr_t b) { return a.ip == b.ip && a.port == b.port; }

// ---- netchan

void Netchan_Setup(netchan_t *c, netadr_t adr, int qport)
{
	memset(c, 0, sizeof *c);
	c->remote = adr;
	c->qport = qport;
	c->incoming_sequence = 0;
	c->outgoing_sequence = 1;
}

void Netchan_SetupServer(netchan_t *c, netadr_t adr, int qport)
{
	Netchan_Setup(c, adr, qport);
	c->server = 1;
}

// server -> client: [seq][data], or fragments of FRAGMENT_SIZE ([seq | FRAGMENT_BIT][start][length][data],
// the last one shorter, empty when the message is a whole number of them): the first now, the
// rest one a server frame within the client's rate (0x448b70; the sequence counts once it's all out)
void Netchan_TransmitNextFragment(netchan_t *c) // 0x448980
{
	uint8_t pkt[FRAGMENT_SIZE + 8];
	uint32_t raw = c->outgoing_sequence | FRAGMENT_BIT;
	int start = c->unsent_start, n = c->unsent_length - start < FRAGMENT_SIZE ? c->unsent_length - start : FRAGMENT_SIZE;
	memcpy(pkt, &raw, 4);
	pkt[4] = start & 0xff, pkt[5] = start >> 8 & 0xff;
	pkt[6] = n & 0xff, pkt[7] = n >> 8 & 0xff;
	memcpy(pkt + 8, c->unsent_buffer + start, n);
	send_packet(server_sock, c->remote, pkt, n + 8);
	c->unsent_start += n;
	if (c->unsent_start == c->unsent_length && n != FRAGMENT_SIZE)
		c->outgoing_sequence++, c->unsent = 0;
}

static void transmit_server(netchan_t *c, const uint8_t *data, int len)
{
	if (len > (int)sizeof c->unsent_buffer)
		Com_Error("Netchan_Transmit: length = %i", len);
	c->unsent_start = 0;
	if (len < FRAGMENT_SIZE) {
		uint8_t whole[FRAGMENT_SIZE + 4];
		uint32_t seq = c->outgoing_sequence++;
		memcpy(whole, &seq, 4);
		memcpy(whole + 4, data, len);
		send_packet(server_sock, c->remote, whole, len + 4);
		return;
	}
	c->unsent = 1, c->unsent_length = len;
	memcpy(c->unsent_buffer, data, len);
	Netchan_TransmitNextFragment(c);
}

// client -> server: [seq][qport][data]; client messages stay below one fragment
void Netchan_Transmit(netchan_t *c, const uint8_t *data, int len)
{
	uint8_t pkt[MAX_MSGLEN + 8];
	if (c->server) {
		transmit_server(c, data, len);
		return;
	}
	if (len > FRAGMENT_SIZE)
		Com_Printf("Netchan_Transmit: %d bytes, no client fragmentation yet\n", len);
	uint32_t seq = c->outgoing_sequence++;
	memcpy(pkt, &seq, 4);
	pkt[4] = c->qport & 0xff;
	pkt[5] = c->qport >> 8 & 0xff;
	memcpy(pkt + 6, data, len);
	NET_SendPacket(c->remote, pkt, len + 6);
}

// returns the message length once a whole message is in, else -1; *seq gets its sequence.
// The server's end skips the client's qport after the sequence
int Netchan_Process(netchan_t *c, const uint8_t *pkt, int len, uint8_t *out, uint32_t *seq_out)
{
	int h = c->server ? 6 : 4;
	if (len < h)
		return -1;
	uint32_t raw;
	memcpy(&raw, pkt, 4);
	int frag = !!(raw & FRAGMENT_BIT);
	uint32_t seq = raw & ~FRAGMENT_BIT;
	if ((int)(seq - c->incoming_sequence) <= 0) // old or duplicate
		return -1;
	if (!frag) {
		c->incoming_sequence = seq;
		*seq_out = seq;
		memcpy(out, pkt + h, len - h);
		return len - h;
	}
	if (len < h + 4)
		return -1;
	int start = pkt[h] | pkt[h + 1] << 8, n = pkt[h + 2] | pkt[h + 3] << 8;
	if (seq != c->fragment_sequence) { // a new message
		c->fragment_sequence = seq;
		c->fragment_length = 0;
	}
	if (start != c->fragment_length || n != len - h - 4 || c->fragment_length + n > MAX_MSGLEN)
		return -1; // lost a fragment: wait for the retransmit
	memcpy(c->fragment_buffer + c->fragment_length, pkt + h + 4, n);
	c->fragment_length += n;
	if (n == FRAGMENT_SIZE)
		return -1;
	c->incoming_sequence = seq;
	*seq_out = seq;
	memcpy(out, c->fragment_buffer, c->fragment_length);
	return c->fragment_length;
}

void Net_Scramble(uint8_t *data, int len, int key, const char *s)
{
	int slen = strlen(s);
	for (int i = 0, idx = 0; i < len; i++, idx++) {
		if (idx >= slen)
			idx = 0;
		int c = slen ? (unsigned char)s[idx] : 0;
		key ^= (c > 127 || c == '%' ? '.' : c) << (i & 1);
		data[i] ^= key;
	}
}
