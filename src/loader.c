// Maps the original PE images into this 32-bit process and runs them
#define _GNU_SOURCE
#include "win.h"
#include <asm/ldt.h>
#include <ctype.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>

extern const struct module_def *const builtin_modules[];

static char gamedir[4096];
static int tracing;

const char *game_dir(void) { return gamedir; }

void trace(const char *fmt, ...)
{
	if (!tracing)
		return;
	va_list ap;
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
}

// ---- TEB through an LDT entry in fs

static struct teb main_teb;
static DWORD fake_peb[0x100];

void teb_setup(void *stack_hi, size_t stack_size)
{
	static int next_entry;
	struct teb *t = main_teb.self ? calloc(1, sizeof *t) : &main_teb;
	t->seh = (void *)-1;
	t->stack_base = stack_hi;
	t->stack_limit = (char *)stack_hi - stack_size;
	t->self = t;
	t->pid = getpid();
	t->tid = gettid();
	t->peb = fake_peb;

	struct user_desc d = {
		.entry_number = __atomic_fetch_add(&next_entry, 1, __ATOMIC_SEQ_CST),
		.base_addr = (uintptr_t)t,
		.limit = 0xfffff,
		.seg_32bit = 1,
		.limit_in_pages = 1,
		.useable = 1,
	};
	if (syscall(SYS_modify_ldt, 1, &d, sizeof d)) {
		perror("modify_ldt");
		exit(1);
	}
	uint16_t sel = (d.entry_number << 3) | 7;
	__asm__ volatile("movw %w0, %%fs" ::"q"(sel));
}

struct teb *teb_current(void)
{
	struct teb *t;
	__asm__("movl %%fs:0x18, %0" : "=r"(t));
	return t;
}

// ---- stubs for imports we don't implement yet

__attribute__((used)) static void unimplemented(const char *name, void *caller)
{
	fprintf(stderr, "unimplemented: %s (called from %p)\n", name, caller);
	abort();
}

static void *make_stub(const char *dll, const char *name)
{
	static uint8_t *page;
	static size_t used = 4096;
	if (used + 10 > 4096) {
		page = mmap(NULL, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		used = 0;
	}
	char *label;
	if (asprintf(&label, "%s!%s", dll, name) < 0)
		abort();
	uint8_t *p = page + used;
	p[0] = 0x68; // push label
	memcpy(p + 1, &label, 4);
	p[5] = 0xe8; // call unimplemented
	int32_t rel = (int32_t)((uint8_t *)unimplemented - (p + 10));
	memcpy(p + 6, &rel, 4);
	used += 10;
	return p;
}

// ---- PE images

struct image {
	struct image *next;
	char name[64]; // lowercase file name
	uint8_t *base;
};
static struct image *images;
HMODULE exe_base;

#define RVA(b, r) ((void *)((b) + (r)))
#define U16(p) (*(uint16_t *)(p))
#define U32(p) (*(uint32_t *)(p))

static uint8_t *nt_headers(uint8_t *b) { return b + U32(b + 0x3c); }
static uint8_t *data_dir(uint8_t *b, int i) { return nt_headers(b) + 0x78 + i * 8; }

void *pe_export(HMODULE mod, const char *name)
{
	uint8_t *b = mod;
	uint8_t *dd = data_dir(b, 0);
	if (!U32(dd + 4))
		return NULL;
	uint8_t *ed = RVA(b, U32(dd));
	uint32_t *names = RVA(b, U32(ed + 0x20));
	uint16_t *ords = RVA(b, U32(ed + 0x24));
	uint32_t *funcs = RVA(b, U32(ed + 0x1c));
	if ((uintptr_t)name < 0x10000) // by ordinal
		return RVA(b, funcs[(uintptr_t)name - U32(ed + 0x10)]);
	for (uint32_t i = 0; i < U32(ed + 0x18); i++)
		if (!strcmp(RVA(b, names[i]), name))
			return RVA(b, funcs[ords[i]]);
	return NULL;
}

static void *table_lookup(const struct export *e, const char *name)
{
	for (; e && e->name; e++)
		if (!strcmp(e->name, name))
			return e->fn;
	return NULL;
}

// loaded images first: a real DLL in the game dir (mss32.dll) wins over a built-in fallback
void *module_lookup(const char *dll, const char *name)
{
	for (struct image *im = images; im; im = im->next)
		if (!strcasecmp(im->name, dll))
			return pe_export(im->base, name);
	for (const struct module_def *const *m = builtin_modules; *m; m++)
		if (!strcasecmp((*m)->name, dll)) {
			void *fn = table_lookup((*m)->exports, name);
			if (!fn)
				fn = table_lookup((*m)->more, name);
			if (!fn && (*m)->resolve)
				fn = (*m)->resolve(name);
			return fn;
		}
	return NULL;
}

// an import from a DLL that sits in the game dir (mss32.dll) loads that file
static void load_dependency(const char *dll)
{
	for (struct image *im = images; im; im = im->next)
		if (!strcasecmp(im->name, dll))
			return;
	const char *path = host_path(dll);
	if (access(path, F_OK) == 0)
		pe_load(path);
}

// import hooks: our function replaces DLL!name for every importer; *real gets the original
struct hook {
	const char *dll, *name;
	void *fn, **real;
};
extern const struct hook hooks[];

static void *hooked(const char *dll, const char *name, void *fn)
{
	for (const struct hook *h = hooks; h->dll; h++)
		if (!strcasecmp(h->dll, dll) && !strcmp(h->name, name)) {
			*h->real = fn;
			return h->fn ? h->fn : fn; // NULL: only capture the original
		}
	return fn;
}

static void resolve_imports(uint8_t *b)
{
	uint8_t *dd = data_dir(b, 1);
	if (!U32(dd + 4))
		return;
	for (uint8_t *d = RVA(b, U32(dd)); U32(d + 12); d += 20) {
		const char *dll = RVA(b, U32(d + 12));
		load_dependency(dll);
		uint32_t *lookup = RVA(b, U32(d) ? U32(d) : U32(d + 16));
		uint32_t *iat = RVA(b, U32(d + 16));
		for (; *lookup; lookup++, iat++) {
			const char *name;
			char ordname[16];
			if (*lookup & 0x80000000) {
				snprintf(ordname, sizeof ordname, "#%u", *lookup & 0xffff);
				name = ordname;
			} else
				name = RVA(b, *lookup + 2);
			void *fn = module_lookup(dll, name);
			*iat = (uint32_t)(uintptr_t)(fn ? hooked(dll, name, fn) : make_stub(dll, name));
		}
	}
}

static void apply_relocs(uint8_t *b, uint32_t delta)
{
	uint8_t *dd = data_dir(b, 5);
	uint8_t *p = RVA(b, U32(dd)), *end = p + U32(dd + 4);
	while (p < end && U32(p + 4)) {
		uint32_t page = U32(p), size = U32(p + 4);
		for (uint16_t *e = (uint16_t *)(p + 8); (uint8_t *)e < p + size; e++)
			if (*e >> 12 == 3) // HIGHLOW
				*(uint32_t *)(b + page + (*e & 0xfff)) += delta;
		p += size;
	}
}

HMODULE pe_load(const char *path)
{
	const char *slash = strrchr(path, '/');
	const char *file = slash ? slash + 1 : path;
	for (struct image *im = images; im; im = im->next)
		if (!strcasecmp(im->name, file))
			return im->base;

	FILE *f = fopen(path, "rb");
	if (!f)
		return NULL;
	fseek(f, 0, SEEK_END);
	long len = ftell(f);
	uint8_t *raw = malloc(len);
	fseek(f, 0, SEEK_SET);
	if (fread(raw, 1, len, f) != (size_t)len)
		abort();
	fclose(f);

	uint8_t *nt = nt_headers(raw);
	uint32_t want = U32(nt + 0x34), size = U32(nt + 0x50);
	// ponytail: whole image RWX, per-section protections only if something relies on them
	int prot = PROT_READ | PROT_WRITE | PROT_EXEC;
	uint8_t *b = mmap((void *)(uintptr_t)want, size, prot, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
	if (b == MAP_FAILED || b != (uint8_t *)(uintptr_t)want) {
		if (!U32(data_dir(raw, 5) + 4)) {
			fprintf(stderr, "%s: cannot map at %#x and has no relocations\n", path, want);
			exit(1);
		}
		if (b != MAP_FAILED)
			munmap(b, size);
		b = mmap(NULL, size, prot, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	}
	memcpy(b, raw, U32(nt + 0x54)); // headers
	uint8_t *sec = nt + 0x18 + U16(nt + 0x14);
	for (int i = 0; i < U16(nt + 6); i++, sec += 40) {
		uint32_t vsize = U32(sec + 8), va = U32(sec + 12), rsize = U32(sec + 16), roff = U32(sec + 20);
		memcpy(b + va, raw + roff, rsize < vsize || !vsize ? rsize : vsize);
	}
	free(raw);
	if ((uintptr_t)b != want)
		apply_relocs(b, (uintptr_t)b - want);

	struct image *im = calloc(1, sizeof *im);
	for (size_t i = 0; file[i] && i < sizeof im->name - 1; i++)
		im->name[i] = tolower((unsigned char)file[i]);
	im->base = b;
	im->next = images;
	images = im;
	trace("loaded %s at %p\n", file, b);

	resolve_imports(b);
	patches_apply(im->name, b);
	if (U16(nt_headers(b) + 0x16) & 0x2000) { // IMAGE_FILE_DLL: DllMain(DLL_PROCESS_ATTACH)
		BOOL(WINAPI * dllmain)(HMODULE, DWORD, void *) = pe_entry(b);
		if (dllmain && !dllmain(b, 1, NULL))
			trace("%s: DllMain failed\n", file);
	}
	return b;
}

int pe_is_image(HMODULE mod)
{
	for (struct image *im = images; im; im = im->next)
		if (im->base == mod)
			return 1;
	return 0;
}

const char *pe_name(HMODULE mod)
{
	for (struct image *im = images; im; im = im->next)
		if (im->base == mod)
			return im->name;
	return NULL;
}

void pe_unload(HMODULE mod)
{
	for (struct image **p = &images; *p; p = &(*p)->next)
		if ((*p)->base == mod) {
			struct image *im = *p;
			*p = im->next;
			munmap(im->base, U32(nt_headers(im->base) + 0x50));
			free(im);
			return;
		}
}

void *pe_entry(HMODULE mod)
{
	uint32_t ep = U32(nt_headers(mod) + 0x28);
	return ep ? RVA((uint8_t *)mod, ep) : NULL;
}

// ---- setup shared by the game launcher and the tests

char *win_cmdline;

void loader_init(void)
{
	char stack_probe;
	tracing = getenv("LIBCOD1_TRACE") != NULL;
	if (!getcwd(gamedir, sizeof gamedir))
		exit(1);
	teb_setup(&stack_probe, 8 << 20);
}
