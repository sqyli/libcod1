// libcod1 engine: movers (g_mover_mp.c 0x2002a980..0x2002e0d0, G_FindTeams 0x20025b30; RTCW's g_mover
// adapted; names from the 1.1d Linux module). Doors slide or swing (binary movers, keyed, auto
// triggers), func_rotating/bobbing/pendulum move forever, func_static waits for scripts. A mover
// team moves together; what's in the way is pushed (rotated with it, nudged when stuck) or blocks.
#include "g_local.h"
#include "server.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define FL_MOVER_TOGGLE 0x80 // spawnflags 2: stays until used again
#define FL_MOVER_SLOW 0x100  // rotating doors: twice the time, the quiet sounds
enum {
	MOVER_POS1, MOVER_POS2, MOVER_POS3, MOVER_1TO2, MOVER_2TO1, MOVER_2TO3, MOVER_3TO2, MOVER_POS1ROTATE, MOVER_POS2ROTATE,
	MOVER_1TO2ROTATE, MOVER_2TO1ROTATE
};
#define EV_PLAYER_GIB 198 // a non-client crushed by a door

// the pushed entities this frame, to undo a blocked move (0x202c5340, 32 bytes each)
typedef struct {
	gentity_t *ent;
	float origin[3], angles[3], deltayaw;
} pushed_t;
static pushed_t pushed[MAX_GENTITIES], *pushed_p;

static void mover_sound(gentity_t *ent, int sound)
{
	if (sound)
		G_AddEvent(ent, EV_SOUND_ALIAS, sound);
}

// G_TestEntityPosition 0x2002a980: the entity in solid at origin (its clipmask, else 0x11)
static gentity_t *G_TestEntityPosition(gentity_t *ent, const float origin[3])
{
	int mask = ent->clipmask;
	if (!mask)
		mask = 0x11;
	else if (ent->r.contents == CONTENTS_CORPSE)
		return NULL;
	trace_t tr;
	SV_Trace(&tr, origin, ent->r.mins, ent->r.maxs, origin, ent->s.etype == ET_MISSILE ? ent->r.owner_num : ent->s.number,
		 mask, 0, 0, NULL, 0);
	return tr.startsolid ? &g_entities[tr.entity_num] : NULL;
}

static void pushed_to(gentity_t *check, const gentity_t *pusher, const float amove[3], const float org[3])
{
	if (check->s.ground_entity_num != pusher->s.number)
		check->s.ground_entity_num = ENTITYNUM_NONE;
	VectorCopy(org, check->r.current_origin);
	VectorCopy(org, check->s.pos.base);
	if (check->client) {
		check->client->ps.ps.delta_angles[1] += (int)((double)amove[1] * 182.044449f) & 0xffff;
		VectorCopy(org, check->client->ps.ps.origin);
	}
	pushed_p++;
}

// G_TryPushingEntity 0x2002aab0: moved and turned with the pusher; stuck there, nudged by steps
// of 4 within half its width (quirk: only at its own height, the z loop ends after 0); 1 moved
static int G_TryPushingEntity(gentity_t *check, gentity_t *pusher, const float move[3], const float amove[3])
{
	if (pusher->s.eflags & 0x4000000 && check->s.ground_entity_num != pusher->s.number)
		return 0;
	float org[3], fwd[3], right[3], up[3], m[3][3], d[3], r[3];
	for (int i = 0; i < 3; i++)
		org[i] = check->r.current_origin[i] + move[i];
	BG_AngleVectors(amove, fwd, right, up);
	for (int i = 0; i < 3; i++)
		right[i] = -right[i];
	for (int i = 0; i < 3; i++)
		m[i][0] = fwd[i], m[i][1] = right[i], m[i][2] = up[i];
	for (int i = 0; i < 3; i++)
		d[i] = org[i] - pusher->r.current_origin[i];
	r[0] = (float)(((double)m[0][2] * d[2] + (double)m[0][1] * d[1]) + (double)m[0][0] * d[0]);
	r[1] = (float)(((double)m[1][2] * d[2] + (double)m[1][1] * d[1]) + (double)m[1][0] * d[0]);
	r[2] = (float)(((double)m[2][0] * d[0] + (double)m[2][2] * d[2]) + (double)m[2][1] * d[1]);
	for (int i = 0; i < 3; i++) {
		float mv = r[i] - d[i];
		org[i] = mv + org[i];
	}
	if (!G_TestEntityPosition(check, org)) {
		pushed_to(check, pusher, amove, org);
		return 1;
	}
	double half = check->r.maxs[0] / 2.0;
	if (half > 4.0 && 0.0 < half) {
		float base[3] = {org[0], org[1], org[2]};
		for (float zs = 0;; zs += 4.0f) {
			float z = -zs;
			while (!(z > zs)) {
				for (float xs = 4.0f; check->r.maxs[0] / 2.0 > 4.0 && xs < check->r.maxs[0] / 2.0; xs += 4.0f)
					for (float x = -xs; !(x > xs); x = xs + xs + x)
						for (float ys = 4.0f; check->r.maxs[0] / 2.0 > 4.0 && ys < check->r.maxs[0] / 2.0; ys += 4.0f)
							for (float y = -ys; !(y > ys); y = ys + ys + y) {
								float p[3] = {x + base[0], y + base[1], z + base[2]};
								int mask = check->clipmask;
								if (mask && check->r.contents == CONTENTS_CORPSE) {
									pushed_to(check, pusher, amove, p);
									return 1;
								}
								if (!mask)
									mask = 0x11;
								trace_t tr;
								SV_Trace(&tr, p, check->r.mins, check->r.maxs, p,
									 check->s.etype == ET_MISSILE ? check->r.owner_num : check->s.number, mask,
									 0, 0, NULL, 0);
								if (!tr.startsolid) {
									pushed_to(check, pusher, amove, p);
									return 1;
								}
							}
				if (z == 0)
					goto done;
				z = zs + zs + z;
			}
			if (!(check->r.maxs[0] / 2.0 > zs + 4.0f))
				break;
		}
	}
done:
	if (G_TestEntityPosition(check, check->r.current_origin))
		return 0;
	check->s.ground_entity_num = ENTITYNUM_NONE;
	return 1;
}

// RadiusFromBounds 0x200160f0
static float RadiusFromBounds(const float mins[3], const float maxs[3])
{
	float c[3];
	for (int i = 0; i < 3; i++) {
		float a = fabsf(maxs[i]), b = fabsf(mins[i]);
		c[i] = b < a ? a : b;
	}
	return (float)sqrt(((double)c[0] * c[0] + (double)c[1] * c[1]) + (double)c[2] * c[2]);
}

// G_MoverPush 0x2002b0b0: the entities in the swept box (players, items, missiles, physics
// objects) riding it or in it get pushed; one that can't be blocks (crushed by bobbing and
// pendulum movers instead), items just stay
static int G_MoverPush(gentity_t *pusher, const float move[3], const float amove[3], gentity_t **obstacle)
{
	float mins[3], maxs[3], tmins[3], tmaxs[3];
	*obstacle = NULL;
	const float *ca = pusher->r.current_angles;
	if (ca[0] == 0 && ca[1] == 0 && ca[2] == 0 && amove[0] == 0 && amove[1] == 0 && amove[2] == 0) {
		for (int i = 0; i < 3; i++) {
			mins[i] = pusher->r.absmin[i], maxs[i] = pusher->r.absmax[i];
			tmins[i] = move[i] + pusher->r.absmin[i], tmaxs[i] = pusher->r.absmax[i] + move[i];
		}
	} else {
		double rad = RadiusFromBounds(pusher->r.mins, pusher->r.maxs);
		for (int i = 0; i < 3; i++) {
			double t = pusher->r.current_origin[i] - rad;
			tmins[i] = (float)(t + move[i]);
			tmaxs[i] = (float)(((double)pusher->r.current_origin[i] + move[i]) + rad);
			mins[i] = (float)t;
			maxs[i] = (float)(rad + pusher->r.current_origin[i]);
		}
	}
	for (int i = 0; i < 3; i++) {
		if (move[i] > 0)
			maxs[i] += move[i];
		else
			mins[i] += move[i];
	}
	SV_UnlinkEntity((sv_gentity_t *)pusher);
	int list[1024], moved[1024], nmoved = 0;
	int n = CM_AreaEntities(mins, maxs, list, 1024, 0x2000180);
	for (int i = 0; i < 3; i++) {
		pusher->r.current_origin[i] = move[i] + pusher->r.current_origin[i];
		pusher->r.current_angles[i] = pusher->r.current_angles[i] + amove[i];
	}
	SV_LinkEntity((sv_gentity_t *)pusher);
	for (int e = 0; e < n; e++) {
		gentity_t *c = &g_entities[list[e]];
		int t = c->s.etype;
		if (t != ET_MISSILE && t != ET_ITEM && t != ET_PLAYER && !c->physics_object)
			continue;
		if (c->s.ground_entity_num != pusher->s.number) {
			if (!(c->r.absmin[0] < tmaxs[0] && c->r.absmin[1] < tmaxs[1] && c->r.absmin[2] < tmaxs[2] &&
			      c->r.absmax[0] > tmins[0] && c->r.absmax[1] > tmins[1] && c->r.absmax[2] > tmins[2]))
				continue;
			if (G_TestEntityPosition(c, c->r.current_origin) != pusher)
				continue;
		}
		moved[nmoved++] = list[e];
	}
	for (int i = 0; i < nmoved; i++)
		SV_UnlinkEntity((sv_gentity_t *)&g_entities[moved[i]]);
	for (int i = 0; i < nmoved; i++) {
		gentity_t *c = &g_entities[moved[i]];
		pushed_p->ent = c;
		VectorCopy(c->r.current_origin, pushed_p->origin);
		pushed_p->deltayaw = amove[1];
		if (G_TryPushingEntity(c, pusher, move, amove) || c->s.etype == ET_ITEM) {
			SV_LinkEntity((sv_gentity_t *)c);
			continue;
		}
		if (pusher->s.pos.type != TR_SINE && pusher->s.apos.type != TR_SINE) {
			*obstacle = c;
			return 0; // the DLL leaves the rest unlinked
		}
		G_Damage(c, pusher, pusher, NULL, NULL, 99999, 0, MOD_CRUSH, 0);
	}
	for (int i = 0; i < nmoved; i++)
		SV_LinkEntity((sv_gentity_t *)&g_entities[moved[i]]);
	return 1;
}

// G_MoverTeam 0x2002b5d0: every part moves; one blocked puts back all that was pushed, holds the
// team in time and calls the master's blocked; else the parts that arrived are told so
static void G_MoverTeam(gentity_t *ent)
{
	gentity_t *obstacle = NULL, *part;
	pushed_p = pushed;
	for (part = ent; part; part = part->teamchain) {
		float origin[3], angles[3], move[3], amove[3];
		BG_EvaluateTrajectory(&part->s.pos, level.time, origin);
		BG_EvaluateTrajectory(&part->s.apos, level.time, angles);
		for (int i = 0; i < 3; i++) {
			move[i] = origin[i] - part->r.current_origin[i];
			amove[i] = angles[i] - part->r.current_angles[i];
		}
		if (!G_MoverPush(part, move, amove, &obstacle))
			break;
	}
	if (!part) {
		for (part = ent; part; part = part->teamchain) {
			if (part->s.pos.type && part->s.pos.time + part->s.pos.duration <= level.time && part->reached)
				part->reached(part);
			if (part->s.apos.type && part->s.apos.time + part->s.apos.duration <= level.time && part->reached)
				part->reached(part);
		}
		return;
	}
	for (pushed_t *p = pushed_p - 1; p >= pushed; p--) {
		gentity_t *c = p->ent;
		VectorCopy(p->origin, c->r.current_origin);
		VectorCopy(p->origin, c->s.pos.base);
		if (c->client) {
			c->client->ps.ps.delta_angles[1] -= (int)((double)p->deltayaw * 182.044449f) & 0xffff;
			VectorCopy(p->origin, c->client->ps.ps.origin);
		}
		SV_LinkEntity((sv_gentity_t *)c);
	}
	for (part = ent; part; part = part->teamchain) {
		part->s.pos.time += level.time - level.previous_time;
		part->s.apos.time += level.time - level.previous_time;
		BG_EvaluateTrajectory(&part->s.pos, level.time, part->r.current_origin);
		BG_EvaluateTrajectory(&part->s.apos, level.time, part->r.current_angles);
		SV_LinkEntity((sv_gentity_t *)part);
	}
	if (ent->blocked)
		ent->blocked(ent, obstacle);
}

// G_RunMover 0x2002b850: team slaves move with their master (rotating/tramcar ones unlinked)
void G_RunMover(gentity_t *ent)
{
	if (ent->tag_info)
		G_GeneralLink(ent);
	else if (ent->flags & FL_TEAMSLAVE) {
		if (ent->r.linked && (ent->classname == scr_const.func_tramcar || ent->classname == scr_const.func_rotating))
			SV_UnlinkEntity((sv_gentity_t *)ent);
		return;
	} else if (ent->s.pos.type || ent->s.apos.type)
		G_MoverTeam(ent);
	G_RunThink(ent);
}

// SetMoverState 0x2002b900: the trajectories for a state (the DLL's x87 roundings per axis)
static void SetMoverState(gentity_t *ent, int state, int time)
{
	int slow = ent->flags & FL_MOVER_SLOW;
	ent->mover_state = (uint8_t)state;
	ent->s.pos.time = ent->s.apos.time = time;
	trajectory_t *p = &ent->s.pos, *a = &ent->s.apos;
	const float *from = NULL, *to = NULL;
	int dur = 0;
	switch (state) {
	case MOVER_POS1:
		VectorCopy(ent->pos1, p->base), p->type = TR_STATIONARY, ent->active = 0;
		break;
	case MOVER_POS2:
		VectorCopy(ent->pos2, p->base), p->type = TR_STATIONARY;
		break;
	case MOVER_POS3:
		VectorCopy(ent->pos3, p->base), p->type = TR_STATIONARY;
		break;
	case MOVER_1TO2:
		from = ent->pos1, to = ent->pos2, dur = p->duration = ent->duration_go;
		break;
	case MOVER_2TO3:
		from = ent->pos2, to = ent->pos3, dur = p->duration;
		break;
	case MOVER_3TO2:
		from = ent->pos3, to = ent->pos2, dur = p->duration;
		break;
	case MOVER_2TO1: {
		VectorCopy(ent->pos2, p->base);
		dur = ent->closespeed != 0 ? ent->duration_back : ent->duration_go;
		double f = 1000.0f / (double)dur;
		p->duration = dur, p->type = TR_LINEAR_STOP;
		float dy = ent->pos1[1] - ent->pos2[1];
		p->delta[0] = (float)(f * ((double)ent->pos1[0] - ent->pos2[0]));
		p->delta[1] = (float)((double)dy * f);
		p->delta[2] = (float)(f * ((double)ent->pos1[2] - ent->pos2[2]));
		break;
	}
	case MOVER_POS1ROTATE:
	case MOVER_POS2ROTATE:
		VectorCopy(ent->r.current_angles, a->base), a->type = TR_STATIONARY;
		break;
	case MOVER_1TO2ROTATE: {
		dur = ent->duration_go;
		VectorClear(a->base);
		double f = (slow ? 500.0f : 1000.0f) / (double)dur * ent->angle;
		a->duration = slow ? dur * 2 : dur, a->type = TR_LINEAR_STOP;
		for (int i = 0; i < 3; i++)
			a->delta[i] = (float)(f * ent->rotate[i]);
		break;
	}
	case MOVER_2TO1ROTATE: {
		double bx = (double)ent->rotate[0] * ent->angle, bz = (double)ent->rotate[2] * ent->angle;
		float by = ent->rotate[1] * ent->angle;
		a->base[0] = (float)bx, a->base[1] = by, a->base[2] = (float)bz;
		dur = ent->duration_go;
		a->duration = dur;
		double f = 1000.0f / (double)dur;
		if (slow)
			f = f * 0.5f, a->duration = dur * 2;
		f = -f;
		a->type = TR_LINEAR_STOP, ent->active = 0;
		a->delta[0] = (float)(f * bx), a->delta[1] = (float)((double)by * f), a->delta[2] = (float)(f * bz);
		break;
	}
	}
	if (from) { // 1TO2, 2TO3, 3TO2: x with 1000/duration unrounded, y and z with it rounded, z's span rounded
		VectorCopy(from, p->base);
		double dx = (double)to[0] - from[0], dy = (double)to[1] - from[1];
		float dz = to[2] - from[2];
		double f = 1000.0f / (double)dur;
		float ff = (float)f;
		p->type = TR_LINEAR_STOP;
		p->delta[0] = (float)(f * dx), p->delta[1] = (float)((double)ff * dy), p->delta[2] = (float)((double)ff * dz);
	}
	BG_EvaluateTrajectory(&ent->s.pos, level.time, ent->r.current_origin);
	if (!(ent->r.svflags & SVF_NOCLIENT) || ent->r.contents)
		SV_LinkEntity((sv_gentity_t *)ent);
}

// MatchTeam 0x2002bcc0 / MatchTeamReverseAngleOnSlaves 0x2002bd00 (every part's angle negated)
static void MatchTeam(gentity_t *leader, int state, int time, int reverse)
{
	for (gentity_t *e = leader; e; e = e->teamchain) {
		if (reverse)
			e->angle = e->angle * -1.0f;
		if (leader->flags & FL_MOVER_SLOW)
			e->flags |= FL_MOVER_SLOW;
		SetMoverState(e, state, time);
	}
}

// ReturnToPos1 0x2002bd50 / ReturnToPos1Rotate 0x2002be20 (its sound only when a player sees it)
static void ReturnToPos1(gentity_t *ent)
{
	MatchTeam(ent, MOVER_2TO1, level.time, 0);
	mover_sound(ent, ent->sound_closing);
	ent->s.loop_sound = ent->sound_close_loop;
}

static void ReturnToPos1Rotate(gentity_t *ent)
{
	MatchTeam(ent, MOVER_2TO1ROTATE, level.time, 0);
	gentity_t *player = G_Find(NULL, offsetof(gentity_t, classname), scr_const.player);
	if (player && SV_InPVS(player->r.current_origin, ent->r.current_origin))
		mover_sound(ent, ent->flags & FL_MOVER_SLOW ? ent->sound_closing_quiet : ent->sound_closing);
	ent->s.loop_sound = ent->sound_close_loop;
}

// Reached_BinaryMover 0x2002beb0
static void Reached_BinaryMover(gentity_t *ent)
{
	int quiet = ent->flags & FL_MOVER_SLOW;
	ent->s.loop_sound = 0;
	switch (ent->mover_state) {
	case MOVER_1TO2:
	case MOVER_1TO2ROTATE: {
		int rot = ent->mover_state == MOVER_1TO2ROTATE;
		if (rot) {
			ent->s.pos.time = ent->s.apos.time = level.time;
			VectorCopy(ent->r.current_angles, ent->s.apos.base);
			ent->s.apos.type = TR_STATIONARY;
			ent->mover_state = MOVER_POS2ROTATE;
		} else {
			ent->s.pos.time = ent->s.apos.time = level.time;
			VectorCopy(ent->pos2, ent->s.pos.base);
			ent->s.pos.type = TR_STATIONARY;
			ent->mover_state = MOVER_POS2;
		}
		BG_EvaluateTrajectory(&ent->s.pos, level.time, ent->r.current_origin);
		if (!(ent->r.svflags & SVF_NOCLIENT) || ent->r.contents)
			SV_LinkEntity((sv_gentity_t *)ent);
		mover_sound(ent, quiet ? ent->sound_open_quiet_end : ent->sound_open_end);
		if (!ent->activator)
			ent->activator = ent;
		if (ent->flags & FL_MOVER_TOGGLE) {
			ent->active = 0;
			ent->think = rot ? ReturnToPos1Rotate : ReturnToPos1;
			ent->nextthink = 0;
		} else if (ent->wait != -1000.0f) {
			ent->think = rot ? ReturnToPos1Rotate : ReturnToPos1;
			ent->nextthink = (int)ent->wait + level.time;
		}
		return;
	}
	case MOVER_2TO1:
		ent->s.pos.time = ent->s.apos.time = level.time;
		VectorCopy(ent->pos1, ent->s.pos.base);
		ent->mover_state = MOVER_POS1;
		ent->s.pos.type = TR_STATIONARY;
		ent->active = 0;
		BG_EvaluateTrajectory(&ent->s.pos, level.time, ent->r.current_origin);
		if (!(ent->r.svflags & SVF_NOCLIENT) || ent->r.contents)
			SV_LinkEntity((sv_gentity_t *)ent);
		mover_sound(ent, quiet ? ent->sound_close_quiet_end : ent->sound_close_end);
		break;
	case MOVER_2TO1ROTATE: {
		ent->s.pos.time = ent->s.apos.time = level.time;
		VectorCopy(ent->r.current_angles, ent->s.apos.base);
		ent->s.apos.type = TR_STATIONARY;
		ent->mover_state = MOVER_POS1ROTATE;
		BG_EvaluateTrajectory(&ent->s.pos, level.time, ent->r.current_origin);
		if (!(ent->r.svflags & SVF_NOCLIENT) || ent->r.contents)
			SV_LinkEntity((sv_gentity_t *)ent);
		gentity_t *player = G_Find(NULL, offsetof(gentity_t, classname), scr_const.player);
		if (player && SV_InPVS(player->r.current_origin, ent->r.current_origin))
			mover_sound(ent, quiet ? ent->sound_close_quiet_end : ent->sound_close_end);
		ent->flags &= ~FL_MOVER_SLOW;
		break;
	}
	default:
		G_Error("Reached_BinaryMover: bad moverState");
	}
	if (ent->teammaster == ent || !ent->teammaster)
		SV_AdjustAreaPortalState((sv_gentity_t *)ent, 0);
}

// IsBinaryMoverBlocked 0x2002c240: a rotating door (not spawnflags 32) about to swing into him
static int IsBinaryMoverBlocked(gentity_t *ent, gentity_t *other)
{
	if (ent->classname != scr_const.func_door_rotating || ent->spawnflags & 32)
		return 0;
	float c[3], d[3], angles[3];
	for (int i = 0; i < 3; i++) {
		c[i] = (ent->r.absmax[i] + ent->r.absmin[i]) * 0.5f;
		d[i] = c[i] - ent->r.current_origin[i];
	}
	G_VecToAngles(d, angles);
	if (ent->rotate[1] != 0)
		angles[1] += ent->angle;
	else if (ent->rotate[0] != 0)
		angles[0] += ent->angle;
	float f[3];
	G_AngleVectorsForward(angles, f);
	for (int i = 0; i < 3; i++)
		d[i] = other->r.current_origin[i] - c[i];
	G_VectorNormalize2(d, d);
	return (float)(((double)f[0] * d[0] + (double)f[1] * d[1]) + (double)f[2] * d[2]) >= 0;
}

static void Blocked_Door(gentity_t *ent, gentity_t *other);
static void Use_Func_Rotate(gentity_t *ent, gentity_t *other, gentity_t *activator);
static void Blocked_DoorRotate(gentity_t *ent, gentity_t *other);

// Use_BinaryMover 0x2002c450: open, close or reverse the team (sounds not in the first 4 s)
static void Use_BinaryMover(gentity_t *ent, gentity_t *other, gentity_t *activator)
{
	int quiet = ent->flags & FL_MOVER_SLOW, early = level.time < 4001;
	while (ent->flags & FL_TEAMSLAVE) {
		quiet = ent->flags & FL_MOVER_SLOW;
		if (quiet)
			ent->teammaster->flags |= FL_MOVER_SLOW;
		ent = ent->teammaster;
	}
	if ((ent->mover_state == MOVER_POS1 || ent->mover_state == MOVER_POS1ROTATE) && IsBinaryMoverBlocked(ent, other)) {
		MatchTeam(ent, MOVER_1TO2ROTATE, level.time, 1);
		if (!early)
			mover_sound(ent, quiet ? ent->sound_opening_quiet : ent->sound_opening);
		ent->s.loop_sound = early ? 0 : ent->sound_open_loop;
	} else {
		ent->activator = activator;
		gentity_t *trig = ent->parent;
		if (trig && trig->wait == -1.0f && trig->count == 1) {
			trig->count = 0;
			return;
		}
		switch (ent->mover_state) {
		case MOVER_POS1:
			MatchTeam(ent, MOVER_1TO2, level.time, 0);
			if (!early)
				mover_sound(ent, ent->sound_opening);
			ent->s.loop_sound = early ? 0 : ent->sound_open_loop;
			break;
		case MOVER_POS1ROTATE:
			MatchTeam(ent, MOVER_1TO2ROTATE, level.time, 0);
			if (!early)
				mover_sound(ent, ent->sound_opening);
			ent->s.loop_sound = early ? 0 : ent->sound_open_loop;
			break;
		case MOVER_POS2:
		case MOVER_POS2ROTATE:
			if (ent->flags & FL_MOVER_TOGGLE)
				ent->nextthink = level.time + 50;
			else if (ent->mover_state == MOVER_POS2 && ent->wait != -1000.0f)
				ent->nextthink = (int)ent->wait + level.time;
			return;
		case MOVER_2TO1:
			Blocked_Door(ent, NULL);
			if (!early)
				mover_sound(ent, ent->sound_opening);
			return;
		case MOVER_1TO2:
			Blocked_Door(ent, NULL);
			if (!early)
				mover_sound(ent, ent->sound_closing);
			return;
		case MOVER_2TO1ROTATE:
			Blocked_DoorRotate(ent, NULL);
			if (!early)
				mover_sound(ent, ent->sound_opening);
			return;
		case MOVER_1TO2ROTATE:
			Blocked_DoorRotate(ent, NULL);
			if (!early)
				mover_sound(ent, quiet ? ent->sound_closing_quiet : ent->sound_closing);
			return;
		default:
			return;
		}
	}
	if (ent->teammaster == ent || !ent->teammaster)
		SV_AdjustAreaPortalState((sv_gentity_t *)ent, 1);
}

// a mover's constant light from "light" (100) and "color" (1 1 1), when either is set (InitMover,
// InitScriptMover); the products in x87 doubles, truncated
void G_SpawnConstantLight(gentity_t *ent)
{
	const char *s;
	int has_light = G_SpawnString("light", "100", &s);
	float light = (float)atof(s);
	int has_color = G_SpawnString("color", "1 1 1", &s);
	float c[3] = {1, 1, 1};
	sscanf(s, "%f %f %f", &c[0], &c[1], &c[2]);
	if (!has_light && !has_color)
		return;
	int r = (int)((double)c[0] * 255.0f), g = (int)((double)c[1] * 255.0f), b = (int)((double)c[2] * 255.0f),
	    i = (int)((double)light * 0.25f);
	r = r > 255 ? 255 : r, g = g > 255 ? 255 : g, b = b > 255 ? 255 : b, i = i > 255 ? 255 : i;
	ent->s.constant_light = ((i << 8 | b) << 8 | g) << 8 | r;
}

// InitMover 0x2002c750: noise, a constant light, the binary mover's state at pos1 and its times
static void InitMover(gentity_t *ent)
{
	const char *s;
	if (G_SpawnString("noise", "100", &s))
		ent->s.loop_sound = G_SoundAliasIndex(s) & 0xff;
	G_SpawnConstantLight(ent);
	if (ent->classname == scr_const.func_rotating) {
		ent->use = Use_Func_Rotate;
		ent->reached = NULL;
	} else {
		ent->use = Use_BinaryMover;
		ent->reached = Reached_BinaryMover;
	}
	ent->mover_state = MOVER_POS1;
	ent->r.svflags = 0x80;
	ent->s.etype = ET_MOVER;
	VectorCopy(ent->pos1, ent->r.current_origin);
	SV_LinkEntity((sv_gentity_t *)ent);
	ent->s.pos.type = TR_STATIONARY;
	VectorCopy(ent->pos1, ent->s.pos.base);
	if (ent->speed == 0)
		ent->speed = 100;
	double dx = (double)ent->pos2[0] - ent->pos1[0], dy = (double)ent->pos2[1] - ent->pos1[1],
	       dz = (double)ent->pos2[2] - ent->pos1[2];
	double dist = sqrt((dz * dz + dy * dy) + dx * dx) * 1000.0f;
	ent->s.pos.duration = (int)(dist / ent->speed);
	if (ent->s.pos.duration < 1)
		ent->s.pos.duration = 1;
	ent->duration_go = ent->duration_back = ent->s.pos.duration;
	if (ent->closespeed != 0) {
		ent->duration_back = (int)(dist / ent->closespeed);
		if (ent->duration_back < 1)
			ent->duration_back = 1;
	}
}

// InitMoverRotate 0x2002c9e0: speed is the swing's ms
static void InitMoverRotate(gentity_t *ent)
{
	G_SpawnConstantLight(ent);
	ent->use = Use_BinaryMover;
	if (!(ent->spawnflags & 64))
		ent->reached = Reached_BinaryMover;
	ent->mover_state = MOVER_POS1ROTATE;
	ent->r.svflags = 0x80;
	ent->s.etype = ET_MOVER;
	SV_LinkEntity((sv_gentity_t *)ent);
	VectorCopy(ent->r.current_origin, ent->s.pos.base);
	ent->s.pos.type = TR_STATIONARY;
	if (ent->speed == 0)
		ent->speed = 100;
	ent->s.apos.duration = (int)ent->speed;
	if (ent->s.apos.duration < 1)
		ent->s.apos.duration = 1;
	ent->duration_back = ent->duration_go = ent->s.apos.duration;
}

// Blocked_Door 0x2002cb90: a non-client is gibbed, a client hurt; the team reverses (not spawnflags 4)
static void Blocked_Door(gentity_t *ent, gentity_t *other)
{
	if (other) {
		if (!other->client) {
			G_TempEntity(other->r.current_origin, EV_PLAYER_GIB);
			G_FreeEntity(other);
			return;
		}
		if (ent->damage)
			G_Damage(other, ent, ent, NULL, NULL, ent->damage, 0, MOD_CRUSH, 0);
	}
	if (ent->spawnflags & 4)
		return;
	for (; ent; ent = ent->teamchain) {
		int t = level.time * 2 - ent->s.pos.duration - ent->s.pos.time;
		ent->s.apos.time = ent->s.pos.time = t;
		int dur;
		double f;
		if (ent->mover_state == MOVER_1TO2) {
			VectorCopy(ent->pos2, ent->s.pos.base);
			ent->mover_state = MOVER_2TO1;
			dur = ent->closespeed != 0 ? ent->duration_back : ent->duration_go;
			f = 1000.0f / (double)dur;
			ent->s.pos.delta[0] = (float)(f * ((double)ent->pos1[0] - ent->pos2[0]));
			ent->s.pos.delta[1] = (float)(((double)ent->pos1[1] - ent->pos2[1]) * f);
			ent->s.pos.delta[2] = (float)(f * ((double)ent->pos1[2] - ent->pos2[2]));
		} else {
			VectorCopy(ent->pos1, ent->s.pos.base);
			dur = ent->duration_go;
			ent->mover_state = MOVER_1TO2;
			f = 1000.0f / (double)dur;
			for (int i = 0; i < 3; i++)
				ent->s.pos.delta[i] = (float)(f * ((double)ent->pos2[i] - ent->pos1[i]));
		}
		ent->s.pos.type = TR_LINEAR_STOP;
		ent->s.pos.duration = dur;
		BG_EvaluateTrajectory(&ent->s.pos, level.time, ent->r.current_origin);
		if (!(ent->r.svflags & SVF_NOCLIENT) || ent->r.contents)
			SV_LinkEntity((sv_gentity_t *)ent);
		SV_LinkEntity((sv_gentity_t *)ent);
	}
}

// Blocked_DoorRotate 0x2002cda0: the dead crushed, damage, then the swing reverses
static void Blocked_DoorRotate(gentity_t *ent, gentity_t *other)
{
	if (other) {
		if (!other->client) {
			G_TempEntity(other->r.current_origin, EV_PLAYER_GIB);
			G_FreeEntity(other);
			return;
		}
		if (other->health < 1)
			G_Damage(other, ent, ent, NULL, NULL, 99999, 0, MOD_CRUSH, 0);
		if (ent->damage)
			G_Damage(other, ent, ent, NULL, NULL, ent->damage, 0, MOD_CRUSH, 0);
	}
	for (; ent; ent = ent->teamchain) {
		int t = level.time * 2 - ent->s.apos.duration - ent->s.apos.time;
		ent->s.apos.time = ent->s.pos.time = t;
		int dur = ent->duration_go;
		trajectory_t *a = &ent->s.apos;
		if (ent->mover_state == MOVER_1TO2ROTATE) {
			double bx = (double)ent->rotate[0] * ent->angle, by = (double)ent->rotate[1] * ent->angle,
			       bz = (double)ent->rotate[2] * ent->angle;
			a->base[0] = (float)bx, a->base[1] = (float)by, a->base[2] = (float)bz;
			ent->mover_state = MOVER_2TO1ROTATE;
			a->duration = dur;
			double f = 1000.0f / (double)dur;
			if (ent->flags & FL_MOVER_SLOW)
				f = f * 0.5f, a->duration = dur * 2;
			f = -f;
			ent->active = 0;
			a->delta[0] = (float)(f * bx), a->delta[1] = (float)(by * f), a->delta[2] = (float)(f * bz);
		} else {
			ent->mover_state = MOVER_1TO2ROTATE;
			VectorClear(a->base);
			double k = 1000.0f;
			if (ent->flags & FL_MOVER_SLOW)
				dur *= 2, k = 500.0f;
			double f = k / (double)ent->duration_go * ent->angle;
			a->duration = dur;
			for (int i = 0; i < 3; i++)
				a->delta[i] = (float)(f * ent->rotate[i]);
		}
		a->type = TR_LINEAR_STOP;
		BG_EvaluateTrajectory(&ent->s.pos, level.time, ent->r.current_origin);
		if (!(ent->r.svflags & SVF_NOCLIENT) || ent->r.contents)
			SV_LinkEntity((sv_gentity_t *)ent);
		SV_LinkEntity((sv_gentity_t *)ent);
	}
}

// Touch_DoorTrigger 0x2002cfa0: an unkeyed door at rest or closing opens
static void Touch_DoorTrigger(gentity_t *ent, gentity_t *other, int touch_mode)
{
	(void)touch_mode;
	gentity_t *door = ent->parent;
	if (!door->key && (door->mover_state == MOVER_POS1 || door->mover_state == MOVER_POS1ROTATE ||
			   door->mover_state == MOVER_2TO1ROTATE))
		Use_BinaryMover(door, other, other);
}

// Think_SpawnNewDoorTrigger 0x2002cfe0: a trigger around the team, 120 wider along its thinnest axis
static void Think_SpawnNewDoorTrigger(gentity_t *ent)
{
	for (gentity_t *e = ent; e; e = e->teamchain)
		e->takedamage = 1;
	float mins[3], maxs[3];
	VectorCopy(ent->r.absmin, mins);
	VectorCopy(ent->r.absmax, maxs);
	for (gentity_t *e = ent->teamchain; e; e = e->teamchain)
		for (int i = 0; i < 3; i++) {
			if (e->r.absmin[i] < mins[i])
				mins[i] = e->r.absmin[i];
			if (maxs[i] < e->r.absmin[i])
				maxs[i] = e->r.absmin[i];
			if (e->r.absmax[i] < mins[i])
				mins[i] = e->r.absmax[i];
			if (maxs[i] < e->r.absmax[i])
				maxs[i] = e->r.absmax[i];
		}
	int best = maxs[1] - mins[1] < maxs[0] - mins[0];
	if (maxs[2] - mins[2] < maxs[best] - mins[best])
		best = 2;
	maxs[best] += 120.0f;
	mins[best] -= 120.0f;
	gentity_t *t = G_Spawn();
	VectorCopy(mins, t->r.mins);
	VectorCopy(maxs, t->r.maxs);
	t->parent = ent;
	t->r.contents = CONTENTS_TRIGGER;
	t->touch = Touch_DoorTrigger;
	SV_LinkEntity((sv_gentity_t *)t);
	MatchTeam(ent, ent->mover_state, level.time, 0);
}

// 0x2002d2d0 / 0x2002d370: a rotating door that starts open (spawnflags 1) swings to pos2 at once
static void DoorStartOpenRotate(gentity_t *ent)
{
	float yaw = ent->angle + ent->r.current_angles[1];
	ent->think = ReturnToPos1Rotate;
	ent->r.current_angles[1] = yaw;
	ent->s.pos.time = ent->s.apos.time = level.time;
	ent->s.apos.base[1] = yaw;
	ent->s.apos.base[2] = ent->r.current_angles[2];
	ent->mover_state = MOVER_POS2ROTATE;
	ent->s.apos.base[0] = ent->r.current_angles[0];
	ent->s.apos.type = TR_STATIONARY;
	BG_EvaluateTrajectory(&ent->s.pos, level.time, ent->r.current_origin);
	if (!(ent->r.svflags & SVF_NOCLIENT) || ent->r.contents)
		SV_LinkEntity((sv_gentity_t *)ent);
	if (ent->teammaster == ent || !ent->teammaster)
		SV_AdjustAreaPortalState((sv_gentity_t *)ent, 1);
}

static void Think_RotateDoorStart(gentity_t *ent)
{
	if (ent->spawnflags & 1)
		DoorStartOpenRotate(ent);
}

static void Think_SpawnNewDoorTriggerWrap(gentity_t *ent) { Think_SpawnNewDoorTrigger(ent); } // 0x2002d2c0
static void Think_MatchTeam(gentity_t *ent) { MatchTeam(ent, ent->mover_state, level.time, 0); } // 0x2002d390

// finishSpawningKeyedMover 0x2002d3b0: the master's next think picks the door's trigger/start
static void finishSpawningKeyedMover(gentity_t *ent)
{
	ent->nextthink = level.time + 100;
	if (ent->flags & FL_TEAMSLAVE)
		return;
	if (!ent->takedamage && ent->classname == scr_const.func_door_rotating)
		ent->think = Think_RotateDoorStart;
	else if (!ent->takedamage && ent->spawnflags & 8)
		ent->think = Think_SpawnNewDoorTriggerWrap;
	else
		ent->think = Think_MatchTeam;
	for (gentity_t *e = ent; e; e = e->teamchain)
		if (e != ent)
			e->key = ent->key;
}

// Door_reverse_sounds 0x2002d430 (start open: the opening and closing sounds swapped)
static void Door_reverse_sounds(gentity_t *e)
{
	uint8_t t;
#define SWAP(a, b) (t = e->a, e->a = e->b, e->b = t)
	SWAP(sound_closing, sound_opening);
	SWAP(sound_open_end, sound_close_end);
	SWAP(sound_close_loop, sound_open_loop);
	t = e->sound_closing_quiet, e->sound_closing_quiet = e->sound_opening_quiet, e->sound_opening_quiet = t;
	uint8_t q = e->sound_open_quiet_end;
	e->sound_open_quiet_end = e->sound_close_quiet_end, e->sound_close_quiet_end = q;
#undef SWAP
}

// DoorSetSounds 0x2002d4b0: the alias set by kind (sliding/rotating)
static void DoorSetSounds(gentity_t *e, int rotating)
{
	static const char *const names[2][11] = {
		{"door_slide_open_start", "door_slide_open_end", "door_slide_close_start", "door_slide_close_end",
		 "door_slide_open_loop", "door_slide_close_loop", "door_locked", "door_slide_open_start_quiet",
		 "door_slide_open_end_quiet", "door_slide_close_start_quiet", "door_slide_close_end_quiet"},
		{"door_rotate_open_start", "door_rotate_open_end", "door_rotate_close_start", "door_rotate_close_end",
		 "door_rotate_open_loop", "door_rotate_close_loop", "door_locked", "door_rotate_open_start_quiet",
		 "door_rotate_open_end_quiet", "door_rotate_close_start_quiet", "door_rotate_close_end_quiet"}};
	uint8_t *f[11] = {&e->sound_opening, &e->sound_open_end, &e->sound_closing, &e->sound_close_end, &e->sound_open_loop,
			  &e->sound_close_loop, &e->sound_locked, &e->sound_opening_quiet, &e->sound_open_quiet_end,
			  &e->sound_closing_quiet, &e->sound_close_quiet_end};
	for (int i = 0; i < 11; i++)
		*f[i] = (uint8_t)G_SoundAliasIndex(names[rotating][i]);
}

// G_TryDoor 0x2002d570 (trigger_use's): a door at rest opens, a keyed one plays locked
void G_TryDoor(gentity_t *ent, gentity_t *activator)
{
	int quiet = ent->flags & FL_MOVER_SLOW;
	if (ent->s.apos.type || ent->s.pos.type || ent->active)
		return;
	if (ent->key) {
		mover_sound(ent, ent->sound_locked);
		return;
	}
	Scr_AddEntity(activator);
	Scr_NotifyNum(ent->s.number, 0, scr_const.trigger, 1);
	gentity_t *m = ent->teammaster;
	if (m && ent->team && ent != m) {
		m->active = 1;
		if (quiet)
			m->flags |= FL_MOVER_SLOW;
		Use_BinaryMover(m, activator, activator);
		return;
	}
	ent->active = 1;
	if (quiet)
		ent->flags |= FL_MOVER_SLOW;
	Use_BinaryMover(ent, activator, activator);
}

// SP_func_door 0x2002d660: slides along its angle by its size less lip (8); speed 400, wait 2 s
void SP_func_door(gentity_t *ent)
{
	const char *s;
	DoorSetSounds(ent, 0);
	ent->blocked = Blocked_Door;
	if (ent->speed == 0)
		ent->speed = 400;
	if (ent->wait == 0)
		ent->wait = 2;
	ent->wait = ent->wait * 1000.0f;
	ent->key = G_SpawnString("key", "", &s) != 0;
	G_SpawnString("lip", "8", &s);
	float lip = (float)atof(s);
	G_SpawnString("dmg", "2", &s);
	ent->damage = atoi(s);
	VectorCopy(ent->r.current_origin, ent->pos1);
	SV_SetBrushModel((sv_gentity_t *)ent);
	G_SetMovedir(ent->r.current_angles, ent->movedir);
	float d = (float)((((double)ent->r.maxs[0] - ent->r.mins[0]) * fabsf(ent->movedir[0]) +
			   ((double)ent->r.maxs[1] - ent->r.mins[1]) * fabsf(ent->movedir[1]) +
			   ((double)ent->r.maxs[2] - ent->r.mins[2]) * fabsf(ent->movedir[2])) -
			  lip);
	for (int i = 0; i < 3; i++)
		ent->pos2[i] = d * ent->movedir[i] + ent->pos1[i];
	if (ent->spawnflags & 1) { // start open
		float p2[3];
		VectorCopy(ent->pos2, p2);
		VectorCopy(p2, ent->pos1);
		VectorCopy(ent->r.current_origin, ent->pos2);
		if (ent->closespeed != 0) {
			float t = ent->closespeed;
			ent->closespeed = ent->speed, ent->speed = t;
		}
		Door_reverse_sounds(ent);
	}
	if (ent->spawnflags & 2)
		ent->flags |= FL_MOVER_TOGGLE;
	InitMover(ent);
	if (!(ent->flags & FL_TEAMSLAVE)) {
		G_SpawnString("health", "0", &s);
		if (atoi(s))
			ent->takedamage = 1;
	}
	ent->nextthink = level.time + 100;
	ent->think = finishSpawningKeyedMover;
}

// func_static 0x2002da00: script-moved brushes (spawnflags 1 starts unlinked; 2/4 breakable)
static void Use_Static(gentity_t *ent, gentity_t *other, gentity_t *activator)
{
	(void)other, (void)activator;
	if (ent->r.linked)
		SV_UnlinkEntity((sv_gentity_t *)ent);
	else
		SV_LinkEntity((sv_gentity_t *)ent);
}

static void Static_Pain(gentity_t *ent, gentity_t *attacker, int damage, const float *point, int mod, const float *dir,
			int hit_loc)
{
	(void)attacker, (void)damage, (void)point, (void)mod, (void)dir, (void)hit_loc;
	float now = (float)level.time;
	int r = G_Rand();
	if ((float)(r % 1000) + ent->delay + ent->wait + 500.0f < now)
		ent->wait = (float)level.time;
}

void SP_func_static(gentity_t *ent)
{
	const char *s;
	SV_SetBrushModel((sv_gentity_t *)ent);
	InitMover(ent);
	VectorCopy(ent->r.current_origin, ent->s.pos.base);
	ent->use = Use_Static;
	if (ent->spawnflags & 1)
		SV_UnlinkEntity((sv_gentity_t *)ent);
	if (!(ent->flags & FL_TEAMSLAVE)) {
		G_SpawnString("health", "0", &s);
		if (atoi(s))
			ent->takedamage = 1;
	}
	if (ent->spawnflags & 6) {
		ent->pain = Static_Pain;
		if (ent->delay == 0)
			ent->delay = 1000;
		else
			ent->delay = ent->delay * 1000.0f;
		ent->takedamage = 1;
		ent->health = 9999;
		if (!ent->count)
			ent->count = 4;
	}
}

// func_rotating 0x2002db30: speed (100) about z, x (4) or y (8); spawnflags 2 starts off
static void Use_Func_Rotate(gentity_t *ent, gentity_t *other, gentity_t *activator)
{
	(void)other, (void)activator;
	int f = ent->spawnflags;
	float *d = ent->s.apos.delta;
	if (f & 4)
		d[2] = ent->speed;
	else if (f & 8)
		d[0] = ent->speed;
	else
		d[1] = ent->speed;
	if (f & 2)
		ent->flags &= ~FL_TEAMSLAVE;
	SV_LinkEntity((sv_gentity_t *)ent);
}

void SP_func_rotating(gentity_t *ent)
{
	if (ent->speed == 0)
		ent->speed = 100;
	ent->s.apos.type = TR_LINEAR;
	if (ent->spawnflags & 1) {
		float *d = ent->s.apos.delta;
		if (ent->spawnflags & 4)
			d[2] = ent->speed;
		else if (ent->spawnflags & 8)
			d[0] = ent->speed;
		else
			d[1] = ent->speed;
	}
	if (!ent->damage)
		ent->damage = 2;
	SV_SetBrushModel((sv_gentity_t *)ent);
	InitMover(ent);
	VectorCopy(ent->r.current_origin, ent->s.pos.base);
	if (ent->spawnflags & 2) {
		ent->flags |= FL_TEAMSLAVE;
		SV_UnlinkEntity((sv_gentity_t *)ent);
		return;
	}
	SV_LinkEntity((sv_gentity_t *)ent);
}

// func_bobbing 0x2002dc00: height (32) over speed (4) seconds along z (spawnflags 1 x, 2 y)
void SP_func_bobbing(gentity_t *ent)
{
	const char *s;
	G_SpawnString("speed", "4", &s);
	ent->speed = (float)atof(s);
	G_SpawnString("height", "32", &s);
	float height = (float)atof(s);
	G_SpawnString("dmg", "2", &s);
	ent->damage = atoi(s);
	G_SpawnString("phase", "0", &s);
	float phase = (float)atof(s);
	SV_SetBrushModel((sv_gentity_t *)ent);
	InitMover(ent);
	VectorCopy(ent->r.current_origin, ent->s.pos.base);
	ent->s.pos.duration = (int)(ent->speed * 1000.0f);
	ent->s.pos.time = (int)((float)ent->s.pos.duration * phase);
	ent->s.pos.type = TR_SINE;
	if (ent->spawnflags & 1)
		ent->s.pos.delta[0] = height;
	else if (ent->spawnflags & 2)
		ent->s.pos.delta[1] = height;
	else
		ent->s.pos.delta[2] = height;
}

// func_pendulum 0x2002dd30: speed (30) degrees of roll, one swing a second
void SP_func_pendulum(gentity_t *ent)
{
	const char *s;
	G_SpawnString("speed", "30", &s);
	float speed = (float)atof(s);
	G_SpawnString("dmg", "2", &s);
	ent->damage = atoi(s);
	G_SpawnString("phase", "0", &s);
	float phase = (float)atof(s);
	SV_SetBrushModel((sv_gentity_t *)ent);
	int dur = (int)(1000.0f / 1.0f);
	ent->s.pos.duration = dur;
	InitMover(ent);
	VectorCopy(ent->r.current_origin, ent->s.pos.base);
	VectorCopy(ent->r.current_angles, ent->s.apos.base);
	ent->s.apos.duration = dur;
	ent->s.apos.time = (int)((float)dur * phase);
	ent->s.apos.type = TR_SINE;
	ent->s.apos.delta[2] = speed;
}

// func_door_rotating 0x2002de60: swings degrees (90; spawnflags 16 the other way) in speed ms
// (1000) about z, x (4) or y (8)
void SP_func_door_rotating(gentity_t *ent)
{
	const char *s;
	if (ent->spawnflags & 1)
		ent->spawnflags |= 2;
	ent->spawnflags &= ~64;
	DoorSetSounds(ent, 1);
	if (ent->speed == 0)
		ent->speed = 1000;
	if (ent->angle == 0)
		ent->angle = 90;
	if (ent->spawnflags & 16)
		ent->angle = ent->angle * -1.0f;
	if (ent->spawnflags & 2)
		ent->flags |= FL_MOVER_TOGGLE;
	ent->key = G_SpawnString("key", "", &s) != 0;
	int f = ent->spawnflags;
	VectorClear(ent->rotate);
	if ((f & 12) != 12 && f & 4)
		ent->rotate[2] = 1;
	else if ((f & 12) != 12 && f & 8)
		ent->rotate[0] = 1;
	else
		ent->rotate[1] = 1;
	if (sqrt(((double)ent->rotate[2] * ent->rotate[2] + (double)ent->rotate[1] * ent->rotate[1]) +
		 (double)ent->rotate[0] * ent->rotate[0]) > 1.0f) {
		G_Error("Too many axis marked in func_door_rotating entity.  Only choose one axis of rotation. (defaulting to standard door rotation)");
	}
	if (ent->wait == 0)
		ent->wait = 2;
	ent->wait = ent->wait * 1000.0f;
	SV_SetBrushModel((sv_gentity_t *)ent);
	InitMoverRotate(ent);
	if (!(ent->flags & FL_TEAMSLAVE)) {
		G_SpawnString("health", "0", &s);
		if (atoi(s))
			ent->takedamage = 1;
	}
	ent->nextthink = level.time + 100;
	ent->think = finishSpawningKeyedMover;
	ent->blocked = Blocked_DoorRotate;
}

// G_FindTeams 0x20025b30: movers sharing a team key move together (the first is the master;
// a func_tramcar only with spawnflags 8, its slaves unlinked)
void G_FindTeams(void)
{
	int teams = 0, ents = 0;
	for (int i = 1; i < level.num_entities; i++) {
		gentity_t *e = &g_entities[i];
		if (!e->inuse || !e->team || e->flags & FL_TEAMSLAVE)
			continue;
		if (e->classname == scr_const.func_tramcar) {
			if (!(e->spawnflags & 8))
				continue;
			e->teammaster = e;
		}
		teams++, ents++;
		for (int j = i + 1; j < level.num_entities; j++) {
			gentity_t *e2 = &g_entities[j];
			if (!e2->inuse || !e2->team || e2->flags & FL_TEAMSLAVE || e->team != e2->team)
				continue;
			ents++;
			e2->teamchain = e->teamchain;
			e->teamchain = e2;
			e2->teammaster = e;
			e2->flags |= FL_TEAMSLAVE;
			if (e2->classname == scr_const.func_tramcar)
				SV_UnlinkEntity((sv_gentity_t *)e2);
		}
	}
	G_Printf("%i teams with %i entities\n", teams, ents);
}
