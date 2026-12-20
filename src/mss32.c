// MSS32 (Miles Sound System 6): a silent driver that succeeds. Handles are real
// allocations so the game can tell them apart; nothing is mixed yet.
#include "win.h"
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#define SMP_DONE 2
#define SMP_PLAYING 4

struct sample {
	DWORD status;
};

static void *WINAPI AIL_open_digital_driver(DWORD rate, int bits, int chans, DWORD flags)
{
	trace("AIL_open_digital_driver(%u Hz, %d bit, %d ch)\n", rate, bits, chans);
	(void)flags;
	return calloc(1, 64);
}

static struct sample *new_sample(void)
{
	struct sample *s = calloc(1, sizeof *s);
	s->status = SMP_DONE;
	return s;
}

static int WINAPI AIL_startup(void) { return 1; }
static void *WINAPI AIL_allocate_sample_handle(void *dig) { (void)dig; return new_sample(); }
static void *WINAPI AIL_allocate_3D_sample_handle(void *lib) { (void)lib; return new_sample(); }
static void *WINAPI AIL_open_stream(void *dig, LPCSTR name, int mem) { (void)dig, (void)name, (void)mem; return new_sample(); }
static void WINAPI AIL_release_sample_handle(void *s) { free(s); }
static void WINAPI AIL_close_stream(void *s) { free(s); }
static DWORD WINAPI AIL_sample_status(struct sample *s) { return s ? s->status : SMP_DONE; }
static DWORD WINAPI AIL_3D_sample_status(struct sample *s) { return s ? s->status : SMP_DONE; }
static DWORD WINAPI AIL_stream_status(struct sample *s) { return s ? SMP_PLAYING : SMP_DONE; }
static int WINAPI AIL_sample_buffer_ready(void *s) { (void)s; return -1; }
static int WINAPI AIL_minimum_sample_buffer_size(void *dig, int rate, int fmt) { (void)dig, (void)rate, (void)fmt; return 4096; }

static void WINAPI AIL_sample_ms_position(void *s, LONG *total, LONG *cur)
{
	(void)s;
	if (total)
		*total = 0;
	if (cur)
		*cur = 0;
}

static void WINAPI AIL_stream_ms_position(void *s, LONG *total, LONG *cur) { AIL_sample_ms_position(s, total, cur); }

// one provider, like the stock "Miles Fast 2D Positional Audio"
static int WINAPI AIL_enumerate_3D_providers(DWORD *next, DWORD *dest, const char **name)
{
	if (*next)
		return 0;
	*next = 1;
	*dest = 1;
	*name = "Miles Fast 2D Positional Audio";
	return 1;
}

static int WINAPI AIL_open_3D_provider(DWORD lib) { (void)lib; return 0; } // M3D_NOERR
static void WINAPI AIL_3D_provider_attribute(DWORD lib, LPCSTR name, DWORD *v)
{
	(void)lib, (void)name;
	if (v)
		*v = 0;
}
static const char *WINAPI AIL_last_error(void) { return ""; }

typedef struct {
	int format;
	const void *data;
	DWORD len, rate;
	int bits, channels;
	DWORD samples, block_size;
	const void *initial;
} AILSOUNDINFO;

static int WINAPI AIL_WAV_info(const BYTE *wav, AILSOUNDINFO *info)
{
	if (!wav || memcmp(wav, "RIFF", 4) || memcmp(wav + 8, "WAVE", 4))
		return 0;
	memset(info, 0, sizeof *info);
	DWORD riff_end = 8 + *(const DWORD *)(wav + 4);
	for (DWORD off = 12; off + 8 <= riff_end;) {
		const BYTE *c = wav + off;
		DWORD size = *(const DWORD *)(c + 4);
		if (!memcmp(c, "fmt ", 4)) {
			info->format = *(const WORD *)(c + 8);
			info->channels = *(const WORD *)(c + 10);
			info->rate = *(const DWORD *)(c + 12);
			info->block_size = *(const WORD *)(c + 20);
			info->bits = *(const WORD *)(c + 22);
		} else if (!memcmp(c, "data", 4)) {
			info->data = c + 8;
			info->len = size;
		}
		off += 8 + size + (size & 1);
	}
	if (!info->data || !info->channels)
		return 0;
	info->initial = info->data;
	if (info->format == 1) // PCM
		info->samples = info->len / (info->bits / 8 * info->channels);
	else if (info->format == 0x11 && info->block_size) // IMA ADPCM: 4 bits per sample
		info->samples = info->len / info->block_size * ((info->block_size - 4 * info->channels) * 2 / info->channels + 1);
	return 1;
}

static const struct export exports[] = {
	{"_AIL_startup@0", (void *)AIL_startup},
	{"_AIL_open_digital_driver@16", (void *)AIL_open_digital_driver},
	{"_AIL_allocate_sample_handle@4", (void *)AIL_allocate_sample_handle},
	{"_AIL_allocate_3D_sample_handle@4", (void *)AIL_allocate_3D_sample_handle},
	{"_AIL_open_stream@12", (void *)AIL_open_stream},
	{"_AIL_release_sample_handle@4", (void *)AIL_release_sample_handle},
	{"_AIL_close_stream@4", (void *)AIL_close_stream},
	{"_AIL_sample_status@4", (void *)AIL_sample_status},
	{"_AIL_3D_sample_status@4", (void *)AIL_3D_sample_status},
	{"_AIL_stream_status@4", (void *)AIL_stream_status},
	{"_AIL_sample_buffer_ready@4", (void *)AIL_sample_buffer_ready},
	{"_AIL_minimum_sample_buffer_size@12", (void *)AIL_minimum_sample_buffer_size},
	{"_AIL_sample_ms_position@12", (void *)AIL_sample_ms_position},
	{"_AIL_stream_ms_position@12", (void *)AIL_stream_ms_position},
	{"_AIL_enumerate_3D_providers@12", (void *)AIL_enumerate_3D_providers},
	{"_AIL_open_3D_provider@4", (void *)AIL_open_3D_provider},
	{"_AIL_3D_provider_attribute@12", (void *)AIL_3D_provider_attribute},
	{"_AIL_last_error@0", (void *)AIL_last_error},
	{"_AIL_WAV_info@8", (void *)AIL_WAV_info},
	{0},
};

// everything else: return 0 and pop the N bytes from the "@N" suffix
static void *mss_resolve(const char *name)
{
	const char *at = strrchr(name, '@');
	if (!at)
		return NULL;
	int n = atoi(at + 1);
	static uint8_t *page;
	static size_t used = 4096;
	if (used + 5 > 4096) {
		page = mmap(NULL, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		used = 0;
	}
	uint8_t *p = page + used;
	p[0] = 0x31, p[1] = 0xc0;		     // xor eax, eax
	p[2] = 0xc2, p[3] = n & 0xff, p[4] = n >> 8; // ret n
	used += 5;
	return p;
}

const struct module_def mss32_module = {"mss32.dll", exports, mss_resolve, NULL};
