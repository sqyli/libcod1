// libcod1 engine: sound (snd.c). Our replacement for what the original drives through Miles
// (CoDMP.exe MSS_* 0x44b930..0x451960) and its alias tables (Com_*SoundAlias* 0x432a20..0x434280).
#pragma once
#include <stdint.h>

// alias sets (Com_LoadSoundAliases' sources): the menus' ("menu"), the game's (the map's name)
enum { SND_MENU, SND_GAME, SND_SETS };
// alias channels, also the replacement priority (a sound takes only channels <= its own)
enum { SND_AUTO, SND_CMENU, SND_WEAPON, SND_VOICE, SND_ITEM, SND_BODY, SND_LOCAL, SND_MUSIC, SND_ANNOUNCER,
       SND_SHELLSHOCK, SND_NUM_CHANNELS };
enum { SND_LOADED = 1, SND_STREAMED };

typedef struct sound_s {
	int16_t *pcm; // frames * channels
	int frames, channels, rate;
} sound_t;

typedef struct snd_alias_s {
	const char *name; // shared by the alias' variants (one pointer per name)
	const char *file, *subtitle;
	const sound_t *sound; // SND_LOADED
	int sequence, pick;
	float vol_min, vol_max, pitch_min, pitch_max, dist_min, dist_max;
	int channel, type, loop, master, slave, stream_found;
	float slave_vol, probability;
	struct snd_alias_s *hash_next;
} snd_alias_t;

void S_Init(void); // the device (none with r_headless / without SDL audio: everything still runs)
void S_Shutdown(void);
void S_Update(void); // once a frame (MSS_Update 0x44f920): fades, volumes, positions

// aliases: soundaliases/*.csv rows whose loadspec takes `name` ("menu", or a map: "maps/mp/x.bsp")
void S_LoadAliases(const char *name, int set);
void S_UnloadAliases(int set);
// the parse and table build alone (files[i] named names[i]); returns the alias count
int S_BuildAliases(int set, const char *name, int n, const char *const *names, const char *const *texts);
const snd_alias_t *S_FindAlias(const char *name, int set); // Com_FindSoundAlias 0x432a80
const snd_alias_t *S_PickAlias(const char *name, int set); // a variant by probability (0x434160)
int S_AliasCount(int set);
const snd_alias_t *S_Alias(int set, int i); // the table in sorted order

// playing; entnum 1024 = none. Return the length in ms (0 looping or not played)
int S_PlayAlias(const snd_alias_t *a, int entnum, const float origin[3], int start_ms); // MSS_PlaySoundAlias 0x44d7d0
int S_PlayBlended(const snd_alias_t *a, const snd_alias_t *b, float blend, int entnum, const float origin[3]);
int S_PlayLocal(const char *name, int set); // at the listener (MSS_PlayLocalSoundAlias 0x44d9c0)
void S_PlayMusic(const snd_alias_t *a);	    // stream slot 0 unless busy (0x44dc40)
void S_StopMusic(int fade_ms);
void S_PlayAmbient(const snd_alias_t *a, int fade_ms); // slots 2/3, cross-faded (0x44dc80)
void S_FadeAll(float target, int ms);		      // 0x44e0f0
void S_StopSounds(int flags); // 0x44fa40: 1 keeps the reverb, 2 the music, 4 the ambient, 8 the streams only
void S_FadeChannels(const float vol[SND_NUM_CHANNELS], int ms); // per alias channel (MSS_FadeSelectSounds 0x44e140)
// Miles' room type (a name or 0..25) and wet level, faded over fade_ms (MSS_SetReverb 0x44f3c0)
void S_SetReverb(const char *room, float wet, int fade_ms);
void S_SetListener(int entnum, const float origin[3], const float axis[3][3]); // forward, left, up
void S_UpdateLoopingSounds(void); // looping sounds not played again since the last call stop (0x44e600)
// where entity ent is now (the cgame's callback the original asks): 0 if unknown
void S_SetEntityQuery(int (*query)(int ent, float origin[3], float axis[3][3]));

float S_Attenuate(float dist, float min, float max); // MSS_Attenuate 0x44be80
void S_Seed(unsigned seed);			      // the MSVC rand() the picks and ranges use
int S_LoadWav(const void *data, int len, sound_t *out); // SDL's loader (PCM, ADPCM) to 16 bit; 0 if not
void S_Mix(int16_t *out, int frames); // stereo at 44.1 kHz (the device's callback; tests call it)
int S_ActiveChannels(void);
