// libcod1 engine: image files (dds, tga, jpg). See image.c.
#pragma once
#include <stdint.h>

enum { IMG_RGBA8, IMG_BC1, IMG_BC2, IMG_BC3 };

typedef struct {
	int width, height, format, levels; // RGBA8 comes with one level: the GPU makes the mips
	uint8_t *data;			    // the levels back to back
} image_t;

// tries name.dds, name.tga, name.jpg; 0 if none loads
int Image_Load(const char *name, image_t *im);
void Image_Free(image_t *im);
int Image_LevelSize(const image_t *im, int level);
// RGB rows top-down to fs_homepath/<game>/name; 0 on failure
int Image_WriteTGA(const char *name, int w, int h, const uint8_t *rgb);
int Image_WriteJPG(const char *name, int w, int h, const uint8_t *rgb, int quality);
// texture quality (r_picmip, 0x4efe7b): halved n times (at most 3) while both sides stay above 4:
// compressed images lose their top mip levels (while they have more), others are box filtered
void Image_Reduce(image_t *im, int n);
