// WINMM waveOut on an SDL3 audio stream. Miles (mss32.dll) mixes into WAVEHDR buffers and
// waits for WHDR_DONE. Like the Windows kernel mixer, a buffer is done as soon as its data is
// copied, as long as less than LATENCY_MS is queued; past that it completes as playback drains.
// Miles depends on it: its driver check wants a 4-byte buffer back within the same millisecond.
#include "win.h"
#include <SDL3/SDL.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define MMSYSERR_NOERROR 0
#define MMSYSERR_BADDEVICEID 2
#define MMSYSERR_INVALHANDLE 5
#define MMSYSERR_NODRIVER 6
#define WAVERR_BADFORMAT 32
#define WAVERR_STILLPLAYING 33
#define WHDR_DONE 1
#define WHDR_PREPARED 2
#define WHDR_INQUEUE 0x10
#define WOM_OPEN 0x3bb
#define WOM_CLOSE 0x3bc
#define WOM_DONE 0x3bd
#define CALLBACK_TYPEMASK 0x70000
#define CALLBACK_FUNCTION 0x30000
#define CALLBACK_EVENT 0x50000

typedef struct {
	WORD tag, channels;
	DWORD rate, bytes_per_sec;
	WORD align, bits, extra;
} __attribute__((packed)) WAVEFORMATEX;

typedef struct wavehdr {
	BYTE *data;
	DWORD length, recorded, user, flags, loops;
	struct wavehdr *next;
	DWORD reserved;
} WAVEHDR;

struct pending {
	WAVEHDR *hdr;
	uint64_t end; // total bytes written once this buffer is queued
};

// queue budget: two device periods, at least MIN_LATENCY_MS (LIBCOD1_AUDIO_MS overrides)
#define MIN_LATENCY_MS 20
#define DEVICE_FRAMES "512" // asked of SDL; PipeWire/Pulse may give more

struct waveout {
	SDL_AudioStream *stream;
	uint64_t latency; // bytes
	int underruns;	  // device wanted data and the queue was empty
	DWORD cb_type, cb, inst;
	pthread_mutex_t lock;
	pthread_t watcher;
	int quit;
	uint64_t written;
	struct pending q[64];
	int nq;
};

void sdl_audio_init(void)
{
	static int done;
	if (!done++ && !SDL_InitSubSystem(SDL_INIT_AUDIO))
		fprintf(stderr, "SDL audio: %s\n", SDL_GetError());
}

BOOL sync_set_event(HANDLE h);

static void notify(struct waveout *w, UINT msg, DWORD p1)
{
	switch (w->cb_type) {
	case CALLBACK_FUNCTION:
		((void(WINAPI *)(void *, UINT, DWORD, DWORD, DWORD))(uintptr_t)w->cb)(w, msg, w->inst, p1, 0);
		break;
	case CALLBACK_EVENT:
		sync_set_event((HANDLE)(uintptr_t)w->cb);
		break;
	}
}

// marks buffers SDL has consumed as done; returns them so callbacks run outside the lock
static int collect_done(struct waveout *w, WAVEHDR **done, int all)
{
	pthread_mutex_lock(&w->lock);
	uint64_t played = w->written - (uint64_t)SDL_GetAudioStreamQueued(w->stream);
	int n = 0;
	while (n < w->nq && (all || w->q[n].end <= played + w->latency)) {
		done[n] = w->q[n].hdr;
		done[n]->flags = (done[n]->flags & ~WHDR_INQUEUE) | WHDR_DONE;
		n++;
	}
	memmove(w->q, w->q + n, (w->nq - n) * sizeof *w->q);
	w->nq -= n;
	pthread_mutex_unlock(&w->lock);
	return n;
}

// SDL calls this when the device pulls; additional > 0 means it got less than it asked for
static void SDLCALL on_pull(void *p, SDL_AudioStream *s, int additional, int total)
{
	(void)s, (void)total;
	struct waveout *w = p;
	if (additional > 0)
		w->underruns++;
}

static void *watcher(void *p)
{
	struct waveout *w = p;
	char top;
	teb_setup(&top, 64 << 10); // callbacks run game code, which needs fs
	WAVEHDR *done[64];
	int reported = 0;
	while (!w->quit) {
		if (w->underruns != reported)
			trace("waveOut: %d underruns\n", reported = w->underruns);
		int n = collect_done(w, done, 0);
		for (int i = 0; i < n; i++)
			notify(w, WOM_DONE, (DWORD)(uintptr_t)done[i]);
		usleep(2000);
	}
	return NULL;
}

static UINT WINAPI waveOutGetNumDevs(void) { return 1; }

static UINT WINAPI waveOutGetDevCapsA(UINT dev, BYTE *caps, UINT size)
{
	(void)dev;
	memset(caps, 0, size);
	if (size >= 52) {
		strcpy((char *)caps + 8, "SDL audio");
		*(DWORD *)(caps + 40) = 0xfff;	 // all 11/22/44 kHz mono/stereo 8/16-bit formats
		*(WORD *)(caps + 44) = 2;	 // channels
		*(DWORD *)(caps + 48) = 0x0c; // WAVECAPS_VOLUME | LRVOLUME
	}
	return MMSYSERR_NOERROR;
}

static UINT WINAPI waveOutOpen(struct waveout **out, UINT dev, const WAVEFORMATEX *f, DWORD cb, DWORD inst, DWORD flags)
{
	(void)dev;
	if (f->tag != 1 || (f->bits != 8 && f->bits != 16) || f->channels < 1 || f->channels > 2)
		return WAVERR_BADFORMAT;
	if (flags & 1) // WAVE_FORMAT_QUERY
		return MMSYSERR_NOERROR;
	if (!SDL_GetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES))
		SDL_SetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, DEVICE_FRAMES);
	sdl_audio_init();
	SDL_AudioSpec spec = {f->bits == 8 ? SDL_AUDIO_U8 : SDL_AUDIO_S16LE, f->channels, (int)f->rate};
	SDL_AudioStream *s = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, NULL, NULL);
	if (!s) {
		fprintf(stderr, "SDL_OpenAudioDeviceStream: %s\n", SDL_GetError());
		return MMSYSERR_NODRIVER;
	}
	struct waveout *w = calloc(1, sizeof *w);
	w->stream = s;
	SDL_AudioSpec hw;
	int frames = 0;
	SDL_GetAudioDeviceFormat(SDL_GetAudioStreamDevice(s), &hw, &frames);
	int ms = frames && hw.freq ? 2 * frames * 1000 / hw.freq : 0;
	if (ms < MIN_LATENCY_MS)
		ms = MIN_LATENCY_MS;
	if (getenv("LIBCOD1_AUDIO_MS"))
		ms = atoi(getenv("LIBCOD1_AUDIO_MS"));
	w->latency = (uint64_t)f->rate * f->align * ms / 1000;
	SDL_SetAudioStreamGetCallback(s, on_pull, w);
	trace("waveOut: device %d Hz, %d frames per period, queue budget %d ms\n", hw.freq, frames, ms);
	w->cb_type = flags & CALLBACK_TYPEMASK;
	w->cb = cb;
	w->inst = inst;
	pthread_mutex_init(&w->lock, NULL);
	pthread_create(&w->watcher, NULL, watcher, w);
	SDL_ResumeAudioStreamDevice(s);
	trace("waveOutOpen(%u Hz, %u bit, %u ch, callback %#x) -> %p\n", f->rate, f->bits, f->channels, w->cb_type, (void *)w);
	*out = w;
	notify(w, WOM_OPEN, 0);
	return MMSYSERR_NOERROR;
}

static UINT WINAPI waveOutPrepareHeader(struct waveout *w, WAVEHDR *h, UINT size)
{
	(void)w, (void)size;
	h->flags |= WHDR_PREPARED;
	return MMSYSERR_NOERROR;
}

static UINT WINAPI waveOutUnprepareHeader(struct waveout *w, WAVEHDR *h, UINT size)
{
	(void)w, (void)size;
	if (h->flags & WHDR_INQUEUE)
		return WAVERR_STILLPLAYING;
	h->flags &= ~WHDR_PREPARED;
	return MMSYSERR_NOERROR;
}

static UINT WINAPI waveOutWrite(struct waveout *w, WAVEHDR *h, UINT size)
{
	(void)size;
	if (!w)
		return MMSYSERR_INVALHANDLE;
	pthread_mutex_lock(&w->lock);
	if (w->nq == 64) {
		pthread_mutex_unlock(&w->lock);
		return 7; // MMSYSERR_NOMEM
	}
	h->flags = (h->flags & ~WHDR_DONE) | WHDR_INQUEUE;
	SDL_PutAudioStreamData(w->stream, h->data, h->length);
	w->written += h->length;
	w->q[w->nq++] = (struct pending){h, w->written};
	// copied: done right away while within the latency budget (the watcher sends WOM_DONE)
	if (w->written <= w->written - (uint64_t)SDL_GetAudioStreamQueued(w->stream) + w->latency)
		h->flags = (h->flags & ~WHDR_INQUEUE) | WHDR_DONE;
	pthread_mutex_unlock(&w->lock);
	return MMSYSERR_NOERROR;
}

static UINT WINAPI waveOutReset(struct waveout *w)
{
	SDL_ClearAudioStream(w->stream);
	WAVEHDR *done[64];
	int n = collect_done(w, done, 1);
	for (int i = 0; i < n; i++)
		notify(w, WOM_DONE, (DWORD)(uintptr_t)done[i]);
	return MMSYSERR_NOERROR;
}

static UINT WINAPI waveOutClose(struct waveout *w)
{
	if (w->nq)
		return WAVERR_STILLPLAYING;
	w->quit = 1;
	pthread_join(w->watcher, NULL);
	SDL_DestroyAudioStream(w->stream);
	notify(w, WOM_CLOSE, 0);
	free(w);
	return MMSYSERR_NOERROR;
}

static UINT WINAPI waveOutGetID(struct waveout *w, UINT *id)
{
	(void)w;
	*id = 0;
	return MMSYSERR_NOERROR;
}

// Miles probes these at startup; no mixer/aux/MIDI devices
static UINT WINAPI mixerGetNumDevs(void) { return 0; }
static UINT WINAPI auxGetNumDevs(void) { return 0; }
static UINT WINAPI midiOutOpen(void *h, UINT id, DWORD cb, DWORD inst, DWORD fl) { (void)h, (void)id, (void)cb, (void)inst, (void)fl; return MMSYSERR_BADDEVICEID; }

const struct export waveout_exports[] = {
	EXPORT(waveOutGetNumDevs), EXPORT(waveOutGetDevCapsA), EXPORT(waveOutOpen), EXPORT(waveOutPrepareHeader),
	EXPORT(waveOutUnprepareHeader), EXPORT(waveOutWrite), EXPORT(waveOutReset), EXPORT(waveOutClose),
	EXPORT(waveOutGetID), EXPORT(mixerGetNumDevs), EXPORT(auxGetNumDevs), EXPORT(midiOutOpen), {0}};
