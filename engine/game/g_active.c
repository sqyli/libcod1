// libcod1 engine: the per-client frame (g_active_mp.c, 0x20017160..0x20019124): ClientThink with
// the view/gun angles and pmove, touches, events, the spectators and the intermission, and
// ClientEndFrame (the playerstate to the entity, the body's anims and DObj, compass, hints).
#include "g_local.h"
#include "server.h"
#include <math.h>
#include <string.h>

// the traces pmove runs (0x20038a10, 0x20038b80): capsule bodies
static void G_PmoveTrace(trace_t *tr, const float start[3], const float mins[3], const float maxs[3], const float end[3],
			 int pass_ent, int mask)
{
	SV_Trace(tr, start, mins, maxs, end, pass_ent, mask, 1, 0, NULL, 0);
}

static int G_PmovePointContents(const float p[3], int pass_ent, int mask) { return SV_PointContents(p, pass_ent, mask); }

// P_DamageFeedback 0x20017160: the frame's damage as the view kick (away from where it came from;
// straight up from the world), the HUD's damage direction and blood, a pain event at most every 700 ms
static void P_DamageFeedback(gentity_t *player)
{
	gclient_t *client = player->client;
	playerstate_t *ps = &client->ps.ps;
	if (ps->pm_type >= PM_DEAD || client->damage_blood <= 0 || client->sess.max_health <= 0)
		return;
	int count = client->damage_blood * 100 / client->sess.max_health;
	if (count > 127)
		count = 127;
	float spread = (float)((double)count + ps->aim_spread_scale);
	ps->aim_spread_scale = spread;
	if (spread > 255)
		ps->aim_spread_scale = 255;
	float kick = (float)((double)count * 0.2f);
	if (kick < 5)
		kick = 5;
	else if (kick > 90)
		kick = 90;
	if (client->damage_from_world) {
		client->damage_kick_roll = 0;
		client->damage_kick_pitch = -kick;
		ps->damage_pitch = 255;
		client->damage_from_world = 0;
		ps->damage_yaw = 255;
	} else {
		float angles[3], axis[3][3];
		G_VecToAngles(client->damage_from, angles);
		AnglesToAxis(ps->viewangles, axis);
		const float *d = client->damage_from;
		client->damage_kick_roll = (float)-(((double)axis[1][2] * d[2] + (double)axis[1][1] * d[1] + (double)axis[1][0] * d[0]) * kick);
		client->damage_kick_pitch = (float)(((double)axis[0][2] * d[2] + (double)axis[0][1] * d[1] + (double)axis[0][0] * d[0]) * kick);
		ps->damage_pitch = (int)((double)angles[0] * (double)(256 / 360.0f));
		ps->damage_yaw = (int)((double)angles[1] * (double)(256 / 360.0f));
	}
	if (level.time > player->pain_debounce_time && !(player->flags & FL_GODMODE)) {
		int parm = (int)((double)ps->stats[STAT_HEALTH] / ps->stats[STAT_MAX_HEALTH] * 100.0f);
		parm = parm < 0 ? 0 : parm > 100 ? 100 : parm;
		G_AddEvent(player, EV_PAIN, parm);
		player->pain_debounce_time = level.time + 700;
	}
	ps->damage_event++;
	ps->damage_count = count;
	client->damage_kick_time = level.time - 20;
	client->damage_blood = 0;
}

// the script's "touch" both ways (0x20017380 / 0x20017460)
static void notify_touch(gentity_t *a, gentity_t *b)
{
	if (!Scr_IsSystemActive())
		return;
	Scr_AddEntity(a);
	Scr_NotifyNum(b->s.number, 0, scr_const.touch, 1);
	Scr_AddEntity(b);
	Scr_NotifyNum(a->s.number, 0, scr_const.touch, 1);
}

// ClientImpacts 0x20017380: what the move ran into, once each
static void ClientImpacts(gentity_t *ent, const pmove_t *pm)
{
	for (int i = 0; i < pm->numtouch; i++) {
		int j;
		for (j = 0; j < i; j++)
			if (pm->touchents[j] == pm->touchents[i])
				break;
		if (j != i)
			continue;
		gentity_t *other = &g_entities[pm->touchents[i]];
		notify_touch(other, ent);
		if (other->touch)
			other->touch(other, ent, 0);
		if (ent->touch)
			ent->touch(ent, other, 0);
	}
}

// G_TouchTriggers 0x20017460: the triggers (and items) around a walking player whose box they touch
static const float trigger_range[3] = {40, 40, 52};

static void G_TouchTriggers(gentity_t *ent)
{
	gclient_t *client = ent->client;
	if (!client || client->ps.ps.pm_type >= PM_NOCLIP)
		return;
	const float *o = client->ps.ps.origin;
	float mins[3], maxs[3];
	for (int i = 0; i < 3; i++)
		mins[i] = o[i] - trigger_range[i], maxs[i] = trigger_range[i] + o[i];
	int list[MAX_GENTITIES];
	int n = CM_AreaEntities(mins, maxs, list, MAX_GENTITIES, CONTENTS_TRIGGER_ALL);
	for (int i = 0; i < 3; i++)
		mins[i] = ent->r.mins[i] + o[i], maxs[i] = ent->r.maxs[i] + o[i];
	for (int i = 0; i < n; i++) {
		gentity_t *hit = &g_entities[list[i]];
		if (!hit->touch && !ent->touch)
			continue;
		int touched = hit->s.etype == ET_ITEM ? BG_PlayerTouchesItem(&client->ps.ps, &hit->s, level.time)
						     : SV_EntityContact(mins, maxs, (sv_gentity_t *)hit, 0);
		if (!touched)
			continue;
		notify_touch(ent, hit);
		if (hit->touch)
			hit->touch(hit, ent, 1);
	}
}

static void pmove_setup(pmove_t *pm, gclient_t *client, const usercmd_t *cmd, int mask)
{
	memset(pm, 0, sizeof *pm);
	pm->ps = &client->ps.ps;
	pm->cmd = *cmd;
	pm->oldcmd = client->sess.oldcmd;
	pm->tracemask = mask;
	pm->trace = G_PmoveTrace;
	pm->pointcontents = G_PmovePointContents;
	pm->anim = &bg_pm_anim;
}

// SpectatorThink 0x20017640: following: ADS stops, attack / melee move on; free: noclip-like flight
static void SpectatorThink(gentity_t *ent, const usercmd_t *cmd)
{
	gclient_t *client = ent->client;
	client->oldbuttons = client->buttons;
	client->oldwbuttons = client->wbuttons;
	client->buttons = client->sess.cmd.buttons;
	client->wbuttons = client->sess.cmd.wbuttons;
	if (client->sess.force_spectator_client < 0 && client->spectator_client >= 0 &&
	    (client->oldbuttons ^ client->sess.cmd.buttons) & BUTTON_ADS)
		StopFollowing(ent);
	if (client->buttons & BUTTON_ATTACK && !(client->oldbuttons & BUTTON_ATTACK))
		Cmd_FollowCycle_f(ent, 1);
	else if (client->buttons & BUTTON_MELEE && !(client->oldbuttons & BUTTON_MELEE))
		Cmd_FollowCycle_f(ent, -1);
	if (client->ps.ps.pm_flags & PMF_FOLLOW)
		return;
	client->ps.ps.pm_type = PM_SPECTATOR;
	client->ps.ps.speed = 400;
	pmove_t pm;
	pmove_setup(&pm, client, cmd, 0x800011);
	Pmove(&pm);
	VectorCopy(client->ps.ps.origin, ent->r.current_origin);
	SV_UnlinkEntity((sv_gentity_t *)ent);
}

// ClientInactivityTimer 0x20017790: g_inactivity seconds without moving or firing drop a remote client
static int ClientInactivityTimer(gclient_t *client)
{
	if (!g_inactivity.integer) {
		client->inactivity_time = level.time + 60000;
		client->inactivity_warning = 0;
		return 1;
	}
	const usercmd_t *c = &client->sess.cmd;
	if (c->forward || c->right || c->up || c->buttons & BUTTON_ATTACK) {
		client->inactivity_time = level.time + g_inactivity.integer * 1000;
		client->inactivity_warning = 0;
		return 1;
	}
	if (client->sess.local_client)
		return 1;
	if (level.time > client->inactivity_time) {
		SV_DropClient(&sv.clients[client - level.clients], "GAME_DROPPEDFORINACTIVITY");
		return 0;
	}
	if (level.time > client->inactivity_time - 10000 && !client->inactivity_warning)
		client->inactivity_warning = 1;
	return 1;
}

// ClientEvents 0x200178f0: the move's falls hurt (the event's parm as a percentage of the max
// health, 1.1 times it from 100 up); firing and melee events fire, a drop drops
static void ClientEvents(gentity_t *ent, int old_seq)
{
	gclient_t *client = ent->client;
	playerstate_t *ps = &client->ps.ps;
	if (old_seq < ps->event_sequence - 4)
		old_seq = ps->event_sequence - 4;
	for (int i = old_seq; i < ps->event_sequence; i++) {
		int ev = ps->events[i & 3], parm = ps->event_parms[i & 3];
		if (ev >= EV_FALL_FIRST && ev <= EV_FALL_LAST) {
			if (ent->s.etype != ET_PLAYER)
				return;
			double f = parm >= 100 ? 1.1f : (double)parm * 0.01f;
			if (f == 0)
				continue;
			ent->pain_debounce_time = level.time + 200;
			G_Damage(ent, NULL, NULL, NULL, NULL, (int)(f * ps->stats[STAT_MAX_HEALTH]), 0, MOD_FALLING, 0);
			continue;
		}
		switch (ev) {
		case EV_FIRE_WEAPON:
		case EV_FIRE_WEAPONB:
		case EV_FIRE_WEAPON_LASTSHOT:
		case EV_FIRE_WEAPON_MG42:
			FireWeapon(ent);
			break;
		case EV_FIRE_MELEE:
			FireWeaponMelee(ent);
			break;
		case EV_DROPWEAPON:
			if (ps->weapon && ps->weapons[ps->weapon >> 5] & 1u << (ps->weapon & 31))
				Drop_Weapon(ent, ps->weapon, "tag_weapon_right");
			break;
		}
	}
}

// ClientThink_real 0x20017aa0
void ClientThink_real(gentity_t *ent, usercmd_t *ucmd)
{
	gclient_t *client = ent->client;
	playerstate_t *ps = &client->ps.ps;
	if (client->sess.connected != CON_CONNECTED)
		return;
	if (ucmd->server_time > level.time + 200)
		ucmd->server_time = level.time + 200;
	if (ucmd->server_time < level.time - 1000)
		ucmd->server_time = level.time - 1000;
	int msec = ucmd->server_time - ps->command_time;
	if (msec < 1 && ps->client_num == ent - g_entities)
		return;
	if (msec > 200)
		msec = 200;
	if (pmove_msec.integer < 8)
		Cvar_Set("pmove_msec", "8");
	else if (pmove_msec.integer > 33)
		Cvar_Set("pmove_msec", "33");
	if (pmove_fixed.integer || client->sess.pmove_fixed)
		ucmd->server_time = (ucmd->server_time - 1 + pmove_msec.integer) / pmove_msec.integer * pmove_msec.integer;
	if (client->sess.session_state == SESS_STATE_INTERMISSION) {
		client->oldbuttons = client->buttons;
		client->buttons = client->sess.cmd.buttons;
		client->oldwbuttons = client->wbuttons;
		client->wbuttons = client->sess.cmd.wbuttons;
		return;
	}
	if (client->sess.session_state == SESS_STATE_SPECTATOR) {
		SpectatorThink(ent, ucmd);
		return;
	}
	if (!ClientInactivityTimer(client))
		return;
	int old_seq = ps->event_sequence;
	pmove_t pm;
	pmove_setup(&pm, client, ucmd, ps->pm_type < PM_DEAD ? MASK_PLAYERSOLID : 0x810011);
	pm.pmove_msec = pmove_msec.integer;
	pm.pmove_fixed = client->sess.pmove_fixed | pmove_fixed.integer;
	VectorCopy(ps->origin, client->old_origin);
	client->oldbuttons = client->buttons;
	client->buttons = ucmd->buttons;
	client->latched_buttons = ~client->oldbuttons & ucmd->buttons;
	client->oldwbuttons = client->wbuttons;
	client->wbuttons = ucmd->wbuttons;
	client->latched_wbuttons = ~client->oldwbuttons & ucmd->wbuttons;

	// the view's kick and the gun's angles: aiming, the gun's offset turns the fire direction
	bg_view_state_t vs = {ps, client->damage_kick_time, level.time, client->damage_kick_pitch, client->damage_kick_roll, 0};
	vs.xyspeed = (float)BG_GetSpeed(ps, level.time);
	float view[3], fire[3], gun[3];
	BG_CalculateViewAngles(&vs, view);
	for (int i = 0; i < 3; i++)
		fire[i] = view[i] + ps->viewangles[i];
	BG_CalculateWeaponPosition_Sway(ps, client->sway_offsets, client->sway_angles, client->prev_view_angles, 1, msec);
	bg_weapon_state_t ws = {ps, vs.xyspeed, (float)((double)msec * 0.001f), {0}, client->idle_scale, level.time,
				client->damage_kick_time, client->damage_kick_pitch, client->damage_kick_roll, {0}, {0},
				client->recoil_state, {0}};
	VectorCopy(client->gun_rot, ws.rot);
	VectorCopy(client->recoil, ws.recoil);
	ws.recoil_speed[0] = client->recoil_speed[0], ws.recoil_speed[1] = client->recoil_speed[1];
	VectorCopy(client->sway_angles, ws.sway_angles);
	BG_CalculateWeaponAngles(&ws, gun);
	if (bg_weapons[ps->weapon].aim_down_sight && ps->weapon_pos_frac != 0) {
		float gun_axis[3][3], fire_axis[3][3], axis[3][3];
		AnglesToAxis(gun, gun_axis);
		AnglesToAxis(fire, fire_axis);
		G_MatrixMultiply(gun_axis, fire_axis, axis);
		G_AxisToAngles(axis, fire);
	}
	VectorCopy(ws.rot, client->gun_rot);
	client->idle_scale = ws.idle_scale;
	VectorCopy(ws.recoil, client->recoil);
	client->recoil_speed[0] = ws.recoil_speed[0], client->recoil_speed[1] = ws.recoil_speed[1];
	client->recoil_state = ws.recoil_state;
	client->fire_angles[0] = fire[0], client->fire_angles[1] = fire[1];

	Pmove(&pm);
	ent->s.anim_movetype = (ps->pm_flags & PMF_DUCKED) >> 1;
	if (ps->event_sequence != old_seq) {
		ent->event_time = level.time;
		ent->r.event_time = level.time;
	}
	if (!g_smoothClients.integer)
		BG_PlayerStateToEntityState(ps, &ent->s, 1);
	else
		BG_PlayerStateToEntityStateExtrapolate(ps, &ent->s, ps->command_time, 1);
	VectorCopy(ent->s.pos.base, ent->r.current_origin);
	VectorCopy(pm.mins, ent->r.mins);
	VectorCopy(pm.maxs, ent->r.maxs);
	ent->waterlevel = (uint8_t)pm.waterlevel;
	ent->watertype = (uint8_t)pm.watertype;
	ClientEvents(ent, old_seq);
	SV_LinkEntity((sv_gentity_t *)ent);
	if (!client->noclip)
		G_TouchTriggers(ent);
	VectorCopy(ps->origin, ent->r.current_origin);
	VectorSet(ent->r.current_angles, 0, ps->viewangles[1], 0);
	ClientImpacts(ent, &pm);
	if (ps->event_sequence != old_seq)
		ent->event_time = level.time;
	if (client->latched_buttons & BUTTON_USE)
		Cmd_Activate_f(ent);
}

// ClientThink 0x20018170 (vmMain's GAME_CLIENT_THINK)
void ClientThink(int n)
{
	gentity_t *ent = &g_entities[n];
	gclient_t *client = ent->client;
	client->sess.oldcmd = client->sess.cmd;
	memcpy(&client->sess.cmd, &sv.clients[n].last_usercmd, sizeof client->sess.cmd);
	client->last_cmd_time = level.time;
	if (!g_synchronousClients.integer)
		ClientThink_real(ent, &client->sess.cmd);
}

// G_RunClient 0x200181f0: a linked player (linkto) moves with its parent
void G_RunClient(gentity_t *ent)
{
	gclient_t *client = ent->client;
	if (g_synchronousClients.integer) {
		client->sess.cmd.server_time = level.time;
		ClientThink_real(ent, &client->sess.cmd);
	}
	if (client->noclip)
		return;
	playerstate_t *ps = &client->ps.ps;
	if (ent->tag_info) {
		ps->pm_type = client->sess.session_state != SESS_STATE_DEAD ? PM_NORMAL_LINKED : PM_DEAD_LINKED;
		G_LinkedPlayerFollow(ent);
		VectorCopy(ent->r.current_origin, ps->origin);
	} else if (ps->pm_type == PM_NORMAL_LINKED || ps->pm_type == PM_DEAD_LINKED)
		ps->pm_type--;
}

// IntermissionClientEndFrame 0x20018380
static void IntermissionClientEndFrame(gentity_t *ent)
{
	playerstate_t *ps = &ent->client->ps.ps;
	ent->r.svflags = (ent->r.svflags & ~SVF_PLAYER) | SVF_NOCLIENT;
	ent->takedamage = 0;
	ent->r.contents = 0;
	ps->pm_flags &= ~PMF_PLAYING;
	ps->pm_type = PM_INTERMISSION;
	ps->eflags &= ~(EF_FIRING | EF_TALK);
	ps->viewmodel_index = 0;
}

// SpectatorClientEndFrame 0x200183d0: following, the followed player's playerstate (the script's
// pick through the killcam archive, stepping back 50 ms at a time until one is there)
static void SpectatorClientEndFrame(gentity_t *ent)
{
	gclient_t *client = ent->client;
	ent->takedamage = 0;
	ent->r.contents = 0;
	ent->r.svflags = (ent->r.svflags & ~SVF_PLAYER) | SVF_NOCLIENT;
	client->ps.ps.pm_flags &= ~PMF_PLAYING;
	client->ps.ps.viewmodel_index = 0;
	client->fire_angles[0] = client->fire_angles[1] = 0;
	static g_playerstate_t followed;
	if (client->sess.force_spectator_client >= 0) {
		client->spectator_client = client->sess.force_spectator_client;
		for (;;) {
			if (client->sess.archive_time < 0)
				client->sess.archive_time = 0;
			if (SV_GetArchivedPlayerState(client->sess.force_spectator_client, &client->sess.archive_time, &followed))
				goto found;
			if (!client->sess.archive_time)
				break;
			client->sess.archive_time -= 50;
		}
		client->sess.force_spectator_client = -1;
		client->spectator_client = -1;
	}
	if (client->spectator_client < 0 ||
	    !SV_GetArchivedPlayerState(client->spectator_client, &client->sess.archive_time, &followed)) {
		StopFollowing(ent);
		return;
	}
found:;
	int eflags = client->ps.ps.eflags;
	client->ps = followed;
	HudElem_UpdateClient(client, ent->s.number, 2);
	playerstate_t *ps = &client->ps.ps;
	ps->pm_flags &= ~PMF_PLAYING;
	ps->pm_flags |= PMF_FOLLOW;
	if (client->sess.force_spectator_client < 0)
		ps->pm_flags &= ~PMF_ARCHIVED;
	else
		ps->pm_flags |= PMF_ARCHIVED;
	ps->eflags = ((eflags ^ ps->eflags) & 0x20000) ^ ps->eflags;
}

// GetFollowPlayerState 0x200185b0: a playing client's state without its current HUD
int GetFollowPlayerState(int n, void *out)
{
	const gclient_t *c = g_entities[n].client;
	if (!(c->ps.ps.pm_flags & PMF_PLAYING))
		return 0;
	g_playerstate_t *ps = out;
	*ps = c->ps;
	memset(ps->hud_current, 0, sizeof ps->hud_current);
	return 1;
}

// G_PlayerController 0x20018b40: the body's bones as BG_Player_DoControllers turns them
static void G_PlayerController(gentity_t *self, uint32_t *part_bits)
{
	BG_Player_DoControllers(&bg_clientinfo[self->s.client_num], self->s.number, &self->s, part_bits);
}

// 0x200138c0: the xy length stored as a float, its root too; 1/len a float
static float Vec2NormalizeLen(float v[2])
{
	float len = (float)sqrt((float)((double)v[0] * v[0] + (double)v[1] * v[1]));
	if (len != 0) {
		float il = (float)(1.0 / len);
		v[0] = il * v[0], v[1] = il * v[1];
	}
	return len;
}

// one of the pair a capsule: d = the box's center minus the capsule's (xy), the capsule's rim
// toward it inside the box's x or y extent
static int capsule_in_box(const gentity_t *cap, const gentity_t *box, float dx, float dy)
{
	float v[2] = {dx, dy};
	Vec2NormalizeLen(v);
	double k = cap->r.maxs[0] * -1.0;
	float px = (float)(v[0] * k + dx), py = (float)(k * v[1] + dy);
	return !(box->r.maxs[0] < fabsf(px)) || !(box->r.maxs[1] < fabsf(py));
}

static double speed_or_zero(const playerstate_t *ps)
{
	const float *v = ps->velocity;
	double len = sqrt(((double)v[0] * v[0] + (double)v[1] * v[1]) + (double)v[2] * v[2]);
	return len > 0 ? ps->speed : 0;
}

// StuckInClient 0x200185f0: a living player overlapping another pushes both apart for 300 ms at
// their speeds (both standing: their ps speed). The overlap is the boxes, then the capsules
// (both: the radii; one: its rim inside the other's box). Quirks: any client in use that isn't
// PMF_PLAYING ends the search; the push's z comes from an uninitialized stack word (ours: 0).
int StuckInClient(gentity_t *self)
{
	playerstate_t *sps = &self->client->ps.ps;
	if (!(sps->pm_flags & PMF_PLAYING) || self->client->sess.session_state != SESS_STATE_PLAYING ||
	    (self->r.contents != CONTENTS_BODY && self->r.contents != CONTENTS_CORPSE))
		return 0;
	for (int i = 0; i < level.maxclients; i++) {
		gentity_t *other = &g_entities[i];
		if (!other->inuse)
			continue;
		gclient_t *oc = other->client;
		if (!(oc->ps.ps.pm_flags & PMF_PLAYING))
			return 0;
		if (oc->sess.session_state != SESS_STATE_PLAYING || other == self || !oc || other->health <= 0 ||
		    (other->r.contents != CONTENTS_BODY && other->r.contents != CONTENTS_CORPSE))
			continue;
		const float *om = other->r.mins, *oM = other->r.maxs, *oo = other->r.current_origin;
		const float *sm = self->r.mins, *sM = self->r.maxs, *so = self->r.current_origin;
		// x: both sums unrounded (on the x87 stack); y, z stored floats
		if ((double)om[0] + oo[0] > (double)sM[0] + so[0] || oM[0] + oo[0] < sm[0] + so[0] ||
		    om[1] + oo[1] > sM[1] + so[1] || oM[1] + oo[1] < sm[1] + so[1] || om[2] + oo[2] > sM[2] + so[2] ||
		    oM[2] + oo[2] < sm[2] + so[2])
			continue;
		int scap = self->r.svflags & SVF_CAPSULE, ocap = other->r.svflags & SVF_CAPSULE;
		if (scap && ocap) {
			float dx = oo[0] - so[0], dy = oo[1] - so[1];
			double r = (double)oM[0] + sM[0];
			if (r * r < (double)dy * dy + (double)dx * dx)
				continue;
		} else if (scap) {
			if (!capsule_in_box(self, other, oo[0] - so[0], oo[1] - so[1]))
				continue;
		} else if (ocap) {
			if (!capsule_in_box(other, self, so[0] - oo[0], so[1] - oo[1]))
				continue;
		}
		// stuck: apart along the centers (on top of each other: by the entity number's angle)
		float d[3] = {oo[0] - so[0], oo[1] - so[1], 0};
		if (fabsf(d[0]) < 0.01f && fabsf(d[1]) < 0.01f) { // (double)0.01f
			float a = (float)self->s.number * 0.1f;
			d[0] = (float)sin(a), d[1] = (float)cos(a);
		}
		Vec2NormalizeLen(d);
		playerstate_t *ops = &oc->ps.ps;
		double os = speed_or_zero(ops);
		float ss = (float)speed_or_zero(sps);
		if (os < 1e-4f && ss < 1e-4f)
			os = ops->speed, ss = (float)sps->speed;
		for (int k = 0; k < 3; k++)
			ops->velocity[k] = (float)(d[k] * os);
		ops->pm_time = 300;
		ops->pm_flags |= PMF_TIME_LAND;
		double ns = -ss;
		for (int k = 0; k < 3; k++)
			sps->velocity[k] = (float)(d[k] * ns);
		sps->pm_time = 300;
		sps->pm_flags |= PMF_TIME_LAND;
		return 1;
	}
	return 0;
}

// ClientEndFrame 0x20018b60
void ClientEndFrame(gentity_t *ent)
{
	gclient_t *client = ent->client;
	playerstate_t *ps = &client->ps.ps;
	ent->controller = NULL;
	client->ps.delta_time = 0;
	if (client->sess.connected != CON_CONNECTED)
		return;
	if (client->sess.session_state == SESS_STATE_INTERMISSION) {
		IntermissionClientEndFrame(ent);
		return;
	}
	if (client->sess.session_state == SESS_STATE_SPECTATOR) {
		SpectatorClientEndFrame(ent);
		return;
	}
	if (ps->client_num != ent->s.number) { // was following: back in its own body
		float angles[3] = {0, ps->viewangles[1], 0}, origin[3];
		VectorCopy(ps->origin, origin);
		ClientSpawn(ent, origin, angles);
		return;
	}
	ent->takedamage = 1;
	ent->r.svflags = (ent->r.svflags & ~SVF_NOCLIENT) | SVF_PLAYER;
	ps->pm_flags |= PMF_PLAYING;
	ps->viewmodel_index = client->sess.viewmodel;
	G_SetClientContents(ent);
	client->unused_224c = 0;
	if (client->ping_time <= level.time)
		ps->eflags &= ~EF_PING;
	if (client->noclip)
		ps->pm_type = PM_NOCLIP;
	else if (client->ufo)
		ps->pm_type = PM_UFO;
	else if (client->sess.session_state == SESS_STATE_DEAD) {
		ps->pm_type = (ent->tag_info != NULL) + PM_DEAD;
		ent->r.svflags = (ent->r.svflags & ~SVF_PLAYER) | SVF_NOCLIENT;
		ent->takedamage = 0;
	} else
		ps->pm_type = ent->tag_info != NULL;
	ps->gravity = (int)g_gravity.value;
	ps->speed = (int)g_speed.value;
	client->spread_frac = (float)(ps->aim_spread_scale * (1.0 / 255));
	G_UpdateLookatTrigger(ent);
	G_CheckForCursorHints(ent);
	P_DamageFeedback(ent);
	if (level.time - client->last_cmd_time > 1000)
		ent->s.eflags |= EF_CONNECTION;
	else
		ent->s.eflags &= ~EF_CONNECTION;
	ps->stats[STAT_HEALTH] = ent->health;
	ent->s.loop_sound = 0;
	if (!g_smoothClients.integer)
		BG_PlayerStateToEntityState(ps, &ent->s, 1);
	else
		BG_PlayerStateToEntityStateExtrapolate(ps, &ent->s, ps->command_time, 1);
	if (ent->health > 0 && StuckInClient(ent))
		ent->r.contents = CONTENTS_CORPSE;
	float eye[3] = {ps->origin[0], ps->origin[1], ps->origin[2] + ps->view_height_current};
	G_AddLean(ent, eye);
	int info = G_GetNonPVSFriendlyInfo(ent, eye, client->compass_last);
	ps->compass_friend_info = info;
	if (!info)
		client->compass_last = 0x3ff;
	else {
		client->compass_last = info & 0x3f;
		if (g_entities[info & 0x3f].s.eflags & EF_PING)
			ps->eflags |= EF_FRIEND_PING;
		else
			ps->eflags &= ~EF_FRIEND_PING;
	}
	if (ent->s.etype != ET_PLAYER)
		return;
	// the body's anim info and server DObj
	ent->controller = G_PlayerController;
	clientinfo_t *ci = &bg_clientinfo[ent->s.client_num];
	ci->movement_dir = ent->s.angles2[1];
	ci->leanf = ent->s.leanf;
	VectorCopy(ps->viewangles, ci->view_angles);
	const char *model = G_ModelName(ent->model);
	client->sess.cs.model_index = ent->model;
	int changed = 0;
	if (strcmp(ci->model, model)) {
		changed = 1;
		strncpy(ci->model, model, 63);
		ci->model[63] = 0;
	}
	for (int i = 0; i < MAX_ATTACHED; i++) {
		if (!ent->attach_model_index[i]) {
			ci->attach_models[i][0] = ci->attach_tags[i][0] = 0;
			client->sess.cs.attach_model_index[i] = client->sess.cs.attach_tag_index[i] = 0;
			continue;
		}
		const char *m = SV_GetConfigstringConst(CS_MODELS + ent->attach_model_index[i]);
		client->sess.cs.attach_model_index[i] = ent->attach_model_index[i];
		if (strcmp(ci->attach_models[i], m)) {
			changed = 1;
			strncpy(ci->attach_models[i], m, 63);
			ci->attach_models[i][63] = 0;
		}
		const char *tag = SL_ConvertToString(ent->attach_tag_name[i]);
		client->sess.cs.attach_tag_index[i] = G_TagIndex(tag);
		if (strcmp(ci->attach_tags[i], tag)) {
			changed = 1;
			strncpy(ci->attach_tags[i], tag, 63);
			ci->attach_tags[i][63] = 0;
		}
	}
	if (changed)
		SV_DObjFree(ent->s.number);
	BG_UpdatePlayerDObj(&ent->s, ci);
	BG_PlayerAnimation(ci, &ent->s);
	if (ps->pm_flags & PMF_PLAYING && ps->eflags & EF_TURRET_STANCES)
		turret_ClientEndFrame(&g_entities[ps->viewlocked_ent]);
	if (g_debugLocDamage.integer && SV_DObjExists(ent->s.number)) {
		G_DObjCalcPose(ent);
		SV_DObjDebugBoxes(ent->s.number);
	}
}
