// Widescreen display modes for MP 1.1.
// Engine: R_GetModeInfo reads a 13-entry table (4:3 era); its two references are pointed at a
// larger table: stock 0-12, then 13 = native desktop, 14.. = common 16:9 sizes.
// Menu: the video options list is a fixed cvarFloatList in ui/options_graphics.menu. At
// startup we write main/zzzzz_cod1_modes.pk3 holding that menu (taken from the player's own
// localized pak) with the new modes added. Pure servers ignore extra paks: stock list there.
#define _GNU_SOURCE
#include "win.h"
#include <dirent.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <zlib.h>

void desktop_size(int *w, int *h); // window.c

struct vidmode {
	const char *desc;
	int w, h;
	float pixel_aspect;
};

#define STOCK_MODES 13
static struct vidmode modes[STOCK_MODES + 7];
static int mode_count;
static char native_desc[64];

static const struct {
	int w, h;
} extra[] = {{1280, 720}, {1366, 768}, {1600, 900}, {1920, 1080}, {2560, 1440}, {3840, 2160}};

static void write_pk3(int native_w, int native_h);

void vidmodes_patch(uint8_t *count_ref, uint8_t *table_ref, uint32_t stock_table, uint32_t stock_count)
{
	if (memcmp(count_ref, "\x3b\x05", 2) || memcmp(count_ref + 2, &stock_count, 4) || table_ref[0] != 0x05 ||
		memcmp(table_ref + 1, &stock_table, 4) || *(int *)(uintptr_t)stock_count != STOCK_MODES) {
		trace("vidmodes: exe bytes differ, not patched\n");
		return;
	}
	memcpy(modes, (void *)(uintptr_t)stock_table, sizeof(struct vidmode) * STOCK_MODES);
	int w, h;
	desktop_size(&w, &h);
	snprintf(native_desc, sizeof native_desc, "Mode 13: %dx%d (native)", w, h);
	modes[STOCK_MODES] = (struct vidmode){native_desc, w, h, 1};
	mode_count = STOCK_MODES + 1;
	for (size_t i = 0; i < sizeof extra / sizeof *extra; i++) {
		char *d;
		if (asprintf(&d, "Mode %d: %dx%d", mode_count, extra[i].w, extra[i].h) < 0)
			abort();
		modes[mode_count++] = (struct vidmode){d, extra[i].w, extra[i].h, 1};
	}
	uint32_t t = (uint32_t)(uintptr_t)modes, c = (uint32_t)(uintptr_t)&mode_count;
	memcpy(table_ref + 1, &t, 4);
	memcpy(count_ref + 2, &c, 4);
	trace("vidmodes: %d modes, native %dx%d\n", mode_count, w, h);
	write_pk3(w, h);
}

// ---- pk3 (zip) helpers

#define U16(p) ((p)[0] | (p)[1] << 8)
#define U32(p) ((uint32_t)U16(p) | (uint32_t)U16((p) + 2) << 16)

static uint8_t *read_file(const char *path, long *len)
{
	FILE *f = fopen(path, "rb");
	if (!f)
		return NULL;
	fseek(f, 0, SEEK_END);
	*len = ftell(f);
	uint8_t *buf = malloc(*len);
	fseek(f, 0, SEEK_SET);
	if (fread(buf, 1, *len, f) != (size_t)*len) {
		free(buf);
		buf = NULL;
	}
	fclose(f);
	return buf;
}

// returns a malloc'd NUL-terminated copy of one entry, or NULL
static char *zip_extract(const uint8_t *z, long len, const char *want)
{
	long eocd = len - 22;
	while (eocd >= 0 && U32(z + eocd) != 0x06054b50)
		eocd--;
	if (eocd < 0)
		return NULL;
	const uint8_t *c = z + U32(z + eocd + 16);
	for (int i = 0, n = U16(z + eocd + 10); i < n; i++) {
		int method = U16(c + 10), name_len = U16(c + 28);
		uint32_t csize = U32(c + 20), size = U32(c + 24), local = U32(c + 42);
		if (name_len == (int)strlen(want) && !strncasecmp((const char *)c + 46, want, name_len)) {
			const uint8_t *data = z + local + 30 + U16(z + local + 26) + U16(z + local + 28);
			char *out = malloc(size + 1);
			out[size] = 0;
			if (method == 0)
				memcpy(out, data, size);
			else {
				z_stream s = {.next_in = (Bytef *)data, .avail_in = csize, .next_out = (Bytef *)out, .avail_out = size};
				if (inflateInit2(&s, -MAX_WBITS) != Z_OK || inflate(&s, Z_FINISH) != Z_STREAM_END) {
					free(out);
					out = NULL;
				}
				inflateEnd(&s);
			}
			return out;
		}
		c += 46 + name_len + U16(c + 30) + U16(c + 32);
	}
	return NULL;
}

static void put16(FILE *f, int v) { fputc(v & 0xff, f), fputc(v >> 8 & 0xff, f); }
static void put32(FILE *f, uint32_t v) { put16(f, v & 0xffff), put16(f, v >> 16); }

// one stored (uncompressed) file
static int zip_write(const char *path, const char *name, const char *data, size_t size)
{
	FILE *f = fopen(path, "wb");
	if (!f)
		return 0;
	uint32_t crc = crc32(0, (const Bytef *)data, size);
	size_t nl = strlen(name);
	put32(f, 0x04034b50), put16(f, 10), put16(f, 0), put16(f, 0), put32(f, 0);
	put32(f, crc), put32(f, size), put32(f, size), put16(f, nl), put16(f, 0);
	fwrite(name, 1, nl, f);
	fwrite(data, 1, size, f);
	long cd = ftell(f);
	put32(f, 0x02014b50), put16(f, 20), put16(f, 10), put16(f, 0), put16(f, 0), put32(f, 0);
	put32(f, crc), put32(f, size), put32(f, size), put16(f, nl), put16(f, 0), put16(f, 0);
	put16(f, 0), put16(f, 0), put32(f, 0), put32(f, 0);
	fwrite(name, 1, nl, f);
	long end = ftell(f);
	put32(f, 0x06054b50), put16(f, 0), put16(f, 0), put16(f, 1), put16(f, 1);
	put32(f, end - cd), put32(f, cd), put16(f, 0);
	return fclose(f) == 0;
}

static void write_pk3(int native_w, int native_h)
{
	const char *menu_name = "ui/options_graphics.menu";
	char main_dir[4200], best[256] = "";
	snprintf(main_dir, sizeof main_dir, "%s", host_path("main"));
	DIR *d = opendir(main_dir);
	if (!d)
		return;
	for (struct dirent *e; (e = readdir(d));) // highest-priority localized pak that has the menu
		if (!strncasecmp(e->d_name, "localized_", 10) && strcasestr(e->d_name, ".pk3") && strcasecmp(e->d_name, best) > 0) {
			char p[4500];
			long len;
			snprintf(p, sizeof p, "%s/%s", main_dir, e->d_name);
			uint8_t *z = read_file(p, &len);
			char *m = z ? zip_extract(z, len, menu_name) : NULL;
			if (m)
				snprintf(best, sizeof best, "%s", e->d_name);
			free(m);
			free(z);
		}
	closedir(d);
	if (!best[0])
		return;

	char p[4500];
	long len;
	snprintf(p, sizeof p, "%s/%s", main_dir, best);
	uint8_t *z = read_file(p, &len);
	char *menu = zip_extract(z, len, menu_name);
	free(z);
	const char *anchor = "\"@MENU_20481536\" 10";
	char *at = menu ? strstr(menu, anchor) : NULL;
	if (!at) {
		trace("vidmodes: menu list not found in %s\n", best);
		free(menu);
		return;
	}
	char added[512];
	snprintf(added, sizeof added,
		" \"Native %dx%d\" 13 \"1280x720\" 14 \"1366x768\" 15 \"1600x900\" 16 \"1920x1080\" 17 \"2560x1440\" 18 \"3840x2160\" 19",
		native_w, native_h);
	size_t head = at + strlen(anchor) - menu, total = strlen(menu) + strlen(added);
	char *out = malloc(total + 1);
	memcpy(out, menu, head);
	strcpy(out + head, added);
	strcat(out, menu + head);

	char dst[4500];
	snprintf(dst, sizeof dst, "%s/zzzzz_cod1_modes.pk3", main_dir);
	long old_len;
	uint8_t *old = read_file(dst, &old_len);
	char *old_menu = old ? zip_extract(old, old_len, menu_name) : NULL;
	if (!old_menu || strcmp(old_menu, out)) // rewrite only when it changes (native size, game files)
		trace("vidmodes: %s %s\n", zip_write(dst, menu_name, out, total) ? "wrote" : "could not write", dst);
	free(old_menu);
	free(old);
	free(out);
	free(menu);
}
