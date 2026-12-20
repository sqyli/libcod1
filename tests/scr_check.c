// scr_check <script>...: compiles stock scripts (names without .gsc) with our GSC compiler; every
// builtin name is accepted. The engine's FS reads the MP 1.1 install (LIBCOD1_MP11) or LIBCOD1_FS_BASE.
#include "../engine/scr_local.h"
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

static void *any_builtin(const char **name, int *developer)
{
	(void)name;
	*developer = 0;
	return (void *)any_builtin;
}

int main(int argc, char **argv)
{
	char dir[1024];
	const char *env = getenv("LIBCOD1_MP11");
	snprintf(dir, sizeof dir, "%s/Downloads/Call of Duty - R", getenv("HOME"));
	if (env)
		snprintf(dir, sizeof dir, "%s", env);
	if (access(dir, F_OK)) {
		printf("scr_check: skipped, no %s\n", dir);
		return 0;
	}
	Cvar_Init();
	Cmd_Init();
	Cvar_Get("fs_basepath", dir, CVAR_INIT);
	FS_Init();
	SL_Init();
	scr_game_getfunction = scr_game_getmethod = any_builtin;
	int files = 0;
	for (int i = 1; i < argc; i++) {
		char name[256];
		Scr_CanonicalFilename(name, argv[i], sizeof name);
		if (!Scr_CompileFile(SL_GetString(name, 1))) {
			printf("scr_check: %s missing\n", name);
			return 1;
		}
		files++;
	}
	Scr_LinkFunctions();
	printf("scr_check: %d scripts, %d functions, %d bytes of code, %d strings\n", files, scr_num_functions, scr_code_len,
	       SL_NumStrings());
	return 0;
}
