// libcod1 engine: client commands (g_cmds_mp.c 0x2001d150..0x2001ffb0): chat and voice chat, the
// scoreboard, cheats, following, votes and complaints, use (activate). Unknown commands answer
// GAME_UNKNOWNCLIENTCOMMAND.
#include "g_local.h"
#include "server.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define EF_VOTED 0x20000
enum { SAY_ALL, SAY_TEAM, SAY_TELL };

static int client_num(const gentity_t *ent) { return (int)(ent - g_entities); }

// SV_GameSendServerCommand to one client
static void send(const gentity_t *ent, int reliable, const char *fmt, ...) PRINTF(3, 4);
static void send(const gentity_t *ent, int reliable, const char *fmt, ...)
{
	char msg[1024];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(msg, sizeof msg, fmt, ap);
	va_end(ap);
	SV_SendServerCommand(&sv.clients[client_num(ent)], reliable, "%s", msg);
}

// DeathmatchScoreboardMessage 0x2001d150: "b <count> <axis> <allies>" then per ranked client
// " num score ping deaths statusicon" (ping -1 while connecting, at most 999), up to 1024 chars
void DeathmatchScoreboardMessage(gentity_t *ent)
{
	char entry[1024], list[1400];
	int len = 0, n = level.num_connected_clients < MAX_CLIENTS ? level.num_connected_clients : MAX_CLIENTS, i;
	list[0] = 0;
	for (i = 0; i < n; i++) {
		int cn = level.sorted_clients[i];
		const gclient_t *c = &level.clients[cn];
		int ping = c->sess.connected == CON_CONNECTING ? -1 : c->ps.ping > 999 ? 999 : c->ps.ping;
		snprintf(entry, sizeof entry, " %i %i %i %i %i", cn, c->sess.score, ping, c->sess.deaths, c->sess.status_icon);
		int el = (int)strlen(entry);
		if (len + el > 1024)
			break;
		memcpy(list + len, entry, (size_t)el + 1);
		len += el;
	}
	SV_SendServerCommand(&sv.clients[ent - g_entities], 1, "b %i %i %i%s", i, level.team_scores[TEAM_AXIS],
			     level.team_scores[TEAM_ALLIES], list);
}

// CheatsOk 0x2001d2d0
static int CheatsOk(gentity_t *ent)
{
	if (!sv_cheats.integer) {
		send(ent, 0, "e \"GAME_CHEATSNOTENABLED\"");
		return 0;
	}
	if (ent->health <= 0) {
		send(ent, 0, "e \"GAME_MUSTBEALIVECOMMAND\"");
		return 0;
	}
	return 1;
}

// ConcatArgs 0x2001d360: the arguments from start joined by spaces (an argument that would pass
// 1022 chars ends it)
const char *ConcatArgs(int start)
{
	static char line[1024];
	int n = Cmd_Argc(), len = 0;
	for (int i = start; i < n; i++) {
		const char *a = Cmd_Argv(i);
		int al = (int)strlen(a);
		if (len + al > 1022)
			break;
		memcpy(line + len, a, (size_t)al);
		len += al;
		if (i != n - 1)
			line[len++] = ' ';
	}
	line[len] = 0;
	return line;
}

// a client's name without colors (63 chars at most)
static void clean_name(const gclient_t *c, char name[64])
{
	strncpy(name, c->sess.cs.name, 63);
	name[63] = 0;
	Q_CleanStr(name);
}

// Cmd_Give_f 0x2001d6e0: all, health, weapons, ammo [n], allammo n, or an item by name
static void Cmd_Give_f(gentity_t *ent)
{
	if (!CheatsOk(ent))
		return;
	int amount = atoi(ConcatArgs(2));
	const char *name = ConcatArgs(1);
	if (!name || !*name)
		return;
	int all = !Q_stricmp(name, "all");
	playerstate_t *ps = &ent->client->ps.ps;
	if (all || !Q_stricmp(name, "health")) {
		if (amount)
			ent->health += amount;
		else
			ent->health = ps->stats[STAT_MAX_HEALTH];
		if (!all)
			return;
	}
	if (all || !Q_stricmp(name, "weapons")) {
		level.initializing = 1; // registers what it gives (0x202c293c)
		for (int i = 1; i <= bg_num_weapons; i++)
			BG_GivePlayerWeapon(ps, i);
		level.initializing = 0;
		if (!all)
			return;
	}
	if (all || !Q_stricmp(name, "ammo")) {
		if (amount) {
			if (ps->weapon)
				Add_Ammo(ent, ps->weapon, amount, 1);
		} else
			for (int i = 1; i <= bg_num_weapons; i++)
				Add_Ammo(ent, i, 998, 1);
		if (!all)
			return;
	}
	if (!Q_stricmp(name, "allammo") && amount) {
		for (int i = 1; i <= bg_num_weapons; i++)
			Add_Ammo(ent, i, amount, 1);
		return;
	}
	if (all)
		return;
	gitem_t *it = BG_FindItem(name);
	if (!it)
		return;
	level.initializing = 1; // registers what it gives (0x202c293c)
	gentity_t *e = G_Spawn();
	VectorCopy(ent->r.current_origin, e->r.current_origin);
	Scr_SetString(&e->classname, 0);
	e->classname = SL_GetString(it->classname, 0);
	G_SpawnItem(e, it);
	e->active = 1;
	Touch_Item(e, ent, 1); // touch mode 1 (0x2001d936): a weapon not owned isn't picked up
	e->active = 0;
	if (e->inuse)
		G_FreeEntity(e);
	level.initializing = 0;
}

// a weapon's reserve less n, the clip paying what the reserve lacks
static void take_ammo(playerstate_t *ps, int w, int n)
{
	const weapon_info_t *wi = &bg_weapons[w];
	ps->ammo[wi->ammo_index] -= n;
	int left = ps->ammo[wi->ammo_index];
	if (left < 0) {
		ps->ammoclip[wi->clip_index] += left;
		ps->ammo[wi->ammo_index] = 0;
		if (ps->ammoclip[wi->clip_index] < 0)
			ps->ammoclip[wi->clip_index] = 0;
	}
}

// Cmd_Take_f 0x2001d980: the same names
static void Cmd_Take_f(gentity_t *ent)
{
	if (!CheatsOk(ent))
		return;
	int amount = atoi(ConcatArgs(2));
	const char *name = ConcatArgs(1);
	if (!name || !*name)
		return;
	int all = !Q_stricmp(name, "all");
	playerstate_t *ps = &ent->client->ps.ps;
	if (all || !Q_stricmp(name, "health")) {
		if (!amount || (ent->health -= amount) < 1)
			ent->health = 1;
		if (!all)
			return;
	}
	if (all || !Q_stricmp(name, "weapons")) {
		for (int i = 1; i <= bg_num_weapons; i++) {
			BG_TakePlayerWeapon(ps, i);
			ps->ammo[bg_weapons[i].ammo_index] = 0;
			ps->ammoclip[bg_weapons[i].clip_index] = 0;
		}
		if (ps->weapon) {
			ps->weapon = 0;
			send(ent, 1, "a 0");
		}
		if (!all)
			return;
	}
	if (all || !Q_stricmp(name, "ammo")) {
		if (!amount)
			for (int i = 1; i <= bg_num_weapons; i++) {
				ps->ammo[bg_weapons[i].ammo_index] = 0;
				ps->ammoclip[bg_weapons[i].clip_index] = 0;
			}
		else if (ps->weapon)
			take_ammo(ps, ps->weapon, amount);
		if (!all)
			return;
	}
	if (!Q_stricmp(name, "allammo") && amount)
		for (int i = 1; i <= bg_num_weapons; i++) // weapons sharing ammo pay again (as the DLL)
			take_ammo(ps, i, amount);
}

// god 0x2001dce0, notarget 0x2001dd40, noclip 0x2001dda0, ufo 0x2001de10
static void Cmd_God_f(gentity_t *ent)
{
	if (!CheatsOk(ent))
		return;
	ent->flags ^= FL_GODMODE;
	send(ent, 0, "e \"%s\"", ent->flags & FL_GODMODE ? "GAME_GODMODEON" : "GAME_GODMODEOFF");
}

static void Cmd_Notarget_f(gentity_t *ent)
{
	if (!CheatsOk(ent))
		return;
	ent->flags ^= 2; // FL_NOTARGET's RTCW bit (the DLL's; nothing reads it in MP)
	send(ent, 0, "e \"%s\"", ent->flags & 2 ? "GAME_NOTARGETON" : "GAME_NOTARGETOFF");
}

static void Cmd_Noclip_f(gentity_t *ent)
{
	if (!CheatsOk(ent))
		return;
	gclient_t *c = ent->client;
	send(ent, 0, "e \"%s\"", c->noclip ? "GAME_NOCLIPOFF" : "GAME_NOCLIPON");
	c->noclip = !c->noclip;
}

static void Cmd_UFO_f(gentity_t *ent)
{
	if (!CheatsOk(ent))
		return;
	gclient_t *c = ent->client;
	send(ent, 0, "e \"%s\"", c->ufo ? "GAME_UFOOFF" : "GAME_UFOON");
	c->ufo = !c->ufo;
}

// Cmd_Kill_f 0x2001de80
static void Cmd_Kill_f(gentity_t *ent)
{
	if (ent->client->sess.session_state != SESS_STATE_PLAYING)
		return;
	ent->flags &= ~FL_GODMODE;
	ent->health = 0;
	ent->client->ps.ps.stats[STAT_HEALTH] = 0;
	player_die(ent, ent, ent, 100000, MOD_SUICIDE, 0, NULL, HITLOC_NONE);
}

// StopFollowing 0x2001ded0: a follower takes over the view: put 40 behind and 10 above the
// followed eye (a box trace), facing as it did, 15 more pitch
void StopFollowing(gentity_t *ent)
{
	gclient_t *c = ent->client;
	playerstate_t *ps = &c->ps.ps;
	c->sess.force_spectator_client = -1;
	c->spectator_client = -1;
	if (!(ps->pm_flags & PMF_FOLLOW))
		return;
	float angles[3] = {ps->viewangles[0], ps->viewangles[1], ps->viewangles[2]}, fwd[3], up[3];
	BG_AngleVectors(angles, fwd, NULL, up);
	angles[0] += 15.0f;
	float eye[3] = {ps->origin[0], ps->origin[1], ps->origin[2] + ps->view_height_current}, end[3];
	BG_AddLeanToPosition(eye, ps->viewangles[1], ps->leanf, 16, 20);
	float back2 = (float)((double)eye[2] - (double)fwd[2] * 40.0f);
	end[0] = (float)((double)up[0] * 10.0f + ((double)eye[0] - (double)fwd[0] * 40.0f));
	end[1] = (float)((double)up[1] * 10.0f + ((double)eye[1] - (double)fwd[1] * 40.0f));
	end[2] = (float)((double)up[2] * 10.0f + back2);
	static const float mins[3] = {-8, -8, -8}, maxs[3] = {8, 8, 8};
	trace_t tr;
	SV_Trace(&tr, eye, mins, maxs, end, ENTITYNUM_NONE, 0x810011, 1, 0, NULL, 0);
	ps->viewlocked = 0;
	ps->viewlocked_ent = ENTITYNUM_NONE;
	ps->gunfx = 0;
	ps->weapon_pos_frac = 0;
	ps->client_num = client_num(ent);
	ps->pm_flags &= ~(PMF_FOLLOW | 0x20);
	ps->eflags &= ~EF_TURRET_STANCES;
	ent->s.pos = (trajectory_t){TR_STATIONARY, 0, 0, {0}, {0}};
	VectorCopy(tr.endpos, ent->s.pos.base);
	VectorCopy(tr.endpos, ent->r.current_origin);
	VectorCopy(tr.endpos, ps->origin);
	SetClientViewAngle(ent, angles);
	ps->shellshock_index = ps->shellshock_time = ps->shellshock_duration = 0;
}

// Cmd_FollowCycle_f 0x2001e150: the next player (dir 1 / -1) with an archived state; 0: none
int Cmd_FollowCycle_f(gentity_t *ent, int dir)
{
	static g_playerstate_t ps;
	gclient_t *c = ent->client;
	if (dir != 1 && dir != -1)
		G_Error("Cmd_FollowCycle_f: bad dir %i", dir);
	if (c->sess.force_spectator_client >= 0)
		return 0;
	int n = c->spectator_client < 0 ? 0 : c->spectator_client, start = n;
	for (;;) {
		n += dir;
		if (n >= level.maxclients)
			n = 0;
		else if (n < 0)
			n = level.maxclients - 1;
		if (SV_GetArchivedPlayerState(n, &c->sess.archive_time, &ps))
			break;
		if (n == start)
			return 0;
	}
	c->spectator_client = n;
	c->sess.session_state = SESS_STATE_SPECTATOR;
	return 1;
}

// G_SayTo 0x2001e260: the living don't hear the dead or spectators; team chat for teammates
static void G_SayTo(gentity_t *ent, gentity_t *other, int mode, int color, const char *name, const char *message)
{
	if (!other || !other->inuse || !other->client || other->client->sess.connected != CON_CONNECTED)
		return;
	if (mode == SAY_TEAM && !OnSameTeam(ent, other))
		return;
	if (ent->client->sess.session_state != SESS_STATE_PLAYING && other->client->sess.session_state == SESS_STATE_PLAYING)
		return;
	send(other, 0, "%s \"\x15%s%c%c%s\"", mode == SAY_TEAM ? "i" : "h", name, '^', color, message);
}

// G_Say 0x2001e320: the line "<state><name>^7: " (team: the team and the location, tell: the
// target's location when on the same team) to the target or everyone
void G_Say(gentity_t *ent, gentity_t *target, int mode, const char *chat)
{
	gclient_t *c = ent->client;
	if (mode == SAY_TEAM && c->sess.cs.team != TEAM_AXIS && c->sess.cs.team != TEAM_ALLIES)
		mode = SAY_ALL;
	char name[64], prefix[64], line[128], location[64], text[150];
	clean_name(c, name);
	snprintf(prefix, sizeof prefix, "%s",
		 c->sess.cs.team == TEAM_SPECTATOR ? "\x15(\x14GAME_SPECTATOR\x15)"
		 : ent->health <= 0		 ? "\x15(\x14GAME_DEAD\x15)"
						 : "\x15");
	int color;
	if (mode == SAY_TEAM) {
		const char *team = c->sess.cs.team == TEAM_AXIS ? "GAME_AXIS" : "GAME_ALLIES";
		G_LogPrintf("sayteam: %s: %s\n", name, chat);
		if (Team_GetLocationMsg(ent, location, sizeof location))
			snprintf(line, sizeof line, "%s(\x14%s\x15)%s%s (\x14%s\x15): ", prefix, team, name, "^7", location);
		else
			snprintf(line, sizeof line, "%s(\x14%s\x15)%s%s: ", prefix, team, name, "^7");
		color = '5';
	} else if (mode == SAY_TELL) {
		if (target && target->client->sess.cs.team == c->sess.cs.team && Team_GetLocationMsg(ent, location, sizeof location))
			snprintf(line, sizeof line, "%s[%s]%s (%s): ", prefix, name, "^7", location);
		else
			snprintf(line, sizeof line, "%s[%s]%s: ", prefix, name, "^7");
		color = '3';
	} else {
		G_LogPrintf("say: %s: %s\n", name, chat);
		snprintf(line, sizeof line, "%s%s%s: ", prefix, name, "^7");
		color = '7';
	}
	// fix: without control bytes (the localization markers 0x14-0x16: keys translated on every
	// client, lines inflated; docs/patches.md)
	int t = 0;
	for (const char *q = chat; *q && t < 149; q++)
		if ((unsigned char)*q >= ' ')
			text[t++] = *q;
	text[t] = 0;
	if (target) {
		G_SayTo(ent, target, mode, color, line, text);
		return;
	}
	if (dedicated.integer)
		G_Printf("%s%s\n", line, text);
	for (int i = 0; i < level.maxclients; i++)
		G_SayTo(ent, &g_entities[i], mode, color, line, text);
}

// Cmd_Tell_f 0x2001e6a0: tell <client> <text>, echoed to the teller
static void Cmd_Tell_f(gentity_t *ent)
{
	if (Cmd_Argc() < 2)
		return;
	int n = atoi(Cmd_Argv(1));
	if (n < 0 || n >= level.maxclients)
		return;
	gentity_t *target = &g_entities[n];
	if (!target->inuse || !target->client)
		return;
	const char *p = ConcatArgs(2);
	G_LogPrintf("tell: %s to %s: %s\n", ent->client->sess.cs.name, target->client->sess.cs.name, p);
	G_Say(ent, target, SAY_TELL, p);
	G_Say(ent, ent, SAY_TELL, p);
}

// G_VoiceTo 0x2001e780: "<j|k|l> <voiceonly> <speaker> <color> <id> <x y z>" (the speaker's
// trajectory base, truncated)
static void G_VoiceTo(gentity_t *ent, gentity_t *other, int mode, const char *id, int voiceonly)
{
	if (!other || !other->inuse || !other->client || other->client->sess.connected != CON_CONNECTED)
		return;
	const char *cmd;
	int color;
	if (mode == SAY_TEAM) {
		if (!OnSameTeam(other, ent))
			return;
		color = '5', cmd = "k";
	} else if (mode == SAY_TELL)
		color = '6', cmd = "l";
	else
		color = '2', cmd = "j";
	const float *o = ent->s.pos.base;
	send(other, 0, "%s %d %d %d %s %i %i %i", cmd, voiceonly, ent->s.number, color, id, (int)o[0], (int)o[1], (int)o[2]);
}

// G_Voice 0x2001e860: 34 s of squelch spread over g_voiceChatsAllowed chats; past 30 s it is ignored
static void G_Voice(gentity_t *ent, gentity_t *target, int mode, const char *id, int voiceonly)
{
	ent->voice_chat_squelch += ent->voice_chat_previous_time - level.time;
	ent->voice_chat_previous_time = level.time;
	if (ent->voice_chat_squelch < 0)
		ent->voice_chat_squelch = 0;
	if (ent->voice_chat_squelch >= 30000) {
		send(ent, 0, "e \"\x15^1\x14GAME_SPAMPROTECT\x15^7: \x14GAME_VOICECHATIGNORED\"");
		return;
	}
	if (!g_voiceChatsAllowed.integer)
		return;
	ent->voice_chat_squelch += 34000 / g_voiceChatsAllowed.integer;
	if (target) {
		G_VoiceTo(ent, target, mode, id, voiceonly);
		return;
	}
	if (dedicated.integer)
		G_Printf("voice: %s %s\n", ent->client->sess.cs.name, id);
	for (int i = 0; i < level.maxclients; i++)
		G_VoiceTo(ent, &g_entities[i], mode, id, voiceonly);
}

// Cmd_GameCommand_f 0x2001e9d0: gc <client> <order>. The DLL's table has 7 orders; the 8th entry
// reads the image's first bytes (docs/quirks.md)
static void Cmd_GameCommand_f(gentity_t *ent)
{
	static const char *const orders[8] = {"GAME_GC_HOLDYOURPOSITION", "GAME_GC_HOLDTHISPOSITION", "GAME_GC_COMEHERE",
					      "GAME_GC_COVERME", "GAME_GC_GUARDLOCATION", "GAME_GC_SEARCHDESTROY",
					      "GAME_GC_REPORT", "MZ\x90"};
	int player = atoi(Cmd_Argv(1)), order = atoi(Cmd_Argv(2));
	if (player < 0 || player >= MAX_CLIENTS || order < 0 || order >= 8)
		return;
	G_Say(ent, &g_entities[player], SAY_TELL, orders[order]);
	G_Say(ent, ent, SAY_TELL, orders[order]);
}

// Cmd_Where_f 0x2001ea90
static void Cmd_Where_f(gentity_t *ent)
{
	const float *o = ent->r.current_origin;
	send(ent, 0, "e \"\x15(%i %i %i)\n\"", (int)o[0], (int)o[1], (int)o[2]);
}

// Cmd_CallVote_f 0x2001eb20: map_restart, map_rotate, map, g_gametype, typemap, kick, clientkick
static void Cmd_CallVote_f(gentity_t *ent)
{
	gclient_t *c = ent->client;
	char arg1[256], arg2[256], arg3[256], mapname[68], name[64];
	if (!g_allowVote.integer) {
		send(ent, 0, "e \"GAME_VOTINGNOTENABLED\"");
		return;
	}
	if (level.vote_time) {
		send(ent, 0, "e \"GAME_VOTEALREADYINPROGRESS\"");
		return;
	}
	if (c->sess.vote_count >= 3) {
		send(ent, 0, "e \"GAME_MAXVOTESCALLED\"");
		return;
	}
	if (c->sess.cs.team == TEAM_SPECTATOR) {
		send(ent, 0, "e \"GAME_NOSPECTATORCALLVOTE\"");
		return;
	}
	SDL_strlcpy(arg1, Cmd_Argv(1), sizeof arg1);
	SDL_strlcpy(arg2, Cmd_Argv(2), sizeof arg2);
	if (strchr(arg1, ';') || strchr(arg2, ';')) {
		send(ent, 0, "e \"GAME_INVALIDVOTESTRING\"");
		return;
	}
	static const char *const kinds[] = {"map_restart", "map_rotate", "typemap", "map", "g_gametype", "kick", "clientkick"};
	int known = 0;
	for (size_t i = 0; i < sizeof kinds / sizeof *kinds; i++)
		known |= !Q_stricmp(arg1, kinds[i]);
	if (!known) {
		send(ent, 0, "e \"GAME_INVALIDVOTESTRING\"");
		send(ent, 0, "e \"GAME_VOTECOMMANDSARE\x15 map_restart, map_rotate, map <mapname>, g_gametype <typename>, typemap "
			     "<typename> <mapname>, kick <player>, clientkick <clientnum>\"");
		return;
	}
	if (level.vote_execute_time) {
		level.vote_execute_time = 0;
		char cmd[MAX_STRING_CHARS + 2];
		snprintf(cmd, sizeof cmd, "%s\n", level.vote_string);
		Cbuf_AddText(cmd);
	}
	char *vs = level.vote_string, *vd = level.vote_display_string;
	const size_t vn = sizeof level.vote_string, dn = sizeof level.vote_display_string;
	if (!Q_stricmp(arg1, "typemap")) {
		if (!Scr_IsValidGameType(arg2)) {
			send(ent, 0, "e \"GAME_INVALIDGAMETYPE\"");
			return;
		}
		if (!Q_stricmp(arg2, g_gametype.string))
			arg2[0] = 0;
		SDL_strlcpy(arg3, Cmd_Argv(3), sizeof arg3);
		SDL_strlcpy(mapname, Cvar_VariableString("mapname"), sizeof mapname);
		if (!Q_stricmp(mapname, arg3))
			arg3[0] = 0;
		if (!arg2[0]) {
			if (!arg3[0]) {
				send(ent, 0, "e \"GAME_TYPEMAP_NOCHANGE\"");
				return;
			}
			snprintf(vs, vn, "map %s", arg3);
		} else if (arg3[0])
			snprintf(vs, vn, "g_gametype %s; map %s", arg2, arg3);
		else {
			snprintf(vs, vn, "g_gametype %s; map_restart", arg2);
			snprintf(vd, dn, "GAME_VOTE_GAMETYPE\x14%s", Scr_IsValidGameType(arg2));
			goto called;
		}
		if (arg2[0])
			snprintf(vd, dn, "GAME_VOTE_GAMETYPE\x14%s\x15 - \x14GAME_VOTE_MAP\x15%s", Scr_IsValidGameType(arg2), arg3);
		else
			snprintf(vd, dn, "GAME_VOTE_MAP\x15%s", arg3);
	} else if (!Q_stricmp(arg1, "g_gametype")) {
		if (!Scr_IsValidGameType(arg2)) {
			send(ent, 0, "e \"GAME_INVALIDGAMETYPE\"");
			return;
		}
		snprintf(vs, vn, "%s %s; map_restart", arg1, arg2);
		snprintf(vd, dn, "GAME_VOTE_GAMETYPE\x14%s", Scr_IsValidGameType(arg2));
	} else if (!Q_stricmp(arg1, "map_restart")) {
		snprintf(vs, vn, "%s", arg1);
		snprintf(vd, dn, "GAME_VOTE_MAPRESTART");
	} else if (!Q_stricmp(arg1, "map_rotate")) {
		snprintf(vs, vn, "%s", arg1);
		snprintf(vd, dn, "GAME_VOTE_NEXTMAP");
	} else if (!Q_stricmp(arg1, "map")) {
		snprintf(vs, vn, "%s %s", arg1, arg2);
		snprintf(vd, dn, "GAME_VOTE_MAP\x15%s", arg2);
	} else { // kick by name (the last match), clientkick by number
		int n = MAX_CLIENTS;
		if (!Q_stricmp(arg1, "kick")) {
			for (int i = 0; i < MAX_CLIENTS; i++) {
				if (level.clients[i].sess.connected != CON_CONNECTED)
					continue;
				clean_name(&level.clients[i], name);
				if (!Q_stricmp(name, arg2))
					n = i;
			}
		} else {
			n = atoi(arg2);
			if ((!n && Q_stricmp(arg2, "0")) || n < 0 || n >= MAX_CLIENTS || level.clients[n].sess.connected != CON_CONNECTED)
				n = MAX_CLIENTS;
		}
		if (n == MAX_CLIENTS) {
			send(ent, 0, "e \"GAME_CLIENTNOTONSERVER\"");
			return;
		}
		snprintf(vs, vn, "clientkick \"%d\"", n);
		snprintf(vd, dn, "GAME_VOTE_KICK\x15(%i)%s", n, level.clients[n].sess.cs.name);
	}
called:
	SV_SendServerCommand(NULL, 0, "e \"GAME_CALLEDAVOTE\x15%s\"", c->sess.cs.name);
	level.vote_time = level.time + 30000;
	level.vote_yes = 1;
	level.vote_no = 0;
	for (int i = 0; i < level.maxclients; i++)
		level.clients[i].ps.ps.eflags &= ~EF_VOTED;
	c->ps.ps.eflags |= EF_VOTED;
	char num[16];
	snprintf(num, sizeof num, "%i", level.vote_time);
	SV_SetConfigstring(CS_VOTE_TIME, num);
	SV_SetConfigstring(CS_VOTE_TIME + 1, level.vote_display_string);
	snprintf(num, sizeof num, "%i", level.vote_yes);
	SV_SetConfigstring(CS_VOTE_TIME + 2, num);
	snprintf(num, sizeof num, "%i", level.vote_no);
	SV_SetConfigstring(CS_VOTE_TIME + 3, num);
}

// yes: 'y' first, or 'Y' / '1' second (the DLL's test of the second character: docs/quirks.md)
static int vote_yes(const char *a) { return a[0] == 'y' || a[1] == 'Y' || a[1] == '1'; }

// Cmd_Vote_f 0x2001f340: a complaint answer while one is open (a team kill), else a vote
static void Cmd_Vote_f(gentity_t *ent)
{
	gclient_t *c = ent->client;
	char a[64];
	if (c->sess.complaint_end_time > level.time) {
		gclient_t *t = g_entities[c->sess.complaint_client].client;
		if (!t || t->sess.connected != CON_CONNECTED)
			return;
		if (t->sess.local_client) {
			send(ent, 1, "m -3");
			return;
		}
		c->sess.complaint_end_time = -1;
		c->sess.complaint_client = -1;
		SDL_strlcpy(a, Cmd_Argv(1), sizeof a);
		if (!vote_yes(a)) {
			send(ent, 1, "m -2");
			return;
		}
		int left = g_complaintlimit.integer - ++t->sess.complaints;
		if (left <= 0 && !t->sess.local_client) {
			SV_DropClient(&sv.clients[t - level.clients], "GAME_KICKEDFROMCOMPLAINTS");
			send(ent, 1, "m -1");
			return;
		}
		SV_SendServerCommand(&sv.clients[t->ps.ps.client_num], 0,
				     "e \"\x15^1\x14GAME_WARNING\x15^7: \x14GAME_COMPLAINTFILEDAGAINST\x15%d\"", left);
		send(ent, 1, "m -1");
		return;
	}
	c->sess.complaint_end_time = -1;
	c->sess.complaint_client = -1;
	if (!level.vote_time) {
		send(ent, 0, "e \"GAME_NOVOTEINPROGRESS\"");
		return;
	}
	if (c->ps.ps.eflags & EF_VOTED) {
		send(ent, 0, "e \"GAME_VOTEALREADYCAST\"");
		return;
	}
	if (c->sess.cs.team == TEAM_SPECTATOR) {
		send(ent, 0, "e \"GAME_NOSPECTATORVOTE\"");
		return;
	}
	send(ent, 0, "e \"GAME_VOTECAST\"");
	c->ps.ps.eflags |= EF_VOTED;
	SDL_strlcpy(a, Cmd_Argv(1), sizeof a);
	char num[16];
	if (vote_yes(a)) {
		snprintf(num, sizeof num, "%i", ++level.vote_yes);
		SV_SetConfigstring(CS_VOTE_TIME + 2, num);
	} else {
		snprintf(num, sizeof num, "%i", ++level.vote_no);
		SV_SetConfigstring(CS_VOTE_TIME + 3, num);
	}
}

// Cmd_SetViewpos_f 0x2001f660: setviewpos x y z yaw
static void Cmd_SetViewpos_f(gentity_t *ent)
{
	if (!sv_cheats.integer) {
		send(ent, 0, "e \"GAME_CHEATSNOTENABLED\"");
		return;
	}
	if (Cmd_Argc() != 5) {
		send(ent, 0, "e \"GAME_USAGE\x15: setviewpos x y z yaw\"");
		return;
	}
	float origin[3], angles[3] = {0, 0, 0};
	for (int i = 0; i < 3; i++)
		origin[i] = (float)atof(Cmd_Argv(i + 1));
	angles[1] = (float)atof(Cmd_Argv(4));
	TeleportPlayer(ent, origin, angles);
}

// Cmd_Activate_f 0x2001f7d0 (+activate): leaves a mounted gun, else uses what the cursor hint
// shows: doors, trigger_use, items, turrets, script_brushmodels, checkpoints. 0: nothing to use
int Cmd_Activate_f(gentity_t *ent)
{
	if (!Scr_IsSystemActive())
		return 0;
	if (ent->active) {
		ent->active = ent->client->ps.ps.eflags & EF_TURRET_STANCES ? 2 : 0;
		return 1;
	}
	G_CheckForCursorHints(ent);
	int hint = ent->client->ps.ps.cursor_hint_ent;
	if (hint == ENTITYNUM_NONE)
		return 0;
	gentity_t *e = &g_entities[hint];
	uint16_t cls = e->classname;
	if (!cls)
		return 1;
	if (cls == scr_const.func_door || cls == scr_const.func_door_rotating) {
		G_TryDoor(e, ent);
		return 1;
	}
	if (cls == scr_const.trigger_use) {
		Scr_AddEntity(ent);
		Scr_NotifyNum(e->s.number, 0, scr_const.trigger, 1);
		e->use(e, ent, ent);
		return 1;
	}
	if (e->s.etype == ET_ITEM) {
		Scr_AddEntity(ent);
		Scr_NotifyNum(e->s.number, 0, scr_const.touch, 1);
		if (e->touch) {
			e->active = 1;
			e->touch(e, ent, 0);
		}
		return 1;
	}
	if (e->s.etype == ET_TURRET) {
		if (!G_IsTurretUsable(e, ent))
			return 0;
		e->use(e, ent, ent);
		return 1;
	}
	if (cls == scr_const.misc_flak && !e->active) { // no map spawns one in MP; GSC spawn("misc_flak") can
		// 0x2003c690: the user in front of it (its forward from its angles against the direction to them)
		double yaw = e->r.current_angles[1] * 0.017453292f, pitch = (float)(e->r.current_angles[0] * 0.017453292f);
		float fwd[3] = {(float)(cos(pitch) * cos(yaw)), (float)(cos(pitch) * sin(yaw)), (float)-sin(pitch)}, dir[3];
		for (int i = 0; i < 3; i++)
			dir[i] = ent->r.current_origin[i] - e->r.current_origin[i];
		float len = sqrtf(DotProduct(dir, dir));
		if (len != 0)
			for (int i = 0; i < 3; i++)
				dir[i] *= 1.0f / len;
		if (!(DotProduct(fwd, dir) > 0) || ent->client->ps.ps.grenade_time_left) // not while cooking a grenade
			return 0;
		e->active = ent->active = 1;
		e->r.owner_num = ent->s.number;
		// its angles kept in key, harc and varc (0x28c..0x294, the raw floats)
		memcpy(&e->key, &e->r.current_angles[0], 4);
		e->harc = e->r.current_angles[1], e->varc = e->r.current_angles[2];
		return 1;
	}
	if (cls == scr_const.script_brushmodel) {
		Scr_AddEntity(ent);
		Scr_NotifyNum(e->s.number, 0, scr_const.trigger, 1);
		if (e->use)
			e->use(e, ent, ent);
		return 1;
	}
	if (cls == scr_const.team_WOLF_checkpoint && e->count != ent->client->sess.cs.team)
		e->health++;
	return 1;
}

// Cmd_EntityCount_f 0x2001fa10
static void Cmd_EntityCount_f(gentity_t *ent)
{
	(void)ent;
	if (sv_cheats.integer)
		G_Printf("entity count = %i\n", level.num_entities);
}

// Cmd_MenuResponse_f 0x2001fa30: mr <serverid> <menu> <response> -> the "menuresponse" notify
// (menu name, response); a malformed one is "bad"
static void Cmd_MenuResponse_f(gentity_t *ent)
{
	char menu[1024] = "", response[1024] = "bad";
	if (Cmd_Argc() == 4) {
		int id = atoi(Cmd_Argv(1)); // compared with sv_serverId and ignored, as the DLL
		(void)id;
		SDL_strlcpy(menu, Cmd_Argv(2), sizeof menu);
		int n = atoi(menu);
		if (n >= 0 && n < 32)
			SV_GetConfigstring(CS_SCRIPT_MENUS + n, menu, sizeof menu);
		SDL_strlcpy(response, Cmd_Argv(3), sizeof response);
	}
	Scr_AddString(response);
	Scr_AddString(menu);
	Scr_NotifyNum(ent->s.number, 0, scr_const.menuresponse, 2);
}

// ClientCommand 0x2001fb60: chat and score always, the rest not at the intermission
void ClientCommand(int n)
{
	gentity_t *ent = &g_entities[n];
	if (!ent->client)
		return;
	char cmd[1024];
	SDL_strlcpy(cmd, Cmd_Argv(0), sizeof cmd);
	int argc = Cmd_Argc();
	if (!Q_stricmp(cmd, "say")) {
		if (argc > 1)
			G_Say(ent, NULL, SAY_ALL, ConcatArgs(1));
	} else if (!Q_stricmp(cmd, "say_team")) {
		if (argc > 1)
			G_Say(ent, NULL, SAY_TEAM, ConcatArgs(1));
	} else if (!Q_stricmp(cmd, "vsay")) {
		if (argc > 1)
			G_Voice(ent, NULL, SAY_ALL, ConcatArgs(1), 0);
	} else if (!Q_stricmp(cmd, "vsay_team")) {
		if (argc > 1)
			G_Voice(ent, NULL, SAY_TEAM, ConcatArgs(1), 0);
	} else if (!Q_stricmp(cmd, "tell"))
		Cmd_Tell_f(ent);
	else if (!Q_stricmp(cmd, "score"))
		DeathmatchScoreboardMessage(ent);
	else if (ent->client->ps.ps.pm_type == PM_INTERMISSION)
		return;
	else if (!Q_stricmp(cmd, "mr"))
		Cmd_MenuResponse_f(ent);
	else if (!Q_stricmp(cmd, "give"))
		Cmd_Give_f(ent);
	else if (!Q_stricmp(cmd, "take"))
		Cmd_Take_f(ent);
	else if (!Q_stricmp(cmd, "god"))
		Cmd_God_f(ent);
	else if (!Q_stricmp(cmd, "notarget"))
		Cmd_Notarget_f(ent);
	else if (!Q_stricmp(cmd, "noclip"))
		Cmd_Noclip_f(ent);
	else if (!Q_stricmp(cmd, "ufo"))
		Cmd_UFO_f(ent);
	else if (!Q_stricmp(cmd, "kill"))
		Cmd_Kill_f(ent);
	else if (!Q_stricmp(cmd, "follownext"))
		Cmd_FollowCycle_f(ent, 1);
	else if (!Q_stricmp(cmd, "followprev"))
		Cmd_FollowCycle_f(ent, -1);
	else if (!Q_stricmp(cmd, "where"))
		Cmd_Where_f(ent);
	else if (!Q_stricmp(cmd, "callvote"))
		Cmd_CallVote_f(ent);
	else if (!Q_stricmp(cmd, "vote"))
		Cmd_Vote_f(ent);
	else if (!Q_stricmp(cmd, "gc"))
		Cmd_GameCommand_f(ent);
	else if (!Q_stricmp(cmd, "setviewpos"))
		Cmd_SetViewpos_f(ent);
	else if (!Q_stricmp(cmd, "entitycount"))
		Cmd_EntityCount_f(ent);
	else
		send(ent, 0, "e \"GAME_UNKNOWNCLIENTCOMMAND\x15%s\"", cmd);
}
