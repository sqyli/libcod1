// libcod1 engine: the game module's bg_misc (0x20004f50..0x20006fe4): a player's entity state from
// its playerstate, item pickup tests (trajectories: engine/bg_trajectory.c, shared with the client). Float operations as the DLL's x87 code
// (53-bit, so double here) with its float stores.
#include "g_local.h"
#include <math.h>
#include <string.h>

// BG_AddPredictableEventToPlayerstate 0x20005800
void BG_AddPredictableEventToPlayerstate(int event, int parm, playerstate_t *ps)
{
	if (!event)
		return;
	ps->events[ps->event_sequence & 3] = event & 0xff;
	ps->event_parms[ps->event_sequence & 3] = parm & 0xff;
	ps->event_sequence++;
}

// the events only the predicting client plays (footsteps and such: 0x20055eac)
static int predictable_only(int ev) { return ev == 140 || ev == 141 || ev == 142 || ev == 143 || ev == 175 || ev == 176; }

static float snap(float v) { return (float)(int)v; } // _ftol2: toward zero

static void copy_events(playerstate_t *ps, entity_state_t *es)
{
	if (ps->entity_event_sequence - ps->event_sequence < 0) {
		if (ps->event_sequence - ps->entity_event_sequence > 4)
			ps->entity_event_sequence = ps->event_sequence - 4;
		es->event_parm = ps->event_parms[ps->entity_event_sequence & 3] & 0xff;
		ps->entity_event_sequence++;
	} else
		es->event_parm = 0;
	for (int seq = ps->old_event_sequence; seq != ps->event_sequence; seq++) {
		int ev = ps->events[seq & 3] & 0xff;
		if (predictable_only(ev))
			continue;
		es->events[es->event_sequence & 3] = ev;
		es->event_parms[es->event_sequence & 3] = ps->event_parms[seq & 3] & 0xff;
		es->event_sequence++;
	}
	ps->old_event_sequence = ps->event_sequence;
}

// a prone (or going prone) player's torso height and pitches fade with the view height lerp
static int prone_stance(const playerstate_t *ps) // 0x20007110 == STANCE_PRONE
{
	return ps->pm_flags & PMF_PRONE || ps->view_height_lerp_target == ps->prone_view_height ||
	       (ps->view_height_lerp_time && ps->view_height_lerp_target == ps->crouch_view_height && !ps->view_height_lerp_down);
}

static int lerp_duration(const playerstate_t *ps) // 0x20009370
{
	if (ps->view_height_lerp_target == ps->prone_view_height)
		return ps->pm_flags & PMF_PRONE_DIVE ? 200 : bg_duck2prone_time.integer;
	if (ps->view_height_lerp_target != ps->crouch_view_height)
		return 200;
	if (ps->view_height_lerp_down)
		return ps->pm_flags & PMF_PRONE_DIVE ? 100 : 150;
	return bg_prone2duck_time.integer;
}

// BG_PlayerStateToEntityState 0x20005840
void BG_PlayerStateToEntityState(playerstate_t *ps, entity_state_t *es, int snap_vectors)
{
	es->etype = ps->pm_flags & (PMF_FOLLOW | PMF_PLAYING) ? ET_PLAYER : ET_INVISIBLE;
	es->pos.type = TR_INTERPOLATE;
	VectorCopy(ps->origin, es->pos.base);
	if (snap_vectors)
		for (int i = 0; i < 3; i++)
			es->pos.base[i] = snap(es->pos.base[i]);
	es->apos.type = TR_INTERPOLATE;
	VectorCopy(ps->viewangles, es->apos.base);
	if (snap_vectors)
		for (int i = 0; i < 3; i++)
			es->apos.base[i] = snap(es->apos.base[i]);
	float md = (float)ps->movement_dir;
	if (ps->movement_dir > 128)
		md -= 256;
	es->angles2[1] = md;
	es->legs_anim = ps->legs_anim;
	es->torso_anim = ps->torso_anim;
	es->client_num = ps->client_num;
	es->eflags = ps->eflags;
	if (ps->eflags & EF_TURRET_STANCES)
		es->other_entity_num = ps->viewlocked_ent;
	if (ps->pm_type < PM_DEAD)
		es->eflags &= ~EF_DEAD;
	else
		es->eflags |= EF_DEAD;
	if (ps->pm_flags & PMF_ADS)
		es->eflags |= EF_AIMDOWNSIGHT;
	else
		es->eflags &= ~EF_AIMDOWNSIGHT;
	es->leanf = ps->leanf;
	if (prone_stance(ps)) {
		float f = 1;
		if (ps->view_height_lerp_time) {
			double d = (double)(ps->command_time - ps->view_height_lerp_time) / lerp_duration(ps);
			f = (float)d;
			if (d < 0)
				f = 0;
			else if (f > 1)
				f = 1;
			if (!ps->view_height_lerp_down)
				f = 1 - f;
		}
		es->torso_height = f * ps->torso_height;
		es->torso_pitch = G_AngleNormalize180(ps->torso_pitch) * f;
		es->waist_pitch = G_AngleNormalize180(ps->waist_pitch) * f;
	} else
		es->torso_height = es->torso_pitch = es->waist_pitch = 0;
	copy_events(ps, es);
	es->weapon = ps->weapon & 0xff;
	es->ground_entity_num = ps->ground_entity_num & 0xffff;
}

// BG_PlayerStateToEntityStateExtrapolate 0x20005ba0 (g_smoothClients): moving on along the
// velocity for 50 ms; the fade in floats, its stance test without the lerp time
void BG_PlayerStateToEntityStateExtrapolate(playerstate_t *ps, entity_state_t *es, int time, int snap_vectors)
{
	es->pos.type = TR_LINEAR_STOP;
	VectorCopy(ps->origin, es->pos.base);
	VectorCopy(ps->velocity, es->pos.delta);
	es->pos.time = time;
	es->pos.duration = 50;
	es->apos.type = TR_INTERPOLATE;
	VectorCopy(ps->viewangles, es->apos.base);
	es->angles2[1] = (float)ps->movement_dir;
	es->eflags = ps->eflags;
	if (ps->entity_event_sequence - ps->event_sequence < 0) {
		if (ps->event_sequence - ps->entity_event_sequence > 4)
			ps->entity_event_sequence = ps->event_sequence - 4;
		es->event_parm = ps->event_parms[ps->entity_event_sequence & 3] & 0xff;
		ps->entity_event_sequence++;
	} else
		es->event_parm = 0;
	if (ps->old_event_sequence - ps->event_sequence > 0)
		ps->old_event_sequence = ps->event_sequence;
	for (int seq = ps->old_event_sequence; seq != ps->event_sequence; seq++) {
		int ev = ps->events[seq & 3] & 0xff;
		if (predictable_only(ev))
			continue;
		es->events[es->event_sequence & 3] = ev;
		es->event_parms[es->event_sequence & 3] = ps->event_parms[seq & 3] & 0xff;
		es->event_sequence++;
	}
	ps->old_event_sequence = ps->event_sequence;
	es->weapon = ps->weapon & 0xff;
	es->ground_entity_num = ps->ground_entity_num & 0xffff;
	es->etype = ps->pm_flags & (PMF_FOLLOW | PMF_PLAYING) ? ET_PLAYER : ET_INVISIBLE;
	if (snap_vectors)
		for (int i = 0; i < 3; i++)
			es->pos.base[i] = snap(es->pos.base[i]), es->apos.base[i] = snap(es->apos.base[i]);
	es->legs_anim = ps->legs_anim;
	es->torso_anim = ps->torso_anim;
	es->client_num = ps->client_num;
	if (ps->eflags & EF_TURRET_STANCES)
		es->other_entity_num = ps->viewlocked_ent;
	if (ps->pm_type < PM_DEAD)
		es->eflags &= ~EF_DEAD;
	else
		es->eflags |= EF_DEAD;
	if (ps->pm_flags & PMF_ADS)
		es->eflags |= EF_AIMDOWNSIGHT;
	else
		es->eflags &= ~EF_AIMDOWNSIGHT;
	es->leanf = ps->leanf;
	if (!(ps->pm_flags & PMF_PRONE) && ps->view_height_lerp_target != ps->prone_view_height &&
	    (!ps->view_height_lerp_time || ps->view_height_lerp_target != ps->crouch_view_height || ps->view_height_lerp_down)) {
		es->torso_height = es->torso_pitch = es->waist_pitch = 0;
		return;
	}
	float f = (float)(ps->command_time - ps->view_height_lerp_time) / (float)lerp_duration(ps);
	if (f < 0)
		f = 0;
	else if (f > 1)
		f = 1;
	if (!ps->view_height_lerp_down)
		f = 1 - f;
	es->torso_height = f * ps->torso_height;
	es->torso_pitch = G_AngleNormalize180(ps->torso_pitch) * f;
	es->waist_pitch = G_AngleNormalize180(ps->waist_pitch) * f;
}

// BG_PlayerTouchesItem 0x20005020: the item within 36 sideways and -88..18 up of the player
int BG_PlayerTouchesItem(const playerstate_t *ps, const entity_state_t *item, int time)
{
	float origin[3];
	BG_EvaluateTrajectory(&item->pos, time, origin);
	float d = ps->origin[0] - origin[0];
	if (d > 36 || d < -36)
		return 0;
	d = ps->origin[1] - origin[1];
	if (d > 36 || d < -36)
		return 0;
	d = ps->origin[2] - origin[2];
	return d <= 18 && d >= -88;
}

// 0x2000f6f0: the ammo a weapon's pickup can still add: its clip or ammo pool to the max, a shared
// cap less what every owned weapon under it holds (each pool counted once)
int BG_WeaponAmmoRoom(const playerstate_t *ps, int weapon)
{
	const weapon_info_t *w = &bg_weapons[weapon];
	int cap = w->shared_ammo_cap_index;
	if (cap < 0)
		return w->clip_only ? bg_ammo_clip_sizes[w->clip_index] - ps->ammoclip[w->clip_index]
				    : bg_ammo_max[w->ammo_index] - ps->ammo[w->ammo_index];
	int room = bg_shared_ammo_caps[cap];
	uint8_t seen_ammo[BG_MAX_AMMO] = {0}, seen_clip[BG_MAX_AMMO] = {0};
	for (int i = 1; i <= bg_num_weapons; i++) {
		const weapon_info_t *o = &bg_weapons[i];
		if (!(ps->weapons[i >> 5] & 1u << (i & 31)) || o->shared_ammo_cap_index != cap)
			continue;
		if (!o->clip_only) {
			if (!seen_ammo[o->ammo_index]) {
				room -= ps->ammo[o->ammo_index];
				seen_ammo[o->ammo_index] = 1;
			}
		} else if (!seen_clip[o->clip_index]) {
			room -= ps->ammoclip[o->clip_index];
			seen_clip[o->clip_index] = 1;
		}
	}
	return room;
}

// BG_CanItemBeGrabbed 0x200050b0: never one's own drop; a weapon not owned only when `touch_only`
// is off (else ammo room counts), ammo with room (an unowned clip-only weapon's never), health under max
int BG_CanItemBeGrabbed(const entity_state_t *ent, const playerstate_t *ps, int touch_only)
{
	if (ent->index < 1 || ent->index > 69)
		G_Error("BG_CanItemBeGrabbed: index out of range");
	const gitem_t *item = &bg_itemlist[ent->index];
	if (ent->client_num == ps->client_num)
		return 0;
	int owned = item->tag >= 0 && ps->weapons[item->tag >> 5] & 1u << (item->tag & 31);
	switch (item->type) {
	case IT_BAD:
		G_Error("BG_CanItemBeGrabbed: IT_BAD");
	case IT_WEAPON:
		if (!owned)
			return !touch_only;
		return BG_WeaponAmmoRoom(ps, item->tag) > 0;
	case IT_AMMO:
		if (!owned && !bg_weapons[item->tag].clip_only)
			return 0;
		return BG_WeaponAmmoRoom(ps, item->tag) > 0;
	case IT_HEALTH:
		return ps->stats[STAT_HEALTH] < ps->stats[STAT_MAX_HEALTH];
	}
	return 0;
}
