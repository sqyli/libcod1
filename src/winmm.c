// WINMM: timer; no joystick, no MIDI
#include "win.h"
#include <time.h>

static DWORD WINAPI timeGetTime(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000ull + ts.tv_nsec / 1000000;
}

#define MMSYSERR_NODRIVER 6
#define JOYERR_UNPLUGGED 167

static UINT WINAPI timeBeginPeriod(UINT p) { (void)p; return 0; }
static UINT WINAPI timeEndPeriod(UINT p) { (void)p; return 0; }
static UINT WINAPI joyGetNumDevs(void) { return 0; }
static UINT WINAPI joyGetDevCapsA(UINT id, void *caps, UINT size) { (void)id, (void)caps, (void)size; return MMSYSERR_NODRIVER; }
static UINT WINAPI joyGetPosEx(UINT id, void *info) { (void)id, (void)info; return JOYERR_UNPLUGGED; }
static UINT WINAPI midiInGetNumDevs(void) { return 0; }
static UINT WINAPI midiInGetDevCapsA(UINT id, void *caps, UINT size) { (void)id, (void)caps, (void)size; return MMSYSERR_NODRIVER; }
static UINT WINAPI midiInOpen(void *h, UINT id, DWORD cb, DWORD inst, DWORD fl) { (void)h, (void)id, (void)cb, (void)inst, (void)fl; return MMSYSERR_NODRIVER; }
static UINT WINAPI midiInStart(void *h) { (void)h; return MMSYSERR_NODRIVER; }
static UINT WINAPI midiInClose(void *h) { (void)h; return MMSYSERR_NODRIVER; }

const struct export winmm_exports[] = {
	EXPORT(timeGetTime), EXPORT(timeBeginPeriod), EXPORT(timeEndPeriod), EXPORT(joyGetNumDevs),
	EXPORT(joyGetDevCapsA), EXPORT(joyGetPosEx), EXPORT(midiInGetNumDevs), EXPORT(midiInGetDevCapsA),
	EXPORT(midiInOpen), EXPORT(midiInStart), EXPORT(midiInClose), {0}};
