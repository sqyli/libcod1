// libcod1 engine: IBSP v59 loader.
// Header "IBSP", u32 59, then 33 lump entries of (u32 length, u32 offset) - reversed vs Q3.
#include "bsp.h"
#include "common.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NUM_LUMPS 33
enum { L_MATERIALS = 0, L_LIGHTMAPS = 1, L_SOUPS = 6, L_VERTS = 7, L_INDICES = 8, L_MODELS = 27, L_ENTITIES = 29 };

_Static_assert(sizeof(bsp_material_t) == 72, "material");
_Static_assert(sizeof(bsp_soup_t) == 16, "soup");
_Static_assert(sizeof(bsp_vert_t) == 44, "vert");
_Static_assert(sizeof(bsp_model_t) == 48, "model");

static int lump(const uint8_t *f, int len, int i, int rec, const void **out, int *count)
{
	uint32_t l, o;
	memcpy(&l, f + 8 + i * 8, 4);
	memcpy(&o, f + 12 + i * 8, 4);
	if (o > (uint32_t)len || l > (uint32_t)len - o || l % rec)
		return 0;
	*out = f + o;
	*count = l / rec;
	return 1;
}

// buf: the file, malloc'd, taken over (freed on failure)
static int parse(const char *path, void *buf, int len, bsp_t *b)
{
	const uint8_t *f = buf;
	uint32_t version;
	if (len < 8 + NUM_LUMPS * 8 || memcmp(f, "IBSP", 4) || (memcpy(&version, f + 4, 4), version != 59))
		goto bad;
	int ents;
	if (!lump(f, len, L_MATERIALS, sizeof *b->materials, (const void **)&b->materials, &b->num_materials) ||
	    !lump(f, len, L_LIGHTMAPS, LIGHTMAP_SIZE * LIGHTMAP_SIZE * 3, (const void **)&b->lightmaps, &b->num_lightmaps) ||
	    !lump(f, len, L_SOUPS, sizeof *b->soups, (const void **)&b->soups, &b->num_soups) ||
	    !lump(f, len, L_VERTS, sizeof *b->verts, (const void **)&b->verts, &b->num_verts) ||
	    !lump(f, len, L_INDICES, 2, (const void **)&b->indices, &b->num_indices) ||
	    !lump(f, len, L_MODELS, sizeof *b->models, (const void **)&b->models, &b->num_models) ||
	    !lump(f, len, L_ENTITIES, 1, (const void **)&b->entities, &ents))
		goto bad;
	char *e = malloc(ents + 1); // own NUL-terminated copy: the lump isn't the file's end
	memcpy(e, b->entities, ents);
	e[ents] = 0;
	b->entities = e;
	for (int i = 0; i < b->num_soups; i++) { // ranges, so the renderer can trust them
		bsp_soup_t *s = (bsp_soup_t *)&b->soups[i]; // (our copy of the file)
		if (s->lightmap != NO_LIGHTMAP && s->lightmap >= b->num_lightmaps)
			s->lightmap = NO_LIGHTMAP; // ponytail: vertex lit; unchecked what the original draws (RotU's patch.bsp: lightmap 0 of none)
		if (s->material >= b->num_materials || s->index_count % 3 ||
		    (uint64_t)s->first_vertex + s->vertex_count > (uint64_t)b->num_verts ||
		    (uint64_t)s->first_index + s->index_count > (uint64_t)b->num_indices)
			goto bad;
		for (int j = 0; j < s->index_count; j++)
			if (b->indices[s->first_index + j] >= s->vertex_count)
				goto bad;
	}
	if (b->num_models < 1)
		goto bad;
	for (int i = 0; i < b->num_models; i++)
		if ((uint64_t)b->models[i].first_soup + b->models[i].num_soups > (uint64_t)b->num_soups)
			goto bad;
	b->file = buf;
	b->file_len = len;
	return 1;
bad:
	Com_Printf("Bsp_Load: %s: bad file\n", path);
	Bsp_Free(b);
	FS_FreeFile(buf);
	return 0;
}

int Bsp_Load(const char *path, bsp_t *b)
{
	memset(b, 0, sizeof *b);
	void *buf;
	int len = FS_ReadFile(path, &buf);
	return len >= 0 && parse(path, buf, len, b);
}

int Bsp_LoadBuffer(const char *path, void *buf, int len, bsp_t *b)
{
	memset(b, 0, sizeof *b);
	return parse(path, buf, len, b);
}

const void *Bsp_Lump(const bsp_t *b, int i, int rec, int *count)
{
	const void *p;
	if (!b->file || i < 0 || i >= NUM_LUMPS || !lump(b->file, b->file_len, i, rec, &p, count))
		return *count = 0, NULL;
	return p;
}

void Bsp_Free(bsp_t *b)
{
	if (b->file)
		FS_FreeFile(b->file);
	free((char *)b->entities);
	memset(b, 0, sizeof *b);
}

// value of `key` in the entity block starting at `p` (up to its '}'), into out
// a quoted token at *p (empty allowed) into buf; *p past its closing quote. 0: none or unterminated
static int quoted(const char **p, char *buf, size_t size)
{
	const char *s = *p;
	while (*s && *s != '"' && *s != '}')
		s++;
	if (*s != '"')
		return 0;
	const char *e = strchr(++s, '"');
	if (!e)
		return 0;
	size_t n = (size_t)(e - s) < size - 1 ? (size_t)(e - s) : size - 1;
	memcpy(buf, s, n);
	buf[n] = 0;
	*p = e + 1;
	return 1;
}

// the value of key in the entity at p ("{" "key" "value" ... "}"); empty keys and values are fine
// (mp_stanjel has `"classname" ""`)
int Bsp_EntityValue(const char *p, const char *key, char *out, int size)
{
	char k[256], v[1024];
	while (quoted(&p, k, sizeof k) && quoted(&p, v, sizeof v))
		if (!strcmp(k, key)) {
			SDL_strlcpy(out, v, size);
			return 1;
		}
	return 0;
}

int Bsp_FindSpawn(const bsp_t *b, float origin[3], float *yaw)
{
	static const char *classes[] = {"mp_deathmatch_spawn", "mp_teamdeathmatch_spawn", "mp_deathmatch_intermission",
					"info_player_start", "info_player_deathmatch"};
	char v[1024];
	for (size_t c = 0; c < sizeof classes / sizeof *classes; c++)
		for (const char *p = strchr(b->entities, '{'); p; p = strchr(p + 1, '{')) {
			if (!Bsp_EntityValue(p, "classname", v, sizeof v) || strcmp(v, classes[c]))
				continue;
			if (!Bsp_EntityValue(p, "origin", v, sizeof v) || sscanf(v, "%f %f %f", &origin[0], &origin[1], &origin[2]) != 3)
				continue;
			float a[3] = {0};
			*yaw = 0;
			if (Bsp_EntityValue(p, "angles", v, sizeof v) && sscanf(v, "%f %f %f", &a[0], &a[1], &a[2]) == 3)
				*yaw = a[1];
			else if (Bsp_EntityValue(p, "angle", v, sizeof v))
				*yaw = atof(v);
			return 1;
		}
	return 0;
}
