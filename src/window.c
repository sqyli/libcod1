// USER32 + GDI32 on SDL3: one SDL window for the GL window, the rest are virtual
#include "win.h"
#include <SDL3/SDL.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

typedef LONG(WINAPI *WNDPROC)(HWND, UINT, DWORD, LONG);

#define WM_CREATE 0x0001
#define WM_DESTROY 0x0002
#define WM_MOVE 0x0003
#define WM_SIZE 0x0005
#define WM_ACTIVATE 0x0006
#define WM_SETFOCUS 0x0007
#define WM_KILLFOCUS 0x0008
#define WM_CLOSE 0x0010
#define WM_QUIT 0x0012
#define WM_KEYDOWN 0x0100
#define WM_KEYUP 0x0101
#define WM_CHAR 0x0102
#define WM_SYSKEYDOWN 0x0104
#define WM_SYSKEYUP 0x0105
#define WM_MOUSEMOVE 0x0200
#define WM_MOUSEWHEEL 0x020a
#define EM_REPLACESEL 0x00c2

struct window {
	char cls[64];
	char title[256];
	WNDPROC proc;
	LONG style, exstyle, userdata;
	int x, y, w, h;
	struct window *parent;
	SDL_Window *sdl;
};

struct wclass {
	char name[64];
	WNDPROC proc;
};
static struct wclass classes[16];

static struct window desktop = {.cls = "#desktop"};
static struct window *game; // the window that got a GL pixel format

typedef struct {
	HWND hwnd;
	UINT message;
	DWORD wParam;
	LONG lParam;
	DWORD time;
	LONG x, y;
} MSG;

static MSG queue[256];
static unsigned qhead, qtail;

static void post(struct window *w, UINT msg, DWORD wp, LONG lp)
{
	if (qtail - qhead == 256)
		return;
	queue[qtail++ % 256] = (MSG){w, msg, wp, lp, SDL_GetTicks(), 0, 0};
}

void sdl_init(void)
{
	static int done;
	if (done++)
		return;
	if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS) || !SDL_GL_LoadLibrary(NULL)) {
		fprintf(stderr, "SDL: %s\n", SDL_GetError());
		exit(1);
	}
}

// ---- keyboard: SDL scancode -> PC set 1 scancode, 0x100 = extended key

static const uint16_t set1[SDL_SCANCODE_COUNT] = {
	[SDL_SCANCODE_A] = 0x1e, [SDL_SCANCODE_B] = 0x30, [SDL_SCANCODE_C] = 0x2e, [SDL_SCANCODE_D] = 0x20,
	[SDL_SCANCODE_E] = 0x12, [SDL_SCANCODE_F] = 0x21, [SDL_SCANCODE_G] = 0x22, [SDL_SCANCODE_H] = 0x23,
	[SDL_SCANCODE_I] = 0x17, [SDL_SCANCODE_J] = 0x24, [SDL_SCANCODE_K] = 0x25, [SDL_SCANCODE_L] = 0x26,
	[SDL_SCANCODE_M] = 0x32, [SDL_SCANCODE_N] = 0x31, [SDL_SCANCODE_O] = 0x18, [SDL_SCANCODE_P] = 0x19,
	[SDL_SCANCODE_Q] = 0x10, [SDL_SCANCODE_R] = 0x13, [SDL_SCANCODE_S] = 0x1f, [SDL_SCANCODE_T] = 0x14,
	[SDL_SCANCODE_U] = 0x16, [SDL_SCANCODE_V] = 0x2f, [SDL_SCANCODE_W] = 0x11, [SDL_SCANCODE_X] = 0x2d,
	[SDL_SCANCODE_Y] = 0x15, [SDL_SCANCODE_Z] = 0x2c, [SDL_SCANCODE_1] = 0x02, [SDL_SCANCODE_2] = 0x03,
	[SDL_SCANCODE_3] = 0x04, [SDL_SCANCODE_4] = 0x05, [SDL_SCANCODE_5] = 0x06, [SDL_SCANCODE_6] = 0x07,
	[SDL_SCANCODE_7] = 0x08, [SDL_SCANCODE_8] = 0x09, [SDL_SCANCODE_9] = 0x0a, [SDL_SCANCODE_0] = 0x0b,
	[SDL_SCANCODE_RETURN] = 0x1c, [SDL_SCANCODE_ESCAPE] = 0x01, [SDL_SCANCODE_BACKSPACE] = 0x0e,
	[SDL_SCANCODE_TAB] = 0x0f, [SDL_SCANCODE_SPACE] = 0x39, [SDL_SCANCODE_MINUS] = 0x0c,
	[SDL_SCANCODE_EQUALS] = 0x0d, [SDL_SCANCODE_LEFTBRACKET] = 0x1a, [SDL_SCANCODE_RIGHTBRACKET] = 0x1b,
	[SDL_SCANCODE_BACKSLASH] = 0x2b, [SDL_SCANCODE_NONUSHASH] = 0x2b, [SDL_SCANCODE_SEMICOLON] = 0x27,
	[SDL_SCANCODE_APOSTROPHE] = 0x28, [SDL_SCANCODE_GRAVE] = 0x29, [SDL_SCANCODE_COMMA] = 0x33,
	[SDL_SCANCODE_PERIOD] = 0x34, [SDL_SCANCODE_SLASH] = 0x35, [SDL_SCANCODE_CAPSLOCK] = 0x3a,
	[SDL_SCANCODE_F1] = 0x3b, [SDL_SCANCODE_F2] = 0x3c, [SDL_SCANCODE_F3] = 0x3d, [SDL_SCANCODE_F4] = 0x3e,
	[SDL_SCANCODE_F5] = 0x3f, [SDL_SCANCODE_F6] = 0x40, [SDL_SCANCODE_F7] = 0x41, [SDL_SCANCODE_F8] = 0x42,
	[SDL_SCANCODE_F9] = 0x43, [SDL_SCANCODE_F10] = 0x44, [SDL_SCANCODE_F11] = 0x57, [SDL_SCANCODE_F12] = 0x58,
	[SDL_SCANCODE_PRINTSCREEN] = 0x137, [SDL_SCANCODE_SCROLLLOCK] = 0x46, [SDL_SCANCODE_PAUSE] = 0x45,
	[SDL_SCANCODE_INSERT] = 0x152, [SDL_SCANCODE_HOME] = 0x147, [SDL_SCANCODE_PAGEUP] = 0x149,
	[SDL_SCANCODE_DELETE] = 0x153, [SDL_SCANCODE_END] = 0x14f, [SDL_SCANCODE_PAGEDOWN] = 0x151,
	[SDL_SCANCODE_RIGHT] = 0x14d, [SDL_SCANCODE_LEFT] = 0x14b, [SDL_SCANCODE_DOWN] = 0x150,
	[SDL_SCANCODE_UP] = 0x148, [SDL_SCANCODE_NUMLOCKCLEAR] = 0x45, [SDL_SCANCODE_KP_DIVIDE] = 0x135,
	[SDL_SCANCODE_KP_MULTIPLY] = 0x37, [SDL_SCANCODE_KP_MINUS] = 0x4a, [SDL_SCANCODE_KP_PLUS] = 0x4e,
	[SDL_SCANCODE_KP_ENTER] = 0x11c, [SDL_SCANCODE_KP_1] = 0x4f, [SDL_SCANCODE_KP_2] = 0x50,
	[SDL_SCANCODE_KP_3] = 0x51, [SDL_SCANCODE_KP_4] = 0x4b, [SDL_SCANCODE_KP_5] = 0x4c,
	[SDL_SCANCODE_KP_6] = 0x4d, [SDL_SCANCODE_KP_7] = 0x47, [SDL_SCANCODE_KP_8] = 0x48,
	[SDL_SCANCODE_KP_9] = 0x49, [SDL_SCANCODE_KP_0] = 0x52, [SDL_SCANCODE_KP_PERIOD] = 0x53,
	[SDL_SCANCODE_NONUSBACKSLASH] = 0x56, [SDL_SCANCODE_LCTRL] = 0x1d, [SDL_SCANCODE_LSHIFT] = 0x2a,
	[SDL_SCANCODE_LALT] = 0x38, [SDL_SCANCODE_LGUI] = 0x15b, [SDL_SCANCODE_RCTRL] = 0x11d,
	[SDL_SCANCODE_RSHIFT] = 0x36, [SDL_SCANCODE_RALT] = 0x138, [SDL_SCANCODE_RGUI] = 0x15c,
};

static DWORD vk_of(SDL_Scancode sc)
{
	if (sc >= SDL_SCANCODE_A && sc <= SDL_SCANCODE_Z)
		return 'A' + sc - SDL_SCANCODE_A;
	if (sc >= SDL_SCANCODE_1 && sc <= SDL_SCANCODE_9)
		return '1' + sc - SDL_SCANCODE_1;
	if (sc >= SDL_SCANCODE_F1 && sc <= SDL_SCANCODE_F12)
		return 0x70 + sc - SDL_SCANCODE_F1;
	switch (sc) {
	case SDL_SCANCODE_0: return '0';
	case SDL_SCANCODE_RETURN: return 0x0d;
	case SDL_SCANCODE_ESCAPE: return 0x1b;
	case SDL_SCANCODE_BACKSPACE: return 0x08;
	case SDL_SCANCODE_TAB: return 0x09;
	case SDL_SCANCODE_SPACE: return 0x20;
	case SDL_SCANCODE_LEFT: return 0x25;
	case SDL_SCANCODE_UP: return 0x26;
	case SDL_SCANCODE_RIGHT: return 0x27;
	case SDL_SCANCODE_DOWN: return 0x28;
	case SDL_SCANCODE_LSHIFT:
	case SDL_SCANCODE_RSHIFT: return 0x10;
	case SDL_SCANCODE_LCTRL:
	case SDL_SCANCODE_RCTRL: return 0x11;
	case SDL_SCANCODE_LALT:
	case SDL_SCANCODE_RALT: return 0x12;
	// the game's VK table tells the keypad from the edit keys by the extended bit (set1)
	case SDL_SCANCODE_PAGEUP: return 0x21;
	case SDL_SCANCODE_PAGEDOWN: return 0x22;
	case SDL_SCANCODE_END: return 0x23;
	case SDL_SCANCODE_HOME: return 0x24;
	case SDL_SCANCODE_INSERT: return 0x2d;
	case SDL_SCANCODE_DELETE: return 0x2e;
	case SDL_SCANCODE_PAUSE: return 0x13;
	case SDL_SCANCODE_CAPSLOCK: return 0x14;
	case SDL_SCANCODE_PRINTSCREEN: return 0x2c;
	case SDL_SCANCODE_NUMLOCKCLEAR: return 0x90;
	case SDL_SCANCODE_SCROLLLOCK: return 0x91;
	case SDL_SCANCODE_LGUI: return 0x5b;
	case SDL_SCANCODE_RGUI: return 0x5c;
	case SDL_SCANCODE_APPLICATION: return 0x5d;
	case SDL_SCANCODE_KP_0: return 0x60;
	case SDL_SCANCODE_KP_1: case SDL_SCANCODE_KP_2: case SDL_SCANCODE_KP_3: case SDL_SCANCODE_KP_4:
	case SDL_SCANCODE_KP_5: case SDL_SCANCODE_KP_6: case SDL_SCANCODE_KP_7: case SDL_SCANCODE_KP_8:
	case SDL_SCANCODE_KP_9: return 0x61 + sc - SDL_SCANCODE_KP_1;
	case SDL_SCANCODE_KP_MULTIPLY: return 0x6a;
	case SDL_SCANCODE_KP_PLUS: return 0x6b;
	case SDL_SCANCODE_KP_MINUS: return 0x6d;
	case SDL_SCANCODE_KP_PERIOD: return 0x6e;
	case SDL_SCANCODE_KP_DIVIDE: return 0x6f;
	case SDL_SCANCODE_KP_ENTER: return 0x0d;
	// punctuation: VK_OEM_* by key position (US); the game asks MapVirtualKeyA for their character
	case SDL_SCANCODE_SEMICOLON: return 0xba;
	case SDL_SCANCODE_EQUALS: return 0xbb;
	case SDL_SCANCODE_COMMA: return 0xbc;
	case SDL_SCANCODE_MINUS: return 0xbd;
	case SDL_SCANCODE_PERIOD: return 0xbe;
	case SDL_SCANCODE_SLASH: return 0xbf;
	case SDL_SCANCODE_GRAVE: return 0xc0;
	case SDL_SCANCODE_LEFTBRACKET: return 0xdb;
	case SDL_SCANCODE_BACKSLASH:
	case SDL_SCANCODE_NONUSHASH: return 0xdc;
	case SDL_SCANCODE_RIGHTBRACKET: return 0xdd;
	case SDL_SCANCODE_APOSTROPHE: return 0xde;
	case SDL_SCANCODE_NONUSBACKSLASH: return 0xe2;
	default: return 0;
	}
}

// MapVirtualKeyA: 0 VK -> scancode, 1/3 scancode -> VK, 2 VK -> its character on the current
// layout (unshifted, letters upper case, 0 if none)
static UINT WINAPI MapVirtualKeyA(UINT code, UINT type)
{
	for (int sc = 0; sc < SDL_SCANCODE_COUNT; sc++) {
		if (!set1[sc])
			continue;
		if ((type == 1 || type == 3) && (set1[sc] & 0xff) == code && !(set1[sc] & 0x100))
			return vk_of(sc);
		if (type != 0 && type != 2)
			continue;
		DWORD vk = vk_of(sc);
		if (!vk || vk != code || (sc >= SDL_SCANCODE_KP_DIVIDE && sc <= SDL_SCANCODE_KP_PERIOD))
			continue;
		if (type == 0)
			return set1[sc] & 0xff;
		if (vk >= 0x60 && vk <= 0x6f)
			continue;
		SDL_Keycode k = SDL_GetKeyFromScancode(sc, SDL_KMOD_NONE, false);
		if (k >= 'a' && k <= 'z')
			return k - 'a' + 'A';
		return k > 0 && k < 256 ? k : 0;
	}
	return 0;
}

// ---- mouse: the game recenters a cursor every frame; feed it SDL relative motion

static float cursor_x, cursor_y;
static int cursor_shown = 0;
static DWORD buttons; // MK_* mask

static void set_grab(void)
{
	trace("grab: relative mode %d (cursor count %d)\n", cursor_shown < 0, cursor_shown);
	if (game && game->sdl)
		SDL_SetWindowRelativeMouseMode(game->sdl, cursor_shown < 0);
}

static void mouse_button(int sdl_button, int down)
{
	static const DWORD mk[] = {0, 0x01, 0x10, 0x02, 0x20, 0x40}; // SDL 1..5 -> MK_L, M, R, X1, X2
	static const UINT msg[][2] = {{0, 0}, {0x202, 0x201}, {0x208, 0x207}, {0x205, 0x204}, {0x20c, 0x20b}, {0x20c, 0x20b}};
	if (sdl_button < 1 || sdl_button > 5)
		return;
	if (down)
		buttons |= mk[sdl_button];
	else
		buttons &= ~mk[sdl_button];
	DWORD wp = buttons | (sdl_button == 4 ? 1u << 16 : sdl_button == 5 ? 2u << 16 : 0);
	post(game, msg[sdl_button][down], wp, 0);
}

static void WINAPI PostQuitMessage(int code);

static void pump(void)
{
	SDL_Event e;
	while (SDL_PollEvent(&e)) {
		switch (e.type) {
		case SDL_EVENT_QUIT: // also SIGTERM/SIGINT
		case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
			if (game && game->sdl)
				post(game, WM_CLOSE, 0, 0);
			else // no game window (e.g. after a fatal error): quit the message loop
				PostQuitMessage(0);
			break;
		case SDL_EVENT_WINDOW_MOUSE_ENTER:
		case SDL_EVENT_WINDOW_MOUSE_LEAVE:
			trace("mouse %s window\n", e.type == SDL_EVENT_WINDOW_MOUSE_ENTER ? "entered" : "left");
			break;
		case SDL_EVENT_WINDOW_FOCUS_GAINED:
			trace("focus gained\n");
			post(game, WM_ACTIVATE, 1, 0);
			break;
		case SDL_EVENT_WINDOW_FOCUS_LOST:
			trace("focus lost\n");
			post(game, WM_ACTIVATE, 0, 0);
			break;
		case SDL_EVENT_KEY_DOWN:
		case SDL_EVENT_KEY_UP: {
			uint16_t sc = set1[e.key.scancode];
			trace("key %s sdl scancode %d (%s) key %#x -> set1 %#x vk %#x\n", e.type == SDL_EVENT_KEY_DOWN ? "down" : "up",
				e.key.scancode, SDL_GetScancodeName(e.key.scancode), e.key.key, sc, vk_of(e.key.scancode));
			if (!sc)
				break;
			int down = e.type == SDL_EVENT_KEY_DOWN;
			int alt = e.key.scancode == SDL_SCANCODE_LALT || e.key.scancode == SDL_SCANCODE_RALT;
			LONG lp = 1 | (sc & 0xff) << 16 | (sc & 0x100 ? 1 << 24 : 0);
			if (!down)
				lp |= 3u << 30;
			else if (e.key.repeat)
				lp |= 1 << 30;
			post(game, alt ? (down ? WM_SYSKEYDOWN : WM_SYSKEYUP) : (down ? WM_KEYDOWN : WM_KEYUP), vk_of(e.key.scancode), lp);
			// WM_CHAR from the key itself (layout + modifiers), like TranslateMessage. No SDL text
			// input: on Wayland that goes through the compositor's text-input/IME path.
			// ponytail: no dead keys / compose; add SDL text input for chat only if accents are needed
			if (down) {
				SDL_Keycode k = SDL_GetKeyFromScancode(e.key.scancode, e.key.mod & ~SDL_KMOD_CTRL, false);
				if (e.key.mod & SDL_KMOD_CTRL && k >= 'a' && k <= 'z')
					post(game, WM_CHAR, 1 + k - 'a', lp); // ^A..^Z
				else if (k == SDLK_RETURN || k == SDLK_BACKSPACE || k == SDLK_TAB || k == SDLK_ESCAPE)
					post(game, WM_CHAR, vk_of(e.key.scancode), lp);
				else if (k >= ' ' && k < 256 && k != 127)
					post(game, WM_CHAR, k, lp);
			}
			break;
		}
		case SDL_EVENT_MOUSE_MOTION:
			trace("mouse motion %.1f %.1f rel %.1f %.1f relative mode %d\n", e.motion.x, e.motion.y, e.motion.xrel,
			      e.motion.yrel, cursor_shown < 0);
			if (cursor_shown < 0) {
				cursor_x += e.motion.xrel;
				cursor_y += e.motion.yrel;
			} else {
				cursor_x = e.motion.x + (game ? game->x : 0);
				cursor_y = e.motion.y + (game ? game->y : 0);
			}
			post(game, WM_MOUSEMOVE, buttons, ((int)e.motion.y & 0xffff) << 16 | ((int)e.motion.x & 0xffff));
			break;
		case SDL_EVENT_MOUSE_BUTTON_DOWN:
		case SDL_EVENT_MOUSE_BUTTON_UP:
			trace("mouse button %d %s\n", e.button.button, e.type == SDL_EVENT_MOUSE_BUTTON_DOWN ? "down" : "up");
			mouse_button(e.button.button, e.type == SDL_EVENT_MOUSE_BUTTON_DOWN);
			break;
		case SDL_EVENT_MOUSE_WHEEL:
			if (e.wheel.y)
				post(game, WM_MOUSEWHEEL, (DWORD)((int16_t)(e.wheel.y > 0 ? 120 : -120)) << 16 | buttons, 0);
			break;
		}
	}
}

// ---- USER32

typedef struct {
	UINT style;
	WNDPROC proc;
	int cls_extra, wnd_extra;
	HANDLE inst, icon, cursor, brush;
	LPCSTR menu, name;
} WNDCLASSA;

static WORD WINAPI RegisterClassA(const WNDCLASSA *wc)
{
	for (int i = 0; i < 16; i++)
		if (!classes[i].name[0]) {
			snprintf(classes[i].name, sizeof classes[i].name, "%s", wc->name);
			classes[i].proc = wc->proc;
			trace("RegisterClass(%s)\n", wc->name);
			return 0xc000 + i;
		}
	return 0;
}

static BOOL WINAPI UnregisterClassA(LPCSTR name, HANDLE inst)
{
	(void)inst;
	for (int i = 0; i < 16; i++)
		if (!strcasecmp(classes[i].name, name))
			classes[i].name[0] = 0;
	return TRUE;
}

static LONG WINAPI DefWindowProcA(HWND w, UINT msg, DWORD wp, LONG lp)
{
	(void)w, (void)msg, (void)wp, (void)lp;
	return 0;
}

static LONG send(struct window *w, UINT msg, DWORD wp, LONG lp)
{
	if (msg == EM_REPLACESEL && lp) { // console output into an EDIT control: print it
		for (const char *p = (const char *)lp; *p; p++)
			if (*p != '\r')
				fputc(*p, stdout);
		fflush(stdout);
		return 0;
	}
	return w && w->proc ? w->proc(w, msg, wp, lp) : 0;
}

static HWND WINAPI CreateWindowExA(DWORD exstyle, LPCSTR cls, LPCSTR title, DWORD style, int x, int y, int w, int h,
	HWND parent, HANDLE menu, HANDLE inst, void *param)
{
	(void)menu;
	struct window *win = calloc(1, sizeof *win);
	snprintf(win->cls, sizeof win->cls, "%s", (uintptr_t)cls < 0x10000 ? "#atom" : cls);
	snprintf(win->title, sizeof win->title, "%s", title ? title : "");
	win->style = style;
	win->exstyle = exstyle;
	win->x = x, win->y = y, win->w = w, win->h = h;
	win->parent = parent;
	win->proc = DefWindowProcA;
	for (int i = 0; i < 16; i++)
		if (classes[i].name[0] && (uintptr_t)cls >= 0x10000 && !strcasecmp(classes[i].name, cls))
			win->proc = classes[i].proc;
	trace("CreateWindowEx(%s, \"%s\", %dx%d at %d,%d) -> %p\n", win->cls, win->title, w, h, x, y, (void *)win);

	struct {
		void *param;
		HANDLE inst, menu;
		HWND parent;
		int cy, cx, y, x;
		LONG style;
		LPCSTR name, cls;
		DWORD exstyle;
	} cs = {param, inst, menu, parent, h, w, y, x, style, title, cls, exstyle};
	send(win, WM_CREATE, 0, (LONG)(uintptr_t)&cs);
	return win;
}

// The game destroys and recreates its window on every renderer restart (joining a server,
// vid_restart). Keeping the SDL window for the next one avoids a visible blink.
static SDL_Window *spare;

static BOOL WINAPI DestroyWindow(HWND hw)
{
	struct window *w = hw;
	send(w, WM_DESTROY, 0, 0);
	if (w->sdl && w == game && !spare)
		spare = w->sdl;
	else if (w->sdl)
		SDL_DestroyWindow(w->sdl);
	if (w == game)
		game = NULL;
	for (unsigned i = qhead; i != qtail; i++) // drop queued messages for it
		if (queue[i % 256].hwnd == hw)
			queue[i % 256].hwnd = NULL;
	free(w);
	return TRUE;
}

static BOOL WINAPI ShowWindow(HWND hw, int cmd)
{
	struct window *w = hw;
	trace("ShowWindow(%s, %d)\n", w->cls, cmd);
	if (w->sdl) {
		if (cmd)
			SDL_ShowWindow(w->sdl);
		else if (w != game) // the renderer hides its window before every restart: keep it
			SDL_HideWindow(w->sdl);
	}
	return TRUE;
}

static BOOL WINAPI UpdateWindow(HWND w) { (void)w; return TRUE; }
static HWND WINAPI SetFocus(HWND w) { return w; }
static BOOL WINAPI SetForegroundWindow(HWND w) { (void)w; return TRUE; }
static HWND WINAPI GetForegroundWindow(void) { return game; }
static HWND WINAPI GetDesktopWindow(void) { return &desktop; }
static BOOL WINAPI InvalidateRect(HWND w, const void *r, BOOL e) { (void)w, (void)r, (void)e; return TRUE; }
static BOOL WINAPI CloseWindow(HWND w) { (void)w; return TRUE; }
static BOOL WINAPI EnumThreadWindows(DWORD t, void *f, LONG p) { (void)t, (void)f, (void)p; return TRUE; }

static BOOL WINAPI SetWindowTextA(HWND hw, LPCSTR text)
{
	struct window *w = hw;
	snprintf(w->title, sizeof w->title, "%s", text);
	if (w->sdl)
		SDL_SetWindowTitle(w->sdl, text);
	return TRUE;
}

static int WINAPI GetWindowTextA(HWND hw, LPSTR buf, int size)
{
	struct window *w = hw;
	snprintf(buf, size, "%s", w->title);
	return strlen(buf);
}

static LONG WINAPI GetWindowLongA(HWND hw, int i)
{
	struct window *w = hw;
	switch (i) {
	case -4: return (LONG)(uintptr_t)w->proc;
	case -16: return w->style;
	case -20: return w->exstyle;
	case -21: return w->userdata;
	default: return 0;
	}
}

static LONG WINAPI SetWindowLongA(HWND hw, int i, LONG v)
{
	struct window *w = hw;
	LONG old = GetWindowLongA(hw, i);
	switch (i) {
	case -4: w->proc = (WNDPROC)(uintptr_t)v; break;
	case -16: w->style = v; break;
	case -20: w->exstyle = v; break;
	case -21: w->userdata = v; break;
	}
	return old;
}

static LONG WINAPI CallWindowProcA(WNDPROC proc, HWND w, UINT msg, DWORD wp, LONG lp)
{
	return proc ? proc(w, msg, wp, lp) : 0;
}

static LONG WINAPI SendMessageA(HWND w, UINT msg, DWORD wp, LONG lp) { return send(w, msg, wp, lp); }

static void place(struct window *w, int x, int y, int cx, int cy)
{
	w->x = x, w->y = y, w->w = cx, w->h = cy;
	if (w->sdl) {
		SDL_SetWindowSize(w->sdl, cx, cy);
		SDL_SetWindowPosition(w->sdl, x, y);
	}
}

static BOOL WINAPI MoveWindow(HWND hw, int x, int y, int cx, int cy, BOOL repaint)
{
	(void)repaint;
	place(hw, x, y, cx, cy);
	return TRUE;
}

static BOOL WINAPI SetWindowPos(HWND hw, HWND after, int x, int y, int cx, int cy, UINT flags)
{
	(void)after;
	struct window *w = hw;
	if (flags & 2) // SWP_NOMOVE
		x = w->x, y = w->y;
	if (flags & 1) // SWP_NOSIZE
		cx = w->w, cy = w->h;
	place(w, x, y, cx, cy);
	return TRUE;
}

void desktop_size(int *w, int *h)
{
	sdl_init();
	const SDL_DisplayMode *m = SDL_GetDesktopDisplayMode(SDL_GetPrimaryDisplay());
	*w = m ? m->w : 1920;
	*h = m ? m->h : 1080;
}

static BOOL WINAPI GetWindowRect(HWND hw, LONG *r)
{
	struct window *w = hw;
	if (w == &desktop) {
		int dw, dh;
		desktop_size(&dw, &dh);
		r[0] = r[1] = 0, r[2] = dw, r[3] = dh;
		return TRUE;
	}
	r[0] = w->x, r[1] = w->y, r[2] = w->x + w->w, r[3] = w->y + w->h;
	return TRUE;
}

static BOOL WINAPI AdjustWindowRect(LONG *r, DWORD style, BOOL menu)
{
	(void)r, (void)style, (void)menu; // no decorations: client rect == window rect
	return TRUE;
}

static int WINAPI GetSystemMetrics(int i)
{
	int w, h;
	desktop_size(&w, &h);
	switch (i) {
	case 0: return w; // SM_CXSCREEN
	case 1: return h; // SM_CYSCREEN
	case 19: return 1; // SM_MOUSEPRESENT
	default: return 0;
	}
}

static BOOL WINAPI EnumDisplaySettingsA(LPCSTR dev, DWORD n, BYTE *dm)
{
	(void)dev;
	sdl_init();
	SDL_DisplayID d = SDL_GetPrimaryDisplay();
	const SDL_DisplayMode *mode = NULL;
	SDL_DisplayMode **list = NULL;
	int count = 0;
	if (n == 0xffffffff || n == 0xfffffffe) // ENUM_CURRENT/REGISTRY_SETTINGS
		mode = SDL_GetDesktopDisplayMode(d);
	else {
		list = SDL_GetFullscreenDisplayModes(d, &count);
		if ((int)n < count)
			mode = list[n];
	}
	if (mode) {
		*(WORD *)(dm + 36) = 124;
		*(DWORD *)(dm + 40) = 0x5c0000; // DM_BITSPERPEL | PELSWIDTH | PELSHEIGHT | DISPLAYFREQUENCY
		*(DWORD *)(dm + 104) = 32;
		*(DWORD *)(dm + 108) = mode->w;
		*(DWORD *)(dm + 112) = mode->h;
		*(DWORD *)(dm + 120) = (DWORD)(mode->refresh_rate + 0.5f);
	}
	SDL_free(list);
	return mode != NULL;
}

// Fullscreen: the game asks for a display mode, then creates a borderless window that size.
// We remember the mode and make that window SDL fullscreen at the closest mode (X11 switches
// the mode; Wayland compositors scale instead). NULL restores the desktop: windowed.
static int fs_w, fs_h;

static void apply_fullscreen(struct window *w)
{
	if (!w || !w->sdl)
		return;
	int want = fs_w && w->w == fs_w && w->h == fs_h;
	if (want == !!(SDL_GetWindowFlags(w->sdl) & SDL_WINDOW_FULLSCREEN) && !want)
		return;
	if (want) {
		SDL_DisplayMode mode;
		SDL_DisplayID d = SDL_GetDisplayForWindow(w->sdl);
		if (SDL_GetClosestFullscreenDisplayMode(d, fs_w, fs_h, 0.0f, false, &mode))
			SDL_SetWindowFullscreenMode(w->sdl, &mode);
		else
			SDL_SetWindowFullscreenMode(w->sdl, NULL); // desktop size
		trace("fullscreen %dx%d (display mode %dx%d)\n", fs_w, fs_h, mode.w, mode.h);
	}
	SDL_SetWindowFullscreen(w->sdl, want);
}

static LONG WINAPI ChangeDisplaySettingsA(BYTE *dm, DWORD flags)
{
	(void)flags;
	fs_w = dm ? *(DWORD *)(dm + 108) : 0;
	fs_h = dm ? *(DWORD *)(dm + 112) : 0;
	if (getenv("LIBCOD1_WINDOWED")) // force a window whatever r_fullscreen says
		fs_w = fs_h = 0;
	trace("ChangeDisplaySettings(%dx%d)\n", fs_w, fs_h);
	apply_fullscreen(game);
	return 0; // DISP_CHANGE_SUCCESSFUL
}

static BOOL WINAPI PeekMessageA(MSG *m, HWND w, UINT lo, UINT hi, UINT remove)
{
	(void)w, (void)lo, (void)hi;
	pump();
	while (qhead != qtail && !queue[qhead % 256].hwnd && queue[qhead % 256].message != WM_QUIT)
		qhead++; // dropped (window destroyed)
	if (qhead == qtail)
		return FALSE;
	*m = queue[qhead % 256];
	if (remove & 1)
		qhead++;
	return TRUE;
}

static int error_shown; // an error MessageBox was shown (MessageBoxA)

static BOOL WINAPI GetMessageA(MSG *m, HWND w, UINT lo, UINT hi)
{
	while (!PeekMessageA(m, w, lo, hi, 1)) {
		// after a fatal error the game waits here for the user to close its console window,
		// which we don't show: that's the quit the user would give it
		if (error_shown)
			return FALSE;
		SDL_WaitEventTimeout(NULL, 10);
	}
	return m->message != WM_QUIT;
}

static BOOL WINAPI TranslateMessage(const MSG *m) { (void)m; return FALSE; } // WM_CHAR comes from SDL text input

static LONG WINAPI DispatchMessageA(const MSG *m) { return send(m->hwnd, m->message, m->wParam, m->lParam); }

static void WINAPI PostQuitMessage(int code)
{
	queue[qtail++ % 256] = (MSG){NULL, WM_QUIT, code, 0, 0, 0, 0};
}

static UINT WINAPI RegisterWindowMessageA(LPCSTR name)
{
	static UINT next = 0xc100;
	(void)name;
	return next++;
}

static int WINAPI ShowCursor(BOOL show)
{
	cursor_shown += show ? 1 : -1;
	set_grab();
	return cursor_shown;
}

static BOOL WINAPI GetCursorPos(LONG *p)
{
	pump();
	p[0] = (LONG)cursor_x;
	p[1] = (LONG)cursor_y;
	return TRUE;
}

static BOOL WINAPI SetCursorPos(int x, int y)
{
	cursor_x = x, cursor_y = y;
	return TRUE;
}

static BOOL WINAPI ClipCursor(const LONG *r) { (void)r; return TRUE; }
static HWND WINAPI SetCapture(HWND w) { return w; }
static BOOL WINAPI ReleaseCapture(void) { return TRUE; }
static HANDLE WINAPI LoadCursorA(HANDLE i, LPCSTR n) { (void)i, (void)n; return (HANDLE)1; }
static HANDLE WINAPI LoadIconA(HANDLE i, LPCSTR n) { (void)i, (void)n; return (HANDLE)1; }
static HANDLE WINAPI LoadImageA(HANDLE i, LPCSTR n, UINT t, int x, int y, UINT f) { (void)i, (void)n, (void)t, (void)x, (void)y, (void)f; return (HANDLE)1; }
static UINT WINAPI SetTimer(HWND w, UINT id, UINT ms, void *f) { (void)w, (void)ms, (void)f; return id ? id : 1; }
static BOOL WINAPI KillTimer(HWND w, UINT id) { (void)w, (void)id; return TRUE; }
static BOOL WINAPI RegisterHotKey(HWND w, int id, UINT m, UINT vk) { (void)w, (void)id, (void)m, (void)vk; return TRUE; }
static BOOL WINAPI UnregisterHotKey(HWND w, int id) { (void)w, (void)id; return TRUE; }
static BOOL WINAPI SystemParametersInfoA(UINT a, UINT b, void *c, UINT d) { (void)a, (void)b, (void)c, (void)d; return TRUE; }

// clipboard: GetClipboardData's handle is the text itself, GlobalLock returns it
static char *clip;
static BOOL WINAPI OpenClipboard(HWND w) { (void)w; return TRUE; }
static BOOL WINAPI CloseClipboard(void) { return TRUE; }
static HANDLE WINAPI GetClipboardData(UINT fmt)
{
	if (fmt != 1) // CF_TEXT
		return NULL;
	SDL_free(clip);
	clip = SDL_GetClipboardText();
	return clip && *clip ? clip : NULL;
}

static int wsprintfA(char *buf, const char *fmt, ...) // cdecl
{
	va_list ap;
	va_start(ap, fmt);
	int n = vsprintf(buf, fmt, ap);
	va_end(ap);
	return n;
}

// ---- GDI32: an HDC is its HWND

static HDC WINAPI GetDC(HWND w) { return w ? w : &desktop; }
static int WINAPI ReleaseDC(HWND w, HDC dc) { (void)w, (void)dc; return 1; }
static BOOL WINAPI DeleteDC(HDC dc) { (void)dc; return TRUE; }

static void fill_pfd(BYTE *p)
{
	memset(p, 0, 40);
	*(WORD *)p = 40;
	*(WORD *)(p + 2) = 1;
	*(DWORD *)(p + 4) = 0x25; // DRAW_TO_WINDOW | SUPPORT_OPENGL | DOUBLEBUFFER
	p[9] = 32;
	p[10] = p[12] = p[14] = p[16] = 8;
	p[11] = 16, p[13] = 8, p[17] = 24;
	p[23] = 24; // depth
	p[24] = 8;  // stencil
}

static int WINAPI ChoosePixelFormat(HDC dc, const void *pfd) { (void)dc, (void)pfd; return 1; }

static int WINAPI DescribePixelFormat(HDC dc, int i, UINT size, BYTE *pfd)
{
	(void)dc, (void)i;
	if (pfd && size >= 40)
		fill_pfd(pfd);
	return 1;
}

static BOOL WINAPI SetPixelFormat(HDC dc, int i, const void *pfd)
{
	(void)i, (void)pfd;
	struct window *w = dc;
	sdl_init();
	if (w->sdl)
		return TRUE;
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_COMPATIBILITY);
	SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24);
	SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 8);
	SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
	if (spare) {
		w->sdl = spare;
		spare = NULL;
		int cw, ch;
		SDL_GetWindowSize(w->sdl, &cw, &ch);
		// same size and still fullscreen: nothing to change (leaving fullscreen flashes)
		if (!(cw == w->w && ch == w->h && fs_w == w->w && fs_h == w->h)) {
			SDL_SetWindowFullscreen(w->sdl, false);
			SDL_SetWindowSize(w->sdl, w->w, w->h);
		}
		SDL_SetWindowTitle(w->sdl, w->title);
		SDL_ShowWindow(w->sdl);
		trace("reused window %dx%d (was %dx%d)\n", w->w, w->h, cw, ch);
	} else
		w->sdl = SDL_CreateWindow(w->title, w->w, w->h, SDL_WINDOW_OPENGL);
	if (!w->sdl) {
		fprintf(stderr, "SDL_CreateWindow: %s\n", SDL_GetError());
		return FALSE;
	}
	game = w;
	apply_fullscreen(w);
	set_grab();
	post(w, WM_ACTIVATE, 1, 0);
	return TRUE;
}

int window_render_size(int *w, int *h)
{
	if (!game)
		return 0;
	*w = game->w, *h = game->h;
	return *w > 0 && *h > 0;
}

SDL_Window *gdi_sdl_window(HDC dc) { return dc ? ((struct window *)dc)->sdl : NULL; }

int hud_aspect_enabled(void);
int ui_menu_frame; // set by the ui syscall hook when a menu drew its full-screen background
// gamma.c applies the game's gamma ramp to our window's frames (SDL3 has no display gamma)
void gamma_set(const WORD *ramp), gamma_get(WORD *ramp), gamma_apply(int w, int h);
extern int *client_state, client_active; // patches.c: client connection state, value when playing

// Menus, loading screens and cinematics are drawn in a centered 4:3 area; on those frames
// blank the side bars just before the swap (the stock code queued a full-screen pic instead,
// see patches.c). Gameplay frames are never touched.
// The game's GL state (clear color, scissor) is restored.
static void clear_bars(struct window *w)
{
	static void (*clear_color)(float, float, float, float), (*clear)(unsigned), (*get_floatv)(unsigned, float *),
		(*get_integerv)(unsigned, int *), (*scissor)(int, int, int, int), (*enable)(unsigned),
		(*disable)(unsigned);
	static unsigned char (*is_enabled)(unsigned);
	int bar = (w->w - w->h * 4 / 3) / 2;
	int not_playing = client_state && *client_state != client_active; // menus, loading, cinematics
	if (!(ui_menu_frame || not_playing) || bar <= 0)
		return;
	ui_menu_frame = 0;
	if (!clear) {
		clear_color = (void *)SDL_GL_GetProcAddress("glClearColor");
		clear = (void *)SDL_GL_GetProcAddress("glClear");
		get_floatv = (void *)SDL_GL_GetProcAddress("glGetFloatv");
		get_integerv = (void *)SDL_GL_GetProcAddress("glGetIntegerv");
		scissor = (void *)SDL_GL_GetProcAddress("glScissor");
		enable = (void *)SDL_GL_GetProcAddress("glEnable");
		disable = (void *)SDL_GL_GetProcAddress("glDisable");
		is_enabled = (void *)SDL_GL_GetProcAddress("glIsEnabled");
	}
	float old_color[4];
	int old_box[4], had_scissor = is_enabled(0x0c11); // GL_SCISSOR_TEST
	get_floatv(0x0c22, old_color);	   // GL_COLOR_CLEAR_VALUE
	get_integerv(0x0c10, old_box);	   // GL_SCISSOR_BOX
	enable(0x0c11);
	clear_color(0, 0, 0, 1);
	scissor(0, 0, bar, w->h);
	clear(0x4000); // GL_COLOR_BUFFER_BIT
	scissor(w->w - bar, 0, bar, w->h);
	clear(0x4000);
	clear_color(old_color[0], old_color[1], old_color[2], old_color[3]);
	scissor(old_box[0], old_box[1], old_box[2], old_box[3]);
	if (!had_scissor)
		disable(0x0c11);
}

static BOOL WINAPI SwapBuffers(HDC dc)
{
	struct window *w = dc;
	if (w->sdl) {
		if (getenv("LIBCOD1_SYSCALLS"))
			fprintf(stderr, "swap\n");
		if (hud_aspect_enabled())
			clear_bars(w);
		int pw, ph;
		SDL_GetWindowSizeInPixels(w->sdl, &pw, &ph);
		gamma_apply(pw, ph);
		SDL_GL_SwapWindow(w->sdl);
	}
	return TRUE;
}

static int WINAPI GetDeviceCaps(HDC dc, int i)
{
	(void)dc;
	int w, h;
	desktop_size(&w, &h);
	switch (i) {
	case 8: return w;	  // HORZRES
	case 10: return h;	  // VERTRES
	case 12: return 32;	  // BITSPIXEL
	case 14: return 1;	  // PLANES
	case 116: return 60;	  // VREFRESH
	default: return 0;
	}
}

static BOOL WINAPI GetDeviceGammaRamp(HDC dc, WORD *ramp) { (void)dc; gamma_get(ramp); return TRUE; }
static BOOL WINAPI SetDeviceGammaRamp(HDC dc, const WORD *ramp)
{
	(void)dc;
	trace("SetDeviceGammaRamp: [128] %u %u %u\n", ramp[128], ramp[256 + 128], ramp[512 + 128]);
	gamma_set(ramp);
	return TRUE;
}
static HANDLE WINAPI CreateSolidBrush(DWORD c) { (void)c; return (HANDLE)1; }
static HANDLE WINAPI CreateFontA(int a, int b, int c, int d, int e, DWORD f, DWORD g, DWORD h, DWORD i, DWORD j, DWORD k, DWORD l, DWORD m, LPCSTR n)
{
	(void)a, (void)b, (void)c, (void)d, (void)e, (void)f, (void)g, (void)h, (void)i, (void)j, (void)k, (void)l, (void)m, (void)n;
	return (HANDLE)1;
}
static DWORD WINAPI SetBkColor(HDC dc, DWORD c) { (void)dc, (void)c; return 0; }
static DWORD WINAPI SetTextColor(HDC dc, DWORD c) { (void)dc, (void)c; return 0; }

static int WINAPI MessageBoxA(HWND w, LPCSTR text, LPCSTR caption, UINT type)
{
	(void)w;
	fprintf(stderr, "[MessageBox] %s: %s\n", caption ? caption : "", text ? text : "");
	if ((type & 0xf0) == 0x10 || (caption && strstr(caption, "Error"))) // MB_ICONERROR
		error_shown = 1;
	switch (type & 0xf) {
	case 3: // MB_YESNOCANCEL
	case 4: return 7; // MB_YESNO -> IDNO (the only one seen: "run in safe mode?")
	default: return 1; // IDOK
	}
}

const struct export user32_exports[] = {
	EXPORT(MessageBoxA),
	EXPORT(RegisterClassA), EXPORT(UnregisterClassA), EXPORT(DefWindowProcA), EXPORT(CreateWindowExA),
	EXPORT(DestroyWindow), EXPORT(ShowWindow), EXPORT(UpdateWindow), EXPORT(SetFocus),
	EXPORT(SetForegroundWindow), EXPORT(GetForegroundWindow), EXPORT(GetDesktopWindow),
	EXPORT(InvalidateRect), EXPORT(CloseWindow), EXPORT(EnumThreadWindows), EXPORT(SetWindowTextA),
	EXPORT(GetWindowTextA), EXPORT(GetWindowLongA), EXPORT(SetWindowLongA), EXPORT(CallWindowProcA),
	EXPORT(SendMessageA), EXPORT(MoveWindow), EXPORT(SetWindowPos), EXPORT(GetWindowRect),
	EXPORT(AdjustWindowRect), EXPORT(GetSystemMetrics), EXPORT(EnumDisplaySettingsA),
	EXPORT(ChangeDisplaySettingsA), EXPORT(PeekMessageA), EXPORT(GetMessageA), EXPORT(TranslateMessage),
	EXPORT(DispatchMessageA), EXPORT(PostQuitMessage), EXPORT(RegisterWindowMessageA), EXPORT(ShowCursor),
	EXPORT(GetCursorPos), EXPORT(SetCursorPos), EXPORT(ClipCursor), EXPORT(SetCapture),
	EXPORT(ReleaseCapture), EXPORT(LoadCursorA), EXPORT(LoadIconA), EXPORT(LoadImageA),
	EXPORT(MapVirtualKeyA), EXPORT(SetTimer), EXPORT(KillTimer), EXPORT(RegisterHotKey),
	EXPORT(UnregisterHotKey), EXPORT(SystemParametersInfoA), EXPORT(OpenClipboard), EXPORT(CloseClipboard),
	EXPORT(GetClipboardData), EXPORT(wsprintfA), EXPORT(GetDC), EXPORT(ReleaseDC), {0}};

const struct export gdi32_exports[] = {
	EXPORT(ChoosePixelFormat), EXPORT(DescribePixelFormat), EXPORT(SetPixelFormat), EXPORT(SwapBuffers),
	EXPORT(DeleteDC), EXPORT(GetDeviceCaps), EXPORT(GetDeviceGammaRamp), EXPORT(SetDeviceGammaRamp),
	EXPORT(CreateSolidBrush), EXPORT(CreateFontA), EXPORT(SetBkColor), EXPORT(SetTextColor), {0}};
