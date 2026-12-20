// WSOCK32 on BSD sockets. SOCKET == fd; sockaddr_in has the same layout on both.
#include "win.h"
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define SOCKET_ERROR -1

static int wsa_error(void)
{
	switch (errno) {
	case EWOULDBLOCK: return 10035;
	case EINTR: return 10004;
	case EINVAL: return 10022;
	case EMSGSIZE: return 10040;
	case EAFNOSUPPORT: return 10047;
	case EADDRINUSE: return 10048;
	case EADDRNOTAVAIL: return 10049;
	case ENETUNREACH: return 10051;
	case ECONNRESET: return 10054;
	case ENOTCONN: return 10057;
	case ECONNREFUSED: return 10061;
	case EHOSTUNREACH: return 10065;
	default: return 10050; // WSAENETDOWN
	}
}

static int fail(void)
{
	teb_current()->last_error = wsa_error();
	return SOCKET_ERROR;
}

#define CHECK(expr) ({ int _r = (expr); _r < 0 ? fail() : _r; })

static int WINAPI WSAStartup(WORD ver, BYTE *data)
{
	memset(data, 0, 400);
	*(WORD *)data = ver;
	*(WORD *)(data + 2) = 0x0101;
	strcpy((char *)data + 4, "libcod1 sockets");
	return 0;
}

static int WINAPI WSACleanup(void) { return 0; }
static int WINAPI WSAGetLastError(void) { return teb_current()->last_error; }
static int WINAPI WSAAsyncSelect(int s, HWND w, UINT msg, LONG ev) { (void)s, (void)w, (void)msg, (void)ev; return 0; }

static int WINAPI socket_(int af, int type, int proto)
{
	if (af != AF_INET) { // IPX and friends
		teb_current()->last_error = 10047;
		return -1;
	}
	return CHECK(socket(af, type, proto));
}

static int WINAPI closesocket(int s) { return CHECK(close(s)); }
static int WINAPI bind_(int s, const struct sockaddr *a, int n) { return CHECK(bind(s, a, n)); }
static int WINAPI connect_(int s, const struct sockaddr *a, int n) { return CHECK(connect(s, a, n)); }
static int WINAPI listen_(int s, int n) { return CHECK(listen(s, n)); }
static int WINAPI accept_(int s, struct sockaddr *a, int *n) { return CHECK(accept(s, a, (socklen_t *)n)); }
static int WINAPI send_(int s, const void *b, int n, int f) { return CHECK(send(s, b, n, f | MSG_NOSIGNAL)); }
static int WINAPI recv_(int s, void *b, int n, int f) { return CHECK(recv(s, b, n, f)); }
// LIBCOD1_NETLOG=<file>: every UDP datagram as "<ms> <send|recv> <ip:port> <hex>" (reference captures)
static void net_log(const char *dir, const struct sockaddr *a, const void *b, int n)
{
	static FILE *f;
	static int tried;
	if (!tried++ && getenv("LIBCOD1_NETLOG"))
		f = fopen(getenv("LIBCOD1_NETLOG"), "w");
	if (!f || n <= 0 || !a || a->sa_family != AF_INET)
		return;
	const struct sockaddr_in *in = (const struct sockaddr_in *)a;
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	fprintf(f, "%lld %s %s:%d ", (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000, dir, inet_ntoa(in->sin_addr), ntohs(in->sin_port));
	for (int i = 0; i < n; i++)
		fprintf(f, "%02x", ((const unsigned char *)b)[i]);
	fputc('\n', f);
	fflush(f);
}

static int WINAPI sendto_(int s, const void *b, int n, int f, const struct sockaddr *a, int al)
{
	int r = CHECK(sendto(s, b, n, f, a, al));
	net_log("send", a, b, r);
	return r;
}

static int WINAPI recvfrom_(int s, void *b, int n, int f, struct sockaddr *a, int *al)
{
	int r = CHECK(recvfrom(s, b, n, f, a, (socklen_t *)al));
	net_log("recv", a, b, r);
	return r;
}
static int WINAPI getsockname_(int s, struct sockaddr *a, int *n) { return CHECK(getsockname(s, a, (socklen_t *)n)); }
static int WINAPI getpeername_(int s, struct sockaddr *a, int *n) { return CHECK(getpeername(s, a, (socklen_t *)n)); }
static int WINAPI gethostname_(char *b, int n) { return CHECK(gethostname(b, n)); }
static uint16_t WINAPI htons_(uint16_t v) { return htons(v); }
static uint32_t WINAPI ntohl_(uint32_t v) { return ntohl(v); }
static uint32_t WINAPI inet_addr_(const char *s) { return inet_addr(s); }

static int map_opt(int *level, int *opt)
{
	if (*level != 0xffff) // IPPROTO_TCP/IP options share numbers where the game uses them
		return 0;
	*level = SOL_SOCKET;
	switch (*opt) {
	case 0x0004: *opt = SO_REUSEADDR; return 0;
	case 0x0020: *opt = SO_BROADCAST; return 0;
	case 0x1001: *opt = SO_SNDBUF; return 0;
	case 0x1002: *opt = SO_RCVBUF; return 0;
	case 0x1007: *opt = SO_ERROR; return 0;
	case 0x0008: *opt = SO_KEEPALIVE; return 0;
	default: return -1;
	}
}

static int WINAPI setsockopt_(int s, int level, int opt, const void *v, int n)
{
	if (map_opt(&level, &opt))
		return 0; // unknown option: pretend
	return CHECK(setsockopt(s, level, opt, v, n));
}

static int WINAPI getsockopt_(int s, int level, int opt, void *v, int *n)
{
	if (map_opt(&level, &opt))
		return 0;
	return CHECK(getsockopt(s, level, opt, v, (socklen_t *)n));
}

static int WINAPI ioctlsocket(int s, LONG cmd, DWORD *arg)
{
	switch ((DWORD)cmd) {
	case 0x8004667e: { // FIONBIO
		int fl = fcntl(s, F_GETFL);
		return CHECK(fcntl(s, F_SETFL, *arg ? fl | O_NONBLOCK : fl & ~O_NONBLOCK));
	}
	case 0x4004667f: { // FIONREAD
		int n = 0;
		int r = CHECK(ioctl(s, FIONREAD, &n));
		*arg = n;
		return r;
	}
	default: return 0;
	}
}

// Windows hostent uses shorts where glibc uses ints
static struct {
	char *name;
	char **aliases;
	int16_t addrtype, length;
	char **addr_list;
} whost;

static void *to_whost(struct hostent *h)
{
	if (!h) {
		teb_current()->last_error = 11001; // WSAHOST_NOT_FOUND
		return NULL;
	}
	whost.name = h->h_name;
	whost.aliases = h->h_aliases;
	whost.addrtype = h->h_addrtype;
	whost.length = h->h_length;
	whost.addr_list = h->h_addr_list;
	return &whost;
}

static void *WINAPI gethostbyname_(const char *name) { return to_whost(gethostbyname(name)); }
static void *WINAPI gethostbyaddr_(const char *a, int n, int t) { return to_whost(gethostbyaddr(a, n, t)); }

#define E(name, fn) {name, (void *)fn}
const struct export wsock32_exports[] = {
	EXPORT(WSAStartup), EXPORT(WSACleanup), EXPORT(WSAGetLastError), EXPORT(WSAAsyncSelect),
	EXPORT(closesocket), EXPORT(ioctlsocket), E("socket", socket_), E("bind", bind_),
	E("connect", connect_), E("listen", listen_), E("accept", accept_), E("send", send_), E("recv", recv_),
	E("sendto", sendto_), E("recvfrom", recvfrom_), E("getsockname", getsockname_),
	E("getpeername", getpeername_), E("gethostname", gethostname_), E("htons", htons_), E("ntohl", ntohl_),
	E("inet_addr", inet_addr_), E("setsockopt", setsockopt_), E("getsockopt", getsockopt_),
	E("gethostbyname", gethostbyname_), E("gethostbyaddr", gethostbyaddr_), {0}};

// imports come by ordinal
static const char *const ordinals[] = {
	[1] = "accept", [2] = "bind", [3] = "closesocket", [4] = "connect", [5] = "getpeername",
	[6] = "getsockname", [7] = "getsockopt", [9] = "htons", [10] = "inet_addr", [12] = "ioctlsocket",
	[13] = "listen", [14] = "ntohl", [16] = "recv", [17] = "recvfrom", [19] = "send", [20] = "sendto",
	[21] = "setsockopt", [23] = "socket", [51] = "gethostbyaddr", [52] = "gethostbyname",
	[57] = "gethostname", [101] = "WSAAsyncSelect", [111] = "WSAGetLastError", [115] = "WSAStartup",
	[116] = "WSACleanup",
};

static void *by_ordinal(const char *name)
{
	unsigned n = name[0] == '#' ? (unsigned)atoi(name + 1) : 0;
	if (!n || n >= sizeof ordinals / sizeof *ordinals || !ordinals[n])
		return NULL;
	for (const struct export *e = wsock32_exports; e->name; e++)
		if (!strcmp(e->name, ordinals[n]))
			return e->fn;
	return NULL;
}

const struct module_def wsock32_module = {"wsock32.dll", wsock32_exports, by_ordinal, NULL};
