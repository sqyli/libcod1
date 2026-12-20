// dobj_replay <dobj log, - for stdin>: tests/probe_dobj.gdb's recording of the original server's DObjCalcSkel
// and bone hit-box trace, run through our sv_dobj.c on the same state; every result word must
// match. LIBCOD1_MP11: the game directory (the models).
#include "../engine/server.h"
#include "../engine/cm.h"
#include "../engine/scr_local.h"
#include "../engine/xmodel.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static char *tok(char **p)
{
	return strtok_r(NULL, " \n", p);
}

static uint32_t hexw(char **p)
{
	char *t = tok(p);
	return t ? (uint32_t)strtoul(t, NULL, 16) : 0;
}

static int nb; // the current DObj's bones

// "D <models> <bones> (<name> <attach> <first>)...": ours made from the same models, its layout checked
static int make_dobj(char *line, int *bad)
{
	char *p;
	strtok_r(line, " \n", &p);
	int nm = atoi(tok(&p));
	nb = atoi(tok(&p));
	static struct {
		char name[64];
		xmodel_t *m;
	} cache[64];
	static int ncache;
	sv_dobj_model_t models[8] = {0};
	const xmodel_t *xm[8];
	int attach[8], first[8];
	for (int i = 0; i < nm && i < 8; i++) {
		const char *name = tok(&p);
		attach[i] = atoi(tok(&p)), first[i] = atoi(tok(&p));
		int k = 0;
		while (k < ncache && strcmp(cache[k].name, name))
			k++;
		if (k == ncache) {
			snprintf(cache[k].name, sizeof cache[k].name, "%s", name);
			cache[k].m = XModel_Load(name);
			if (!cache[k].m) {
				printf("dobj_replay: no model %s\n", name);
				exit(1);
			}
			ncache++;
		}
		xm[i] = models[i].model = cache[k].m;
		if (attach[i] != 0xff) // the tag: the attach bone's name
			for (int j = 0; j < i; j++)
				if (attach[i] >= first[j] && attach[i] < first[j] + xm[j]->num_bones)
					models[i].bone = xm[j]->bones[attach[i] - first[j]].name;
	}
	SV_DObjCreate(models, nm, NULL, 0, 0);
	for (int i = 0; i < nm; i++) {
		int at, f = SV_DObjModelLayout(0, i, &at);
		if (f != first[i] || at != attach[i]) {
			printf("dobj_replay: %s: layout first %d attach %d, the original %d %d\n", xm[i]->name, f, at, first[i],
			       attach[i]);
			(*bad)++;
		}
	}
	static const uint32_t none[4];
	SV_DObjCreateSkelForBones(0, none);
	return nm;
}

int main(int argc, char **argv)
{
	if (argc < 2) {
		fprintf(stderr, "usage: %s <dobj log>\n", argv[0]);
		return 2;
	}
	char dir[1024];
	const char *e = getenv("LIBCOD1_MP11");
	snprintf(dir, sizeof dir, "%s", e ? e : "");
	if (!e)
		snprintf(dir, sizeof dir, "%s/Downloads/Call of Duty - R", getenv("HOME"));
	if (access(dir, F_OK)) {
		printf("dobj_replay: skipped, no %s\n", dir);
		return 0;
	}
	Cvar_Init();
	Cmd_Init();
	Cvar_Get("fs_basepath", dir, CVAR_INIT);
	FS_Init();
	FILE *f = strcmp(argv[1], "-") ? fopen(argv[1], "r") : stdin;
	if (!f) {
		perror(argv[1]);
		return 1;
	}
	static char line[1 << 20];
	int skels = 0, traces = 0, bad = 0, verbose = getenv("VERBOSE") != NULL;
	uint32_t want[128 * 24];
	while (fgets(line, sizeof line, f)) {
		char *p;
		if (line[0] == 'D') {
			make_dobj(line, &bad);
			continue;
		}
		strtok_r(line, " \n", &p);
		uint32_t *rt = SV_DObjGetRotTransArray(0), *mat = (uint32_t *)SV_DObjGetMatrixArray(0);
		if (line[0] == 'S') {
			uint32_t bits[4], *masks = SV_DObjSkelMasks(0);
			for (int i = 0; i < 4; i++)
				bits[i] = hexw(&p);
			for (int i = 0; i < 12; i++)
				masks[i] = hexw(&p);
			for (int i = 0; i < nb * 8; i++)
				rt[i] = hexw(&p);
			for (int i = 0; i < nb * 16; i++)
				mat[i] = hexw(&p);
			SV_DObjCalcSkel(0, bits);
		} else if (line[0] == 's') {
			int diff = 0;
			for (int i = 0; i < nb * 8; i++)
				if ((want[i] = hexw(&p)) != rt[i])
					diff++;
			for (int i = 0; i < nb * 16; i++)
				if ((want[nb * 8 + i] = hexw(&p)) != mat[i]) {
					if (verbose && diff < 8)
						printf("  matrix %d word %d: %08x, the original %08x\n", i / 16, i % 16, mat[i], want[nb * 8 + i]);
					diff++;
				}
			if (diff) {
				printf("dobj_replay: CalcSkel %d: %d words differ\n", skels, diff);
				bad++;
			}
			skels++;
		} else if (line[0] == 'T') {
			static float start[3], end[3];
			static uint8_t table[64];
			static sv_hit_t h;
			uint32_t w;
			for (int i = 0; i < 3; i++)
				w = hexw(&p), memcpy(&start[i], &w, 4);
			for (int i = 0; i < 3; i++)
				w = hexw(&p), memcpy(&end[i], &w, 4);
			memset(&h, 0, sizeof h);
			w = hexw(&p), memcpy(&h.fraction, &w, 4);
			const char *t = tok(&p);
			for (int i = 0; i < 64; i++)
				sscanf(t + 2 * i, "%2hhx", &table[i]);
			for (int i = 0; i < nb * 16; i++)
				mat[i] = hexw(&p);
			SV_DObjTraceBones(0, start, end, table, &h);
			// the result line next
			if (!fgets(line, sizeof line, f) || line[0] != 't')
				break;
			strtok_r(line, " \n", &p);
			uint32_t r[5], ours[5];
			for (int i = 0; i < 5; i++)
				r[i] = hexw(&p);
			memcpy(&ours[0], &h.fraction, 4), memcpy(&ours[1], &h.surface_flags, 4), memcpy(&ours[2], h.normal, 12);
			// the part name may hold spaces: the class and the solids are the last three fields
			char *rest = p + strspn(p, " "), *f3[3];
			rest[strcspn(rest, "\n")] = 0;
			for (int i = 2; i >= 0; i--) {
				char *sp = strrchr(rest, ' ');
				f3[i] = sp ? sp + 1 : rest;
				if (sp)
					*sp = 0;
			}
			const char *name = rest;
			int cls = atoi(f3[0]), ss = atoi(f3[1]), as = atoi(f3[2]);
			const char *mine = h.part_name ? SL_ConvertToString(h.part_name) : "-";
			int ok = !memcmp(r, ours, sizeof r) && !strcmp(name, mine) && cls == h.part_group && ss == h.startsolid &&
				 as == h.allsolid;
			if (!ok || verbose)
				printf("dobj_replay: trace %d: %s: %08x %s %d %d%d, the original %08x %s %d %d%d\n", traces,
				       ok ? "same" : "DIFFERS", ours[0], mine, h.part_group, h.startsolid, h.allsolid, r[0], name, cls,
				       ss, as);
			bad += !ok;
			traces++;
		}
	}
	printf("dobj_replay: %d CalcSkel, %d bone traces, %d different\n", skels, traces, bad);
	return bad != 0;
}
