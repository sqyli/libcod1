// Unit tests for the engine core (64-bit): tokenizer, command buffer, cvars.
// Behaviour follows Quake 3 / CoD 1; the search path and config results are checked
// against the original game by tests/conformance.sh.
#include "../engine/bsp.h"
#include "../engine/cm.h"
#include "../engine/fx.h"
#include "../engine/common.h"
#include "../engine/cg_hud.h"
#include "../engine/cg_player.h"
#include "../engine/r_cells.h"
#include "../engine/con.h"
#include "../engine/localize.h"
#include "../engine/dobj.h"
#include "../engine/xanim_tree.h"
#include "../engine/scr_local.h"
#include "../engine/keys.h"
#include "../engine/net.h"
#include "../engine/ui_menu.h"
#include "../engine/renderer.h"
#include "../engine/r_shader.h"
#include "../engine/snd.h"
#include "../engine/http.h"
#include "../engine/cl_local.h"
#include <SDL3/SDL.h>
#include <zlib.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>

static int failures, checks;
#define CHECK(c) \
	do { \
		checks++; \
		if (!(c)) { \
			failures++; \
			fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
		} \
	} while (0)

static char log_buf[4096];
static void Log_f(void)
{
	strncat(log_buf, Cmd_Args(), sizeof log_buf - strlen(log_buf) - 2);
	strcat(log_buf, "|");
}

// the cgame's snapshots (CL_ProcessSnapshots): the one shown is the last at or before the time,
// each received one passes through next and shown in order, none skipped; a lost one restarts at the newest
static void test_cg_snapshots(void)
{
	snapshot_t *ring = cl.snapshots;
	memset(ring, 0, sizeof cl.snapshots);
	for (int n = 1; n <= 4; n++)
		ring[n & (PACKET_BACKUP - 1)] = (snapshot_t){.valid = 1, .message_num = n, .server_time = 950 + n * 50};
	snapshot_t *s1 = &ring[1], *s2 = &ring[2], *s3 = &ring[3], *s4 = &ring[4];
	cl.snap = s3, cl.cg_snap = cl.cg_next = NULL, cl.server_time = 1010;
	CL_ProcessSnapshots(); // the first: the newest at once
	CHECK(cl.cg_snap == s3 && !cl.cg_next);
	cl.cg_snap = s1, cl.cg_num = 1, cl.cg_next = NULL, cl.server_time = 1040;
	CL_ProcessSnapshots(); // between 1 (1000) and 2 (1050)
	CHECK(cl.cg_snap == s1 && cl.cg_next == s2);
	cl.server_time = 1100;
	CL_ProcessSnapshots(); // at 3's time: through 2 to 3, nothing after
	CHECK(cl.cg_snap == s3 && !cl.cg_next);
	cl.snap = s4;
	CL_ProcessSnapshots(); // 4 (1150) arrived: the next
	CHECK(cl.cg_snap == s3 && cl.cg_next == s4);
	s3->message_num = 3 + PACKET_BACKUP; // its slot reused
	CL_ProcessSnapshots();
	CHECK(cl.cg_snap == s4 && !cl.cg_next);
	memset(&cl, 0, sizeof cl);
}

// FS_FlushIO: a written line reaches the file (readable by another handle) before it closes
static void test_flush_io(void)
{
	char path[64];
	snprintf(path, sizeof path, "/tmp/engine_unit_flush_%d.log", (int)getpid());
	SDL_IOStream *io = SDL_IOFromFile(path, "w");
	SDL_IOprintf(io, "a line\n");
	FS_FlushIO(io);
	char got[16] = {0};
	FILE *f = fopen(path, "r");
	CHECK(f && fgets(got, sizeof got, f) && !strcmp(got, "a line\n"));
	if (f)
		fclose(f);
	SDL_CloseIO(io);
	remove(path);
}

// the name table: case-insensitive, growing past its first 64 slots, cleared
static void test_nametab(void)
{
	static int v[200];
	nametab_t t = {0};
	char name[32];
	for (int i = 0; i < 200; i++)
		snprintf(name, sizeof name, "Anim_%d", i), NameTab_Add(&t, name, &v[i]);
	int ok = 1;
	for (int i = 0; i < 200; i++)
		snprintf(name, sizeof name, "anim_%d", i), ok &= NameTab_Find(&t, name) == &v[i];
	CHECK(ok && !NameTab_Find(&t, "anim_200") && t.count == 200);
	NameTab_Clear(&t);
	CHECK(!NameTab_Find(&t, "anim_1") && !t.count);
}

static void test_tokenizer(void)
{
	Cmd_TokenizeString("  set  name \"I <3 you\"  // comment");
	CHECK(Cmd_Argc() == 3 && !strcmp(Cmd_Argv(0), "set") && !strcmp(Cmd_Argv(2), "I <3 you"));
	Cmd_TokenizeString("bind x \"say hi\"/* inline */ tail");
	CHECK(Cmd_Argc() == 4 && !strcmp(Cmd_Argv(2), "say hi") && !strcmp(Cmd_Argv(3), "tail"));
	Cmd_TokenizeString("a\"b c\"d");
	CHECK(Cmd_Argc() == 3 && !strcmp(Cmd_Argv(0), "a") && !strcmp(Cmd_Argv(1), "b c") && !strcmp(Cmd_Argv(2), "d"));
	Cmd_TokenizeString("echo http://x"); // "//" ends the line, even inside a word
	CHECK(Cmd_Argc() == 2 && !strcmp(Cmd_Argv(1), "http:"));
	Cmd_TokenizeString("\"unterminated");
	CHECK(Cmd_Argc() == 1 && !strcmp(Cmd_Argv(0), "unterminated"));
	Cmd_TokenizeString("say a b c");
	CHECK(!strcmp(Cmd_Args(), "a b c") && !strcmp(Cmd_ArgsFrom(2), "b c"));
	Cmd_TokenizeString("");
	CHECK(Cmd_Argc() == 0 && !strcmp(Cmd_Argv(0), ""));
	Cmd_TokenizeString("name Ren\xc3\xa9 x"); // bytes from 0x80 are text (the original split there)
	CHECK(Cmd_Argc() == 3 && !strcmp(Cmd_Argv(1), "Ren\xc3\xa9"));
}

static void test_cbuf(void)
{
	Cmd_AddCommand("log", Log_f);
	log_buf[0] = 0;
	Cbuf_AddText("log one; log \"two;three\"\nlog four\n");
	Cbuf_Execute();
	CHECK(!strcmp(log_buf, "one|two;three|four|")); // ';' splits, except inside quotes

	log_buf[0] = 0;
	Cbuf_AddText("log a; wait; log b\n");
	Cbuf_Execute();
	CHECK(!strcmp(log_buf, "a|") && Cbuf_Waiting() == 0);
	Cbuf_Execute(); // next frame
	CHECK(!strcmp(log_buf, "a|b|"));

	log_buf[0] = 0;
	Cbuf_AddText("log last\n");
	Cbuf_InsertText("log first");
	Cbuf_Execute();
	CHECK(!strcmp(log_buf, "first|last|"));

	Cvar_Set("myalias", "log from_vstr");
	log_buf[0] = 0;
	Cbuf_AddText("vstr myalias\n");
	Cbuf_Execute();
	CHECK(!strcmp(log_buf, "from_vstr|"));
}

static void test_cvars(void)
{
	cvar_t *v = Cvar_Get("t_plain", "5", CVAR_ARCHIVE);
	CHECK(v->integer == 5 && v->value == 5.0f && !strcmp(v->reset_string, "5"));
	CHECK(Cvar_Get("T_PLAIN", "9", 0) == v && v->integer == 5); // case-insensitive, keeps value

	Cbuf_AddText("set t_user 1.5\n");
	Cbuf_Execute();
	cvar_t *u = Cvar_Find("t_user");
	CHECK(u && (u->flags & CVAR_USER_CREATED) && u->value == 1.5f);
	Cvar_Get("t_user", "3", CVAR_ARCHIVE); // the code registers it later: value kept, default adopted
	CHECK(!(u->flags & CVAR_USER_CREATED) && (u->flags & CVAR_ARCHIVE) && u->value == 1.5f && !strcmp(u->reset_string, "3"));

	Cvar_Get("t_rom", "rom", CVAR_ROM);
	Cbuf_AddText("t_rom changed\n");
	Cbuf_Execute();
	CHECK(!strcmp(Cvar_VariableString("t_rom"), "rom"));
	Cvar_Set("t_rom", "forced"); // code may still set it
	CHECK(!strcmp(Cvar_VariableString("t_rom"), "forced"));

	cvar_t *l = Cvar_Get("t_latch", "1", CVAR_LATCH);
	Cbuf_AddText("set t_latch 2\n");
	Cbuf_Execute();
	CHECK(l->integer == 1 && l->latched_string && !strcmp(l->latched_string, "2"));
	Cvar_Get("t_latch", "1", CVAR_LATCH); // restart re-registers: latched value applied
	CHECK(l->integer == 2 && !l->latched_string);

	Cvar_Get("t_init", "a", CVAR_INIT);
	Cbuf_AddText("set t_init b\n");
	Cbuf_Execute();
	CHECK(!strcmp(Cvar_VariableString("t_init"), "a"));

	Cbuf_AddText("toggle t_plain\ntoggle t_plain\nreset t_user\n");
	Cbuf_Execute();
	CHECK(Cvar_VariableIntegerValue("t_plain") == 1 && Cvar_VariableValue("t_user") == 3.0f);
	CHECK(Cvar_VariableString("t_nope")[0] == 0 && Cvar_VariableIntegerValue("t_nope") == 0);

	int count = v->modification_count;
	Cvar_Set("t_plain", "7");
	Cvar_Set("t_plain", "7"); // same value: no change
	CHECK(v->modification_count == count + 1);
}

// Info_SetValueForKey as 0x44b150: replaces the key (case-sensitive), drops \ ; " from values, an
// empty value removes it
static void test_info(void)
{
	char s[MAX_INFO_STRING] = "";
	Info_SetValueForKey(s, "a", "1");
	Info_SetValueForKey(s, "b", "x;y\"z");
	Info_SetValueForKey(s, "a", "2"); // replaced: moved to the end
	Info_SetValueForKey(s, "A", "3");
	CHECK(!strcmp(s, "\\b\\xyz\\a\\2\\A\\3"));
	Info_SetValueForKey(s, "b", "");
	CHECK(!strcmp(s, "\\a\\2\\A\\3"));
	Cvar_Get("t_si2", "two", CVAR_SERVERINFO);
	Cvar_Get("t_si1", "one", CVAR_SERVERINFO);
	Cvar_Get("T_SIA", "a", CVAR_SERVERINFO);
	Cvar_Get("t_si_", "u", CVAR_SERVERINFO);
	// the list sorted as _stricmp: lowercased, so '_' before letters (Cvar_Get 0x439350)
	CHECK(strstr(Cvar_InfoString(CVAR_SERVERINFO), "\\t_si1\\one\\t_si2\\two\\t_si_\\u\\T_SIA\\a"));
	// Info_NextPair: pairs in order, an empty value kept, an empty key ends
	const char *p = "\\a\\1\\bb\\\\c\\3";
	char k[BIG_INFO_STRING], v[BIG_INFO_STRING], got[64] = "";
	while (Info_NextPair(&p, k, v))
		snprintf(got + strlen(got), sizeof got - strlen(got), "%s=%s;", k, v);
	CHECK(!strcmp(got, "a=1;bb=;c=3;"));
	// cheat cvars: protected while sv_cheats is 0, set with it on, reset by Cvar_SetCheatState
	Cvar_Get("t_cheat", "5", CVAR_CHEAT);
	Cvar_Set("sv_cheats", "0");
	Cvar_Set2("t_cheat", "6", 0);
	CHECK(Cvar_VariableIntegerValue("t_cheat") == 5);
	Cvar_Set("sv_cheats", "1");
	Cvar_Set2("t_cheat", "7", 0);
	CHECK(Cvar_VariableIntegerValue("t_cheat") == 7);
	Cvar_SetCheatState();
	CHECK(Cvar_VariableIntegerValue("t_cheat") == 5);
	Cvar_Set("sv_cheats", "0");
}

// Q_CleanStr 0x44ac00: ^0..^7 and control characters out, other carets and bytes past 0x7f too;
// addresses print the port signed (NET_AdrToString 0x449150) and read it back
static void test_strings_adr(void)
{
	char s[] = "^1a^^b^8c\x01" "d\x7f\xe9" "e^";
	Q_CleanStr(s);
	CHECK(!strcmp(s, "a^^b^8cde^"));
	netadr_t a = {htonl(0x7f000001), htons(36716)}, b;
	CHECK(!strcmp(NET_AdrToString(a), "127.0.0.1:-28820"));
	CHECK(NET_StringToAdr("127.0.0.1:-28820", &b) && b.ip == a.ip && b.port == a.port);
	CHECK(!strcmp(NET_AdrToString((netadr_t){htonl(0x0a000002), htons(28960)}), "10.0.0.2:28960"));
}

// needs the MP 1.1 install (LIBCOD1_MP11, default ~/Downloads/Call of Duty - R); skipped without it
static void test_bsp(void)
{
	char dir[1024];
	const char *e = getenv("LIBCOD1_MP11");
	snprintf(dir, sizeof dir, "%s", e ? e : "");
	if (!e)
		snprintf(dir, sizeof dir, "%s/Downloads/Call of Duty - R", getenv("HOME"));
	if (access(dir, F_OK)) {
		printf("test_bsp: skipped, no %s\n", dir);
		return;
	}
	Cvar_Get("fs_basepath", dir, CVAR_INIT);
	FS_Init();
	bsp_t b;
	CHECK(!Bsp_Load("maps/mp/nope.bsp", &b));
	CHECK(Bsp_Load("maps/mp/mp_harbor.bsp", &b));
	// a census: the world owns soups [0, 1492), three doors own the last six
	CHECK(b.num_soups == 1498 && b.models[0].num_soups == 1492);
	CHECK(b.num_lightmaps > 0 && b.num_materials > 0 && b.num_verts > 0);
	float o[3], yaw;
	CHECK(Bsp_FindSpawn(&b, o, &yaw));
	{ // empty values and stray spaces (mp_stanjel's entities crashed the old sscanf parser)
		char v[64] = "x";
		const char *ent = "{\r\n\"classname\" \"\"\r\n\"classname \" \"\"\r\n\"mp_ctf_flag_ru60 \" \"\"\r\n}\r\n{\"model\" \"m\"}";
		CHECK(Bsp_EntityValue(ent, "classname", v, sizeof v) && !v[0] && !Bsp_EntityValue(ent, "model", v, sizeof v));
		CHECK(Bsp_EntityValue("{ \"origin\" \"1 2 3\" \"angle\" \"90\" }", "angle", v, sizeof v) && !strcmp(v, "90"));
		CHECK(!Bsp_EntityValue("{ \"origin\" \"1 2", "origin", v, sizeof v)); // unterminated
	}
	// cells: 18 on harbor; from the street the walk marks surfaces and its cell, a wide-open view
	// marks more than a tight one; far outside the map no cell
	R_LoadCells(&b);
	CHECK(R_NumCells() == 18);
	static uint8_t sv[1498], cv[18];
	const float street[3] = {-7336, -7928, 129};
	const float wide[4][4] = {{1, 0, 0, -1e6f}, {-1, 0, 0, -1e6f}, {0, 1, 0, -1e6f}, {0, -1, 0, -1e6f}};
	const float tight[4][4] = {{0.7071f, 0.7071f, 0, -7336 * 0.7071f - 7928 * 0.7071f + 0.1f},
				   {0.7071f, -0.7071f, 0, -7336 * 0.7071f + 7928 * 0.7071f + 0.1f}, {0, 0, 1, 0}, {0, 0, -1, -1e6f}};
	CHECK(R_CellsMark(street, NULL, wide, 4, 0, sv, cv));
	int nw = 0, nc = 0;
	for (int i = 0; i < 1498; i++)
		nw += sv[i];
	for (int i = 0; i < 18; i++)
		nc += cv[i];
	CHECK(R_CellsMark(street, NULL, tight, 4, 0, sv, cv));
	int nt = 0;
	for (int i = 0; i < 1498; i++)
		nt += sv[i];
	CHECK(nw > 100 && nc >= 1 && nt < nw);
	CHECK(!R_CellsMark((const float[3]){1e5f, 1e5f, 1e5f}, NULL, wide, 4, 0, sv, cv));
	R_FreeCells();
	// depot's spawn looking north (fov 80 at 4:3): its occluders (boxes whose edges keep the map's
	// vertex numbers in a byte) and the portal bevels hide part of what the plain walk reaches
	{ // the renderer's noise (noise waves, deformVertexes normal): -1..1, continuous across a
	  // lattice point (3.0 rounds to 2 with a fraction of 1), not constant
		float lo = 1, hi = -1, prev = R_Noise4(0, 0, 0, 0);
		int jumps = 0;
		for (int k = 1; k <= 4000; k++) {
			float v = R_Noise4(0.37f, 1.5f, 2, k * 0.001f);
			lo = v < lo ? v : lo, hi = v > hi ? v : hi;
			if (fabsf(R_Noise4(0, 0, 0, k * 0.001f) - prev) > 0.01f)
				jumps++;
			prev = R_Noise4(0, 0, 0, k * 0.001f);
		}
		CHECK(lo >= -1 && hi <= 1 && hi - lo > 0.3f && !jumps);
		CHECK(fabsf(R_Noise4(0, 0, 0, 2.9999f) - R_Noise4(0, 0, 0, 3)) < 0.001f);
	}
	bsp_t depot;
	if (Bsp_Load("maps/mp/mp_depot.bsp", &depot)) {
		R_LoadCells(&depot);
		static uint8_t dsv[16384], dcv[64];
		const float cam[3] = {-2682, -2208, 60}, axis[3][3] = {{0, 1, 0}, {-1, 0, 0}, {0, 0, 1}};
		float fp[4][4], hx = 40 * (float)M_PI / 180, hy = atanf(tanf(hx) * 3 / 4);
		for (int p = 0; p < 4; p++) {
			float sn = sinf(p < 2 ? hx : hy), cs = cosf(p < 2 ? hx : hy), sg = p & 1 ? -1.0f : 1.0f;
			for (int k = 0; k < 3; k++)
				fp[p][k] = axis[0][k] * sn + axis[p < 2 ? 1 : 2][k] * cs * sg;
			fp[p][3] = fp[p][0] * cam[0] + fp[p][1] * cam[1] + fp[p][2] * cam[2];
		}
		int plain = 0, full = 0;
		CHECK(R_CellsMark(cam, NULL, (const float (*)[4])fp, 4, 0, dsv, dcv));
		for (int i = 0; i < (int)sizeof dsv; i++)
			plain += dsv[i];
		CHECK(R_CellsMark(cam, axis, (const float (*)[4])fp, 4, 0, dsv, dcv));
		for (int i = 0; i < (int)sizeof dsv; i++)
			full += dsv[i];
		CHECK(full > 800 && full < plain - 20); // 930 of 981: the bevels alone hide 1, open volumes ~470
		int near = 0; // r_zfar / cull fog: a far plane 512 ahead stops the walk and culls what lies past it
		float fp5[5][4];
		memcpy(fp5, fp, sizeof fp);
		fp5[4][0] = -axis[0][0], fp5[4][1] = -axis[0][1], fp5[4][2] = -axis[0][2];
		fp5[4][3] = -(axis[0][0] * cam[0] + axis[0][1] * cam[1] + axis[0][2] * cam[2]) - 512;
		CHECK(R_CellsMark(cam, axis, (const float (*)[4])fp5, 5, 512, dsv, dcv));
		for (int i = 0; i < (int)sizeof dsv; i++)
			near += dsv[i];
		printf("depot north: %d plain, %d occluded, %d within 512\n", plain, full, near);
		CHECK(near > 0 && near < full);
		R_FreeCells();
		Bsp_Free(&depot);
	}
	bsp_t car;
	if (Bsp_Load("maps/mp/mp_carentan.bsp", &car)) { // a camera grazing the roof at z 268 (98 portals on it):
		// half a unit below, the walk ends (cells walked with the same planes go once: 134 visits, 203
		// before); half a unit above, the paths are past counting and the frame takes the frustum
		R_LoadCells(&car);
		static uint8_t csv[16384], ccv[64];
		const float axis[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
		float fp[4][4], hx = 40 * (float)M_PI / 180, hy = atanf(tanf(hx) * 3 / 4);
		for (int z = 0; z < 2; z++) {
			const float cam[3] = {-596, -500, z ? 268.5f : 267.5f};
			for (int p = 0; p < 4; p++) {
				float sn = sinf(p < 2 ? hx : hy), cs = cosf(p < 2 ? hx : hy), sg = p & 1 ? -1.0f : 1.0f;
				for (int k = 0; k < 3; k++)
					fp[p][k] = axis[0][k] * sn + axis[p < 2 ? 1 : 2][k] * cs * sg;
				fp[p][3] = fp[p][0] * cam[0] + fp[p][1] * cam[1] + fp[p][2] * cam[2];
			}
			CHECK(R_CellsMark(cam, axis, (const float (*)[4])fp, 4, 0, csv, ccv) == !z);
		}
		R_FreeCells();
		Bsp_Free(&car);
	}
	CHECK(o[0] >= b.models[0].mins[0] && o[0] <= b.models[0].maxs[0] && o[2] >= b.models[0].mins[2] && o[2] <= b.models[0].maxs[2]);
	printf("mp_harbor: %d materials, %d lightmaps, %d soups, %d verts, %d models, spawn %.0f %.0f %.0f yaw %.0f\n",
	       b.num_materials, b.num_lightmaps, b.num_soups, b.num_verts, b.num_models, o[0], o[1], o[2], yaw);
	Bsp_Free(&b);

	// collision: a standing player from tests/fixtures/mp11_harbor_moves.log (original server)
	// rests 0.125 above the floor: the 0.25 ground probe hits at once, the spot itself is free
	CHECK(CM_LoadMap("maps/mp/mp_harbor.bsp"));
	float pos[3] = {-10008, -8696, 224.125f}, down[3] = {-10008, -8696, 223.875f};
	float mins[3] = {-15, -15, 0}, maxs[3] = {15, 15, 70};
	trace_t t;
	CM_BoxTrace(&t, pos, down, mins, maxs, 0, MASK_PLAYERSOLID, 1);
	CHECK(t.fraction == 0 && !t.startsolid && t.normal[2] == 1);
	CM_BoxTrace(&t, pos, pos, mins, maxs, 0, MASK_PLAYERSOLID, 1);
	CHECK(!t.startsolid && t.fraction == 1);
	pos[2] -= 20; // feet in the floor
	CM_BoxTrace(&t, pos, pos, mins, maxs, 0, MASK_PLAYERSOLID, 1);
	CHECK(t.startsolid && t.allsolid);
	// another player in the way (temp capsule model): stop when the capsules touch (15 + 15)
	float other_mins[3] = {-15, -15, 0}, other_maxs[3] = {15, 15, 70}, at[3] = {pos[0] + 100, pos[1], pos[2] + 20};
	float zero[3] = {0, 0, 0}, ahead[3] = {pos[0] + 200, pos[1], pos[2] + 20}, from[3] = {pos[0], pos[1], pos[2] + 20};
	int model = CM_TempBoxModel(other_mins, other_maxs, 0x2000000, 1);
	CM_TransformedBoxTrace(&t, from, ahead, mins, maxs, model, MASK_PLAYERSOLID, at, zero, 1);
	CHECK(t.fraction < 1 && fabsf(t.endpos[0] - (at[0] - 30)) < 0.2f && t.normal[0] < -0.99f);
	CM_TransformedBoxTrace(&t, at, at, mins, maxs, model, MASK_PLAYERSOLID, at, zero, 1);
	CHECK(t.startsolid);
	CM_TransformedBoxTrace(&t, from, ahead, mins, maxs, model, CONTENTS_SOLID, at, zero, 1); // bodies not in the mask
	CHECK(t.fraction == 1);
	CM_FreeMap();
}

// clip-space position of a world point
static void project(const float m[16], const float p[3], float out[4])
{
	for (int r = 0; r < 4; r++)
		out[r] = m[r] * p[0] + m[4 + r] * p[1] + m[8 + r] * p[2] + m[12 + r];
}

static void test_view_matrix(void)
{
	float m[16], c[4], o[3] = {100, 200, 50}, a[3] = {0, 90, 0}; // looking along +y
	R_ViewMatrix(m, o, a, 90, 1);
	project(m, (float[]){100, 300, 50}, c); // 100 ahead: screen center, depth near/100
	CHECK(fabsf(c[0]) < 1e-3f && fabsf(c[1]) < 1e-3f && fabsf(c[3] - 100) < 1e-3f && fabsf(c[2] / c[3] - 0.04f) < 1e-5f);
	project(m, (float[]){110, 300, 60}, c); // +x is to the right when facing +y; +z is up
	CHECK(c[0] > 0 && c[1] > 0);
	project(m, (float[]){100, 300 - 200, 50}, c); // behind: w < 0
	CHECK(c[3] < 0);
	a[0] = 90; // looking straight down: forward -z
	R_ViewMatrix(m, o, a, 90, 1);
	project(m, (float[]){100, 200, 0}, c);
	CHECK(fabsf(c[3] - 50) < 1e-3f && fabsf(c[0]) < 1e-3f);
}

static void test_materials(void)
{
	// deformVertexes: flap's axis, 1 / div, syncNormal copies the wave before it; perLight
	R_ParseShaderText("textures/test/flag\n{\n\tdeformVertexes flap t 32 sin 4 8 0 .75\n"
			  "\tdeformVertexes wave 100 sin 2 2 0 .25\n\tdeformVertexes syncNormal 0.25\n"
			  "\tdeformVertexes autosprite2\n\t{\n\t\tmap textures/x\n\t}\n"
			  "\t{\n\t\tperlight\n\t\tmap textures/x\n\t\tblendFunc add\n\t}\n}\n");
	const material_t *fm = R_FindMaterial("textures/test/flag", MAT_LIGHTMAP);
	CHECK(fm->num_deforms == 3 && fm->deforms[0].type == DEFORM_FLAP_T && fabsf(fm->deforms[0].spread - 1.0f / 32) < 1e-6f &&
	      fm->deforms[0].wave.amp == 8 && fm->deforms[2].type == DEFORM_SYNC_NORMAL && fm->deforms[2].wave.amp == 0.5f &&
	      fm->deforms[2].wave.freq == 0.25f); // MAX_DEFORMS 3: autosprite2 dropped
	CHECK(fm->num_stages == 2 && !fm->stages[0].per_light && fm->stages[1].per_light && fm->flags & MF_PER_LIGHT);
	// texEnvCombine on a third bundle (mp_bocage's crash decal, decals.shader): taken on the 4-unit
	// card; a constant source sends the material to the 2-unit card's stages
	R_ParseShaderText("textures/test/planecrash\n{\n\tpolygonOffset\n\t{\n\t\trequires gl_max_texture_units_arb >= 3\n"
			  "\t\trequires gl_arb_texture_env_combine\n\t\tmap textures/x\n\t\trgbGen exactVertex\n\t\tblendFunc blend\n"
			  "\tnextbundle\n\t\tmap textures/y\n\t\ttcmod scale 16 16\n\t\ttexEnvCombine\n\t\t{\n"
			  "\t\t\trgb = add_signed_arb( Cp, Ct )\n\t\t\talpha = replace( Ap )\n\t\t}\n"
			  "\tnextbundle\n\t\tmap $lightmap\n\t\ttexEnvCombine\n\t\t{\n\t\t\trgb = modulate( Cp, Ct )\n"
			  "\t\t\talpha = replace( Ap )\n\t\t}\n\t}\n}\n"
			  "textures/test/envconst\n{\n\t{\n\t\tmap textures/x\n\tnextbundle\n\t\tmap textures/y\n\t\ttexEnvCombine\n"
			  "\t\t{\n\t\t\trgb = modulate( Cp, Cc )\n\t\t\talpha = replace( Ap )\n\t\t}\n\t}\n"
			  "\t{\n\t\tmap textures/z\n\t}\n}\n");
	const material_t *pc = R_FindMaterial("textures/test/planecrash", MAT_LIGHTMAP);
	const stage_t *ps = &pc->stages[0];
	CHECK(pc->num_stages == 1 && ps->num_bundles == 3 && ps->bundles[1].combine == COMBINE_ENV &&
	      ps->bundles[1].env[0] == (ENV_ADD_SIGNED | 0 << 4 | 1 << 9) && ps->bundles[1].env[1] == (ENV_REPLACE | 4 << 4) &&
	      ps->bundles[2].env[0] == (ENV_MODULATE | 0 << 4 | 1 << 9) && ps->bundles[2].map == MAP_LIGHTMAP &&
	      ps->bundles[1].num_tcmods == 1);
	// constants (* identityLighting halves rgb), "1 - src", scales, dot3, the REPLACE(At) alpha default,
	// tcMod swap; a C source in an alpha line is refused (back to the 2-unit card's stages)
	R_ParseShaderText("textures/test/envfull\n{\n\t{\n\t\tmap textures/x\n\t\ttcMod swap\n\tnextbundle\n\t\tmap textures/y\n"
			  "\t\ttexEnvCombine\n\t\t{\n\t\t\tconst = ( 1 0.5 0.25 0.75 ) * identityLighting\n"
			  "\t\t\trgb = INTERPOLATE_ARB( Cc, 1 - Cp, At ) * 2\n\t\t}\n"
			  "\tnextbundle\n\t\tmap textures/z\n\t\ttexEnvCombine\n\t\t{\n\t\t\trgb = DOT3_RGBA_ARB( Cp, Ct ) * 4\n\t\t}\n\t}\n}\n"
			  "textures/test/envbad\n{\n\t{\n\t\tmap textures/x\n\tnextbundle\n\t\tmap textures/y\n\t\ttexEnvCombine\n"
			  "\t\t{\n\t\t\trgb = modulate( Cp, Ct )\n\t\t\talpha = replace( Ct )\n\t\t}\n\t}\n\t{\n\t\tmap textures/z\n\t}\n}\n");
	const stage_t *fs = &R_FindMaterial("textures/test/envfull", MAT_LIGHTMAP)->stages[0];
	const bundle_t *b1 = &fs->bundles[1], *b2 = &fs->bundles[2];
	CHECK(fs->num_bundles == 3 && b1->combine == COMBINE_ENV && b2->combine == COMBINE_ENV);
	CHECK(b1->env_const[0] == 0.5f && b1->env_const[1] == 0.25f && b1->env_const[2] == 0.125f && b1->env_const[3] == 0.75f);
	CHECK(b1->env[0] == (ENV_INTERPOLATE | 3 << 4 | (0 | 8) << 9 | (1 | 4) << 14 | 1 << 19) && b1->env[1] == (ENV_REPLACE | (1 | 4) << 4));
	CHECK(b2->env[0] == (ENV_DOT3_RGBA | 0 << 4 | 1 << 9 | 2 << 19));
	CHECK(fs->bundles[0].num_tcmods == 1 && fs->bundles[0].tcmods[0].type == TCMOD_SWAP);
	CHECK(R_FindMaterial("textures/test/envbad", MAT_LIGHTMAP)->stages[0].bundles[1].combine != COMBINE_ENV);
	const material_t *ec = R_FindMaterial("textures/test/envconst", MAT_LIGHTMAP); // a constant: taken now
	CHECK(ec->num_stages == 2 && ec->stages[0].bundles[1].combine == COMBINE_ENV && (ec->stages[0].bundles[1].env[0] >> 9 & 31) == 3);
	// move (the wave's value along the vector), bulge (sine of s along the normal), normal (unit
	// normals stirred), text (no vertices drawn: every index the first vertex)
	// an unknown rgbGen (foliage_detail's lightingPrecalc) keeps the default and the 4-unit card's stages
	R_ParseShaderText("textures/test/precalc\n{\n\t{\n\t\trequires GL_ARB_texture_cube_map\n\t\tmap textures/x\n"
			  "\t\trgbGen lightingPrecalc\n\t}\n}\n");
	const material_t *lp = R_FindMaterial("textures/test/precalc", MAT_MODEL);
	CHECK(lp->num_stages == 1 && !(lp->flags & MF_IMPLICIT) && lp->stages[0].rgbgen == RGBGEN_IDENTITY_LIGHTING);
	R_ParseShaderText("textures/test/deforms\n{\n\tdeformVertexes move 0 0 2 sin 1 3 0 0\n"
			  "\tdeformVertexes bulge 0.25 4 0\n\tdeformVertexes normal 0.5 1\n\t{\n\t\tmap textures/x\n\t}\n}\n"
			  "textures/test/text\n{\n\tdeformVertexes text0\n\t{\n\t\tmap textures/x\n\t}\n}\n");
	{
		bsp_vert_t q[4] = {{.pos = {0, 0, 0}, .normal = {0, 0, 1}, .uv = {0, 0}}, {.pos = {8, 0, 0}, .normal = {0, 0, 1}, .uv = {1, 0}},
				   {.pos = {8, 8, 0}, .normal = {0, 0, 1}, .uv = {1, 1}}, {.pos = {0, 8, 0}, .normal = {0, 0, 1}, .uv = {0, 1}}};
		uint32_t qi[6] = {0, 1, 2, 0, 2, 3};
		R_ApplyDeforms(R_FindMaterial("textures/test/deforms", MAT_LIGHTMAP), q, 4, qi, 6, 0, 0);
		// z: move 1 (sin 0 = 0, base 1) * 2, then bulge sin(0.25 s * 162.97) * 4: s 0 -> 0, s 1 -> sin(41/1023 turns)
		float b1 = 4 * sinf(41 * 2 * (float)M_PI / 1023);
		float l = sqrtf(q[1].normal[0] * q[1].normal[0] + q[1].normal[1] * q[1].normal[1] + q[1].normal[2] * q[1].normal[2]);
		CHECK(fabsf(q[0].pos[2] - 2) < 1e-4f && fabsf(q[1].pos[2] - 2 - b1) < 1e-3f && fabsf(l - 1) < 1e-4f &&
		      (q[1].normal[0] != 0 || q[1].normal[1] != 0));
		R_ApplyDeforms(R_FindMaterial("textures/test/text", MAT_LIGHTMAP), q, 4, qi, 6, 10, 0);
		CHECK(qi[0] == 10 && qi[5] == 10);
	}
	R_ParseShaderText(
		"// comment\n"
		"textures/test/water\n{\n\tsurfaceparm trans\n\tsort water\n\tcull none\n"
		"\t{\n\t\trequires GL_MAX_TEXTURE_UNITS_ARB < 4 || ! GL_NV_texture_shader\n"
		"\t\tmap textures/sfx/damwater.jpg\n\t\ttcMod Scroll .05 0\n\t\ttcMod scale 4 4\n"
		"\t\trgbGen constlighting ( 0.6 0.8 1 )\n\t}\n"
		"\t{\n\t\trequires GL_ARB_texture_cube_map\n\t\tcubemap $renormalize\n\t}\n"
		"\t{\n\t\tmap clamp textures/sfx/overlay\n\t\tblendFunc add\n\tnextbundle\n"
		"\t\tmap textures/sfx/overlay2\n\t\tblendfunc blend\n\t\ttexEnvCombine\n\t\t{\n\t\t\trgb = REPLACE(Cp)\n\t\t}\n\t}\n}\n"
		"textures/test/sky\n{\n\tsurfaceparm sky\n\tskyParms env/hedgerow 512 -\n}\n"
		"textures/test/glass\n{\n\t{\n\t\tmap textures/x\n\t\tblendFunc GL_SRC_ALPHA GL_ONE_MINUS_SRC_ALPHA\n\t}\n}\n"
		"textures/test/water\n{\n\t{\n\t\tmap textures/second\n\t}\n}\n");
	const material_t *m = R_FindMaterial("Textures\\Test\\Water", MAT_LIGHTMAP);
	CHECK(m && m->num_stages == 2 && m->sort == 11 && m->cull == CULL_NONE); // the cube map stage is out
	const stage_t *s = &m->stages[0];
	CHECK(!strcmp(s->bundles[0].images[0], "textures/sfx/damwater.jpg") && s->bundles[0].num_tcmods == 2 &&
	      s->bundles[0].tcmods[0].type == TCMOD_SCROLL && s->bundles[0].tcmods[1].p[1] == 4);
	CHECK(s->rgbgen == RGBGEN_CONST && fabsf(s->color[1] - 0.4f) < 1e-6f && s->depth_write);
	s = &m->stages[1];
	CHECK(s->num_bundles == 2 && s->bundles[0].clamp_s && s->blend_src == BLEND_ONE && s->blend_dst == BLEND_ONE &&
	      s->bundles[1].combine == COMBINE_DECAL && !s->depth_write && s->rgbgen == RGBGEN_IDENTITY_LIGHTING);
	m = R_FindMaterial("textures/test/sky", MAT_VERTEX);
	CHECK(m->flags & MF_SKY && !strcmp(m->sky_box, "env/hedgerow") && m->sort == SORT_SKY);
	m = R_FindMaterial("textures/test/glass", MAT_LIGHTMAP);
	CHECK(m->sort == SORT_BLEND && m->num_stages == 1);
	m = R_FindMaterial("textures/test/plain.tga", MAT_LIGHTMAP); // no script: image times lightmap
	CHECK(m->flags & MF_IMPLICIT && m->stages[0].num_bundles == 2 && m->stages[0].bundles[1].map == MAP_LIGHTMAP);
	CHECK(R_FindMaterial("textures/test/plain", MAT_VERTEX)->stages[0].rgbgen == RGBGEN_EXACT_VERTEX);
	R_FreeMaterials();

	// the stock scripts (with the game data): every harbor material resolves, its sky has a box
	bsp_t b;
	if (!FS_FileExists("maps/mp/mp_harbor.bsp") || !Bsp_Load("maps/mp/mp_harbor.bsp", &b))
		return;
	R_InitMaterials();
	int scripted = 0, sky = 0, stages = 0;
	for (int i = 0; i < b.num_materials; i++) {
		m = R_FindMaterial(b.materials[i].name, MAT_LIGHTMAP);
		scripted += !(m->flags & MF_IMPLICIT);
		sky += m->sky_box[0] != 0;
		stages += m->num_stages;
	}
	CHECK(scripted > 0 && sky == 1 && stages >= b.num_materials - scripted);
	printf("mp_harbor: %d materials, %d from scripts or shader types, %d stages\n", b.num_materials, scripted, stages);
	// "<type>@<image>": shadertypes/world/metal.stype, its $texturename the whole name
	m = R_FindMaterial("textures/industrial/metal@baseboard1lit", MAT_LIGHTMAP);
	CHECK(!(m->flags & MF_IMPLICIT) && m->num_stages >= 1 &&
	      !strcmp(m->stages[0].bundles[0].images[0], "textures/industrial/metal@baseboard1lit"));
	// the stock 2D "white"/"black" (gfx.shader, hud.shader): vertex alpha, blended
	for (int i = 0; i < 2; i++) {
		m = R_FindMaterial(i ? "black" : "white", MAT_2D);
		printf("%s: %d stages, rgbgen %d alphagen %d blend %d %d color %.2f %.2f %.2f map %d\n", i ? "black" : "white",
		       m->num_stages, m->stages[0].rgbgen, m->stages[0].alphagen, m->stages[0].blend_src,
		       m->stages[0].blend_dst, m->stages[0].color[0], m->stages[0].color[1], m->stages[0].color[2],
		       m->stages[0].bundles[0].map);
		CHECK(m->num_stages == 1 && m->stages[0].alphagen == ALPHAGEN_VERTEX && m->stages[0].blend_src == BLEND_SRC_ALPHA);
	}
	// the 4-unit NVIDIA card's water: mp_ship's ocean is its waterMap stage alone (alpha from the
	// reflection), the rivers' alpha the vertex's; a wet wall's dot3 path falls back to 2 units
	m = R_FindMaterial("textures/sfx/mp_ship_ocean", MAT_LIGHTMAP);
	s = &m->stages[0];
	CHECK(m->num_stages == 1 && s->water && s->water_alpha && s->bundles[0].map == MAP_WATER &&
	      s->bundles[0].tcgen == TCGEN_VECTOR && !strcmp(s->cube[0], "env/watercolor") && !strcmp(s->cube[1], "env/mp_ship128") &&
	      s->water_parms.width == 64 && s->water_parms.world_w == 37 && s->water_parms.wind == 76 && s->water_parms.dir[0] == 1 &&
	      fabsf(s->water_parms.amplitude - 0.06f) < 1e-6f);
	m = R_FindMaterial("textures/sfx/stalingradwater", MAT_LIGHTMAP);
	CHECK(m->num_stages == 1 && m->stages[0].water && !m->stages[0].water_alpha);
	m = R_FindMaterial("textures/russia/walls/stalin_1wet", MAT_LIGHTMAP);
	for (int i = 0; i < m->num_stages; i++)
		CHECK(!m->stages[i].water && m->stages[i].num_bundles <= 2);
	// its normal map: opaque, mostly up (z in blue), moving with time
	water_t *w = R_WaterGet(&R_FindMaterial("textures/sfx/mp_ship_ocean", MAT_LIGHTMAP)->stages[0].water_parms);
	static uint32_t px[2][64 * 64];
	CHECK(w && R_WaterGet(&R_FindMaterial("textures/sfx/mp_ship_ocean", MAT_LIGHTMAP)->stages[0].water_parms) == w);
	CHECK(w && R_WaterUpdate(w, 1000, px[0]) && !R_WaterUpdate(w, 1000, px[1]) && R_WaterUpdate(w, 1500, px[1]));
	int up = 0, alpha = 0, moved = 0;
	for (int i = 0; i < 64 * 64; i++)
		up += (px[0][i] >> 16 & 255) > 200, alpha += px[0][i] >> 24 == 255, moved += px[0][i] != px[1][i];
	CHECK(up == 64 * 64 && alpha == 64 * 64 && moved > 1000);
	printf("water: %d of %d texels moved in 500 ms\n", moved, 64 * 64);
	Bsp_Free(&b);
	R_FreeMaterials();
}

// skeletons (with the game data): the base pose skins to the baked vertices; a stance anim puts
// the feet on the ground, a head and helmet follow the body's bones
// one clip posed at time (0..1) through a tree of it alone
static void pose_clip(dobj_t *d, const xanim_t *a, float time)
{
	scr_animtree_t *at = calloc(1, sizeof *at + 2 * sizeof at->entries[0]);
	at->name = "test", at->num_nodes = 2;
	at->entries[0].child_count = 1, at->entries[0].first_child = 1, at->entries[1].anim = a;
	xanim_tree_t *t = XAnim_CreateTree(at);
	XAnim_SetUser(0);
	if (a) {
		XAnim_SetGoalWeight(t, 1, 1, 0, 1, 0, 0);
		XAnim_SetTime(t, 1, time);
	}
	DObj_PoseTree(d, t, NULL, 0);
	XAnim_FreeTree(t);
	free(at);
}

// XAnimCalcAbsDelta (turret gunners): one weighted clip gives its own position, two equal goal
// weights average the translation and sum the yaw pairs
static void test_calc_abs_delta(void)
{
	const xanim_t *c[2] = {NULL, NULL};
	for (int i = 1, n = 0; i < XAnim_NumPlayerAnims() && n < 2; i++) {
		const xanim_t *a = XAnim_PlayerAnim(i) ? XAnim_Find(XAnim_PlayerAnim(i)) : NULL;
		if (a && a->has_delta && a->delta_trans.count > 1)
			c[n++] = a;
	}
	if (!c[1])
		return;
	scr_animtree_t *at = calloc(1, sizeof *at + 4 * sizeof at->entries[0]);
	at->name = "test", at->num_nodes = 4;
	at->entries[0].child_count = 1, at->entries[0].first_child = 1;
	at->entries[1].child_count = 2, at->entries[1].first_child = 2;
	at->entries[2].anim = c[0], at->entries[3].anim = c[1];
	xanim_tree_t *t = XAnim_CreateTree(at);
	XAnim_SetUser(1);
	XAnim_SetGoalWeight(t, 2, 1, 0, 1, 0, 0);
	XAnim_SetTime(t, 2, 0.5f);
	float rot[2], trans[3], r0[2], t0[3], r1[2], t1[3];
	XAnim_CalcAbsDelta(t, 1, rot, trans);
	XAnim_GetAbsDelta(c[0], r0, t0, 0.5f);
	CHECK(trans[0] == t0[0] && trans[1] == t0[1] && trans[2] == t0[2] && rot[0] == r0[0] && rot[1] == r0[1]);
	XAnim_SetGoalWeight(t, 3, 1, 0, 1, 0, 0);
	XAnim_SetTime(t, 3, 0.25f);
	XAnim_GetAbsDelta(c[1], r1, t1, 0.25f);
	XAnim_CalcAbsDelta(t, 1, rot, trans);
	float avg = (t0[0] + t1[0]) * 0.5f;
	CHECK(fabsf(trans[0] - avg) < 0.01f + 0.001f * fabsf(avg) && fabsf(rot[0] - (r0[0] + r1[0])) < 0.001f &&
	      fabsf(rot[1] - (r0[1] + r1[1])) < 0.001f); // the top level sums the yaw pairs unnormalized
	printf("calc abs delta: one clip %.2f, two %.2f (average %.2f)\n", t0[0], trans[0], avg);
	XAnim_FreeTree(t);
	free(at);
}

static void test_dobj(void)
{
	xmodel_t *body = XModel_Load("playerbody_american_airborne"), *head = XModel_Load("basehead2"),
		 *helmet = XModel_Load("USAirborneHelmet");
	if (!body || !head || !helmet) {
		XModel_Free(body), XModel_Free(head), XModel_Free(helmet);
		return;
	}
	static dobj_t d;
	const xmodel_t *models[3] = {body, head, helmet};
	DObj_Create(&d, models, NULL, 3);
	float worst = 0, head_z[2] = {1e9f, -1e9f};
	for (int m = 0; m < 2; m++)
		for (int s = 0; s < models[m]->lods[0].num_surfs; s++)
			for (int i = 0; i < models[m]->lods[0].surfs[s].num_verts; i++) {
				const xvert_t *v = &models[m]->lods[0].surfs[s].verts[i];
				float p[3], n[3];
				DObj_SkinVertex(&d, m, v, p, n);
				for (int k = 0; k < 3 && !m; k++)
					worst = fmaxf(worst, fabsf(p[k] - v->pos[k]));
				if (m)
					head_z[0] = fminf(head_z[0], p[2]), head_z[1] = fmaxf(head_z[1], p[2]);
			}
	// the body's base pose is its baked one; the head sits on its neck (it shares the neck chain)
	CHECK(worst < 0.01f && head_z[0] > 50 && head_z[1] < 80 && d.num_bones < body->num_bones + head->num_bones);
	// bones by name (hashed): case-insensitive, every bone finds itself (first of a name), missing -1
	int found = 1;
	for (int i = 0; i < d.num_bones; i++)
		found &= DObj_Bone(&d, d.bones[i].name) <= i && !Q_stricmp(d.bones[DObj_Bone(&d, d.bones[i].name)].name, d.bones[i].name);
	CHECK(found && DObj_Bone(&d, "BIP01 HEAD") == DObj_Bone(&d, "bip01 head") && DObj_Bone(&d, "bip01 head") >= 0 &&
	      DObj_Bone(&d, "no such bone") == -1 && d.root == DObj_Bone(&d, "tag_origin"));
	printf("dobj: %d bones (body %d, head %d), head %.1f..%.1f\n", d.num_bones, body->num_bones, head->num_bones,
	       head_z[0], head_z[1]);
	CHECK(XAnim_NumPlayerAnims() == 254 && !strcmp(XAnim_PlayerAnim(122), "pb_stand_alert") &&
	      !XAnim_PlayerAnim(5) && !strcmp(XAnim_PlayerAnim(253), "pt_stand_shoot"));
	{ // strafe clips (the script's "strafing left/right" blocks): 92 combatrun left, 91 right, 94 forward
		int l = -1, r = -1, f = -1;
		for (int i = 1; i < XAnim_NumPlayerAnims(); i++)
			if (XAnim_PlayerAnim(i)) {
				if (!strcmp(XAnim_PlayerAnim(i), "pb_stand_shoot_walk_left"))
					l = XAnim_PlayerAnimStrafe(i);
				if (!strcmp(XAnim_PlayerAnim(i), "pb_stand_shoot_walk_right"))
					r = XAnim_PlayerAnimStrafe(i);
				if (!strcmp(XAnim_PlayerAnim(i), "pb_stand_shoot_walk_forward"))
					f = XAnim_PlayerAnimStrafe(i);
			}
		CHECK(l == 1 && r == 2 && f == 0);
	}
	{ // movetype bits by the game module's name table: turnright 14, turnleft 15, climbup 16, climbdown 17
		int up = -1, down = -1;
		for (int i = 1; i < XAnim_NumPlayerAnims(); i++)
			if (XAnim_PlayerAnim(i)) {
				if (!strcmp(XAnim_PlayerAnim(i), "pb_climbup"))
					up = XAnim_PlayerAnimMovetypes(i);
				if (!strcmp(XAnim_PlayerAnim(i), "pb_climbdown"))
					down = XAnim_PlayerAnimMovetypes(i);
			}
		CHECK(up == 1 << 16 && down == 1 << 17);
	}
	{ // a run clip moves the feet smoothly: keys kept in one hemisphere (0x4833a0), else the lerp
	  // between q and -q collapsed halfway (a one-frame pop of the legs)
		const xanim_t *run = XAnim_Find("pb_combatrun_forward_loop");
		int lf = DObj_Bone(&d, "bip01 l foot"), spikes = 0;
		float p[3][3] = {{0}};
		for (int i = 0; run && lf >= 0 && i <= (run->keys - 1) * 20; i++) {
			pose_clip(&d, run, i * 0.05f / (run->keys - 1));
			memmove(p[0], p[1], sizeof p[0] * 2), memcpy(p[2], d.t[lf], sizeof p[2]);
			for (int k = 0; k < 3 && i >= 2; k++)
				spikes += fabsf(p[1][k] - (p[0][k] + p[2][k]) / 2) > 2;
		}
		CHECK(run && lf >= 0 && !spikes);
	}
	{ // the weapon's hand: the stand reload takes it left at frame 1 and back at 61
		const xanim_t *r = XAnim_Find("pt_reload_stand_rifle"), *f = XAnim_Find("pt_rifle_fire");
		CHECK(r && r->gunhand[0] == 1 && r->gunhand[1] == 61 && f && f->gunhand[0] == 17 && f->gunhand[1] == -1);
	}
	static const struct {
		int anim;
		float head_min, head_max;
	} stances[] = {{122, 55, 72}, {111, 30, 52}, {45, 0, 25}}; // stand, crouch, prone
	for (int i = 0; i < 3; i++) {
		xanim_t *a = XAnim_Load(XAnim_PlayerAnim(stances[i].anim));
		pose_clip(&d, a, 0);
		int lt = DObj_Bone(&d, "bip01 l toe0"), rt = DObj_Bone(&d, "bip01 r toe0"), h = DObj_Bone(&d, "bip01 head");
		CHECK(a && lt >= 0 && rt >= 0 && h >= 0 && fabsf(d.t[lt][2]) < 3 && fabsf(d.t[rt][2]) < 3 &&
		      d.t[h][2] > stances[i].head_min && d.t[h][2] < stances[i].head_max);
		if (a && h >= 0)
			printf("%s: head at %.1f, toes %.1f %.1f\n", a->name, d.t[h][2], d.t[lt][2], d.t[rt][2]);
		XAnim_Free(a);
	}
	XModel_Free(body), XModel_Free(head), XModel_Free(helmet);

}

// the stock HUD menus (with the game data): defines expanded, items read
static void test_menus(void)
{
	if (!Menu_Load("ui_mp/hud.txt"))
		return;
	const menu_t *c = Menu_Find("Compass"), *w = Menu_Find("weaponinfo");
	CHECK(c && c->rect[0] == -25 && c->rect[1] == 345 && c->rect[2] == 160 && c->num_items == 6 &&
	      !strcmp(c->items[0].background, "gfx/hud/hud@compassback.tga") && c->items[0].ownerdraw == 84 &&
	      c->items[3].rect[0] == 60);
	const menu_item_t *ammo = NULL;
	for (int i = 0; w && i < w->num_items; i++)
		if (!strcmp(w->items[i].name, "ammotex"))
			ammo = &w->items[i];
	CHECK(ammo && ammo->ownerdraw == 5 && ammo->textstyle == 3 && ammo->textscale > 0.209f && ammo->textscale < 0.211f &&
	      ammo->visible && ammo->decoration);
	CHECK(Menu_Find("Health") && Menu_Find("stance") && Menu_Find("Cursorhints") && Menu_FontSize(0.21f) == 12);
	printf("hud menus: %d\n", Menu_Count());
}

static void test_messages(void)
{
	// SEH_LocalizeTextMessage: a key's %s takes the next run; literal runs after 0x15
	CHECK(!strcmp(Loc_Message("MPSCRIPT_JOINED_ALLIES\025Bob"), "Bob Joined Allies"));
	CHECK(!strcmp(Loc_Message("\025a %s b\025c %s d\025e"), "a c e d b")); // nested, newest first
	CHECK(!strcmp(Loc_Message("\025a %s\025\026b %s"), "a b %s")); // 0x16: b's %s stays text
	CHECK(!strcmp(Loc_Message("plain text"), "plain text"));
	// game messages wrap into lines of even length: 100 characters at width 70 -> 2 x 50
	char msg[128] = "";
	for (int i = 0; i < 20; i++)
		strcat(msg, "word ");
	Con_GameMessage(1000, 1, msg);
	CHECK(!strcmp(Con_Line(2), "word word word word word word word word word word") &&
	      !strcmp(Con_Line(1), "word word word word word word word word word word"));
	Con_GameMessage(1000, 1, "a\n^1b");
	CHECK(!strcmp(Con_Line(2), "a") && !strcmp(Con_Line(1), "^1b^7")); // the padding's color stays
	// center prints: "You killed", a break at the first blank from the 75th character, priority
	CG_CenterPrint(1000, "CGAME_YOUKILLED\025^1%s^7 Bob^7\024" "CGAME_TEAMMATE", 400, 9.6f, 1);
	CHECK(!strcmp(CG_CenterPrintText(), "You killed ^1TEAMMATE^7 Bob^7"));
	CG_CenterPrint(1000, "\025low", 400, 9.6f, 0);
	CHECK(!strcmp(CG_CenterPrintText(), "You killed ^1TEAMMATE^7 Bob^7"));
	memset(msg, 0, sizeof msg);
	for (int i = 0; i < 16; i++)
		strcat(msg, "word ");
	CG_CenterPrint(1000, msg, 400, 9.6f, 1);
	CHECK(CG_CenterPrintText()[73] == 'd' && CG_CenterPrintText()[74] == '\n' && !strchr(CG_CenterPrintText() + 75, '\n'));
}

static usercmd_t frame_cmd(void) // one client frame of 16 ms, then a command
{
	usercmd_t c;
	Cbuf_Execute();
	CL_Frame(16);
	CL_CreateCmd(&c, 0, NULL);
	return c;
}

// the mouse per command (CL_MouseMove 0x40b240): yaw by sensitivity x m_yaw, m_filter halves a
// lone frame's motion over two, +strafe moves sideways (m_side), no cl_freelook moves forward
// (m_forward), cl_mouseAccel adds the rate per msec to the sensitivity
static void test_mouse(void)
{
	Cbuf_AddText("set sensitivity 5; set m_filter 0; set cl_mouseAccel 0; set cl_freelook 1\n");
	usercmd_t a = frame_cmd(), b;
	CL_MouseMove(10, 0);
	b = frame_cmd();
	CHECK(((b.angles[1] - a.angles[1]) & 65535) == ANGLE2SHORT(-1.1f) && b.angles[0] == a.angles[0]);
	Cbuf_AddText("set m_filter 1\n");
	frame_cmd(), a = frame_cmd();
	CL_MouseMove(20, 0);
	b = frame_cmd();
	usercmd_t c = frame_cmd();
	CHECK(((b.angles[1] - a.angles[1]) & 65535) == ANGLE2SHORT(-1.1f) && ((c.angles[1] - b.angles[1]) & 65535) == ANGLE2SHORT(-1.1f));
	Cbuf_AddText("set m_filter 0; +strafe\n");
	frame_cmd();
	CL_MouseMove(40, 0);
	b = frame_cmd();
	CHECK(b.right == 50);
	Cbuf_AddText("-strafe; set cl_freelook 0\n");
	frame_cmd();
	CL_MouseMove(0, 10);
	b = frame_cmd();
	CHECK(b.forward == -12);
	Cbuf_AddText("set cl_freelook 1; set cl_mouseAccel 1\n");
	a = frame_cmd();
	CL_MouseMove(16, 0); // 1 per msec: 6 for the sensitivity
	b = frame_cmd();
	CHECK(((b.angles[1] - a.angles[1] - ANGLE2SHORT(-16 * 6 * 0.022f) + 1) & 65535) <= 2); // the view angle rounded
	Cbuf_AddText("set cl_mouseAccel 0\n");
	frame_cmd();
}

static void test_ui_items(void);
static void test_first_person_view(void);
static void test_browser(void);

static void test_keys(void)
{
	Key_Init();
	CL_InitInput();
	CHECK(Key_StringToKeynum("SPACE") == 32 && Key_StringToKeynum("f") == 'f' && Key_StringToKeynum("F") == 'F' &&
	      Key_StringToKeynum("mouse1") == K_MOUSE1 && Key_StringToKeynum("0x41") == 0x41 &&
	      Key_StringToKeynum("233") == 138 && Key_StringToKeynum("bogus") == -1);
	CHECK(!strcmp(Key_KeynumToString('f', 0), "F") && !strcmp(Key_KeynumToString(32, 0), "SPACE") &&
	      !strcmp(Key_KeynumToString(32, 1), "KEY_SPACE") && !strcmp(Key_KeynumToString(';', 0), "SEMICOLON") &&
	      !strcmp(Key_KeynumToString(';', 1), ";") && !strcmp(Key_KeynumToString(128, 1), "\xb5") &&
	      !strcmp(Key_KeynumToString(255, 0), "0xff"));
	// bind lowers the key, unbind doesn't (an empty binding, not none)
	Cbuf_AddText("bind F +activate\nbind SPACE +gostand\nbind w +forward\nbind MOUSE2 \"toggle cl_run\"\nunbind F\n");
	Cbuf_Execute();
	CHECK(Key_Binding('f') && !strcmp(Key_Binding('f'), "+activate") && Key_Binding('F') && !*Key_Binding('F') &&
	      !strcmp(Key_Binding(K_MOUSE2), "toggle cl_run"));
	// [{command}] -> [key names] (the brackets stay): translated, two keys joined by "or", else unchanged
	CHECK(!strcmp(Key_InsertBindings("Press [{+activate}] to respawn"), "Press [F] to respawn"));
	CHECK(!strcmp(Key_InsertBindings("[{+gostand}] [{+activate}]"), "[Space] [{+activate}]"));
	Cbuf_AddText("bind x +activate\n");
	Cbuf_Execute();
	CHECK(!strcmp(Key_InsertBindings("[{+activate}]"), "[F or X]"));
	CHECK(!strcmp(Key_InsertBindings("[{+melee}]"), "[{+melee}]") && !strcmp(Key_InsertBindings("[{+foo}]"), "[{+foo}]"));
	// cursor hint texts: the use keys into "[%s]", then the weapon's name
	int bound;
	CHECK(!strcmp(Key_CommandKeys("+activate", &bound), "F or X") && bound == 2);
	CHECK(!strcmp(CG_HintFill(Loc_Find("CGAME_PICKUPNEWWEAPON"), "F or X", "Kar98k"), "Hold USE [F or X] to pick up the Kar98k"));
	CHECK(!strcmp(CG_HintFill("Press [%S] to use %", "%s", NULL), "Press [%s] to use %"));
	CHECK(!strcmp(CG_HintFill("no keys", "F", "x"), "no keys"));
	// damage kick: 5..90 degrees (damage / 5), in over 100 ms, back over 400; no direction: up
	playerstate_t kp = {0};
	float ka[3] = {0};
	CG_ClearDamage();
	test_first_person_view();
	// the UI: a script menu opens with the focus, the cursor focuses items (their onFocus shows
	// the weapon's text), execKey and Escape close it
	CHECK(UI_LoadMenus("ui_mp/scriptmenus/weapon_german.menu") && UI_Open("weapon_german") && UI_Active());
	menu_t *wm = Menu_Find("weapon_german");
	const menu_item_t *mp40_info = NULL, *kar_info = NULL;
	for (int i = 0; wm && i < wm->num_items; i++)
		if (!strcmp(wm->items[i].name, "mp40_info"))
			mp40_info = &wm->items[i];
		else if (!strcmp(wm->items[i].name, "kar98k_info"))
			kar_info = &wm->items[i];
	CHECK(mp40_info && kar_info && !mp40_info->visible);
	UI_SetCursor(320, 240);
	UI_MouseMove(-200, -90); // onto "2. MP40" (112 144 160 23)
	CHECK(mp40_info && mp40_info->visible && !kar_info->visible);
	// Tab/arrows (Menu_SetNext/PrevCursorItem): from the focused item to the next that takes the
	// focus (hidden by its showCvar: skipped), a mouse move to its corner; back again. Each key
	// first moves the mouse at the cursor (which would refocus the item under it): moved off.
	UI_SetCursor(5, 5);
	Cvar_Set("scr_allow_mp40", "1");
	Cvar_Set("scr_allow_mp44", "0");
	Cvar_Set("scr_allow_kar98ksniper", "1");
	UI_KeyEvent(K_TAB, 1);
	CHECK(wm && wm->items[wm->cursor_item].focus && !strcmp(wm->items[wm->cursor_item].name, "button_kar98ksniper") &&
	      !mp40_info->visible);
	UI_KeyEvent(K_UPARROW, 1);
	CHECK(!strcmp(wm->items[wm->cursor_item].name, "button_mp40") && wm->items[wm->cursor_item].focus);
	// fades: fadeInAmount is 0 (no stock menu sets it): fadein shows at the alpha it has, fadeout
	// takes fadeAmount off each fadeCycle and hides at 0, and later fadeins stay invisible
	menu_item_t *fi = NULL; // a text item (shader-only items don't fade)
	for (int i = 0; wm && i < wm->num_items; i++)
		if (!strcmp(wm->items[i].name, "weapon_propertiestext"))
			fi = &wm->items[i];
	UI_RunScript(wm, NULL, "\"fadein\" \"weapon_propertiestext\" ; ");
	float a0 = fi->forecolor[3];
	UI_Draw(100000);
	CHECK(fi->visible && fi->forecolor[3] == a0 && a0 > 0);
	UI_RunScript(wm, NULL, "\"fadeout\" \"weapon_propertiestext\" ; ");
	UI_Draw(100100);
	CHECK(fi->visible && fabsf(fi->forecolor[3] - (a0 - 0.1f)) < 1e-5f);
	for (int t = 0; t < 30; t++)
		UI_Draw(100200 + t * 20);
	CHECK(!fi->visible && fi->forecolor[3] <= 0);
	UI_RunScript(wm, NULL, "\"fadein\" \"weapon_propertiestext\" ; ");
	UI_Draw(101000);
	CHECK(fi->visible && fi->forecolor[3] <= 0);
	UI_KeyEvent(K_ESCAPE, 1); // not fullscreen: everything closes
	CHECK(!UI_Active() && !wm->visible);
	UI_Open("weapon_german");
	UI_KeyEvent('1', 1); // execKey "1": answer and close
	CHECK(!UI_Active());
	test_ui_items();
	test_browser();
	CG_DamageFeedback(255, 255, 100, 1000, 1000);
	CG_DamageKick(&kp, 1050, ka);
	CHECK(fabsf(ka[0] + 15) < 1e-4f && ka[2] == 0);
	ka[0] = 0, CG_DamageKick(&kp, 1300, ka);
	CHECK(fabsf(ka[0] + 5) < 1e-4f);
	ka[0] = 0, CG_DamageKick(&kp, 1500, ka);
	CHECK(ka[0] == 0);
	CG_DamageFeedback(0, 0, 10, 2000, 2000); // from straight ahead (view angles 0): pitch down by the minimum 5
	ka[0] = 0, CG_DamageKick(&kp, 2100, ka);
	CHECK(fabsf(ka[0] - 5) < 1e-4f && fabsf(ka[2]) < 1e-4f);
	CG_ClearDamage();
	// a press halfway into a frame moves half (CL_KeyState), held keys fully, a release the part held
	usercmd_t c = frame_cmd();
	int t = CL_RealTime();
	Key_Event('w', 1, t + 8);
	c = frame_cmd();
	CHECK(c.forward == 63);
	c = frame_cmd();
	CHECK(c.forward == 127);
	Key_Event('w', 0, CL_RealTime() + 4);
	c = frame_cmd();
	CHECK(c.forward == 31);
	c = frame_cmd();
	CHECK(c.forward == 0 && !(c.buttons & 0x10)); // cl_run 1: not aiming
	// stance: +gostand jumps when standing, stands up when crouched; +prone overrides and locks it
	Key_Event(' ', 1, CL_RealTime());
	c = frame_cmd();
	CHECK(c.up == 127);
	Key_Event(' ', 0, CL_RealTime());
	Cbuf_AddText("gocrouch\n");
	c = frame_cmd();
	CHECK(c.up == -127 && (c.wbuttons & 0xc2) == 0x80 && Cvar_VariableIntegerValue("cl_stance") == 1);
	Key_Event(' ', 1, CL_RealTime());
	c = frame_cmd();
	CHECK(c.up == 0 && !(c.wbuttons & 0xc0) && Cvar_VariableIntegerValue("cl_stance") == 0);
	Key_Event(' ', 0, CL_RealTime());
	Cbuf_AddText("+prone\ntogglecrouch\n");
	c = frame_cmd();
	CHECK((c.wbuttons & 0xc2) == 0x42 && c.up == -127 && Cvar_VariableIntegerValue("cl_stance") == 0 &&
	      Cvar_VariableIntegerValue("cl_stanceTemp") == 1);
	Cbuf_AddText("-prone\n+speed\n");
	c = frame_cmd();
	CHECK(!(c.wbuttons & 0xc2) && (c.buttons & 0x10)); // +speed with cl_run 1: aiming down the sights
	Cbuf_AddText("-speed\n");
	Key_Event(K_MOUSE2, 1, CL_RealTime());
	c = frame_cmd();
	CHECK(Cvar_VariableIntegerValue("cl_run") == 0 && (c.buttons & 0x10));
}

static void type(const char *s)
{
	for (; *s; s++)
		Con_CharEvent((unsigned char)*s);
}

static void Alpha_f(void) {}

static void test_console(void)
{
	Con_Init();
	Com_Printf("console line\n");
	CHECK(!strcmp(Con_Line(1), "console line"));
	{ // condump: from the first written line, trailing spaces gone
		char home[] = "/tmp/libcod1-condumpXXXXXX", old[1024], path[1100];
		static char buf[1 << 17];
		CHECK(mkdtemp(home) != NULL);
		SDL_strlcpy(old, Cvar_VariableString("fs_homepath"), sizeof old);
		Cvar_Set("fs_homepath", home);
		Com_Printf("trailing   \n");
		Cbuf_AddText("condump dump.txt\n");
		Cbuf_Execute();
		Cvar_Set("fs_homepath", old);
		snprintf(path, sizeof path, "%s/main/dump.txt", home);
		FILE *f = fopen(path, "rb");
		size_t n = f ? fread(buf, 1, sizeof buf - 1, f) : 0;
		buf[n] = 0;
		if (f)
			fclose(f);
		CHECK(buf[0] && buf[0] != '\n' && strstr(buf, "console line\ntrailing\n"));
		remove(path);
		snprintf(path, sizeof path, "%s/main", home);
		remove(path), remove(home);
	}
	// ` toggles; while open, keys edit the line instead of running binds
	Key_SetBinding('x', "log bound");
	log_buf[0] = 0;
	Key_Event('`', 1, 0);
	Key_Event('`', 0, 0);
	CHECK(Con_IsOpen());
	Key_Event('x', 1, 0);
	Key_Event('x', 0, 0);
	Cbuf_Execute();
	CHECK(!log_buf[0]);
	// not in a game: a plain line runs as a command, echoed as "]\line"
	type("log abc");
	Con_Key(K_ENTER, 0);
	Cbuf_Execute();
	CHECK(!strcmp(log_buf, "abc|") && !strcmp(Con_Line(1), "]\\log abc") && !strcmp(Con_FieldText(NULL), ""));
	// history, editing: ^A home, insert, ^E end, backspace, left + delete, overstrike
	Con_Key(K_UPARROW, 0);
	int cursor;
	CHECK(!strcmp(Con_FieldText(&cursor), "\\log abc") && cursor == 8);
	Con_CharEvent(1);
	type("/");
	Con_CharEvent(5);
	Con_CharEvent(8);
	Con_Key(K_LEFTARROW, 0);
	Con_Key(K_DEL, 0);
	CHECK(!strcmp(Con_FieldText(&cursor), "/\\log a") && cursor == 7);
	Con_Key(K_INS, 0);
	Con_Key(K_HOME, 0);
	type("zz");
	Con_Key(K_INS, 0);
	CHECK(!strcmp(Con_FieldText(&cursor), "zzlog a") && cursor == 2);
	Con_Key(K_DOWNARROW, 0);
	CHECK(!strcmp(Con_FieldText(NULL), "")); // past the newest: the empty slot
	// tab completion: the common prefix and a list, then a unique one with a blank
	Cmd_AddCommand("zz_alpha", Alpha_f);
	Cmd_AddCommand("zz_beta", Alpha_f);
	type("zz_");
	Con_Key(K_TAB, 0);
	CHECK(!strcmp(Con_FieldText(NULL), "\\zz_") && !strcmp(Con_Line(2), "    zz_beta") && !strcmp(Con_Line(1), "    zz_alpha")); // newest first
	type("a");
	Con_Key(K_TAB, 0);
	CHECK(!strcmp(Con_FieldText(&cursor), "\\zz_alpha ") && cursor == 10);
	Con_CharEvent(3); // ^C clears
	// in a game: plain text is said
	type("hello");
	Con_Key(K_ENTER, 1);
	Cmd_AddCommand("cmd", Log_f);
	log_buf[0] = 0;
	Cbuf_Execute();
	CHECK(!strcmp(log_buf, "say hello|"));
	Cmd_RemoveCommand("cmd");
	// scrolling back and to the bottom
	Con_Key(K_PGUP, 0);
	CHECK(Con_Scrolled() == 2);
	Con_Key(K_END, 0); // ctrl only
	CHECK(Con_Scrolled() == 2);
	Con_Key(K_PGDN, 0);
	CHECK(Con_Scrolled() == 0);
	Key_Event('~', 1, 0);
	Key_Event('~', 0, 0);
	CHECK(!Con_IsOpen());
	// chat (messagemode): keys and characters edit its own line, binds don't run, Escape closes
	// and clears; Enter closes too (nothing is sent without a server)
	Cbuf_AddText("messagemode\n");
	Cbuf_Execute();
	log_buf[0] = 0;
	Key_Event('x', 1, 0);
	Key_Event('x', 0, 0);
	type("hi x");
	Key_Event(K_LEFTARROW, 1, 0);
	Key_Event(K_LEFTARROW, 0, 0);
	Key_Event(K_BACKSPACE, 1, 0); // the editing key itself does nothing; ^H is the character
	Con_CharEvent(8);
	Cbuf_Execute();
	CHECK(Con_ChatOpen() && !log_buf[0] && !strcmp(Con_ChatText(), "hix") && !strcmp(Con_FieldText(NULL), ""));
	Key_Event(K_ESCAPE, 1, 0);
	CHECK(!Con_ChatOpen() && !Con_ChatText());
	Cbuf_AddText("messagemode2\n");
	Cbuf_Execute();
	CHECK(Con_ChatOpen() && !strcmp(Con_ChatText(), ""));
	Key_Event(K_ENTER, 1, 0);
	CHECK(!Con_ChatOpen());
	Key_SetBinding('x', NULL);
}

static const menu_item_t *ui_item(const char *menu, const char *text)
{
	const menu_t *m = Menu_Find(menu);
	for (int i = 0; m && i < m->num_items; i++)
		if (!strcmp(m->items[i].text, text))
			return &m->items[i];
	return NULL;
}

// the options menus: their cvar items (yes/no, multi, slider, bind, edit field), the out-of-bounds
// click on the menu underneath
static void test_ui_items(void)
{
	CHECK(UI_LoadMenus("ui_mp/menus.txt"));
	// the 1.2+ menu fixes (menu_patches): Allow Downloading, popups not reopening joinserver
	const menu_item_t *dl = ui_item("options_multi", "Allow Downloading");
	CHECK(dl && !Q_stricmp(dl->cvar, "cl_allowdownload") && dl->rect[1] == 185);
	CHECK(Menu_Find("password_popmenu") && !strstr(Menu_Find("password_popmenu")->on_esc, "joinserver"));
	Cvar_Get("ui_multiplayer", "1", CVAR_ROM);
	CHECK(UI_LoadMenus("ui_mp/scriptmenus/team_britishgerman.menu") && UI_Open("team_britishgerman"));
	UI_SetCursor(0, 0);
	UI_MouseMove(140, 82); // its Main Menu tab
	UI_KeyEvent(K_MOUSE1, 1);
	UI_KeyEvent(K_MOUSE1, 0);
	CHECK(Menu_Find("main")->visible);
	UI_SetCursor(0, 0);
	UI_MouseMove(400, 287); // @MENU_OPTIONS (385 280 250 15)
	UI_KeyEvent(K_MOUSE1, 1);
	UI_KeyEvent(K_MOUSE1, 0);
	const menu_t *look = Menu_Find("options_look");
	CHECK(look && look->visible && look->focus && !strcmp(UI_FocusedMenu(), "options_look"));
	const menu_item_t *sound = ui_item("options_menu", "@MENU_SOUND");
	CHECK(sound && sound->focus); // under the cursor, in the menu underneath
	// yes/no "Free Look": a click toggles it; the item at 5 100 in the window at 5 75
	Cvar_Set("cl_freelook", "1");
	UI_SetCursor(0, 0);
	UI_MouseMove(300, 181);
	CHECK(ui_item("options_look", "@MENU_FREE_LOOK")->focus);
	UI_KeyEvent(K_MOUSE1, 1);
	CHECK(Cvar_VariableValue("cl_freelook") == 0);
	UI_KeyEvent(K_ENTER, 1);
	CHECK(Cvar_VariableValue("cl_freelook") == 1);
	// slider "sensitivity" 1..30: (cursor - bar's left) / 96 of the range, clamped to the bar (the
	// original let a click outside the bar set any value)
	const menu_item_t *sens = ui_item("options_look", "@MENU_MOUSE_SENSITIVITY");
	UI_MouseMove(0, 45); // y 226, past the bar's right end
	CHECK(sens && sens->focus);
	UI_KeyEvent(K_MOUSE1, 1);
	CHECK(Cvar_VariableValue("sensitivity") == 30);
	// bind "Look Up": click, then a key binds it; Backspace clears
	Cbuf_AddText("unbind PGUP\\nunbind PGDN\\n");
	Cbuf_Execute();
	UI_SetCursor(0, 0);
	UI_MouseMove(300, 121);
	CHECK(ui_item("options_look", "@MENU_LOOK_UP")->focus);
	UI_KeyEvent(K_MOUSE1, 1);
	UI_KeyEvent('k', 1);
	CHECK(Key_Binding('k') && !strcmp(Key_Binding('k'), "+lookup"));
	UI_KeyEvent(K_ENTER, 1);
	UI_KeyEvent('j', 1); // a second key
	int keys[2];
	CHECK(Key_CommandKeyNums("+lookup", keys) >= 0 && keys[0] == 'j' && keys[1] == 'k');
	UI_KeyEvent(K_ENTER, 1);
	UI_KeyEvent('l', 1); // a third: both cleared, only it
	CHECK(Key_CommandKeyNums("+lookup", keys) >= 0 && keys[0] == 'l' && keys[1] == -1 && !*Key_Binding('k'));
	UI_KeyEvent(K_ENTER, 1);
	UI_KeyEvent(K_BACKSPACE, 1);
	CHECK(Key_CommandKeyNums("+lookup", keys) >= 0 && keys[0] == -1);
	UI_KeyEvent(K_ESCAPE, 1); // a bind item under the cursor takes Escape too: nothing closes
	CHECK(look->visible);
	// the Multiplayer options (a click on the left list goes to options_menu: out of bounds of options_look)
	UI_SetCursor(0, 0);
	UI_MouseMove(400, 287);
	UI_KeyEvent(K_ESCAPE, 1); // options_menu's onESC: back to main
	CHECK(!look->visible && Menu_Find("main")->visible);
	UI_SetCursor(0, 0);
	UI_MouseMove(400, 257); // @MENU_MULTIPLAYER_OPTIONS
	UI_KeyEvent(K_MOUSE1, 1);
	CHECK(Menu_Find("options_multi")->visible);
	// multi "rate" { 2500 3000 4000 5000 25000 }: the next setting, wrapping (Mouse2 too)
	Cvar_Set("rate", "25000");
	UI_SetCursor(0, 0);
	UI_MouseMove(300, 326); // 5 245
	UI_KeyEvent(K_MOUSE1, 1);
	CHECK(!strcmp(Cvar_VariableString("rate"), "2500"));
	UI_KeyEvent(K_MOUSE2, 1);
	CHECK(!strcmp(Cvar_VariableString("rate"), "3000"));
	// edit field "ui_name" (maxChars 32): a click starts editing in overstrike mode from 0
	Cvar_Set("ui_name", "abc");
	UI_SetCursor(0, 0);
	UI_MouseMove(300, 341); // 5 260
	UI_KeyEvent(K_MOUSE1, 1);
	UI_KeyEvent('x' | K_CHAR_FLAG, 1);
	CHECK(!strcmp(Cvar_VariableString("ui_name"), "xbc"));
	UI_KeyEvent(K_INS, 1); // insert mode
	UI_KeyEvent('y' | K_CHAR_FLAG, 1);
	UI_KeyEvent(K_END, 1);
	UI_KeyEvent('z' | K_CHAR_FLAG, 1);
	UI_KeyEvent(8 | K_CHAR_FLAG, 1);
	UI_KeyEvent(K_HOME, 1);
	UI_KeyEvent(K_DEL, 1);
	CHECK(!strcmp(Cvar_VariableString("ui_name"), "ybc"));
	UI_KeyEvent(K_ENTER, 1); // ends the editing: keys go to the menu again
	UI_KeyEvent('q' | K_CHAR_FLAG, 1);
	CHECK(!strcmp(Cvar_VariableString("ui_name"), "ybc"));
	UI_CloseAll();
	CHECK(!UI_Active());
}


static const char *fake_status = "\\sv_hostname\\Alpha\\g_gametype\\sd\\pswrd\\1\\mapname\\mp_depot\\zz\\9";

// a fake server on 127.0.0.1 answering "getinfo" (Q3's infoResponse) and "getstatus"
static int fake_server(int *port)
{
	int s = socket(AF_INET, SOCK_DGRAM, 0);
	struct sockaddr_in a = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
	socklen_t l = sizeof a;
	bind(s, (struct sockaddr *)&a, sizeof a);
	getsockname(s, (struct sockaddr *)&a, &l);
	fcntl(s, F_SETFL, O_NONBLOCK);
	*port = ntohs(a.sin_port);
	return s;
}

static void fake_answer(int s, const char *info)
{
	char buf[1400], out[1400];
	struct sockaddr_in from;
	socklen_t l = sizeof from;
	int n = recvfrom(s, buf, sizeof buf - 1, 0, (struct sockaddr *)&from, &l);
	if (n < 4)
		return;
	buf[n] = 0;
	if (strstr(buf + 4, "getinfo") == buf + 4) {
		n = snprintf(out, sizeof out, "\xff\xff\xff\xffinfoResponse\n%s", info);
		sendto(s, out, n, 0, (struct sockaddr *)&from, l);
	} else if (!strcmp(buf + 4, "getstatus")) { // SVC_Status: the info, then a line per player
		n = snprintf(out, sizeof out, "\xff\xff\xff\xffstatusResponse\n%s\n%s", fake_status, "5 50 \"Bob\"\n7 80 \"Al\"\n");
		sendto(s, out, n, 0, (struct sockaddr *)&from, l);
	}
}

static void browser_frames(int n, int s1, const char *i1, int s2, const char *i2)
{
	for (int i = 0; i < n; i++) {
		fake_answer(s1, i1);
		fake_answer(s2, i2);
		CL_Frame(20);
		UI_Draw(CL_RealTime()); // the refresh, and the list box's rows (endPos) as painted
		usleep(1000);
	}
}

static int key_cmp(const void *a, const void *b) { return *(const int *)a / 10 - *(const int *)b / 10; }

// LAN discovery: a broadcast (SDL3_net socket with broadcast allowed) reaches a server on this
// machine; skipped when the port is taken (a server may be running)
static void test_broadcast(void)
{
	int s = socket(AF_INET, SOCK_DGRAM, 0);
	struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(PORT_SERVER + 3), .sin_addr.s_addr = htonl(INADDR_ANY)};
	if (bind(s, (struct sockaddr *)&a, sizeof a)) {
		printf("test_broadcast: skipped, port %d taken\n", PORT_SERVER + 3);
		close(s);
		return;
	}
	fcntl(s, F_SETFL, O_NONBLOCK);
	NET_Broadcast(PORT_SERVER + 3, "getinfo xxx");
	char buf[64] = "";
	int n = -1;
	for (int i = 0; i < 100 && n < 0; i++, usleep(1000))
		n = recv(s, buf, sizeof buf - 1, 0);
	CHECK(n == 15 && !memcmp(buf, "\xff\xff\xff\xffgetinfo xxx", 15));
	close(s);
}

static void test_browser(void)
{
	FILE *f;
	char home[] = "/tmp/libcod1-browserXXXXXX", v[64];
	CHECK(mkdtemp(home) != NULL);
	char base[1024];
	SDL_strlcpy(base, Cvar_VariableString("fs_basepath"), sizeof base);
	Cvar_Set("fs_homepath", home); // servercache.dat: none (home, then base)
	Cvar_Set("fs_basepath", home);
	LAN_Init();
	Cvar_Set("fs_basepath", base);
	Cbuf_AddText("set ui_netSource 2\n");
	Cbuf_Execute();
	log_buf[0] = 0;
	Cmd_AddCommand("connect", Log_f);
	int p1, p2, s1 = fake_server(&p1), s2 = fake_server(&p2);
	const char *i1 = "\\protocol\\1\\hostname\\beta\\mapname\\mp_harbor\\clients\\3\\sv_maxclients\\20\\gametype\\dm\\pswrd\\0";
	const char *i2 = "\\protocol\\1\\hostname\\^3Alpha\\mapname\\mp_depot\\clients\\7\\sv_maxclients\\16\\gametype\\sd\\pswrd\\1";
	CHECK(UI_Open("joinserver")); // onOpen: UpdateFilter
	menu_t *js = (menu_t *)Menu_Find("joinserver");
	const char *fav[] = {"127.0.0.1:%d", "127.0.0.1:%d"};
	int ports[] = {p1, p2};
	for (int i = 0; i < 2; i++) { // createFavorite: name and address from the cvars
		Cvar_Set("ui_favoriteName", i ? "two" : "one");
		snprintf(v, sizeof v, fav[i], ports[i]);
		Cvar_Set("ui_favoriteAddress", v);
		UI_RunScript(js, NULL, "\"uiScript\" \"createFavorite\" ; ");
	}
	CHECK(!strcmp(Cvar_VariableString("ui_favorite_message"), "@EXE_FAVORITEADDED"));
	UI_RunScript(js, NULL, "\"uiScript\" \"createFavorite\" ; ");
	CHECK(!strcmp(Cvar_VariableString("ui_favorite_message"), "@EXE_FAVORITEINLIST"));
	UI_RunScript(js, NULL, "\"uiScript\" \"RefreshServers\" ; ");
	CHECK(Cvar_VariableString("ui_lastServerRefresh_2")[0]);
	browser_frames(60, s1, i1, s2, i2);
	CHECK(UI_FeederCount(FEEDER_SERVERS) == 2);
	const char *pic;
	// sorted by password (key 0, the start): the open one first
	CHECK(!strcmp(UI_FeederItemText(FEEDER_SERVERS, 0, 1, &pic), "beta") && !pic);
	CHECK(!strcmp(UI_FeederItemText(FEEDER_SERVERS, 0, 0, &pic), "") && !strcmp(UI_FeederItemText(FEEDER_SERVERS, 1, 0, &pic), "X"));
	CHECK(!strcmp(UI_FeederItemText(FEEDER_SERVERS, 0, 3, &pic), "3 (20)") && !strcmp(UI_FeederItemText(FEEDER_SERVERS, 1, 4, &pic), "sd"));
	CHECK(atoi(UI_FeederItemText(FEEDER_SERVERS, 0, 5, &pic)) > 0);
	UI_RunScript(js, NULL, "\"uiScript\" \"ServerSort\" 1 ; "); // host names by their letters (1.3: color codes skipped)
	CHECK(!strcmp(UI_FeederItemText(FEEDER_SERVERS, 0, 1, &pic), "^3Alpha"));
	UI_RunScript(js, NULL, "\"uiScript\" \"ServerSort\" 1 ; "); // again: reversed
	CHECK(!strcmp(UI_FeederItemText(FEEDER_SERVERS, 0, 1, &pic), "beta"));
	UI_RunScript(js, NULL, "\"uiScript\" \"ServerSort\" 3 ; "); // players, still reversed
	CHECK(!strcmp(UI_FeederItemText(FEEDER_SERVERS, 0, 3, &pic), "7 (16)"));
	// the list box (rect 19 145 600 302, rows of 15): a click selects the row under the cursor, a
	// second one within 300 ms runs doubleClick (JoinServer: connect)
	UI_SetCursor(0, 0);
	UI_MouseMove(100, 165); // row 1
	UI_KeyEvent(K_MOUSE1, 1);
	UI_KeyEvent(K_MOUSE1, 0);
	const menu_item_t *list = NULL;
	for (int i = 0; i < js->num_items; i++)
		if (!strcmp(js->items[i].name, "serverlist"))
			list = &js->items[i];
	CHECK(list && list->focus && list->cursor_pos == 1);
	UI_KeyEvent(K_MOUSE1, 1);
	UI_KeyEvent(K_MOUSE1, 0);
	Cbuf_Execute();
	snprintf(v, sizeof v, "127.0.0.1:%d|", (int16_t)(p2 == 0 ? 0 : (strcmp(UI_FeederItemText(FEEDER_SERVERS, 1, 1, &pic), "beta") ? p2 : p1))); // the port signed (quirks.md)
	CHECK(!strcmp(log_buf, v));
	UI_KeyEvent(K_UPARROW, 1); // the arrows move the selection
	CHECK(list->cursor_pos == 0);
	UI_KeyEvent(K_UPARROW, 1);
	CHECK(list->cursor_pos == 0);
	UI_KeyEvent(K_END, 1);
	CHECK(list->cursor_pos == 1);
	// the UI's qsort (MSVC's): sorted, ties in its order (shortsort: equal ones swapped)
	int qa[3] = {11, 12, 3}, qb[200], sorted = 1;
	UI_Qsort(qa, 3, key_cmp);
	CHECK(qa[0] == 3 && qa[1] == 12 && qa[2] == 11);
	srand(1);
	for (int i = 0; i < 200; i++)
		qb[i] = rand() % 500;
	UI_Qsort(qb, 200, key_cmp);
	for (int i = 1; i < 200; i++)
		sorted &= qb[i - 1] / 10 <= qb[i] / 10;
	CHECK(sorted);
	// R_TextWidth: the widest line, truncated to whole units like the exe's (_ftol)
	float tw = R_TextWidth(16, 0.3f, "abc");
	CHECK(tw > 0 && tw == (int)tw && R_TextWidth(16, 0.3f, "ab\nabc") == tw && R_TextWidth(16, 0.3f, "^1abc") == tw);
	// the server status popup: known keys first and renamed, pswrd as yes/no, then the players
	UI_RunScript(js, NULL, "\"uiScript\" \"ServerStatus\" ; ");
	for (int i = 0; i < 60 && !UI_FeederCount(FEEDER_SERVERSTATUS); i++)
		browser_frames(1, s1, i1, s2, i2);
	CHECK(UI_FeederCount(FEEDER_SERVERSTATUS) == 10);
	CHECK(!strcmp(UI_FeederItemText(FEEDER_SERVERSTATUS, 0, 3, &pic), "Alpha") &&
	      !strcmp(UI_FeederItemText(FEEDER_SERVERSTATUS, 0, 0, &pic), Loc_String("EXE_SV_INFO_SERVERNAME")));
	snprintf(v, sizeof v, "127.0.0.1:%d", (int16_t)(strcmp(UI_FeederItemText(FEEDER_SERVERS, 1, 1, &pic), "beta") ? p2 : p1));
	CHECK(!strcmp(UI_FeederItemText(FEEDER_SERVERSTATUS, 1, 3, &pic), v));
	CHECK(!strcmp(UI_FeederItemText(FEEDER_SERVERSTATUS, 2, 3, &pic), Loc_String("EXE_YES")) &&
	      !strcmp(UI_FeederItemText(FEEDER_SERVERSTATUS, 3, 3, &pic), "sd") &&
	      !strcmp(UI_FeederItemText(FEEDER_SERVERSTATUS, 5, 0, &pic), "zz") && !*UI_FeederItemText(FEEDER_SERVERSTATUS, 6, 0, &pic));
	CHECK(!strcmp(UI_FeederItemText(FEEDER_SERVERSTATUS, 8, 0, &pic), "0") && !strcmp(UI_FeederItemText(FEEDER_SERVERSTATUS, 9, 1, &pic), "7") &&
	      !strcmp(UI_FeederItemText(FEEDER_SERVERSTATUS, 9, 2, &pic), "80") && !strcmp(UI_FeederItemText(FEEDER_SERVERSTATUS, 9, 3, &pic), "\"Al\""));
	// maps (mp/*.arena: the install's may hold more) by game type: sd leaves out chateau and ship
	Cvar_Set("g_gametype", "sd");
	UI_RunScript(js, NULL, "\"uiScript\" \"loadArenas\" ; ");
	int nsd = UI_FeederCount(FEEDER_ALLMAPS), daw = -1, left_out = 0;
	for (int i = 0; i < nsd; i++) {
		const char *m = UI_FeederItemText(FEEDER_ALLMAPS, i, 0, &pic);
		daw = !strcmp(m, "mp_dawnville") ? i : daw;
		left_out += !strcmp(m, "mp_chateau") || !strcmp(m, "mp_ship");
	}
	CHECK(daw > 0 && !left_out && !strcmp(Cvar_VariableString("ui_netGametypeName"), "sd"));
	UI_FeederSelection(FEEDER_ALLMAPS, daw);
	CHECK(Cvar_VariableIntegerValue("ui_currentNetMap") > daw && Cvar_VariableIntegerValue("ui_currentMap") == Cvar_VariableIntegerValue("ui_currentNetMap"));
	Cmd_AddCommand("callvote", Log_f);
	log_buf[0] = 0;
	UI_RunScript(js, NULL, "\"uiScript\" \"voteMap\" ; \"uiScript\" \"voteTypeMap\" ; ");
	Cbuf_Execute();
	CHECK(!strcmp(log_buf, "map mp_dawnville|typemap sd mp_dawnville|"));
	CHECK(UI_OwnerDrawKey(245, K_MOUSE1) && !strcmp(Cvar_VariableString("ui_netGametypeName"), "tdm") &&
	      UI_FeederCount(FEEDER_ALLMAPS) == nsd + 2 && Cvar_VariableIntegerValue("ui_currentNetMap") == 0);
	// uiScript update ui_setRate: cl_maxpackets/cl_packetdup by rate
	Cvar_Set("rate", "4500");
	UI_RunScript(js, NULL, "\"uiScript\" \"update\" \"ui_setRate\" ; ");
	CHECK(!strcmp(Cvar_VariableString("cl_maxpackets"), "15") && !strcmp(Cvar_VariableString("cl_packetdup"), "2"));
	// mods: directories with a pk3, named by description.txt
	char mod[1100];
	snprintf(mod, sizeof mod, "%s/mymod", home);
	mkdir(mod, 0755);
	snprintf(mod, sizeof mod, "%s/mymod/z.pk3", home);
	fclose(fopen(mod, "w"));
	snprintf(mod, sizeof mod, "%s/mymod/description.txt", home);
	f = fopen(mod, "w");
	fputs("My Mod", f);
	fclose(f);
	UI_RunScript(js, NULL, "\"uiScript\" \"loadMods\" ; ");
	CHECK(UI_FeederCount(FEEDER_MODS) == 1 && !strcmp(UI_FeederItemText(FEEDER_MODS, 0, 0, &pic), "My Mod"));
	unlink(mod);
	snprintf(mod, sizeof mod, "%s/mymod/z.pk3", home);
	unlink(mod);
	snprintf(mod, sizeof mod, "%s/mymod", home);
	rmdir(mod);
	// Del. Favorite on the selection, then the refresh: one left
	UI_RunScript(js, NULL, "\"uiScript\" \"deleteFavorite\" ; \"uiScript\" \"RefreshServers\" ; ");
	browser_frames(10, s1, i1, s2, i2);
	CHECK(UI_FeederCount(FEEDER_SERVERS) == 1);
	// the favorites are kept in servercache.dat (the original's layout: 16 + 0x64c00 bytes)
	char path[256];
	snprintf(path, sizeof path, "%s/servercache.dat", home);
	f = fopen(path, "rb");
	CHECK(f && !fseek(f, 0, SEEK_END) && ftell(f) == 16 + 0x64c00);
	if (f)
		fclose(f);
	unlink(path);
	rmdir(home);
	close(s1), close(s2);
	UI_CloseAll();
}

// sound (engine/snd.c): alias files, loadspecs, picks, attenuation, wav loading, the mixer
// CG_OffsetFirstPersonView: view height, bob, landing, step, lean, the floor at origin + 8
static void test_first_person_view(void)
{
	playerstate_t ps = {.view_height_current = 60, .view_height_target = 60, .prone_view_height = 11,
			    .crouch_view_height = 40};
	float org[3] = {0}, ang[3] = {0};
	CG_OffsetFirstPersonView(&ps, 100, org, ang);
	CHECK(org[2] == 60);
	ps.velocity[0] = 200; // bob at cycle 0: up (sin 4pi + 0.2 sin(8pi + pi/2)) * 200 * 0.007 * 0.75, no side
	org[2] = 0, CG_OffsetFirstPersonView(&ps, 100, org, ang);
	CHECK(fabsf(org[2] - 60.21f) < 1e-3f && fabsf(org[1]) < 1e-3f);
	ps.velocity[0] = 0;
	CG_Landing(1000, 10, 0); // down by the kick over 150 ms, back over 300; the gun a quarter more
	org[2] = 0, CG_OffsetFirstPersonView(&ps, 1075, org, ang);
	CHECK(fabsf(org[2] - 55) < 1e-3f && fabsf(CG_LandGunDip(1075) + 1.25f) < 1e-4f);
	org[2] = 0, CG_OffsetFirstPersonView(&ps, 1300, org, ang);
	CHECK(fabsf(org[2] - 55) < 1e-3f && CG_LandGunDip(1450) == 0);
	CG_Landing(2000, 0, 1); // damage 0: a 256 unit fall, kick 24 at most
	org[2] = 0, CG_OffsetFirstPersonView(&ps, 2150, org, ang);
	CHECK(fabsf(org[2] - 36) < 1e-3f);
	CG_Step(3000, 128 + 16); // a 16 unit step, smoothed over 100 ms
	org[2] = 0, CG_OffsetFirstPersonView(&ps, 3050, org, ang);
	CHECK(fabsf(org[2] - 52) < 1e-3f);
	ps.leanf = 1; // to the right of (0, 0, 16) by 20
	org[2] = 0, CG_OffsetFirstPersonView(&ps, 4000, org, ang);
	CHECK(fabsf(org[1] + 20 * cosf(16 * (float)M_PI / 180)) < 1e-3f && fabsf(org[2] - 60 + 20 * sinf(16 * (float)M_PI / 180)) < 1e-3f);
	ps.leanf = 0, ps.view_height_current = 0, ps.origin[2] = 100;
	org[1] = 0, org[2] = 100, CG_OffsetFirstPersonView(&ps, 4000, org, ang);
	CHECK(org[2] == 108);
}

static void test_sound(void)
{
	// MSS_Attenuate 0x44be80: linear from dist_min to dist_max
	CHECK(S_Attenuate(50, 100, 300) == 1 && S_Attenuate(100, 100, 300) == 1 && S_Attenuate(200, 100, 300) == 0.5f);
	CHECK(S_Attenuate(300, 100, 300) == 0 && S_Attenuate(1000, 100, 300) == 0);

	// a wav: 8-bit samples become 16-bit around 0
	uint8_t wav[46] = "RIFF\x26\0\0\0WAVEfmt \x10\0\0\0\x01\0\x01\0\x22\x56\0\0\x22\x56\0\0\x01\0\x08\0data\x02\0\0\0";
	wav[44] = 0x80, wav[45] = 0xff;
	sound_t w;
	CHECK(S_LoadWav(wav, sizeof wav, &w) && w.frames == 2 && w.channels == 1 && w.rate == 22050);
	CHECK(w.pcm[0] == 0 && w.pcm[1] == 0x7f00);
	CHECK(!S_LoadWav("RIFF....WAVEjunk", 16, &w));

	// alias files: header row, comments, quotes, defaults; later files win on equal name + sequence
	S_Init();
	const char *names[2] = {"a.csv", "b.csv"};
	const char *texts[2] = {
		"# comment,,\r\n,,\"skipped: no name\"\r\nname,sequence,file,vol_min,vol_max,pitch_min,dist_min,dist_max,channel,type,loop,loadspec,,probability\r\n"
		"\"click\",,misc/mouse_click.wav,0.5,,,,,menu,,,menu mp/mp_harbor\r\n"
		"three,1,one.wav,,,,,,,,,,,\r\nthree,2,two.wav\r\nthree,3,three.wav\r\n"
		"pos,,misc/mouse_click.wav,1,,,100,300,auto\r\n"
		"weap,,misc/mouse_click.wav,1,,,100,300,weapon\r\n"
		"loop,,misc/mouse_click.wav,1,,,,,local,,looping\r\n"
		"song,,music/mainmenu1.mp3,1,,,,,music,streamed,looping\r\n"
		"only_harbor,,x.wav,,,,,,,,,mp_harbor dam\r\nnot_dam,,x.wav,,,,,,,,,! dam\r\nall,,x.wav,,,,,,,,,all_mp\r\n"
		"\"bad name\",,x.wav\r\nmissing_file\r\n",
		"name,file,sequence\r\nthree,b_two.wav,2\r\n"};
	CHECK(S_BuildAliases(SND_GAME, "maps/mp/mp_harbor.bsp", 2, names, texts) == 10); // set "mp/mp_harbor": no only_harbor
	const snd_alias_t *a = S_FindAlias("CLICK", SND_GAME);
	CHECK(a && !strcmp(a->file, "misc/mouse_click.wav") && a->vol_min == 0.5f && a->vol_max == 0.5f); // vol_max <- vol_min
	CHECK(a->channel == SND_CMENU && a->dist_min == 120 && a->dist_max == 600 && a->type == SND_LOADED); // dist_max <- 5 x min
	a = S_FindAlias("three", SND_GAME);
	CHECK(a && a->sequence == 3 && a[-1].sequence == 2 && !strcmp(a[-1].file, "b_two.wav") && a[-1].name == a->name);
	CHECK(S_FindAlias("not_dam", SND_GAME) && S_FindAlias("all", SND_GAME) && !S_FindAlias("only_harbor", SND_GAME));
	CHECK(S_FindAlias("loop", SND_GAME)->loop && S_FindAlias("song", SND_GAME)->type == SND_STREAMED);
	CHECK(S_BuildAliases(SND_GAME, "dam", 1, names, texts) == 9 && S_FindAlias("only_harbor", SND_GAME) &&
	      !S_FindAlias("not_dam", SND_GAME) && S_FindAlias("all", SND_GAME));
	CHECK(S_BuildAliases(SND_MENU, "menu", 1, names, texts) == 3 && S_FindAlias("click", SND_MENU) && S_FindAlias("all", SND_MENU));
	CHECK(S_BuildAliases(SND_GAME, "maps/mp/mp_harbor.bsp", 2, names, texts) == 10);
	// three variants: a pick is never the one picked last (0x434160)
	S_Seed(1);
	const snd_alias_t *last = NULL;
	int repeats = 0, seen[3] = {0};
	for (int i = 0; i < 30; i++) {
		const snd_alias_t *p = S_PickAlias("three", SND_GAME);
		repeats += p == last;
		seen[p->sequence - 1] = 1;
		last = p;
	}
	CHECK(!repeats && seen[0] && seen[1] && seen[2]);

	// the mixer: needs the stock sounds
	void *buf;
	int len = FS_ReadFile("sound/misc/mouse_click.wav", &buf);
	if (len < 0) {
		printf("test_sound: mixer skipped, no stock sounds\n");
		return;
	}
	sound_t click;
	CHECK(S_LoadWav(buf, len, &click) && click.channels == 1);
	FS_FreeFile(buf);
	S_StopSounds(0);
	float origin[3] = {0, 0, 0}, axis[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}, left[3] = {0, 200, 0};
	S_SetListener(0, origin, axis);
	// 2D, centered: volume * 0.8 * mss_volume 0.8, both sides; 22 kHz interpolated to 44.1
	int k = 0; // a frame with some level (44.1 kHz: one output frame per source frame)
	while (k < click.frames - 2 && abs(click.pcm[k]) < 1000)
		k++;
	CHECK(k < click.frames - 2 && click.rate == 44100);
	static int16_t big[44100 * 2];
	CHECK(S_PlayAlias(S_FindAlias("click", SND_GAME), 0, origin, 0) > 0);
	S_Mix(big, k + 2);
	float g = 0.5f * 0.8f * 0.8f;
	CHECK(abs(big[2 * k] - (int)(click.pcm[k] * g)) <= 1 && big[2 * k + 1] == big[2 * k]);
	CHECK(abs(big[2 * k + 2] - (int)(click.pcm[k + 1] * g)) <= 1);
	// 3D, 200 units to the left: half way from dist_min 100 to dist_max 300, all on the left
	S_StopSounds(0);
	S_PlayAlias(S_FindAlias("pos", SND_GAME), 1, left, 0);
	S_Mix(big, k + 2);
	g = 1 * 0.8f * 0.8f * 0.5f;
	CHECK(abs(big[2 * k] - (int)(click.pcm[k] * g)) <= 1 && big[2 * k + 1] == 0 && big[2 * k] != 0);
	float far[3] = {301, 0, 0};
	CHECK(S_PlayAlias(S_FindAlias("pos", SND_GAME), 2, far, 0) == 0 && S_ActiveChannels() == 1); // beyond dist_max: not started
	// a non-auto channel stops what its entity plays there; 2D samples: 32 at most
	S_StopSounds(0);
	S_PlayAlias(S_FindAlias("weap", SND_GAME), 5, origin, 0);
	S_PlayAlias(S_FindAlias("weap", SND_GAME), 5, origin, 0);
	S_PlayAlias(S_FindAlias("weap", SND_GAME), 6, origin, 0);
	CHECK(S_ActiveChannels() == 2);
	for (int i = 0; i < 40; i++) // (each on its own entity: one entity's menu sound stops its last)
		S_PlayAlias(S_FindAlias("click", SND_GAME), 100 + i, origin, 0);
	CHECK(S_ActiveChannels() == 2 + 32);
	// a looping sound played again goes on (one channel); a sound ends in the mixer
	S_StopSounds(0);
	S_PlayAlias(S_FindAlias("loop", SND_GAME), 0, origin, 0);
	S_PlayAlias(S_FindAlias("loop", SND_GAME), 0, origin, 0);
	CHECK(S_ActiveChannels() == 1);
	S_StopSounds(0);
	S_PlayAlias(S_FindAlias("click", SND_GAME), 0, origin, 0);
	S_Mix(big, click.frames + 16);
	CHECK(S_ActiveChannels() == 0);
	// an mp3 stream: decoded as it plays
	S_PlayAlias(S_FindAlias("song", SND_GAME), 0, origin, 0);
	S_Mix(big, 44100);
	int peak = 0;
	for (int i = 0; i < 44100 * 2; i++)
		peak = abs(big[i]) > peak ? abs(big[i]) : peak;
	CHECK(S_ActiveChannels() == 1 && peak > 1000);
	// per-channel volumes (shell shock): the menu channel at half; S_Update applies them (no
	// device: a driver that doesn't exist)
	S_StopSounds(0);
	SDL_SetHintWithPriority(SDL_HINT_AUDIO_DRIVER, "none-for-tests", SDL_HINT_OVERRIDE);
	float vols[SND_NUM_CHANNELS] = {1, 0.5f, 1, 1, 1, 1, 1, 1, 1, 1};
	S_FadeChannels(vols, 0);
	S_PlayAlias(S_FindAlias("click", SND_GAME), 0, origin, 0);
	S_Update(); // the clock starts with the first update
	SDL_Delay(2); // the fades step per ms
	S_Update();
	S_Mix(big, k + 2);
	g = 0.5f * 0.8f * 0.8f * 0.5f;
	CHECK(abs(big[2 * k] - (int)(click.pcm[k] * g)) <= 1);
	vols[1] = 1;
	S_FadeChannels(vols, 0);
	// reverb: generic (wet 0) leaves nothing after the sound, underwater a tail
	for (int room = 0; room < 2; room++) {
		S_StopSounds(0);
		S_SetReverb(room ? "underwater" : "generic", 1, 0);
		S_PlayAlias(S_FindAlias("click", SND_GAME), 0, origin, 0);
		SDL_Delay(2); // the fades step per ms
		S_Update();
		int n = click.frames + 11025;
		S_Mix(big, n);
		int tail = 0;
		for (int i = (click.frames + 1000) * 2; i < n * 2; i++)
			tail = abs(big[i]) > tail ? abs(big[i]) : tail;
		CHECK(room ? tail > 10 : tail == 0);
	}
	S_StopSounds(0);
	free(click.pcm);
	S_UnloadAliases(SND_GAME);
	S_UnloadAliases(SND_MENU);
}

// shell shock: the stock default.shock (mouse 0.5 sensitivity faded out over the last 2 s), the
// view kicked while it lasts; none past the end
// BG_GetStackSlotForWeapon: a stackable primary stands for slot 1 unless a non-stackable holds it
// (then 2), a stackable grenade for its slot unless a non-stackable holds it; others: 0
static void test_stack_slot(void)
{
	weapon_info_t saved[5];
	memcpy(saved, bg_weapons, sizeof saved);
	memset(bg_weapons, 0, sizeof saved);
	bg_weapons[1].weapon_slot = WEAPSLOT_PRIMARY; // a rifle
	bg_weapons[2].weapon_slot = WEAPSLOT_PRIMARY, bg_weapons[2].slot_stackable = 1;
	bg_weapons[3].weapon_slot = WEAPSLOT_GRENADE, bg_weapons[3].slot_stackable = 1;
	bg_weapons[4].weapon_slot = WEAPSLOT_GRENADE; // a grenade type that takes the slot
	playerstate_t ps;
	memset(&ps, 0, sizeof ps);
	CHECK(BG_GetStackSlotForWeapon(&ps, 2, 0) == WEAPSLOT_PRIMARY && BG_GetStackSlotForWeapon(&ps, 2, 2) == WEAPSLOT_PRIMARYB);
	ps.weaponslots[WEAPSLOT_PRIMARY] = 1;
	CHECK(BG_GetStackSlotForWeapon(&ps, 2, 0) == WEAPSLOT_PRIMARYB && BG_GetStackSlotForWeapon(&ps, 2, 1) == WEAPSLOT_PRIMARYB);
	ps.weaponslots[WEAPSLOT_PRIMARYB] = 1;
	CHECK(BG_GetStackSlotForWeapon(&ps, 2, 0) == 0);
	CHECK(BG_GetStackSlotForWeapon(&ps, 3, 0) == WEAPSLOT_GRENADE && BG_GetStackSlotForWeapon(&ps, 1, 0) == 0);
	ps.weaponslots[WEAPSLOT_GRENADE] = 4;
	CHECK(BG_GetStackSlotForWeapon(&ps, 3, 0) == 0);
	memcpy(bg_weapons, saved, sizeof saved);
}

static void test_shellshock(void)
{
	void *buf;
	if (FS_ReadFile("scripts/default.shock", &buf) < 0) {
		printf("test_shellshock: skipped, no stock files\n");
		return;
	}
	FS_FreeFile(buf);
	CHECK(CG_RegisterShock(1, "default") && !CG_RegisterShock(2, "no_such_shock"));
	playerstate_t ps;
	memset(&ps, 0, sizeof ps);
	ps.shellshock_index = 1, ps.shellshock_time = 1000, ps.shellshock_duration = 5000;
	float angles[3] = {10, 20, 0};
	CG_ShockFrame(&ps, 2000);
	CG_ShockView(angles);
	CHECK(CG_ShockSensitivity() == 0.5f && (angles[0] != 10 || angles[1] != 20));
	CG_ShockFrame(&ps, 5000); // 1 s left of the 2 s fade
	CHECK(fabsf(CG_ShockSensitivity() - 0.75f) < 1e-6f);
	CG_ShockFrame(&ps, 7000);
	float still[3] = {10, 20, 0};
	CG_ShockView(still);
	CHECK(CG_ShockSensitivity() == 1 && still[0] == 10 && still[1] == 20);
	ps.shellshock_index = 0;
	CG_ShockFrame(&ps, 7000);
}

// recoil (CG_ViewKick*): Kar98k's hip kick (pitch 60-70, yaw -35..35, center speed 1600) lifts the view
// 1.2-1.6 degrees within 50 ms and is back to 0 by 500; the angles stay within 10 degrees
static void test_view_kick(void)
{
	weapon_info_t w = {.hip_view_kick = {60, 70, -35, 35, 1600}, .ads_view_kick = {1000, 1000, 0, 0, 0}};
	view_kick_t k = {0};
	CG_ViewKickFire(&k, &w, 0.5f); // not fully aimed: the hip set
	CHECK(k.avel[0] <= -60 && k.avel[0] >= -70 && fabsf(k.avel[2] + k.avel[1] * 0.5f) < 1e-4f);
	float peak = 0;
	for (int t = 0; t < 50; t += 10) {
		CG_ViewKickFrame(&k, 10, &w, 0);
		peak = k.angles[0] < peak ? k.angles[0] : peak;
	}
	CHECK(peak < -1.2f && peak > -1.6f);
	for (int t = 0; t < 450; t += 10)
		CG_ViewKickFrame(&k, 10, &w, 0);
	CHECK(k.angles[0] == 0 && k.angles[1] == 0 && k.angles[2] == 0);
	CG_ViewKickFire(&k, &w, 1); // fully aimed: the ads set (1000/s: clamped)
	CG_ViewKickFrame(&k, 20, &w, 1);
	CHECK(k.angles[0] == -10 && k.avel[0] == 0);
}

// HTTP downloads (libcurl at run time): a forked server answers one GET with a body, then a 404
static int http_get(int port, const char *path, char *out, int size, int64_t *total)
{
	char url[128];
	snprintf(url, sizeof url, "http://127.0.0.1:%d%s", port, path);
	SDL_IOStream *f = SDL_IOFromDynamicMem();
	if (!f || !HTTP_Begin(url, f))
		return -2;
	int64_t got;
	int r = 0;
	for (int i = 0; i < 500 && !(r = HTTP_Poll(&got, total)); i++)
		usleep(10000);
	SDL_SeekIO(f, 0, SDL_IO_SEEK_SET);
	out[SDL_ReadIO(f, out, size - 1)] = 0;
	SDL_CloseIO(f);
	return r;
}

static void test_http(void)
{
	int s = socket(AF_INET, SOCK_STREAM, 0), one = 1;
	struct sockaddr_in a = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
	socklen_t len = sizeof a;
	setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
	if (bind(s, (struct sockaddr *)&a, sizeof a) || listen(s, 2) || getsockname(s, (struct sockaddr *)&a, &len))
		return;
	pid_t pid = fork();
	if (!pid) {
		static const char *const replies[2] = {
			"HTTP/1.0 200 OK\r\nContent-Length: 5\r\nConnection: close\r\n\r\nPK\x03\x04!",
			"HTTP/1.0 404 Not Found\r\nContent-Length: 3\r\nConnection: close\r\n\r\nno\n"};
		for (int i = 0; i < 2; i++) {
			int c = accept(s, NULL, NULL);
			char req[1024];
			if (c < 0 || read(c, req, sizeof req) <= 0 || write(c, replies[i], strlen(replies[i])) < 0)
				_exit(1);
			close(c);
		}
		_exit(0);
	}
	close(s);
	char body[64];
	int64_t total;
	int r = http_get(ntohs(a.sin_port), "/main/x.pk3", body, sizeof body, &total);
	if (r == -2) { // no libcurl on this system: UDP only
		kill(pid, SIGKILL);
		waitpid(pid, NULL, 0);
		return;
	}
	CHECK(r == 1 && !strcmp(body, "PK\x03\x04!") && total == 5);
	CHECK(http_get(ntohs(a.sin_port), "/main/y.pk3", body, sizeof body, &total) == -1); // a 404 fails
	CHECK(!HTTP_Begin("file:///etc/passwd", NULL)); // http(s) only
	waitpid(pid, NULL, 0);
}

// pure servers and downloads, against the capture (tests/fixtures/mp11_session.log): its
// sv_referencedPaks has the stock paks' checksums, and the original client's "cp" for its
// checksumFeed 92820893 lists pak0 as 1018666046 (its pak6 was another one: not checked)
static void test_pure(void)
{
	if (!FS_FileExists("maps/mp/mp_harbor.bsp"))
		return;
	char out[1024];
	// pak5..pak0, localized_english_pak1/0 under other names (so not skipped as stock): all here
	FS_PureServerSetReferencedPaks("77111478 -1825805837 918160098 616334813 1265884747 -363972028 -961133319 "
				       "-1187400494 12345 12346",
		"main/b main/c main/d main/e main/f main/g main/h main/i main/zz_new main/pak7");
	CHECK(FS_ComparePaks(out, sizeof out, 1) && !strcmp(out, "@main/zz_new.pk3@main/downloads/zz_new.pk3"));
	CHECK(FS_ComparePaks(out, sizeof out, 0) && !strcmp(out, "main/zz_new.pk3\n"));
	FS_PureServerSetReferencedPaks("", "");
	CHECK(!FS_ComparePaks(out, sizeof out, 1));
	// a file only pak0 has references it
	FS_ClearPakReferences(1);
	CHECK(FS_FileExists("textures/russia/ground/dirt_clampy@bottomtrans.dds"));
	const char *cp = FS_ReferencedPakPureChecksums(92820893);
	CHECK(!strncmp(cp, "@ 1018666046 ", 13));
	// on a pure server without pak0 its files are gone, loose configs stay
	FS_PureServerSetLoadedPaks("77111478");
	CHECK(!FS_FileExists("textures/russia/ground/dirt_clampy@bottomtrans.dds"));
	FS_PureServerSetLoadedPaks("77111478 -363972028");
	CHECK(FS_FileExists("textures/russia/ground/dirt_clampy@bottomtrans.dds"));
	FS_PureServerSetLoadedPaks("");
}

// a 1.5 install (Steam/GOG) plays as 1.1: its pak0 has 1.1's checksum, the 1.2+ paks are left out
static void test_install15(void)
{
	char base[1024], home[1024], path[1024];
	snprintf(path, sizeof path, "%s/Downloads/Call of Duty - R 1.5", getenv("HOME"));
	if (!SDL_GetPathInfo(path, NULL))
		return;
	SDL_strlcpy(base, Cvar_VariableString("fs_basepath"), sizeof base);
	SDL_strlcpy(home, Cvar_VariableString("fs_homepath"), sizeof home);
	Cvar_Set("fs_basepath", path), Cvar_Set("fs_homepath", path);
	FS_Restart();
	char sums[4096], names[4096];
	snprintf(sums, sizeof sums, " %s", FS_LoadedPakChecksums());
	SDL_strlcpy(names, FS_LoadedPakNames(), sizeof names);
	CHECK(strstr(sums, " -363972028 ") != NULL); // 1.1's pak0 (tests/fixtures/mp11_session.log)
	CHECK(strstr(names, "pak6") && !strstr(names, "pak8") && !strstr(names, "pak9") && !strstr(names, "paka") && !strstr(names, "pakb"));
	CHECK(FS_FileExists("ui_mp/main.menu") && !FS_FileExists("localizedstrings/english/patch_1_5.str")); // localized_english_pak5
	Cvar_Set("fs_basepath", base), Cvar_Set("fs_homepath", home);
	FS_Restart();
}

// a downloaded pak's localized strings (main/downloads/, usable while the server references it):
// read at the gamestate (zzz_revive.pk3's NEWWEAPON_* showed as keys), gone on the next server;
// stock strings stay, and no stock pak gets referenced by it (the pure checksums)
static void write_stored_zip(const char *path, const char *name, const char *data)
{
	uint32_t crc = (uint32_t)crc32(0, (const Bytef *)data, (uInt)strlen(data)), len = (uint32_t)strlen(data);
	uint16_t nlen = (uint16_t)strlen(name);
	uint8_t lh[30] = {'P', 'K', 3, 4, 10}, ch[46] = {'P', 'K', 1, 2, 20, 0, 10}, end[22] = {'P', 'K', 5, 6};
	memcpy(lh + 14, &crc, 4), memcpy(lh + 18, &len, 4), memcpy(lh + 22, &len, 4), memcpy(lh + 26, &nlen, 2);
	memcpy(ch + 16, &crc, 4), memcpy(ch + 20, &len, 4), memcpy(ch + 24, &len, 4), memcpy(ch + 28, &nlen, 2);
	uint32_t cd_off = 30 + nlen + len, cd_size = 46 + nlen;
	uint16_t one = 1;
	memcpy(end + 8, &one, 2), memcpy(end + 10, &one, 2), memcpy(end + 12, &cd_size, 4), memcpy(end + 16, &cd_off, 4);
	FILE *f = fopen(path, "wb");
	fwrite(lh, 1, 30, f), fwrite(name, 1, nlen, f), fwrite(data, 1, len, f);
	fwrite(ch, 1, 46, f), fwrite(name, 1, nlen, f), fwrite(end, 1, 22, f);
	fclose(f);
}

static void test_download_strings(void)
{
	if (!Loc_Find("EXE_YES"))
		return;
	char home[] = "/tmp/libcod1-dlstrXXXXXX", old[1024], path[1100];
	CHECK(mkdtemp(home) != NULL);
	snprintf(path, sizeof path, "%s/main", home), mkdir(path, 0700);
	snprintf(path, sizeof path, "%s/main/downloads", home), mkdir(path, 0700);
	snprintf(path, sizeof path, "%s/main/downloads/zzz_modstr.pk3", home);
	const char *str = "REFERENCE G43\nLANG_ENGLISH \"Gewehr 43\"\n";
	write_stored_zip(path, "localizedstrings/english/modtest.str", str);
	SDL_strlcpy(old, Cvar_VariableString("fs_homepath"), sizeof old);
	Cvar_Set("fs_homepath", home);
	FS_Restart();
	uint32_t crc = (uint32_t)crc32(0, (const Bytef *)str, (uInt)strlen(str));
	char sums[32];
	snprintf(sums, sizeof sums, "%d", (int)Com_BlockChecksum(&crc, 4, NULL));
	Loc_LoadDownloaded(); // no server: the pak isn't usable
	CHECK(!Loc_Find("MODTEST_G43"));
	FS_PureServerSetReferencedPaks(sums, "main/zzz_modstr");
	FS_ClearPakReferences(1);
	Loc_LoadDownloaded();
	CHECK(Loc_Find("MODTEST_G43") && !strcmp(Loc_Find("MODTEST_G43"), "Gewehr 43"));
	CHECK(Loc_Find("EXE_YES") != NULL);
	int mod = 0; // only the download was read: no stock pak in the pure checksums
	CHECK(FS_FileIsInPAK("localizedstrings/english/modtest.str", 92820893, &mod));
	char want[64];
	snprintf(want, sizeof want, "@ %d %d ", mod, 92820893 ^ mod ^ 1);
	CHECK(!strcmp(FS_ReferencedPakPureChecksums(92820893), want));
	FS_PureServerSetReferencedPaks("", ""); // another server
	Loc_LoadDownloaded();
	CHECK(!Loc_Find("MODTEST_G43") && Loc_Find("EXE_YES"));
	Cvar_Set("fs_homepath", old);
	FS_Restart();
	unlink(path);
	snprintf(path, sizeof path, "%s/main/downloads", home), rmdir(path);
	snprintf(path, sizeof path, "%s/main", home), rmdir(path);
	rmdir(home);
}

// a menu keeps up to 128 items (MenuParse_itemDef 0x400186e0): Revive's weapon menus have 109, the
// last weapons' stat bars were past our old 96
static void test_menu_items(void)
{
	char home[] = "/tmp/libcod1-menuXXXXXX", old[1024], path[1100];
	CHECK(mkdtemp(home) != NULL);
	snprintf(path, sizeof path, "%s/main", home), mkdir(path, 0700);
	snprintf(path, sizeof path, "%s/main/many_items.menu", home);
	FILE *f = fopen(path, "wb");
	fprintf(f, "menuDef\n{\n\tname \"many_items\"\n");
	for (int i = 0; i < 130; i++)
		fprintf(f, "\titemDef { name \"item%d\" visible 1 rect 0 0 10 10 decoration }\n", i);
	fprintf(f, "}\n");
	fclose(f);
	SDL_strlcpy(old, Cvar_VariableString("fs_homepath"), sizeof old);
	Cvar_Set("fs_homepath", home);
	FS_Restart();
	Menu_Load("many_items.menu");
	menu_t *m = Menu_Find("many_items");
	CHECK(m && m->num_items == 128 && !strcmp(m->items[127].name, "item127"));
	Cvar_Set("fs_homepath", old);
	FS_Restart();
	unlink(path);
	snprintf(path, sizeof path, "%s/main", home), rmdir(path);
	rmdir(home);
}

// two downloaded paks with one script path (zzz_hitmarker_v4 and zzz_revive both have
// scripts/hitmarker.shader): the second server's is read too (its HitIndication drew grey)
static int pak_sum(const char *data)
{
	uint32_t crc = (uint32_t)crc32(0, (const Bytef *)data, (uInt)strlen(data));
	return (int)Com_BlockChecksum(&crc, 4, NULL);
}

static void test_download_shaders(void)
{
	char home[] = "/tmp/libcod1-dlshXXXXXX", old[1024], path[1100], a[1100], b[1100], sums[32];
	CHECK(mkdtemp(home) != NULL);
	snprintf(path, sizeof path, "%s/main", home), mkdir(path, 0700);
	snprintf(path, sizeof path, "%s/main/downloads", home), mkdir(path, 0700);
	const char *ta = "gfx/hud/test_marker_a\n{\n\t{\n\t\tmap gfx/hud/a\n\t}\n}\n"
			 "gfx/hud/test_shared\n{\n\t{\n\t\tmap gfx/hud/shared_a\n\t}\n}\n";
	const char *tb = "TestIndication\n{\n\t{\n\t\tmap gfx/misc/b\n\t}\n}\n"
			 "gfx/hud/test_shared\n{\n\t{\n\t\tmap gfx/hud/shared_b\n\t}\n}\n";
	snprintf(a, sizeof a, "%s/main/downloads/zzz_marker_a.pk3", home);
	snprintf(b, sizeof b, "%s/main/downloads/zzz_marker_b.pk3", home);
	write_stored_zip(a, "scripts/testmarker.shader", ta);
	write_stored_zip(b, "scripts/testmarker.shader", tb);
	SDL_strlcpy(old, Cvar_VariableString("fs_homepath"), sizeof old);
	Cvar_Set("fs_homepath", home);
	FS_Restart();
	snprintf(sums, sizeof sums, "%d", pak_sum(ta));
	FS_PureServerSetReferencedPaks(sums, "main/zzz_marker_a");
	R_InitMaterials();
	CHECK(!(R_FindMaterial("gfx/hud/test_marker_a", MAT_2D)->flags & MF_IMPLICIT));
	const material_t *shared = R_FindMaterial("gfx/hud/test_shared", MAT_2D);
	CHECK(!strcmp(shared->stages[0].bundles[0].images[0], "gfx/hud/shared_a"));
	snprintf(sums, sizeof sums, "%d", pak_sum(tb)); // another server
	FS_PureServerSetReferencedPaks(sums, "main/zzz_marker_b");
	R_InitMaterials();
	CHECK(!(R_FindMaterial("testindication", MAT_2D)->flags & MF_IMPLICIT));
	// a name both define: the paks in use now give it, built again in place (pointers kept)
	CHECK(shared == R_FindMaterial("gfx/hud/test_shared", MAT_2D) && !strcmp(shared->stages[0].bundles[0].images[0], "gfx/hud/shared_b"));
	snprintf(sums, sizeof sums, "%d", pak_sum(ta)); // back on the first server
	FS_PureServerSetReferencedPaks(sums, "main/zzz_marker_a");
	R_InitMaterials();
	CHECK(!strcmp(shared->stages[0].bundles[0].images[0], "gfx/hud/shared_a"));
	FS_PureServerSetReferencedPaks("", ""); // none: the script gone, an implicit material
	R_InitMaterials();
	CHECK(shared->flags & MF_IMPLICIT);
	Cvar_Set("fs_homepath", old);
	FS_Restart();
	unlink(a), unlink(b);
	snprintf(path, sizeof path, "%s/main/downloads", home), rmdir(path);
	snprintf(path, sizeof path, "%s/main", home), rmdir(path);
	rmdir(home);
}


// effects (engine/fx.c): stock files parse, spawn their counts, live their lives, fall and rest
static void test_fx(void)
{
	char *probe;
	if (FS_ReadFile("fx/muzzleflashes/standardflashviewmp.efx", (void **)&probe) < 0) {
		printf("test_fx: skipped, no stock effects\n");
		return;
	}
	FS_FreeFile(probe);
	CHECK(FS_ReadFile("/fx/error.efx", (void **)&probe) > 0); // a leading slash is dropped (fxshaders map "/gfx/...")
	FS_FreeFile(probe);
	static const float view[3] = {0, 0, 0}, axis[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
	FX_Init();
	FX_Frame(1000, view, axis);
	int flash = FX_Register("fx/muzzleflashes/standardflashviewmp.efx");
	CHECK(flash > 0 && FX_Register("FX/MuzzleFlashes/standardflashviewmp") == flash); // case and extension don't matter
	CHECK(!strcmp(FX_Name(flash), "fx/muzzleflashes/standardflashviewmp"));
	CHECK(!FX_Register("fx/nope.efx"));
	FX_Play(flash, view, NULL); // 4 + 3 particles and a light, 100 ms each
	CHECK(FX_Active() == 8);
	FX_Frame(1100, view, axis);
	CHECK(FX_Active() == 8);
	FX_Frame(1101, view, axis);
	CHECK(FX_Active() == 0);
	// an unknown id plays fx/error.efx: an emitter (200 ms) of morse dots (333 ms) along its path
	FX_Play(0, view, NULL);
	CHECK(FX_Active() == 1);
	for (int t = 1116; t <= 1296; t += 15)
		FX_Frame(t, view, axis);
	CHECK(FX_Active() > 10);
	for (int t = 1311; t <= 1311 + 345; t += 15)
		FX_Frame(t, view, axis);
	CHECK(FX_Active() == 0);
	// a shell casing (emitter with usePhysics) on harbor's floor comes to rest on it, then lives
	// out its 5 s; the sound emitter beside it dies at the impact (impactKills)
	if (CM_LoadMap("maps/mp/mp_harbor.bsp")) {
		float at[3] = {-10008, -8696, 300}; // the floor at 224 (test_bsp)
		int shell = FX_Register("fx/shellejects/rifle.efx"), t = 1700;
		CHECK(shell > 0);
		FX_Frame(t, at, axis); // within its cullrange (100)
		FX_Play(shell, at, axis);
		CHECK(FX_Active() == 2);
		for (t += 15; t < 3300; t += 15)
			FX_Frame(t, at, axis);
		CHECK(FX_Active() == 1);
		for (; t < 6800; t += 15)
			FX_Frame(t, at, axis);
		CHECK(FX_Active() == 0);
		CM_FreeMap();
	}
	FX_Init();
}

// the fog transition (R_SetFrameFog): the first one after a map load is instant, later ones blend
// start/end/density over the ms from the current fog; exp <-> linear snaps; one value: off
// dlight tangents: a quad in the xy plane with s growing along x (twice as fast) points +x; a
// vertex of one triangle only stays fast normalized, the shared ones exactly unit
static void test_tangents(void)
{
	bsp_vert_t v[4] = {{.pos = {0, 0, 0}, .uv = {0, 0}}, {.pos = {1, 0, 0}, .uv = {2, 0}}, {.pos = {1, 1, 0}, .uv = {2, 1}},
			   {.pos = {0, 1, 0}, .uv = {0, 1}}};
	uint16_t idx[6] = {0, 1, 2, 0, 2, 3};
	bsp_soup_t soup = {.vertex_count = 4, .index_count = 6};
	bsp_t b = {.soups = &soup, .verts = v, .indices = idx, .num_soups = 1, .num_verts = 4};
	float t[4][3] = {{0}};
	R_SoupTangents(&b, t);
	for (int i = 0; i < 4; i++)
		CHECK(fabsf(t[i][0] - 1) < 2e-3f && fabsf(t[i][1]) < 1e-6f && fabsf(t[i][2]) < 1e-6f);
	CHECK(t[0][0] == 1.0f && t[2][0] == 1.0f && t[1][0] != 1.0f); // 1 and 3: one triangle each
}

// earthquakes: the view shakes near one while it lasts (at most 18 x scale degrees of pitch), not
// outside its radius, not after its duration
static void test_earthquake(void)
{
	const float at[3] = {100, 0, 0}, far[3] = {1000, 0, 0};
	float a[3] = {0, 0, 0}, moved = 0;
	CG_EarthquakeView(at, a, 9000); // the last eye
	CG_Earthquake(0.5f, 1000, 400, (const float[3]){0, 0, 0}, 10000);
	for (int t = 10000; t < 10500; t += 16) {
		float v[3] = {0, 0, 0};
		CG_EarthquakeView(at, v, t);
		moved = fmaxf(moved, fabsf(v[0]));
		CHECK(fabsf(v[0]) <= 18 * 0.5f && fabsf(v[2]) <= 10 * 0.5f);
	}
	CHECK(moved > 0.1f);
	CG_EarthquakeView(far, a, 10100);
	CHECK(a[0] == 0 && a[1] == 0 && a[2] == 0);
	CG_EarthquakeView(at, a, 11000);
	CHECK(a[0] == 0 && a[1] == 0 && a[2] == 0);
}

// the CD key (0x414260): checksum checked case-blind, kept upper-cased in fs_homepath/main/codkey
static void test_cdkey(void)
{
	CHECK(CL_CDKeyValidate("ABCD1234EFGH5678", "0EAB") && CL_CDKeyValidate("ABCD1234EFGH5678", "0eab") &&
	      !CL_CDKeyValidate("ABCD1234EFGH5678", "0EAC") && CL_CDKeyValidate("ABCD1234EFGH5678", NULL));
	char home[] = "/tmp/libcod1-cdkeyXXXXXX", old[1024], path[1100], buf[64] = "", key[17], sum[5];
	CHECK(mkdtemp(home) != NULL);
	SDL_strlcpy(old, Cvar_VariableString("fs_homepath"), sizeof old);
	Cvar_Set("fs_homepath", home);
	CL_SetCDKey("abcd1234efgh5678", "0eab");
	Cvar_Set("fs_homepath", old);
	CL_GetCDKey(key, sum);
	snprintf(path, sizeof path, "%s/main/codkey", home);
	FILE *f = fopen(path, "rb");
	size_t n = f ? fread(buf, 1, 20, f) : 0;
	if (f)
		fclose(f);
	CHECK(!strcmp(key, "ABCD1234EFGH5678") && !strcmp(sum, "0EAB") && n == 20 && !memcmp(buf, "ABCD1234EFGH56780EAB", 20));
	remove(path);
	snprintf(path, sizeof path, "%s/main", home);
	remove(path), remove(home);
}

static void test_fog(void)
{
	float f[3];
	R_SetFog("100.7 2000 1 0.5 0.5 0.5 0", 0);
	CHECK(R_FrameFog(f) == 1 && f[0] == 100 && f[1] == 2000 && f[2] == 1); // linear, ints
	R_SetFog("500 3000 1 0.5 0.5 0.5 1000", 1000); // the first transition: at once
	CHECK(R_FrameFog(f) == 1 && f[0] == 500);
	R_SetFog("500 3000 1 0.5 0.5 0.5 1000", 1500); // the transition ran (blending equal ends)
	R_SetFog("100 2000 1 0.5 0.5 0.5 1000", 2000); // now blends
	R_SetFog("100 2000 1 0.5 0.5 0.5 1000", 2500);
	CHECK(R_FrameFog(f) == 1 && f[0] == 300 && f[1] == 2500);
	R_SetFog("100 2000 1 0.5 0.5 0.5 1000", 3001);
	CHECK(R_FrameFog(f) == 1 && f[0] == 100);
	R_SetFog("0 1 0.001 0.5 0.5 0.5 1000", 4000); // exp from linear: no blend
	CHECK(R_FrameFog(f) == 2 && f[2] == 0.001f);
	R_SetFog("1000", 5000);
	CHECK(R_FrameFog(f) == 0);
	R_SetFog("", 0);
}

// GSC: the compiler and VM as the game drives them, against retail's measured behaviour
// (docs/engine-notes.md "GSC"); the test plays the game: the 102-slot table, a "log" builtin
static void *scr_table[102];
static char scr_log[4096];

static void scr_log_fn(void)
{
	const char *(*get_string)(unsigned) = scr_table[5];
	strncat(scr_log, get_string(0), sizeof scr_log - strlen(scr_log) - 2);
	strcat(scr_log, "|");
}

static void *scr_test_function(const char **name, int *developer)
{
	*developer = 0;
	return !strcmp(*name, "log") ? (void *)scr_log_fn : NULL;
}

static void test_gsc(void)
{
	Scr_FillImports(scr_table);
	scr_game_getfunction = scr_test_function;
	void (*init_system)(int, int) = scr_table[65];
	int (*handle)(const char *, const char *) = scr_table[82];
	unsigned (*exec)(int, int) = scr_table[42];
	void (*free_thread)(unsigned) = scr_table[83];
	void (*set_time)(int) = scr_table[95];
	void (*run)(void) = scr_table[96];
	init_system(1, 0);
	CHECK(Scr_CompileText("test/gsc", "main()\n"
		"{\n"
		"	log(\"fmt \" + 5 + \" \" + 0.5 + \" \" + (1.0 / 3) + \" \" + 2.0 + \" \" + (1, 2, 3));\n"
		"	log(\"div \" + (1 / 2) + \" \" + (7 % 3) + \" \" + ((0 - 7) % 3) + \" \" + (3 / 2.0));\n"
		"	log(\"eq \" + (\"5\" == 5) + (\"05\" == 5) + (\"ABC\" == \"abc\") + (1 == 1.0) + (true == 1));\n"
		"	a[0] = 1; b = a; b[0] = 2; log(\"cow \" + a[0] + b[0] + \" \" + a.size + \" \" + \"abcd\".size);\n"
		"	level.x = 1; c = level; c.x = 2; log(\"ref \" + level.X);\n"
		"	k[\"medFire\"] = 1; k[\"medfire\"] = 2; log(\"keys \" + k.size);\n"
		"	x = undefined + 1; log(\"error ran on\");\n"
		"	thread wa(); thread wb();\n"
		"	thread w1(); thread w2();\n"
		"	thread dies();\n"
		"	level notify(\"ev\"); log(\"notified\");\n"
		"	level endon(\"self\"); level notify(\"self\"); log(\"self ok\");\n"
		"	level notify(\"KILL\");\n"
		"	thread woken(); level notify(\"go\", 1); level notify(\"stop\");\n" // woken, then ended before it runs
		"	thread ticker();\n"
		"}\n"
		"woken() { level endon(\"stop\"); level waittill(\"go\", v); log(\"woken ran\"); }\n"
		"wa() { log(\"wa1\"); wait 0; log(\"wa2\"); }\n"
		"wb() { log(\"wb1\"); wait 0; log(\"wb2\"); }\n"
		"w1() { level waittill(\"EV\"); log(\"w1\"); }\n"
		"w2() { level waittill(\"ev\"); log(\"w2\"); }\n"
		"dies() { level endon(\"kill\"); wait 1; log(\"dies survived\"); }\n"
		"ticker() { wait 0.05; log(\"t50\"); wait 0.1; log(\"t150\"); }\n"));
	Scr_LinkFunctions();
	free_thread(exec(handle("test/gsc", "main"), 0));
	CHECK(!strcmp(scr_log, "fmt 5 0.5 0.333333 2 (1.00, 2.00, 3.00)|div 0 1 -1 1.5|eq 10011|cow 12 1 4|ref 2|keys 2|"
			       "error ran on|wa1|wb1|notified|self ok|"));
	scr_log[0] = 0;
	run(); // threads due at 0: newest queued first; a notify's waiters in start order
	CHECK(!strcmp(scr_log, "w1|w2|wb2|wa2|"));
	scr_log[0] = 0;
	set_time(50); // runs what is due before 50
	CHECK(!scr_log[0]);
	run();
	set_time(1100);
	run();
	CHECK(!strcmp(scr_log, "t50|t150|"));
}

// MSVC 7.1's float printing: 17 digits rounded half up on the first dropped one (glibc: the exact
// value, ties to even), %g's three exponent digits
static void test_msvc_float(void)
{
	static const struct { double v; int prec, g; const char *s; } t[] = {
		{1e-5, 6, 1, "1e-005"}, {1.5e20, 6, 1, "1.5e+020"}, {1e-100, 6, 1, "1e-100"}, {0.25, 6, 1, "0.25"},
		{100000, 6, 1, "100000"}, {1e6, 6, 1, "1e+006"}, {0.0001, 6, 1, "0.0001"}, {1.0 / 3, 6, 1, "0.333333"},
		{123456.5, 6, 1, "123457"}, {999999.5, 6, 1, "1e+006"}, {-2.5e-7, 6, 1, "-2.5e-007"}, {1, 6, 1, "1"},
		{0, 6, 1, "0"}, {144.125, 2, 0, "144.13"}, {-1.005, 2, 0, "-1.00"}, {9.999, 2, 0, "10.00"},
		{0.004, 2, 0, "0.00"}, {0.005, 2, 0, "0.01"}, {-0.001, 2, 0, "-0.00"}, {0.5, 0, 0, "1"}, {2.5, 0, 0, "3"},
		{1234.5678, 2, 0, "1234.57"}, {0, 2, 0, "0.00"}, {2048.0, 0, 0, "2048"}, {1e20, 2, 0, "100000000000000000000.00"},
	};
	for (size_t i = 0; i < sizeof t / sizeof *t; i++) {
		const char *r = Q_MsvcFloat(t[i].v, t[i].prec, t[i].g);
		if (strcmp(r, t[i].s))
			printf("Q_MsvcFloat(%.17g, %d, %d) = %s, not %s\n", t[i].v, t[i].prec, t[i].g, r, t[i].s);
		CHECK(!strcmp(r, t[i].s));
	}
}

static void test_area_portals(void) // CM_AdjustAreaPortalState 0x4221e0: open counts, floods
{
	CM_InitAreas(4);
	CHECK(CM_AreasConnected(1, 1) && !CM_AreasConnected(0, 1) && !CM_AreasConnected(-1, -1));
	CM_AdjustAreaPortalState(0, 1, 1);
	CM_AdjustAreaPortalState(1, 2, 1);
	CHECK(CM_AreasConnected(0, 2) && !CM_AreasConnected(0, 3));
	CM_AdjustAreaPortalState(1, 2, 1); // two doors between 1 and 2: one closing keeps them joined
	CM_AdjustAreaPortalState(2, 1, 0);
	CHECK(CM_AreasConnected(0, 2));
	CM_AdjustAreaPortalState(1, 2, 0);
	CHECK(!CM_AreasConnected(0, 2) && CM_AreasConnected(0, 1));
	CM_AdjustAreaPortalState(2, 3, 0); // closing a closed one: nothing
	CHECK(!CM_AreasConnected(2, 3));
	CM_AdjustAreaPortalState(-1, 2, 1); // a door touching one area: nothing
	CHECK(!CM_AreasConnected(1, 2));
	CM_FreeMap();
}

int main(void)
{
	Cvar_Init();
	Cmd_Init();
	test_tokenizer();
	test_nametab();
	test_flush_io();
	test_cg_snapshots();
	test_cbuf();
	test_cvars();
	test_gsc();
	test_info();
	test_strings_adr();
	test_bsp();
	test_view_matrix();
	test_materials();
	test_dobj();
	test_calc_abs_delta();
	test_menus();
	test_messages();
	test_keys();
	test_mouse();
	test_console();
	test_sound();
	test_fx();
	test_pure();
	test_install15();
	test_download_strings();
	test_menu_items();
	test_download_shaders();
	test_http();
	test_view_kick();
	test_shellshock();
	test_stack_slot();
	test_broadcast();
	test_fog();
	test_tangents();
	test_earthquake();
	test_cdkey();
	test_msvc_float();
	test_area_portals();
	printf("%d/%d checks passed\n", checks - failures, checks);
	return failures != 0;
}
