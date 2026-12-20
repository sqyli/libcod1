// libcod1 engine: the world's cells and portals: which surfaces the camera can see. See r_cells.c.
#pragma once
#include "bsp.h"
#include <stdint.h>

void R_LoadCells(const bsp_t *b); // the world's cells, portals, AABB trees and cull groups
void R_FreeCells(void);
// marks surf_vis[soup] (world soups) and cell_vis[cell] for what the camera at origin sees through
// the portals inside planes (n planes: normal, dist; in front = visible), axis its forward, left, up
// (NULL: the plain walk, no occluders or portal bevels); 0 when it is in no cell (or the map has
// none), or when the walk would take more than 2048 cell visits: then everything in the planes is visible
// far > 0: the walk clips portals at that distance along axis[0], and planes[n - 1] is that far plane
int R_CellsMark(const float origin[3], const float (*axis)[3], const float (*planes)[4], int n, float far, uint8_t *surf_vis,
		uint8_t *cell_vis);
int R_CellsInBox(const float mins[3], const float maxs[3], int *out, int max); // the cells a box touches
int R_NumCells(void);
