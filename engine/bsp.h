// libcod1 engine: CoD 1 map files (IBSP version 59). See bsp.c.
#pragma once
#include <stdint.h>

#define LIGHTMAP_SIZE 512
#define NO_LIGHTMAP 0xffff

typedef struct {
	char name[64];
	uint32_t surface_flags, content_flags;
} bsp_material_t;

typedef struct {
	uint16_t material, lightmap;
	uint32_t first_vertex;
	uint16_t vertex_count, index_count;
	uint32_t first_index;
} bsp_soup_t;

typedef struct {
	float pos[3], uv[2], lm_uv[2], normal[3];
	uint8_t rgba[4];
} bsp_vert_t;

typedef struct {
	float mins[3], maxs[3];
	uint32_t first_soup, num_soups, first_aabb, num_aabbs, first_brush, num_brushes;
} bsp_model_t;

typedef struct {
	void *file; // every pointer below points into it
	const bsp_material_t *materials;
	const uint8_t *lightmaps; // num_lightmaps pages of 512x512 RGB
	const bsp_soup_t *soups;
	const bsp_vert_t *verts;
	const uint16_t *indices; // relative to the soup's first_vertex
	const bsp_model_t *models;
	const char *entities;
	int num_materials, num_lightmaps, num_soups, num_verts, num_indices, num_models;
	int file_len;
} bsp_t;

// loads maps/mp/<name>.bsp style paths through the file system; 0 on a missing or bad file
int Bsp_Load(const char *path, bsp_t *b);
// the same from a file already read (malloc'd: taken over, freed on failure; path for messages)
int Bsp_LoadBuffer(const char *path, void *buf, int len, bsp_t *b);
void Bsp_Free(bsp_t *b);
// lump i as count records of rec bytes (pointing into the file); NULL on a bad size
const void *Bsp_Lump(const bsp_t *b, int i, int rec, int *count);
// value of `key` in the entity block starting at `ent` (its '{'), into out; 0 if absent
int Bsp_EntityValue(const char *ent, const char *key, char *out, int size);
// first entity of `classname` (in order of the list) with its origin and yaw; 0 if none
int Bsp_FindSpawn(const bsp_t *b, float origin[3], float *yaw);
