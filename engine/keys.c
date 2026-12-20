// libcod1 engine: keys. Key numbers are CoD's: printable ASCII as is (lower case), the rest from the
// exe's name table (0x57b8d0; its twin 0x57bcd0 holds the same keys' KEY_* string references,
// shown to players: "KEY_SPACE" -> "Space"). 128..147 are accented letters, named by their
// Latin-1 code ("233" binds é). Bindings run like CL_KeyEvent 0x40dc30: a "+command" binding
// gets the key and time as arguments on press and "-command" on release, anything else runs on
// press; held keys don't repeat.
#include "keys.h"
#include "ui_menu.h"
#include "common.h"
#include "con.h"
#include "net.h"
#include "localize.h"
#include <SDL3/SDL_iostream.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const struct {
	const char *name;
	int key;
} names[] = {
	{"TAB", 9}, {"ENTER", 13}, {"ESCAPE", 27}, {"SPACE", 32}, {"BACKSPACE", 127}, {"UPARROW", 154},
	{"DOWNARROW", 155}, {"LEFTARROW", 156}, {"RIGHTARROW", 157}, {"ALT", 158}, {"CTRL", 159}, {"SHIFT", 160},
	{"CAPSLOCK", 151}, {"F1", 167}, {"F2", 168}, {"F3", 169}, {"F4", 170}, {"F5", 171},
	{"F6", 172}, {"F7", 173}, {"F8", 174}, {"F9", 175}, {"F10", 176}, {"F11", 177},
	{"F12", 178}, {"INS", 161}, {"DEL", 162}, {"PGDN", 163}, {"PGUP", 164}, {"HOME", 165},
	{"END", 166}, {"MOUSE1", 200}, {"MOUSE2", 201}, {"MOUSE3", 202}, {"MOUSE4", 203}, {"MOUSE5", 204},
	{"MWHEELUP", 206}, {"MWHEELDOWN", 205}, {"JOY1", 207}, {"JOY2", 208}, {"JOY3", 209}, {"JOY4", 210},
	{"JOY5", 211}, {"JOY6", 212}, {"JOY7", 213}, {"JOY8", 214}, {"JOY9", 215}, {"JOY10", 216},
	{"JOY11", 217}, {"JOY12", 218}, {"JOY13", 219}, {"JOY14", 220}, {"JOY15", 221}, {"JOY16", 222},
	{"JOY17", 223}, {"JOY18", 224}, {"JOY19", 225}, {"JOY20", 226}, {"JOY21", 227}, {"JOY22", 228},
	{"JOY23", 229}, {"JOY24", 230}, {"JOY25", 231}, {"JOY26", 232}, {"JOY27", 233}, {"JOY28", 234},
	{"JOY29", 235}, {"JOY30", 236}, {"JOY31", 237}, {"JOY32", 238}, {"AUX1", 239}, {"AUX2", 240},
	{"AUX3", 241}, {"AUX4", 242}, {"AUX5", 243}, {"AUX6", 244}, {"AUX7", 245}, {"AUX8", 246},
	{"AUX9", 247}, {"AUX10", 248}, {"AUX11", 249}, {"AUX12", 250}, {"AUX13", 251}, {"AUX14", 252},
	{"AUX15", 253}, {"AUX16", 254}, {"KP_HOME", 182}, {"KP_UPARROW", 183}, {"KP_PGUP", 184}, {"KP_LEFTARROW", 185},
	{"KP_5", 186}, {"KP_RIGHTARROW", 187}, {"KP_END", 188}, {"KP_DOWNARROW", 189}, {"KP_PGDN", 190}, {"KP_ENTER", 191},
	{"KP_INS", 192}, {"KP_DEL", 193}, {"KP_SLASH", 194}, {"KP_MINUS", 195}, {"KP_PLUS", 196}, {"KP_NUMLOCK", 197},
	{"KP_STAR", 198}, {"KP_EQUALS", 199}, {"PAUSE", 153}, {"SEMICOLON", 59}, {"COMMAND", 150}, {"181", 128},
	{"191", 129}, {"223", 130}, {"224", 131}, {"225", 132}, {"228", 133}, {"229", 134},
	{"230", 135}, {"231", 136}, {"232", 137}, {"233", 138}, {"236", 139}, {"241", 140},
	{"242", 141}, {"243", 142}, {"246", 143}, {"248", 144}, {"249", 145}, {"250", 146},
	{"252", 147},
};

// cl_language 1 (French): the digit keys are named after their unshifted AZERTY characters
static const char *const azerty[10] = {"\xe0", "&", "\xe9", "\"", "'", "(", "-", "\xe8", "_", "\xe7"};

static char *bindings[256];
static int downs[256];

int Key_StringToKeynum(const char *s)
{
	if (!s || !*s)
		return -1;
	if (!s[1])
		return (signed char)s[0]; // as typed (bind lowers it, unbind doesn't: docs/quirks.md)
	if (s[0] == '0' && s[1] == 'x' && strlen(s) == 4) {
		int n = (int)strtol(s + 2, NULL, 16);
		return n;
	}
	for (size_t i = 0; i < sizeof names / sizeof *names; i++)
		if (!Q_stricmp(s, names[i].name))
			return names[i].key;
	return -1;
}

const char *Key_KeynumToString(int key, int translate)
{
	static char tiny[16];
	if (key == -1)
		return "<KEY NOT FOUND>";
	if (key < 0 || key > 255)
		return "<OUT OF RANGE>";
	if (translate && key >= '0' && key <= '9' && Cvar_VariableIntegerValue("cl_language") == 1)
		return azerty[key - '0'];
	if (key > 32 && key < 127 && key != '"' && (key != ';' || translate)) {
		tiny[0] = (char)(key >= 'a' && key <= 'z' ? key - 32 : key), tiny[1] = 0;
		return tiny;
	}
	for (size_t i = 0; i < sizeof names / sizeof *names; i++)
		if (names[i].key == key) {
			const char *n = names[i].name;
			if (!translate)
				return n;
			if (n[0] >= '0' && n[0] <= '9')
				tiny[0] = (char)atoi(n), tiny[1] = 0;
			else
				snprintf(tiny, sizeof tiny, "KEY_%s", n);
			return tiny;
		}
	snprintf(tiny, sizeof tiny, "0x%02x", key);
	return tiny;
}

const char *Key_Binding(int key) { return key >= 0 && key < 256 ? bindings[key] : NULL; }

void Key_SetBinding(int key, const char *cmd)
{
	if (key < 0 || key > 255)
		return;
	free(bindings[key]);
	bindings[key] = cmd ? strdup(cmd) : NULL;
}

int Key_IsDown(int key) { return key >= 0 && key < 256 && downs[key]; }

// CL_KeyEvent 0x40dc30: ` and ~ toggle the console; with it (or the chat) open, presses (and
// repeats) go to it, releases still end +commands
void Key_Event(int key, int down, int time)
{
	if (key < 0 || key > 255)
		return;
	int repeat = down && ++downs[key] > 1;
	if (!down)
		downs[key] = 0;
	if (repeat && (!(Con_IsOpen() || Con_ChatOpen()) || key == '`' || key == '~' || key == K_ESCAPE))
		return;
	if (key == '`' || key == '~') {
		if (down)
			Con_ToggleConsole_f();
		return;
	}
	if (!down) {
		const char *b = bindings[key];
		if (b && b[0] == '+') {
			char cmd[1100];
			snprintf(cmd, sizeof cmd, "-%s %i %i\n", b + 1, key, time);
			Cbuf_AddText(cmd);
		}
		if (UI_Active()) // a release ends a slider drag
			UI_KeyEvent(key, 0);
		return;
	}
	if (Con_IsOpen()) {
		Con_Key(key, CL_ServerTime() > 0);
		return;
	}
	if (UI_Active()) { // KEYCATCH_UI
		UI_KeyEvent(key, 1);
		return;
	}
	if (Con_ChatOpen()) {
		Con_ChatKey(key);
		return;
	}
	if (key == K_ESCAPE) { // nothing up: the in-game menu (CL_KeyEvent)
		CL_EscapeMenu();
		return;
	}
	if (CL_KeyEvent(key)) // the scoreboard's scroll keys
		return;
	const char *b = bindings[key];
	if (!b) {
		if (key >= K_MOUSE1)
			Com_Printf("%s is unbound, use controls menu to set.\n", Key_KeynumToString(key, 0));
		return;
	}
	char cmd[1100];
	snprintf(cmd, sizeof cmd, b[0] == '+' ? "%s %i %i\n" : "%s\n", b, key, time);
	Cbuf_AddText(cmd);
}

static void Key_Bind_f(void)
{
	if (Cmd_Argc() < 2) {
		Com_Printf("bind <key> [command] : attach a command to a key\n");
		return;
	}
	int k = Key_StringToKeynum(Cmd_Argv(1));
	if (k < 0 || k > 255) {
		Com_Printf("\"%s\" isn't a valid key\n", Cmd_Argv(1));
		return;
	}
	if (Cmd_Argc() == 2) {
		k = k >= 'A' && k <= 'Z' ? k + 32 : k;
		if (bindings[k])
			Com_Printf("\"%s\" = \"%s\"\n", Cmd_Argv(1), bindings[k]);
		else
			Com_Printf("\"%s\" is not bound\n", Cmd_Argv(1));
		return;
	}
	Key_SetBinding(k >= 'A' && k <= 'Z' ? k + 32 : k, Cmd_ArgsFrom(2));
}

static void Key_Unbind_f(void)
{
	if (Cmd_Argc() != 2) {
		Com_Printf("unbind <key> : remove commands from a key\n");
		return;
	}
	int k = Key_StringToKeynum(Cmd_Argv(1));
	if (k < 0 || k > 255) {
		Com_Printf("\"%s\" isn't a valid key\n", Cmd_Argv(1));
		return;
	}
	Key_SetBinding(k, ""); // an empty binding, not none
}

static void Key_Unbindall_f(void)
{
	for (int i = 0; i < 256; i++)
		if (bindings[i])
			Key_SetBinding(i, "");
}

static void Key_Bindlist_f(void)
{
	for (int i = 0; i < 256; i++)
		if (bindings[i] && bindings[i][0])
			Com_Printf("%s \"%s\"\n", Key_KeynumToString(i, 0), bindings[i]);
}

// the controls menu's commands (ui_shared's binding table, cgame 0x3006f150): only these get key names
static const char *const menu_commands[] = {
	"+scores", "+speed", "+forward", "+back", "+moveleft", "+moveright", "+moveup", "+movedown", "+left",
	"+right", "+strafe", "+lookup", "+lookdown", "+mlook", "centerview", "+attack", "weapprev", "weapnext",
	"weapalt", "scoresUp", "scoresDown", "messagemode", "messagemode2", "messagemode3", "messagemode4",
	"+activate", "+reload", "help", "+leanleft", "+leanright", "vote yes", "vote no", "mp_QuickMessage",
	"weaponslot primary", "weaponslot primaryb", "weaponslot pistol", "weaponslot grenade",
	"weaponslot smokegrenade", "+melee", "+prone", "lowerstance", "raisestance", "togglecrouch", "toggleprone",
	"goprone", "gocrouch", "+gostand", "toggle cl_run", "screenshot", "screenshotJPEG",
};

// a key's shown name: its KEY_* string translated, else the name itself (0x30046940)
static const char *shown_name(int key)
{
	const char *n = Key_KeynumToString(key, 1), *t = Loc_Find(n);
	return t ? t : n;
}

int Key_CommandKeyNums(const char *cmd, int keys[2])
{
	size_t i = 0, n = sizeof menu_commands / sizeof *menu_commands;
	keys[0] = keys[1] = -1;
	while (i < n && Q_stricmp(menu_commands[i], cmd))
		i++;
	if (i == n)
		return -1;
	for (int k = 0, b = 0; k < 256 && b < 2; k++) // the first two keys bound to it (0x300464e0)
		if (bindings[k] && bindings[k][0] && !Q_stricmp(bindings[k], menu_commands[i]))
			keys[b++] = k;
	return (int)i;
}

const char *Key_CommandKeys(const char *cmd, int *bound)
{
	static char names[256];
	int keys[2];
	Key_CommandKeyNums(cmd, keys);
	int n = *bound = (keys[0] >= 0) + (keys[1] >= 0);
	if (!n)
		return Loc_String("KEY_UNBOUND");
	SDL_strlcpy(names, shown_name(keys[0]), sizeof names);
	if (n > 1) {
		size_t m = strlen(names);
		snprintf(names + m, sizeof names - m, " %s ", Loc_String("KEY_OR"));
		m = strlen(names);
		snprintf(names + m, sizeof names - m, "%s", shown_name(keys[1]));
	}
	return names;
}

const char *Key_InsertBindings(const char *text)
{
	static char outs[2][1024];
	static int which;
	const char *open = strstr(text, "[{"), *close = open ? strstr(open + 2, "}]") : NULL;
	if (!close || close - open - 2 >= 256)
		return text;
	char cmd[256];
	snprintf(cmd, sizeof cmd, "%.*s", (int)(close - open - 2), open + 2);
	size_t i = 0;
	while (i < sizeof menu_commands / sizeof *menu_commands && Q_stricmp(menu_commands[i], cmd))
		i++;
	if (i == sizeof menu_commands / sizeof *menu_commands)
		return text;
	int bound;
	char names[256];
	SDL_strlcpy(names, Key_CommandKeys(menu_commands[i], &bound), sizeof names);
	if (!bound)
		return text;
	if ((open - text) + strlen(names) + strlen(close + 2) > 0x3ff) {
		Com_Printf("String too long to add key binding: %s\n", text);
		return text;
	}
	char *out = outs[which = !which];
	snprintf(out, sizeof outs[0], "%.*s%s%s", (int)(open - text) + 1, text, names, close + 1); // the brackets stay (0x300229b0)
	return out;
}

void Key_WriteBindings(SDL_IOStream *f)
{
	SDL_IOprintf(f, "unbindall\n");
	for (int k = 0; k < 256; k++)
		if (bindings[k] && *bindings[k])
			SDL_IOprintf(f, "bind %s \"%s\"\n", Key_KeynumToString(k, 0), bindings[k]);
}

void Key_Init(void)
{
	Cmd_AddCommand("bind", Key_Bind_f);
	Cmd_AddCommand("unbind", Key_Unbind_f);
	Cmd_AddCommand("unbindall", Key_Unbindall_f);
	Cmd_AddCommand("bindlist", Key_Bindlist_f);
	Cvar_Get("cl_language", "0", CVAR_ARCHIVE);
}
