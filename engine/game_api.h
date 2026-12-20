// libcod1 engine: the game module interface of MP 1.1 (game_mp_x86.dll; cod_lnxded 1.1d's
// game.mp.i386.so names them). Two parts: the numbered syscalls (trap_*, through dllEntry's
// function) and a table of 102 script-system functions the engine hands over with
// vmMain(GAME_SCR_EXCHANGE, table) (cdecl; the game keeps a copy, Linux at 0xd0fc0, Windows at
// 0x200a04f8) in return for 5 of its own (GAME_SCR_*). Slots the game never calls: unused_N.
#pragma once

enum {
	GAME_INIT, // (levelTime, randomSeed, restart, savepersist)
	GAME_SHUTDOWN, // (restart)
	GAME_CLIENT_CONNECT, // (clientNum, scriptPersId): a denial string or NULL
	GAME_CLIENT_BEGIN, // (clientNum)
	GAME_CLIENT_USERINFO_CHANGED, // (clientNum)
	GAME_CLIENT_DISCONNECT, // (clientNum)
	GAME_CLIENT_COMMAND, // (clientNum)
	GAME_CLIENT_THINK, // (clientNum)
	GAME_GET_FOLLOW_PLAYERSTATE, // (clientNum, playerState_t *)
	GAME_UPDATE_CVARS,
	GAME_RUN_FRAME, // (levelTime)
	GAME_CONSOLE_COMMAND,
	GAME_SCR_EXCHANGE, // eax/arg: our table; returns the game's 5 functions
	GAME_DOBJ_CALC_POSE, // (entnum)
	GAME_WEAPON_EXISTS, // (index)
	GAME_SET_SAVEPERSIST, // (value)
	GAME_GET_SAVEPERSIST,
	// per-client parts of the game's level struct (n * 0x22c4)
	GAME_GET_CLIENT_STATE, // (clientNum): its clientState_t (level+0x2178), what snapshots carry
	GAME_GET_ARCHIVE_TIME, // (clientNum): level+0x20dc, the killcam's time back (0 live; 0x45b030: test clients move only live)
	GAME_SET_ARCHIVE_TIME, // (clientNum, time)
	GAME_GET_CLIENT_SCORE, // (clientNum): level+0x20e0
};

// the game's functions, returned by GAME_SCR_EXCHANGE
enum { GAME_SCR_GETFUNCTION, GAME_SCR_GETMETHOD, GAME_SCR_SETOBJECTFIELD, GAME_SCR_GETOBJECTFIELD, GAME_SCR_LOADREAD };

#define GAME_SCR_IMPORTS(X) \
	X(0, Scr_GetBool) \
	X(1, Scr_GetInt) \
	X(2, Scr_GetAnim) \
	X(3, Scr_GetAnimTree) \
	X(4, Scr_GetFloat) \
	X(5, Scr_GetString) \
	X(6, Scr_GetConstString) \
	X(7, Scr_GetDebugString) \
	X(8, Scr_GetIString) \
	X(9, Scr_GetConstIString) \
	X(10, Scr_GetVector) \
	X(11, Scr_GetFunc) \
	X(12, Scr_GetType) \
	X(13, Scr_GetPointerType) \
	X(14, Scr_GetEntityNum) \
	X(15, Scr_GetNumParam) \
	X(16, Scr_AddBool) \
	X(17, Scr_AddInt) \
	X(18, Scr_AddFloat) \
	X(19, Scr_AddAnim) \
	X(20, Scr_AddUndefined) \
	X(21, Scr_AddEntityNum) \
	X(22, Scr_AddStruct) \
	X(23, Scr_AddString) \
	X(24, Scr_AddIString) \
	X(25, Scr_AddConstString) \
	X(26, Scr_AddVector) \
	X(27, Scr_AddObject) \
	X(28, Scr_AddArray) \
	X(29, Scr_AddArrayStringIndexed) \
	X(30, Scr_MakeArray) \
	X(31, Scr_BeginLoadScripts) \
	X(32, Scr_BeginLoadAnimTrees) \
	X(33, Scr_EndLoadScripts) \
	X(34, Scr_EndLoadAnimTrees) \
	X(35, Scr_PrecacheAnimTrees) \
	X(36, Scr_FreeScripts) \
	X(37, Scr_FreeGameVariable) \
	X(38, Scr_ShutdownSystem) \
	X(39, Scr_IsSystemActive) \
	X(40, Scr_AddExecThread) \
	X(41, Scr_AddExecEntThreadNum) \
	X(42, Scr_ExecThread) \
	X(43, Scr_ExecEntThreadNum) \
	X(44, Scr_IsThreadAlive) \
	X(45, Scr_Error) \
	X(46, Scr_ErrorWithDialogMessage) \
	X(47, Scr_ParamError) \
	X(48, Scr_ObjectError) \
	X(49, Scr_SetDynamicEntityField) \
	X(50, Scr_FreeEntityNum) \
	X(51, Scr_GetEntityId) \
	X(52, Scr_SetClassMap) \
	X(53, Scr_RemoveClassMap) \
	X(54, unused_54) \
	X(55, unused_55) \
	X(56, Scr_AddClassField) \
	X(57, Scr_AddFields) \
	X(58, Scr_FindField) \
	X(59, Scr_GetOffset) \
	X(60, Scr_CopyEntityNum) \
	X(61, Scr_Init) \
	X(62, Scr_Shutdown) \
	X(63, Scr_Abort) \
	X(64, Scr_SetLoading) \
	X(65, Scr_InitSystem) \
	X(66, Scr_AllocGameVariable) \
	X(67, Scr_GetChecksum) \
	X(68, Scr_HasSourceFiles) \
	X(69, Scr_SaveSource) \
	X(70, Scr_LoadSource) \
	X(71, Scr_SkipSource) \
	X(72, Scr_SavePre) \
	X(73, Scr_SavePost) \
	X(74, Scr_SaveShutdown) \
	X(75, unused_75) \
	X(76, Scr_LoadPre) \
	X(77, Scr_LoadShutdown) \
	X(78, unused_78) \
	X(79, Scr_LoadScript) \
	X(80, Scr_FindAnimTree) \
	X(81, Scr_FindAnim) \
	X(82, Scr_GetFunctionHandle) \
	X(83, Scr_FreeThread) \
	X(84, Scr_ConvertThreadToSave) \
	X(85, Scr_ConvertThreadFromLoad) \
	X(86, Scr_SetString) \
	X(87, Scr_AllocString) \
	X(88, Scr_NotifyNum) \
	X(89, Scr_NotifyId) \
	X(90, SL_ConvertToString) \
	X(91, SL_GetString) \
	X(92, SL_GetLowercaseString) \
	X(93, SL_FindLowercaseString) \
	X(94, Scr_CreateCanonicalFilename) \
	X(95, Scr_SetTime) \
	X(96, Scr_RunCurrentThreads) \
	X(97, Scr_ResetTimeout) \
	X(98, Scr_GetAnimsIndex) \
	X(99, Scr_GetAnims) \
	X(100, MT_Alloc) \
	X(101, MT_Free)

static const char *const game_syscall_names[] = {
	[0] = "Printf", [1] = "Error", [2] = "Error_Localized", [3] = "Milliseconds", [4] = "Cvar_Register",
	[5] = "Cvar_Update", [6] = "Cvar_Set", [7] = "Cvar_VariableIntegerValue", [8] = "Cvar_VariableValue",
	[9] = "Cvar_VariableStringBuffer", [10] = "Argc", [11] = "Argv", [12] = "Hunk_AllocInternal",
	[13] = "Hunk_AllocLowInternal", [14] = "Hunk_AllocAlignInternal", [15] = "Hunk_AllocLowAlignInternal",
	[16] = "Hunk_AllocateTempMemoryInternal", [17] = "Hunk_FreeTempMemoryInternal", [18] = "FS_FOpenFile",
	[19] = "FS_Read", [20] = "FS_Write", [21] = "FS_Rename", [22] = "FS_FCloseFile",
	[23] = "SendConsoleCommand", [24] = "LocateGameData", [25] = "DropClient", [26] = "SendServerCommand",
	[27] = "SetConfigstring", [28] = "GetConfigstring", [29] = "GetConfigstringConst", [30] = "GetUserinfo",
	[31] = "SetUserinfo", [32] = "GetServerinfo", [33] = "SetBrushModel", [34] = "Trace",
	[35] = "TraceCapsule", [36] = "SightTrace", [37] = "SightTraceCapsule", [38] = "SightTraceToEntity",
	[39] = "CM_BoxTrace", [40] = "CM_CapsuleTrace", [41] = "CM_BoxSightTrace", [42] = "CM_CapsuleSightTrace",
	[43] = "LocationalTrace", [44] = "PointContents", [45] = "InPVS", [46] = "InPVSIgnorePortals",
	[47] = "InSnapshot", [48] = "AdjustAreaPortalState", [49] = "AreasConnected", [50] = "LinkEntity",
	[51] = "UnlinkEntity", [52] = "EntitiesInBox", [53] = "EntityContact", [54] = "GetUsercmd",
	[55] = "GetEntityToken", [56] = "FS_GetFileList", [57] = "RealTime", [58] = "SnapVector",
	[59] = "EntityContactCapsule", [60] = "Com_SoundAliasString", [61] = "Com_PickSoundAlias",
	[62] = "Com_SoundAliasIndex", [63] = "SurfaceTypeFromName", [64] = "SurfaceTypeToName",
	[65] = "AddTestClient", [66] = "GetArchivedPlayerState", [67] = "AddDebugString", [68] = "AddDebugLine",
	[69] = "SetArchive", [70] = "Z_MallocInternal", [71] = "Z_FreeInternal", [72] = "XAnimCreateTree",
	[73] = "XAnimCreateSmallTree", [74] = "XAnimFreeSmallTree", [75] = "XModelExists", [76] = "XModelGet",
	[77] = "DObjCreate", [78] = "DObjExists", [79] = "SafeDObjFree", [80] = "XAnimGetAnims",
	[82] = "XAnimClearTreeGoalWeights", [83] = "XAnimClearGoalWeight",
	[84] = "XAnimClearTreeGoalWeightsStrict", [85] = "XAnimSetCompleteGoalWeightKnob",
	[86] = "XAnimSetCompleteGoalWeightKnobAll", [87] = "XAnimSetAnimRate", [88] = "XAnimSetTime",
	[89] = "XAnimSetGoalWeightKnob", [90] = "XAnimClearTree", [91] = "XAnimHasTime",
	[92] = "XAnimIsPrimitive", [93] = "XAnimGetLength", [94] = "XAnimGetLengthSeconds",
	[95] = "XAnimSetCompleteGoalWeight", [96] = "XAnimSetGoalWeight", [97] = "XAnimCalcAbsDelta",
	[98] = "XAnimCalcDelta", [99] = "XAnimGetRelDelta", [100] = "XAnimGetAbsDelta", [101] = "XAnimIsLooped",
	[102] = "XAnimNotetrackExists", [103] = "XAnimGetTime", [104] = "XAnimGetWeight", [105] = "DObjDumpInfo",
	[106] = "DObjCreateSkelForBone", [107] = "DObjCreateSkelForBones", [108] = "DObjUpdateServerTime",
	[109] = "DObjInitServerTime", [110] = "DObjGetHierarchyBits", [111] = "DObjCalcAnim",
	[112] = "DObjCalcSkel", [113] = "XAnimLoadAnimTree", [114] = "XAnimSaveAnimTree",
	[115] = "XAnimCloneAnimTree", [116] = "DObjNumBones", [117] = "DObjGetBoneIndex",
	[118] = "DObjGetMatrixArray", [119] = "DObjDisplayAnim", [120] = "XAnimHasFinished",
	[121] = "XAnimGetNumChildren", [122] = "XAnimGetChildAt", [123] = "XModelNumBones",
	[124] = "XModelGetBoneNames", [125] = "DObjGetRotTransArray", [126] = "DObjSetRotTransIndex",
	[127] = "DObjSetControlRotTransIndex", [128] = "XAnimGetAnimName", [129] = "DObjGetTree",
	[130] = "XAnimGetAnimTreeSize", [131] = "XModelDebugBoxes", [132] = "GetWeaponInfoMemory",
	[133] = "FreeWeaponInfoMemory", [134] = "FreeClientScriptPers", [135] = "ResetEntityParsePoint",
};
