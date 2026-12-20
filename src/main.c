// libcod1-loader [Game.exe] [+set ...]: runs the original exe from the current directory
#define _GNU_SOURCE
#include "win.h"
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

// Hybrid laptops render on the iGPU by default. If the NVIDIA driver is installed, ask glvnd
// for it (PRIME render offload) on both EGL (Wayland, offscreen) and GLX (X11).
// LIBCOD1_GPU=default leaves the choice to the system.
static void pick_gpu(void)
{
	const char *egl = "/usr/share/glvnd/egl_vendor.d/10_nvidia.json";
	const char *gpu = getenv("LIBCOD1_GPU");
	if ((gpu && !strcmp(gpu, "default")) || access(egl, R_OK))
		return;
	setenv("__NV_PRIME_RENDER_OFFLOAD", "1", 0);
	setenv("__GLX_VENDOR_LIBRARY_NAME", "nvidia", 0);
	setenv("__EGL_VENDOR_LIBRARY_FILENAMES", egl, 0);
	setenv("__VK_LAYER_NV_optimus", "NVIDIA_only", 0); // for Zink (GL on Vulkan)
}

int main(int argc, char **argv)
{
	const char *exe = "CoDMP.exe";
	if (argc > 1 && strcasestr(argv[1], ".exe")) {
		exe = argv[1];
		argv++, argc--;
	}
	size_t n = strlen(exe) + 1;
	for (int i = 1; i < argc; i++)
		n += strlen(argv[i]) + 1;
	win_cmdline = calloc(1, n + 1);
	strcpy(win_cmdline, exe);
	for (int i = 1; i < argc; i++) {
		strcat(win_cmdline, " ");
		strcat(win_cmdline, argv[i]);
	}

	pick_gpu();
	loader_init();
	HMODULE m = exe_base = pe_load(exe);
	if (!m) {
		fprintf(stderr, "%s not found in %s\n", exe, game_dir());
		return 1;
	}
	void(WINAPI * entry)(void) = pe_entry(m);
	trace("entry %p\n", (void *)entry);
	entry();
	return 0;
}
