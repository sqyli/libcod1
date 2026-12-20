// libcod1 engine: script strings (retail scr_stringlist.cpp): every string a script or the game
// holds is interned once and named by a 16-bit handle the game keeps in its entity fields.
// Reference counted; a string goes away with its last reference.
#include "scr_local.h"
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#define MAX_STRINGS 65536
#define HASH_SIZE 16384

typedef struct {
	char *text;
	int len;
	unsigned refs;
	uint16_t next; // hash chain
} sl_entry_t;

static sl_entry_t strings[MAX_STRINGS];
static uint16_t buckets[HASH_SIZE];
static uint16_t free_list[MAX_STRINGS];
static int num_free, num_used;

void SL_Init(void)
{
	for (int i = 1; i < MAX_STRINGS; i++)
		free(strings[i].text);
	memset(strings, 0, sizeof strings);
	memset(buckets, 0, sizeof buckets);
	num_free = 0;
	for (int i = MAX_STRINGS - 1; i >= 1; i--) // handle 0 = none
		free_list[num_free++] = (uint16_t)i;
	num_used = 0;
}

static unsigned hash(const char *s, int len)
{
	unsigned h = 0;
	for (int i = 0; i < len; i++)
		h = h * 31 + (unsigned char)s[i];
	return h & (HASH_SIZE - 1);
}

static uint16_t find(const char *s, int len, unsigned h)
{
	for (uint16_t i = buckets[h]; i; i = strings[i].next)
		if (strings[i].len == len && !memcmp(strings[i].text, s, (size_t)len))
			return i;
	return 0;
}

uint16_t SL_GetStringOfLen(const char *s, int len, int user)
{
	(void)user;
	if (!num_free && !strings[0].text) // first use without SL_Init
		SL_Init();
	unsigned h = hash(s, len);
	uint16_t i = find(s, len, h);
	if (i) {
		strings[i].refs++;
		return i;
	}
	if (!num_free)
		Com_Error("exceeded maximum number of script strings");
	i = free_list[--num_free];
	strings[i].text = malloc((size_t)len + 1);
	memcpy(strings[i].text, s, (size_t)len);
	strings[i].text[len] = 0;
	strings[i].len = len;
	strings[i].refs = 1;
	strings[i].next = buckets[h];
	buckets[h] = i;
	num_used++;
	return i;
}

uint16_t SL_GetString(const char *s, int user) { return SL_GetStringOfLen(s, (int)strlen(s), user); }

static int lower_copy(char *dst, const char *s, int size)
{
	int n = 0;
	while (s[n] && n < size - 1) {
		dst[n] = (char)tolower((unsigned char)s[n]);
		n++;
	}
	dst[n] = 0;
	return n;
}

uint16_t SL_GetLowercaseString(const char *s, int user)
{
	char buf[MAX_STRING_CHARS * 8];
	int n = lower_copy(buf, s, sizeof buf);
	return SL_GetStringOfLen(buf, n, user);
}

uint16_t SL_FindString(const char *s)
{
	int len = (int)strlen(s);
	return find(s, len, hash(s, len));
}

uint16_t SL_FindLowercaseString(const char *s)
{
	char buf[MAX_STRING_CHARS * 8];
	int n = lower_copy(buf, s, sizeof buf);
	return find(buf, n, hash(buf, n));
}

const char *SL_ConvertToString(uint16_t h) { return h && strings[h].text ? strings[h].text : ""; }

int SL_GetStringLen(uint16_t h) { return h ? strings[h].len : 0; }

void SL_AddRefToString(uint16_t h)
{
	if (h)
		strings[h].refs++;
}

void SL_RemoveRefToString(uint16_t h)
{
	if (!h || !strings[h].text)
		return;
	if (--strings[h].refs)
		return;
	unsigned b = hash(strings[h].text, strings[h].len);
	for (uint16_t *p = &buckets[b]; *p; p = &strings[*p].next)
		if (*p == h) {
			*p = strings[h].next;
			break;
		}
	free(strings[h].text);
	memset(&strings[h], 0, sizeof strings[h]);
	free_list[num_free++] = h;
	num_used--;
}

void Scr_SetString(uint16_t *to, uint16_t h)
{
	SL_AddRefToString(h);
	SL_RemoveRefToString(*to);
	*to = h;
}

uint16_t Scr_AllocString(const char *s) { return SL_GetString(s, 1); }

int SL_NumStrings(void) { return num_used; }
