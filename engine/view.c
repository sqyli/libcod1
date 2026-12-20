// libcod1 engine: what the window shows. Connected: the server's view of our player (snapshot
// origin + view height, viewangles), keys and mouse drive our usercmds. Otherwise `viewmap <map>`: a free-fly camera at a spawn
// point (click for mouse look, Esc releases; WASD by key position, space/c up/down, shift faster).
#include "cm.h"
#include "common.h"
#include "keys.h"
#include "image.h"
#include "net.h"
#include "r_light.h"
#include "cg_player.h"
#include "renderer.h"
#include "con.h"
#include "cg_hud.h"
#include "ui_menu.h"
#include "xanim.h"
#include <SDL3/SDL.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

static struct {
	bsp_t bsp;
	char map[64];
	float origin[3], angles[3];
} v;

// viewmap has no server to run the map's script: take its setCullFog/setExpFog call (the first
// one not commented out) and format it like G_setfog's configstring
static void script_fog(const char *map)
{
	char path[256], *buf, cs[128] = "";
	snprintf(path, sizeof path, "maps/mp/%s.gsc", map);
	int len = FS_ReadFile(path, (void **)&buf);
	if (len < 0) {
		snprintf(path, sizeof path, "maps/%s.gsc", map);
		len = FS_ReadFile(path, (void **)&buf);
	}
	if (len >= 0) {
		for (char *line = strtok(buf, "\n"); line && !cs[0]; line = strtok(NULL, "\n")) {
			line += strspn(line, " \t");
			float a[6];
			if (!Q_stricmpn(line, "setCullFog", 10) &&
			    sscanf(line + 10, " ( %f , %f , %f , %f , %f , %f", &a[0], &a[1], &a[2], &a[3], &a[4], &a[5]) == 6)
				snprintf(cs, sizeof cs, "%g %g 1 %g %g %g %g", a[0], a[1], a[2], a[3], a[4], a[5] * 1000);
			else if (!Q_stricmpn(line, "setExpFog", 9) &&
				 sscanf(line + 9, " ( %f , %f , %f , %f , %f", &a[0], &a[1], &a[2], &a[3], &a[4]) == 5)
				snprintf(cs, sizeof cs, "0 1 %g %g %g %g %g", a[0], a[1], a[2], a[3], a[4] * 1000);
		}
		FS_FreeFile(buf);
	}
	R_SetFog(cs, 0);
}

static int load_map(const char *map)
{
	if (!strcmp(v.map, map))
		return 1;
	char path[256];
	bsp_t b;
	snprintf(path, sizeof path, "maps/mp/%s.bsp", map);
	if (!FS_FileExists(path))
		snprintf(path, sizeof path, "maps/%s.bsp", map); // single player
	if (!FS_FileExists(path)) {
		Com_Printf("no map %s\n", map);
		return 0;
	}
	// collision first (model lighting traces), the world from the file it read (once)
	if (!CM_LoadMapCached(path))
		return 0;
	int len;
	void *file = CM_TakeMapFile(&len);
	if (file ? !Bsp_LoadBuffer(path, file, len, &b) : !Bsp_Load(path, &b))
		return 0;
	if (!R_Init() || !R_LoadWorld(map, &b)) {
		Bsp_Free(&b);
		return 0;
	}
	Bsp_Free(&v.bsp);
	v.bsp = b;
	script_fog(map);
	SDL_strlcpy(v.map, map, sizeof v.map);
	Con_Close(); // the world is the cgame's: as the end of CL_InitCGame (0x4049c0)
	float yaw = 0;
	memset(v.angles, 0, sizeof v.angles);
	if (Bsp_FindSpawn(&b, v.origin, &yaw))
		v.origin[2] += 60; // standing eye height
	v.angles[1] = yaw;
	return 1;
}

// `viewmap <map> [x y z [yaw [pitch]]]` (a camera here too: "+setviewpos" on the command line is
// skipped like every startup line starting with "set", docs/quirks.md)
static void View_Map_f(void)
{
	if (Cmd_Argc() != 2 && Cmd_Argc() < 5) {
		Com_Printf("usage: viewmap <map> [x y z [yaw [pitch]]]\n");
		return;
	}
	if (!load_map(Cmd_Argv(1)) || Cmd_Argc() < 5)
		return;
	for (int i = 0; i < 3; i++)
		v.origin[i] = atof(Cmd_Argv(i + 2));
	v.angles[1] = atof(Cmd_Argv(5));
	v.angles[0] = atof(Cmd_Argv(6));
}

// `setviewpos x y z [yaw [pitch]]`: places the free camera (tests take screenshots from here); in a
// game it is the server's command (the game module's cheat teleport), as in the original
static void View_SetPos_f(void)
{
	if (CL_InGame()) {
		char cmd[256];
		snprintf(cmd, sizeof cmd, "setviewpos %s", Cmd_Args());
		CL_AddReliableCommand(cmd);
		return;
	}
	if (Cmd_Argc() < 4) {
		Com_Printf("usage: setviewpos x y z [yaw [pitch]]\n");
		return;
	}
	for (int i = 0; i < 3; i++)
		v.origin[i] = atof(Cmd_Argv(i + 1));
	v.angles[1] = atof(Cmd_Argv(4));
	v.angles[0] = atof(Cmd_Argv(5));
}

static void View_Pos_f(void)
{
	Com_Printf("%.0f %.0f %.0f %.0f %.0f\n", v.origin[0], v.origin[1], v.origin[2], v.angles[1], v.angles[0]);
}

// `ui_open <menu>`: a UI menu outside a game (the main menu: "ui_open main"), in a window
static void View_UIOpen_f(void)
{
	if (Cmd_Argc() != 2) {
		Com_Printf("usage: ui_open <menu>\n");
		return;
	}
	UI_Init();
	if (R_Init() && !UI_Open(Cmd_Argv(1)))
		Com_Printf("no menu %s\n", Cmd_Argv(1));
}

// the original renderer's and sound system's cvars the option menus show (R_Register 0x4b3300,
// the MSS init): its names, defaults and flags; our renderer reads r_picmip/r_picmip2 (texture quality)
static const struct {
	const char *name, *value;
	int flags;
} option_cvars[] = {
	{"r_mode", "3", CVAR_ARCHIVE | CVAR_LATCH}, {"r_fullscreen", "1", CVAR_ARCHIVE | CVAR_LATCH},
	{"r_picmip", "1", CVAR_ARCHIVE | CVAR_LATCH}, {"r_picmip2", "2", CVAR_ARCHIVE | CVAR_LATCH},
	{"r_texturebits", "0", CVAR_ARCHIVE | CVAR_LATCH}, {"r_textureMode", "GL_LINEAR_MIPMAP_NEAREST", CVAR_ARCHIVE},
	{"r_nv_fog_dist", "1", CVAR_ARCHIVE | CVAR_LATCH}, {"r_nv_fogdist_mode", "GL_EYE_RADIAL_NV", CVAR_ARCHIVE},
	{"r_nv_fog_available", "1", CVAR_ROM}, {"r_ignorehwgamma", "0", CVAR_ARCHIVE | CVAR_LATCH},
	{"r_gamma", "1.0", CVAR_ARCHIVE}, {"r_fastsky", "0", CVAR_ARCHIVE},
	{"r_dynamiclight", "1", CVAR_ARCHIVE}, {"r_dlightQuality", "1", CVAR_ARCHIVE},
	{"r_ati_pntriangles", "0", CVAR_ARCHIVE | CVAR_LATCH}, {"mss_khz", "44", CVAR_ARCHIVE | CVAR_LATCH},
	{"mss_3d_provider", "Miles Fast 2D Positional Audio", CVAR_ARCHIVE | CVAR_LATCH}, {"mss_volume", "0.8", CVAR_ARCHIVE},
	{"sv_running", "0", CVAR_ROM}, {"r_lodscale", "1", CVAR_ARCHIVE}, {"r_lodbias", "0", CVAR_ARCHIVE},
	// the UI module's (its cvar table) and the cgame's, which the performance tab shows before a game
	{"cg_brass", "1", CVAR_ARCHIVE}, {"cg_marks", "1", CVAR_ARCHIVE}, {"cg_blood", "1", CVAR_ARCHIVE},
	{"cg_subtitles", "1", CVAR_ARCHIVE}, {"cg_skybox", "1", CVAR_ARCHIVE},
};

// ---- screenshots (R_ScreenShot_f 0x4b25a0, R_ScreenShotJPEG_f 0x4b2770): "levelshot" writes a
// 128x128 levelshots/<map>.tga, a name screenshots/<name>.tga|jpg, else (or "silent", without the
// "Wrote" line) the first free screenshots/shotNNNN from the last one written; JPEG at quality 95

static struct {
	char name[96];
	int jpeg, levelshot, silent;
} shot;

static void screenshot(int jpeg)
{
	static int last[2] = {-1, -1};
	const char *a = Cmd_Argv(1), *ext = jpeg ? "jpg" : "tga";
	if (!R_Active())
		return;
	shot.jpeg = jpeg, shot.levelshot = !strcmp(a, "levelshot"), shot.silent = !strcmp(a, "silent");
	if (shot.levelshot)
		snprintf(shot.name, sizeof shot.name, "levelshots/%s.tga", v.map);
	else if (Cmd_Argc() == 2 && !shot.silent)
		snprintf(shot.name, sizeof shot.name, "screenshots/%s.%s", a, ext);
	else {
		int *n = &last[jpeg];
		for (*n = *n < 0 ? 0 : *n; *n < 10000; ++*n) {
			snprintf(shot.name, sizeof shot.name, "screenshots/shot%04d.%s", *n, ext);
			if (!FS_FileExists(shot.name))
				break;
		}
		if (*n == 10000) {
			Com_Printf("ScreenShot: Couldn't create a file\n");
			return;
		}
		++*n;
	}
	R_RequestScreenShot();
}

static void View_ScreenShot_f(void) { screenshot(0); }
static void View_ScreenShotJPEG_f(void) { screenshot(1); }

// the frame read back after a request: written (a levelshot: 4 x 3 samples per pixel of a 512 x 384
// grid over the screen, averaged)
static void write_shot(void)
{
	int w, h, ok;
	uint8_t *rgb = R_TakeScreenShot(&w, &h);
	if (!rgb)
		return;
	if (shot.levelshot) {
		uint8_t small[128 * 128 * 3];
		for (int y = 0; y < 128; y++)
			for (int x = 0; x < 128; x++)
				for (int c = 0; c < 3; c++) {
					int sum = 0;
					for (int j = 0; j < 3; j++)
						for (int i = 0; i < 4; i++)
							sum += rgb[((size_t)((y * 3 + j) * h / 384) * w + (x * 4 + i) * w / 512) * 3 + c];
					small[(y * 128 + x) * 3 + c] = (uint8_t)(sum / 12);
				}
		ok = Image_WriteTGA(shot.name, 128, 128, small);
	} else
		ok = shot.jpeg ? Image_WriteJPG(shot.name, w, h, rgb, 95) : Image_WriteTGA(shot.name, w, h, rgb);
	free(rgb);
	if (!ok)
		Com_Printf("ScreenShot: Couldn't create a file\n");
	else if (!shot.silent)
		Com_Printf("Wrote %s\n", shot.name);
}

void View_Init(void)
{
	for (size_t i = 0; i < sizeof option_cvars / sizeof *option_cvars; i++)
		Cvar_Get(option_cvars[i].name, option_cvars[i].value, option_cvars[i].flags);
	Cmd_AddCommand("ui_open", View_UIOpen_f);
	Cmd_AddCommand("viewmap", View_Map_f);
	R_LightInit();
	Cmd_AddCommand("setviewpos", View_SetPos_f);
	Cmd_AddCommand("viewpos", View_Pos_f);
	Cmd_AddCommand("screenshot", View_ScreenShot_f);
	Cmd_AddCommand("screenshotJPEG", View_ScreenShotJPEG_f);
}

// SDL key -> CoD key number (CoDMP.exe 0x466b70 and its VK table 0x575828). Letters and digits by
// their place on a US keyboard, as the loader hands them to the original (WASD binds are the same
// keys on any layout; text comes from SDL's text events); other characters as laid out (the
// original asks MapVirtualKey)
static int sdl_key(const SDL_KeyboardEvent *k)
{
	if (k->scancode >= SDL_SCANCODE_A && k->scancode <= SDL_SCANCODE_Z)
		return 'a' + k->scancode - SDL_SCANCODE_A;
	if (k->scancode >= SDL_SCANCODE_1 && k->scancode <= SDL_SCANCODE_9)
		return '1' + k->scancode - SDL_SCANCODE_1;
	if (k->scancode == SDL_SCANCODE_0)
		return '0';
	static const struct {
		SDL_Scancode sc;
		int key;
	} special[] = {
		{SDL_SCANCODE_GRAVE, '`'}, // the key under Escape, by position (AZERTY's ²): the console
		{SDL_SCANCODE_TAB, K_TAB}, {SDL_SCANCODE_RETURN, K_ENTER}, {SDL_SCANCODE_ESCAPE, K_ESCAPE},
		{SDL_SCANCODE_SPACE, K_SPACE}, {SDL_SCANCODE_BACKSPACE, K_BACKSPACE}, {SDL_SCANCODE_CAPSLOCK, K_CAPSLOCK},
		{SDL_SCANCODE_PAUSE, K_PAUSE}, {SDL_SCANCODE_UP, K_UPARROW}, {SDL_SCANCODE_DOWN, K_DOWNARROW},
		{SDL_SCANCODE_LEFT, K_LEFTARROW}, {SDL_SCANCODE_RIGHT, K_RIGHTARROW}, {SDL_SCANCODE_LALT, K_ALT},
		{SDL_SCANCODE_RALT, K_ALT}, {SDL_SCANCODE_LCTRL, K_CTRL}, {SDL_SCANCODE_RCTRL, K_CTRL},
		{SDL_SCANCODE_LSHIFT, K_SHIFT}, {SDL_SCANCODE_RSHIFT, K_SHIFT}, {SDL_SCANCODE_INSERT, K_INS},
		{SDL_SCANCODE_DELETE, K_DEL}, {SDL_SCANCODE_PAGEDOWN, K_PGDN}, {SDL_SCANCODE_PAGEUP, K_PGUP},
		{SDL_SCANCODE_HOME, K_HOME}, {SDL_SCANCODE_END, K_END}, {SDL_SCANCODE_KP_7, K_KP_HOME},
		{SDL_SCANCODE_KP_8, K_KP_HOME + 1}, {SDL_SCANCODE_KP_9, K_KP_HOME + 2}, {SDL_SCANCODE_KP_4, K_KP_HOME + 3},
		{SDL_SCANCODE_KP_5, K_KP_HOME + 4}, {SDL_SCANCODE_KP_6, K_KP_HOME + 5}, {SDL_SCANCODE_KP_1, K_KP_HOME + 6},
		{SDL_SCANCODE_KP_2, K_KP_HOME + 7}, {SDL_SCANCODE_KP_3, K_KP_HOME + 8}, {SDL_SCANCODE_KP_ENTER, K_KP_HOME + 9},
		{SDL_SCANCODE_KP_0, K_KP_HOME + 10}, {SDL_SCANCODE_KP_PERIOD, K_KP_HOME + 11},
		{SDL_SCANCODE_KP_DIVIDE, K_KP_HOME + 12}, {SDL_SCANCODE_KP_MINUS, K_KP_HOME + 13},
		{SDL_SCANCODE_KP_PLUS, K_KP_HOME + 14}, {SDL_SCANCODE_NUMLOCKCLEAR, K_KP_HOME + 15},
		{SDL_SCANCODE_KP_MULTIPLY, K_KP_HOME + 16}, {SDL_SCANCODE_KP_EQUALS, K_KP_HOME + 17},
	};
	for (size_t i = 0; i < sizeof special / sizeof *special; i++)
		if (special[i].sc == k->scancode)
			return special[i].key;
	if (k->scancode >= SDL_SCANCODE_F1 && k->scancode <= SDL_SCANCODE_F12)
		return K_F1 + (k->scancode - SDL_SCANCODE_F1);
	if (k->key > 32 && k->key < 127)
		return k->key >= 'A' && k->key <= 'Z' ? (int)k->key + 32 : (int)k->key;
	char latin1[8]; // accented letters: named by their code
	snprintf(latin1, sizeof latin1, "%u", (unsigned)k->key);
	return k->key >= 128 && k->key < 256 ? Key_StringToKeynum(latin1) : -1;
}

// the event's time on the client's clock (key presses count the part of a frame they were held)
static int event_time(Uint64 ns) { return CL_RealTime() - (int)(SDL_GetTicks() - ns / 1000000); }
static void input_event(Uint64 ns) { CL_InputEvent(Sys_Micros() - (SDL_GetTicksNS() - ns) / 1000); } // cl_netdebug's input latency

static void fly(float sec)
{
	const bool *k = SDL_GetKeyboardState(NULL);
	float speed = (k[SDL_SCANCODE_LSHIFT] ? 1200 : 400) * sec, y = v.angles[1] * (float)M_PI / 180,
	      p = v.angles[0] * (float)M_PI / 180;
	float fwd[3] = {cosf(p) * cosf(y), cosf(p) * sinf(y), -sinf(p)}, right[3] = {sinf(y), -cosf(y), 0};
	float f = k[SDL_SCANCODE_W] - k[SDL_SCANCODE_S], r = k[SDL_SCANCODE_D] - k[SDL_SCANCODE_A],
	      u = k[SDL_SCANCODE_SPACE] - k[SDL_SCANCODE_C];
	for (int i = 0; i < 3; i++)
		v.origin[i] += (fwd[i] * f + right[i] * r) * speed;
	v.origin[2] += u * speed;
}

static int cmp_desc(const void *a, const void *b)
{
	float x = *(const float *)a, y = *(const float *)b;
	return (x < y) - (x > y);
}

// com_speeds 1: every 5 s the average ms a frame spends in each part, the frame rate, its 1% low
// and the slowest frame
static void speeds(const Uint64 sp[8], int msec)
{
	static double sum[8], ms;
	static int frames;
	if (!Cvar_VariableIntegerValue("com_speeds"))
		return;
	static const int from[6] = {0, 1, 2, 3, 4, 5}, to[6] = {1, 2, 3, 4, 5, 6};
	for (int i = 0; i < 6; i++)
		sum[i] += (sp[to[i]] - sp[from[i]]) / 1e6;
	sum[6] += (sp[7] - sp[6]) / 1e6;
	ms += msec, frames++;
	// whole frames, start to start, for the 1% low: the average of the slowest hundredth
	static Uint64 prev;
	static float ft[8192];
	static int nft;
	if (prev && nft < 8192)
		ft[nft++] = (sp[0] - prev) / 1e6f;
	prev = sp[0];
	if (ms < 5000)
		return;
	qsort(ft, nft, sizeof *ft, cmp_desc);
	int slow = nft / 100 > 0 ? nft / 100 : 1;
	double low = 0;
	for (int i = 0; i < slow && i < nft; i++)
		low += ft[i];
	low = nft ? slow * 1000 / low : 0;
	double worst = nft ? ft[0] : 0;
	nft = 0;
	double r[5];
	R_TakeSpeeds(r);
	Com_LogPrintf("speeds: %.0f fps; ms per frame: sound %.2f, brush/models %.2f, players %.2f, hud %.2f, effects %.2f, ui %.2f, "
		   "render %.2f (waiting for the GPU/vsync %.2f, building models %.2f, recording draws %.2f), %.0f draws, %.0f pipeline binds; %.0f fps low, %.2f ms worst\n",
		   frames * 1000 / ms, sum[0] / frames, sum[1] / frames, sum[2] / frames, sum[3] / frames, sum[4] / frames,
		   sum[5] / frames, sum[6] / frames, r[0] / frames, r[1] / frames, r[2] / frames, r[3] / frames, r[4] / frames, low, worst);
	memset(sum, 0, sizeof sum);
	ms = frames = 0;
}

// the events first, like Com_Frame's event loop: the command built next has them (keys, buttons,
// mouse), and so does the view drawn from it
int View_Input(void)
{
	if (Cvar_Get("r_headless", "0", 0)->integer || !R_Active())
		return 1;
	int following = CL_InGame();
	SDL_Event e;
	float sens = Cvar_VariableValue("sensitivity") * 0.022f;
	while (SDL_PollEvent(&e)) {
		if (e.type == SDL_EVENT_QUIT)
			return 0;
		int ui = UI_Active(), typing = Con_IsOpen() || Con_ChatOpen() || ui, chat_esc = Con_ChatOpen() && !Con_IsOpen();
		// in a game, connecting or a menu Escape goes to the keys (menus, the chat); else (the free
		// camera) it frees/grabs the mouse
		const char *cs, *cm;
		int cp, esc_key = following || chat_esc || ui || CL_ConnectState(&cs, &cp, &cm);
		if (e.type == SDL_EVENT_KEY_DOWN && e.key.scancode == SDL_SCANCODE_ESCAPE && !esc_key)
			SDL_SetWindowRelativeMouseMode(SDL_GetWindowFromEvent(&e), !SDL_GetWindowRelativeMouseMode(SDL_GetWindowFromEvent(&e)));
		if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN)
			SDL_SetWindowRelativeMouseMode(SDL_GetWindowFromEvent(&e), true);
		if ((e.type == SDL_EVENT_KEY_DOWN || e.type == SDL_EVENT_KEY_UP) && (e.key.scancode != SDL_SCANCODE_ESCAPE || esc_key)) {
			int k = sdl_key(&e.key);
			if (Cvar_VariableIntegerValue("in_keydebug") && !e.key.repeat) // what a key press becomes
				Com_LogPrintf("key %s: scancode %d (%s), layout key '%s' -> %s, bound to \"%s\"%s\n", e.key.down ? "down" : "up",
					   e.key.scancode, SDL_GetScancodeName(e.key.scancode), SDL_GetKeyName(e.key.key),
					   Key_KeynumToString(k, 0), Key_Binding(k) ? Key_Binding(k) : "",
					   Con_IsOpen() ? " (console)" : UI_Active() ? " (menu)" : Con_ChatOpen() ? " (chat)" : "");
			Key_Event(k, e.key.down, event_time(e.key.timestamp));
			if (following && !typing)
				input_event(e.key.timestamp);
			// WM_CHAR's control characters: backspace, ^A..^Z (SDL's text events only carry text)
			if (e.key.down && typing && k == K_BACKSPACE)
				Con_CharEvent(8);
			else if (e.key.down && typing && (e.key.mod & SDL_KMOD_CTRL) && k >= 'a' && k <= 'z')
				Con_CharEvent(k - 'a' + 1);
		}
		if (e.type == SDL_EVENT_TEXT_INPUT && typing) { // UTF-8 down to Latin-1
			for (const unsigned char *c = (const unsigned char *)e.text.text; *c; c++) {
				if (*c < 0x80)
					Con_CharEvent(*c);
				else if ((*c & 0xe0) == 0xc0 && (c[1] & 0xc0) == 0x80 && *c <= 0xc3)
					Con_CharEvent((*c & 0x1f) << 6 | (c[1] & 0x3f)), c++;
			}
		}
		if ((following || Con_IsOpen() || ui) && (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN || e.type == SDL_EVENT_MOUSE_BUTTON_UP) &&
		    SDL_GetWindowRelativeMouseMode(SDL_GetWindowFromEvent(&e)) && e.button.button >= 1 && e.button.button <= 5) {
			static const int mb[6] = {0, K_MOUSE1, K_MOUSE3, K_MOUSE2, K_MOUSE4, K_MOUSE5};
			Key_Event(mb[e.button.button], e.button.down, event_time(e.button.timestamp));
			if (following)
				input_event(e.button.timestamp);
		}
		if ((following || Con_IsOpen() || ui) && e.type == SDL_EVENT_MOUSE_WHEEL && e.wheel.y != 0) {
			int k = e.wheel.y > 0 ? K_MWHEELUP : K_MWHEELDOWN, t = event_time(e.wheel.timestamp);
			Key_Event(k, 1, t);
			Key_Event(k, 0, t);
		}
		if (e.type == SDL_EVENT_MOUSE_MOTION && SDL_GetWindowRelativeMouseMode(SDL_GetWindowFromEvent(&e)) && UI_Active())
			UI_MouseMove(e.motion.xrel, e.motion.yrel);
		else if (e.type == SDL_EVENT_MOUSE_MOTION && SDL_GetWindowRelativeMouseMode(SDL_GetWindowFromEvent(&e)) && following)
			CL_MouseMove(e.motion.xrel, e.motion.yrel), input_event(e.motion.timestamp);
		else if (e.type == SDL_EVENT_MOUSE_MOTION && SDL_GetWindowRelativeMouseMode(SDL_GetWindowFromEvent(&e))) {
			v.angles[1] -= e.motion.xrel * sens;
			v.angles[0] += e.motion.yrel * sens;
			v.angles[0] = v.angles[0] > 89 ? 89 : v.angles[0] < -89 ? -89 : v.angles[0];
		}
	}
	SDL_Window *focus = SDL_GetKeyboardFocus();
	// text input only while typing: with it on, an input method (IBus on Wayland) may eat or cut short letter keys
	bool typing = Con_IsOpen() || Con_ChatOpen() || UI_Active();
	if (focus && typing != SDL_TextInputActive(focus))
		typing ? SDL_StartTextInput(focus) : SDL_StopTextInput(focus);
	if ((following || UI_Active()) && focus) // in a game or a menu the mouse is the game's (the UI cursor's) unless the console is down
		SDL_SetWindowRelativeMouseMode(focus, !Con_IsOpen());
	return 1;
}

int View_FreeCamera(void) { return v.map[0] && !CL_InGame(); }

int View_Frame(int msec)
{
	if (Cvar_Get("r_headless", "0", 0)->integer) // no window (bots, servers' test clients)
		return 1;
	char map[64];
	float origin[3], angles[3];
	int following = CL_GetView(origin, angles, map, sizeof map);
	const char *server, *message;
	int packets, connecting = CL_ConnectState(&server, &packets, &message);
	if (connecting || following)
		R_Init(); // the window for the connect and loading screens
	if ((connecting || following) && v.map[0] && (!following || strcmp(v.map, map))) {
		R_FreeWorld(); // connecting or a new map: the last world is gone (the loading screen over black)
		v.map[0] = 0;
	}
	if (following && !v.map[0] && R_Active()) { // a frame of the loading screen before the world loads
		UI_DrawLoadingScreen(0);
		R_SetFov(0);
		R_RenderView(v.origin, v.angles);
	}
	if (following && strcmp(v.map, map) && load_map(map)) { // the gamestate's models now, not at their
		Uint64 t0 = SDL_GetTicks();                        // first sight (as CG_RegisterGraphics)
		const char *names[255];
		for (int i = 1; i < 256; i++)
			names[i - 1] = CL_ConfigString(CS_MODELS + i);
		int n = R_RegisterModels(names, 255);
		Com_Printf("R_RegisterModel: %d gamestate models, %d ms\n", n, (int)(SDL_GetTicks() - t0));
	}
	if (!R_Active())
		return 1;
	if (following) {
		memcpy(v.origin, origin, sizeof v.origin); // viewpos reports this camera; free flight resumes here
		memcpy(v.angles, angles, sizeof v.angles);
		Uint64 sp[8];
		sp[0] = SDL_GetTicksNS();
		CL_SoundFrame(origin, angles);
		sp[1] = SDL_GetTicksNS();
		R_SetFog(CL_ConfigString(CS_FOGVARS), CL_ServerTime());
		int models[64];
		float eo[64][3], ea[64][3];
		for (int i = 0, n = CL_BrushEntities(models, eo, ea, 64); i < n; i++)
			R_AddBrushModel(models[i], eo[i], ea[i]);
		cl_model_t me[256];
		for (int i = 0, n = CL_ModelEntities(me, 256); i < n; i++) {
			float axis[3][3];
			R_AnglesToAxis(me[i].angles, axis);
			R_AddEntityModel(me[i].num, me[i].model, me[i].origin, axis);
		}
		static cl_dobj_t pe[65];
		sp[2] = SDL_GetTicksNS();
		int n = CL_PlayerEntities(pe, 64), gun = CL_ViewWeapon(&pe[n], origin, angles);
		sp[3] = SDL_GetTicksNS();
		const playerstate_t *self = CL_ViewPlayerState(); // the followed player's when following
		CG_DrawHUD(self && self->pm_type != 4 && self->pm_type != 5 ? self : NULL, CL_ServerTime(), origin, angles); // not spectating, intermission
		for (int i = 0; i < n + gun; i++) {
			float axis[3][3];
			R_AnglesToAxis(pe[i].angles, axis);
			R_AddDObj(pe[i].models, pe[i].tags, pe[i].num_models, pe[i].tree, pe[i].ctrls, pe[i].num_ctrls, pe[i].origin, axis,
				  pe[i].lighting_origin, i == n, pe[i].ent);
		}
		sp[4] = SDL_GetTicksNS();
		CL_HeadIcons(origin, angles);
		CL_EffectsFrame(origin, angles);
		sp[5] = SDL_GetTicksNS();
		UI_Draw(CL_RealTime());
		Con_DrawConsole(msec);
		sp[6] = SDL_GetTicksNS();
		CG_ShockScreen(CL_ServerTime());
		R_SetFov(CL_Fov());
		R_RenderView(origin, angles);
		write_shot();
		sp[7] = SDL_GetTicksNS();
		speeds(sp, msec);
		return 1;
	}
	if (SDL_GetKeyboardFocus() && !Con_IsOpen() && !UI_Active())
		fly(msec / 1000.0f);
	UI_DrawConnectScreen(); // connecting, downloading, loading
	UI_Draw(CL_RealTime()); // the menus outside a game (ui_open)
	Con_DrawConsole(msec);
	Uint64 sp[8];
	for (int i = 0; i < 7; i++)
		sp[i] = SDL_GetTicksNS();
	R_SetFov(0); // cg_fov for the free camera
	R_RenderView(v.origin, v.angles);
	write_shot();
	sp[7] = SDL_GetTicksNS();
	speeds(sp, msec);
	return 1;
}
