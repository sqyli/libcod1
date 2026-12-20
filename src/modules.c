// Built-in replacements for the Windows DLLs the game imports
#include "win.h"
#include <strings.h>

extern const struct export kernel32_exports[], user32_exports[], gdi32_exports[], ddraw_exports[], winmm_exports[],
	advapi32_exports[], shell32_exports[];
extern const struct export sync_exports[], waveout_exports[];
extern const struct module_def opengl32_module, mss32_module, wsock32_module;

#define MODULE(var, dll, table, more) static const struct module_def var = {dll, table, NULL, more};
MODULE(kernel32, "kernel32.dll", kernel32_exports, sync_exports)
MODULE(user32, "user32.dll", user32_exports, NULL)
MODULE(gdi32, "gdi32.dll", gdi32_exports, NULL)
MODULE(advapi32, "advapi32.dll", advapi32_exports, NULL)
MODULE(shell32, "shell32.dll", shell32_exports, NULL)
MODULE(winmm, "winmm.dll", winmm_exports, waveout_exports)
MODULE(ddraw, "ddraw.dll", ddraw_exports, NULL)

const struct module_def *const builtin_modules[] = {
	&kernel32, &user32, &gdi32, &advapi32, &shell32, &winmm, &wsock32_module, &ddraw, &mss32_module, &opengl32_module, NULL,
};

const struct module_def *builtin_find(const char *dll)
{
	for (const struct module_def *const *m = builtin_modules; *m; m++)
		if (!strcasecmp((*m)->name, dll))
			return *m;
	return NULL;
}
