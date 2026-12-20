// libcod1 engine: text with CoD's baked fonts. fonts/fontImage_<size>.dat: 256 glyphs of 80 bytes
// (int height, int top, float bottom, float pitch, float xSkip, int imageWidth, int imageHeight,
// float s t s2 t2, int handle, char material[32]), then float glyphScale (48 / size) and the line
// height. Drawn like the backend's text command (RB 0x4d7d60): at scale s = scale * glyphScale a
// glyph sits at (x + pitch * s, y - bottom * s), imageWidth/Height * s big, and moves x by
// xSkip * s; ^0..^7 pick a color (^7: the caller's), keeping the caller's alpha; style 3 and 6
// first draw it in black 1 and 2 units down-right; \n goes down a line.
#include "renderer.h"
#include <SDL3/SDL.h>
#include "common.h"
#include <stdlib.h>
#include <string.h>

typedef struct {
	int height, top;
	float bottom, pitch, xskip;
	int image_w, image_h;
	float s, t, s2, t2;
	int handle;
	char material[32];
} glyph_t;

typedef struct {
	int size, loaded;
	glyph_t glyphs[256];
	float glyph_scale, line_height;
} font_t;

static font_t fonts[8];

static const font_t *font(int size)
{
	font_t *f = NULL;
	for (int i = 0; i < 8 && !f; i++)
		if (fonts[i].size == size || !fonts[i].size)
			f = &fonts[i];
	if (!f)
		return NULL;
	if (f->size == size)
		return f->loaded ? f : NULL;
	f->size = size;
	char path[64];
	void *buf;
	snprintf(path, sizeof path, "fonts/fontImage_%d.dat", size);
	int len = FS_ReadFile(path, &buf);
	if (len < 256 * 80 + 8) {
		if (len >= 0)
			FS_FreeFile(buf);
		Com_Printf("R_DrawText: no font %s\n", path);
		return NULL;
	}
	for (int i = 0; i < 256; i++) {
		memcpy(&f->glyphs[i], (uint8_t *)buf + i * 80, 80);
		f->glyphs[i].material[31] = 0;
	}
	memcpy(&f->glyph_scale, (uint8_t *)buf + 256 * 80, 4);
	memcpy(&f->line_height, (uint8_t *)buf + 256 * 80 + 4, 4);
	FS_FreeFile(buf);
	f->loaded = 1;
	return f;
}

static const float color_codes[8][3] = {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}, {1, 1, 0}, {0, 0, 1}, {0, 1, 1}, {1, 0, 1}, {1, 1, 1}};

float R_DrawTextCursor(float x, float y, int size, float scale, const float rgba[4], const char *text, int style,
		       float cell, int cursor_pos, int cursor_char, int max_chars)
{
	const font_t *f = font(size);
	if (!f || !text)
		return 0;
	float s = scale * f->glyph_scale, start = x, color[4] = {1, 1, 1, 1}, black[4] = {0, 0, 0, 1}, ofs = 0;
	if (rgba)
		memcpy(color, rgba, sizeof color);
	black[3] = color[3];
	float current[4];
	memcpy(current, color, sizeof current);
	static Uint64 blink_start;
	if (cursor_pos >= 0 && !blink_start)
		blink_start = SDL_GetTicks();
	int blink_on = cursor_pos >= 0 && (int)(SDL_GetTicks() - blink_start) >> 8 & 1, n = 0;
	const glyph_t *cg = &f->glyphs[cursor_char & 255];
	int len = (int)strlen(text);
	if (max_chars > 0 && max_chars < len)
		len = max_chars;
	for (const unsigned char *c = (const unsigned char *)text; *c && c < (const unsigned char *)text + len; c++) {
		if (*c == '^' && c[1] >= '0' && c[1] <= '7') {
			int k = c[1] & 7;
			if (k == 7)
				memcpy(current, color, sizeof current);
			else
				memcpy(current, color_codes[k], sizeof color_codes[k]);
			c++;
			continue;
		}
		if (*c == '\n') {
			x = start;
			y += scale * f->line_height;
			continue;
		}
		if (*c == '\r')
			continue;
		const glyph_t *g = &f->glyphs[*c];
		// a fixed cell centers the glyph in it (the backend's fixed width argument)
		ofs = g->pitch * s + (cell > 0 ? (cell - g->xskip * s) * 0.5f : 0);
		float gx = x + ofs, gy = y - g->bottom * s, gw = g->image_w * s, gh = g->image_h * s;
		if (g->image_w && g->image_h) {
			if (style == 3 || style == 6) {
				float d = style == 6 ? 2 : 1;
				R_DrawStretchPic(gx + d, gy + d, gw, gh, g->s, g->t, g->s2, g->t2, g->material, black);
			}
			R_DrawStretchPic(gx, gy, gw, gh, g->s, g->t, g->s2, g->t2, g->material, current);
		}
		if (blink_on && n == cursor_pos)
			R_DrawStretchPic(gx, y - cg->bottom * s, cg->image_w * s, cg->image_h * s, cg->s, cg->t, cg->s2, cg->t2,
					 cg->material, current);
		n++;
		x += cell > 0 ? cell : g->xskip * s;
	}
	// past the end: at the pen plus the last glyph's offset (as the original)
	if (blink_on && n == cursor_pos)
		R_DrawStretchPic(x + ofs, y - cg->bottom * s, cg->image_w * s, cg->image_h * s, cg->s, cg->t, cg->s2, cg->t2,
				 cg->material, current);
	return x - start;
}

float R_DrawTextCell(float x, float y, int size, float scale, const float rgba[4], const char *text, int style, float cell)
{
	return R_DrawTextCursor(x, y, size, scale, rgba, text, style, cell, -1, 0, 0);
}

float R_DrawText(float x, float y, int size, float scale, const float rgba[4], const char *text, int style)
{
	return R_DrawTextCell(x, y, size, scale, rgba, text, style, 0);
}

float R_TextHeight(int size, float scale) // (0x4df540) the font's line height, truncated
{
	const font_t *f = font(size);
	return f ? (float)(int)(scale * f->line_height) : 0;
}

// (0x4df310) the widest line's glyph advances times the scale, truncated to whole units (_ftol)
float R_TextWidth(int size, float scale, const char *text)
{
	const font_t *f = font(size);
	float w = 0, max = 0, s = f ? scale * f->glyph_scale : 0;
	for (const unsigned char *c = (const unsigned char *)text; f && *c; c++) {
		if (*c == '\n') {
			w = 0;
			continue;
		}
		if (*c == '^' && c[1] >= '0' && c[1] <= '7') {
			c++;
			continue;
		}
		w += f->glyphs[*c].xskip;
		if (w > max)
			max = w;
	}
	return (float)(int)((double)max * s);
}
