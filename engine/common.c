// libcod1 engine: printing, errors, startup
#include "common.h"
#include "con.h"
#include "keys.h"
#include <SDL3/SDL.h>
#include <ctype.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <SDL3/SDL_iostream.h>
#include <SDL3/SDL_time.h>
#include <SDL3/SDL_timer.h>

static int singleplayer;

// stdout and LIBCOD1_LOG=<file>; debug lines (Com_LogPrintf) only to
// the file when there is one: a terminal slow to read blocked the game's frames for up to 2 s
static void log_print(const char *s, int debug)
{
	static SDL_IOStream *log;
	static int opened;
	if (!opened) {
		opened = 1;
		const char *path = getenv("LIBCOD1_LOG");
		SDL_Time now;
		SDL_DateTime t;
		if (path && *path && (log = SDL_IOFromFile(path, "w")) && SDL_GetCurrentTime(&now) && SDL_TimeToDateTime(now, &t, true))
			SDL_IOprintf(log, "libcod1 log, %04d-%02d-%02d %02d:%02d:%02d\n", t.year, t.month, t.day, t.hour, t.minute, t.second);
	}
	if (!debug || !log) {
		fputs(s, stdout);
		fflush(stdout);
	}
	if (log) {
		SDL_WriteIO(log, s, strlen(s));
		FS_FlushIO(log);
	}
}

static char *rd_buf;
static int rd_size;
static void (*rd_flush)(const char *);

// prints go into buf (flushed when full and at the end) instead of the console (rcon, 0x45a6fb)
void Com_BeginRedirect(char *buf, int size, void (*flush)(const char *))
{
	rd_buf = buf, rd_size = size, rd_flush = flush;
	*buf = 0;
}

void Com_EndRedirect(void)
{
	if (rd_flush)
		rd_flush(rd_buf);
	rd_buf = NULL, rd_size = 0, rd_flush = NULL;
}

void Com_Printf(const char *fmt, ...)
{
	char s[4096];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(s, sizeof s, fmt, ap);
	va_end(ap);
	static SDL_Mutex *lock; // the renderer's load workers print too (bad files); recursive
	static SDL_SpinLock init;
	if (!lock) {
		SDL_LockSpinlock(&init);
		if (!lock)
			lock = SDL_CreateMutex();
		SDL_UnlockSpinlock(&init);
	}
	SDL_LockMutex(lock);
	if (rd_buf) {
		if ((int)(strlen(rd_buf) + strlen(s)) > rd_size - 1) {
			rd_flush(rd_buf);
			*rd_buf = 0;
		}
		strncat(rd_buf, s, (size_t)rd_size - strlen(rd_buf) - 1);
	} else {
		log_print(s, 0);
#ifndef DEDICATED
		Con_Print(s);
#endif
	}
	SDL_UnlockMutex(lock);
}

void Com_LogPrintf(const char *fmt, ...)
{
	char s[4096];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(s, sizeof s, fmt, ap);
	va_end(ap);
	log_print(s, 1);
}

void Com_DPrintf(const char *fmt, ...)
{
	if (!Cvar_VariableIntegerValue("developer"))
		return;
	char s[4096];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(s, sizeof s, fmt, ap);
	va_end(ap);
	Com_Printf("%s", s);
}

// Com_Error 0x435ad0: an error drops back to the frame loop (its recovery point, Com_SetErrorJump)
// with the message in com_errorText; before the loop, again while handling one (0x463050 "recursive
// error after") or the 4th within 100 ms each (0x435c3f: fatal): the process ends
static jmp_buf *error_jump;
static int error_entered, error_burst, error_last;
char com_errorText[4096];

void Com_SetErrorJump(jmp_buf *j) { error_jump = j; }
void Com_ErrorHandled(void) { error_entered = 0; }
int Com_ErrorEntered(void) { return error_entered; }

void Com_Error(const char *fmt, ...)
{
	char msg[4096];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(msg, sizeof msg, fmt, ap);
	va_end(ap);
	if (error_entered) {
		fprintf(stderr, "ERROR: recursive error after: %s\n", com_errorText);
		exit(1);
	}
	memcpy(com_errorText, msg, sizeof msg);
	int now = (int)SDL_GetTicks();
	error_burst = now - error_last < 100 ? error_burst + 1 : 0;
	error_last = now;
	if (!error_jump || error_burst > 3) {
		fprintf(stderr, "ERROR: %s\n", msg);
		exit(1);
	}
	error_entered = 1;
	longjmp(*error_jump, 1);
}

void *Z_Malloc(size_t n)
{
	void *p = calloc(1, n ? n : 1);
	if (!p)
		Com_Error("Z_Malloc: out of memory (%zu bytes)", n);
	return p;
}

char *CopyString(const char *s)
{
	size_t n = strlen(s) + 1;
	return memcpy(Z_Malloc(n), s, n);
}

int Q_stricmpn(const char *a, const char *b, int n)
{
	for (; n-- > 0; a++, b++) {
		int ca = tolower((unsigned char)*a), cb = tolower((unsigned char)*b);
		if (ca != cb)
			return ca < cb ? -1 : 1;
		if (!ca)
			return 0;
	}
	return 0;
}

int Q_stricmp(const char *a, const char *b) { return Q_stricmpn(a, b, 0x7fffffff); }

// MSVC 7.1's float printing (_cftof, _cftog over _fltout2): the value's first 17 significant
// digits, rounded on the first dropped digit, half up: glibc rounds the exact value, ties to even
// (144.125 as %.2f: 144.13 there, 144.12 here). %g: prec significant digits (0: 1), exponential
// below 1e-4 or from 10^prec, three exponent digits (1e-005), trailing zeros off. prec: %f's
// decimals or %g's digits; g: %g. Eight results in turn. Not finite: glibc's text (ponytail: MSVC
// prints 1.#INF00, 1.#QNAN0).
const char *Q_MsvcFloat(double v, int prec, int g)
{
	static char bufs[8][352];
	static int turn;
	char *out = bufs[turn++ & 7], e[40], d[400];
	if (!isfinite(v) || v == 0 || prec > 40) {
		snprintf(out, sizeof bufs[0], g ? "%.*g" : "%.*f", prec, v);
		return out;
	}
	snprintf(e, sizeof e, "%.16e", v); // [-]d.dddddddddddddddde[+-]x: correctly rounded to 17 digits
	int neg = e[0] == '-', n = 0;
	const char *p = e + neg;
	for (; *p != 'e'; p++)
		if (*p != '.')
			d[n++] = *p;
	int point = atoi(p + 1) + 1; // the value is 0.d * 10^point
	if (g && prec == 0)
		prec = 1;
	int keep = g ? prec : point + prec;
	if (keep < 0)
		n = 0;
	else if (keep < n) { // _fptostr: round on the first dropped digit
		int up = d[keep] >= '5';
		n = keep;
		for (int i = n - 1; up && i >= 0; i--)
			if (d[i] == '9')
				d[i] = '0';
			else
				d[i]++, up = 0;
		if (up) { // 9.99 -> 10.0
			memmove(d + 1, d, (size_t)n);
			d[0] = '1', n++, point++;
			if (g)
				n--;
		}
	}
	char *o = out;
	if (neg)
		*o++ = '-';
#define DIG(i) ((i) >= 0 && (i) < n ? d[i] : '0')
	if (g && (point - 1 < -4 || point - 1 >= prec)) {
		*o++ = DIG(0);
		int last = prec - 1;
		while (last > 0 && DIG(last) == '0')
			last--;
		if (last > 0)
			*o++ = '.';
		for (int i = 1; i <= last; i++)
			*o++ = DIG(i);
		sprintf(o, "e%c%03d", point - 1 < 0 ? '-' : '+', abs(point - 1));
		return out;
	}
	int decimals = g ? prec - point : prec;
	if (point <= 0)
		*o++ = '0';
	for (int i = 0; i < point; i++)
		*o++ = DIG(i);
	if (decimals > 0) {
		*o++ = '.';
		for (int f = 0; f < decimals; f++)
			*o++ = DIG(point + f);
		if (g) { // %g without '#': trailing zeros and a bare point off
			while (o[-1] == '0')
				o--;
			if (o[-1] == '.')
				o--;
		}
	}
	*o = 0;
#undef DIG
	return out;
}

struct nametab_slot {
	unsigned hash;
	char *name; // NULL: free
	void *p;
};

static unsigned name_hash(const char *s) // FNV-1a over the lower case
{
	unsigned h = 2166136261u;
	for (; *s; s++)
		h = (h ^ (unsigned)tolower((unsigned char)*s)) * 16777619u;
	return h;
}

void *NameTab_Find(const nametab_t *t, const char *name)
{
	if (!t->cap)
		return NULL;
	unsigned h = name_hash(name);
	for (int i = h & (t->cap - 1);; i = (i + 1) & (t->cap - 1)) {
		const struct nametab_slot *s = &t->slots[i];
		if (!s->name)
			return NULL;
		if (s->hash == h && !Q_stricmp(s->name, name))
			return s->p;
	}
}

static void nametab_put(nametab_t *t, unsigned h, char *name, void *p)
{
	int i = h & (t->cap - 1);
	while (t->slots[i].name)
		i = (i + 1) & (t->cap - 1);
	t->slots[i] = (struct nametab_slot){h, name, p};
	t->count++;
}

void NameTab_Add(nametab_t *t, const char *name, void *p)
{
	if ((t->count + 1) * 2 > t->cap) { // at most half full
		nametab_t g = {Z_Malloc((t->cap ? t->cap * 2 : 64) * sizeof *t->slots), t->cap ? t->cap * 2 : 64, 0};
		for (int i = 0; i < t->cap; i++)
			if (t->slots[i].name)
				nametab_put(&g, t->slots[i].hash, t->slots[i].name, t->slots[i].p);
		free(t->slots);
		*t = g;
	}
	nametab_put(t, name_hash(name), CopyString(name), p);
}

static unsigned namecache_slot(const char *name, int tag)
{
	uint64_t h = (uint64_t)(uintptr_t)name * 0x9E3779B97F4A7C15ull; // the pointer's bits mixed
	return (unsigned)((h >> 40) ^ (unsigned)tag) & 255;
}

void *NameCache_Find(const namecache_t *c, const char *name, int tag)
{
	const typeof(c->e[0]) *e = &c->e[namecache_slot(name, tag)];
	return e->ptr == name && e->tag == tag && !strcmp(e->name, name) ? e->p : NULL;
}

void NameCache_Add(namecache_t *c, const char *name, int tag, void *p)
{
	if (strlen(name) >= sizeof c->e[0].name)
		return;
	typeof(c->e[0]) *e = &c->e[namecache_slot(name, tag)];
	e->ptr = name, e->tag = tag, e->p = p;
	strcpy(e->name, name);
}

void NameCache_Clear(namecache_t *c) { memset(c, 0, sizeof *c); }

void NameTab_Clear(nametab_t *t)
{
	for (int i = 0; i < t->cap; i++)
		free(t->slots[i].name);
	free(t->slots);
	*t = (nametab_t){0};
}

uint64_t Sys_Micros(void) { return SDL_GetTicksNS() / 1000; }

int Com_IsSingleplayer(void) { return singleplayer; }

static int fully_initialized; // the startup configs ran: from now on the config may be written

// Com_WriteConfigToFile 0x437c20: binds then archived cvars; defaults: 0x437c70
static void write_config(const char *name, int defaults)
{
	SDL_IOStream *f = FS_GameOpenWrite(name);
	if (!f) {
		Com_Printf("Couldn't write %s.\n", name);
		return;
	}
	SDL_IOprintf(f, "// generated by Call of Duty, do not modify\n");
	if (defaults)
		Cvar_WriteDefaults(f);
	else {
#ifndef DEDICATED
		Key_WriteBindings(f);
#endif
		Cvar_WriteVariables(f);
	}
	SDL_CloseIO(f);
}

void Com_WriteConfiguration(void)
{
	if (!fully_initialized || !(cvar_modified_flags & CVAR_ARCHIVE))
		return;
	cvar_modified_flags &= ~CVAR_ARCHIVE;
	write_config(singleplayer ? "config.cfg" : "config_mp.cfg", 0);
}

static void write_config_f(int defaults)
{
	if (Cmd_Argc() != 2) {
		Com_Printf("Usage: %s <filename>\n", defaults ? "writedefaults" : "writeconfig");
		return;
	}
	char name[MAX_QPATH];
	SDL_strlcpy(name, Cmd_Argv(1), sizeof name - 4);
	const char *slash = strrchr(name, '/'), *dot = strrchr(name, '.');
	if (!dot || (slash && dot < slash)) // COM_DefaultExtension
		strcat(name, ".cfg");
	Com_Printf("Writing %s.\n", name);
	write_config(name, defaults);
}

static void Com_WriteConfig_f(void) { write_config_f(0); }
static void Com_WriteDefaults_f(void) { write_config_f(1); }

// ---- command line: "+set a b +map x" -> one line per "+", quotes respected

#define MAX_CONSOLE_LINES 32
static char *console_lines[MAX_CONSOLE_LINES];
static int num_console_lines;

static void parse_command_line(char *line)
{
	int inq = 0;
	console_lines[0] = line;
	num_console_lines = 1;
	for (; *line; line++) {
		if (*line == '"')
			inq = !inq;
		if ((*line == '+' && !inq) || *line == '\n' || *line == '\r') {
			if (num_console_lines == MAX_CONSOLE_LINES)
				return;
			console_lines[num_console_lines++] = line + 1;
			*line = 0;
		}
	}
}

// "+set name value" lines run before the filesystem/configs (fs_*) and again after them
static void startup_variable(const char *match)
{
	for (int i = 0; i < num_console_lines; i++) {
		Cmd_TokenizeString(console_lines[i]);
		if (strcmp(Cmd_Argv(0), "set") || (match && strcmp(Cmd_Argv(1), match)))
			continue;
		Cvar_Set(Cmd_Argv(1), Cmd_Argv(2));
	}
}

static int add_startup_commands(void)
{
	int n = 0;
	for (int i = 0; i < num_console_lines; i++) {
		if (!console_lines[i][0] || !Q_stricmpn(console_lines[i], "set", 3))
			continue;
		Cbuf_AddText(console_lines[i]);
		Cbuf_AddText("\n");
		n++;
	}
	return n;
}

// one CSV field (Com_ParseCSV 0x449c10: commas, "quoted" with "" for a quote) from *p, stopping at
// the end of the line; *p NULL at the end of the file
static const char *csv_field(const char **p, int *eol)
{
	static char out[1024];
	const char *s = *p;
	int n = 0, quoted = *s == '"';
	if (quoted)
		s++;
	for (; *s; s++) {
		if (quoted && *s == '"' && s[1] == '"')
			s++;
		else if (quoted && *s == '"') {
			quoted = 0;
			continue;
		} else if (!quoted && (*s == ',' || *s == '\n' || *s == '\r'))
			break;
		if (n < (int)sizeof out - 1)
			out[n++] = *s;
	}
	out[n] = 0;
	*eol = *s != ',';
	if (*s == ',')
		s++;
	else {
		while (*s == '\r' || *s == '\n') // (blank lines run together)
			s++;
	}
	*p = *s ? s : NULL;
	return out;
}

// Com_SetRecommended 0x436db0 (setRecommended; the first start): configure_mp.csv's rows ("cpu mhz",
// "sys mb", "vid mb", then cvars) against the machine; the last row not above it in any column
// wins unless an earlier one matched exactly; its values archived. ponytail: SDL tells no CPU
// MHz or video memory: both count as above the table (any machine from the last 15 years)
void Com_SetRecommended(int restart)
{
	char *buf;
	int len = FS_ReadFile("configure_mp.csv", (void **)&buf);
	if (len < 0) {
		Com_Printf("couldn't load configure_mp.csv\n");
		return;
	}
	Com_Printf("========= autoconfigure\n");
	int ram = SDL_GetSystemRAM();
	double mcpu = 1e30;
	long msys = ram < 128 ? 128 : ram + 8, mvid = 0x7fffffff;
	static char names[256][128], values[256][256], best[256][256];
	int ncols = 0, header = 0, eol;
	double bcpu = -1;
	long bsys = 0, bvid = 0;
	for (const char *p = buf; p;) {
		const char *f = csv_field(&p, &eol);
		if (!*f || *f == '#') { // a comment or blank line
			while (p && !eol)
				csv_field(&p, &eol);
			continue;
		}
		if (!header) { // cpu mhz, sys mb, vid mb, cvar names
			header = 1;
			for (int c = 0; !eol && p; c++) {
				f = csv_field(&p, &eol);
				if (c >= 2 && ncols < 256)
					SDL_strlcpy(names[ncols++], f, sizeof names[0]);
			}
			continue;
		}
		double cpu = atof(f);
		long sys = p ? atol(csv_field(&p, &eol)) : 0, vid = p && !eol ? atol(csv_field(&p, &eol)) : 0;
		for (int c = 0; c < ncols; c++)
			SDL_strlcpy(values[c], p && !eol ? csv_field(&p, &eol) : "", sizeof values[0]);
		while (p && !eol)
			csv_field(&p, &eol);
		if (cpu <= mcpu && sys <= msys && vid <= mvid &&
		    (bcpu < mcpu || (bcpu == mcpu && (bvid < mvid || (bvid == mvid && bsys < msys))))) {
			bcpu = cpu, bsys = sys, bvid = vid;
			memcpy(best, values, sizeof best);
		}
	}
	unsigned sum = 0; // the file's hash (0x437470): sys_configSum, for a changed table
	for (int i = 0; i < len; i++)
		sum = sum * 31337 + (unsigned)(int)(signed char)buf[i];
	FS_FreeFile(buf);
	if (bcpu < 0 || !bsys || !bvid) {
		Com_Printf("configure_mp.csv: no configuration for this machine\n");
		return;
	}
	Com_Printf("configure_mp.csv: using configuration %.0f cpu MHz %li sys MB %li vid MB\n", bcpu, bsys, bvid);
	Cbuf_AddText("exec configure_mp.cfg\n");
	Cbuf_Execute();
	for (int c = 0; c < ncols; c++) {
		cvar_t *v = Cvar_Set(names[c], best[c]);
		if (v)
			v->flags |= CVAR_ARCHIVE;
	}
	char n[32]; // (0x462850)
	snprintf(n, sizeof n, "%i", ram);
	Cvar_Get("sys_sysMB", "0", CVAR_ARCHIVE | CVAR_ROM);
	Cvar_Set("sys_sysMB", n);
	snprintf(n, sizeof n, "%i", (int)((sum & 0xfffffff) + 1));
	Cvar_Get("sys_configSum", "0", CVAR_ARCHIVE | CVAR_ROM);
	Cvar_Set("sys_configSum", n);
	(void)restart; // ponytail: the original then queues snd_restart for its new mss_khz; our mixer has none
}

static void setRecommended_f(void) { Com_SetRecommended(1); } // 0x411450

int Com_Init(int argc, char **argv)
{
	char line[MAX_STRING_CHARS * 4] = "";
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--sp")) {
			singleplayer = 1;
			continue;
		}
		// the shell took the quotes off: an argument with spaces gets them back (Windows passes
		// the raw line), so +set sv_mapRotation "gametype tdm map mp_harbor" keeps its value
		size_t n = strlen(line);
		snprintf(line + n, sizeof line - n, strchr(argv[i], ' ') ? "\"%s\" " : "%s ", argv[i]);
	}
	parse_command_line(line);

	Cvar_Init();
	Cmd_Init();
	startup_variable(NULL);
#if defined(_WIN32)
#define BUILD_OS "win"
#elif defined(__APPLE__)
#define BUILD_OS "mac"
#else
#define BUILD_OS "linux"
#endif
#if defined(__x86_64__) || defined(_M_X64)
#define BUILD_ARCH "x86_64"
#elif defined(__aarch64__)
#define BUILD_ARCH "arm64"
#else
#define BUILD_ARCH "x86"
#endif
	Com_Printf("COD MP 1.1 build %s-%s %s\n", BUILD_OS, BUILD_ARCH, __DATE__); // the original's: win-x86 Oct  8 2003
	FS_Init();
#ifdef DEDICATED // no keys: the configs' key commands do nothing
	Cmd_AddCommand("bind", NULL);
	Cmd_AddCommand("unbind", NULL);
	Cmd_AddCommand("unbindall", NULL);
#else
	Key_Init(); // configs bind keys
#endif

	if (singleplayer) {
		Cbuf_AddText("exec default.cfg\nexec language.cfg\nexec config.cfg\nexec autoexec.cfg\n");
	} else
		Cbuf_AddText("exec default_mp.cfg\nexec language.cfg\nexec config_mp.cfg\nexec autoexec_mp.cfg\n");
	Cbuf_Execute();
	Cvar_Get("timescale", "1", CVAR_CHEAT | CVAR_SYSTEMINFO); // 0x437882; applied in main.c modify_msec
	if (!singleplayer && !Cvar_Get("com_recommendedSet", "0", CVAR_ARCHIVE)->integer) { // first start (0x437718)
		Com_SetRecommended(0);
		Cvar_Set("com_recommendedSet", "1");
	}
	FS_SetLanguagesAvailable(); // (0x437778)
	// the first start's intro (0x437960): ponytail: no cinematics, only the cvars it leaves
	if (!singleplayer && !Cvar_Get("com_introplayed", "0", CVAR_ARCHIVE)->integer) {
		Cvar_Set("com_introplayed", "1");
		Cvar_Set("nextmap", "cinematic iw_logo.roq");
	}

	startup_variable(NULL); // command line overrides the configs
	int commands = add_startup_commands();
	Cmd_AddCommand("setRecommended", setRecommended_f);
	Cmd_AddCommand("writeconfig", Com_WriteConfig_f);
	Cmd_AddCommand("writedefaults", Com_WriteDefaults_f);
	Cvar_Get("version", "COD MP 1.1 build 1412 Oct  8 2003 17:17:54 win-x86", CVAR_ROM); // (0x4378a8)
	Cvar_Get("shortversion", "1.1", CVAR_ROM | CVAR_SERVERINFO); // also the menus' corner (ui_mp/menu_background.menu)
	fully_initialized = 1;
	Com_Printf("--- Common Initialization Complete ---\n");
	char *cwd = SDL_GetCurrentDirectory();
	size_t n = cwd ? strlen(cwd) : 0;
	if (n > 1 && (cwd[n - 1] == '/' || cwd[n - 1] == '\\')) // SDL ends it with a separator
		cwd[n - 1] = 0;
	Com_Printf("Working directory: %s\n", cwd ? cwd : ".");
	SDL_free(cwd);
	return commands;
}

// Info strings ("\key\value...", 1024 max), as CoDMP.exe 1.1 (Info_SetValueForKey 0x44b150)
void Info_RemoveKey(char *s, const char *key)
{
	for (char *p = s; *p == '\\';) {
		char *k = p + 1, *ke = strchr(k, '\\');
		if (!ke)
			return;
		char *ve = strchr(ke + 1, '\\');
		char *next = ve ? ve : ke + 1 + strlen(ke + 1);
		if ((int)strlen(key) == ke - k && !strncmp(k, key, (size_t)(ke - k))) { // case-sensitive (0x44aef0)
			memmove(p, next, strlen(next) + 1);
			return;
		}
		p = next;
	}
}

void Info_SetValueForKey(char *s, const char *key, const char *value)
{
	if (strlen(s) >= MAX_INFO_STRING)
		Com_Error("Info_SetValueForKey: oversize infostring");
	char clean[MAX_INFO_STRING];
	int n = 0;
	for (int i = 0; value[i] && i < MAX_INFO_STRING - 1; i++) // the value loses \ ; "
		if (value[i] != '\\' && value[i] != ';' && value[i] != '"')
			clean[n++] = value[i];
	clean[n] = 0;
	if (strpbrk(key, "\\;\""))
		Com_Error("Can't use keys with a \\ ; or \" in them: %s", key);
	Info_RemoveKey(s, key);
	if (!clean[0])
		return;
	char pair[MAX_INFO_STRING * 2];
	snprintf(pair, sizeof pair, "\\%s\\%s", key, clean);
	if (strlen(pair) + strlen(s) > MAX_INFO_STRING)
		Com_Error("Info string length exceeded");
	strcat(s, pair);
}

// COM_Parse: the next token, past blanks and // comments; "quoted" ones whole. "" at the end
const char *Com_Parse(const char **p)
{
	static char tok[1024];
	const char *s = *p;
	int n = 0;
	for (;;) {
		while (*s && (unsigned char)*s <= ' ')
			s++;
		if (s[0] == '/' && s[1] == '/')
			while (*s && *s != '\n')
				s++;
		else
			break;
	}
	if (*s == '"') {
		for (s++; *s && *s != '"'; s++)
			if (n < (int)sizeof tok - 1)
				tok[n++] = *s;
		if (*s)
			s++;
	} else
		for (; (unsigned char)*s > ' '; s++)
			if (n < (int)sizeof tok - 1)
				tok[n++] = *s;
	tok[n] = 0;
	*p = s;
	return tok;
}

// "\\key\\value\\key\\value" lookup (case-insensitive keys; the first backslash may be left out,
// as in configstring 3's "n\\<alias>\\t\\<time>": Info_ValueForKey skips it if there)
const char *Info_ValueForKey(const char *info, const char *key)
{
	static char value[BIG_INFO_STRING]; // 1.1: 1024, long pak lists got cut ("Pak Sum / Name Mismatch", 1.3)
	char k[MAX_STRING_CHARS];
	for (const char *p = info + (*info == '\\'); *p;) {
		const char *ke = strchr(p, '\\');
		if (!ke)
			break;
		const char *ve = strchr(ke + 1, '\\');
		int vn = ve ? (int)(ve - ke - 1) : (int)strlen(ke + 1);
		snprintf(k, sizeof k, "%.*s", (int)(ke - p), p);
		if (!Q_stricmp(k, key)) {
			snprintf(value, sizeof value, "%.*s", vn, ke + 1);
			return value;
		}
		if (!ve)
			break;
		p = ve + 1;
	}
	return "";
}

// Quake 3's Com_HashKey over at most maxlen chars (signed bytes, as the original)
static unsigned rand_seed = 1;
void Com_SRand(unsigned seed) { rand_seed = seed; }
int Com_Rand(void)
{
	rand_seed = rand_seed * 214013 + 2531011;
	return (int)(rand_seed >> 16 & 0x7fff);
}

int Com_HashKey(const char *s, int maxlen)
{
	int h = 0;
	for (int i = 0; i < maxlen && s[i]; i++)
		h += (signed char)s[i] * (i + 119);
	return (h >> 10) ^ h ^ (h >> 20);
}

// SurfaceTypeToName (0x401cc0): "default", then the infoParms' surface names (quirks.md: "asphalt",
// while the aliases say "asphault")
const char *SurfaceTypeToName(int s)
{
	static const char *const names[23] = {"default", "bark", "brick", "carpet", "cloth", "concrete", "dirt", "flesh",
					      "foliage", "glass", "grass", "gravel", "ice", "metal", "mud", "paper",
					      "plaster", "rock", "sand", "snow", "water", "wood", "asphalt"};
	return names[s > 0 && s < 23 ? s : 0];
}

// the UI module's qsort (MSVC 7.1's CRT, 0x4001a230; shortsort 0x4001a1c0): median of three,
// partitions around the middle element, ranges of up to 8 by repeated max selection. Not stable:
// equal servers end up in its order, not glibc's.
static void swap_int(int *a, int i, int j)
{
	int t = a[i];
	a[i] = a[j], a[j] = t;
}

void UI_Qsort(int *a, int n, int (*cmp)(const void *, const void *))
{
	int lo = 0, hi = n - 1, sp = 0, los[32], his[32];
#define C(i, j) cmp(&a[i], &a[j])
	if (n < 2)
		return;
	for (;;) {
		if (hi - lo + 1 <= 8) { // shortsort
			for (; hi > lo; hi--) {
				int max = lo;
				for (int p = lo + 1; p <= hi; p++)
					if (C(p, max) > 0)
						max = p;
				swap_int(a, max, hi);
			}
		} else {
			int mid = lo + (hi - lo + 1) / 2, l = lo, h = hi;
			if (C(lo, mid) > 0)
				swap_int(a, lo, mid);
			if (C(lo, hi) > 0)
				swap_int(a, lo, hi);
			if (C(mid, hi) > 0)
				swap_int(a, mid, hi);
			for (;;) {
				if (mid > l)
					do
						l++;
					while (l < mid && C(l, mid) <= 0);
				if (mid <= l)
					do
						l++;
					while (l <= hi && C(l, mid) <= 0);
				do
					h--;
				while (h > mid && C(h, mid) > 0);
				if (h < l)
					break;
				swap_int(a, l, h);
				if (mid == h)
					mid = l;
			}
			h++;
			if (mid < h)
				do
					h--;
				while (h > mid && !C(h, mid));
			if (mid >= h)
				do
					h--;
				while (h > lo && !C(h, mid));
			if (h - lo >= hi - l) { // the smaller part next, the larger one stacked
				if (lo < h)
					los[sp] = lo, his[sp++] = h;
				if (l < hi) {
					lo = l;
					continue;
				}
			} else {
				if (l < hi)
					los[sp] = l, his[sp++] = hi;
				if (lo < h) {
					hi = h;
					continue;
				}
			}
		}
		if (--sp < 0)
			return;
		lo = los[sp], hi = his[sp];
	}
#undef C
}

// Q_CleanStr (exe 0x44ac00, game 0x2003e7c0): color codes (^0..^7) and control characters out, in
// place (signed chars: bytes past 0x7f go too)
void Q_CleanStr(char *s)
{
	char *d = s;
	for (; *s; s++) {
		if (*s == '^' && s[1] && s[1] != '^' && s[1] >= '0' && s[1] <= '7')
			s++;
		else if ((signed char)*s >= ' ' && *s != 0x7f)
			*d++ = *s;
	}
	*d = 0;
}

// the next "\key\value" pair of an info string into key and value (BIG_INFO_STRING each); 0 at the
// end (an empty key: CL_SystemInfoChanged's loop, 0x415f90)
int Info_NextPair(const char **p, char *key, char *value)
{
	const char *s = *p;
	if (*s == '\\')
		s++;
	int n = 0;
	for (; *s && *s != '\\'; s++)
		if (n < BIG_INFO_STRING - 1)
			key[n++] = *s;
	key[n] = 0;
	if (*s)
		s++;
	n = 0;
	for (; *s && *s != '\\'; s++)
		if (n < BIG_INFO_STRING - 1)
			value[n++] = *s;
	value[n] = 0;
	*p = s;
	return key[0] != 0;
}
