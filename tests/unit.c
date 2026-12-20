// Unit tests for the Win32 layer, called the way the game calls it:
// looked up by DLL + name, stdcall. Runs in a scratch dir (needs a display for the window tests).
#define _GNU_SOURCE
#include "../src/win.h"
#include <SDL3/SDL.h>
#include <setjmp.h>
#include <arpa/inet.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static int failures, checks;

#define CHECK(cond) \
	do { \
		checks++; \
		if (!(cond)) { \
			failures++; \
			fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
		} \
	} while (0)

#define API(dll, ret, name, ...) ret(WINAPI *name)(__VA_ARGS__) = need(dll, #name)

static void *need(const char *dll, const char *name)
{
	void *fn = module_lookup(dll, name);
	if (!fn) {
		fprintf(stderr, "missing export %s!%s\n", dll, name);
		exit(1);
	}
	return fn;
}

static char scratch[4096], wscratch[4096]; // host and "C:\..." forms

// ---- paths

static void test_paths(void)
{
	mkdir("Main", 0755);
	mkdir("Main/Sub", 0755);
	CHECK(!strcmp(host_path("main\\SUB\\new.txt"), "Main/Sub/new.txt"));
	CHECK(!strcmp(host_path("C:\\tmp"), "/tmp"));
	char w[256];
	win_path("/a/b", w, sizeof w);
	CHECK(!strcmp(w, "C:\\a\\b"));
}

// ---- files

typedef struct {
	DWORD attrs, created[2], accessed[2], written[2], size_hi, size_lo, reserved[2];
	char name[260], alt[14];
} FINDDATA;

static void test_files(void)
{
	API("kernel32.dll", HANDLE, CreateFileA, LPCSTR, DWORD, DWORD, void *, DWORD, DWORD, HANDLE);
	API("kernel32.dll", BOOL, WriteFile, HANDLE, const void *, DWORD, DWORD *, void *);
	API("kernel32.dll", BOOL, ReadFile, HANDLE, void *, DWORD, DWORD *, void *);
	API("kernel32.dll", DWORD, SetFilePointer, HANDLE, LONG, LONG *, DWORD);
	API("kernel32.dll", BOOL, CloseHandle, HANDLE);
	API("kernel32.dll", DWORD, GetFileAttributesA, LPCSTR);
	API("kernel32.dll", DWORD, GetLastError, void);
	API("kernel32.dll", HANDLE, FindFirstFileA, LPCSTR, FINDDATA *);
	API("kernel32.dll", BOOL, FindNextFileA, HANDLE, FINDDATA *);
	API("kernel32.dll", BOOL, FindClose, HANDLE);
	API("kernel32.dll", BOOL, MoveFileA, LPCSTR, LPCSTR);
	API("kernel32.dll", BOOL, CopyFileA, LPCSTR, LPCSTR, BOOL);
	API("kernel32.dll", BOOL, DeleteFileA, LPCSTR);
	API("kernel32.dll", DWORD, GetCurrentDirectoryA, DWORD, LPSTR);
	API("kernel32.dll", DWORD, GetFullPathNameA, LPCSTR, DWORD, LPSTR, LPSTR *);

	char cwd[512];
	CHECK(GetCurrentDirectoryA(sizeof cwd, cwd) && !strcmp(cwd, wscratch));
	char full[512], *part;
	GetFullPathNameA("main\\x.cfg", sizeof full, full, &part);
	CHECK(!strncmp(full, wscratch, strlen(wscratch)) && !strcmp(part, "x.cfg"));

	char path[4200];
	snprintf(path, sizeof path, "%s\\MAIN\\sub\\File.TXT", wscratch); // absolute, wrong case
	HANDLE h = CreateFileA(path, 0xc0000000, 0, NULL, 2, 0, NULL); // RW, CREATE_ALWAYS
	CHECK(h != INVALID_HANDLE_VALUE);
	DWORD n = 0;
	CHECK(WriteFile(h, "hello world", 11, &n, NULL) && n == 11);
	CHECK(SetFilePointer(h, 0, NULL, 2) == 11); // FILE_END
	CHECK(SetFilePointer(h, 6, NULL, 0) == 6);
	char buf[16] = {0};
	CHECK(ReadFile(h, buf, sizeof buf, &n, NULL) && n == 5 && !memcmp(buf, "world", 5));
	CHECK(ReadFile(h, buf, sizeof buf, &n, NULL) && n == 0); // EOF is success with 0 bytes
	CloseHandle(h);
	CHECK(access("Main/Sub/File.TXT", F_OK) == 0);

	CHECK(CreateFileA("main\\sub\\missing.txt", 0x80000000, 0, NULL, 3, 0, NULL) == INVALID_HANDLE_VALUE);
	CHECK(GetLastError() == 2);
	CHECK(GetFileAttributesA("main") == 0x10);
	CHECK(GetFileAttributesA("main\\sub\\file.txt") == 0x80);
	CHECK(GetFileAttributesA("nope") == 0xffffffff && GetLastError() == 2);
	{ // the MP/SP buttons start the other exe; LIBCOD1_SP_EXE redirects it (here: to nowhere)
		API("kernel32.dll", BOOL, CreateProcessA, LPCSTR, LPSTR, void *, void *, BOOL, DWORD, void *, LPCSTR, void *, DWORD *);
		char cmd[] = "\"C:\\Program Files\\Call of Duty\\CoDSP.exe\" +set x 1";
		DWORD pi[4] = {0};
		setenv("LIBCOD1_SP_EXE", "/nonexistent/CoDSP.exe", 1);
		CHECK(!CreateProcessA(NULL, cmd, NULL, NULL, 0, 0, NULL, NULL, NULL, pi) && GetLastError() == 2 && !pi[2]);
		unsetenv("LIBCOD1_SP_EXE");
	}

	FINDDATA fd;
	h = FindFirstFileA("main\\sub\\*.txt", &fd); // case-insensitive pattern
	CHECK(h != INVALID_HANDLE_VALUE && !strcmp(fd.name, "File.TXT") && fd.size_lo == 11);
	CHECK(!FindNextFileA(h, &fd) && GetLastError() == 18);
	FindClose(h);
	int entries = 0;
	h = FindFirstFileA("main\\*.*", &fd); // "*.*" matches names without a dot, and . / ..
	for (BOOL ok = h != INVALID_HANDLE_VALUE; ok; ok = FindNextFileA(h, &fd))
		entries++;
	FindClose(h);
	CHECK(entries == 3);
	CHECK(FindFirstFileA("main\\*.pk3", &fd) == INVALID_HANDLE_VALUE);

	CHECK(CopyFileA("main\\sub\\file.txt", "main\\copy.txt", FALSE));
	CHECK(!CopyFileA("main\\sub\\file.txt", "main\\copy.txt", TRUE)); // fail if exists
	CHECK(MoveFileA("main\\copy.txt", "main\\moved.txt"));
	CHECK(GetFileAttributesA("main\\moved.txt") == 0x80 && GetFileAttributesA("main\\copy.txt") == 0xffffffff);
	CHECK(DeleteFileA("main\\moved.txt") && GetFileAttributesA("main\\moved.txt") == 0xffffffff);
}

// ---- memory, threads, atomics

static void test_memory(void)
{
	API("kernel32.dll", HANDLE, HeapCreate, DWORD, size_t, size_t);
	API("kernel32.dll", void *, HeapAlloc, HANDLE, DWORD, size_t);
	API("kernel32.dll", void *, HeapReAlloc, HANDLE, DWORD, void *, size_t);
	API("kernel32.dll", size_t, HeapSize, HANDLE, DWORD, const void *);
	API("kernel32.dll", BOOL, HeapFree, HANDLE, DWORD, void *);
	API("kernel32.dll", void *, VirtualAlloc, void *, size_t, DWORD, DWORD);
	API("kernel32.dll", BOOL, VirtualFree, void *, size_t, DWORD);
	API("kernel32.dll", DWORD, TlsAlloc, void);
	API("kernel32.dll", BOOL, TlsSetValue, DWORD, void *);
	API("kernel32.dll", void *, TlsGetValue, DWORD);
	API("kernel32.dll", LONG, InterlockedIncrement, LONG *);
	API("kernel32.dll", LONG, InterlockedCompareExchange, LONG *, LONG, LONG);
	API("kernel32.dll", void, InitializeCriticalSection, void *);
	API("kernel32.dll", void, EnterCriticalSection, void *);
	API("kernel32.dll", void, LeaveCriticalSection, void *);

	HANDLE heap = HeapCreate(0, 0, 0);
	unsigned char *p = HeapAlloc(heap, 8, 100); // HEAP_ZERO_MEMORY
	CHECK(p && p[0] == 0 && p[99] == 0 && HeapSize(heap, 0, p) >= 100);
	memset(p, 0xaa, 100);
	p = HeapReAlloc(heap, 8, p, 5000);
	CHECK(p && p[99] == 0xaa && p[100] == 0 && p[4999] == 0);
	HeapFree(heap, 0, p);

	char *r = VirtualAlloc(NULL, 1 << 20, 0x2000, 4); // MEM_RESERVE
	CHECK(r != NULL);
	CHECK(VirtualAlloc(r + 65536, 4096, 0x1000, 4) == r + 65536); // MEM_COMMIT inside
	r[65536] = 1;
	CHECK(VirtualFree(r + 65536, 4096, 0x4000)); // MEM_DECOMMIT -> zero again
	CHECK(r[65536] == 0);
	CHECK(VirtualFree(r, 0, 0x8000));

	DWORD slot = TlsAlloc();
	CHECK(slot < 64 && TlsGetValue(slot) == NULL);
	TlsSetValue(slot, (void *)0x1234);
	CHECK(TlsGetValue(slot) == (void *)0x1234);

	LONG v = 41;
	CHECK(InterlockedIncrement(&v) == 42 && v == 42);
	CHECK(InterlockedCompareExchange(&v, 7, 42) == 42 && v == 7);
	CHECK(InterlockedCompareExchange(&v, 9, 42) == 7 && v == 7);

	void *cs[6];
	InitializeCriticalSection(cs);
	EnterCriticalSection(cs);
	EnterCriticalSection(cs); // recursive, like Windows
	LeaveCriticalSection(cs);
	LeaveCriticalSection(cs);
	CHECK(1);
}

// ---- strings, locale, time

static void test_strings_time(void)
{
	API("kernel32.dll", int, MultiByteToWideChar, UINT, DWORD, LPCSTR, int, WCHAR *, int);
	API("kernel32.dll", int, WideCharToMultiByte, UINT, DWORD, const WCHAR *, int, LPSTR, int, LPCSTR, BOOL *);
	API("kernel32.dll", int, CompareStringA, DWORD, DWORD, LPCSTR, int, LPCSTR, int);
	API("kernel32.dll", int, LCMapStringA, DWORD, DWORD, LPCSTR, int, LPSTR, int);
	API("kernel32.dll", BOOL, QueryPerformanceFrequency, int64_t *);
	API("kernel32.dll", BOOL, QueryPerformanceCounter, int64_t *);
	API("kernel32.dll", void, GetSystemTimeAsFileTime, DWORD *);
	API("kernel32.dll", BOOL, FileTimeToSystemTime, const DWORD *, WORD *);
	API("kernel32.dll", DWORD, GetTimeZoneInformation, void *);
	API("winmm.dll", DWORD, timeGetTime, void);
	API("kernel32.dll", void, Sleep, DWORD);

	WCHAR w[16];
	CHECK(MultiByteToWideChar(1252, 0, "h\xe9!", -1, NULL, 0) == 4);
	CHECK(MultiByteToWideChar(1252, 0, "h\xe9!", -1, w, 16) == 4 && w[1] == 0xe9 && w[3] == 0);
	char a[16];
	CHECK(WideCharToMultiByte(1252, 0, w, -1, a, 16, NULL, NULL) == 4 && !strcmp(a, "h\xe9!"));
	CHECK(CompareStringA(0, 1, "ABC", -1, "abc", -1) == 2); // NORM_IGNORECASE -> CSTR_EQUAL
	CHECK(CompareStringA(0, 0, "abc", -1, "abd", -1) == 1);
	CHECK(LCMapStringA(0, 0x200, "abc", 3, a, 16) == 3 && !memcmp(a, "ABC", 3)); // LCMAP_UPPERCASE

	int64_t f, c1, c2;
	QueryPerformanceFrequency(&f);
	QueryPerformanceCounter(&c1);
	DWORD t1 = timeGetTime();
	Sleep(20);
	QueryPerformanceCounter(&c2);
	DWORD dt = timeGetTime() - t1;
	CHECK(dt >= 19 && dt < 200);
	CHECK((c2 - c1) * 1000 / f >= 19);

	DWORD ft[2];
	GetSystemTimeAsFileTime(ft);
	uint64_t unix_s = ((((uint64_t)ft[1] << 32) | ft[0]) / 10000000ull) - 11644473600ull;
	CHECK(llabs((long long)unix_s - (long long)time(NULL)) <= 1);
	DWORD known[2] = {0x256d4000, 0x01bf53eb}; // 2000-01-01 00:00:00 UTC
	WORD st[8];
	FileTimeToSystemTime(known, st);
	CHECK(st[0] == 2000 && st[1] == 1 && st[3] == 1 && st[4] == 0);
	// the host's UTC offset as the bias (minutes, UTC = local + bias): the CRT's localtime is the host's
	LONG tzi[43];
	time_t now = time(NULL);
	struct tm lt;
	localtime_r(&now, &lt);
	CHECK(GetTimeZoneInformation(tzi) == 0 && tzi[0] == -lt.tm_gmtoff / 60);
}

// ---- registry

static void test_registry(void)
{
	API("advapi32.dll", LONG, RegCreateKeyA, HANDLE, LPCSTR, HANDLE *);
	API("advapi32.dll", LONG, RegOpenKeyA, HANDLE, LPCSTR, HANDLE *);
	API("advapi32.dll", LONG, RegSetValueExA, HANDLE, LPCSTR, DWORD, DWORD, const BYTE *, DWORD);
	API("advapi32.dll", LONG, RegQueryValueExA, HANDLE, LPCSTR, DWORD *, DWORD *, BYTE *, DWORD *);
	API("advapi32.dll", LONG, RegCloseKey, HANDLE);

	HANDLE k;
	CHECK(RegCreateKeyA((HANDLE)0x80000002, "SOFTWARE\\Activision\\Call of Duty", &k) == 0);
	CHECK(RegSetValueExA(k, "codkey", 0, 1, (const BYTE *)"TESTKEY", 8) == 0);
	RegCloseKey(k);

	CHECK(RegOpenKeyA((HANDLE)0x80000002, "software\\activision\\call of duty", &k) == 0); // case-insensitive
	BYTE data[64];
	DWORD type = 0, size = 4;
	CHECK(RegQueryValueExA(k, "CODKEY", NULL, &type, data, &size) == 234 && size == 8); // ERROR_MORE_DATA
	size = sizeof data;
	CHECK(RegQueryValueExA(k, "codkey", NULL, &type, data, &size) == 0 && type == 1 && !strcmp((char *)data, "TESTKEY"));
	CHECK(RegQueryValueExA(k, "missing", NULL, &type, data, &size) == 2);
	RegCloseKey(k);
	CHECK(access("registry.txt", F_OK) == 0);
}

// ---- stdcall thunks (opengl32) and Miles stubs

static double cdecl_mix(int a, double b, float c, int d) { return a + b * 2 + c * 3 + d * 4; }

static void test_thunks(void)
{
	double(WINAPI * mix)(int, double, float, int) = stdcall_thunk((void *)cdecl_mix, 20);
	CHECK(mix(1, 2.5, 3.0f, 4) == 1 + 5 + 9 + 16);
	CHECK(mix(-1, 0.5, -2.0f, 0) == -1 + 1 - 6); // stack stays balanced across calls

	int(WINAPI * stop)(void *) = need("mss32.dll", "_AIL_stop_sample@4"); // generic: return 0, pop 4
	int(WINAPI * pan)(void *, int, int) = need("mss32.dll", "_AIL_set_sample_volume_pan@12");
	CHECK(stop(NULL) == 0 && pan(NULL, 1, 2) == 0);
}

// ---- Miles WAV parsing

static void test_wav(void)
{
	int(WINAPI * _AIL_WAV_info)(const BYTE *, void *) = need("mss32.dll", "_AIL_WAV_info@8");
	BYTE wav[44 + 400] = "RIFF....WAVEfmt ";
	*(DWORD *)(wav + 4) = sizeof wav - 8;
	*(DWORD *)(wav + 16) = 16;
	*(WORD *)(wav + 20) = 1;	     // PCM
	*(WORD *)(wav + 22) = 2;	     // stereo
	*(DWORD *)(wav + 24) = 22050;
	*(WORD *)(wav + 32) = 4;	     // block align
	*(WORD *)(wav + 34) = 16;
	memcpy(wav + 36, "data", 4);
	*(DWORD *)(wav + 40) = 400;
	struct {
		int format;
		const void *data;
		DWORD len, rate;
		int bits, channels;
		DWORD samples, block_size;
		const void *initial;
	} info;
	CHECK(_AIL_WAV_info(wav, &info) == 1);
	CHECK(info.format == 1 && info.channels == 2 && info.rate == 22050 && info.bits == 16);
	CHECK(info.len == 400 && info.data == wav + 44 && info.samples == 100);
	CHECK(_AIL_WAV_info((const BYTE *)"not a wav file at all", &info) == 0);
}

// ---- sockets

static void test_sockets(void)
{
	API("wsock32.dll", int, WSAStartup, WORD, BYTE *);
	API("wsock32.dll", int, socket, int, int, int);
	API("wsock32.dll", int, bind, int, const void *, int);
	API("wsock32.dll", int, getsockname, int, void *, int *);
	API("wsock32.dll", int, sendto, int, const void *, int, int, const void *, int);
	API("wsock32.dll", int, recvfrom, int, void *, int, int, void *, int *);
	API("wsock32.dll", int, ioctlsocket, int, LONG, DWORD *);
	API("wsock32.dll", int, WSAGetLastError, void);
	API("wsock32.dll", int, closesocket, int);
	API("wsock32.dll", void *, gethostbyname, const char *);
	int(WINAPI * startup_by_ordinal)(WORD, BYTE *) = need("wsock32.dll", "#115");
	CHECK(startup_by_ordinal == WSAStartup);

	BYTE wsa[400];
	CHECK(WSAStartup(0x0101, wsa) == 0);
	CHECK(socket(6, 2, 0) == -1 && WSAGetLastError() == 10047); // AF_IPX: not supported

	int s = socket(2, 2, 17);
	CHECK(s >= 0);
	struct sockaddr_in addr = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
	CHECK(bind(s, &addr, sizeof addr) == 0);
	int len = sizeof addr;
	CHECK(getsockname(s, &addr, &len) == 0 && addr.sin_port != 0);
	DWORD nb = 1;
	CHECK(ioctlsocket(s, (LONG)0x8004667e, &nb) == 0); // FIONBIO
	char buf[32];
	CHECK(recvfrom(s, buf, sizeof buf, 0, NULL, NULL) == -1 && WSAGetLastError() == 10035); // WSAEWOULDBLOCK
	CHECK(sendto(s, "ping", 4, 0, &addr, sizeof addr) == 4);
	usleep(10000);
	struct sockaddr_in from;
	len = sizeof from;
	CHECK(recvfrom(s, buf, sizeof buf, 0, &from, &len) == 4 && !memcmp(buf, "ping", 4));
	closesocket(s);

	struct {
		char *name;
		char **aliases;
		short type, length;
		char **addrs;
	} *h = gethostbyname("localhost");
	CHECK(h && h->type == AF_INET && h->length == 4 && h->addrs[0][0] == 127);
}

// ---- waveOut (SDL audio; run with SDL_AUDIO_DRIVER=disk or dummy)

static void test_waveout(void)
{
	API("winmm.dll", UINT, waveOutOpen, void **, UINT, const void *, DWORD, DWORD, DWORD);
	API("winmm.dll", UINT, waveOutPrepareHeader, void *, void *, UINT);
	API("winmm.dll", UINT, waveOutWrite, void *, void *, UINT);
	API("winmm.dll", UINT, waveOutReset, void *);
	API("winmm.dll", UINT, waveOutUnprepareHeader, void *, void *, UINT);
	API("winmm.dll", UINT, waveOutClose, void *);
	API("kernel32.dll", void, Sleep, DWORD);

	struct __attribute__((packed)) {
		WORD tag, channels;
		DWORD rate, bps;
		WORD align, bits, extra;
	} fmt = {1, 2, 44100, 44100 * 4, 4, 16, 0};
	void *wo = NULL;
	CHECK(waveOutOpen(&wo, 0xffffffff, &fmt, 0, 0, 0) == 0 && wo);
	static short pcm[2][4410 * 2]; // 2 x 100 ms
	struct {
		void *data;
		DWORD len, rec, user, flags, loops;
		void *next;
		DWORD res;
	} h[2] = {{pcm[0], sizeof pcm[0]}, {pcm[1], sizeof pcm[1]}};
	for (int i = 0; i < 2; i++) {
		waveOutPrepareHeader(wo, &h[i], sizeof h[i]);
		CHECK(waveOutWrite(wo, &h[i], sizeof h[i]) == 0 && (h[i].flags & 0x10)); // WHDR_INQUEUE
	}
	int ms = 0;
	while (!(h[0].flags & 1) && ms < 1000)
		Sleep(5), ms += 5;
	CHECK(h[0].flags & 1); // WHDR_DONE once all but the 40 ms latency budget has played
	CHECK(ms >= 30 && ms < 400);
	CHECK(!(h[1].flags & 1));
	CHECK(waveOutUnprepareHeader(wo, &h[1], sizeof h[1]) == 33); // still playing
	waveOutReset(wo);
	CHECK((h[1].flags & 1) && !(h[1].flags & 0x10));
	CHECK(waveOutClose(wo) == 0);

	// Miles' driver check: a tiny buffer must be done before the millisecond clock ticks
	CHECK(waveOutOpen(&wo, 0xffffffff, &fmt, 0, 0, 0) == 0);
	h[0].len = 4, h[0].flags = 0;
	waveOutPrepareHeader(wo, &h[0], sizeof h[0]);
	waveOutWrite(wo, &h[0], sizeof h[0]);
	CHECK(h[0].flags & 1);
	Sleep(20); // let the watcher send WOM_DONE and drop it from the queue
	CHECK(waveOutClose(wo) == 0);
}

// ---- windows and input (needs a display)

static int got_create;
static UINT last_msg;
static DWORD last_wp;
static LONG last_lp;

static LONG WINAPI test_proc(HWND w, UINT msg, DWORD wp, LONG lp)
{
	(void)w;
	if (msg == 1)
		got_create++;
	last_msg = msg, last_wp = wp, last_lp = lp;
	return 0;
}

// DirectDraw: only the video memory query (the first-run autoconfig)
static void test_ddraw(void)
{
	API("ddraw.dll", LONG, DirectDrawCreateEx, void *, void **, void *, void *);
	void **dd = NULL;
	CHECK(DirectDrawCreateEx(NULL, (void **)&dd, NULL, NULL) == 0 && dd);
	LONG(WINAPI * vidmem)(void *, void *, DWORD *, DWORD *) = ((void **)*dd)[23];
	DWORD caps[4] = {0x4000}, total = 0, free_ = 0;
	CHECK(vidmem(dd, caps, &total, &free_) == 0 && total >= 256u << 20 && free_ <= total);
}

static void test_windows(void)
{
	API("user32.dll", WORD, RegisterClassA, const void *);
	API("user32.dll", HWND, CreateWindowExA, DWORD, LPCSTR, LPCSTR, DWORD, int, int, int, int, HWND, HANDLE, HANDLE, void *);
	API("user32.dll", LONG, SetWindowLongA, HWND, int, LONG);
	API("user32.dll", LONG, CallWindowProcA, void *, HWND, UINT, DWORD, LONG);
	API("user32.dll", HDC, GetDC, HWND);
	API("gdi32.dll", BOOL, SetPixelFormat, HDC, int, const void *);
	API("user32.dll", BOOL, PeekMessageA, void *, HWND, UINT, UINT, UINT);
	API("user32.dll", LONG, DispatchMessageA, const void *);
	API("user32.dll", int, ShowCursor, BOOL);
	API("user32.dll", BOOL, GetCursorPos, LONG *);
	API("user32.dll", BOOL, SetCursorPos, int, int);

	struct {
		UINT style;
		void *proc;
		int a, b;
		HANDLE i, ic, cu, br;
		LPCSTR menu, name;
	} wc = {0, (void *)test_proc, 0, 0, 0, 0, 0, 0, NULL, "TestClass"};
	CHECK(RegisterClassA(&wc) != 0);
	HWND w = CreateWindowExA(0, "TestClass", "test", 0, 0, 0, 320, 240, NULL, NULL, NULL, NULL);
	CHECK(w && got_create == 1);
	LONG old = SetWindowLongA(w, -4, (LONG)(uintptr_t)test_proc); // GWL_WNDPROC subclassing
	CHECK(old == (LONG)(uintptr_t)test_proc);
	CallWindowProcA((void *)(uintptr_t)old, w, 0x1234, 5, 6);
	CHECK(last_msg == 0x1234 && last_wp == 5 && last_lp == 6);

	CHECK(SetPixelFormat(GetDC(w), 1, NULL)); // creates the SDL GL window
	{ // gamma ramp: identity until set, then read back (gamma.c applies it at SwapBuffers)
		API("gdi32.dll", BOOL, GetDeviceGammaRamp, HDC, WORD *);
		API("gdi32.dll", BOOL, SetDeviceGammaRamp, HDC, const WORD *);
		static WORD r[768], back[768];
		CHECK(GetDeviceGammaRamp(GetDC(w), r) && r[0] == 0 && r[128] == 128 * 257 && r[767] == 65535);
		for (int i = 0; i < 768; i++)
			r[i] = (i & 255) < 128 ? (i & 255) * 2 * 257 : 65535; // overbright x2
		CHECK(SetDeviceGammaRamp(GetDC(w), r) && GetDeviceGammaRamp(GetDC(w), back) && !memcmp(r, back, sizeof r));
		for (int i = 0; i < 768; i++)
			r[i] = (i & 255) * 257;
		SetDeviceGammaRamp(GetDC(w), r);
	}

	struct {
		HWND hwnd;
		UINT message;
		DWORD wp;
		LONG lp, time, x, y;
	} m;
	while (PeekMessageA(&m, NULL, 0, 0, 1)) // drain the initial WM_ACTIVATE etc.
		;

	// keyboard: Q3 reads the PC set-1 scancode from lParam bits 16-23, extended flag bit 24
	SDL_Event e = {.key = {.type = SDL_EVENT_KEY_DOWN, .scancode = SDL_SCANCODE_W, .down = true}};
	SDL_PushEvent(&e);
	CHECK(PeekMessageA(&m, NULL, 0, 0, 1) && m.message == 0x100 && m.wp == 'W' && ((m.lp >> 16) & 0x1ff) == 0x11);
	CHECK(PeekMessageA(&m, NULL, 0, 0, 1) && m.message == 0x102 && m.wp == 'w'); // WM_CHAR from the layout
	e.key.mod = SDL_KMOD_LSHIFT;
	SDL_PushEvent(&e);
	CHECK(PeekMessageA(&m, NULL, 0, 0, 1) && m.message == 0x100);
	CHECK(PeekMessageA(&m, NULL, 0, 0, 1) && m.message == 0x102 && m.wp == 'W');
	e.key.mod = SDL_KMOD_LCTRL, e.key.scancode = SDL_SCANCODE_V;
	SDL_PushEvent(&e);
	CHECK(PeekMessageA(&m, NULL, 0, 0, 1) && m.message == 0x100);
	CHECK(PeekMessageA(&m, NULL, 0, 0, 1) && m.message == 0x102 && m.wp == 22); // ^V pastes in the console
	e.key.mod = 0;
	e.key.type = SDL_EVENT_KEY_UP, e.key.scancode = SDL_SCANCODE_UP, e.key.down = false;
	SDL_PushEvent(&e);
	CHECK(PeekMessageA(&m, NULL, 0, 0, 1) && m.message == 0x101 && ((m.lp >> 16) & 0x1ff) == 0x148 && (m.lp >> 30 & 3) == 3);
	DispatchMessageA(&m);
	// punctuation/keypad VKs and MapVirtualKeyA, which CoD's MapKey asks for keys its table lacks
	API("user32.dll", UINT, MapVirtualKeyA, UINT, UINT);
	e.key.type = SDL_EVENT_KEY_DOWN, e.key.down = true, e.key.scancode = SDL_SCANCODE_MINUS;
	SDL_PushEvent(&e);
	CHECK(PeekMessageA(&m, NULL, 0, 0, 1) && m.message == 0x100 && m.wp == 0xbd); // VK_OEM_MINUS
	CHECK(PeekMessageA(&m, NULL, 0, 0, 1) && m.message == 0x102 && m.wp == '-');
	CHECK(MapVirtualKeyA(0xbd, 2) == '-' && MapVirtualKeyA(0xdb, 2) == '[' && MapVirtualKeyA('A', 2) == 'A');
	CHECK(MapVirtualKeyA('A', 0) == 0x1e && MapVirtualKeyA(0x1e, 1) == 'A' && MapVirtualKeyA(0x24, 0) == 0x47);
	CHECK(MapVirtualKeyA(0x67, 2) == 0); // VK_NUMPAD7: the game's own table handles it
	e.key.scancode = SDL_SCANCODE_HOME; // edit Home: VK_HOME + extended bit; keypad 7: VK_NUMPAD7
	SDL_PushEvent(&e);
	CHECK(PeekMessageA(&m, NULL, 0, 0, 1) && m.message == 0x100 && m.wp == 0x24 && (m.lp >> 24 & 1));
	e.key.scancode = SDL_SCANCODE_KP_7;
	SDL_PushEvent(&e);
	CHECK(PeekMessageA(&m, NULL, 0, 0, 1) && m.message == 0x100 && m.wp == 0x67 && !(m.lp >> 24 & 1));
	while (PeekMessageA(&m, NULL, 0, 0, 1)) // WM_CHARs
		;
	CHECK(last_msg == 0x101);

	// mouse: grabbed cursor (ShowCursor < 0) moves by relative motion from wherever the game put it
	ShowCursor(FALSE);
	SetCursorPos(400, 300);
	e = (SDL_Event){.motion = {.type = SDL_EVENT_MOUSE_MOTION, .xrel = 7, .yrel = -3}};
	SDL_PushEvent(&e);
	LONG pt[2];
	GetCursorPos(pt);
	CHECK(pt[0] == 407 && pt[1] == 297);
	ShowCursor(TRUE);
	e = (SDL_Event){.button = {.type = SDL_EVENT_MOUSE_BUTTON_DOWN, .button = 3, .down = true}};
	SDL_PushEvent(&e);
	while (PeekMessageA(&m, NULL, 0, 0, 1) && m.message != 0x204)
		;
	CHECK(m.message == 0x204 && (m.wp & 2)); // WM_RBUTTONDOWN with MK_RBUTTON
}

// ---- structured exceptions: RaiseException walks the fs:[0] chain, RtlUnwind unwinds to a frame

struct reg {
	struct reg *next;
	int (*handler)(DWORD *rec, struct reg *r, void *ctx, void *dispatch);
};
static int seh_calls[3], seh_flags[3];
static jmp_buf seh_catch;
static struct reg *seh_outer;
static int seh_resume(DWORD *rec, struct reg *r, void *ctx, void *d) // ExceptionContinueExecution
{
	(void)r, (void)ctx, (void)d;
	seh_calls[0]++, seh_flags[0] = (int)rec[1];
	return 0;
}
static int seh_pass(DWORD *rec, struct reg *r, void *ctx, void *d) // ExceptionContinueSearch
{
	(void)r, (void)ctx, (void)d;
	seh_calls[1]++, seh_flags[1] = (int)rec[1];
	return 1;
}
static int seh_catcher(DWORD *rec, struct reg *r, void *ctx, void *d) // as __CxxFrameHandler: unwind, then the catch
{
	(void)ctx, (void)d;
	API("kernel32.dll", DWORD, RtlUnwind, void *, void *, void *, DWORD);
	seh_calls[2]++, seh_flags[2] = (int)rec[1];
	if (rec[1] & 2) // called again while unwinding
		return 1;
	// NT's dispatcher registration on top while a handler runs (MSVC's _UnwindNestedFrames relinks it)
	struct reg *top = teb_current()->seh;
	CHECK(top->handler != seh_pass && top->handler != seh_catcher);
	CHECK(RtlUnwind(r, NULL, rec, 42) == 42);
	longjmp(seh_catch, 1);
}

static void test_seh(void)
{
	API("kernel32.dll", void, RaiseException, DWORD, DWORD, DWORD, const DWORD *);
	struct teb *t = teb_current();
	void *saved = t->seh;
	struct reg a = {saved, seh_resume};
	t->seh = &a;
	RaiseException(0x1234, 0, 0, NULL); // handled: returns
	CHECK(seh_calls[0] == 1 && seh_flags[0] == 0 && t->seh == &a);
	struct reg outer = {saved, seh_catcher}, inner = {&outer, seh_pass};
	seh_outer = &outer;
	t->seh = &inner;
	DWORD args[3] = {0x19930520, 1, 2};
	if (!setjmp(seh_catch)) {
		RaiseException(0xe06d7363, 1, 3, args); // a C++ throw: the outer frame catches
		CHECK(!"RaiseException returned");
	}
	// the inner handler: searched, then unwound (flag 2); the inner frame unlinked
	CHECK(seh_calls[1] == 2 && seh_flags[1] & 2 && seh_calls[2] == 1 && t->seh == &outer);
	t->seh = saved;
}

int main(void)
{
	char tmpl[] = "/tmp/libcod1-unit-XXXXXX";
	if (!mkdtemp(tmpl) || chdir(tmpl))
		return 1;
	snprintf(scratch, sizeof scratch, "%s", tmpl);
	win_path(scratch, wscratch, sizeof wscratch);
	loader_init();

	test_paths();
	test_seh();
	test_files();
	test_memory();
	test_strings_time();
	test_registry();
	test_thunks();
	test_wav();
	test_sockets();
	test_waveout();
	test_ddraw();
	if (getenv("DISPLAY") || getenv("WAYLAND_DISPLAY"))
		test_windows();
	else
		fprintf(stderr, "skipping window tests (no display)\n");

	char cmd[4200];
	snprintf(cmd, sizeof cmd, "rm -rf '%s'", scratch);
	if (system(cmd))
		return 1;
	printf("%d/%d checks passed\n", checks - failures, checks);
	return failures != 0;
}
