// libcod1 engine: animations (xanim/, version 14) and the player anim tree. See xanim.c.
#pragma once
#include <stdint.h>

typedef struct {
	int count;       // keys
	uint16_t *frame; // the key's frame; NULL: key i is frame i (or one constant key)
	float *v;        // translation: count x 3, offsets from the bind position
	int16_t *q;      // rotation: count x 2 (z w, about z only) or 4 (x y z w), w from the length
			 // (32767 = 1) as the loader makes them (XAnimRead*RotationTrack)
} xkeys_t;

typedef struct {
	char name[32]; // the bone it moves
	int simple;    // its rotation turns about z only
	xkeys_t rot, trans;
} xtrack_t;

typedef struct {
	char name[64];
	int keys;        // key positions: frames, + 1 for a looping clip (frame 0 again at the end)
	int looping;
	float move_speed; // root motion (delta track) distance over the clip's length, units/s; 0 none
	float framerate; // frames per second
	float frequency; // clip lengths per second: framerate / (key positions - 1), 0 for one key
	xtrack_t *tracks;
	int num_tracks;
	int gunhand[2]; // the frames of its notetracks anim_gunhand = "left" / "right" (the weapon's hand), -1 none
	int serial; // unique per load: an address can come back after XAnim_Free
	// root motion (the delta track) as the original keeps it (XAnimReadSmallRotationTrack /
	// TranslationTrack): yaw keys z, w shorts (w = round(sqrt(32767^2 - z^2)), each key in the
	// previous one's hemisphere); key frames only when 1 < count < key positions
	// notetracks as ReadNoteTracks 0x4832c0: exact names, frame / (key positions - 1) as a float,
	// then "end" at 1
	int num_notes;
	struct xnote_s {
		char *name;
		float frac;
	} *notes;
	int has_delta;
	struct {
		int count;
		uint16_t *frame;
		int16_t *zw; // count x 2
	} delta_rot;
	struct {
		int count;
		uint16_t *frame;
		float *v; // count x 3
	} delta_trans;
} xanim_t;

xanim_t *XAnim_Load(const char *name); // xanim/<name>; NULL when missing or bad
const xanim_t *XAnim_Find(const char *name); // loaded once and kept; NULL when missing or bad
void XAnim_Free(xanim_t *a);

// the player anim tree (animtrees/multiplayer.atr): entityState legsAnim/torsoAnim & 511 index it
#define MAX_PLAYER_ANIMS 512
void XAnim_LoadPlayerTree(void);
int XAnim_NumPlayerAnims(void);
const char *XAnim_PlayerAnim(int i); // its xanim, NULL for a group node or an index out of range
// the movetypes whose script blocks play anim i (bit n: movetype n, idle 1 .. climbdown 17;
// the game module's animations[].movetype)
int XAnim_PlayerAnimMovetypes(int i);
int XAnim_PlayerAnimStrafe(int i); // 1 left, 2 right: a strafe clip (its legs already turned: they swing to the view)
int XAnim_PlayerAnimIsDeath(int i); // a death clip: shown at its end unless the entity has eFlags 0x800
int XAnim_PlayerAnimBlendTime(int i); // ms, the script's "blendtime" for it; 0 none
int XAnim_PlayerAnimNoteType(int i); // 1: played by a script command (its notetracks reach the cgame)
// (xanim_tree.h: XAnim_PlayerAnimTree, the tree itself)
int XAnim_PlayerNode(const char *name); // a node by name ("root", "torso", "legs"...), -1 none
void XAnim_Init(void); // commands
