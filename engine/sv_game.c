// libcod1 engine: the server's side of the game module (sv_game.c): vmMain(cmd, ...) runs the game
// logic, which calls back through numbered syscalls and the script-system table (game_api.h).
// Until our own game logic exists, the 32-bit test rig (build/libcod1_32) runs the original DLL
// here: Sys_LoadGameDll comes from src/gamehost.c there and is NULL in the x64 build.
#include "server.h"
#include "cm.h"
#include "game_api.h"
#include "scr_local.h"
#include "xanim_tree.h"
#include "xmodel.h"
#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <SDL3/SDL_iostream.h>
#include <SDL3/SDL_timer.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void *Sys_LoadGameDll(const char *name, int (*syscall)(int, ...)) __attribute__((weak));
void Sys_UnloadGameDll(void) __attribute__((weak));
extern const game_export_t g_exports __attribute__((weak)); // ours, while it is built (engine/game/: in progress)

typedef int (*vmmain_t)(int cmd, ...);
static vmmain_t game_vm;

// argument words: pointers into the game's memory (32-bit rig), ints, float bits
#define VMA(i) ((void *)(intptr_t)args[i])
#define VMS(i) ((const char *)(intptr_t)args[i])
static float VMF(int32_t w)
{
	float f;
	memcpy(&f, &w, 4);
	return f;
}

// vmCvar_t (Cvar_Register 0x439a00, Cvar_Update 0x439a40)
typedef struct {
	int32_t handle, modification_count;
	float value;
	int32_t integer;
	char string[256];
} vmcvar_t;

static cvar_t *vm_cvars[1024]; // handle -> cvar
static int num_vm_cvars;

static void SV_CvarUpdate(vmcvar_t *vc)
{
	if (vc->handle < 0 || vc->handle >= num_vm_cvars)
		Com_Error("Cvar_Update: handle out of range");
	cvar_t *v = vm_cvars[vc->handle];
	if (v->modification_count == vc->modification_count)
		return;
	vc->modification_count = v->modification_count;
	if (strlen(v->string) + 1 > sizeof vc->string)
		Com_Error("Cvar_Update: src %s length %zu exceeds MAX_CVAR_VALUE_STRING", v->string, strlen(v->string));
	SDL_strlcpy(vc->string, v->string, sizeof vc->string);
	vc->value = v->value;
	vc->integer = v->integer;
}

static void SV_CvarRegister(vmcvar_t *vc, const char *name, const char *value, int flags)
{
	cvar_t *v = Cvar_Get(name, value, flags);
	if (!vc)
		return;
	int h = 0;
	while (h < num_vm_cvars && vm_cvars[h] != v)
		h++;
	if (h == num_vm_cvars) {
		if (num_vm_cvars == (int)(sizeof vm_cvars / sizeof *vm_cvars))
			Com_Error("Cvar_Register: too many cvars");
		vm_cvars[num_vm_cvars++] = v;
	}
	vc->handle = h;
	vc->modification_count = -1;
	SV_CvarUpdate(vc);
}

// game file handles (FS_FOpenFileByMode 0x42d450): reads served from the whole file in memory
static struct {
	char *data;
	int len, pos;
	SDL_IOStream *out;
	int sync; // mode 3 (FS_APPEND_SYNC): flushed after each write
} game_files[64]; // 0 = none

static int SV_FOpenFile(const char *path, int32_t *handle, int mode)
{
	int h = 1;
	while (h < 64 && (game_files[h].data || game_files[h].out))
		h++;
	if (h == 64)
		Com_Error("FS_FOpenFileByMode: none free");
	if (mode == 0) {
		void *data;
		int len = FS_ReadFile(path, &data);
		if (!handle) { // only the length
			if (len >= 0)
				FS_FreeFile(data);
			return len;
		}
		*handle = 0;
		if (len < 0)
			return -1;
		game_files[h].data = data, game_files[h].len = len, game_files[h].pos = 0;
		*handle = h;
		return len;
	}
	if (mode < 1 || mode > 3)
		Com_Error("FSH_FOpenFile: bad mode");
	game_files[h].out = FS_GameOpenMode(path, mode == 1 ? "wb" : "ab");
	game_files[h].sync = mode == 3;
	*handle = game_files[h].out ? h : 0;
	return game_files[h].out ? 0 : -1;
}

// one weapon-info block shared by the game (owner 1) and the cgame (2) of a listen server;
// *loaded tells the caller another owner filled it already (0x438dc0, 0x438e10)
static void *weapon_info;
static int weapon_info_owner;

static void *SV_GetWeaponInfoMemory(int size, int32_t *loaded)
{
	if (size < 1)
		return NULL;
	if (!weapon_info) {
		weapon_info = Z_Malloc((size_t)size); // ponytail: hunk memory in the original, kept until restart
		*loaded = 0;
		weapon_info_owner = 1;
	} else {
		*loaded = weapon_info_owner;
		if (!weapon_info_owner)
			weapon_info_owner = 1;
	}
	return weapon_info;
}

// XModelGet 0x455f50 / XModelPrecache 0x48b290: "xmodel/<name>", loaded once; a missing one
// "DEFAULT" (no parts, no collision) after a message
static struct {
	char name[64];
	xmodel_t *model;
} sv_xmodels[512];
static int sv_num_xmodels;

xmodel_t *SV_XModelGet(const char *path)
{
	if (Q_stricmpn(path, "xmodel", 6) || (path[6] != '/' && path[6] != '\\'))
		Com_Error("bad model name '%s'", path);
	const char *name = path + 7;
	for (int i = 0; i < sv_num_xmodels; i++)
		if (!Q_stricmp(sv_xmodels[i].name, name))
			return sv_xmodels[i].model;
	static xmodel_t default_model = {.name = "DEFAULT"};
	xmodel_t *m = XModel_Load(name);
	if (!m) {
		Com_Printf("ERROR: Cannot precache 'xmodel/%s'\n", name);
		return &default_model; // ponytail: an empty one; the original loads its built-in default
	}
	if (sv_num_xmodels == (int)(sizeof sv_xmodels / sizeof *sv_xmodels))
		Com_Error("SV_XModelGet: too many models");
	SDL_strlcpy(sv_xmodels[sv_num_xmodels].name, name, sizeof sv_xmodels[0].name);
	sv_xmodels[sv_num_xmodels++].model = m;
	return m;
}

// the server's cursor into the map's entity string (GetEntityToken / ResetEntityParsePoint)
static const char *sv_entity_parse;
static void SV_DumpEntities(const char *path);

static void copy_out(char *dst, const char *src, int size)
{
	if (size > 0)
		SDL_strlcpy(dst, src, (size_t)size);
}

// GetEntityToken: the next token of the map's entity string; 0 at its end
int SV_GetEntityToken(char *buf, int size)
{
	const char *tok = Com_Parse(&sv_entity_parse);
	copy_out(buf, tok, size);
	return tok[0] != 0 || *sv_entity_parse != 0;
}

// the game's hunk (0x432170 / 0x432280): zeroed blocks, the size rounded up to the alignment; the
// game leans on that: it asks strlen bytes for a string and copies its NUL too (0x20035041), so
// ours has a spare byte before rounding. Freed with the DLL (SpawnServer's Hunk_Clear).
static void **game_hunk;
static int game_hunk_n, game_hunk_cap;

static void *game_hunk_alloc(int size, int align)
{
	if (align < 16)
		align = 16;
	size_t n = ((size_t)(size > 0 ? size : 0) + 1 + (size_t)align - 1) & ~((size_t)align - 1);
	void *p = SDL_aligned_alloc((size_t)align, n);
	if (!p)
		Com_Error("Hunk_Alloc: %i bytes", size);
	memset(p, 0, n);
	if (game_hunk_n == game_hunk_cap)
		game_hunk = realloc(game_hunk, (size_t)(game_hunk_cap = game_hunk_cap ? game_hunk_cap * 2 : 256) * sizeof *game_hunk);
	game_hunk[game_hunk_n++] = p;
	return p;
}

static int SV_GameSystemCalls(const int32_t *args)
{
	switch (args[0]) {
	case 0: // Printf
		Com_Printf("%s", VMS(1));
		return 0;
	case 1: // Error
	case 2: // Error_Localized
		Com_Error("%s", VMS(1));
	case 3: // Milliseconds
		return (int)SDL_GetTicks();
	case 4: // Cvar_Register(vmCvar, name, value, flags)
		SV_CvarRegister(VMA(1), VMS(2), VMS(3), args[4]);
		return 0;
	case 5: // Cvar_Update
		SV_CvarUpdate(VMA(1));
		return 0;
	case 6: // Cvar_Set
		Cvar_Set(VMS(1), VMS(2));
		return 0;
	case 7: { // Cvar_VariableIntegerValue (0 when missing)
		cvar_t *v = Cvar_Find(VMS(1));
		return v ? v->integer : 0;
	}
	case 8: { // Cvar_VariableValue(name, float *out)
		cvar_t *v = Cvar_Find(VMS(1));
		*(float *)VMA(2) = v ? v->value : 0;
		return 0;
	}
	case 9: { // Cvar_VariableStringBuffer(name, buf, size)
		cvar_t *v = Cvar_Find(VMS(1));
		copy_out(VMA(2), v ? v->string : "", args[3]);
		return 0;
	}
	case 10: // Argc
		return Cmd_Argc();
	case 11: // Argv(n, buf, size)
		copy_out(VMA(2), Cmd_Argv(args[1]), args[3]);
		return 0;
	case 12: case 13: // Hunk_Alloc(size), Hunk_AllocLow(size): 32-aligned
		return (int)(intptr_t)game_hunk_alloc(args[1], 32);
	case 14: case 15: // Hunk_AllocAlign(size, align), Hunk_AllocLowAlign(size, align)
		return (int)(intptr_t)game_hunk_alloc(args[1], args[2]);
	case 16: // Hunk_AllocateTempMemory(size)
		return (int)(intptr_t)game_hunk_alloc(args[1], 16);
	case 17: // Hunk_FreeTempMemory
		return 0;
	case 18: // FS_FOpenFile(path, int *handle, mode): the length (read), 0 or -1
		return SV_FOpenFile(VMS(1), VMA(2), args[3]);
	case 19: { // FS_Read(buf, len, handle)
		int h = args[3], n = args[2];
		if (h <= 0 || h >= 64 || !game_files[h].data)
			return 0;
		if (n > game_files[h].len - game_files[h].pos)
			n = game_files[h].len - game_files[h].pos;
		memcpy(VMA(1), game_files[h].data + game_files[h].pos, (size_t)n);
		game_files[h].pos += n;
		return n;
	}
	case 20: { // FS_Write(buf, len, handle)
		int h = args[3];
		if (h <= 0 || h >= 64 || !game_files[h].out)
			return 0;
		int n = (int)SDL_WriteIO(game_files[h].out, VMA(1), (size_t)args[2]);
		if (game_files[h].sync)
			FS_FlushIO(game_files[h].out);
		return n;
	}
	case 21: { // FS_Rename(from, to) in the game directory
		const char *dir = Cvar_VariableString("fs_game");
		char from[256], to[256];
		snprintf(from, sizeof from, "%s/%s", *dir ? dir : "main", VMS(1));
		snprintf(to, sizeof to, "%s/%s", *dir ? dir : "main", VMS(2));
		FS_HomeRename(from, to);
		return 0;
	}
	case 22: { // FS_FCloseFile
		int h = args[1];
		if (h > 0 && h < 64) {
			if (game_files[h].data)
				FS_FreeFile(game_files[h].data);
			if (game_files[h].out)
				SDL_CloseIO(game_files[h].out);
			memset(&game_files[h], 0, sizeof game_files[h]);
		}
		return 0;
	}
	case 55: // GetEntityToken(buffer, size)
		return SV_GetEntityToken(VMA(1), args[2]);
	case 135: // ResetEntityParsePoint
		sv_entity_parse = CM_EntityString();
		return 0;
	case 24: // LocateGameData(gEntities, numGEntities, sizeofGEntity, gClients, sizeofGClient)
		sv.gentities = VMA(1);
		sv.num_entities = args[2];
		sv.gentity_size = args[3];
		sv.gclients = VMA(4);
		sv.gclient_size = args[5];
		CM_SetEntities((char *)sv.gentities + offsetof(sv_gentity_t, contents), sv.gentity_size);
		return 0;
	case 75: { // XModelExists(name): the file is there
		char path[256];
		snprintf(path, sizeof path, "xmodel/%s", VMS(1));
		return FS_FileExists(path);
	}
	case 76: // XModelGet("xmodel/<name>"): the model as a handle
		return (int)(intptr_t)SV_XModelGet(VMS(1));
	case 77: // DObjCreate(models, numModels, tree, entnum, notify object)
		SV_DObjCreate(VMA(1), (uint16_t)args[2], VMA(3), args[4], (uint16_t)args[5]);
		return 0;
	case 78: // DObjExists(entnum)
		return SV_DObjExists(args[1]);
	case 79: // SafeDObjFree(entnum)
		SV_DObjFree(args[1]);
		return 0;
	case 108: // DObjUpdateServerTime(entnum, dtime, notify)
		return SV_DObjUpdateServerTime(args[1], VMF(args[2]), args[3]);
	case 109: // DObjInitServerTime(entnum, dtime)
		SV_DObjInitServerTime(args[1], VMF(args[2]));
		return 0;
	case 106: // DObjCreateSkelForBone(entnum, bone): 1 when this frame's skeleton has it
		return SV_DObjCreateSkelForBone(args[1], args[2]);
	case 107: // DObjCreateSkelForBones(entnum, partBits): 1 when this frame's skeleton has them
		return SV_DObjCreateSkelForBones(args[1], VMA(2));
	case 110: // DObjGetHierarchyBits(entnum, bone, partBits out)
		SV_DObjGetHierarchyBits(args[1], args[2], VMA(3));
		return 0;
	case 111: // DObjCalcAnim(entnum, partBits)
		SV_DObjCalcAnim(args[1], VMA(2));
		return 0;
	case 112: // DObjCalcSkel(entnum, partBits)
		SV_DObjCalcSkel(args[1], VMA(2));
		return 0;
	case 116: // DObjNumBones(entnum)
		return SV_DObjNumBones(args[1]);
	case 117: // DObjGetBoneIndex(entnum, name): -1 none
		return SV_DObjGetBoneIndex(args[1], VMS(2));
	case 118: // DObjGetMatrixArray(entnum): 64 bytes a bone
		return (int)(intptr_t)SV_DObjGetMatrixArray(args[1]);
	case 125: // DObjGetRotTransArray(entnum): 32 bytes a bone
		return (int)(intptr_t)SV_DObjGetRotTransArray(args[1]);
	case 126: // DObjSetRotTransIndex(entnum, partBits, bone)
	case 127: // DObjSetControlRotTransIndex(entnum, partBits, bone)
		return SV_DObjSetRotTransIndex(args[1], VMA(2), args[3], args[0] == 127);
	case 129: // DObjGetTree(entnum)
		return (int)(intptr_t)SV_DObjTree(args[1]);
	case 34: // Trace(results, start, mins, maxs, end, passEntityNum, contentmask)
	case 35: // TraceCapsule: the same with players' capsule
		SV_Trace(VMA(1), VMA(2), VMA(3), VMA(4), VMA(5), args[6], args[7], args[0] == 35, 0, NULL, 0);
		return 0;
	case 38: // SightTraceToEntity(start, mins, maxs, end, entityNum, contentmask): -1 blocked
		return SV_SightTraceToEntity(VMA(1), VMA(2), VMA(3), VMA(4), args[5], args[6]);
	case 43: // LocationalTrace(results, start, end, passEntityNum, contentmask, priority table)
		SV_Trace(VMA(1), VMA(2), NULL, NULL, VMA(3), args[4], args[5], 0, 1, VMA(6), 1);
		return 0;
	case 23: // SendConsoleCommand(when, text): Cbuf_ExecuteText 0x428290 (0 now, 1 insert, 2 append)
		if (args[1] == 0) {
			if (VMS(2) && *VMS(2))
				Cmd_ExecuteString(VMS(2));
			else
				Cbuf_Execute();
		} else if (args[1] == 1)
			Cbuf_InsertText(VMS(2));
		else if (args[1] == 2)
			Cbuf_AddText(VMS(2));
		else
			Com_Error("Cbuf_ExecuteText: bad exec_when");
		return 0;
	case 45: // InPVS(p1, p2)
		return SV_InPVS(VMA(1), VMA(2));
	case 48: // AdjustAreaPortalState(ent, open)
		SV_AdjustAreaPortalState(VMA(1), args[2]);
		return 0;
	case 47: // InSnapshot(point, entnum)
		return SV_InSnapshot(VMA(1), args[2]);
	case 44: // PointContents(point, passEntityNum, contentmask)
		return SV_PointContents(VMA(1), args[2], args[3]);
	case 53: // EntityContact(mins, maxs, ent)
	case 59: // EntityContactCapsule(mins, maxs, ent)
		return SV_EntityContact(VMA(1), VMA(2), VMA(3), args[0] == 59);
	case 58: { // SnapVector(v): x87 fistp, to the nearest (even) integer (0x465a10)
		float *v = VMA(1);
		for (int i = 0; i < 3; i++)
			v[i] = fabsf(v[i]) < 2147483648.0f ? (float)(int32_t)lrintf(v[i]) : -2147483648.0f;
		return 0;
	}
	case 69: // SetArchive(on)
		sv.archive = args[1];
		return 0;
	case 33: // SetBrushModel(ent): its s.index
		SV_SetBrushModel(VMA(1));
		return 0;
	case 50: // LinkEntity(ent)
		SV_LinkEntity(VMA(1));
		return 0;
	case 51: // UnlinkEntity(ent)
		SV_UnlinkEntity(VMA(1));
		return 0;
	case 52: // EntitiesInBox(mins, maxs, list, max, contentmask)
		return CM_AreaEntities(VMA(1), VMA(2), VMA(3), args[4], args[5]);
	case 25: // DropClient(clientNum, reason) (0x455960)
		if (args[1] >= 0 && args[1] < sv.max_clients)
			SV_DropClient(&sv.clients[args[1]], VMS(2));
		return 0;
	case 26: // SendServerCommand(clientNum or -1, reliable, text) (0x455910)
		if (args[1] == -1)
			SV_SendServerCommand(NULL, args[2], "%s", VMS(3));
		else if (args[1] >= 0 && args[1] < sv.max_clients)
			SV_SendServerCommand(&sv.clients[args[1]], args[2], "%s", VMS(3));
		return 0;
	case 30: // GetUserinfo(clientNum, buf, size) (0x458000)
		if (args[3] < 1)
			Com_Error("SV_GetUserinfo: bufferSize == %i", args[3]);
		if (args[1] < 0 || args[1] >= sv.max_clients)
			Com_Error("SV_GetUserinfo: bad index %i", args[1]);
		SDL_strlcpy(VMA(2), sv.clients[args[1]].userinfo, (size_t)args[3]);
		return 0;
	case 31: // SetUserinfo(clientNum, text) (0x457f70): the name follows it
		if (args[1] < 0 || args[1] >= sv.max_clients)
			Com_Error("SV_SetUserinfo: bad index %i", args[1]);
		SDL_strlcpy(sv.clients[args[1]].userinfo, VMS(2) ? VMS(2) : "", sizeof sv.clients[0].userinfo);
		SDL_strlcpy(sv.clients[args[1]].name, Info_ValueForKey(sv.clients[args[1]].userinfo, "name"), sizeof sv.clients[0].name);
		return 0;
	case 134: // FreeClientScriptPers()
		SV_FreeClientScriptPers();
		return 0;
	case 65: // AddTestClient()
		return SV_AddTestClient();
	case 66: // GetArchivedPlayerState(clientNum, &archiveTime, ps) (0x45d500)
		return SV_GetArchivedPlayerState(args[1], VMA(2), VMA(3));
	case 54: // GetUsercmd(clientNum, cmd) (0x455ef0)
		if (args[1] < 0 || args[1] >= sv.max_clients)
			Com_Error("SV_GetUsercmd: bad clientNum:%i", args[1]);
		memcpy(VMA(2), &sv.clients[args[1]].last_usercmd, sizeof(usercmd_t));
		return 0;
	case 32: // GetServerinfo(buf, size)
		if (args[2] < 1)
			Com_Error("SV_GetServerinfo: size == %d", args[2]);
		copy_out(VMA(1), Cvar_InfoString(CVAR_SERVERINFO), args[2]);
		return 0;
	case 132: // GetWeaponInfoMemory(size, int *loaded)
		return (int)(intptr_t)SV_GetWeaponInfoMemory(args[1], VMA(2));
	case 133: // FreeWeaponInfoMemory(keep)
		if (weapon_info_owner == 1) {
			if (!args[1])
				weapon_info = NULL;
			weapon_info_owner = 0;
		}
		return 0;
	case 27: // SetConfigstring(index, value)
		SV_SetConfigstring(args[1], VMS(2));
		return 0;
	case 28: // GetConfigstring(index, buf, size)
		SV_GetConfigstring(args[1], VMA(2), args[3]);
		return 0;
	case 29: // GetConfigstringConst(index)
		return (int)(intptr_t)SV_GetConfigstringConst(args[1]);
	case 72: // XAnimCreateTree(anims): hunk memory in the original
	case 73: // XAnimCreateSmallTree(anims)
		return (int)(intptr_t)XAnim_CreateTree(VMA(1));
	case 74: // XAnimFreeSmallTree(tree)
		XAnim_FreeTree(VMA(1));
		return 0;
	case 80: // XAnimGetAnims(tree)
		return (int)(intptr_t)((xanim_tree_t *)VMA(1))->anims;
	case 82: // XAnimClearTreeGoalWeights(tree, node, blend)
		XAnim_ClearTreeGoalWeights(VMA(1), args[2], VMF(args[3]));
		return 0;
	case 83: // XAnimClearGoalWeight(tree, node, blend)
		XAnim_ClearGoalWeight(VMA(1), args[2], VMF(args[3]));
		return 0;
	case 84: // XAnimClearTreeGoalWeightsStrict(tree, node, blend)
		XAnim_ClearTreeGoalWeightsStrict(VMA(1), args[2], VMF(args[3]));
		return 0;
	// (tree, node, goal, blend, rate, notify name, restart)
	case 85:
		XAnim_SetCompleteGoalWeightKnob(VMA(1), args[2], VMF(args[3]), VMF(args[4]), VMF(args[5]), (uint16_t)args[6], args[7]);
		return 0;
	case 86: // (tree, node, root, goal, blend, rate, notify name, restart)
		return XAnim_SetCompleteGoalWeightKnobAll(VMA(1), args[2], args[3], VMF(args[4]), VMF(args[5]), VMF(args[6]),
							  (uint16_t)args[7], args[8]);
	case 87: // XAnimSetAnimRate(tree, node, rate)
		XAnim_SetAnimRate(VMA(1), args[2], VMF(args[3]));
		return 0;
	case 88: // XAnimSetTime(tree, node, time)
		XAnim_SetTime(VMA(1), args[2], VMF(args[3]));
		return 0;
	case 89:
		XAnim_SetGoalWeightKnob(VMA(1), args[2], VMF(args[3]), VMF(args[4]), VMF(args[5]), (uint16_t)args[6], args[7]);
		return 0;
	case 90: // XAnimClearTree(tree)
		XAnim_ClearTree(VMA(1));
		return 0;
	case 95:
		XAnim_SetCompleteGoalWeight(VMA(1), args[2], VMF(args[3]), VMF(args[4]), VMF(args[5]), (uint16_t)args[6], args[7]);
		return 0;
	case 96:
		XAnim_SetGoalWeight(VMA(1), args[2], VMF(args[3]), VMF(args[4]), VMF(args[5]), (uint16_t)args[6], args[7]);
		return 0;
	case 103: // XAnimGetTime(tree, node): float bits
	case 104: { // XAnimGetWeight(tree, node)
		float f = args[0] == 103 ? XAnim_GetTime(VMA(1), args[2]) : XAnim_GetWeight(VMA(1), args[2]);
		int32_t bits;
		memcpy(&bits, &f, 4);
		return bits;
	}
	case 120: // XAnimHasFinished(tree, node)
		return XAnim_HasFinished(VMA(1), args[2]);
	case 121: // XAnimGetNumChildren(tree number, node)
		return Scr_GetAnims(args[1])->entries[args[2]].child_count;
	case 122: // XAnimGetChildAt(tree number, node, i)
		return Scr_GetAnims(args[1])->entries[args[2]].first_child + args[3];
	case 91: { // XAnimHasTime(tree number, node): a clip, or a group that syncs its children (0x456800)
		scr_animtree_t *t = Scr_GetAnims(args[1]);
		return !t->entries[args[2]].child_count || (t->entries[args[2]].flags & 3);
	}
	case 92: // XAnimIsPrimitive(tree number, node)
		return !Scr_GetAnims(args[1])->entries[args[2]].child_count;
	case 93: // XAnimGetLength(tree, node): ms
		return XAnim_TreeLengthMs(VMA(1), args[2]);
	case 94: { // XAnimGetLengthSeconds(tree number, node): float bits
		scr_animtree_t *t = Scr_GetAnims(args[1]);
		const xanim_t *a = t->entries[args[2]].anim;
		double sec = a && a->framerate > 0 ? (double)(a->keys - 1) / (double)a->framerate : 0;
		float f = (float)sec;
		int32_t bits;
		memcpy(&bits, &f, 4);
		return bits;
	}
	case 97: // XAnimCalcAbsDelta(tree, node, float rot[2], float trans[3])
		XAnim_CalcAbsDelta(VMA(1), args[2], VMA(3), VMA(4));
		return 0;
	case 99: { // XAnimGetRelDelta(tree number, node, float rot[2], float trans[3], t0, t1)
		scr_animtree_t *t = Scr_GetAnims(args[1]);
		const xanim_t *a = t->entries[args[2]].child_count ? NULL : t->entries[args[2]].anim;
		XAnim_GetRelDelta(a, VMA(3), VMA(4), VMF(args[5]), VMF(args[6]));
		return 0;
	}
	case 100: { // XAnimGetAbsDelta(tree number, node, float rot[2], float trans[3], time)
		scr_animtree_t *t = Scr_GetAnims(args[1]);
		const xanim_t *a = t->entries[args[2]].child_count ? NULL : t->entries[args[2]].anim;
		XAnim_GetAbsDelta(a, VMA(3), VMA(4), VMF(args[5]));
		return 0;
	}
	case 101: // XAnimIsLooped(tree number, node)
		return XAnim_TreeIsLooped(Scr_GetAnims(args[1]), args[2]);
	case 102: { // XAnimNotetrackExists(tree number, node, name)
		scr_animtree_t *t = Scr_GetAnims(args[1]);
		const xanim_t *a = t->entries[args[2]].child_count ? NULL : t->entries[args[2]].anim;
		const char *name = SL_ConvertToString((uint16_t)args[3]);
		for (int i = 0; a && i < a->num_notes; i++)
			if (!strcmp(a->notes[i].name, name))
				return 1;
		return 0;
	}
	case 128: { // XAnimGetAnimName(tree number, node)
		scr_animtree_t *t = Scr_GetAnims(args[1]);
		return (int)(intptr_t)(t->entries[args[2]].child_count ? "<non-leaf anim>" : SL_ConvertToString(t->entries[args[2]].name));
	}
	case 130: // XAnimGetAnimTreeSize(tree)
		return ((scr_animtree_t *)VMA(1))->num_nodes;
	case 56: { // FS_GetFileList(dir, ext, buf, size): "name\0" each while they fit; the count (0x42b750)
		char *buf = VMA(3);
		int size = args[4];
		*buf = 0;
		if (!Q_stricmp(VMS(1), "$modlist"))
			return FS_GetModList(buf, size);
		int count = 0, used = 0, total;
		char **list = FS_ListFiles(VMS(1), VMS(2), &total);
		size_t skip = strlen(VMS(1)) + 1; // names relative to dir
		for (char **f = list; f && *f; f++) {
			const char *name = strlen(*f) > skip ? *f + skip : *f;
			int n = (int)strlen(name) + 1;
			if (used + n + 1 > size)
				break;
			memcpy(buf + used, name, (size_t)n);
			used += n;
			count++;
		}
		FS_FreeFileList(list);
		return count;
	}
	case 70: // Z_Malloc
		return (int)(intptr_t)Z_Malloc((size_t)args[1]);
	case 71: // Z_Free
		free(VMA(1));
		return 0;
	default: {
		unsigned n = (unsigned)args[0];
		const char *name = n < sizeof game_syscall_names / sizeof *game_syscall_names ? game_syscall_names[n] : NULL;
		Com_Error("unimplemented: game syscall %d (%s)", args[0], name ? name : "?");
	}
	}
}

// the script-system table: a stub per slot until the VM implements it
#define SCR_STUB(n, name) \
	static void stub_##name(void) { Com_Error("unimplemented: script function %d (%s)", n, #name); }
GAME_SCR_IMPORTS(SCR_STUB)
#define SCR_ENTRY(n, name) [n] = (void *)stub_##name,
static void *scr_imports[102] = {GAME_SCR_IMPORTS(SCR_ENTRY)};
static void **game_scr; // the game's 5 (GAME_SCR_*)

// the DLL's syscall: cdecl with up to 15 words after the number (pointers, ints, float bits)
static int SV_DllSyscall(int arg, ...)
{
	XAnim_SetUser(1);
	int32_t a[16] = {arg};
	va_list ap;
	va_start(ap, arg);
	for (int i = 1; i < 16; i++) // reads past the real ones: caller's stack, unused
		a[i] = va_arg(ap, int32_t);
	va_end(ap);
	return SV_GameSystemCalls(a);
}

// the DLL behind the typed interface: vmMain(cmd, words); pointers fit a word in the 32-bit rig
#define VM(...) game_vm(__VA_ARGS__, 0, 0, 0, 0, 0)
static void dll_init(int t, int seed, int restart, int persist) { VM(GAME_INIT, t, seed, restart, persist); }
static void dll_shutdown(int restart) { VM(GAME_SHUTDOWN, restart); }
static const char *dll_client_connect(int n, unsigned pers) { return (const char *)(intptr_t)VM(GAME_CLIENT_CONNECT, n, (int)pers); }
static void dll_client_begin(int n) { VM(GAME_CLIENT_BEGIN, n); }
static void dll_client_userinfo_changed(int n) { VM(GAME_CLIENT_USERINFO_CHANGED, n); }
static void dll_client_disconnect(int n) { VM(GAME_CLIENT_DISCONNECT, n); }
static void dll_client_command(int n) { VM(GAME_CLIENT_COMMAND, n); }
static void dll_client_think(int n) { VM(GAME_CLIENT_THINK, n); }
static int dll_get_follow_playerstate(int n, void *ps) { return VM(GAME_GET_FOLLOW_PLAYERSTATE, n, (int)(intptr_t)ps); }
static void dll_update_cvars(void) { VM(GAME_UPDATE_CVARS); }
static void dll_run_frame(int t) { VM(GAME_RUN_FRAME, t); }
static int dll_console_command(void) { return VM(GAME_CONSOLE_COMMAND); }
static void dll_dobj_calc_pose(int n) { VM(GAME_DOBJ_CALC_POSE, n); }
static int dll_weapon_exists(int i) { return VM(GAME_WEAPON_EXISTS, i); }
static void dll_set_savepersist(int v) { VM(GAME_SET_SAVEPERSIST, v); }
static int dll_get_savepersist(void) { return VM(GAME_GET_SAVEPERSIST); }
static const void *dll_client_state(int n) { return (const void *)(intptr_t)VM(GAME_GET_CLIENT_STATE, n); }
static int dll_get_archive_time(int n) { return VM(GAME_GET_ARCHIVE_TIME, n); }
static void dll_set_archive_time(int n, int t) { VM(GAME_SET_ARCHIVE_TIME, n, t); }
static int dll_client_score(int n) { return VM(GAME_GET_CLIENT_SCORE, n); }
static const game_export_t dll_exports = {
	dll_init, dll_shutdown, dll_client_connect, dll_client_begin, dll_client_userinfo_changed, dll_client_disconnect,
	dll_client_command, dll_client_think, dll_get_follow_playerstate, dll_update_cvars, dll_run_frame,
	dll_console_command, dll_dobj_calc_pose, dll_weapon_exists, dll_set_savepersist, dll_get_savepersist,
	dll_client_state, dll_get_archive_time, dll_set_archive_time, dll_client_score,
};
#undef VM

const game_export_t *game;

sv_gentity_t *SV_GentityNum(int num)
{
	return (sv_gentity_t *)((char *)sv.gentities + (size_t)num * sv.gentity_size);
}

// MP: our game module; the rig (libcod1_32) with LIBCOD1_ORIGGAME=1: the original DLL (SP: the DLL, ours
// doesn't exist yet)
void SV_InitGameProgs(int savepersist)
{
	const char *orig = getenv("LIBCOD1_ORIGGAME");
	if (Com_IsSingleplayer() || (Sys_LoadGameDll && orig && atoi(orig))) {
		const char *dll = Com_IsSingleplayer() ? "gamex86.dll" : "main/game_mp_x86.dll";
		if (!Sys_LoadGameDll || !(game_vm = (vmmain_t)Sys_LoadGameDll(dll, SV_DllSyscall)))
			Com_Error("SV_InitGameProgs: no game module (%s)", Sys_LoadGameDll ? dll : "x64 build: own SP game logic missing");
		game = &dll_exports;
	} else {
		if (!&g_exports)
			Com_Error("SV_InitGameProgs: own game logic not built yet (engine/game/, STATUS step 4)");
		game = &g_exports;
	}
	SV_InitGameVM(0, savepersist);
}

// SV_ShutdownGameProgs 0x457970: the game's shutdown (not a restart), then the DLL unloaded (FreeLibrary:
// the next map loads it afresh)
void SV_ShutdownGameProgs(void)
{
	if (!game)
		return;
	XAnim_SetUser(1);
	game->shutdown(0);
	if (game_vm && Sys_UnloadGameDll)
		Sys_UnloadGameDll();
	game_vm = NULL;
	game = NULL;
	for (int i = 0; i < game_hunk_n; i++)
		SDL_aligned_free(game_hunk[i]);
	game_hunk_n = 0;
}

// SV_InitGameVM 0x457a60: the tables, then the game's init (restart: map_restart, the DLL kept)
void SV_InitGameVM(int restart, int savepersist)
{
	sv_entity_parse = CM_EntityString();
	XAnim_SetUser(1);
	if (game_vm) {
		Scr_FillImports(scr_imports);
		game_scr = (void **)(intptr_t)game_vm(GAME_SCR_EXCHANGE, (int)(intptr_t)scr_imports);
		scr_game_getfunction = (scr_getfunction_t)game_scr[GAME_SCR_GETFUNCTION];
		scr_game_getmethod = (scr_getfunction_t)game_scr[GAME_SCR_GETMETHOD];
		scr_game_setfield = (scr_objectfield_t)game_scr[GAME_SCR_SETOBJECTFIELD];
		scr_game_getfield = (scr_objectfield_t)game_scr[GAME_SCR_GETOBJECTFIELD];
	} else
		Scr_Init(); // ours sets the callbacks in its init
	const char *seed = getenv("LIBCOD1_SV_SEED"); // the game's srand: Com_Milliseconds (0x457a96); fixed for tests
	game->init(sv.time, seed ? atoi(seed) : (int)SDL_GetTicks(), restart, savepersist);
	if (getenv("LIBCOD1_DUMPWORLD_INIT")) { // tests/world_check.sh INIT=1: the tree with the spawned entities
		CM_DumpWorld(getenv("LIBCOD1_DUMPWORLD_INIT"));
		SV_DumpEntities(getenv("LIBCOD1_DUMPWORLD_INIT"));
	}
}

// world_check's entity lines (tests/world_tree.py prints the original's): "E num etype contents
// svflags linked absmin absmax" for each entity in use; their classnames to <path>.names
static void SV_DumpEntities(const char *path)
{
	FILE *f = fopen(path, "a");
	char names[512];
	snprintf(names, sizeof names, "%s.names", path);
	FILE *n = fopen(names, "w");
	if (!f || !n) {
		if (f)
			fclose(f);
		if (n)
			fclose(n);
		return;
	}
	for (int i = 0; i < sv.num_entities; i++) {
		const uint8_t *g = (const uint8_t *)sv.gentities + (size_t)i * sv.gentity_size;
		const sv_gentity_t *e = (const sv_gentity_t *)g;
		if (!g[0x160]) // inuse (the 32-bit layout: the rig)
			continue;
		fprintf(f, "E %d %d %x %x %d %.3f %.3f %.3f %.3f %.3f %.3f\n", i, *(const int32_t *)(g + 4), e->contents, e->svflags, e->linked,
			e->absmin[0], e->absmin[1], e->absmin[2], e->absmax[0], e->absmax[1], e->absmax[2]);
		fprintf(n, "%d %s\n", i, SL_ConvertToString(*(const uint16_t *)(g + 0x176)));
	}
	fclose(f);
	fclose(n);
}

// SV_RestartGameProgs 0x457b00 (map_restart): the game shut down for a restart, then started again
void SV_RestartGameProgs(int savepersist)
{
	XAnim_SetUser(1);
	game->shutdown(1);
	SV_InitGameVM(1, savepersist);
}
