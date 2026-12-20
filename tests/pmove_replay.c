// pmove parity: replays a cl_movelog capture (our client on an original 1.1 server) through our
// Pmove + collision. For each playerstate the server sent, start from the previous one and run
// the command the server applied, then compare origin/velocity/flags with what it sent.
// The server applies the first command that arrives in a frame, with its time clamped to the
// frame (later ones in the same frame are dropped), and the log doesn't say which one that was:
// each command sent in the window is tried and the best match kept.
// usage: pmove_replay <movelog> <map.bsp path in the game data> [min bit-exact steps, default all]
// TDEBUG=<command time> prints every trace of that step.
#include "../engine/bg.h"
#include "../engine/cm.h"
#include "../engine/common.h"
#include "../engine/msg.h"
#include "../engine/netfields.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define PS_FIELDS 103
#define MAX_EVENTS 8192

typedef struct {
	int is_ps, has_ammo;
	int f[PS_FIELDS], ammo[64], clip[64];
	usercmd_t cmd;
} event_t;

static event_t ev[MAX_EVENTS];
static int nev;

static int trace_debug;
static void trace(trace_t *tr, const float start[3], const float mins[3], const float maxs[3], const float end[3],
		  int pass, int mask)
{
	(void)pass;
	CM_BoxTrace(tr, start, end, mins, maxs, 0, mask, 1);
	tr->entity_num = tr->fraction == 1.0f ? ENTITYNUM_NONE : ENTITYNUM_WORLD;
	if (getenv("TALL")) { // raw bits, to line up with tests/probe_trace.gdb (tests/probe_compare.py)
		uint32_t f;
		memcpy(&f, &tr->fraction, 4);
		const uint32_t *a = (const uint32_t *)start, *b = (const uint32_t *)end, *e = (const uint32_t *)tr->endpos,
			       *n = (const uint32_t *)tr->normal;
		printf("T %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x\n", a[0], a[1], a[2], b[0], b[1], b[2],
		       f, e[0], e[1], e[2], n[0], n[1], n[2]);
	}
	if (trace_debug && getenv("TBITS")) { // inputs for tests/probe_inject.gdb
		const uint32_t *a = (const uint32_t *)start, *b = (const uint32_t *)end, *lo = (const uint32_t *)mins,
			       *hi = (const uint32_t *)maxs;
		printf("I 0x%08x 0x%08x 0x%08x 0x%08x 0x%08x 0x%08x 0x%08x 0x%08x 0x%08x 0x%08x 0x%08x 0x%08x\n", a[0], a[1], a[2],
		       b[0], b[1], b[2], lo[0], lo[1], lo[2], hi[0], hi[1], hi[2]);
	}
	if (trace_debug)
		printf("  trace %.3f %.3f %.3f -> %.3f %.3f %.3f h%g: frac %.6f n %.4f %.4f %.4f mat %d ss%d\n", start[0], start[1],
		       start[2], end[0], end[1], end[2], maxs[2], tr->fraction, tr->normal[0], tr->normal[1], tr->normal[2],
		       tr->material, tr->startsolid);
}

static int point_contents(const float p[3], int pass, int mask)
{
	(void)pass;
	return CM_PointContents(p, 0) & mask;
}

static void wire_to_ps(const event_t *v, playerstate_t *ps)
{
	memset(ps, 0, sizeof *ps);
	for (int i = 0; i < PS_FIELDS; i++)
		if (player_fields[i].offset + 4 <= (int)sizeof *ps)
			memcpy((char *)ps + player_fields[i].offset, &v->f[i], 4);
	memcpy(ps->ammo, v->ammo, sizeof ps->ammo);
	memcpy(ps->ammoclip, v->clip, sizeof ps->ammoclip);
}

static int want_flags(const event_t *v)
{
	playerstate_t ps;
	wire_to_ps(v, &ps);
	return ps.pm_flags;
}

// the weapon side of the playerstate: state, timers, ammo, spread, ADS, owned weapons, slots
static int weapon_same(const playerstate_t *a, const playerstate_t *b)
{
	return a->weapon == b->weapon && a->weapon_state == b->weapon_state && a->weapon_time == b->weapon_time &&
	       a->weapon_delay == b->weapon_delay && a->pm_flags == b->pm_flags &&
	       a->aim_spread_scale == b->aim_spread_scale && a->weapon_pos_frac == b->weapon_pos_frac &&
	       a->weap_anim == b->weap_anim && !memcmp(a->ammo, b->ammo, sizeof a->ammo) &&
	       !memcmp(a->ammoclip, b->ammoclip, sizeof a->ammoclip) && !memcmp(a->weapon_rechamber, b->weapon_rechamber, 8) &&
	       !memcmp(a->weapons, b->weapons, sizeof a->weapons) && !memcmp(a->weaponslots, b->weaponslots, sizeof a->weaponslots);
}

// distance of our result from the server's
static float error(const playerstate_t *a, const playerstate_t *b)
{
	float e = 0;
	for (int i = 0; i < 3; i++)
		e += fabsf(a->origin[i] - b->origin[i]) + fabsf(a->velocity[i] - b->velocity[i]) * 0.01f;
	return e + (a->ground_entity_num != b->ground_entity_num) + ((a->pm_flags ^ b->pm_flags) & 0xff ? 1 : 0);
}

static void run(playerstate_t *ps, const usercmd_t *cmd, const usercmd_t *old, int time)
{
	pmove_t pm = {.ps = ps, .cmd = *cmd, .oldcmd = *old, .tracemask = MASK_PLAYERSOLID};
	pm.cmd.server_time = time;
	pm.trace = trace;
	pm.pointcontents = point_contents;
	trace_debug = getenv("TDEBUG") && time == atoi(getenv("TDEBUG"));
	Pmove(&pm);
	if (trace_debug || getenv("ZDEBUG"))
		printf("  after cmd %d: origin %a %a %a vel %a %a %a fl %x pm_time %d\n", time, ps->origin[0], ps->origin[1],
		       ps->origin[2], ps->velocity[0], ps->velocity[1], ps->velocity[2], ps->pm_flags, ps->pm_time);
	trace_debug = 0;
}

int main(int argc, char **argv)
{
	if (argc < 3) {
		fprintf(stderr, "usage: %s <movelog> <maps/mp/x.bsp>\n", argv[0]);
		return 2;
	}
	char dir[1024];
	const char *e = getenv("LIBCOD1_MP11");
	snprintf(dir, sizeof dir, "%s", e ? e : "");
	if (!e)
		snprintf(dir, sizeof dir, "%s/Downloads/Call of Duty - R", getenv("HOME"));
	if (access(dir, F_OK)) {
		printf("pmove_replay: skipped, no %s\n", dir);
		return 0;
	}
	Cvar_Init();
	Cmd_Init();
	Cvar_Get("fs_basepath", dir, CVAR_INIT);
	FS_Init();
	if (!CM_LoadMap(argv[2]))
		return 1;

	FILE *f = fopen(argv[1], "r");
	if (!f) {
		perror(argv[1]);
		return 1;
	}
	static char line[16384];
	while (fgets(line, sizeof line, f) && nev < MAX_EVENTS) {
		event_t *v = &ev[nev];
		char *p = line + 3;
		if (!strncmp(line, "cvar ", 5)) { // the server's bg_* cvars, as the client got them
			line[strcspn(line, "\n")] = 0;
			char *name = line + 5, *value = strchr(name, ' ');
			if (value) {
				*value++ = 0;
				Cvar_Set2(name, value, 1);
			}
		} else if (!strncmp(line, "weapons ", 8)) {
			line[strcspn(line, "\n")] = 0;
			BG_SetupWeapons(line + 8);
		} else if (!strncmp(line, "ps ", 3)) {
			v->is_ps = 1;
			strtol(p, &p, 10); // snapshot time
			for (int i = 0; i < PS_FIELDS; i++)
				v->f[i] = strtol(p, &p, 10);
			char *q = p;
			for (int i = 0; i < 64; i++)
				v->ammo[i] = strtol(p, &p, 10);
			for (int i = 0; i < 64; i++)
				v->clip[i] = strtol(p, &p, 10);
			v->has_ammo = p != q;
			nev++;
		} else if (!strncmp(line, "cmd ", 4)) {
			int x[10];
			p = line + 4;
			for (int i = 0; i < 10; i++)
				x[i] = strtol(p, &p, 10);
			v->cmd = (usercmd_t){.server_time = x[0], .buttons = x[1], .wbuttons = x[2], .weapon = x[3],
					     .angles = {x[4], x[5], x[6]}, .forward = x[7], .right = x[8], .up = x[9]};
			nev++;
		}
	}
	fclose(f);

	int first_ps = -1, steps = 0, exact = 0, close = 0, prev = -1, weapon_checks = 0, weapon_exact = 0, prone_checks = 0, prone_exact = 0, vh_exact = 0, verbose = getenv("VERBOSE") != NULL;
	usercmd_t applied = {0};
	float worst = 0;
	for (int i = 0; i < nev; i++) {
		if (!ev[i].is_ps)
			continue;
		if (ev[i].f[74] != PM_NORMAL || want_flags(&ev[i]) & PMF_FOLLOW) { // spectating before the spawn, or following someone after a death
			if (prev >= 0)
				first_ps = -1; // the next own playerstate starts over like a spawn
			prev = -1;
			continue;
		}
		if (first_ps < 0)
			first_ps = i;
		if (prev < 0 || ev[i].f[0] == ev[prev].f[0]) {
			prev = i;
			continue;
		}
		if (ev[prev].f[0] == ev[first_ps].f[0] || // first step after the spawn: our commands from before it (weapon 0) may or may not have run
		    (want_flags(&ev[i]) & PMF_TIME_KNOCKBACK && !(want_flags(&ev[prev]) & PMF_TIME_KNOCKBACK))) { // damage knockback: game code, not pmove
			prev = i;
			continue;
		}
		playerstate_t want, got, best = {0};
		wire_to_ps(&ev[i], &want);
		float best_err = INFINITY;
		usercmd_t best_cmd = applied;
		// candidates: every command sent since the previous playerstate, and the one before
		int first = prev;
		while (first > 0 && ev[first].is_ps)
			first--;
		// a command per client frame (newer captures): the server ran every one in this window.
		// Two windows: from the previous playerstate on, and also the commands sent before it
		// arrived (newer than its commandTime; bots send while snapshots are in flight); the
		// better one wins (older captures had commands the server dropped)
		int wide = prev;
		while (wide > 0 && (ev[wide - 1].is_ps || ev[wide - 1].cmd.server_time > ev[prev].f[0]))
			wide--;
		for (int w = 0; w < 2; w++) {
			int seq[512], m = 0, t = ev[prev].f[0];
			for (int c = w ? wide : first; c < i && m < 512; c++)
				if (!ev[c].is_ps && ev[c].cmd.server_time > t && ev[c].cmd.server_time <= want.command_time) {
					seq[m++] = c;
					t = ev[c].cmd.server_time;
				}
			if (!m || t != want.command_time)
				continue;
			wire_to_ps(&ev[prev], &got);
			usercmd_t old = applied;
			for (int k = 0; k < m; k++) {
				run(&got, &ev[seq[k]].cmd, &old, ev[seq[k]].cmd.server_time);
				old = ev[seq[k]].cmd;
			}
			float err = error(&got, &want) + (ev[i].has_ammo && !weapon_same(&got, &want));
			if (err < best_err)
				best_err = err, best = got, best_cmd = old;
		}
		for (int c = first; c < i && best_err > 0; c++) { // else one of the commands alone (older captures)
			if (ev[c].is_ps)
				continue;
			wire_to_ps(&ev[prev], &got);
			run(&got, &ev[c].cmd, &applied, ev[i].f[0]);
			float err = error(&got, &want) + (ev[i].has_ammo && !weapon_same(&got, &want));
			if (err < best_err) {
				best_err = err;
				best = got;
				best_cmd = ev[c].cmd;
			}
		}
		if (best_err == INFINITY) { // no command in the window: the last one again
			wire_to_ps(&ev[prev], &best);
			run(&best, &applied, &applied, ev[i].f[0]);
			best_err = error(&best, &want);
		}
		applied = best_cmd;
		steps++;
		int same = !memcmp(best.origin, want.origin, 12) && !memcmp(best.velocity, want.velocity, 12);
		vh_exact += best.view_height_current == want.view_height_current;
		if (best.view_height_current != want.view_height_current && getenv("VH"))
			printf("VH t=%d ours %.4f server %.4f target %d/%d\n", want.command_time, best.view_height_current, want.view_height_current, best.view_height_target, want.view_height_target);
		if (ev[i].has_ammo) { // weapon capture: the weapon side must match too
			int ws = weapon_same(&best, &want);
			weapon_checks++;
			weapon_exact += ws;
			if (!ws && (verbose || weapon_exact + 5 > weapon_checks))
				printf("WEAP t=%d cmd b%d wb%d: ours w%d st%d time %d delay %d fl%x spread %a pos %g anim %x clip %d "
				       "ammo %d | server w%d st%d time %d delay %d fl%x spread %a pos %g anim %x clip %d ammo %d\n",
				       want.command_time, best_cmd.buttons, best_cmd.wbuttons, best.weapon, best.weapon_state,
				       best.weapon_time, best.weapon_delay, best.pm_flags, best.aim_spread_scale,
				       best.weapon_pos_frac, best.weap_anim, best.ammoclip[bg_weapons[best.weapon].clip_index],
				       best.ammo[bg_weapons[best.weapon].ammo_index], want.weapon, want.weapon_state,
				       want.weapon_time, want.weapon_delay, want.pm_flags, want.aim_spread_scale,
				       want.weapon_pos_frac, want.weap_anim, want.ammoclip[bg_weapons[want.weapon].clip_index],
				       want.ammo[bg_weapons[want.weapon].ammo_index]);
			if (!ws && verbose)
				printf("     weapons %08x%08x slots %02x %02x %02x %02x %02x | server weapons %08x%08x slots %02x %02x %02x %02x %02x\n",
				       best.weapons[1], best.weapons[0], best.weaponslots[1], best.weaponslots[2], best.weaponslots[3],
				       best.weaponslots[4], best.weaponslots[5], want.weapons[1], want.weapons[0], want.weaponslots[1],
				       want.weaponslots[2], want.weaponslots[3], want.weaponslots[4], want.weaponslots[5]);
			for (int k = 0; !ws && verbose && k < 64; k++)
				if (best.ammo[k] != want.ammo[k] || best.ammoclip[k] != want.ammoclip[k])
					printf("     ammo[%d] %d clip %d | server %d clip %d\n", k, best.ammo[k], best.ammoclip[k], want.ammo[k], want.ammoclip[k]);
			if (!ws && verbose && memcmp(best.weapon_rechamber, want.weapon_rechamber, 8))
				printf("     rechamber %08x %08x | server %08x %08x\n", best.weapon_rechamber[0], best.weapon_rechamber[1],
				       want.weapon_rechamber[0], want.weapon_rechamber[1]);
			same &= ws;
		}
		if (want.eflags & 0x40 || want.prone_direction != 0) { // prone (EF_PRONE): the prone outputs too
			prone_checks++;
			int ps_ = best.prone_direction == want.prone_direction && best.prone_direction_pitch == want.prone_direction_pitch &&
				  best.prone_torso_pitch == want.prone_torso_pitch && best.torso_height == want.torso_height &&
				  best.torso_pitch == want.torso_pitch && best.waist_pitch == want.waist_pitch;
			prone_exact += ps_;
			if (!ps_ && verbose)
				printf("PRONE t=%d: ours dir %a pitch %a torso %a height %a pitch %a waist %a | server %a %a %a %a %a %a\n",
				       want.command_time, best.prone_direction, best.prone_direction_pitch, best.prone_torso_pitch,
				       best.torso_height, best.torso_pitch, best.waist_pitch, want.prone_direction,
				       want.prone_direction_pitch, want.prone_torso_pitch, want.torso_height, want.torso_pitch, want.waist_pitch);
		}
		exact += same;
		close += best_err < 0.01f;
		if (best_err > worst)
			worst = best_err;
		if (verbose || (!same && best_err >= 0.01f))
			printf("%s t=%d cmd f%d r%d u%d wb%d: origin %.3f %.3f %.3f vel %.1f %.1f %.1f g%d fl%x vh%.1f | "
			       "server %.3f %.3f %.3f vel %.1f %.1f %.1f g%d fl%x vh%.1f\n",
			       same ? "ok  " : "DIFF", want.command_time, best_cmd.forward, best_cmd.right, best_cmd.up,
			       best_cmd.wbuttons, best.origin[0], best.origin[1], best.origin[2], best.velocity[0],
			       best.velocity[1], best.velocity[2], best.ground_entity_num, best.pm_flags,
			       best.view_height_current, want.origin[0], want.origin[1], want.origin[2], want.velocity[0],
			       want.velocity[1], want.velocity[2], want.ground_entity_num, want.pm_flags,
			       want.view_height_current);
		if (!same && getenv("ANGLES"))
			printf("     angles ours %.4f %.4f delta %d %d | server %.4f %.4f delta %d %d; cmd angles %d %d\n",
			       best.viewangles[0], best.viewangles[1], best.delta_angles[0], best.delta_angles[1],
			       want.viewangles[0], want.viewangles[1], want.delta_angles[0], want.delta_angles[1],
			       best_cmd.angles[0], best_cmd.angles[1]);
		if (!same && getenv("BITS")) {
			const uint32_t *a = (const uint32_t *)best.origin, *b = (const uint32_t *)want.origin;
			printf("     bits ours %08x %08x %08x %08x %08x %08x server %08x %08x %08x %08x %08x %08x\n", a[0], a[1],
			       a[2], a[3], a[4], a[5], b[0], b[1], b[2], b[3], b[4], b[5]);
		}
		prev = i;
	}
	printf("pmove replay: %d steps, %d bit-exact, %d within 0.01, worst %.3f", steps, exact, close, worst);
	if (prone_checks)
		printf(", prone %d/%d", prone_exact, prone_checks);
	printf(", view height %d/%d", vh_exact, steps);
	if (weapon_checks)
		printf(", weapon state %d/%d exact", weapon_exact, weapon_checks);
	printf("\n");
	// parity means bit-exact; a lower bar guards known gaps (teleports, the game's own changes: damage
	// feedback's spread), for the weapon state as well; the view height (the eye) always
	int need = argc > 3 ? atoi(argv[3]) : steps, allow = steps - need;
	return exact < need || weapon_exact + allow < weapon_checks || vh_exact < steps;
}
