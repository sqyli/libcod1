// collision checks on a map from the game data:
//   cm_check gen <map.bsp> [n]: n point traces (bullets) as tests/probe_inject.gdb input ("I" lines)
//   cm_check cmp <map.bsp> <server results>: our point traces against the original server's
//     ("R" lines of probe_inject.gdb: start, end, fraction, endpos, normal as raw bits); all must match
//   cm_check sight <map.bsp> [n]: sight traces against full traces of the same lines
// The lines run near the ground, where the curves and terrain are.
#include "../engine/cm.h"
#include "../engine/common.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static float mins[3], maxs[3];
static const float zero[3];

static float rnd(float lo, float hi) { return lo + (hi - lo) * (float)rand() / (float)RAND_MAX; }

// a line near the ground where the curves and terrain are: the floor under a random point, then
// a vertical, a slanted or a level line through the space above it
static void line(int i, float s[3], float e[3])
{
	trace_t tr;
	float g[3];
	do {
		float top[3] = {rnd(mins[0], maxs[0]), rnd(mins[1], maxs[1]), rnd(mins[2], maxs[2])};
		float down[3] = {top[0], top[1], mins[2]};
		CM_BoxTrace(&tr, top, down, zero, zero, 0, MASK_PLAYERSOLID, 0);
		memcpy(g, tr.endpos, 12);
	} while (tr.startsolid || tr.fraction == 1.0f);
	float dx = rnd(-256, 256), dy = rnd(-256, 256), h = rnd(8, 128);
	switch (i % 3) {
	case 0:
		dx = dy = 0;
		// fall through
	case 1:
		s[0] = g[0] + dx, s[1] = g[1] + dy, s[2] = g[2] + 64;
		e[0] = g[0] - dx, e[1] = g[1] - dy, e[2] = g[2] - 64;
		break;
	default:
		s[0] = g[0] - dx, s[1] = g[1] - dy, s[2] = g[2] + h;
		e[0] = g[0] + dx, e[1] = g[1] + dy, e[2] = g[2] + h;
	}
}

static uint32_t bits(float f)
{
	uint32_t u;
	memcpy(&u, &f, 4);
	return u;
}

static float unbits(uint32_t u)
{
	float f;
	memcpy(&f, &u, 4);
	return f;
}

int main(int argc, char **argv)
{
	if (argc < 3) {
		fprintf(stderr, "usage: %s gen|cmp|sight <maps/mp/x.bsp> [n | server results]\n", argv[0]);
		return 2;
	}
	char dir[1024];
	const char *env = getenv("LIBCOD1_MP11");
	snprintf(dir, sizeof dir, "%s/Downloads/Call of Duty - R", getenv("HOME"));
	if (env)
		snprintf(dir, sizeof dir, "%s", env);
	if (access(dir, F_OK)) {
		printf("cm_check: skipped, no %s\n", dir);
		return 0;
	}
	Cvar_Init();
	Cmd_Init();
	Cvar_Get("fs_basepath", dir, CVAR_INIT);
	FS_Init();
	if (!CM_LoadMap(argv[2]))
		return 1;
	CM_ModelBounds(0, mins, maxs);
	srand(1);

	if (!strcmp(argv[1], "gen")) {
		int n = argc > 3 ? atoi(argv[3]) : 500;
		for (int i = 0; i < n; i++) {
			float s[3], e[3];
			line(i, s, e);
			printf("I 0x%08x 0x%08x 0x%08x 0x%08x 0x%08x 0x%08x 0 0 0 0 0 0\n", bits(s[0]), bits(s[1]), bits(s[2]),
			       bits(e[0]), bits(e[1]), bits(e[2]));
		}
		return 0;
	}

	if (!strcmp(argv[1], "cmp")) { // the player's mask: the probe swaps the inputs of the player's traces
		FILE *f = fopen(argv[3], "r");
		if (!f) {
			perror(argv[3]);
			return 1;
		}
		char buf[512];
		int n = 0, same = 0, hits = 0;
		while (fgets(buf, sizeof buf, f)) {
			uint32_t v[13];
			if (buf[0] != 'R' || sscanf(buf + 1, "%x %x %x %x %x %x %x %x %x %x %x %x %x", &v[0], &v[1], &v[2], &v[3],
						    &v[4], &v[5], &v[6], &v[7], &v[8], &v[9], &v[10], &v[11], &v[12]) != 13)
				continue;
			float s[3] = {unbits(v[0]), unbits(v[1]), unbits(v[2])}, e[3] = {unbits(v[3]), unbits(v[4]), unbits(v[5])};
			trace_t tr;
			CM_BoxTrace(&tr, s, e, zero, zero, 0, MASK_PLAYERSOLID, 0);
			uint32_t o[7] = {bits(tr.fraction), bits(tr.endpos[0]), bits(tr.endpos[1]), bits(tr.endpos[2]),
					 bits(tr.normal[0]), bits(tr.normal[1]), bits(tr.normal[2])};
			n++;
			hits += v[6] != 0x3f800000;
			if (!memcmp(o, v + 6, sizeof o))
				same++;
			else if (n - same <= 10)
				printf("DIFF %08x %08x %08x -> %08x %08x %08x: ours %08x %08x %08x %08x %08x %08x %08x | server "
				       "%08x %08x %08x %08x %08x %08x %08x\n",
				       v[0], v[1], v[2], v[3], v[4], v[5], o[0], o[1], o[2], o[3], o[4], o[5], o[6], v[6], v[7], v[8],
				       v[9], v[10], v[11], v[12]);
		}
		fclose(f);
		printf("cm_check: %d point traces (%d hits), %d bit-exact\n", n, hits, same);
		return !n || same != n;
	}

	if (!strcmp(argv[1], "sight")) {
		// a line is blocked for the sight trace exactly when the full trace stops short, up to the
		// surface epsilon the full trace keeps (hits within it can go either way)
		int n = argc > 3 ? atoi(argv[3]) : 2000, blocked = 0, bad = 0, hint_lost = 0;
		float box[2][3] = {{-15, -15, -15}, {15, 15, 15}};
		for (int i = 0; i < n; i++) {
			float s[3], e[3];
			line(i, s, e);
			for (int b = 0; b < 2; b++) {
				const float *lo = b ? box[0] : zero, *hi = b ? box[1] : zero;
				trace_t tr;
				CM_BoxTrace(&tr, s, e, lo, hi, 0, MASK_PLAYERSOLID, 0);
				int hit = CM_BoxSightTrace(0, s, e, lo, hi, 0, MASK_PLAYERSOLID, 0), sight = hit != 0;
				blocked += sight;
				// the hit as hint: still blocked, except by terrain (sic: the hint test marks the
				// terrain's edges and corners checked, the tree walk then skips them); the
				// transformed trace with no move or turn: the same
				if (hit && !CM_BoxSightTrace(hit, s, e, lo, hi, 0, MASK_PLAYERSOLID, 0))
					hint_lost++;
				if (CM_TransformedBoxSightTrace(0, s, e, lo, hi, 0, MASK_PLAYERSOLID, zero, zero, 0) != hit)
					bad++, printf("SIGHT transformed differs\n");
				if (sight != (tr.fraction < 1.0f) && !tr.startsolid) {
					// boxes pass through curves in sight traces (sic), and the epsilon
					trace_t t2;
					CM_BoxTrace(&t2, s, tr.endpos, lo, hi, 0, MASK_PLAYERSOLID, 0);
					if (!b || sight)
						bad++;
					if ((!b || sight) && bad <= 5)
						printf("SIGHT %s %d: %.2f %.2f %.2f -> %.2f %.2f %.2f trace %.6f\n", b ? "box" : "point", sight,
						       s[0], s[1], s[2], e[0], e[1], e[2], tr.fraction);
				}
			}
		}
		printf("cm_check: %d sight traces, %d blocked, %d disagree with the full trace, %d lost with the hit as hint\n",
		       2 * n, blocked, bad, hint_lost);
		return bad > 2 * n / 100; // the epsilon: a few edge cases
	}
	return 2;
}
