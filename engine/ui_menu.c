// libcod1 engine: menu files. A small preprocessor (#include "file", #define NAME tokens...,
// #undef, #ifdef/#ifndef/#else/#endif; a defined name expands to its tokens), then Q3's menu
// language: { assetGlobalDef {...} menuDef { ... itemDef { ... } } } and the lists' loadMenu
// { "file" }. The keywords the HUD and the menus need are read; any other keyword skips its
// arguments up to the next keyword of the block (or a {} block: event scripts).
#include "ui_menu.h"
#include "common.h"
#include "con.h"
#include "keys.h"
#include "localize.h"
#include "renderer.h"
#include "snd.h"
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_MENUS 128
#define MAX_DEFINES 512
#define MAX_DEPTH 16

static menu_t *menus[MAX_MENUS];
static int num_menus;
static struct {
	char name[48];
	char *text;
} defines[MAX_DEFINES];
static int num_defines;
static struct {
	char name[24];
	int size;
} fonts[8];
static int num_fonts;
static char cursor_material[64] = "ui/assets/3_cursor3", gradient_material[64] = "ui/assets/gradientbar2.tga";
static char item_focus_sound[64]; // assetGlobalDef itemFocusSound
static int loading_ui; // menus parsed now belong to the UI

// ---- tokens

static struct {
	char *buf;	 // owned (files and expansions)
	const char *p;
	int line_start; // at the start of a line (directives)
} src[MAX_DEPTH];
static int depth = -1;
static char tok[256];
static int quoted;

static int push_text(char *text)
{
	if (depth + 1 == MAX_DEPTH) {
		free(text);
		return 0;
	}
	depth++;
	src[depth].buf = text;
	src[depth].p = text;
	src[depth].line_start = 1;
	return 1;
}

// fixes from the 1.2-1.5 patch paks (pak8: their menu files), made to the stock 1.1 files as they
// load: each old text (exact bytes, CRLF) becomes the new one wherever it is; a file that differs
// (a mod's) is left alone
static const struct {
	const char *file, *old, *new;
} menu_patches[] = {
	{"ui_mp/hud.menu", "\t\titemDef // Friendlies pointers\r\n\t\t{\r\n\t\t\tname \"compassfrieldlies\"\r\n\t\t\tvisible MENU_TRUE\r\n\t\t\trect 0 0 COMPASS_SIZE COMPASS_SIZE\r\n\t\t\tforecolor 1.0 1.0 1.0 1.0\r\n\t\t\townerdraw CG_PLAYER_COMPASS_FRIENDS\r\n\t\t}\r\n    \titemDef // Objective pointers\r\n    \t{\r\n\t\t\tname \"compasspointers\"\r\n\t\t\tdecoration\r\n\t\t\tvisible MENU_TRUE\r\n\t\t\trect 0 0 COMPASS_SIZE COMPASS_SIZE\r\n\t\t\tforecolor 1.0 1.0 1.0 1.0\r\n\t\t\townerdraw CG_PLAYER_COMPASS_POINTERS\r\n    \t}\r\n",
	 "    \titemDef // Objective pointers\r\n    \t{\r\n\t\t\tname \"compasspointers\"\r\n\t\t\tdecoration\r\n\t\t\tvisible MENU_TRUE\r\n\t\t\trect 0 0 COMPASS_SIZE COMPASS_SIZE\r\n\t\t\tforecolor 1.0 1.0 1.0 1.0\r\n\t\t\townerdraw CG_PLAYER_COMPASS_POINTERS\r\n    \t}\r\n\t\titemDef // Friendlies pointers\r\n\t\t{\r\n\t\t\tname \"compassfrieldlies\"\r\n\t\t\tvisible MENU_TRUE\r\n\t\t\trect 0 0 COMPASS_SIZE COMPASS_SIZE\r\n\t\t\tforecolor 1.0 1.0 1.0 1.0\r\n\t\t\townerdraw CG_PLAYER_COMPASS_FRIENDS\r\n\t\t}\r\n"}, // 1.2 pak8: friendlies drawn over the objectives
	{"ui_mp/password.menu", " ; open joinserver }",
	 " }"}, // 1.2: closing the popup no longer reopens joinserver (its onOpen refreshed the list)
	{"ui_mp/password.menu", " ;\r\n\t\t\topen\tjoinserver",
	 ""}, // 1.2: closing the popup no longer reopens joinserver (its onOpen refreshed the list)
	{"ui_mp/serverinfo.menu", " ; open joinserver }",
	 " }"}, // 1.2: closing the popup no longer reopens joinserver (its onOpen refreshed the list)
	{"ui_mp/serverinfo.menu", " ;\r\n\t\t\topen\tjoinserver",
	 ""}, // 1.2: closing the popup no longer reopens joinserver (its onOpen refreshed the list)
	{"ui_mp/serverinfo.menu", " ; \r\n\t\topen joinserver }",
	 " }"}, // 1.2: closing the popup no longer reopens joinserver (its onOpen refreshed the list)
	{"ui_mp/createfavorite.menu", " ; open joinserver }",
	 " }"}, // 1.2: closing the popup no longer reopens joinserver (its onOpen refreshed the list)
	{"ui_mp/createfavorite.menu", " ;\r\n\t\t\t\topen\t\tjoinserver",
	 ""}, // 1.2: closing the popup no longer reopens joinserver (its onOpen refreshed the list)
	{"ui_mp/options_multi.menu", "\titemDef\r\n\t{\r\n\t\tname misc\t\t\r\n\t\ttype ITEM_TYPE_YESNO\r\n\t\ttext \"@MENU_DRAW_HUD\"",
	 "\titemDef\r\n\t{\r\n\t\tname misc\t\t\r\n\t\ttype ITEM_TYPE_YESNO\r\n\t\ttext \"Allow Downloading\"\r\n\t\tcvar \"cl_allowdownload\"\r\n//\t\tcvarFloatList { \"yes\" 1 \"no\" 0   }\r\n\t\trect\t\t5 185 OPTIONS_CONTROL_SIZE\r\n\t\ttextalign\tITEM_ALIGN_RIGHT\r\n\t\ttextalignx\tOPTIONS_CONTROL_XALIGN \r\n\t\ttextaligny\tOPTIONS_CONTROL_YALIGN\r\n\t\ttextscale\tOPTIONS_CONTROL_TXTSCALE\r\n\t\tstyle\t\tWINDOW_STYLE_FILLED\r\n\t\tbackcolor\tOPTIONS_CONTROL_BACKCOLOR\r\n\t\tforecolor\tOPTIONS_CONTROL_FORECOLOR\r\n\t\tvisible\t\t1 \r\n\t\taction { play \"mouse_click\"; }\r\n\t\tmouseEnter \r\n\t\t{\r\n\t\t\tplay \"mouse_over\";\r\n\t\t}\r\n    \t}\r\n\titemDef\r\n\t{\r\n\t\tname misc\t\t\r\n\t\ttype ITEM_TYPE_YESNO\r\n\t\ttext \"@MENU_DRAW_HUD\""}, // 1.2: the Allow Downloading option

};

static char *read_menu(const char *path)
{
	void *f;
	if (FS_ReadFile(path, &f) < 0)
		return NULL;
	char *text = CopyString(f);
	FS_FreeFile(f);
	for (size_t i = 0; i < sizeof menu_patches / sizeof *menu_patches; i++) {
		if (Q_stricmp(path, menu_patches[i].file))
			continue;
		size_t ol = strlen(menu_patches[i].old), nl = strlen(menu_patches[i].new);
		for (char *at, *from = text; (at = strstr(from, menu_patches[i].old));) {
			size_t pre = at - text, len = strlen(text);
			char *t = Z_Malloc(len - ol + nl + 1);
			memcpy(t, text, pre);
			memcpy(t + pre, menu_patches[i].new, nl);
			memcpy(t + pre + nl, at + ol, len - pre - ol + 1);
			free(text);
			text = t;
			from = text + pre + nl;
		}
	}
	return text;
}

static int push_file(const char *path)
{
	char *text = read_menu(path);
	return text ? push_text(text) : 0;
}

// the rest of the line (a directive's argument), comments cut
static void rest_of_line(char *out, size_t size)
{
	const char *p = src[depth].p;
	size_t n = 0;
	while (*p && *p != '\n' && !(p[0] == '/' && p[1] == '/')) {
		if (n + 1 < size)
			out[n++] = *p;
		p++;
	}
	while (*p && *p != '\n')
		p++;
	while (n && isspace((unsigned char)out[n - 1]))
		n--;
	out[n] = 0;
	src[depth].p = p;
}

static const char *raw_token(void);

static int find_define(const char *name)
{
	for (int i = 0; i < num_defines; i++)
		if (!strcmp(defines[i].name, name))
			return i;
	return -1;
}

static void directive(void)
{
	char line[512], name[48];
	rest_of_line(line, sizeof line);
	const char *p = line;
	while (*p && !isspace((unsigned char)*p))
		p++;
	size_t n = p - line;
	while (isspace((unsigned char)*p))
		p++;
	if (n == 8 && !strncmp(line, "#include", 8)) {
		char path[128];
		SDL_strlcpy(path, *p == '"' ? p + 1 : p, sizeof path);
		char *q = strchr(path, '"');
		if (q)
			*q = 0;
		if (!push_file(path))
			Com_Printf("Menu: no %s\n", path);
	} else if (n == 7 && !strncmp(line, "#define", 7)) {
		size_t k = 0;
		while (*p && !isspace((unsigned char)*p) && k + 1 < sizeof name)
			name[k++] = *p++;
		name[k] = 0;
		while (isspace((unsigned char)*p))
			p++;
		int i = find_define(name);
		if (i < 0 && num_defines < MAX_DEFINES)
			i = num_defines++, SDL_strlcpy(defines[i].name, name, sizeof defines[i].name);
		if (i >= 0)
			free(defines[i].text), defines[i].text = CopyString(p);
	} else if (n == 6 && !strncmp(line, "#undef", 6)) {
		int i = find_define(p);
		if (i >= 0)
			defines[i].name[0] = 0;
	} else if ((n == 6 && !strncmp(line, "#ifdef", 6)) || (n == 7 && !strncmp(line, "#ifndef", 7))) {
		int skip = (find_define(p) >= 0) == (n == 7);
		// skip to the matching #else / #endif (nested blocks counted)
		for (int level = 0; skip;) {
			const char *q = src[depth].p;
			while (*q && *q != '\n')
				q++;
			if (!*q)
				return;
			src[depth].p = q + 1;
			while (*src[depth].p == ' ' || *src[depth].p == '\t')
				src[depth].p++;
			if (!strncmp(src[depth].p, "#if", 3))
				level++;
			else if (!strncmp(src[depth].p, "#endif", 6) && level-- == 0)
				skip = 0;
			else if (!strncmp(src[depth].p, "#else", 5) && level == 0)
				skip = 0;
			if (!skip)
				rest_of_line(line, sizeof line);
		}
	} else if (n == 5 && !strncmp(line, "#else", 5)) { // the taken branch ends: skip to #endif
		for (int level = 0;;) {
			const char *q = src[depth].p;
			while (*q && *q != '\n')
				q++;
			if (!*q)
				return;
			src[depth].p = q + 1;
			while (*src[depth].p == ' ' || *src[depth].p == '\t')
				src[depth].p++;
			if (!strncmp(src[depth].p, "#if", 3))
				level++;
			else if (!strncmp(src[depth].p, "#endif", 6) && level-- == 0) {
				rest_of_line(line, sizeof line);
				return;
			}
		}
	} // #endif and anything else: nothing
}

static const char *raw_token(void)
{
	tok[0] = 0;
	quoted = 0;
	while (depth >= 0) {
		const char *p = src[depth].p;
		for (;;) {
			while (*p && isspace((unsigned char)*p)) {
				if (*p == '\n')
					src[depth].line_start = 1;
				p++;
			}
			if (p[0] == '/' && p[1] == '/') {
				while (*p && *p != '\n')
					p++;
			} else if (p[0] == '/' && p[1] == '*') {
				const char *e = strstr(p + 2, "*/");
				p = e ? e + 2 : p + strlen(p);
			} else
				break;
		}
		src[depth].p = p;
		if (!*p) {
			free(src[depth].buf);
			depth--;
			continue;
		}
		if (*p == '#' && src[depth].line_start) {
			directive();
			continue;
		}
		src[depth].line_start = 0;
		size_t n = 0;
		if (*p == '"') {
			quoted = 1;
			for (p++; *p && *p != '"'; p++)
				if (n + 1 < sizeof tok)
					tok[n++] = *p;
			if (*p)
				p++;
		} else if (*p == '{' || *p == '}' || *p == ';') {
			tok[n++] = *p++;
		} else
			while (*p && !isspace((unsigned char)*p) && *p != '{' && *p != '}' && *p != '"' && *p != ';')
				if (n + 1 < sizeof tok)
					tok[n++] = *p++;
				else
					p++;
		tok[n] = 0;
		src[depth].p = p;
		return tok;
	}
	return NULL;
}

// a token with the defines expanded
static const char *token(void)
{
	for (;;) {
		const char *t = raw_token();
		if (!t)
			return NULL;
		int i = quoted ? -1 : find_define(t);
		if (i < 0 || !defines[i].name[0])
			return t;
		push_text(CopyString(defines[i].text));
	}
}

static char pending[256];
static int has_pending;

static const char *next(void)
{
	if (has_pending) {
		has_pending = 0;
		memcpy(tok, pending, sizeof tok);
		return tok;
	}
	return token();
}

static void unget(const char *t)
{
	SDL_strlcpy(pending, t, sizeof pending);
	has_pending = 1;
}

static float number(void)
{
	const char *t = next();
	return t ? (float)atof(t) : 0;
}

static void string(char *out, size_t size)
{
	const char *t = next();
	SDL_strlcpy(out, t ? t : "", size);
}

static void numbers(float *v, int n)
{
	for (int i = 0; i < n; i++)
		v[i] = number();
}

// skips a {} block whose { was read
static void skip_block(void)
{
	for (int level = 1; level > 0;) {
		const char *t = next();
		if (!t)
			return;
		level += !strcmp(t, "{") - !strcmp(t, "}");
	}
}

// a {} event script as one string, the way PC_Script_Parse (ui_shared.c) builds it; NULL if no {
static char *script(void)
{
	char out[1024] = "";
	const char *t = next();
	if (!t || strcmp(t, "{"))
		return NULL;
	while ((t = next()) && strcmp(t, "}")) {
		size_t n = strlen(out);
		snprintf(out + n, sizeof out - n, t[0] && t[1] ? "\"%s\" " : "%s ", t);
	}
	return CopyString(out);
}

static int is_keyword(const char *t, const char *const *keys)
{
	for (; *keys; keys++)
		if (!Q_stricmp(t, *keys))
			return 1;
	return 0;
}

// an unknown keyword's arguments: up to the next keyword of the block, a {} block included
static void skip_arguments(const char *const *keys)
{
	for (;;) {
		const char *t = next();
		if (!t)
			return;
		if (!strcmp(t, "{")) {
			skip_block();
			return;
		}
		if (!strcmp(t, "}") || (!quoted && is_keyword(t, keys))) {
			unget(t);
			return;
		}
	}
}

// ---- menus

static const char *const item_keys[] = {"name", "rect", "visible", "decoration", "ownerdraw", "type", "style", "border",
					"textstyle", "textalign", "textscale", "textalignx", "textaligny", "text",
					"background", "forecolor", "backcolor", "bordercolor", "cvar", "group",
					"textfont", "bordersize", "action", "onFocus", "leaveFocus", "mouseEnter",
					"mouseExit", "mouseEnterText", "mouseExitText", "ownerdrawflag", "cvarTest",
					"showCvar", "hideCvar", "enableCvar", "disableCvar", "cvarFloat", "cvarStrList",
					"cvarFloatList", "maxChars", "maxPaintChars", "focusSound", "align", "special",
					"elementwidth", "elementheight", "elementtype", "feeder", "columns", "notselectable",
					"doubleclick", "wrapped", "autowrapped", "horizontalscroll", "outlinecolor",
					"model_origin", "model_fovx", "model_fovy", "model_rotation", "model_angle",
					"asset_model", "asset_shader", "accept", "execKey", "execKeyInt", "dvar", "origin", "maxCharsGotoNext", NULL};
static const char *const menu_keys[] = {"name", "rect", "fullScreen", "visible", "style", "border", "ownerdraw",
					"background", "forecolor", "backcolor", "bordercolor", "itemDef", "font",
					"focusColor", "disableColor", "onOpen", "onClose", "onESC", "outOfBoundsClick",
					"popup", "fadeClamp", "fadeCycle", "fadeAmount", "fadeInAmount", "soundLoop", "cinematic",
					"ownerdrawflag", "bordersize", "execKey", "execKeyInt", "allowedBinding",
					"blurWorld", "legacySplitScreenScale", "hiddenDuringScope", "hiddenDuringFlashbang",
					"hiddenDuringUI", NULL};

// { "label" value ... } (commas allowed), labels and values alternating (ItemParse_cvarStrList)
static void parse_multi(menu_item_t *it, int strdef)
{
	const char *t = next();
	if (!t || strcmp(t, "{"))
		return;
	menu_multi_t *m = it->multi ? it->multi : calloc(1, sizeof *m);
	it->multi = m;
	m->strdef = strdef;
	m->count = 0;
	for (int pass = 0; (t = next()) && strcmp(t, "}");) {
		if (!strcmp(t, ",") || !strcmp(t, ";"))
			continue;
		if (m->count == 32)
			continue;
		if (!pass)
			m->label[m->count] = CopyString(t);
		else if (strdef)
			m->str[m->count++] = CopyString(t);
		else
			m->value[m->count++] = (float)atof(t);
		pass ^= 1;
	}
}

static menu_listbox_t *listbox(menu_item_t *it) // Item_ValidateTypeData
{
	if (!it->lb)
		it->lb = calloc(1, sizeof *it->lb);
	return it->lb;
}

static void parse_item(menu_item_t *it)
{
	memset(it, 0, sizeof *it);
	it->forecolor[0] = it->forecolor[1] = it->forecolor[2] = it->forecolor[3] = 1;
	it->textscale = 0.55f;
	it->bordersize = 1;
	for (const char *t; (t = next()) && strcmp(t, "}");) {
		if (!Q_stricmp(t, "name"))
			string(it->name, sizeof it->name);
		else if (!Q_stricmp(t, "rect")) {
			numbers(it->rect, 4);
			const char *t2 = next(); // optional alignment pair (later games)
			if (t2 && !quoted && isdigit((unsigned char)t2[0]))
				next();
			else if (t2)
				unget(t2);
		} else if (!Q_stricmp(t, "visible"))
			it->visible = (int)number();
		else if (!Q_stricmp(t, "decoration"))
			it->decoration = 1;
		else if (!Q_stricmp(t, "ownerdraw"))
			it->ownerdraw = (int)number(), it->type = ITEM_TYPE_OWNERDRAW; // (0x40017660)
		else if (!Q_stricmp(t, "type"))
			it->type = (int)number();
		else if (!Q_stricmp(t, "style"))
			it->style = (int)number();
		else if (!Q_stricmp(t, "border"))
			it->border = (int)number();
		else if (!Q_stricmp(t, "textstyle"))
			it->textstyle = (int)number();
		else if (!Q_stricmp(t, "textalign"))
			it->textalign = (int)number();
		else if (!Q_stricmp(t, "textscale"))
			it->textscale = number();
		else if (!Q_stricmp(t, "textalignx"))
			it->textalignx = number();
		else if (!Q_stricmp(t, "textaligny"))
			it->textaligny = number();
		else if (!Q_stricmp(t, "text"))
			string(it->text, sizeof it->text);
		else if (!Q_stricmp(t, "background"))
			string(it->background, sizeof it->background);
		else if (!Q_stricmp(t, "cvar"))
			string(it->cvar, sizeof it->cvar);
		else if (!Q_stricmp(t, "forecolor"))
			numbers(it->forecolor, 4);
		else if (!Q_stricmp(t, "backcolor"))
			numbers(it->backcolor, 4);
		else if (!Q_stricmp(t, "bordercolor"))
			numbers(it->bordercolor, 4);
		else if (!Q_stricmp(t, "bordersize"))
			it->bordersize = number();
		else if (!Q_stricmp(t, "origin")) { // moves the rect as parsed so far (ItemParse_origin)
			it->rect[0] += number();
			it->rect[1] += number();
		} else if (!Q_stricmp(t, "group"))
			string(it->group, sizeof it->group);
		else if (!Q_stricmp(t, "textfont"))
			it->textfont = (int)number();
		else if (!Q_stricmp(t, "autowrapped"))
			it->autowrapped = 1;
		else if (!Q_stricmp(t, "cvarTest"))
			string(it->cvartest, sizeof it->cvartest);
		else if (!Q_stricmp(t, "showCvar") || !Q_stricmp(t, "hideCvar") || !Q_stricmp(t, "enableCvar") ||
			 !Q_stricmp(t, "disableCvar")) {
			int f = tolower((unsigned char)t[0]);
			it->cvar_flags |= f == 's' ? MENU_CVAR_SHOW : f == 'h' ? MENU_CVAR_HIDE : f == 'e' ? MENU_CVAR_ENABLE : MENU_CVAR_DISABLE;
			it->enable_cvar = script();
		} else if (!Q_stricmp(t, "action"))
			it->action = script();
		else if (!Q_stricmp(t, "onFocus"))
			it->on_focus = script();
		else if (!Q_stricmp(t, "leaveFocus"))
			it->leave_focus = script();
		else if (!Q_stricmp(t, "mouseEnter"))
			it->mouse_enter = script();
		else if (!Q_stricmp(t, "mouseExit"))
			it->mouse_exit = script();
		else if (!Q_stricmp(t, "mouseEnterText"))
			it->mouse_enter_text = script();
		else if (!Q_stricmp(t, "mouseExitText"))
			it->mouse_exit_text = script();
		else if (!Q_stricmp(t, "cvarFloat")) { // cvar default min max
			string(it->cvar, sizeof it->cvar);
			it->def = number(), it->min = number(), it->max = number();
		} else if (!Q_stricmp(t, "maxChars"))
			it->max_chars = (int)number();
		else if (!Q_stricmp(t, "maxPaintChars"))
			it->max_paint_chars = (int)number();
		else if (!Q_stricmp(t, "maxCharsGotoNext"))
			it->max_chars_goto_next = 1;
		else if (!Q_stricmp(t, "accept"))
			it->accept = script();
		else if (!Q_stricmp(t, "cvarStrList") || !Q_stricmp(t, "cvarFloatList"))
			parse_multi(it, t[4] == 'S' || t[4] == 's');
		else if (!Q_stricmp(t, "elementwidth"))
			listbox(it)->element_w = number();
		else if (!Q_stricmp(t, "elementheight"))
			listbox(it)->element_h = number();
		else if (!Q_stricmp(t, "elementtype"))
			listbox(it)->element_style = (int)number();
		else if (!Q_stricmp(t, "feeder"))
			it->special = number();
		else if (!Q_stricmp(t, "columns")) { // n, then n times: x width maxChars (16 at most)
			menu_listbox_t *lb = listbox(it);
			int n = (int)number();
			lb->num_columns = n > 16 ? 16 : n;
			for (int i = 0; i < n; i++) {
				int pos = (int)number(), width = (int)number(), max = (int)number();
				if (i < 16)
					lb->columns[i].pos = pos, lb->columns[i].width = width, lb->columns[i].max_chars = max;
			}
		} else if (!Q_stricmp(t, "notselectable"))
			listbox(it)->not_selectable = 1;
		else if (!Q_stricmp(t, "doubleclick"))
			listbox(it)->double_click = script();
		else if (!Q_stricmp(t, "horizontalscroll"))
			it->horizontal = 1;
		else if (!Q_stricmp(t, "outlinecolor"))
			numbers(it->outlinecolor, 4);
		else if (!Q_stricmp(t, "focusSound"))
			string(it->focus_sound, sizeof it->focus_sound);
		else if (!Q_stricmp(t, "ownerdrawflag"))
			it->ownerdraw_flags |= (int)number();
		else
			skip_arguments(item_keys);
	}
	if (it->type == ITEM_TYPE_LISTBOX)
		listbox(it);
}

static float asset_fade[4]; // assetGlobalDef fadeClamp, fadeCycle, fadeAmount, fadeInAmount (0 unless set)

static void parse_menu(menu_t *m)
{
	memset(m, 0, sizeof *m);
	m->forecolor[0] = m->forecolor[1] = m->forecolor[2] = m->forecolor[3] = 1;
	m->bordersize = 1;
	m->ui = loading_ui;
	m->cursor_item = -1; // Menu_Init (0x400168d0): the fades from assetGlobalDef
	m->fade_clamp = asset_fade[0], m->fade_cycle = (int)asset_fade[1], m->fade_amount = asset_fade[2];
	m->fade_in_amount = asset_fade[3];
	for (const char *t; (t = next()) && strcmp(t, "}");) {
		if (!Q_stricmp(t, "name"))
			string(m->name, sizeof m->name);
		else if (!Q_stricmp(t, "rect")) {
			numbers(m->rect, 4);
			const char *t2 = next();
			if (t2 && !quoted && isdigit((unsigned char)t2[0]))
				next();
			else if (t2)
				unget(t2);
		} else if (!Q_stricmp(t, "fullScreen"))
			m->fullscreen = (int)number();
		else if (!Q_stricmp(t, "soundLoop"))
			string(m->sound_loop, sizeof m->sound_loop);
		else if (!Q_stricmp(t, "visible"))
			m->visible = (int)number();
		else if (!Q_stricmp(t, "style"))
			m->style = (int)number();
		else if (!Q_stricmp(t, "border"))
			m->border = (int)number();
		else if (!Q_stricmp(t, "ownerdraw"))
			m->ownerdraw = (int)number();
		else if (!Q_stricmp(t, "background"))
			string(m->background, sizeof m->background);
		else if (!Q_stricmp(t, "forecolor"))
			numbers(m->forecolor, 4);
		else if (!Q_stricmp(t, "backcolor"))
			numbers(m->backcolor, 4);
		else if (!Q_stricmp(t, "bordercolor"))
			numbers(m->bordercolor, 4);
		else if (!Q_stricmp(t, "bordersize"))
			m->bordersize = number();
		else if (!Q_stricmp(t, "focusColor"))
			numbers(m->focuscolor, 4);
		else if (!Q_stricmp(t, "disableColor"))
			numbers(m->disablecolor, 4);
		else if (!Q_stricmp(t, "onOpen"))
			m->on_open = script();
		else if (!Q_stricmp(t, "onClose"))
			m->on_close = script();
		else if (!Q_stricmp(t, "onESC"))
			m->on_esc = script();
		else if (!Q_stricmp(t, "outOfBoundsClick"))
			m->oob_click = 1;
		else if (!Q_stricmp(t, "popup"))
			m->popup = 1;
		else if (!Q_stricmp(t, "fadeClamp"))
			m->fade_clamp = number();
		else if (!Q_stricmp(t, "fadeCycle"))
			m->fade_cycle = (int)number();
		else if (!Q_stricmp(t, "fadeAmount"))
			m->fade_amount = number();
		else if (!Q_stricmp(t, "fadeInAmount"))
			m->fade_in_amount = number();
		else if (!Q_stricmp(t, "execKey")) { // "1" { script }: the key runs it while the menu has focus
			char key[32];
			string(key, sizeof key);
			char *sc = script();
			int k = key[0] && !key[1] ? tolower((unsigned char)key[0]) : Key_StringToKeynum(key);
			if (sc && k >= 0 && m->num_exec_keys < 48)
				m->exec_keys[m->num_exec_keys].key = k, m->exec_keys[m->num_exec_keys++].script = sc;
		} else if (!Q_stricmp(t, "itemDef")) {
			if (strcmp(next() ? tok : "", "{"))
				continue;
			if (m->num_items < MENU_MAX_ITEMS)
				parse_item(&m->items[m->num_items++]);
			else
				skip_block();
		} else
			skip_arguments(menu_keys);
	}
}

static void parse_globals(void)
{
	for (const char *t; (t = next()) && strcmp(t, "}");) {
		if (!Q_stricmp(t, "font") || !Q_stricmp(t, "smallFont") || !Q_stricmp(t, "bigFont") ||
		    !Q_stricmp(t, "extraBigFont") || !Q_stricmp(t, "boldFont") || !Q_stricmp(t, "consoleFont")) {
			char kind[24];
			SDL_strlcpy(kind, t, sizeof kind);
			next(); // the font's name: its size picks the image (fonts/fontImage_<size>.dat)
			int size = (int)number(), i;
			for (i = 0; i < num_fonts && Q_stricmp(fonts[i].name, kind); i++)
				;
			if (i < 8) {
				SDL_strlcpy(fonts[i].name, kind, sizeof fonts[i].name);
				fonts[i].size = size;
				num_fonts += i == num_fonts;
			}
		} else if (!Q_stricmp(t, "cursor"))
			string(cursor_material, sizeof cursor_material);
		else if (!Q_stricmp(t, "itemFocusSound"))
			string(item_focus_sound, sizeof item_focus_sound);
		else if (!Q_stricmp(t, "fadeClamp") || !Q_stricmp(t, "fadeCycle") || !Q_stricmp(t, "fadeAmount") ||
			 !Q_stricmp(t, "fadeInAmount"))
			asset_fade[!Q_stricmp(t, "fadeClamp") ? 0 : !Q_stricmp(t, "fadeCycle") ? 1 : !Q_stricmp(t, "fadeAmount") ? 2 : 3] = number();
		else if (!Q_stricmp(t, "gradientBar"))
			string(gradient_material, sizeof gradient_material);
		else if (!strcmp(t, "{"))
			skip_block();
	}
}

static void parse_top(void)
{
	for (const char *t; (t = next());) {
		if (!Q_stricmp(t, "assetGlobalDef") && next() && !strcmp(tok, "{"))
			parse_globals();
		else if (!Q_stricmp(t, "menuDef") && next() && !strcmp(tok, "{")) {
			menu_t *m = calloc(1, sizeof *m);
			parse_menu(m);
			menu_t *old = Menu_Find(m->name);
			if (old) { // a later definition replaces one of the same name
				*old = *m;
				free(m);
			} else if (num_menus < MAX_MENUS)
				menus[num_menus++] = m;
			else
				free(m);
		} else if (!Q_stricmp(t, "loadMenu") && next() && !strcmp(tok, "{")) {
			char path[128];
			string(path, sizeof path);
			skip_block();
			char *buf = NULL;
			if (depth + 1 < MAX_DEPTH && !(buf = read_menu(path))) // a list entry: loaded after this one
				Com_DPrintf("Menu: no %s\n", path); // silently skipped like the original's (0x40008240; stock ingame.txt names missing ones)
			if (buf)
				push_text(buf);
		}
	}
}

int Menu_Load(const char *path)
{
	has_pending = 0;
	if (!push_file(path))
		return 0;
	parse_top();
	return 1;
}

int UI_LoadMenus(const char *path)
{
	loading_ui = 1;
	int ok = Menu_Load(path);
	loading_ui = 0;
	return ok;
}

menu_t *Menu_Find(const char *name)
{
	for (int i = 0; i < num_menus; i++)
		if (!Q_stricmp(menus[i]->name, name))
			return menus[i];
	return NULL;
}

int Menu_Count(void) { return num_menus; }
menu_t *Menu_Get(int i) { return i >= 0 && i < num_menus ? menus[i] : NULL; }

static int font_size(const char *kind, int fallback)
{
	for (int i = 0; i < num_fonts; i++)
		if (!Q_stricmp(fonts[i].name, kind))
			return fonts[i].size;
	return fallback;
}

// UI_GetFontInfo (ui 0x400079e0): the scale arrives as an int percent and counts in pixels
// (times vidHeight / 480): up to ui_smallFont the small font, from ui_extraBigFont / ui_bigFont
// the bigger ones (font 4: boldFont from ui_bigFont), else the normal one
int Menu_Font(int font, float scale)
{
	if (font == 2)
		return font_size("bigFont", 24);
	if (font == 3)
		return font_size("smallFont", 12);
	if (font == 5)
		return font_size("consoleFont", 18);
	static cvar_t *small_font, *big_font, *extra_big_font;
	if (!small_font)
		small_font = Cvar_Get("ui_smallFont", "0.25", CVAR_ARCHIVE), big_font = Cvar_Get("ui_bigFont", "0.4", CVAR_ARCHIVE),
		extra_big_font = Cvar_Get("ui_extraBigFont", "0.55", CVAR_ARCHIVE);
	float s = (int)(scale * 100.0f) * 0.01f * (R_ScreenHeight() * (1.0f / 480));
	if (s <= small_font->value)
		return font_size("smallFont", 12);
	float big = big_font->value;
	if (font == 4)
		return s >= big ? font_size("boldFont", 30) : font_size("font", 16);
	if (s >= extra_big_font->value)
		return font_size("extraBigFont", 32);
	return s >= big ? font_size("bigFont", 24) : font_size("font", 16);
}

int Menu_FontSize(float scale) { return Menu_Font(0, scale); }

// ---- painting (ui_shared.c's Window_Paint / Item_Paint / Item_Text_Paint as the UI and cgame have them)

static int ui_time; // the UI's realtime, ms (the focus pulse)
static float cursor_x = 320, cursor_y = 240;

// the next script word (String_Parse: COM_ParseExt, quotes stripped); NULL at the end
static const char *script_word(const char **p, char *out, size_t size)
{
	const char *s = *p;
	while (*s && isspace((unsigned char)*s))
		s++;
	if (!*s)
		return NULL;
	size_t n = 0;
	if (*s == '"') {
		for (s++; *s && *s != '"'; s++)
			if (n + 1 < size)
				out[n++] = *s;
		if (*s)
			s++;
	} else
		for (; *s && !isspace((unsigned char)*s); s++)
			if (n + 1 < size)
				out[n++] = *s;
	out[n] = 0;
	*p = s;
	return out;
}

// Item_EnableShowViaCvar: flag MENU_CVAR_ENABLE or MENU_CVAR_SHOW
static int show_via_cvar(const menu_item_t *it, int flag)
{
	if (!it->enable_cvar || !it->enable_cvar[0] || !it->cvartest[0])
		return 1;
	const char *v = Cvar_VariableString(it->cvartest), *p = it->enable_cvar;
	char w[256];
	while (script_word(&p, w, sizeof w))
		if (strcmp(w, ";") && !Q_stricmp(v, w))
			return (it->cvar_flags & flag) != 0; // enabled/shown by any value, or disabled/hidden by it
	return !(it->cvar_flags & flag);
}

static int item_hidden(const menu_item_t *it)
{
	return (it->cvar_flags & (MENU_CVAR_SHOW | MENU_CVAR_HIDE)) && !show_via_cvar(it, MENU_CVAR_SHOW);
}

static int item_disabled(const menu_item_t *it)
{
	return (it->cvar_flags & (MENU_CVAR_ENABLE | MENU_CVAR_DISABLE)) && !show_via_cvar(it, MENU_CVAR_ENABLE);
}

// an item's rect on the 640x480 screen (Item_UpdatePosition, Item_SetScreenCoords 0x4000fd00): the
// menu's rect inside its border, then inside the item's own border (its text goes in once more)
static void item_rect(const menu_t *m, const menu_item_t *it, float r[4])
{
	float b = (m->border ? m->bordersize : 0) + (it->border ? it->bordersize : 0);
	r[0] = m->rect[0] + b + it->rect[0], r[1] = m->rect[1] + b + it->rect[1], r[2] = it->rect[2], r[3] = it->rect[3];
}

// Rect_ContainsPoint (UI 0x4000fef0): edges included
static int contains(const float r[4], float x, float y) { return x >= r[0] && x <= r[0] + r[2] && y >= r[1] && y <= r[1] + r[3]; }

// the shown text: "@KEY" localized, else the cvar's value for items without text
static const char *item_string(const menu_item_t *it, char *buf, size_t size)
{
	const char *t = it->text[0] ? it->text : it->cvar[0] ? Cvar_VariableString(it->cvar) : "";
	if (t[0] == '@') {
		const char *l = Loc_Find(t + 1);
		t = l ? l : t + 1;
	}
	SDL_strlcpy(buf, t, size);
	return buf;
}

static int item_font(const menu_item_t *it) { return Menu_Font(it->textfont, it->textscale); }

// Item_SetTextExtents: the text's baseline left and size (y is the baseline: the rect is y - h .. y)
static void text_rect(const menu_t *m, const menu_item_t *it, const char *text, float r[4])
{
	float ir[4];
	item_rect(m, it, ir);
	r[2] = R_TextWidth(item_font(it), it->textscale, text);
	r[3] = R_TextHeight(item_font(it), it->textscale);
	r[0] = it->textalignx - (it->textalign == 2 ? r[2] : it->textalign == 1 ? r[2] / 2 : 0);
	r[1] = it->textaligny;
	float b = it->border ? it->bordersize : 0; // ToWindowCoords
	r[0] += ir[0] + b, r[1] += ir[1] + b;
}

// Fade (0x4000f880): a fading item's forecolor alpha, a step each fadeCycle ms: fadeAmount down
// to 0 (then hidden), fadeInAmount up to fadeClamp. fadeInAmount is 0 unless a menu sets it, which
// no stock one does: fadein shows an item at its alpha, a faded out one stays invisible (quirks).
static void fade(const menu_t *m, const menu_item_t *ci)
{
	menu_item_t *it = (menu_item_t *)ci;
	if (!it->fading || it->next_fade >= ui_time)
		return;
	it->next_fade = ui_time + m->fade_cycle;
	if (it->fading < 0) {
		if ((it->forecolor[3] -= m->fade_amount) <= 0)
			it->fading = it->visible = 0;
	} else if ((it->forecolor[3] += m->fade_in_amount) >= m->fade_clamp)
		it->forecolor[3] = m->fade_clamp, it->fading = 0;
}

// Item_TextColor: the focused item pulses between the menu's focus color and 0.8 of it
static void text_color(const menu_t *m, const menu_item_t *it, float c[4])
{
	fade(m, it);
	if (it->focus) {
		float t = 0.5f + 0.5f * sinf((float)(ui_time / 75)); // an int division, as in the UI
		for (int k = 0; k < 4; k++)
			c[k] = m->focuscolor[k] + t * (0.8f * m->focuscolor[k] - m->focuscolor[k]);
	} else
		memcpy(c, it->forecolor, 16);
	if (it->cvartest[0] && item_disabled(it))
		memcpy(c, m->disablecolor, 16);
}

static void draw_text(const menu_item_t *it, float x, float y, const float c[4], const char *s)
{
	R_DrawText(x, y, item_font(it), it->textscale, c, s, it->textstyle);
}

// Item_Text_AutoWrapped_Paint: words wrapped at the rect's width, lines height + 5 apart
static void text_autowrapped(const menu_t *m, const menu_item_t *it, const char *text)
{
	float c[4], r[4], ir[4], y = it->textaligny;
	text_color(m, it, c);
	text_rect(m, it, text, r);
	item_rect(m, it, ir);
	float height = r[3], line_w = 0, b = it->border ? it->bordersize : 0;
	char buf[1024];
	int len = 0, cut = 0;
	const char *p = text, *next_start = NULL;
	buf[0] = 0;
	for (;;) {
		if (*p == ' ' || *p == '\t' || *p == '\n' || !*p)
			cut = len, next_start = p + 1, line_w = R_TextWidth(item_font(it), it->textscale, buf);
		float w = R_TextWidth(item_font(it), it->textscale, buf);
		if ((cut && w > it->rect[2]) || *p == '\n' || !*p) {
			if (len) {
				float x = it->textalignx - (it->textalign == 2 ? line_w : it->textalign == 1 ? line_w / 2 : 0);
				buf[cut] = 0;
				draw_text(it, x + ir[0] + b, y + ir[1] + b, c, buf);
			}
			if (!*p)
				break;
			y += height + 5;
			p = next_start, len = cut = 0, line_w = 0;
			buf[0] = 0;
			continue;
		}
		if (len + 1 < (int)sizeof buf)
			buf[len++] = *p, buf[len] = 0;
		p++;
	}
}

static void item_text(const menu_t *m, const menu_item_t *it)
{
	char text[1024];
	item_string(it, text, sizeof text);
	if (!text[0])
		return;
	if (it->autowrapped) {
		text_autowrapped(m, it, text);
		return;
	}
	float c[4], r[4];
	text_rect(m, it, text, r);
	text_color(m, it, c);
	draw_text(it, r[0], r[1], c, text);
}

// ---- the value of the cvar items, right of their label (UI 0x40014600..0x40015230)

static menu_item_t *bind_item, *edit_item, *capture_item; // g_bindItem (kept after binding), g_editItem, itemCapture
static menu_t *capture_menu;
static int waiting_key, editing;			   // g_waitingForKey, g_editingField

#define SLIDER_WIDTH 96
static const char *slider_bar = "ui/assets/slider2", *slider_thumb = "ui/assets/sliderbutt_1";

// focused: a pulse between the menu's focus color and `low` (default 0.8 of it), else the forecolor
static void value_color(const menu_t *m, const menu_item_t *it, const float *low, float c[4])
{
	if (!it->focus) {
		memcpy(c, it->forecolor, 16);
		return;
	}
	float t = 0.5f + 0.5f * sinf((float)(ui_time / 75));
	for (int k = 0; k < 4; k++)
		c[k] = m->focuscolor[k] + t * ((low ? low[k] : 0.8f * m->focuscolor[k]) - m->focuscolor[k]);
}

// where the value goes: 8 right of the label (textRect), else the text position; y the baseline
static float value_x(const menu_t *m, const menu_item_t *it, float *y, int empty_counts)
{
	char text[1024];
	float r[4];
	text_rect(m, it, item_string(it, text, sizeof text), r);
	*y = r[1];
	return it->text[0] || empty_counts ? r[0] + r[2] + (it->text[0] ? 8 : 0) : r[0];
}

static void draw_value(const menu_t *m, const menu_item_t *it, const char *s, const float *low, int limit)
{
	float y, c[4], x = value_x(m, it, &y, 0);
	value_color(m, it, low, c);
	R_DrawTextCursor(x, y, item_font(it), it->textscale, c, s, it->textstyle, 0, -1, 0, limit);
}

static const char *multi_setting(const menu_item_t *it) // Item_Multi_Setting 0x40012460
{
	const menu_multi_t *mu = it->multi;
	for (int i = 0; mu && i < mu->count; i++)
		if (mu->strdef ? !Q_stricmp(Cvar_VariableString(it->cvar), mu->str[i]) : mu->value[i] == Cvar_VariableValue(it->cvar))
			return mu->label[i];
	return "";
}

static float slider_x(const menu_t *m, const menu_item_t *it)
{
	float y, r[4];
	item_rect(m, it, r);
	return it->text[0] ? value_x(m, it, &y, 1) : r[0];
}

static float slider_thumb_x(const menu_t *m, const menu_item_t *it) // Item_Slider_ThumbPosition 0x40011740
{
	float v = Cvar_VariableValue(it->cvar);
	v = v < it->min ? it->min : v > it->max ? it->max : v;
	return (v - it->min) / (it->max - it->min) * (SLIDER_WIDTH - 12) + slider_x(m, it) + 6;
}

static void item_value(const menu_t *m, const menu_item_t *it)
{
	char buf[1024];
	float r[4], c[4];
	switch (it->type) {
	case ITEM_TYPE_EDITFIELD: case ITEM_TYPE_NUMERICFIELD: case ITEM_TYPE_UPREDITFIELD: { // 0x40014600
		SDL_strlcpy(buf, it->cvar[0] ? Cvar_VariableString(it->cvar) : "", sizeof buf);
		float y, x = value_x(m, it, &y, 1);
		value_color(m, it, NULL, c);
		int ofs = it->paint_offset < (int)strlen(buf) ? it->paint_offset : (int)strlen(buf);
		if (it->focus && editing) // the cursor: '|', '_' overstriking (0x7c / 0x15f)
			R_DrawTextCursor(x, y, item_font(it), it->textscale, c, buf + ofs, it->textstyle, 0, it->cursor_pos - ofs,
					 key_overstrike ? '_' : '|', it->max_paint_chars);
		else
			R_DrawTextCursor(x, y, item_font(it), it->textscale, c, buf + ofs, it->textstyle, 0, -1, 0, it->max_paint_chars);
		break;
	}
	case ITEM_TYPE_SLIDER: { // 0x400150a0: the bar 96x16 at the rect's top, the thumb 10x20
		value_color(m, it, NULL, c);
		item_rect(m, it, r);
		R_DrawStretchPic(slider_x(m, it), r[1], SLIDER_WIDTH, 16, 0, 0, 1, 1, slider_bar, c);
		R_DrawStretchPic(slider_thumb_x(m, it) - 5, r[1] - 2, 10, 20, 0, 0, 1, 1, slider_thumb, c);
		break;
	}
	case ITEM_TYPE_YESNO: // 0x40014820
		draw_value(m, it, Loc_String(Cvar_VariableValue(it->cvar) != 0 ? "EXE_YES" : "EXE_NO"), NULL, 0);
		break;
	case ITEM_TYPE_MULTI: { // 0x400149d0
		const char *t = multi_setting(it);
		draw_value(m, it, t[0] == '@' ? Loc_String(t + 1) : t, NULL, 0);
		break;
	}
	case ITEM_TYPE_BIND: { // 0x40015230: the keys (BindingFromName 0x40014cf0); dark red pulse on the
		// item last clicked to bind, even after the binding (g_bindItem stays)
		static const float red[4] = {0.8f, 0, 0, 0.8f};
		int bound;
		SDL_strlcpy(buf, Key_CommandKeys(it->cvar, &bound), sizeof buf);
		draw_value(m, it, buf, bind_item == it ? red : NULL, it->max_paint_chars);
		break;
	}
	}
}


// ---- list boxes (ui_shared.c's as the UI module has them: Item_ListBox_Paint 0x400159b0)

#define SCROLLBAR 16
static const char *const sb_up = "ui/assets/scrollbar_arrow_up_a", *const sb_down = "ui/assets/scrollbar_arrow_dwn_a",
		  *const sb_left = "ui/assets/scrollbar_arrow_left", *const sb_right = "ui/assets/scrollbar_arrow_right",
		  *const sb_bar = "ui/assets/scrollbar", *const sb_thumb = "ui/assets/scrollbar_thumb";

static void pic(float x, float y, float w, float h, const char *material) // DC->drawHandlePic
{
	R_DrawStretchPic(x, y, w, h, 0, 0, 1, 1, material, NULL);
}

static void draw_rect(float x, float y, float w, float h, float size, const float c[4]) // DC->drawRect (0x40007990)
{
	R_DrawStretchPic(x, y, w, size, 0, 0, 1, 1, "white", c);
	R_DrawStretchPic(x, y + h - size, w, size, 0, 0, 1, 1, "white", c);
	R_DrawStretchPic(x, y, size, h, 0, 0, 1, 1, "white", c);
	R_DrawStretchPic(x + w - size, y, size, h, 0, 0, 1, 1, "white", c);
}

// rows (or columns) that fit: an x87 division truncated (_ftol)
static int lb_viewmax(const menu_item_t *it, const float r[4])
{
	return it->horizontal ? (int)((double)r[2] / it->lb->element_w) : (int)((double)r[3] / it->lb->element_h);
}

static int lb_max_scroll(const menu_item_t *it, const float r[4]) // Item_ListBox_MaxScroll 0x400115a0
{
	int max = UI_FeederCount(it->special) - lb_viewmax(it, r) + 1;
	return max < 0 ? 0 : max;
}

static int lb_thumb(const menu_item_t *it, const float r[4]) // Item_ListBox_ThumbPosition 0x400115f0
{
	int max = lb_max_scroll(it, r);
	double pos = max > 0 ? ((double)(it->horizontal ? r[2] : r[3]) - SCROLLBAR * 2 - 2 - SCROLLBAR) / max : 0;
	return (int)(pos * it->lb->start + (it->horizontal ? r[0] : r[1]) + SCROLLBAR + 1);
}

static int lb_thumb_draw(const menu_item_t *it, const float r[4]) // 0x400116a0: under the cursor while dragged
{
	if (capture_item == it) {
		float c = it->horizontal ? cursor_x : cursor_y, lo = it->horizontal ? r[0] : r[1], len = it->horizontal ? r[2] : r[3];
		if (c >= lo + SCROLLBAR + SCROLLBAR / 2 && c <= lo + len - SCROLLBAR - SCROLLBAR / 2)
			return (int)c - SCROLLBAR / 2;
	}
	return lb_thumb(it, r);
}

// Item_ListBox_OverLB (0x40011840): the arrows, the thumb, above/below it
static int lb_over(const menu_item_t *it, const float r[4], float x, float y)
{
	int thumb = lb_thumb(it, r);
	if (it->horizontal) {
		float b[4] = {r[0], r[1] + r[3] - SCROLLBAR, SCROLLBAR, SCROLLBAR};
		if (contains(b, x, y))
			return LB_LEFTARROW;
		b[0] = r[0] + r[2] - SCROLLBAR;
		if (contains(b, x, y))
			return LB_RIGHTARROW;
		b[0] = thumb;
		if (contains(b, x, y))
			return LB_THUMB;
		b[0] = r[0] + SCROLLBAR, b[2] = thumb - b[0];
		if (contains(b, x, y))
			return LB_PGUP;
		b[0] = thumb + SCROLLBAR, b[2] = r[0] + r[2] - SCROLLBAR;
		return contains(b, x, y) ? LB_PGDN : 0;
	}
	float b[4] = {r[0] + r[2] - SCROLLBAR, r[1], SCROLLBAR, SCROLLBAR};
	if (contains(b, x, y))
		return LB_LEFTARROW;
	b[1] = r[1] + r[3] - SCROLLBAR;
	if (contains(b, x, y))
		return LB_RIGHTARROW;
	b[1] = thumb;
	if (contains(b, x, y))
		return LB_THUMB;
	b[1] = r[1] + SCROLLBAR, b[3] = thumb - b[1];
	if (contains(b, x, y))
		return LB_PGUP;
	b[1] = thumb + SCROLLBAR, b[3] = r[1] + r[3] - SCROLLBAR; // sic: a height from the screen's top
	return contains(b, x, y) ? LB_PGDN : 0;
}

// Item_ListBox_MouseEnter (0x40011a60): the part under the cursor, else the row under it
static void lb_mouse(const menu_t *m, menu_item_t *it, float x, float y)
{
	menu_listbox_t *lb = it->lb;
	float r[4];
	item_rect(m, it, r);
	it->lb_flags = lb_over(it, r, x, y);
	if (it->lb_flags)
		return;
	if (it->horizontal) {
		float b[4] = {r[0], r[1], r[2] - lb->padding, r[3] - SCROLLBAR};
		if (lb->element_style == 1 && contains(b, x, y)) {
			lb->cursor = (int)((x - (double)b[0]) / lb->element_w) + lb->start;
			if (lb->cursor >= lb->end)
				lb->cursor = lb->end;
		}
		return;
	}
	float b[4] = {r[0], r[1], r[2] - SCROLLBAR, r[3] - lb->padding};
	if (contains(b, x, y)) {
		lb->cursor = (int)((y - 2.0 - b[1]) / lb->element_h) + lb->start;
		if (lb->cursor > lb->end)
			lb->cursor = lb->end;
	}
}

static void listbox_paint(const menu_item_t *it, const float r[4])
{
	menu_listbox_t *lb = it->lb;
	int count = UI_FeederCount(it->special);
	float x, y, size, thumb;
	if (it->horizontal) { // the bar along the bottom; only image rows (LISTBOX_IMAGE)
		x = r[0] + 1, y = r[1] + r[3] - SCROLLBAR - 1;
		pic(x, y, SCROLLBAR, SCROLLBAR, sb_left);
		x += SCROLLBAR - 1;
		size = r[2] - SCROLLBAR * 2;
		pic(x, y, size + 1, SCROLLBAR, sb_bar);
		x += size - 1;
		pic(x, y, SCROLLBAR, SCROLLBAR, sb_right);
		thumb = (float)lb_thumb_draw(it, r);
		if (thumb > x - SCROLLBAR - 1)
			thumb = x - SCROLLBAR - 1;
		pic(thumb, y, SCROLLBAR, SCROLLBAR, sb_thumb);
		lb->end = lb->start;
		size = r[2] - 2, x = r[0] + 1, y = r[1] + 1;
		for (int i = lb->start; lb->element_style == 1 && i < count; i++) {
			const char *img = UI_FeederItemImage(it->special, i);
			if (img)
				pic(x + 1, y + 1, lb->element_w - 2, lb->element_h - 2, img);
			if (i == it->cursor_pos)
				draw_rect(x, y, lb->element_w - 1, lb->element_h - 1, it->bordersize, it->bordercolor);
			size -= lb->element_w;
			if (size < lb->element_w) {
				lb->padding = (int)size;
				break;
			}
			x += lb->element_w;
			lb->end++;
		}
		return;
	}
	// the bar on the right: the arrows 1 in from the edges, the thumb above the down arrow
	x = r[0] + r[2] - SCROLLBAR - 1, y = r[1] + 1;
	pic(x, y, SCROLLBAR, SCROLLBAR, sb_up);
	y += SCROLLBAR - 1;
	lb->end = lb->start;
	size = r[3] - SCROLLBAR * 2;
	pic(x, y, SCROLLBAR, size + 1, sb_bar);
	y += size - 1;
	pic(x, y, SCROLLBAR, SCROLLBAR, sb_down);
	thumb = (float)lb_thumb_draw(it, r);
	if (thumb > y - SCROLLBAR - 1)
		thumb = y - SCROLLBAR - 1;
	pic(x, thumb, SCROLLBAR, SCROLLBAR, sb_thumb);
	size = r[3] - 2, x = r[0] + 1, y = r[1] + 1;
	float c[4];
	memcpy(c, it->forecolor, sizeof c);
	for (int i = lb->start; i < count; i++) {
		if (lb->element_style == 1) {
			const char *img = UI_FeederItemImage(it->special, i);
			if (img)
				pic(x + 1, y + 1, lb->element_w - 2, lb->element_h - 2, img);
			if (i == it->cursor_pos)
				draw_rect(x, y, lb->element_w - 1, lb->element_h - 1, it->bordersize, it->bordercolor);
			size -= lb->element_w; // sic: the width (ui_shared.c's too)
			lb->end++;
		} else {
			const char *text, *p;
			if (lb->num_columns < 1) {
				text = UI_FeederItemText(it->special, i, 0, &p);
				if (!p && text)
					R_DrawTextCursor(x + 4, y + lb->element_h, item_font(it), it->textscale, c, text, it->textstyle, 0, -1, 0, 0);
			} else
				for (int j = 0; j < lb->num_columns; j++) {
					text = UI_FeederItemText(it->special, i, j, &p);
					float cx = lb->columns[j].pos + x + 4;
					if (p)
						pic(cx, lb->element_h * 0.5f + (y - 1), lb->columns[j].width, lb->columns[j].width, p);
					else if (text)
						R_DrawTextCursor(cx + it->textalignx, y + it->textaligny + lb->element_h, item_font(it), it->textscale,
								 c, text, it->textstyle, 0, -1, 0, lb->columns[j].max_chars);
				}
			if (i == it->cursor_pos) // over the text
				R_DrawStretchPic(x + 2, y + 2, r[2] - SCROLLBAR - 4, lb->element_h, 0, 0, 1, 1, "white", it->outlinecolor);
			size -= lb->element_h;
		}
		if (size < lb->element_h) {
			lb->padding = (int)size;
			return;
		}
		y += lb->element_h;
		if (lb->element_style != 1)
			lb->end++;
	}
}

// UI_KEYBINDSTATUS (0x40009180): the binding help, aligned like the item's text (textalign,
// textaligny) on the ownerdraw's x, 8 right of the label's (" ") rect; the forecolor's alpha
// times cg_hudAlpha
#define UI_KEYBINDSTATUS 250
static void keybind_status(const menu_t *m, const menu_item_t *it)
{
	float c[4], r[4], y, x = value_x(m, it, &y, 1);
	const char *t = Loc_String(waiting_key ? "EXE_KEYWAIT" : "EXE_KEYCHANGE");
	float w = R_TextWidth(item_font(it), it->textscale, t);
	item_rect(m, it, r);
	memcpy(c, it->forecolor, sizeof c);
	c[3] *= Cvar_Get("cg_hudAlpha", "1.0", CVAR_ARCHIVE)->value;
	x -= it->textalign == 2 ? w : it->textalign == 1 ? w / 2 : 0;
	R_DrawText(x, r[1] + it->textaligny, item_font(it), it->textscale, c, t, it->textstyle);
}

// the UI module's other ownerdraws (ui_servers.c): the forecolor (alpha times cg_hudAlpha), the
// focus pulse to 0.8 of the focus color; at the rect plus textalignx/y, or 8 right of the label
static void ui_ownerdraw(const menu_t *m, const menu_item_t *it, const float r[4])
{
	fade(m, it);
	float c[4], x = r[0] + it->textalignx, y = r[1] + it->textaligny;
	memcpy(c, it->forecolor, sizeof c);
	c[3] *= Cvar_Get("cg_hudAlpha", "1.0", CVAR_ARCHIVE)->value;
	if (it->focus)
		value_color(m, it, NULL, c);
	if (it->cvar_flags & (MENU_CVAR_ENABLE | MENU_CVAR_DISABLE) && item_disabled(it))
		memcpy(c, m->disablecolor, sizeof c);
	if (it->text[0]) { // ponytail: an empty text ("") draws at the label's right without the 8
		char text[1024];
		float tr[4];
		text_rect(m, it, item_string(it, text, sizeof text), tr);
		x = tr[0] + tr[2] + (text[0] ? 8 : 0), y = r[1] + it->textaligny;
	}
	UI_OwnerDraw(it->ownerdraw, r, x, y, item_font(it), it->textscale, c, it->textstyle);
}

// Window_Paint: the background by style, then the border
static void window_paint(const float r[4], int style, int border, float bsize, const char *background, const float *fore,
			 const float *back, const float *bcolor)
{
	float f[4] = {r[0], r[1], r[2], r[3]};
	if (!style && !border)
		return;
	if (border)
		f[0] += bsize, f[1] += bsize, f[2] -= bsize + 1, f[3] -= bsize + 1;
	if (style == WINDOW_STYLE_FILLED)
		R_DrawStretchPic(f[0], f[1], f[2], f[3], 0, 0, 1, 1, background[0] ? background : "white", back);
	else if (style == WINDOW_STYLE_GRADIENT)
		R_DrawStretchPic(f[0], f[1], f[2], f[3], 0, 0, 1, 1, gradient_material, back);
	else if (style == WINDOW_STYLE_SHADER && background[0])
		R_DrawStretchPic(f[0], f[1], f[2], f[3], 0, 0, 1, 1, background, fore);
	if (border == 1 || border == 2) { // full / top and bottom
		R_DrawStretchPic(r[0], r[1], r[2], bsize, 0, 0, 1, 1, "white", bcolor);
		R_DrawStretchPic(r[0], r[1] + r[3] - bsize, r[2], bsize, 0, 0, 1, 1, "white", bcolor);
	}
	if (border == 1 || border == 3) { // full / left and right
		R_DrawStretchPic(r[0], r[1], bsize, r[3], 0, 0, 1, 1, "white", bcolor);
		R_DrawStretchPic(r[0] + r[2] - bsize, r[1], bsize, r[3], 0, 0, 1, 1, "white", bcolor);
	}
}

void Menu_Paint(menu_t *m, ownerdraw_t draw)
{
	if (m && m->visible)
		Menu_PaintForced(m, draw);
}

void Menu_PaintForced(menu_t *m, ownerdraw_t draw)
{
	if (!m)
		return;
	if (m->fullscreen && m->background[0])
		R_DrawStretchPic(0, 0, 640, 480, 0, 0, 1, 1, m->background, (const float[4]){1, 1, 1, 1});
	window_paint(m->rect, m->style, m->border, m->bordersize, m->background, m->forecolor, m->backcolor, m->bordercolor);
	for (int i = 0; i < m->num_items; i++) {
		menu_item_t *it = &m->items[i];
		if (m->ui && it->ownerdraw_flags) // Item_Paint: the flags set the item's visibility either way (a "visible 0" shows)
			it->visible = UI_OwnerDrawVisible(it->ownerdraw_flags);
		if (item_hidden(it) || !it->visible)
			continue;
		float r[4];
		item_rect(m, it, r);
		if (!m->ui) // the cgame's HUD: each item to its side of a wide window
			R_Set2DAnchor(R_HudAnchor(r[0], r[2]));
		if (it->ownerdraw && m->ui) { // the UI's (0x400160a0)
			window_paint(r, it->style, it->border, it->bordersize, it->background, it->forecolor, it->backcolor, it->bordercolor);
			item_text(m, it);
			if (it->ownerdraw == UI_KEYBINDSTATUS)
				keybind_status(m, it);
			else
				ui_ownerdraw(m, it, r);
			continue;
		}
		if (it->ownerdraw) { // ponytail: the HUD's ownerdraws paint their own background (as tested so far)
			if (draw)
				draw(it, r[0], r[1], r[2], r[3]);
			continue;
		}
		window_paint(r, it->style, it->border, it->bordersize, it->background, it->forecolor, it->backcolor, it->bordercolor);
		if (it->type == ITEM_TYPE_LISTBOX) {
			listbox_paint(it, r);
			continue;
		}
		item_text(m, it); // the text or label
		item_value(m, it);
	}
}

// ---- the UI's runtime: an open-menu stack like the UI module's (0x4020d300): opening pushes a
// menu on top with the focus (0x40013400), closing takes it out and gives the focus back to the
// new top (0x40010600); the focused menu is the topmost visible one with the focus (0x40016970)

#define MAX_OPEN 16
static menu_t *open_menus[MAX_OPEN];
static int num_open;

void CL_ScriptMenuResponse(const char *menu, const char *response); // cl_main.c

static void unstack(menu_t *m)
{
	for (int i = num_open - 1; i >= 0; i--)
		if (open_menus[i] == m) {
			memmove(&open_menus[i], &open_menus[i + 1], (num_open - i - 1) * sizeof *open_menus);
			num_open--;
			return;
		}
}

static menu_t *ui_find(const char *name)
{
	for (int i = 0; i < num_menus; i++)
		if (menus[i]->ui && !Q_stricmp(menus[i]->name, name))
			return menus[i];
	return NULL;
}

static menu_t *focused_menu(void)
{
	for (int i = num_open - 1; i >= 0; i--)
		if (open_menus[i]->focus && open_menus[i]->visible)
			return open_menus[i];
	return NULL;
}

int UI_Active(void) { return focused_menu() != NULL; }

void UI_Cursor(float *x, float *y) { *x = cursor_x, *y = cursor_y; }

void UI_SetCursor(float x, float y) { cursor_x = x, cursor_y = y; }

const char *UI_FocusedMenu(void)
{
	menu_t *m = focused_menu();
	return m ? m->name : NULL;
}

static int menu_mouse_move(menu_t *m, float x, float y);

static void mouse_over_all(void) // (0x40018b40) the open menus top down until one takes it
{
	// ponytail: a focused popup menu (WINDOW_POPUP) would take it alone; popup isn't parsed
	for (int i = num_open - 1; i >= 0; i--)
		if (menu_mouse_move(open_menus[i], cursor_x, cursor_y))
			return;
}

static void close_menu(menu_t *m)
{
	if (m->visible && m->on_close)
		UI_RunScript(m, NULL, m->on_close);
	unstack(m);
	if (m->focus && num_open)
		open_menus[num_open - 1]->focus = 1;
	m->focus = m->visible = 0;
}

int UI_Open(const char *name)
{
	menu_t *m = ui_find(name);
	if (!m)
		return 0;
	for (int i = 0; i < num_open; i++)
		open_menus[i]->focus = 0;
	unstack(m);
	if (num_open == MAX_OPEN) {
		Com_Printf("Too many menus opened\n");
		return 0;
	}
	open_menus[num_open++] = m;
	m->focus = m->visible = 1;
	if (m->on_open)
		UI_RunScript(m, NULL, m->on_open);
	if (m->sound_loop[0]) // (0x40013400: through the "menu" set like every UI sound)
		S_PlayLocal(m->sound_loop, SND_MENU);
	mouse_over_all();
	return 1;
}

void UI_Close(const char *name)
{
	menu_t *m = ui_find(name);
	if (m)
		close_menu(m);
}

void UI_CloseAll(void)
{
	for (int i = 0; i < num_menus; i++)
		if (menus[i]->ui)
			close_menu(menus[i]);
}

// ---- items: focus and the mouse

static void run_item(menu_t *m, menu_item_t *it, const char *script)
{
	if (script)
		UI_RunScript(m, it, script);
}

static menu_item_t *clear_focus(menu_t *m) // Menu_ClearFocus (0x4000fe70): every leaveFocus runs
{
	menu_item_t *old = NULL;
	for (int i = 0; i < m->num_items; i++) {
		if (m->items[i].focus)
			old = &m->items[i];
		m->items[i].focus = 0;
		run_item(m, &m->items[i], m->items[i].leave_focus);
	}
	return old;
}

static int in_text(const menu_t *m, const menu_item_t *it, float x, float y)
{
	char text[1024];
	float r[4];
	text_rect(m, it, item_string(it, text, sizeof text), r);
	r[1] -= r[3];
	return contains(r, x, y);
}

static int set_focus(menu_t *m, menu_item_t *it, float x, float y) // Item_SetFocus
{
	if (it->decoration || it->focus || !it->visible || item_disabled(it) || item_hidden(it))
		return 0;
	menu_item_t *old = clear_focus(m);
	m->cursor_item = (int)(it - m->items); // the menu's cursorItem, even when the focus went back
	if (it->type == ITEM_TYPE_TEXT) {
		if (!in_text(m, it, x, y)) {
			if (old) {
				old->focus = 1;
				run_item(m, old, old->on_focus);
			}
			return 1;
		}
		it->focus = 1;
	} else {
		it->focus = 1;
		run_item(m, it, it->on_focus);
	}
	S_PlayLocal(it->focus_sound[0] ? it->focus_sound : item_focus_sound, SND_MENU); // (0x40011410)
	return 1;
}

static void mouse_enter(menu_t *m, menu_item_t *it, float x, float y) // Item_MouseEnter
{
	if (item_disabled(it) || item_hidden(it))
		return;
	if (in_text(m, it, x, y)) {
		if (!it->mouse_over_text)
			run_item(m, it, it->mouse_enter_text), it->mouse_over_text = 1;
	} else if (it->mouse_over_text)
		run_item(m, it, it->mouse_exit_text), it->mouse_over_text = 0;
	if (!it->mouse_over)
		run_item(m, it, it->mouse_enter), it->mouse_over = 1;
	if (it->lb && !in_text(m, it, x, y))
		lb_mouse(m, it, x, y);
}

static void mouse_leave(menu_t *m, menu_item_t *it) // Item_MouseLeave
{
	if (it->mouse_over_text)
		run_item(m, it, it->mouse_exit_text), it->mouse_over_text = 0;
	run_item(m, it, it->mouse_exit);
	it->mouse_over = 0;
}

// Menu_HandleMouseMove as the UI has it (0x40016b20): the items last to first, twice (leaving,
// then entering); 1 when an item took the focus. The focused item loses it once the cursor is
// off it.
static int menu_mouse_move(menu_t *m, float x, float y)
{
	if (!m->visible || capture_item || waiting_key || editing)
		return 0;
	menu_item_t *had = NULL;
	int took = 0;
	for (int pass = 0; pass < 2; pass++)
		for (int i = m->num_items - 1; i >= 0; i--) {
			menu_item_t *it = &m->items[i];
			if (!it->visible || item_disabled(it) || item_hidden(it) ||
			    (it->ownerdraw_flags && !UI_OwnerDrawVisible(it->ownerdraw_flags)))
				continue;
			if (it->focus && !had)
				had = it;
			float r[4];
			item_rect(m, it, r);
			if (!contains(r, x, y)) {
				if (it->mouse_over)
					mouse_leave(m, it);
			} else if (pass == 1) {
				if (it->type == ITEM_TYPE_TEXT && it->text[0] && !in_text(m, it, x, y))
					continue;
				mouse_enter(m, it, x, y);
				if (!took && (took = set_focus(m, it, x, y)))
					had = it;
			}
		}
	if (took)
		return 1;
	float r[4];
	if (had && (item_rect(m, had, r), !contains(r, x, y)))
		clear_focus(m);
	return 0;
}

void UI_MouseMove(float dx, float dy)
{
	cursor_x = roundf(cursor_x + dx), cursor_y = roundf(cursor_y + dy); // the UI's cursor is in whole units (SDL's motion is float)
	cursor_x = cursor_x < 0 ? 0 : cursor_x > 640 ? 640 : cursor_x;
	cursor_y = cursor_y < 0 ? 0 : cursor_y > 480 ? 480 : cursor_y;
	mouse_over_all();
}

static void item_action(menu_t *m, menu_item_t *it) { run_item(m, it, it->action); }

// Menu_SetNextCursorItem (0x40013240) / Menu_SetPrevCursorItem (0x40013160): from the menu's
// cursorItem (the item Item_SetFocus last took) on, the first item that takes the focus at the
// cursor, then a mouse move to its corner; wraps once. Without a cursorItem the next starts at
// the second item and the previous at the second to last (sic). After a fruitless round the next
// keeps cursorItem past the end, which stops Tab until an item takes the focus again.
static menu_item_t *cycle_focus(menu_t *m, int step)
{
	int old = m->cursor_item, wrapped = step > 0 ? old == -1 : old < 0;
	if (wrapped)
		m->cursor_item = step > 0 ? 0 : m->num_items - 1;
	while (step > 0 ? m->cursor_item < m->num_items : m->cursor_item > -1) {
		m->cursor_item += step;
		if (step > 0 && m->cursor_item >= m->num_items) {
			if (wrapped) // sic: the old item returned, cursorItem left past the end
				return old >= 0 ? &m->items[old] : NULL;
			wrapped = 1, m->cursor_item = 0;
		} else if (step < 0 && m->cursor_item < 0) {
			if (wrapped)
				break;
			wrapped = 1, m->cursor_item = m->num_items - 1;
		}
		menu_item_t *it = &m->items[m->cursor_item];
		if (set_focus(m, it, cursor_x, cursor_y)) {
			float r[4];
			item_rect(m, it, r);
			menu_mouse_move(m, r[0] + 1, r[1] + 1);
			return it;
		}
	}
	m->cursor_item = old;
	return NULL;
}

static int is_editfield(const menu_item_t *it)
{
	return it && (it->type == ITEM_TYPE_EDITFIELD || it->type == ITEM_TYPE_NUMERICFIELD || it->type == ITEM_TYPE_UPREDITFIELD);
}

static int is_click(int key) { return key == K_MOUSE1 || key == K_MOUSE2 || key == K_MOUSE3; }

static menu_t *edit_menu;

static void start_editing(menu_t *m, menu_item_t *it)
{
	it->cursor_pos = 0;
	editing = 1, edit_item = it, edit_menu = m;
	key_overstrike = 1; // DC->setOverstrikeMode(1)
}

static void next_field(menu_t *m, int step) // the next/previous edit field takes the editing over
{
	menu_item_t *n = cycle_focus(m, step);
	if (is_editfield(n))
		edit_item = n;
}

// Item_TextField_HandleKey (UI 0x40012690); 0 ends the editing
static int textfield_key(menu_t *m, menu_item_t *it, int key)
{
	char buf[1024];
	if (!it->cvar[0])
		return 0;
	SDL_strlcpy(buf, Cvar_VariableString(it->cvar), sizeof buf);
	int len = (int)strlen(buf), *c = &it->cursor_pos;
	if (it->max_chars && len > it->max_chars)
		len = it->max_chars;
	if (*c > len)
		*c = len;
	if (!(key & K_CHAR_FLAG)) {
		switch (key) {
		case K_DEL: case K_KP_DEL:
			if (*c < len) {
				memmove(buf + *c, buf + *c + 1, len - *c);
				Cvar_Set(it->cvar, buf);
			}
			return 1;
		case K_RIGHTARROW: case K_KP_RIGHTARROW:
			if (it->max_paint_chars && *c >= it->max_paint_chars && *c < len)
				(*c)++, it->paint_offset++;
			else if (*c < len)
				(*c)++;
			return 1;
		case K_LEFTARROW: case K_KP_LEFTARROW:
			if (*c > 0)
				(*c)--;
			if (*c < it->paint_offset)
				it->paint_offset--;
			return 1;
		case K_HOME: case K_KP_HOME:
			*c = it->paint_offset = 0;
			return 1;
		case K_END: case K_KP_END:
			*c = len;
			if (len > it->max_paint_chars)
				it->paint_offset = len - it->max_paint_chars;
			return 1;
		case K_INS: case K_KP_INS:
			key_overstrike = !key_overstrike;
			return 1;
		}
	} else {
		key &= ~K_CHAR_FLAG;
		if (key == 8) { // ^H
			if (*c > 0) {
				memmove(buf + *c - 1, buf + *c, len - *c + 1);
				if (--*c < it->paint_offset)
					it->paint_offset--;
			}
			Cvar_Set(it->cvar, buf);
			return 1;
		}
		if (key < 32)
			return 1;
		if (it->type == ITEM_TYPE_NUMERICFIELD && (key < '0' || key > '9')) // ponytail: digits only, as Q3's
			return 0;
		if (it->type == ITEM_TYPE_UPREDITFIELD)
			key = toupper(key);
		if (!key_overstrike) {
			if (len == 255 || (it->max_chars && len >= it->max_chars))
				return 1;
			memmove(buf + *c + 1, buf + *c, len - *c + 1);
		} else if (it->max_chars && *c >= it->max_chars) {
			if (it->max_chars_goto_next)
				next_field(m, 1);
			return 1;
		}
		buf[*c] = (char)key;
		if (*c == len)
			buf[*c + 1] = 0;
		Cvar_Set(it->cvar, buf);
		if (*c < len + 1 && ++*c > it->max_paint_chars && it->max_paint_chars)
			it->paint_offset++;
		if (it->max_chars && *c >= it->max_chars && it->max_chars_goto_next)
			next_field(m, 1);
	}
	if (key == K_TAB || key == K_DOWNARROW || key == K_KP_DOWNARROW)
		next_field(m, 1);
	if (key == K_UPARROW || key == K_KP_UPARROW)
		next_field(m, -1);
	if ((key == K_ENTER || key == K_KP_ENTER) && it->accept)
		run_item(m, it, it->accept);
	return key != K_ENTER && key != K_KP_ENTER && key != K_ESCAPE;
}

// a slider's value at the cursor: the range over 96 units from the bar's left (fix: the original
// leaves a click unclamped, anywhere in the item: left of the bar gave less than the minimum,
// docs/quirks.md)
static void slider_set(const menu_t *m, menu_item_t *it, float x)
{
	char v[64];
	float left = slider_x(m, it);
	x = x < left ? left : x > left + SLIDER_WIDTH ? left + SLIDER_WIDTH : x;
	snprintf(v, sizeof v, "%f", (double)(it->max - it->min) * (x - left) * (1.0 / SLIDER_WIDTH) + it->min);
	Cvar_Set(it->cvar, v);
}

static void bind_key(menu_item_t *it, int key) // Item_Bind_HandleKey while waiting (0x40015410)
{
	if (key & K_CHAR_FLAG || key == '`')
		return;
	if (key == K_ESCAPE) {
		waiting_key = 0;
		return;
	}
	int k[2], id = Key_CommandKeyNums(it->cvar, k);
	if (key == K_BACKSPACE && id >= 0)
		key = -1; // clears the command's keys
	if (id >= 0) {
		if (key != -1) { // the key leaves the command's list (and every other one: rebinding it does that)
			if (k[1] == key)
				k[1] = -1;
			if (k[0] == key)
				k[0] = k[1], k[1] = -1;
		}
		if (key == -1 || (k[0] != -1 && (k[0] == key || k[1] != -1))) {
			Key_SetBinding(k[0], "");
			Key_SetBinding(k[1], "");
			k[0] = key, k[1] = -1;
		} else if (k[0] == -1)
			k[0] = key;
		else
			k[1] = key;
		for (int i = 0; i < 2; i++) // Controls_SetConfig (0x40014c30); ponytail: no in_restart
			if (k[i] != -1)
				Key_SetBinding(k[i], it->cvar);
	}
	waiting_key = 0;
}

static int last_click; // lastListBoxClickTime

// Item_ListBox_HandleKey (UI 0x40011da0): force skips the cursor-over check (the auto scroll).
// Vertical lists move their selection (the item's cursorPos) with the up/down arrows, horizontal
// ones with left/right from the hovered row (listBoxDef_t cursorPos); not selectable: only scrolls.
static int lb_key(menu_t *m, menu_item_t *it, int key, int force)
{
	menu_listbox_t *lb = it->lb;
	float r[4];
	item_rect(m, it, r);
	int count = UI_FeederCount(it->special);
	if (!force && (!contains(r, cursor_x, cursor_y) || !it->focus))
		return 0;
	int max = lb_max_scroll(it, r), view = lb_viewmax(it, r), *sel = &it->cursor_pos;
#define SELECT() (*sel = lb->cursor, UI_FeederSelection(it->special, *sel))
#define SCROLL_INTO_VIEW(c) \
	do { \
		if (lb->start + view <= (c)) \
			lb->start = (c) - view + 1; \
	} while (0)
	if (!it->horizontal && (key == K_UPARROW || key == K_KP_UPARROW || key == K_DOWNARROW || key == K_KP_DOWNARROW)) {
		int up = key == K_UPARROW || key == K_KP_UPARROW;
		if (lb->not_selectable) {
			lb->start += up ? -1 : 1;
			lb->start = lb->start < 0 ? 0 : lb->start > max ? max : lb->start;
			return 1;
		}
		if (up) {
			if (--*sel < 0)
				*sel = 0;
			if (*sel < lb->start)
				lb->start = *sel;
		} else {
			if (++*sel < lb->start)
				lb->start = *sel;
			if (*sel >= count)
				*sel = count - 1;
		}
		SCROLL_INTO_VIEW(*sel);
		UI_FeederSelection(it->special, *sel);
		return 1;
	}
	if (it->horizontal && (key == K_LEFTARROW || key == K_KP_LEFTARROW || key == K_RIGHTARROW || key == K_KP_RIGHTARROW)) {
		int left = key == K_LEFTARROW || key == K_KP_LEFTARROW;
		if (lb->not_selectable) {
			lb->start += left ? -1 : 1;
			lb->start = lb->start < 0 ? 0 : lb->start >= count ? count - 1 : lb->start;
			return 1;
		}
		if (left) {
			if (--lb->cursor < 0)
				lb->cursor = 0;
			if (lb->cursor < lb->start)
				lb->start = lb->cursor;
		} else {
			if (++lb->cursor < lb->start)
				lb->start = lb->cursor;
			if (lb->cursor >= count)
				lb->cursor = count - 1;
		}
		SCROLL_INTO_VIEW(lb->cursor);
		SELECT();
		return 1;
	}
	if (key == K_MOUSE1 || key == K_MOUSE2) {
		if (it->lb_flags & LB_LEFTARROW)
			lb->start = lb->start > 0 ? lb->start - 1 : 0;
		else if (it->lb_flags & LB_RIGHTARROW)
			lb->start = lb->start + 1 > max ? max : lb->start + 1;
		else if (it->lb_flags & LB_PGUP)
			lb->start = lb->start - view < 0 ? 0 : lb->start - view;
		else if (it->lb_flags & LB_PGDN)
			lb->start = lb->start + view > max ? max : lb->start + view;
		else if (!(it->lb_flags & LB_THUMB)) { // a row: a second click on the selection within 300 ms runs doubleClick
			if (ui_time < last_click && lb->double_click && it->cursor_pos == lb->cursor)
				run_item(m, it, lb->double_click);
			last_click = ui_time + 300;
			if (it->cursor_pos != lb->cursor) {
				if (lb->cursor < UI_FeederCount(it->special))
					it->cursor_pos = lb->cursor;
				UI_FeederSelection(it->special, it->cursor_pos);
			}
		}
		return 1;
	}
	int step = key == K_HOME || key == K_KP_HOME ? -count : key == K_END || key == K_KP_END ? count
		 : key == K_PGUP || key == K_KP_PGUP ? -view : key == K_PGDN || key == K_KP_PGDN ? view : 0;
	if (!step)
		return 0;
	if (lb->not_selectable) {
		lb->start += step;
		lb->start = lb->start < 0 ? 0 : lb->start > max ? max : lb->start;
		return 1;
	}
	if (step == -count || step == count) { // Home/End: the first or last row, scrolled to
		lb->cursor = step < 0 ? 0 : count - 1;
		if (step < 0)
			lb->start = 0;
		*sel = lb->cursor;
	} else {
		lb->cursor += step;
		if (step < 0) {
			if (lb->cursor < 0)
				lb->cursor = 0;
			if (lb->cursor < lb->start)
				lb->start = lb->cursor;
		} else {
			if (lb->cursor < lb->start) // as the down arrow
				lb->start = lb->cursor;
			if (lb->cursor >= count)
				lb->cursor = count - 1;
		}
		*sel = lb->cursor;
	}
	SCROLL_INTO_VIEW(*sel);
	UI_FeederSelection(it->special, *sel);
	return 1;
#undef SELECT
#undef SCROLL_INTO_VIEW
}

// a list box's capture (Item_StartCapture 0x40012dd0): on an arrow it scrolls on its own after
// 500 ms, then faster (Scroll_ListBox_AutoFunc 0x40012b20); on the thumb it follows the cursor
// (0x40012b90)
static struct {
	int next_scroll, next_adjust, adjust, key, thumb;
	float start;
} scroll;

static void lb_capture(menu_t *m, menu_item_t *it, int key)
{
	float r[4];
	item_rect(m, it, r);
	int f = lb_over(it, r, cursor_x, cursor_y);
	if (f & (LB_LEFTARROW | LB_RIGHTARROW)) {
		scroll.next_scroll = ui_time + 500, scroll.next_adjust = ui_time + 150, scroll.adjust = 500;
		scroll.key = key, scroll.thumb = 0;
	} else if (f & LB_THUMB)
		scroll.thumb = 1, scroll.start = it->horizontal ? cursor_x : cursor_y;
	else
		return;
	capture_item = it, capture_menu = m;
}

static void lb_capture_frame(void)
{
	menu_item_t *it = capture_item;
	if (scroll.thumb) {
		float r[4], c = it->horizontal ? cursor_x : cursor_y;
		item_rect(capture_menu, it, r);
		if (c != scroll.start) {
			// the bar between the arrows: (cursor - its top - 8) * max / (its length - 16)
			float lo = (it->horizontal ? r[0] : r[1]) + SCROLLBAR + 1, len = (it->horizontal ? r[2] : r[3]) - SCROLLBAR * 2 - 2;
			int max = lb_max_scroll(it, r), pos = (int)(((double)c - lo - SCROLLBAR / 2) * max / (len - SCROLLBAR));
			it->lb->start = pos < 0 ? 0 : pos > max ? max : pos;
			scroll.start = c;
		}
		return; // ponytail: the thumb func's key repeat is a no-op on the thumb (LB_THUMB)
	}
	if (scroll.next_scroll < ui_time) {
		lb_key(capture_menu, it, scroll.key, 0);
		scroll.next_scroll = ui_time + scroll.adjust;
	}
	if (scroll.next_adjust < ui_time) {
		scroll.next_adjust = ui_time + 150;
		if (scroll.adjust > 20)
			scroll.adjust -= 40;
	}
}

// Item_HandleKey (UI 0x40013040): 1 when the item took the key (its action runs then)
static int item_key(menu_t *m, menu_item_t *it, int key, int down)
{
	float r[4];
	item_rect(m, it, r);
	if (capture_item)
		capture_item = NULL; // any key ends a capture (a slider's drag, a list box's scroll)
	else if (!down)
		return 0;
	else if (is_click(key) && it->type == ITEM_TYPE_SLIDER) { // Item_StartCapture 0x40012dd0: on the thumb
		float t = slider_thumb_x(m, it);
		if (cursor_x > t - 5 && cursor_x < t + 5 && cursor_y > r[1] - 2 && cursor_y < r[1] + 18)
			capture_item = it, capture_menu = m;
	} else if (is_click(key) && it->lb)
		lb_capture(m, it, key);
	if (!down)
		return 0;
	int in = contains(r, cursor_x, cursor_y), select = is_click(key) || key == K_ENTER;
	switch (it->type) {
	case ITEM_TYPE_LISTBOX:
		return lb_key(m, it, key, 0);
	case ITEM_TYPE_OWNERDRAW: // 0x40011d70: any key while focused
		return m->ui && UI_OwnerDrawKey(it->ownerdraw, key);
	case ITEM_TYPE_SLIDER: // 0x40012f30
		if (!it->focus || !it->cvar[0] || !in || !select || it->max == it->min)
			return 0;
		slider_set(m, it, cursor_x);
		return 1;
	case ITEM_TYPE_YESNO: // 0x400122b0
		if (!in || !it->focus || !it->cvar[0] || !select)
			return 0;
		Cvar_Set(it->cvar, Cvar_VariableValue(it->cvar) == 0 ? "1" : "0");
		return 1;
	case ITEM_TYPE_MULTI: { // 0x40012550: the next setting, wrapping (Mouse2 too)
		menu_multi_t *mu = it->multi;
		if (!mu || !in || !it->focus || !it->cvar[0] || !select)
			return 0;
		int cur = 0;
		for (int i = 0; i < mu->count; i++)
			if (mu->strdef ? !Q_stricmp(Cvar_VariableString(it->cvar), mu->str[i]) : mu->value[i] == Cvar_VariableValue(it->cvar)) {
				cur = i;
				break;
			}
		if (++cur >= mu->count)
			cur = 0;
		char v[64];
		if (mu->strdef)
			Cvar_Set(it->cvar, mu->str[cur]);
		else if ((float)(int)mu->value[cur] == mu->value[cur])
			snprintf(v, sizeof v, "%i", (int)mu->value[cur]), Cvar_Set(it->cvar, v);
		else
			snprintf(v, sizeof v, "%f", mu->value[cur]), Cvar_Set(it->cvar, v);
		return 1;
	}
	case ITEM_TYPE_BIND: // takes every key while focused (Escape too: no onESC over a bind item)
		if (in && (key == K_MOUSE1 || key == K_ENTER))
			waiting_key = 1, bind_item = it;
		return 1;
	}
	return 0;
}

static menu_item_t *focused_item(menu_t *m)
{
	menu_item_t *it = NULL;
	for (int i = 0; i < m->num_items; i++)
		if (m->items[i].focus)
			it = &m->items[i];
	return it;
}

// Menu_OverActiveItem (0x40018d70): a visible, not decorative item of a visible menu under the cursor
static int over_active_item(const menu_t *m, float x, float y)
{
	if (!m->visible || !contains(m->rect, x, y))
		return 0;
	for (int i = 0; i < m->num_items; i++) {
		const menu_item_t *it = &m->items[i];
		float r[4];
		item_rect(m, it, r);
		if (it->visible && !it->decoration && contains(r, x, y) && (it->type != ITEM_TYPE_TEXT || !it->text[0] || in_text(m, it, x, y)))
			return 1;
	}
	return 0;
}

static void menu_key(menu_t *m, int key, int down);

// Menus_HandleOOBClick (0x40013500): a click outside the focused menu goes to the open menu under it
static void oob_click(menu_t *m, int key, int down)
{
	if (down && m->oob_click) {
		if (m->on_close)
			UI_RunScript(m, NULL, m->on_close);
		m->focus = m->visible = 0;
	}
	for (int i = num_open - 1; i >= 0; i--)
		if (over_active_item(open_menus[i], cursor_x, cursor_y)) {
			for (int j = 0; j < num_open; j++)
				open_menus[j]->focus = 0;
			open_menus[i]->focus = open_menus[i]->visible = 1;
			mouse_over_all();
			menu_mouse_move(open_menus[i], cursor_x, cursor_y);
			menu_key(open_menus[i], key, down);
			return;
		}
}

// Menu_HandleKey (UI 0x400136b0)
static void menu_key(menu_t *m, int key, int down)
{
	static int in_oob;
	menu_mouse_move(m, cursor_x, cursor_y);
	if (waiting_key && down) {
		bind_key(bind_item, key);
		return;
	}
	if (editing && down) {
		if (!textfield_key(edit_menu, edit_item, key)) {
			editing = 0, edit_item = NULL;
			return;
		}
		if (!is_click(key))
			return;
		editing = 0, edit_item = NULL; // a click ends the editing and goes on
		mouse_over_all();
	}
	if (down && !m->popup && !contains(m->rect, cursor_x, cursor_y) && !in_oob && is_click(key)) {
		in_oob = 1;
		oob_click(m, key, down);
		in_oob = 0;
		return;
	}
	menu_item_t *it = focused_item(m);
	if (it && item_key(m, it, key, down)) {
		item_action(m, it);
		return;
	}
	if (!down)
		return;
	for (int i = 0; i < m->num_exec_keys; i++)
		if (m->exec_keys[i].key == key) {
			UI_RunScript(m, NULL, m->exec_keys[i].script);
			return;
		}
	float r[4];
	switch (key) {
	case K_TAB: case K_DOWNARROW: case K_RIGHTARROW: case K_KP_DOWNARROW: case K_MWHEELDOWN:
		cycle_focus(m, 1);
		break;
	case K_UPARROW: case K_LEFTARROW: case K_KP_UPARROW: case K_MWHEELUP:
		cycle_focus(m, -1);
		break;
	case K_ENTER: case K_KP_ENTER: case K_MOUSE3:
		if (is_editfield(it))
			start_editing(m, it);
		else if (it)
			item_action(m, it);
		break;
	case K_ESCAPE:
		if (m->on_esc)
			UI_RunScript(m, NULL, m->on_esc);
		break;
	case K_MOUSE1: case K_MOUSE2:
		if (!it)
			break;
		item_rect(m, it, r);
		if (is_editfield(it)) {
			if (contains(r, cursor_x, cursor_y))
				it->paint_offset = 0, start_editing(m, it);
		} else if (it->type == ITEM_TYPE_TEXT ? in_text(m, it, cursor_x, cursor_y) : contains(r, cursor_x, cursor_y))
			item_action(m, it);
		break;
	}
}

void UI_KeyEvent(int key, int down)
{
	menu_t *m = focused_menu();
	if (!m)
		return;
	if (key == K_ESCAPE && down) { // (0x4000d6f0) all closed unless a fullscreen menu is up: then its onESC
		int full = 0;
		for (int i = 0; i < num_open; i++)
			full |= open_menus[i]->visible && open_menus[i]->fullscreen;
		if (!full) {
			UI_CloseAll();
			return;
		}
	}
	menu_key(m, key, down);
}

// ---- event scripts (Item_RunScript and the UI's command list)

// Menu_ShowItemByName / Menu_FadeItemByName (0x40010450), by name or group. show 2/3: fade in/out
// (shown, fading)
static void show_items(menu_t *m, const char *name, int show)
{
	for (int i = 0; i < m->num_items; i++)
		if (!Q_stricmp(m->items[i].name, name) || (m->items[i].group[0] && !Q_stricmp(m->items[i].group, name))) {
			m->items[i].visible = show != 0;
			if (show > 1)
				m->items[i].fading = show == 2 ? 1 : -1;
		}
}

void UI_RunScript(menu_t *m, menu_item_t *it, const char *script)
{
	char cmd[256], a[256], b[256], c[256];
	const char *p = script;
	while (script_word(&p, cmd, sizeof cmd)) {
		if (!strcmp(cmd, ";"))
			continue;
#define ARG(x) (script_word(&p, x, sizeof x) != NULL)
		if (!Q_stricmp(cmd, "open") && ARG(a))
			UI_Open(a);
		else if (!Q_stricmp(cmd, "close") && ARG(a))
			UI_Close(a);
		else if ((!Q_stricmp(cmd, "ingameopen") || !Q_stricmp(cmd, "ingameclose")) && ARG(a)) {
			if (Cvar_VariableValue("cl_ingame") != 0) // only while in a game
				cmd[6] == 'o' ? (void)UI_Open(a) : UI_Close(a);
		} else if (!Q_stricmp(cmd, "show") && ARG(a))
			show_items(m, a, 1);
		else if (!Q_stricmp(cmd, "hide") && ARG(a))
			show_items(m, a, 0);
		else if ((!Q_stricmp(cmd, "fadein") || !Q_stricmp(cmd, "fadeout")) && ARG(a))
			show_items(m, a, cmd[4] == 'i' || cmd[4] == 'I' ? 2 : 3);
		else if (!Q_stricmp(cmd, "setcvar") && ARG(a) && ARG(b))
			Cvar_Set(a, b);
		else if (!Q_stricmp(cmd, "exec") && ARG(a)) {
			Cbuf_AddText(a);
			Cbuf_AddText(" ; ");
		} else if (!Q_stricmp(cmd, "scriptmenuresponse") && ARG(a))
			CL_ScriptMenuResponse(m->name, a);
		else if (!Q_stricmp(cmd, "conditionalopen") && ARG(a) && ARG(b) && ARG(c))
			UI_Open(Cvar_VariableValue(a) == 0 ? c : b);
		else if (!Q_stricmp(cmd, "setfocus") && ARG(a)) {
			for (int i = 0; i < m->num_items; i++)
				if (!Q_stricmp(m->items[i].name, a) && !m->items[i].decoration && !m->items[i].focus) {
					clear_focus(m);
					m->items[i].focus = 1;
					run_item(m, &m->items[i], m->items[i].on_focus);
					S_PlayLocal(item_focus_sound, SND_MENU); // (0x40010c90: not the item's own)
					break;
				}
		} else if (!Q_stricmp(cmd, "setitemcolor") && ARG(a) && ARG(b)) {
			float col[4];
			for (int k = 0; k < 4; k++)
				col[k] = ARG(c) ? (float)atof(c) : 0;
			for (int i = 0; i < m->num_items; i++)
				if (!Q_stricmp(m->items[i].name, a) || (m->items[i].group[0] && !Q_stricmp(m->items[i].group, a))) {
					float *out = !Q_stricmp(b, "backcolor") ? m->items[i].backcolor : !Q_stricmp(b, "forecolor") ? m->items[i].forecolor
						   : !Q_stricmp(b, "bordercolor") ? m->items[i].bordercolor : NULL;
					if (out)
						memcpy(out, col, sizeof col);
				}
		} else if (!Q_stricmp(cmd, "setbackground") && ARG(a)) {
			if (it)
				SDL_strlcpy(it->background, a, sizeof it->background);
		} else if (!Q_stricmp(cmd, "uiScript")) { // UI_RunMenuScript (0x4000a5f0): the name, and one
			// more word for the scripts that read one; the rest is the next commands (no ";" needed)
			char argv[2][256];
			int argc = 0;
			if (ARG(argv[0])) {
				argc = 1;
				static const char *const with_arg[] = {"ServerSort", "update", "orders", "voiceOrdersTeam", "voiceOrders", NULL};
				for (int i = 0; with_arg[i]; i++)
					if (!Q_stricmp(argv[0], with_arg[i]) && ARG(argv[1]))
						argc = 2;
			}
			if (argc && !UI_MenuScript(argc, argv))
				Com_Printf("unknown UI script %s\n", argv[0]);
		} else if ((!Q_stricmp(cmd, "execOnCvarStringValue") || !Q_stricmp(cmd, "execOnCvarIntValue") ||
			    !Q_stricmp(cmd, "execOnCvarFloatValue")) && ARG(a) && ARG(b) && ARG(c)) {
			// <cvar> <value> <command> (0x40010e00/ec0/f90): "command\n" appended when the cvar's
			// string equals, its atol does, or its value is within 1e-5 of atof(value)
			int eq = cmd[10] == 'S' || cmd[10] == 's' ? !Q_stricmp(Cvar_VariableString(a), b)
			       : cmd[10] == 'I' || cmd[10] == 'i' ? atol(Cvar_VariableString(a)) == atol(b)
								  : fabs(Cvar_VariableValue(a) - atof(b)) < 9.999999747378752e-06;
			if (eq) {
				Cbuf_AddText(c);
				Cbuf_AddText("\n");
			}
		} else if (!Q_stricmp(cmd, "play") && ARG(a)) // Script_Play 0x40011030: an alias of the "menu" set
			S_PlayLocal(a, SND_MENU);
		else if (!Q_stricmp(cmd, "getautoupdate")) { // (0x40011100, syscall 100: CL_GetAutoUpdate 0x4117e0)
			// the original ShellExecutes cl_updatefiles and quits; servers set it (setClientCvar, RotU's
			// patch lobby): ours leaves for the main menu and shows the link, opening nothing (the user)
			const char *url = Cvar_VariableString("cl_updatefiles");
			if (*url) {
				char msg[512];
				snprintf(msg, sizeof msg, "This server asks you to install a patch from %s", url);
				Com_Printf("%s\n", msg);
				Cvar_Set("com_errorMessage", msg);
				Cvar_Set("cl_updatefiles", "");
				Cbuf_AddText("disconnect\n");
			}
		} else {
			// transition, orbit, setcolor...: their arguments up to the ";"
			while (script_word(&p, a, sizeof a) && strcmp(a, ";"))
				;
		}
#undef ARG
	}
}

// Menu_SetFeederSelection (0x40016a10): the menu's list boxes fed by `feeder` select row
// `index` (0 also scrolls to the top), and the feeder hears of it
void Menu_SetFeederSelection(menu_t *m, float feeder, int index)
{
	if (!m && !(m = focused_menu()))
		return;
	for (int i = 0; i < m->num_items; i++) {
		menu_item_t *it = &m->items[i];
		if (it->special != feeder)
			continue;
		if (!index && it->lb)
			it->lb->cursor = it->lb->start = 0;
		it->cursor_pos = index;
		UI_FeederSelection(feeder, index);
	}
}

void UI_Init(void)
{
	static int loaded;
	if (loaded)
		return;
	loaded = 1;
	S_LoadAliases("menu", SND_MENU); // CL_InitUI
	UI_LoadMenus("ui_mp/menus.txt");
	UI_LoadMenus("ui_mp/ingame.txt");
	Cvar_Get("ui_multiplayer", "1", CVAR_ROM); // UI_Init (0x4000d6d4): the options' MP items
}

void UI_Draw(int realtime)
{
	ui_time = realtime;
	if (capture_item && capture_item->lb)
		lb_capture_frame();
	else if (capture_item) // a slider's drag (0x40012d30, run by Menu_PaintAll)
		slider_set(capture_menu, capture_item, cursor_x);
	UI_ServersFrame();
	if (!num_open)
		return;
	int from = 0; // (0x400189b0) from the topmost open fullscreen menu up
	for (int i = num_open - 1; i >= 0; i--)
		if (open_menus[i]->fullscreen) {
			from = i;
			break;
		}
	for (int i = from; i < num_open; i++)
		Menu_Paint(open_menus[i], NULL);
	if (UI_Active())
		R_DrawStretchPic(cursor_x - 16, cursor_y - 16, 32, 32, 0, 0, 1, 1, cursor_material, NULL);
}
