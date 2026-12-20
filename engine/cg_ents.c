// libcod1 engine: the cgame's entities: players (models, anim channels, body angles), head icons,
// the first-person weapon. Shared client state: cl_local.h.
#include "cl_local.h"

// ---- players (CG_Player 0x30028210, CG_PlayerCorpse 0x30028400)

static int cfield(const char *name)
{
	for (int i = 0; i < CLIENT_FIELDS; i++)
		if (!strcmp(client_fields[i].name, name))
			return i;
	Com_Error("no client field %s", name);
}

// ---- player anim trees (the cgame's, CG_PlayerAnimation 0x30004e40). Every player and corpse
// plays a tree of the "multiplayer" anims; its legs and torso lerp frames follow legsAnim and
// torsoAnim (the 512 bit flips to restart the same clip): CG_SetLerpFrameAnimation 0x300036b0
// sets the goal weights, CG_RunLerpFrame 0x30003be0 a moving clip's rate from the speed. The
// times advance once at the frame's start (0x3001bd00), the notetracks set the gun hand.

static const scr_animtree_t *ptree;
static int n_root, n_torso, n_legs, n_turning;

static float ms_to_s(int ms) { return (float)(ms * (double)0.001f); } // fild, fmul 0.001f, fstp

int anim_debug(void)
{
	static cvar_t *v;
	if (!v)
		v = Cvar_Get("cl_animdebug", "0", 0);
	return v->integer;
}

static float angle_sub(float a, float b)
{
	float d = fmodf(a - b, 360);
	return d > 180 ? d - 360 : d < -180 ? d + 360 : d;
}

static int anims_ready(void)
{
	if (ptree)
		return 1;
	const scr_animtree_t *t = XAnim_PlayerAnimTree();
	n_root = XAnim_PlayerNode("root"), n_torso = XAnim_PlayerNode("torso"), n_legs = XAnim_PlayerNode("legs");
	n_turning = XAnim_PlayerNode("turning");
	if (t && n_root >= 0 && n_torso >= 0 && n_legs >= 0 && n_turning >= 0)
		ptree = t;
	return ptree != NULL;
}

static const xanim_t *clip(int i) { return i > 0 && i < ptree->num_nodes ? ptree->entries[i].anim : NULL; }
static int move_speed(int i) { return clip(i) ? (int)clip(i)->move_speed : 0; } // animations[].moveSpeed
static int looped(int i) // XAnimIsLooped 0x489660: a group by its loopsync
{
	return i > 0 && i < ptree->num_nodes && (ptree->entries[i].child_count ? ptree->entries[i].flags & 1 : clip(i) && clip(i)->looping);
}
// animations[].flags 2: a climbing clip that moves (BG_ParseCommands: movetypes climbup, climbdown)
static int climbing(int i) { return XAnim_PlayerAnimMovetypes(i) & (1 << 16 | 1 << 17) && move_speed(i); }
static int crouch_kind(int i) { return (XAnim_PlayerAnimMovetypes(i) & 0xc4) != 0; } // 0x30003620
static int prone_kind(int i) { return (XAnim_PlayerAnimMovetypes(i) & 0x308) != 0; }  // 0x30003660

static xanim_tree_t *tree_of(int ent)
{
	if (!cl.trees[ent])
		cl.trees[ent] = XAnim_CreateTree(ptree);
	return cl.trees[ent];
}

static void free_view_weapons(void);

void CL_FreeAnimTrees(void)
{
	for (int i = 0; i < MAX_GENTITIES; i++) {
		XAnim_FreeTree(cl.trees[i]);
		cl.trees[i] = NULL;
	}
	memset(cl.lerp, 0, sizeof cl.lerp);
	memset(cl.gun_left, 0, sizeof cl.gun_left);
	memset(cl.body, 0, sizeof cl.body);
	free_view_weapons();
}

// a new legsAnim / torsoAnim value: the clip it names fades in over the blend time, the one it
// replaces out (a looping clip that moves continues the replaced one's time, else starts at a
// phase from the time and client); a death clip shows its end unless the entity has
// EF_CORPSE_POSE (cloned at death: it fades in from that pose and plays). A torso clip lifts the
// torso node over the legs (1 : 0.01) and puts the gun back in the right hand
static void set_lerp(int ent, int client, struct lerp_frame_s *lf, int value, int corpse_pose)
{
	xanim_tree_t *t = cl.trees[ent];
	int legs = lf == &cl.lerp[ent][0], old = lf->anim, idx = value & ~512;
	lf->value = value;
	if (idx >= ptree->num_nodes)
		idx = 0; // (the original: an error)
	lf->anim = idx;
	lf->blend = idx ? XAnim_PlayerAnimBlendTime(idx) : 200; // the script's blendtime (else -1)
	if (!old && legs)
		lf->blend = 0;
	else if (!idx || lf->blend <= 0) { // by the clips' kinds
		int m;
		if (idx && legs && (crouch_kind(old) != crouch_kind(idx) || prone_kind(old) != prone_kind(idx)))
			m = !move_speed(idx) && !(XAnim_PlayerAnimMovetypes(idx) & (1 << 14 | 1 << 15)) ? 250 : 200; // turnright/left
		else if (idx && move_speed(idx))
			m = 120;
		else
			m = old && move_speed(old) ? 250 : 170;
		if (lf->blend < m)
			lf->blend = m;
	}
	float time = 0;
	if (idx && move_speed(idx) && looped(idx))
		time = old && move_speed(old) && looped(old) ? XAnim_GetTime(t, old)
							     : (float)(((cl.server_time / 100 + client * 360) % 1000) * (double)0.001f);
	float b = ms_to_s(lf->blend);
	if (old)
		XAnim_ClearGoalWeight(t, old, b);
	if (!idx) {
		if (!legs) {
			XAnim_SetCompleteGoalWeight(t, n_torso, 0, b, 1, 0, 0);
			XAnim_SetCompleteGoalWeight(t, n_legs, 1, b, 1, 0, 0);
		}
	} else {
		uint16_t note = (uint16_t)XAnim_PlayerAnimNoteType(idx);
		if (!legs)
			cl.gun_left[ent] = 0;
		if (XAnim_PlayerAnimIsDeath(idx)) {
			if (!corpse_pose) {
				XAnim_SetCompleteGoalWeightKnobAll(t, idx, n_root, 1, 0, 1, 0, 0);
				XAnim_SetTime(t, idx, 1);
			} else
				XAnim_SetCompleteGoalWeight(t, idx, 1, b, 1, 0, 0);
		} else {
			XAnim_SetCompleteGoalWeight(t, idx, 1, b, 1, note, 1);
			if (move_speed(idx))
				XAnim_SetTime(t, idx, time);
		}
		if (!legs) {
			XAnim_SetCompleteGoalWeight(t, n_torso, 1, b, 1, note, 0);
			XAnim_SetCompleteGoalWeight(t, n_legs, 0.01f, b, 1, note, 0);
		}
	}
	if (anim_debug()) // cl_animdebug: every change, and an index without a clip
		Com_LogPrintf("anim %d: ent %d %s %d (%s%s) at %d, blend %d\n", cl.server_time, ent, legs ? "legs" : "torso", idx,
			      idx ? XAnim_PlayerAnim(idx) ? XAnim_PlayerAnim(idx) : "group" : "none", idx && !clip(idx) ? ", NO CLIP" : "",
			      value & 512 ? 1 : 0, lf->blend);
}

// a clip faded out (cleared by another): the lerp frame starts over (0x30003e50)
static void check_lerp(int ent, struct lerp_frame_s *lf)
{
	int i = lf->value & ~512;
	if (lf->value && (i >= ptree->num_nodes || XAnim_GetWeight(cl.trees[ent], i) == 0))
		lf->value = lf->anim = 0, lf->blend = 150;
}

// a new value set; a moving clip's rate: the distance since the last snapshot over its move speed
// (a climbing clip: the height), at least 0.1 (a climbing one under 0.01: stopped), at most 2..4
static void run_lerp(int ent, int client, struct lerp_frame_s *lf, int value, const float origin[3], int corpse_pose)
{
	int climb = lf->anim && climbing(lf->anim); // the clip it was
	if (value != lf->value || (!lf->anim && value & ~512))
		set_lerp(ent, client, lf, value, corpse_pose);
	if (!(value & ~512) || !cl.cg_snap)
		return;
	int ms = move_speed(lf->anim), now = cl.cg_snap->server_time;
	if (!ms || !lf->old_time) {
		lf->rate = 1, lf->old_time = now;
		memcpy(lf->old_origin, origin, sizeof lf->old_origin);
	} else if (now != lf->old_time) {
		double d;
		if (climb)
			d = fabs((double)lf->old_origin[2] - origin[2]);
		else {
			float v[3] = {lf->old_origin[0] - origin[0], lf->old_origin[1] - origin[1], lf->old_origin[2] - origin[2]};
			d = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
		}
		d /= (now - lf->old_time) * (double)0.001f;
		float r = (float)(d / ms);
		lf->old_time = now;
		memcpy(lf->old_origin, origin, sizeof lf->old_origin);
		if (r >= 0.1f) {
			if (r > 2) {
				if (climbing(lf->anim))
					r = r > 4 ? 4 : r;
				else if (ms >= 151)
					r = 2;
				else if (ms < 20)
					r = r > 3 ? 3 : r;
				else {
					float cap = (float)(3 - (float)(ms - 20) * (double)0.0076923077f);
					r = r > cap ? cap : r;
				}
			}
		} else
			r = r >= 0.01f || !climb ? 0.1f : 0;
		lf->rate = r;
		if (anim_debug() == 2)
			Com_LogPrintf("MoveSpeed: %s, %i, %4.4f : %1.4f\n", XAnim_PlayerAnim(lf->anim), ms, d, r);
	}
	if (lf->value)
		XAnim_SetAnimRate(cl.trees[ent], lf->value & ~512, lf->rate);
}

// a player new to the snapshot, alive: its tree back to the legs node alone, lerp frames cleared,
// the body facing its angles (CG_ResetPlayerEntity 0x300285c0)
static void reset_player(int ent, int eflags, const float angles[3])
{
	if (eflags & EF_DEAD)
		return;
	xanim_tree_t *t = tree_of(ent);
	XAnim_ClearTreeGoalWeights(t, n_root, 0);
	XAnim_SetCompleteGoalWeight(t, n_torso, 0, 0, 1, 0, 0);
	XAnim_SetCompleteGoalWeight(t, n_legs, 1, 0, 1, 0, 0);
	XAnim_SetCompleteGoalWeight(t, n_turning, 0, 0, 1, 0, 0);
	memset(cl.lerp[ent], 0, sizeof cl.lerp[ent]);
	player_angles_t *a = &cl.body[ent];
	a->legs_yaw = a->torso_yaw = angles[1], a->torso_pitch = angles[0];
	a->legs_yawing = a->torso_yawing = a->torso_pitching = 0;
}

// the times advanced by the frame; a client's notetracks set its gun hand (CG_ProcessClientNoteTracks 0x3001bc50)
static void update_tree(int ent, float dt)
{
	if (!cl.trees[ent])
		return;
	XAnim_UpdateClientTime(cl.trees[ent], dt);
	const xanim_note_t *notes;
	int n = XAnim_ClientNotes(&notes);
	for (int k = 0; ent < MAX_CLIENTS && k < n; k++)
		if (notes[k].type == 1) {
			if (!Q_stricmp(notes[k].name, "anim_gunhand = \"left\""))
				cl.gun_left[ent] = 1;
			else if (!Q_stricmp(notes[k].name, "anim_gunhand = \"right\""))
				cl.gun_left[ent] = 0;
		}
}

// fix (1.2, read in 1.5's 0x300052f0): no torso anim (death while reloading) puts the gun back in
// the right hand; 1.1 waited for the next torso anim, so the gun stayed in the left one
// CG_ResetEntity 0x3002f840 for the players and corpses of a snapshot as it becomes the next
// (CG_SetNextSnap 0x3002fc80; cur: the one shown, NULL for the first): new to it, or teleported. A
// player starts over, its body turned to its angles at the shown snapshot's time (no lerp); a corpse
// takes on its client's clientInfo with its own tree: cloned from the client's at death
// (EF_CORPSE_POSE), else cleared
void CG_ResetEntities(const snapshot_t *next, const snapshot_t *cur)
{
	static int f_type = -1, f_flags, f_client;
	if (f_type < 0)
		f_type = efield("eType"), f_flags = efield("eFlags"), f_client = efield("clientNum");
	for (int i = 0; i < MAX_GENTITIES; i++) {
		const entity_wire_t *e = &next->ents[i];
		int type = e->f[f_type], client = type == ET_PLAYER ? i : e->f[f_client];
		if (!next->ent_present[i] || (type != ET_PLAYER && type != ET_PLAYER_CORPSE) || client < 0 || client >= MAX_CLIENTS)
			continue;
		if (cur && cur->ent_present[i] && !((cur->ents[i].f[f_flags] ^ e->f[f_flags]) & EF_TELEPORT_BIT))
			continue;
		if (!anims_ready()) // (loads the player anims: only with players about)
			return;
		xanim_tree_t *t = tree_of(i);
		if (type == ET_PLAYER) {
			float angles[3];
			evaluate_trajectory(e, "apos", (cur ? cur : next)->server_time, angles);
			reset_player(i, e->f[f_flags], angles);
		} else {
			memcpy(cl.lerp[i], cl.lerp[client], sizeof cl.lerp[i]);
			cl.body[i] = cl.body[client], cl.gun_left[i] = cl.gun_left[client];
			if (e->f[f_flags] & EF_CORPSE_POSE && cl.trees[client])
				XAnim_CloneTree(cl.trees[client], t);
			else
				XAnim_ClearTreeGoalWeights(t, n_root, 0);
		}
	}
}

static void gun_hand_check(int ent)
{
	if (cl.gun_left[ent] && !(cl.lerp[ent][1].value & ~512))
		cl.gun_left[ent] = 0;
}

// a player's models from its client state (body, attachments) and the held weapon (0x30004eb0,
// not on a mounted gun); 0 without a body model
static int player_models(cl_dobj_t *o, const int *c, int c_model, const int *c_attach, const int *c_tag, int w, int flags, int left)
{
	o->num_models = 0;
	if (!*(o->models[0] = CL_ConfigString(CS_MODELS + c[c_model])))
		return 0;
	o->tags[o->num_models++] = "";
	for (int k = 0; k < 6; k++)
		if (c[c_attach[k]] > 0 && *CL_ConfigString(CS_MODELS + c[c_attach[k]])) {
			o->models[o->num_models] = CL_ConfigString(CS_MODELS + c[c_attach[k]]);
			o->tags[o->num_models++] = c[c_tag[k]] > 0 ? CL_ConfigString(CS_TAGS + c[c_tag[k]]) : "";
		}
	if (w > 0 && w <= bg_num_weapons && !(flags & EF_MOUNTED) && bg_weapons[w].world_model[0]) {
		o->models[o->num_models] = bg_weapons[w].world_model;
		o->tags[o->num_models++] = left ? "tag_weapon_left" : "tag_weapon_right"; // 0x30004eb0
	}
	return 1;
}

int CL_PlayerEntities(cl_dobj_t *out, int max)
{
	static int f_type = -1, f_flags, f_client, f_weapon, f_legs, f_torso, f_torso_height, f_torso_pitch,
		   f_waist_pitch, f_lean, f_movedir, c_model, c_attach[6], c_tag[6];
	if (f_type < 0) {
		f_torso_pitch = efield("fTorsoPitch"), f_waist_pitch = efield("fWaistPitch"), f_lean = efield("leanf");
		f_movedir = efield("angles2[1]");
		f_type = efield("eType"), f_flags = efield("eFlags"), f_client = efield("clientNum");
		f_weapon = efield("weapon"), f_legs = efield("legsAnim"), f_torso = efield("torsoAnim");
		f_torso_height = efield("fTorsoHeight"), c_model = cfield("modelindex");
		for (int i = 0; i < 6; i++) {
			char n[32];
			snprintf(n, sizeof n, "attachModelIndex[%d]", i);
			c_attach[i] = cfield(n);
			snprintf(n, sizeof n, "attachTagIndex[%d]", i);
			c_tag[i] = cfield(n);
		}
	}
	int n = 0, followed = cl.snap && cl.predicted.pm_flags & PMF_FOLLOW ? cl.predicted.client_num : -1;
	int frametime = cl.server_time - cl.body_time;
	frametime = frametime < 0 ? 0 : frametime > 200 ? 200 : frametime;
	cl.body_time = cl.server_time;
	int me = cl.client_num;
	// our own body isn't drawn from the snapshot: its anims follow the playerstate
	// (cg.predictedPlayerEntity), for the corpse cloned from it and cg_thirdPerson
	int self = cl.predicted_valid && !(cl.predicted.pm_flags & PMF_FOLLOW) && cl.predicted.pm_type < PM_DEAD;
	XAnim_SetUser(0);
	// the cgame's nextSnap (the shown one once nothing newer came in)
	const snapshot_t *ns = cl.cg_next ? cl.cg_next : cl.cg_snap;
	if (anims_ready()) {
		// every tree's time (0x3001bd00): the next snapshot's entities, then the player the
		// playerstate is (ours or the followed one's: never among the entities) while playing or following
		for (int i = 0; ns && i < MAX_GENTITIES; i++)
			if (ns->ent_present[i])
				update_tree(i, ms_to_s(frametime));
		if (ns && ns->ps.f[PS_PM_FLAGS] & (PMF_FOLLOW | PMF_PLAYING)) {
			playerstate_t nps;
			Snap_ToPlayerState(&ns->ps, &nps);
			if (nps.client_num >= 0 && nps.client_num < MAX_CLIENTS)
				update_tree(nps.client_num, ms_to_s(frametime));
		}
	}
	if (self && ptree) {
		static cl_dobj_t unused;
		const playerstate_t *ps = &cl.predicted;
		int drawn = third_person() && max > 0 && cl.snap && cl.snap->client_present[me];
		cl_dobj_t *o = drawn ? &out[0] : &unused;
		tree_of(me);
		player_pose_t pose = {.eflags = ps->eflags, .legs_anim = ps->legs_anim & 511, .movement_dir = (float)ps->movement_dir,
				      .leanf = ps->leanf, .torso_height = ps->torso_height, .torso_pitch = ps->torso_pitch,
				      .waist_pitch = ps->waist_pitch};
		memcpy(pose.angles, ps->viewangles, sizeof pose.angles);
		CG_PlayerAngles(&cl.body[me], &pose, frametime);
		check_lerp(me, &cl.lerp[me][0]);
		check_lerp(me, &cl.lerp[me][1]);
		run_lerp(me, me, &cl.lerp[me][0], ps->legs_anim, ps->origin, ps->eflags & EF_CORPSE_POSE);
		run_lerp(me, me, &cl.lerp[me][1], ps->torso_anim, ps->origin, ps->eflags & EF_CORPSE_POSE);
		gun_hand_check(me);
		if (drawn && player_models(o, cl.snap->clients[me], c_model, c_attach, c_tag, ps->weapon, ps->eflags, cl.gun_left[me])) {
			o->ent = me, o->tree = cl.trees[me];
			memcpy(o->origin, ps->origin, sizeof o->origin);
			memcpy(o->angles, ps->viewangles, sizeof o->angles);
			o->num_ctrls = CG_PlayerControllers(&cl.body[me], &pose, o->ctrls, &o->angles[1]);
			o->angles[0] = o->angles[2] = 0;
			memcpy(o->lighting_origin, o->origin, sizeof o->origin);
			o->lighting_origin[2] += ps->torso_height + (ps->eflags & EF_PRONE ? 12 : ps->eflags & EF_CROUCHING ? 20 : 32);
			n = 1;
		}
	}
	for (int i = 0; ptree && cl.cg_snap && i < MAX_GENTITIES && n < max; i++) {
		const entity_wire_t *e = &cl.cg_snap->ents[i];
		int type = e->f[f_type], flags = e->f[f_flags];
		int client = type == ET_PLAYER ? i : e->f[f_client];
		if (!cl.cg_snap->ent_present[i] || (type != ET_PLAYER && type != ET_PLAYER_CORPSE) || flags & EF_NODRAW ||
		    (type == ET_PLAYER && (flags & EF_DEAD || (i == cl.client_num && followed < 0) || i == followed)) || client < 0 ||
		    client >= MAX_CLIENTS || !cl.snap->client_present[client])
			continue;
		cl_dobj_t *o = &out[n];
		o->ent = i, o->tree = tree_of(i);
		entity_lerp(e, i, "pos", o->origin);
		entity_lerp(e, i, "apos", o->angles);
		{ // cl_netdebug: a drawn player stepping back against its last frame's step (a jitter)
			static float last[MAX_GENTITIES][3], step[MAX_GENTITIES][3];
			float d[3] = {o->origin[0] - last[i][0], o->origin[1] - last[i][1], o->origin[2] - last[i][2]};
			float dot = d[0] * step[i][0] + d[1] * step[i][1], len = sqrtf(d[0] * d[0] + d[1] * d[1]);
			if (len < 64) { // not a respawn or teleport
				rollbacks += dot < 0 && len > 0.5f;
				memcpy(step[i], d, sizeof d);
			}
			memcpy(last[i], o->origin, sizeof last[i]);
		}
		player_pose_t pose = {.eflags = flags, .legs_anim = e->f[f_legs] & 511, .movement_dir = efloat(e, f_movedir),
				      .leanf = efloat(e, f_lean), .torso_height = efloat(e, f_torso_height),
				      .torso_pitch = efloat(e, f_torso_pitch), .waist_pitch = efloat(e, f_waist_pitch)};
		memcpy(pose.angles, o->angles, sizeof pose.angles);
		player_angles_t before = cl.body[i];
		CG_PlayerAngles(&cl.body[i], &pose, frametime);
		if (anim_debug() && (fabsf(angle_sub(cl.body[i].legs_yaw, before.legs_yaw)) > 20 ||
				     fabsf(angle_sub(cl.body[i].torso_yaw, before.torso_yaw)) > 20))
			Com_LogPrintf("anim %d: ent %d legs yaw %.0f -> %.0f, torso %.0f -> %.0f in %d ms (view %.0f %.0f, movedir %.0f, "
				      "eflags %x, legs %d, apos type %d)\n", cl.server_time, i, before.legs_yaw, cl.body[i].legs_yaw,
				      before.torso_yaw, cl.body[i].torso_yaw, frametime, pose.angles[0], pose.angles[1], pose.movement_dir,
				      flags, e->f[f_legs] & 511, e->f[efield("apos.trType")]);
		// the legs' speed from the snapshot's position (the entity's trBase)
		float snap_origin[3];
		evaluate_trajectory(e, "pos", cl.cg_snap->server_time, snap_origin);
		check_lerp(i, &cl.lerp[i][0]);
		check_lerp(i, &cl.lerp[i][1]);
		run_lerp(i, client, &cl.lerp[i][0], e->f[f_legs], snap_origin, flags & EF_CORPSE_POSE);
		run_lerp(i, client, &cl.lerp[i][1], e->f[f_torso], snap_origin, flags & EF_CORPSE_POSE);
		gun_hand_check(i);
		if (!player_models(o, cl.snap->clients[client], c_model, c_attach, c_tag, e->f[f_weapon], flags, cl.gun_left[i]))
			continue;
		o->num_ctrls = CG_PlayerControllers(&cl.body[i], &pose, o->ctrls, &o->angles[1]);
		o->angles[0] = o->angles[2] = 0; // drawn at the view yaw; the controllers turn the body
		// lit above the feet: fTorsoHeight + 32 standing, 20 crouched, 12 prone
		memcpy(o->lighting_origin, o->origin, sizeof o->origin);
		o->lighting_origin[2] += efloat(e, f_torso_height) + (flags & EF_PRONE ? 12 : flags & EF_CROUCHING ? 20 : 32);
		n++;
	}
	// mounted guns (ET_TURRET, CG_Turret 0x3001b110): the model turned at tag_aim and
	// tag_aim_animated by angles2 pitch/yaw (lerped between the snapshots), tag_flash by angles2[2]
	static int f_index = -1, f_a2[3];
	if (f_index < 0)
		f_index = efield("index"), f_a2[0] = efield("angles2[0]"), f_a2[1] = efield("angles2[1]"), f_a2[2] = efield("angles2[2]");
	for (int i = 0; cl.cg_snap && i < MAX_GENTITIES && n < max; i++) {
		const entity_wire_t *e = &cl.cg_snap->ents[i];
		int index = e->f[f_index];
		if (!cl.cg_snap->ent_present[i] || e->f[f_type] != ET_TURRET || e->f[f_flags] & EF_NODRAW || index <= 0 || index >= 256 ||
		    !*CL_ConfigString(CS_MODELS + index))
			continue;
		cl_dobj_t *o = &out[n];
		memset(o, 0, sizeof *o);
		o->ent = i, o->num_models = 1;
		o->models[0] = CL_ConfigString(CS_MODELS + index), o->tags[0] = "";
		entity_lerp(e, i, "pos", o->origin);
		entity_lerp(e, i, "apos", o->angles);
		memcpy(o->lighting_origin, o->origin, sizeof o->origin);
		float aim[2], flash = efloat(e, f_a2[2]);
		turret_aim(i, aim);
		float pitch = aim[0], yaw = aim[1];
		static const char *const bones[3] = {"tag_aim", "tag_aim_animated", "tag_flash"};
		for (int b = 0; b < 3; b++) {
			dobj_ctrl_t *c = &o->ctrls[o->num_ctrls++];
			SDL_strlcpy(c->bone, bones[b], sizeof c->bone);
			c->angles[0] = b < 2 ? pitch : flash, c->angles[1] = b < 2 ? yaw : 0;
		}
		n++;
	}
	return n;
}

// ---- head icons (CG_PlayerSprites 0x300274d0, CG_PlayerFloatSprite 0x30027310)

// a sprite of `material` over a player: 18 above its head bone (72 above its origin without one)
// plus `rise`; scaled: bigger with distance (at least 0.6)
static void head_sprite(int ent, const float origin[3], const char *material, float rise, int scaled,
			const float view_origin[3], const float axis[3][3])
{
	float at[3];
	if (R_EntityTag(ent, 0, "Bip01 Head", at, NULL))
		at[2] += 18 + rise;
	else
		memcpy(at, origin, sizeof at), at[2] += 72 + rise;
	float r = 6.66f;
	if (scaled) {
		float d[3] = {at[0] - view_origin[0], at[1] - view_origin[1], at[2] - view_origin[2]};
		float s = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]) * (1.0f / 256) + 0.2f;
		s = s < 0.6f ? 0.6f : s;
		at[2] += 8 * s - 8, r *= s;
	}
	poly_vert_t v[4];
	static const float st[4][2] = {{0, 1}, {0, 0}, {1, 0}, {1, 1}}, sign[4][2] = {{1, -1}, {1, 1}, {-1, 1}, {-1, -1}};
	for (int c = 0; c < 4; c++) { // RT_SPRITE: facing the view, left/up across
		for (int k = 0; k < 3; k++)
			v[c].xyz[k] = at[k] + axis[1][k] * r * sign[c][0] + axis[2][k] * r * sign[c][1];
		v[c].st[0] = st[c][0], v[c].st[1] = st[c][1], v[c].lm[0] = v[c].lm[1] = 0;
		memset(v[c].rgba, 255, 4);
	}
	R_AddPolyUsage(material, 3, 4, v, -1, 0); // MAT_2D: registered as a picture (alpha blended)
}

void CL_HeadIcons(const float view_origin[3], const float view_angles[3])
{
	static int f_type = -1, f_flags, f_icon, f_icon_team;
	if (f_type < 0)
		f_type = efield("eType"), f_flags = efield("eFlags"), f_icon = efield("iHeadIcon"), f_icon_team = efield("iHeadIconTeam");
	if (!cl.cg_snap)
		return;
	float axis[3][3];
	R_AnglesToAxis(view_angles, axis);
	int viewer = cl.predicted_valid ? cl.predicted.client_num : cl.client_num; // the followed player when following
	int my_team = cl.snap->client_present[viewer] ? cl.snap->clients[viewer][0] : 0;
	for (int i = 0; i < MAX_CLIENTS; i++) {
		const entity_wire_t *e = &cl.cg_snap->ents[i];
		int flags = e->f[f_flags];
		// the players drawn: alive, not the one we look through
		if (!cl.cg_snap->ent_present[i] || e->f[f_type] != ET_PLAYER || flags & (EF_DEAD | EF_NODRAW) || i == viewer ||
		    !cl.snap->client_present[i])
			continue;
		float origin[3];
		entity_lerp(e, i, "pos", origin);
		int team = cl.snap->clients[i][0], icon = e->f[f_icon], icon_team = e->f[f_icon_team];
		float rise = 0;
		if (icon && (!icon_team || my_team == 3 || icon_team == my_team)) {
			const char *m = CL_ConfigString(CS_HEADICONS + icon);
			if (*m)
				head_sprite(i, origin, m, 0, 0, view_origin, axis);
			rise = 16;
		}
		if (i == cl.client_num) // ourselves in someone else's view: the killcam
			head_sprite(i, origin, "headiconYouInKillCam", rise, 1, view_origin, axis);
		else if (flags & 0x1000)
			head_sprite(i, origin, "headiconDisconnected", rise, 0, view_origin, axis);
		else if ((team == my_team || my_team == 3) && CG_VoiceIcon(i)) // a voice chat's icon (cg_voice.c)
			head_sprite(i, origin, CG_VoiceIcon(i), rise, 0, view_origin, axis);
		else if ((team == my_team || my_team == 3) && flags & 0x40000)
			head_sprite(i, origin, "headiconTalkBalloon", rise - 5, 0, view_origin, axis);
	}
}

// ---- the first-person weapon (CG_AddViewWeapon 0x300371f0, CG_WeaponRunXModelAnims 0x30034420).
// Each weapon has its own view model tree, kept across weapon changes (CG_RegisterWeapon
// 0x30034cf0: "VIEWMODEL", the root over the weapon file's 20 clips, idleAnim for a missing one)

static struct {
	scr_animtree_t *anims;
	xanim_tree_t *tree;
	int last;      // the weapAnim acted on; -1 none, or idle waiting for the clips to end
	float rate[21]; // per node: the stretched clips' to the weapon's times, 0 with no time
} view_weapons[BG_MAX_WEAPONS];

static void free_view_weapons(void)
{
	for (int w = 0; w < BG_MAX_WEAPONS; w++) {
		XAnim_FreeTree(view_weapons[w].tree);
		free(view_weapons[w].anims);
	}
	memset(view_weapons, 0, sizeof view_weapons);
}

static const char *node_anim(const weapon_info_t *w, int node)
{
	return w->view_anims[node][0] ? w->view_anims[node] : w->view_anims[1];
}

// the weapon's time a node's clip is stretched to (the reloadEnd clip to reloadTime, not
// reloadEndTime: docs/quirks.md); 0 none
static int node_time(const weapon_info_t *w, int node)
{
	switch (node) {
	case 4: return w->hold_fire_time;
	case 7: return w->melee_time;
	case 8: case 11: return w->reload_time;
	case 9: return w->reload_empty_time;
	case 10: return w->reload_start_time;
	case 12: return w->raise_time;
	case 13: return w->drop_time;
	case 14: return w->alt_raise_time;
	case 15: return w->alt_drop_time;
	}
	return -1;
}

static int view_weapon(int w)
{
	typeof(view_weapons[0]) *v = &view_weapons[w];
	if (v->tree)
		return w;
	const weapon_info_t *wi = &bg_weapons[w];
	v->anims = calloc(1, sizeof *v->anims + 21 * sizeof v->anims->entries[0]);
	v->anims->name = "VIEWMODEL", v->anims->num_nodes = 21;
	v->anims->entries[0].child_count = 20, v->anims->entries[0].first_child = 1;
	for (int i = 0; i < 21; i++) {
		const xanim_t *a = i ? XAnim_Find(node_anim(wi, i)) : NULL;
		v->anims->entries[i].anim = a;
		int ms = node_time(wi, i);
		v->rate[i] = 1;
		if (ms >= 0) { // XAnimGetLengthMsec over the time
			int len = a && a->framerate > 0 ? (int)((double)(a->keys - 1) / a->framerate * 1000) : 0;
			v->rate[i] = ms > 0 ? (float)len / (float)ms : 0;
		}
	}
	v->tree = XAnim_CreateTree(v->anims);
	XAnim_ClearTreeGoalWeights(v->tree, 0, 0);
	XAnim_SetGoalWeight(v->tree, 0, 1, 0, v->rate[0], 1, 0);
	v->last = -1;
	return w;
}

// node alone at 1 (restarted), every other clip but the sight layer's at 0 (0x300341b0)
static void play_node(int w, int node)
{
	for (int i = 1; i <= 18; i++)
		XAnim_SetGoalWeight(view_weapons[w].tree, i, i == node, 0, view_weapons[w].rate[i], i == node, i == node);
}

// playerstate weapAnim -> view model node (weapon file clip 1 idleAnim .. 20 adsDownAnim)
static const uint8_t weap_anim_node[18] = {1, 1, 3, 5, 6, 16, 17, 18, 7, 13, 12, 8, 9, 10, 11, 15, 14, 4};

// cg.renderingThirdPerson (0x30033980): dead, or cg_thirdPerson (our body from the playerstate;
// dead, the corpse the server sends)
int third_person(void)
{
	return cl.predicted.pm_type > 5 || Cvar_Get("cg_thirdPerson", "0", CVAR_CHEAT)->integer;
}

// the gun's aim offsets this frame while aiming down a sight (CG_AddViewWeapon 0x300371f0)
static float gun_aim_angles[3];
static int gun_aiming;

int CL_GunAim(float angles[3])
{
	if (gun_aiming)
		memcpy(angles, gun_aim_angles, sizeof gun_aim_angles);
	return gun_aiming;
}

int CL_ViewWeapon(cl_dobj_t *o, const float view_origin[3], const float view_angles[3])
{
	static int last_time, respawns;
	static view_motion_t motion;
	gun_aiming = 0;
	if (!cl.predicted_valid || cl.predicted.eflags & EF_MOUNTED || // following: the followed player's gun
	    cl.predicted.pm_type == 4 || cl.predicted.pm_type == 5 || third_person()) // spectator, intermission
		return 0;
	const playerstate_t *ps = &cl.predicted;
	int w = ps->weapon;
	if (w <= 0 || w > bg_num_weapons || !bg_weapons[w].gun_model[0])
		return 0;
	const weapon_info_t *wi = &bg_weapons[w];
	XAnim_SetUser(0);
	view_weapon(w);
	xanim_tree_t *t = view_weapons[w].tree;
	int frametime = cl.server_time - last_time;
	frametime = frametime < 0 ? 0 : frametime > 200 ? 200 : frametime;
	last_time = cl.server_time;
	// the sight layer (0x30034240): adsUp or adsDown fades in over half a second (while aiming, not
	// early in a reload), each at the sight fraction (adsDown at 1 - it), played by the times alone
	if (wi->aim_down_sight) {
		int up = ps->pm_flags & 0x20 && !(ps->weapon_state == 5 && ps->weapon_time - wi->ads_reload_trans_time > 0);
		XAnim_SetGoalWeight(t, 19, up, 0.5f, 0, up, 0);
		XAnim_SetGoalWeight(t, 20, !up, 0.5f, 0, !up, 0);
		XAnim_SetTime(t, 19, ps->weapon_pos_frac);
		XAnim_SetTime(t, 20, (float)(1.0f - (double)ps->weapon_pos_frac));
	}
	if (respawns != cl.respawns) { // fix (1.2): the last life's clip stops; a weapAnim carried over stays seen, a new one plays
		respawns = cl.respawns;
		play_node(w, ps->ammoclip[wi->clip_index] ? 1 : 2);
	}
	if (ps->weap_anim != view_weapons[w].last) { // a new weapAnim (or the toggle) restarts its clip
		int wa = ps->weap_anim & ~512, idle = 1;
		for (int i = 1; i <= 18 && !wa; i++)
			idle &= XAnim_HasFinished(t, i);
		if (!wa && !idle) // idle once every clip has ended
			view_weapons[w].last = -1;
		else {
			play_node(w, !wa ? ps->ammoclip[wi->clip_index] ? 1 : 2 : wa < 18 ? weap_anim_node[wa] : 1);
			view_weapons[w].last = ps->weap_anim;
		}
	}
	XAnim_UpdateClientTime(t, ms_to_s(frametime)); // (CG_AddPlayerWeapon 0x30036cf0)
	// the view model's notetracks named noteTrackSoundA..D play the weapon's alias of that letter at
	// the player (0x30034330). Quirk: the sound found isn't reset between notetracks, so every later
	// one of the frame plays it again (docs/quirks.md)
	{
		const xanim_note_t *notes;
		int n = XAnim_ClientNotes(&notes);
		const char *snd = NULL;
		for (int k = 0; k < n; k++) {
			static const char *const names[4] = {"noteTrackSoundA", "noteTrackSoundB", "noteTrackSoundC", "noteTrackSoundD"};
			for (int i = 0; i < 4; i++)
				if (!Q_stricmp(notes[k].name, names[i]))
					snd = wi->note_sounds[i];
			if (snd && *snd)
				S_PlayAlias(S_PickAlias(snd, SND_GAME), ps->client_num, ps->origin, 0);
		}
	}
	const char *hands = ps->viewmodel_index > 0 ? CL_ConfigString(CS_MODELS + ps->viewmodel_index) : "";
	o->ent = ps->client_num, o->num_models = 2;
	o->models[0] = *hands ? hands : wi->hand_model;
	o->models[1] = wi->gun_model;
	o->tags[0] = "", o->tags[1] = "tag_weapon";
	o->tree = t;
	// placed by its motion (sway, move, lean) along the view's axes, plus cg_gunX/Y/Z, then dipped by
	// the landing; the weapon files' *Rot*/posRotRate only turn the gun's aim (the crosshair and
	// sight overlay while aiming), never the model (quirks.md)
	float ofs[3], ang[2], axis[3][3];
	CG_ViewWeaponMotion(&motion, ps, wi, cl.server_time, frametime, ofs, ang);
	CG_UpdateAdsLatch(ps);
	CG_GunAim(&gun_aim, ps, wi, cl.server_time, cl.server_time - (cl.snap ? cl.snap->ps.f[PS_DELTA_TIME] : 0),
		  frametime * 0.001f, CG_XYSpeed(ps, cl.server_time), motion.sway_angles, gun_aim_angles);
	gun_aiming = wi->aim_down_sight && ps->weapon_pos_frac != 0;
	BG_AngleVectors(view_angles, axis[0], axis[1], axis[2]); // forward right up
	static cvar_t *gun[3]; // cg_gunX/Y/Z: forward, left, up
	if (!gun[0])
		gun[0] = Cvar_Get("cg_gunX", "0", CVAR_CHEAT), gun[1] = Cvar_Get("cg_gunY", "0", CVAR_CHEAT),
		gun[2] = Cvar_Get("cg_gunZ", "0", CVAR_CHEAT);
	for (int k = 0; k < 3; k++) {
		float g[3] = {gun[0]->value, gun[1]->value, gun[2]->value};
		o->origin[k] = view_origin[k] + axis[0][k] * (ofs[0] + g[0]) + axis[1][k] * (ofs[1] - g[1]) + axis[2][k] * (ofs[2] + g[2]);
	}
	o->origin[2] += CG_LandGunDip(cl.server_time);
	o->angles[0] = view_angles[0] + ang[0];
	o->angles[1] = view_angles[1] + ang[1];
	o->angles[2] = view_angles[2];
	memcpy(o->lighting_origin, view_origin, sizeof o->lighting_origin);
	o->num_ctrls = 0;
	// cg_drawGun: 0 none, 1 none while looking through a sight overlay, 2 always
	static cvar_t *draw_gun;
	if (!draw_gun)
		draw_gun = Cvar_Get("cg_drawGun", "1", CVAR_ARCHIVE);
	return draw_gun->integer == 2 || (draw_gun->integer && !CG_InScope(ps));
}
