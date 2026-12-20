// ADVAPI32: registry kept in <gamedir>/registry.txt as "key\value=type:hex" lines
#define _GNU_SOURCE
#include "win.h"
#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define ERROR_SUCCESS 0
#define ERROR_FILE_NOT_FOUND 2
#define ERROR_MORE_DATA 234

struct value {
	struct value *next;
	char *key; // "hklm\software\...\name", lowercase
	DWORD type, size;
	BYTE *data;
};
static struct value *values;
static int loaded;

static const char *reg_file(void)
{
	static char path[4200];
	snprintf(path, sizeof path, "%s/registry.txt", game_dir());
	return path;
}

static struct value *find(const char *key)
{
	for (struct value *v = values; v; v = v->next)
		if (!strcmp(v->key, key))
			return v;
	return NULL;
}

static struct value *put(const char *key, DWORD type, const BYTE *data, DWORD size)
{
	struct value *v = find(key);
	if (!v) {
		v = calloc(1, sizeof *v);
		v->key = strdup(key);
		v->next = values;
		values = v;
	}
	free(v->data);
	v->type = type;
	v->size = size;
	v->data = malloc(size + 1);
	memcpy(v->data, data, size);
	return v;
}

static void load(void)
{
	if (loaded++)
		return;
	FILE *f = fopen(reg_file(), "r");
	if (!f)
		return;
	char line[4096];
	while (fgets(line, sizeof line, f)) {
		char *eq = strrchr(line, '=');
		if (!eq)
			continue;
		*eq = 0;
		DWORD type = strtoul(eq + 1, &eq, 10);
		BYTE data[2048];
		DWORD n = 0;
		for (eq++; isxdigit((BYTE)eq[0]) && isxdigit((BYTE)eq[1]) && n < sizeof data; eq += 2) {
			char hex[3] = {eq[0], eq[1], 0};
			data[n++] = strtoul(hex, NULL, 16);
		}
		put(line, type, data, n);
	}
	fclose(f);
}

static void save(void)
{
	FILE *f = fopen(reg_file(), "w");
	if (!f)
		return;
	for (struct value *v = values; v; v = v->next) {
		fprintf(f, "%s=%u:", v->key, v->type);
		for (DWORD i = 0; i < v->size; i++)
			fprintf(f, "%02x", v->data[i]);
		fputc('\n', f);
	}
	fclose(f);
}

static char *key_path(HANDLE parent, LPCSTR sub)
{
	const char *base;
	switch ((uintptr_t)parent) {
	case 0x80000000: base = "hkcr"; break;
	case 0x80000001: base = "hkcu"; break;
	case 0x80000002: base = "hklm"; break;
	case 0x80000003: base = "hku"; break;
	default: base = parent; break;
	}
	char *p;
	if (asprintf(&p, "%s%s%s", base, sub && *sub ? "\\" : "", sub ? sub : "") < 0)
		abort();
	for (char *c = p; *c; c++)
		*c = tolower((BYTE)*c);
	return p;
}

static LONG WINAPI RegOpenKeyA(HANDLE parent, LPCSTR sub, HANDLE *out)
{
	load();
	*out = key_path(parent, sub);
	return ERROR_SUCCESS;
}

static LONG WINAPI RegCreateKeyA(HANDLE parent, LPCSTR sub, HANDLE *out) { return RegOpenKeyA(parent, sub, out); }

static LONG WINAPI RegCloseKey(HANDLE k)
{
	if ((uintptr_t)k < 0x80000000u || (uintptr_t)k > 0x80000010u)
		free(k);
	return ERROR_SUCCESS;
}

static LONG WINAPI RegQueryValueExA(HANDLE k, LPCSTR name, DWORD *res, DWORD *type, BYTE *data, DWORD *size)
{
	(void)res;
	char *key = key_path(k, name ? name : "");
	struct value *v = find(key);
	trace("RegQueryValueEx(%s) -> %s\n", key, v ? "found" : "missing");
	free(key);
	if (!v)
		return ERROR_FILE_NOT_FOUND;
	if (type)
		*type = v->type;
	if (data && size && *size < v->size) {
		*size = v->size;
		return ERROR_MORE_DATA;
	}
	if (data)
		memcpy(data, v->data, v->size);
	if (size)
		*size = v->size;
	return ERROR_SUCCESS;
}

static LONG WINAPI RegSetValueExA(HANDLE k, LPCSTR name, DWORD res, DWORD type, const BYTE *data, DWORD size)
{
	(void)res;
	char *key = key_path(k, name ? name : "");
	put(key, type, data, size);
	free(key);
	save();
	return ERROR_SUCCESS;
}

static BOOL WINAPI GetUserNameA(LPSTR buf, DWORD *size)
{
	const char *u = getenv("USER");
	snprintf(buf, *size, "%s", u ? u : "player");
	*size = strlen(buf) + 1;
	return TRUE;
}

const struct export advapi32_exports[] = {
	EXPORT(RegOpenKeyA), EXPORT(RegCreateKeyA), EXPORT(RegCloseKey), EXPORT(RegQueryValueExA),
	EXPORT(RegSetValueExA), EXPORT(GetUserNameA), {0}};

static HANDLE WINAPI ShellExecuteA(HWND w, LPCSTR op, LPCSTR file, LPCSTR params, LPCSTR dir, int show)
{
	(void)w, (void)dir, (void)show;
	fprintf(stderr, "ShellExecute(%s, %s %s) ignored\n", op ? op : "open", file, params ? params : "");
	return (HANDLE)33;
}

const struct export shell32_exports[] = {EXPORT(ShellExecuteA), {0}};
