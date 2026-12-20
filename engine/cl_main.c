// libcod1 engine: client connection to a CoD 1.1 server (protocol 1).
//   getchallenge -> challengeResponse -> connect "<userinfo>" (adaptive Huffman) -> connectResponse
//   -> netchan: server messages = [u32 reliableAck][scrambled static-Huffman block]
//               client messages = [u8 serverId][u32 messageAck][u32 reliableAck][scrambled block]
// Enters the world with one usercmd per packet (cl_input.c), reads snapshots, answers the
// team/weapon menus from cl_team/cl_weapon. cl_movelog <file>: logs sent cmds and received
// playerstates (tests/pmove_replay.c checks our pmove against the server with it).
#include <SDL3/SDL.h>
#include "cl_local.h"

client_t cl;

static SDL_IOStream *movelog; // flushed by line

void CL_Disconnect_f(void);
static void disconnect(int to_menu);

int CL_Active(void) { return cl.state != CA_DISCONNECTED || cl.quit_after_disconnect > 0; }
int CL_InGame(void) { return cl.snap && cl.configstrings[0]; }
int CL_TimeDemo(void) { return cl.timedemo; }

int CL_ConnectState(const char **server, int *packets, const char **message)
{
	*server = cl.server_name, *packets = cl.connect_packets, *message = cl.server_message;
	if (cl.state == CA_DISCONNECTED || CL_InGame())
		return 0;
	return cl.state == CA_CHALLENGING ? 1 : cl.state == CA_CONNECTING ? 2 : cl.state == CA_CONNECTED ? 3 : 4;
}

// cl_netdebug's input latency: an event to the command that carries it, that command to its packet
static uint64_t input_pending, cmd_built[CMD_BACKUP];
static struct lat {
	double sum, max;
	int n;
} lat_cmd, lat_send;

static void lat_add(struct lat *l, uint64_t from)
{
	double ms = (double)(Sys_Micros() - from) / 1000;
	l->sum += ms, l->n++, l->max = ms > l->max ? ms : l->max;
}

void CL_InputEvent(uint64_t us)
{
	if (!input_pending || us < input_pending)
		input_pending = us; // the oldest waiting
}

// movement axes travel as 2-bit buckets: > 10 -> bit 0, < -10 -> bit 1
static int bucket(int v) { return v > 10 ? 1 : v < -10 ? 2 : 0; }

// usercmd delta, always the full-field branch with every change bit set: the server's base
// cmd is rebuilt from its playerstate, so sending everything is the safe way
static void write_usercmd(msg_t *m, int key, const usercmd_t *c)
{
	MSG_WriteBits(m, 0, 1); // serverTime: absolute
	MSG_WriteLong(m, c->server_time);
	MSG_WriteBits(m, (key & 1) ^ 1, 1); // changed
	MSG_WriteBits(m, (key & 1) ^ 1, 1); // full branch
	MSG_WriteBits(m, (c->buttons & 1) ^ (key & 1), 1);
	for (int i = 0; i < 2; i++) {
		MSG_WriteBits(m, 1, 1);
		MSG_WriteShort(m, (c->angles[i] ^ key) & 0xffff);
	}
	MSG_WriteBits(m, 1, 1);
	MSG_WriteBits(m, (bucket(c->forward) | bucket(c->right) << 2) ^ (key & 0xf), 4);
	key ^= c->server_time;
	MSG_WriteBits(m, 1, 1);
	MSG_WriteShort(m, (c->angles[2] ^ key) & 0xffff);
	MSG_WriteBits(m, 1, 1);
	MSG_WriteBits(m, ((c->buttons >> 1) & 0x3f) ^ (key & 0x3f), 6);
	MSG_WriteBits(m, 1, 1);
	MSG_WriteByte(m, (c->wbuttons ^ key) & 0xff);
	MSG_WriteBits(m, 1, 1);
	MSG_WriteBits(m, bucket(c->up) ^ (key & 3), 2);
	MSG_WriteBits(m, 1, 1);
	MSG_WriteBits(m, (c->weapon ^ key) & 0x3f, 6);
}

// ---- reliable commands

void CL_AddReliableCommand(const char *cmd)
{
	cl.reliable_sequence++;
	SDL_strlcpy(cl.reliable_commands[cl.reliable_sequence & (MAX_RELIABLE_COMMANDS - 1)], cmd, MAX_STRING_CHARS);
}

static int cmd_dirs[4]; // commands moving forward, back, left, right (cl_netdebug)
int rollbacks; // frames a drawn player stepped back (cl_netdebug, counted in cg_ents.c)

// cl_netdebug 1: every 5 s the frames (count, longest), where the clock was against the newest
// snapshot (ms; negative: behind it, between the two the entities are interpolated from), the
// snapshots (count, longest gap) and prediction misses so far
static void net_debug(int msec)
{
	static int frames, worst, ahead_min = 1 << 30, ahead_max = -(1 << 30), last_report, snaps, last_snap, gap, snap_time;
	if (!Cvar_VariableIntegerValue("cl_netdebug") || !cl.snap)
		return;
	frames++;
	worst = msec > worst ? msec : worst;
	int ahead = cl.server_time - cl.snap->server_time;
	ahead_min = ahead < ahead_min ? ahead : ahead_min;
	ahead_max = ahead > ahead_max ? ahead : ahead_max;
	if (cl.snap->server_time != snap_time) {
		snap_time = cl.snap->server_time, snaps++;
		if (last_snap && cl.realtime - last_snap > gap)
			gap = cl.realtime - last_snap;
		last_snap = cl.realtime;
	}
	if (cl.realtime - last_report < 5000)
		return;
	Com_LogPrintf("netdebug: %d frames (longest %d ms), clock vs newest snapshot %d..%d ms, %d snapshots (longest gap %d ms), "
		   "%d prediction misses, %d player steps back\n", frames, worst, ahead_min, ahead_max, snaps, gap, cl.pred_misses, rollbacks);
	if (lat_cmd.n)
		Com_LogPrintf("netdebug: input to command %.1f ms (max %.1f, %d), command to packet %.1f ms (max %.1f, %d)\n",
			      lat_cmd.sum / lat_cmd.n, lat_cmd.max, lat_cmd.n, lat_send.n ? lat_send.sum / lat_send.n : 0, lat_send.max, lat_send.n);
	lat_cmd = lat_send = (struct lat){0};
	rollbacks = 0;
	const playerstate_t *ps = cl.predicted_valid ? &cl.predicted : NULL;
	Com_LogPrintf("netdebug: commands moving forward %d, back %d, left %d, right %d; at %.0f %.0f %.0f, speed %.0f, "
		   "pm_type %d, pm_flags %#x\n", cmd_dirs[0], cmd_dirs[1], cmd_dirs[2], cmd_dirs[3], ps ? ps->origin[0] : 0,
		   ps ? ps->origin[1] : 0, ps ? ps->origin[2] : 0,
		   ps ? sqrtf(ps->velocity[0] * ps->velocity[0] + ps->velocity[1] * ps->velocity[1]) : 0, ps ? ps->pm_type : -1,
		   ps ? ps->pm_flags : 0);
	memset(cmd_dirs, 0, sizeof cmd_dirs);
	frames = worst = snaps = gap = 0, ahead_min = 1 << 30, ahead_max = -(1 << 30), last_report = cl.realtime;
}

// ---- server time, usercmds, prediction

// Q3's CL_AdjustTimeDelta: follow the snapshots' clock without jumps
static void adjust_time_delta(int snap_time)
{
	int delta = snap_time - cl.realtime;
	if (demo.playing && cl.time_set)
		return; // a demo's clock never drifts
	if (!cl.time_set || abs(delta - cl.time_delta) > 500)
		cl.time_delta = delta; // first snapshot, or way off: reset
	else if (abs(delta - cl.time_delta) > 100)
		cl.time_delta = (cl.time_delta + delta) / 2;
	else if (cl.extrapolated) // a frame was at or past the newest snapshot: slow down
		cl.time_delta -= 2;
	else
		cl.time_delta += 1;
	cl.extrapolated = 0;
	cl.time_set = 1;
}

// cgame's weapon selection (cg_weaponSelect), the part the server sees
int CL_CurrentWeapon(void)
{
	return cl.weapon_select;
}

static void CL_WeaponSlot_f(void)
{
	if (!cl.snap)
		return;
	playerstate_t ps;
	Snap_ToPlayerState(&cl.snap->ps, &ps);
	for (int s = WEAPSLOT_PRIMARY; s < WEAPSLOT_COUNT; s++)
		if (!Q_stricmp(Cmd_Argv(1), bg_weapon_slot_names[s]) && ps.weaponslots[s])
			cl.weapon_select = ps.weaponslots[s];
}

// ---- weapon cycling (CG_CycleWeap, CG_OutOfAmmoChange 0x300381b0): from the slots in order, else
// the owned weapons outside them; with ammo checked when a weapon ran dry

static int weapon_select_time;

static const playerstate_t *select_ps(playerstate_t *tmp)
{
	if (cl.predicted_valid)
		return &cl.predicted;
	Snap_ToPlayerState(&cl.snap->ps, tmp);
	return tmp;
}

static void change_weapon(int w)
{
	weapon_select_time = cl.server_time;
	int cur = CL_CurrentWeapon();
	if (w == cur)
		return;
	cl.weapon_select = w;
	// CG_FinishWeaponChange 0x30037f20: the sight toggle (cl_run 0) drops unless it is the alt weapon
	if (!cur || w <= 0 || w > bg_num_weapons || cur != bg_weapons[w].alt_weapon_index)
		Cvar_Set("cl_run", "1");
}

static int has_ammo(const playerstate_t *ps, int w)
{
	return ps->ammoclip[bg_weapons[w].clip_index & 63] + ps->ammo[bg_weapons[w].ammo_index & 63] != 0;
}

static int owned(const playerstate_t *ps, int w) { return w > 0 && w < BG_MAX_WEAPONS && ps->weapons[w >> 5] >> (w & 31) & 1; }

// CG_SelectFirstWeaponInSlot
static int first_in_slot(const playerstate_t *ps, int next, int check_ammo)
{
	int step = next ? 1 : -1, slot = next ? 1 : 5;
	for (; slot && slot != WEAPSLOT_COUNT; slot += step) {
		int w = (signed char)ps->weaponslots[slot];
		if (w > 0 && (!check_ammo || has_ammo(ps, w)))
			break;
	}
	if (!slot || slot == WEAPSLOT_COUNT)
		return 0;
	change_weapon((signed char)ps->weaponslots[slot]);
	return 1;
}

// a stackable weapon kept out of the slot bar by what holds its slot (CG_SelectFirstWeaponNotInSlot's test)
static int stack_skipped(const playerstate_t *ps, const weapon_info_t *wi)
{
	if (!wi->slot_stackable)
		return 0;
	if (wi->weapon_slot == WEAPSLOT_PRIMARY || wi->weapon_slot == WEAPSLOT_PRIMARYB)
		return 1;
	if (wi->weapon_slot >= WEAPSLOT_PISTOL && wi->weapon_slot <= WEAPSLOT_SMOKEGRENADE) {
		int o = (signed char)ps->weaponslots[wi->weapon_slot];
		return o <= 0 || bg_weapons[o].slot_stackable;
	}
	return 0;
}

// CG_SelectFirstWeaponNotInSlot
static int first_not_in_slot(const playerstate_t *ps, int next, int check_ammo)
{
	int step = next ? 1 : -1, w = next ? 1 : bg_num_weapons;
	do {
		if (owned(ps, w) && !BG_WeaponInSlot(ps, w, 1) && !stack_skipped(ps, &bg_weapons[w]) &&
		    (!check_ammo || has_ammo(ps, w))) {
			change_weapon(w);
			return 1;
		}
		w += step;
	} while (w && w != bg_num_weapons);
	return 0;
}

static void cycle_weapon(int next, int check_ammo)
{
	if (!cl.snap || !(cl.snap->ps.f[PS_PM_FLAGS] & PMF_PLAYING))
		return;
	playerstate_t tmp;
	const playerstate_t *ps = select_ps(&tmp);
	int step = next ? 1 : -1, end_slot = next ? 1 : 5, end_weapon = next ? 1 : bg_num_weapons;
	int w = CL_CurrentWeapon(), slot = BG_WeaponInSlot(ps, w, 1);
	if (!slot) // a stackable weapon outside the bar cycles from the slot it stands for (0x300385d5)
		slot = BG_GetStackSlotForWeapon(ps, w, 0);
	if (slot) {
		for (slot = (slot + step + 4) % 5 + 1; slot != end_slot; slot = (slot + step + 4) % 5 + 1) {
			int sw = (signed char)ps->weaponslots[slot];
			if (sw > 0 && (!check_ammo || has_ammo(ps, sw))) {
				change_weapon(sw);
				return;
			}
		}
		if (!first_not_in_slot(ps, next, check_ammo))
			first_in_slot(ps, next, check_ammo);
		return;
	}
	for (;;) {
		w = (bg_num_weapons + step - 1 + w) % bg_num_weapons + 1;
		if (w == end_weapon)
			break;
		if (!owned(ps, w) || BG_WeaponInSlot(ps, w, 1) || stack_skipped(ps, &bg_weapons[w]))
			continue;
		int alt = bg_weapons[w].alt_weapon_index, cur = CL_CurrentWeapon(); // only an alternate of the one held
		for (int guard = 0; alt && alt != cur && alt != w && guard < BG_MAX_WEAPONS; guard++)
			alt = bg_weapons[alt].alt_weapon_index;
		if (alt && alt == cur)
			continue;
		if (!check_ammo || has_ammo(ps, w)) {
			change_weapon(w);
			return;
		}
	}
	first_in_slot(ps, next, check_ammo);
}

// weapnext / weapprev (CG_NextWeapon_f 0x30038040): the scoreboard's scroll while it is up
static void weapon_cycle_f(int next)
{
	if (cl.show_scores) {
		CG_ScoreboardKey(next ? K_MWHEELUP : K_MWHEELDOWN);
		return;
	}
	if (!cl.snap || (cl.predicted_valid && cl.predicted.pm_flags & 0x4000) || !(cl.snap->ps.f[PS_PM_FLAGS] & PMF_PLAYING) ||
	    cl.server_time - weapon_select_time < Cvar_Get("cg_weaponCycleDelay", "0", CVAR_ARCHIVE)->integer)
		return;
	weapon_select_time = cl.server_time;
	cycle_weapon(next, 0);
}
static void CL_WeapNext_f(void) { weapon_cycle_f(1); }
static void CL_WeapPrev_f(void) { weapon_cycle_f(0); }

// CG_OutOfAmmoChange: another of a stackable slot's kind with ammo, else the first slot with ammo,
// else the cycle with ammo checked
void out_of_ammo(int weapon)
{
	if (!cl.snap)
		return;
	playerstate_t tmp;
	const playerstate_t *ps = select_ps(&tmp);
	const weapon_info_t *wi = &bg_weapons[weapon > 0 && weapon < BG_MAX_WEAPONS ? weapon : 0];
	if (wi->slot_stackable)
		for (int i = 1; i <= bg_num_weapons; i++)
			if (owned(ps, i) && bg_weapons[i].slot_stackable && bg_weapons[i].weapon_slot == wi->weapon_slot && has_ammo(ps, i)) {
				change_weapon(i);
				return;
			}
	if (BG_WeaponInSlot(ps, weapon, 1))
		for (int s = 1; s <= 5; s++) {
			int w = (signed char)ps->weaponslots[s];
			if (w > 0 && has_ammo(ps, w)) {
				change_weapon(w);
				return;
			}
		}
	cycle_weapon(1, 1);
}

static void CL_WeapAlt_f(void)
{
	int w = CL_CurrentWeapon();
	if (w > 0 && w < BG_MAX_WEAPONS && bg_weapons[w].alt_weapon_index)
		cl.weapon_select = bg_weapons[w].alt_weapon_index;
}

static void create_cmd(void)
{
	const usercmd_t *last = &cl.cmds[cl.cmd_number & (CMD_BACKUP - 1)];
	if (cl.cmd_number && cl.server_time <= last->server_time)
		return; // the server needs strictly increasing times
	// built aside, into the ring when complete: the bot predicts while it builds one
	usercmd_t cmd, *c = &cmd;
	playerstate_t ps;
	if (cl.snap)
		Snap_ToPlayerState(&cl.snap->ps, &ps);
	CL_SetAngleDelta(view_kick_frame());
	CL_CreateCmd(c, cl.server_time, cl.snap ? &ps : NULL);
	if (cl.snap) // the selection always (pmove ignores a weapon we don't have, raises it again after a ladder)
		c->weapon = (uint8_t)cl.weapon_select;
	cl.cmds[++cl.cmd_number & (CMD_BACKUP - 1)] = cmd;
	cmd_built[cl.cmd_number & (CMD_BACKUP - 1)] = 0;
	if (input_pending) {
		lat_add(&lat_cmd, input_pending);
		cmd_built[cl.cmd_number & (CMD_BACKUP - 1)] = Sys_Micros(), input_pending = 0;
	}
	cmd_dirs[0] += cmd.forward > 0, cmd_dirs[1] += cmd.forward < 0, cmd_dirs[2] += cmd.right < 0, cmd_dirs[3] += cmd.right > 0;
	if (movelog && SDL_IOprintf(movelog, "cmd %d %d %d %d %d %d %d %d %d %d\n", c->server_time, c->buttons, c->wbuttons, c->weapon,
				    c->angles[0], c->angles[1], c->angles[2], c->forward, c->right, c->up))
		FS_FlushIO(movelog);
}

// ---- solid entities of the newest snapshot, for prediction (cgame's CG_BuildSolidList)

typedef struct {
	int num, model, contents, capsule; // model: inline model, or -1: a box (mins/maxs)
	float origin[3], angles[3], mins[3], maxs[3];
} solid_t;
static solid_t solids[MAX_GENTITIES];
static int num_solids;

int efield(const char *name)
{
	for (int i = 0; i < (int)(sizeof entity_fields / sizeof *entity_fields); i++)
		if (!strcmp(entity_fields[i].name, name))
			return i;
	Com_Error("no entity field %s", name);
}

float efloat(const entity_wire_t *e, int i)
{
	float v;
	memcpy(&v, &e->f[i], 4);
	return v;
}

// BG_EvaluateTrajectory; tr: "pos" or "apos"
// a trajectory's ("pos" or "apos") field numbers, found once
typedef struct {
	int base[3], delta[3], type, time, duration;
} traj_fields_t;

static const traj_fields_t *traj_fields(const char *tr)
{
	static traj_fields_t f[2];
	static int done[2];
	int i = tr[0] == 'a';
	if (!done[i]) {
		char n[32];
		for (int k = 0; k < 3; k++) {
			snprintf(n, sizeof n, "%s.trBase[%d]", tr, k), f[i].base[k] = efield(n);
			snprintf(n, sizeof n, "%s.trDelta[%d]", tr, k), f[i].delta[k] = efield(n);
		}
		snprintf(n, sizeof n, "%s.trType", tr), f[i].type = efield(n);
		snprintf(n, sizeof n, "%s.trTime", tr), f[i].time = efield(n);
		snprintf(n, sizeof n, "%s.trDuration", tr), f[i].duration = efield(n);
		done[i] = 1;
	}
	return &f[i];
}

// an entity's trajectory ("pos" or "apos") at a time: the shared BG_EvaluateTrajectory (the cgame's
// is the game DLL's code)
void evaluate_trajectory(const entity_wire_t *e, const char *tr, int at, float out[3])
{
	const traj_fields_t *tf = traj_fields(tr);
	trajectory_t t = {.type = e->f[tf->type], .time = e->f[tf->time], .duration = e->f[tf->duration]};
	for (int k = 0; k < 3; k++)
		t.base[k] = efloat(e, tf->base[k]), t.delta[k] = efloat(e, tf->delta[k]);
	BG_EvaluateTrajectory(&t, at, out);
}

// the received snapshots around the client's time (cgame's snap and nextSnap): *from at or before
// it, *to the next after it (NULL when the time is at or past the newest); the oldest kept when
// the time is older than all
void snapshots_around(int time, const snapshot_t **from, const snapshot_t **to)
{
	*from = cl.snap, *to = NULL;
	for (int n = cl.snap->message_num - 1; n > cl.snap->message_num - PACKET_BACKUP && (*from)->server_time > time; n--) {
		const snapshot_t *s = &cl.snapshots[n & (PACKET_BACKUP - 1)];
		if (!s->valid || s->message_num != n || s->server_time >= (*from)->server_time)
			continue;
		*to = *from, *from = s;
	}
}

// where entity i is drawn at the client's time (CG_CalcEntityLerpPositions): one with an
// interpolated trajectory (corpses; players' linear-stop) goes between the two snapshots around the time
// (angles the short way round); others by their trajectory
void entity_lerp(const entity_wire_t *e, int i, const char *tr, float out[3])
{
	static int f_pos_type = -1, f_apos_type, f_flags;
	if (f_pos_type < 0)
		f_pos_type = efield("pos.trType"), f_apos_type = efield("apos.trType"), f_flags = efield("eFlags");
	const snapshot_t *p, *n;
	snapshots_around(cl.server_time, &p, &n);
	if (!n) // at or past the newest: there
		n = p, p = cl.prev_snap;
	int apos = tr[0] == 'a', f_type = apos ? f_apos_type : f_pos_type;
	// interpolated: TR_INTERPOLATE, and clients' TR_LINEAR_STOP (0x3001d210)
#define LERPED(es) ((es)->f[f_type] == 1 || ((es)->f[f_type] == 3 && i < MAX_CLIENTS))
	if (!p || !p->ent_present[i] || !n->ent_present[i] || !LERPED(e) || !LERPED(&p->ents[i]) || !LERPED(&n->ents[i]) ||
	    n->server_time <= p->server_time) {
		evaluate_trajectory(e, tr, cl.server_time, out);
		return;
	}
	if ((p->ents[i].f[f_flags] ^ n->ents[i].f[f_flags]) & EF_TELEPORT_BIT) {
		// a teleport (CG_SetNextSnap -> CG_ResetEntity): at the next snapshot's place as soon as it is in
		evaluate_trajectory(&n->ents[i], tr, n->server_time, out);
		return;
	}
	if (apos && anim_debug() && i < MAX_CLIENTS) {
		float pa[3], na[3];
		evaluate_trajectory(&p->ents[i], tr, p->server_time, pa);
		evaluate_trajectory(&n->ents[i], tr, n->server_time, na);
		if ((pa[1] == 0 && pa[0] == 0) || (na[1] == 0 && na[0] == 0))
			Com_LogPrintf("anim %d: ent %d apos zero: prev %d (%.0f %.0f) next %d (%.0f %.0f), snap %d\n", cl.server_time, i,
				      p->server_time, pa[0], pa[1], n->server_time, na[0], na[1], cl.snap->server_time);
	}
	float a[3], f = (float)(cl.server_time - p->server_time) / (n->server_time - p->server_time);
	f = f < 0 ? 0 : f > 1 ? 1 : f;
	evaluate_trajectory(&p->ents[i], tr, p->server_time, a);
	evaluate_trajectory(&n->ents[i], tr, n->server_time, out);
	for (int k = 0; k < 3; k++) {
		float d = out[k] - a[k];
		if (apos) // LerpAngle
			d = d > 180 ? d - 360 : d < -180 ? d + 360 : d;
		out[k] = a[k] + f * d;
	}
}

// a turret's aim (angles2 pitch, yaw) at the client's time: between the snapshots around it, the
// short way round (CG_mg42_DoControllers / CG_CalcTurretViewValues: LerpAngle by frameInterpolation)
void turret_aim(int i, float out[2])
{
	static int f_a2[2] = {-1};
	if (f_a2[0] < 0)
		f_a2[0] = efield("angles2[0]"), f_a2[1] = efield("angles2[1]");
	const snapshot_t *p, *n;
	snapshots_around(cl.server_time, &p, &n);
	if (!n)
		n = p, p = cl.prev_snap;
	const entity_wire_t *e = &cl.cg_snap->ents[i];
	out[0] = efloat(e, f_a2[0]), out[1] = efloat(e, f_a2[1]);
	if (!p || !p->ent_present[i] || !n->ent_present[i] || n->server_time <= p->server_time)
		return;
	float f = (float)(cl.server_time - p->server_time) / (n->server_time - p->server_time);
	f = f < 0 ? 0 : f > 1 ? 1 : f;
	for (int k = 0; k < 2; k++) {
		float a = efloat(&p->ents[i], f_a2[k]), d = efloat(&n->ents[i], f_a2[k]) - a;
		d = d > 180 ? d - 360 : d < -180 ? d + 360 : d;
		out[k] = a + f * d;
	}
}

static void build_solids(const snapshot_t *s)
{
	static int f_solid = -1, f_type, f_flags, f_index;
	if (f_solid < 0)
		f_solid = efield("solid"), f_type = efield("eType"), f_flags = efield("eFlags"), f_index = efield("index");
	num_solids = 0;
	for (int i = 0; i < MAX_GENTITIES; i++) {
		if (!s->ent_present[i] || i == cl.client_num)
			continue;
		const entity_wire_t *e = &s->ents[i];
		int solid = e->f[f_solid] & 0xffffff, type = e->f[f_type], flags = e->f[f_flags];
		if (!solid || type == ET_ITEM)
			continue;
		solid_t *o = &solids[num_solids];
		o->num = i;
		if (solid == SOLID_BMODEL) {
			if (flags & EF_NONSOLID_BMODEL || e->f[f_index] <= 0 || e->f[f_index] >= CM_NumInlineModels())
				continue;
			o->model = e->f[f_index];
			evaluate_trajectory(e, "pos", s->server_time, o->origin);
			evaluate_trajectory(e, "apos", s->server_time, o->angles);
		} else { // packed box: half width, depth below, height above + 32
			int x = solid & 255, zd = solid >> 8 & 255, zu = (solid >> 16 & 255) - 32;
			o->model = -1;
			o->mins[0] = o->mins[1] = -x;
			o->maxs[0] = o->maxs[1] = x;
			o->mins[2] = -zd;
			o->maxs[2] = zu;
			o->contents = type == ET_PLAYER ? CONTENTS_BODY : CONTENTS_SOLID;
			o->capsule = flags & EF_CAPSULE;
			evaluate_trajectory(e, "pos", s->server_time, o->origin);
			o->angles[0] = o->angles[1] = o->angles[2] = 0;
		}
		num_solids++;
	}
}

int CL_BrushEntities(int *models, float (*origins)[3], float (*angles)[3], int max)
{
	static int f_solid = -1, f_index, f_flags;
	if (f_solid < 0)
		f_solid = efield("solid"), f_index = efield("index"), f_flags = efield("eFlags");
	int n = 0;
	for (int i = 0; cl.cg_snap && i < MAX_GENTITIES && n < max; i++) { // CG_ScriptMover 0x3001b710
		const entity_wire_t *e = &cl.cg_snap->ents[i];
		if (!cl.cg_snap->ent_present[i] || (e->f[f_solid] & 0xffffff) != SOLID_BMODEL || e->f[f_index] <= 0 ||
		    e->f[f_flags] & EF_NODRAW)
			continue;
		models[n] = e->f[f_index];
		// ponytail: at the client's time, no interpolation between snapshots
		entity_lerp(e, i, "pos", origins[n]);
		entity_lerp(e, i, "apos", angles[n]);
		n++;
	}
	return n;
}

// the fixed items after the weapon items (bg_itemlist, cgame 0x300762f0: 0x30 bytes each)
static const char *const fixed_items[] = {"xmodel/ammo_stielhandgranate1", "xmodel/ammo_stielhandgranate2",
					  "xmodel/health_small", "xmodel/health_medium", "xmodel/health_large"};
const char *const fixed_item_sounds[] = {"grenade_pickup", "grenade_pickup", "health_pickup_small",
						"health_pickup_medium", "health_pickup_large"};

// xmodel entities: CG_General 0x3001ab50 and CG_ScriptMover 0x3001b710 draw a one-model DObj of
// configstrings[CS_MODELS + index] (script movers with an inline model are brush entities);
// CG_Item 0x3001adb0 the item's world model: item n <= the weapon count is weapon n
// (BG_SetupWeaponItems 0x3000e520: its worldModel), 65.. the fixed items; CG_Missile 0x3001b3f0 its
// weapon's projectileModel
int CL_ModelEntities(cl_model_t *out, int max)
{
	static int f_type = -1, f_solid, f_index, f_flags, f_weapon;
	if (f_type < 0)
		f_type = efield("eType"), f_solid = efield("solid"), f_index = efield("index"), f_flags = efield("eFlags"),
		f_weapon = efield("weapon");
	int n = 0;
	for (int i = 0; cl.cg_snap && i < MAX_GENTITIES && n < max; i++) {
		const entity_wire_t *e = &cl.cg_snap->ents[i];
		int type = e->f[f_type], index = e->f[f_index], w = e->f[f_weapon];
		if (!cl.cg_snap->ent_present[i] || e->f[f_flags] & EF_NODRAW || (index <= 0 && type != ET_MISSILE))
			continue;
		const char *model = "";
		if (type == ET_MISSILE)
			model = w > 0 && w <= bg_num_weapons ? bg_weapons[w].projectile_model : "";
		else if ((type == ET_GENERAL || type == ET_SCRIPTMOVER) && index < 256 &&
		    !(type == ET_SCRIPTMOVER && (e->f[f_solid] & 0xffffff) == SOLID_BMODEL))
			model = CL_ConfigString(CS_MODELS + index);
		else if (type == ET_ITEM && index <= bg_num_weapons)
			model = bg_weapons[index].world_model;
		else if (type == ET_ITEM && index >= FIRST_FIXED_ITEM && index < FIRST_FIXED_ITEM + 5)
			model = fixed_items[index - FIRST_FIXED_ITEM];
		if (!*model)
			continue;
		out[n].num = i, out[n].model = model;
		entity_lerp(e, i, "pos", out[n].origin);
		entity_lerp(e, i, "apos", out[n].angles);
		n++;
	}
	return n;
}

// the world, then every solid entity: a box (CG_Trace 0x30029030) or a capsule (CG_TraceCapsule)
static void cl_trace(trace_t *tr, const float start[3], const float mins[3], const float maxs[3], const float end[3],
		     int pass, int mask, int capsule)
{
	CM_BoxTrace(tr, start, end, mins, maxs, 0, mask, capsule);
	tr->entity_num = tr->fraction == 1.0f ? ENTITYNUM_NONE : ENTITYNUM_WORLD;
	for (int i = 0; i < num_solids && !tr->allsolid; i++) {
		const solid_t *o = &solids[i];
		if (o->num == pass)
			continue;
		int model = o->model;
		if (model < 0) {
			if (!(mask & o->contents))
				continue;
			model = CM_TempBoxModel(o->mins, o->maxs, o->contents, o->capsule);
		}
		trace_t t;
		CM_TransformedBoxTrace(&t, start, end, mins, maxs, model, mask, o->origin, o->angles, capsule);
		if (t.allsolid || t.fraction < tr->fraction) {
			t.entity_num = o->num;
			*tr = t;
		} else if (t.startsolid)
			tr->startsolid = 1;
	}
}

int CL_TraceEntity(const float start[3], const float end[3], int pass, int mask)
{
	static const float zero[3];
	trace_t tr;
	cl_trace(&tr, start, zero, zero, end, pass, mask, 0);
	return tr.entity_num;
}

static void pm_trace(trace_t *tr, const float start[3], const float mins[3], const float maxs[3], const float end[3],
		     int pass, int mask)
{
	cl_trace(tr, start, mins, maxs, end, pass, mask, 1);
}

static int pm_pointcontents(const float p[3], int pass, int mask)
{
	(void)pass;
	return CM_PointContents(p, 0) & mask;
}

// the playerstate of the newest snapshot, run through every command the server hasn't
// acknowledged in it (cgame's CG_PredictPlayerState)
// the last prediction, kept to go on from: the state after command n, from snapshot message_num,
// whose first applied command was first_applied (the ring then started at chain_first)
static struct {
	int valid, message_num, n, first_applied, chain_first;
	usercmd_t old;
	playerstate_t ps;
} pred_cache;

// CG_PredictPlayerState: the snapshot's playerstate run through every command after it. A full
// replay each frame costs a Pmove per command since the snapshot (dozens a frame at 1000 fps); the
// state after the commands already run is kept instead while the snapshot stays the same, and only
// the new commands run. It is the full replay's state exactly: the same start, commands, oldcmd
// and solids (the chain is only kept while the full replay would begin with the same commands)

// CG_InterpolatePlayerState: a followed player's state at the client's time, from the snapshots
// around it (origin, velocity, view angles the short way, the bob cycle across its wrap)
static void interpolate_playerstate(playerstate_t *ps)
{
	const snapshot_t *p, *n;
	snapshots_around(cl.server_time, &p, &n);
	if (!p || !n || n->server_time <= p->server_time)
		return;
	playerstate_t next;
	Snap_ToPlayerState(&p->ps, ps);
	Snap_ToPlayerState(&n->ps, &next);
	if (!(next.pm_flags & PMF_FOLLOW) || next.client_num != ps->client_num)
		return;
	float f = (float)(cl.server_time - p->server_time) / (n->server_time - p->server_time);
	f = f < 0 ? 0 : f > 1 ? 1 : f;
	int bob = next.bob_cycle < ps->bob_cycle ? next.bob_cycle + 256 : next.bob_cycle;
	ps->bob_cycle = ps->bob_cycle + (int)(f * (bob - ps->bob_cycle));
	for (int k = 0; k < 3; k++) {
		ps->origin[k] += f * (next.origin[k] - ps->origin[k]);
		ps->velocity[k] += f * (next.velocity[k] - ps->velocity[k]);
		float d = next.viewangles[k] - ps->viewangles[k];
		d = d > 180 ? d - 360 : d < -180 ? d + 360 : d;
		ps->viewangles[k] += f * d;
	}
}

static void predict(void)
{
	cl.predicted_valid = 0;
	if (!cl.snap || !cl.map_loaded)
		return;
	playerstate_t *ps = &cl.predicted;
	cl.predicted_valid = 1;
	int first = cl.cmd_number - CMD_BACKUP + 1;
	first = first < 1 ? 1 : first;
	int keep = pred_cache.valid && pred_cache.message_num == cl.snap->message_num && pred_cache.first_applied &&
		   pred_cache.n <= cl.cmd_number &&
		   (first < pred_cache.first_applied || (first == pred_cache.first_applied && first == pred_cache.chain_first));
	usercmd_t old = {0};
	int n = first;
	if (keep) {
		*ps = pred_cache.ps;
		old = pred_cache.old;
		n = pred_cache.n + 1;
	} else {
		Snap_ToPlayerState(&cl.snap->ps, ps);
		pred_cache.valid = 0;
		if (ps->pm_flags & PMF_FOLLOW || demo.playing) { // someone else's (following, the killcam), a demo's: between the snapshots
			interpolate_playerstate(ps);
			return;
		}
		build_solids(cl.snap);
		pred_cache.first_applied = 0, pred_cache.chain_first = first;
	}
	for (; n <= cl.cmd_number; n++) {
		const usercmd_t *c = &cl.cmds[n & (CMD_BACKUP - 1)];
		if (c->server_time <= ps->command_time) {
			old = *c;
			continue;
		}
		pmove_t pm = {.ps = ps, .cmd = *c, .oldcmd = old, .tracemask = MASK_PLAYERSOLID};
		pm.trace = pm_trace;
		pm.pointcontents = pm_pointcontents;
		Pmove(&pm);
		old = *c;
		if (!pred_cache.first_applied)
			pred_cache.first_applied = n;
		cl.pred_time[n & (CMD_BACKUP - 1)] = c->server_time;
		memcpy(cl.pred_origin[n & (CMD_BACKUP - 1)], ps->origin, 12);
	}
	pred_cache.valid = 1, pred_cache.message_num = cl.snap->message_num, pred_cache.n = cl.cmd_number;
	pred_cache.old = old, pred_cache.ps = *ps;
	// its events now, before the view is set up (CG_PredictPlayerState -> CG_TransitionPlayerState):
	// a step's smoothing must apply in the frame the step happened, not the next
	playerstate_events();
	if (keep && Cvar_Get("cl_predictcheck", "0", 0)->integer) { // the full replay, compared
		static int checks, misses;
		playerstate_t full;
		Snap_ToPlayerState(&cl.snap->ps, &full);
		usercmd_t o = {0};
		for (int k = first; k <= cl.cmd_number; k++) {
			const usercmd_t *c = &cl.cmds[k & (CMD_BACKUP - 1)];
			if (c->server_time > full.command_time) {
				pmove_t pm = {.ps = &full, .cmd = *c, .oldcmd = o, .tracemask = MASK_PLAYERSOLID};
				pm.trace = pm_trace;
				pm.pointcontents = pm_pointcontents;
				Pmove(&pm);
			}
			o = *c;
		}
		checks++;
		if (memcmp(&full, ps, sizeof full))
			misses++;
		if (!(checks % 5000))
			Com_LogPrintf("predictcheck: %d kept predictions, %d differ from a full replay\n", checks, misses);
	}
}

// a new snapshot: did we predict the origin the server got for its last command?
static void check_prediction(const snapshot_t *s)
{
	playerstate_t ps;
	Snap_ToPlayerState(&s->ps, &ps);
	if (ps.pm_flags & PMF_FOLLOW)
		return;
	for (int i = 0; i < CMD_BACKUP; i++)
		if (cl.pred_time[i] == ps.command_time && ps.command_time) {
			float e = 0;
			for (int k = 0; k < 3; k++)
				e += fabsf(cl.pred_origin[i][k] - ps.origin[k]);
			cl.pred_checks++;
			if (e > 0.1f)
				cl.pred_misses++;
			if (e > cl.pred_max_error)
				cl.pred_max_error = e;
			cl.pred_time[i] = 0;
			return;
		}
}

// ---- sending

static void send_message(void)
{
	uint8_t ops_buf[MAX_MSGLEN], block[MAX_MSGLEN], pkt[MAX_MSGLEN];
	msg_t ops;
	MSG_Init(&ops, ops_buf, sizeof ops_buf);
	for (int i = cl.reliable_acknowledge + 1; i <= cl.reliable_sequence; i++) {
		MSG_WriteBits(&ops, CLC_CLIENT_COMMAND, 2);
		MSG_WriteLong(&ops, i);
		MSG_WriteString(&ops, cl.reliable_commands[i & (MAX_RELIABLE_COMMANDS - 1)]);
	}
	if (cl.state >= CA_PRIMED && cl.cmd_number) { // moves: the first one after the gamestate enters the world
		const char *acked = cl.server_commands[cl.server_command_sequence & (MAX_RELIABLE_COMMANDS - 1)];
		int key = cl.checksum_feed ^ (int)cl.server_message_sequence ^ Com_HashKey(acked, 32);
		// the commands since the packet cl_packetdup before the last (CL_WritePacket: a lost packet's
		// go again; the server skips any it already ran); at least the newest
		int dup = Cvar_VariableIntegerValue("cl_packetdup");
		dup = dup < 0 ? 0 : dup > 5 ? 5 : dup;
		int count = cl.num_out > dup ? cl.cmd_number - cl.out[(cl.num_out - 1 - dup) & 31].cmd_number : MAX_PACKET_USERCMDS;
		count = count < 1 ? 1 : count > MAX_PACKET_USERCMDS ? MAX_PACKET_USERCMDS : count;
		count = count > cl.cmd_number ? cl.cmd_number : count;
		for (int n = cl.sent_cmd_number + 1; n <= cl.cmd_number; n++)
			if (cmd_built[n & (CMD_BACKUP - 1)])
				lat_add(&lat_send, cmd_built[n & (CMD_BACKUP - 1)]), cmd_built[n & (CMD_BACKUP - 1)] = 0;
		cl.out[cl.num_out++ & 31].cmd_number = cl.cmd_number, cl.out[(cl.num_out - 1) & 31].realtime = cl.realtime;
		// delta snapshots once we have one, but while a demo waits for a whole one
		MSG_WriteBits(&ops, cl.snap && !demo.waiting ? CLC_MOVE : CLC_MOVE_NO_DELTA, 2);
		MSG_WriteByte(&ops, count);
		for (int n = cl.cmd_number - count + 1; n <= cl.cmd_number; n++)
			write_usercmd(&ops, key, &cl.cmds[n & (CMD_BACKUP - 1)]);
		cl.sent_cmd_number = cl.cmd_number;
	}
	MSG_WriteBits(&ops, CLC_EOF, 2);

	int n = Huff_EncodeBlock(ops_buf, ops.cursize, block, sizeof block);
	int key = cl.challenge ^ cl.server_id ^ (int)cl.server_message_sequence;
	Net_Scramble(block, n, key, cl.server_commands[cl.server_command_sequence & (MAX_RELIABLE_COMMANDS - 1)]);
	pkt[0] = cl.server_id;
	memcpy(pkt + 1, &cl.server_message_sequence, 4);
	memcpy(pkt + 5, &cl.server_command_sequence, 4);
	memcpy(pkt + 9, block, n);
	Netchan_Transmit(&cl.chan, pkt, 9 + n);
}

static void send_connect(void)
{
	cvar_modified_flags &= ~CVAR_USERINFO; // the connect carries it (CL_Connect_f)
	char info[MAX_STRING_CHARS];
	snprintf(info, sizeof info,
		"\"\\cg_predictItems\\1\\cl_anonymous\\0\\handicap\\100\\name\\%s\\rate\\%d\\snaps\\%d\\protocol\\1\\qport\\%d\\challenge\\%d\"",
		Cvar_VariableString("name"), Cvar_VariableIntegerValue("rate") ? Cvar_VariableIntegerValue("rate") : 5000,
		Cvar_VariableIntegerValue("snaps") ? Cvar_VariableIntegerValue("snaps") : 20, cl.qport, cl.challenge);
	uint8_t pkt[MAX_MSGLEN] = "connect ";
	int n = Huff_CompressAdaptive((uint8_t *)info, strlen(info), pkt + 8, sizeof pkt - 8);
	NET_OutOfBandData(cl.server, pkt, 8 + n);
}

// ---- parsing

static int waiting_menu = -1; // a script menu waiting for the UI to close

static void drop(const char *message);
static SDL_IOStream *snaplog; // snapshot_log

// CL_SystemInfoChanged 0x415eb0 (the gamestate, then each change of configstring 1): the server id;
// no sv_cheats there: the cheat cvars back to their defaults; the paks for a pure server; the
// systeminfo's cvars (pmove_fixed, bg_fallDamage*, timescale...) unless the server is our own
static void system_info_changed(void)
{
	const char *sys = cl.configstrings[1] ? cl.configstrings[1] : "";
	cl.server_id = atoi(Info_ValueForKey(sys, "sv_serverid"));
	if (!atoi(Info_ValueForKey(sys, "sv_cheats")))
		Cvar_SetCheatState();
	if (!demo.playing) { // a demo plays from local files: no pure/referenced pak restriction
		FS_PureServerSetLoadedPaks(atoi(Info_ValueForKey(sys, "sv_pure")) ? Info_ValueForKey(sys, "sv_paks") : "");
		char sums[BIG_INFO_STRING];
		SDL_strlcpy(sums, Info_ValueForKey(sys, "sv_referencedPaks"), sizeof sums);
		FS_PureServerSetReferencedPaks(sums, Info_ValueForKey(sys, "sv_referencedPakNames"));
	}
	if (SV_Running())
		return;
	char key[BIG_INFO_STRING], value[BIG_INFO_STRING];
	for (const char *p = sys; Info_NextPair(&p, key, value);)
		Cvar_Set2(key, value, 1);
}

// CG 0x3002bc60 (CG_Init, CG_ConfigStringModified 140..267): the server's cvars for the client,
// names at cs 140 + i, values at 204 + i; not when the server is our own (cgs.localServer)
static void server_cvars(void)
{
	if (SV_Running())
		return;
	for (int i = 0; i < 64 && cl.configstrings[140 + i] && cl.configstrings[140 + i][0]; i++)
		Cvar_Set(cl.configstrings[140 + i], cl.configstrings[204 + i] ? cl.configstrings[204 + i] : "");
}

static void parse_gamestate(msg_t *m)
{
	static const entity_wire_t null;
	Con_Close(); // (CL_ParseGamestate 0x416050)
	UI_CloseAll(); // the last map's menus (the cgame restarts: its in-game menus go): a map change left
		       // the old team menu over the new one
	S_StopSounds(0); // fix (1.2): the last map's ambient played on through the load
	cl.server_command_sequence = MSG_ReadLong(m);
	memset(cl.snapshots, 0, sizeof cl.snapshots);
	cl.snap = cl.prev_snap = cl.cg_snap = cl.cg_next = NULL;
	pred_cache.valid = 0;
	CL_FreeAnimTrees(); // the weapons and their view model trees may differ
	memset(cl.baseline_present, 0, sizeof cl.baseline_present);
	for (int i = 0; i < MAX_CONFIGSTRINGS; i++) {
		free(cl.configstrings[i]);
		cl.configstrings[i] = NULL;
	}
	int ncs = 0, nbase = 0;
	for (;;) {
		int op = MSG_ReadByte(m);
		if (op == svc_EOF || m->overflowed)
			break;
		if (op == svc_configstring) {
			int i = MSG_ReadShort(m);
			if (i < 0 || i >= MAX_CONFIGSTRINGS)
				Com_Error("configstring %d out of range", i);
			cl.configstrings[i] = CopyString(MSG_ReadBigString(m));
			ncs++;
		} else if (op == svc_baseline) {
			int num = MSG_ReadBits(m, GENTITYNUM_BITS);
			MSG_ReadDeltaEntity(m, &null, &cl.baselines[num], num);
			cl.baseline_present[num] = 1;
			nbase++;
		} else
			Com_Error("bad gamestate op %d", op);
	}
	cl.client_num = MSG_ReadLong(m);
	cl.checksum_feed = MSG_ReadLong(m);
	const char *info = cl.configstrings[0] ? cl.configstrings[0] : "";
	char map[64];
	SDL_strlcpy(map, Info_ValueForKey(info, "mapname"), sizeof map);
	Com_Printf("gamestate: map %s, gametype %s, %d configstrings, %d baselines, client %d\n", map,
		Info_ValueForKey(info, "g_gametype"), ncs, nbase, cl.client_num);
	Com_Printf("server: %s\n", Info_ValueForKey(info, "sv_hostname"));
	system_info_changed();
	Loc_LoadDownloaded(); // the downloads it references are usable now
	if (!demo.playing)
		FS_ClearPakReferences(1);
	cl.state = CA_CONNECTED;
	CL_InitDownloads();
}

// CL_DownloadsComplete (0x40ffb0): after downloads the search path again and "donedl" (the server
// a shell shock configstring: its file into slot i - CS_SHELLSHOCKS (CG_RegisterGraphics
// 0x30020da0, CG_ConfigStringModified 0x3002c6b0); a bad one drops us (CG_Error)
static int register_shock(int i)
{
	const char *name = cl.configstrings[i];
	if (!name || !*name || CG_RegisterShock(i - CS_SHELLSHOCKS, name))
		return 1;
	char why[MAX_STRING_CHARS];
	snprintf(why, sizeof why, "couldn't register shell shock '%s' -- see console\n", name);
	drop(why);
	return 0;
}

// sends the gamestate again); else the cgame starts: the map, then "cp" before the first move
void CL_DownloadsComplete(void)
{
	if (CL_TakeDownloaded()) {
		FS_Restart();
		CL_AddReliableCommand("donedl");
		return;
	}
	CL_ResetStance(); // the cgame starts (CG_RegisterCvars 0x300205e0)
	// the original's cgame starts over with each gamestate (CG_Init clears cg): our cgame state keeps
	// server times, so a new server's lower clock made them negative (a hit on the last server kicked
	// the view by 1e14 degrees: CG_DamageKick)
	CG_ClearDamage();
	CG_ClearCenterPrint();
	CG_ClearChat();
	CG_ClearViewBob();
	FS_FileExists("ui_mp_x86.dll"); // the modules' paks are referenced as loading them does
	FS_FileExists("cgame_mp_x86.dll");
	const char *info = cl.configstrings[0] ? cl.configstrings[0] : "";
	char map[64];
	SDL_strlcpy(map, Info_ValueForKey(info, "mapname"), sizeof map); // info_value's buffer is static
	char path[256];
	snprintf(path, sizeof path, "maps/mp/%s.bsp", map);
	cl.map_loaded = CM_LoadMapCached(path); // for prediction
	BG_SetupWeapons(cl.configstrings[CS_WEAPONFILES] ? cl.configstrings[CS_WEAPONFILES] : "");
	register_effects();
	if (movelog && SDL_IOprintf(movelog, "weapons %s\n", cl.configstrings[CS_WEAPONFILES] ? cl.configstrings[CS_WEAPONFILES] : "")) // the weapon files, sorted: weapon n is the n-th (BG_SetupWeaponInfo)
		FS_FlushIO(movelog);
	server_cvars();
	for (cvar_t *v = Cvar_First(); movelog && v; v = v->next) // the movement cvars the replay needs (pmove_replay)
		if (!strncmp(v->name, "bg_", 3) && SDL_IOprintf(movelog, "cvar %s %s\n", v->name, v->string))
			FS_FlushIO(movelog);
	UI_Init();
	S_StopSounds(0); // the menu music too (CL_InitCGame)
	S_LoadAliases(path, SND_GAME); // (CG_Init: trap_Com_LoadSoundAliases(cgs.mapname))
	CG_LoadVoiceChats();
	start_ambient();
	CG_InitShock();
	for (int i = CS_SHELLSHOCKS + 1; i < CS_SHELLSHOCKS + 16 && cl.configstrings[i] && cl.configstrings[i][0]; i++)
		if (!register_shock(i))
			return;
	Cvar_Set("cl_ingame", "1");
	waiting_menu = -1;
	char cp[MAX_STRING_CHARS]; // CL_SendPureChecksums 0x40fac0
	snprintf(cp, sizeof cp, "cp %s", FS_ReferencedPakPureChecksums(cl.checksum_feed));
	CL_AddReliableCommand(cp);
	cl.state = CA_PRIMED;
}

// "t <n>" opens script menu configstrings[1180 + n]; team_* and weapon_* menus get
// cl_team / cl_weapon as the answer when set (no menu UI yet). cl_weapon may list
// several: a weapon menu that comes back (the team can't use that weapon) gets the next one
// "b <rows> <axis score> <allies score> {<client> <score> <ping> <deaths> <status icon>}..."
// (CG 0x3002b920): the team is the client state's
static void parse_scores(void)
{
	cl_scores_t *s = &cl.scores;
	s->num = atoi(Cmd_Argv(1));
	s->num = s->num < 0 ? 0 : s->num > 64 ? 64 : s->num;
	s->team_score[1] = atoi(Cmd_Argv(2)), s->team_score[2] = atoi(Cmd_Argv(3));
	for (int i = 0; i < s->num; i++) {
		cl_score_t *r = &s->rows[i];
		r->client = atoi(Cmd_Argv(4 + 5 * i));
		r->client = r->client < 0 || r->client >= MAX_CLIENTS ? 0 : r->client;
		r->score = atoi(Cmd_Argv(5 + 5 * i));
		r->ping = atoi(Cmd_Argv(6 + 5 * i));
		r->deaths = atoi(Cmd_Argv(7 + 5 * i));
		r->icon = atoi(Cmd_Argv(8 + 5 * i));
		r->team = cl.snap && cl.snap->client_present[r->client] ? cl.snap->clients[r->client][0] : 0;
	}
}

// ---- script menus (CG 0x3002dae0, UI 0x4000d810): the server's "t <n>" opens configstring
// 1180 + n's menu (ui_mp/scriptmenus/<name>.menu) with the cursor in the middle, unless another
// (not a script) menu is up: then it waits for the UI to close (one at a time, the one it
// replaces answered "noop")

static int is_script_menu(const char *name)
{
	for (int i = 0; i < 32; i++)
		if (cl.configstrings[1180 + i] && !Q_stricmp(cl.configstrings[1180 + i], name))
			return 1;
	return 0;
}

static int ui_open_menu(const char *name) // loading a script menu's file on first use
{
	if (!*name)
		return 0;
	if (UI_Open(name))
		return 1;
	char path[128];
	snprintf(path, sizeof path, "ui_mp/scriptmenus/%s.menu", name);
	if (!UI_LoadMenus(path)) {
		Com_Printf("Could not load script menu file '%s'\n", path);
		return 0;
	}
	return UI_Open(name);
}

static void open_script_menu(int n)
{
	const char *focused = UI_FocusedMenu(), *name = cl.configstrings[1180 + n];
	if (focused && !is_script_menu(focused)) {
		if (waiting_menu >= 0 && waiting_menu != n) {
			char buf[64];
			snprintf(buf, sizeof buf, "mr %d noop", waiting_menu);
			CL_AddReliableCommand(buf);
		}
		waiting_menu = n;
		return;
	}
	UI_SetCursor(320, 240);
	UI_CloseAll();
	ui_open_menu(name);
}

void CL_ScriptMenuResponse(const char *menu, const char *response) // the UI's (0x40011150)
{
	int n = -1;
	for (int i = 0; i < 32 && n < 0; i++)
		if (cl.configstrings[1180 + i] && !Q_stricmp(cl.configstrings[1180 + i], menu))
			n = i;
	char buf[MAX_STRING_CHARS];
	snprintf(buf, sizeof buf, "mr %d %d %s", cl.server_id, n, response);
	CL_AddReliableCommand(buf);
}

static void main_menu(void);
// Escape with nothing up in a game (UIMENU_INGAME): the menu the game script named, else nothing
void CL_EscapeMenu(void)
{
	if (cl.state < CA_PRIMED) { // connecting: the main menu, the connection left trying (CL_KeyEvent 0x40dc30)
		if (cl.state != CA_DISCONNECTED)
			main_menu();
		return;
	}
	UI_CloseAll();
	ui_open_menu(Cvar_VariableString("g_scriptMainMenu"));
}

static void drop(const char *message);

static void server_command(const char *text)
{
	if (snaplog) { // with the next snapshot's lines (tests/snaplog_cmp.py), newlines as \n
		SDL_IOprintf(snaplog, "cmd ");
		for (const char *c = text; *c; c++)
			SDL_IOprintf(snaplog, *c == '\n' ? "\\n" : "%c", *c);
		SDL_IOprintf(snaplog, "\n");
	}
	char buf[MAX_STRING_CHARS];
	SDL_strlcpy(buf, text, sizeof buf); // the tokenizer is shared with the command buffer
	Cmd_TokenizeString(buf);
	if (!strcmp(Cmd_Argv(0), "b")) {
		parse_scores();
		return;
	}
	if (!strcmp(Cmd_Argv(0), "w")) { // the server dropped us (CL_GetServerCommand 0x4014e0)
		char why[MAX_STRING_CHARS];
		if (Cmd_Argc() < 2)
			SDL_strlcpy(why, "EXE_SERVER_DISCONNECTED", sizeof why);
		else { // "Server Disconnected - %s" with the localized reason ("w EXE_PLAYERKICKED")
			char key[MAX_STRING_CHARS];
			snprintf(key, sizeof key, "EXE_SERVERDISCONNECTREASON\x15%s", Loc_String(Cmd_Argv(1)));
			SDL_strlcpy(why, Loc_String(key), sizeof why);
		}
		drop(why);
		return;
	}
	if (!strcmp(Cmd_Argv(0), "a") && Cmd_Argc() >= 2) { // the server picks our weapon (CG_ServerCommand)
		cl.weapon_select = atoi(Cmd_Argv(1));
		return;
	}
	if (!strcmp(Cmd_Argv(0), "n")) { // map restart (CG_MapRestart 0x3002ca60)
		cl.restarted = 1;
		CG_ClearCenterPrint();
		CG_ClearDamage();
		CL_ResetStance();
		S_StopSounds(0);
		start_ambient();
		return;
	}
	if (!strcmp(Cmd_Argv(0), "d") && Cmd_Argc() >= 2) { // a configstring: "d <index> <text to the end>"
		int i = atoi(Cmd_Argv(1));
		const char *v = text + 1;
		v += strspn(v, " ");
		v += strspn(v, "-0123456789");
		v += *v == ' ';
		if (i < 0 || i >= MAX_CONFIGSTRINGS)
			return;
		free(cl.configstrings[i]);
		cl.configstrings[i] = CopyString(v);
		if (i == 1)
			system_info_changed();
		if (i >= 140 && i < 268) // (CG_ConfigStringModified)
			server_cvars();
		if (i == CS_AMBIENT) // (CG_ConfigStringModified)
			start_ambient();
		if (i >= CS_SHELLSHOCKS && i < CS_SHELLSHOCKS + 16)
			register_shock(i);
		return;
	}
	// sounds (CG_ServerCommand): s <n> configstring 524 + n at us, o music, p stop it, q fade all
	const playerstate_t *me = CL_SnapPlayerState();
	if (!strcmp(Cmd_Argv(0), "s") && Cmd_Argc() == 2 && me) {
		int n = atoi(Cmd_Argv(1));
		if (n > 0 && n <= 256) // (inclusive: quirks.md)
			play_sound(CL_ConfigString(CS_SOUNDALIASES + n), me->client_num, me->origin);
		return;
	}
	if (!strcmp(Cmd_Argv(0), "o")) {
		S_PlayMusic(S_PickAlias(Cmd_Argv(1), SND_GAME));
		return;
	}
	if (!strcmp(Cmd_Argv(0), "p")) {
		S_StopMusic(atoi(Cmd_Argv(1)));
		return;
	}
	if (!strcmp(Cmd_Argv(0), "q")) {
		S_FadeAll(atof(Cmd_Argv(1)), atoi(Cmd_Argv(2)));
		return;
	}
	if (!strcmp(Cmd_Argv(0), "r")) { // setReverb: r <room> <wet level> <fade seconds> (CG_ReverbCmd 0x3002df30)
		if (Cmd_Argc() != 4) {
			Com_Printf("ERROR: CG_ReverbCmd called with %i args (should be 4)\n", Cmd_Argc());
			return;
		}
		int fade = (int)lrintf((float)atof(Cmd_Argv(3)) * 1000 + 9.313226e-10f);
		S_SetReverb(Cmd_Argv(1), (float)atof(Cmd_Argv(2)), fade < 0 ? 0 : fade);
		return;
	}
	// prints (CG_ServerCommand 0x3002e0d0): e/f game message, g bold (with a sound), c announcement
	// (bold), h/i (team) chat: console + the chat lines
	const char *c = Cmd_Argv(0);
	if (c[0] && !c[1] && strchr("efgchi", c[0])) {
		const char *text = Loc_Message(Cmd_Argv(1));
		if (c[0] != 'h' && c[0] != 'i') // chat keeps "[{...}]" as typed
			text = Key_InsertBindings(text);
		if (me && (c[0] == 'g' || c[0] == 'h' || c[0] == 'i')) // CG_PlayClientSoundAliasByName
			play_sound(c[0] == 'g' ? "game_message" : "player_talk", me->client_num, me->origin);
		if (c[0] == 'h' || c[0] == 'i') {
			char chat[150]; // 0x95 characters, then without 0x19 bytes
			int n = 0;
			SDL_strlcpy(chat, text, sizeof chat);
			for (const char *p = chat; *p; p++)
				if (*p != 0x19)
					chat[n++] = *p;
			chat[n] = 0;
			CG_AddChat(cl.server_time, chat);
			Com_Printf("%s\n", chat);
		} else {
			Con_GameMessage(cl.realtime, c[0] == 'e' || c[0] == 'f' ? 1 : 2, text); // into the console buffer too
			Com_LogPrintf("%s\n", text); // the log only (Com_Printf put it in the console a second time)
		}
		return;
	}
	if ((c[0] == 'j' || c[0] == 'k' || c[0] == 'l') && !c[1]) { // voice chats: all, team, tell
		CG_VoiceChat(c[0] - 'j');
		return;
	}
	if (!strcmp(Cmd_Argv(0), "v") && Cmd_Argc() >= 3) { // set a client cvar
		Cvar_Set(Cmd_Argv(1), Cmd_Argv(2));
		return;
	}
	if (!strcmp(Cmd_Argv(0), "t") && Cmd_Argc() == 2) {
		int n = atoi(Cmd_Argv(1));
		const char *menu = n >= 0 && n < 32 && cl.configstrings[1180 + n] ? cl.configstrings[1180 + n] : "";
		static int tries;
		char weapon[64] = "";
		if (!strncmp(menu, "weapon_", 7)) {
			const char *list = Cvar_VariableString("cl_weapon");
			int count = 0;
			for (const char *p = list; *p; count++) {
				p += strspn(p, " ,");
				p += strcspn(p, " ,");
				p += strspn(p, " ,");
			}
			for (int k = 0, want = count ? tries++ % count : 0; *list && k <= want; k++) {
				list += strspn(list, " ,");
				int len = (int)strcspn(list, " ,");
				snprintf(weapon, sizeof weapon, "%.*s", len, list);
				list += len;
			}
		} else
			tries = 0;
		const char *answer = !strncmp(menu, "team_", 5) ? Cvar_VariableString("cl_team") : weapon;
		Com_Printf("menu %s%s%s\n", menu, *answer ? ": " : "", answer);
		if (*answer) {
			snprintf(buf, sizeof buf, "mr %d %d %s", cl.server_id, n, answer);
			CL_AddReliableCommand(buf);
		} else if (*menu)
			open_script_menu(n);
		else { // (CG 0x3002dae0)
			snprintf(buf, sizeof buf, "mr %d bad", n);
			CL_AddReliableCommand(buf);
		}
	}
}

static void write_snapshot(SDL_IOStream *f, const snapshot_t *s);

void CL_ParseServerMessage(uint8_t *data, int len, uint32_t seq)
{
	if (len < 4)
		return;
	int ack;
	memcpy(&ack, data, 4);
	if (ack > cl.reliable_acknowledge && ack <= cl.reliable_sequence)
		cl.reliable_acknowledge = ack;
	if (!demo.playing) // a demo keeps the messages unscrambled
		Net_Scramble(data + 4, len - 4, cl.challenge ^ (int)seq, cl.reliable_commands[ack & (MAX_RELIABLE_COMMANDS - 1)]);
	static uint8_t plain[MAX_MSGLEN * 2];
	msg_t m;
	MSG_Init(&m, plain, sizeof plain);
	m.cursize = Huff_DecodeBlock(data + 4, len - 4, plain, sizeof plain);
	cl.server_message_sequence = seq;
	for (;;) {
		int op = MSG_ReadByte(&m);
		if (m.overflowed || op == svc_EOF)
			break;
		switch (op) {
		case svc_nop:
			break;
		case svc_serverCommand: {
			int s = MSG_ReadLong(&m);
			const char *cmd = MSG_ReadString(&m);
			if (s > cl.server_command_sequence) {
				cl.server_command_sequence = s;
				SDL_strlcpy(cl.server_commands[s & (MAX_RELIABLE_COMMANDS - 1)], cmd, MAX_STRING_CHARS);
				Com_DPrintf("server command %d: %s\n", s, cmd);
				server_command(cmd);
			}
			break;
		}
		case svc_gamestate:
			parse_gamestate(&m);
			break;
		case svc_download:
			CL_ParseDownload(&m);
			break;
		case svc_snapshot: {
			snapshot_t *s = Snap_Read(&m, cl.snapshots, seq, cl.baselines);
			if (s && !s->delta_num)
				demo.waiting = 0; // a whole snapshot: the demo can start from it
			if (s && (!cl.snap || s->message_num > cl.snap->message_num)) {
				if (!cl.snap)
					Com_Printf("first snapshot: server time %d\n", s->server_time);
				cl.prev_snap = cl.snap;
				cl.snap = s;
				if (!(s->ps.f[PS_PM_FLAGS] & PMF_FOLLOW) && !demo.playing) // else at the transition
					damage_events(s, cl.prev_snap);                     // (CG_PredictPlayerState's)
				{ // CG_Respawn: the first snapshot, a map restart, a new spawn count or client: the server's weapon
					playerstate_t a, b;
					Snap_ToPlayerState(&s->ps, &b);
					if (cl.prev_snap)
						Snap_ToPlayerState(&cl.prev_snap->ps, &a);
					if (!cl.prev_snap || cl.restarted || a.stats[5] != b.stats[5] || a.client_num != b.client_num)
						cl.weapon_select = b.weapon, cl.respawns++;
					cl.restarted = 0;
				}
				adjust_time_delta(s->server_time);
				check_prediction(s);
				if (movelog) {
					SDL_IOprintf(movelog, "ps %d", s->server_time);
					for (int i = 0; i < PS_FIELDS; i++)
						SDL_IOprintf(movelog, " %d", s->ps.f[i]);
					for (int i = 0; i < 64; i++) // then ammo[64], ammoclip[64]
						SDL_IOprintf(movelog, " %d", s->ps.ammo[i]);
					for (int i = 0; i < 64; i++)
						SDL_IOprintf(movelog, " %d", s->ps.ammoclip[i]);
					SDL_IOprintf(movelog, "\n");
					FS_FlushIO(movelog);
				}
				if (snaplog) {
					SDL_IOprintf(snaplog, "time %d\n", s->server_time);
					write_snapshot(snaplog, s);
					FS_FlushIO(snaplog);
				}
				cl.snapshots_received++;
			}
			break;
		}
		default:
			Com_Printf("unhandled server op %d\n", op);
			return;
		}
	}
}

static void packet_event(netadr_t from, uint8_t *pkt, int len)
{
	if (LAN_Packet(from, pkt, len)) // the server browser's answers
		return;
	if (!NET_CompareAdr(from, cl.server))
		return;
	if (len >= 4 && !memcmp(pkt, "\xff\xff\xff\xff", 4)) {
		pkt[len < MAX_MSGLEN ? len : MAX_MSGLEN - 1] = 0;
		const char *s = (const char *)pkt + 4;
		if (!strncmp(s, "challengeResponse", 17) && cl.state == CA_CHALLENGING) {
			cl.challenge = atoi(s + 18);
			cl.state = CA_CONNECTING;
			cl.resend_ms = 0, cl.connect_packets = 0;
		} else if (!strncmp(s, "connectResponse", 15) && cl.state == CA_CONNECTING) {
			Netchan_Setup(&cl.chan, cl.server, cl.qport);
			cl.state = CA_CONNECTED;
			Com_Printf("connected to %s\n", NET_AdrToString(cl.server));
			send_message();
		} else if (!strncmp(s, "error", 5) && cl.state >= CA_CHALLENGING) { // a refusal: "error\n<message>"
			drop(s[5] ? s + 6 : "");
		} else if (!strncmp(s, "disconnect", 10)) { // CL_DisconnectPacket 0x410620: unless packets came within 3 s
			if (cl.state >= CA_CONNECTED && cl.realtime - cl.last_packet >= 3000)
				drop("EXE_SERVER_DISCONNECTED");
		} else if (!strncmp(s, "loadingnewmap", 13)) { // 0x4142f0: "loadingnewmap\n<map>\n<gametype>"
			char map[MAX_QPATH] = "", gt[MAX_QPATH] = "";
			const char *p = strchr(s, '\n');
			if (p) {
				const char *e = strchr(++p, '\n');
				snprintf(map, sizeof map, "%.*s", e ? (int)(e - p) : (int)strlen(p), p);
				if (e)
					snprintf(gt, sizeof gt, "%.*s", (int)strcspn(e + 1, "\n"), e + 1);
			}
			Com_Printf("Server changing map %s, gametype %s\n", map, gt);
			Cvar_Set("cl_serverloadmap", map);
			Cvar_Set("cl_serverloadgametype", gt);
			Cvar_Set("cl_serverloadwaiting", "0");
		} else if (!strncmp(s, "print", 5)) {
			SDL_strlcpy(cl.server_message, s[5] ? s + 6 : "", sizeof cl.server_message);
			Com_Printf("%s", cl.server_message);
		}
		return;
	}
	if (cl.state < CA_CONNECTED || demo.playing)
		return;
	static uint8_t msg[MAX_MSGLEN];
	uint32_t seq;
	int n = Netchan_Process(&cl.chan, pkt, len, msg, &seq);
	if (n >= 0) {
		cl.last_packet = cl.realtime, CL_ParseServerMessage(msg, n, seq);
		if (demo.rec && !demo.waiting) // as received, unscrambled now (CL_WriteDemoMessage 0x40e3d0)
			CL_DemoWrite((int)seq, msg, n);
	}
}

// ---- commands and frame

// CL_ClearState: nothing of the last server's session survives a new connection. Its server_id
// went out in our first packets to the next server, which ignores a connecting client whose id
// shares its own high nibble (taken for a map_restart): no gamestate ever came.
static void clear_state(void)
{
	CL_FreeAnimTrees();
	for (int i = 0; i < MAX_CONFIGSTRINGS; i++)
		free(cl.configstrings[i]);
	int realtime = cl.realtime, quit = cl.quit_after_disconnect;
	netadr_t server = cl.server;
	memset(&cl, 0, sizeof cl);
	cl.realtime = realtime, cl.quit_after_disconnect = quit, cl.server = server;
	pred_cache.valid = 0;
}

static void CL_Connect_f(void)
{
	if (Cmd_Argc() != 2) {
		Com_Printf("usage: connect <server>\n");
		return;
	}
	NET_Open();
	netadr_t to;
	if (!NET_StringToAdr(Cmd_Argv(1), &to)) {
		Com_Printf("bad server address\n");
		return;
	}
	disconnect(0); // the last server told we left (CL_Connect_f: CL_Disconnect first, as Q3's)
	cl.server = to;
	Com_Printf("%s resolved to %s\n", Cmd_Argv(1), NET_AdrToString(cl.server));
	clear_state();
	SDL_strlcpy(cl.server_name, Cmd_Argv(1), sizeof cl.server_name);
	UI_CloseAll(); // the connect screen instead (UIMENU_NONE)
	SDL_srand(0); // from the performance counter: differs per process (SDL_GetTicks starts at 0 in each: two clients started together got one qport)
	cl.qport = 0x2000 | (int)(SDL_rand_bits() & 0x0fff);
	cl.state = CA_CHALLENGING;
}

// CL_MapLoading 0x40ee60 (the end of SV_SpawnServer): a map started on our own server takes us
// there, unless we're on it already (its map change carries us along). The original connects
// to "localhost" over loopback; ours to its port over UDP. Not for a dedicated server.
void CL_MapLoading(void)
{
	// headless (the rig as a server, bots): no player of ours to put in the game
	if (Cvar_VariableIntegerValue("dedicated") || Cvar_VariableIntegerValue("r_headless"))
		return;
	char adr[32], cmd[64];
	snprintf(adr, sizeof adr, "127.0.0.1:%d", Cvar_VariableIntegerValue("net_port"));
	netadr_t local;
	if (cl.state >= CA_CONNECTED && NET_StringToAdr(adr, &local) && NET_CompareAdr(local, cl.server))
		return;
	Cvar_Set("nextmap", "");
	// at once, as the original (not after what the command buffer still holds: a +exec'd cfg's waits)
	CL_Disconnect_f();
	snprintf(cmd, sizeof cmd, "connect %s", adr);
	Cmd_TokenizeString(cmd);
	CL_Connect_f();
}

// the main menu (UI_SetActiveMenu UIMENU_MAIN, ui 0x4000d810): with com_errorMessage set, the error
// popup over it
static void main_menu(void)
{
	UI_CloseAll();
	if (!R_Active())
		return;
	UI_Init(); // (started with +connect: not loaded yet)
	UI_Open("main");
	if (*Cvar_VariableString("com_errorMessage"))
		UI_Open("error_popmenu");
}

// to_menu: the main menu after (not when connecting elsewhere)
static void disconnect(int to_menu)
{
	Con_Close(); // (CL_Disconnect 0x40ee60)
	CL_DemoStopRecord();		   // recording stops with the connection
	int was_demo = demo.playing;	   // playing back: no network, just stop and clean up
	if (demo.playing) {
		FS_FreeFile(demo.data);
		demo.data = NULL;
		demo.playing = 0, cl.timedemo = 0;
	}
	if (cl.state < CA_CONNECTED) {
		cl.state = CA_DISCONNECTED;
		if (to_menu && *Cvar_VariableString("com_errorMessage"))
			main_menu();
		return;
	}
	if (!was_demo) {
		CL_AddReliableCommand("disconnect");
		for (int i = 0; i < 3; i++) // as Q3: send it a few times, no ack expected
			send_message();
	}
	Com_Printf("disconnected\n");
	S_StopSounds(0);
	cl.state = CA_DISCONNECTED;
	FS_PureServerSetReferencedPaks("", ""); // the server's downloads stop loading
	CL_AbortDownload();
	Cvar_Set("cl_ingame", "0");
	if (to_menu)
		main_menu();
}

void CL_Disconnect_f(void) { disconnect(1); }

// Com_Error(ERR_DROP / ERR_SERVERDISCONNECT): the message localized into com_errorMessage (0x435a40),
// disconnected, the main menu with the error popup
static void drop(const char *message)
{
	Com_Printf("%s\n", message);
	Cvar_Set("com_errorMessage", Loc_Message(message));
	CL_Disconnect_f();
}

void CL_Drop(const char *message) { drop(message); } // Com_Error's recovery (0x4358a0)
int CL_DemoPlaying(void) { return demo.playing; }

// startSingleplayer 0x411ae0 (the main menu's Single Player): Sys_StartProcess("CoDSP.exe", exit)
// 0x462ef0 runs <cwd>\CoDSP.exe and quits. We have no single player of our own: our loader
// (build/libcod1-loader beside us) runs it, LIBCOD1_SP_EXE naming another install as for the loader's own
// switch; LIBCOD1_CHILD_ARGS adds arguments
static void CL_StartSingleplayer_f(void)
{
	char exe[1024], loader[1024], dir[1024], extra[1024];
	const char *sp = SDL_getenv("LIBCOD1_SP_EXE");
	char *cwd = SDL_GetCurrentDirectory();
	if (sp)
		SDL_strlcpy(exe, sp, sizeof exe);
	else
		snprintf(exe, sizeof exe, "%sCoDSP.exe", cwd ? cwd : "./");
	SDL_free(cwd);
	snprintf(loader, sizeof loader, "%slibcod1-loader", SDL_GetBasePath() ? SDL_GetBasePath() : "./");
	SDL_strlcpy(dir, exe, sizeof dir);
	char *slash = strrchr(dir, '/'), *file = slash ? slash + 1 : dir;
	if (slash)
		*slash = 0;
	const char *argv[64] = {loader, file};
	int argc = 2;
	SDL_strlcpy(extra, SDL_getenv("LIBCOD1_CHILD_ARGS") ? SDL_getenv("LIBCOD1_CHILD_ARGS") : "", sizeof extra);
	for (char *t = strtok(extra, " "); t && argc < 63; t = strtok(NULL, " "))
		argv[argc++] = t;
	SDL_PathInfo info;
	SDL_Process *p = NULL;
	if (SDL_GetPathInfo(exe, &info) && SDL_GetPathInfo(loader, &info)) {
		SDL_PropertiesID props = SDL_CreateProperties();
		SDL_SetPointerProperty(props, SDL_PROP_PROCESS_CREATE_ARGS_POINTER, argv);
		SDL_SetStringProperty(props, SDL_PROP_PROCESS_CREATE_WORKING_DIRECTORY_STRING, slash ? dir : ".");
		SDL_SetBooleanProperty(props, SDL_PROP_PROCESS_CREATE_BACKGROUND_BOOLEAN, true);
		p = SDL_CreateProcessWithProperties(props);
		SDL_DestroyProperties(props);
	}
	if (!p) {
		char msg[1200];
		snprintf(msg, sizeof msg, "\x14" "EXE_ERR_COULDNT_START_PROCESS\x15'%s'", exe);
		drop(msg);
		return;
	}
	SDL_DestroyProcess(p); // it runs on by itself
	Com_Printf("started %s through %s\n", exe, loader);
	Cbuf_AddText("quit\n");
}

// client command typed at the console, sent reliably ("cmd say hi")
static void CL_ForwardToServer_f(void)
{
	if (cl.state < CA_CONNECTED) {
		Com_Printf("not connected\n");
		return;
	}
	CL_AddReliableCommand(Cmd_Args());
}

// CL_ForwardCommandToServer: an unknown command goes to the server in a game ("callvote map x");
// not +commands
static int forward_command(const char *text)
{
	if (cl.state < CA_PRIMED || *Cmd_Argv(0) == '+')
		return 0;
	CL_AddReliableCommand(Cmd_Argc() > 1 ? text : Cmd_Argv(0));
	return 1;
}

static float field_float(const int *f, const netfield_t *table, int n, const char *name)
{
	for (int i = 0; i < n; i++)
		if (!strcmp(table[i].name, name)) {
			float v;
			memcpy(&v, &f[i], 4);
			return v;
		}
	return 0;
}

// client names travel as 8 ints (name[0], name[4]...: struct offsets 60..91)
static void client_name(const int *c, char *out)
{
	memset(out, 0, 33);
	for (int i = 0; i < CLIENT_FIELDS; i++)
		if (!strncmp(client_fields[i].name, "name[", 5))
			memcpy(out + client_fields[i].offset - 60, &c[i], 4);
}

// gamestate_dump <file>: the gamestate as received (configstrings, baselines' wire fields), to
// compare servers (tests/gamestate_compare.sh)
static void CL_GamestateDump_f(void)
{
	SDL_IOStream *f = Cmd_Argc() > 1 ? SDL_IOFromFile(Cmd_Argv(1), "w") : NULL;
	if (!f) {
		Com_Printf("usage: gamestate_dump <file>\n");
		return;
	}
	for (int i = 0; i < MAX_CONFIGSTRINGS; i++)
		if (cl.configstrings[i] && cl.configstrings[i][0])
			SDL_IOprintf(f, "cs %d %s\n", i, cl.configstrings[i]);
	for (int i = 0; i < MAX_GENTITIES; i++) {
		if (!cl.baseline_present[i])
			continue;
		SDL_IOprintf(f, "bl %d", i);
		for (int k = 0; k < ENTITY_FIELDS; k++)
			SDL_IOprintf(f, " %x", (unsigned)cl.baselines[i].f[k]);
		SDL_IOprintf(f, "\n");
	}
	SDL_IOprintf(f, "client %d\n", cl.client_num);
	SDL_CloseIO(f);
}

// snapshot_dump <file>: the newest snapshot's playerstate, entities and client states (wire fields);
// snapshot_log <file>: every snapshot from now on, each after a "time <server time>" line, the server
// commands run before it as "cmd <text>" lines (no file: stop)
static void write_snapshot(SDL_IOStream *f, const snapshot_t *s)
{
	SDL_IOprintf(f, "flags %x\nps", s->snap_flags);
	for (int k = 0; k < 103; k++)
		SDL_IOprintf(f, " %x", (unsigned)s->ps.f[k]);
	SDL_IOprintf(f, "\n");
	for (int i = 0; i < MAX_GENTITIES; i++) {
		if (!s->ent_present[i])
			continue;
		SDL_IOprintf(f, "ent %d", i);
		for (int k = 0; k < ENTITY_FIELDS; k++)
			SDL_IOprintf(f, " %x", (unsigned)s->ents[i].f[k]);
		SDL_IOprintf(f, "\n");
	}
	for (int i = 0; i < MAX_CLIENTS; i++) {
		if (!s->client_present[i])
			continue;
		SDL_IOprintf(f, "client %d", i);
		for (int k = 0; k < 22; k++)
			SDL_IOprintf(f, " %x", (unsigned)s->clients[i][k]);
		SDL_IOprintf(f, "\n");
	}
}

static void CL_SnapshotDump_f(void)
{
	SDL_IOStream *f = Cmd_Argc() > 1 && cl.snap ? SDL_IOFromFile(Cmd_Argv(1), "w") : NULL;
	if (!f) {
		Com_Printf("usage: snapshot_dump <file> (in a game)\n");
		return;
	}
	write_snapshot(f, cl.snap);
	SDL_CloseIO(f);
}

static void CL_SnapshotLog_f(void)
{
	if (snaplog)
		SDL_CloseIO(snaplog), snaplog = NULL;
	if (Cmd_Argc() > 1 && !(snaplog = SDL_IOFromFile(Cmd_Argv(1), "w")))
		Com_Printf("snapshot_log: can't write %s\n", Cmd_Argv(1));
}

static void CL_SnapInfo_f(void)
{
	if (!cl.snap) {
		Com_Printf("no snapshot\n");
		return;
	}
	const playerstate_wire_t *ps = &cl.snap->ps;
	Com_Printf("snapshot %d: server time %d, %d received\n", cl.snap->message_num, cl.snap->server_time,
		cl.snapshots_received);
	Com_Printf("player: origin %.1f %.1f %.1f, yaw %.1f, health %d\n",
		field_float(ps->f, player_fields, PS_FIELDS, "origin[0]"), field_float(ps->f, player_fields, PS_FIELDS, "origin[1]"),
		field_float(ps->f, player_fields, PS_FIELDS, "origin[2]"),
		field_float(ps->f, player_fields, PS_FIELDS, "viewangles[1]"), ps->stats[0]);
	int ents = 0;
	for (int i = 0; i < MAX_GENTITIES; i++)
		ents += cl.snap->ent_present[i];
	Com_Printf("%d entities in view\n", ents);
	int models[64];
	float eo[64][3], ea[64][3];
	for (int i = 0, n = CL_BrushEntities(models, eo, ea, 64); i < n; i++)
		Com_Printf("brush entity *%d at %.0f %.0f %.0f, angles %.0f %.0f %.0f\n", models[i], eo[i][0], eo[i][1],
			eo[i][2], ea[i][0], ea[i][1], ea[i][2]);
	cl_model_t me[64];
	for (int i = 0, n = CL_ModelEntities(me, 64); i < n; i++)
		Com_Printf("model entity %s at %.0f %.0f %.0f, angles %.0f %.0f %.0f\n", me[i].model, me[i].origin[0],
			me[i].origin[1], me[i].origin[2], me[i].angles[0], me[i].angles[1], me[i].angles[2]);
	Com_Printf("prediction: %d checked, %d missed (> 0.1), max error %.3f\n", cl.pred_checks, cl.pred_misses,
		cl.pred_max_error);
	for (int i = 0; i < MAX_GENTITIES; i++)
		if (cl.lerp[i][0].anim && XAnim_PlayerAnim(cl.lerp[i][0].anim))
			Com_Printf("anims %d: legs %s x%.2f, torso %s\n", i, XAnim_PlayerAnim(cl.lerp[i][0].anim), cl.lerp[i][0].rate,
				   XAnim_PlayerAnim(cl.lerp[i][1].anim) ? XAnim_PlayerAnim(cl.lerp[i][1].anim) : "-");
	for (int i = 0; i < MAX_CLIENTS; i++)
		if (cl.snap->client_present[i]) {
			char name[33];
			client_name(cl.snap->clients[i], name);
			Com_Printf("client %d: %s (team %d)\n", i, name, cl.snap->clients[i][0]);
		}
}

// the playerstate the view shows: ours, or the followed player's (a spectator, the killcam)
const playerstate_t *CL_ViewPlayerState(void)
{
	if (!cl.snap)
		return NULL;
	predict();
	return cl.predicted_valid ? &cl.predicted : NULL;
}

const playerstate_t *CL_Self(int *team)
{
	if (!cl.snap)
		return NULL;
	predict();
	*team = cl.snap->client_present[cl.client_num] ? cl.snap->clients[cl.client_num][0] : 0;
	return cl.predicted_valid && !(cl.predicted.pm_flags & PMF_FOLLOW) ? &cl.predicted : NULL;
}

int CL_Players(cl_player_t *out, int max)
{
	static int f_type = -1, f_eflags;
	if (f_type < 0)
		f_type = efield("eType"), f_eflags = efield("eFlags");
	int n = 0;
	for (int i = 0; cl.cg_snap && i < MAX_CLIENTS && n < max; i++) {
		const entity_wire_t *e = &cl.cg_snap->ents[i];
		if (i == cl.client_num || !cl.cg_snap->ent_present[i] || e->f[f_type] != ET_PLAYER)
			continue;
		out[n].num = i;
		out[n].team = cl.snap->client_present[i] ? cl.snap->clients[i][0] : 0;
		out[n].eflags = e->f[f_eflags];
		entity_lerp(e, i, "pos", out[n].origin);
		float angles[3];
		entity_lerp(e, i, "apos", angles);
		out[n].yaw = angles[1];
		n++;
	}
	return n;
}

const playerstate_t *CL_SnapPlayerState(void)
{
	static playerstate_t ps;
	if (!cl.snap)
		return NULL;
	Snap_ToPlayerState(&cl.snap->ps, &ps);
	return &ps;
}

void CL_Objectives(cl_objective_t out[16])
{
	memset(out, 0, 16 * sizeof *out);
	for (int i = 0; cl.snap && i < MAX_OBJECTIVES; i++) {
		const objective_wire_t *o = &cl.snap->ps.objectives[i];
		out[i].state = o->state;
		memcpy(out[i].origin, o->f, 12);
		out[i].icon = o->f[3], out[i].ent = o->f[4], out[i].team = o->f[5];
	}
}

int CL_EntityOrigin(int ent, float out[3])
{
	if (!cl.cg_snap || ent < 0 || ent >= MAX_GENTITIES || !cl.cg_snap->ent_present[ent])
		return 0;
	entity_lerp(&cl.cg_snap->ents[ent], ent, "pos", out);
	return 1;
}

int CL_ServerTime(void) { return cl.server_time; }
const cl_scores_t *CL_Scores(void) { return &cl.scores; }
void CL_RequestScores(void) { CL_AddReliableCommand("score"); }
int CL_ClientNum(void) { return cl.client_num; }
int CL_RealTime(void) { return cl.realtime; }

int CL_ClientTeam(int client)
{
	return cl.snap && client >= 0 && client < MAX_CLIENTS && cl.snap->client_present[client] ? cl.snap->clients[client][0] : 0;
}
const char *CL_ServerAddress(void) { return NET_AdrToString(cl.server); }

int CL_ShowScores(void)
{
	return cl.show_scores || (cl.predicted_valid && cl.predicted.pm_type == 5); // held, or intermission
}

const char *CL_ClientName(int client)
{
	static char name[33];
	if (!cl.snap || client < 0 || client >= MAX_CLIENTS || !cl.snap->client_present[client])
		return "";
	client_name(cl.snap->clients[client], name);
	return name;
}

static void scores_down_f(void) // (0x30013ce0)
{
	if (!cl.show_scores)
		CG_ScoresOpened();
	cl.show_scores = 1;
}

// CG_KEY_EVENT before the binds; fix (1.2): at intermission too (1.1 only with +scores held: the
// end-of-map board couldn't scroll)
int CL_KeyEvent(int key) { return CL_ShowScores() && CG_ScoreboardKey(key); }
static void scores_up_f(void) { cl.show_scores = 0; }

int CL_HudElems(hudelem_wire_t *out, int max)
{
	int n = 0;
	for (int a = 0; cl.snap && a < 2; a++) // each array ends at its first type 0
		for (int i = 0; i < cl.snap->ps.hud_count[a] && i < MAX_HUDELEMS && n < max && cl.snap->ps.hud[a][i].f[1]; i++)
			out[n++] = cl.snap->ps.hud[a][i];
	return n;
}

const char *CL_ConfigString(int i)
{
	return i >= 0 && i < MAX_CONFIGSTRINGS && cl.configstrings[i] ? cl.configstrings[i] : "";
}

// the eye never goes below the origin + 8 (CG_OffsetFirstPersonView 0x30032ae0; skipped with
// eFlags 0xc000, a mounted gun, which returns before it): a spectator (view height 0) sees from 8 up
static void view_floor(float origin[3], float z, int eflags)
{
	if (!(eflags & 0xc000) && origin[2] < z + 8)
		origin[2] = z + 8;
}

// behind the eye, turned to look at a point 512 ahead of it (CG_OffsetThirdPersonView 0x30032540):
// dead, along the yaw the server left in stats[1]; pulled in when something is in the way
// the weapon of the turret we're on (its entity's), 0 when none
int CL_TurretWeapon(void)
{
	static int f_weapon = -1;
	if (f_weapon < 0)
		f_weapon = efield("weapon");
	int ent = cl.predicted.viewlocked_ent;
	if (!cl.cg_snap || !cl.predicted_valid || !(cl.predicted.eflags & EF_MOUNTED) || ent < 0 || ent >= ENTITYNUM_NONE ||
	    !cl.cg_snap->ent_present[ent])
		return 0;
	return cl.cg_snap->ents[ent].f[f_weapon];
}

// CG_CalcFov 0x30032e20: cg_fov (80..160), toward the weapon's adsZoomFov while it goes up (by
// adsZoomInFrac) or down (adsZoomOutFrac), 55 on a mounted gun, 90 at the intermission
float CL_Fov(void)
{
	float fov = Cvar_Get("cg_fov", "80", CVAR_ARCHIVE)->value;
	fov = fov < 80 ? 80 : fov > 160 ? 160 : fov;
	if (!cl.predicted_valid)
		return fov;
	const playerstate_t *ps = &cl.predicted;
	if (ps->pm_type == PM_INTERMISSION)
		return 90;
	float frac = ps->weapon_pos_frac;
	const weapon_info_t *w = ps->weapon > 0 && ps->weapon <= bg_num_weapons ? &bg_weapons[ps->weapon] : NULL;
	if (w && w->aim_down_sight) {
		if (frac == 1)
			fov = w->ads_zoom_fov;
		else if (frac != 0) {
			float part = CG_AdsRising() ? w->ads_zoom_in_frac : w->ads_zoom_out_frac, f = part > 0 ? (frac - (1 - part)) / part : 0;
			if (f > 0)
				fov -= (fov - w->ads_zoom_fov) * f;
		}
	}
	if (ps->eflags & EF_MOUNTED)
		fov = 55;
	return fov;
}

// on a mounted gun (CG 0x30033220): the eye at the turret's tag_player (less the view height the
// first-person offset adds back), looking where the gun points: the turret's base angles plus its
// angles2 pitch/yaw (the original adds angles2 to its view; measured against it, the result is the
// gun's direction; lerped between the snapshots), shaken while it fires (viewlocked 2) in first person
static void turret_view(const playerstate_t *ps, float origin[3], float angles[3])
{
	int ent = ps->viewlocked_ent;
	if (!(ps->eflags & EF_MOUNTED) || !ps->viewlocked || ent < 0 || ent >= ENTITYNUM_NONE || !cl.cg_snap || !cl.cg_snap->ent_present[ent])
		return;
	float tag[3];
	if (!R_EntityTag(ent, 0, "tag_player", tag, NULL)) {
		Com_DPrintf("Turret has no bone: tag_player\n");
		return;
	}
	const entity_wire_t *e = &cl.cg_snap->ents[ent];
	float base[3];
	entity_lerp(e, ent, "apos", base);
	float aim[2];
	turret_aim(ent, aim);
	angles[0] = base[0] + aim[0], angles[1] = base[1] + aim[1];
	if (!third_person() && ps->viewlocked == 2)
		for (int k = 0; k < 2; k++)
			angles[k] += (float)rand() * (2.0f / RAND_MAX) - 1;
	memcpy(origin, tag, 12);
	origin[2] -= ps->view_height_current;
}

static void third_person_view(const playerstate_t *ps, float org[3], float ang[3])
{
	static const float mins[3] = {-4, -4, -4}, maxs[3] = {4, 4, 4};
	org[2] += ps->view_height_current;
	float focus_ang[3] = {ang[0] > 45 ? 45 : ang[0], ang[1], ang[2]}, f[3], focus[3], view[3];
	if (ps->pm_type >= PM_DEAD)
		focus_ang[1] = ang[1] = (float)ps->stats[1];
	BG_AngleVectors(focus_ang, f, NULL, NULL);
	for (int i = 0; i < 3; i++)
		focus[i] = f[i] * 512 + org[i], view[i] = org[i];
	view[2] += 8;
	ang[0] *= 0.5f;
	ang[1] -= Cvar_Get("cg_thirdPersonAngle", "0", CVAR_CHEAT)->value;
	BG_AngleVectors(ang, f, NULL, NULL);
	float range = -Cvar_Get("cg_thirdPersonRange", "120", CVAR_CHEAT)->value;
	for (int i = 0; i < 3; i++)
		view[i] += range * f[i];
	trace_t tr;
	cl_trace(&tr, org, mins, maxs, view, ps->client_num, CONTENTS_SOLID | 0x10, 0);
	if (tr.fraction != 1.0f) {
		memcpy(view, tr.endpos, sizeof view);
		view[2] += (1.0f - tr.fraction) * 32;
		cl_trace(&tr, org, mins, maxs, view, ps->client_num, CONTENTS_SOLID | 0x10, 0);
		memcpy(view, tr.endpos, sizeof view);
	}
	for (int i = 0; i < 3; i++)
		focus[i] -= view[i], org[i] = view[i];
	float dist = sqrtf(focus[0] * focus[0] + focus[1] * focus[1]);
	ang[0] = atan2f(focus[2], dist < 1 ? 1 : dist) * -57.2957763671875f;
}

int CL_GetView(float origin[3], float angles[3], char *map, int map_size)
{
	if (!cl.snap || !cl.configstrings[0])
		return 0;
	predict();
	CG_ShockFrame(CL_SnapPlayerState(), CL_ServerTime()); // (CG_DrawActiveFrame: before the view)
	if (cl.predicted_valid) {
		for (int i = 0; i < 3; i++) {
			origin[i] = cl.predicted.origin[i];
			angles[i] = cl.predicted.viewangles[i];
		}
		turret_view(&cl.predicted, origin, angles);
		if (third_person())
			third_person_view(&cl.predicted, origin, angles);
		else if (cl.predicted.pm_type != PM_INTERMISSION) { // (CG_OffsetFirstPersonView 0x30032ae0)
			CG_DamageKick(&cl.predicted, CL_ServerTime(), angles);
			CG_OffsetFirstPersonView(&cl.predicted, CL_ServerTime(), origin, angles);
		}
		CG_EarthquakeView(origin, angles, CL_ServerTime()); // (after CG_CalcViewValues; not in demos)
		if (!third_person())
			CG_ShockView(angles);
		// the mouse's scale (syscall 0x55): the fov over cg_fov (cg.zoomSensitivity, CG_CalcFov
		// 0x300333b0) times the shock's
		float cg_fov = Cvar_Get("cg_fov", "80", CVAR_ARCHIVE)->value;
		CL_SetSensitivity((cg_fov ? CL_Fov() / cg_fov : 1) * CG_ShockSensitivity());
		SDL_strlcpy(map, Info_ValueForKey(cl.configstrings[0], "mapname"), map_size);
		return 1;
	}
	const int *f = cl.snap->ps.f;
	static const char *o[3] = {"origin[0]", "origin[1]", "origin[2]"}, *a[3] = {"viewangles[0]", "viewangles[1]", "viewangles[2]"};
	for (int i = 0; i < 3; i++) {
		origin[i] = field_float(f, player_fields, PS_FIELDS, o[i]);
		angles[i] = field_float(f, player_fields, PS_FIELDS, a[i]);
	}
	float z = origin[2];
	origin[2] += field_float(f, player_fields, PS_FIELDS, "viewHeightCurrent");
	float ef = field_float(f, player_fields, PS_FIELDS, "eFlags"); // an int: the raw bits
	int eflags;
	memcpy(&eflags, &ef, 4);
	view_floor(origin, z, eflags);
	SDL_strlcpy(map, Info_ValueForKey(cl.configstrings[0], "mapname"), map_size);
	return 1;
}

// CL_ReadyToSendPacket: at most cl_maxpackets move packets a second (15..125)
static int ready_to_send(void)
{
	int max = Cvar_VariableIntegerValue("cl_maxpackets");
	max = max < 15 ? 15 : max > 125 ? 125 : max;
	return !cl.num_out || cl.realtime - cl.out[(cl.num_out - 1) & 31].realtime >= 1000 / max;
}

// where a slow CL_Frame went (main.c's hitch line): ms per step, packets read, the slowest one
static struct {
	double get, parse, http, cmd, send, slowest;
	int packets;
} ft;

void CL_FrameTimes(char *out, size_t size)
{
	snprintf(out, size, "net read %.0f, %d packets parsed %.0f (slowest %.0f), http %.0f, command %.0f, send %.0f", ft.get,
		 ft.packets, ft.parse, ft.slowest, ft.http, ft.cmd, ft.send);
}

void CL_Frame(int msec)
{
	uint8_t pkt[MAX_MSGLEN];
	netadr_t from;
	int n;
	memset(&ft, 0, sizeof ft);
	Uint64 t0 = SDL_GetTicksNS(), t1;
	if (!demo.playing)
		for (;;) {
			n = NET_GetPacket(&from, pkt, sizeof pkt);
			t1 = SDL_GetTicksNS(), ft.get += (t1 - t0) / 1e6, t0 = t1;
			if (n < 0)
				break;
			packet_event(from, pkt, n);
			t1 = SDL_GetTicksNS(), ft.parse += (t1 - t0) / 1e6, ft.packets++;
			ft.slowest = (t1 - t0) / 1e6 > ft.slowest ? (t1 - t0) / 1e6 : ft.slowest, t0 = t1;
		}
	CL_DownloadFrame();
	t1 = SDL_GetTicksNS(), ft.http = (t1 - t0) / 1e6, t0 = t1;
	if (cl.state == CA_DISCONNECTED && !UI_Active() && !SV_Running() && R_Active() && !View_FreeCamera()) { // (0x411296) no menu left open
		S_StopSounds(0);						     // while disconnected: the main menu
		main_menu();
	}

	// cl_avidemo (CL_Frame 0x4112f1): in a game, or anywhere with cl_forceavidemo, a silent
	// screenshot each frame and the frame then 1000 / cl_avidemo ms of time (times timescale)
	static cvar_t *avidemo, *forceavi, *freeze;
	if (!avidemo)
		avidemo = Cvar_Get("cl_avidemo", "0", 0), forceavi = Cvar_Get("cl_forceavidemo", "0", 0),
		freeze = Cvar_Get("cl_freezeDemo", "0", CVAR_TEMP);
	if (avidemo->integer && msec) {
		if ((cl.state == CA_PRIMED && cl.snap) || forceavi->integer) // in a game (the original: CA_ACTIVE)
			Cbuf_AddText("screenshot silent\n");
		msec = (int)(1000.0 / avidemo->integer * (double)Cvar_VariableValue("timescale"));
		if (!msec)
			msec = 1;
	}
	cl.realtime += msec;
	int old_time = cl.server_time;
	// CL_SetCGameTime 0x404d60: cl_timeNudge (-30..30 ms) moves the clock (commands' times too);
	// a playing demo with cl_freezeDemo holds its time (0x404e4d: frame by frame stepping)
	int nudge = Cvar_VariableIntegerValue("cl_timeNudge");
	nudge = nudge < -30 ? -30 : nudge > 30 ? 30 : nudge;
	if (demo.playing && freeze->integer)
		;
	else if (cl.time_set)
		cl.server_time = cl.realtime + cl.time_delta - nudge;
	else
		cl.server_time += msec;
	// the time never flows backwards (CL_SetCGameTime) but on a reset (a new map, way off)
	if (cl.server_time < old_time && old_time - cl.server_time < 500)
		cl.server_time = old_time;
	// checked every frame as Q3's CL_SetCGameTime: the time settles a snapshot behind the newest,
	// between the two the entities are interpolated from
	if (cl.snap && cl.realtime + cl.time_delta >= cl.snap->server_time - 5) // without the nudge
		cl.extrapolated = 1;
	net_debug(msec);
	if (demo.playing) { // a demo drives itself from the file; no commands, no packets
		CL_DemoFrame();
		CL_ProcessSnapshots();
		return;
	}
	CL_ProcessSnapshots(); // the cgame's frame (CG_DrawActiveFrame), before the view and its prediction
	cl.resend_ms -= msec;
	cl.keepalive_ms -= msec;
	CL_CheckUserinfo();
	t0 = SDL_GetTicksNS();
	if (cl.state >= CA_PRIMED)
		create_cmd();
	t1 = SDL_GetTicksNS(), ft.cmd = (t1 - t0) / 1e6, t0 = t1;
	if (waiting_menu >= 0 && !UI_Active() && cl.state >= CA_PRIMED) { // the UI closed: the server's menu
		int n = waiting_menu;
		waiting_menu = -1;
		open_script_menu(n);
	}
	if (cl.state == CA_CHALLENGING && cl.resend_ms <= 0) {
		NET_OutOfBandPrint(cl.server, "getchallenge");
		cl.resend_ms = 3000, cl.connect_packets++;
	} else if (cl.state == CA_CONNECTING && cl.resend_ms <= 0) {
		send_connect();
		cl.resend_ms = 3000, cl.connect_packets++;
	} else if (cl.state >= CA_CONNECTED && (cl.keepalive_ms <= 0 || (cl.cmd_number > cl.sent_cmd_number && ready_to_send()))) {
		send_message(); // the new command in the frame it was made, a keepalive at least every 50 ms
		cl.keepalive_ms = 50;
	}
	ft.send = (SDL_GetTicksNS() - t0) / 1e6;
}

// the cgame's snapshots (CG_ProcessSnapshots): each received one in order becomes the next
// (CG_SetNextSnap 0x3002fc80: its pre-events), then the shown one once the time reaches it
// (CG_TransitionSnapshot 0x3002faa0: its events; a followed player's or a demo's damage feedback)
static const snapshot_t *snap_after(const snapshot_t *s)
{
	for (int n = s->message_num + 1; n <= cl.snap->message_num; n++) {
		const snapshot_t *t = &cl.snapshots[n & (PACKET_BACKUP - 1)];
		if (t->valid && t->message_num == n && t->server_time > s->server_time)
			return t;
	}
	return NULL;
}

void CL_ProcessSnapshots(void)
{
	if (!cl.snap)
		return;
	if (cl.cg_snap && (cl.cg_snap->message_num != cl.cg_num || cl.cg_snap->message_num < cl.snap->message_num - PACKET_BACKUP + 1))
		cl.cg_snap = cl.cg_next = NULL; // fell out of the ring: from the newest (CG_ReadNextSnapshot skips them)
	if (!cl.cg_snap) { // CG_SetInitialSnapshot: shown at once, with its events
		cl.cg_snap = cl.snap, cl.cg_next = NULL, cl.cg_num = cl.snap->message_num;
		CG_ResetEntities(cl.cg_snap, NULL);
		entity_events(cl.cg_snap, NULL, 0);
	}
	for (;;) {
		if (!cl.cg_next) {
			if (!(cl.cg_next = (snapshot_t *)snap_after(cl.cg_snap)))
				break;
			CG_ResetEntities(cl.cg_next, cl.cg_snap);
			entity_events(cl.cg_next, cl.cg_snap, 1);
		}
		if (cl.server_time < cl.cg_next->server_time)
			break;
		entity_events(cl.cg_next, cl.cg_snap, 0);
		if (cl.cg_next->ps.f[PS_PM_FLAGS] & PMF_FOLLOW || demo.playing)
			damage_events(cl.cg_next, cl.cg_snap);
		cl.cg_snap = cl.cg_next, cl.cg_next = NULL, cl.cg_num = cl.cg_snap->message_num;
	}
}

// ---- the CD key: <fs_homepath or fs_basepath>/main/codkey, 16 characters then a 4 hex digit
// checksum (CL_ReadCDKey 0x436930, CL_WriteCDKey 0x436bc0). Kept for the UI's CD key menu only:
// our client sends it nowhere (stock 1.1 servers don't ask)
static char cdkey[17], cdkey_sum[5];

// CL_CDKeyValidate 0x414260: the 16 characters' 16-bit checksum (polynomial 0x14002, signed
// chars) as %04x against sum (none: any key passes)
int CL_CDKeyValidate(const char *key, const char *sum)
{
	unsigned c = 0;
	for (int i = 0; i < 16 && key[i]; i++) {
		c ^= (unsigned)(int)(signed char)key[i];
		for (int b = 0; b < 8; b++)
			c = (c & 1 ? c ^ 0x14002 : c) >> 1;
	}
	char s[16];
	snprintf(s, sizeof s, "%04x", c);
	return !sum || !Q_stricmp(s, sum);
}

static const char *cdkey_path(const char *base)
{
	static char path[1100];
	snprintf(path, sizeof path, "%s/main/codkey", Cvar_VariableString(base));
	return path;
}

static void read_cdkey(void)
{
	memcpy(cdkey, "                ", 17);
	memcpy(cdkey_sum, "    ", 5);
	char buf[20];
	SDL_IOStream *f = SDL_IOFromFile(cdkey_path("fs_homepath"), "rb"); // (FS_SV_FOpenFileRead: home, then base)
	if (!f)
		f = SDL_IOFromFile(cdkey_path("fs_basepath"), "rb");
	if (!f)
		return;
	size_t n = SDL_ReadIO(f, buf, sizeof buf);
	SDL_CloseIO(f);
	if (n < 16)
		return;
	char key[17] = {0}, sum[5] = {0};
	memcpy(key, buf, 16);
	memcpy(sum, buf + 16, n >= 20 ? 4 : n - 16);
	if (CL_CDKeyValidate(key, sum[0] ? sum : NULL)) // (the original passes the checksum as read)
		memcpy(cdkey, key, 17), memcpy(cdkey_sum, sum, 5);
}

void CL_GetCDKey(char key[17], char sum[5]) { memcpy(key, cdkey, 17), memcpy(sum, cdkey_sum, 5); }

// CL_SetCDKey (UI 0x418207): kept and written upper-cased, if it validates
void CL_SetCDKey(const char *key, const char *sum)
{
	char k[17] = {0}, s[5] = {0};
	SDL_strlcpy(k, key, sizeof k);
	SDL_strlcpy(s, sum, sizeof s);
	for (char *c = k; *c; c++)
		*c = (char)SDL_toupper((unsigned char)*c);
	for (char *c = s; *c; c++)
		*c = (char)SDL_toupper((unsigned char)*c);
	memcpy(cdkey, k, 17), memcpy(cdkey_sum, s, 5);
	if (!CL_CDKeyValidate(k, s))
		return;
	SDL_IOStream *f = FS_HomeOpenWrite("main/codkey");
	if (!f) {
		Com_Printf("Couldn't write %s.\n", "main");
		return;
	}
	SDL_WriteIO(f, k, 16);
	SDL_WriteIO(f, s, 4);
	SDL_IOprintf(f, "\r\n// generated by CoD, do not modify\r\n// Do not give this file to ANYONE.\r\n"
			"// Infinity Ward and Activision will NOT ask you to send this file to them.\r\n");
	SDL_CloseIO(f);
}

void CL_Init(void)
{
	read_cdkey();
	Con_Init();
	Loc_Init();
	// com_cl_running: a client in this process (a dedicated original never starts one); its server
	// then flood-protects nobody (0x4551ba)
	Cvar_Get("cl_running", "0", CVAR_ROM);
	if (!Cvar_VariableIntegerValue("dedicated"))
		Cvar_Set2("cl_running", "1", 1);
	Cvar_Get("name", "Unknown Soldier", CVAR_ARCHIVE | CVAR_USERINFO); // CL_Init 0x411e60
	Cvar_Get("rate", "25000", CVAR_ARCHIVE | CVAR_USERINFO); // the original 5000 (ISDN); the menu's LAN/Cable/xDSL
	Cvar_Get("snaps", "20", CVAR_ARCHIVE | CVAR_USERINFO);
	Cvar_Get("cl_allowDownload", "0", CVAR_ARCHIVE);
	Cvar_Get("cl_wwwDownload", "1", CVAR_ARCHIVE); // ext: HTTP from servers with sv_wwwBaseURL
	Cmd_AddCommand("connect", CL_Connect_f);
	Cmd_AddCommand("disconnect", CL_Disconnect_f);
	CL_DemoInit();
	Cmd_AddCommand("startSingleplayer", CL_StartSingleplayer_f);
	Cmd_AddCommand("cmd", CL_ForwardToServer_f);
	Cmd_Forward = forward_command;
	Cmd_AddCommand("snapinfo", CL_SnapInfo_f);
	Cmd_AddCommand("gamestate_dump", CL_GamestateDump_f);
	Cmd_AddCommand("snapshot_dump", CL_SnapshotDump_f);
	Cmd_AddCommand("snapshot_log", CL_SnapshotLog_f);
	Cmd_AddCommand("fxinfo", fxinfo_f);
	Cmd_AddCommand("+scores", scores_down_f);
	Cmd_AddCommand("-scores", scores_up_f);
	Cmd_AddCommand("weaponslot", CL_WeaponSlot_f);
	Cmd_AddCommand("weapalt", CL_WeapAlt_f);
	Cmd_AddCommand("weapnext", CL_WeapNext_f);
	Cmd_AddCommand("weapprev", CL_WeapPrev_f);
	Cvar_Get("cl_ingame", "0", CVAR_ROM); // CL_Init: the main menu shows Join Game by it
	Cvar_Get("cl_timeNudge", "0", CVAR_TEMP);
	Cvar_Get("com_errorMessage", "", CVAR_ROM); // (0x435a40)
	Cvar_Get("cl_maxpackets", "125", CVAR_ARCHIVE); // the original's 30 sends a move every ~33 ms
	Cvar_Get("cl_packetdup", "1", CVAR_ARCHIVE);
	Cvar_Get("cl_team", "", 0);
	Cvar_Get("cl_weapon", "", 0);
	CL_InitInput();
	LAN_Init();
	S_SetEntityQuery(sound_entity);
	const char *log = Cvar_Get("cl_movelog", "", CVAR_INIT)->string;
	if (*log && !(movelog = SDL_IOFromFile(log, "w")))
		Com_Printf("cl_movelog: can't write %s\n", log);
}
