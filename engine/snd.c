// libcod1 engine: sound. The original plays through Miles (mss32.dll 6.5) from CoDMP.exe's MSS layer
// (0x44b930..0x451960) and its alias tables (0x432a20..0x434280); this is that layer on our own
// mixer (SDL3 audio, 44.1 kHz stereo like mss_khz 44 / mss_stereo 1).
//   aliases: soundaliases/*.csv, a header row naming the columns, then one row per alias variant
//     (Com_LoadSoundAliasFile 0x4333d0); a row loads into a set when its loadspec names the set
//     (0x432d20); sorted by name and sequence, equal ones from two files: the later file wins
//     (0x433750); picked among the variants by probability, avoiding the last one (0x434160)
//   channels: 32 "3D" (positioned), 13 streams, 32 2D, as the original's pools (0x44c470...): a
//     new sound takes a free channel, else one whose alias channel is <= its own (same entity
//     first, then the lowest channel, then the soonest to end); the alias channel picks 2D
//     (menu, local, music, announcer, shellshock) or 3D (the rest); a non-auto sound stops what
//     its entity plays on the same channel; looping sounds go on while played every frame
//   volume: rand range * 0.8 * mss_volume * the global fade; 3D: linear from dist_min to
//     dist_max (MSS_Attenuate 0x44be80), not started beyond dist_max
//   per-channel volumes (MSS_FadeSelectSounds 0x44e140, shellshock) times each sound's
//   reverb: Miles' software reverb (mss32.dll 0x2112ade0, room types 0x44f340), see "reverb" below
// Not done: pausing, com_timescale, raw samples (cinematics). Sound data loads on first play, not
// with the set.
#include "snd.h"
#include "common.h"
#include <SDL3/SDL.h>
#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#define DR_MP3_IMPLEMENTATION
#define DR_MP3_NO_STDIO
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "dr_mp3.h"
#pragma GCC diagnostic pop

#define OUT_RATE 44100
#define NUM_3D 32
#define FIRST_STREAM 32
#define NUM_STREAM 13
#define FIRST_FREE_STREAM 5 // stream slots 0 music, 1/2 ambient (cross-faded), 3/4 unused
#define FIRST_2D 45
#define NUM_2D 32
#define NUM_CHANS 77
#define NO_ENTITY 1024
#define MP3_BUF 2048

typedef struct {
	void *file; // the whole file
	drmp3 mp3;
	int16_t buf[MP3_BUF * 2]; // decoded frames [start, start + len)
	int64_t start;
	int len, eof;
	sound_t wav; // a wav stream: decoded at once
} stream_t;

typedef struct {
	// the original's channel record (0x8e0890, 0x38 bytes)
	int entnum, chan, touch, end_time;
	float volume, pitch;
	const snd_alias_t *alias, *alias2;
	float blend;
	float local[3], origin[3]; // offset in the entity's frame; where it is
	int attached, spatial;
	// the mixer's
	int playing, loop;
	const sound_t *snd;
	stream_t *stream;
	double pos, step;
	float gain[2], send; // send: to the reverb (mono)
} channel_t;

static channel_t chans[NUM_CHANS];
static SDL_AudioStream *dev;
static int active, now, loop_frame, any_masters, listener_ent;
static float listener[3], listener_axis[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
static float fade_cur = 1, fade_target = 1, fade_rate, master = 0.8f;
static struct { float target, rate; } bg[5];
static int ambient_slot = 2;
static cvar_t *s_volume;
static int (*entity_query)(int ent, float origin[3], float axis[3][3]);
static unsigned rand_seed = 1;
static struct { float cur, target, rate; } chan_vol[SND_NUM_CHANNELS]; // 0x8e079c
static void reverb_frame(int msec);
static float reverb_send(void);

static void lock(void)
{
	if (dev)
		SDL_LockAudioStream(dev);
}

static void unlock(void)
{
	if (dev)
		SDL_UnlockAudioStream(dev);
}

void S_Seed(unsigned seed) { rand_seed = seed; }

static int ms_rand(void) // MSVC's rand(): 0..32767
{
	rand_seed = rand_seed * 214013 + 2531011;
	return rand_seed >> 16 & 0x7fff;
}

float S_Attenuate(float dist, float min, float max)
{
	float d = dist - min;
	if (d <= 0)
		return 1;
	d /= max - min;
	return d < 1 ? 1 - d : 0;
}

// ---- sound files

// SDL's wav loader (PCM 8/16 bit, IMA/MS ADPCM decoded), as 16 bit samples
int S_LoadWav(const void *data, int len, sound_t *out)
{
	SDL_AudioSpec spec;
	Uint8 *buf, *pcm;
	Uint32 n;
	int pcm_len;
	if (!SDL_LoadWAV_IO(SDL_IOFromConstMem(data, (size_t)len), true, &spec, &buf, &n))
		return 0;
	SDL_AudioSpec s16 = {SDL_AUDIO_S16, spec.channels, spec.freq};
	int ok = spec.channels >= 1 && spec.channels <= 2 && SDL_ConvertAudioSamples(&spec, buf, (int)n, &s16, &pcm, &pcm_len);
	SDL_free(buf);
	if (!ok)
		return 0;
	out->channels = spec.channels, out->rate = spec.freq;
	out->frames = pcm_len / (2 * spec.channels);
	out->pcm = malloc((size_t)pcm_len + 2);
	memcpy(out->pcm, pcm, (size_t)pcm_len);
	SDL_free(pcm);
	return 1;
}

// loaded sounds, by file (never freed: ponytail, a map's sounds stay until exit)
static struct cached_s {
	char file[64];
	sound_t snd;
	int ok;
	struct cached_s *next;
} *cache[256];

static int hash_name(const char *s) // Com_HashAliasName (31337 over lower-case chars)
{
	unsigned h = 0;
	for (; *s; s++)
		h = (unsigned)tolower((unsigned char)*s) + h * 31337;
	return h & 255;
}

static const sound_t *load_sound(const char *file)
{
	struct cached_s *c;
	int h = hash_name(file);
	for (c = cache[h]; c; c = c->next)
		if (!Q_stricmp(c->file, file))
			return c->ok ? &c->snd : NULL;
	c = Z_Malloc(sizeof *c);
	SDL_strlcpy(c->file, file, sizeof c->file);
	c->next = cache[h], cache[h] = c;
	char path[128];
	void *buf;
	snprintf(path, sizeof path, "sound/%s", file);
	int len = FS_ReadFile(path, &buf);
	if (len < 0) {
		Com_Printf("^1Sound file '%s' not found\n", path);
		return NULL;
	}
	c->ok = S_LoadWav(buf, len, &c->snd);
	if (!c->ok)
		Com_Printf("Sound file '%s' is in an invalid or corrupted format\n", path);
	FS_FreeFile(buf);
	return c->ok ? &c->snd : NULL;
}

static stream_t *open_stream(const char *file)
{
	char path[128];
	void *buf;
	snprintf(path, sizeof path, "sound/%s", file);
	int len = FS_ReadFile(path, &buf);
	if (len < 0)
		return NULL;
	stream_t *s = Z_Malloc(sizeof *s);
	if (S_LoadWav(buf, len, &s->wav)) {
		FS_FreeFile(buf);
		return s;
	}
	s->file = buf;
	if (!drmp3_init_memory(&s->mp3, buf, len, NULL) || s->mp3.channels < 1 || s->mp3.channels > 2) {
		FS_FreeFile(buf);
		free(s);
		return NULL;
	}
	return s;
}

static void close_stream(stream_t *s)
{
	if (s->file) {
		drmp3_uninit(&s->mp3);
		FS_FreeFile(s->file);
	}
	free(s->wav.pcm);
	free(s);
}

// ---- alias sets

static struct {
	snd_alias_t *table;
	int count;
	snd_alias_t *hash[256];
} sets[SND_SETS];

static const char *const column_names[] = {"name", "sequence", "file", "subtitle", "vol_min", "vol_max", "pitch_min",
					   "pitch_max", "dist_min", "dist_max", "channel", "type", "loop", "probability",
					   "loadspec", "masterslave", NULL};
enum { C_NAME, C_SEQUENCE, C_FILE, C_SUBTITLE, C_VOL_MIN, C_VOL_MAX, C_PITCH_MIN, C_PITCH_MAX, C_DIST_MIN, C_DIST_MAX,
       C_CHANNEL, C_TYPE, C_LOOP, C_PROBABILITY, C_LOADSPEC, C_MASTERSLAVE, C_COUNT };
static const char *const channel_names[] = {"auto", "menu", "weapon", "voice", "item", "body", "local", "music",
					    "announcer", "shellshock"};

typedef struct {
	char src[64]; // the file it came from (the duplicate rule)
	snd_alias_t a;
} row_t;

#define MAX_CELLS 64
static char cells[MAX_CELLS][1024];

// the cells of one CSV line ("..." quoted, "" a quote inside); *p moves to the next line
static int csv_line(const char **p)
{
	const char *s = *p;
	int n = 0;
	for (;;) {
		char *o = cells[n < MAX_CELLS ? n : MAX_CELLS - 1];
		int len = 0;
		if (*s == '"') {
			for (s++; *s && *s != '\n'; s++) {
				if (*s == '"' && s[1] != '"') {
					s++;
					break;
				}
				if (*s == '"')
					s++;
				if (len < 1023)
					o[len++] = *s;
			}
			while (*s && *s != ',' && *s != '\n')
				s++;
		} else
			for (; *s && *s != ',' && *s != '\n' && *s != '\r'; s++)
				if (len < 1023)
					o[len++] = *s;
		o[len] = 0;
		n++;
		while (*s == '\r')
			s++;
		if (*s != ',')
			break;
		s++;
	}
	while (*s && *s != '\n')
		s++;
	*p = *s ? s + 1 : s;
	return n < MAX_CELLS ? n : MAX_CELLS;
}

static int valid_name(const char *s) // Com_IsValidAliasName 0x432a20
{
	if (!isalpha((unsigned char)*s) && *s != '_')
		return 0;
	for (s++; *s; s++)
		if (!isalnum((unsigned char)*s) && *s != '_')
			return 0;
	return 1;
}

// Com_SoundAliasLoadSpec 0x432d20: "!x" loads everywhere but x; else x must be a word of it.
// Either way the remaining text equal to "all_mp" decides otherwise (quirks.md)
static int loadspec(const char *set, const char *value)
{
	char spec[1024], *cur = spec;
	int slen = strlen(set);
	SDL_strlcpy(spec, value, sizeof spec);
	for (char *c = spec; *c; c++)
		*c = tolower((unsigned char)*c);
	if (spec[0] == '!') {
		do
			cur++;
		while (*cur && *cur <= ' ');
		return strcmp(cur, set) && strcmp(cur, "all_mp");
	}
	for (char *m = strstr(spec, set); m; m = strstr(cur, set)) {
		if ((m == spec || m[-1] <= ' ') && m[slen] <= ' ')
			return 1;
		cur = m + 1;
	}
	return !strcmp(cur, "all_mp");
}

static void parse_file(row_t **rows, int *n, int *cap, const char *src, const char *text, const char *set_name, int set)
{
	int map[MAX_CELLS], columns = 0;
	for (const char *p = text; *p;) {
		int count = csv_line(&p);
		if (!cells[0][0] || cells[0][0] == '#')
			continue;
		if (!columns) { // the header
			int has[C_COUNT] = {0};
			for (columns = 0; columns < count; columns++) {
				map[columns] = -1;
				for (int c = 0; column_names[c]; c++)
					if (!Q_stricmp(cells[columns], column_names[c]))
						map[columns] = c, has[c] = 1;
			}
			if (!has[C_NAME] || !has[C_FILE]) {
				Com_Printf("Sound alias file %s: missing 'name' and/or 'file' columns\n", src);
				return;
			}
			continue;
		}
		// Com_LoadSoundAliasDefaults 0x432ad0
		row_t r = {.a = {.vol_min = 1, .vol_max = 1, .pitch_min = 1, .pitch_max = 1, .dist_min = 120,
				 .type = SND_LOADED, .slave_vol = 1, .probability = 1}};
		SDL_strlcpy(r.src, src, sizeof r.src);
		int seen[C_COUNT] = {0}, spec = set != SND_MENU, bad = 0;
		const char *name = NULL, *file = NULL, *subtitle = NULL;
		for (int i = 0; i < columns && i < count; i++) {
			const char *v = cells[i];
			int c = map[i];
			if (!*v || c < 0)
				continue;
			seen[c] = 1;
			switch (c) {
			case C_NAME: name = v; break;
			case C_SEQUENCE: r.a.sequence = atoi(v); break;
			case C_FILE: file = v; break;
			case C_SUBTITLE: subtitle = v; break;
			case C_VOL_MIN: r.a.vol_min = atof(v); if (!seen[C_VOL_MAX]) r.a.vol_max = r.a.vol_min; break;
			case C_VOL_MAX: r.a.vol_max = atof(v); break;
			case C_PITCH_MIN: r.a.pitch_min = atof(v); if (!seen[C_PITCH_MAX]) r.a.pitch_max = r.a.pitch_min; break;
			case C_PITCH_MAX: r.a.pitch_max = atof(v); break;
			case C_DIST_MIN: r.a.dist_min = atof(v); break;
			case C_DIST_MAX: r.a.dist_max = atof(v); break;
			case C_CHANNEL: {
				int k;
				for (k = 0; k < SND_NUM_CHANNELS && Q_stricmp(v, channel_names[k]); k++)
					;
				if (k == SND_NUM_CHANNELS)
					Com_Printf("Sound alias file %s: Unknown sound channel '%s'\n", src, v), bad = 1;
				r.a.channel = k < SND_NUM_CHANNELS ? k : 0;
				break;
			}
			case C_TYPE:
				r.a.type = !Q_stricmp(v, "streamed") ? SND_STREAMED : !Q_stricmp(v, "loaded") ? SND_LOADED : 0;
				if (!r.a.type)
					Com_Printf("Sound alias file %s: Unknown sound type '%s'\n", src, v), bad = 1;
				break;
			case C_LOOP:
				r.a.loop = !Q_stricmp(v, "looping");
				if (!r.a.loop && Q_stricmp(v, "nonlooping"))
					Com_Printf("Sound alias file %s: Unknown sound looping type '%s'\n", src, v), bad = 1;
				break;
			case C_PROBABILITY: r.a.probability = atof(v); break;
			case C_LOADSPEC: spec = loadspec(set_name, v); break;
			case C_MASTERSLAVE: // "master", else the volume a slave ducks to while a master plays
				if (!Q_stricmp(v, "master"))
					r.a.master = 1, r.a.slave = 0;
				else
					r.a.master = 0, r.a.slave = 1, r.a.slave_vol = atof(v);
				break;
			}
		}
		if (!name || !file) {
			Com_Printf("Sound alias file %s: alias entry missing name and/or file\n", src);
			continue;
		}
		if (strlen(name) >= 63 || !valid_name(name)) {
			Com_Printf("Sound alias file %s: Alias name '%s' is invalid\n", src, name);
			continue;
		}
		if (!spec || bad)
			continue;
		// Com_FinishBuildingSoundAlias 0x433190
		snd_alias_t *a = &r.a;
		if (a->pitch_min > a->pitch_max) {
			float t = a->pitch_min;
			a->pitch_min = a->pitch_max, a->pitch_max = t;
		}
		if (a->vol_min > a->vol_max) {
			float t = a->vol_min;
			a->vol_min = a->vol_max, a->vol_max = t;
		}
		if (a->dist_max == 0)
			a->dist_max = a->dist_min * 5;
		if (a->pitch_min <= 0 || !(a->vol_min >= 0) || !(a->dist_max >= a->dist_min) || a->dist_min <= 0) {
			Com_Printf("sound alias '%s' has a bad pitch, volume or distance\n", name);
			continue;
		}
		a->name = CopyString(name);
		a->file = CopyString(file);
		a->subtitle = subtitle ? CopyString(subtitle) : NULL;
		if (*n == *cap)
			*rows = realloc(*rows, (*cap = *cap ? *cap * 2 : 256) * sizeof **rows);
		(*rows)[(*n)++] = r;
	}
}

static int row_cmp(const void *pa, const void *pb)
{
	const row_t *a = pa, *b = pb;
	int c = Q_stricmp(a->a.name, b->a.name);
	if (!c)
		c = a->a.sequence - b->a.sequence;
	if (!c)
		c = Q_stricmp(a->src, b->src);
	return c;
}

static void free_alias(snd_alias_t *a, int name)
{
	if (name)
		free((char *)a->name);
	free((char *)a->file);
	free((char *)a->subtitle);
}

static void stop_all(void);
static void open_device(void);

void S_UnloadAliases(int set)
{
	lock();
	stop_all(); // channels point into the table (Com_UnloadSoundAliasSounds stops everything too)
	unlock();
	for (int i = 0; i < sets[set].count; i++)
		free_alias(&sets[set].table[i], !i || sets[set].table[i - 1].name != sets[set].table[i].name);
	free(sets[set].table);
	memset(&sets[set], 0, sizeof sets[set]);
}

int S_BuildAliases(int set, const char *name, int n, const char *const *names, const char *const *texts)
{
	char set_name[64];
	if (!Q_stricmpn(name, "maps/", 5)) { // "maps/mp/x.bsp" -> "mp/x" (so MP rows load by "all_mp" only)
		SDL_strlcpy(set_name, name + 5, sizeof set_name);
		int l = strlen(set_name);
		if (l >= 4 && !Q_stricmp(set_name + l - 4, ".bsp"))
			set_name[l - 4] = 0;
	} else
		SDL_strlcpy(set_name, name, sizeof set_name);
	for (char *c = set_name; *c; c++)
		*c = tolower((unsigned char)*c);
	S_UnloadAliases(set);
	row_t *rows = NULL;
	int count = 0, cap = 0;
	for (int i = 0; i < n; i++)
		parse_file(&rows, &count, &cap, names[i], texts[i], set_name, set);
	qsort(rows, count, sizeof *rows, row_cmp);
	// equal name and sequence: the row from the greater file name stays (0x433750)
	int kept = 0;
	for (int i = 0; i < count; i++) {
		if (i + 1 < count && !Q_stricmp(rows[i].a.name, rows[i + 1].a.name) && rows[i].a.sequence == rows[i + 1].a.sequence) {
			if (!Q_stricmp(rows[i].src, rows[i + 1].src))
				Com_Printf("sound alias file %s: duplicate alias '%s'\n", rows[i].src, rows[i].a.name);
			free_alias(&rows[i].a, 1);
			continue;
		}
		rows[kept++] = rows[i];
	}
	snd_alias_t *t = sets[set].table = Z_Malloc((kept ? kept : 1) * sizeof *t);
	for (int i = 0; i < kept; i++) {
		t[i] = rows[i].a;
		if (i && !Q_stricmp(t[i - 1].name, t[i].name)) { // one name per alias
			free((char *)t[i].name);
			t[i].name = t[i - 1].name;
		}
		int h = hash_name(t[i].name);
		t[i].hash_next = sets[set].hash[h], sets[set].hash[h] = &t[i];
	}
	free(rows);
	return sets[set].count = kept;
}

void S_LoadAliases(const char *name, int set)
{
	if (!active)
		return;
	int n;
	char **files = FS_ListFiles("soundaliases", "csv", &n);
	if (!n) {
		Com_Printf("WARNING: can't find any sound alias files (soundaliases/*.csv)\n");
		FS_FreeFileList(files);
		return;
	}
	const char **names = Z_Malloc(n * sizeof *names), **texts = Z_Malloc(n * sizeof *texts);
	void **bufs = Z_Malloc(n * sizeof *bufs);
	for (int i = 0; i < n; i++) {
		names[i] = strrchr(files[i], '/') ? strrchr(files[i], '/') + 1 : files[i];
		texts[i] = FS_ReadFile(files[i], &bufs[i]) >= 0 ? bufs[i] : "";
	}
	S_BuildAliases(set, name, n, names, texts);
	// fix (1.3's pak9 iw_sound2.csv): the dry fire click was 2D ("local"), heard map-wide
	snd_alias_t *a = (snd_alias_t *)S_FindAlias("player_out_of_ammo", set);
	for (snd_alias_t *c = a; a && c >= sets[set].table && c->name == a->name; c--)
		if (c->channel == SND_LOCAL)
			c->channel = SND_AUTO;
	for (int i = 0; i < n; i++)
		if (*texts[i])
			FS_FreeFile(bufs[i]);
	free(names), free(texts), free(bufs);
	FS_FreeFileList(files);
}

const snd_alias_t *S_FindAlias(const char *name, int set)
{
	if (!name || set < 0 || set >= SND_SETS)
		return NULL;
	for (snd_alias_t *a = sets[set].hash[hash_name(name)]; a; a = a->hash_next)
		if (!Q_stricmp(name, a->name))
			return a; // the last of its variants
	return NULL;
}

int S_AliasCount(int set) { return sets[set].count; }
const snd_alias_t *S_Alias(int set, int i) { return &sets[set].table[i]; }

const snd_alias_t *S_PickAlias(const char *name, int set)
{
	snd_alias_t *first = (snd_alias_t *)S_FindAlias(name, set), *sel = first, *base = sets[set].table;
	if (!first)
		return NULL;
	float total = first->probability;
	int matches = 1, max = first->pick;
	for (snd_alias_t *c = first; c != base && c[-1].name == first->name;) {
		c--;
		matches++;
		total += c->probability;
		if ((double)ms_rand() * total < c->probability * 32768.0)
			sel = c;
		if (max < c->pick)
			max = c->pick;
	}
	if (matches > 2 && max == sel->pick) { // the one played last: again among the others
		total = 0;
		for (snd_alias_t *c = first; matches; matches--, c--)
			if (c->pick != max) {
				total += c->probability;
				if ((double)ms_rand() * total < c->probability * 32768.0)
					sel = c;
			}
	}
	sel->pick = max + 1;
	return sel;
}

// ---- channels

static int is_3d(int chan) { return chan != SND_CMENU && (chan <= SND_BODY || chan > SND_SHELLSHOCK); }
static float lerp(float blend, float a, float b) { return (1 - blend) * a + blend * b; }

static void stop(channel_t *c)
{
	c->playing = 0;
	if (c->stream)
		close_stream(c->stream);
	c->stream = NULL;
}

static void stop_all(void)
{
	for (int i = 0; i < NUM_CHANS; i++)
		stop(&chans[i]);
}

// MSS_FindReplacableChannel 0x44c350
static int replaceable(int first, int count, int entnum, int priority)
{
	int best = -1;
	for (int i = first; i < first + count; i++) {
		const channel_t *c = &chans[i], *b = &chans[best < 0 ? 0 : best];
		if (c->chan > priority)
			continue;
		if (best < 0) {
			best = i;
			continue;
		}
		if (c->entnum != b->entnum) {
			if (c->entnum == entnum) {
				best = i;
				continue;
			}
			if (b->entnum == entnum)
				continue;
		}
		int d = c->chan - b->chan;
		if (!d)
			d = c->end_time - b->end_time;
		if (d < 0)
			best = i;
	}
	return best;
}

static int find_free(int first, int count, int entnum, int priority) // 0x44c470, 0x44c5b0, 0x44c720
{
	for (int i = first; i < first + count; i++)
		if (!chans[i].playing) {
			stop(&chans[i]);
			return i;
		}
	int i = replaceable(first, count, entnum, priority);
	if (i >= 0)
		stop(&chans[i]);
	return i;
}

static void stop_entity_channel(int entnum, int chan) // 0x44c7e0
{
	for (int i = 0; i < NUM_CHANS; i++)
		if (chans[i].playing && chans[i].entnum == entnum && chans[i].chan == chan)
			stop(&chans[i]);
}

static void position(channel_t *c)
{
	float org[3], axis[3][3];
	if (!c->attached || !entity_query || !entity_query(c->entnum, org, axis))
		return;
	for (int k = 0; k < 3; k++)
		c->origin[k] = org[k] + axis[0][k] * c->local[0] + axis[1][k] * c->local[1] + axis[2][k] * c->local[2];
}

// the channel's levels from its volume (MSS_Update3DChannel 0x44eea0, MSS_Update2DChannel 0x44f070,
// MSS_UpdateStreamChannel 0x44f100); placed sounds pan by the listener's left (MSS_SpatializeStream
// 0x44c240; ponytail: the same for 3D samples, which Miles' "Fast 2D Positional Audio" pans)
static void levels(channel_t *c)
{
	float vol = c->volume, pan = 0.5f;
	if (is_3d(c->alias->channel)) {
		position(c);
		float d[3], dist = 0, left = 0;
		for (int k = 0; k < 3; k++)
			d[k] = c->origin[k] - listener[k], dist += d[k] * d[k];
		dist = sqrtf(dist);
		for (int k = 0; k < 3 && dist > 0; k++)
			left += listener_axis[1][k] * d[k] / dist;
		vol *= S_Attenuate(dist, lerp(c->blend, c->alias->dist_min, c->alias2->dist_min),
				   lerp(c->blend, c->alias->dist_max, c->alias2->dist_max));
		pan = (1 - left) * 0.5f;
	}
	if (any_masters && c->alias->slave && vol > lerp(c->blend, c->alias->slave_vol, c->alias2->slave_vol))
		vol = lerp(c->blend, c->alias->slave_vol, c->alias2->slave_vol);
	vol *= master * chan_vol[c->chan].cur;
	vol = vol > 1 ? 1 : vol;
	c->send = vol * reverb_send(); // AIL_set_sample_reverb_levels(1, wet): the dry level stays
	// ponytail: a balance law (center = both sides full); Miles' own pan curve isn't known
	c->gain[0] = vol * (pan <= 0.5f ? 1 : 2 * (1 - pan));
	c->gain[1] = vol * (pan >= 0.5f ? 1 : 2 * pan);
}

// MSS_SetChannelInfo 0x44c040 + the start (0x44c980, 0x44cb90, 0x44cf50)
static int start(int i, const snd_alias_t *a, const snd_alias_t *b, float blend, int entnum, const float origin[3],
		 float volume, float pitch, int start_ms)
{
	channel_t *c = &chans[i];
	int rate = c->snd ? c->snd->rate : c->stream->file ? (int)c->stream->mp3.sampleRate : c->stream->wav.rate;
	int frames = c->snd ? c->snd->frames : c->stream->file ? 0 : c->stream->wav.frames;
	c->alias = a, c->alias2 = b, c->blend = blend;
	c->entnum = entnum, c->chan = a->channel, c->volume = volume, c->pitch = pitch;
	c->loop = a->loop;
	c->step = (double)rate * pitch / OUT_RATE;
	c->pos = (double)start_ms * rate / 1000;
	c->attached = 0;
	memcpy(c->origin, origin, sizeof c->origin);
	float org[3], axis[3][3];
	if (is_3d(a->channel) && entnum >= 0 && entnum < NO_ENTITY && entity_query && entity_query(entnum, org, axis)) {
		float d[3] = {origin[0] - org[0], origin[1] - org[1], origin[2] - org[2]};
		for (int k = 0; k < 3; k++)
			c->local[k] = axis[k][0] * d[0] + axis[k][1] * d[1] + axis[k][2] * d[2];
		c->attached = 1;
	}
	Com_DPrintf("play %s (%s) ent %d\n", a->name, a->file, entnum);
	int ms = c->loop ? 0 : (int)(frames * 1000.0 / (rate * pitch));
	c->touch = loop_frame;
	c->end_time = now - start_ms + ms;
	levels(c);
	c->playing = 1;
	return ms;
}

static int start_stream(int i, const snd_alias_t *a, const snd_alias_t *b, float blend, int entnum,
			const float origin[3], float volume, float pitch)
{
	stop(&chans[i]);
	stream_t *s = open_stream(a->file);
	if (!s) {
		Com_Printf("Couldn't play stream 'sound/%s' from alias '%s'\n", a->file, a->name);
		return 0;
	}
	chans[i].snd = s->file ? NULL : &s->wav;
	chans[i].stream = s;
	return start(i, a, b, blend, entnum, origin, volume, pitch, 0);
}

// MSS_ContinueLoopingSound 0x44d250: the loop that plays already on this entity goes on
static int continue_loop(const snd_alias_t *a, const snd_alias_t *b, float blend, int entnum, const float origin[3])
{
	for (int i = 0; i < NUM_CHANS; i++) {
		channel_t *c = &chans[i];
		if (!c->playing || c->entnum != entnum || !c->alias->loop || c->alias->name != a->name || c->alias2->name != b->name)
			continue;
		c->volume = lerp(blend, a->vol_min, b->vol_min) * 0.8f;
		memcpy(c->origin, origin, sizeof c->origin);
		c->touch = loop_frame;
		c->blend = blend;
		return 1;
	}
	return 0;
}

// MSS_PlaySoundAlias_Internal 0x44d670
static int play(const snd_alias_t *a, const snd_alias_t *b, float blend, int entnum, const float origin[3], int start_ms)
{
	if (!active || !a)
		return 0;
	if (is_3d(a->channel)) { // out of reach: not started
		float maxd = lerp(blend, a->dist_max, b->dist_max), d2 = 0;
		for (int k = 0; k < 3; k++)
			d2 += (listener[k] - origin[k]) * (listener[k] - origin[k]);
		if (!(maxd * maxd >= d2))
			return 0;
	}
	if (continue_loop(a, b, blend, entnum, origin))
		return 0;
	if (a->channel)
		stop_entity_channel(entnum, a->channel);
	// MSS_ChoosePitchAndVolume 0x44d5c0
	float vmin = lerp(blend, a->vol_min, b->vol_min), pmin = lerp(blend, a->pitch_min, b->pitch_min);
	float volume = ((lerp(blend, a->vol_max, b->vol_max) - vmin) * ms_rand() * (1 / 32768.0f) + vmin) * 0.8f;
	float pitch = (lerp(blend, a->pitch_max, b->pitch_max) - pmin) * ms_rand() * (1 / 32768.0f) + pmin;
	if (a->type == SND_STREAMED) {
		int i = find_free(FIRST_STREAM + FIRST_FREE_STREAM, NUM_STREAM - FIRST_FREE_STREAM, entnum, a->channel);
		return i < 0 ? 0 : start_stream(i, a, b, blend, entnum, origin, volume, pitch);
	}
	const sound_t *s = load_sound(a->file);
	if (!s) {
		Com_DPrintf("Tried to play sound '%s' from alias '%s', but it was not successfully loaded.\n", a->file, a->name);
		return 0;
	}
	int i = is_3d(a->channel) ? find_free(0, NUM_3D, entnum, a->channel) : find_free(FIRST_2D, NUM_2D, entnum, a->channel);
	if (i < 0)
		return 0;
	chans[i].snd = s;
	return start(i, a, b, blend, entnum, origin, volume, pitch, start_ms);
}

int S_PlayAlias(const snd_alias_t *a, int entnum, const float origin[3], int start_ms)
{
	lock();
	int ms = play(a, a, 0, entnum, origin, start_ms);
	unlock();
	return ms;
}

int S_PlayBlended(const snd_alias_t *a, const snd_alias_t *b, float blend, int entnum, const float origin[3])
{
	if (!a || !b)
		return 0;
	lock();
	int ms = play(a, b, blend, entnum, origin, 0);
	unlock();
	return ms;
}

int S_PlayLocal(const char *name, int set)
{
	return name ? S_PlayAlias(S_PickAlias(name, set), listener_ent, listener, 0) : 0;
}

// ---- music and ambient: stream slots 0 and 1/2, faded in and out (0x44da00, 0x44db90)

static void start_background(const snd_alias_t *a, int slot, int ms)
{
	if (is_3d(a->channel) || a->type != SND_STREAMED) {
		Com_Printf("alias %s sound %s played as an ambient / music track must be a streamed 2D channel ('local')\n",
			   a->name, a->file);
		return;
	}
	float volume = (ms_rand() * (1 / 32768.0f) * (a->vol_max - a->vol_min) + a->vol_min) * 0.8f;
	float pitch = ms_rand() * (1 / 32768.0f) * (a->pitch_max - a->pitch_min) + a->pitch_min;
	channel_t *c = &chans[FIRST_STREAM + slot];
	if (!start_stream(FIRST_STREAM + slot, a, a, 0, NO_ENTITY, listener, volume, pitch))
		return;
	bg[slot].target = c->volume;
	bg[slot].rate = ms <= 0 ? 0 : c->volume / ms;
	if (ms > 0)
		c->volume = 0, levels(c);
}

static void stop_background(int slot, int ms)
{
	channel_t *c = &chans[FIRST_STREAM + slot];
	if (c->playing && ms) {
		if (bg[slot].target > 0)
			bg[slot].rate = -bg[slot].target / ms, bg[slot].target = 0;
	} else
		stop(c);
}

void S_PlayMusic(const snd_alias_t *a)
{
	lock();
	if (active && a && !chans[FIRST_STREAM].playing)
		start_background(a, 0, 0);
	unlock();
}

void S_StopMusic(int fade_ms)
{
	lock();
	stop_background(0, fade_ms);
	unlock();
}

void S_PlayAmbient(const snd_alias_t *a, int fade_ms)
{
	if (!active || !a)
		return;
	lock();
	channel_t *c = &chans[FIRST_STREAM + ambient_slot];
	if (c->playing && c->alias->name == a->name) {
		unlock();
		return;
	}
	if (c->playing && c->alias->file == a->file && c->alias->loop == a->loop && c->alias->pitch_min == a->pitch_min &&
	    c->alias->pitch_max == a->pitch_max && c->alias->channel == a->channel) { // the same track: a new volume
		c->alias = c->alias2 = a;
		float v = (ms_rand() * (1 / 32768.0f) * (a->vol_max - a->vol_min) + a->vol_min) * 0.8f;
		bg[ambient_slot].rate = fade_ms ? (v - bg[ambient_slot].target) / fade_ms : 0;
		bg[ambient_slot].target = v;
	} else {
		stop_background(ambient_slot, fade_ms);
		ambient_slot = 3 - ambient_slot;
		start_background(a, ambient_slot, fade_ms);
	}
	unlock();
}

void S_FadeAll(float target, int ms)
{
	lock();
	fade_target = target;
	fade_rate = target - fade_cur;
	if (ms)
		fade_rate /= ms;
	else if (target == 0)
		S_StopSounds(0);
	unlock();
}

static void reverb_room(int room);
static int room_index(const char *name);
static cvar_t *mss_roomtype, *mss_wetlevel;
static void set_wet(float target, int ms);

void S_FadeChannels(const float vol[SND_NUM_CHANNELS], int ms)
{
	lock();
	for (int k = 0; k < SND_NUM_CHANNELS; k++) {
		chan_vol[k].target = vol[k];
		chan_vol[k].rate = vol[k] - chan_vol[k].cur;
		if (ms)
			chan_vol[k].rate /= ms;
	}
	unlock();
}

void S_StopSounds(int flags)
{
	lock();
	if (!(flags & 1) && mss_roomtype) { // the room from mss_roomtype, the wet level to 0 at once
		reverb_room(room_index(mss_roomtype->string));
		set_wet(0, 0);
	}
	for (int i = 0; i < NUM_CHANS; i++) {
		int slot = i - FIRST_STREAM, stream = slot >= 0 && slot < NUM_STREAM;
		if ((!stream && flags & 8) || (flags & 2 && slot == 0) || (flags & 4 && (slot == 1 || slot == 2)))
			continue;
		stop(&chans[i]);
	}
	unlock();
}

void S_SetListener(int entnum, const float origin[3], const float axis[3][3])
{
	lock();
	listener_ent = entnum;
	memcpy(listener, origin, sizeof listener);
	memcpy(listener_axis, axis, sizeof listener_axis);
	unlock();
}

void S_UpdateLoopingSounds(void)
{
	lock();
	for (int i = 0; i < NUM_CHANS; i++)
		if (chans[i].playing && chans[i].alias->loop && chans[i].touch != loop_frame)
			stop(&chans[i]);
	loop_frame = now;
	unlock();
}

void S_SetEntityQuery(int (*query)(int ent, float origin[3], float axis[3][3])) { entity_query = query; }

void S_Update(void)
{
	if (!active)
		return;
	open_device();
	lock();
	int t = (int)SDL_GetTicks(), msec = t - now;
	now = t;
	// MSS_UpdateMasterVolumes 0x44e890
	if (fade_rate != 0) {
		fade_cur += msec * fade_rate;
		if (fade_rate < 0 ? fade_cur < fade_target : fade_cur > fade_target)
			fade_cur = fade_target, fade_rate = 0;
		if (fade_cur == 0 && fade_rate == 0)
			S_StopSounds(0);
	}
	float v = s_volume ? s_volume->value : 0.8f;
	master = (v > 1 ? 1 : v >= 0 ? v : 0) * fade_cur;
	for (int k = 0; k < SND_NUM_CHANNELS; k++) { // (0x44e890)
		float *c = &chan_vol[k].cur, r = chan_vol[k].rate;
		*c += msec * r;
		if (r >= 0 ? chan_vol[k].target < *c : *c < chan_vol[k].target)
			*c = chan_vol[k].target, chan_vol[k].rate = 0;
	}
	reverb_frame(msec);
	any_masters = 0;
	for (int i = 0; i < NUM_CHANS; i++)
		any_masters |= chans[i].playing && chans[i].alias->master;
	for (int i = 0; i < NUM_CHANS; i++) {
		channel_t *c = &chans[i];
		if (!c->playing) {
			if (c->stream)
				stop(c);
			continue;
		}
		int slot = i - FIRST_STREAM;
		if (slot >= 0 && slot < FIRST_FREE_STREAM) { // MSS_UpdateBackgroundVolume 0x44e7a0
			float nv = msec * bg[slot].rate + c->volume;
			if (bg[slot].rate > 0) {
				if (nv > bg[slot].target)
					nv = bg[slot].target;
			} else if (nv < bg[slot].target) {
				nv = bg[slot].target;
				if (nv == 0) {
					stop(c);
					continue;
				}
			}
			c->volume = nv;
			c->touch = loop_frame;
		}
		levels(c);
	}
	unlock();
}

int S_ActiveChannels(void)
{
	int n = 0;
	for (int i = 0; i < NUM_CHANS; i++)
		n += chans[i].playing;
	return n;
}

// ---- reverb: Miles 6.5's software reverb (mss32.dll), mono in, stereo out over the dry mix.
// A room type (AIL_set_digital_master_room_type 0x21115930, table 0x21155838) sets the master wet
// level, the reverb time, damping and pre-delay (AIL_set_digital_master_reverb 0x2112b0f0); each
// sound sends vol * master wet * the game's wet level (MSS 0x8e0844, faded per ms by setReverb
// 0x44f3c0 / mss_wetlevel 0x44f430). The send waits the pre-delay, then (0x2112ade0): a 2nd order
// Butterworth low pass at damping / 8 of the rate (0x2112ace0), 4 parallel combs (29.7, 37.1, 41.1,
// 43.7 ms, gain 0.001^(delay / time)), 2 allpasses in series (5 and 1.7 ms, gain ~0.7), the second
// writing 0.25 of its input and giving the right side from 0.15. It runs while there were sends in
// the last time + pre-delay + 100 ms (0x34c), frozen otherwise.
// ponytail: Miles adds one mixing buffer of delay before the reverb (its block order); not here

static const struct {
	const char *name;
	float wet, time, damping, predelay;
} rooms[26] = {{"generic", 0, 1.493f, 0.5f, 0.011f},	       {"paddedcell", 0.25f, 0.1f, 0, 0.002f},
	       {"room", 0.417f, 0.4f, 0.666f, 0.003f},	       {"bathroom", 0.75f, 1.499f, 0.166f, 0.011f},
	       {"livingroom", 0.208f, 0.478f, 0, 0.004f},	       {"stoneroom", 0.3f, 2.309f, 0.68f, 0.017f},
	       {"auditorium", 0.403f, 4.279f, 0.5f, 0.03f},	       {"concerthall", 0.5f, 3.961f, 0.5f, 0.029f},
	       {"cave", 0.5f, 2.886f, 1.304f, 0.022f},	       {"arena", 0.361f, 7.284f, 0.332f, 0.03f},
	       {"hangar", 0.5f, 10, 0.3f, 0.03f},		       {"carpetedhallway", 0.153f, 0.259f, 0.55f, 0.03f},
	       {"hallway", 0.361f, 1.493f, 0.5f, 0.011f},	       {"stonecorridor", 0.444f, 2.697f, 0.638f, 0.02f},
	       {"alley", 0.25f, 1.752f, 0.776f, 0.011f},	       {"forest", 0.111f, 3.145f, 0.472f, 0.088f},
	       {"city", 0.111f, 2.767f, 0.224f, 0.011f},	       {"mountains", 0.2f, 0.8f, 0.2f, 0.3f},
	       {"quarry", 0.55f, 3, 0.55f, 0.043f},		       {"plain", 0.12f, 0.8f, 0.18f, 0.1f},
	       {"parkinglot", 0.208f, 1.652f, 1.5f, 0.012f},	       {"sewerpipe", 0.652f, 2.886f, 0.25f, 0.021f},
	       {"underwater", 1, 1.499f, 0.1f, 0.011f},	       {"drugged", 0.875f, 8.392f, 1.388f, 0.011f},
	       {"dizzy", 0.139f, 10, 1.5f, 0.011f},		       {"psychotic", 0.486f, 7.563f, 4, 0.011f}};

#define REV_RING 32768 // pre-delay ring (mountains: 0.3 s)
static const float comb_delay[4] = {0.0297f, 0.0371f, 0.0411f, 0.0437f}, ap_delay[2] = {0.005f, 0.0017f};
static struct {
	int room;
	float wet, target, rate; // the game's wet level
	float room_wet, time, predelay;
	float ring[REV_RING];
	int w, delay;
	float comb[4][2048], ap[2][256], cg[4], ag[2];
	int clen[4], cp[4], alen[2], app[2];
	float c, b1, b2, xs1, xs2, y1, y2;
	int64_t t, active_until; // frames
} rv;

static int room_index(const char *name) // 0x44f340
{
	if (*name >= '0' && *name <= '9') {
		int i = atoi(name);
		if (i >= 0 && i < 26)
			return i;
	} else
		for (int i = 0; i < 26; i++)
			if (!Q_stricmp(name, rooms[i].name))
				return i;
	Com_Printf("roomtype must be an integer from 0 to %i, or one of the following strings:\n", 25);
	for (int i = 0; i < 26; i++)
		Com_Printf("  %s\n", rooms[i].name);
	return 0;
}

static void reverb_room(int room)
{
	rv.room = room;
	rv.room_wet = rooms[room].wet, rv.time = rooms[room].time, rv.predelay = rooms[room].predelay;
	rv.delay = (int)lrintf(rv.predelay * OUT_RATE);
	for (int i = 0; i < 4; i++) {
		rv.clen[i] = (int)lrintf(comb_delay[i] * OUT_RATE);
		rv.cg[i] = (float)pow(0.001, (1 / rv.time) * comb_delay[i]);
	}
	static const float ap_time[2] = {0.0968535f, 0.032924f};
	for (int i = 0; i < 2; i++) {
		rv.alen[i] = (int)lrintf(ap_delay[i] * OUT_RATE);
		rv.ag[i] = (float)pow(0.001, ap_delay[i] / ap_time[i]);
	}
	double k = 1 / tan(rooms[room].damping * 0.39269909), r2 = sqrt(2.0), c = 1 / ((r2 + k) * k + 1);
	rv.c = (float)c, rv.b1 = (float)(2 * (1 - k * k) * c), rv.b2 = (float)((1 - r2 * k + k * k) * c);
}

static void set_wet(float target, int ms)
{
	rv.target = target;
	rv.rate = (target - rv.wet) / (ms < 1 ? 1 : ms);
}

static float reverb_send(void) { return rv.time > 0.0001f ? rv.room_wet * rv.wet : 0; }

void S_SetReverb(const char *room, float wet, int fade_ms)
{
	lock();
	reverb_room(room_index(room));
	set_wet(wet, fade_ms);
	unlock();
}

static void reverb_frame(int msec) // 0x44f430
{
	if (mss_roomtype->modified || mss_wetlevel->modified) {
		mss_roomtype->modified = mss_wetlevel->modified = 0;
		float v = mss_wetlevel->value;
		reverb_room(room_index(mss_roomtype->string));
		set_wet(v > 1 ? 1 : v >= 0 ? v : 0, 0);
	}
	if (rv.rate == 0)
		return;
	rv.wet += msec * rv.rate;
	if (rv.rate >= 0 ? rv.wet >= rv.target : rv.wet <= rv.target)
		rv.wet = rv.target, rv.rate = 0;
}

// one frame's send in, the reverb's left/right added to out
static void reverb(float in, float out[2])
{
	rv.ring[rv.w] = in;
	float x = rv.ring[(rv.w - rv.delay) & (REV_RING - 1)];
	rv.w = (rv.w + 1) & (REV_RING - 1);
	if (in != 0)
		rv.active_until = rv.t + (int64_t)((rv.time + rv.predelay + 0.1f) * OUT_RATE);
	if (rv.t++ >= rv.active_until)
		return;
	float xs = x * rv.c, y = 2 * rv.xs1 + rv.xs2 + xs - rv.y1 * rv.b1 - rv.y2 * rv.b2;
	rv.xs2 = rv.xs1, rv.xs1 = xs, rv.y2 = rv.y1, rv.y1 = y + 1e-10f;
	float sum = 0;
	for (int i = 0; i < 4; i++) {
		float *b = &rv.comb[i][rv.cp[i]], o = *b;
		*b = rv.cg[i] * o + y;
		sum += o;
		rv.cp[i] = rv.cp[i] + 1 < rv.clen[i] ? rv.cp[i] + 1 : 0;
	}
	float *a = &rv.ap[0][rv.app[0]], v = *a, w = rv.ag[0] * v + sum;
	*a = w;
	float u = v - rv.ag[0] * w;
	float *a2 = &rv.ap[1][rv.app[1]], v2 = *a2, w2 = u * 0.25f + rv.ag[1] * v2;
	*a2 = w2;
	out[0] += v2 - w2 * rv.ag[1];
	out[1] += v2 - (u * 0.15f + rv.ag[1] * v2) * rv.ag[1];
	for (int i = 0; i < 2; i++)
		rv.app[i] = rv.app[i] + 1 < rv.alen[i] ? rv.app[i] + 1 : 0;
}

// ---- the mixer

// frame k of the channel's sound (an mp3 stream decodes forward into its buffer); 0 past the end
static int frame(channel_t *c, int64_t k, float out[2])
{
	const int16_t *p;
	int ch;
	if (c->snd) {
		if (k >= c->snd->frames)
			return 0;
		ch = c->snd->channels;
		p = c->snd->pcm + k * ch;
	} else {
		stream_t *s = c->stream;
		ch = s->mp3.channels;
		while (k >= s->start + s->len) {
			if (s->eof)
				return 0;
			int keep = s->len ? 1 : 0; // the last frame stays for the interpolation
			if (keep)
				memcpy(s->buf, s->buf + (s->len - 1) * ch, ch * 2), s->start += s->len - 1;
			int got = (int)drmp3_read_pcm_frames_s16(&s->mp3, MP3_BUF - keep, s->buf + keep * ch);
			s->len = keep + got;
			s->eof = !got;
		}
		p = s->buf + (k < s->start ? 0 : k - s->start) * ch;
	}
	out[0] = p[0];
	out[1] = p[ch - 1];
	return 1;
}

static void rewind_channel(channel_t *c)
{
	stream_t *s = c->stream;
	if (s && s->file) {
		drmp3_seek_to_pcm_frame(&s->mp3, 0);
		s->start = s->len = s->eof = 0;
	}
}

static void mix_channel(channel_t *c, float (*acc)[2], float *send, int n)
{
	for (int i = 0; i < n; i++) {
		int64_t k = (int64_t)c->pos;
		float a[2], b[2], f = (float)(c->pos - k);
		if (!frame(c, k, a)) {
			if (!c->loop || k == 0) {
				c->playing = 0;
				return;
			}
			c->pos -= k, k = 0; // looped: from the start (ponytail: no blend across the seam)
			rewind_channel(c);
			if (!frame(c, 0, a)) {
				c->playing = 0;
				return;
			}
		}
		if (!frame(c, k + 1, b))
			memcpy(b, a, sizeof b);
		float l = a[0] + (b[0] - a[0]) * f, r = a[1] + (b[1] - a[1]) * f;
		acc[i][0] += l * c->gain[0];
		acc[i][1] += r * c->gain[1];
		if (send)
			send[i] += (l + r) * 0.5f * c->send;
		c->pos += c->step;
	}
}

void S_Mix(int16_t *out, int frames)
{
	static float acc[512][2], send[512];
	while (frames > 0) {
		int n = frames < 512 ? frames : 512;
		memset(acc, 0, sizeof acc);
		memset(send, 0, sizeof send);
		int sends = 0;
		for (int i = 0; i < NUM_CHANS; i++)
			if (chans[i].playing) {
				sends |= chans[i].send > 0;
				mix_channel(&chans[i], acc, chans[i].send > 0 ? send : NULL, n);
			}
		if (sends || rv.t < rv.active_until)
			for (int i = 0; i < n; i++)
				reverb(send[i], acc[i]);
		for (int i = 0; i < n; i++)
			for (int k = 0; k < 2; k++) {
				float v = acc[i][k];
				*out++ = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
			}
		frames -= n;
	}
}

static void SDLCALL feed(void *user, SDL_AudioStream *s, int additional, int total)
{
	(void)user, (void)total;
	int16_t buf[1024 * 2];
	for (int frames = additional / 4; frames > 0;) {
		int n = frames < 1024 ? frames : 1024;
		S_Mix(buf, n);
		SDL_PutAudioStreamData(s, buf, n * 4);
		frames -= n;
	}
}

// ---- startup

static void S_Play_f(void) // a debugging aid: `snd_play <alias>` at the listener
{
	if (Cmd_Argc() > 1 && !S_PlayLocal(Cmd_Argv(1), SND_GAME))
		S_PlayLocal(Cmd_Argv(1), SND_MENU);
}

void S_Init(void)
{
	s_volume = Cvar_Get("mss_volume", "0.8", CVAR_ARCHIVE);
	mss_roomtype = Cvar_Get("mss_roomtype", "0", CVAR_CHEAT);
	mss_wetlevel = Cvar_Get("mss_wetlevel", "0", CVAR_CHEAT);
	for (int k = 0; k < SND_NUM_CHANNELS; k++)
		chan_vol[k].cur = chan_vol[k].target = 1;
	reverb_room(0);
	Cmd_AddCommand("snd_play", S_Play_f);
	active = 1;
}

static void open_device(void)
{
	static int tried;
	if (tried)
		return;
	tried = 1;
	if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
		Com_Printf("couldn't initialize audio: %s\n", SDL_GetError());
		return;
	}
	SDL_AudioSpec spec = {SDL_AUDIO_S16, 2, OUT_RATE};
	SDL_AudioStream *s = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, feed, NULL);
	if (!s) {
		Com_Printf("couldn't open the audio device: %s\n", SDL_GetError());
		return;
	}
	dev = s;
	SDL_ResumeAudioStreamDevice(dev);
	Com_Printf("sound: %s, 44 kHz 16 bit stereo\n", SDL_GetCurrentAudioDriver());
}

void S_Shutdown(void)
{
	if (dev)
		SDL_DestroyAudioStream(dev);
	dev = NULL;
	stop_all();
	active = 0;
}
