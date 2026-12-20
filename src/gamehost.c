// libcod1_32 only (the test rig, STATUS "Next steps"): the original game DLL (game_mp_x86.dll,
// gamex86.dll) mapped by the PE loader into our 32-bit engine build, until our own game logic exists
#include "win.h"
#include <stdlib.h>
#include <string.h>

static HMODULE game;

// SV_ShutdownGameProgs' FreeLibrary: the next load maps the DLL afresh (its statics reset)
void Sys_UnloadGameDll(void)
{
	if (game)
		pe_unload(game), game = NULL;
}

// returns the DLL's vmMain after handing it `syscall` through dllEntry; NULL when missing
void *Sys_LoadGameDll(const char *name, int (*syscall)(int, ...))
{
	static int ready;
	if (!ready++) {
		win_cmdline = strdup("libcod1_32");
		loader_init(); // TEB in fs: the DLL's CRT reads it
	}
	HMODULE m = game = pe_load(host_path(name));
	if (!m)
		return NULL;
	void (*entry)(void *) = pe_export(m, "dllEntry");
	void *vm = pe_export(m, "vmMain");
	if (!entry || !vm)
		return NULL;
	entry((void *)syscall);
	return vm;
}
