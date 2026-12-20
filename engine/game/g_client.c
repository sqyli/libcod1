// libcod1 engine: clients' connection, userinfo, spawning and script fields (g_client_mp.c
// 0x20019880..0x2001a888, g_client_fields_mp.c 0x20019130..0x20019850).
#include "g_local.h"
#include "server.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// CalculateRanks 0x200264c0: the connected clients sorted (spectators and connecting ones last,
// then by score, fewer deaths first) with the DLL's qsort; the voters are the non-spectators in the game
static int SortRanks(const void *a, const void *b) // 0x20026420
{
	const gclient_t *ca = &level.clients[*(const int *)a], *cb = &level.clients[*(const int *)b];
	if (ca->sess.connected == CON_CONNECTING)
		return 1;
	if (cb->sess.connected == CON_CONNECTING)
		return -1;
	if (ca->sess.cs.team == TEAM_SPECTATOR) {
		if (cb->sess.cs.team != TEAM_SPECTATOR)
			return 1;
		return ca > cb ? 1 : ca < cb ? -1 : 0;
	}
	if (cb->sess.cs.team == TEAM_SPECTATOR)
		return -1;
	if (ca->sess.score > cb->sess.score)
		return -1;
	if (ca->sess.score < cb->sess.score)
		return 1;
	if (ca->sess.deaths < cb->sess.deaths)
		return -1;
	return ca->sess.deaths > cb->sess.deaths;
}

void CalculateRanks(void)
{
	level.num_connected_clients = 0;
	level.num_voting_clients = 0;
	for (int i = 0; i < level.maxclients; i++) {
		if (!level.clients[i].sess.connected)
			continue;
		level.sorted_clients[level.num_connected_clients++] = i;
		if (level.clients[i].sess.cs.team != TEAM_SPECTATOR && level.clients[i].sess.connected == CON_CONNECTED)
			level.num_voting_clients++;
	}
	UI_Qsort(level.sorted_clients, level.num_connected_clients, SortRanks);
	level.update_scoreboard = 1;
}

// -- script fields (table 0x20055c00): set with (client, field index)

typedef struct client_field_s {
	const char *name;
	int ofs, type; // the generic setter's types (g_spawn.c), -1: by its functions only
	void (*set)(gclient_t *c, const struct client_field_s *f);
	void (*get)(gclient_t *c, const struct client_field_s *f);
} client_field_t;

static void ClientScr_ReadOnly(gclient_t *c, const client_field_t *f) // 0x20019130
{
	(void)c;
	Scr_Error("player field %s is read-only\n", f->name);
}

static void ClientScr_SetSessionTeam(gclient_t *c, const client_field_t *f) // 0x20019150
{
	(void)f;
	unsigned s = Scr_GetConstString(0);
	if (s == scr_const.axis)
		c->sess.cs.team = TEAM_AXIS;
	else if (s == scr_const.allies)
		c->sess.cs.team = TEAM_ALLIES;
	else if (s == scr_const.spectator)
		c->sess.cs.team = TEAM_SPECTATOR;
	else if (s == scr_const.none)
		c->sess.cs.team = TEAM_FREE;
	else
		Scr_Error("'%s' is an illegal sessionteam string. Must be allies, axis, none, or spectator.", SL_ConvertToString((uint16_t)s));
	ClientUserinfoChanged((int)(c - level.clients));
	CalculateRanks();
}

static void ClientScr_GetSessionTeam(gclient_t *c, const client_field_t *f) // 0x20019200
{
	(void)f;
	static const uint16_t *const names[] = {&scr_const.none, &scr_const.axis, &scr_const.allies, &scr_const.spectator};
	if ((unsigned)c->sess.cs.team < 4)
		Scr_AddConstString(*names[c->sess.cs.team]);
}

static void ClientScr_SetSessionState(gclient_t *c, const client_field_t *f) // 0x20019280
{
	(void)f;
	unsigned s = Scr_GetConstString(0);
	if (s == scr_const.playing)
		c->sess.session_state = SESS_STATE_PLAYING;
	else if (s == scr_const.dead)
		c->sess.session_state = SESS_STATE_DEAD;
	else if (s == scr_const.spectator)
		c->sess.session_state = SESS_STATE_SPECTATOR;
	else if (s == scr_const.intermission)
		c->sess.session_state = SESS_STATE_INTERMISSION;
	else
		Scr_Error("'%s' is an illegal sessionstate string. Must be playing, dead, spectator, or intermission.",
			  SL_ConvertToString((uint16_t)s));
}

static void ClientScr_GetSessionState(gclient_t *c, const client_field_t *f) // 0x20019310
{
	(void)f;
	static const uint16_t *const names[] = {&scr_const.playing, &scr_const.dead, &scr_const.spectator, &scr_const.intermission};
	if ((unsigned)c->sess.session_state < 4)
		Scr_AddConstString(*names[c->sess.session_state]);
}

static void ClientScr_SetMaxHealth(gclient_t *c, const client_field_t *f) // 0x20019390
{
	(void)f;
	c->sess.max_health = Scr_GetInt(0);
	if (c->sess.max_health < 1)
		c->sess.max_health = 1;
	if (c->sess.max_health < c->ps.ps.stats[STAT_HEALTH])
		c->ps.ps.stats[STAT_HEALTH] = c->sess.max_health;
	g_entities[c - level.clients].health = c->ps.ps.stats[STAT_HEALTH];
	c->ps.ps.stats[STAT_MAX_HEALTH] = c->sess.max_health;
}

static void ClientScr_SetScore(gclient_t *c, const client_field_t *f) // 0x20019410
{
	(void)f;
	c->sess.score = Scr_GetInt(0);
	CalculateRanks();
}

static void ClientScr_SetSpectatorClient(gclient_t *c, const client_field_t *f) // 0x20019430
{
	(void)f;
	int n = Scr_GetInt(0);
	if (n < -1 || n >= MAX_CLIENTS)
		Scr_Error("spectatorclient can only be set to -1, or a valid client number");
	c->sess.force_spectator_client = n;
}

static void ClientScr_SetStatusIcon(gclient_t *c, const client_field_t *f) // 0x20019470
{
	(void)f;
	c->sess.status_icon = GScr_GetStatusIconIndex(Scr_GetString(0));
}

static void add_configstring(int index) // the icon's name (configstring 20 + n, 28 + n)
{
	char buf[1024];
	SV_GetConfigstring(index, buf, sizeof buf);
	Scr_AddString(buf);
}

static void ClientScr_GetStatusIcon(gclient_t *c, const client_field_t *f) // 0x20019490
{
	(void)f;
	if (!c->sess.status_icon)
		Scr_AddString("");
	else if (c->sess.status_icon < 9)
		add_configstring(CS_STATUS_ICONS - 1 + c->sess.status_icon);
}

static void ClientScr_SetHeadIcon(gclient_t *c, const client_field_t *f) // 0x20019530
{
	(void)f;
	g_entities[c - level.clients].s.head_icon = GScr_GetHeadIconIndex(Scr_GetString(0));
}

static void ClientScr_GetHeadIcon(gclient_t *c, const client_field_t *f) // 0x20019580
{
	(void)f;
	int icon = g_entities[c - level.clients].s.head_icon;
	if (!icon)
		Scr_AddString("");
	else if (icon < 16)
		add_configstring(CS_HEADICONS + icon);
}

// 0x20019640. Kept from the DLL: any other string means spectator; "spectator" is the error
static void ClientScr_SetHeadIconTeam(gclient_t *c, const client_field_t *f)
{
	(void)f;
	int *team = &g_entities[c - level.clients].s.head_icon_team;
	unsigned s = Scr_GetConstString(0);
	if (s == scr_const.none)
		*team = TEAM_FREE;
	else if (s == scr_const.allies)
		*team = TEAM_ALLIES;
	else if (s == scr_const.axis)
		*team = TEAM_AXIS;
	else if (s != scr_const.spectator)
		*team = TEAM_SPECTATOR;
	else
		Scr_Error("'%s' is an illegal head icon team string. Must be none, allies, axis, or spectator.",
			  SL_ConvertToString((uint16_t)s));
}

static void ClientScr_GetHeadIconTeam(gclient_t *c, const client_field_t *f) // 0x200196f0
{
	(void)f;
	int team = g_entities[c - level.clients].s.head_icon_team;
	Scr_AddConstString(team == TEAM_AXIS ? scr_const.axis : team == TEAM_ALLIES ? scr_const.allies
								 : team == TEAM_SPECTATOR ? scr_const.spectator : scr_const.none);
}

// 0x20019770 / 0x200197a0: seconds outside, ms inside
static void ClientScr_SetArchiveTime(gclient_t *c, const client_field_t *f)
{
	(void)f;
	c->sess.archive_time = (int)((double)Scr_GetFloat(0) * 1000.0f);
}

static void ClientScr_GetArchiveTime(gclient_t *c, const client_field_t *f)
{
	(void)f;
	Scr_AddFloat((float)c->sess.archive_time * 0.001f);
}

#define COFS(x) (int)offsetof(gclient_t, x)
static const client_field_t g_client_fields[] = {
	{"name", COFS(sess.cs.name), F_LSTRING, ClientScr_ReadOnly, NULL},
	{"sessionteam", 0, -1, ClientScr_SetSessionTeam, ClientScr_GetSessionTeam},
	{"sessionstate", 0, -1, ClientScr_SetSessionState, ClientScr_GetSessionState},
	{"maxhealth", COFS(sess.max_health), F_INT, ClientScr_SetMaxHealth, NULL},
	{"handicap", COFS(sess.handicap), F_INT, ClientScr_ReadOnly, NULL},
	{"score", COFS(sess.score), F_INT, ClientScr_SetScore, NULL},
	{"deaths", COFS(sess.deaths), F_INT, NULL, NULL},
	{"statusicon", 0, -1, ClientScr_SetStatusIcon, ClientScr_GetStatusIcon},
	{"headicon", 0, -1, ClientScr_SetHeadIcon, ClientScr_GetHeadIcon},
	{"headiconteam", 0, -1, ClientScr_SetHeadIconTeam, ClientScr_GetHeadIconTeam},
	{"spectatorclient", COFS(sess.force_spectator_client), F_INT, ClientScr_SetSpectatorClient, NULL},
	{"archivetime", COFS(sess.archive_time), F_FLOAT, ClientScr_SetArchiveTime, ClientScr_GetArchiveTime},
	{"pers", COFS(sess.pers), F_OBJECT, ClientScr_ReadOnly, NULL},
};

// GScr_AddFieldsForClient 0x200197c0 (the DLL's types 3 count as generic: its 0..5 and 7)
void GScr_AddFieldsForClient(void)
{
	for (int i = 0; i < (int)(sizeof g_client_fields / sizeof *g_client_fields); i++)
		Scr_AddClassField((unsigned)g_entity_class_id, g_client_fields[i].name, (unsigned)i | 0xc000);
}

void Scr_SetClientField(gclient_t *c, int i) // 0x20019820
{
	const client_field_t *f = &g_client_fields[i];
	if (f->set)
		f->set(c, f);
	else
		Scr_SetGenericField((char *)c + f->ofs, f->type);
}

void Scr_GetClientField(gclient_t *c, int i) // 0x20019850
{
	const client_field_t *f = &g_client_fields[i];
	if (f->get)
		f->get(c, f);
	else
		Scr_GetGenericField((const char *)c + f->ofs, f->type);
}

// -- view angles

// SetClientViewAngle 0x20019880: prone, the view stays within 45 degrees of the body's yaw and
// -15..45 of its pitch, the excess going into delta_angles; then the delta from the usercmd's
void SetClientViewAngle(gentity_t *ent, const float angle[3])
{
	gclient_t *client = ent->client;
	playerstate_t *ps = &client->ps.ps;
	float pitch = angle[0], yaw = angle[1], roll = angle[2];
	if (ps->pm_flags & PMF_PRONE && !(ps->eflags & EF_TURRET_STANCES)) {
		float d = G_AngleNormalize180(G_AngleNormalize180(ps->prone_direction - yaw));
		if (d > 45 || d < -45) {
			d = d > 45 ? d - 45 : d + 45;
			ps->delta_angles[1] += G_ANGLE2SHORT(d);
			int s = d > 0 ? G_ANGLE2SHORT((double)ps->prone_direction - 45)
				      : (int)((double)ps->prone_direction * (double)(65536 / 360.0f) + 8192) & 0xffff;
			yaw = (float)s * (360.0f / 65536);
		}
		d = G_AngleNormalize180(G_AngleNormalize180(ps->prone_torso_pitch - pitch));
		if (d > 45 || d < -15) {
			d = d > 45 ? d - 45 : d + 15;
			ps->delta_angles[0] += G_ANGLE2SHORT(d);
			pitch = G_AngleNormalize180(d > 0 ? ps->prone_torso_pitch - 45 : ps->prone_torso_pitch + 15);
		}
	}
	ps->delta_angles[0] = G_ANGLE2SHORT(pitch) - client->sess.cmd.angles[0];
	ps->delta_angles[1] = G_ANGLE2SHORT(yaw) - client->sess.cmd.angles[1];
	ps->delta_angles[2] = G_ANGLE2SHORT(roll) - client->sess.cmd.angles[2];
	VectorSet(ent->r.current_angles, pitch, yaw, roll);
	VectorCopy(ent->r.current_angles, ps->viewangles);
}

// -- userinfo

// ClientCleanName 0x20019b40: leading spaces dropped, at most 3 spaces in a row, colors kept but
// ^0-like codes (low 3 bits 0) dropped; "UnnamedPlayer" when nothing is left
static void ClientCleanName(const char *in, char *out, int size)
{
	int len = 0, spaces = 0, chars = 0;
	char *p = out;
	*out = 0;
	for (const unsigned char *s = (const unsigned char *)in; *s;) {
		unsigned char c = *s++;
		// fix: control bytes dropped, a color code's too (0x14-0x16 are the server's localization
		// markers: a name carrying them made clients translate keys of its own; docs/patches.md)
		if (c < ' ' || (c == '^' && *s && *s < ' '))
			continue;
		if (!*out && c == ' ')
			continue;
		if (c == '^') {
			if (!*s)
				break;
			if (*s & 7) {
				if (len > size - 3)
					break;
				*p++ = '^';
				*p++ = (char)*s;
				len += 2;
			}
			s++;
			continue;
		}
		if (c == ' ') {
			if (++spaces > 3)
				continue;
		} else
			spaces = 0;
		if (len > size - 2)
			break;
		*p++ = (char)c;
		chars++, len++;
	}
	*p = 0;
	if (!*out || !chars) {
		strncpy(out, "UnnamedPlayer", (size_t)size - 2);
		out[size - 2] = 0;
	}
}

// ClientUserinfoChanged 0x20019c00: local, item prediction, the name (while clientNameMode is
// manual a connected player's change waits in the netname), the handicap; the anim info's name/team
void ClientUserinfoChanged(int n)
{
	gclient_t *client = g_entities[n].client;
	char info[MAX_INFO_STRING];
	SDL_strlcpy(info, sv.clients[n].userinfo, sizeof info);
	if (strchr(info, '"') || strchr(info, ';'))
		strcpy(info, "\\name\\badinfo");
	const char *ip = Info_ValueForKey(info, "ip");
	if (ip && !strcmp(ip, "localhost"))
		client->sess.local_client = 1;
	client->sess.predict_item_pickup = atoi(Info_ValueForKey(info, "cg_predictItems")) != 0;
	if (client->sess.connected == CON_CONNECTED && level.client_name_mode)
		ClientCleanName(Info_ValueForKey(info, "name"), client->sess.netname, 32);
	else {
		ClientCleanName(Info_ValueForKey(info, "name"), client->sess.cs.name, 32);
		strncpy(client->sess.netname, client->sess.cs.name, 31);
		client->sess.netname[31] = 0;
	}
	client->sess.handicap = atoi(Info_ValueForKey(info, "handicap"));
	if (client->sess.handicap < 1 || client->sess.handicap > 100)
		client->sess.handicap = 100;
	clientinfo_t *ci = &bg_clientinfo[n];
	ci->client_num = n;
	strncpy(ci->name, client->sess.cs.name, 31);
	ci->name[31] = 0;
	ci->team = client->sess.cs.team;
}

// ClientConnect 0x20019e00: a spectator, its script pers object given; the password unless local
const char *ClientConnect(int n, uint16_t pers)
{
	gentity_t *ent = &g_entities[n];
	gclient_t *client = &level.clients[n];
	memset(client, 0, sizeof *client);
	struct xanim_tree_s *tree = bg_clientinfo[n].tree;
	memset(&bg_clientinfo[n], 0, sizeof bg_clientinfo[n]);
	bg_clientinfo[n].tree = tree;
	bg_clientinfo[n].info_valid = 1;
	bg_clientinfo[n].unused_4 = 1;
	client->sess.connected = CON_CONNECTING;
	client->sess.pers = pers;
	client->sess.cs.team = TEAM_SPECTATOR;
	client->sess.session_state = SESS_STATE_SPECTATOR;
	client->spectator_client = -1;
	client->sess.force_spectator_client = -1;
	G_InitGentity(ent);
	ent->client = client;
	ent->touch = NULL;
	ent->pain = NULL;
	client->sess.cs.client_num = n;
	client->ps.ps.client_num = n;
	client->ps.ps.eflags = EF_CAPSULE;
	ent->r.svflags = SVF_CAPSULE;
	client->sess.complaint_client = -1;
	client->sess.complaint_end_time = -1;
	ClientUserinfoChanged(n);
	char info[MAX_INFO_STRING];
	SDL_strlcpy(info, sv.clients[n].userinfo, sizeof info);
	if (strcmp(Info_ValueForKey(info, "ip"), "localhost")) {
		const char *pw = Info_ValueForKey(info, "password");
		if (g_password.string[0] && Q_stricmp(g_password.string, "none") && strcmp(g_password.string, pw)) {
			G_FreeEntity(ent);
			return "GAME_INVALIDPASSWORD";
		}
	}
	Scr_FreeThread(Scr_ExecEntThreadNum(ent->s.number, 0, g_scr.gametype_player_connect, 0));
	CalculateRanks();
	return NULL;
}

// ClientBegin 0x2001a000
void ClientBegin(int n)
{
	level.clients[n].sess.connected = CON_CONNECTED;
	CalculateRanks();
	Scr_NotifyNum(n, 0, scr_const.begin, 0);
}

// G_SetClientContents 0x20017a60: a body unless noclipping or dead
void G_SetClientContents(gentity_t *ent)
{
	gclient_t *c = ent->client;
	if (!c->noclip && !c->ufo)
		ent->r.contents = c->sess.session_state != SESS_STATE_DEAD ? CONTENTS_BODY : 0;
	else
		ent->r.contents = 0;
}

// ClientSpawn 0x2001a050: all but the session cleared, a fresh playerstate at origin/angles, one
// think and end frame run at once
void ClientSpawn(gentity_t *ent, const float origin[3], const float angles[3])
{
	gclient_t *client = ent->client;
	playerstate_t *ps = &client->ps.ps;
	int index = (int)(ent - g_entities);
	if (ps->pm_flags & PMF_PLAYING && ps->eflags & EF_TURRET_STANCES)
		G_ClientStopUsingTurret(&g_entities[ps->viewlocked_ent]);
	G_EntUnlink(ent);
	if (ent->r.linked)
		SV_UnlinkEntity((sv_gentity_t *)ent);
	ent->s.ground_entity_num = ENTITYNUM_NONE;
	Scr_SetString(&ent->classname, scr_const.player);
	ent->clipmask = MASK_PLAYERSOLID;
	ent->r.svflags |= SVF_NOCLIENT;
	ent->takedamage = 0;
	G_SetClientContents(ent);
	ent->die = player_die;
	ent->waterlevel = ent->watertype = 0;
	ent->flags = FL_SUPPORTS_LINKTO;
	VectorCopy(g_player_mins, ent->r.mins);
	VectorCopy(g_player_maxs, ent->r.maxs);
	int spawn_count = ps->stats[STAT_SPAWN_COUNT], eflags = ps->eflags;
	client_session_t sess = client->sess;
	memset(client, 0, sizeof *client);
	client->sess = sess;
	ps->stats[STAT_MAX_HEALTH] = client->sess.max_health;
	ps->stats[STAT_SPAWN_COUNT] = spawn_count + 1;
	client->sess.cs.client_num = index;
	ps->client_num = index;
	ps->eflags = (eflags & (EF_TELEPORT_BIT | 0x20000)) | EF_CAPSULE;
	client->spectator_client = -1;
	memcpy(&client->sess.cmd, &sv.clients[index].last_usercmd, sizeof client->sess.cmd);
	ps->eflags ^= EF_TELEPORT_BIT;
	VectorCopy(ent->r.mins, ps->mins);
	VectorCopy(ent->r.maxs, ps->maxs);
	ps->prone_view_height = bg_viewheight_prone.integer;
	ps->crouch_view_height = bg_viewheight_crouched.integer;
	ps->stand_view_height = bg_viewheight_standing.integer;
	ps->dead_view_height = 8;
	ps->view_height_target = bg_viewheight_standing.integer;
	ps->view_height_current = (float)bg_viewheight_standing.integer;
	ps->walk_speed_scale = 0.4f;
	ps->run_speed_scale = 1;
	ps->prone_speed_scale = 0.15f;
	ps->crouch_speed_scale = 0.65f;
	ps->strafe_speed_scale = 0.8f;
	ps->back_speed_scale = 0.7f;
	ps->lean_speed_scale = 0.4f;
	ps->friction = 1;
	ps->view_height_lerp_time = 0;
	ps->view_height_lerp_pos_adj = 0;
	ent->s.pos.type = TR_STATIONARY;
	ent->s.pos.time = ent->s.pos.duration = 0;
	VectorCopy(origin, ent->s.pos.base);
	VectorClear(ent->s.pos.delta);
	VectorCopy(origin, ent->r.current_origin);
	VectorCopy(origin, ps->origin);
	ps->pm_flags |= PMF_RESPAWNED;
	SetClientViewAngle(ent, angles);
	client->inactivity_time = g_inactivity.integer * 1000 + level.time;
	client->latched_buttons = client->latched_wbuttons = 0;
	usercmd_t cmd;
	memset(&cmd, 0, sizeof cmd);
	cmd.server_time = level.time;
	cmd.angles[0] = -ps->delta_angles[0];
	cmd.angles[1] = -ps->delta_angles[1];
	cmd.angles[2] = -ps->delta_angles[2];
	ps->command_time = level.time - 100;
	ClientEndFrame(ent);
	ClientThink_real(ent, &cmd);
	BG_PlayerStateToEntityState(ps, &ent->s, 1);
}

// ClientDisconnect 0x2001a460: the script told first; whoever followed the player moves on, a
// complaint against them is dropped
void ClientDisconnect(int n)
{
	gentity_t *ent = &g_entities[n];
	gclient_t *client = &level.clients[n];
	Scr_AddString("disconnect");
	Scr_AddString("-1");
	Scr_NotifyNum(ent->s.number, 0, scr_const.menuresponse, 2);
	for (int i = 0; i < level.maxclients; i++) {
		gclient_t *c = &level.clients[i];
		if (c->sess.connected && c->sess.session_state == SESS_STATE_SPECTATOR && c->spectator_client == n &&
		    !Cmd_FollowCycle_f(&g_entities[i], 1))
			StopFollowing(&g_entities[i]);
	}
	for (int i = 0; i < level.maxclients; i++)
		if (level.clients[i].sess.complaint_client == n) {
			level.clients[i].sess.complaint_client = -1;
			level.clients[i].sess.complaint_end_time = 0;
			SV_SendServerCommand(&sv.clients[i], 1, "m -2");
			break;
		}
	HudElem_ClientDisconnect(ent);
	Scr_FreeThread(Scr_ExecEntThreadNum(ent->s.number, 0, g_scr.gametype_player_disconnect, 0));
	G_FreeEntity(ent);
	client->sess.connected = CON_DISCONNECTED;
	memset(&client->sess.cs, 0, sizeof client->sess.cs);
	CalculateRanks();
}

// 0x2001a630: the eye leaned (BG_AddLeanToPosition)
void G_AddLean(const gentity_t *ent, float pos[3])
{
	BG_AddLeanToPosition(pos, ent->client->ps.ps.viewangles[1], ent->client->ps.ps.leanf, 16, 20);
}

// G_GetNonPVSFriendlyInfo 0x2001a660: the next teammate alive (after `last`) outside the
// snapshot from `origin`, packed for the compass: number, x and y offsets in quarters (scaled
// down together past 1024), yaw in 256ths. Kept from the DLL: equal scales (both axes too far
// by the same factor) leave both unscaled, then clamped
int G_GetNonPVSFriendlyInfo(const gentity_t *ent, const float origin[3], int last)
{
	int team = ent->client->sess.cs.team;
	if (team == TEAM_FREE || team == TEAM_SPECTATOR)
		return 0;
	int start = last == 0x3ff ? 0 : last + 1;
	for (int i = 0; i < MAX_CLIENTS; i++) {
		int n = (start + i) % MAX_CLIENTS;
		const gentity_t *e = &g_entities[n];
		if (!e->inuse || e->s.etype != ET_PLAYER || e->s.eflags & EF_DEAD || !e->client || e->client->sess.cs.team != team ||
		    SV_InSnapshot(origin, e->s.number))
			continue;
		int x = (int)((double)e->r.current_origin[0] - origin[0] + 0.5);
		float dy = e->r.current_origin[1] - origin[1];
		int y = (int)((double)dy + 0.5);
		double sx = 1; // left in its x87 register
		float sy = 1;
		if (x > 1024)
			sx = 1024.0 / x;
		else if (x < -1022)
			sx = -1022.0 / x;
		if (y > 1024)
			sy = (float)(1024.0 / y);
		else if (y < -1022)
			sy = (float)(-1022.0 / y);
		if (sx < 1 || sy < 1) {
			if (sx < sy)
				y = (int)((double)y * sx);
			else if (sy < sx)
				x = (int)((double)x * sy);
		}
		x = x > 1024 ? 1024 : x < -1022 ? -1022 : x;
		y = y > 1024 ? 1024 : y < -1022 ? -1022 : y;
		int yaw = (int)((double)e->r.current_angles[1] * (double)(256 / 360.0f));
		return (((y + 2) / 4 + 255) << 15 & 0xff8000) | (((x + 2) / 4 + 255) << 6 & 0x7fc0) | yaw << 24 | (e->s.number & 0x3f);
	}
	return 0;
}
