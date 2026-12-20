// libcod1 engine: a client that plays by itself (cl_bot 1), to put real players on a server for
// tests: it wanders (turns at walls, jumps when stuck), aims at and shoots the nearest enemy it
// can see, and clicks itself back in when dead. Its usercmds go through the normal client, so
// the server sees ordinary player traffic (pmove, prediction, damage, rounds).
// ponytail: no navigation (no paths, no waypoints), no grenades or weapon switching.
#include "cm.h"
#include "common.h"
#include "net.h"
#include <math.h>
#include <string.h>

static struct {
	unsigned rng;
	float yaw, pitch;
	int next_turn, check_time, fire;
	float check_origin[3];
} bot;

static unsigned rnd(void) { return bot.rng = bot.rng * 1103515245 + 12345, bot.rng >> 16 & 0x7fff; }

static float angle_to(float target, float current, float max_step)
{
	float d = fmodf(target - current + 540.0f, 360.0f) - 180.0f;
	return current + (d > max_step ? max_step : d < -max_step ? -max_step : d);
}

void CL_BotCmd(usercmd_t *c)
{
	static const float zero[3];
	int team;
	const playerstate_t *ps = CL_Self(&team);
	if (!bot.rng) // each bot its own sequence: seeded by its name
		for (const char *p = Cvar_VariableString("name"); *p || !bot.rng; p += *p != 0)
			bot.rng = bot.rng * 31 + (unsigned char)*p + 1;
	memset(c->angles, 0, sizeof c->angles);
	c->forward = c->right = c->up = 0;
	c->buttons = c->wbuttons = 0;
	if (!ps || ps->pm_type >= PM_SPECTATOR) { // dead, spectating or between rounds: click to spawn
		c->buttons = bot.fire++ & 8 ? BUTTON_ATTACK | BUTTON_USE : 0; // dm/tdm respawn waits for use
		return;
	}
	float eye[3] = {ps->origin[0], ps->origin[1], ps->origin[2] + ps->view_height_current};

	// the nearest enemy in sight (any other player when teams are off)
	cl_player_t players[64];
	int n = CL_Players(players, 64), target = -1;
	float best = 1e30f, aim[3] = {0, 0, 0};
	for (int i = 0; i < n; i++) {
		if (team && players[i].team == team)
			continue;
		float chest[3] = {players[i].origin[0], players[i].origin[1], players[i].origin[2] + 40};
		float d = 0;
		for (int k = 0; k < 3; k++)
			d += (chest[k] - eye[k]) * (chest[k] - eye[k]);
		if (d < best && !CM_BoxSightTrace(0, eye, chest, zero, zero, 0, CONTENTS_SOLID, 0))
			best = d, target = i, memcpy(aim, chest, sizeof aim);
	}

	if (target >= 0) { // turn toward it, fire (press and release: semi-automatics) when on it
		float d[3] = {aim[0] - eye[0], aim[1] - eye[1], aim[2] - eye[2]};
		float yaw = atan2f(d[1], d[0]) * (180 / (float)M_PI);
		float pitch = -atan2f(d[2], sqrtf(d[0] * d[0] + d[1] * d[1])) * (180 / (float)M_PI);
		bot.yaw = angle_to(yaw, bot.yaw, 12);
		bot.pitch = angle_to(pitch, bot.pitch, 12);
		if (fabsf(fmodf(yaw - bot.yaw + 540.0f, 360.0f) - 180.0f) < 4)
			c->buttons = bot.fire++ & 1 ? BUTTON_ATTACK : 0;
		c->right = rnd() & 64 ? 127 : -127; // strafe a little
	} else { // wander: run forward, turn at walls and now and then
		bot.pitch = angle_to(0, bot.pitch, 5);
		c->forward = 127;
		float yr = bot.yaw * ((float)M_PI / 180), ahead[3], from[3];
		for (int k = 0; k < 3; k++)
			from[k] = ps->origin[k] + (k == 2 ? 18 : 0); // above steps
		ahead[0] = from[0] + cosf(yr) * 64, ahead[1] = from[1] + sinf(yr) * 64, ahead[2] = from[2];
		trace_t tr;
		CM_BoxTrace(&tr, from, ahead, ps->mins, ps->maxs, 0, MASK_PLAYERSOLID, 1);
		if (tr.fraction < 1 || ps->command_time > bot.next_turn) {
			bot.yaw += tr.fraction < 1 ? 90 + rnd() % 180 : (float)(rnd() % 120) - 60;
			bot.next_turn = ps->command_time + 2000 + rnd() % 3000;
		}
	}
	if (ps->command_time > bot.check_time + 1000) { // stuck: jump and turn around
		float dx = ps->origin[0] - bot.check_origin[0], dy = ps->origin[1] - bot.check_origin[1];
		if (target < 0 && dx * dx + dy * dy < 16 * 16) {
			c->up = 127;
			bot.yaw += 180;
		}
		bot.check_time = ps->command_time;
		memcpy(bot.check_origin, ps->origin, sizeof bot.check_origin);
	}
	bot.yaw = fmodf(bot.yaw + 360.0f, 360.0f);
	// the server adds delta_angles to what we send
	c->angles[0] = (ANGLE2SHORT(bot.pitch) - ps->delta_angles[0]) & 65535;
	c->angles[1] = (ANGLE2SHORT(bot.yaw) - ps->delta_angles[1]) & 65535;
}
