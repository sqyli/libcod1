// KERNEL32: CRT startup, memory, files, time, locale (code page 1252 only)
#define _GNU_SOURCE
#include "win.h"
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <malloc.h>
#include <pthread.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/sysinfo.h>
#include <time.h>
#include <unistd.h>

#define ERROR_FILE_NOT_FOUND 2
#define ERROR_PATH_NOT_FOUND 3
#define ERROR_ACCESS_DENIED 5
#define ERROR_NO_MORE_FILES 18
#define ERROR_FILE_EXISTS 80
#define ERROR_ALREADY_EXISTS 183

static void set_error(DWORD e) { teb_current()->last_error = e; }

static DWORD errno_to_win(void)
{
	switch (errno) {
	case ENOENT: return ERROR_FILE_NOT_FOUND;
	case ENOTDIR: return ERROR_PATH_NOT_FOUND;
	case EACCES:
	case EPERM: return ERROR_ACCESS_DENIED;
	case EEXIST: return ERROR_ALREADY_EXISTS;
	default: return 31; // ERROR_GEN_FAILURE
	}
}

// ---- handles

enum { H_FILE = 1, H_FIND };

struct handle {
	int kind;
	int fd;
	DIR *dir;
	char pattern[260];
	char dirpath[4096];
};

static struct handle std_handles[3] = {{.kind = H_FILE, .fd = 0}, {.kind = H_FILE, .fd = 1}, {.kind = H_FILE, .fd = 2}};

static struct handle *H(HANDLE h) { return h && h != INVALID_HANDLE_VALUE ? h : NULL; }

// ---- process / startup

static DWORD WINAPI GetVersion(void) { return 0x0a280105; } // 5.1.2600

typedef struct {
	DWORD size, major, minor, build, platform;
	char csd[128];
} OSVERSIONINFOA;

static BOOL WINAPI GetVersionExA(OSVERSIONINFOA *v)
{
	v->major = 5;
	v->minor = 1;
	v->build = 2600;
	v->platform = 2; // VER_PLATFORM_WIN32_NT
	strcpy(v->csd, "Service Pack 3");
	return TRUE;
}

static LPSTR WINAPI GetCommandLineA(void) { return win_cmdline; }

static void WINAPI GetStartupInfoA(DWORD *si)
{
	memset(si, 0, 68);
	si[0] = 68;
}

static HANDLE WINAPI GetStdHandle(DWORD n)
{
	int i = -(int)n - 10; // STD_INPUT_HANDLE = -10
	return i >= 0 && i < 3 ? &std_handles[i] : INVALID_HANDLE_VALUE;
}

static BOOL WINAPI SetStdHandle(DWORD n, HANDLE h) { (void)n, (void)h; return TRUE; }

static DWORD WINAPI GetFileType(HANDLE h)
{
	struct handle *f = H(h);
	struct stat st;
	if (!f || fstat(f->fd, &st))
		return 0;
	return S_ISREG(st.st_mode) ? 1 : 2; // FILE_TYPE_DISK : FILE_TYPE_CHAR
}

static UINT WINAPI SetHandleCount(UINT n) { return n; }

static char env_a[2];
static WCHAR env_w[2];
static char *WINAPI GetEnvironmentStrings(void) { return env_a; }
static WCHAR *WINAPI GetEnvironmentStringsW(void) { return env_w; }
static BOOL WINAPI FreeEnvironmentStringsA(void *p) { (void)p; return TRUE; }
static BOOL WINAPI FreeEnvironmentStringsW(void *p) { (void)p; return TRUE; }
static BOOL WINAPI SetEnvironmentVariableA(LPCSTR n, LPCSTR v) { (void)n, (void)v; return TRUE; }
static BOOL WINAPI SetEnvironmentVariableW(const WCHAR *n, const WCHAR *v) { (void)n, (void)v; return TRUE; }

static __attribute__((noreturn)) void WINAPI ExitProcess(UINT code)
{
	fflush(NULL);
	_exit(code);
}

static BOOL WINAPI TerminateProcess(HANDLE h, UINT code)
{
	(void)h;
	ExitProcess(code);
}

static void WINAPI FatalAppExitA(UINT a, LPCSTR msg)
{
	(void)a;
	fprintf(stderr, "FatalAppExit: %s\n", msg);
	ExitProcess(1);
}

static void WINAPI DebugBreak(void) { raise(SIGTRAP); }

// ---- structured exceptions (x86 SEH): the registrations chained from fs:[0] (teb->seh), each
// {next, handler}; handler(record, registration, context, dispatcher) is cdecl. MSVC's C++ throw
// (0xe06d7363) and its __CxxFrameHandler: the handler that finds a catch unwinds with RtlUnwind,
// runs the catch and jumps to the continuation itself.

struct seh_reg {
	struct seh_reg *next;
	int (*handler)(void *rec, struct seh_reg *reg, void *ctx, void *dispatch);
};

struct exception_record {
	DWORD code, flags;
	struct exception_record *record;
	void *address;
	DWORD n;
	DWORD info[15];
};

#define SEH_END(r) (!(r) || (uintptr_t)(r) == 0xffffffffu)
enum { EXC_NONCONTINUABLE = 1, EXC_UNWINDING = 2, EXC_EXIT_UNWIND = 4 };

// NT runs each handler under a registration of its own on top of fs:[0] (RtlpExecuteHandlerFor*);
// MSVC's _UnwindNestedFrames reads fs:[0] as that registration, unwinds, then relinks it above the
// catching frame: without it, the catching frame would be linked to itself
static int dispatch_frame_handler(void *rec, struct seh_reg *reg, void *ctx, void *dispatch)
{
	(void)rec, (void)reg, (void)ctx, (void)dispatch;
	return 1; // ExceptionContinueSearch
}

static int call_handler(struct seh_reg *r, struct exception_record *rec, void *ctx, DWORD *dispatch)
{
	struct teb *t = teb_current();
	struct seh_reg frame = {t->seh, (void *)dispatch_frame_handler};
	t->seh = &frame;
	int ret = r->handler(rec, r, ctx, dispatch);
	t->seh = frame.next;
	return ret;
}

static void WINAPI RaiseException(DWORD code, DWORD flags, DWORD n, const DWORD *args)
{
	if (code == 0x406d1388 && n >= 3) { // MSVC "set thread name" for debuggers; no debugger, so a no-op
		trace("thread name: %s\n", (const char *)(uintptr_t)args[1]);
		return;
	}
	struct exception_record rec = {code, flags & EXC_NONCONTINUABLE, NULL, __builtin_return_address(0), n > 15 ? 15 : n, {0}};
	for (DWORD i = 0; i < rec.n; i++)
		rec.info[i] = args[i];
	static BYTE ctx[0x2cc]; // CONTEXT: the frame handlers don't read it
	DWORD dispatch = 0;
	trace("RaiseException %#x\n", code);
	for (struct seh_reg *r = teb_current()->seh; !SEH_END(r); r = r->next)
		if (call_handler(r, &rec, ctx, &dispatch) == 0) { // ExceptionContinueExecution
			if (rec.flags & EXC_NONCONTINUABLE)
				break;
			return;
		}
	fprintf(stderr, "RaiseException %#x: unhandled\n", code);
	abort();
}

// the handlers above target (all of them when NULL) called to unwind, then unlinked; returns value
// (NT jumps to target_ip with it in eax: the CRT passes the address right after its call)
static DWORD WINAPI RtlUnwind(struct seh_reg *target, void *target_ip, struct exception_record *rec, DWORD value)
{
	(void)target_ip;
	struct exception_record local = {0xc0000027, 0, NULL, __builtin_return_address(0), 0, {0}}; // STATUS_UNWIND
	if (!rec)
		rec = &local;
	rec->flags |= EXC_UNWINDING | (target ? 0 : EXC_EXIT_UNWIND);
	static BYTE ctx[0x2cc];
	DWORD dispatch = 0;
	struct teb *t = teb_current();
	for (struct seh_reg *r = t->seh; !SEH_END(r) && r != target; r = t->seh) {
		call_handler(r, rec, ctx, &dispatch);
		t->seh = r->next;
	}
	return value;
}

static void *WINAPI SetUnhandledExceptionFilter(void *f) { (void)f; return NULL; }
static LONG WINAPI UnhandledExceptionFilter(void *e) { (void)e; return 0; }
static BOOL WINAPI SetConsoleCtrlHandler(void *f, BOOL add) { (void)f, (void)add; return TRUE; }
static UINT WINAPI SetErrorMode(UINT m) { (void)m; return 0; }
static DWORD WINAPI SetThreadExecutionState(DWORD s) { (void)s; return 0x80000000; }

static BOOL WINAPI IsBadReadPtr(const void *p, UINT n) { (void)n; return !p; }
static BOOL WINAPI IsBadWritePtr(void *p, UINT n) { (void)n; return !p; }
static BOOL WINAPI IsBadCodePtr(void *p) { return !p; }

static DWORD WINAPI GetLastError(void) { return teb_current()->last_error; }
static void WINAPI SetLastError(DWORD e) { set_error(e); }

static DWORD WINAPI GetCurrentThreadId(void) { return teb_current()->tid; }
static DWORD WINAPI GetCurrentProcessId(void) { return getpid(); }
static HANDLE WINAPI GetCurrentProcess(void) { return (HANDLE)-1; }
static HANDLE WINAPI GetCurrentThread(void) { return (HANDLE)-2; }

static HANDLE WINAPI OpenProcess(DWORD access, BOOL inherit, DWORD pid)
{
	(void)access, (void)inherit, (void)pid;
	set_error(87); // ERROR_INVALID_PARAMETER: no such process
	return NULL;
}

// The game starts the other half of CoD this way (MP menu "Single Player" runs CoDSP.exe and
// vice versa): run our loader on that exe, in its directory. LIBCOD1_SP_EXE / LIBCOD1_MP_EXE (host
// paths) redirect those exes to another install, e.g. MP 1.1 -> SP 1.3.
static BOOL WINAPI CreateProcessA(LPCSTR app, LPSTR cmd, void *pa, void *ta, BOOL inherit, DWORD flags, void *env,
	LPCSTR dir, void *si, DWORD *pi)
{
	(void)pa, (void)ta, (void)inherit, (void)flags, (void)env, (void)dir, (void)si;
	char line[4096], exe[4096];
	snprintf(line, sizeof line, "%s", cmd && *cmd ? cmd : app ? app : "");
	char *p = line, *args;
	if (*p == '"') { // "C:\path with spaces\Game.exe" args
		args = strchr(++p, '"');
		if (args)
			*args++ = 0;
	} else {
		args = strchr(p, ' ');
		if (args)
			*args++ = 0;
	}
	snprintf(exe, sizeof exe, "%s", host_path(app && *app ? app : p));
	const char *base = strrchr(exe, '/') ? strrchr(exe, '/') + 1 : exe;
	const char *redirect = !strncasecmp(base, "codsp", 5) ? getenv("LIBCOD1_SP_EXE")
		: !strncasecmp(base, "codmp", 5) ? getenv("LIBCOD1_MP_EXE") : NULL;
	if (redirect)
		snprintf(exe, sizeof exe, "%s", redirect);
	char *slash = strrchr(exe, '/');
	if (!slash || access(exe, R_OK)) {
		fprintf(stderr, "CreateProcess(%s): %s not found\n", cmd ? cmd : app, exe);
		set_error(2);
		return FALSE;
	}
	*slash = 0; // exe = directory, slash + 1 = file
	char *argv[64] = {"libcod1-loader", slash + 1};
	int argc = 2;
	for (char *t = args ? strtok(args, " ") : NULL; t && argc < 63; t = strtok(NULL, " "))
		argv[argc++] = t;
	// LIBCOD1_CHILD_ARGS: extra args for the started game (tests keep its fs_homepath out of the install)
	static char extra[1024];
	snprintf(extra, sizeof extra, "%s", getenv("LIBCOD1_CHILD_ARGS") ? getenv("LIBCOD1_CHILD_ARGS") : "");
	for (char *t = strtok(extra, " "); t && argc < 63; t = strtok(NULL, " "))
		argv[argc++] = t;
	argv[argc] = NULL;

	pid_t pid = fork();
	if (pid < 0) {
		set_error(8);
		return FALSE;
	}
	if (pid == 0) { // only async-signal-safe calls until exec
		setsid();
		if (chdir(exe) == 0)
			execv("/proc/self/exe", argv);
		_exit(127);
	}
	fprintf(stderr, "CreateProcess: %s in %s, pid %d\n", slash + 1, exe, (int)pid);
	if (pi) { // PROCESS_INFORMATION: process, thread, pid, tid
		pi[0] = pi[1] = 0;
		pi[2] = pi[3] = pid;
	}
	return TRUE;
}

// ---- modules

static HMODULE WINAPI LoadLibraryA(LPCSTR name)
{
	const char *base = name;
	for (const char *p = name; *p; p++)
		if (*p == '\\' || *p == '/')
			base = p + 1;
	char lower[64];
	snprintf(lower, sizeof lower, "%s", base);
	for (char *p = lower; *p; p++)
		*p = tolower((unsigned char)*p);
	if (!strchr(lower, '.'))
		strcat(lower, ".dll");

	const struct module_def *def = builtin_find(lower);
	if (def) {
		trace("LoadLibrary(%s) -> builtin\n", name);
		return (HMODULE)def;
	}
	// Miles providers that need DirectSound/COM: refused, so Miles mixes in software (msssoft)
	static const char *const refused[] = {"mssa3d.m3d", "mssds3d.m3d", "mssdx7.m3d", "msseax.m3d", "mssrsx.m3d", "dsound.dll", NULL};
	for (const char *const *r = refused; *r; r++)
		if (!strcmp(lower, *r)) {
			trace("LoadLibrary(%s) refused\n", name);
			set_error(126);
			return NULL;
		}
	HMODULE m = pe_load(host_path(name)); // runs DllMain
	trace("LoadLibrary(%s) -> %p\n", name, m);
	if (!m) {
		set_error(126); // ERROR_MOD_NOT_FOUND
		return NULL;
	}
	return m;
}

static BOOL WINAPI FreeLibrary(HMODULE m)
{
	trace("FreeLibrary(%p)\n", m);
	if (pe_is_image(m) && m != exe_base) {
		BOOL(WINAPI * dllmain)(HMODULE, DWORD, void *) = pe_entry(m);
		if (dllmain)
			dllmain(m, 0, NULL);
		pe_unload(m);
	}
	return TRUE;
}

static void *WINAPI GetProcAddress(HMODULE m, LPCSTR name)
{
	void *fn = NULL;
	if (pe_is_image(m))
		fn = export_hook(pe_name(m), name, pe_export(m, name));
	else if (m) {
		const struct module_def *def = (const struct module_def *)m;
		fn = module_lookup(def->name, name);
	}
	if ((uintptr_t)name >= 0x10000)
		trace("GetProcAddress(%s) -> %p\n", name, fn);
	if (!fn)
		set_error(127);
	return fn;
}

static HMODULE WINAPI GetModuleHandleA(LPCSTR name)
{
	if (!name)
		return exe_base;
	return LoadLibraryA(name); // ponytail: no refcounting, every module stays loaded
}

static DWORD WINAPI GetModuleFileNameA(HMODULE m, LPSTR buf, DWORD size)
{
	const char *file = pe_name(m && pe_is_image(m) ? m : exe_base);
	char host[4096];
	snprintf(host, sizeof host, "%s/%s", game_dir(), file);
	win_path(host, buf, size);
	return strlen(buf);
}

// ---- memory

static HANDLE WINAPI HeapCreate(DWORD f, size_t a, size_t b) { (void)f, (void)a, (void)b; return (HANDLE)1; }
static BOOL WINAPI HeapDestroy(HANDLE h) { (void)h; return TRUE; }

static void *WINAPI HeapAlloc(HANDLE h, DWORD flags, size_t n)
{
	(void)h;
	return flags & 8 ? calloc(1, n ? n : 1) : malloc(n ? n : 1);
}

static BOOL WINAPI HeapFree(HANDLE h, DWORD flags, void *p)
{
	(void)h, (void)flags;
	free(p);
	return TRUE;
}

static size_t WINAPI HeapSize(HANDLE h, DWORD flags, const void *p)
{
	(void)h, (void)flags;
	return malloc_usable_size((void *)p);
}

static void *WINAPI HeapReAlloc(HANDLE h, DWORD flags, void *p, size_t n)
{
	(void)h;
	if (flags & 0x10) // HEAP_REALLOC_IN_PLACE_ONLY
		return malloc_usable_size(p) >= n ? p : NULL;
	size_t old = malloc_usable_size(p);
	void *q = realloc(p, n);
	if (q && flags & 8 && n > old)
		memset((char *)q + old, 0, n - old);
	return q;
}

// reservations, so MEM_RELEASE knows the size
struct region {
	struct region *next;
	void *addr;
	size_t size;
};
static struct region *regions;
static pthread_mutex_t regions_lock = PTHREAD_MUTEX_INITIALIZER;

static void *WINAPI VirtualAlloc(void *addr, size_t size, DWORD type, DWORD prot)
{
	(void)prot;
	if (addr && !(type & 0x2000)) // commit inside an existing reservation
		return addr;
	void *p = mmap(addr, size, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS | (addr ? MAP_FIXED_NOREPLACE : 0), -1, 0);
	if (p == MAP_FAILED)
		return NULL;
	struct region *r = malloc(sizeof *r);
	*r = (struct region){NULL, p, size};
	pthread_mutex_lock(&regions_lock);
	r->next = regions;
	regions = r;
	pthread_mutex_unlock(&regions_lock);
	return p;
}

static BOOL WINAPI VirtualFree(void *addr, size_t size, DWORD type)
{
	if (type & 0x4000) { // MEM_DECOMMIT: pages read back as zero
		madvise(addr, size, MADV_DONTNEED);
		return TRUE;
	}
	pthread_mutex_lock(&regions_lock);
	for (struct region **p = &regions; *p; p = &(*p)->next)
		if ((*p)->addr == addr) {
			struct region *r = *p;
			*p = r->next;
			munmap(r->addr, r->size);
			free(r);
			break;
		}
	pthread_mutex_unlock(&regions_lock);
	return TRUE;
}

static BOOL WINAPI VirtualProtect(void *addr, size_t size, DWORD prot, DWORD *old)
{
	(void)addr, (void)size, (void)prot;
	if (old)
		*old = 0x40; // PAGE_EXECUTE_READWRITE: everything is mapped RWX
	return TRUE;
}

typedef struct {
	void *base, *alloc_base;
	DWORD alloc_protect;
	size_t size;
	DWORD state, protect, type;
} MEMORY_BASIC_INFORMATION;

static size_t WINAPI VirtualQuery(const void *addr, MEMORY_BASIC_INFORMATION *mbi, size_t len)
{
	(void)len;
	uintptr_t page = (uintptr_t)addr & ~0xfffu;
	*mbi = (MEMORY_BASIC_INFORMATION){(void *)page, (void *)page, 0x40, 0x1000, 0x1000, 0x40, 0x20000};
	return sizeof *mbi;
}

static void WINAPI GetSystemInfo(DWORD *si)
{
	memset(si, 0, 36);
	si[1] = 4096;		 // page size
	si[2] = 0x10000;	 // min app address
	si[3] = 0x7ffeffff;	 // max app address
	si[4] = 1;
	si[5] = get_nprocs();
	si[6] = 586;		 // PROCESSOR_INTEL_PENTIUM
	si[7] = 0x10000;	 // allocation granularity
}

static void WINAPI GlobalMemoryStatus(DWORD *ms)
{
	ms[0] = 32;
	ms[1] = 50;
	ms[2] = ms[3] = 1u << 30; // ponytail: fixed 1 GB, old code overflows on real sizes
	ms[4] = ms[5] = 1u << 30;
	ms[6] = ms[7] = 1u << 30;
}

// ---- critical sections and TLS

static void WINAPI InitializeCriticalSection(void **cs)
{
	pthread_mutexattr_t a;
	pthread_mutexattr_init(&a);
	pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
	pthread_mutex_t *m = malloc(sizeof *m);
	pthread_mutex_init(m, &a);
	memset(cs, 0, 24);
	cs[0] = m;
}

static void WINAPI EnterCriticalSection(void **cs) { pthread_mutex_lock(cs[0]); }
static void WINAPI LeaveCriticalSection(void **cs) { pthread_mutex_unlock(cs[0]); }
static void WINAPI DeleteCriticalSection(void **cs)
{
	pthread_mutex_destroy(cs[0]);
	free(cs[0]);
}

static DWORD tls_next;
static DWORD WINAPI TlsAlloc(void) { return tls_next < 64 ? tls_next++ : 0xffffffff; }
static BOOL WINAPI TlsFree(DWORD i) { (void)i; return TRUE; }
static void *WINAPI TlsGetValue(DWORD i)
{
	set_error(0);
	return teb_current()->tls[i];
}
static BOOL WINAPI TlsSetValue(DWORD i, void *v)
{
	teb_current()->tls[i] = v;
	return TRUE;
}

// ---- files

static HANDLE WINAPI CreateFileA(LPCSTR name, DWORD access, DWORD share, void *sa, DWORD disp, DWORD flags, HANDLE tmpl)
{
	(void)share, (void)sa, (void)flags, (void)tmpl;
	const char *path = host_path(name);
	int o = (access & 0x40000000) ? ((access & 0x80000000) ? O_RDWR : O_WRONLY) : O_RDONLY;
	switch (disp) {
	case 1: o |= O_CREAT | O_EXCL; break;	 // CREATE_NEW
	case 2: o |= O_CREAT | O_TRUNC; break; // CREATE_ALWAYS
	case 4: o |= O_CREAT; break;		 // OPEN_ALWAYS
	case 5: o |= O_TRUNC; break;		 // TRUNCATE_EXISTING
	}
	int fd = open(path, o | O_CLOEXEC, 0644);
	trace("CreateFile(%s) -> %s fd %d\n", name, path, fd);
	if (fd < 0) {
		set_error(errno == EEXIST ? ERROR_FILE_EXISTS : errno_to_win());
		return INVALID_HANDLE_VALUE;
	}
	struct stat st;
	if (!fstat(fd, &st) && S_ISDIR(st.st_mode)) {
		close(fd);
		set_error(ERROR_ACCESS_DENIED);
		return INVALID_HANDLE_VALUE;
	}
	struct handle *h = calloc(1, sizeof *h);
	h->kind = H_FILE;
	h->fd = fd;
	set_error(0);
	return h;
}

static BOOL WINAPI ReadFile(HANDLE hh, void *buf, DWORD n, DWORD *done, void *ovl)
{
	(void)ovl;
	struct handle *h = H(hh);
	ssize_t r = h ? read(h->fd, buf, n) : -1;
	if (done)
		*done = r > 0 ? r : 0;
	if (r < 0)
		set_error(errno_to_win());
	return r >= 0;
}

static BOOL WINAPI WriteFile(HANDLE hh, const void *buf, DWORD n, DWORD *done, void *ovl)
{
	(void)ovl;
	struct handle *h = H(hh);
	ssize_t r = h ? write(h->fd, buf, n) : -1;
	if (done)
		*done = r > 0 ? r : 0;
	if (r < 0)
		set_error(errno_to_win());
	return r >= 0;
}

static DWORD WINAPI SetFilePointer(HANDLE hh, LONG lo, LONG *hi, DWORD method)
{
	struct handle *h = H(hh);
	off_t off = hi ? (off_t)((uint64_t)*hi << 32 | (uint32_t)lo) : (off_t)lo;
	off_t r = h ? lseek(h->fd, off, method) : -1; // FILE_BEGIN/CURRENT/END == SEEK_SET/CUR/END
	if (r < 0) {
		set_error(131); // ERROR_NEGATIVE_SEEK
		return 0xffffffff;
	}
	if (hi)
		*hi = r >> 32;
	set_error(0);
	return (DWORD)r;
}

static BOOL WINAPI SetEndOfFile(HANDLE hh)
{
	struct handle *h = H(hh);
	return h && !ftruncate(h->fd, lseek(h->fd, 0, SEEK_CUR));
}

static BOOL WINAPI FlushFileBuffers(HANDLE hh)
{
	(void)hh;
	return TRUE;
}

BOOL sync_close(HANDLE h);

static BOOL WINAPI CloseHandle(HANDLE hh)
{
	if (sync_close(hh))
		return TRUE;
	struct handle *h = H(hh);
	if (!h || (h >= std_handles && h < std_handles + 3))
		return TRUE;
	if (h->kind == H_FILE)
		close(h->fd);
	free(h);
	return TRUE;
}

static BOOL WINAPI DeleteFileA(LPCSTR name)
{
	if (unlink(host_path(name))) {
		set_error(errno_to_win());
		return FALSE;
	}
	return TRUE;
}

static BOOL WINAPI MoveFileA(LPCSTR from, LPCSTR to)
{
	char src[4096];
	snprintf(src, sizeof src, "%s", host_path(from));
	if (rename(src, host_path(to))) {
		set_error(errno_to_win());
		return FALSE;
	}
	return TRUE;
}

static BOOL WINAPI CopyFileA(LPCSTR from, LPCSTR to, BOOL fail_if_exists)
{
	char src[4096];
	snprintf(src, sizeof src, "%s", host_path(from));
	int in = open(src, O_RDONLY);
	if (in < 0) {
		set_error(errno_to_win());
		return FALSE;
	}
	int out = open(host_path(to), O_WRONLY | O_CREAT | O_TRUNC | (fail_if_exists ? O_EXCL : 0), 0644);
	if (out < 0) {
		close(in);
		set_error(errno_to_win());
		return FALSE;
	}
	char buf[65536];
	for (ssize_t r; (r = read(in, buf, sizeof buf)) > 0;)
		if (write(out, buf, r) != r)
			break;
	close(in);
	close(out);
	return TRUE;
}

static BOOL WINAPI CreateDirectoryA(LPCSTR name, void *sa)
{
	(void)sa;
	if (mkdir(host_path(name), 0755)) {
		set_error(errno_to_win());
		return FALSE;
	}
	return TRUE;
}

static DWORD stat_attrs(const struct stat *st) { return S_ISDIR(st->st_mode) ? 0x10 : 0x80; }

static DWORD WINAPI GetFileAttributesA(LPCSTR name)
{
	struct stat st;
	if (stat(host_path(name), &st)) {
		set_error(errno_to_win());
		return 0xffffffff;
	}
	return stat_attrs(&st);
}

static BOOL WINAPI SetFileAttributesA(LPCSTR name, DWORD a) { (void)name, (void)a; return TRUE; }

static void unix_to_filetime(time_t t, DWORD *ft)
{
	uint64_t v = ((uint64_t)t + 11644473600ull) * 10000000ull;
	ft[0] = (DWORD)v;
	ft[1] = v >> 32;
}

typedef struct {
	DWORD attrs;
	DWORD created[2], accessed[2], written[2];
	DWORD size_hi, size_lo;
	DWORD reserved[2];
	char name[260];
	char alt[14];
} WIN32_FIND_DATAA;

static BOOL find_next(struct handle *h, WIN32_FIND_DATAA *fd)
{
	for (struct dirent *e; (e = readdir(h->dir));) {
		if (fnmatch(h->pattern, e->d_name, FNM_CASEFOLD))
			continue;
		char full[4400];
		snprintf(full, sizeof full, "%s/%s", h->dirpath, e->d_name);
		struct stat st;
		if (stat(full, &st))
			continue;
		memset(fd, 0, sizeof *fd);
		fd->attrs = stat_attrs(&st);
		unix_to_filetime(st.st_mtime, fd->written);
		memcpy(fd->created, fd->written, 8);
		memcpy(fd->accessed, fd->written, 8);
		fd->size_lo = st.st_size;
		snprintf(fd->name, sizeof fd->name, "%s", e->d_name);
		return TRUE;
	}
	set_error(ERROR_NO_MORE_FILES);
	return FALSE;
}

static HANDLE WINAPI FindFirstFileA(LPCSTR spec, WIN32_FIND_DATAA *fd)
{
	char dir[4096];
	const char *sep = strrchr(spec, '\\');
	const char *sep2 = strrchr(spec, '/');
	if (sep2 > sep)
		sep = sep2;
	struct handle *h = calloc(1, sizeof *h);
	h->kind = H_FIND;
	if (sep) {
		snprintf(dir, sizeof dir, "%.*s", (int)(sep - spec), spec);
		snprintf(h->dirpath, sizeof h->dirpath, "%s", host_path(dir));
		snprintf(h->pattern, sizeof h->pattern, "%s", sep + 1);
	} else {
		strcpy(h->dirpath, ".");
		snprintf(h->pattern, sizeof h->pattern, "%s", spec);
	}
	if (!strcmp(h->pattern, "*.*")) // DOS: "*.*" also matches names without a dot
		strcpy(h->pattern, "*");
	h->dir = opendir(h->dirpath);
	trace("FindFirstFile(%s) -> %s / %s\n", spec, h->dirpath, h->pattern);
	if (!h->dir || !find_next(h, fd)) {
		if (h->dir)
			closedir(h->dir);
		free(h);
		set_error(ERROR_FILE_NOT_FOUND);
		return INVALID_HANDLE_VALUE;
	}
	return h;
}

static BOOL WINAPI FindNextFileA(HANDLE hh, WIN32_FIND_DATAA *fd) { return find_next(H(hh), fd); }

static BOOL WINAPI FindClose(HANDLE hh)
{
	struct handle *h = H(hh);
	if (h) {
		closedir(h->dir);
		free(h);
	}
	return TRUE;
}

static DWORD WINAPI GetCurrentDirectoryA(DWORD size, LPSTR buf)
{
	char host[4096];
	if (!getcwd(host, sizeof host))
		return 0;
	char win[4096];
	win_path(host, win, sizeof win);
	if (strlen(win) + 1 > size)
		return strlen(win) + 1;
	strcpy(buf, win);
	return strlen(buf);
}

static BOOL WINAPI SetCurrentDirectoryA(LPCSTR dir) { return !chdir(host_path(dir)); }

static DWORD WINAPI GetFullPathNameA(LPCSTR name, DWORD size, LPSTR buf, LPSTR *filepart)
{
	char full[4096];
	if (name[0] && name[1] == ':')
		snprintf(full, sizeof full, "%s", name);
	else {
		GetCurrentDirectoryA(sizeof full, full);
		if (name[0] == '\\' || name[0] == '/')
			snprintf(full + 2, sizeof full - 2, "%s", name);
		else
			snprintf(full + strlen(full), sizeof full - strlen(full), "\\%s", name);
	}
	for (char *p = full; *p; p++)
		if (*p == '/')
			*p = '\\';
	if (strlen(full) + 1 > size)
		return strlen(full) + 1;
	strcpy(buf, full);
	if (filepart) {
		char *s = strrchr(buf, '\\');
		*filepart = s ? s + 1 : buf;
	}
	return strlen(buf);
}

static DWORD WINAPI GetTempPathA(DWORD size, LPSTR buf)
{
	snprintf(buf, size, "C:\\tmp\\");
	return strlen(buf);
}

static UINT WINAPI GetTempFileNameA(LPCSTR dir, LPCSTR prefix, UINT unique, LPSTR out)
{
	static UINT counter;
	sprintf(out, "%s\\%.3s%04X.tmp", dir, prefix, unique ? unique : ++counter + (getpid() & 0xfff));
	return 1;
}

static UINT WINAPI GetSystemDirectoryA(LPSTR buf, UINT size)
{
	snprintf(buf, size, "C:\\windows\\system32");
	return strlen(buf);
}

static UINT WINAPI GetDriveTypeA(LPCSTR root) { (void)root; return 3; } // DRIVE_FIXED

// ---- time

static uint64_t now_ns(clockid_t c)
{
	struct timespec ts;
	clock_gettime(c, &ts);
	return ts.tv_sec * 1000000000ull + ts.tv_nsec;
}

static DWORD WINAPI GetTickCount(void) { return now_ns(CLOCK_MONOTONIC) / 1000000; }

static BOOL WINAPI QueryPerformanceFrequency(int64_t *f)
{
	*f = 10000000;
	return TRUE;
}

static BOOL WINAPI QueryPerformanceCounter(int64_t *c)
{
	*c = now_ns(CLOCK_MONOTONIC) / 100;
	return TRUE;
}

static void WINAPI Sleep(DWORD ms) { usleep(ms * 1000); }

static void WINAPI GetSystemTimeAsFileTime(DWORD *ft)
{
	uint64_t v = now_ns(CLOCK_REALTIME) / 100 + 116444736000000000ull;
	ft[0] = (DWORD)v;
	ft[1] = v >> 32;
}

static DWORD WINAPI GetTimeZoneInformation(void *tz)
{
	// TIME_ZONE_ID_UNKNOWN with the host's current UTC offset (DST included) as the bias, no
	// daylight dates: the CRT's localtime then gives the host's local time (now)
	time_t t = time(NULL);
	struct tm tm;
	localtime_r(&t, &tm);
	memset(tz, 0, 172);
	*(LONG *)tz = (LONG)(-tm.tm_gmtoff / 60);
	return 0;
}

static BOOL WINAPI FileTimeToLocalFileTime(const DWORD *in, DWORD *out)
{
	out[0] = in[0];
	out[1] = in[1];
	return TRUE;
}

static BOOL WINAPI FileTimeToSystemTime(const DWORD *ft, WORD *st)
{
	uint64_t v = ((uint64_t)ft[1] << 32) | ft[0];
	time_t t = v / 10000000ull - 11644473600ull;
	struct tm tm;
	gmtime_r(&t, &tm);
	st[0] = tm.tm_year + 1900;
	st[1] = tm.tm_mon + 1;
	st[2] = tm.tm_wday;
	st[3] = tm.tm_mday;
	st[4] = tm.tm_hour;
	st[5] = tm.tm_min;
	st[6] = tm.tm_sec;
	st[7] = (v / 10000) % 1000;
	return TRUE;
}

static int WINAPI GetDateFormatA(DWORD lcid, DWORD flags, const WORD *st, LPCSTR fmt, LPSTR buf, int size)
{
	(void)lcid, (void)flags, (void)fmt;
	char tmp[32];
	time_t t = time(NULL);
	struct tm tm;
	localtime_r(&t, &tm);
	if (st)
		snprintf(tmp, sizeof tmp, "%02d/%02d/%02d", st[1], st[3], st[0] % 100);
	else
		strftime(tmp, sizeof tmp, "%m/%d/%y", &tm);
	if (!size)
		return strlen(tmp) + 1;
	snprintf(buf, size, "%s", tmp);
	return strlen(buf) + 1;
}

static int WINAPI GetTimeFormatA(DWORD lcid, DWORD flags, const WORD *st, LPCSTR fmt, LPSTR buf, int size)
{
	(void)lcid, (void)flags, (void)fmt;
	char tmp[32];
	time_t t = time(NULL);
	struct tm tm;
	localtime_r(&t, &tm);
	if (st)
		snprintf(tmp, sizeof tmp, "%02d:%02d:%02d", st[4], st[5], st[6]);
	else
		strftime(tmp, sizeof tmp, "%H:%M:%S", &tm);
	if (!size)
		return strlen(tmp) + 1;
	snprintf(buf, size, "%s", tmp);
	return strlen(buf) + 1;
}

// ---- locale: everything is code page 1252, chars map 1:1 to UTF-16 below 256

static UINT WINAPI GetACP(void) { return 1252; }
static UINT WINAPI GetOEMCP(void) { return 437; }
static BOOL WINAPI IsValidCodePage(UINT cp) { (void)cp; return TRUE; }
static BOOL WINAPI IsValidLocale(DWORD l, DWORD f) { (void)l, (void)f; return TRUE; }
static DWORD WINAPI GetUserDefaultLCID(void) { return 0x409; }
static BOOL WINAPI EnumSystemLocalesA(void *f, DWORD fl) { (void)f, (void)fl; return TRUE; }

static BOOL WINAPI GetCPInfo(UINT cp, BYTE *info)
{
	(void)cp;
	memset(info, 0, 20);
	info[0] = 1;   // MaxCharSize
	info[4] = '?'; // DefaultChar
	return TRUE;
}

static int WINAPI GetLocaleInfoA(DWORD lcid, DWORD type, LPSTR buf, int size)
{
	(void)lcid;
	const char *v = "";
	switch (type & 0xffff) {
	case 0x0b: v = "437"; break;  // LOCALE_IDEFAULTCODEPAGE
	case 0x1004: v = "1252"; break; // LOCALE_IDEFAULTANSICODEPAGE
	case 0x0e: v = "."; break;	  // LOCALE_SDECIMAL
	case 0x0f: v = ","; break;	  // LOCALE_STHOUSAND
	case 0x10: v = "3;0"; break;	  // LOCALE_SGROUPING
	case 0x03: v = "ENU"; break;	  // LOCALE_SABBREVLANGNAME
	case 0x07: v = "USA"; break;	  // LOCALE_SABBREVCTRYNAME
	}
	if (!size)
		return strlen(v) + 1;
	snprintf(buf, size, "%s", v);
	return strlen(buf) + 1;
}

static int WINAPI GetLocaleInfoW(DWORD lcid, DWORD type, WCHAR *buf, int size)
{
	char tmp[32];
	int n = GetLocaleInfoA(lcid, type, tmp, sizeof tmp);
	if (!size)
		return n;
	for (int i = 0; i < n && i < size; i++)
		buf[i] = (BYTE)tmp[i];
	return n;
}

static int WINAPI MultiByteToWideChar(UINT cp, DWORD flags, LPCSTR src, int n, WCHAR *dst, int size)
{
	(void)cp, (void)flags;
	if (n < 0)
		n = strlen(src) + 1;
	if (!size)
		return n;
	int i;
	for (i = 0; i < n && i < size; i++)
		dst[i] = (BYTE)src[i];
	return i;
}

static int WINAPI WideCharToMultiByte(UINT cp, DWORD flags, const WCHAR *src, int n, LPSTR dst, int size, LPCSTR def, BOOL *used)
{
	(void)cp, (void)flags, (void)def;
	if (n < 0) {
		n = 0;
		while (src[n++])
			;
	}
	if (used)
		*used = FALSE;
	if (!size)
		return n;
	int i;
	for (i = 0; i < n && i < size; i++)
		dst[i] = src[i] < 256 ? (char)src[i] : '?';
	return i;
}

static WORD ctype1(unsigned c)
{
	if (c > 255)
		return 0x100;
	WORD t = 0;
	if (isupper(c)) t |= 0x001;
	if (islower(c)) t |= 0x002;
	if (isdigit(c)) t |= 0x004;
	if (isspace(c)) t |= 0x008;
	if (ispunct(c)) t |= 0x010;
	if (iscntrl(c)) t |= 0x020;
	if (c == ' ' || c == '\t') t |= 0x040;
	if (isxdigit(c)) t |= 0x080;
	if (isalpha(c)) t |= 0x100;
	return t;
}

static BOOL WINAPI GetStringTypeA(DWORD lcid, DWORD type, LPCSTR s, int n, WORD *out)
{
	(void)lcid, (void)type;
	if (n < 0)
		n = strlen(s) + 1;
	for (int i = 0; i < n; i++)
		out[i] = ctype1((BYTE)s[i]);
	return TRUE;
}

static BOOL WINAPI GetStringTypeW(DWORD type, const WCHAR *s, int n, WORD *out)
{
	(void)type;
	if (n < 0)
		for (n = 0; s[n++];)
			;
	for (int i = 0; i < n; i++)
		out[i] = ctype1(s[i]);
	return TRUE;
}

static int WINAPI LCMapStringA(DWORD lcid, DWORD flags, LPCSTR s, int n, LPSTR out, int size)
{
	(void)lcid;
	if (n < 0)
		n = strlen(s) + 1;
	if (!size)
		return n;
	for (int i = 0; i < n && i < size; i++)
		out[i] = flags & 0x100 ? tolower((BYTE)s[i]) : flags & 0x200 ? toupper((BYTE)s[i]) : s[i];
	return n < size ? n : size;
}

static int WINAPI LCMapStringW(DWORD lcid, DWORD flags, const WCHAR *s, int n, WCHAR *out, int size)
{
	(void)lcid;
	if (n < 0)
		for (n = 0; s[n++];)
			;
	if (!size)
		return n;
	for (int i = 0; i < n && i < size; i++)
		out[i] = s[i] > 255 ? s[i] : flags & 0x100 ? tolower(s[i]) : flags & 0x200 ? toupper(s[i]) : s[i];
	return n < size ? n : size;
}

static int WINAPI CompareStringA(DWORD lcid, DWORD flags, LPCSTR a, int na, LPCSTR b, int nb)
{
	(void)lcid;
	if (na < 0)
		na = strlen(a);
	if (nb < 0)
		nb = strlen(b);
	int n = na < nb ? na : nb;
	int r = flags & 1 ? strncasecmp(a, b, n) : strncmp(a, b, n);
	if (!r)
		r = na - nb;
	return r < 0 ? 1 : r > 0 ? 3 : 2;
}

static int WINAPI CompareStringW(DWORD lcid, DWORD flags, const WCHAR *a, int na, const WCHAR *b, int nb)
{
	(void)lcid, (void)flags;
	if (na < 0)
		for (na = 0; a[na]; na++)
			;
	if (nb < 0)
		for (nb = 0; b[nb]; nb++)
			;
	for (int i = 0; i < na && i < nb; i++)
		if (a[i] != b[i])
			return a[i] < b[i] ? 1 : 3;
	return na < nb ? 1 : na > nb ? 3 : 2;
}

// ---- atomics

static LONG WINAPI InterlockedIncrement(volatile LONG *p) { return __atomic_add_fetch(p, 1, __ATOMIC_SEQ_CST); }
static LONG WINAPI InterlockedDecrement(volatile LONG *p) { return __atomic_sub_fetch(p, 1, __ATOMIC_SEQ_CST); }
static LONG WINAPI InterlockedExchange(volatile LONG *p, LONG v) { return __atomic_exchange_n(p, v, __ATOMIC_SEQ_CST); }
static LONG WINAPI InterlockedCompareExchange(volatile LONG *p, LONG v, LONG cmp)
{
	__atomic_compare_exchange_n(p, &cmp, v, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
	return cmp;
}

// ---- global memory: fixed blocks, a handle is its pointer (clipboard text included)

static HANDLE WINAPI GlobalAlloc(UINT flags, size_t n) { return flags & 0x40 ? calloc(1, n ? n : 1) : malloc(n ? n : 1); }
static HANDLE WINAPI GlobalFree(HANDLE h)
{
	free(h);
	return NULL;
}
static size_t WINAPI GlobalSize(HANDLE h) { return h ? malloc_usable_size(h) : 0; }
static void *WINAPI GlobalLock(HANDLE h) { return h; }
static BOOL WINAPI GlobalUnlock(HANDLE h) { (void)h; return TRUE; }

// ---- misc

static void WINAPI OutputDebugStringA(LPCSTR s) { trace("debug: %s", s); }
static LPSTR WINAPI lstrcatA(LPSTR a, LPCSTR b) { return strcat(a, b); }

static UINT WINAPI GetWindowsDirectoryA(LPSTR buf, UINT size)
{
	snprintf(buf, size, "C:\\windows");
	return strlen(buf);
}

static DWORD WINAPI GetProfileStringA(LPCSTR app, LPCSTR key, LPCSTR def, LPSTR buf, DWORD size)
{
	(void)app, (void)key;
	snprintf(buf, size, "%s", def ? def : "");
	return strlen(buf);
}

static int WINAPI MulDiv(int a, int b, int c) { return c ? (int)(((int64_t)a * b) / c) : -1; }

static DWORD WINAPI FormatMessageA(DWORD flags, const void *src, DWORD id, DWORD lang, LPSTR buf, DWORD size, void *args)
{
	(void)src, (void)lang, (void)args;
	char tmp[64];
	snprintf(tmp, sizeof tmp, "Win32 error %u", id);
	if (flags & 0x100) { // FORMAT_MESSAGE_ALLOCATE_BUFFER
		*(char **)buf = strdup(tmp);
		return strlen(tmp);
	}
	snprintf(buf, size, "%s", tmp);
	return strlen(buf);
}

const struct export kernel32_exports[] = {
	EXPORT(GetVersion), EXPORT(GetVersionExA), EXPORT(GetCommandLineA), EXPORT(GetStartupInfoA),
	EXPORT(GetStdHandle), EXPORT(SetStdHandle), EXPORT(GetFileType), EXPORT(SetHandleCount),
	EXPORT(GetEnvironmentStrings), EXPORT(GetEnvironmentStringsW), EXPORT(FreeEnvironmentStringsA),
	EXPORT(FreeEnvironmentStringsW), EXPORT(SetEnvironmentVariableA), EXPORT(SetEnvironmentVariableW),
	EXPORT(ExitProcess), EXPORT(TerminateProcess), EXPORT(FatalAppExitA), EXPORT(DebugBreak),
	EXPORT(RaiseException), EXPORT(RtlUnwind), EXPORT(SetUnhandledExceptionFilter), EXPORT(UnhandledExceptionFilter),
	EXPORT(SetConsoleCtrlHandler), EXPORT(SetErrorMode), EXPORT(SetThreadExecutionState),
	EXPORT(IsBadReadPtr), EXPORT(IsBadWritePtr), EXPORT(IsBadCodePtr), EXPORT(GetLastError),
	EXPORT(SetLastError), EXPORT(GetCurrentThreadId), EXPORT(GetCurrentProcessId),
	EXPORT(GetCurrentProcess), EXPORT(GetCurrentThread), EXPORT(OpenProcess), EXPORT(CreateProcessA), EXPORT(LoadLibraryA), EXPORT(FreeLibrary),
	EXPORT(GetProcAddress), EXPORT(GetModuleHandleA), EXPORT(GetModuleFileNameA), EXPORT(HeapCreate),
	EXPORT(HeapDestroy), EXPORT(HeapAlloc), EXPORT(HeapFree), EXPORT(HeapSize), EXPORT(HeapReAlloc),
	EXPORT(VirtualAlloc), EXPORT(VirtualFree), EXPORT(VirtualProtect), EXPORT(VirtualQuery),
	EXPORT(GetSystemInfo), EXPORT(GlobalMemoryStatus), EXPORT(InitializeCriticalSection),
	EXPORT(EnterCriticalSection), EXPORT(LeaveCriticalSection), EXPORT(DeleteCriticalSection),
	EXPORT(TlsAlloc), EXPORT(TlsFree), EXPORT(TlsGetValue), EXPORT(TlsSetValue), EXPORT(CreateFileA),
	EXPORT(ReadFile), EXPORT(WriteFile), EXPORT(SetFilePointer), EXPORT(SetEndOfFile),
	EXPORT(FlushFileBuffers), EXPORT(CloseHandle), EXPORT(DeleteFileA), EXPORT(MoveFileA),
	EXPORT(CopyFileA), EXPORT(CreateDirectoryA), EXPORT(GetFileAttributesA), EXPORT(SetFileAttributesA),
	EXPORT(FindFirstFileA), EXPORT(FindNextFileA), EXPORT(FindClose), EXPORT(GetCurrentDirectoryA),
	EXPORT(SetCurrentDirectoryA), EXPORT(GetFullPathNameA), EXPORT(GetTempPathA),
	EXPORT(GetTempFileNameA), EXPORT(GetSystemDirectoryA), EXPORT(GetDriveTypeA), EXPORT(GetTickCount),
	EXPORT(QueryPerformanceFrequency), EXPORT(QueryPerformanceCounter), EXPORT(Sleep),
	EXPORT(GetSystemTimeAsFileTime), EXPORT(GetTimeZoneInformation), EXPORT(FileTimeToLocalFileTime),
	EXPORT(FileTimeToSystemTime), EXPORT(GetDateFormatA), EXPORT(GetTimeFormatA), EXPORT(GetACP),
	EXPORT(GetOEMCP), EXPORT(IsValidCodePage), EXPORT(IsValidLocale), EXPORT(GetUserDefaultLCID),
	EXPORT(EnumSystemLocalesA), EXPORT(GetCPInfo), EXPORT(GetLocaleInfoA), EXPORT(GetLocaleInfoW),
	EXPORT(MultiByteToWideChar), EXPORT(WideCharToMultiByte), EXPORT(GetStringTypeA),
	EXPORT(GetStringTypeW), EXPORT(LCMapStringA), EXPORT(LCMapStringW), EXPORT(CompareStringA),
	EXPORT(CompareStringW), EXPORT(MulDiv), EXPORT(FormatMessageA), EXPORT(OutputDebugStringA), EXPORT(lstrcatA),
	EXPORT(GetWindowsDirectoryA), EXPORT(GetProfileStringA), EXPORT(GlobalAlloc), EXPORT(GlobalFree), EXPORT(GlobalSize), EXPORT(GlobalLock), EXPORT(GlobalUnlock), EXPORT(InterlockedIncrement), EXPORT(InterlockedDecrement),
	EXPORT(InterlockedExchange), EXPORT(InterlockedCompareExchange), {0}};
