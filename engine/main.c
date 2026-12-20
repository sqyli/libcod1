// libcod1 engine: entry point and frame loop. Runs while there are commands to run, a
// connection is up or a window is open; --console reads console lines from stdin.
// DEDICATED (build/libcod1_ded): the server alone, no client, view or sound; it reads stdin and
// runs until quit.
#include "common.h"
#include "net.h"
#include "xanim.h"
#ifndef DEDICATED
#include "renderer.h"
#include "snd.h"
#endif
#include <SDL3/SDL_mutex.h>
#include <SDL3/SDL_thread.h>
#include <SDL3/SDL_timer.h>
#include <stdio.h>
#include <string.h>

static int quit;

static void Com_Quit_f(void) { quit = 1; }

static int64_t now_ms(void) { return (int64_t)SDL_GetTicks(); }

// --console: a thread reads stdin lines (blocking, any platform); the frame takes what came in
static SDL_Mutex *console_lock;
static char console_text[MAX_STRING_CHARS * 4];
static int console_eof;

static int SDLCALL console_thread(void *unused)
{
	(void)unused;
	char line[MAX_STRING_CHARS];
	while (fgets(line, sizeof line, stdin)) {
		SDL_LockMutex(console_lock);
		size_t n = strlen(console_text);
		snprintf(console_text + n, sizeof console_text - n, "%s", line); // ponytail: a burst past 4 lines' room is cut
		SDL_UnlockMutex(console_lock);
	}
	SDL_LockMutex(console_lock);
	console_eof = 1;
	SDL_UnlockMutex(console_lock);
	return 0;
}

static void read_console(void)
{
	SDL_LockMutex(console_lock);
	if (console_text[0]) // run before quitting at the end of the input (one frame later)
		Cbuf_AddText(console_text);
#ifndef DEDICATED // a dedicated server outlives its input (started with </dev/null)
	else
		quit |= console_eof;
#endif
	console_text[0] = 0;
	SDL_UnlockMutex(console_lock);
}

// Com_ModifyMsec 0x437e90: fixedtime, else the time scaled (truncated; at least 1 ms), then capped:
// a dedicated server warns of hitches and takes up to 5 s, a game 200 ms while a server runs
static int modify_msec(int msec)
{
	static cvar_t *fixed, *scale, *dedicated;
	if (!fixed)
		fixed = Cvar_Get("fixedtime", "0", CVAR_CHEAT), scale = Cvar_Get("timescale", "1", CVAR_CHEAT | CVAR_SYSTEMINFO),
		dedicated = Cvar_Get("dedicated", "0", CVAR_LATCH);
	int m = fixed->integer;
	if (!m && (m = msec, scale->value != 0))
		m = (int)((double)msec * scale->value);
	if (m < 1 && scale->value != 0)
		m = 1;
	int clamp = 5000;
	if (dedicated->integer) {
		if (m > 500 && m < 500000)
			Com_Printf("Hitch warning: %i msec frame time\n", m);
	} else if (SV_Running())
		clamp = 200;
	return m < clamp ? m : clamp;
}

int main(int argc, char **argv)
{
#ifdef DEDICATED
	static int console = 1;
#else
	static int console; // static: kept across the error longjmp
#endif
	for (int i = 1; i < argc; i++)
		if (!strcmp(argv[i], "--console"))
			console = 1, argv[i] = "";
	Cmd_AddCommand("quit", Com_Quit_f);
	if (console) {
		console_lock = SDL_CreateMutex();
		SDL_DetachThread(SDL_CreateThread(console_thread, "console", NULL));
	}
	int commands = Com_Init(argc, argv);
#ifdef DEDICATED
	if (!Cvar_VariableIntegerValue("dedicated")) // 1: LAN, 2: internet (heartbeats)
		Cvar_Set("dedicated", "1");
#endif
	SV_Init();
#ifndef DEDICATED
	CL_Init();
	View_Init();
	if (!commands && !console && !Cvar_VariableIntegerValue("r_headless")) // started plainly: the main menu, as the original
		Cbuf_AddText("ui_open main\n");
#else
	(void)commands;
#endif
	XAnim_Init();
#ifndef DEDICATED
	if (!Cvar_VariableIntegerValue("r_headless")) // bots and test clients play nothing
		S_Init();
#endif
	cvar_t *maxfps = Cvar_Get("com_maxfps", "85", CVAR_ARCHIVE);
	static int64_t last; // static: kept across the error longjmp
	last = now_ms();
	static jmp_buf error_jump;
	if (setjmp(error_jump)) { // Com_Error (0x435910): the map dropped, the client to the menu, on
		Com_Printf("********************\nERROR: %s\n********************\n", com_errorText);
		Scr_AbortRuns();
		SV_Shutdown(com_errorText);
#ifndef DEDICATED
		if (CL_Active())
			CL_Drop(com_errorText);
#endif
		Com_ErrorHandled();
	}
	Com_SetErrorJump(&error_jump);
	while (!quit) {
		// like Com_Frame: on once 1000 / com_maxfps whole ms passed (the msec movement depends on);
		// SDL_DelayPrecise sleeps most of it and spins the end for a precise step
#ifdef DEDICATED // Com_Frame: no com_maxfps on a dedicated server, at least 1 ms; plain sleeps, no spin
		(void)maxfps;
		Sint64 left = (last + 1) * (Sint64)SDL_NS_PER_MS - (Sint64)SDL_GetTicksNS();
		if (left > 0)
			SDL_DelayNS((Uint64)left);
#else
		int frame = maxfps->integer > 0 ? 1000 / maxfps->integer : 1;
		Sint64 left = (last + frame) * (Sint64)SDL_NS_PER_MS - (Sint64)SDL_GetTicksNS();
		if (left > 0 && !CL_TimeDemo()) // a timedemo runs as fast as it can
			SDL_DelayPrecise((Uint64)left);
#endif
		Cbuf_Execute();
		Com_WriteConfiguration();
		int64_t t = now_ms();
		int msec = modify_msec((int)(t - last));
		last = t;
#ifdef DEDICATED
		SV_Frame(msec);
		read_console();
	}
	SV_Shutdown("EXE_SERVERQUIT"); // Com_Quit_f 0x435d80
#else
		static cvar_t *speeds;
		if (!speeds)
			speeds = Cvar_Get("com_speeds", "0", 0);
		Uint64 ts[6];
		int reads = fs_reads;
		ts[0] = SDL_GetTicksNS();
		if (!View_Input())
			break;
		ts[1] = SDL_GetTicksNS();
		SV_Frame(msec);
		ts[2] = SDL_GetTicksNS();
		CL_Frame(msec);
		ts[3] = SDL_GetTicksNS();
		if (!View_Frame(msec))
			break;
		ts[4] = SDL_GetTicksNS();
		if (R_Active()) // the device opens with the window
			S_Update();
		ts[5] = SDL_GetTicksNS();
		if (speeds->integer && ts[5] - ts[0] > 50 * SDL_NS_PER_MS) { // a hitch: where it went
			char cl[256];
			CL_FrameTimes(cl, sizeof cl);
			Com_LogPrintf("hitch: %.0f ms (input %.0f, server %.0f, client %.0f [%s], view %.0f, sound %.0f), %d files read%s%s\n",
				      (ts[5] - ts[0]) / 1e6, (ts[1] - ts[0]) / 1e6, (ts[2] - ts[1]) / 1e6, (ts[3] - ts[2]) / 1e6, cl,
				      (ts[4] - ts[3]) / 1e6, (ts[5] - ts[4]) / 1e6, fs_reads - reads,
				      fs_reads > reads ? ", last " : "", fs_reads > reads ? fs_last_read : "");
		}
		if (console)
			read_console();
		else if (!Cbuf_Waiting() && !CL_Active() && !R_Active() && !SV_Running())
			break;
	}
	SV_Shutdown("EXE_SERVERQUIT"); // Com_Quit_f 0x435d80
	Cbuf_AddText("disconnect\n"); // leave the server now, not by its timeout (Q3's CL_Shutdown)
	Cbuf_Execute();
	S_Shutdown();
#endif
	return 0;
}
