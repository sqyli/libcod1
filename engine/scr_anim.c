// libcod1 engine: script animation trees (retail scr_animtree.cpp 0x467180-0x468800). A tree
// (animtrees/<name>.atr) keeps only the clips something uses: a script's %anim, the game's
// Scr_FindAnim, or a kept group marked "complete"; a used group left empty gets "void". Nodes are
// numbered as the original: root 0, each group's children in a row in reverse file order (the
// variable system's sibling order), then their subtrees depth first. An animation value is
// tree << 16 | node; every reference is filled in when the trees are built (Scr_PrecacheAnimTrees).
#include "scr_local.h"
#include "xanim_tree.h"
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#define MAX_TREES 128
#define PROP_LOOPSYNC 1
#define PROP_NONLOOPSYNC 2
#define PROP_COMPLETE 8

typedef struct {
	uint16_t name; // lowercase
	int code_at;   // >= 0: offset in scr_code; else `ptr` (the game's)
	uint32_t *ptr;
	int resolved;
} use_t;

typedef struct {
	uint16_t name; // canonical tree name
	use_t *uses;
	int num_uses, uses_cap;
	scr_animtree_t *tree;
	int built;
} tree_slot_t;

static tree_slot_t trees[MAX_TREES];
static int num_trees;

void Scr_FreeAnimTrees(void)
{
	for (int i = 0; i < num_trees; i++) {
		SL_RemoveRefToString(trees[i].name);
		for (int k = 0; k < trees[i].num_uses; k++)
			SL_RemoveRefToString(trees[i].uses[k].name);
		free(trees[i].uses);
		free(trees[i].tree);
	}
	memset(trees, 0, sizeof trees);
	num_trees = 0;
}

int Scr_UsingTree(const char *name) // the tree's number, 1 up
{
	char canon[MAX_QPATH];
	Scr_CanonicalFilename(canon, name, sizeof canon);
	uint16_t h = SL_FindString(canon);
	for (int i = 0; i < num_trees; i++)
		if (h && trees[i].name == h)
			return i + 1;
	if (num_trees == MAX_TREES - 1) {
		Com_Printf("^3too many #using_animtree names (max %d)\n", MAX_TREES - 1);
		return 0;
	}
	trees[num_trees].name = SL_GetString(canon, 0);
	return ++num_trees;
}

static void add_use(int tree, const char *anim, int code_at, uint32_t *ptr)
{
	tree_slot_t *t = &trees[tree - 1];
	if (t->num_uses == t->uses_cap) {
		t->uses_cap = t->uses_cap ? t->uses_cap * 2 : 16;
		t->uses = realloc(t->uses, (size_t)t->uses_cap * sizeof *t->uses);
	}
	t->uses[t->num_uses++] = (use_t){SL_GetLowercaseString(anim, 0), code_at, ptr, 0};
}

void Scr_UseAnimInCode(int tree, uint16_t anim, int code_at) { add_use(tree, SL_ConvertToString(anim), code_at, NULL); }

// Scr_FindAnim (0x468790): the game's reference, filled when the tree is built
void Scr_FindAnim(const char *tree, const char *anim, void *ref)
{
	int t = Scr_UsingTree(tree);
	if (t)
		add_use(t, anim, -1, ref);
}

static int is_used(tree_slot_t *t, uint16_t name)
{
	for (int i = 0; i < t->num_uses; i++)
		if (t->uses[i].name == name)
			return 1;
	return 0;
}

// ---- parse (AnimTreeParseInternal 0x4673d0)

typedef struct pnode_s {
	uint16_t name;
	int props;
	struct pnode_s *first, *last, *next; // children in file order
	int is_group;
} pnode_t;

static const char *atr_text, *atr_p;
static char atr_tok[256];
static const char *atr_file;

static void atr_error(const char *msg)
{
	int line = 1;
	for (const char *s = atr_text; s < atr_p; s++)
		line += *s == '\n';
	Com_Error("%s: %s (line %d)", atr_file, msg, line);
}

// the next token; on_line: only on the current line ("" at its end)
static const char *atr_token(int on_line)
{
	for (;;) {
		while (*atr_p == ' ' || *atr_p == '\t' || *atr_p == '\r' || (!on_line && *atr_p == '\n'))
			atr_p++;
		if (atr_p[0] == '/' && atr_p[1] == '/') {
			while (*atr_p && *atr_p != '\n')
				atr_p++;
			continue;
		}
		break;
	}
	int n = 0;
	if (!*atr_p || *atr_p == '\n') {
		atr_tok[0] = 0;
		return atr_tok;
	}
	if (*atr_p == '{' || *atr_p == '}' || *atr_p == ':')
		atr_tok[n++] = *atr_p++;
	else
		while ((unsigned char)*atr_p > ' ' && *atr_p != '{' && *atr_p != '}' && *atr_p != ':' && n < 255)
			atr_tok[n++] = *atr_p++;
	atr_tok[n] = 0;
	return atr_tok;
}

static int is_name(const char *t)
{
	for (; *t; t++)
		if (!isalnum((unsigned char)*t) && *t != '_')
			return 0;
	return 1;
}

static pnode_t *new_pnode(pnode_t *parent, uint16_t name)
{
	pnode_t *n = calloc(1, sizeof *n);
	n->name = name;
	if (parent->last)
		parent->last->next = n;
	else
		parent->first = n;
	parent->last = n;
	return n;
}

static void remove_pnode(pnode_t *parent, pnode_t *n)
{
	pnode_t **p = &parent->first, *prev = NULL;
	for (; *p && *p != n; prev = *p, p = &(*p)->next)
		;
	if (!*p)
		return;
	*p = n->next;
	if (parent->last == n)
		parent->last = prev;
	n->next = NULL;
	SL_RemoveRefToString(n->name);
	// children of a removed group: freed with it
	for (pnode_t *c = n->first, *nx; c; c = nx) {
		nx = c->next;
		c->next = NULL;
		remove_pnode(n, c);
	}
	free(n);
}

// returns 1 at the end of the file (no closing brace)
static int parse_group(pnode_t *parent, tree_slot_t *t, int add_void, int loop_void, int force)
{
	pnode_t *node = NULL;
	int props = 0, missing = 0, eof = 1;
	for (;;) {
		const char *tok = atr_token(0);
		if (!*tok)
			break;
		if (is_name(tok)) {
			if (missing && node)
				remove_pnode(parent, node);
			uint16_t name = SL_GetLowercaseString(tok, 0);
			for (pnode_t *c = parent->first; c; c = c->next)
				if (c->name == name)
					atr_error("duplicate animation");
			node = new_pnode(parent, name);
			missing = !force && !is_used(t, name);
			props = 0;
			tok = atr_token(1);
			if (!*tok)
				continue;
			if (is_name(tok))
				atr_error("FIXME: aliases not yet implemented");
			if (strcmp(tok, ":"))
				atr_error("bad token");
			while (*(tok = atr_token(1))) {
				if (!Q_stricmp(tok, "loopsync"))
					props |= PROP_LOOPSYNC;
				else if (!Q_stricmp(tok, "nonloopsync"))
					props |= PROP_NONLOOPSYNC;
				else if (!Q_stricmp(tok, "complete"))
					props |= PROP_COMPLETE;
				else
					atr_error("unknown anim property");
			}
			tok = atr_token(0);
			if (strcmp(tok, "{"))
				atr_error("properties cannot be applied to primitive animations");
		}
		if (!strcmp(tok, "{")) {
			if (*atr_token(1))
				atr_error("token not allowed after '{'");
			if (!node)
				atr_error("no animation specified for this block");
			node->is_group = 1;
			if (parse_group(node, t, !missing, props & PROP_LOOPSYNC, force || ((props & PROP_COMPLETE) && !missing)))
				atr_error("unexpected end of file");
			if (!node->first)
				remove_pnode(parent, node);
			else
				node->props = props;
			node = NULL;
			missing = 0;
			continue;
		}
		if (!strcmp(tok, "}")) {
			if (*atr_token(1))
				atr_error("token not allowed after '}'");
			eof = 0;
			break;
		}
		atr_error("bad token");
	}
	if (missing && node)
		remove_pnode(parent, node);
	if (add_void && !parent->first)
		new_pnode(parent, SL_GetString(loop_void ? "void_loop" : "void", 0));
	return eof;
}

static int tree_size(const pnode_t *n) // Scr_GetAnimTreeSize: the nodes, groups counted once
{
	int k = 0;
	for (const pnode_t *c = n->first; c; c = c->next)
		k += c->is_group ? tree_size(c) : 1;
	return k ? k + 1 : 0;
}

static void connect(tree_slot_t *t, int tree_index, uint16_t name, int node)
{
	int found = 0;
	for (int i = 0; i < t->num_uses; i++) {
		use_t *u = &t->uses[i];
		if (u->name != name)
			continue;
		if (u->resolved == 2)
			Com_Error("duplicate animation '%s' in 'animtrees/%s.atr'", SL_ConvertToString(name), SL_ConvertToString(t->name));
		uint32_t v = (uint32_t)tree_index << 16 | (uint16_t)node;
		if (u->code_at >= 0)
			memcpy(scr_code + u->code_at, &v, 4);
		else
			*u->ptr = v;
		u->resolved = 1;
		found = 1;
	}
	if (found) // a second node of this name would be a duplicate
		for (int i = 0; i < t->num_uses; i++)
			if (t->uses[i].name == name)
				t->uses[i].resolved = 2;
}

// children of n in sibling order (reverse file order): indices first .. first + count - 1
static int create(tree_slot_t *t, int tree_index, pnode_t *n, int first, int index)
{
	scr_animtree_t *tree = t->tree;
	pnode_t *kids[1024];
	int count = 0;
	for (pnode_t *c = n->first; c && count < 1024; c = c->next)
		kids[count++] = c;
	tree->entries[index].child_count = (uint16_t)count;
	tree->entries[index].flags = (uint16_t)n->props;
	tree->entries[index].first_child = (uint16_t)first;
	int next_free = first + count;
	for (int k = 0; k < count; k++) {
		pnode_t *c = kids[count - 1 - k];
		int ci = first + k;
		tree->entries[ci].parent = (uint16_t)index;
		connect(t, tree_index, c->name, ci);
		if (c->is_group)
			next_free = create(t, tree_index, c, next_free, ci);
		else {
			tree->entries[ci].child_count = 0;
			tree->entries[ci].anim = XAnim_Find(SL_ConvertToString(c->name)); // XAnimSetLeafNode
			tree->entries[ci].name = c->name;
			SL_AddRefToString(c->name);
		}
	}
	return next_free;
}

// Scr_LoadAnimTreeAtIndex 0x468450
static void build_tree(int index)
{
	tree_slot_t *t = &trees[index - 1];
	if (t->built)
		return;
	t->built = 1;
	if (!t->num_uses)
		return;
	char path[MAX_QPATH];
	snprintf(path, sizeof path, "animtrees/%s.atr", SL_ConvertToString(t->name));
	void *text;
	if (FS_ReadFile(path, &text) < 0)
		return;
	pnode_t root = {.is_group = 1};
	atr_text = atr_p = text, atr_file = path;
	if (!parse_group(&root, t, 1, 0, 0))
		atr_error("bad token");
	FS_FreeFile(text);
	if (!root.first)
		return;
	int size = tree_size(&root);
	t->tree = calloc(1, sizeof *t->tree + (size_t)size * sizeof *t->tree->entries);
	t->tree->name = SL_ConvertToString(t->name);
	t->tree->num_nodes = size;
	connect(t, index, SL_FindString("root"), 0);
	create(t, index, &root, 1, 0);
	XAnim_SetupSyncNodes(t->tree);
	for (pnode_t *c = root.first, *nx; c; c = nx) {
		nx = c->next;
		remove_pnode(&root, c);
	}
	for (int i = 0; i < t->num_uses; i++)
		if (!t->uses[i].resolved)
			Com_Error("animation '%s' not defined in anim tree '%s'", SL_ConvertToString(t->uses[i].name),
				  SL_ConvertToString(t->name));
}

void Scr_PrecacheAnimTrees(void)
{
	for (int i = 1; i <= num_trees; i++)
		build_tree(i);
}

scr_animtree_t *Scr_GetAnims(int index) { return index >= 1 && index <= num_trees ? trees[index - 1].tree : NULL; }

int Scr_GetAnimsIndex(const scr_animtree_t *tree)
{
	for (int i = num_trees; i >= 1; i--)
		if (trees[i - 1].tree == tree)
			return i;
	return 0;
}

scr_animtree_t *Scr_FindAnimTree(const char *name)
{
	char canon[MAX_QPATH];
	Scr_CanonicalFilename(canon, name, sizeof canon);
	uint16_t h = SL_FindString(canon);
	for (int i = 0; i < num_trees; i++)
		if (h && trees[i].name == h)
			return trees[i].tree;
	return NULL;
}

int Scr_NumAnimTrees(void) { return num_trees; }
