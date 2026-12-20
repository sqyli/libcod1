// libcod1 engine: message lines over the game. The engine keeps them in its console buffer: cells of
// (color << 8 | char) in lines of con_linewidth, and message windows (notify: game messages and
// the kill feed, bold: bold game messages) that each remember 8 lines with their show and hide
// times (Con_UpdateMessageWindowLine 0x408be0, CL_ConsolePrint_AddLine 0x408f80, the cgame's
// print syscalls 2/3/4). The windows draw bottom-up: a new line slides in over 250 ms, lines
// fade in over 250 ms and out over the last 500 (0x409920). Cell colors 0..7 are ^ colors; 10..12
// set the text's rgb, 13..15 an icon's, 16/17 its width/height in 32nds, 18 its material name.
// The chat lines are the cgame's own (CG 0x3002c920, drawn by 0x300150b0).
#include "con.h"
#include "bg.h"
#include "cg_hud.h"
#include "common.h"
#include "keys.h"
#include "localize.h"
#include "net.h"
#include "renderer.h"
#include "ui_menu.h"
#include <SDL3/SDL.h>
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#define CON_CELLS 0x10000
#define WIN_LINES 8
#define MINICON_LINES 100 // con_miniconlines' cap

typedef struct {
	int start[MINICON_LINES], end[MINICON_LINES], line[MINICON_LINES];
	int head, lines;		// lines: 8, the mini console's con_miniconlines
	int prefade;			// on a new line, this many of the oldest begin their fade out
	int scroll_ms, fadein_ms, fadeout_ms;
} msgwin_t;

static uint16_t text[CON_CELLS];
static int linewidth, totallines, current, x, prev_channel;
static msgwin_t windows[4]; // channel 1 (notify), 2 (bold), 0 the mini console (console prints), 3 subtitles

static int display; // the console's bottom line (scrolled back when below current)

// Con_CheckResize 0x408860: con_linewidth = vidWidth / 8 - 2 (from 640); a new width lays the
// newest lines out again and empties the message windows
static void check_resize(void)
{
	int w = R_ScreenWidth(), width = (w < 640 ? 640 : w) / 8 - 2;
	if (width == linewidth)
		return;
	int lines = CON_CELLS / width;
	static uint16_t old[CON_CELLS];
	memcpy(old, text, sizeof old);
	for (int i = 0; i < CON_CELLS; i++)
		text[i] = 7 << 8 | ' ';
	if (linewidth) {
		int n = lines < totallines ? lines : totallines, chars = width < linewidth ? width : linewidth;
		for (int i = 0; i < n; i++)
			for (int j = 0; j < chars; j++)
				text[(lines - 1 - i) * width + j] = old[((current - i + totallines) % totallines) * linewidth + j];
		for (int i = 0; i < 4; i++) {
			memset(windows[i].start, 0, sizeof windows[i].start); // (the mini console's too: 0x408860)
			memset(windows[i].end, 0, sizeof windows[i].end);
			windows[i].head = 0;
		}
	}
	linewidth = width;
	totallines = lines;
	current = display = lines - 1;
}

// con_miniconlines, at most 100 (set back if more: 0x408d70, 0x409eb0)
static int minicon_lines(void)
{
	cvar_t *c = Cvar_Get("con_miniconlines", "5", CVAR_ARCHIVE);
	if (c->integer > MINICON_LINES)
		Cvar_Set("con_miniconlines", "100");
	return c->integer < 1 ? 1 : c->integer > MINICON_LINES ? MINICON_LINES : c->integer;
}

static void init(void)
{
	if (linewidth)
		return;
	for (int i = 0; i < 2; i++)
		windows[i] = (msgwin_t){.lines = WIN_LINES, .prefade = 3, .scroll_ms = 250, .fadein_ms = 250, .fadeout_ms = 500};
	windows[2] = (msgwin_t){.lines = minicon_lines()}; // no scroll, no fades (0x408d70)
	windows[3] = windows[0]; // subtitles: as the game messages
	check_resize();
}

static uint16_t *cell(int line, int col)
{
	int i = (line % totallines) * linewidth + col;
	static uint16_t spill;
	return i < CON_CELLS ? &text[i] : &spill; // a long line runs into the next one, as the original
}

static void window_line(int now, int channel, int duration, int advance)
{
	if (channel < 0 || channel > 3)
		return;
	msgwin_t *w = &windows[channel == 3 ? 3 : channel ? channel - 1 : 2];
	w->start[w->head] = now;
	w->end[w->head] = now + duration;
	w->line[w->head] = current;
	if (!advance)
		return;
	w->head = (w->head + 1) % w->lines;
	for (int k = 0; k < w->prefade; k++) {
		int i = (w->head + k) % w->lines;
		if (w->end[i] - w->fadeout_ms > now) { // the whole life moves earlier
			w->start[i] += now + w->fadeout_ms - w->end[i];
			w->end[i] = now + w->fadeout_ms;
		}
	}
}

static void linefeed(int now, int duration, int channel)
{
	window_line(now, channel, duration, 1);
	x = 0;
	if (display == current)
		display++;
	current++;
	for (int i = 0; i < linewidth; i++)
		*cell(current, i) = 7 << 8 | ' ';
}

// visible characters (no ^ colors, newlines or returns)
static int visible_len(const char *s)
{
	int n = 0;
	while (*s) {
		int c = (unsigned char)*s++;
		if (c == '^' && *s && *s != '^' && *s >= '0' && *s <= '7')
			s++;
		else if (c != '\n' && c != '\r')
			n++;
	}
	return n;
}

// one line of text into the buffer, word-wrapped at width (game messages: wrapped into lines of
// even length); returns the color it ends in
static int add_line(int now, const char *s, int channel, int duration, int width, int color)
{
	if (width < 1 || width > linewidth)
		width = linewidth;
	int even = width;
	if (channel == 1 || channel == 2) {
		int n = visible_len(s);
		if (n > width)
			even = n / ((n + width - 1) / width);
	}
	if (channel != prev_channel && x > 0)
		linefeed(now, duration, prev_channel);
	int wrapped = 0;
	for (const unsigned char *p = (const unsigned char *)s; *p;) {
		if (p[0] == '^' && p[1] && p[1] != '^' && p[1] >= '0' && p[1] <= '7') {
			color = p[1] & 7;
			p += 2;
			continue;
		}
		int word = 0;
		while (word < width && p[word] > ' ')
			word++;
		if (word != width && x + word > width)
			linefeed(now, duration, channel), wrapped = 1;
		int c = *p++;
		if (c == '\n')
			linefeed(now, duration, channel);
		else if (c == '\r')
			x = 0;
		else if (x || c != ' ' || !wrapped) {
			*cell(current, x++) = (uint16_t)(color << 8 | c);
			if (x >= width || (x >= even && c == ' '))
				linefeed(now, duration, channel), wrapped = 1;
		}
	}
	if (x > 0 && channel)
		linefeed(now, duration, channel);
	prev_channel = channel;
	return color;
}

static int duration_ms(const char *cvar, const char *def)
{
	int ms = (int)lrintf(Cvar_Get(cvar, def, 0)->value * 1000.0f);
	return ms < 0 ? 0 : ms;
}

void Con_GameMessage(int now, int channel, const char *s)
{
	init();
	int duration = channel == 2 ? duration_ms("con_boldgamemessagetime", "8") : duration_ms("con_gamemessagetime", "5");
	int width = channel == 2 ? Cvar_Get("cg_gameBoldMessageWidth", "60", CVAR_ARCHIVE)->integer
				 : Cvar_Get("cg_gameMessageWidth", "70", CVAR_ARCHIVE)->integer;
	int color = 7;
	for (const char *nl; (nl = strchr(s, '\n'));) { // the cgame print syscalls (CL 0x401e3f) go line by line
		if (*s == '\n') {
			linefeed(now, duration, channel);
			s++;
		} else {
			char piece[4096];
			int n = nl - s < (int)sizeof piece ? (int)(nl - s) : (int)sizeof piece - 1;
			memcpy(piece, s, n);
			piece[n] = 0;
			color = add_line(now, piece, channel, duration, width, color);
			s = nl + 1;
		}
		if (!*s)
			return;
	}
	add_line(now, s, channel, duration, width, color);
}

// CL_AddDeathMessageText 0x409590: ^ colors dropped (fix: the original sign-extends the byte into the
// color, so a character from 0x80 gets color 0xff and shows "^/": docs/quirks.md)
static void put_text(const char *s, int color)
{
	for (; *s; s++)
		if (s[0] == '^' && s[1] && s[1] != '^' && s[1] >= '0' && s[1] <= '7')
			s++;
		else if (*s != '\n' && *s != '\r')
			*cell(current, x++) = (uint16_t)(color << 8 | (unsigned char)*s);
}

static void put_color(int base, const float rgb[3])
{
	for (int i = 0; i < 3; i++) {
		int v = (int)(rgb[i] * 255.0);
		*cell(current, x++) = (uint16_t)((base + i) << 8 | (v < 0 ? 0 : v > 255 ? 255 : v));
	}
}

// a sound alias' subtitle (syscall 5, 0x401d00): localized, into window 3 for its time (0: 5 s),
// wrapped at cg_subtitleWidth; cl_noprint keeps it out
void Con_Subtitle(int now, const char *text, int duration, int width)
{
	init();
	if (Cvar_VariableIntegerValue("cl_noprint"))
		return;
	duration = !duration ? 5000 : duration < 0 ? 0 : duration;
	// a reference translated (cl_languagetranslate); one that isn't shows nothing, or with
	// cl_languagewarnings a warning (an error with ..aserrors) and the text marked UNLOCALIZED
	// ponytail: a plain key (SEH_LocalizeTextMessage's 0x14 runs not looked at)
	const char *t = text;
	char marked[1100];
	if (Cvar_Get("cl_languagetranslate", "1", 0)->integer && text[0] && text[1] && !(t = Loc_Find(text))) {
		if (!Cvar_Get("cl_languagewarnings", "0", 0)->integer)
			return;
		if (Cvar_Get("cl_languagewarningsaserrors", "0", 0)->integer)
			Com_Error("Could not translate subtitle text: \"%s\"", text);
		Com_Printf("^3WARNING: Could not translate subtitle text: \"%s\"\n", text);
		snprintf(marked, sizeof marked, "^1UNLOCALIZED(^7%s^1)^7", text);
		t = marked;
	}
	add_line(now, t, 3, duration, width, 7);
}

void Con_DeathMessage(int now, const char *attacker, const float acolor[3], const char *victim, const float vcolor[3],
		      const char *icon, float icon_w, float icon_h, const float icolor[3])
{
	init();
	int duration = duration_ms("con_gamemessagetime", "5");
	if (x > 0)
		linefeed(now, duration, prev_channel);
	if (*attacker) {
		put_color(10, acolor);
		put_text(attacker, 7);
		put_text(" ", 7);
	}
	put_color(13, icolor);
	*cell(current, x++) = (uint16_t)(0x1000 | (uint16_t)(int)(icon_w * 32.0));
	*cell(current, x++) = (uint16_t)(0x1100 | (uint16_t)(int)(icon_h * 32.0));
	put_text(icon, 18);
	put_text(" ", 7);
	put_color(10, vcolor);
	put_text(victim, 7);
	linefeed(now, duration, 1);
	prev_channel = 1;
}

// ---- drawing (RE_Text_ConsolePaint 0x4dfa60 and its helpers 0x4df5b0, 0x4df750)

// the text up to the next icon as a string with ^ colors (rgb cells go to col, trailing blanks
// cut); *icon set when an icon follows. Moves *p and *n past it (*p NULL at the line's end).
static void cells_text(const uint16_t **p, int *n, char *out, float col[4], int *icon)
{
	int count = *n > 1023 ? 1023 : *n, cur = 7, o = 0, blanks = -1, i;
	*icon = 0;
	for (i = 0; i < count && o < 1020; i++) {
		int hi = (*p)[i] >> 8, lo = (*p)[i] & 255;
		if (hi != cur) {
			if (hi == 13 || hi == 16 || hi == 17 || hi == 18) {
				*icon = 1;
				break;
			}
			if (hi >= 10 && hi <= 12) {
				col[hi - 10] = lo * (1.0f / 255);
				continue;
			}
			out[o++] = '^';
			out[o++] = (char)(hi + '0');
			cur = hi;
		}
		if (lo != ' ')
			blanks = -1;
		else if (blanks < 0)
			blanks = o;
		out[o++] = (char)lo;
	}
	out[o] = 0;
	if (blanks >= 0)
		out[blanks] = 0;
	*n -= i;
	*p = i == count ? NULL : *p + i;
}

// an icon's color, size (scale * 48 by default) and material; moves *p and *n past it
static void cells_icon(const uint16_t **p, int *n, float scale, float *w, float *h, char *material, float col[4])
{
	int i = 0, k = 0;
	*w = *h = scale * 48.0f;
	material[0] = 0;
	for (; i < *n; i++) {
		int hi = (*p)[i] >> 8, lo = (*p)[i] & 255;
		if (hi >= 13 && hi <= 15)
			col[hi - 13] = lo * (1.0f / 255);
		else if (hi == 16)
			*w = (float)(lo * 0.03125 * *w);
		else if (hi == 17)
			*h = (float)(lo * 0.03125 * *h);
		else if (hi == 18) {
			for (; lo && i < *n - 1 && k < 63; lo = (*p)[++i] & 255) {
				material[k++] = (char)lo;
				if ((*p)[i + 1] >> 8 != 18) {
					i++;
					break;
				}
			}
			break;
		} else
			break;
	}
	material[k] = 0;
	*n -= i;
	*p += i;
}

static float line_width(const uint16_t *p, int font, float scale)
{
	int n = linewidth, icon;
	float col[4] = {1, 1, 1, 1}, sum = 0, w, h;
	char s[1024], material[64];
	while (p) {
		cells_text(&p, &n, s, col, &icon);
		if (s[0])
			sum += (int)R_TextWidth(font, scale, s);
		if (icon) {
			cells_icon(&p, &n, scale, &w, &h, material, col);
			sum += w;
		}
	}
	return (int)sum;
}

// Con_DrawStringOnHUD 0x409870: white at alpha, font 0 at 0.25 (bold, centered: font 4 at 1/3)
static void draw_line(int px, int py, float alpha, int centered, const uint16_t *p)
{
	float scale = centered ? 1.0f / 3 : 0.25f, col[4] = {1, 1, 1, alpha}, acc = 0, w, h;
	int font = Menu_Font(centered ? 4 : 0, scale), n = linewidth, icon;
	if (centered)
		px -= (int)line_width(p, font, scale) / 2;
	float fx = (float)px, fy = (float)(py + 12);
	char s[1024], material[64];
	while (p) {
		cells_text(&p, &n, s, col, &icon);
		if (s[0]) {
			R_DrawText(fx + acc, fy, font, scale, col, s, 3);
			if (icon)
				acc += (int)R_TextWidth(font, scale, s);
		}
		if (icon) {
			cells_icon(&p, &n, scale, &w, &h, material, col);
			R_DrawStretchPic(fx + acc, fy - (scale * 38.4f + h) * 0.5f, w, h, 0, 0, 1, 1, material, col);
			acc += w;
		}
	}
}

// Con_DrawMessageWindowBottomUp 0x409920: y is the bottom; lines in their first scroll_ms push the
// window down by what is left of their slide
static void draw_window(int now, msgwin_t *w, int px, int py, float alpha, int centered)
{
	int line_h = centered ? 16 : 12;
	for (int k = 0; k < WIN_LINES; k++) {
		int i = (w->head + k) % WIN_LINES, age = now - w->start[i];
		if (!w->start[i])
			continue;
		if (w->start[i] > now)
			w->start[i] = 0;
		else if (age < w->scroll_ms) // x87: 53-bit, the product stored as a float, then rounded
			py += (int)lrint((double)(float)((1.0 - (double)age / w->scroll_ms) * line_h) + 0x1p-30);
	}
	for (int k = WIN_LINES - 1; k >= 0; k--) {
		int i = (w->head + k) % WIN_LINES;
		if (!w->start[i])
			continue;
		if (now - w->end[i] >= 0) {
			w->start[i] = 0;
			continue;
		}
		int age = now - w->start[i], left = w->end[i] - now;
		float a = age < w->fadein_ms ? (float)(age * (double)alpha / w->fadein_ms)
			  : left < w->fadeout_ms ? (float)(left * (double)alpha / w->fadeout_ms)
						 : alpha;
		py -= line_h;
		draw_line(px, py, a, centered, cell(w->line[i], 0));
	}
}

// the mini console (0x409ad0 mode 0, syscall 0x1c from CG 0x300179f0 at 2, 4): its lines oldest
// first, top down, 12 apart; con_minicon > 0 shows it, or developer unless con_minicon < 0
static void draw_minicon(int now, float alpha)
{
	int on = Cvar_Get("con_minicon", "0", CVAR_ARCHIVE)->integer;
	if (on < 0 || (!on && !Cvar_VariableIntegerValue("developer")))
		return;
	msgwin_t *w = &windows[2];
	w->lines = minicon_lines(); // as the original: the ring's size changes under it
	w->head %= w->lines;
	int py = 4;
	for (int k = 0; k < w->lines; k++) {
		int i = (w->head + k) % w->lines;
		if (!w->start[i])
			continue;
		if (w->start[i] > now) {
			w->start[i] = 0;
			continue;
		}
		if (w->end[i] < now) // gone (no scroll_ms: no slide)
			continue;
		draw_line(2, py, alpha, 0, cell(w->line[i], 0));
		py += 12;
	}
}

void Con_DrawMessages(int now)
{
	if (!linewidth)
		return;
	float alpha = Cvar_Get("cg_hudAlpha", "1.0", CVAR_ARCHIVE)->value;
	// CG 0x30017880: above the compass (cg_hudCompassSize grows it upwards); 0x30017940: bold
	float compass = Cvar_Get("cg_hudCompassSize", "1.0", CVAR_ARCHIVE)->value;
	R_Set2DAnchor(R_HudAnchor(6, 0)); // a wide window: the game messages on its left, bold ones centered
	draw_window(now, &windows[0], 6, (int)lrintf((345.0f - (compass - 1.0f) * 160.0f) + 12.0f), alpha, 0);
	R_Set2DAnchor(1);
	draw_window(now, &windows[1], 320, 180, alpha, 1);
	if (Cvar_Get("cg_subtitles", "1", CVAR_ARCHIVE)->integer) { // CG 0x30017a80: syscall 0x1d at 135, 425
		R_Set2DAnchor(1);
		draw_window(now, &windows[3], 135, 425, alpha, 0);
	}
	R_Set2DAnchor(R_HudAnchor(2, 0));
	draw_minicon(now, alpha);
	R_Set2DAnchor(1);
}

const char *Con_Line(int back)
{
	static char s[1024];
	const uint16_t *p = cell(current - back, 0);
	int n = linewidth, icon;
	float col[4];
	cells_text(&p, &n, s, col, &icon);
	return s;
}

// ---- the cgame's chat lines (CG_AddToChat 0x3002c920, drawn by 0x300150b0): top left, up to
// cg_chatHeight (at most 8) lines of 90 characters for cg_chatTime ms, the last 200 ms fading

#define CHAT_LINES 8
#define CHAT_WIDTH 90
static char chat[CHAT_LINES][271];
static int chat_time[CHAT_LINES], chat_pos, chat_last;

static int chat_height(void)
{
	int h = Cvar_Get("cg_chatHeight", "8", CVAR_ARCHIVE)->integer;
	return h > CHAT_LINES ? CHAT_LINES : h;
}

void CG_AddChat(int time, const char *s)
{
	int h = chat_height();
	if (h < 1 || Cvar_Get("cg_chatTime", "12000", CVAR_ARCHIVE)->integer < 1) {
		chat_pos = chat_last = 0;
		return;
	}
	char *o = chat[chat_pos % h], *line = o, *space = NULL, color = '7';
	int len = 0;
	for (; *s; ) {
		if (len >= CHAT_WIDTH || o - line > 266) { // at the last blank, else here; the color goes on
			// (the length guard is ours: the original runs past the line on many color codes)
			if (space) {
				s -= o - space - 1;
				o = space;
			}
			*o = 0;
			len = 0;
			chat_time[chat_pos % h] = time;
			chat_pos++;
			line = chat[chat_pos % h];
			line[0] = '^', line[1] = color;
			o = line + 2;
			space = NULL;
		}
		if (s[0] == '^' && s[1] && s[1] != '^' && s[1] >= '0' && s[1] <= '7') {
			*o++ = '^', *o++ = color = s[1];
			s += 2;
		} else {
			if (*s == ' ')
				space = o;
			*o++ = *s++;
			len++;
		}
	}
	*o = 0;
	chat_time[chat_pos % h] = time;
	chat_pos++;
	if (chat_pos - chat_last > h)
		chat_last = chat_pos - h;
}

void CG_DrawChat(int time)
{
	int h = chat_height(), client = CL_ClientNum();
	if (h < 1 || chat_last == chat_pos)
		return;
	cvar_t *chat_ms = Cvar_Get("cg_chatTime", "12000", CVAR_ARCHIVE);
	if (time - chat_time[chat_last % h] > chat_ms->integer) // one a frame
		chat_last++;
	if (!*CL_ClientName(client))
		return;
	float scale = 0.208333f, team[4], c[4]; // 0x3e555555
	int font = Menu_Font(0, scale);
	CG_TeamColor(CL_ClientTeam(client), team);
	R_Set2DAnchor(R_HudAnchor(0, 0)); // top left
	for (int i = chat_pos - 1; i >= chat_last; i--) {
		const char *s = chat[i % h];
		float alpha = chat_ms->value - (float)(time - chat_time[i % h]);
		if (alpha <= 200) {
			alpha *= 0.005f;
			if (alpha <= 0)
				continue;
		} else
			alpha = 1;
		float y = (float)((i - chat_pos) * 10 + 93), tx = 8;
		c[0] = team[0] * 0.25f, c[1] = team[1] * 0.25f, c[2] = team[2] * 0.25f, c[3] = alpha * 0.6f;
		R_DrawStretchPic(0, (float)((i - chat_pos) * 10 + 84), (float)((int)R_TextWidth(font, scale, s) + 24), 10, 0, 0, 1, 1,
				 "hudColorBar", c);
		const char *rest = strstr(s, "^7");
		if (rest && rest != s) { // the name before the first ^7 in the team's color
			char name[271];
			snprintf(name, sizeof name, "%.*s", (int)(rest - s), s);
			c[0] = team[0], c[1] = team[1], c[2] = team[2], c[3] = alpha;
			R_DrawText(8, y, font, scale, c, name, 3);
			tx = (int)R_TextWidth(font, scale, name) + 8.0f;
			s = rest;
		}
		c[0] = c[1] = c[2] = 1, c[3] = alpha;
		R_DrawText(tx, y, font, scale, c, s, 3);
	}
	R_Set2DAnchor(1);
}

// ---- the kill feed (CG_Obituary 0x3001d6c0, event 201): "attacker [icon] victim" in team colors

void CG_Obituary(int now, int target, int attacker, int parm)
{
	static const struct {
		int mod;
		const char *icon;
	} mod_icons[] = {{7, "killIconMelee"}, {8, "killIconHeadShot"}, {16, "killIconDrown"}, {17, "killIconSlime"},
			 {19, "killIconCrush"}, {21, "killIconFalling"}, {22, "killIconSuicide"}, {23, "killIconDied"}};
	const char *icon = "killIconDied";
	float w = 1.4f;
	int mod = 0;
	if (parm & 0x80)
		mod = parm & 0x7f;
	else if (parm < bg_num_weapons && bg_weapons[parm].kill_icon[0]) {
		icon = bg_weapons[parm].kill_icon;
		if (bg_weapons[parm].wide_kill_icon)
			w = 2.8f;
	}
	for (int i = 0; i < (int)(sizeof mod_icons / sizeof *mod_icons); i++)
		if (mod_icons[i].mod == mod)
			icon = mod_icons[i].icon, w = 1.4f;
	if (target < 0 || target >= MAX_CLIENTS || !*CL_ClientName(target) || !*CL_ClientName(CL_ClientNum()))
		return;
	char victim[40], killer[40] = "";
	float vcolor[4], kcolor[4] = {1, 1, 1, 1}, white[4] = {1, 1, 1, 1};
	snprintf(victim, sizeof victim, "%s^7", CL_ClientName(target));
	CG_TeamColor(CL_ClientTeam(target), vcolor);
	if (attacker >= 0 && attacker < MAX_CLIENTS) {
		if (!*CL_ClientName(attacker))
			return;
		snprintf(killer, sizeof killer, "%s^7", CL_ClientName(attacker));
		CG_TeamColor(CL_ClientTeam(attacker), kcolor);
	}
	if (attacker == target)
		killer[0] = 0;
	// ponytail: the original tests the predicted playerstate's clientNum (the followed player's
	// when spectating); ours is our own
	if (attacker != target && attacker == CL_ClientNum()) {
		int mate = CL_ClientTeam(attacker) && CL_ClientTeam(attacker) == CL_ClientTeam(target);
		char msg[128];
		if (mate)
			snprintf(msg, sizeof msg, "CGAME_YOUKILLED\x15^1%%s^7 %s\x14" "CGAME_TEAMMATE", victim);
		else
			snprintf(msg, sizeof msg, "CGAME_YOUKILLED\x15%s", victim);
		CG_CenterPrint(CL_ServerTime(), msg, 400, 9.6f, 1);
	}
	Con_DeathMessage(now, killer, kcolor, victim, vcolor, icon, w, 1.4f, white);
}

// ---- center prints (CG_CenterPrint 0x300159e0, drawn by 0x30015b40): localized, broken at the
// first blank after 75 characters, shown 2 s plus cg_centertime and faded over its last 100 ms
// (0x30019a30); a lower priority doesn't replace one still showing

static char cp_text[1024];
static int cp_time, cp_priority, cp_y, cp_charw, cp_lines;

void CG_CenterPrint(int time, const char *s, int y, float charw, int priority)
{
	if (cp_time && priority < cp_priority)
		return;
	SDL_strlcpy(cp_text, Key_InsertBindings(Loc_Message(s)), sizeof cp_text);
	cp_priority = priority;
	for (int col = 0, wrap = 0, i = 0; cp_text[i]; i++) { // ponytail: bytes, the original reads characters (syscall 0x3b)
		if (cp_text[i] == '\n') {
			col = wrap = 0;
			continue;
		}
		if (++col >= 75)
			wrap = 1;
		if (wrap && cp_text[i] == ' ')
			cp_text[i] = '\n', col = wrap = 0;
	}
	cp_time = time + 2000;
	cp_y = y, cp_charw = (int)charw;
	cp_lines = 1;
	for (const char *p = cp_text; *p; p++)
		if (*p == '\n')
			cp_lines++;
		else if (p[0] == '\\' && p[1] == 'n')
			cp_lines++, p++;
}

void CG_ClearCenterPrint(void) { cp_time = cp_priority = 0; }
void CG_ClearChat(void) { memset(chat_time, 0, sizeof chat_time), chat_pos = chat_last = 0; }

const char *CG_CenterPrintText(void)
{
	return cp_text;
}

void CG_DrawCenterPrint(int time)
{
	if (!cp_time)
		return;
	int total = (int)(Cvar_Get("cg_centertime", "5", CVAR_CHEAT)->value * 1000);
	int left = total - (time - cp_time);
	if (left <= 0 || time < cp_time - 2000 - total) { // over (or the clock went back: a new map)
		cp_time = cp_priority = 0;
		return;
	}
	float scale = cp_charw * 0.03125f, col[4] = {1, 1, 1, (left < 100 ? left * 0.01f : 1) *
				   Cvar_Get("cg_hudAlpha", "1.0", CVAR_ARCHIVE)->value};
	int font = Menu_Font(0, scale);
	float h = (float)(int)R_TextHeight(font, scale), y = cp_y - h * 0.5f * cp_lines - h;
	for (const char *p = cp_text;;) {
		char line[76];
		int n = 0;
		while (p[n] && p[n] != '\n' && n < 75)
			line[n] = p[n], n++;
		line[n] = 0;
		R_DrawText((640 - (float)(int)R_TextWidth(font, scale, line)) * 0.5f, y, font, scale, col, line, 3);
		y += h * 1.2f;
		p = strchr(p, '\n');
		if (!p)
			return;
		p++;
	}
}

// ---- the console: printing (CL_ConsolePrint 0x409190, channel 0), the drop-down (toggle 0x4083a0,
// Con_RunConsole 0x40a260, Con_DrawSolidConsole 0x409f30), its edit line (field_t 0x142f640,
// Field_* 0x40c500..0x40ce80) and keys (Console_Key 0x40d050). It draws in pixels over the whole
// window (SCR_AdjustFrom640 without our 4:3 fit): 8x16 cells of the console font, the field
// measured and drawn in the same fixed cells.

typedef struct {
	int cursor, scroll, drawlen; // drawlen: characters shown from scroll
	int width; // the chat's: 640-unit pixels in font 0 at 1/3; 0: the console's fixed cells
	char buf[256];
} field_t;

#define HISTORY 32
static field_t field, history[HISTORY];
static int history_line, next_history_line, console_open;
int key_overstrike; // key_overstrikeMode: the console, the chat and the UI's edit fields share it
static float frac; // con.displayFrac
static const float white[4] = {1, 1, 1, 1};

void Con_Print(const char *s)
{
	cvar_t *noprint = Cvar_Find("cl_noprint");
	if (noprint && noprint->integer)
		return;
	init();
	// (0x409190 channel 0: the mini console keeps each line con_minicontime s)
	add_line(CL_RealTime(), s, 0, duration_ms("con_minicontime", "4"), 0, 7);
}

int Con_IsOpen(void) { return console_open; }

const char *Con_FieldText(int *cursor)
{
	if (cursor)
		*cursor = field.cursor;
	return field.buf;
}

int Con_Scrolled(void) { return current - display; }

static void field_clear(field_t *f)
{
	int w = f->width;
	memset(f, 0, sizeof *f);
	f->drawlen = 256;
	f->width = w;
}

// R_TextWidth 0x4df310 of the visible characters up to max, truncated: in the console's fixed
// cells, or font 0 at 1/3 for the chat
static int field_width(const field_t *f, const char *s, int max)
{
	char t[256];
	int n = 0, k = 0;
	for (; *s && (max < 1 || n < max) && k < 254; s++) {
		if (*s == '^' && s[1] && s[1] != '^' && s[1] >= '0' && s[1] <= '7')
			t[k++] = *s++;
		else
			n++;
		t[k++] = *s;
	}
	t[k] = 0;
	if (f->width)
		return (int)R_TextWidth(Menu_Font(0, 1.0f / 3), 1.0f / 3, t);
	return (int)(n * 8 * (640.0f / R_ScreenWidth()));
}

// Field_AdjustScroll 0x40c660: keep the cursor inside vidWidth - 32 pixels
static void field_adjust(field_t *f)
{
	float w = (float)R_ScreenWidth(), limit = f->width ? f->width : (w - 32) * (640.0f / w);
	if (field_width(f, f->buf, 0) < limit) {
		f->scroll = 0;
		f->drawlen = (int)strlen(f->buf);
		return;
	}
	if (limit > 0)
		while (f->scroll > 0 && field_width(f, f->buf + f->scroll - 1, 0) < limit)
			f->scroll--;
	for (;;) {
		int d = field_width(f, f->buf + f->scroll, 0) - field_width(f, f->buf + f->cursor, 0);
		if (d < 0 && f->scroll) {
			f->scroll--;
			continue;
		}
		if (d >= limit) {
			f->scroll++;
			continue;
		}
		break;
	}
	int len = (int)strlen(f->buf + f->scroll);
	float d = 0;
	f->drawlen = f->cursor - f->scroll;
	while (d < limit && f->drawlen < len) {
		d = (float)field_width(f, f->buf + f->scroll, f->drawlen + 1);
		if (d < limit)
			f->drawlen++;
	}
}

static void field_char(field_t *f, int ch);

static void field_paste(field_t *f) // 0x40c870: the clipboard through the char events
{
	char *s = SDL_GetClipboardText();
	for (char *p = s; p && *p; p++)
		field_char(f, (unsigned char)*p);
	SDL_free(s);
}

// Field_CharEvent 0x40ca70: ^V paste, ^C clear, ^H backspace, ^A home, ^E end, insert/overstrike
static void field_char(field_t *f, int ch)
{
	int len = (int)strlen(f->buf);
	if (ch == 'v' - 'a' + 1) {
		field_paste(f);
	} else if (ch == 'c' - 'a' + 1) {
		field_clear(f);
	} else if (ch == 'h' - 'a' + 1) {
		if (f->cursor > 0) {
			memmove(f->buf + f->cursor - 1, f->buf + f->cursor, len - f->cursor + 1);
			f->cursor--;
		}
	} else if (ch == 'a' - 'a' + 1) {
		f->cursor = f->scroll = 0;
		return;
	} else if (ch == 'e' - 'a' + 1) {
		f->cursor = len;
	} else if (ch < 32) {
		return;
	} else {
		if (!key_overstrike) {
			if (len == 255)
				return;
			memmove(f->buf + f->cursor + 1, f->buf + f->cursor, len - f->cursor + 1);
		} else if (f->cursor == 255) {
			return;
		}
		f->buf[f->cursor++] = (char)ch;
		if (f->cursor == len + 1)
			f->buf[f->cursor] = 0;
	}
	field_adjust(f);
}

// Field_KeyDownEvent 0x40c8c0
static void field_key(field_t *f, int key)
{
	int len = (int)strlen(f->buf), ctrl = Key_IsDown(K_CTRL);
	if ((key == K_INS || key == K_KP_INS) && Key_IsDown(K_SHIFT)) {
		field_paste(f);
	} else if (key == K_DEL) {
		if (f->cursor < len)
			memmove(f->buf + f->cursor, f->buf + f->cursor + 1, len - f->cursor);
	} else if (key == K_RIGHTARROW) {
		if (f->cursor < len)
			f->cursor++;
		if (ctrl && f->cursor < len) {
			while (isalnum((unsigned char)f->buf[f->cursor]) && ++f->cursor < len)
				;
			while (f->cursor < len && !isalnum((unsigned char)f->buf[f->cursor]))
				f->cursor++;
		}
	} else if (key == K_LEFTARROW) {
		if (f->cursor > 0)
			f->cursor--;
		if (ctrl)
			while (f->cursor > 0 && isalnum((unsigned char)f->buf[f->cursor - 1]))
				f->cursor--;
		if (f->cursor < f->scroll)
			f->scroll = f->cursor;
	} else if (key == K_HOME || (key == 'a' && ctrl)) {
		f->cursor = 0;
	} else if (key == K_END || (key == 'e' && ctrl)) {
		f->cursor = len;
	} else if (key == K_INS) {
		key_overstrike = !key_overstrike;
	}
	field_adjust(f);
}

// tab completion (0x40ce80, Q3's Field_CompleteCommand): commands then cvars by prefix; one match
// completes with a blank (or the rest of the line), several complete their common prefix and list
static const char *completion;
static char shortest[1024];
static int matches;

static void find_matches(const char *s)
{
	if (Q_stricmpn(s, completion, (int)strlen(completion)))
		return;
	if (++matches == 1) {
		SDL_strlcpy(shortest, s, sizeof shortest);
		return;
	}
	int i = 0;
	while (s[i] && tolower((unsigned char)shortest[i]) == tolower((unsigned char)s[i]))
		i++;
	shortest[i] = 0;
}

static void print_matches(const char *s)
{
	if (!Q_stricmpn(s, shortest, (int)strlen(shortest)))
		Com_Printf("    %s\n", s);
}

static void concat_remaining(const char *src, const char *start) // 0x40ce30, keyConcatArgs 0x40cc60
{
	const char *str = strstr(src, start);
	if (str) {
		SDL_strlcat(field.buf, str + strlen(start), sizeof field.buf);
		return;
	}
	for (int i = 1; i < Cmd_Argc(); i++) {
		SDL_strlcat(field.buf, " ", sizeof field.buf);
		const char *a = Cmd_Argv(i);
		int quote = strchr(a, ' ') != NULL;
		if (quote)
			SDL_strlcat(field.buf, "\"", sizeof field.buf);
		SDL_strlcat(field.buf, a, sizeof field.buf);
		if (quote)
			SDL_strlcat(field.buf, "\"", sizeof field.buf);
	}
}

static void complete_command(void)
{
	char line[256];
	SDL_strlcpy(line, field.buf, sizeof line);
	Cmd_TokenizeString(line);
	completion = Cmd_Argc() ? Cmd_Argv(0) : "";
	if (*completion == '\\' || *completion == '/')
		completion++;
	matches = 0;
	shortest[0] = 0;
	if (!*completion)
		return;
	Cmd_CommandCompletion(find_matches);
	Cvar_CommandCompletion(find_matches);
	if (!matches)
		return;
	field.buf[0] = '\\';
	SDL_strlcpy(field.buf + 1, shortest, sizeof field.buf - 1);
	if (matches == 1) {
		if (Cmd_Argc() == 1)
			SDL_strlcat(field.buf, " ", sizeof field.buf);
		else
			concat_remaining(line, completion);
		field.cursor = (int)strlen(field.buf);
		field_adjust(&field);
		return;
	}
	field.cursor = (int)strlen(field.buf);
	concat_remaining(line, completion);
	field_adjust(&field);
	Com_Printf("]%s\n", field.buf);
	Cmd_CommandCompletion(print_matches);
	Cvar_CommandCompletion(print_matches);
}

static void page_up(void) // 0x40a330
{
	display -= 2;
	if (current - display >= totallines)
		display = current - totallines + 1;
}

static void page_down(void) // 0x40a360
{
	display += 2;
	if (display > current)
		display = current;
}

static void history_recall(void)
{
	field = history[history_line % HISTORY];
	field_adjust(&field);
}

void Con_Key(int key, int active)
{
	int ctrl = Key_IsDown(K_CTRL), shift = Key_IsDown(K_SHIFT);
	if (key == 'l' && ctrl) {
		Cbuf_AddText("clear\n");
		return;
	}
	if (key == K_ENTER || key == K_KP_ENTER) {
		// not in a game: a line without a slash is a command too
		if (!active && field.buf[0] != '\\' && field.buf[0] != '/') {
			char t[sizeof field.buf];
			SDL_strlcpy(t, field.buf, sizeof t);
			field.buf[0] = '\\';
			SDL_strlcpy(field.buf + 1, t, sizeof field.buf - 1);
			field.cursor++;
		}
		Com_Printf("]%s\n", field.buf);
		if (field.buf[0] == '\\' || field.buf[0] == '/') {
			Cbuf_AddText(field.buf + 1);
		} else {
			if (!field.buf[0])
				return; // empty lines just scroll
			Cbuf_AddText("cmd say ");
			Cbuf_AddText(field.buf);
		}
		Cbuf_AddText("\n");
		history[next_history_line % HISTORY] = field;
		history_line = ++next_history_line;
		field_clear(&field);
		return;
	}
	if (key == K_TAB) {
		complete_command();
		return;
	}
	if (key == K_UPARROW || key == K_KP_UPARROW || (key == K_MWHEELUP && shift) || (key == 'p' && ctrl)) {
		if (next_history_line - history_line < HISTORY && history_line > 0)
			history_line--;
		history_recall();
		return;
	}
	if (key == K_DOWNARROW || key == K_KP_DOWNARROW || (key == K_MWHEELDOWN && shift) || (key == 'n' && ctrl)) {
		if (history_line == next_history_line)
			return;
		history_line++;
		history_recall();
		return;
	}
	if (key == K_PGUP || key == K_MWHEELUP) {
		for (int i = key == K_MWHEELUP && ctrl ? 3 : 1; i > 0; i--)
			page_up();
	} else if (key == K_PGDN || key == K_MWHEELDOWN) {
		for (int i = key == K_MWHEELDOWN && ctrl ? 3 : 1; i > 0; i--)
			page_down();
	} else if (key == K_HOME && ctrl) { // Con_Top 0x40a380 (past current when the buffer never wrapped: a quirk)
		display = totallines;
		if (current - totallines >= totallines)
			display = current - totallines + 1;
	} else if (key == K_END && ctrl) {
		display = current;
	} else {
		field_key(&field, key);
	}
}

// ---- chat input (KEYCATCH_MESSAGE: messagemode 0x408440, messagemode2 0x4084b0, messagemode3
// 0x408520, Message_Key 0x40d380, drawn for the cgame's syscall 0x1e by 0x409d80)

static field_t msg;
static int chat_open, chat_team, chat_target = -1;

int Con_ChatOpen(void) { return chat_open; }

const char *Con_ChatText(void) { return chat_open ? msg.buf : NULL; }

static void open_chat(int team, int width)
{
	field_clear(&msg);
	msg.width = width;
	chat_team = team;
	chat_open ^= 1; // the original toggles the catcher bit
}

static void messagemode_f(void) { chat_target = -1, open_chat(0, 588); }

static void messagemode2_f(void) { chat_target = -1, open_chat(1, 543); }

// a tell to the player under the crosshair (CG_CrosshairPlayer, cgame export 4); nobody: closed
static void messagemode3_f(void)
{
	int c = CG_CrosshairPlayer();
	chat_target = c >= 0 && c < 64 ? c : -1;
	if (chat_target >= 0)
		open_chat(0, 588);
}

void Con_ChatKey(int key)
{
	if (key != K_ESCAPE && key != K_ENTER && key != K_KP_ENTER) {
		field_key(&msg, key);
		return;
	}
	if (key != K_ESCAPE && msg.buf[0] && CL_ServerTime() > 0) {
		char cmd[1024];
		if (chat_target >= 0)
			snprintf(cmd, sizeof cmd, "tell %i \"\x15%s\"\n", chat_target, msg.buf);
		else
			snprintf(cmd, sizeof cmd, chat_team ? "say_team \"\x15%s\"\n" : "say \"\x15%s\"\n", msg.buf);
		CL_AddReliableCommand(cmd);
	}
	chat_open = 0;
	field_clear(&msg);
}

// 0x409d80: "Say:" / "Say Team:" at (8, y + 16), the field after it (Field_Draw 0x40c500 with a
// proportional font: cursor '|', '_' in key_overstrike mode)
void Con_DrawChatField(int y)
{
	if (!chat_open)
		return;
	char prompt[256];
	float scale = 1.0f / 3;
	int font = Menu_Font(0, scale);
	snprintf(prompt, sizeof prompt, "%s:", Loc_String(chat_team ? "EXE_SAYTEAM" : "EXE_SAY"));
	R_Set2DAnchor(R_HudAnchor(8, 0));
	R_DrawText(8, y + 16.0f, font, scale, white, prompt, 3);
	float x = (float)((int)R_TextWidth(font, scale, prompt) + 8);
	R_DrawTextCursor(x, y + 16.0f, font, scale, white, msg.buf + msg.scroll, 3, 0, msg.cursor - msg.scroll,
			 key_overstrike ? '_' : '|', msg.drawlen ? msg.drawlen : 256);
	R_Set2DAnchor(1);
}

void Con_CharEvent(int ch)
{
	if (ch == '`' || ch == '~')
		return;
	if (console_open)
		field_char(&field, ch);
	else if (UI_Active()) // KEYCATCH_UI: the UI's edit fields
		UI_KeyEvent(ch | K_CHAR_FLAG, 1);
	else if (chat_open)
		field_char(&msg, ch);
}

// Con_Close 0x40a3b0 (a new gamestate, the cgame started, a disconnect): the input line
// cleared, the mini console emptied, the console shut at once
void Con_Close(void)
{
	field_clear(&field);
	memset(windows[2].start, 0, sizeof windows[2].start);
	windows[2].head = 0;
	console_open = 0;
	frac = 0;
}

void Con_ToggleConsole_f(void)
{
	if (Cvar_Get("con_restricted", "0", 0)->integer && !Key_IsDown(K_SHIFT) && !console_open)
		return;
	field_clear(&field);
	console_open ^= 1;
}

static void Con_Clear_f(void) // 0x4085b0
{
	for (int i = 0; i < CON_CELLS; i++)
		text[i] = 7 << 8 | ' ';
	display = current;
}

// condump <file> 0x4085d0: the buffer from its first non-blank line, each line's characters
// without trailing spaces, under fs_homepath/<game dir>
static void Con_Dump_f(void)
{
	if (Cmd_Argc() != 2) {
		Com_Printf("usage: condump <filename>\n");
		return;
	}
	Com_Printf("Dumped console text to %s.\n", Cmd_Argv(1));
	SDL_IOStream *f = FS_GameOpenWrite(Cmd_Argv(1));
	if (!f) {
		Com_Printf("ERROR: couldn't open.\n");
		return;
	}
	int l = current - totallines + 1;
	for (; l <= current; l++) {
		int c = 0;
		while (c < linewidth && (*cell(l, c) & 0xff) == ' ')
			c++;
		if (c != linewidth)
			break;
	}
	char line[1024];
	for (; l <= current; l++) {
		int n = linewidth < (int)sizeof line - 2 ? linewidth : (int)sizeof line - 2;
		for (int c = 0; c < n; c++)
			line[c] = (char)(*cell(l, c) & 0xff);
		while (n > 0 && line[n - 1] == ' ')
			n--;
		line[n++] = '\n';
		SDL_WriteIO(f, line, n);
	}
	SDL_CloseIO(f);
}

void Con_Init(void)
{
	init();
	field_clear(&field);
	Cvar_Get("scr_conspeed", "3", 0);
	Cvar_Get("con_debug", "0", CVAR_TEMP);
	Cvar_Get("con_restricted", "0", 0);
	Cvar_Get("cl_noprint", "0", 0);
	Cvar_Get("protocol", "1", CVAR_ROM | CVAR_SERVERINFO);
	Cmd_AddCommand("toggleconsole", Con_ToggleConsole_f);
	Cmd_AddCommand("clear", Con_Clear_f);
	Cmd_AddCommand("condump", Con_Dump_f);
	Cmd_AddCommand("messagemode", messagemode_f);
	Cmd_AddCommand("messagemode2", messagemode2_f);
	Cmd_AddCommand("messagemode3", messagemode3_f);
}

// SCR_DrawSmallChar 0x416980 / SCR_DrawSmallString 0x416a30: pixels, the console font in 8x16 cells
static void small_string(int px, int py, const char *s)
{
	float w = (float)R_ScreenWidth(), h = (float)R_ScreenHeight(), scale = (1.0f / 3) * (480.0f / h);
	R_DrawTextCell(px * (640.0f / w), (py + 16.0f) * (480.0f / h), Menu_Font(5, scale), scale, white, s, 0, 8 * (640.0f / w));
}

static void draw_solid(float f)
{
	float w = (float)R_ScreenWidth(), h = (float)R_ScreenHeight(), scale = (1.0f / 3) * (480.0f / h),
	      cw = 8 * (640.0f / w);
	int lines = (int)(h * f);
	if (lines <= 0)
		return;
	if (lines > h)
		lines = (int)h;
	int xadj = (int)(w * 0.0015625f * 8.0f), font = Menu_Font(5, scale);
	R_Set2DFullscreen(1);
	int y = (int)(f * 480.0f - 2.0f);
	if (y < 1)
		y = 0;
	else
		R_DrawStretchPic(0, 0, 640, (float)y, 0, 0, 1, 1, "console", NULL);
	R_DrawStretchPic(0, (float)y, 640, 2, 0, 0, 0, 0, "white", (const float[4]){0, 0, 0, 0.6f});
	const char *version = Cvar_VariableString("version");
	small_string((int)w - (int)strlen(version) * 8, lines - 18, version);
	int rows = (lines - 8) / 8, py = lines - 48;
	if (display != current) { // scrolled back: a row of arrows
		for (int c = 0; c < linewidth; c += 4)
			small_string(xadj + (c + 1) * 8, py, "^");
		py -= 16;
		rows--;
	}
	int row = x ? display : display - 1;
	for (int i = 0; i < rows && row >= 0; i++, py -= 16, row--) {
		if (current - row >= totallines)
			continue;
		const uint16_t *p = cell(row, 0);
		int n = linewidth, icon;
		float col[4] = {1, 1, 1, 1}, acc = 0, iw, ih, fx = xadj * (640.0f / w), fy = (py + 16.0f) * (480.0f / h);
		char s[1024], material[64];
		while (p) {
			cells_text(&p, &n, s, col, &icon);
			if (s[0])
				acc += R_DrawTextCell(fx + acc, fy, font, scale, col, s, 0, cw);
			if (icon) {
				cells_icon(&p, &n, scale, &iw, &ih, material, col);
				R_DrawStretchPic(fx + acc, fy - (scale * 38.4f + ih) * 0.5f, iw, ih, 0, 0, 1, 1, material, col);
				acc += iw;
			}
		}
	}
	// the input line (Field_Draw 0x40c500: cursor glyph 10, 11 in key_overstrike mode)
	small_string(xadj, lines - 32, "]");
	R_DrawTextCursor((xadj + 8) * (640.0f / w), (lines - 32 + 16.0f) * (480.0f / h), font, scale, white,
			 field.buf + field.scroll, 0, cw, field.cursor - field.scroll, key_overstrike ? 11 : 10,
			 field.drawlen ? field.drawlen : 256);
	R_Set2DFullscreen(0);
}

// Con_RunConsole + Con_DrawConsole 0x40a1e0, every frame: slides toward half the screen at
// scr_conspeed screens per second
void Con_DrawConsole(int msec)
{
	init();
	check_resize();
	float final = console_open ? 0.5f : 0.0f, step = msec * Cvar_VariableValue("scr_conspeed") * 0.001f;
	if (frac > final) {
		frac -= step;
		if (frac < final)
			frac = final;
	} else if (frac < final) {
		frac += step;
		if (frac > final)
			frac = final;
	}
	// ponytail: never the full-screen console of a disconnected client (ours has no menus to show
	// instead; viewmap counts as in game)
	if (frac != 0)
		draw_solid(Cvar_VariableIntegerValue("con_debug") == 2 ? frac * 2 : frac);
}
