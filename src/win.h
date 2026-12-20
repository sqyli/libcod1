// Win32 ABI subset used by the original binaries (32-bit only)
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>

#define WINAPI __attribute__((stdcall))

typedef uint32_t DWORD;
typedef int32_t LONG;
typedef uint16_t WORD;
typedef uint8_t BYTE;
typedef int BOOL;
typedef unsigned int UINT;
typedef void *HANDLE;
typedef void *HMODULE;
typedef void *HWND;
typedef void *HDC;
typedef char *LPSTR;
typedef const char *LPCSTR;
typedef uint16_t WCHAR;

#define TRUE 1
#define FALSE 0
#define INVALID_HANDLE_VALUE ((HANDLE)(intptr_t)-1)

struct export {
	const char *name;
	void *fn;
};

struct module_def {
	const char *name; // lowercase, with .dll
	const struct export *exports;
	void *(*resolve)(const char *name); // for names not in exports
	const struct export *more;	   // second table (functions living in another file)
};

#define EXPORT(f) {#f, (void *)f}

// per-thread information block, fs:[0] points here
struct teb {
	void *seh;	 // 0x00
	void *stack_base;	 // 0x04
	void *stack_limit; // 0x08
	void *subsystem;	 // 0x0c
	void *fiber;	 // 0x10
	void *arbitrary;	 // 0x14
	struct teb *self;	 // 0x18
	void *env;	 // 0x1c
	DWORD pid;	 // 0x20
	DWORD tid;	 // 0x24
	void *rpc;	 // 0x28
	void *tls_ptr;	 // 0x2c
	void *peb;	 // 0x30
	DWORD last_error;	 // 0x34
	BYTE pad[0xe10 - 0x38];
	void *tls[64];	 // 0xe10
};

struct teb *teb_current(void);
void teb_setup(void *stack_hi, size_t stack_size);

// loader.c
HMODULE pe_load(const char *path);
void *pe_export(HMODULE mod, const char *name);
void *pe_entry(HMODULE mod);
int pe_is_image(HMODULE mod);
const char *pe_name(HMODULE mod);
void pe_unload(HMODULE mod);
extern HMODULE exe_base;
extern char *win_cmdline;
const struct module_def *builtin_find(const char *dll);
void *module_lookup(const char *dll, const char *name);
const char *game_dir(void);
void loader_init(void);

// hooks.c: GetProcAddress results for the game DLLs can be wrapped
void *export_hook(const char *module, const char *name, void *fn);

// patches.c
void patches_apply(const char *module, HMODULE base);

// opengl32.c
void *stdcall_thunk(void *cdecl_fn, int argbytes);

// path.c: Windows path -> host path (case-insensitive), returns static buffer
const char *host_path(const char *winpath);
void win_path(const char *host, char *out, size_t size);

void trace(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
