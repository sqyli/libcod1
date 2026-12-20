// libcod1 engine: shared definitions (64-bit and 32-bit clean)
#pragma once
struct SDL_IOStream; // SDL_iostream.h
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <SDL3/SDL_stdinc.h>

#define MAX_STRING_CHARS 1024
#define MAX_INFO_STRING 1024
#define BIG_INFO_STRING 8192
#define MAX_STRING_TOKENS 1024
#define MAX_TOKEN_CHARS 1024
#define MAX_OSPATH 4096
#define MAX_QPATH 64

#define PRINTF(f, a) __attribute__((format(gnu_printf, f, a))) // C99 formats on MinGW too (__USE_MINGW_ANSI_STDIO)

// common.c
void Com_Printf(const char *fmt, ...) PRINTF(1, 2);
void Com_DPrintf(const char *fmt, ...) PRINTF(1, 2);
void Com_BeginRedirect(char *buf, int size, void (*flush)(const char *));
void Com_EndRedirect(void);
void Com_LogPrintf(const char *fmt, ...) PRINTF(1, 2); // stdout and the log file only, not the console (debug logs)
extern char com_errorText[4096];
void Com_SetErrorJump(jmp_buf *j);
void Com_ErrorHandled(void);
int Com_ErrorEntered(void); // while an error is being handled (com_errorEntered)
void Scr_AbortRuns(void); // scr_vm.c
__attribute__((noreturn)) void Com_Error(const char *fmt, ...) PRINTF(1, 2);
int Com_Init(int argc, char **argv); // the number of +commands queued (not +set)
int Com_IsSingleplayer(void);
void *Z_Malloc(size_t n); // zeroed, never fails
char *CopyString(const char *s);
const char *Q_MsvcFloat(double v, int prec, int g); // MSVC's %.<prec>f (g 0) / %.<prec>g (g 1) text
// ASCII case only, byte strings (SDL_strcasecmp folds Unicode and reads invalid UTF-8 as U+FFFD:
// Latin-1 names would compare equal)
int Q_stricmp(const char *a, const char *b);
int Q_stricmpn(const char *a, const char *b, int n);
uint64_t Sys_Micros(void); // a monotonic clock
void Q_CleanStr(char *s); // color codes and control characters out, in place
const char *Com_Parse(const char **p); // the next token (static buffer)
const char *Info_ValueForKey(const char *info, const char *key); // static buffer, "" when missing
int Com_HashKey(const char *s, int maxlen);
// the exe's CRT rand (MSVC: seed * 214013 + 2531011, bits 16-30; seed 1 until Com_SRand): the
// server's draws (spawn seed, checksum feed, loose files, challenges, test clients) share it
void Com_SRand(unsigned seed);
int Com_Rand(void);
void Info_RemoveKey(char *s, const char *key);
int Info_NextPair(const char **p, char *key, char *value); // the next pair (BIG_INFO_STRING each); 0 at the end
void Info_SetValueForKey(char *s, const char *key, const char *value); // s holds MAX_INFO_STRING
// a case-insensitive name -> pointer table (open addressing, grows, never shrinks); zeroed = empty
typedef struct {
	struct nametab_slot *slots;
	int cap, count;
} nametab_t;
void *NameTab_Find(const nametab_t *t, const char *name); // NULL when missing
void NameTab_Add(nametab_t *t, const char *name, void *p);  // name not in it yet
void NameTab_Clear(nametab_t *t);
// a small cache in front of a name lookup, by the name's pointer (confirmed by its text: a pointer can
// come back with other text): most per-frame lookups pass the same strings
typedef struct {
	struct { const char *ptr; int tag; char name[64]; void *p; } e[256];
} namecache_t;
void *NameCache_Find(const namecache_t *c, const char *name, int tag); // NULL when not there
void NameCache_Add(namecache_t *c, const char *name, int tag, void *p);
void NameCache_Clear(namecache_t *c);

// cvar.c
enum {
	CVAR_ARCHIVE = 1,
	CVAR_USERINFO = 2,
	CVAR_SERVERINFO = 4,
	CVAR_SYSTEMINFO = 8,
	CVAR_INIT = 16,
	CVAR_LATCH = 32,
	CVAR_ROM = 64,
	CVAR_USER_CREATED = 128,
	CVAR_TEMP = 256,
	CVAR_CHEAT = 512,
	CVAR_NORESTART = 1024,
	CVAR_CONFIGSTRING = 2048, // the server lists it in configstrings 140+ (names) / 204+ (values)
};

typedef struct cvar_s {
	char *name;
	char *string;
	char *reset_string;   // default from code (or first set)
	char *latched_string; // applied at the next restart
	int flags;
	int modified;
	int modification_count; // every change (the game's vmCvar_t polls it)
	float value;
	int integer;
	struct cvar_s *next, *hash_next;
} cvar_t;

void Cvar_Init(void);
cvar_t *Cvar_Get(const char *name, const char *value, int flags);
void Com_SetRecommended(int restart); // configure_mp.csv's settings for this machine (0x436db0)
cvar_t *Cvar_Find(const char *name);
cvar_t *Cvar_Set(const char *name, const char *value);
cvar_t *Cvar_Set2(const char *name, const char *value, int force);
void Cvar_SetValue(const char *name, float value);
const char *Cvar_VariableString(const char *name);
float Cvar_VariableValue(const char *name);
int Cvar_VariableIntegerValue(const char *name);
int Cvar_Command(void); // console line was "name [value]"
cvar_t *Cvar_First(void); // the list, sorted
const char *Cvar_InfoString(int bit); // "\\name\\value" of the cvars with that flag, newest first (0x43a5f0)
void Cvar_WriteVariables(struct SDL_IOStream *f);
void Cvar_WriteDefaults(struct SDL_IOStream *f); // "set <name> "<default>"" (0x43a1b0)
extern int cvar_modified_flags; // the flags of every cvar changed since cleared (Com_Frame writes the config on CVAR_ARCHIVE)
void Com_WriteConfiguration(void); // config_mp.cfg (config.cfg in SP) when an archived cvar changed
void Cvar_CommandCompletion(void (*callback)(const char *)); // every cvar's name, newest first
void Cvar_SetCheatState(void); // the cheat cvars back to their defaults

// cmd.c
typedef void (*xcommand_t)(void);
void Cmd_Init(void);
void Cbuf_AddText(const char *text);
const char *SurfaceTypeToName(int s); // a surface type's name ("default", "bark", ...)
void UI_Qsort(int *a, int n, int (*cmp)(const void *, const void *)); // MSVC 7.1's qsort (the UI module's 0x4001a230)
void Cbuf_InsertText(const char *text);
void Cbuf_Execute(void);
int Cbuf_Waiting(void); // a "wait" is pending
void Cmd_AddCommand(const char *name, xcommand_t fn);
void Cmd_RemoveCommand(const char *name);
void Cmd_CommandCompletion(void (*callback)(const char *)); // every command's name, newest first
void Cmd_TokenizeString(const char *text);
int Cmd_Argc(void);
const char *Cmd_Argv(int i);
const char *Cmd_Args(void);	   // everything after argv[0]
const char *Cmd_ArgsFrom(int i);
void Cmd_ExecuteString(const char *text);
// the client's CL_ForwardCommandToServer for commands nobody knows; 1: sent (NULL: none)
extern int (*Cmd_Forward)(const char *text);

// files.c
void FS_Init(void);
void FS_SetLanguagesAvailable(void);
int FS_ReadFile(const char *path, void **buffer); // -1 if missing; buffer NUL-terminated
extern int fs_reads; // files read so far, the last one
extern char fs_last_read[];
void FS_FreeFile(void *buffer);
// written lines handed to the system (a crash keeps them), no disk sync: SDL_FlushIO fdatasyncs, up
// to hundreds of ms per line on btrfs (frame hitches with debug logging, g_logsync)
void FS_FlushIO(struct SDL_IOStream *io);
int FS_FileExists(const char *path);
char **FS_ListFiles(const char *dir, const char *ext, int *count); // NULL-terminated; FS_FreeFileList
char **FS_ListDownloadedFiles(const char *dir, const char *ext, int *count); // in the downloaded paks in use only
void FS_FreeFileList(char **list);
int FS_GetModList(char *buf, int size); // "name\0description\0" pairs; the count
const char *FS_Language(void); // "english", ... (localization.txt)
// pure servers and downloads
enum { REF_GENERAL, REF_UI, REF_CGAME, REF_GAME }; // why a pak is referenced
unsigned Com_BlockChecksum(const void *data, int len, const int *key); // MD4, digest words xor-ed
void FS_ClearPakReferences(int all); // 0: only the cgame's and the UI's
const char *FS_ReferencedPakPureChecksums(int feed); // the "cp" arguments
const char *FS_LoadedPakChecksums(void); // the search path's paks (the server's sv_referencedPaks)
const char *FS_LoadedPakNames(void);
enum { PURE_CHECKSUMS, PURE_NAMES, PURE_SUMS };
const char *FS_PurePaks(int what, int feed); // a pure server's sv_paks / sv_pakNames / the cp sums
int FS_FileIsInPAK(const char *path, int feed, int *sum); // its pak's pure checksum
struct SDL_IOStream *FS_SV_OpenPak(const char *name, int *size); // a loaded pak by "<game>/<name>.pk3", NULL: none
int FS_IdPak(const char *name); // "main/pak6": a stock pak
void FS_PureServerSetLoadedPaks(const char *sums); // sv_paks; "" = not pure
void FS_PureServerSetReferencedPaks(const char *sums, const char *names);
int FS_ComparePaks(char *out, int size, int dlstring); // 1: referenced paks are missing
void FS_Restart(void);
int FS_PakGeneration(void); // changes when the visible paks may have (downloads a server references)
struct SDL_IOStream *FS_HomeOpenWrite(const char *name); // under fs_homepath, directories created
struct SDL_IOStream *FS_GameOpenWrite(const char *name); // under fs_homepath/<fs_game or main> (FS_FOpenFileWrite)
struct SDL_IOStream *FS_GameOpenMode(const char *name, const char *mode); // same, any SDL_IOFromFile mode ("ab")
int FS_HomeRename(const char *from, const char *to);
