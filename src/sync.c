// KERNEL32 threads and waitable objects. One global lock + condition variable guards
// every object; any state change broadcasts, waiters re-check. Simple and correct.
#define _GNU_SOURCE
#include "win.h"
#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define WAIT_OBJECT_0 0
#define WAIT_TIMEOUT 0x102
#define WAIT_FAILED 0xffffffff
#define INFINITE 0xffffffff

enum { O_EVENT = 0x5e17, O_MUTEX, O_THREAD };

struct object {
	int kind;
	int signaled;		 // event state, thread finished
	int manual;		 // manual-reset event
	DWORD owner, count;	 // mutex: owning tid, recursion
	DWORD (WINAPI *start)(void *);
	void *arg;
	DWORD exit_code;
	pthread_t thread;
};

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t changed = PTHREAD_COND_INITIALIZER;

// handles from other files (files, find) never have these kinds; check before trusting
struct object *sync_object(HANDLE h)
{
	struct object *o = h;
	if (!h || h == INVALID_HANDLE_VALUE || (uintptr_t)h < 0x10000)
		return NULL;
	return o->kind >= O_EVENT && o->kind <= O_THREAD ? o : NULL;
}

static struct object *new_object(int kind)
{
	struct object *o = calloc(1, sizeof *o);
	o->kind = kind;
	return o;
}

// ---- events and mutexes

static HANDLE WINAPI CreateEventA(void *sa, BOOL manual, BOOL initial, LPCSTR name)
{
	(void)sa, (void)name;
	struct object *o = new_object(O_EVENT);
	o->manual = manual;
	o->signaled = initial;
	return o;
}

static BOOL set_event(HANDLE h, int state)
{
	struct object *o = sync_object(h);
	if (!o || o->kind != O_EVENT)
		return FALSE;
	pthread_mutex_lock(&lock);
	o->signaled = state;
	pthread_cond_broadcast(&changed);
	pthread_mutex_unlock(&lock);
	return TRUE;
}

static BOOL WINAPI SetEvent(HANDLE h) { return set_event(h, 1); }
static BOOL WINAPI ResetEvent(HANDLE h) { return set_event(h, 0); }

static HANDLE WINAPI CreateMutexA(void *sa, BOOL own, LPCSTR name)
{
	(void)sa, (void)name;
	struct object *o = new_object(O_MUTEX);
	if (own) {
		o->owner = teb_current()->tid;
		o->count = 1;
	}
	return o;
}

static BOOL WINAPI ReleaseMutex(HANDLE h)
{
	struct object *o = sync_object(h);
	if (!o || o->kind != O_MUTEX || o->owner != teb_current()->tid)
		return FALSE;
	pthread_mutex_lock(&lock);
	if (!--o->count) {
		o->owner = 0;
		pthread_cond_broadcast(&changed);
	}
	pthread_mutex_unlock(&lock);
	return TRUE;
}

// ---- waiting (called with lock held)

static int ready(struct object *o, DWORD tid)
{
	switch (o->kind) {
	case O_MUTEX: return !o->owner || o->owner == tid;
	default: return o->signaled;
	}
}

static void acquire(struct object *o, DWORD tid)
{
	if (o->kind == O_MUTEX) {
		o->owner = tid;
		o->count++;
	} else if (o->kind == O_EVENT && !o->manual)
		o->signaled = 0;
}

static DWORD wait_objects(DWORD n, HANDLE *hs, BOOL all, DWORD ms)
{
	struct object *os[64];
	if (n == 0 || n > 64)
		return WAIT_FAILED;
	for (DWORD i = 0; i < n; i++)
		if (!(os[i] = sync_object(hs[i]))) {
			trace("wait on non-waitable handle %p\n", hs[i]);
			return WAIT_FAILED;
		}
	DWORD tid = teb_current()->tid;
	struct timespec end;
	clock_gettime(CLOCK_REALTIME, &end);
	end.tv_sec += ms / 1000;
	end.tv_nsec += (ms % 1000) * 1000000L;
	if (end.tv_nsec >= 1000000000L)
		end.tv_sec++, end.tv_nsec -= 1000000000L;

	pthread_mutex_lock(&lock);
	DWORD r = WAIT_TIMEOUT;
	for (;;) {
		if (all) {
			DWORD i;
			for (i = 0; i < n && ready(os[i], tid); i++)
				;
			if (i == n) {
				for (i = 0; i < n; i++)
					acquire(os[i], tid);
				r = WAIT_OBJECT_0;
				break;
			}
		} else {
			DWORD i;
			for (i = 0; i < n && !ready(os[i], tid); i++)
				;
			if (i < n) {
				acquire(os[i], tid);
				r = WAIT_OBJECT_0 + i;
				break;
			}
		}
		if (ms == 0)
			break;
		if (ms == INFINITE)
			pthread_cond_wait(&changed, &lock);
		else if (pthread_cond_timedwait(&changed, &lock, &end) == ETIMEDOUT)
			break;
	}
	pthread_mutex_unlock(&lock);
	return r;
}

static DWORD WINAPI WaitForSingleObject(HANDLE h, DWORD ms) { return wait_objects(1, &h, FALSE, ms); }
static DWORD WINAPI WaitForMultipleObjects(DWORD n, HANDLE *hs, BOOL all, DWORD ms) { return wait_objects(n, hs, all, ms); }

// ---- threads

static void *thread_main(void *p)
{
	struct object *o = p;
	pthread_attr_t a;
	void *stack;
	size_t size;
	pthread_getattr_np(pthread_self(), &a);
	pthread_attr_getstack(&a, &stack, &size);
	pthread_attr_destroy(&a);
	teb_setup((char *)stack + size, size);

	DWORD code = o->start(o->arg);

	pthread_mutex_lock(&lock);
	o->exit_code = code;
	o->signaled = 1;
	pthread_cond_broadcast(&changed);
	pthread_mutex_unlock(&lock);
	return NULL;
}

static HANDLE WINAPI CreateThread(void *sa, size_t stack, DWORD(WINAPI *start)(void *), void *arg, DWORD flags, DWORD *tid)
{
	(void)sa, (void)stack;
	if (flags & 4) // CREATE_SUSPENDED
		trace("CreateThread: CREATE_SUSPENDED ignored\n");
	struct object *o = new_object(O_THREAD);
	o->start = start;
	o->arg = arg;
	o->exit_code = 0x103; // STILL_ACTIVE
	if (pthread_create(&o->thread, NULL, thread_main, o)) {
		free(o);
		return NULL;
	}
	pthread_detach(o->thread);
	if (tid)
		*tid = (DWORD)(uintptr_t)o; // ponytail: not the real tid; only used as an id
	trace("CreateThread(%p) -> %p\n", (void *)start, (void *)o);
	return o;
}

static __attribute__((noreturn)) void WINAPI ExitThread(DWORD code)
{
	(void)code;
	pthread_exit(NULL); // ponytail: the thread object's exit code stays STILL_ACTIVE
}

static BOOL WINAPI GetExitCodeThread(HANDLE h, DWORD *code)
{
	struct object *o = sync_object(h);
	if (!o || o->kind != O_THREAD)
		return FALSE;
	*code = o->exit_code;
	return TRUE;
}

static BOOL WINAPI SetThreadPriority(HANDLE h, int p) { (void)h, (void)p; return TRUE; }
// ponytail: no real suspension; Miles only pauses its timer thread around shutdown
static DWORD WINAPI SuspendThread(HANDLE h) { (void)h; return 0; }
static DWORD WINAPI ResumeThread(HANDLE h) { (void)h; return 1; }
static BOOL WINAPI DisableThreadLibraryCalls(HMODULE m) { (void)m; return TRUE; }

static BOOL WINAPI DuplicateHandle(HANDLE sp, HANDLE src, HANDLE tp, HANDLE *dst, DWORD access, BOOL inherit, DWORD opt)
{
	(void)sp, (void)tp, (void)access, (void)inherit, (void)opt;
	if (src == (HANDLE)-2) // GetCurrentThread() pseudo handle: a real object for this thread
		src = new_object(O_THREAD);
	*dst = src; // ponytail: same object, CloseHandle on either frees nothing (see sync_close)
	return TRUE;
}

BOOL sync_set_event(HANDLE h) { return set_event(h, 1); }

// CloseHandle in kernel32.c calls this first; sync objects are leaked on purpose because
// threads may still reference them (they're tiny)
BOOL sync_close(HANDLE h) { return sync_object(h) != NULL; }

const struct export sync_exports[] = {
	EXPORT(CreateEventA), EXPORT(SetEvent), EXPORT(ResetEvent), EXPORT(CreateMutexA), EXPORT(ReleaseMutex),
	EXPORT(WaitForSingleObject), EXPORT(WaitForMultipleObjects), EXPORT(CreateThread), EXPORT(ExitThread),
	EXPORT(GetExitCodeThread), EXPORT(SetThreadPriority), EXPORT(SuspendThread), EXPORT(ResumeThread),
	EXPORT(DisableThreadLibraryCalls), EXPORT(DuplicateHandle), {0}};
