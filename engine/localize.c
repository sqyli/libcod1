// libcod1 engine: localized strings. localizedstrings/<language>/<file>.str hold "REFERENCE <name>"
// then "LANG_<LANGUAGE> "<text>"" pairs; a string's key is "<FILE>_<NAME>" in upper case. A
// key may carry arguments after 0x15 bytes ("KEY\x15arg\x15arg"): they fill "&&1", "&&2"... of
// its text (or its "%s" in order), and an argument that is a key itself is localized too.
#include "localize.h"
#include "common.h"
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
	char *key, *text;
	int downloaded; // from a downloaded pak the server references: ahead of the stock one with that key
} entry_t;

static entry_t *entries;
static int num_entries, loaded;

static int key_cmp(const void *a, const void *b) { return strcmp(((const entry_t *)a)->key, ((const entry_t *)b)->key); }
static int cmp(const void *a, const void *b)
{
	int c = key_cmp(a, b);
	return c ? c : ((const entry_t *)b)->downloaded - ((const entry_t *)a)->downloaded;
}

static void load_file(const char *path, const char *lang_key, int downloaded)
{
	void *buf;
	if (FS_ReadFile(path, &buf) < 0)
		return;
	char prefix[64];
	const char *base = strrchr(path, '/');
	SDL_strlcpy(prefix, base ? base + 1 : path, sizeof prefix);
	char *dot = strrchr(prefix, '.');
	if (dot)
		*dot = 0;
	for (char *c = prefix; *c; c++)
		*c = (char)toupper((unsigned char)*c);
	char name[128] = "";
	for (const char *p = buf; *p;) {
		while (*p && isspace((unsigned char)*p))
			p++;
		const char *word = p;
		while (*p && !isspace((unsigned char)*p))
			p++;
		size_t n = p - word;
		while (*p == ' ' || *p == '\t')
			p++;
		if (n == 9 && !strncmp(word, "REFERENCE", 9)) {
			size_t k = 0;
			while (*p && *p != '\n' && *p != '\r' && k + 1 < sizeof name) // the rest of the line: "ENTER CD-KEY"
				name[k++] = (char)toupper((unsigned char)*p++);
			while (k && isspace((unsigned char)name[k - 1]))
				k--;
			name[k] = 0;
		} else if (n == strlen(lang_key) && !strncmp(word, lang_key, n) && *p == '"' && name[0]) {
			const char *e = strchr(p + 1, '"');
			if (!e)
				break;
			char key[192];
			snprintf(key, sizeof key, "%s_%s", prefix, name);
			entries = realloc(entries, (num_entries + 1) * sizeof *entries);
			entries[num_entries].key = CopyString(key);
			entries[num_entries].downloaded = downloaded;
			char *t = entries[num_entries].text = malloc(e - p);
			for (const char *c = p + 1; c < e; c++) // "\n" is a line break (the stats labels of the weapon menus)
				if (c[0] == '\\' && c[1] == 'n')
					*t++ = '\n', c++;
				else
					*t++ = *c;
			*t = 0;
			num_entries++;
			p = e + 1;
		}
		while (*p && *p != '\n')
			p++;
	}
	FS_FreeFile(buf);
}

static void load_dir(int downloaded)
{
	char dir[96], lang_key[48];
	snprintf(dir, sizeof dir, "localizedstrings/%s", FS_Language());
	snprintf(lang_key, sizeof lang_key, "LANG_%s", FS_Language());
	for (char *c = lang_key; *c; c++)
		*c = (char)toupper((unsigned char)*c);
	int n;
	char **files = downloaded ? FS_ListDownloadedFiles(dir, ".str", &n) : FS_ListFiles(dir, ".str", &n);
	for (int i = 0; files && files[i]; i++)
		load_file(files[i], lang_key, downloaded); // whole paths
	FS_FreeFileList(files);
	qsort(entries, num_entries, sizeof *entries, cmp);
}

static void load(void)
{
	loaded = 1;
	load_dir(0);
}

static const char *lookup(const char *key)
{
	if (!loaded)
		load();
	entry_t k = {.key = (char *)key};
	const entry_t *e = bsearch(&k, entries, num_entries, sizeof *entries, key_cmp);
	while (e && e > entries && !strcmp(e[-1].key, key)) // a downloaded pak's first
		e--;
	return e ? e->text : NULL;
}

const char *Loc_Find(const char *key) { return lookup(key); }

// at startup, as the original (SEH_InitLanguage): later a pure server's paks may hide the localized ones
void Loc_Init(void)
{
	if (!loaded)
		load();
}

// a new gamestate (CL_ParseGamestate, before the pak references are cleared): the strings of the
// downloaded paks the server references. Ours load only there (the original's downloads sit in
// main/, read at startup): zzz_revive.pk3's NEWWEAPON_* showed as keys. Stock paks aren't read
// again: a pure server may hide the localized ones, and a read would reference them.
void Loc_LoadDownloaded(void)
{
	if (!loaded)
		load();
	int n = 0;
	for (int i = 0; i < num_entries; i++)
		if (entries[i].downloaded)
			free(entries[i].key), free(entries[i].text);
		else
			entries[n++] = entries[i];
	num_entries = n;
	load_dir(1);
}

const char *Loc_String(const char *s)
{
	static char out[1024];
	char key[256], args[8][256];
	int nargs = 0;
	const char *sep = strchr(s, 0x15);
	size_t n = sep ? (size_t)(sep - s) : strlen(s);
	SDL_strlcpy(key, s, n + 1 < sizeof key ? n + 1 : sizeof key);
	while (sep && nargs < 8) {
		const char *next = strchr(sep + 1, 0x15);
		size_t m = next ? (size_t)(next - sep - 1) : strlen(sep + 1);
		SDL_strlcpy(args[nargs], sep + 1, m + 1 < sizeof args[0] ? m + 1 : sizeof args[0]);
		const char *t = lookup(args[nargs]);
		if (t)
			SDL_strlcpy(args[nargs], t, sizeof args[0]);
		nargs++;
		sep = next;
	}
	const char *text = lookup(key);
	if (!text)
		text = key;
	size_t o = 0;
	int next_arg = 0;
	for (const char *p = text; *p && o + 1 < sizeof out;) {
		if (p[0] == '%' && p[1] == 's') { // the arguments in order
			for (const char *q = next_arg < nargs ? args[next_arg] : ""; *q && o + 1 < sizeof out; q++)
				out[o++] = *q;
			next_arg++;
			p += 2;
		} else if (p[0] == '&' && p[1] == '&' && p[2] >= '1' && p[2] <= '9') {
			int a = p[2] - '1';
			for (const char *q = a < nargs ? args[a] : ""; *q && o + 1 < sizeof out; q++)
				out[o++] = *q;
			p += 3;
		} else
			out[o++] = *p++;
	}
	out[o] = 0;
	return out;
}

// SEH_LocalizeTextMessage (0x4aa040). The text is runs split by markers: 0x14 = the next run is a
// key to translate (the start state), 0x15 = the next run is literal, 0x16 = the next run fills
// no "%s". A run's first "%s" waits for the next run, which goes in its place (nested: the
// newest first); any other "%s" stays as is. A key without a translation is kept as written.
const char *Loc_Message(const char *text)
{
	static char outs[2][1024];
	static int which;
	char *out = outs[which = !which];
	size_t len = 0;
	int open = 0, translate = 1, inserts = 1, marked = 0;
	out[0] = 0;
	for (const char *run = text, *p = text; *run; run = p) {
		while (*p && *p != 0x14 && *p != 0x15 && *p != 0x16)
			p++;
		if (p > run) {
			char tok[1024];
			int n = p - run < (int)sizeof tok ? (int)(p - run) : (int)sizeof tok - 1, has = 0;
			memcpy(tok, run, n);
			tok[n] = 0;
			const char *t = translate && n >= 2 ? lookup(tok) : NULL;
			if (t)
				SDL_strlcpy(tok, t, sizeof tok);
			n = (int)strlen(tok);
			for (int i = 0; i + 1 < n; i++)
				if (tok[i] == '%' && tok[i + 1] == 's') {
					if (inserts && !has)
						open++, has = 1;
					else
						tok[i] = 0x16, marked = 1; // put back at the end
				}
			if (len + n >= sizeof outs[0]) {
				Com_Printf("game message too long when translated: \"%s\"\n", text);
				break;
			}
			if (open == has)
				memcpy(out + len, tok, n + 1);
			else { // into the first open "%s"
				char rest[1024] = "", *at = strstr(out, "%s");
				if (at)
					SDL_strlcpy(rest, at + 2, sizeof rest), len -= 2;
				else
					at = out + len;
				memcpy(at, tok, n);
				strcpy(at + n, rest);
				open--;
			}
			len += n;
		}
		inserts = 1;
		if (*p == 0x14 || *p == 0x15)
			translate = *p++ == 0x14;
		if (*p == 0x16)
			p++, inserts = 0;
	}
	for (size_t i = 0; marked && i < len; i++)
		if (out[i] == 0x16)
			out[i] = '%';
	return out;
}
