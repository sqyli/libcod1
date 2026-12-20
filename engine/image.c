// libcod1 engine: image files. DDS (DXT1/3/5, all the stock ones) stay compressed for the GPU;
// TGA and JPG decode to RGBA8 through stb_image.
#include "image.h"
#include "common.h"
#include <stdlib.h>
#include <string.h>

#define STBI_ONLY_TGA
#define STBI_ONLY_JPEG
#define STBI_NO_STDIO
#define STB_IMAGE_IMPLEMENTATION
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#include "stb_image.h"
#define STBI_WRITE_NO_STDIO
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"
#pragma GCC diagnostic pop
#include <SDL3/SDL_iostream.h>

int Image_LevelSize(const image_t *im, int level)
{
	int w = im->width >> level, h = im->height >> level;
	w = w ? w : 1;
	h = h ? h : 1;
	if (im->format == IMG_RGBA8)
		return w * h * 4;
	return ((w + 3) / 4) * ((h + 3) / 4) * (im->format == IMG_BC1 ? 8 : 16);
}

static int load_dds(const uint8_t *f, int len, image_t *im)
{
	uint32_t h[32];
	if (len < 128 || memcmp(f, "DDS ", 4))
		return 0;
	memcpy(h, f + 4, 124);
	// h[0] size, [2] height, [3] width, [6] mips, [19] pixel format flags, [20] fourcc
	if (!(h[19] & 4)) // DDPF_FOURCC: no uncompressed DDS in the stock paks
		return 0;
	if (!memcmp(&h[20], "DXT1", 4))
		im->format = IMG_BC1;
	else if (!memcmp(&h[20], "DXT3", 4))
		im->format = IMG_BC2;
	else if (!memcmp(&h[20], "DXT5", 4))
		im->format = IMG_BC3;
	else
		return 0;
	im->width = h[3];
	im->height = h[2];
	if (im->width < 1 || im->height < 1 || im->width > 8192 || im->height > 8192)
		return 0;
	im->levels = h[6] ? h[6] : 1;
	int size = 0, l;
	for (l = 0; l < im->levels && size + Image_LevelSize(im, l) <= len - 128; l++)
		size += Image_LevelSize(im, l);
	if (!l)
		return 0;
	im->levels = l; // keep what the file really holds
	im->data = malloc(size);
	memcpy(im->data, f + 128, size);
	return 1;
}

int Image_Load(const char *name, image_t *im)
{
	static const char *ext[] = {".dds", ".tga", ".jpg"};
	char base[256], path[256];
	memset(im, 0, sizeof *im);
	snprintf(base, sizeof base, "%s", name); // shader scripts may name the extension: try ours anyway
	char *dot = strrchr(base, '.');
	if (dot && (!Q_stricmp(dot, ".tga") || !Q_stricmp(dot, ".jpg") || !Q_stricmp(dot, ".dds")))
		*dot = 0;
	for (int e = 0; e < 3; e++) {
		snprintf(path, sizeof path, "%s%s", base, ext[e]);
		void *f;
		int len = FS_ReadFile(path, &f);
		if (len < 0)
			continue;
		int ok;
		if (e == 0)
			ok = load_dds(f, len, im);
		else {
			int n; // source channels
			im->data = stbi_load_from_memory(f, len, &im->width, &im->height, &n, 4);
			im->format = IMG_RGBA8;
			im->levels = 1;
			ok = im->data != NULL;
		}
		FS_FreeFile(f);
		if (ok)
			return 1;
		Com_Printf("Image_Load: %s: unsupported\n", path);
		Image_Free(im);
	}
	return 0;
}

void Image_Free(image_t *im)
{
	free(im->data);
	memset(im, 0, sizeof *im);
}

// ---- screenshots: RGB rows top-down, written under fs_homepath/<game>

int Image_WriteTGA(const char *name, int w, int h, const uint8_t *rgb)
{
	SDL_IOStream *f = FS_GameOpenWrite(name);
	if (!f)
		return 0;
	uint8_t head[18] = {0, 0, 2}; // uncompressed true color, 24 bits, rows bottom-up (as the original's glReadPixels)
	head[12] = (uint8_t)w, head[13] = (uint8_t)(w >> 8), head[14] = (uint8_t)h, head[15] = (uint8_t)(h >> 8), head[16] = 24;
	uint8_t *row = malloc((size_t)w * 3);
	int ok = SDL_WriteIO(f, head, sizeof head) == sizeof head;
	for (int y = h - 1; y >= 0 && ok; y--) {
		for (int x = 0; x < w; x++) { // BGR
			const uint8_t *p = rgb + ((size_t)y * w + x) * 3;
			row[x * 3] = p[2], row[x * 3 + 1] = p[1], row[x * 3 + 2] = p[0];
		}
		ok = SDL_WriteIO(f, row, (size_t)w * 3) == (size_t)w * 3;
	}
	free(row);
	return SDL_CloseIO(f) && ok;
}

typedef struct {
	SDL_IOStream *f;
	int ok;
} jpg_out_t;

static void write_io(void *ctx, void *data, int size)
{
	jpg_out_t *o = ctx;
	o->ok = o->ok && SDL_WriteIO(o->f, data, (size_t)size) == (size_t)size;
}

int Image_WriteJPG(const char *name, int w, int h, const uint8_t *rgb, int quality)
{
	jpg_out_t out = {FS_GameOpenWrite(name), 1};
	if (!out.f)
		return 0;
	out.ok = stbi_write_jpg_to_func(write_io, &out, w, h, 3, rgb, quality) && out.ok;
	return SDL_CloseIO(out.f) && out.ok;
}

void Image_Reduce(image_t *im, int n)
{
	if (n > 3)
		n = 3;
	for (; n > 0 && im->width > 4 && im->height > 4; n--) {
		int w = im->width / 2, h = im->height / 2;
		if (im->format != IMG_RGBA8) {
			if (im->levels < 2)
				return;
			int top = Image_LevelSize(im, 0), rest = 0;
			for (int l = 1; l < im->levels; l++)
				rest += Image_LevelSize(im, l);
			memmove(im->data, im->data + top, rest);
			im->levels--;
		} else {
			uint8_t *d = im->data;
			for (int y = 0; y < h; y++)
				for (int x = 0; x < w; x++)
					for (int c = 0; c < 4; c++) {
						const uint8_t *a = im->data + ((2 * y) * im->width + 2 * x) * 4 + c;
						d[(y * w + x) * 4 + c] = (uint8_t)((a[0] + a[4] + a[im->width * 4] + a[im->width * 4 + 4]) >> 2);
					}
		}
		im->width = w, im->height = h;
	}
}
