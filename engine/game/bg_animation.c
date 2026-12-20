// libcod1 engine: the player animation scripts and the players' anim trees, the game module's side
// (bg_animation.c of game_mp_x86.dll, 0x20001000..0x20004f4e). mp/playeranim.script picks each
// player's legs/torso anims by state, movetype and conditions (pmove calls the script, the
// playerstate carries the picks); ClientEndFrame then drives the server DObj's tree from them
// (hit boxes) and turns the body (bone controllers). Parser quirks kept: see docs/quirks.md.
#include "g_local.h"
#include "server.h"
#include "xanim.h"
#include "xanim_tree.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

bg_anim_t bgs;
clientinfo_t bg_clientinfo[MAX_CLIENTS];

// -- strings (BG_StringHashValue 0x20001000, BG_IndexForString 0x20001280)

typedef struct {
	const char *string;
	int hash;
} anim_string_t;

static int string_hash(const char *s)
{
	int h = 0;
	for (int i = 0; s[i]; i++)
		h += tolower_ascii(s[i]) * (i + 119);
	return h == -1 ? 0 : h;
}

static anim_string_t states_str[] = {{"RELAXED", -1}, {"QUERY", -1}, {"ALERT", -1}, {"COMBAT", -1}, {NULL, -1}};
static anim_string_t movetypes_str[] = {{"** UNUSED **", -1}, {"IDLE", -1}, {"IDLECR", -1}, {"IDLEPRONE", -1}, {"WALK", -1},
					{"WALKBK", -1}, {"WALKCR", -1}, {"WALKCRBK", -1}, {"WALKPRONE", -1}, {"WALKPRONEBK", -1},
					{"RUN", -1}, {"RUNBK", -1}, {"RUNCR", -1}, {"RUNCRBK", -1}, {"TURNRIGHT", -1},
					{"TURNLEFT", -1}, {"CLIMBUP", -1}, {"CLIMBDOWN", -1}, {NULL, -1}};
static anim_string_t events_str[] = {{"PAIN", -1}, {"DEATH", -1}, {"FIREWEAPON", -1}, {"JUMP", -1}, {"JUMPBK", -1},
				     {"LAND", -1}, {"DROPWEAPON", -1}, {"RAISEWEAPON", -1}, {"CLIMBMOUNT", -1},
				     {"CLIMBDISMOUNT", -1}, {"RELOAD", -1}, {"CROUCH_TO_PRONE", -1}, {"PRONE_TO_CROUCH", -1},
				     {"MELEEATTACK", -1}, {NULL, -1}};
static anim_string_t bodyparts_str[] = {{"** UNUSED **", -1}, {"LEGS", -1}, {"TORSO", -1}, {"BOTH", -1}, {NULL, -1}};
static anim_string_t mounted_str[] = {{"** UNUSED **", -1}, {"MG42", -1}, {NULL, -1}};
static anim_string_t weaponclass_str[] = {{"RIFLE", -1}, {"MG", -1}, {"SMG", -1}, {"PISTOL", -1}, {"GRENADE", -1},
					  {"ROCKETLAUNCHER", -1}, {"TURRET", -1}, {"NON-PLAYER", -1}, {NULL, -1}};
static anim_string_t weapon_pos_str[] = {{"HIP", -1}, {"ADS", -1}, {NULL, -1}};
static anim_string_t strafing_str[] = {{"NOT", -1}, {"LEFT", -1}, {"RIGHT", -1}, {NULL, -1}};
static anim_string_t conditions_str[] = {{"WEAPONS", -1}, {"WEAPONCLASS", -1}, {"MOUNTED", -1}, {"MOVETYPE", -1},
					 {"UNDERHAND", -1}, {"CROUCHING", -1}, {"FIRING", -1}, {"WEAPON_POSITION", -1},
					 {"STRAFING", -1}, {NULL, -1}};
static anim_string_t parse_modes_str[] = {{"defines", -1}, {"animations", -1}, {"canned_animations", -1},
					  {"statechanges", -1}, {"events", -1}, {NULL, -1}};
static anim_string_t weapon_str[BG_MAX_WEAPONS + 1]; // "none" then the weapon names (BG_InitWeaponStrings)

enum { CONDTYPE_BITFLAGS, CONDTYPE_VALUE };
static const struct {
	int type;
	anim_string_t *values;
} conditions[ANIM_COND_NUM] = {
	{CONDTYPE_BITFLAGS, weapon_str}, {CONDTYPE_BITFLAGS, weaponclass_str}, {CONDTYPE_VALUE, mounted_str},
	{CONDTYPE_BITFLAGS, movetypes_str}, {CONDTYPE_VALUE, NULL}, {CONDTYPE_VALUE, NULL}, {CONDTYPE_VALUE, NULL},
	{CONDTYPE_VALUE, weapon_pos_str}, {CONDTYPE_VALUE, strafing_str},
};

static const char *script_name = "mp/playeranim.script"; // NULL once parsed (0x2006cbe8: errors no longer name it)

// BG_AnimParseError 0x20001050: fatal, with the file and line
static int parse_line;
__attribute__((noreturn)) static void parse_error(const char *fmt, ...) PRINTF(1, 2);
static void parse_error(const char *fmt, ...)
{
	char text[1024];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(text, sizeof text, fmt, ap);
	va_end(ap);
	if (script_name)
		G_Error("%s: Error parsing \"%s\" (line %i)", text, script_name, parse_line + 1);
	G_Error("%s", text);
}

static int index_for_string(const char *token, anim_string_t *strings, int allow_fail)
{
	int hash = string_hash(token);
	for (int i = 0; strings[i].string; i++) {
		if (strings[i].hash == -1)
			strings[i].hash = string_hash(strings[i].string);
		if (hash == strings[i].hash && !Q_stricmp(token, strings[i].string))
			return i;
	}
	if (!allow_fail)
		parse_error("BG_IndexForString: unknown token '%s'", token);
	return -1;
}

// BG_InitWeaponStrings 0x20001360: built once, at the first parse (the DLL never rebuilds it)
static int weapon_strings_done;
static void init_weapon_strings(void)
{
	memset(weapon_str, 0, sizeof weapon_str);
	weapon_str[0] = (anim_string_t){"none", string_hash("none")};
	for (int i = 1; i <= bg_num_weapons; i++)
		weapon_str[i] = (anim_string_t){CopyString(bg_weapons[i].name), string_hash(bg_weapons[i].name)};
	weapon_strings_done = 1;
}

// -- the tokenizer (Com_Parse in its space-delimited mode, 0x2003d7d0): // and /* */ comments,
// "quoted" strings, any other run of characters above ' '; an empty token where a line ends
// unless line breaks are allowed. UngetToken (0x2003d570) re-reads the last one.

static const char *tok_backup;
static int tok_backup_line, tok_unget;
static char tok[1024];

static const char *parse_ext(const char **p, int allow_line_breaks)
{
	if (tok_unget) {
		tok_unget = 0;
		*p = tok_backup;
		parse_line = tok_backup_line;
	}
	tok[0] = 0;
	tok_backup = *p, tok_backup_line = parse_line;
	const char *s = *p;
	if (!s)
		return tok;
	int newlines = 0;
	for (;;) {
		while (*s && (unsigned char)*s <= ' ') {
			if (*s == '\n')
				parse_line++, newlines = 1;
			s++;
		}
		if (!*s) {
			*p = NULL;
			return tok;
		}
		if (newlines && !allow_line_breaks) {
			*p = s;
			return tok;
		}
		if (s[0] == '/' && s[1] == '/') {
			while (*s && *s != '\n')
				s++;
		} else if (s[0] == '/' && s[1] == '*') {
			while (*s && !(s[0] == '*' && s[1] == '/')) {
				if (*s == '\n')
					parse_line++;
				s++;
			}
			if (*s)
				s += 2;
		} else
			break;
	}
	int n = 0;
	if (*s == '"') {
		for (s++; *s && *s != '"'; s++) {
			if (*s == '\\' && s[1] == '"')
				s++;
			if (*s == '\n')
				parse_line++;
			if (n < (int)sizeof tok - 1)
				tok[n++] = *s;
		}
		if (*s)
			s++;
	} else {
		for (; (unsigned char)*s > ' '; s++)
			if (n < (int)sizeof tok - 1)
				tok[n++] = *s;
		if (n == (int)sizeof tok)
			n = 0;
	}
	tok[n] = 0;
	*p = s;
	return tok;
}

static void unget_token(void)
{
	if (tok_unget)
		parse_error("UngetToken called twice");
	tok_unget = 1;
}

// the main loop's way back to a token it read (0x2000285a): the text pointer moved back by its
// length, to its first character (an unget would go back before the line break in front of it)
static void rewind_token(const char **p, const char *token)
{
	size_t n = strlen(token);
	*p -= n;
	if (strncmp(*p, token, n))
		parse_error("BG_AnimParseAnimScript: internal error");
}

static void strip_comma(char *s)
{
	size_t n = strlen(s);
	if (n && s[n - 1] == ',')
		s[n - 1] = 0;
}

// -- the script (BG_AnimParseAnimScript 0x200022b0)

enum { PARSEMODE_DEFINES, PARSEMODE_ANIMATIONS, PARSEMODE_CANNED_ANIMATIONS, PARSEMODE_STATECHANGES, PARSEMODE_EVENTS };

typedef struct {
	uint32_t anim; // the "multiplayer" tree's reference (Scr_FindAnim): tree << 16 | node
	int hash;
	char name[64];
} anim_name_t;

static anim_name_t *collect; // the first pass: the anims the script names, in order
static int *collect_count;

static struct {
	anim_string_t strings[ANIM_COND_NUM][16];
	uint32_t bits[ANIM_COND_NUM][16][2];
	int count[ANIM_COND_NUM];
	char buf[10000];
	int buf_used;
} defines;

static int parse_movetype, parse_event; // of the block being parsed

// BG_AnimationIndexForString 0x20001100
static int animation_index(const char *name)
{
	int hash = string_hash(name);
	if (collect) {
		for (int i = 0; i < *collect_count; i++)
			if (hash == collect[i].hash && !Q_stricmp(name, collect[i].name))
				return i;
		anim_name_t *a = &collect[(*collect_count)];
		Scr_FindAnim("multiplayer", name, &a->anim);
		SDL_strlcpy(a->name, name, sizeof a->name);
		a->hash = hash;
		return (*collect_count)++;
	}
	for (int i = 0; i < bgs.num_animations; i++)
		if (hash == bgs.animations[i].hash && !Q_stricmp(name, bgs.animations[i].name))
			return i;
	parse_error("BG_AnimationIndexForString: unknown player animation '%s'", name);
}

// BG_ParseConditionBits 0x20001770: names joined by AND (MINUS / NOT takes the rest away) up to a
// trailing comma or the line's end. Kept from the DLL: the names' bits accumulate (a MINUS clears
// the earlier names too), and the second result word isn't cleared first.
static void parse_condition_bits(const char **p, anim_string_t *strings, int cond, uint32_t result[2])
{
	int end = 0, minus = 0;
	char current[64] = "";
	uint32_t bits[2] = {0, 0};
	result[0] = 0;
	for (;;) {
		const char *t = parse_ext(p, 0);
		char token[1024];
		SDL_strlcpy(token, t, sizeof token);
		if (!token[0]) {
			unget_token();
			end = 1;
			if (!current[0])
				return;
		} else {
			if (!Q_stricmp(token, ","))
				end = 1;
			if (!Q_stricmp(token, "none")) {
				result[0] |= 1;
				if (end)
					return;
				continue;
			}
			if (!Q_stricmp(token, "none,")) {
				result[0] |= 1;
				return;
			}
			if (!Q_stricmp(token, "NOT"))
				strcpy(token, "MINUS");
		}
		int is_op = !Q_stricmp(token, "AND") || !Q_stricmp(token, "MINUS");
		if (!end && !is_op) {
			size_t n = strlen(token);
			if (n && token[n - 1] == ',') {
				end = 1;
				token[n - 1] = 0;
			}
			if (current[0])
				SDL_strlcat(current, " ", sizeof current);
			SDL_strlcat(current, token, sizeof current);
		}
		if (!is_op && !end)
			continue;
		if (!current[0]) {
			if (end)
				parse_error("BG_ParseConditionBits: unexpected end of condition");
			if (!Q_stricmp(token, "MINUS")) {
				minus = 1;
				continue;
			}
			parse_error("BG_ParseConditionBits: unexpected '%s'", token);
		}
		if (!Q_stricmp(current, "all"))
			bits[0] = bits[1] = 0xffffffff;
		else {
			int d = index_for_string(current, defines.strings[cond], 1);
			if (d < 0) {
				int i = index_for_string(current, strings, 0);
				bits[i >> 5] |= 1u << (i & 31);
			} else
				bits[0] = defines.bits[cond][d][0], bits[1] = defines.bits[cond][d][1];
		}
		if (minus)
			result[0] &= ~bits[0], result[1] &= ~bits[1];
		else
			result[0] |= bits[0], result[1] |= bits[1];
		current[0] = 0;
		if (!Q_stricmp(token, "MINUS"))
			minus = 1;
		if (end)
			return;
	}
}

// BG_ParseConditions 0x20001b20: to the line's end; "default" is none
static int parse_conditions(const char **p, anim_item_t *item)
{
	uint32_t value[2] = {0, 0};
	for (;;) {
		const char *t = parse_ext(p, 0);
		if (!t[0]) {
			if (!item->num_conditions)
				parse_error("BG_ParseConditions: no conditions found");
			return 1;
		}
		if (!Q_stricmp(t, "default"))
			return 1;
		int c = index_for_string(t, conditions_str, 0);
		if (conditions[c].type == CONDTYPE_BITFLAGS)
			parse_condition_bits(p, conditions[c].values, c, value);
		else if (!conditions[c].values)
			value[0] = 1;
		else {
			char v[1024];
			SDL_strlcpy(v, parse_ext(p, 0), sizeof v);
			if (!v[0])
				parse_error("BG_ParseConditions: expected condition value, found end of line");
			strip_comma(v);
			value[0] = (uint32_t)index_for_string(v, conditions[c].values, 0);
		}
		anim_cond_t *cond = &item->conditions[item->num_conditions++];
		cond->index = c;
		cond->value[0] = value[0], cond->value[1] = value[1];
	}
}

// BG_ParseCommands 0x20001ce0: "<part> <anim> [duration n] [turretanim] [blendtime n]" once or twice
// (legs then torso) a line, then optional "sound <alias>"; up to the closing brace
static void parse_commands(const char **p, anim_item_t *item)
{
	anim_cmd_t *cmd = NULL;
	for (;;) {
		int part = 0;
	next_part:;
		const char *t = parse_ext(p, part < 1);
		if (!t[0])
			return;
		if (!Q_stricmp(t, "}")) {
			unget_token();
			return;
		}
		if (part == 0) {
			if (item->num_commands >= MAX_ANIM_COMMANDS)
				parse_error("BG_ParseCommands: exceeded maximum number of animations (%i)", MAX_ANIM_COMMANDS);
			cmd = &item->commands[item->num_commands++];
			cmd->body_part[0] = cmd->body_part[1] = 0;
		}
		cmd->body_part[part] = (int16_t)index_for_string(t, bodyparts_str, 1);
		if (cmd->body_part[part] > 0) {
			t = parse_ext(p, 0);
			if (!t[0])
				parse_error("BG_ParseCommands: expected animation");
			cmd->anim_index[part] = (int16_t)animation_index(t);
			animation_t *anim = &bgs.animations[cmd->anim_index[part]];
			cmd->anim_duration[part] = (int16_t)anim->duration;
			if (!collect) {
				if (parse_movetype && cmd->body_part[part] != ANIM_BP_TORSO) {
					anim->movetype |= 1 << parse_movetype;
					if ((parse_movetype == ANIM_MT_CLIMBUP || parse_movetype == ANIM_MT_CLIMBDOWN) && anim->move_speed)
						anim->flags |= ANIMFL_CLIMB;
					for (int i = 0; i < item->num_conditions; i++) {
						if (item->conditions[i].index != ANIM_COND_STRAFING)
							continue;
						if (item->conditions[i].value[0] == 1)
							anim->flags |= ANIMFL_STRAFE_LEFT;
						else if (item->conditions[i].value[0] == 2)
							anim->flags |= ANIMFL_STRAFE_RIGHT;
						break;
					}
				}
				if (parse_event == ANIM_ET_FIREWEAPON) {
					anim->flags |= ANIMFL_FIRE;
					anim->blend_time = 30;
				} else if (parse_event == ANIM_ET_DEATH) {
					anim->move_speed = 0;
					anim->flags |= ANIMFL_DEATH;
				}
			}
			for (;;) {
				t = parse_ext(p, 0);
				if (!t[0]) {
					unget_token();
					break;
				}
				if (!Q_stricmp(t, "duration")) {
					t = parse_ext(p, 0);
					if (!t[0])
						parse_error("BG_ParseCommands: expected duration value");
					cmd->anim_duration[part] = (int16_t)atoi(t);
				} else if (!Q_stricmp(t, "turretanim")) {
					if (!collect)
						anim->flags |= ANIMFL_TURRET;
					if (cmd->body_part[part] != ANIM_BP_BOTH)
						parse_error("BG_ParseCommands: Turret animations can only be played on the 'both' body part");
				} else if (!Q_stricmp(t, "blendtime")) {
					t = parse_ext(p, 0);
					if (!t[0])
						parse_error("BG_ParseCommands: expected blendtime value");
					if (!collect)
						anim->blend_time = atoi(t);
				} else {
					unget_token();
					break;
				}
			}
			if (cmd->body_part[part] != ANIM_BP_BOTH && part++ == 0)
				goto next_part;
		} else
			unget_token();
		for (;;) { // the line's sounds
			t = parse_ext(p, 0);
			if (!t[0])
				break;
			if (Q_stricmp(t, "sound"))
				parse_error("BG_ParseCommands: unknown parameter '%s'", t);
			t = parse_ext(p, 0);
			if (!t[0])
				parse_error("BG_ParseCommands: expected sound");
			if (strstr(t, ".wav"))
				parse_error("BG_ParseCommands: wav files not supported, only sound scripts");
			cmd->sound = G_AnimSoundName(t);
		}
	}
}

static char *script_text; // loaded once (0x2006df10)

static anim_item_t *add_item(anim_script_t *script, const anim_item_t *temp)
{
	if (script->num_items >= MAX_ANIM_SCRIPT_ITEMS)
		parse_error("BG_AnimParseAnimScript: exceeded maximum items per script (%i)", MAX_ANIM_SCRIPT_ITEMS);
	if (bgs.num_items >= MAX_ANIM_ITEMS)
		parse_error("BG_AnimParseAnimScript: exceeded maximum global items (%i)", MAX_ANIM_ITEMS);
	anim_item_t *item = &bgs.items[bgs.num_items++];
	script->items[script->num_items++] = item;
	*item = *temp;
	return item;
}

// list: the first pass's (anim names to register in the tree), NULL for the real one
static void parse_anim_script(anim_name_t *list, int *count)
{
	if (!script_text) {
		char *buf;
		int len = FS_ReadFile("mp/playeranim.script", (void **)&buf);
		if (len < 1 || len > 99998)
			G_Error("\x15" "Couldn't load player animation script %s\n", "mp/playeranim.script");
		script_text = malloc((size_t)len + 1);
		memcpy(script_text, buf, (size_t)len);
		script_text[len] = 0;
		FS_FreeFile(buf);
	}
	collect = list, collect_count = count;
	if (!weapon_strings_done)
		init_weapon_strings();
	memset(&defines, 0, sizeof defines);
	int mode = 0, indent = 0, indexes[3] = {-1, -1, -1};
	anim_script_t *script = NULL;
	anim_item_t *item = NULL, temp;
	const char *p = script_text;
	parse_line = 0, tok_unget = 0;
	for (;;) {
		const char *t = parse_ext(&p, 1);
		if (!t[0]) {
			if (indent)
				parse_error("BG_AnimParseAnimScript: unexpected end of file: %s", script_name ? script_name : "");
			script_name = NULL;
			return;
		}
		int m = index_for_string(t, parse_modes_str, 1);
		if (m >= 0) {
			if (indent)
				parse_error("BG_AnimParseAnimScript: unexpected '%s'", t);
			parse_movetype = 0, parse_event = -1;
			mode = m;
			continue;
		}
		char token[1024];
		SDL_strlcpy(token, t, sizeof token);
		switch (mode) {
		case PARSEMODE_DEFINES:
			if (Q_stricmp(token, "set"))
				continue;
			t = parse_ext(&p, 0);
			if (!t[0])
				parse_error("BG_AnimParseAnimScript: expected condition type string");
			{
				int c = index_for_string(t, conditions_str, 0);
				if (conditions[c].type != CONDTYPE_BITFLAGS)
					parse_error("BG_AnimParseAnimScript: can not make a define of type '%s'", t);
				t = parse_ext(&p, 0);
				if (!t[0])
					parse_error("BG_AnimParseAnimScript: expected condition define string");
				int n = defines.count[c];
				size_t len = strlen(t) + 1;
				if (defines.buf_used + (int)len >= (int)sizeof defines.buf)
					parse_error("BG_CopyStringIntoBuffer: out of buffer space");
				memcpy(defines.buf + defines.buf_used, t, len);
				defines.strings[c][n] = (anim_string_t){defines.buf + defines.buf_used, string_hash(t)};
				defines.buf_used += (int)len;
				t = parse_ext(&p, 0);
				if (!t[0])
					parse_error("BG_AnimParseAnimScript: expected '=', found end of line");
				if (Q_stricmp(t, "="))
					parse_error("BG_AnimParseAnimScript: expected '=', found '%s'", t);
				parse_condition_bits(&p, conditions[c].values, c, defines.bits[c][n]);
				defines.count[c]++;
			}
			continue;
		case PARSEMODE_ANIMATIONS:
		case PARSEMODE_CANNED_ANIMATIONS:
			if (!Q_stricmp(token, "{")) {
				if (indent >= 3 || indexes[indent] < 0)
					parse_error("BG_AnimParseAnimScript: unexpected '%s'", token);
				indent++;
				continue;
			}
			if (!Q_stricmp(token, "}")) {
				if (--indent < 0)
					parse_error("BG_AnimParseAnimScript: unexpected '%s'", token);
				if (indent == 1)
					script = NULL;
				indexes[indent] = -1;
				continue;
			}
			if (indent == 0 && indexes[0] < 0) {
				if (Q_stricmp(token, "state"))
					parse_error("BG_AnimParseAnimScript: expected 'state'");
				t = parse_ext(&p, 0);
				if (!t[0])
					parse_error("BG_AnimParseAnimScript: expected state type");
				indexes[0] = index_for_string(t, states_str, 0);
				t = parse_ext(&p, 1);
				if (!t[0] || Q_stricmp(t, "{"))
					parse_error("BG_AnimParseAnimScript: expected '{'");
				indent = 1;
				continue;
			}
			if (indent == 1 && indexes[1] < 0) {
				indexes[1] = index_for_string(token, movetypes_str, 0);
				if (mode == PARSEMODE_ANIMATIONS) {
					script = &bgs.script_anims[indexes[0]][indexes[1]];
					parse_movetype = indexes[1];
				} else
					script = &bgs.script_canned_anims[indexes[0]][indexes[1]];
				memset(script, 0, sizeof *script);
				continue;
			}
			if (indent == 2 && indexes[2] < 0) {
				rewind_token(&p, token);
				memset(&temp, 0, sizeof temp);
				indexes[2] = parse_conditions(&p, &temp);
				item = add_item(script, &temp);
				continue;
			}
			if (indent == 3) {
				rewind_token(&p, token);
				parse_commands(&p, item);
				continue;
			}
			break;
		case PARSEMODE_STATECHANGES:
		case PARSEMODE_EVENTS:
			if (!Q_stricmp(token, "{")) {
				if (indent >= 3 || indexes[indent] < 0)
					parse_error("BG_AnimParseAnimScript: unexpected '%s'", token);
				indent++;
				continue;
			}
			if (!Q_stricmp(token, "}")) {
				if (--indent < 0)
					parse_error("BG_AnimParseAnimScript: unexpected '%s'", token);
				if (indent == 0)
					script = NULL;
				indexes[indent] = -1;
				continue;
			}
			if (indent == 0 && indexes[0] < 0) {
				if (mode == PARSEMODE_STATECHANGES) {
					if (Q_stricmp(token, "statechange"))
						parse_error("BG_AnimParseAnimScript: expected 'statechange', got '%s'", token);
					t = parse_ext(&p, 0);
					if (!t[0])
						parse_error("BG_AnimParseAnimScript: expected <state type>");
					int old_state = index_for_string(t, states_str, 0);
					t = parse_ext(&p, 0);
					if (!t[0])
						parse_error("BG_AnimParseAnimScript: expected <state type>");
					indexes[0] = index_for_string(t, states_str, 0);
					script = &bgs.script_state_change[old_state][indexes[0]];
					t = parse_ext(&p, 1);
					if (!t[0] || Q_stricmp(t, "{"))
						parse_error("BG_AnimParseAnimScript: expected '{'");
					indent = 1;
				} else {
					indexes[0] = index_for_string(token, events_str, 0);
					script = &bgs.script_events[indexes[0]];
					parse_event = indexes[0];
				}
				memset(script, 0, sizeof *script);
				continue;
			}
			if (indent == 1 && indexes[1] < 0) {
				rewind_token(&p, token);
				memset(&temp, 0, sizeof temp);
				indexes[1] = parse_conditions(&p, &temp);
				item = add_item(script, &temp);
				continue;
			}
			if (indent == 2) {
				rewind_token(&p, token);
				parse_commands(&p, item);
				continue;
			}
			break;
		default:
			continue;
		}
		parse_error("BG_AnimParseAnimScript: unexpected '%s'", token);
	}
}

// -- loading (GScr_LoadScripts' end, 0x2002f135..0x2002f16f)

// BG_FindAnims 0x20004e30: the nodes the code drives, by name in the "multiplayer" tree
static uint32_t ref_root, ref_torso, ref_legs, ref_turning;

// BG_FinalizePlayerAnims 0x20001500: the animations by tree node: a clip's length (at least
// 500 ms), its move speed (root motion over the length), looping; a group's name from the script
static void finalize_player_anims(const anim_name_t *list, int count)
{
	const scr_animtree_t *tree = bgs.tree;
	int tree_index = Scr_GetAnimsIndex(tree);
	bgs.num_animations = tree->num_nodes;
	animation_t *a = &bgs.animations[0];
	a->flags |= ANIMFL_GROUP | ANIMFL_UNUSED;
	SDL_strlcpy(a->name, "root", sizeof a->name);
	a->hash = 0;
	for (int i = 1; i < tree->num_nodes; i++) {
		a = &bgs.animations[i];
		const anim_name_t *e = NULL;
		for (int k = 0; k < count && !e; k++)
			if ((list[k].anim & 0xffff) == (uint32_t)i)
				e = &list[k];
		if (!e) {
			a->flags |= ANIMFL_UNUSED;
			SDL_strlcpy(a->name, "unused", sizeof a->name);
			a->hash = 0;
			continue;
		}
		if (tree->entries[i].child_count) { // a group
			a->flags |= ANIMFL_GROUP;
			SDL_strlcpy(a->name, e->name, sizeof a->name);
			a->hash = e->hash;
			if (!a->blend_time)
				a->blend_time = -1;
			a->move_speed = a->duration = 0;
			continue;
		}
		SDL_strlcpy(a->name, SL_ConvertToString(tree->entries[i].name), sizeof a->name);
		a->hash = string_hash(a->name);
		if (!a->blend_time)
			a->blend_time = -1;
		a->duration = XAnim_TreeLengthMs(tree, i);
		a->move_speed = 0;
		if (a->duration) {
			float rot[2], trans[3];
			XAnim_GetRelDelta(tree->entries[i].anim, rot, trans, 0, 1);
			int dist = (int)sqrt((double)trans[2] * trans[2] + (double)trans[1] * trans[1] + (double)trans[0] * trans[0]);
			if (dist)
				a->move_speed = dist * 1000 / a->duration;
		}
		if (a->duration < 500)
			a->duration = 500;
		if (XAnim_TreeIsLooped(tree, i))
			a->flags |= ANIMFL_LOOPED;
	}
	(void)tree_index;
	parse_anim_script(NULL, NULL);
	// BG_SetupAnimNoteTypes 0x20001460: the reload event's anims report their notetracks
	for (int i = 0; i < bgs.num_animations; i++)
		bgs.animations[i].note_type = 0;
	const anim_script_t *s = &bgs.script_events[ANIM_ET_RELOAD];
	for (int k = 0; k < s->num_items; k++)
		for (int c = 0; c < s->items[k]->num_commands; c++) {
			const anim_cmd_t *cmd = &s->items[k]->commands[c];
			if (cmd->body_part[0])
				bgs.animations[cmd->anim_index[0]].note_type = 1;
			if (cmd->body_part[1])
				bgs.animations[cmd->anim_index[1]].note_type = 1;
		}
}

static anim_name_t load_list[512];
static int load_count;

// GScr_LoadScripts' tail: after Scr_EndLoadScripts
void BG_LoadAnimTrees(void)
{
	Scr_FindAnim("multiplayer", "root", &ref_root);
	Scr_FindAnim("multiplayer", "torso", &ref_torso);
	Scr_FindAnim("multiplayer", "legs", &ref_legs);
	Scr_FindAnim("multiplayer", "turning", &ref_turning);
	load_count = 0;
	parse_anim_script(load_list, &load_count);
	Scr_PrecacheAnimTrees();
	// BG_FindAnimTrees 0x20004ec0
	bgs.tree = Scr_FindAnimTree("multiplayer");
	if (!bgs.tree)
		G_Error("\x15" "Could not find animation tree '%s'", "multiplayer");
	bgs.torso_anim = ref_torso, bgs.legs_anim = ref_legs, bgs.turning_anim = ref_turning;
	finalize_player_anims(load_list, load_count);
	// BG_CreateClientAnimTrees 0x20004f20
	for (int i = 0; i < MAX_CLIENTS; i++)
		bg_clientinfo[i].tree = XAnim_CreateTree(bgs.tree);
}

// the clients' trees (hunk memory in the DLL, gone with it): freed at shutdown, while the anim trees
// they point into still exist
void BG_FreeClientTrees(void)
{
	for (int i = 0; i < MAX_CLIENTS; i++)
		XAnim_FreeTree(bg_clientinfo[i].tree), bg_clientinfo[i].tree = NULL;
}

// G_InitGame's clear (0x20025ea4): the anim clock, the script data and every client's info
void BG_AnimClear(void)
{
	bgs_time.time = bgs_time.snapshot_time = bgs_time.frame_time = 0;
	memset(&bgs, 0, sizeof bgs);
	memset(bg_clientinfo, 0, sizeof bg_clientinfo);
}

bgs_time_t bgs_time;

void BG_AnimSetTime(int time, int frame_time)
{
	bgs_time.time = bgs_time.snapshot_time = time;
	bgs_time.frame_time = frame_time;
}

// -- conditions (BG_UpdateConditionValue 0x20003290, BG_GetConditionValue 0x20003300)

void BG_UpdateConditionValue(int client, int cond, int value, int check_conversion)
{
	uint32_t *c = bg_clientinfo[client].conditions[cond];
	if (check_conversion && conditions[cond].type == CONDTYPE_BITFLAGS) {
		c[0] = c[1] = 0;
		c[value >> 5] |= 1u << (value & 31);
	} else
		c[0] = (uint32_t)value;
}

static int get_condition_value(const clientinfo_t *ci, int cond, int check_conversion)
{
	if (check_conversion && conditions[cond].type == CONDTYPE_BITFLAGS) {
		for (int i = 0; i < 64; i++)
			if (ci->conditions[cond][i >> 5] & 1u << (i & 31))
				return i;
		return 0;
	}
	return (int)ci->conditions[cond][0];
}

// BG_EvaluateConditions 0x20002d30
static int evaluate_conditions(const clientinfo_t *ci, const anim_item_t *item)
{
	for (int i = 0; i < item->num_conditions; i++) {
		const anim_cond_t *c = &item->conditions[i];
		if (conditions[c->index].type == CONDTYPE_BITFLAGS) {
			if (!(c->value[0] & ci->conditions[c->index][0]) && !(c->value[1] & ci->conditions[c->index][1]))
				return 0;
		} else if (conditions[c->index].type == CONDTYPE_VALUE && ci->conditions[c->index][0] != c->value[0])
			return 0;
	}
	return 1;
}

// BG_FirstValidItem 0x20002d90
static anim_item_t *first_valid_item(int client, const anim_script_t *script)
{
	for (int i = 0; i < script->num_items; i++)
		if (evaluate_conditions(&bg_clientinfo[client], script->items[i]))
			return script->items[i];
	return NULL;
}

// BG_PlayAnim 0x20002de0: the legs (both: the legs, and the torso cleared) unless their timer runs
// (force overrides); a continued anim keeps going, its timer refreshed only for a looping one.
// The legs' change alone counts as played (a torso-only command never does)
static int play_anim(playerstate_t *ps, int anim, int part, int duration, int set_timer, int is_continue, int force)
{
	int played = 0;
	if (!duration)
		duration = bgs.animations[anim].duration + 50;
	if (part == ANIM_BP_LEGS || part == ANIM_BP_BOTH) {
		if (ps->legs_timer < 50 || force) {
			if (!is_continue || (ps->legs_anim & ~ANIM_TOGGLEBIT) != anim) {
				ps->legs_anim = (~ps->legs_anim & ANIM_TOGGLEBIT) | anim;
				played = 1;
				if (set_timer)
					ps->legs_timer = duration;
			} else if (set_timer && bgs.animations[anim].flags & ANIMFL_LOOPED)
				ps->legs_timer = duration;
		}
		if (part != ANIM_BP_BOTH)
			return played ? duration : -1;
		anim = 0;
	}
	if (ps->torso_timer < 50 || force) {
		if (!is_continue || (ps->torso_anim & ~ANIM_TOGGLEBIT) != anim) {
			ps->torso_anim = (~ps->torso_anim & ANIM_TOGGLEBIT) | anim;
			if (set_timer)
				ps->torso_timer = duration;
		} else if (set_timer && bgs.animations[anim].flags & ANIMFL_LOOPED)
			ps->torso_timer = duration;
	}
	return played ? duration : -1;
}

// BG_ExecuteCommand 0x20002ef0. Kept from the DLL: both parts take the first part's duration, and
// the second's result counts only by the first's body part
static int execute_command(playerstate_t *ps, const anim_cmd_t *cmd, int set_timer, int is_continue, int force)
{
	int duration = -1, played = 0;
	for (int k = 0; k < 2; k++) {
		if (!cmd->body_part[k])
			continue;
		duration = cmd->anim_duration[0] + 50;
		int r = play_anim(ps, cmd->anim_index[k], cmd->body_part[k], duration, set_timer, is_continue, force);
		if (cmd->body_part[0] == ANIM_BP_LEGS || cmd->body_part[0] == ANIM_BP_BOTH)
			played = r > -1;
	}
	if (cmd->sound)
		G_AnimScriptSound(ps->client_num, cmd->sound);
	return played ? duration : -1;
}

// BG_AnimScriptAnimation 0x20003020: the state's script for the movetype (else the calmer states'),
// the client's command of its first matching item
int BG_AnimScriptAnimation(playerstate_t *ps, int state, int movetype, int is_continue)
{
	if (ps->pm_type >= PM_DEAD)
		return -1;
	anim_item_t *item = NULL;
	for (; state >= 0 && !item; state--) {
		const anim_script_t *s = &bgs.script_anims[state][movetype];
		if (s->num_items)
			item = first_valid_item(ps->client_num, s);
	}
	if (!item || !item->num_commands)
		return -1;
	BG_UpdateConditionValue(ps->client_num, ANIM_COND_MOVETYPE, movetype, 1);
	return execute_command(ps, &item->commands[ps->client_num % item->num_commands], 0, is_continue, 0) != -1;
}

// BG_AnimScriptEvent 0x200031f0 (inlined into pmove): a random command (the DLL's rand) of the
// event's first matching item; the dead play only their death
int BG_AnimScriptEvent(playerstate_t *ps, int event, int is_continue, int force)
{
	if (event != ANIM_ET_DEATH && ps->pm_type >= PM_DEAD)
		return -1;
	const anim_script_t *s = &bgs.script_events[event];
	if (!s->num_items)
		return -1;
	anim_item_t *item = first_valid_item(ps->client_num, s);
	if (!item)
		return -1;
	if (!item->num_commands)
		return 0;
	return execute_command(ps, &item->commands[G_Rand() % item->num_commands], 1, is_continue, force);
}

// BG_AnimUpdatePlayerStateConditions 0x200033e0 (pmove's start)
void BG_AnimUpdatePlayerStateConditions(const playerstate_t *ps, int buttons)
{
	int c = ps->client_num;
	BG_UpdateConditionValue(c, ANIM_COND_WEAPONS, ps->weapon, 1);
	BG_UpdateConditionValue(c, ANIM_COND_WEAPONCLASS, bg_weapons[ps->weapon].weapon_class, 1);
	BG_UpdateConditionValue(c, ANIM_COND_WEAPON_POSITION, (ps->eflags & EF_AIMDOWNSIGHT) != 0, 1);
	BG_UpdateConditionValue(c, ANIM_COND_MOUNTED, (ps->eflags & EF_TURRET_STANCES) != 0, 1);
	BG_UpdateConditionValue(c, ANIM_COND_UNDERHAND, ps->viewangles[0] > 0, 1);
	BG_UpdateConditionValue(c, ANIM_COND_FIRING, (buttons & BUTTON_ATTACK) != 0, 1);
}

const pm_anim_t bg_pm_anim = {BG_AnimScriptAnimation, BG_AnimScriptEvent, BG_UpdateConditionValue,
			     BG_AnimUpdatePlayerStateConditions};

// BG_AnimPlayerConditions 0x20004340: the same from the entity (ClientEndFrame); the legs anim's
// movetypes become the movetype condition, its strafe flags the strafing one
static void anim_player_conditions(const entity_state_t *es, clientinfo_t *ci)
{
	int c = es->client_num;
	BG_UpdateConditionValue(c, ANIM_COND_WEAPONS, es->weapon, 1);
	BG_UpdateConditionValue(c, ANIM_COND_WEAPONCLASS, bg_weapons[es->weapon].weapon_class, 1);
	BG_UpdateConditionValue(c, ANIM_COND_WEAPON_POSITION, (es->eflags & EF_AIMDOWNSIGHT) != 0, 1);
	BG_UpdateConditionValue(c, ANIM_COND_MOUNTED, (es->eflags & EF_TURRET_STANCES) != 0, 1);
	BG_UpdateConditionValue(c, ANIM_COND_UNDERHAND, ci->view_angles[0] > 0, 1);
	BG_UpdateConditionValue(c, ANIM_COND_CROUCHING, (es->eflags & EF_CROUCHING) != 0, 1);
	BG_UpdateConditionValue(c, ANIM_COND_FIRING, (es->eflags & EF_FIRING) != 0, 1);
	const animation_t *legs = &bgs.animations[es->legs_anim & ~ANIM_TOGGLEBIT];
	if (legs->movetype)
		bg_clientinfo[c].conditions[ANIM_COND_MOVETYPE][0] = (uint32_t)legs->movetype;
	BG_UpdateConditionValue(c, ANIM_COND_STRAFING, legs->flags & ANIMFL_STRAFE_LEFT ? 1 : legs->flags & ANIMFL_STRAFE_RIGHT ? 2 : 0, 1);
}

// -- the server DObj's tree

static int is_crouching_anim(int anim) // 0x20003610
{
	anim &= ~ANIM_TOGGLEBIT;
	if (anim >= bgs.num_animations)
		G_Error("BG_IsCrouchingAnim: anim out of range");
	return (bgs.animations[anim].movetype & (1 << ANIM_MT_IDLECR | 1 << ANIM_MT_WALKCR | 1 << ANIM_MT_WALKCRBK)) != 0;
}

static int is_prone_anim(int anim) // 0x20003650
{
	anim &= ~ANIM_TOGGLEBIT;
	if (anim >= bgs.num_animations)
		G_Error("BG_IsProneAnim: anim out of range");
	return (bgs.animations[anim].movetype & (1 << ANIM_MT_IDLEPRONE | 1 << ANIM_MT_WALKPRONE | 1 << ANIM_MT_WALKPRONEBK)) != 0;
}

static float ms_to_s(int ms) { return (float)ms * 0.001f; } // fild, fmul 0.001f, fstp

// BG_SetNewAnimation 0x200036a0: the new anim fades in over its blend time (else one by the kinds
// of change), the old one out; a moving looping anim continues the old one's phase (or one from
// the time and client); a death anim shows its end unless the corpse keeps its pose; a torso anim
// lifts the torso node over the legs
static void set_new_animation(clientinfo_t *ci, lerp_frame_t *lf, int new_anim, int corpse)
{
	int old_number = lf->anim_number;
	const animation_t *old = lf->animation;
	int torso = lf != &ci->legs;
	lf->anim_number = new_anim;
	int index = new_anim & ~ANIM_TOGGLEBIT;
	if (index >= bgs.num_animations)
		G_Error("Player animation index out of range (%i): %i", bgs.num_animations, index);
	xanim_tree_t *tree = ci->tree;
	const animation_t *anim = NULL;
	if (!index) {
		lf->animation = NULL;
		lf->anim_time = 200;
	} else {
		anim = lf->animation = &bgs.animations[index];
		lf->anim_time = anim->blend_time;
	}
	if (!old && !torso)
		lf->anim_time = 0;
	else {
		int blend;
		if (!anim)
			blend = old && old->move_speed ? 250 : 170;
		else if (lf->anim_time > 0)
			goto set;
		else if (torso || (is_crouching_anim(old_number) == is_crouching_anim(index) &&
				   is_prone_anim(old_number) == is_prone_anim(index)))
			blend = anim->move_speed ? 120 : old && old->move_speed ? 250 : 170;
		else
			blend = !anim->move_speed && !(anim->movetype & (1 << ANIM_MT_TURNRIGHT | 1 << ANIM_MT_TURNLEFT)) ? 250 : 200;
		if (lf->anim_time < blend)
			lf->anim_time = blend;
	}
set:;
	float time = 0;
	if (anim && anim->move_speed && XAnim_TreeIsLooped(bgs.tree, index)) {
		int old_node = old_number & ~ANIM_TOGGLEBIT;
		if (!old || !old->move_speed || !XAnim_TreeIsLooped(bgs.tree, old_node))
			time = (float)((bgs_time.time / 100 + ci->client_num * 360) % 1000 * (double)0.001f);
		else
			time = XAnim_GetTime(tree, old_node);
	}
	float blend = ms_to_s(lf->anim_time);
	if (old)
		XAnim_ClearGoalWeight(tree, old_number & ~ANIM_TOGGLEBIT, blend);
	int torso_node = bgs.torso_anim & 0xffff, legs_node = bgs.legs_anim & 0xffff;
	if (!index) {
		if (torso) {
			XAnim_SetCompleteGoalWeight(tree, torso_node, 0, blend, 1, 0, 0);
			XAnim_SetCompleteGoalWeight(tree, legs_node, 1, blend, 1, 0, 0);
		}
	} else {
		if (torso) {
			ci->gun_hand_left = 0;
			ci->dobj_update = 1;
		}
		if (!(anim->flags & ANIMFL_DEATH)) {
			XAnim_SetCompleteGoalWeight(tree, index, 1, blend, 1, (uint16_t)anim->note_type, 1);
			if (anim->move_speed)
				XAnim_SetTime(tree, index, time);
		} else {
			if (XAnim_TreeIsLooped(bgs.tree, index))
				G_Error("death animation '%s' is looping", anim->name);
			if (!corpse) {
				XAnim_SetCompleteGoalWeightKnobAll(tree, index, ref_root & 0xffff, 1, 0, 1, 0, 0);
				XAnim_SetTime(tree, index, 1);
			} else
				XAnim_SetCompleteGoalWeight(tree, index, 1, blend, 1, 0, 0);
		}
		if (torso) {
			XAnim_SetCompleteGoalWeight(tree, torso_node, 1, blend, 1, (uint16_t)anim->note_type, 0);
			XAnim_SetCompleteGoalWeight(tree, legs_node, 0.01f, blend, 1, (uint16_t)anim->note_type, 0);
		}
	}
	if (g_debuganim.integer == 1)
		G_DPrintf("Anim-%s: %i, %s\n", torso ? "torso" : "legs ", index, bgs.animations[index].name);
}

// BG_RunLerpFrameRate 0x20003bb0: a moving anim's rate from the distance covered since the last
// snapshot (a climbing one: the height), 0.1 at least (a climbing one under 0.01: stopped), capped
static void run_lerp_frame_rate(clientinfo_t *ci, lerp_frame_t *lf, int new_anim, const entity_state_t *es)
{
	int climbing = lf->animation && lf->animation->flags & ANIMFL_CLIMB;
	if (new_anim != lf->anim_number || (!lf->animation && new_anim & ~ANIM_TOGGLEBIT))
		set_new_animation(ci, lf, new_anim, es->eflags >> 11 & 1);
	if (!(new_anim & ~ANIM_TOGGLEBIT))
		return;
	const animation_t *anim = lf->animation;
	int ms = anim->move_speed, now = bgs_time.snapshot_time;
	if (!ms || !lf->old_time) {
		lf->speed_scale = 1;
		lf->old_time = now;
		VectorCopy(es->pos.base, lf->old_pos);
	} else if (now != lf->old_time) {
		double d;
		if (climbing)
			d = fabs((double)lf->old_pos[2] - es->pos.base[2]);
		else {
			float v[3] = {es->pos.base[0] - lf->old_pos[0], es->pos.base[1] - lf->old_pos[1], es->pos.base[2] - lf->old_pos[2]};
			d = (float)sqrt(((double)v[2] * v[2] + (double)v[1] * v[1]) + (double)v[0] * v[0]); // Distance 0x200136e0
		}
		d /= (now - lf->old_time) * (double)0.001f;
		lf->speed_scale = (float)(d / ms);
		lf->old_time = now;
		VectorCopy(es->pos.base, lf->old_pos);
		float *r = &lf->speed_scale;
		if (*r >= 0.1f) {
			if (*r > 2) {
				if (!(anim->flags & ANIMFL_CLIMB)) {
					if (ms >= 151)
						*r = 2;
					else if (ms < 20) {
						if (*r > 3)
							*r = 3;
					} else {
						float cap = 3 - (float)(ms - 20) * 0.0076923077f;
						if (cap < *r)
							*r = cap;
					}
				} else if (*r > 4)
					*r = 4;
			}
		} else
			*r = *r >= 0.01f || !climbing ? 0.1f : 0;
		if (g_debuganim.integer == 2)
			G_DPrintf("MoveSpeed: %s, %i, %4.4f : %1.4f\n", anim->name, ms, d, (double)*r);
	}
	if (lf->anim_number)
		XAnim_SetAnimRate(ci->tree, lf->anim_number & ~ANIM_TOGGLEBIT, lf->speed_scale);
}

// BG_PlayerAnimation_VerifyAnim 0x20003e10: an anim faded out (replaced) starts over
static void verify_anim(lerp_frame_t *lf, const xanim_tree_t *tree)
{
	if (lf->anim_number && XAnim_GetWeight(tree, lf->anim_number & ~ANIM_TOGGLEBIT) == 0) {
		lf->anim_number = 0;
		lf->animation = NULL;
		lf->anim_time = 150;
	}
}

// -- the body's angles (BG_SwingAngles 0x20003e80, BG_PlayerAngles 0x200040a0)

static float short_angle(double a) { return (float)((int)(a * (double)(65536 / 360.0f)) & 65535) * (360.0f / 65536); }

static void swing_angles(float dest, float tolerance, float clamp, float speed, float *angle, int *swinging)
{
	if (!*swinging) {
		float d = AngleSubtract(*angle, dest);
		if (d <= tolerance && d >= -tolerance)
			return;
		*swinging = 1;
	}
	float d = AngleSubtract(dest, *angle);
	float scale = fabsf(d);
	scale = scale * 0.05f;
	if (scale < 0.5f)
		scale = 0.5f;
	float frametime = (float)bgs_time.frame_time, move;
	if (d >= 0) {
		move = (float)((double)frametime * scale * speed);
		if (move < d)
			*swinging = 1;
		else
			move = d, *swinging = 0;
	} else {
		move = (float)-((double)frametime * scale * speed);
		if (move > d)
			*swinging = 1;
		else
			move = d, *swinging = 0;
	}
	*angle = short_angle((double)move + *angle);
	d = AngleSubtract(dest, *angle);
	if (d > clamp)
		*angle = short_angle((double)dest - ((double)clamp - 1));
	else if (d < -clamp)
		*angle = short_angle((double)clamp - 1 + dest);
}

static void player_angles(clientinfo_t *ci, const entity_state_t *es)
{
	float movedir = ci->movement_dir, pitch = ci->view_angles[0];
	float head = short_angle(ci->view_angles[1]);
	int f = es->eflags;
	uint32_t mt = ci->conditions[ANIM_COND_MOVETYPE][0];
	if (f & EF_TURRET_STANCES || mt & (1 << ANIM_MT_CLIMBUP | 1 << ANIM_MT_CLIMBDOWN) ||
	    !(mt & (1 << ANIM_MT_IDLE | 1 << ANIM_MT_IDLECR))) {
		ci->legs.yawing = 1;
		ci->torso.yawing = ci->torso.pitching = 1;
	} else if (get_condition_value(ci, ANIM_COND_FIRING, 1))
		ci->torso.yawing = ci->torso.pitching = 1;
	float moving = head + movedir, torso_dest = head, legs_dest = moving, clamp = 90;
	int climbing = (mt & (1 << ANIM_MT_CLIMBUP | 1 << ANIM_MT_CLIMBDOWN)) != 0;
	if (f & EF_DEAD)
		legs_dest = head;
	else if (climbing)
		torso_dest = moving, clamp = 0;
	else if (f & EF_PRONE)
		;
	else if (f & EF_FIRING)
		clamp = 45;
	else if (!(f & EF_AIMDOWNSIGHT))
		torso_dest = (float)((double)movedir * 0.3f + head);
	float speed = bg_swingSpeed.value;
	swing_angles(torso_dest, 0, clamp, speed, &ci->torso.yaw, &ci->torso.yawing);
	if (f & EF_DEAD)
		swing_angles(legs_dest, 0, 150, speed, &ci->legs.yaw, &ci->legs.yawing);
	else if (f & EF_PRONE) {
		ci->legs.yawing = 0;
		ci->legs.yaw = moving;
	} else if (bgs.animations[es->legs_anim & ~ANIM_TOGGLEBIT].flags & (ANIMFL_STRAFE_LEFT | ANIMFL_STRAFE_RIGHT)) {
		ci->legs.yawing = 0;
		swing_angles(head, 0, 150, speed, &ci->legs.yaw, &ci->legs.yawing);
	} else
		swing_angles(moving, ci->legs.yawing ? 0 : 40, 150, speed, &ci->legs.yaw, &ci->legs.yawing);
	if (f & EF_TURRET_STANCES)
		ci->torso.yaw = ci->legs.yaw = head;
	else if (climbing)
		ci->torso.yaw = ci->legs.yaw = moving;
	float dest = 0;
	if (!(f & (EF_DEAD | EF_TURRET_STANCES)) && !climbing)
		dest = (float)((pitch > 180 ? (double)pitch - 360 : pitch) * 0.6f);
	swing_angles(dest, 0, 45, 0.15f, &ci->torso.pitch, &ci->torso.pitching);
}

// BG_PlayerAnimation 0x20004c80 (ClientEndFrame)
void BG_PlayerAnimation(clientinfo_t *ci, const entity_state_t *es)
{
	player_angles(ci, es);
	anim_player_conditions(es, ci);
	verify_anim(&ci->legs, ci->tree);
	verify_anim(&ci->torso, ci->tree);
	run_lerp_frame_rate(ci, &ci->legs, es->legs_anim, es);
	run_lerp_frame_rate(ci, &ci->torso, es->torso_anim, es);
}

// BG_UpdatePlayerDObj 0x20004cf0: the body and its attachments (no weapon), rebuilt when the
// weapon or a torso anim changed
void BG_UpdatePlayerDObj(const entity_state_t *es, clientinfo_t *ci)
{
	int exists = SV_DObjExists(es->number);
	int weapon = es->eflags & EF_TURRET_STANCES ? 0 : es->weapon;
	if (!ci->info_valid || !ci->model[0]) {
		SV_DObjFree(es->number);
		return;
	}
	if (exists) {
		if (ci->dobj_weapon == weapon && !ci->dobj_update)
			return;
		SV_DObjFree(es->number);
	}
	sv_dobj_model_t models[1 + MAX_ATTACHED];
	int n = 0;
	models[n++] = (sv_dobj_model_t){SV_XModelGet(ci->model), NULL, 0};
	for (int i = 0; i < MAX_ATTACHED; i++)
		if (ci->attach_models[i][0])
			models[n++] = (sv_dobj_model_t){SV_XModelGet(ci->attach_models[i]), ci->attach_tags[i], 0};
	SV_DObjCreate(models, n, ci->tree, es->number, 0);
	ci->dobj_weapon = weapon;
	ci->dobj_update = 0;
}

// -- the bone controllers (BG_Player_DoControllers 0x200046b0, called by the server DObj's pose).
// Its rot/trans array checked against the DLL's with tests/probe_link.gdb.

static void set_controller(int entnum, const uint32_t *part_bits, const char *bone, const float angles[3], const float trans[3], int local)
{
	int b = SV_DObjGetBoneIndex(entnum, bone);
	if (b < 0 || !SV_DObjSetRotTransIndex(entnum, part_bits, b, !local))
		return;
	G_DObjSetRotTrans(entnum, b, angles, trans);
}

void BG_Player_DoControllers(const clientinfo_t *ci, int entnum, const entity_state_t *es, const uint32_t *part_bits)
{
	int f = es->eflags;
	if (f & EF_TURRET_STANCES)
		return;
	static const float zero[3];
	int prone = f & EF_PRONE, crouch = f & EF_CROUCHING;
	float legs_yaw = ci->legs.yaw, torso_yaw = ci->torso.yaw, tp = 0;
	if (!(ci->conditions[ANIM_COND_MOVETYPE][0] & (1 << ANIM_MT_CLIMBUP | 1 << ANIM_MT_CLIMBDOWN))) {
		tp = ci->torso.pitch;
		if (prone) {
			tp = G_AngleNormalize180(tp);
			tp = tp * (tp > 0 ? 0.5f : 0.25f);
		}
	}
	float head[3] = {AngleSubtract(ci->view_angles[0], tp), AngleSubtract(ci->view_angles[1], torso_yaw), 0};
	float torso[3] = {AngleSubtract(tp, 0), AngleSubtract(torso_yaw, legs_yaw), 0};
	float trans[3] = {0, 0, es->torso_height};
	float lean = (2 - fabsf(ci->leanf)) * ci->leanf;
	if (lean != 0) {
		float r = (float)((double)lean * 50 * 0.925f);
		torso[2] = crouch ? r * (lean > 0 ? 1.5f : 1.8f) : r;
		trans[1] = prone ? lean * -2.5f : crouch ? lean * -1.5f : -lean;
		head[2] = r;
		if (crouch)
			head[2] = r * (lean > 0 ? 1.5f : 1.8f);
		else if (prone)
			head[2] = r * 0.5f;
	}
	float legs[3] = {0, 0, 0};
	if (!(f & EF_DEAD))
		legs[1] = AngleSubtract(legs_yaw, ci->view_angles[1]);
	if (!prone)
		legs[2] = (float)((double)lean * 50 * 0.075f);
	else
		legs[0] = es->torso_pitch;
	set_controller(entnum, part_bits, "tag_origin", legs, trans, 1);
	float a[3];
	if (prone) {
		a[0] = 0, a[1] = torso[2] * -1.2f, a[2] = torso[2] * 0.3f;
		if (es->torso_pitch != 0 || es->waist_pitch != 0)
			a[0] = AngleSubtract(es->torso_pitch, es->waist_pitch);
		set_controller(entnum, part_bits, "back_low", a, zero, 0);
		a[0] = 0, a[1] = torso[1] * 0.1f - torso[2] * 0.2f, a[2] = torso[2] * 0.2f;
		set_controller(entnum, part_bits, "back_mid", a, zero, 0);
		a[0] = torso[0], a[1] = torso[1] * 0.8f + torso[2], a[2] = torso[2] * -0.2f;
		set_controller(entnum, part_bits, "back_up", a, zero, 0);
	} else {
		a[0] = torso[0] * 0.2f, a[1] = torso[1] * 0.4f, a[2] = torso[2] * 0.5f;
		if (es->torso_pitch != 0 || es->waist_pitch != 0)
			a[0] += AngleSubtract(es->torso_pitch, es->waist_pitch);
		set_controller(entnum, part_bits, "back_low", a, zero, 0);
		a[0] = torso[0] * 0.3f, a[1] = torso[1] * 0.4f, a[2] = torso[2] * 0.5f;
		set_controller(entnum, part_bits, "back_mid", a, zero, 0);
		a[0] = torso[0] * 0.5f, a[1] = torso[1] * 0.2f, a[2] = torso[2] * -0.6f;
		set_controller(entnum, part_bits, "back_up", a, zero, 0);
	}
	a[0] = head[0] * 0.3f, a[1] = head[1] * 0.3f, a[2] = 0;
	set_controller(entnum, part_bits, "neck", a, zero, 0);
	a[0] = head[0] * 0.7f, a[1] = head[1] * 0.7f, a[2] = head[2] * -0.3f;
	set_controller(entnum, part_bits, "head", a, zero, 0);
	a[0] = es->waist_pitch != 0 || es->torso_pitch != 0 ? AngleSubtract(es->waist_pitch, es->torso_pitch) : 0, a[1] = a[2] = 0;
	set_controller(entnum, part_bits, "pelvis", a, zero, 0); // every frame, zero without the pitches
}
