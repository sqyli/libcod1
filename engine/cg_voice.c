// libcod1 engine: voice chats, the cgame's side (Q3's, kept in CoD 1 MP: CG_ParseVoiceChats 0x3002cbd0,
// CG_VoiceChat 0x3002d940, CG_VoiceChatLocal 0x3002d770, CG_PlayVoiceChat 0x3002d470). The game's
// vsay / vsay_team send "<j|k|l> <voiceonly> <speaker> <color> <id> <x> <y> <z>" (all, team, tell);
// the id is looked up in the speaker's team list (mp/axis_chat.voice, mp/allies_chat.voice: stock
// ships neither), a random line of it plays its sound alias at the listener, the speaker gets its
// icon above the head for cg_voiceSpriteTime, and the chat line shows unless voice only.
#include "cl_local.h"
#include "con.h"
#include "snd.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_VOICE_CHATS 64
#define MAX_VOICE_SOUNDS 64

typedef struct {
	char id[64];
	int num;
	char sound[MAX_VOICE_SOUNDS][64];
	char icon[MAX_VOICE_SOUNDS][64]; // the head icon's material (headiconVoiceChat unless given)
} voice_chat_t;

static struct {
	int gender, num;
	voice_chat_t chats[MAX_VOICE_CHATS];
} lists[2]; // 0 axis, 1 allies

static struct {
	char icon[64];
	int time; // shown until this server time
} speakers[MAX_CLIENTS];

// Q3's COM_ParseExt: // and /* */ comments, quoted strings; without line breaks allowed, an end of
// line ends the search with ""
static const char *token(const char **p, int line_breaks)
{
	static char tok[1024];
	const char *s = *p;
	int n = 0;
	tok[0] = 0;
	for (;;) {
		while (*s && (unsigned char)*s <= ' ') {
			if (*s == '\n' && !line_breaks) {
				*p = s;
				return tok;
			}
			s++;
		}
		if (s[0] == '/' && s[1] == '/') {
			while (*s && *s != '\n')
				s++;
		} else if (s[0] == '/' && s[1] == '*') {
			for (s += 2; *s && !(s[0] == '*' && s[1] == '/'); s++)
				;
			if (*s)
				s += 2;
		} else
			break;
	}
	if (*s == '"') {
		for (s++; *s && *s != '"' && n < (int)sizeof tok - 1; s++)
			tok[n++] = *s;
		if (*s == '"')
			s++;
	} else
		while ((unsigned char)*s > ' ' && n < (int)sizeof tok - 1)
			tok[n++] = *s++;
	tok[n] = 0;
	*p = s;
	return tok;
}

// CG_ParseVoiceChats 0x3002cbd0: a gender (male, female, neuter), then "<id> { <alias> [<icon>] ... }"
// blocks; an icon is the next word on the alias' line, else headiconVoiceChat
static void parse(const char *name, int l)
{
	char *text;
	int len = FS_ReadFile(name, (void **)&text);
	if (len < 0) {
		Com_Printf("^1voice chat file not found: %s\n", name);
		return;
	}
	if (len >= 0x4000) {
		Com_Printf("^1voice chat file too large: %s is %i, max allowed is %i", name, len, 0x4000);
		FS_FreeFile(text);
		return;
	}
	const char *p = text, *t = token(&p, 1);
	lists[l].num = 0;
	if (*t) {
		if (!Q_stricmp(t, "female"))
			lists[l].gender = 1;
		else if (!Q_stricmp(t, "neuter"))
			lists[l].gender = 2;
		else if (!Q_stricmp(t, "male"))
			lists[l].gender = 0;
		else {
			Com_Printf("^1expected gender not found in voice chat file: %s\n", name);
			FS_FreeFile(text);
			return;
		}
		while (lists[l].num < MAX_VOICE_CHATS && *(t = token(&p, 1))) {
			voice_chat_t *c = &lists[l].chats[lists[l].num];
			SDL_strlcpy(c->id, t, sizeof c->id);
			t = token(&p, 1);
			if (strcmp(t, "{")) {
				Com_Printf("^1expected { found %s in voice chat file: %s\n", t, name);
				break;
			}
			c->num = 0;
			while (*(t = token(&p, 1)) && strcmp(t, "}") && c->num < MAX_VOICE_SOUNDS) {
				SDL_strlcpy(c->sound[c->num], t, sizeof c->sound[0]);
				t = token(&p, 0); // an icon on the same line
				SDL_strlcpy(c->icon[c->num], *t && strcmp(t, "}") ? t : "headiconVoiceChat", sizeof c->icon[0]);
				if (!strcmp(t, "}")) { // the block's end on the alias' line (the original ungets it)
					c->num++;
					break;
				}
				c->num++;
			}
			lists[l].num++;
		}
	}
	FS_FreeFile(text);
}

// CG_RegisterSounds 0x30020a00: the two lists, at the cgame's start
void CG_LoadVoiceChats(void)
{
	memset(lists, 0, sizeof lists);
	memset(speakers, 0, sizeof speakers);
	parse("mp/axis_chat.voice", 0);
	parse("mp/allies_chat.voice", 1);
	Com_Printf("voice chat memory size = %d\n", 0); // the original's hunk use: nothing (fixed arrays)
}

// the server commands j/k/l (CG_ServerCommand 0x3002e0ff): mode 0 all, 1 team, 2 tell
void CG_VoiceChat(int mode)
{
	int voice_only = atoi(Cmd_Argv(1)), client = atoi(Cmd_Argv(2)), color = atoi(Cmd_Argv(3));
	char id[1024];
	SDL_strlcpy(id, Cmd_Argv(4), sizeof id);
	static cvar_t *no_taunt, *team_only, *no_voice, *no_text, *sprite_time;
	if (!no_taunt)
		no_taunt = Cvar_Get("cg_noTaunt", "0", CVAR_ARCHIVE), team_only = Cvar_Get("cg_teamChatsOnly", "0", CVAR_ARCHIVE),
		no_voice = Cvar_Get("cg_noVoiceChats", "0", CVAR_ARCHIVE), no_text = Cvar_Get("cg_noVoiceText", "0", CVAR_ARCHIVE),
		sprite_time = Cvar_Get("cg_voiceSpriteTime", "6000", CVAR_ARCHIVE);
	if (no_taunt->integer) { // 0x3002d940: Q3's insults and taunts skipped (strncmp over the whole word)
		static const char *const skip[] = {"kill_insult", "taunt", "death_insult", "kill_gauntlet", "praise"};
		for (int i = 0; i < 5; i++)
			if (!strcmp(id, skip[i]))
				return;
	}
	// CG_VoiceChatLocal 0x3002d770: the speaker's list by its team (axis: 1, else allies)
	if (client < 0 || client >= MAX_CLIENTS)
		client = 0;
	const char *speaker = CL_ClientName(client);
	if (!cl.snap || !speaker[0]) // its clientinfo valid
		return;
	int team = cl.snap->clients[client][0];
	const voice_chat_t *c = NULL;
	for (int i = 0; i < lists[team == 1 ? 0 : 1].num && !c; i++)
		if (!Q_stricmp(lists[team == 1 ? 0 : 1].chats[i].id, id))
			c = &lists[team == 1 ? 0 : 1].chats[i];
	if (!c || !c->num || (mode != 1 && team_only->integer))
		return;
	int k = rand() % c->num; // ponytail: libc's rand (the cgame's own CRT rand)
	// the line: the speaker, "^3", its location (none in MP: configstring 44, "unknown"), then the
	// text in the speaker's color: the line's alias name (CoD's lists keep no other text), localized
	const char *loc = CL_ConfigString(44);
	char where[256], line[256];
	SDL_strlcpy(where, Loc_String(*loc ? loc : "CGAME_UNKNOWN"), sizeof where); // Loc_String's buffer is shared
	snprintf(line, sizeof line, mode == 2 ? "[%s]%s[%s]: %c%c%s" : mode == 1 ? "(%s)%s(%s): %c%c%s" : "%s %s(%s): %c%c%s",
		 speaker, "^3", where, '^', color, Loc_String(c->sound[k]));
	// CG_PlayVoiceChat 0x3002d470: the sound at the listener (not the speaker); the speaker's icon for
	// cg_voiceSpriteTime, twice that for a list's own icon (the listener's own: set, never drawn)
	if (!no_voice->integer) {
		int me = cl.predicted_valid ? cl.predicted.client_num : cl.client_num;
		float o[3] = {0, 0, 0};
		if (cl.predicted_valid)
			memcpy(o, cl.predicted.origin, sizeof o);
		play_sound(c->sound[k], me, o);
		if (client != me) {
			SDL_strlcpy(speakers[client].icon, c->icon[k], sizeof speakers[client].icon);
			speakers[client].time = cl.server_time + sprite_time->integer *
							     (Q_stricmp(c->icon[k], "headiconVoiceChat") ? 2 : 1);
		}
	}
	if (!voice_only && !no_text->integer) {
		CG_AddChat(cl.server_time, line);
		Com_Printf(": %s\n", line); // (0x3002d598: ": %s\n")
	}
}

// the speaker's icon while it lasts (CG_PlayerSprites 0x300274d0: before the talk balloon)
const char *CG_VoiceIcon(int client)
{
	if (client < 0 || client >= MAX_CLIENTS || !speakers[client].icon[0] || cl.server_time >= speakers[client].time)
		return NULL;
	return speakers[client].icon;
}
