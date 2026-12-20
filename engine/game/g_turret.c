// libcod1 engine: mounted guns at run time (g_turret_mp.c 0x20027520..0x20028ef0; names from the
// 1.1d Linux module). The spawn is in g_misc.c. A user aims within the arcs (at most 15 degrees
// from the gun's current aim a frame), fires every fireTime while holding attack, and his body is
// posed and placed around the gun by the turret anims (turret_UpdateUserPosition).
#include "g_local.h"
#include "server.h"
#include "xanim_tree.h"
#include <math.h>

#define EV_FIRE_WEAPON_MG42 168
#define EV_STANCE_RESTORE 140 // + the user's stance when he mounted (0 stand, 1 duck, 2 prone)
#define EF_TURRET_PRONE 0x4000
#define EF_TURRET_DUCK 0x8000

// 0x20013f60: the yaw of a direction (atan2 x 180 / the float pi), 0 for a vertical one
static float vectoyaw_signed(const float v[2])
{
	if (v[1] == 0 && v[0] == 0)
		return 0;
	return (float)(atan2(v[1], v[0]) * 180.0 / (double)3.14159265f);
}

// 0x20016330: a yaw's axis (forward, left, up)
static void YawToAxis(float yaw, float axis[3][3])
{
	float a = yaw * DEG2RAD_F, c = (float)cos(a), s = (float)sin(a);
	VectorSet(axis[0], c, s, 0);
	VectorSet(axis[1], 0 - s, 0 - -c, 0); // the right (s, -c, 0) negated
	VectorSet(axis[2], 0, 0, 1);
}

static void turret_axis(const gentity_t *ent, float axis[4][3])
{
	AnglesToAxis(ent->r.current_angles, axis);
	VectorCopy(ent->r.current_origin, axis[3]);
}

// turret_GetMuzzle 0x20027520: along the user's view, as far from tag_player as tag_flash is
static int turret_GetMuzzle(gentity_t *self, gentity_t *user, weapon_fire_t *wp)
{
	float pos[2][3];
	static const char *const tags[2] = {"tag_flash", "tag_player"};
	for (int i = 0; i < 2; i++)
		if (!G_DObjGetWorldTagPos(self, tags[i], pos[i])) {
			G_DPrintf("Couldn't find %s on turret (entity %d, classname '%s').\n", tags[i], self->s.number,
				  SL_ConvertToString(self->classname));
			return 0;
		}
	const float *flash = pos[0], *player = pos[1];
	BG_AngleVectors(user->client->ps.ps.viewangles, wp->forward, wp->right, wp->up);
	float d[3] = {flash[0] - player[0], flash[1] - player[1], flash[2] - player[2]};
	VectorCopy(wp->forward, wp->gun_forward);
	float len = G_VectorNormalize2(d, d);
	for (int i = 0; i < 3; i++)
		wp->muzzle[i] = (float)((double)len * wp->forward[i] + player[i]);
	return 1;
}

// 0x20027660: a bullet without spread (projectile turrets: the rocket path), the flash event
static void turret_Fire(gentity_t *self, gentity_t *user, int damage)
{
	if (user == &g_entities[ENTITYNUM_NONE])
		user = &g_entities[ENTITYNUM_WORLD];
	weapon_fire_t wp;
	if (!turret_GetMuzzle(self, user, &wp))
		return;
	wp.weapon = &bg_weapons[self->s.weapon];
	if (wp.weapon->weapon_type == WEAPTYPE_BULLET) {
		float end[3];
		Bullet_Endpos(0, &wp, end);
		Bullet_Fire_Extended(self, user, wp.muzzle, end, damage, 0, &wp, self);
	} else
		Weapon_RocketLauncher_Fire(self, 0, &wp);
	G_AddEvent(self, EV_FIRE_WEAPON_MG42, 0);
}

// 0x20028210: the loop sound for three shots' time, the view locked to the fire
static void turret_FireShot(gentity_t *self, gentity_t *user)
{
	self->turret->fire_sound_time = bg_weapons[self->s.weapon].fire_time * 3;
	if (!user->client)
		return;
	turret_Fire(self, user, self->damage);
	user->client->ps.ps.viewlocked = 2;
}

// turret_UpdateTargetAngles 0x200280a0: the user's view within the arcs and at most 15 degrees
// from the gun's aim; a clamped view is turned back
static void turret_UpdateTargetAngles(gentity_t *user, gentity_t *self)
{
	turret_t *t = self->turret;
	playerstate_t *ps = &user->client->ps.ps;
	ps->viewlocked = 1;
	ps->viewlocked_ent = self->s.number;
	ps->gunfx = 0;
	int clamped = 0;
	float a[2];
	for (int i = 0; i < 2; i++) {
		float d = G_AngleDelta(ps->viewangles[i], self->r.current_angles[i]);
		a[i] = d;
		if (d > t->arcmax[i])
			a[i] = t->arcmax[i], clamped = 1;
		else if (d < t->arcmin[i])
			a[i] = t->arcmin[i], clamped = 1;
		float e = G_AngleDelta(a[i], self->s.angles2[i]);
		if (fabsf(e) > 15.0) {
			clamped = 1;
			a[i] = e > 0 ? self->s.angles2[i] + 15.0f : self->s.angles2[i] - 15.0f;
		}
	}
	self->s.angles2[0] = a[0], self->s.angles2[1] = a[1], self->s.angles2[2] = 0;
	if (t->flags & TURRET_JUST_USED) {
		t->flags &= ~TURRET_JUST_USED;
		self->s.eflags ^= EF_TELEPORT_BIT;
	}
	if (clamped) {
		float v[3] = {a[0] + self->r.current_angles[0], a[1] + self->r.current_angles[1], 0};
		SetClientViewAngle(user, v);
	}
}

static const char *anim_name(const scr_animtree_t *tree, int node)
{
	return tree->entries[node].child_count ? "<non-leaf anim>" : SL_ConvertToString(tree->entries[node].name);
}

// 1000 / frametime x the weight still to go: the seconds a blend takes (0: at once)
static float blend_time(xanim_tree_t *tree, int node, float goal)
{
	double r = fabs((double)XAnim_GetWeight(tree, node) - goal) * (1000.0f / (double)level.frame_time);
	return r > 0 ? (float)(1.0 / r) : 0;
}

static void set_weight(xanim_tree_t *tree, int node, float goal)
{
	XAnim_SetGoalWeight(tree, node, goal, blend_time(tree, node, goal), 1.0f, 0, 0);
}

// 0x20015b60: a root delta's yaw pair as degrees
static float delta_yaw(const float rot[2])
{
	float s = rot[0] * rot[0];
	float t = (float)((double)rot[1] * rot[1] + s);
	float k = (float)(2.0f / (double)t);
	return (float)(atan2((double)rot[1] * rot[0] * k, 1.0 - (double)k * s) * 57.295776367187500);
}

// turret_UpdateUserPosition 0x20027710: the user's legs turret anim has one child per height
// above tag_weapon, each a set of yaw steps (animHorRotateInc apart, by tag_weapon's yaw): the
// two rows around his height and the two steps around the yaw get the goal weights, then the
// blend's root position (turned by the tag's yaw, at his height) through the gun's axis places
// him, dropped to the floor below the gun's height
static void turret_UpdateUserPosition(gentity_t *user, gentity_t *self)
{
	clientinfo_t *ci = &bg_clientinfo[user->s.client_num];
	if (!ci->legs.anim_number || !ci->legs.animation || !(ci->legs.animation->flags & ANIMFL_TURRET))
		return;
	const float *mat = G_DObjGetLocalTagMatrix(self, "tag_weapon");
	if (!mat) {
		G_DPrintf("WARNING: aborting player positioning on turret since 'tag_weapon' does not exist\n");
		return;
	}
	const weapon_info_t *w = &bg_weapons[self->s.weapon];
	xanim_tree_t *tree = ci->tree;
	const scr_animtree_t *anims = bgs.tree;
	int legs = ci->legs.anim_number & ~ANIM_TOGGLEBIT;
	float tag_yaw = vectoyaw_signed(mat);
	float axis[4][3];
	turret_axis(self, axis);
	double dx = (double)user->r.current_origin[0] - axis[3][0], dy = (double)user->r.current_origin[1] - axis[3][1],
	       dz = (double)user->r.current_origin[2] - axis[3][2];
	float h = (float)((axis[2][2] * dz + axis[2][1] * dy) + axis[2][0] * dx);
	float h2 = h - mat[14];
	XAnim_ClearTreeGoalWeightsStrict(tree, legs, 0);
	int rows = anims->entries[legs].child_count;
	if (!rows)
		G_Error("\x15Player anim '%s' has no children", anim_name(anims, legs));
	float prev_h = 0, prev_frac = 0, frac = 0, rot[2], trans[3];
	int i = 0, j = 0, prev_j = 0, row = 0, cj = 0, cj1 = 0;
	for (; i < rows; i++) {
		row = anims->entries[legs].first_child + i;
		XAnim_SetGoalWeight(tree, row, 1.0f, 1.0f, 1.0f, 0, 0);
		int steps = anims->entries[row].child_count;
		if (!steps)
			G_Error("\x15Player anim '%s' has no children", anim_name(anims, row));
		double x = steps * 0.5f - (double)tag_yaw / w->anim_hor_rotate_inc;
		if (x < 0)
			x = 0;
		else {
			float last = (float)(steps - 1);
			if (!(x < last))
				x = last;
		}
		j = (int)x;
		frac = (float)(x - j);
		cj = anims->entries[row].first_child + j;
		XAnim_SetGoalWeight(tree, cj, 1.0f - frac, 1.0f, 1.0f, 0, 0);
		if (frac != 0) {
			cj1 = cj + 1;
			XAnim_SetGoalWeight(tree, cj1, frac, 1.0f, 1.0f, 0, 0);
		}
		XAnim_CalcAbsDelta(tree, row, rot, trans);
		if (!(trans[2] < h2))
			break;
		prev_h = trans[2], prev_frac = frac, prev_j = j;
	}
	XAnim_ClearTreeGoalWeightsStrict(tree, legs, 0);
	set_weight(tree, cj, 1.0f - frac);
	if (frac != 0)
		set_weight(tree, cj1, frac);
	if (i == 0 || i == rows) {
		if (!G_DObjGetLocalTagMatrix(self, "tag_aim")) {
			G_DPrintf("WARNING: aborting player positioning on turret since 'tag_aim' does not exist\n");
			return;
		}
		set_weight(tree, row, 1.0f);
	} else {
		float t = (float)(((double)h2 - prev_h) / ((double)trans[2] - prev_h));
		set_weight(tree, row, t);
		int prow = anims->entries[legs].first_child + i - 1;
		set_weight(tree, prow, 1.0f - t);
		int pj = anims->entries[prow].first_child + prev_j;
		set_weight(tree, pj, 1.0f - prev_frac);
		if (prev_frac != 0)
			set_weight(tree, pj + 1, prev_frac);
	}
	XAnim_CalcAbsDelta(tree, legs, rot, trans);
	// RotatePointAroundZ 0x20015780 by the tag's yaw
	float a = tag_yaw * DEG2RAD_F, c = (float)cos(a), s = (float)sin(a);
	float tx = (float)((double)c * trans[0] - (double)s * trans[1]);
	trans[1] = (float)((double)s * trans[0] + (double)c * trans[1]);
	trans[0] = tx;
	float local[4][3], out[4][3];
	YawToAxis(delta_yaw(rot) + tag_yaw, local);
	local[3][0] = trans[0] + mat[12], local[3][1] = trans[1] + mat[13], local[3][2] = h;
	MatrixMultiply43(local, axis, out);
	playerstate_t *ps = &user->client->ps.ps;
	VectorCopy(out[3], ps->origin);
	float start[3] = {ps->origin[0], ps->origin[1], self->r.current_origin[2]};
	trace_t tr;
	SV_Trace(&tr, start, NULL, NULL, ps->origin, user->s.number, MASK_PLAYERSOLID, 0, 0, NULL, 0);
	if (tr.fraction < 1)
		ps->origin[2] = tr.endpos[2];
	BG_PlayerStateToEntityState(ps, &user->s, 1);
	VectorCopy(ps->origin, user->r.current_origin);
	G_AxisToAngles((const float(*)[3])out, user->r.current_angles);
	SV_LinkEntity((sv_gentity_t *)user);
}

// turret_think_client 0x20028270: aim, place the user, fire every fireTime (50 ms a frame)
static void turret_think_client(gentity_t *user, gentity_t *self)
{
	turret_t *t = self->turret;
	turret_UpdateTargetAngles(user, self);
	turret_UpdateUserPosition(user, self);
	user->client->ps.ps.viewlocked = 1;
	self->s.eflags &= ~EF_FIRING;
	t->fire_time -= 50;
	if (t->fire_time > 0)
		return;
	t->fire_time = 0;
	if (user->client->buttons & BUTTON_ATTACK) {
		t->fire_time = bg_weapons[self->s.weapon].fire_time;
		turret_FireShot(self, user);
		self->s.eflags |= EF_FIRING;
	}
}

// 0x200282f0: the loop sound while firing, the stop sound once it runs out
static void turret_UpdateSound(gentity_t *self)
{
	turret_t *t = self->turret;
	self->s.loop_sound = 0;
	if (t->fire_sound_time <= 0)
		return;
	self->s.loop_sound = t->fire_sound;
	t->fire_sound_time -= 50;
	if (t->fire_sound_time <= 0 && t->stop_fire_sound) {
		self->s.loop_sound = 0;
		G_AddEvent(self, EV_SOUND_ALIAS, t->stop_fire_sound);
	}
}

// G_ClientStopUsingTurret 0x20028340: the user's stance back, him back where he stood
void G_ClientStopUsingTurret(gentity_t *self)
{
	turret_t *t = self->turret;
	gentity_t *user = &g_entities[self->r.owner_num];
	t->fire_sound_time = 0;
	self->s.loop_sound = 0;
	if (t->prev_stance != -1) {
		G_AddEvent(user, EV_STANCE_RESTORE + (t->prev_stance == 2 ? 2 : t->prev_stance == 1 ? 1 : 0), 0);
		t->prev_stance = -1;
	}
	TeleportPlayer(user, t->user_origin, user->r.current_angles);
	playerstate_t *ps = &user->client->ps.ps;
	ps->eflags &= ~EF_TURRET_STANCES;
	ps->viewlocked = 0;
	ps->viewlocked_ent = ENTITYNUM_NONE;
	user->active = 0;
	ps->gunfx = 0;
	user->s.other_entity_num = 0;
	self->active = 0;
	self->r.owner_num = ENTITYNUM_NONE;
	t->flags &= ~TURRET_JUST_USED;
}

// turret_ClientEndFrame 0x20028420: a user still on it and playing works it, else gets off
void turret_ClientEndFrame(gentity_t *self)
{
	gentity_t *user = &g_entities[self->r.owner_num];
	if (user->active == 1 && user->client->sess.session_state == SESS_STATE_PLAYING) {
		turret_think_client(user, self);
		turret_UpdateSound(self);
	} else
		G_ClientStopUsingTurret(self);
}

// turret_ReturnToDefaultPos 0x20028470: turn toward the goal at the turn speeds (200 a second
// without; 360 for the pitch while dropping), angles2[2] holding the pitch still to go; 1 there
static int turret_ReturnToDefaultPos(gentity_t *self, const float goal[2], int turn_speeds)
{
	turret_t *t = self->turret;
	float *a = self->s.angles2;
	float old_pitch = a[0];
	a[0] = a[0] + a[2];
	int done = 1;
	float speed[2];
	if (turn_speeds)
		speed[0] = bg_weapons[self->s.weapon].vert_turn_speed, speed[1] = bg_weapons[self->s.weapon].hor_turn_speed;
	else
		speed[0] = speed[1] = 200;
	if (t->flags & 0x200 && t->flags & 0x100 && speed[0] < 360)
		speed[0] = 360;
	for (int i = 0; i < 2; i++) {
		float step = speed[i] * 0.05f;
		speed[i] = step;
		float d = G_AngleDelta(goal[i], a[i]);
		if (d > step)
			d = step, done = 0;
		else if (d < -step)
			d = -step, done = 0;
		a[i] = d + a[i];
	}
	float pitch = a[0];
	a[2] = pitch;
	if (t->flags & 0x200) {
		int past = t->flags & 0x400 ? a[0] < t->pitch_limit : a[0] > t->pitch_limit;
		if (past)
			pitch = t->pitch_limit;
		else
			t->flags &= ~0x100;
	}
	float d = G_AngleDelta(pitch, old_pitch);
	if (d > speed[0])
		d = speed[0], done = 0;
	else if (d < -speed[0])
		d = -speed[0], done = 0;
	a[0] = d + old_pitch;
	a[2] = (float)((double)a[2] - ((double)d + old_pitch));
	return done;
}

// turret_think 0x20028660: unused, it drops to its rest pitch
static void turret_think(gentity_t *self)
{
	self->nextthink = level.time + 50;
	if (self->tag_info)
		G_GeneralLink(self);
	if (g_entities[self->r.owner_num].client)
		return;
	turret_UpdateSound(self);
	self->s.eflags &= ~EF_FIRING;
	float goal[2] = {self->turret->drop_pitch, 0};
	turret_ReturnToDefaultPos(self, goal, 0);
}

// turret_think_init 0x200286e0: the rest pitch: tipped down 3 degrees at a time (30 steps)
// until the sweep from tag_aim to tag_butt hits something
void turret_think_init(gentity_t *self)
{
	self->think = turret_think;
	self->nextthink = level.time + 50;
	const float *aim = G_DObjGetLocalTagMatrix(self, "tag_aim");
	if (!aim)
		return;
	const float *butt = G_DObjGetLocalTagMatrix(self, "tag_butt");
	if (!butt)
		return;
	float axis[4][3], start[3];
	turret_axis(self, axis);
	float d[3] = {butt[12] - aim[12], butt[13] - aim[13], butt[14] - aim[14]};
	MatrixTransformVector43(aim + 12, (const float(*)[3])axis, start);
	for (int k = 0; k <= 30; k++) {
		float angles[3] = {(float)k * -3.0f, 0, 0}, f[3], r[3], u[3], l[3], v[3], p[3], end[3];
		BG_AngleVectors(angles, f, r, u);
		for (int i = 0; i < 3; i++)
			l[i] = 0 - r[i];
		v[0] = (float)(((double)u[0] * d[2] + (double)l[0] * d[1]) + (double)f[0] * d[0]);
		v[1] = (float)(((double)u[1] * d[2] + (double)f[1] * d[0]) + (double)l[1] * d[1]);
		v[2] = (float)(((double)u[2] * d[2] + (double)f[2] * d[0]) + (double)l[2] * d[1]);
		for (int i = 0; i < 3; i++)
			p[i] = v[i] + aim[12 + i];
		for (int i = 0; i < 3; i++)
			end[i] = (float)((((double)axis[2][i] * p[2] + (double)axis[1][i] * p[1]) + (double)axis[0][i] * p[0]) +
					 axis[3][i]);
		trace_t tr;
		SV_Trace(&tr, start, NULL, NULL, end, self->s.number, 0x11, 0, 1, g_flat_priority_map, 1);
		if (tr.fraction < 1) {
			self->turret->drop_pitch = angles[0];
			return;
		}
	}
}

// turret_controller 0x20028a00: the aim on tag_aim and tag_aim_animated, the pitch still to go
// on tag_flash
void turret_controller(gentity_t *self, uint32_t *part_bits)
{
	static const float zero[3];
	float aim[3] = {self->s.angles2[0], self->s.angles2[1], 0}, flash[3] = {self->s.angles2[2], 0, 0};
	static const char *const tags[3] = {"tag_aim", "tag_aim_animated", "tag_flash"};
	for (int i = 0; i < 3; i++) {
		int bone = SV_DObjGetBoneIndex(self->s.number, tags[i]);
		if (bone >= 0 && SV_DObjSetRotTransIndex(self->s.number, part_bits, bone, 1))
			G_DObjSetRotTrans(self->s.number, bone, i < 2 ? aim : flash, zero);
	}
}

// 0x20028b10: the player within the yaw arcs as seen from the gun (acos of the directions)
static int turret_facing(const gentity_t *self, const gentity_t *player)
{
	const turret_t *t = self->turret;
	float center = self->r.current_angles[1] + t->arcmin[1];
	float half = (fabsf(t->arcmax[1]) + fabsf(t->arcmin[1])) * 0.5f;
	float yaw = G_AngleNormalize180(half + center) * DEG2RAD_F;
	float dir[3] = {(float)cos(yaw), (float)sin(yaw), 0};
	G_VectorNormalize2(dir, dir);
	float d[3] = {self->r.current_origin[0] - player->r.current_origin[0],
		      self->r.current_origin[1] - player->r.current_origin[1], 0};
	G_VectorNormalize2(d, d);
	float dot = (float)(((double)dir[2] * d[2] + (double)dir[1] * d[1]) + (double)dir[0] * d[0]);
	float ang = (float)acos(dot);
	if (ang > 3.14159265f || ang < -3.14159265f)
		ang = 3.14159265f;
	float deg = (float)((double)ang * 180.0f / 3.14159265f);
	return deg <= half;
}

// G_IsTurretUsable 0x20028ce0: free, alive, facing it, no cooked grenade, on the ground
int G_IsTurretUsable(gentity_t *self, gentity_t *player)
{
	if (self->active || !self->turret || !self->takedamage || !turret_facing(self, player))
		return 0;
	const playerstate_t *ps = &player->client->ps.ps;
	return !ps->grenade_time_left && ps->ground_entity_num != ENTITYNUM_NONE;
}

// turret_use 0x20028d40: the user mounts: his stance kept for later, the mounted stance flags by
// the gun's, the aim from his view within the arcs
void turret_use(gentity_t *self, gentity_t *other, gentity_t *activator)
{
	(void)activator;
	turret_t *t = self->turret;
	playerstate_t *ps = &other->client->ps.ps;
	other->active = 1;
	self->active = 1;
	self->r.owner_num = other->s.number;
	ps->viewlocked = 1;
	ps->viewlocked_ent = self->s.number;
	t->flags |= TURRET_JUST_USED;
	VectorCopy(other->r.current_origin, t->user_origin);
	other->s.other_entity_num = self->s.number;
	t->prev_stance = ps->pm_flags & PMF_PRONE ? 2 : (ps->pm_flags & PMF_DUCKED) >> 1;
	if (t->stance == 2)
		ps->eflags = (ps->eflags | EF_TURRET_PRONE) & ~EF_TURRET_DUCK;
	else if (t->stance == 1)
		ps->eflags = (ps->eflags | EF_TURRET_DUCK) & ~EF_TURRET_PRONE;
	else
		ps->eflags |= EF_TURRET_STANCES;
	VectorCopy(self->r.current_angles, self->target_angles);
	for (int i = 0; i < 2; i++) {
		float a = G_AngleDelta(ps->viewangles[i], self->r.current_angles[i]);
		self->s.angles2[i] = a;
		if (a > t->arcmax[i])
			self->s.angles2[i] = t->arcmax[i];
		else if (a < t->arcmin[i])
			self->s.angles2[i] = t->arcmin[i];
	}
	float v[3] = {self->r.current_angles[0] + self->s.angles2[0], self->s.angles2[1] + self->r.current_angles[1], 0};
	SetClientViewAngle(other, v);
}
