// libcod1 engine: animations, version 14 (XAnimLoad 0x4833a0 in CoDMP.exe 1.1):
//   u16 version, u16 frames, u16 bones, u8 flags (1 looping: one more key position, frame 0
//   again; 2 delta: a root motion track first), u16 framerate, [delta track], two bitsets of
//   ceil(bones / 8) bytes (the first unused here; the second: bone i rotates about z only),
//   the bone names, then per bone a rotation and a translation channel: u16 n, the key frames
//   when 1 < n < key positions (u8 up to 256 positions, else u16), n keys (rotation: s16 z, or
//   s16 x y z; w from the length 32767 like the parts' bones; translation: 3 floats added to
//   the bind position), then notetracks (u8 n; name, u16 frame).
// The player anim tree: animtrees/multiplayer.atr names the clips in groups; the engine numbers
// its nodes (BG_FinalizePlayerAnims 0x20001500 copies them: 0 is "root"): a node's children
// get consecutive indices in reverse file order, then each child's subtree follows in turn. A
// clip is in the tree only if mp/playeranim.script plays it or one of its groups.
#include "xanim_tree.h"
#include "common.h"
#include <SDL3/SDL_iostream.h>
#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
	const uint8_t *p, *end;
	int bad;
} reader_t;

static const uint8_t *take(reader_t *r, size_t n)
{
	if (r->bad || (size_t)(r->end - r->p) < n) {
		r->bad = 1;
		return NULL;
	}
	const uint8_t *p = r->p;
	r->p += n;
	return p;
}

static int u8(reader_t *r)
{
	const uint8_t *p = take(r, 1);
	return p ? *p : 0;
}

static int u16(reader_t *r)
{
	const uint8_t *p = take(r, 2);
	return p ? p[0] | p[1] << 8 : 0;
}

static float f32(reader_t *r)
{
	float v = 0;
	const uint8_t *p = take(r, 4);
	if (p)
		memcpy(&v, p, 4);
	return v;
}

// w of a short quaternion from the other parts' length (ReadQuat 0x489de0, ReadQuat2 0x489e60)
static int16_t quat_w(int lensq)
{
	int ww = 1073676289 - lensq; // 32767^2
	return (int16_t)(ww > 0 ? (unsigned)floor(sqrt((double)ww) + 0.5) : 0);
}

// one channel: rotation (1 about z only: z w, 2 full: x y z w; negate: the file's per-bone flip
// bit, on the first key) or translation (0). Each rotation key goes into its predecessor's
// hemisphere (an integer dot), as the loader does (0x4833a0), so the lerp between two never
// crosses zero (q and -q are one rotation; lerped halfway they cancel: one-frame pops)
static void read_keys(reader_t *r, xkeys_t *k, int positions, int rot, int negate)
{
	k->count = u16(r);
	if (k->count > positions) {
		r->bad = 1;
		k->count = 0;
		return;
	}
	if (k->count > 1 && k->count < positions) {
		k->frame = malloc(k->count * sizeof *k->frame);
		for (int i = 0; i < k->count; i++)
			k->frame[i] = (uint16_t)(positions > 256 ? u16(r) : u8(r));
	}
	if (!rot) {
		k->v = malloc((k->count ? k->count : 1) * 3 * sizeof *k->v);
		for (int i = 0; i < k->count * 3; i++)
			k->v[i] = f32(r);
		return;
	}
	int n = rot == 1 ? 2 : 4;
	k->q = malloc((k->count ? k->count : 1) * n * sizeof *k->q);
	for (int i = 0; i < k->count; i++) {
		int16_t *q = k->q + i * n;
		if (rot == 1) {
			int z = (int16_t)u16(r);
			q[0] = (int16_t)z, q[1] = quat_w(z * z);
		} else {
			int x = (int16_t)u16(r), y = (int16_t)u16(r), z = (int16_t)u16(r);
			q[0] = (int16_t)x, q[1] = (int16_t)y, q[2] = (int16_t)z, q[3] = quat_w(x * x + y * y + z * z);
		}
		if (i == 0 && negate)
			for (int c = 0; c < n; c++)
				q[c] = (int16_t)-q[c];
		int dot = 0;
		for (int c = 0; c < n && i > 0; c++)
			dot += q[c] * q[c - n];
		if (dot < 0)
			for (int c = 0; c < n; c++)
				q[c] = (int16_t)-q[c];
	}
}

static void free_keys(xkeys_t *k)
{
	free(k->frame);
	free(k->v);
	free(k->q);
}

void XAnim_Free(xanim_t *a)
{
	if (!a)
		return;
	for (int i = 0; i < a->num_tracks; i++)
		free_keys(&a->tracks[i].rot), free_keys(&a->tracks[i].trans);
	free(a->tracks);
	for (int i = 0; i < a->num_notes; i++)
		free(a->notes[i].name);
	free(a->notes);
	free(a->delta_rot.frame);
	free(a->delta_rot.zw);
	free(a->delta_trans.frame);
	free(a->delta_trans.v);
	free(a);
}

xanim_t *XAnim_Load(const char *name)
{
	char path[128];
	void *buf;
	snprintf(path, sizeof path, "xanim/%s", name);
	int len = FS_ReadFile(path, &buf);
	if (len < 0) {
		Com_DPrintf("XAnim: no %s\n", path);
		return NULL;
	}
	reader_t r = {.p = buf, .end = (uint8_t *)buf + len};
	static int serials;
	xanim_t *a = calloc(1, sizeof *a);
	a->serial = ++serials;
	SDL_strlcpy(a->name, name, sizeof a->name);
	int version = u16(&r), frames = u16(&r), bones = u16(&r), flags = u8(&r);
	a->framerate = (float)(int16_t)u16(&r);
	a->looping = flags & 1;
	a->keys = frames + a->looping;
	a->frequency = a->keys == 1 ? 0.0f : (float)((double)a->framerate / (a->keys - 1));
	if (version != 14 || flags > 3)
		r.bad = 1;
	if (flags & 2 && !r.bad) { // root motion
		a->has_delta = 1;
		a->delta_rot.count = u16(&r);
		if (a->delta_rot.count > a->keys)
			r.bad = 1;
		else {
			int n = a->delta_rot.count;
			if (n > 1 && n < a->keys) {
				a->delta_rot.frame = malloc((size_t)n * sizeof *a->delta_rot.frame);
				for (int i = 0; i < n; i++)
					a->delta_rot.frame[i] = (uint16_t)(a->keys > 256 ? u16(&r) : u8(&r));
			}
			a->delta_rot.zw = malloc((size_t)(n ? n : 1) * 2 * sizeof *a->delta_rot.zw);
			for (int i = 0; i < n; i++) {
				int16_t *k = a->delta_rot.zw + 2 * i;
				int z = (int16_t)u16(&r), ww = 1073676289 - z * z; // ReadQuat2 0x489e60
				k[0] = (int16_t)z;
				k[1] = (int16_t)(ww > 0 ? (unsigned)floor(sqrt((double)ww) + 0.5) : 0);
				if (i > 0 && k[0] * k[-2] + k[1] * k[-1] < 0)
					k[0] = (int16_t)-k[0], k[1] = (int16_t)-k[1];
			}
		}
		xkeys_t d = {0};
		read_keys(&r, &d, a->keys, 0, 0);
		a->delta_trans.count = d.count;
		a->delta_trans.frame = d.frame;
		a->delta_trans.v = d.v;
		d.frame = NULL, d.v = NULL;
		if (a->delta_trans.count > 1 && a->keys > 1 && a->framerate > 0) {
			float dist = 0, *first = a->delta_trans.v, *last = a->delta_trans.v + (a->delta_trans.count - 1) * 3;
			for (int k = 0; k < 3; k++)
				dist += (last[k] - first[k]) * (last[k] - first[k]);
			// BG_FinalizePlayerAnims: round(distance) * 1000 / length in ms, integers; none for
			// clips that don't loop (deaths: they play at 1 wherever the body lies)
			int ms = (int)((a->keys - 1) / a->framerate * 1000);
			a->move_speed = a->looping && ms > 0 ? (float)((int)sqrtf(dist) * 1000 / ms) : 0;
		}
	}
	int set = (bones + 7) / 8;
	const uint8_t *flip = take(&r, set), *simple = take(&r, set); // per bone: negated, z-only rotation
	a->tracks = calloc(bones ? bones : 1, sizeof *a->tracks);
	a->num_tracks = r.bad ? 0 : bones;
	for (int i = 0; i < a->num_tracks; i++) {
		size_t n = 0;
		int c;
		while ((c = u8(&r)) != 0 && !r.bad)
			if (n + 1 < sizeof a->tracks[i].name)
				a->tracks[i].name[n++] = (char)c;
	}
	for (int i = 0; i < a->num_tracks && !r.bad; i++) {
		a->tracks[i].simple = simple && simple[i >> 3] >> (i & 7) & 1;
		read_keys(&r, &a->tracks[i].rot, a->keys, a->tracks[i].simple ? 1 : 2, flip && flip[i >> 3] >> (i & 7) & 1);
		read_keys(&r, &a->tracks[i].trans, a->keys, 0, 0);
	}
	a->gunhand[0] = a->gunhand[1] = -1;
	int num_notes = u8(&r);
	a->notes = calloc((size_t)num_notes + 1, sizeof *a->notes);
	for (int n = num_notes; n > 0 && !r.bad; n--) {
		char note[256];
		size_t len = 0;
		for (int c; (c = u8(&r)) != 0 && !r.bad;)
			if (len + 1 < sizeof note)
				note[len++] = (char)c;
		note[len] = 0;
		int frame = u16(&r);
		int fm1 = a->keys - 1;
		a->notes[a->num_notes].name = CopyString(note);
		a->notes[a->num_notes++].frac = fm1 ? (float)((double)frame / (double)fm1) : 0.0f;
		if (!Q_stricmp(note, "anim_gunhand = \"left\""))
			a->gunhand[0] = frame;
		else if (!Q_stricmp(note, "anim_gunhand = \"right\""))
			a->gunhand[1] = frame;
	}
	a->notes[a->num_notes].name = CopyString("end");
	a->notes[a->num_notes++].frac = 1.0f;
	if (r.p != r.end)
		r.bad = 1;
	FS_FreeFile(buf);
	if (r.bad) {
		Com_Printf("XAnim_Load: %s: bad file\n", name);
		XAnim_Free(a);
		return NULL;
	}
	return a;
}

const xanim_t *XAnim_Find(const char *name)
{
	static nametab_t cache; // ponytail: never freed; a per-map flush if it grows
	static namecache_t recent;
	static const xanim_t missing; // a failed load is cached too
	const xanim_t *a = NameCache_Find(&recent, name, 0);
	if (!a && (a = NameTab_Find(&cache, name)))
		NameCache_Add(&recent, name, 0, (void *)a);
	if (a)
		return a == &missing ? NULL : a;
	a = XAnim_Load(name);
	NameTab_Add(&cache, name, a ? (void *)a : (void *)&missing);
	return a;
}

// ---- the player anim tree

typedef struct {
	char name[64];
	int parent, group, kept, played, props; // props: 1 loopsync, 2 nonloopsync, 8 complete
	int children[256], num_children; // file order
} node_t;

static char player_anims[MAX_PLAYER_ANIMS][64]; // "" for a group the script doesn't play
static char player_names[MAX_PLAYER_ANIMS][64]; // every node's
static uint8_t player_groups[MAX_PLAYER_ANIMS];
static uint16_t player_parent[MAX_PLAYER_ANIMS], player_first[MAX_PLAYER_ANIMS], player_count[MAX_PLAYER_ANIMS],
    player_props[MAX_PLAYER_ANIMS];
static int num_player_anims, player_tree_loaded;
static int player_movetypes[MAX_PLAYER_ANIMS], player_blendtimes[MAX_PLAYER_ANIMS];
static uint8_t player_deaths[MAX_PLAYER_ANIMS]; // played by the script's DEATH event (anim flag 0x40)
static uint8_t player_notetypes[MAX_PLAYER_ANIMS]; // 1: a script command plays it (animations[].noteType, BG_FinalizePlayerAnims)
static uint8_t player_strafe[MAX_PLAYER_ANIMS]; // 1 left, 2 right: a locomotion block under "strafing left/right" (flags 0x10/0x20)

static int next_word(const char **p, char *out, size_t size);

// movetype n is bit n (the script parser's name table, "** UNUSED **" 0)
static const char *const movetypes[] = {"", "idle", "idlecr", "idleprone", "walk", "walkbk", "walkcr", "walkcrbk",
					"walkprone", "walkpronebk", "run", "runbk", "runcr", "runcrbk", "turnright",
					"turnleft", "climbup", "climbdown"};

// per clip: the movetype blocks of the script's ANIMATIONS section that play it; whether its DEATH
// event plays it
static void script_movetypes(const char *script)
{
	char w[64], prev[64] = "", prev2[64] = "", block[16][64];
	int strafe[16] = {0};
	int depth = 0, anims = 0;
	const char *p = script;
	while (next_word(&p, w, sizeof w)) {
		if (!strcmp(w, "{")) {
			if (depth < 16) {
				memcpy(block[depth], prev, sizeof prev);
				strafe[depth] = strcmp(prev2, "strafing") ? 0 : !strcmp(prev, "left") ? 1 : !strcmp(prev, "right") ? 2 : 0;
			}
			depth++;
		} else if (!strcmp(w, "}")) {
			depth -= depth > 0;
		} else if (!depth) {
			anims = !strcmp(w, "animations") ? 1 : !strcmp(w, "events") ? 0 : anims;
		} else if (!strcmp(prev, "both") || !strcmp(prev, "legs") || !strcmp(prev, "torso")) {
			int bits = 0, blend = 0;
			for (int d = 0; d < depth && d < 16 && anims && strcmp(prev, "torso"); d++)
				for (int m = 1; m < (int)(sizeof movetypes / sizeof *movetypes); m++)
					if (!strcmp(block[d], movetypes[m]))
						bits |= 1 << m;
			// "<part> <anim> [duration n] [blendtime n] ..." up to the next part or block
			const char *q = p;
			char o[64], last[64] = "";
			while (next_word(&q, o, sizeof o) && strcmp(o, "both") && strcmp(o, "legs") && strcmp(o, "torso") &&
			       strcmp(o, "turret") && strcmp(o, "{") && strcmp(o, "}")) {
				if (!strcmp(last, "blendtime"))
					blend = atoi(o);
				memcpy(last, o, sizeof o);
			}
			for (int i = 1; i < num_player_anims; i++)
				if (!player_groups[i] && !strcmp(player_anims[i], w)) {
					player_movetypes[i] |= bits;
					if (bits && depth > 0 && depth <= 16) // BG_ParseCommands: the item's strafing condition
						player_strafe[i] |= strafe[depth - 1];
					player_deaths[i] |= !anims && depth > 0 && !strcmp(block[0], "death");
					player_notetypes[i] = 1;
					if (blend > 0 && !player_blendtimes[i])
						player_blendtimes[i] = blend;
				}
		}
		memcpy(prev2, prev, sizeof prev), memcpy(prev, w, sizeof w);
	}
}

// whitespace-separated words of `text` without // and /* */ comments and ": flags" up to the line end;
// braces are words of their own
static int next_word(const char **p, char *out, size_t size)
{
	const char *s = *p;
	for (;;) {
		while (*s && isspace((unsigned char)*s))
			s++;
		if (s[0] == '/' && s[1] == '/') {
			while (*s && *s != '\n')
				s++;
		} else if (s[0] == '/' && s[1] == '*') {
			const char *e = strstr(s + 2, "*/");
			s = e ? e + 2 : s + strlen(s);
		} else if (*s == ':') {
			while (*s && *s != '\n')
				s++;
		} else
			break;
	}
	size_t n = 0;
	if (*s == '{' || *s == '}')
		out[n++] = *s++;
	else
		while (*s && !isspace((unsigned char)*s) && *s != '{' && *s != '}' && *s != ':' &&
		       !(s[0] == '/' && s[1] == '/')) {
			if (n + 1 < size)
				out[n++] = (char)tolower((unsigned char)*s);
			s++;
		}
	out[n] = 0;
	*p = s;
	return n > 0;
}

// the clips (and groups) mp/playeranim.script plays: the word after both/legs/torso/turret
static int played(const char *script, const char *name)
{
	const char *p = script;
	char w[64], prev[64] = "";
	while (next_word(&p, w, sizeof w)) {
		if ((!strcmp(prev, "both") || !strcmp(prev, "legs") || !strcmp(prev, "torso") || !strcmp(prev, "turret")) &&
		    !strcmp(w, name))
			return 1;
		memcpy(prev, w, sizeof w);
	}
	return 0;
}

// node n (numbered at): its kept children get consecutive numbers, then their subtrees
static void number(const node_t *nodes, int n, int at)
{
	int kept[256], idx[256], k = 0;
	for (int i = nodes[n].num_children - 1; i >= 0; i--)
		if (nodes[nodes[n].children[i]].kept && k < 256)
			kept[k++] = nodes[n].children[i];
	player_first[at] = (uint16_t)num_player_anims;
	player_count[at] = 0;
	for (int i = 0; i < k && num_player_anims < MAX_PLAYER_ANIMS; i++) {
		const node_t *c = &nodes[kept[i]];
		int j = idx[i] = num_player_anims++;
		player_groups[j] = (uint8_t)c->group;
		player_parent[j] = (uint16_t)at;
		player_props[j] = (uint16_t)c->props;
		player_count[at]++;
		SDL_strlcpy(player_anims[j], c->group && !c->played ? "" : c->name, 64);
		SDL_strlcpy(player_names[j], c->name, 64);
	}
	for (int i = 0; i < (int)player_count[at]; i++)
		number(nodes, kept[i], idx[i]);
}

// the anim tree's flags after a node's name: ": loopsync | nonloopsync | complete ..." on its line
static int node_props(const char *p)
{
	const char *e = strchr(p, '\n'), *c = strchr(p, ':');
	if (!c || (e && c > e))
		return 0;
	int props = 0;
	char w[32];
	for (c++; c < (e ? e : c + strlen(c));) {
		while (*c == ' ' || *c == '\t')
			c++;
		size_t n = strcspn(c, " \t\r\n");
		if (!n)
			break;
		snprintf(w, sizeof w, "%.*s", (int)n, c);
		props |= !Q_stricmp(w, "loopsync") ? 1 : !Q_stricmp(w, "nonloopsync") ? 2 : !Q_stricmp(w, "complete") ? 8 : 0;
		c += n;
	}
	return props;
}

void XAnim_LoadPlayerTree(void)
{
	if (player_tree_loaded)
		return;
	player_tree_loaded = 1;
	void *atr, *script;
	if (FS_ReadFile("animtrees/multiplayer.atr", &atr) < 0)
		return;
	if (FS_ReadFile("mp/playeranim.script", &script) < 0) {
		FS_FreeFile(atr);
		return;
	}
	enum { MAX_NODES = 1024 };
	node_t *nodes = calloc(MAX_NODES, sizeof *nodes);
	int num = 1, cur = 0;
	nodes[0] = (node_t){.name = "root", .group = 1, .kept = 1, .parent = -1};
	char w[64];
	const char *p = atr;
	while (next_word(&p, w, sizeof w) && num < MAX_NODES) {
		if (!strcmp(w, "{")) {
			if (num > 1 && nodes[num - 1].parent == cur) // the last node opens a group
				nodes[num - 1].group = 1, cur = num - 1;
		} else if (!strcmp(w, "}")) {
			cur = cur > 0 ? nodes[cur].parent : 0;
		} else if (nodes[cur].num_children < 256) {
			nodes[num] = (node_t){.parent = cur, .props = node_props(p)};
			SDL_strlcpy(nodes[num].name, w, sizeof nodes[num].name);
			nodes[cur].children[nodes[cur].num_children++] = num++;
		}
	}
	for (int i = 1; i < num; i++)
		nodes[i].played = played(script, nodes[i].name);
	for (int i = 1; i < num; i++) { // groups always; clips played themselves or through a group
		int k = nodes[i].group;
		for (int a = i; a > 0 && !k; a = nodes[a].parent)
			k = nodes[a].played;
		nodes[i].kept = k;
	}
	num_player_anims = 0;
	player_groups[0] = 1;
	SDL_strlcpy(player_names[0], "root", 64);
	SDL_strlcpy(player_anims[num_player_anims++], "", 64); // root
	number(nodes, 0, 0);
	script_movetypes(script);
	free(nodes);
	FS_FreeFile(atr);
	FS_FreeFile(script);
}

// the tree the client's player trees play (the cgame's "multiplayer" anims: entityState
// legsAnim / torsoAnim & 511 are its nodes), sync groups set up
const scr_animtree_t *XAnim_PlayerAnimTree(void)
{
	static scr_animtree_t *t;
	XAnim_LoadPlayerTree();
	if (t || !num_player_anims)
		return t;
	t = calloc(1, sizeof *t + (size_t)num_player_anims * sizeof *t->entries);
	t->name = "multiplayer";
	t->num_nodes = num_player_anims;
	for (int i = 0; i < num_player_anims; i++) {
		t->entries[i].parent = player_parent[i];
		t->entries[i].flags = player_props[i];
		if (player_groups[i]) {
			t->entries[i].child_count = player_count[i];
			t->entries[i].first_child = player_first[i];
		} else
			t->entries[i].anim = XAnim_Find(player_names[i]);
	}
	XAnim_SetupSyncNodes(t);
	return t;
}

int XAnim_PlayerNode(const char *name)
{
	XAnim_LoadPlayerTree();
	for (int i = 0; i < num_player_anims; i++)
		if (!Q_stricmp(player_names[i], name))
			return i;
	return -1;
}

int XAnim_NumPlayerAnims(void)
{
	XAnim_LoadPlayerTree();
	return num_player_anims;
}

const char *XAnim_PlayerAnim(int i)
{
	XAnim_LoadPlayerTree();
	return i > 0 && i < num_player_anims && !player_groups[i] ? player_anims[i] : NULL;
}

int XAnim_PlayerAnimIsDeath(int i)
{
	return i > 0 && i < num_player_anims && player_deaths[i];
}

int XAnim_PlayerAnimNoteType(int i) { return i > 0 && i < num_player_anims ? player_notetypes[i] : 0; }

int XAnim_PlayerAnimStrafe(int i) { return i > 0 && i < num_player_anims ? player_strafe[i] : 0; }

int XAnim_PlayerAnimMovetypes(int i)
{
	XAnim_LoadPlayerTree();
	return i > 0 && i < num_player_anims ? player_movetypes[i] : 0;
}

int XAnim_PlayerAnimBlendTime(int i)
{
	XAnim_LoadPlayerTree();
	return i > 0 && i < num_player_anims ? player_blendtimes[i] : 0;
}

// `dumpanims <file>`: "index name moveSpeed death" per player anim, groups "unused" unless the script plays
// them (as the game module's array names them); every clip is loaded to check it parses
static void XAnim_DumpAnims_f(void)
{
	if (Cmd_Argc() != 2) {
		Com_Printf("usage: dumpanims <file>\n");
		return;
	}
	SDL_IOStream *f = SDL_IOFromFile(Cmd_Argv(1), "w");
	if (!f) {
		Com_Printf("dumpanims: can't write %s\n", Cmd_Argv(1));
		return;
	}
	int bad = 0, n = XAnim_NumPlayerAnims();
	for (int i = 0; i < n; i++) {
		const char *name = XAnim_PlayerAnim(i);
		xanim_t *a = name ? XAnim_Load(name) : NULL;
		SDL_IOprintf(f, "%d %s %d %d\n", i, i == 0 ? "root" : player_anims[i][0] ? player_anims[i] : "unused", a ? (int)a->move_speed : 0,
			player_deaths[i]);
		bad += name && !a;
		XAnim_Free(a);
	}
	SDL_CloseIO(f);
	Com_Printf("dumpanims: %d anims, %d failed to load\n", n, bad);
}

void XAnim_Init(void)
{
	Cmd_AddCommand("dumpanims", XAnim_DumpAnims_f);
}
