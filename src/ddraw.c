// DDRAW: the game only creates a DirectDraw7 object to ask for the video memory size (its
// first-run autoconfig picks texture settings from it): IDirectDraw7::GetAvailableVidMem.
// The rest of the interface aborts like any unimplemented import.
#include "win.h"
#include <stdio.h>
#include <stdlib.h>

#define DDERR_GENERIC 0x80004005
#define E_NOINTERFACE 0x80004002
#define VIDMEM_MB 1024 // ponytail: a fixed size, far above the 2003 thresholds; the real one needs the GPU driver

static LONG WINAPI QueryInterface(void *self, const void *iid, void **out)
{
	(void)self, (void)iid;
	*out = NULL;
	return E_NOINTERFACE;
}
static DWORD WINAPI AddRef(void *self) { (void)self; return 1; }
static DWORD WINAPI Release(void *self) { (void)self; return 0; }
static LONG WINAPI SetCooperativeLevel(void *self, HWND w, DWORD flags) { (void)self, (void)w, (void)flags; return 0; }

static LONG WINAPI GetAvailableVidMem(void *self, const void *caps, DWORD *total, DWORD *free_)
{
	(void)self, (void)caps;
	if (total)
		*total = VIDMEM_MB << 20;
	if (free_)
		*free_ = VIDMEM_MB << 20;
	return 0;
}

#define UNIMPL(n) \
	static void unimpl##n(void) \
	{ \
		fprintf(stderr, "unimplemented: ddraw!IDirectDraw7 method %d\n", n); \
		abort(); \
	}
UNIMPL(3) UNIMPL(4) UNIMPL(5) UNIMPL(6) UNIMPL(7) UNIMPL(8) UNIMPL(9) UNIMPL(10) UNIMPL(11) UNIMPL(12)
UNIMPL(13) UNIMPL(14) UNIMPL(15) UNIMPL(16) UNIMPL(17) UNIMPL(18) UNIMPL(19) UNIMPL(21) UNIMPL(22) UNIMPL(24)
UNIMPL(25) UNIMPL(26) UNIMPL(27) UNIMPL(28)

// IDirectDraw7 vtable order
static void *vtable[] = {
	QueryInterface, AddRef, Release, unimpl3, unimpl4, unimpl5, unimpl6, unimpl7, unimpl8, unimpl9, unimpl10,
	unimpl11, unimpl12, unimpl13, unimpl14, unimpl15, unimpl16, unimpl17, unimpl18, unimpl19,
	SetCooperativeLevel, unimpl21, unimpl22, GetAvailableVidMem, unimpl24, unimpl25, unimpl26, unimpl27, unimpl28,
};
static void *object = vtable; // a COM object is a pointer to its vtable

static LONG WINAPI DirectDrawCreateEx(void *guid, void **dd, void *iid, void *outer)
{
	(void)guid, (void)iid, (void)outer;
	*dd = &object;
	return 0;
}

static LONG WINAPI DirectDrawEnumerateExA(void *cb, void *ctx, DWORD flags)
{
	(void)cb, (void)ctx, (void)flags;
	return DDERR_GENERIC;
}

const struct export ddraw_exports[] = {EXPORT(DirectDrawCreateEx), EXPORT(DirectDrawEnumerateExA), {0}};
