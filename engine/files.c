// libcod1 engine: file system. Search order as CoD 1.1/1.3 builds it:
//   <fs_homepath>/<game>  (if different from the base path)
//   <fs_basepath>/<game>/*.pk3  (descending by name, compared upper-case: '_' sorts above letters)
//   <fs_basepath>/<game>
//   <fs_basepath>/<game>/localized_<language>_*.pk3  (descending, lowest priority)
// Names are case-insensitive everywhere, as on Windows.
// Host files and directories through SDL (SDL_IOStream, SDL_EnumerateDirectory, SDL_GetPathInfo).
#include "common.h"
#include <SDL3/SDL_filesystem.h>
#include <SDL3/SDL_atomic.h>
#include <SDL3/SDL_iostream.h>
#include <SDL3/SDL_stdinc.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

#define DOWNLOAD_DIR "downloads" // in the game directory under fs_homepath

#define BASEGAME "main"

typedef struct {
	char *name; // lower case, '/' separators
	uint32_t offset, csize, size;
	uint16_t method;
} pack_entry_t;

typedef struct {
	char path[MAX_OSPATH];
	char name[MAX_QPATH]; // "main/pak6": its game directory and file name without ".pk3"
	char *comment;
	int count;
	pack_entry_t *files; // sorted by name
	uint32_t *crcs; // the CRC32s of its non-empty files, in directory order (the checksums)
	int num_crcs, checksum, localized, downloaded;
	uint8_t referenced[4]; // REF_*: a file read from it since the last FS_ClearPakReferences
} pack_t;

typedef struct searchpath_s {
	struct searchpath_s *next;
	pack_t *pack;		   // or
	char dir[MAX_OSPATH]; // host directory
} searchpath_t;

static searchpath_t *search;
static int loose_marker; // a loose file was read: a random number in the pure checksums (0x429a70)
static int num_pure; // the pure server's paks (sv_paks) by checksum; 0: not pure
static int pure_sums[1024];
static int num_server_refs; // what the server references (sv_referencedPaks / Names)
static int server_ref_sums[1024];
static char server_ref_names[1024][MAX_QPATH];
static int pak_files_loaded; // every pak loaded since the start: the original never resets it (quirks.md)
static char language[64] = "english"; // first word of <basepath>/localization.txt, lower case

const char *FS_Language(void) { return language; }
static cvar_t *fs_basepath, *fs_homepath, *fs_game;

// ---- host directories

typedef struct {
	char **names;
	int n, cap;
} dir_list_t;

static SDL_EnumerationResult SDLCALL add_name(void *user, const char *dir, const char *name)
{
	(void)dir;
	dir_list_t *l = user;
	if (l->n + 1 >= l->cap)
		l->names = realloc(l->names, (l->cap = l->cap ? l->cap * 2 : 64) * sizeof *l->names);
	l->names[l->n++] = CopyString(name);
	return SDL_ENUM_CONTINUE;
}

// the entries of a host directory (no "." or ".."), NULL-terminated; NULL if it can't be read
static char **list_dir(const char *dir)
{
	dir_list_t l = {0};
	if (!SDL_EnumerateDirectory(dir, add_name, &l)) {
		for (int i = 0; i < l.n; i++)
			free(l.names[i]);
		free(l.names);
		return NULL;
	}
	if (!l.names)
		l.names = malloc(sizeof *l.names);
	l.names[l.n] = NULL;
	return l.names;
}

static void free_list(char **l)
{
	for (char **p = l; p && *p; p++)
		free(*p);
	free(l);
}

static int is_dir(const char *path)
{
	SDL_PathInfo info;
	return SDL_GetPathInfo(path, &info) && info.type == SDL_PATHTYPE_DIRECTORY;
}

// ---- names

// lower case, '/' separators, no leading separator (shaders map "/gfx/...": FS_FOpenFileRead skips it)
static void normalize(char *dst, const char *src, size_t size)
{
	size_t i;
	while (*src == '/' || *src == '\\')
		src++;
	for (i = 0; src[i] && i < size - 1; i++)
		dst[i] = src[i] == '\\' ? '/' : tolower((unsigned char)src[i]);
	dst[i] = 0;
}

// pk3 order: compare upper-cased bytes, so '_' (0x5f) sorts after 'Z' (0x5a)
static int pak_name_cmp(const void *a, const void *b)
{
	const char *x = *(char *const *)a, *y = *(char *const *)b;
	for (;; x++, y++) {
		int cx = toupper((unsigned char)*x), cy = toupper((unsigned char)*y);
		if (cx != cy)
			return cy - cx; // descending
		if (!cx)
			return 0;
	}
}

// host path of dir/rel with each component matched case-insensitively; NULL if missing
static const char *resolve(const char *dir, const char *rel, char *out, size_t size)
{
	snprintf(out, size, "%s", dir);
	char comp[MAX_OSPATH];
	while (*rel) {
		while (*rel == '/' || *rel == '\\')
			rel++;
		size_t n = strcspn(rel, "/\\");
		if (!n)
			break;
		snprintf(comp, sizeof comp, "%.*s", (int)n, rel);
		rel += n;
		size_t len = strlen(out);
		snprintf(out + len, size - len, "/%s", comp);
		if (SDL_GetPathInfo(out, NULL))
			continue;
		out[len] = 0;
		char **names = list_dir(out);
		int found = 0;
		for (char **e = names; e && *e; e++)
			if (!Q_stricmp(*e, comp)) {
				snprintf(out + len, size - len, "/%s", *e);
				found = 1;
				break;
			}
		free_list(names);
		if (!found)
			return NULL;
	}
	return out;
}

// ---- pk3

#define U16(p) ((uint32_t)(p)[0] | (uint32_t)(p)[1] << 8)
#define U32(p) (U16(p) | U16((p) + 2) << 16)

static int entry_cmp(const void *a, const void *b)
{
	return strcmp(((const pack_entry_t *)a)->name, ((const pack_entry_t *)b)->name);
}

// the 1.2+ patches' pak0 (1.5, Steam/GOG installs): 1.1's without 11 unused textures/_development
// files, the rest the same, in the same order. Their CRCs put back give 1.1's checksums, so a pure
// 1.1 server finds its pak0 (by content the same pak)
static void pak0_as_11(pack_t *p, const char *base)
{
	static const uint32_t dev[11] = {0x29701c94, 0x360fcb16, 0x06854650, 0x041a34cd, 0xc42ef6fd, 0x89259dbc,
					 0xf3a62c26, 0x89259dbc, 0xf3a62c26, 0x32c75ce5, 0x8a89bf1b};
	enum { at = 5951, count = 6374 };
	if (Q_stricmp(base, "pak0.pk3") || p->num_crcs != count || p->crcs[at - 1] != 0x0cc48e47 || p->crcs[at] != 0x650b0a28)
		return;
	uint32_t *c = realloc(p->crcs, sizeof *p->crcs * (count + 11));
	if (!c)
		return;
	p->crcs = c;
	memmove(p->crcs + at + 11, p->crcs + at, sizeof *p->crcs * (count - at));
	memcpy(p->crcs + at, dev, sizeof dev);
	p->num_crcs += 11;
}

// the 1.2..1.5 patches' own paks (pak8, pak9, paka, pakb; localized_<language>_pak2 and up): new
// weapon files, menus, default_mp.cfg, gametype scripts. Left out: we play 1.1
static int patch_pak(const char *name, int localized)
{
	if (localized) {
		const char *u = strrchr(name, '_');
		return u && !Q_stricmpn(u, "_pak", 4) && u[4] >= '2' && u[4] <= '9' && !Q_stricmp(u + 5, ".pk3");
	}
	return !Q_stricmpn(name, "pak", 3) && name[3] && !Q_stricmp(name + 4, ".pk3") && !(name[3] >= '0' && name[3] <= '6');
}

static pack_t *load_pack(const char *path, const char *game)
{
	SDL_IOStream *f = SDL_IOFromFile(path, "rb");
	if (!f)
		return NULL;
	Sint64 len = SDL_GetIOSize(f);
	Sint64 tail = len < 65536 + 22 ? len : 65536 + 22; // end record + max comment
	uint8_t *buf = Z_Malloc(tail > 0 ? tail : 1);
	if (len < 0 || SDL_SeekIO(f, len - tail, SDL_IO_SEEK_SET) < 0 || SDL_ReadIO(f, buf, (size_t)tail) != (size_t)tail) {
		SDL_CloseIO(f);
		free(buf);
		return NULL;
	}
	Sint64 eocd = tail - 22;
	while (eocd >= 0 && U32(buf + eocd) != 0x06054b50)
		eocd--;
	if (eocd < 0) {
		Com_Printf("%s is not a zip file\n", path);
		SDL_CloseIO(f);
		free(buf);
		return NULL;
	}
	pack_t *p = Z_Malloc(sizeof *p);
	SDL_strlcpy(p->path, path, sizeof p->path);
	const char *base = strrchr(path, '/') ? strrchr(path, '/') + 1 : path;
	snprintf(p->name, sizeof p->name, "%s/%.*s", game, (int)strlen(base) - 4, base);
	p->count = U16(buf + eocd + 10);
	uint32_t cd_size = U32(buf + eocd + 12), cd_off = U32(buf + eocd + 16);
	int comment_len = U16(buf + eocd + 20);
	if (comment_len) {
		p->comment = Z_Malloc(comment_len + 1);
		memcpy(p->comment, buf + eocd + 22, comment_len);
	}
	free(buf);

	uint8_t *cd = Z_Malloc(cd_size);
	if (SDL_SeekIO(f, cd_off, SDL_IO_SEEK_SET) < 0 || SDL_ReadIO(f, cd, cd_size) != cd_size)
		p->count = 0;
	SDL_CloseIO(f);
	p->files = Z_Malloc(sizeof *p->files * (p->count ? p->count : 1));
	p->crcs = Z_Malloc(sizeof *p->crcs * (p->count ? p->count : 1));
	const uint8_t *c = cd;
	int n = 0;
	for (int i = 0; i < p->count && c + 46 <= cd + cd_size; i++) {
		int name_len = U16(c + 28);
		char name[MAX_OSPATH];
		snprintf(name, sizeof name, "%.*s", name_len, c + 46);
		normalize(name, name, sizeof name);
		pack_entry_t *e = &p->files[n++];
		e->name = CopyString(name);
		e->method = U16(c + 10);
		e->csize = U32(c + 20);
		e->size = U32(c + 24);
		e->offset = U32(c + 42);
		if (e->size) // FS_LoadZipFile 0x42ac20: only files with data count
			p->crcs[p->num_crcs++] = U32(c + 16);
		c += 46 + name_len + U16(c + 30) + U16(c + 32);
	}
	free(cd);
	p->count = n;
	qsort(p->files, n, sizeof *p->files, entry_cmp);
	pak0_as_11(p, base);
	p->checksum = (int)Com_BlockChecksum(p->crcs, 4 * p->num_crcs, NULL);
	return p;
}

static const pack_entry_t *pack_find(const pack_t *p, const char *name)
{
	pack_entry_t key = {.name = (char *)name};
	return bsearch(&key, p->files, p->count, sizeof *p->files, entry_cmp);
}

static void *pack_read(const pack_t *p, const pack_entry_t *e)
{
	SDL_IOStream *f = SDL_IOFromFile(p->path, "rb");
	if (!f)
		return NULL;
	uint8_t local[30];
	uint8_t *out = Z_Malloc(e->size + 1), *in = Z_Malloc(e->csize ? e->csize : 1);
	int ok = SDL_SeekIO(f, e->offset, SDL_IO_SEEK_SET) >= 0 && SDL_ReadIO(f, local, 30) == 30 && U32(local) == 0x04034b50 &&
		 SDL_SeekIO(f, e->offset + 30 + U16(local + 26) + U16(local + 28), SDL_IO_SEEK_SET) >= 0 &&
		 SDL_ReadIO(f, in, e->csize) == e->csize;
	SDL_CloseIO(f);
	if (ok && e->method == 0)
		memcpy(out, in, e->size);
	else if (ok && e->method == 8) {
		z_stream s = {.next_in = in, .avail_in = e->csize, .next_out = out, .avail_out = e->size};
		ok = inflateInit2(&s, -MAX_WBITS) == Z_OK && inflate(&s, Z_FINISH) == Z_STREAM_END;
		inflateEnd(&s);
	} else
		ok = 0;
	free(in);
	if (!ok) {
		Com_Printf("WARNING: can't read %s from %s\n", e->name, p->path);
		free(out);
		return NULL;
	}
	return out;
}

// ---- search path

static void append(searchpath_t *s)
{
	searchpath_t **p = &search;
	while (*p)
		p = &(*p)->next;
	*p = s;
}

static void add_dir(const char *dir)
{
	searchpath_t *s = Z_Malloc(sizeof *s);
	SDL_strlcpy(s->dir, dir, sizeof s->dir);
	append(s);
}

// localized: 0 = the regular paks, 1 = only localized_<language>_ paks
static void add_paks(const char *dir, const char *game, int localized, int downloaded)
{
	char **entries = list_dir(dir);
	if (!entries)
		return;
	char prefix[128];
	snprintf(prefix, sizeof prefix, "localized_%s_", language);
	char *names[1024];
	int n = 0;
	for (char **e = entries; *e && n < 1024; e++) {
		size_t len = strlen(*e);
		if (len < 5 || Q_stricmp(*e + len - 4, ".pk3"))
			continue;
		int is_loc = !Q_stricmpn(*e, "localized_", 10);
		if (is_loc != localized || (is_loc && Q_stricmpn(*e, prefix, strlen(prefix))))
			continue;
		if (!downloaded && !Q_stricmp(game, BASEGAME) && patch_pak(*e, is_loc)) {
			Com_DPrintf("%s/%s: a 1.2+ patch pak, left out (1.1)\n", dir, *e);
			continue;
		}
		// FS_AddGameDirectory (0x42bd30) sorts "mp_" paks as "zz_" (localized ones as blanks: in
		// their own list here), skips "sp_" ones and opens "zz_" names as "mp_": a pak really named
		// zz_* never loads (quirks.md)
		char *name = CopyString(*e);
		if (!strncmp(name, "mp_", 3))
			name[0] = name[1] = 'z';
		names[n++] = name;
	}
	free_list(entries);
	qsort(names, n, sizeof *names, pak_name_cmp);
	for (int i = 0; i < n; i++) {
		char path[MAX_OSPATH];
		if (!strncmp(names[i], "sp_", 3)) {
			free(names[i]);
			continue;
		}
		if (!strncmp(names[i], "zz_", 3))
			names[i][0] = 'm', names[i][1] = 'p';
		snprintf(path, sizeof path, "%s/%s", dir, names[i]);
		pack_t *p = load_pack(path, game);
		free(names[i]);
		if (!p)
			continue;
		p->localized = localized;
		p->downloaded = downloaded;
		pak_files_loaded += p->count;
		searchpath_t *s = Z_Malloc(sizeof *s);
		s->pack = p;
		append(s);
	}
}

static char langs[16][32]; // the languages with localized_<language>_*.pk3 (cl_languagesavailable)
static int num_langs;

static void count_languages(const char *dir)
{
	char **entries = list_dir(dir);
	for (char **e = entries; e && *e; e++) {
		size_t len = strlen(*e);
		const char *l = *e + 10, *u;
		if (len < 15 || Q_stricmpn(*e, "localized_", 10) || Q_stricmp(*e + len - 4, ".pk3") || !(u = strchr(l, '_')))
			continue;
		int i;
		for (i = 0; i < num_langs && (strlen(langs[i]) != (size_t)(u - l) || Q_stricmpn(langs[i], l, u - l)); i++)
			;
		if (i == num_langs && num_langs < 16 && u - l < 32)
			snprintf(langs[num_langs++], 32, "%.*s", (int)(u - l), l);
	}
	free_list(entries);
}

static void add_game(const char *game)
{
	char home[MAX_OSPATH], base[MAX_OSPATH];
	const char *hd = resolve(fs_homepath->string, game, home, sizeof home);
	const char *bd = resolve(fs_basepath->string, game, base, sizeof base);
	if (hd) { // our downloads (FS_ComparePaks)
		char dl[MAX_OSPATH + 16];
		snprintf(dl, sizeof dl, "%s/" DOWNLOAD_DIR, hd);
		add_paks(dl, game, 0, 1);
	}
	if (hd && (!bd || strcmp(hd, bd))) { // FS_AddGameDirectory for the home path
		add_paks(hd, game, 0, 0);
		add_dir(hd);
	} else if (!hd && Q_stricmp(fs_homepath->string, fs_basepath->string)) { // listed before it exists
		snprintf(home, sizeof home, "%s/%s", fs_homepath->string, game);
		add_dir(home);
	}
	if (bd) {
		add_paks(bd, game, 0, 0);
		add_dir(bd);
		add_paks(bd, game, 1, 0);
	}
}

// FS_Path: the search path, a localized pak's language, the open handles (none listed: ours are
// closed after each read) and the files in all paks
static void FS_Path_f(void)
{
	Com_Printf("Current search path:\n");
	for (searchpath_t *s = search; s; s = s->next) {
		if (s->pack) {
			Com_Printf("%s (%i files)\n", s->pack->path, s->pack->count);
			if (s->pack->comment)
				Com_Printf("    %s\n", s->pack->comment);
			if (s->pack->localized)
				Com_Printf("    localized assets pak file for %s\n", language);
		} else
			Com_Printf("%s\n", s->dir);
	}
	Com_Printf("\nFile Handles:\n----------------------\n%d files in pk3 files\n", pak_files_loaded);
}

// ---- reading

static int has_ext(const char *name, const char *ext)
{
	size_t n = strlen(name), e = strlen(ext);
	return n >= e && !Q_stricmp(name + n - e, ext);
}

static int has_sum(const int *sums, int n, int sum)
{
	for (int i = 0; i < n; i++)
		if (sums[i] == sum)
			return 1;
	return 0;
}

// a pure server's paks only; a downloaded pak only while the server references it
static int pak_usable(const pack_t *p)
{
	return (!num_pure || has_sum(pure_sums, num_pure, p->checksum)) &&
	       (!p->downloaded || has_sum(server_ref_sums, num_server_refs, p->checksum));
}

// FS_FOpenFileRead (0x429a70): a file from a pak references it: REF_GENERAL but for scripts,
// configs, menus and levelshots; the game module DLLs set their own flags
static void reference(pack_t *p, const char *name)
{
	static const char *const skip[] = {".shader", ".txt", ".cfg", ".config", ".bot", ".arena", ".menu"};
	int general = strncmp(name, "levelshots", 10) != 0;
	for (int i = 0; i < 7 && general; i++)
		general = !has_ext(name, skip[i]);
	if (general)
		p->referenced[REF_GENERAL] = 1;
	if (!strcmp(name, "game_mp_x86.dll"))
		p->referenced[REF_GAME] = 1;
	if (!strcmp(name, "cgame_mp_x86.dll"))
		p->referenced[REF_CGAME] = 1;
	if (!strcmp(name, "ui_mp_x86.dll"))
		p->referenced[REF_UI] = 1;
}

// a loose file in a directory: on a pure server only configs, menus, demos and the like; read
// otherwise, it taints the pure checksums with a random number (0x429a70)
static int loose_allowed(const char *name)
{
	static const char *const ok[] = {".cfg", ".menu", ".svg", ".game", ".dm_1", ".dat"};
	for (int i = 0; i < 6; i++)
		if (has_ext(name, ok[i]))
			return 1;
	return 0;
}

int fs_reads; // files read so far, and the last one (the frame hitch report)
char fs_last_read[MAX_OSPATH];

void FS_FlushIO(SDL_IOStream *io)
{
	FILE *fp = SDL_GetPointerProperty(SDL_GetIOProperties(io), SDL_PROP_IOSTREAM_STDIO_FILE_POINTER, NULL);
	if (fp) // stdio-backed (POSIX); Windows' file streams write through, nothing buffered
		fflush(fp);
}

int FS_ReadFile(const char *path, void **buffer)
{
	char name[MAX_OSPATH], host[MAX_OSPATH];
	normalize(name, path, sizeof name);
	static SDL_SpinLock lock; // the renderer decodes images on worker threads (r_main.c predecode)
	if (buffer) {
		SDL_LockSpinlock(&lock);
		fs_reads++, SDL_strlcpy(fs_last_read, name, sizeof fs_last_read);
		SDL_UnlockSpinlock(&lock);
	}
	for (searchpath_t *s = search; s; s = s->next) {
		if (s->pack) {
			const pack_entry_t *e = pak_usable(s->pack) ? pack_find(s->pack, name) : NULL;
			if (!e)
				continue;
			reference(s->pack, name);
			if (!buffer)
				return e->size;
			*buffer = pack_read(s->pack, e);
			return *buffer ? (int)e->size : -1;
		}
		if ((num_pure && !loose_allowed(name)) || !resolve(s->dir, path, host, sizeof host))
			continue;
		SDL_IOStream *f = SDL_IOFromFile(host, "rb");
		if (!f)
			continue;
		if (!loose_allowed(name) && !loose_marker) {
			SDL_LockSpinlock(&lock);
			loose_marker = loose_marker ? loose_marker : Com_Rand() + 1;
			SDL_UnlockSpinlock(&lock);
			Com_DPrintf("%s is a loose file: not pure\n", host);
		}
		Sint64 len = SDL_GetIOSize(f);
		if (buffer) {
			char *b = Z_Malloc(len > 0 ? len + 1 : 1);
			if (len < 0 || SDL_ReadIO(f, b, (size_t)len) != (size_t)len)
				len = -1;
			*buffer = b;
		}
		SDL_CloseIO(f);
		return (int)len;
	}
	if (buffer)
		*buffer = NULL;
	return -1;
}

void FS_FreeFile(void *buffer) { free(buffer); }

// ---- pure servers and downloads (the client's side of sv_pure and sv_allowDownload)

// MD4 (RFC 1320), as Com_BlockChecksum (0x4445b0) / Com_BlockChecksumKey (0x444640) use it: the
// four digest words xor-ed; with a key, its 4 bytes come first
#define MD4_F(x, y, z) (((x) & (y)) | (~(x) & (z)))
#define MD4_G(x, y, z) (((x) & (y)) | ((x) & (z)) | ((y) & (z)))
#define MD4_H(x, y, z) ((x) ^ (y) ^ (z))
#define ROL(x, n) ((x) << (n) | (x) >> (32 - (n)))
static void md4_block(uint32_t h[4], const uint8_t *b)
{
	static const int r1[4] = {3, 7, 11, 19}, r2[4] = {3, 5, 9, 13}, r3[4] = {3, 9, 11, 15};
	static const int o3[16] = {0, 8, 4, 12, 2, 10, 6, 14, 1, 9, 5, 13, 3, 11, 7, 15};
	uint32_t x[16], a = h[0], bb = h[1], c = h[2], d = h[3], t;
	for (int i = 0; i < 16; i++)
		x[i] = U32(b + 4 * i);
	for (int i = 0; i < 16; i++) {
		t = ROL(a + MD4_F(bb, c, d) + x[i], r1[i & 3]);
		a = d, d = c, c = bb, bb = t;
	}
	for (int i = 0; i < 16; i++) {
		t = ROL(a + MD4_G(bb, c, d) + x[(i & 3) * 4 + i / 4] + 0x5a827999, r2[i & 3]);
		a = d, d = c, c = bb, bb = t;
	}
	for (int i = 0; i < 16; i++) {
		t = ROL(a + MD4_H(bb, c, d) + x[o3[i]] + 0x6ed9eba1, r3[i & 3]);
		a = d, d = c, c = bb, bb = t;
	}
	h[0] += a, h[1] += bb, h[2] += c, h[3] += d;
}

unsigned Com_BlockChecksum(const void *data, int len, const int *key)
{
	uint32_t h[4] = {0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476};
	uint8_t *buf = Z_Malloc(len + 4 + 72);
	int n = 0;
	if (key)
		for (int i = 0; i < 4; i++)
			buf[n++] = (uint32_t)*key >> (8 * i);
	memcpy(buf + n, data, len);
	n += len;
	uint64_t bits = (uint64_t)n * 8;
	buf[n++] = 0x80;
	while (n % 64 != 56)
		buf[n++] = 0;
	for (int i = 0; i < 8; i++)
		buf[n++] = bits >> (8 * i);
	for (int i = 0; i < n; i += 64)
		md4_block(h, buf + i);
	free(buf);
	return h[0] ^ h[1] ^ h[2] ^ h[3];
}

static void PRINTF(3, 4) appendf(char *out, size_t size, const char *fmt, ...)
{
	size_t len = strlen(out);
	va_list ap;
	va_start(ap, fmt);
	if (len < size)
		vsnprintf(out + len, size - len, fmt, ap);
	va_end(ap);
}

static int pure_checksum(const pack_t *p, int feed)
{
	return (int)Com_BlockChecksum(p->crcs, 4 * p->num_crcs, &feed);
}

// FS_ClearPakReferences (0x42d170): all flags, or only the cgame's and the UI's
void FS_ClearPakReferences(int all)
{
	for (searchpath_t *s = search; s; s = s->next)
		if (s->pack) {
			s->pack->referenced[REF_CGAME] = s->pack->referenced[REF_UI] = 0;
			if (all)
				s->pack->referenced[REF_GENERAL] = s->pack->referenced[REF_GAME] = 0;
		}
}

// FS_ReferencedPakPureChecksums (0x43c050), the "cp" command's arguments: the cgame's pak, the
// UI's, "@", then every other referenced pak (non-localized ones; the loose file marker after
// each part), and last feed ^ the xor of the general ones ^ their count
const char *FS_ReferencedPakPureChecksums(int feed)
{
	static char info[8192];
	static const int parts[3] = {REF_CGAME, REF_UI, REF_GENERAL};
	int sum = feed, count = 0;
	info[0] = 0;
	for (int k = 0; k < 3; k++) {
		if (parts[k] == REF_GENERAL)
			appendf(info, sizeof info, "@ ");
		for (searchpath_t *s = search; s; s = s->next) {
			if (!s->pack || s->pack->localized || !s->pack->referenced[parts[k]])
				continue;
			int c = pure_checksum(s->pack, feed);
			appendf(info, sizeof info, "%i ", c);
			if (parts[k] != REF_GENERAL)
				break;
			sum ^= c, count++;
		}
		if (loose_marker)
			appendf(info, sizeof info, "%i ", loose_marker);
	}
	appendf(info, sizeof info, "%i ", count ^ sum);
	return info;
}

// FS_LoadedPakChecksums 0x43bdc0 / FS_LoadedPakNames 0x43be90: every pak in the search path (the
// server's sv_referencedPaks / sv_referencedPakNames); our downloads/ paks left out (1.1 has none)
const char *FS_LoadedPakChecksums(void)
{
	static char info[8192];
	info[0] = 0;
	for (searchpath_t *s = search; s; s = s->next)
		if (s->pack && !s->pack->downloaded)
			appendf(info, sizeof info, "%i ", s->pack->checksum);
	return info;
}

const char *FS_LoadedPakNames(void)
{
	static char info[8192];
	info[0] = 0;
	for (searchpath_t *s = search; s; s = s->next)
		if (s->pack && !s->pack->downloaded)
			appendf(info, sizeof info, "%s%s", info[0] ? " " : "", s->pack->name);
	return info;
}

// a pure server's lists, over the non-localized paks: sv_paks (0x43bb80: checksums), sv_pakNames
// (0x43bc20: base names), and the pure checksums with the server's feed that "cp" must name
// (FS_LoadedPakPureChecksums 0x43bd20)
const char *FS_PurePaks(int what, int feed)
{
	static char info[8192];
	info[0] = 0;
	for (searchpath_t *s = search; s; s = s->next) {
		const pack_t *p = s->pack;
		if (!p || p->localized || p->downloaded)
			continue;
		if (what == PURE_NAMES) {
			const char *b = strrchr(p->name, '/');
			appendf(info, sizeof info, "%s%s", info[0] ? " " : "", b ? b + 1 : p->name);
		} else
			appendf(info, sizeof info, "%i ", what == PURE_SUMS ? pure_checksum(p, feed) : p->checksum);
	}
	return info;
}

// FS_FileIsInPAK 0x43ae20: the first pak holding the file; its pure checksum
int FS_FileIsInPAK(const char *path, int feed, int *sum)
{
	char name[MAX_OSPATH];
	normalize(name, path, sizeof name);
	if (strstr(name, "..") || strstr(name, "::"))
		return 0;
	for (searchpath_t *s = search; s; s = s->next)
		if (s->pack && pack_find(s->pack, name)) {
			*sum = pure_checksum(s->pack, feed);
			return 1;
		}
	return 0;
}

// a download's file (SV_WriteDownloadToClient's FS_SV_FOpenFileRead 0x43a900): fix: only a pak the
// server loaded ("<game>/<name>.pk3", as sv_referencedPakNames names it), read from where it was
// loaded. The original opened any name under fs_homepath or fs_basepath: "../" or a config
// (rcon_password) went out to whoever asked (docs/patches.md)
SDL_IOStream *FS_SV_OpenPak(const char *name, int *size)
{
	*size = 0;
	size_t n = strlen(name);
	if (n < 5 || Q_stricmp(name + n - 4, ".pk3"))
		return NULL;
	for (searchpath_t *s = search; s; s = s->next) {
		if (!s->pack || s->pack->downloaded || strlen(s->pack->name) != n - 4 || Q_stricmpn(s->pack->name, name, n - 4))
			continue;
		SDL_IOStream *f = SDL_IOFromFile(s->pack->path, "rb");
		*size = f ? (int)SDL_GetIOSize(f) : 0;
		return f;
	}
	return NULL;
}

static int parse_ints(const char *s, int *out, int max)
{
	int n = 0;
	for (char *end; n < max && *s; s = end) {
		long v = strtol(s, &end, 10);
		if (end == s)
			break;
		out[n++] = (int)v;
	}
	return n;
}

// FS_PureServerSetLoadedPaks (0x43c290): sv_paks (checksums) restricts the search path to those
// paks and loose configs; empty: not pure
static int pak_generation; // the visible paks changed: a pure list, the server's references, a restart

int FS_PakGeneration(void) { return pak_generation; }

void FS_PureServerSetLoadedPaks(const char *sums)
{
	pak_generation++;
	int n = parse_ints(sums, pure_sums, 1024);
	if (n && !num_pure)
		Com_Printf("Connected to a pure server.\n");
	num_pure = n;
}

// FS_PureServerSetReferencedPaks: sv_referencedPaks / sv_referencedPakNames, what to download
void FS_PureServerSetReferencedPaks(const char *sums, const char *names)
{
	pak_generation++;
	num_server_refs = parse_ints(sums, server_ref_sums, 1024);
	int n = 0;
	for (const char *p = names; *p && n < 1024;) {
		while (*p == ' ')
			p++;
		size_t len = strcspn(p, " ");
		if (!len)
			break;
		snprintf(server_ref_names[n++], MAX_QPATH, "%.*s", (int)len, p);
		p += len;
	}
	if (n != num_server_refs) {
		Com_Printf("pak sum/name mismatch\n");
		num_server_refs = 0;
	}
}

// FS_idPak (0x43b6b0): the stock paks, which servers never send
int FS_IdPak(const char *name)
{
	char want[MAX_QPATH];
	if (!Q_stricmp(name, BASEGAME "/mp_bin"))
		return 1;
	for (int i = 0; i < 9; i++) {
		static const char *const forms[3] = {BASEGAME "/pak%d", BASEGAME "/mp_pak%d", BASEGAME "/sp_pak%d"};
		for (int k = 0; k < 3; k++) {
			snprintf(want, sizeof want, forms[k], i);
			if (!Q_stricmp(name, want))
				return 1;
		}
	}
	if (Q_stricmpn(name, BASEGAME "/localized_", strlen(BASEGAME "/localized_")))
		return 0;
	const char *u = strrchr(name, '_');
	return u && !Q_stricmpn(u, "_pak", 4) && u[4] >= '0' && u[4] <= '8' && !u[5];
}

// FS_ComparePaks (0x43b830): the server's referenced paks we don't have (by checksum), but the
// stock ones. dlstring: "@remote@local..." for the downloads (a local file with that name but
// another checksum: "name.<checksum>.pk3"), else a readable list. 1 when anything is missing.
// Fix: downloads go to <game>/downloads/ and load only on servers that reference them (the
// original puts them in <game>/, loaded from then on everywhere: docs/quirks.md)
int FS_ComparePaks(char *out, int size, int dlstring)
{
	out[0] = 0;
	for (int i = 0; i < num_server_refs; i++) {
		const char *name = server_ref_names[i];
		int have = FS_IdPak(name);
		for (searchpath_t *s = search; s && !have; s = s->next)
			have = s->pack && s->pack->checksum == server_ref_sums[i];
		if (have || !*name)
			continue;
		char file[MAX_QPATH + 24], local[MAX_QPATH + 16];
		const char *slash = strchr(name, '/');
		if (!slash || strstr(name, "..")) // "game/pak"
			continue;
		snprintf(local, sizeof local, "%.*s/" DOWNLOAD_DIR "/%.40s", (int)(slash - name), name, slash + 1);
		snprintf(file, sizeof file, "%s.pk3", local);
		char host[MAX_OSPATH];
		int exists = resolve(fs_homepath->string, file, host, sizeof host) != NULL;
		if (!dlstring)
			appendf(out, size, "%s.pk3%s\n", name, exists ? " (local file exists with wrong checksum)" : "");
		else if (!exists)
			appendf(out, size, "@%s.pk3@%s.pk3", name, local);
		else
			appendf(out, size, "@%s.pk3@%s.%08x.pk3", name, local, server_ref_sums[i]);
	}
	return out[0] != 0;
}

// FS_Restart: the search path again (new downloads), references cleared
void FS_Restart(void)
{
	pak_generation++;
	for (searchpath_t *s = search, *next; s; s = next) {
		next = s->next;
		if (s->pack) {
			for (int i = 0; i < s->pack->count; i++)
				free(s->pack->files[i].name);
			free(s->pack->files);
			free(s->pack->crcs);
			free(s->pack->comment);
			free(s->pack);
		}
		free(s);
	}
	search = NULL;
	Com_Printf("----- FS_Startup -----\nCurrent language: %s\n", language);
	if (fs_game->string[0])
		add_game(fs_game->string);
	add_game(BASEGAME);
	FS_Path_f();
}

static SDL_IOStream *open_home(const char *name, const char *mode)
{
	char path[MAX_OSPATH * 2];
	snprintf(path, sizeof path, "%s/%s", fs_homepath->string, name);
	char *slash = strrchr(path, '/');
	*slash = 0;
	SDL_CreateDirectory(path); // FS_CreatePath: the parents too
	*slash = '/';
	return SDL_IOFromFile(path, mode);
}

// a downloaded file: written as <name>.tmp under fs_homepath, renamed when complete
SDL_IOStream *FS_HomeOpenWrite(const char *name) { return open_home(name, "wb"); }

SDL_IOStream *FS_GameOpenMode(const char *name, const char *mode)
{
	char path[MAX_OSPATH * 2];
	snprintf(path, sizeof path, "%s/%s", fs_game->string[0] ? fs_game->string : BASEGAME, name);
	return open_home(path, mode);
}

SDL_IOStream *FS_GameOpenWrite(const char *name) { return FS_GameOpenMode(name, "wb"); }

int FS_HomeRename(const char *from, const char *to)
{
	char a[MAX_OSPATH * 2], b[MAX_OSPATH * 2];
	snprintf(a, sizeof a, "%s/%s", fs_homepath->string, from);
	snprintf(b, sizeof b, "%s/%s", fs_homepath->string, to);
	return SDL_RenamePath(a, b);
}

static int str_cmp(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

// "dir/name.ext" for every file directly in dir with that extension, in any pak or directory
// (downloaded: in the downloaded paks the server references only), lower case, each name once, sorted
static char **list_files(const char *dir, const char *ext, int *count, int downloaded)
{
	char prefix[MAX_OSPATH], host[MAX_OSPATH], name[MAX_OSPATH];
	normalize(prefix, dir, sizeof prefix);
	size_t plen = strlen(prefix), elen = strlen(ext);
	int n = 0, cap = 64;
	char **list = Z_Malloc(cap * sizeof *list);
	for (searchpath_t *s = search; s; s = s->next) {
		int k = 0;
		char **d = NULL;
		if (downloaded && (!s->pack || !s->pack->downloaded))
			continue;
		if (!s->pack && (!resolve(s->dir, dir, host, sizeof host) || !(d = list_dir(host))))
			continue;
		for (;;) {
			const char *f;
			if (s->pack) {
				if (k == s->pack->count || !pak_usable(s->pack))
					break;
				f = s->pack->files[k++].name;
			} else {
				if (!d[k])
					break;
				snprintf(name, sizeof name, "%s/%s", prefix, d[k++]);
				normalize(name, name, sizeof name);
				f = name;
			}
			size_t len = strlen(f);
			if (strncmp(f, prefix, plen) || f[plen] != '/' || !f[plen + 1] || strchr(f + plen + 1, '/') || len < elen ||
			    strcmp(f + len - elen, ext))
				continue;
			int i;
			for (i = 0; i < n && strcmp(list[i], f); i++)
				;
			if (i < n)
				continue;
			if (n + 1 == cap)
				list = realloc(list, (cap *= 2) * sizeof *list);
			list[n++] = CopyString(f);
		}
		free_list(d);
	}
	qsort(list, n, sizeof *list, str_cmp);
	list[n] = NULL;
	*count = n;
	return list;
}

char **FS_ListFiles(const char *dir, const char *ext, int *count) { return list_files(dir, ext, count, 0); }
char **FS_ListDownloadedFiles(const char *dir, const char *ext, int *count) { return list_files(dir, ext, count, 1); }

void FS_FreeFileList(char **list)
{
	for (char **l = list; *l; l++)
		free(*l);
	free(list);
}
int FS_FileExists(const char *path) { return FS_ReadFile(path, NULL) >= 0; }

static int has_pak(const char *dir) // any *.pk3 in a host directory
{
	char **entries = list_dir(dir);
	int found = 0;
	for (char **e = entries; e && *e && !found; e++) {
		size_t len = strlen(*e);
		found = len > 4 && !Q_stricmp(*e + len - 4, ".pk3");
	}
	free_list(entries);
	return found;
}

static int dir_cmp(const void *a, const void *b) { return Q_stricmp(*(char *const *)a, *(char *const *)b); }

// FS_GetModList (0x43b030): the game directories beside main/ under the base and home paths
// holding *.pk3 files, as "name\0description\0" pairs; the description is the first 48 bytes of
// <dir>/description.txt (home path first), else the name
int FS_GetModList(char *buf, int size)
{
	char *names[256], path[MAX_OSPATH * 2], resolved[MAX_OSPATH];
	int n = 0, count = 0, len = 0;
	const char *roots[2] = {fs_basepath->string, fs_homepath->string};
	for (int r = 0; r < 2; r++) {
		char **entries = list_dir(roots[r]);
		for (char **e = entries; e && *e && n < 256; e++) {
			int dup = 0;
			if ((*e)[0] == '.' || !Q_stricmp(*e, BASEGAME))
				continue;
			for (int i = 0; i < n && !dup; i++)
				dup = !Q_stricmp(names[i], *e);
			snprintf(path, sizeof path, "%s/%s", roots[r], *e);
			if (!dup && is_dir(path))
				names[n++] = CopyString(*e);
		}
		free_list(entries);
	}
	qsort(names, n, sizeof *names, dir_cmp); // ponytail: FindFirstFile's order is NTFS's, alphabetical
	for (int i = 0; i < n; i++) {
		int paks = 0;
		char desc[49] = "";
		for (int r = 0; r < 2 && !paks; r++)
			paks = resolve(roots[r], names[i], resolved, sizeof resolved) && has_pak(resolved);
		for (int r = 1; paks && r >= 0 && !desc[0]; r--) {
			snprintf(path, sizeof path, "%s/description.txt", names[i]);
			SDL_IOStream *f = resolve(roots[r], path, resolved, sizeof resolved) ? SDL_IOFromFile(resolved, "rb") : NULL;
			if (f) {
				desc[SDL_ReadIO(f, desc, 48)] = 0;
				SDL_CloseIO(f);
			}
		}
		if (!desc[0])
			SDL_strlcpy(desc, names[i], sizeof desc);
		int need = strlen(names[i]) + strlen(desc) + 2;
		if (paks && len + need < size) {
			memcpy(buf + len, names[i], strlen(names[i]) + 1);
			memcpy(buf + len + strlen(names[i]) + 1, desc, strlen(desc) + 1);
			len += need, count++;
		}
		free(names[i]);
	}
	return count;
}

static void strip_sep(char *p)
{
	size_t n = strlen(p);
	if (n > 1 && (p[n - 1] == '/' || p[n - 1] == '\\')) // SDL ends it with a separator ('\\' on Windows)
		p[n - 1] = 0;
}

void FS_Init(void)
{
	// the game data: the current directory's, else the one next to the executable (dropped into
	// the install and started from elsewhere: a desktop shortcut, a file manager)
	char cwd[MAX_OSPATH] = ".", tmp[MAX_OSPATH], *c = SDL_GetCurrentDirectory();
	const char *exe = SDL_GetBasePath();
	if (c) {
		SDL_strlcpy(cwd, c, sizeof cwd);
		strip_sep(cwd);
		SDL_free(c);
	}
	if (!resolve(cwd, BASEGAME, tmp, sizeof tmp) && exe) {
		char dir[MAX_OSPATH];
		SDL_strlcpy(dir, exe, sizeof dir);
		strip_sep(dir);
		if (resolve(dir, BASEGAME, tmp, sizeof tmp))
			SDL_strlcpy(cwd, dir, sizeof cwd);
	}
	fs_basepath = Cvar_Get("fs_basepath", cwd, CVAR_INIT);
	// configs, downloads, screenshots: in the install as the original, else (Program Files, a
	// read-only folder: no UAC virtualization for a 64-bit exe) in the user's data folder
	char home[MAX_OSPATH];
	SDL_strlcpy(home, fs_basepath->string, sizeof home);
	snprintf(tmp, sizeof tmp, "%s/.libcod1_write_test", fs_basepath->string);
	SDL_IOStream *w;
	if (Cvar_Find("fs_homepath")) // given: the install untouched
		;
	else if ((w = SDL_IOFromFile(tmp, "wb"))) {
		SDL_CloseIO(w);
		SDL_RemovePath(tmp);
	} else {
		char *pref = SDL_GetPrefPath(NULL, "libcod1");
		if (pref) {
			SDL_strlcpy(home, pref, sizeof home);
			strip_sep(home);
			SDL_free(pref);
		}
	}
	fs_homepath = Cvar_Get("fs_homepath", home, CVAR_INIT);
	fs_game = Cvar_Get("fs_game", "", CVAR_INIT | CVAR_SYSTEMINFO);
	char loc[MAX_OSPATH];
	char *text = resolve(fs_basepath->string, "localization.txt", loc, sizeof loc) ? SDL_LoadFile(loc, NULL) : NULL;
	if (text) {
		if (sscanf(text, "%63s", language) != 1)
			strcpy(language, "english");
		for (char *l = language; *l; l++)
			*l = tolower((unsigned char)*l);
		SDL_free(text);
	}
	Com_Printf("----- FS_Startup -----\nCurrent language: %s\n", language);
	if (fs_game->string[0])
		add_game(fs_game->string);
	add_game(BASEGAME);
	if (!search)
		Com_Error("Couldn't find the game data (no %s/ in %s): run from the game folder or +set fs_basepath <dir>",
			  BASEGAME, fs_basepath->string);
	FS_Path_f();
	Cmd_AddCommand("path", FS_Path_f);
	char dir[MAX_OSPATH];
	snprintf(dir, sizeof dir, "%s/%s", fs_basepath->string, BASEGAME);
	count_languages(dir); // ponytail: the base game's only, by pk3 names (the original: by the paks' contents)
	FS_SetLanguagesAvailable();
}

// cl_languagesavailable (0x4a9b10): at FS startup and again after the configs and autoconfigure
void FS_SetLanguagesAvailable(void)
{
	char n[16];
	snprintf(n, sizeof n, "%d", num_langs);
	Cvar_Get("cl_languagesavailable", "0", 0);
	Cvar_Set("cl_languagesavailable", n);
}
