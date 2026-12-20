// libcod1 engine: renderer (r_main.c) and the view (view.c)
#pragma once
#include "bsp.h"

int R_Init(void); // window + GPU device; 0 on failure
int R_Active(void);
int R_ScreenWidth(void); // pixels (640x480 before the first frame)
int R_ScreenHeight(void);
int R_LoadWorld(const char *map, const bsp_t *b); // keyed by map name: same name, no reload
void R_FreeWorld(void);
// the sun (r_sun.c): set up from a map's sky sun file and worldspawn sundirection; each frame its
// 2D pictures (the glare/blind cover, the flare) on the 640x480 screen stretched over the window
typedef struct {
	float x, y, w, h;
	const char *material;
	float rgba[4];
} sun_pic_t;
void R_SunClear(void);
void R_SunLoad(const bsp_t *b, const char *sunfile);
int R_SunPics(const float eye[3], const float angles[3], float fov_x, float fov_y, int w, int h, int now, sun_pic_t *out);
// screenshots: the next frame is read back; then its RGB rows top-down (the caller frees), NULL none
void R_RequestScreenShot(void);
uint8_t *R_TakeScreenShot(int *w, int *h);
void R_RenderView(const float origin[3], const float angles[3]);
void R_TakeSpeeds(double out[5]); // com_speeds since the last call: ms in the swapchain wait, model building, the rest; draws, pipeline binds
// fog from configstring 12 (G_setfog): "near far density r g b transition_ms"; density 1 =
// setCullFog (linear, far clip at far), else setExpFog. NULL or "" = none. Every frame, with the
// cgame's time (the transition)
void R_SetFog(const char *fogvars, int time);
float R_Noise4(float x, float y, float z, float t); // the original's value noise, -1..1
// m's deformVertexes on n vertices (their quads' indices idx, ni of them, base the first vertex's
// number) at the shader time (s)
struct material_s;
void R_ApplyDeforms(const struct material_s *m, bsp_vert_t *v, int n, uint32_t *idx, int ni, uint32_t base, float time);
// r_dlightQuality 1's tangent per vertex of b (num_verts of them, zeroed by the caller), each soup's own
void R_SoupTangents(const bsp_t *b, float (*tan)[3]);
int R_FrameFog(float out[3]); // this frame's fog: start, end, density; returns its mode (0 none, 1 linear, 2 exp)
// entities for the next R_RenderView (cleared by it): an inline BSP model (doors, script_brushmodels)
void R_AddBrushModel(int model, const float origin[3], const float angles[3]);
// an xmodel (name with or without "xmodel/") placed by origin + axis (forward, left, up), lit at its origin
void R_AddModel(const char *name, const float origin[3], const float axis[3][3]);
// an entity's model in its base pose; its tags asked for (R_EntityTag) are recorded (bolted effects)
// loads models and their images ahead of their first draw (the images decoded on worker threads);
// how many loaded
int R_RegisterModels(const char *const *names, int n);
void R_AddEntityModel(int ent, const char *name, const float origin[3], const float axis[3][3]);
void R_AddScaledModel(const char *name, const float origin[3], const float axis[3][3], float scale);
// effects and marks: a convex polygon (triangle fan) in world space with per-vertex colors, drawn
// after the models in call order; lightmap: a page for $lightmap stages (marks), -1 none;
// depth_hack: with the first-person weapon
#include <stdint.h>
typedef struct {
	float xyz[3], st[2], lm[2];
	uint8_t rgba[4];
} poly_vert_t;
void R_AddPoly(const char *material, int n, const poly_vert_t *v, int lightmap, int depth_hack);
void R_AddPolyUsage(const char *material, int usage, int n, const poly_vert_t *v, int lightmap, int depth_hack); // usage: MAT_* for an implicit material
// a dynamic light for the next R_RenderView (RE_AddLightToScene 0x4e9b00; up to 32, intensity is
// the radius): lights the world and brush entities' surfaces
void R_AddLight(const float origin[3], float intensity, float red, float green, float blue);
// the world's surfaces under a mark (R_MarkFragments, renderer syscall 0x2b): within radius of origin
// across axis[1] and axis[2], near the plane of axis[0] (the surface normal), facing it; nomarks and
// noimpact surfaces left out. Fragments (convex, up to 10 points) go to pts with xyz and lm set;
// returns their count with first/count/lightmap in frags
typedef struct {
	int first, count, lightmap;
} mark_frag_t;
int R_MarkFragments(const float origin[3], const float axis[3][3], float radius, poly_vert_t *pts, int max_pts,
		    mark_frag_t *frags, int max_frags);
// models sharing one skeleton (models[i] hangs from bone tags[i], or "" by bone names), posed by
// the client's side of an anim tree (NULL: the base pose; kept until the frame is drawn), then the
// controllers; lit at lighting_origin. first_person: drawn over the scene (own depth, near plane 0.1)
struct dobj_ctrl_s;
struct xanim_tree_s;
void R_AddDObj(const char *const *models, const char *const *tags, int n, const struct xanim_tree_s *tree,
	       const struct dobj_ctrl_s *ctrls, int nctrl, const float origin[3], const float axis[3][3],
	       const float lighting_origin[3], int first_person, int ent);
// where entity ent's tag_flash was in last frame's pose (first_person: on the view weapon); 0: none
int R_TagFlash(int ent, int first_person, float out[3]);
// where entity ent's tag was (origin, its axis; axis may be NULL) in last frame's pose; a tag
// asked for the first time is recorded from the next frame on. 0: none
int R_EntityTag(int ent, int first_person, const char *tag, float origin[3], float axis[3][3]);
// a picture on the 640x480 virtual screen (fit into the middle 4:3 of the window), drawn over
// the scene in call order; material: a 2D material or image name; rgba NULL = white
void R_DrawStretchPic(float x, float y, float w, float h, float s1, float t1, float s2, float t2, const char *material,
		      const float rgba[4]);
// 1: later 2D stretches the 640x480 virtual screen over the whole window like the original's
// SCR_AdjustFrom640 (the console), 0: back to the centered 4:3
void R_Set2DFullscreen(int on);
// the in-game HUD on a wide window: later 2D keeps to a side (0 left, 1 centered, 2 right) instead
// of the centered 4:3, and pictures spanning the 640 width stretch over the window; -1: off (menus)
void R_Set2DAnchor(int anchor);
// the side for a HUD piece at x..x + w on the 640 layout (by where it sits: near an edge or in a
// side third, like the loader's); 1 with cg_hudAnchor 0
int R_HudAnchor(float x, float w);
// text with fonts/fontImage_<size>.dat at scale (x, y: the baseline's left end, virtual
// coordinates), ^0..^7 color codes, style 3/6 shadowed; returns the width drawn
// a picture with any four corners (clockwise from the top left on screen) and their texture coordinates
void R_DrawQuadPic(const float pts[4][2], const float uv[4][2], const char *material, const float rgba[4]);
float R_DrawText(float x, float y, int size, float scale, const float rgba[4], const char *text, int style);
float R_TextWidth(int size, float scale, const char *text);
float R_TextHeight(int size, float scale); // (int)(scale * the font's line height), like the exe's
// the same in fixed cells of `cell` units, each glyph centered in its cell
float R_DrawTextCell(float x, float y, int size, float scale, const float rgba[4], const char *text, int style, float cell);
// the same with the font's glyph `cursor_char` blinking (256 ms on/off) at character cursor_pos
// (RB 0x4d7d60); max_chars > 0 limits the text
float R_DrawTextCursor(float x, float y, int size, float scale, const float rgba[4], const char *text, int style,
		       float cell, int cursor_pos, int cursor_char, int max_chars);
void R_AnglesToAxis(const float angles[3], float axis[3][3]); // degrees: pitch yaw roll
#define CS_FOGVARS 12
#define CS_MODELS 268 // model n (1..255) at CS_MODELS + n (cgame 0x30020da0)
void R_ViewMatrix(float m[16], const float origin[3], const float angles[3], float fov_y, float aspect);

void View_Init(void);
int View_Input(void); // this frame's input events, before the client builds its command; 0 when the window was closed
int View_Frame(int msec);
int View_FreeCamera(void); // viewmap's map shown outside a game (no main menu over it)
void R_SetFov(float fov_x); // the next views' horizontal fov at 4:3; 0: cg_fov
// shell shock, for the next R_RenderView: the saved screen over the scene (before the 2D) faded by
// its age over ms; then the scene saved
void R_BlendSavedScreen(int ms);
void R_SaveScreen(void);
