// libcod1 engine: Huffman coding (Quake 3's adaptive Huffman, as CoD 1.1 uses it)
//  - message blocks: a static tree built once from huff_freq, then frozen. CoD 1.1 compresses a
//    whole message as one block (no length prefix): Huff_EncodeBlock / Huff_DecodeBlock.
//  - the connect packet: the adaptive coder from an empty tree, with a 2-byte big-endian length
//    prefix: Huff_CompressAdaptive / Huff_DecompressAdaptive.
// Bits are packed LSB first. The tree-building order (increment/swap/swaplist) must match the
// original exactly, or the codes differ: checked by re-encoding captured traffic byte for byte.
#include "common.h"
#include "net.h"
#include <string.h>

#define NYT 256 // not yet transmitted
#define INTERNAL 257
#define POOL 768

typedef struct node_s {
	struct node_s *left, *right, *parent, *next, *prev;
	struct node_s **head;
	int weight, symbol;
} node_t;

typedef struct {
	int bloc_node, bloc_ptrs;
	node_t *tree, *lhead, *loc[257];
	node_t **freelist;
	node_t nodes[POOL];
	node_t *ptrs[POOL];
} huff_t;

#include "huffdata.h"

// ---- tree maintenance (adaptive)

static node_t **get_ppnode(huff_t *h)
{
	if (!h->freelist)
		return &h->ptrs[h->bloc_ptrs++];
	node_t **p = h->freelist;
	h->freelist = (node_t **)*p;
	return p;
}

static void free_ppnode(huff_t *h, node_t **p)
{
	*p = (node_t *)h->freelist;
	h->freelist = p;
}

static void swap_nodes(huff_t *h, node_t *a, node_t *b)
{
	node_t *pa = a->parent, *pb = b->parent;
	if (pa) {
		if (pa->left == a)
			pa->left = b;
		else
			pa->right = b;
	} else
		h->tree = b;
	if (pb) {
		if (pb->left == b)
			pb->left = a;
		else
			pb->right = a;
	} else
		h->tree = a;
	a->parent = pb;
	b->parent = pa;
}

static void swap_list(node_t *a, node_t *b)
{
	node_t *t = a->next;
	a->next = b->next;
	b->next = t;
	t = a->prev;
	a->prev = b->prev;
	b->prev = t;
	if (a->next == a)
		a->next = b;
	if (b->next == b)
		b->next = a;
	if (a->next)
		a->next->prev = a;
	if (b->next)
		b->next->prev = b;
	if (a->prev)
		a->prev->next = a;
	if (b->prev)
		b->prev->next = b;
}

static void increment(huff_t *h, node_t *n)
{
	if (!n)
		return;
	if (n->next && n->next->weight == n->weight) {
		node_t *l = *n->head;
		if (l != n->parent)
			swap_nodes(h, l, n);
		swap_list(l, n);
	}
	if (n->prev && n->prev->weight == n->weight)
		*n->head = n->prev;
	else {
		*n->head = NULL;
		free_ppnode(h, n->head);
	}
	n->weight++;
	if (n->next && n->next->weight == n->weight)
		n->head = n->next->head;
	else {
		n->head = get_ppnode(h);
		*n->head = n;
	}
	if (n->parent) {
		increment(h, n->parent);
		if (n->prev == n->parent) {
			swap_list(n, n->parent);
			if (*n->head == n)
				*n->head = n->parent;
		}
	}
}

static void add_ref(huff_t *h, int ch)
{
	if (h->loc[ch]) {
		increment(h, h->loc[ch]);
		return;
	}
	node_t *leaf = &h->nodes[h->bloc_node++], *in = &h->nodes[h->bloc_node++];
	in->symbol = INTERNAL;
	in->weight = 1;
	in->next = h->lhead->next;
	if (h->lhead->next) {
		h->lhead->next->prev = in;
		if (h->lhead->next->weight == 1)
			in->head = h->lhead->next->head;
		else {
			in->head = get_ppnode(h);
			*in->head = in;
		}
	} else {
		in->head = get_ppnode(h);
		*in->head = in;
	}
	h->lhead->next = in;
	in->prev = h->lhead;

	leaf->symbol = ch;
	leaf->weight = 1;
	leaf->next = h->lhead->next;
	if (h->lhead->next) {
		h->lhead->next->prev = leaf;
		if (h->lhead->next->weight == 1)
			leaf->head = h->lhead->next->head;
		else {
			leaf->head = get_ppnode(h);
			*leaf->head = in;
		}
	} else {
		leaf->head = get_ppnode(h);
		*leaf->head = leaf;
	}
	h->lhead->next = leaf;
	leaf->prev = h->lhead;
	leaf->left = leaf->right = NULL;

	if (h->lhead->parent) {
		if (h->lhead->parent->left == h->lhead)
			h->lhead->parent->left = in;
		else
			h->lhead->parent->right = in;
	} else
		h->tree = in;
	in->right = leaf;
	in->left = h->lhead;
	in->parent = h->lhead->parent;
	h->lhead->parent = leaf->parent = in;
	h->loc[ch] = leaf;
	increment(h, in->parent);
}

static void huff_init(huff_t *h)
{
	memset(h, 0, sizeof *h);
	h->tree = h->lhead = h->loc[NYT] = &h->nodes[h->bloc_node++];
	h->tree->symbol = NYT;
}

// ---- bits (LSB first)

static void put_bit(uint8_t *out, int *bloc, int bit)
{
	if ((*bloc & 7) == 0)
		out[*bloc >> 3] = 0;
	out[*bloc >> 3] |= bit << (*bloc & 7);
	(*bloc)++;
}

static int get_bit(const uint8_t *in, int *bloc)
{
	int b = (in[*bloc >> 3] >> (*bloc & 7)) & 1;
	(*bloc)++;
	return b;
}

static void send_path(node_t *n, node_t *child, uint8_t *out, int *bloc)
{
	if (n->parent)
		send_path(n->parent, n, out, bloc);
	if (child)
		put_bit(out, bloc, n->right == child);
}

static int receive(const node_t *n, const uint8_t *in, int *bloc)
{
	while (n && n->symbol == INTERNAL)
		n = get_bit(in, bloc) ? n->right : n->left;
	return n ? n->symbol : NYT;
}

static void transmit(huff_t *h, int ch, uint8_t *out, int *bloc)
{
	if (!h->loc[ch]) { // new symbol: NYT, then the raw byte, MSB first
		transmit(h, NYT, out, bloc);
		for (int i = 7; i >= 0; i--)
			put_bit(out, bloc, (ch >> i) & 1);
	} else
		send_path(h->loc[ch], NULL, out, bloc);
}

// ---- static message tree

static huff_t msg_tree;
static int msg_ready;

void Huff_Init(void)
{
	if (msg_ready)
		return;
	huff_init(&msg_tree);
	for (int i = 0; i < 256; i++)
		for (int j = 0; j < huff_freq[i]; j++)
			add_ref(&msg_tree, i);
	msg_ready = 1;
}

int Huff_EncodeBlock(const uint8_t *in, int len, uint8_t *out, int max)
{
	Huff_Init();
	int bloc = 0;
	for (int i = 0; i < len; i++) {
		if ((bloc >> 3) + 4 > max)
			return -1;
		send_path(msg_tree.loc[in[i]], NULL, out, &bloc);
	}
	return (bloc + 7) >> 3;
}

int Huff_DecodeBlock(const uint8_t *in, int len, uint8_t *out, int max)
{
	Huff_Init();
	int bloc = 0, n = 0;
	while ((bloc >> 3) < len && n < max) {
		int ch = receive(msg_tree.tree, in, &bloc);
		if (ch >= 256)
			break;
		out[n++] = ch;
	}
	return n;
}

// ---- adaptive (connect packet)

int Huff_CompressAdaptive(const uint8_t *in, int len, uint8_t *out, int max)
{
	static huff_t h;
	huff_init(&h);
	if (max < 2)
		return -1;
	out[0] = len >> 8;
	out[1] = len & 0xff;
	int bloc = 16;
	for (int i = 0; i < len; i++) {
		if ((bloc >> 3) + 4 > max)
			return -1;
		transmit(&h, in[i], out, &bloc);
		add_ref(&h, in[i]);
	}
	return (bloc + 7) >> 3;
}

int Huff_DecompressAdaptive(const uint8_t *in, int len, uint8_t *out, int max)
{
	static huff_t h;
	huff_init(&h);
	if (len < 2)
		return 0;
	int n = in[0] << 8 | in[1], bloc = 16;
	if (n > max)
		n = max;
	for (int j = 0; j < n; j++) {
		if ((bloc >> 3) >= len)
			return j;
		int ch = receive(h.tree, in, &bloc);
		if (ch == NYT) {
			ch = 0;
			for (int i = 0; i < 8; i++)
				ch = (ch << 1) | get_bit(in, &bloc);
		}
		out[j] = ch;
		add_ref(&h, ch);
	}
	return n;
}
