// libcod1 engine: message buffers. CoD 1.1 keeps a byte cursor and a bit cursor over one plain
// buffer (the whole buffer is Huffman-coded as a block afterwards, see huffman.c):
//  - byte reads/writes use the byte cursor (readcount / cursize)
//  - bit reads/writes fill a byte reserved from the byte cursor whenever the bit cursor is
//    byte-aligned, so bit fields and bytes interleave
//  - the delta codec's "packed" values: the low (bits & 7) bits as loose bits, then whole bytes
#include "common.h"
#include "msg.h"
#include <string.h>

void MSG_Init(msg_t *m, uint8_t *data, int size)
{
	memset(m, 0, sizeof *m);
	m->data = data;
	m->maxsize = size;
}

// ---- reading

static int next_byte(msg_t *m)
{
	if (m->readcount >= m->cursize) {
		m->overflowed = 1;
		return 0;
	}
	return m->data[m->readcount++];
}

static int next_bit(msg_t *m)
{
	if ((m->bit & 7) == 0) {
		if (m->readcount >= m->cursize) {
			m->overflowed = 1;
			return 0;
		}
		m->bit = m->readcount++ * 8;
	}
	int b = (m->data[m->bit >> 3] >> (m->bit & 7)) & 1;
	m->bit++;
	return b;
}

int MSG_ReadBits(msg_t *m, int bits)
{
	int signed_ = bits < 0, n = signed_ ? -bits : bits;
	uint32_t v = 0;
	for (int i = 0; i < n; i++)
		v |= (uint32_t)next_bit(m) << i;
	if (signed_ && n < 32 && (v & (1u << (n - 1))))
		v |= ~((1u << n) - 1);
	return (int)v;
}

int MSG_ReadPackedBits(msg_t *m, int bits)
{
	int n = bits < 0 ? -bits : bits, got = n & 7;
	uint32_t v = 0;
	for (int i = 0; i < got; i++)
		v |= (uint32_t)next_bit(m) << i;
	for (; got < n; got += 8)
		v |= (uint32_t)next_byte(m) << got;
	return (int)v;
}

int MSG_ReadByte(msg_t *m) { return next_byte(m); }

int MSG_ReadShort(msg_t *m)
{
	int lo = next_byte(m), hi = next_byte(m);
	return (int16_t)(lo | hi << 8);
}

int MSG_ReadLong(msg_t *m)
{
	uint32_t v = 0;
	for (int i = 0; i < 4; i++)
		v |= (uint32_t)next_byte(m) << (8 * i);
	return (int)v;
}

// CoD maps '%' -> '.', 0x92 -> '\'' and other bytes > 127 -> '.' (both string readers)
static char *read_string(msg_t *m, char *buf, int size)
{
	int n = 0;
	for (;;) {
		int c = next_byte(m);
		if (!c || m->overflowed)
			break;
		if (c == '%')
			c = '.';
		else if (c == 0x92)
			c = '\'';
		else if (c > 127)
			c = '.';
		if (n < size - 1)
			buf[n++] = c;
	}
	buf[n] = 0;
	return buf;
}

char *MSG_ReadString(msg_t *m)
{
	static char buf[MAX_STRING_CHARS];
	return read_string(m, buf, sizeof buf);
}

char *MSG_ReadBigString(msg_t *m)
{
	static char buf[BIG_INFO_STRING];
	return read_string(m, buf, sizeof buf);
}

// ---- writing

static void put_byte(msg_t *m, int c)
{
	if (m->cursize >= m->maxsize) {
		m->overflowed = 1;
		return;
	}
	m->data[m->cursize++] = c;
}

static void put_bit(msg_t *m, int b)
{
	if ((m->bit & 7) == 0) {
		if (m->cursize >= m->maxsize) {
			m->overflowed = 1;
			return;
		}
		m->bit = m->cursize * 8;
		m->data[m->cursize++] = 0;
	}
	m->data[m->bit >> 3] |= (b & 1) << (m->bit & 7);
	m->bit++;
}

void MSG_WriteBits(msg_t *m, int value, int bits)
{
	int n = bits < 0 ? -bits : bits;
	for (int i = 0; i < n; i++)
		put_bit(m, (uint32_t)value >> i & 1);
}

void MSG_WritePackedBits(msg_t *m, int value, int bits)
{
	int n = bits < 0 ? -bits : bits, got = n & 7;
	for (int i = 0; i < got; i++)
		put_bit(m, (uint32_t)value >> i & 1);
	for (; got < n; got += 8)
		put_byte(m, (uint32_t)value >> got & 0xff);
}

void MSG_WriteByte(msg_t *m, int c) { put_byte(m, c); }

void MSG_WriteShort(msg_t *m, int c)
{
	put_byte(m, c & 0xff);
	put_byte(m, c >> 8 & 0xff);
}

void MSG_WriteLong(msg_t *m, int c)
{
	for (int i = 0; i < 4; i++)
		put_byte(m, (uint32_t)c >> (8 * i) & 0xff);
}

// MSG_CleanChar: Windows-1252's right quote to ', the rest above 127 to '.'
static int clean_char(unsigned char c) { return c == 0x92 ? '\'' : c > 0x7f ? '.' : c; }

// MSG_WriteString 0x444a20 / MSG_WriteBigString 0x444b40: cleaned; too long goes out empty
static void write_string(msg_t *m, const char *s, size_t max)
{
	if (strlen(s) >= max) {
		Com_Printf(max == MAX_STRING_CHARS ? "MSG_WriteString: MAX_STRING_CHARS" : "MSG_WriteString: BIG_INFO_STRING");
		put_byte(m, 0);
		return;
	}
	for (; *s; s++)
		put_byte(m, clean_char((unsigned char)*s));
	put_byte(m, 0);
}

void MSG_WriteString(msg_t *m, const char *s) { write_string(m, s, MAX_STRING_CHARS); }
void MSG_WriteBigString(msg_t *m, const char *s) { write_string(m, s, BIG_INFO_STRING); }

void MSG_WriteData(msg_t *m, const void *data, int len)
{
	for (int i = 0; i < len; i++)
		put_byte(m, ((const uint8_t *)data)[i]);
}

// ---- delta fields: changed bit; floats: zero flag, then a biased 13-bit int or raw 32 bits;
// ints: zero flag, then the packed value. Slots compare as ints, so -0.0 differs from +0.0:
// a cleared zero flag from a +0.0 base therefore means -0.0 (kept so captures round-trip).

#define FLOAT_INT_BITS 13
#define FLOAT_INT_BIAS (1 << (FLOAT_INT_BITS - 1))
#define NEG_ZERO ((int)0x80000000)

int MSG_ReadDeltaField(msg_t *m, int from, int bits)
{
	int mark = 0;
	return MSG_ReadDeltaFieldMark(m, from, bits, &mark);
}

int MSG_ReadDeltaFieldMark(msg_t *m, int from, int bits, int *mark)
{
	if (!MSG_ReadBits(m, 1))
		return from;
	*mark = 0;
	if (bits) {
		if (!MSG_ReadBits(m, 1))
			return 0;
		int v = MSG_ReadPackedBits(m, bits);
		*mark = v == 0;
		return v;
	}
	if (!MSG_ReadBits(m, 1))
		return from == 0 ? NEG_ZERO : 0;
	if (!MSG_ReadBits(m, 1)) {
		float f = MSG_ReadPackedBits(m, FLOAT_INT_BITS) - FLOAT_INT_BIAS;
		int i;
		memcpy(&i, &f, 4);
		return i;
	}
	return MSG_ReadLong(m);
}

void MSG_WriteDeltaField(msg_t *m, int from, int to, int bits) { MSG_WriteDeltaFieldMark(m, from, to, bits, 0, 0); }

void MSG_WriteDeltaFieldMark(msg_t *m, int from, int to, int bits, int from_mark, int to_mark)
{
	if (from == to && from_mark == to_mark) {
		MSG_WriteBits(m, 0, 1);
		return;
	}
	MSG_WriteBits(m, 1, 1);
	if (bits) {
		MSG_WriteBits(m, to != 0 || to_mark, 1);
		if (to || to_mark)
			MSG_WritePackedBits(m, to, bits);
		return;
	}
	float f;
	memcpy(&f, &to, 4);
	if (to == 0 || to == NEG_ZERO) { // zero (from -0.0's point of view, see above)
		MSG_WriteBits(m, 0, 1);
		return;
	}
	MSG_WriteBits(m, 1, 1);
	int trunc = (int)f;
	if (trunc == f && trunc + FLOAT_INT_BIAS >= 0 && trunc + FLOAT_INT_BIAS < (1 << FLOAT_INT_BITS)) {
		MSG_WriteBits(m, 0, 1);
		MSG_WritePackedBits(m, trunc + FLOAT_INT_BIAS, FLOAT_INT_BITS);
	} else {
		MSG_WriteBits(m, 1, 1);
		MSG_WriteLong(m, to);
	}
}

// ---- entities: remove bit, no-change bit, last-changed byte, fields up to it

int MSG_ReadDeltaEntity(msg_t *m, const entity_wire_t *from, entity_wire_t *to, int number)
{
	if (MSG_ReadBits(m, 1)) // removed
		return 0;
	*to = *from;
	to->number = number;
	if (!MSG_ReadBits(m, 1))
		return 1;
	int lc = MSG_ReadByte(m);
	if (lc > ENTITY_FIELDS)
		lc = ENTITY_FIELDS;
	for (int i = 0; i < lc; i++) {
		int mark = from->marks >> i & 1;
		to->f[i] = MSG_ReadDeltaFieldMark(m, from->f[i], entity_fields[i].bits, &mark);
		to->marks = (to->marks & ~(1ull << i)) | (uint64_t)mark << i;
	}
	return 1;
}

void MSG_WriteDeltaEntity(msg_t *m, const entity_wire_t *from, const entity_wire_t *to, int force)
{
	if (!to) { // the caller wrote the number
		MSG_WriteBits(m, 1, 1);
		return;
	}
	int lc = 0;
	for (int i = 0; i < ENTITY_FIELDS; i++)
		if (from->f[i] != to->f[i] || (from->marks ^ to->marks) >> i & 1)
			lc = i + 1;
	MSG_WriteBits(m, 0, 1);
	if (!lc && !force) {
		MSG_WriteBits(m, 0, 1);
		return;
	}
	MSG_WriteBits(m, 1, 1);
	MSG_WriteByte(m, lc);
	for (int i = 0; i < lc; i++)
		MSG_WriteDeltaFieldMark(m, from->f[i], to->f[i], entity_fields[i].bits, from->marks >> i & 1, to->marks >> i & 1);
}
