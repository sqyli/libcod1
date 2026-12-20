// libcod1 engine: team helpers (g_team_mp.c 0x20039590..0x20039b20): target_location (chat locations)
// and the player under each crosshair (ps stats 3 and 4, the client's crosshair names).
#include "g_local.h"
#include "server.h"
#include <math.h>
#include <stdio.h>

#define CS_LOCATIONS 44
#define STAT_IDENT_CLIENT_NUM 3
#define STAT_IDENT_CLIENT_HEALTH 4

// target_location_linkup 0x20039590: once, all of them numbered into the location configstrings
static void target_location_linkup(gentity_t *ent)
{
	(void)ent;
	if (level.location_linked)
		return;
	level.location_linked = 1;
	level.location_head = NULL;
	SV_SetConfigstring(CS_LOCATIONS, "unknown");
	int n = 1;
	for (int i = 0; i < level.num_entities; i++) {
		gentity_t *e = &g_entities[i];
		if (e->classname != scr_const.target_location)
			continue;
		e->health = n;
		SV_SetConfigstring(CS_LOCATIONS + n, SL_ConvertToString(e->message));
		n++;
		e->next_train = level.location_head;
		level.location_head = e;
	}
}

// SP_target_location 0x20039640: "message" names the place; count (0..7) its color
void SP_target_location(gentity_t *self)
{
	Scr_SetString(&self->classname, scr_const.target_location);
	self->think = target_location_linkup;
	self->nextthink = level.time + 200;
	G_SetOrigin(self, self->r.current_origin);
}

// Team_GetLocation 0x20039710: the nearest location in the PVS (the squared distance unrounded
// against the best so far, kept as a float)
static gentity_t *Team_GetLocation(gentity_t *ent)
{
	const float *o = ent->r.current_origin;
	gentity_t *best = NULL;
	float bestlen = 3.0f * 8192 * 8192;
	for (gentity_t *e = level.location_head; e; e = e->next_train) {
		double dx = (double)o[0] - e->r.current_origin[0], dy = (double)o[1] - e->r.current_origin[1],
		       dz = (double)o[2] - e->r.current_origin[2];
		double len = (dx * dx + dy * dy) + dz * dz;
		if (len <= bestlen && SV_InPVS(o, e->r.current_origin)) {
			best = e;
			bestlen = (float)len;
		}
	}
	return best;
}

// Team_GetLocationMsg 0x200397d0
int Team_GetLocationMsg(gentity_t *ent, char *loc, int size)
{
	gentity_t *best = Team_GetLocation(ent);
	if (!best)
		return 0;
	if (best->count) {
		if (best->count < 0)
			best->count = 0;
		if (best->count > 7)
			best->count = 7;
		snprintf(loc, (size_t)size, "\x15%c%c\x14%s\x15^7", '^', best->count + '0', SL_ConvertToString(best->message));
	} else
		snprintf(loc, (size_t)size, "\x14%s\x15", SL_ConvertToString(best->message));
	return 1;
}

// 0x20039870: the player 8192 along the view (point trace, bodies and solids): a teammate (by
// the entities' team field) for players, anyone for the dead and spectators
static void G_UpdateCrosshairClient(gentity_t *ent)
{
	gclient_t *c = ent->client;
	playerstate_t *ps = &c->ps.ps;
	float start[3], fwd[3], end[3];
	if (c->sess.session_state == SESS_STATE_PLAYING) {
		if (c->sess.cs.team == TEAM_FREE) {
			ps->stats[STAT_IDENT_CLIENT_NUM] = -1;
			ps->stats[STAT_IDENT_CLIENT_HEALTH] = 0;
			return;
		}
		float right[3], up[3];
		G_GetPlayerViewDirection(ent, fwd, right, up, start);
	} else {
		float yaw = ps->viewangles[1] * DEG2RAD_F, pitch = ps->viewangles[0] * DEG2RAD_F;
		float sy = (float)sin(yaw), cy = (float)cos(yaw), sp = (float)sin(pitch), cp = (float)cos(pitch);
		fwd[0] = cp * cy, fwd[1] = cp * sy, fwd[2] = -sp;
		G_GetPlayerViewOrigin(ent, start);
		if (ps->view_height_current < 8)
			start[2] = (float)((8.0f - (double)ps->view_height_current) + start[2]);
	}
	for (int i = 0; i < 3; i++)
		end[i] = (float)((double)fwd[i] * 8192.0f + start[i]);
	static const float zero[3] = {0, 0, 0};
	trace_t tr;
	SV_Trace(&tr, start, zero, zero, end, ps->client_num, 0x2000001, 0, 0, NULL, 0);
	int n = tr.entity_num;
	if (n < MAX_CLIENTS && g_entities[n].client &&
	    (c->sess.session_state != SESS_STATE_PLAYING || g_entities[n].team == ent->team)) {
		ps->stats[STAT_IDENT_CLIENT_NUM] = n;
		ps->stats[STAT_IDENT_CLIENT_HEALTH] = g_entities[n].health;
	} else {
		ps->stats[STAT_IDENT_CLIENT_NUM] = -1;
		ps->stats[STAT_IDENT_CLIENT_HEALTH] = 0;
	}
}

// CheckTeamStatus 0x20039ac0: once a server frame, every player not following someone
void CheckTeamStatus(void)
{
	if (level.time == level.last_team_location_time || level.time - level.last_team_location_time < 0)
		return;
	level.last_team_location_time = level.time;
	for (int i = 0; i < sv_maxclients.integer; i++) {
		gentity_t *e = &g_entities[i];
		if (e->inuse && !(e->client->ps.ps.pm_flags & PMF_FOLLOW))
			G_UpdateCrosshairClient(e);
	}
}
