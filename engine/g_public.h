// libcod1 engine: the game module's interface to the server (Q3's g_public.h).
#pragma once

// the game module as the server calls it: vmMain's commands as functions. Our own module
// (engine/g_*.c) fills it directly; the rig's DLL goes through an adapter calling its vmMain.
typedef struct {
	void (*init)(int level_time, int random_seed, int restart, int savepersist);
	void (*shutdown)(int restart);
	const char *(*client_connect)(int client, unsigned script_pers); // a denial or NULL
	void (*client_begin)(int client);
	void (*client_userinfo_changed)(int client);
	void (*client_disconnect)(int client);
	void (*client_command)(int client);
	void (*client_think)(int client);
	int (*get_follow_playerstate)(int client, void *ps); // the game's 0x20d0-byte playerState_t
	void (*update_cvars)(void);
	void (*run_frame)(int level_time);
	int (*console_command)(void);
	void (*dobj_calc_pose)(int entnum);
	int (*weapon_exists)(int index);
	void (*set_savepersist)(int value);
	int (*get_savepersist)(void);
	const void *(*client_state)(int client); // its clientState_t (what snapshots carry)
	int (*get_archive_time)(int client);
	void (*set_archive_time)(int client, int time);
	int (*client_score)(int client);
} game_export_t;
extern const game_export_t g_exports; // ours (engine/g_main.c)
