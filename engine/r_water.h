// libcod1 engine: the procedural water normal maps of "waterMap" stages. See r_water.c.
#pragma once
#include <stdint.h>

typedef struct {
	int width, height;	    // the image, powers of 2
	float world_w, world_h;	    // world units per texel
	float gravity;		    // 800, fixed
	float wind, dir[2], amplitude; // the direction normalized
} water_parms_t;

typedef struct water_s water_t;

water_t *R_WaterGet(const water_parms_t *p); // the same parameters share one; NULL when out of room or bad
const water_parms_t *R_WaterParms(const water_t *w);
// the normal map at `time` (ms) into out (width * height RGBA, R first in memory); 0 when that
// time was already done (out untouched)
int R_WaterUpdate(water_t *w, int time, uint32_t *out);
