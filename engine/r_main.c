// libcod1 engine: the renderer on SDL3's GPU API (Vulkan for now: shaders are SPIR-V; Metal/D3D12
// need their shader formats added to the build). Draws the world BSP with its materials
// (r_shader.c): surfaces batched per (material, lightmap), drawn in the materials' sort order,
// one pass per stage, the sky box first. The scene goes to an 8-bit target that is brightened
// on the way to the screen like the original's overbright gamma ramp.
#include "renderer.h"
#include "bsp.h"
#include "common.h"
#include "image.h"
#include "r_light.h"
#include "r_shader.h"
#include "r_cells.h"
#include "dobj.h"
#include "xmodel.h"
#include "q_math.h"
#include <SDL3/SDL.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

static const uint32_t stage_vert[] =
#include "stage.vert.inc"
	;
static const uint32_t stage_frag[] =
#include "stage.frag.inc"
	;
static const uint32_t stage_opaque_frag[] = // stage.frag with -DNO_DISCARD
#include "stage_opaque.frag.inc"
	;
static const uint32_t dlight_vert[] = // stage.vert with -DDLIGHT
#include "dlight.vert.inc"
	;
static const uint32_t dlight_frag[] =
#include "dlight.frag.inc"
	;
static const uint32_t water_frag[] =
#include "water.frag.inc"
	;
static const uint32_t model_vert[] =
#include "model.vert.inc"
	;
static const uint32_t present_vert[] =
#include "present.vert.inc"
	;
static const uint32_t present_frag[] =
#include "present.frag.inc"
	;

#define SCENE_FORMAT SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM
#define MAX_DLIGHTS 32
enum { DL_NONE, DL_STAGE, DL_FALLBACK, DL_PER_LIGHT };

typedef struct {
	const material_t *mat;
	int lightmap; // page, or -1 for none
	int model;
	uint32_t first_index, num_indices;
	int dlight; // dynamic lights: DL_NONE, DL_STAGE, DL_FALLBACK, DL_PER_LIGHT
	float mins[3], maxs[3];
	int first_piece, num_pieces; // the world's batches: their pieces (r.pieces), drawn indirect by frustum and LOD
	uint32_t first_cmd, num_cmds; // this frame's indirect draws
	int inst_batch; // static model surfaces (not merged with the world's)
	int group, first_member, num_members; // a merged material group: its array (r.groups), the batches it holds (r.members)
} batch_t;

typedef struct {
	char name[64];
	int nomip, reduce; // reduce: the texture quality levels it was loaded with
	SDL_GPUTexture *tex;
	int width, height, format, levels; // 0 width: missing
} texture_t;

typedef struct {
	uint32_t key;
	SDL_GPUGraphicsPipeline *pipe;
} pipeline_t;

typedef struct {
	char name[64];
	xmodel_t *model;
} model_cache_t;

typedef struct { // vertices and indices rebuilt every frame
	SDL_GPUBuffer *vbuf, *ibuf;
	SDL_GPUTransferBuffer *tb;
	uint32_t vcap, icap; // bytes
} dynbuf_t;

// uniforms, std140
typedef struct {
	int32_t mode[4];
	float pre_s[4], pre_t[4], turb[4], post_s[4], post_t[4], vec_s[4], vec_t[4];
} ubundle_t;
typedef struct {
	float color[4];
	int32_t mode[4];
	float fog_color[4]; // w unused
	float fog[4];       // x: 0 none, 1 linear, 2 exp; y start, z end, w density
	int32_t env[4];     // texEnvCombine: bundle 1's rgb, alpha, bundle 2's (r_shader.h)
	float env_const[2][4]; // bundles 1 and 2's constant colors
} ustage_t;
typedef struct {
	float m[16], origin[4], forward[4];
} uview_t;

static struct {
	char fogvars[128];
	struct fog_s {
		int mode; // 0 none, 1 linear (setCullFog), 2 exp
		float start, end, density, color[3];
	} fog, fog_from, fog_to; // this frame's; a transition's ends
	int fog_t0, fog_t1, fog_faded; // the transition's times; faded: one ran since the map loaded
	SDL_Window *window;
	SDL_GPUDevice *dev;
	SDL_GPUShader *stage_vs, *stage_fs, *stage_opaque_fs, *model_vs, *dlight_vs, *dlight_fs, *water_fs;
	struct { // waterMap stages' normal maps (r_water.c), updated only in frames that draw them
		water_t *w;
		SDL_GPUTexture *tex;
		SDL_GPUTransferBuffer *tb;
		int time, seen; // the time its image is for; drawn last frame (updated before this one's passes)
	} waters[16];
	int num_waters;
	float eye[3]; // this frame's view origin (the water's reflections)
	SDL_GPUGraphicsPipeline *present, *screen_blend;
	SDL_GPUTexture *saved; // the shell shock's saved screen (RB_SaveScreen, render command 9)
	int saved_time, saved_valid, blend_ms, save_screen; // the last two: this frame's requests
	pipeline_t pipes[256];
	int num_pipes;
	SDL_GPUSampler *samplers[4]; // by clamp s | clamp t << 1
	SDL_GPUTextureFormat depth_format;
	SDL_GPUTexture *depth, *scene;
	uint32_t width, height;
	SDL_GPUTexture *white, *missing, *dlight_image;
	struct {
		float origin[3], radius, color[3];
	} dlights[MAX_DLIGHTS]; // this frame's dynamic lights (RE_AddLightToScene)
	int num_dlights;
	texture_t *textures;
	int num_textures, tex_gen; // tex_gen: bumped when the textures go (bundles' cached ones are stale)
	// the world
	char map[64];
	SDL_GPUBuffer *vbuf, *ibuf, *tbuf; // tbuf: each vertex's tangent (r_dlightQuality 1)
	SDL_GPUTexture *lightmap_array, *white_array; // the map's lightmap pages as layers; a 1x1 white one without a map
	int num_lightmaps;
	batch_t *batches;
	int num_batches;
	int *model_batches; // model m's batches: [model_batches[m], model_batches[m + 1]); 0 = the world
	int num_models;
	struct {
		int model;
		float origin[3], angles[3];
	} ents[256]; // this frame's brush entities
	int num_ents;
	struct {
		xmodel_t *model;
		float origin[3], axis[3][3], scale;
		int ent; // -1: none (effects' models)
	} ments[512]; // this frame's xmodel entities (and effects' models)
	int num_ments;
	model_cache_t *xmodels; // the entities' models, kept with the world
	int num_xmodels;
	nametab_t xmodel_names; // xmodels by name: the model, or &r.no_model for a failed load
	namecache_t xmodel_recent;
	xmodel_t no_model;
	struct gmodel_s { // an entity model on the GPU (skinned by model.vert): every LOD's surfaces
		const xmodel_t *model;
		SDL_GPUBuffer *vbuf, *ibuf;
		int num_surfs, lod_first[XMODEL_LODS + 1]; // LOD l: surfs lod_first[l] .. lod_first[l + 1]
		struct {
			const material_t *mat; // NULL: not drawn
			uint32_t first, count;
			SDL_GPUTexture *group; // several images: their array (the layer per vertex)
		} *surfs;
	} *gmodels;
	int num_gmodels;
	float (*palette)[4]; // this frame's bone poses: q, t per bone
	int num_palette, cap_palette;
	struct storage { // a per-frame storage buffer for model.vert
		SDL_GPUBuffer *buf;
		SDL_GPUTransferBuffer *tb;
		uint32_t cap;
	} palette_st, ents_st, inst_st;
	void *ent_data; // this frame's entities for ents_st (uentity_t)
	int *inst; // the draws' instances: entity numbers
	int cap_ent_data, cap_inst;
	struct uentity_s *uents; // this frame's model entities' uniforms
	int num_uents, cap_uents;
	struct mdraw_s { // a model surface to draw
		const material_t *mat;
		const struct gmodel_s *gm;
		int surf, uent, first_person;
		int first_inst, num_inst; // the run of equal surfaces drawn instanced from this one (0: in one before)
	} *mdraws;
	int num_mdraws, cap_mdraws;
	struct {
		const xmodel_t *models[DOBJ_MODELS];
		char tags[DOBJ_MODELS][32];
		int num_models;
		const xanim_tree_t *tree;
		float origin[3], axis[3][3], lighting_origin[3];
		dobj_ctrl_t ctrls[16];
		int num_ctrls, first_person, ent;
	} dobjs[64]; // this frame's animated entities
	struct skeleton { // built skeletons by their models and tags, kept with the world's models
		const xmodel_t *models[DOBJ_MODELS];
		char tags[DOBJ_MODELS][32];
		int num_models;
		dobj_t *d;
	} *skeletons;
	int num_skeletons;
	int world_gen; // bumped by each R_LoadWorld
	SDL_GPUTexture **groups; // the material groups' texture arrays (merge_groups)
	int num_groups;
	batch_t *members; // the batches merged into each group's (their own ranges: dynamic lights)
	int num_members;
	struct static_inst { // the map's static models (misc_model), LOD and frustum picked each frame
		float origin[3], center[3], radius, scale, lod_dist[XMODEL_LODS];
		int num_lods, lod; // lod: this frame's, -1 not drawn
		int cells[8], num_cells; // the cells its box touches (R_FilterModelsIntoCells)
	} *statics;
	int num_statics;
	struct piece { // a world surface (or a static model's, inst >= 0) in the index buffer, culled each frame
		uint32_t first, count;
		int inst, lod, soup; // soup: + 1, 0 none
		float mins[3], maxs[3];
	} *pieces;
	int num_pieces;
	uint8_t *surf_vis, *cell_vis; // this frame's portal walk (r_cells.c)
	int *sky_soups, num_sky_soups; // the world's sky surfaces
	SDL_GPUIndexedIndirectDrawCommand *cmds;
	int num_cmds, cap_cmds;
	dynbuf_t indirect;
	int num_dobjs;
	struct {
		int ent, first_person, name;
		float origin[3], axis[3][3];
	} tags[256]; // the posed entities' tags of tag_names, from the last frame (effects, fire sounds)
	int num_tags;
	char tag_names[16][32]; // tags asked for (R_EntityTag): recorded from the next frame
	int num_tag_names;
	struct {
		const material_t *mat;
		int first, n, lightmap, depth_hack;
	} polys[8192]; // this frame's effects and marks: triangle fans in poly_verts
	int num_polys, num_poly_verts;
	bsp_vert_t poly_verts[32768];
	struct {
		const char *ptr; // the caller's string (effect templates keep theirs), checked by name
		char name[64];
		const material_t *mat;
		int usage;
	} poly_mats[256];
	int num_poly_mats;
	dynbuf_t dynfx; // the polys
	struct mark_soup_s {
		float mins[3], maxs[3];
		int first, count, lightmap; // triangles in mark_tris
	} *mark_soups; // the world's surfaces marks may go on
	int num_mark_soups;
	struct mark_tri_s {
		float xyz[3][3], lm[3][2], normal[3];
	} *mark_tris;
	dynbuf_t dyn; // the entity models' triangles, rebuilt every frame
	dynbuf_t dyn2d; // this frame's 2D
	struct {
		const material_t *mat;
		float pts[4][2], uv[4][2]; // corners in 640x480 virtual coordinates
		uint8_t rgba[4];
		int full; // stretched over the whole window (the original's 640x480 mapping)
		int anchor; // 0 the window's left edge, 1 centered, 2 its right edge
	} pics[8192];
	int num_pics, drawing_2d, pics_full, pics_anchor; // pics_anchor: R_Set2DAnchor's + 1, 0 off
	SDL_GPUTexture *sky[6]; // rt bk lf ft up dn, NULL: no sky box
	SDL_GPUTexture *sky_array; // the faces that match the first in size and format as layers: one draw
	int sky_order[6], sky_layers; // the faces in the index buffer: the array's first
	SDL_GPUBuffer *sky_vbuf, *sky_ibuf;
	// pending uploads
	SDL_GPUCommandBuffer *upload_cmd;
	SDL_GPUCopyPass *copy;
	SDL_GPUTexture *mips_todo[4096];
	int num_mips_todo;
	size_t upload_bytes;
	// one mapped staging buffer that uploads are carved from; their copies are encoded when it is
	// unmapped (SDL: no upload from a mapped transfer buffer), at a flush or when it is full
	SDL_GPUTransferBuffer *stage;
	uint8_t *stage_map;
	Uint32 stage_size, stage_used;
	struct pending_upload {
		Uint32 offset, is_texture;
		SDL_GPUBufferRegion buf;
		SDL_GPUTextureRegion tex;
	} *pending;
	int num_pending, max_pending;
} r;

static void stage_submit(void)
{
	if (!r.stage_map)
		return;
	SDL_UnmapGPUTransferBuffer(r.dev, r.stage);
	if (!r.upload_cmd) {
		r.upload_cmd = SDL_AcquireGPUCommandBuffer(r.dev);
		r.copy = SDL_BeginGPUCopyPass(r.upload_cmd);
	}
	for (int i = 0; i < r.num_pending; i++) {
		const struct pending_upload *p = &r.pending[i];
		if (p->is_texture)
			SDL_UploadToGPUTexture(r.copy, &(SDL_GPUTextureTransferInfo){.transfer_buffer = r.stage, .offset = p->offset},
					       &p->tex, false);
		else
			SDL_UploadToGPUBuffer(r.copy, &(SDL_GPUTransferBufferLocation){.transfer_buffer = r.stage, .offset = p->offset},
					      &p->buf, false);
	}
	r.stage_map = NULL, r.stage_used = 0, r.num_pending = 0; // kept: mapped again with cycling
}

static void flush_uploads(void)
{
	stage_submit();
	if (!r.upload_cmd)
		return;
	SDL_EndGPUCopyPass(r.copy);
	for (int i = 0; i < r.num_mips_todo; i++)
		SDL_GenerateMipmapsForGPUTexture(r.upload_cmd, r.mips_todo[i]);
	SDL_SubmitGPUCommandBuffer(r.upload_cmd);
	SDL_WaitForGPUIdle(r.dev);
	r.upload_cmd = NULL;
	r.num_mips_todo = 0;
	r.upload_bytes = 0;
}

// size bytes of staging to fill now (at *offset), then handed to upload_buffer/upload_texture
static void *upload_begin(size_t size, Uint32 *offset)
{
	if (r.upload_bytes + size > 64 << 20 || r.num_mips_todo == (int)(sizeof r.mips_todo / sizeof *r.mips_todo))
		flush_uploads(); // ponytail: bounded staging, flushes synchronously (load time only)
	Uint32 at = (r.stage_used + 15) & ~15u; // texel blocks and 4-byte copies
	if (r.stage_map && at + size > r.stage_size)
		stage_submit(), at = 0;
	if (!r.stage || size > r.stage_size) { // released once its last copies ran
		SDL_ReleaseGPUTransferBuffer(r.dev, r.stage);
		r.stage_size = size > 16 << 20 ? (Uint32)size : 16 << 20;
		r.stage = SDL_CreateGPUTransferBuffer(r.dev, &(SDL_GPUTransferBufferCreateInfo){
								     .usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD, .size = r.stage_size});
	}
	if (!r.stage_map) // cycled: a fresh backing if the GPU still reads the last one
		r.stage_map = SDL_MapGPUTransferBuffer(r.dev, r.stage, true), at = 0;
	r.upload_bytes += size;
	r.stage_used = at + (Uint32)size;
	*offset = at;
	return r.stage_map + at;
}

static struct pending_upload *upload_pending(Uint32 offset)
{
	if (r.num_pending == r.max_pending)
		r.max_pending = r.max_pending ? r.max_pending * 2 : 256,
		r.pending = realloc(r.pending, r.max_pending * sizeof *r.pending);
	struct pending_upload *p = &r.pending[r.num_pending++];
	memset(p, 0, sizeof *p);
	p->offset = offset;
	return p;
}

static void upload_buffer(Uint32 offset, SDL_GPUBufferRegion region) { upload_pending(offset)->buf = region; }
static void upload_texture(Uint32 offset, SDL_GPUTextureRegion region)
{
	struct pending_upload *p = upload_pending(offset);
	p->is_texture = 1, p->tex = region;
}

static SDL_GPUBuffer *create_buffer(SDL_GPUBufferUsageFlags usage, const void *data, size_t size)
{
	SDL_GPUBuffer *b = SDL_CreateGPUBuffer(r.dev, &(SDL_GPUBufferCreateInfo){.usage = usage, .size = size});
	Uint32 off;
	memcpy(upload_begin(size, &off), data, size);
	upload_buffer(off, (SDL_GPUBufferRegion){.buffer = b, .size = size});
	return b;
}

static const SDL_GPUTextureFormat formats[] = {SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, SDL_GPU_TEXTUREFORMAT_BC1_RGBA_UNORM,
					       SDL_GPU_TEXTUREFORMAT_BC2_RGBA_UNORM, SDL_GPU_TEXTUREFORMAT_BC3_RGBA_UNORM}; // by image format

static SDL_GPUTexture *create_texture(const image_t *im, int nomip)
{
	int gen_mips = !nomip && im->format == IMG_RGBA8 && (im->width > 1 || im->height > 1);
	int levels = nomip ? 1 : im->levels;
	if (gen_mips) // full chain
		for (int s = im->width > im->height ? im->width : im->height; s > 1; s >>= 1)
			levels++;
	SDL_GPUTexture *t = SDL_CreateGPUTexture(
		r.dev, &(SDL_GPUTextureCreateInfo){.type = SDL_GPU_TEXTURETYPE_2D,
						   .format = formats[im->format],
						   .usage = SDL_GPU_TEXTUREUSAGE_SAMPLER |
							    (gen_mips ? SDL_GPU_TEXTUREUSAGE_COLOR_TARGET : 0),
						   .width = im->width,
						   .height = im->height,
						   .layer_count_or_depth = 1,
						   .num_levels = levels});
	if (!t) {
		Com_Printf("R: texture %dx%d: %s\n", im->width, im->height, SDL_GetError());
		return NULL;
	}
	const uint8_t *src = im->data;
	for (int l = 0; l < (nomip ? 1 : im->levels); l++) {
		int size = Image_LevelSize(im, l), w = im->width >> l, h = im->height >> l;
		Uint32 off;
		memcpy(upload_begin(size, &off), src, size);
		upload_texture(off, (SDL_GPUTextureRegion){.texture = t, .mip_level = l, .w = w ? w : 1, .h = h ? h : 1, .d = 1});
		src += size;
	}
	if (gen_mips)
		r.mips_todo[r.num_mips_todo++] = t;
	return t;
}

// RGB pages as the layers of one array texture with mips (sampled by stage.frag: one batch over
// every page)
static SDL_GPUTexture *lightmap_array(const uint8_t *rgb, int size, int pages)
{
	int levels = 1;
	for (int s = size; s > 1; s >>= 1)
		levels++;
	SDL_GPUTexture *t = SDL_CreateGPUTexture(
		r.dev, &(SDL_GPUTextureCreateInfo){.type = SDL_GPU_TEXTURETYPE_2D_ARRAY,
						   .format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
						   .usage = SDL_GPU_TEXTUREUSAGE_SAMPLER | SDL_GPU_TEXTUREUSAGE_COLOR_TARGET,
						   .width = (Uint32)size,
						   .height = (Uint32)size,
						   .layer_count_or_depth = (Uint32)pages,
						   .num_levels = (Uint32)levels});
	if (!t) {
		Com_Printf("R: lightmaps %dx%dx%d: %s\n", size, size, pages, SDL_GetError());
		return NULL;
	}
	for (int i = 0; i < pages; i++) {
		Uint32 off;
		uint8_t *p = upload_begin((size_t)size * size * 4, &off);
		const uint8_t *src = rgb + (size_t)i * size * size * 3;
		for (int k = 0; k < size * size; k++)
			memcpy(p + k * 4, src + k * 3, 3), p[k * 4 + 3] = 255;
		upload_texture(off, (SDL_GPUTextureRegion){.texture = t, .layer = (Uint32)i, .w = (Uint32)size, .h = (Uint32)size, .d = 1});
	}
	if (levels > 1)
		r.mips_todo[r.num_mips_todo++] = t;
	return t;
}

static SDL_GPUTexture *solid_texture(uint32_t rgba)
{
	image_t im = {.width = 1, .height = 1, .format = IMG_RGBA8, .levels = 1, .data = (uint8_t *)&rgba};
	return create_texture(&im, 1);
}

// the dynamic lights' blob, 64x64 (R_CreateDlightImage 0x4f0150): 255 within r_dlightRadius of
// the middle (1 = the edge), falling off as 1 / (d^2 + r_dlightShift^2) to 0 at the edge. The x87
// keeps all but K (stored as a float) in doubles; _ftol truncates
static SDL_GPUTexture *dlight_image(void)
{
	float rad = Cvar_Get("r_dlightRadius", "0.1124278", 0)->value, shift = Cvar_Get("r_dlightShift", "0.3162278", 0)->value;
	double s2 = (double)shift * shift, a = 1 / (s2 + 1);
	float k = (float)(255 / (1 / ((double)rad * rad + s2) - a));
	double c = a * k;
	static uint8_t px[64 * 64 * 4];
	for (int x = 0; x < 64; x++)
		for (int y = 0; y < 64; y++) {
			double dx = 31.5 - x, dy = 31.5 - y;
			int v = (int)(k / ((dx * dx + dy * dy) * (double)(1 / 992.25f) + s2) - c);
			uint8_t *p = px + (y * 64 + x) * 4;
			p[0] = p[1] = p[2] = (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
			p[3] = 255;
		}
	image_t im = {.width = 64, .height = 64, .format = IMG_RGBA8, .levels = 1, .data = px};
	return create_texture(&im, 1);
}

static const texture_t *texture_record(SDL_GPUTexture *t)
{
	for (int i = 0; i < r.num_textures; i++)
		if (r.textures[i].tex == t)
			return &r.textures[i];
	return NULL;
}

// n loaded images of one size, format and mip count as the layers of a new array (copied on the
// GPU, every mip), NULL when they differ
static SDL_GPUTexture *texture_array(SDL_GPUTexture *const *tex, int n)
{
	const texture_t *t0 = texture_record(tex[0]);
	for (int i = 0; i < n; i++) {
		const texture_t *t = texture_record(tex[i]);
		if (!t || !t0->width || t->width != t0->width || t->height != t0->height || t->format != t0->format || t->levels != t0->levels)
			return NULL;
	}
	SDL_GPUTexture *a = SDL_CreateGPUTexture(r.dev, &(SDL_GPUTextureCreateInfo){.type = SDL_GPU_TEXTURETYPE_2D_ARRAY,
										    .format = formats[t0->format],
										    .usage = SDL_GPU_TEXTUREUSAGE_SAMPLER,
										    .width = (Uint32)t0->width,
										    .height = (Uint32)t0->height,
										    .layer_count_or_depth = (Uint32)n,
										    .num_levels = (Uint32)t0->levels});
	if (!a)
		return NULL;
	flush_uploads(); // the images and their mips are there
	SDL_GPUCommandBuffer *cmd = SDL_AcquireGPUCommandBuffer(r.dev);
	SDL_GPUCopyPass *copy = SDL_BeginGPUCopyPass(cmd);
	for (int l = 0; l < n; l++)
		for (int mip = 0; mip < t0->levels; mip++) {
			Uint32 w = (Uint32)t0->width >> mip, h = (Uint32)t0->height >> mip;
			SDL_CopyGPUTextureToTexture(copy, &(SDL_GPUTextureLocation){.texture = tex[l], .mip_level = (Uint32)mip},
						    &(SDL_GPUTextureLocation){.texture = a, .mip_level = (Uint32)mip, .layer = (Uint32)l},
						    w ? w : 1, h ? h : 1, 1, false);
		}
	SDL_EndGPUCopyPass(copy);
	SDL_SubmitGPUCommandBuffer(cmd);
	return a;
}

static int image_reduce(int picmip)
{
	static cvar_t *quality[3];
	if (!quality[1]) // latched: a change takes a vid_restart (R_Register 0x4b3300)
		quality[1] = Cvar_Get("r_picmip", "1", CVAR_ARCHIVE | CVAR_LATCH),
		quality[2] = Cvar_Get("r_picmip2", "2", CVAR_ARCHIVE | CVAR_LATCH);
	return picmip > 0 && picmip < 3 ? quality[picmip]->integer : 0;
}

static texture_t *find_texture(const char *name, int nomip, int reduce)
{
	for (int i = 0; i < r.num_textures; i++) // ponytail: linear, a hash when it shows in load times
		if (r.textures[i].nomip == nomip && r.textures[i].reduce == reduce && !strcmp(r.textures[i].name, name))
			return &r.textures[i];
	return NULL;
}

// images decoded ahead on worker threads (file read, inflate, dds/tga/jpg decode, picmip) for a
// load's batch: queue_image them, predecode, then image_texture takes them in its usual order (the
// GPU side stays on this thread); predecode_done drops what was left
static struct predecoded {
	char name[64];
	int reduce, ok;
	image_t im;
} *pre;
static int num_pre;

// job(0..n-1) on up to 8 worker threads and this one; back when all are done
static void (*par_job)(int);
static int par_n;
static SDL_AtomicInt par_next;

static int SDLCALL par_worker(void *unused)
{
	(void)unused;
	for (int i; (i = SDL_AddAtomicInt(&par_next, 1)) < par_n;)
		par_job(i);
	return 0;
}

static void parallel(void (*job)(int), int n)
{
	SDL_Thread *t[8];
	int nt = SDL_GetNumLogicalCPUCores() - 1;
	nt = nt < 0 ? 0 : nt > 8 ? 8 : nt > n - 1 ? n - 1 : nt;
	par_job = job, par_n = n;
	SDL_SetAtomicInt(&par_next, 0);
	for (int i = 0; i < nt; i++)
		t[i] = SDL_CreateThread(par_worker, "load", NULL);
	par_worker(NULL);
	for (int i = 0; i < nt; i++)
		SDL_WaitThread(t[i], NULL); // a NULL one (not created) is skipped
}

static void queue_image(const char *name, int nomip, int picmip)
{
	int reduce = image_reduce(picmip);
	if (find_texture(name, nomip, reduce))
		return;
	for (int i = 0; i < num_pre; i++) // ponytail: linear, a few hundred per load
		if (pre[i].reduce == reduce && !strcmp(pre[i].name, name))
			return;
	pre = realloc(pre, (num_pre + 1) * sizeof *pre);
	pre[num_pre] = (struct predecoded){.reduce = reduce};
	SDL_strlcpy(pre[num_pre++].name, name, sizeof pre->name);
}

static void decode_job(int i)
{
	if ((pre[i].ok = Image_Load(pre[i].name, &pre[i].im)) && pre[i].reduce > 0)
		Image_Reduce(&pre[i].im, pre[i].reduce);
}

static void predecode(void) { parallel(decode_job, num_pre); }

static void predecode_done(void)
{
	for (int i = 0; i < num_pre; i++)
		Image_Free(&pre[i].im);
	free(pre);
	pre = NULL, num_pre = 0;
}

// an image by name, loaded once; the gray one when missing
static SDL_GPUTexture *image_texture(const char *name, int nomip, int picmip)
{
	int reduce = image_reduce(picmip);
	const texture_t *found = find_texture(name, nomip, reduce);
	if (found)
		return found->tex;
	image_t im = {0};
	SDL_GPUTexture *t = NULL;
	int dims[4] = {0}, ok = 0, i = 0;
	while (i < num_pre && (pre[i].reduce != reduce || strcmp(pre[i].name, name)))
		i++;
	if (i < num_pre) // decoded ahead: taken (another nomip of the name decodes again)
		ok = pre[i].ok, im = pre[i].im, pre[i].im = (image_t){0}, pre[i].ok = 0, pre[i].name[0] = 0;
	else if ((ok = Image_Load(name, &im)) && reduce > 0)
		Image_Reduce(&im, reduce);
	if (ok) {
		t = create_texture(&im, nomip);
		dims[0] = im.width, dims[1] = im.height, dims[2] = im.format, dims[3] = im.levels;
		Image_Free(&im);
	}
	if (!t)
		Com_DPrintf("R: no image %s\n", name);
	r.textures = realloc(r.textures, (r.num_textures + 1) * sizeof *r.textures);
	texture_t *e = &r.textures[r.num_textures++];
	SDL_strlcpy(e->name, name, sizeof e->name);
	e->nomip = nomip, e->reduce = reduce;
	e->tex = t ? t : r.missing;
	e->width = t ? dims[0] : 0, e->height = dims[1], e->format = dims[2], e->levels = nomip ? 1 : dims[3];
	if (t && !nomip && dims[2] == IMG_RGBA8 && (dims[0] > 1 || dims[1] > 1)) // create_texture's generated mips
		for (int s = dims[0] > dims[1] ? dims[0] : dims[1]; s > 1; s >>= 1)
			e->levels++;
	return e->tex;
}

static void free_textures(void)
{
	flush_uploads(); // no upload or mip generation left queued for a released texture
	for (int i = 0; i < r.num_textures; i++)
		if (r.textures[i].tex != r.missing)
			SDL_ReleaseGPUTexture(r.dev, r.textures[i].tex);
	free(r.textures);
	r.textures = NULL;
	r.num_textures = 0;
	r.tex_gen++;
}

static SDL_GPUShader *shader(const uint32_t *code, size_t size, SDL_GPUShaderStage stage, int samplers, int uniforms,
			    int storage_buffers)
{
	return SDL_CreateGPUShader(r.dev, &(SDL_GPUShaderCreateInfo){.code_size = size,
								    .code = (const uint8_t *)code,
								    .entrypoint = "main",
								    .format = SDL_GPU_SHADERFORMAT_SPIRV,
								    .stage = stage,
								    .num_samplers = samplers,
								    .num_storage_buffers = storage_buffers,
								    .num_uniform_buffers = uniforms});
}

// ---- pipelines: one per draw state

#define PK_DEPTH_WRITE (1 << 8)
#define PK_DEPTH_EQUAL (1 << 9)
#define PK_POLYGON_OFFSET (1 << 10)
#define PK_NO_DEPTH_TEST (1 << 11)
#define PK_CULL(c) ((c) << 12)
#define PK_SKINNED (1 << 14) // a model surface: model.vert with gvert_t
#define PK_DLIGHT (1 << 15) // a dynamic light pass: dlight.frag
#define PK_WATER (1 << 16) // a waterMap stage: water.frag
#define PK_DISCARD (1 << 17) // an alpha test: stage.frag; without, its NO_DISCARD build

// a model vertex for model.vert: each weight's bone and position in its space, the normal in the first's
typedef struct {
	float bone_pos[4][3], weight[4];
	uint8_t bone[4];
	float bone_normal[3], uv[2];
	float layer; // in its surface group's texture array
} gvert_t;

typedef struct { // model.vert's Entity uniform (std140)
	float origin[4], axis[3][4], ambient[4];
	struct {
		float pos[4], ambient[4], diffuse[4], spot[4], att[4];
	} lights[MAX_ENT_LIGHTS];
} uentity_t;
struct uentity_s {
	uentity_t u;
};

static double speeds[5]; // com_speeds: ms waiting (swapchain, submit), building the models, recording the draws; draws, pipeline binds

// set while a static-model batch draws: its commands in the indirect buffer instead of the range
static struct {
	SDL_GPUBuffer *buf;
	uint32_t first, count;
} indirect;

static uint32_t instances = 1; // set while a model surface draws all its instances

static void draw_indexed(SDL_GPURenderPass *pass, Uint32 n, Uint32 inst, Uint32 first, Sint32 vofs, Uint32 first_inst)
{
	inst *= instances;
	if (indirect.count) {
		speeds[3]++;
		SDL_DrawGPUIndexedPrimitivesIndirect(pass, indirect.buf, indirect.first * sizeof(SDL_GPUIndexedIndirectDrawCommand),
						     indirect.count);
		return;
	}
	speeds[3]++;
	SDL_DrawGPUIndexedPrimitives(pass, n, inst, first, vofs, first_inst);
}

// what is bound and pushed in the current render pass: a call with the same state is skipped
// (SDL's Vulkan backend writes a descriptor set for each)
static struct {
	SDL_GPUGraphicsPipeline *pipe;
	SDL_GPUTextureSamplerBinding tex[5];
	int num_tex;
	uint8_t vu[4][1024], fu[4][2048];
	uint32_t vu_size[4], fu_size[4];
} gs;

static void reset_gpu_state(void) { memset(&gs, 0, sizeof gs); }

static void bind_pipeline(SDL_GPURenderPass *pass, SDL_GPUGraphicsPipeline *p)
{
	if (gs.pipe == p)
		return;
	gs.pipe = p;
	speeds[4]++;
	SDL_BindGPUGraphicsPipeline(pass, p);
}

static void push_vertex_uniform(SDL_GPUCommandBuffer *cmd, Uint32 slot, const void *data, Uint32 size)
{
	if (size <= sizeof gs.vu[0]) {
		if (gs.vu_size[slot] == size && !memcmp(gs.vu[slot], data, size))
			return;
		memcpy(gs.vu[slot], data, size), gs.vu_size[slot] = size;
	} else
		gs.vu_size[slot] = 0;
	SDL_PushGPUVertexUniformData(cmd, slot, data, size);
}

static void push_fragment_uniform(SDL_GPUCommandBuffer *cmd, Uint32 slot, const void *data, Uint32 size)
{
	if (size <= sizeof gs.fu[0]) {
		if (gs.fu_size[slot] == size && !memcmp(gs.fu[slot], data, size))
			return;
		memcpy(gs.fu[slot], data, size), gs.fu_size[slot] = size;
	} else
		gs.fu_size[slot] = 0;
	SDL_PushGPUFragmentUniformData(cmd, slot, data, size);
}

static void bind_fragment_samplers(SDL_GPURenderPass *pass, const SDL_GPUTextureSamplerBinding *tex, Uint32 n)
{
	if (gs.num_tex == (int)n && !memcmp(gs.tex, tex, n * sizeof *tex))
		return;
	memcpy(gs.tex, tex, n * sizeof *tex), gs.num_tex = (int)n;
	SDL_BindGPUFragmentSamplers(pass, 0, tex, n);
}

static uint32_t pipeline_key(const material_t *m, const stage_t *s)
{
	return s->blend_src | s->blend_dst << 4 | (s->depth_write ? PK_DEPTH_WRITE : 0) |
	       (s->depth_equal ? PK_DEPTH_EQUAL : 0) | (m->flags & MF_POLYGON_OFFSET ? PK_POLYGON_OFFSET : 0) |
	       PK_CULL(m->cull);
}

static SDL_GPUGraphicsPipeline *pipeline(uint32_t key)
{
	static int last = -1;
	if (last >= 0 && r.pipes[last].key == key)
		return r.pipes[last].pipe;
	for (int i = 0; i < r.num_pipes; i++)
		if (r.pipes[i].key == key)
			return r.pipes[last = i].pipe;
	static const SDL_GPUBlendFactor factors[] = {
		SDL_GPU_BLENDFACTOR_ZERO,	       SDL_GPU_BLENDFACTOR_ONE,
		SDL_GPU_BLENDFACTOR_SRC_COLOR,	       SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_COLOR,
		SDL_GPU_BLENDFACTOR_DST_COLOR,	       SDL_GPU_BLENDFACTOR_ONE_MINUS_DST_COLOR,
		SDL_GPU_BLENDFACTOR_SRC_ALPHA,	       SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA,
		SDL_GPU_BLENDFACTOR_DST_ALPHA,	       SDL_GPU_BLENDFACTOR_ONE_MINUS_DST_ALPHA,
		SDL_GPU_BLENDFACTOR_SRC_ALPHA_SATURATE};
	static const SDL_GPUCullMode culls[] = {SDL_GPU_CULLMODE_BACK, SDL_GPU_CULLMODE_FRONT, SDL_GPU_CULLMODE_NONE};
	int src = key & 15, dst = key >> 4 & 15, blended = src != BLEND_ONE || dst != BLEND_ZERO, skinned = key & PK_SKINNED;
	SDL_GPUVertexAttribute model_attrs[] = {
		{.location = 0, .format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, .offset = offsetof(gvert_t, bone_pos[0])},
		{.location = 1, .format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, .offset = offsetof(gvert_t, bone_pos[1])},
		{.location = 2, .format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, .offset = offsetof(gvert_t, bone_pos[2])},
		{.location = 3, .format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, .offset = offsetof(gvert_t, bone_pos[3])},
		{.location = 4, .format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, .offset = offsetof(gvert_t, weight)},
		{.location = 5, .format = SDL_GPU_VERTEXELEMENTFORMAT_UBYTE4, .offset = offsetof(gvert_t, bone)},
		{.location = 6, .format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, .offset = offsetof(gvert_t, bone_normal)},
		{.location = 7, .format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, .offset = offsetof(gvert_t, uv)},
		{.location = 8, .format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT, .offset = offsetof(gvert_t, layer)},
	};
	SDL_GPUVertexAttribute attrs[] = {
		{.location = 0, .format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, .offset = offsetof(bsp_vert_t, pos)},
		{.location = 1, .format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, .offset = offsetof(bsp_vert_t, uv)},
		{.location = 2, .format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, .offset = offsetof(bsp_vert_t, lm_uv)},
		{.location = 3, .format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, .offset = offsetof(bsp_vert_t, normal)},
		{.location = 4, .format = SDL_GPU_VERTEXELEMENTFORMAT_UBYTE4_NORM, .offset = offsetof(bsp_vert_t, rgba)},
		{.location = 5, .format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, .buffer_slot = 1}, // dlight.vert: r.tbuf
	};
	int dlight = (key & PK_DLIGHT) != 0;
	SDL_GPUVertexBufferDescription bufs[2] = {{.pitch = skinned ? sizeof(gvert_t) : sizeof(bsp_vert_t)},
						  {.slot = 1, .pitch = 12}};
	SDL_GPUGraphicsPipeline *p = SDL_CreateGPUGraphicsPipeline(
		r.dev,
		&(SDL_GPUGraphicsPipelineCreateInfo){
			.vertex_shader = skinned ? r.model_vs : dlight ? r.dlight_vs : r.stage_vs,
			.fragment_shader = key & PK_DLIGHT ? r.dlight_fs : key & PK_WATER ? r.water_fs : key & PK_DISCARD ? r.stage_fs : r.stage_opaque_fs,
			.vertex_input_state = {.vertex_buffer_descriptions = bufs,
					       .num_vertex_buffers = 1 + dlight,
					       .vertex_attributes = skinned ? model_attrs : attrs,
					       .num_vertex_attributes = skinned ? 9 : 5 + dlight},
			.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST,
			// front faces wind clockwise (a census of stock maps); polygonOffset is the vertex shader's (no
			// depth bias: NVIDIA's on a float depth buffer pulled ground layers through walls)
			.rasterizer_state = {.cull_mode = culls[key >> 12 & 3], .front_face = SDL_GPU_FRONTFACE_CLOCKWISE},
			// reversed Z with an infinite far plane: depth = near / distance
			.depth_stencil_state = {.compare_op = key & PK_DEPTH_EQUAL ? SDL_GPU_COMPAREOP_EQUAL
										   : SDL_GPU_COMPAREOP_GREATER_OR_EQUAL,
						.enable_depth_test = !(key & PK_NO_DEPTH_TEST),
						.enable_depth_write = (key & PK_DEPTH_WRITE) != 0},
			.target_info = {.color_target_descriptions =
						&(SDL_GPUColorTargetDescription){
							.format = SCENE_FORMAT,
							.blend_state = {.enable_blend = blended,
									.src_color_blendfactor = factors[src],
									.dst_color_blendfactor = factors[dst],
									.color_blend_op = SDL_GPU_BLENDOP_ADD,
									.src_alpha_blendfactor = factors[src],
									.dst_alpha_blendfactor = factors[dst],
									.alpha_blend_op = SDL_GPU_BLENDOP_ADD}},
					.num_color_targets = 1,
					.depth_stencil_format = r.depth_format,
					.has_depth_stencil_target = true},
		});
	if (!p)
		Com_Error("R: pipeline %x: %s", key, SDL_GetError());
	if (r.num_pipes == (int)(sizeof r.pipes / sizeof *r.pipes))
		Com_Error("R: too many pipelines");
	r.pipes[r.num_pipes++] = (pipeline_t){key, p};
	return p;
}

// the samplers (repeat/clamp in s and t) by r_textureMode like GL_TextureMode (defaults as the
// original's: GL_LINEAR_MIPMAP_NEAREST, no anisotropy; r_ext_texture_filter_anisotropic 1 takes
// the card's maximum, 16 here, like 0x4b2a40); remade when either changes
static void update_samplers(void)
{
	static const struct {
		const char *name;
		SDL_GPUFilter min, mag;
		SDL_GPUSamplerMipmapMode mip;
		int mips;
	} modes[] = {{"GL_NEAREST", SDL_GPU_FILTER_NEAREST, SDL_GPU_FILTER_NEAREST, SDL_GPU_SAMPLERMIPMAPMODE_NEAREST, 0},
		     {"GL_LINEAR", SDL_GPU_FILTER_LINEAR, SDL_GPU_FILTER_LINEAR, SDL_GPU_SAMPLERMIPMAPMODE_NEAREST, 0},
		     {"GL_NEAREST_MIPMAP_NEAREST", SDL_GPU_FILTER_NEAREST, SDL_GPU_FILTER_NEAREST, SDL_GPU_SAMPLERMIPMAPMODE_NEAREST, 1},
		     {"GL_LINEAR_MIPMAP_NEAREST", SDL_GPU_FILTER_LINEAR, SDL_GPU_FILTER_LINEAR, SDL_GPU_SAMPLERMIPMAPMODE_NEAREST, 1},
		     {"GL_NEAREST_MIPMAP_LINEAR", SDL_GPU_FILTER_NEAREST, SDL_GPU_FILTER_NEAREST, SDL_GPU_SAMPLERMIPMAPMODE_LINEAR, 1},
		     {"GL_LINEAR_MIPMAP_LINEAR", SDL_GPU_FILTER_LINEAR, SDL_GPU_FILTER_LINEAR, SDL_GPU_SAMPLERMIPMAPMODE_LINEAR, 1}};
	static cvar_t *mode_cvar, *aniso_cvar;
	static char last_mode[64];
	static int last_aniso = -1;
	if (!mode_cvar) {
		mode_cvar = Cvar_Get("r_textureMode", "GL_LINEAR_MIPMAP_NEAREST", CVAR_ARCHIVE);
		aniso_cvar = Cvar_Get("r_ext_texture_filter_anisotropic", "0", CVAR_ARCHIVE);
	}
	if (r.samplers[0] && !strcmp(last_mode, mode_cvar->string) && last_aniso == aniso_cvar->integer)
		return;
	SDL_strlcpy(last_mode, mode_cvar->string, sizeof last_mode);
	last_aniso = aniso_cvar->integer;
	size_t m = 3;
	for (size_t i = 0; i < sizeof modes / sizeof *modes; i++)
		if (!Q_stricmp(mode_cvar->string, modes[i].name))
			m = i;
	for (int i = 0; i < 4; i++) {
		if (r.samplers[i])
			SDL_ReleaseGPUSampler(r.dev, r.samplers[i]);
		r.samplers[i] = SDL_CreateGPUSampler(
			r.dev, &(SDL_GPUSamplerCreateInfo){
				       .min_filter = modes[m].min,
				       .mag_filter = modes[m].mag,
				       .mipmap_mode = modes[m].mip,
				       .address_mode_u = i & 1 ? SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE : SDL_GPU_SAMPLERADDRESSMODE_REPEAT,
				       .address_mode_v = i & 2 ? SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE : SDL_GPU_SAMPLERADDRESSMODE_REPEAT,
				       .max_anisotropy = 16,
				       .enable_anisotropy = aniso_cvar->integer != 0,
				       .max_lod = modes[m].mips ? 1000 : 0,
			       });
	}
}

int R_Init(void)
{
	if (r.dev)
		return 1;
	if (!r.num_tag_names) // the fire sounds' (R_TagFlash)
		SDL_strlcpy(r.tag_names[r.num_tag_names++], "tag_flash", sizeof r.tag_names[0]);
	if (!SDL_Init(SDL_INIT_VIDEO)) {
		Com_Printf("R_Init: %s\n", SDL_GetError());
		return 0;
	}
	// r_lowpower 1: the integrated GPU on hybrid laptops (tests use it: waking the discrete
	// one from runtime suspend has hit NVIDIA driver bugs)
	SDL_PropertiesID p = SDL_CreateProperties();
	SDL_SetBooleanProperty(p, SDL_PROP_GPU_DEVICE_CREATE_SHADERS_SPIRV_BOOLEAN, true);
	SDL_SetBooleanProperty(p, SDL_PROP_GPU_DEVICE_CREATE_DEBUGMODE_BOOLEAN, Cvar_Get("r_gpudebug", "0", 0)->integer);
	SDL_SetBooleanProperty(p, SDL_PROP_GPU_DEVICE_CREATE_PREFERLOWPOWER_BOOLEAN, Cvar_Get("r_lowpower", "0", CVAR_ARCHIVE)->integer);
	r.dev = SDL_CreateGPUDeviceWithProperties(p);
	SDL_DestroyProperties(p);
	if (!r.dev) {
		Com_Printf("R_Init: no GPU device: %s\n", SDL_GetError());
		return 0;
	}
	int w = Cvar_Get("r_width", "1280", CVAR_ARCHIVE)->integer, h = Cvar_Get("r_height", "720", CVAR_ARCHIVE)->integer;
	// r_fullscreen 1 (the default): borderless at the desktop's resolution (ponytail: r_mode not
	// looked at; r_width/r_height size the window otherwise)
	int full = Cvar_Get("r_fullscreen", "1", CVAR_ARCHIVE | CVAR_LATCH)->integer;
	r.window = SDL_CreateWindow("libcod1", w, h, SDL_WINDOW_RESIZABLE | (full ? SDL_WINDOW_FULLSCREEN : 0));
	if (!r.window || !SDL_ClaimWindowForGPUDevice(r.dev, r.window)) {
		Com_Printf("R_Init: window: %s\n", SDL_GetError());
		return 0;
	}
	// r_swapinterval 1: no tearing, but the newest frame at each refresh (mailbox) where there is
	// one, so a frame never waits for the next refresh (com_maxfps 85 at 144 Hz gave 72 fps)
	SDL_GPUPresentMode present = SDL_GPU_PRESENTMODE_IMMEDIATE;
	if (Cvar_Get("r_swapinterval", "1", CVAR_ARCHIVE)->integer)
		present = SDL_WindowSupportsGPUPresentMode(r.dev, r.window, SDL_GPU_PRESENTMODE_MAILBOX) ? SDL_GPU_PRESENTMODE_MAILBOX
													     : SDL_GPU_PRESENTMODE_VSYNC;
	SDL_SetGPUSwapchainParameters(r.dev, r.window, SDL_GPU_SWAPCHAINCOMPOSITION_SDR, present);
	SDL_PropertiesID info = SDL_GetGPUDeviceProperties(r.dev);
	static const char *const presents[] = {"vsync", "immediate", "mailbox"};
	Com_Printf("R_Init: %s on %s, %s, %s\n", SDL_GetGPUDeviceDriver(r.dev),
		   SDL_GetStringProperty(info, SDL_PROP_GPU_DEVICE_NAME_STRING, "?"), SDL_GetCurrentVideoDriver(), presents[present]);
	r.depth_format = SDL_GPUTextureSupportsFormat(r.dev, SDL_GPU_TEXTUREFORMAT_D32_FLOAT, SDL_GPU_TEXTURETYPE_2D,
						      SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET)
				 ? SDL_GPU_TEXTUREFORMAT_D32_FLOAT
				 : SDL_GPU_TEXTUREFORMAT_D24_UNORM;
	Cvar_Get("r_overBrightBits", "1", CVAR_ARCHIVE | CVAR_LATCH);

	r.stage_vs = shader(stage_vert, sizeof stage_vert, SDL_GPU_SHADERSTAGE_VERTEX, 0, 2, 0);
	r.stage_fs = shader(stage_frag, sizeof stage_frag, SDL_GPU_SHADERSTAGE_FRAGMENT, 5, 1, 0);
	r.stage_opaque_fs = shader(stage_opaque_frag, sizeof stage_opaque_frag, SDL_GPU_SHADERSTAGE_FRAGMENT, 5, 1, 0);
	r.dlight_vs = shader(dlight_vert, sizeof dlight_vert, SDL_GPU_SHADERSTAGE_VERTEX, 0, 2, 0);
	r.dlight_fs = shader(dlight_frag, sizeof dlight_frag, SDL_GPU_SHADERSTAGE_FRAGMENT, 2, 1, 0);
	r.water_fs = shader(water_frag, sizeof water_frag, SDL_GPU_SHADERSTAGE_FRAGMENT, 3, 1, 0);
	SDL_GPUShader *vs = shader(present_vert, sizeof present_vert, SDL_GPU_SHADERSTAGE_VERTEX, 0, 0, 0);
	SDL_GPUShader *fs = shader(present_frag, sizeof present_frag, SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 1, 0);
	r.present = SDL_CreateGPUGraphicsPipeline(
		r.dev, &(SDL_GPUGraphicsPipelineCreateInfo){
			       .vertex_shader = vs,
			       .fragment_shader = fs,
			       .primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST,
			       .target_info = {.color_target_descriptions = &(SDL_GPUColorTargetDescription){
						       .format = SDL_GetGPUSwapchainTextureFormat(r.dev, r.window)},
					       .num_color_targets = 1},
		       });
	r.screen_blend = SDL_CreateGPUGraphicsPipeline(
		r.dev, &(SDL_GPUGraphicsPipelineCreateInfo){
			       .vertex_shader = vs,
			       .fragment_shader = fs,
			       .primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST,
			       .depth_stencil_state = {.enable_depth_test = false},
			       .target_info = {.color_target_descriptions = &(SDL_GPUColorTargetDescription){
						       .format = SCENE_FORMAT,
						       .blend_state = {.enable_blend = true,
								       .src_color_blendfactor = SDL_GPU_BLENDFACTOR_SRC_ALPHA,
								       .dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA,
								       .color_blend_op = SDL_GPU_BLENDOP_ADD,
								       .src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ZERO,
								       .dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE,
								       .alpha_blend_op = SDL_GPU_BLENDOP_ADD}},
					       .num_color_targets = 1,
					       .depth_stencil_format = r.depth_format,
					       .has_depth_stencil_target = true},
		       });
	SDL_ReleaseGPUShader(r.dev, vs);
	SDL_ReleaseGPUShader(r.dev, fs);
	r.model_vs = shader(model_vert, sizeof model_vert, SDL_GPU_SHADERSTAGE_VERTEX, 0, 3, 3);
	if (!r.stage_vs || !r.stage_fs || !r.stage_opaque_fs || !r.dlight_vs || !r.dlight_fs || !r.water_fs || !r.model_vs || !r.present) {
		Com_Printf("R_Init: shaders: %s\n", SDL_GetError());
		return 0;
	}
	update_samplers();
	r.white = solid_texture(0xffffffff);
	r.white_array = lightmap_array((const uint8_t[3]){255, 255, 255}, 1, 1);
	r.missing = solid_texture(0xff808080);
	r.dlight_image = dlight_image();
	flush_uploads();
	R_InitMaterials();
	return 1;
}

int R_Active(void) { return r.window != NULL; }
int R_ScreenWidth(void) { return r.width ? (int)r.width : 640; }
int R_ScreenHeight(void) { return r.height ? (int)r.height : 480; }

static void free_deform_surfs(void);

static void free_world(void)
{
	flush_uploads(); // no copy left pending into what is released below
	free_deform_surfs();
	R_FreeCells();
	for (int i = 0; i < r.num_groups; i++)
		SDL_ReleaseGPUTexture(r.dev, r.groups[i]);
	free(r.groups), free(r.members);
	r.groups = NULL, r.members = NULL;
	r.num_groups = r.num_members = 0;
	SDL_WaitForGPUIdle(r.dev);
	SDL_ReleaseGPUTexture(r.dev, r.lightmap_array);
	r.lightmap_array = NULL;
	SDL_ReleaseGPUBuffer(r.dev, r.vbuf);
	SDL_ReleaseGPUBuffer(r.dev, r.ibuf);
	SDL_ReleaseGPUBuffer(r.dev, r.tbuf);
	SDL_ReleaseGPUBuffer(r.dev, r.sky_vbuf);
	SDL_ReleaseGPUBuffer(r.dev, r.sky_ibuf);
	SDL_ReleaseGPUTexture(r.dev, r.sky_array);
	r.sky_array = NULL;
	free_textures();
	free(r.batches);
	free(r.model_batches);
	free(r.mark_soups);
	free(r.mark_tris);
	r.mark_soups = NULL, r.mark_tris = NULL, r.num_mark_soups = 0;
	r.model_batches = NULL;
	for (int i = 0; i < r.num_gmodels; i++) {
		SDL_ReleaseGPUBuffer(r.dev, r.gmodels[i].vbuf);
		SDL_ReleaseGPUBuffer(r.dev, r.gmodels[i].ibuf);
		for (int s = 0; s < r.gmodels[i].num_surfs; s++)
			SDL_ReleaseGPUTexture(r.dev, r.gmodels[i].surfs[s].group);
		free(r.gmodels[i].surfs);
	}
	free(r.gmodels);
	r.gmodels = NULL, r.num_gmodels = 0;
	for (int i = 0; i < r.num_xmodels; i++)
		XModel_Free(r.xmodels[i].model);
	free(r.xmodels);
	r.xmodels = NULL;
	r.num_xmodels = 0;
	NameTab_Clear(&r.xmodel_names);
	NameCache_Clear(&r.xmodel_recent);
	free(r.statics), free(r.pieces);
	r.statics = NULL, r.pieces = NULL;
	r.num_statics = r.num_pieces = 0;
	for (int i = 0; i < r.num_skeletons; i++)
		DObj_Free(r.skeletons[i].d), free(r.skeletons[i].d);
	free(r.skeletons);
	r.skeletons = NULL;
	r.num_skeletons = 0;

	r.num_models = 0;
	r.vbuf = r.ibuf = r.tbuf = r.sky_vbuf = r.sky_ibuf = NULL;
	r.batches = NULL;
	r.num_lightmaps = r.num_batches = 0;
	memset(r.sky, 0, sizeof r.sky);
	free(r.sky_soups), r.sky_soups = NULL, r.num_sky_soups = 0;
	r.map[0] = 0;
}

// tool surfaces without a script: not drawn
static int tool_material(const char *name)
{
	const char *c = "textures/common/";
	if (strncmp(name, c, strlen(c)))
		return 0;
	static const char *skip[] = {"clip", "trigger", "origin", "caulk", "areaportal", "hint", "nodraw"};
	for (size_t i = 0; i < sizeof skip / sizeof *skip; i++)
		if (!strncmp(name + strlen(c), skip[i], strlen(skip[i])))
			return 1;
	return 0;
}

// every image a material's stages use, loaded now
// a cube map from <name>_rt, _lf, _bk, _ft, _up, _dn (RGBA8, square, one size) as the faces +x, -x,
// +y, -y, +z, -z, each turned as the original's loader does (0x4ee0c0): rt, up, dn transposed; lf
// transposed and turned half round; bk flipped top to bottom; ft mirrored left to right
static SDL_GPUTexture *cube_texture(const char *name)
{
	char key[80];
	snprintf(key, sizeof key, "*cube %s", name);
	for (int i = 0; i < r.num_textures; i++)
		if (!strcmp(r.textures[i].name, key))
			return r.textures[i].tex;
	static const char *const suffix[6] = {"rt", "lf", "bk", "ft", "up", "dn"};
	image_t im[6] = {0};
	int ok = 1, size = 0;
	for (int f = 0; f < 6 && ok; f++) {
		char n[80];
		snprintf(n, sizeof n, "%s_%s", name, suffix[f]);
		ok = Image_Load(n, &im[f]) && im[f].format == IMG_RGBA8 && im[f].width == im[f].height && (!f || im[f].width == size);
		size = im[f].width;
	}
	SDL_GPUTexture *t = NULL;
	if (ok)
		t = SDL_CreateGPUTexture(r.dev, &(SDL_GPUTextureCreateInfo){.type = SDL_GPU_TEXTURETYPE_CUBE,
									  .format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
									  .usage = SDL_GPU_TEXTUREUSAGE_SAMPLER,
									  .width = (Uint32)size, .height = (Uint32)size,
									  .layer_count_or_depth = 6, .num_levels = 1});
	for (int f = 0; f < 6 && t; f++) {
		Uint32 off;
		uint32_t *dst = upload_begin((size_t)size * size * 4, &off);
		const uint32_t *src = (const uint32_t *)im[f].data;
		for (int y = 0; y < size; y++)
			for (int x = 0; x < size; x++) {
				int sx = x, sy = y; // where (x, y) of the face comes from
				if (f == 0 || f == 4 || f == 5)
					sx = y, sy = x;
				else if (f == 1)
					sx = size - 1 - y, sy = size - 1 - x;
				else if (f == 2)
					sy = size - 1 - y;
				else
					sx = size - 1 - x;
				dst[y * size + x] = src[sy * size + sx];
			}
		upload_texture(off, (SDL_GPUTextureRegion){.texture = t, .layer = (Uint32)f, .w = (Uint32)size, .h = (Uint32)size, .d = 1});
	}
	for (int f = 0; f < 6; f++)
		Image_Free(&im[f]);
	if (!t)
		Com_Printf("R: no cube map %s\n", name);
	r.textures = realloc(r.textures, (r.num_textures + 1) * sizeof *r.textures);
	texture_t *e = &r.textures[r.num_textures++];
	memset(e, 0, sizeof *e);
	SDL_strlcpy(e->name, key, sizeof e->name);
	e->tex = t; // NULL: the stage isn't drawn
	return t;
}

// a waterMap stage's normal map texture (made with its first use; updated in water_uploads)
static int water_slot(const stage_t *s)
{
	water_t *w = R_WaterGet(&s->water_parms);
	for (int i = 0; i < r.num_waters; i++)
		if (r.waters[i].w == w)
			return i;
	if (!w || r.num_waters == (int)(sizeof r.waters / sizeof *r.waters))
		return -1;
	const water_parms_t *p = R_WaterParms(w);
	typeof(r.waters[0]) *e = &r.waters[r.num_waters];
	e->tex = SDL_CreateGPUTexture(r.dev, &(SDL_GPUTextureCreateInfo){.type = SDL_GPU_TEXTURETYPE_2D,
									.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
									.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER,
									.width = (Uint32)p->width, .height = (Uint32)p->height,
									.layer_count_or_depth = 1, .num_levels = 1});
	e->tb = SDL_CreateGPUTransferBuffer(r.dev, &(SDL_GPUTransferBufferCreateInfo){.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD,
											 .size = (Uint32)(p->width * p->height * 4)});
	if (!e->tex || !e->tb)
		return -1;
	e->w = w;
	e->time = -1;
	return r.num_waters++;
}

// a water normal map at this time (the original's per frame, at the refdef time: 0x507950)
static void water_update(SDL_GPUCommandBuffer *cmd, int i, int time)
{
	if (r.waters[i].time == time)
		return;
	r.waters[i].time = time;
	const water_parms_t *p = R_WaterParms(r.waters[i].w);
	uint32_t *px = SDL_MapGPUTransferBuffer(r.dev, r.waters[i].tb, true);
	R_WaterUpdate(r.waters[i].w, time, px);
	SDL_UnmapGPUTransferBuffer(r.dev, r.waters[i].tb);
	SDL_GPUCopyPass *copy = SDL_BeginGPUCopyPass(cmd);
	SDL_UploadToGPUTexture(copy, &(SDL_GPUTextureTransferInfo){.transfer_buffer = r.waters[i].tb},
			       &(SDL_GPUTextureRegion){.texture = r.waters[i].tex, .w = (Uint32)p->width, .h = (Uint32)p->height, .d = 1},
			       true);
	SDL_EndGPUCopyPass(copy);
}

// before the passes: the waters drawn last frame (a water off screen costs nothing; its image
// depends on the time only, so one coming into view is made in draw_water)
static void water_uploads(SDL_GPUCommandBuffer *cmd, int time)
{
	for (int i = 0; i < r.num_waters; i++) {
		if (r.waters[i].seen)
			water_update(cmd, i, time);
		r.waters[i].seen = 0;
	}
}

static void queue_material_images(const material_t *m)
{
	for (int i = 0; i < m->num_stages; i++)
		for (int j = 0; j < m->stages[i].num_bundles; j++) {
			const bundle_t *b = &m->stages[i].bundles[j];
			if (b->map == MAP_IMAGE)
				for (int k = 0; k < b->num_images; k++)
					queue_image(b->images[k], b->nomip, b->picmip);
		}
}

static void load_material_images(const material_t *m)
{
	for (int i = 0; i < m->num_stages; i++) {
		if (m->stages[i].water) {
			cube_texture(m->stages[i].cube[0]), cube_texture(m->stages[i].cube[1]);
			water_slot(&m->stages[i]);
		}
	}
	for (int i = 0; i < m->num_stages; i++)
		for (int j = 0; j < m->stages[i].num_bundles; j++) {
			const bundle_t *b = &m->stages[i].bundles[j];
			if (b->map == MAP_IMAGE)
				for (int k = 0; k < b->num_images; k++)
					image_texture(b->images[k], b->nomip, b->picmip);
		}
}

// Q3's sky box: face i is a quad at distance 1 along an axis, (s, t) in [-1, 1] mapped per
// st_to_vec; the images are <box>_rt, _bk, _lf, _ft, _up, _dn
static void load_sky(const char *box)
{
	static const char *suffix[6] = {"rt", "bk", "lf", "ft", "up", "dn"};
	static const int st_to_vec[6][3] = {{3, -1, 2}, {-3, 1, 2}, {1, 3, 2}, {-1, -3, 2}, {-2, -1, 3}, {2, -1, -3}};
	static const int face_image[6] = {0, 2, 1, 3, 4, 5}; // sky_texorder
	bsp_vert_t v[24];
	uint16_t idx[36];
	memset(v, 0, sizeof v);
	for (int f = 0; f < 6; f++) {
		char name[80];
		snprintf(name, sizeof name, "%s_%s", box, suffix[face_image[f]]);
		r.sky[f] = image_texture(name, 1, 1); // the sky's images are reducible (0x4fa52a: flags 0x33)
	}
	// the faces like the first in one array, first in the index buffer (stage.vert: the layer in lm_uv.y)
	SDL_GPUTexture *same[6];
	int n = 0, rest = 0;
	const texture_t *t0 = texture_record(r.sky[0]);
	for (int f = 0; f < 6; f++) {
		const texture_t *t = texture_record(r.sky[f]);
		if (t0 && t && t->width == t0->width && t->height == t0->height && t->format == t0->format && t->levels == t0->levels)
			same[n] = r.sky[f], r.sky_order[n++] = f;
	}
	r.sky_array = n > 1 ? texture_array(same, n) : NULL;
	r.sky_layers = r.sky_array ? n : 0;
	for (int f = 0; f < 6; f++) { // the others after
		int in = 0;
		for (int k = 0; k < r.sky_layers; k++)
			in |= r.sky_order[k] == f;
		if (!in)
			r.sky_order[r.sky_layers + rest++] = f;
	}
	for (int f = 0; f < 6; f++) {
		for (int c = 0; c < 4; c++) {
			float b[3] = {c & 1 ? 1.0f : -1.0f, c & 2 ? 1.0f : -1.0f, 1}; // s, t, distance
			bsp_vert_t *p = &v[f * 4 + c];
			for (int k = 0; k < 3; k++) {
				int a = st_to_vec[f][k];
				p->pos[k] = a < 0 ? -b[-a - 1] : b[a - 1];
			}
			p->uv[0] = (b[0] + 1) * 0.5f;
			p->uv[1] = 1 - (b[1] + 1) * 0.5f;
			memset(p->rgba, 255, 4);
		}
	}
	for (int o = 0; o < 6; o++) {
		int f = r.sky_order[o];
		static const int tri[6] = {0, 1, 3, 0, 3, 2};
		for (int k = 0; k < 6; k++)
			idx[o * 6 + k] = (uint16_t)(f * 4 + tri[k]);
		for (int c = 0; o < r.sky_layers && c < 4; c++)
			v[f * 4 + c].lm_uv[1] = 2.0f * (o + 1);
	}
	r.sky_vbuf = create_buffer(SDL_GPU_BUFFERUSAGE_VERTEX, v, sizeof v);
	r.sky_ibuf = create_buffer(SDL_GPU_BUFFERUSAGE_INDEX, idx, sizeof idx);
}

// something to draw: a run of triangles with one material and lightmap
typedef struct {
	const material_t *mat;
	int lightmap, model; // model: 0 the world (and its static models), else an inline model
	uint32_t first, count; // into the load-time index list
	int dlight;
	int inst, lod; // a static model's surface: its instance + 1 and LOD (0 otherwise)
	int soup; // a world soup's number + 1 (its cells' visibility), 0 otherwise
} item_t;

static int item_cmp(const void *a, const void *b)
{
	const item_t *x = a, *y = b;
	if (x->model != y->model)
		return x->model - y->model;
	if (x->mat->sort != y->mat->sort)
		return x->mat->sort < y->mat->sort ? -1 : 1;
	if (x->mat != y->mat)
		return x->mat < y->mat ? -1 : 1;
	if (x->lightmap != y->lightmap)
		return x->lightmap - y->lightmap;
	return x->first < y->first ? -1 : x->first > y->first;
}

typedef struct {
	bsp_vert_t *verts;
	uint32_t *indices;
	item_t *items;
	int num_verts, num_indices, num_items, cap_verts, cap_indices, cap_items;
} geometry_t;

static void geo_reserve(geometry_t *g, int verts, int indices)
{
	if (g->num_verts + verts > g->cap_verts) {
		g->cap_verts = (g->num_verts + verts) * 2;
		g->verts = realloc(g->verts, g->cap_verts * sizeof *g->verts);
	}
	if (g->num_indices + indices > g->cap_indices) {
		g->cap_indices = (g->num_indices + indices) * 2;
		g->indices = realloc(g->indices, g->cap_indices * sizeof *g->indices);
	}
	if (g->num_items == g->cap_items) {
		g->cap_items = g->cap_items ? g->cap_items * 2 : 1024;
		g->items = realloc(g->items, g->cap_items * sizeof *g->items);
	}
}

// ---- deformVertexes (RB_DeformTessGeometry 0x5149b0): the world's surfaces whose material deforms
// stay out of the static buffers; each frame a copy is deformed and drawn with the effects' polys

static struct deform_surf {
	const material_t *mat;
	int lightmap, soup; // soup: + 1, 0 none
	bsp_vert_t *verts;
	uint32_t *indices; // into verts
	int num_verts, num_indices;
} *deform_surfs;
static int num_deform_surfs;
static float deform_axis[3][3]; // the view's forward, left, up

static void free_deform_surfs(void)
{
	for (int i = 0; i < num_deform_surfs; i++)
		free(deform_surfs[i].verts), free(deform_surfs[i].indices);
	free(deform_surfs);
	deform_surfs = NULL;
	num_deform_surfs = 0;
}

// an item of the load-time geometry, its vertices rebased
static void add_deform_surf(const geometry_t *g, const item_t *it)
{
	uint32_t lo = UINT32_MAX, hi = 0;
	for (uint32_t i = 0; i < it->count; i++) {
		uint32_t v = g->indices[it->first + i];
		lo = v < lo ? v : lo, hi = v > hi ? v : hi;
	}
	deform_surfs = realloc(deform_surfs, (num_deform_surfs + 1) * sizeof *deform_surfs);
	struct deform_surf *d = &deform_surfs[num_deform_surfs++];
	d->mat = it->mat, d->lightmap = it->lightmap, d->soup = it->soup;
	d->num_verts = (int)(hi - lo + 1), d->num_indices = (int)it->count;
	d->verts = malloc(d->num_verts * sizeof *d->verts);
	memcpy(d->verts, g->verts + lo, d->num_verts * sizeof *d->verts);
	d->indices = malloc(d->num_indices * sizeof *d->indices);
	for (int i = 0; i < d->num_indices; i++)
		d->indices[i] = g->indices[it->first + i] - lo;
}

// the backend's 1024-entry wave tables, looked up at round(x * 1024) (the x87's nearest even)
static const float *wave_table(int func)
{
	static float tables[5][1024];
	static int done;
	if (!done) {
		for (int i = 0; i < 1024; i++) {
			tables[WAVE_SIN][i] = sinf((float)i * 360.0f / 1023.0f * (float)(M_PI / 180));
			tables[WAVE_SQUARE][i] = i < 512 ? 1.0f : -1.0f;
			tables[WAVE_SAWTOOTH][i] = (float)i / 1024;
			tables[WAVE_INVSAWTOOTH][i] = 1 - (float)i / 1024;
		}
		for (int i = 0; i < 1024; i++)
			tables[WAVE_TRIANGLE][i] = i < 512 ? (i < 256 ? (float)i / 256 : 1 - tables[WAVE_TRIANGLE][i - 256])
							   : -tables[WAVE_TRIANGLE][i - 512];
		done = 1;
	}
	return tables[func >= WAVE_SIN && func <= WAVE_INVSAWTOOTH ? func : WAVE_SIN];
}

static int wave_index(const deform_t *d, const float pos[3], float time)
{
	return (int)lrintf((time * d->wave.freq + (pos[0] + pos[1] + pos[2]) * d->spread + d->wave.phase) * 1024);
}

// a quad facing the view: 0 left up, 1 right up, 2 right down, 3 left down (RB_AddQuadStampExt)
static void quad_stamp(bsp_vert_t *v, uint32_t *idx, uint32_t base, const float mid[3], const float left[3],
		       const float up[3], const uint8_t rgba[4])
{
	static const float corner[4][2] = {{1, 1}, {-1, 1}, {-1, -1}, {1, -1}}, st[4][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
	static const uint32_t tri[6] = {3, 0, 2, 2, 0, 1};
	uint8_t c[4];
	memcpy(c, rgba, 4);
	for (int i = 0; i < 4; i++) {
		for (int k = 0; k < 3; k++) {
			v[i].pos[k] = mid[k] + left[k] * corner[i][0] + up[k] * corner[i][1];
			v[i].normal[k] = -deform_axis[0][k];
		}
		v[i].uv[0] = v[i].lm_uv[0] = st[i][0], v[i].uv[1] = v[i].lm_uv[1] = st[i][1];
		memcpy(v[i].rgba, c, 4);
	}
	for (int i = 0; i < 6; i++)
		idx[i] = base + tri[i];
}

// the deforms on n vertices (and their quads' indices, base the first vertex's number)
void R_ApplyDeforms(const material_t *m, bsp_vert_t *v, int n, uint32_t *idx, int ni, uint32_t base, float time)
{
	for (int di = 0; di < m->num_deforms; di++) {
		const deform_t *d = &m->deforms[di];
		const float *tab = wave_table(d->wave.func);
		switch (d->type) {
		case DEFORM_WAVE:
		case DEFORM_FLAP_S:
		case DEFORM_FLAP_T: // along the normal (0x513570, 0x5136e0)
			for (int i = 0; i < n; i++) {
				float f = tab[wave_index(d, v[i].pos, d->wave.freq == 0 ? 0 : time) & 1023] * d->wave.amp + d->wave.base;
				if (d->type != DEFORM_WAVE)
					f *= v[i].uv[d->type == DEFORM_FLAP_T];
				for (int k = 0; k < 3; k++)
					v[i].pos[k] += v[i].normal[k] * f;
			}
			break;
		case DEFORM_SYNC_NORMAL: // the normals tilted by the wave's slope (0x513870)
			for (int i = 0; i < n; i++) {
				int x = wave_index(d, v[i].pos, time);
				float *nr = v[i].normal, sum = nr[0] + nr[1] + nr[2];
				float s = -(tab[(x + 1) & 1023] - tab[x & 1023]) * d->wave.amp * 1024 * d->spread, l;
				for (int k = 0; k < 3; k++)
					nr[k] += (1 - sum * nr[k]) * s;
				l = sqrtf(nr[0] * nr[0] + nr[1] * nr[1] + nr[2] * nr[2]);
				for (int k = 0; k < 3 && l > 0; k++)
					nr[k] /= l;
			}
			break;
		case DEFORM_AUTOSPRITE: // each quad around its middle, facing the view (0x514080)
			for (int q = 0; q + 3 < n && (q / 4 + 1) * 6 <= ni; q += 4) {
				float mid[3], left[3], up[3], r2 = 0;
				for (int k = 0; k < 3; k++)
					mid[k] = (v[q].pos[k] + v[q + 1].pos[k] + v[q + 2].pos[k] + v[q + 3].pos[k]) * 0.25f;
				for (int k = 0; k < 3; k++)
					r2 += (v[q].pos[k] - mid[k]) * (v[q].pos[k] - mid[k]);
				float radius = sqrtf(r2) * 0.707f;
				for (int k = 0; k < 3; k++)
					left[k] = deform_axis[1][k] * radius, up[k] = deform_axis[2][k] * radius;
				quad_stamp(&v[q], &idx[q / 4 * 6], base + q, mid, left, up, v[q].rgba);
			}
			break;
		case DEFORM_AUTOSPRITE2: // each quad turned about its long axis to face the view (0x514330)
			for (int q = 0; q + 3 < n && (q / 4 + 1) * 6 <= ni; q += 4) {
				static const int edge[6][2] = {{0, 1}, {0, 2}, {0, 3}, {1, 2}, {1, 3}, {2, 3}};
				float len[2] = {999999, 999999}, mid[2][3], major[3], minor[3];
				int nums[2] = {0, 0};
				for (int j = 0; j < 6; j++) {
					float l = 0;
					for (int k = 0; k < 3; k++) {
						float t = v[q + edge[j][0]].pos[k] - v[q + edge[j][1]].pos[k];
						l += t * t;
					}
					if (l < len[0])
						nums[1] = nums[0], len[1] = len[0], nums[0] = j, len[0] = l;
					else if (l < len[1])
						nums[1] = j, len[1] = l;
				}
				for (int j = 0; j < 2; j++)
					for (int k = 0; k < 3; k++)
						mid[j][k] = 0.5f * (v[q + edge[nums[j]][0]].pos[k] + v[q + edge[nums[j]][1]].pos[k]);
				for (int k = 0; k < 3; k++)
					major[k] = mid[1][k] - mid[0][k];
				const float *f = deform_axis[0];
				minor[0] = major[1] * f[2] - major[2] * f[1];
				minor[1] = major[2] * f[0] - major[0] * f[2];
				minor[2] = major[0] * f[1] - major[1] * f[0];
				float ml = sqrtf(minor[0] * minor[0] + minor[1] * minor[1] + minor[2] * minor[2]);
				for (int k = 0; k < 3 && ml > 0; k++)
					minor[k] /= ml;
				for (int j = 0; j < 2; j++) {
					uint32_t a = base + q + edge[nums[j]][0], b = base + q + edge[nums[j]][1];
					float l = 0.5f * sqrtf(len[j]), sign = 1;
					// the edge's direction in the quad's triangles decides the side
					for (int k = 0; k < 5; k++)
						if (idx[q / 4 * 6 + k] == a && idx[q / 4 * 6 + k + 1] == b) {
							sign = -1;
							break;
						}
					for (int k = 0; k < 3; k++) {
						v[a - base].pos[k] = mid[j][k] + l * sign * minor[k];
						v[b - base].pos[k] = mid[j][k] - l * sign * minor[k];
					}
				}
			}
			break;
		case DEFORM_BULGE: { // along the normal by the sine of s (0x513ad0): width, height, speed
			float now = (float)lrintf(time * 1000) * d->vec[2] * 0.001f; // the refdef's ms
			const float *sn = wave_table(WAVE_SIN);
			for (int i = 0; i < n; i++) {
				float f = sn[lrintf((d->vec[0] * v[i].uv[0] + now) * 162.97466f) & 1023] * d->vec[1];
				for (int k = 0; k < 3; k++)
					v[i].pos[k] += v[i].normal[k] * f;
			}
			break;
		}
		case DEFORM_MOVE: { // the whole surface along the vector by the wave (0x513b70)
			float f = tab[(int)lrintf((d->wave.freq * time + d->wave.phase) * 1024) & 1023] * d->wave.amp + d->wave.base;
			for (int i = 0; i < n; i++)
				for (int k = 0; k < 3; k++)
					v[i].pos[k] += d->vec[k] * f;
			break;
		}
		case DEFORM_NORMAL: // the normals moved by noise at the position (0x513990: * 0.98, +100/+200 for y/z)
			for (int i = 0; i < n; i++) {
				float *nr = v[i].normal, x = v[i].pos[0] * 0.98f, y = v[i].pos[1] * 0.98f, z = v[i].pos[2] * 0.98f;
				float t = time * d->wave.freq;
				nr[0] += R_Noise4(x, y, z, t) * d->wave.amp;
				nr[1] += R_Noise4(x + 100, y, z, t) * d->wave.amp;
				nr[2] += R_Noise4(x + 200, y, z, t) * d->wave.amp;
				float l = sqrtf(nr[0] * nr[0] + nr[1] * nr[1] + nr[2] * nr[2]);
				for (int k = 0; k < 3 && l > 0; k++)
					nr[k] /= l;
			}
			break;
		case DEFORM_TEXT: // the refdef's text strings on the quad (0x513c20); the cgame never sets
			// them, and an empty one leaves the surface with no vertices
			for (int i = 0; i < ni; i++)
				idx[i] = base;
			break;
		default: // ponytail: projectionShadow (model shadows, cg_shadows): not used
			break;
		}
	}
}

// this frame's deformed world surfaces into the polys' geometry: those the portal walk reached
// (surf_vis, NULL: no cells, all), runs of one material and lightmap in one item
static void add_deformed(geometry_t *g, float time, const uint8_t *surf_vis)
{
	for (int i = 0; i < num_deform_surfs; i++) {
		const struct deform_surf *d = &deform_surfs[i];
		if (surf_vis && d->soup && !surf_vis[d->soup - 1])
			continue;
		geo_reserve(g, d->num_verts, d->num_indices);
		uint32_t base = g->num_verts, first = g->num_indices;
		bsp_vert_t *v = &g->verts[base];
		memcpy(v, d->verts, d->num_verts * sizeof *v);
		for (int k = 0; k < d->num_indices; k++)
			g->indices[first + k] = base + d->indices[k];
		R_ApplyDeforms(d->mat, v, d->num_verts, &g->indices[first], d->num_indices, base, time);
		g->num_verts += d->num_verts, g->num_indices += d->num_indices;
		item_t *last = g->num_items ? &g->items[g->num_items - 1] : NULL;
		if (last && last->mat == d->mat && last->lightmap == d->lightmap && last->first + last->count == first)
			last->count += d->num_indices;
		else
			g->items[g->num_items++] = (item_t){.mat = d->mat, .lightmap = d->lightmap, .first = first, .count = d->num_indices};
	}
}

static int drawn(const material_t *m)
{
	return !(m->flags & (MF_NODRAW | MF_SKY)) && m->num_stages && !(m->flags & MF_IMPLICIT && tool_material(m->name));
}

// ---- static models (misc_model, R_LoadMiscModel 0x4dbae0): baked into the world's buffers

static const model_cache_t *find_cached(const model_cache_t *cache, int n, const char *name)
{
	for (int i = 0; i < n; i++)
		if (!strncmp(cache[i].name, name, sizeof cache->name - 1))
			return &cache[i];
	return NULL;
}

static xmodel_t *cached_model(model_cache_t **cache, int *n, const char *name)
{
	const model_cache_t *c0 = find_cached(*cache, *n, name);
	if (c0)
		return c0->model;
	*cache = realloc(*cache, (*n + 1) * sizeof **cache);
	model_cache_t *c = &(*cache)[(*n)++];
	SDL_strlcpy(c->name, name, sizeof c->name);
	c->model = XModel_Load(name);
	return c->model;
}

// the models of names not in the cache loaded on worker threads, added to it in names' order
static const char **mjob_names;
static xmodel_t **mjob_out;
static void model_job(int i) { mjob_out[i] = XModel_Load(mjob_names[i]); }

static void prefetch_models(model_cache_t **cache, int *n, const char *const *names, int count)
{
	const char **todo = calloc(count + 1, sizeof *todo);
	int nt = 0;
	for (int i = 0; i < count; i++) {
		int dup = !*names[i] || find_cached(*cache, *n, names[i]) != NULL;
		for (int k = 0; k < nt && !dup; k++)
			dup = !strcmp(todo[k], names[i]);
		if (!dup)
			todo[nt++] = names[i];
	}
	mjob_names = todo, mjob_out = calloc(nt + 1, sizeof *mjob_out);
	parallel(model_job, nt);
	*cache = realloc(*cache, (*n + nt + 1) * sizeof **cache);
	for (int i = 0; i < nt; i++) {
		model_cache_t *c = &(*cache)[(*n)++];
		SDL_strlcpy(c->name, todo[i], sizeof c->name);
		c->model = mjob_out[i];
	}
	free(todo), free(mjob_out);
}

static void angle_axis(const float angles[3], float axis[3][3]) // forward, left, up
{
	double d = M_PI / 180;
	float sp = (float)sin(angles[0] * d), cp = (float)cos(angles[0] * d), sy = (float)sin(angles[1] * d),
	      cy = (float)cos(angles[1] * d), sr = (float)sin(angles[2] * d), cr = (float)cos(angles[2] * d);
	float f[3] = {(float)((double)cp * cy), (float)((double)cp * sy), -sp},
	      r[3] = {(float)(-(double)sr * sp * cy + (double)cr * sy), (float)(-(double)sr * sp * sy - (double)cr * cy),
		      (float)(-(double)sr * cp)},
	      u[3] = {(float)((double)cr * sp * cy + (double)sr * sy), (float)((double)cr * sp * sy - (double)sr * cy),
		      (float)((double)cr * cp)};
	for (int i = 0; i < 3; i++)
		axis[0][i] = f[i], axis[1][i] = -r[i], axis[2][i] = u[i];
}

static const material_t *surf_material(const xsurf_t *sf)
{
	char name[80]; // model skins live in skins/ (scripts name them so too)
	snprintf(name, sizeof name, strchr(sf->material, '/') ? "%s" : "skins/%s", sf->material);
	return R_FindMaterial(name, MAT_MODEL);
}

// a model LOD's surfaces into g in world space, vertex colors lit by `lit` (rgbGen lightingDiffuse);
// with d, skinned as d's model dm
static void emit_model(geometry_t *g, const xlod_t *lod, const float origin[3], const float axis[3][3], const float scale[3],
		       const ent_light_t *lit, const dobj_t *d, int dm)
{
	for (int s = 0; s < lod->num_surfs; s++) {
		const xsurf_t *sf = &lod->surfs[s];
		const material_t *m = surf_material(sf);
		if (!drawn(m) || !sf->num_indices)
			continue;
		geo_reserve(g, sf->num_verts, sf->num_indices);
		int base = g->num_verts;
		for (int i = 0; i < sf->num_verts; i++) {
			const xvert_t *x = &sf->verts[i];
			bsp_vert_t *o = &g->verts[g->num_verts++];
			memset(o, 0, sizeof *o);
			float p[3], n[3];
			if (d)
				DObj_SkinVertex(d, dm, x, p, n);
			else
				memcpy(p, x->pos, sizeof p), memcpy(n, x->normal, sizeof n);
			for (int k = 0; k < 3; k++) {
				o->pos[k] = origin[k] + axis[0][k] * p[0] * scale[0] + axis[1][k] * p[1] * scale[1] +
					    axis[2][k] * p[2] * scale[2];
				o->normal[k] = axis[0][k] * n[0] + axis[1][k] * n[1] + axis[2][k] * n[2];
			}
			float c[3];
			R_LightVertex(lit, o->pos, o->normal, c);
			for (int k = 0; k < 3; k++)
				o->rgba[k] = (uint8_t)(c[k] * 255 + 0.5f);
			o->rgba[3] = 255;
			o->uv[0] = x->uv[0], o->uv[1] = x->uv[1];
		}
		g->items[g->num_items++] = (item_t){.mat = m, .lightmap = -1, .first = g->num_indices, .count = sf->num_indices};
		for (int i = 0; i < sf->num_indices; i++)
			g->indices[g->num_indices++] = base + sf->indices[i];
	}
}

// ---- marks (R_MarkFragments): the world's triangles by surface, clipped to a mark's box

#define SURF_NOIMPACT 0x10 // infoParms (0x558b84)
#define SURF_NOMARKS 0x20

static void add_mark_soup(const bsp_t *b, const bsp_soup_t *soup)
{
	static int cap;
	int ntris = soup->index_count / 3;
	if (!r.num_mark_soups)
		cap = 0;
	int first = r.num_mark_soups ? r.mark_soups[r.num_mark_soups - 1].first + r.mark_soups[r.num_mark_soups - 1].count : 0;
	if (first + ntris > cap) {
		cap = (first + ntris) * 2;
		r.mark_tris = realloc(r.mark_tris, cap * sizeof *r.mark_tris);
	}
	r.mark_soups = realloc(r.mark_soups, (r.num_mark_soups + 1) * sizeof *r.mark_soups);
	struct mark_soup_s *ms = &r.mark_soups[r.num_mark_soups++];
	ms->first = first, ms->count = ntris, ms->lightmap = soup->lightmap == NO_LIGHTMAP ? -1 : soup->lightmap;
	for (int k = 0; k < 3; k++)
		ms->mins[k] = 1e9f, ms->maxs[k] = -1e9f;
	for (int t = 0; t < ntris; t++) {
		struct mark_tri_s *mt = &r.mark_tris[first + t];
		memset(mt->normal, 0, sizeof mt->normal);
		for (int v = 0; v < 3; v++) {
			const bsp_vert_t *bv = &b->verts[soup->first_vertex + b->indices[soup->first_index + t * 3 + v]];
			memcpy(mt->xyz[v], bv->pos, 12);
			memcpy(mt->lm[v], bv->lm_uv, 8);
			for (int k = 0; k < 3; k++) {
				mt->normal[k] += bv->normal[k];
				ms->mins[k] = bv->pos[k] < ms->mins[k] ? bv->pos[k] : ms->mins[k];
				ms->maxs[k] = bv->pos[k] > ms->maxs[k] ? bv->pos[k] : ms->maxs[k];
			}
		}
	}
}

// keeps the part of polygon p (n points) where dot(x, normal) <= dist; returns the new count
static int clip_poly(poly_vert_t *p, int n, const float normal[3], float dist)
{
	poly_vert_t out[16];
	int m = 0;
	for (int i = 0; i < n; i++) {
		const poly_vert_t *a = &p[i], *b = &p[(i + 1) % n];
		float da = a->xyz[0] * normal[0] + a->xyz[1] * normal[1] + a->xyz[2] * normal[2] - dist,
		      db = b->xyz[0] * normal[0] + b->xyz[1] * normal[1] + b->xyz[2] * normal[2] - dist;
		if (da <= 0 && m < 16)
			out[m++] = *a;
		if ((da < 0 && db > 0) || (da > 0 && db < 0)) {
			if (m == 16)
				break;
			float f = da / (da - db);
			poly_vert_t *o = &out[m++];
			*o = *a;
			for (int k = 0; k < 3; k++)
				o->xyz[k] = a->xyz[k] + f * (b->xyz[k] - a->xyz[k]);
			for (int k = 0; k < 2; k++)
				o->lm[k] = a->lm[k] + f * (b->lm[k] - a->lm[k]);
		}
	}
	memcpy(p, out, m * sizeof *out);
	return m;
}

int R_MarkFragments(const float origin[3], const float axis[3][3], float radius, poly_vert_t *pts, int max_pts,
		    mark_frag_t *frags, int max_frags)
{
	// the box: radius across axis[1] and axis[2]; 32 above the surface, 20 into it (Q3's projection)
	float planes[6][4], reach = radius > 32 ? radius : 32;
	for (int k = 0; k < 3; k++) {
		planes[0][k] = axis[1][k], planes[1][k] = -axis[1][k];
		planes[2][k] = axis[2][k], planes[3][k] = -axis[2][k];
		planes[4][k] = axis[0][k], planes[5][k] = -axis[0][k];
	}
	for (int i = 0; i < 6; i++)
		planes[i][3] = planes[i][0] * origin[0] + planes[i][1] * origin[1] + planes[i][2] * origin[2] +
			       (i < 4 ? radius : i == 4 ? 32 : 20);
	int npts = 0, nfrags = 0;
	for (int s = 0; s < r.num_mark_soups && nfrags < max_frags; s++) {
		const struct mark_soup_s *ms = &r.mark_soups[s];
		int k = 0;
		while (k < 3 && ms->mins[k] <= origin[k] + reach && ms->maxs[k] >= origin[k] - reach)
			k++;
		if (k < 3)
			continue;
		for (int t = ms->first; t < ms->first + ms->count && nfrags < max_frags; t++) {
			const struct mark_tri_s *mt = &r.mark_tris[t];
			if (mt->normal[0] * axis[0][0] + mt->normal[1] * axis[0][1] + mt->normal[2] * axis[0][2] <= 0.1f * 3)
				continue; // facing away (the summed vertex normals: about 3 long)
			poly_vert_t p[16];
			int n = 3;
			memset(p, 0, 3 * sizeof *p);
			for (int v = 0; v < 3; v++)
				memcpy(p[v].xyz, mt->xyz[v], 12), memcpy(p[v].lm, mt->lm[v], 8);
			for (int i = 0; i < 6 && n >= 3; i++)
				n = clip_poly(p, n, planes[i], planes[i][3]);
			if (n < 3)
				continue;
			n = n > 10 ? 10 : n;
			if (npts + n > max_pts)
				return nfrags;
			memcpy(&pts[npts], p, n * sizeof *p);
			frags[nfrags++] = (mark_frag_t){.first = npts, .count = n, .lightmap = ms->lightmap};
			npts += n;
		}
	}
	return nfrags;
}

static int add_static_models(geometry_t *g, const bsp_t *b)
{
	model_cache_t *cache = NULL;
	int ncache = 0, count = 0;
	char v[1024];
	// last entity first, as the original's static model list (0x5050a0): the first model to
	// touch a light vis corner the cache lacks decides it for the others
	int num_ents = 0;
	for (const char *e = strchr(b->entities, '{'); e; e = strchr(e + 1, '{'))
		num_ents++;
	const char **ents = malloc((num_ents + 1) * sizeof *ents);
	num_ents = 0;
	for (const char *e = strchr(b->entities, '{'); e; e = strchr(e + 1, '{'))
		ents[num_ents++] = e;
	char(*names)[64] = calloc(num_ents + 1, sizeof *names);
	const char **list = calloc(num_ents + 1, sizeof *list);
	int nn = 0;
	for (int ei = num_ents - 1; ei >= 0; ei--) // the same filter as below
		if (Bsp_EntityValue(ents[ei], "classname", v, sizeof v) && !strcmp(v, "misc_model") &&
		    Bsp_EntityValue(ents[ei], "model", v, sizeof v) && !Q_stricmpn(v, "xmodel/", 7) && Q_stricmpn(v, "xmodel/shadow_", 14))
			SDL_strlcpy(names[nn], v + 7, sizeof *names), list[nn] = names[nn], nn++;
	prefetch_models(&cache, &ncache, list, nn);
	free(names), free(list);
	for (int ei = num_ents - 1; ei >= 0; ei--) {
		const char *e = ents[ei];
		if (!Bsp_EntityValue(e, "classname", v, sizeof v) || strcmp(v, "misc_model") ||
		    !Bsp_EntityValue(e, "model", v, sizeof v) || Q_stricmpn(v, "xmodel/", 7) ||
		    !Q_stricmpn(v, "xmodel/shadow_", 14))
			continue;
		xmodel_t *xm = cached_model(&cache, &ncache, v + 7);
		if (!xm || !xm->num_lods)
			continue;
		float origin[3] = {0, 0, 0}, angles[3] = {0, 0, 0}, scale[3] = {1, 1, 1}, axis[3][3];
		if (Bsp_EntityValue(e, "origin", v, sizeof v))
			sscanf(v, "%f %f %f", &origin[0], &origin[1], &origin[2]);
		if (Bsp_EntityValue(e, "angle", v, sizeof v) && atof(v) != 0)
			angles[1] = (float)atof(v);
		else if (Bsp_EntityValue(e, "angles", v, sizeof v))
			sscanf(v, "%f %f %f", &angles[0], &angles[1], &angles[2]);
		if (Bsp_EntityValue(e, "modelscale_vec", v, sizeof v))
			sscanf(v, "%f %f %f", &scale[0], &scale[1], &scale[2]);
		else if (Bsp_EntityValue(e, "modelscale", v, sizeof v))
			scale[0] = scale[1] = scale[2] = (float)atof(v);
		angle_axis(angles, axis);
		const xlod_t *lod = &xm->lods[0];
		// lit once at the middle of their bounds (posed LOD 0, 0x5029d0), like the original's
		// static models; lightingPrecalc goes into their entity color, unused by lightingDiffuse
		float mins[3] = {1e30f, 1e30f, 1e30f}, maxs[3] = {-1e30f, -1e30f, -1e30f}, center[3];
		for (int s = 0; s < lod->num_surfs; s++)
			for (int i = 0; i < lod->surfs[s].num_verts; i++)
				for (int k = 0; k < 3; k++) {
					const float *x = lod->surfs[s].verts[i].pos;
					float sa[3] = {axis[0][k] * scale[0], axis[1][k] * scale[1], axis[2][k] * scale[2]};
					float p = origin[k] + (float)((double)sa[0] * x[0] + (double)sa[1] * x[1] + (double)sa[2] * x[2]);
					mins[k] = p < mins[k] ? p : mins[k];
					maxs[k] = p > maxs[k] ? p : maxs[k];
				}
		for (int k = 0; k < 3; k++)
			center[k] = (mins[k] + maxs[k]) * 0.5f;
		ent_light_t lit;
		R_SetupStaticModelLighting(center, &lit);
		r.statics = realloc(r.statics, (r.num_statics + 1) * sizeof *r.statics);
		struct static_inst *si = &r.statics[r.num_statics++];
		memcpy(si->origin, origin, sizeof si->origin);
		memcpy(si->center, center, sizeof si->center);
		si->radius = 0.5f * sqrtf((maxs[0] - mins[0]) * (maxs[0] - mins[0]) + (maxs[1] - mins[1]) * (maxs[1] - mins[1]) +
					  (maxs[2] - mins[2]) * (maxs[2] - mins[2]));
		si->scale = scale[0], si->num_lods = xm->num_lods, si->lod = 0;
		si->num_cells = -1; // found once the cells are loaded
		for (int l = 0; l < xm->num_lods; l++) { // every LOD, the one drawn picked each frame
			si->lod_dist[l] = xm->lods[l].dist;
			int first_item = g->num_items;
			emit_model(g, &xm->lods[l], origin, axis, scale, &lit, NULL, 0);
			for (int k = first_item; k < g->num_items; k++)
				g->items[k].inst = r.num_statics, g->items[k].lod = l;
		}
		count++;
	}
	for (int i = 0; i < ncache; i++)
		XModel_Free(cache[i].model);
	free(cache);
	free(ents);
	return count;
}

// how dynamic lights reach a world surface (the original projects them in RB_StageIterator,
// 0x500a10): not past sort opaque, nor on nodlight or sky surfaces (0x20004). A material that
// collapses to one diffuse x lightmap stage gets a copy of it with the dlight image for the
// lightmap, added (CreateDlightStage 0x4fb3c0: blend one one, src_alpha one when the stage blended
// by alpha); the others the "dlightshader" (dlight image times the light's color over what is
// there: dst_color one, depth equal)
static int dlight_mode(const material_t *m, int surface_flags)
{
	if (m->sort > SORT_OPAQUE || surface_flags & 0x20004 || m->flags & MF_SKY || m->usage == MAT_MODEL || !m->num_stages)
		return DL_NONE;
	if (m->flags & MF_PER_LIGHT) // its perLight stages instead of the blob (0x500a10)
		return DL_PER_LIGHT;
	const stage_t *s = &m->stages[0];
	int blend = s->blend_src << 4 | s->blend_dst, collapsed;
	if (m->num_stages == 1)
		collapsed = s->num_bundles == 2 && s->bundles[1].map == MAP_LIGHTMAP && s->bundles[1].combine == COMBINE_MODULATE;
	else {
		const stage_t *l = &m->stages[1];
		collapsed = m->num_stages == 2 && s->num_bundles == 1 && l->num_bundles == 1 && l->bundles[0].map == MAP_LIGHTMAP &&
			    l->alpha_func == s->alpha_func &&
			    ((l->blend_src == BLEND_DST_COLOR && l->blend_dst == BLEND_ZERO) ||
			     (l->blend_src == BLEND_ZERO && l->blend_dst == BLEND_SRC_COLOR));
	}
	collapsed = collapsed && s->bundles[0].map == MAP_IMAGE &&
		    (blend == (BLEND_ONE << 4 | BLEND_ZERO) || blend == (BLEND_ONE << 4 | BLEND_ONE) ||
		     blend == (BLEND_SRC_ALPHA << 4 | BLEND_ONE) || blend == (BLEND_SRC_ALPHA << 4 | BLEND_ONE_MINUS_SRC_ALPHA));
	return collapsed ? DL_STAGE : DL_FALLBACK;
}

// a material that can draw from a texture array (one stage, an image and maybe the lightmap, no
// tcMod/animation/waves/deforms): its image, and in key what must match to share a draw (state, image
// size/format/mips); NULL when it can't
static SDL_GPUTexture *array_image(const material_t *m, int lightmap, int dlight, char key[192])
{
	const stage_t *st = &m->stages[0];
	if ((m->flags & (MF_SKY | MF_PER_LIGHT)) || m->num_stages != 1 || m->num_deforms || st->bundles[0].map != MAP_IMAGE ||
	    st->bundles[0].num_images != 1 || st->bundles[0].num_tcmods || st->bundles[0].tcgen != TCGEN_TEXTURE ||
	    (st->num_bundles > 1 && (st->bundles[1].map != MAP_LIGHTMAP || st->bundles[1].num_tcmods)) ||
	    st->rgbgen == RGBGEN_WAVE || st->alphagen == ALPHAGEN_WAVE)
		return NULL;
	SDL_GPUTexture *t = image_texture(st->bundles[0].images[0], st->bundles[0].nomip, st->bundles[0].picmip);
	const texture_t *tx = texture_record(t);
	if (!tx || !tx->width)
		return NULL;
	snprintf(key, 192, "%g %x %d %d %d %d %d %d %d %d %g %g %g %g %d %dx%d %d %d", m->sort > SORT_OPAQUE ? m->sort : 0.0,
		 pipeline_key(m, st), st->rgbgen, st->alphagen, st->alpha_func, st->bundles[0].clamp_s | st->bundles[0].clamp_t << 1,
		 st->num_bundles, st->num_bundles > 1 ? st->bundles[1].combine : 0, lightmap >= 0, dlight, st->color[0], st->color[1],
		 st->color[2], st->alpha, m->flags & MF_NOFOG, tx->width, tx->height, tx->format, tx->levels);
	return t;
}

// pseudo-bindless: the world's batches that differ only in their image (one stage, an image and the
// lightmap, no tcMod/animation/waves) merged by (state, image size/format/mips): one texture array
// per group, each vertex's layer in its lm_uv.y (stage.vert), one batch drawing them all where the
// first was. Blended ones only within their sort: the order between materials of one sort is by
// pointer already (the original's by shader index), the members keep theirs inside the draw
static void merge_groups(bsp_vert_t *verts, const uint32_t *idx)
{
	typedef struct {
		char key[192];
		int first; // its first batch
		SDL_GPUTexture *textures[256];
		int num_textures;
	} group_t;
	group_t *gr = calloc(256, sizeof *gr);
	int ng = 0, *gof = malloc(r.num_batches * sizeof *gof), *layer = malloc(r.num_batches * sizeof *layer);
	for (int i = 0; i < r.num_batches; i++) {
		gof[i] = -1;
		const batch_t *bt = &r.batches[i];
		char key[192];
		SDL_GPUTexture *t = bt->model ? NULL : array_image(bt->mat, bt->lightmap, bt->dlight, key);
		if (!t)
			continue;
		int g = 0;
		while (g < ng && strcmp(gr[g].key, key))
			g++;
		if (g == ng) {
			if (ng == 256)
				continue;
			SDL_strlcpy(gr[ng].key, key, sizeof gr[ng].key);
			gr[ng].first = i;
			ng++;
		}
		int l = 0;
		while (l < gr[g].num_textures && gr[g].textures[l] != t)
			l++;
		if (l == gr[g].num_textures) {
			if (l == 256)
				continue;
			gr[g].textures[gr[g].num_textures++] = t;
		}
		gof[i] = g, layer[i] = l;
	}
	// the arrays: the images copied in on the GPU, every mip
	int *gid = malloc(ng * sizeof *gid), count[256] = {0};
	for (int i = 0; i < r.num_batches; i++)
		if (gof[i] >= 0)
			count[gof[i]]++;
	r.groups = calloc(ng + 1, sizeof *r.groups);
	for (int g = 0; g < ng; g++) {
		SDL_GPUTexture *a = count[g] < 2 ? NULL : texture_array(gr[g].textures, gr[g].num_textures); // < 2: nothing to merge
		gid[g] = a ? r.num_groups : -1;
		if (a)
			r.groups[r.num_groups++] = a;
	}
	// the batches again: a merged one where each group's first was, holding its members' pieces
	batch_t *nb = calloc(r.num_batches + 1, sizeof *nb);
	struct piece *np = malloc((r.num_pieces + 1) * sizeof *np);
	r.members = calloc(r.num_batches + 1, sizeof *r.members);
	int n = 0, npc = 0;
	for (int i = 0; i < r.num_batches; i++) {
		int g = gof[i];
		if (g >= 0 && gid[g] < 0)
			g = -1;
		if (g >= 0 && gr[g].first != i)
			continue; // in its group's batch
		batch_t b = r.batches[i];
		b.group = g >= 0 ? gid[g] : -1;
		b.first_piece = npc, b.num_pieces = 0;
		if (g < 0) {
			memcpy(np + npc, r.pieces + r.batches[i].first_piece, r.batches[i].num_pieces * sizeof *np);
			npc += r.batches[i].num_pieces, b.num_pieces = r.batches[i].num_pieces;
		} else {
			b.first_member = r.num_members, b.num_members = 0, b.num_indices = 0;
			for (int j = i; j < r.num_batches; j++) {
				if (gof[j] != g)
					continue;
				const batch_t *o = &r.batches[j];
				r.members[r.num_members++] = *o, b.num_members++;
				memcpy(np + npc, r.pieces + o->first_piece, o->num_pieces * sizeof *np);
				npc += o->num_pieces, b.num_pieces += o->num_pieces;
				for (int k = 0; k < 3; k++)
					b.mins[k] = fminf(b.mins[k], o->mins[k]), b.maxs[k] = fmaxf(b.maxs[k], o->maxs[k]);
				for (uint32_t x = o->first_index; x < o->first_index + o->num_indices; x++) // the layer, once per vertex
					if (verts[idx[x]].lm_uv[1] < 1.5f)
						verts[idx[x]].lm_uv[1] += 2.0f * (layer[j] + 1);
			}
		}
		nb[n++] = b;
	}
	free(r.batches), free(r.pieces);
	r.batches = nb, r.num_batches = n, r.pieces = np, r.num_pieces = npc;
	free(gr), free(gof), free(layer), free(gid);
}

// 0x42dd30: one Newton step from the 0x5f3759df guess
static void fast_normalize(float v[3])
{
	union {
		float f;
		int32_t i;
	} u = {.f = (float)((double)v[0] * v[0] + (double)v[1] * v[1] + (double)v[2] * v[2])};
	float l = u.f;
	u.i = 0x5f3759df - (u.i >> 1);
	float k = (float)((1.5 - (double)u.f * u.f * l * 0.5) * u.f);
	v[0] *= k, v[1] *= k, v[2] *= k;
}

// the tangents dlight.vert projects lights on (r_dlightQuality 1), each soup's own as the loader
// stores them (0x4da2e0 through 0x515680): per triangle the positions weighted by the t
// differences (0x5155d0), fast normalized, summed per vertex, normalized again where triangles
// share it; the binormal N x T comes in dlight.vert
void R_SoupTangents(const bsp_t *b, float (*tan)[3])
{
	uint8_t *shared = calloc((size_t)b->num_verts + 1, 1);
	for (int s = 0; s < b->num_soups; s++) {
		const bsp_soup_t *soup = &b->soups[s];
		const bsp_vert_t *v = &b->verts[soup->first_vertex];
		const uint16_t *ix = &b->indices[soup->first_index];
		float(*t)[3] = &tan[soup->first_vertex];
		uint8_t *c = &shared[soup->first_vertex];
		for (int i = 0; i + 2 < soup->index_count; i += 3) {
			int a = ix[i], e = ix[i + 1], d = ix[i + 2];
			if (a >= soup->vertex_count || e >= soup->vertex_count || d >= soup->vertex_count)
				continue;
			float w0 = v[e].uv[1] - v[d].uv[1], w1 = v[d].uv[1] - v[a].uv[1], w2 = v[a].uv[1] - v[e].uv[1], f[3];
			for (int k = 0; k < 3; k++)
				f[k] = (float)((double)w2 * v[d].pos[k] + (double)w1 * v[e].pos[k] + (double)w0 * v[a].pos[k]);
			fast_normalize(f);
			const int tri[3] = {a, e, d};
			for (int j = 0; j < 3; j++) {
				for (int k = 0; k < 3; k++)
					t[tri[j]][k] += f[k];
				c[tri[j]] += c[tri[j]] < 2;
			}
		}
		for (int i = 0; i < soup->vertex_count; i++)
			if (c[i] > 1)
				VectorNormalize(t[i]);
	}
	free(shared);
}

int R_LoadWorld(const char *map, const bsp_t *b)
{
	if (!strcmp(r.map, map))
		return 1;
	static int pak_gen;
	if (pak_gen != FS_PakGeneration()) // a server's paks may bring their own materials
		pak_gen = FS_PakGeneration(), R_InitMaterials();
	if (r.map[0])
		free_world();
	int64_t t0 = SDL_GetTicks();
	geometry_t g = {0};
	geo_reserve(&g, b->num_verts, b->num_indices);
	memcpy(g.verts, b->verts, (size_t)b->num_verts * sizeof *b->verts);
	g.num_verts = b->num_verts;

	// every model's soups: the world, and the inline models drawn where their entities are
	const char *sky_box = NULL, *sunfile = NULL;
	for (int mi = 0; mi < b->num_models; mi++)
	for (uint32_t i = 0; i < b->models[mi].num_soups; i++) {
		const bsp_soup_t *soup = &b->soups[b->models[mi].first_soup + i];
		const material_t *m = R_FindMaterial(b->materials[soup->material].name,
						     soup->lightmap != NO_LIGHTMAP ? MAT_LIGHTMAP : MAT_VERTEX);
		if (m->flags & MF_SKY && m->sky_box[0] && !sky_box)
			sky_box = m->sky_box;
		if (m->flags & MF_SKY && m->sunfile[0] && !sunfile)
			sunfile = m->sunfile;
		if (m->flags & MF_SKY && !mi) {
			r.sky_soups = realloc(r.sky_soups, (r.num_sky_soups + 1) * sizeof *r.sky_soups);
			r.sky_soups[r.num_sky_soups++] = b->models[mi].first_soup + i;
		}
		if (!drawn(m) || !soup->index_count)
			continue;
		if (!mi && !(b->materials[soup->material].surface_flags & (SURF_NOIMPACT | SURF_NOMARKS)))
			add_mark_soup(b, soup);
		geo_reserve(&g, 0, soup->index_count);
		if (soup->lightmap != NO_LIGHTMAP) // its page in the lightmap coordinate (stage.vert)
			for (uint32_t v = soup->first_vertex; v < soup->first_vertex + soup->vertex_count; v++)
				g.verts[v].lm_uv[0] += 2.0f * soup->lightmap;
		g.items[g.num_items++] = (item_t){.mat = m,
						  .model = mi,
						  .soup = mi ? 0 : (int)i + 1,
						  .lightmap = soup->lightmap == NO_LIGHTMAP ? -1 : 0,
						  .first = g.num_indices,
						  .count = soup->index_count,
						  .dlight = dlight_mode(m, b->materials[soup->material].surface_flags)};
		for (int j = 0; j < soup->index_count; j++)
			g.indices[g.num_indices++] = soup->first_vertex + b->indices[soup->first_index + j];
	}
	R_LoadLights(b);
	R_LoadCells(b);
	r.world_gen++;
	r.fog_faded = 0;
	free(r.surf_vis), free(r.cell_vis);
	r.surf_vis = calloc(b->num_soups + 1, 1), r.cell_vis = calloc(R_NumCells() + 1, 1);
	int models = add_static_models(&g, b);

	// batches: items in sort order, runs of one (material, lightmap) merged
	qsort(g.items, g.num_items, sizeof *g.items, item_cmp);
	int64_t t_dec = SDL_GetTicks();
	for (int i = 0; i < g.num_items; i++)
		queue_material_images(g.items[i].mat);
	static const char *const sky_suffix[6] = {"rt", "bk", "lf", "ft", "up", "dn"};
	for (int f = 0; f < 6 && sky_box; f++) {
		char name[80];
		snprintf(name, sizeof name, "%s_%s", sky_box, sky_suffix[f]);
		queue_image(name, 1, 1); // as load_sky
	}
	int decoded = num_pre;
	predecode();
	t_dec = SDL_GetTicks() - t_dec;
	uint32_t *idx = malloc(((size_t)g.num_indices + 1) * sizeof *idx), n = 0;
	r.batches = calloc(g.num_items + 1, sizeof *r.batches);
	r.num_models = b->num_models;
	r.model_batches = calloc(r.num_models + 1, sizeof *r.model_batches);
	for (int i = 0; i < g.num_items; i++) {
		const item_t *it = &g.items[i];
		if (!it->model && it->mat->num_deforms) { // ponytail: inline models' deforms not applied
			add_deform_surf(&g, it);
			load_material_images(it->mat);
			continue;
		}
		batch_t *last = r.num_batches ? &r.batches[r.num_batches - 1] : NULL;
		if (!last || last->mat != it->mat || last->lightmap != it->lightmap || last->model != it->model ||
		    last->dlight != it->dlight || !last->inst_batch != !it->inst) {
			r.batches[r.num_batches++] = (batch_t){.mat = it->mat,
							       .lightmap = it->lightmap,
							       .model = it->model,
							       .first_index = n,
							       .dlight = it->dlight,
							       .inst_batch = it->inst != 0,
							       .mins = {1e9f, 1e9f, 1e9f},
							       .maxs = {-1e9f, -1e9f, -1e9f}};
			load_material_images(it->mat);
		}
		batch_t *bt = &r.batches[r.num_batches - 1];
		for (uint32_t j = 0; j < it->count; j++) {
			const float *v = g.verts[g.indices[it->first + j]].pos;
			for (int k = 0; k < 3; k++) {
				bt->mins[k] = v[k] < bt->mins[k] ? v[k] : bt->mins[k];
				bt->maxs[k] = v[k] > bt->maxs[k] ? v[k] : bt->maxs[k];
			}
		}
		if (!it->model) { // the world: culled piece by piece
			if (!bt->num_pieces)
				bt->first_piece = r.num_pieces;
			bt->num_pieces++;
			r.pieces = realloc(r.pieces, (r.num_pieces + 1) * sizeof *r.pieces);
			struct piece *pc = &r.pieces[r.num_pieces++];
			*pc = (struct piece){n, it->count, it->inst - 1, it->lod, it->soup, {1e9f, 1e9f, 1e9f}, {-1e9f, -1e9f, -1e9f}};
			for (uint32_t j = 0; j < it->count; j++) {
				const float *v = g.verts[g.indices[it->first + j]].pos;
				for (int k = 0; k < 3; k++)
					pc->mins[k] = v[k] < pc->mins[k] ? v[k] : pc->mins[k], pc->maxs[k] = v[k] > pc->maxs[k] ? v[k] : pc->maxs[k];
			}
		}
		memcpy(idx + n, g.indices + it->first, it->count * sizeof *idx);
		n += it->count;
		bt->num_indices += it->count;
	}
	for (int i = 0; i < r.num_batches; i++)
		r.batches[i].group = -1;
	merge_groups(g.verts, idx);
	for (int m = 0, bi = 0; m <= r.num_models; m++) { // batches are in model order
		while (bi < r.num_batches && r.batches[bi].model < m)
			bi++;
		r.model_batches[m] = bi;
	}
	r.vbuf = create_buffer(SDL_GPU_BUFFERUSAGE_VERTEX, g.verts, (size_t)g.num_verts * sizeof *g.verts);
	float(*tan)[3] = calloc((size_t)g.num_verts + 1, sizeof *tan);
	R_SoupTangents(b, tan);
	r.tbuf = create_buffer(SDL_GPU_BUFFERUSAGE_VERTEX, tan, ((size_t)g.num_verts + 1) * sizeof *tan);
	free(tan);
	r.ibuf = create_buffer(SDL_GPU_BUFFERUSAGE_INDEX, idx, (n ? n : 1) * sizeof *idx);
	free(idx);
	free(g.verts);
	free(g.indices);
	free(g.items);
	if (sky_box)
		load_sky(sky_box);
	R_SunLoad(b, sunfile); // the sky's sun file (0x4dd424)

	r.num_lightmaps = b->num_lightmaps;
	r.lightmap_array = b->num_lightmaps ? lightmap_array(b->lightmaps, LIGHTMAP_SIZE, b->num_lightmaps) : NULL;
	flush_uploads();
	predecode_done();
	SDL_strlcpy(r.map, map, sizeof r.map);
	int missing = 0;
	for (int i = 0; i < r.num_textures; i++)
		missing += r.textures[i].tex == r.missing;
	Com_Printf("R_LoadWorld: %s: %d batches, %u triangles, %d deformed surfaces, %d models (%d vis misses), %d lightmaps, %d images (%d missing, %d decoded ahead in %d ms), sky %s, %d ms\n",
		   map, r.num_batches, n / 3, num_deform_surfs, models, r_lightvis_misses, b->num_lightmaps, r.num_textures, missing,
		   decoded, (int)t_dec, sky_box ? sky_box : "none", (int)(SDL_GetTicks() - t0));
	return 1;
}

// column-major view-projection: Q3 axes (x forward, y left, z up), angles pitch/yaw/roll in
// degrees, fov_y in degrees, reversed Z with an infinite far plane
void R_ViewMatrix(float m[16], const float origin[3], const float angles[3], float fov_y, float aspect)
{
	float p = angles[0] * (float)M_PI / 180, y = angles[1] * (float)M_PI / 180, ro = angles[2] * (float)M_PI / 180;
	float sp = sinf(p), cp = cosf(p), sy = sinf(y), cy = cosf(y), sr = sinf(ro), cr = cosf(ro);
	float fwd[3] = {cp * cy, cp * sy, -sp};
	float right[3] = {-sr * sp * cy + cr * sy, -sr * sp * sy - cr * cy, -sr * cp};
	float up[3] = {cr * sp * cy + sr * sy, cr * sp * sy - sr * cy, cr * cp};
	float f = 1 / tanf(fov_y * (float)M_PI / 360), near = 4;
	const float *rows[4] = {right, up, NULL, fwd};
	float scale[4] = {f / aspect, f, 0, 1};
	memset(m, 0, 16 * sizeof *m);
	for (int row = 0; row < 4; row++) {
		if (!rows[row])
			continue;
		for (int c = 0; c < 3; c++)
			m[c * 4 + row] = scale[row] * rows[row][c];
		m[12 + row] = -scale[row] * (rows[row][0] * origin[0] + rows[row][1] * origin[1] + rows[row][2] * origin[2]);
	}
	m[12 + 2] = near; // clip z = near, clip w = distance along forward
}

// ---- stage state per frame

// the renderer's 4D value noise (0x4dd4f0, its tables at init 0x4dd490: srand(1001), MSVC rand):
// a value per lattice point through a permutation, trilinear in x, y, z then linear in t
static float noise_table[256];
static int noise_perm[256];

static void noise_init(void)
{
	uint32_t seed = 1001;
	for (int i = 0; i < 256; i++) {
		seed = seed * 214013 + 2531011;
		double v = (double)((seed >> 16) & 0x7fff) * 3.0518509447574615e-05; // 1 / RAND_MAX as a float
		noise_table[i] = (float)(v + v - 1);
		seed = seed * 214013 + 2531011;
		noise_perm[i] = (int)((seed >> 16) & 0x7fff) >> 7; // rand() * 256 / 32768
	}
}

static float noise_at(int x, int y, int z, int t)
{
	return noise_table[noise_perm[(x + noise_perm[(y + noise_perm[(z + noise_perm[t & 255]) & 255]) & 255]) & 255]];
}

float R_Noise4(float x, float y, float z, float t)
{
	static int ready;
	if (!ready)
		noise_init(), ready = 1;
	// the integer parts as the original rounds x - 0.5 (to nearest even: 3.0 gives 2, a fraction of 1)
	float p[4] = {x, y, z, t}, f[4];
	int i[4];
	for (int k = 0; k < 4; k++)
		i[k] = (int)lrint((double)p[k] - 0.5), f[k] = p[k] - (float)i[k];
	float v[2];
	for (int dt = 0; dt < 2; dt++) {
		float zv[2];
		for (int dz = 0; dz < 2; dz++) {
			float yv[2];
			for (int dy = 0; dy < 2; dy++)
				yv[dy] = noise_at(i[0], i[1] + dy, i[2] + dz, i[3] + dt) * (1 - f[0]) +
					 noise_at(i[0] + 1, i[1] + dy, i[2] + dz, i[3] + dt) * f[0];
			zv[dz] = yv[0] * (1 - f[1]) + yv[1] * f[1];
		}
		v[dt] = zv[0] * (1 - f[2]) + zv[1] * f[2];
	}
	return v[0] * (1 - f[3]) + v[1] * f[3];
}

// Q3's waveforms over one period; noise (0x514c00): base + noise((time + phase) * freq) * amp
static float wave_value(const wave_t *w, float time)
{
	if (w->func == WAVE_NOISE)
		return w->base + R_Noise4(0, 0, 0, (time + w->phase) * w->freq) * w->amp;
	float x = w->phase + time * w->freq, f = x - floorf(x), v;
	switch (w->func) {
	case WAVE_TRIANGLE:
		v = f < 0.25f ? f * 4 : f < 0.75f ? 2 - f * 4 : f * 4 - 4;
		break;
	case WAVE_SQUARE:
		v = f < 0.5f ? 1 : -1;
		break;
	case WAVE_SAWTOOTH:
		v = f;
		break;
	case WAVE_INVSAWTOOTH:
		v = 1 - f;
		break;
	default:
		v = sinf(f * 2 * (float)M_PI);
	}
	return w->base + v * w->amp;
}

// m = op * m for 2x3 affine texture matrices (s' = m[0].st + m[0][2])
static void affine_apply(float m[2][3], const float op[2][3])
{
	float t[2][3];
	for (int i = 0; i < 2; i++) {
		t[i][0] = op[i][0] * m[0][0] + op[i][1] * m[1][0];
		t[i][1] = op[i][0] * m[0][1] + op[i][1] * m[1][1];
		t[i][2] = op[i][0] * m[0][2] + op[i][1] * m[1][2] + op[i][2];
	}
	memcpy(m, t, sizeof t);
}

static void bundle_uniform(const bundle_t *b, float time, ubundle_t *u)
{
	float pre[2][3] = {{1, 0, 0}, {0, 1, 0}}, post[2][3] = {{1, 0, 0}, {0, 1, 0}}, (*m)[3] = pre;
	memset(u, 0, sizeof *u);
	u->mode[0] = b->tcgen;
	for (int i = 0; i < b->num_tcmods; i++) {
		const tcmod_t *t = &b->tcmods[i];
		float op[2][3] = {{1, 0, 0}, {0, 1, 0}};
		switch (t->type) {
		case TCMOD_SCROLL: // kept to one period like Q3
			op[0][2] = t->p[0] * time - floorf(t->p[0] * time);
			op[1][2] = t->p[1] * time - floorf(t->p[1] * time);
			break;
		case TCMOD_SCALE:
			op[0][0] = t->p[0];
			op[1][1] = t->p[1];
			break;
		case TCMOD_ROTATE: {
			float a = -t->p[0] * time * (float)M_PI / 180, s = sinf(a), c = cosf(a);
			float rot[2][3] = {{c, -s, 0.5f - 0.5f * c + 0.5f * s}, {s, c, 0.5f - 0.5f * s - 0.5f * c}};
			memcpy(op, rot, sizeof op);
			break;
		}
		case TCMOD_STRETCH: {
			float v = wave_value(&t->wave, time), p = v != 0 ? 1 / v : 1;
			float st[2][3] = {{p, 0, 0.5f - 0.5f * p}, {0, p, 0.5f - 0.5f * p}};
			memcpy(op, st, sizeof op);
			break;
		}
		case TCMOD_TRANSFORM: {
			float tr[2][3] = {{t->p[0], t->p[2], t->p[4]}, {t->p[1], t->p[3], t->p[5]}};
			memcpy(op, tr, sizeof op);
			break;
		}
		case TCMOD_SWAP: {
			float sw[2][3] = {{0, 1, 0}, {-1, 0, 1}};
			memcpy(op, sw, sizeof op);
			break;
		}
		case TCMOD_ENTITY_TRANSLATE: // ponytail: no entity hands us a texture offset: zero, no move
			continue;
		case TCMOD_TURB:
			if (m == pre) { // ponytail: one turb per bundle; later ones are dropped
				u->mode[1] = 1;
				u->turb[0] = t->wave.amp;
				u->turb[1] = t->wave.phase + time * t->wave.freq;
				m = post;
			}
			continue;
		}
		affine_apply(m, op);
	}
	memcpy(u->pre_s, pre[0], 12), memcpy(u->pre_t, pre[1], 12);
	memcpy(u->post_s, post[0], 12), memcpy(u->post_t, post[1], 12);
	memcpy(u->vec_s, b->tcgen_vec[0], 12), memcpy(u->vec_t, b->tcgen_vec[1], 12);
}

static void stage_uniform(const stage_t *s, float time, ustage_t *u)
{
	float c = 1;
	memset(u, 0, sizeof *u);
	switch (s->rgbgen) {
	case RGBGEN_IDENTITY_LIGHTING:
	case RGBGEN_ENTITY:
		c = 0.5f;
		break;
	case RGBGEN_LIGHTING_DIFFUSE: // static models: their precalculated light in the vertex colors
		u->mode[0] = 1;
		break;
	case RGBGEN_VERTEX: // times identityLighting
		u->mode[0] = 1;
		c = 0.5f;
		break;
	case RGBGEN_EXACT_VERTEX:
		u->mode[0] = 1;
		break;
	case RGBGEN_ONE_MINUS_VERTEX:
		u->mode[0] = 2;
		break;
	case RGBGEN_WAVE:
		c = wave_value(&s->rgb_wave, time);
		c = c < 0 ? 0 : c > 1 ? 1 : c;
		break;
	}
	for (int i = 0; i < 3; i++)
		u->color[i] = s->rgbgen == RGBGEN_CONST ? s->color[i] : c;
	u->color[3] = 1;
	if (s->alphagen == ALPHAGEN_VERTEX)
		u->mode[1] = 1;
	else if (s->alphagen == ALPHAGEN_ONE_MINUS_VERTEX)
		u->mode[1] = 2;
	else if (s->alphagen == ALPHAGEN_CONST)
		u->color[3] = s->alpha;
	else if (s->alphagen == ALPHAGEN_WAVE) {
		float a = wave_value(&s->alpha_wave, time);
		u->color[3] = a < 0 ? 0 : a > 1 ? 1 : a;
	}
	u->mode[2] = s->alpha_func;
	u->mode[3] = s->num_bundles | (s->num_bundles > 1 ? s->bundles[1].combine : 0) << 4 |
		     (s->num_bundles > 2 ? s->bundles[2].combine : 0) << 8;
	for (int j = 1; j < s->num_bundles; j++) {
		u->env[(j - 1) * 2] = s->bundles[j].env[0], u->env[(j - 1) * 2 + 1] = s->bundles[j].env[1];
		memcpy(u->env_const[j - 1], s->bundles[j].env_const, sizeof u->env_const[0]);
	}
}

static float zfar(void) // r_zfar (cheat): 0 off
{
	static cvar_t *v;
	if (!v)
		v = Cvar_Get("r_zfar", "0", CVAR_CHEAT);
	return v->value > 0 ? v->value : 0;
}

// GL fog for a world stage (0x4d28e0): radial (GL_EYE_RADIAL_NV, the r_nv_fogdist_mode default),
// color times identityLight, black where the stage adds (dst blend one, 0x4d2ad0); the sky and
// nofog materials go unfogged. Nothing is clipped per pixel: the original's projection has no far
// plane (0x4d3cb0); a cull fog's end (or r_zfar, which also sets GL_FOG_END) is the walk's far
// plane (view_vis): what lies wholly past it isn't drawn, what crosses it is drawn whole
static void stage_fog(const material_t *m, const stage_t *s, ustage_t *u)
{
	static cvar_t *fog;
	if (!fog)
		fog = Cvar_Get("r_fog", "1", CVAR_ARCHIVE);
	if (!r.fog.mode || r.drawing_2d || m->flags & (MF_SKY | MF_NOFOG) || !fog->integer)
		return;
	for (int i = 0; i < 3 && s->blend_dst != BLEND_ONE; i++)
		u->fog_color[i] = r.fog.color[i] * 0.5f;
	u->fog[0] = r.fog.mode, u->fog[1] = r.fog.start, u->fog[2] = zfar() ? zfar() : r.fog.end, u->fog[3] = r.fog.density;
}

// this frame's fog (R_SetFrameFog 0x4d39e0): linear and exp fogs don't blend into each other
static void frame_fog(int time)
{
	if (!r.fog_t1 || r.fog_t1 < time || r.fog_from.mode != r.fog_to.mode) {
		r.fog = r.fog_to, r.fog_t1 = 0;
		return;
	}
	float f = (float)(time - r.fog_t0) / (r.fog_t1 - r.fog_t0 > 0 ? r.fog_t1 - r.fog_t0 : 1);
	f = f > 1 ? 1 : f;
	const struct fog_s *a = &r.fog_from, *b = &r.fog_to;
	r.fog.mode = b->mode, r.fog_faded = 1;
	r.fog.start = a->start + (b->start - a->start) * f, r.fog.end = a->end + (b->end - a->end) * f;
	r.fog.density = a->density + (b->density - a->density) * f;
	for (int k = 0; k < 3; k++)
		r.fog.color[k] = a->color[k] + (b->color[k] - a->color[k]) * f;
}

// the cgame's CG_ParseFog and R_SetFog (0x4d2b50), then this frame's fog. One value fades the fog
// out, which the renderer does at once; else the new fog, reached over the transition's ms from
// this frame's, but only once a transition has run since the map loaded (the first one is
// instant, docs/quirks.md)
void R_SetFog(const char *fogvars, int time)
{
	if (!fogvars)
		fogvars = "";
	if (strcmp(fogvars, r.fogvars)) {
		SDL_strlcpy(r.fogvars, fogvars, sizeof r.fogvars);
		float near, far, density, c[3];
		int ms = 0;
		if (sscanf(fogvars, "%f %f %f %f %f %f %d", &near, &far, &density, &c[0], &c[1], &c[2], &ms) < 6)
			memset(&r.fog_to, 0, sizeof r.fog_to), r.fog_t1 = 0;
		else {
			struct fog_s to = {density < 1 ? 2 : 1, (int)near, (int)far, density < 1 ? density : 1, {c[0], c[1], c[2]}};
			r.fog_from = r.fog_faded ? r.fog : to, r.fog_to = to;
			r.fog_t0 = time, r.fog_t1 = ms ? time + ms : 0;
		}
	}
	frame_fog(time);
}

int R_FrameFog(float out[3])
{
	out[0] = r.fog.start, out[1] = r.fog.end, out[2] = r.fog.density;
	return r.fog.mode;
}

// a material's images loaded before a frame draws it, again after the textures were freed (a world
// change frees them all: the 2D materials' images came back mid-frame, their uploads submitted after
// the frame that sampled them: garbage on the connect screen)
static void images_now(const material_t *m)
{
	if (m->images_gen == r.tex_gen + 1)
		return;
	load_material_images(m);
	flush_uploads();
	((material_t *)m)->images_gen = r.tex_gen + 1;
}

static SDL_GPUTextureSamplerBinding bundle_binding(const bundle_t *b, float time)
{
	SDL_GPUTexture *t;
	if (b->map == MAP_LIGHTMAP || b->map == MAP_WHITE || b->map == MAP_WATER) // a lightmap: from the array (draw_stages)
		t = r.white;
	else {
		int frame = b->num_images > 1 ? (int)(time * b->anim_freq) % b->num_images : 0;
		bundle_t *c = (bundle_t *)b; // the lookup by name, once per generation
		if (c->tex_gen != r.tex_gen + 1)
			memset(c->tex, 0, sizeof c->tex), c->tex_gen = r.tex_gen + 1;
		if (!c->tex[frame])
			c->tex[frame] = image_texture(b->images[frame], b->nomip, b->picmip);
		t = c->tex[frame];
	}
	return (SDL_GPUTextureSamplerBinding){.texture = t, .sampler = r.samplers[b->clamp_s | b->clamp_t << 1]};
}

static struct { // the last single-stage draw's state: a draw with the same one only draws
	SDL_GPURenderPass *pass;
	const material_t *m;
	int lightmap, drawing_2d;
	float time;
	uint32_t extra_key;
} last_draw;

static SDL_GPUTexture *draw_group; // set while a merged material group draws: its texture array

// a waterMap stage (water.frag): the normal map's coordinates from bundle 0, the stage color, the eye
static void draw_water(SDL_GPUCommandBuffer *cmd, SDL_GPURenderPass *pass, const material_t *m, const stage_t *s,
		       uint32_t first_index, uint32_t num_indices, float time, uint32_t extra_key)
{
	int slot = water_slot(s);
	SDL_GPUTexture *c0 = cube_texture(s->cube[0]), *c1 = cube_texture(s->cube[1]);
	if (slot < 0 || !c0 || !c1)
		return;
	r.waters[slot].seen = 1;
	// not drawn last frame: its image from a command buffer of its own, submitted now, so before
	// this frame's (a copy pass can't go inside the render pass)
	SDL_GPUCommandBuffer *up = r.waters[slot].time != (int)(time * 1000) ? SDL_AcquireGPUCommandBuffer(r.dev) : NULL;
	if (up) {
		water_update(up, slot, (int)(time * 1000));
		SDL_SubmitGPUCommandBuffer(up);
	}
	struct {
		ustage_t st;
		float eye[4];
	} u = {.eye = {r.eye[0], r.eye[1], r.eye[2], 0}};
	ubundle_t ub[3];
	bundle_uniform(&s->bundles[0], time, &ub[0]);
	ub[0].mode[3] = (m->flags & MF_POLYGON_OFFSET) != 0;
	ub[1] = ub[2] = ub[0];
	stage_uniform(s, time, &u.st);
	stage_fog(m, s, &u.st);
	u.st.mode[3] = s->water_alpha;
	SDL_GPUTextureSamplerBinding tex[3] = {{.texture = r.waters[slot].tex, .sampler = r.samplers[0]},
					       {.texture = c0, .sampler = r.samplers[3]},
					       {.texture = c1, .sampler = r.samplers[3]}};
	bind_pipeline(pass, pipeline(pipeline_key(m, s) | extra_key | PK_WATER));
	push_vertex_uniform(cmd, 1, ub, sizeof ub);
	push_fragment_uniform(cmd, 0, &u, sizeof u);
	SDL_BindGPUFragmentSamplers(pass, 0, tex, 3);
	gs.num_tex = -1; // the stage samplers' cache no longer holds
	draw_indexed(pass, num_indices, 1, first_index, 0, 0);
	last_draw.m = NULL;
}

static void draw_stages(SDL_GPUCommandBuffer *cmd, SDL_GPURenderPass *pass, const material_t *m, int lightmap,
			uint32_t first_index, uint32_t num_indices, float time, uint32_t extra_key)
{
	if (m->num_stages == 1 && last_draw.pass == pass && last_draw.m == m && last_draw.lightmap == lightmap && !draw_group &&
	    last_draw.time == time && last_draw.extra_key == extra_key && last_draw.drawing_2d == r.drawing_2d) {
		draw_indexed(pass, num_indices, 1, first_index, 0, 0);
		return;
	}
	last_draw.m = m->num_stages == 1 && !m->stages[0].per_light ? m : NULL;
	last_draw.pass = pass, last_draw.lightmap = lightmap, last_draw.time = time, last_draw.extra_key = extra_key;
	last_draw.drawing_2d = r.drawing_2d;
	for (int i = 0; i < m->num_stages; i++) {
		const stage_t *s = &m->stages[i];
		if (s->per_light) // the light pass's only (0x500e40)
			continue;
		if (s->water) {
			draw_water(cmd, pass, m, s, first_index, num_indices, time, extra_key);
			continue;
		}
		ubundle_t ub[3];
		ustage_t us;
		SDL_GPUTextureSamplerBinding tex[5] = {[2] = {.texture = r.white_array, .sampler = r.samplers[0]},
						       [3] = {.texture = r.white_array, .sampler = r.samplers[0]}};
		static const int unit[3] = {0, 1, 4}; // each bundle's sampler (2, 3: the arrays)
		for (int j = 0; j < 3; j++) {
			const bundle_t *b = &s->bundles[j < s->num_bundles ? j : 0];
			bundle_uniform(b, time, &ub[j]);
			tex[unit[j]] = bundle_binding(b, time);
			if (b->map == MAP_LIGHTMAP && lightmap >= 0 && r.lightmap_array) {
				ub[j].mode[2] = 1;
				tex[2] = (SDL_GPUTextureSamplerBinding){.texture = r.lightmap_array, .sampler = tex[unit[j]].sampler};
			}
		}
		ub[0].mode[3] = (m->flags & MF_POLYGON_OFFSET) != 0; // stage.vert/model.vert pull the depth forward
		if (draw_group) { // a merged group: bundle 0 from its array, the layer per vertex
			ub[0].mode[2] = 2;
			tex[3] = (SDL_GPUTextureSamplerBinding){.texture = draw_group, .sampler = tex[0].sampler};
		}
		stage_uniform(s, time, &us);
		stage_fog(m, s, &us);
		uint32_t key = pipeline_key(m, s) | extra_key | (us.mode[2] ? PK_DISCARD : 0);
		if (r.drawing_2d) // 2D never culls (Q3's GL_Cull(CT_TWO_SIDED) for 2D)
			key = (key & ~PK_CULL(3)) | PK_CULL(CULL_NONE);
		bind_pipeline(pass, pipeline(key));
		push_vertex_uniform(cmd, 1, ub, sizeof ub);
		push_fragment_uniform(cmd, 0, &us, sizeof us);
		bind_fragment_samplers(pass, tex, 5);
		draw_indexed(pass, num_indices, 1, first_index, 0, 0);
	}
}

typedef struct { // dlight.frag's uniform (std140)
	float color[4];
	int32_t mode[4]; // x: rgb from the lights (the stage's rgbGen is vertex), z: 1 the dlightshader, w: lights
	float fog_color[4], fog[4];
	int32_t quality[4]; // x: r_dlightQuality
	float lights[MAX_DLIGHTS][2][4]; // origin (in the surface's space), radius; color
} udlight_t;

void R_AddLight(const float origin[3], float intensity, float red, float green, float blue)
{
	if (r.num_dlights == MAX_DLIGHTS || intensity <= 0)
		return;
	memcpy(r.dlights[r.num_dlights].origin, origin, 12);
	r.dlights[r.num_dlights].radius = intensity;
	r.dlights[r.num_dlights].color[0] = red, r.dlights[r.num_dlights].color[1] = green, r.dlights[r.num_dlights].color[2] = blue;
	r.num_dlights++;
}

// one light pass over the batch: the stage's texture lit by the lights (blended as the collapsed
// diffuse's add, or a perLight stage's own state), or (s NULL) the blob alone for "dlightshader"
static void dlight_pass(SDL_GPUCommandBuffer *cmd, SDL_GPURenderPass *pass, const batch_t *bt, udlight_t *u, const stage_t *s,
			int own_state, float time)
{
	const material_t *m = bt->mat;
	ubundle_t ub[3];
	SDL_GPUTextureSamplerBinding tex[2] = {{.texture = r.white, .sampler = r.samplers[3]},
					       {.texture = r.dlight_image, .sampler = r.samplers[3]}};
	uint32_t key;
	if (s) {
		ustage_t us;
		bundle_uniform(&s->bundles[0], time, &ub[0]);
		tex[0] = bundle_binding(&s->bundles[0], time);
		stage_uniform(s, time, &us);
		stage_fog(m, &(stage_t){.blend_dst = BLEND_ONE}, &us); // adds: black fog
		memcpy(u->color, us.color, sizeof u->color);
		u->color[3] = us.mode[1] ? 1 : us.color[3]; // the lights' vertex alpha is 255
		u->mode[0] = us.mode[0] != 0;
		u->mode[1] = own_state ? s->alpha_func : 0; // ponytail: the collapsed diffuse's alpha test unchecked, none as before
		u->mode[2] = 0;
		memcpy(u->fog_color, us.fog_color, sizeof u->fog_color);
		memcpy(u->fog, us.fog, sizeof u->fog);
		key = own_state ? pipeline_key(m, s)
				: (uint32_t)(s->blend_src == BLEND_SRC_ALPHA ? BLEND_SRC_ALPHA : BLEND_ONE) | BLEND_ONE << 4 |
					  PK_CULL(m->cull) | (m->flags & MF_POLYGON_OFFSET ? PK_POLYGON_OFFSET : 0);
	} else {
		bundle_uniform(&(bundle_t){0}, time, &ub[0]);
		u->mode[1] = 0, u->mode[2] = 1;
		key = BLEND_DST_COLOR | BLEND_ONE << 4 | PK_DEPTH_EQUAL | PK_CULL(CULL_FRONT);
	}
	ub[0].mode[3] = (key & PK_POLYGON_OFFSET) != 0; // the light lands where the surface was drawn
	ub[1] = ub[2] = ub[0];
	bind_pipeline(pass, pipeline(key | PK_DLIGHT));
	push_vertex_uniform(cmd, 1, ub, sizeof ub);
	push_fragment_uniform(cmd, 0, u, sizeof *u);
	bind_fragment_samplers(pass, tex, 2);
	draw_indexed(pass, bt->num_indices, 1, bt->first_index, 0, 0);
	last_draw.m = NULL; // its state is gone
}

// a batch's dynamic light pass, after its stages like the original's (0x500a10). The lights are
// projected (ProjectDlightTexture 0x4ff690) onto the vertex's tangent, binormal and normal with
// r_dlightQuality 1 (the default; the world's surfaces always carry them, 0x512490), else down
// Z: s, t across the radius, faded over the second half of the radius along the third axis.
// ponytail: per pixel where the original works per vertex (the same but for the fade across big
// triangles, the axes across curved ones and the colors' rounding to bytes); one pass with all
// the lights summed where the original draws one per light
static void draw_dlights(SDL_GPUCommandBuffer *cmd, SDL_GPURenderPass *pass, const batch_t *bt, const float (*lights)[2][4],
			 int n, float time)
{
	udlight_t u = {.quality = {Cvar_Get("r_dlightQuality", "1", CVAR_ARCHIVE)->integer != 0}};
	for (int i = 0; i < n; i++) {
		const float *o = lights[i][0];
		if (o[0] - o[3] <= bt->maxs[0] && o[0] + o[3] >= bt->mins[0] && o[1] - o[3] <= bt->maxs[1] && o[1] + o[3] >= bt->mins[1] &&
		    o[2] - o[3] <= bt->maxs[2] && o[2] + o[3] >= bt->mins[2])
			memcpy(u.lights[u.mode[3]++], lights[i], sizeof *lights);
	}
	if (!u.mode[3])
		return;
	const material_t *m = bt->mat;
	if (bt->dlight != DL_PER_LIGHT) {
		dlight_pass(cmd, pass, bt, &u, bt->dlight == DL_STAGE ? &m->stages[0] : NULL, 0, time);
		return;
	}
	for (int i = 0; i < m->num_stages; i++)
		if (m->stages[i].per_light)
			dlight_pass(cmd, pass, bt, &u, &m->stages[i], 1, time);
}

// this frame's lights in a brush entity's space (R_TransformDlights); r_dynamiclight 1 draws
// them (0x4e9cb0: other values none, 3 counts them)
static int frame_dlights(float out[MAX_DLIGHTS][2][4], const float origin[3], const float angles[3])
{
	int mode = Cvar_Get("r_dynamiclight", "1", CVAR_ARCHIVE)->integer;
	if (mode == 3 && !origin)
		Com_Printf("%i dynamic lights in scene\n", r.num_dlights);
	if (mode != 1)
		return 0;
	float axis[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
	if (angles)
		angle_axis(angles, axis);
	for (int i = 0; i < r.num_dlights; i++) {
		float d[3];
		for (int k = 0; k < 3; k++)
			d[k] = r.dlights[i].origin[k] - (origin ? origin[k] : 0);
		for (int k = 0; k < 3; k++)
			out[i][0][k] = d[0] * axis[k][0] + d[1] * axis[k][1] + d[2] * axis[k][2];
		out[i][0][3] = r.dlights[i].radius;
		memcpy(out[i][1], r.dlights[i].color, 12);
		out[i][1][3] = 0;
	}
	return r.num_dlights;
}

// its first stage writes depth and covers what is behind it (later ones blend over that stage)
static int opaque(const material_t *m)
{
	const stage_t *s = &m->stages[0];
	return m->num_stages && s->depth_write && s->blend_src == BLEND_ONE && s->blend_dst == BLEND_ZERO;
}

// the sky box around the eye, behind everything: at depth 0, after the opaque world
static void draw_sky(SDL_GPUCommandBuffer *cmd, SDL_GPURenderPass *pass, const float angles[3], float fov_y,
		     float aspect)
{
	static const float zero[3];
	uview_t view = {{0}, {0}, {0}};
	R_ViewMatrix(view.m, zero, angles, fov_y, aspect);
	view.m[2] = view.m[6] = view.m[10] = view.m[14] = 0; // depth 0, the far plane: only where nothing drew
	push_vertex_uniform(cmd, 0, &view, sizeof view);
	SDL_BindGPUVertexBuffers(pass, 0, &(SDL_GPUBufferBinding){.buffer = r.sky_vbuf}, 1);
	SDL_BindGPUIndexBuffer(pass, &(SDL_GPUBufferBinding){.buffer = r.sky_ibuf}, SDL_GPU_INDEXELEMENTSIZE_16BIT);
	static material_t box; // one stage: the face image at identityLighting, clamped
	if (!box.num_stages) {
		box.num_stages = 1;
		box.cull = CULL_NONE;
		box.stages[0] = (stage_t){.num_bundles = 1, .blend_src = BLEND_ONE, .blend_dst = BLEND_ZERO, .alpha = 1,
					  .rgbgen = RGBGEN_IDENTITY_LIGHTING};
		box.stages[0].bundles[0].clamp_s = box.stages[0].bundles[0].clamp_t = 1;
	}
	ubundle_t ub[3];
	ustage_t us;
	bundle_uniform(&box.stages[0].bundles[0], 0, &ub[0]);
	ub[1] = ub[2] = ub[0];
	stage_uniform(&box.stages[0], 0, &us);
	last_draw.m = NULL;
	bind_pipeline(pass, pipeline(pipeline_key(&box, &box.stages[0])));
	push_fragment_uniform(cmd, 0, &us, sizeof us);
	if (r.sky_layers) { // the array's faces in one draw, the layer per vertex
		ubundle_t ua[3] = {ub[0], ub[1], ub[2]};
		ua[0].mode[2] = 2;
		push_vertex_uniform(cmd, 1, ua, sizeof ua);
		bind_fragment_samplers(pass, (SDL_GPUTextureSamplerBinding[5]){{.texture = r.sky[0], .sampler = r.samplers[3]},
										{.texture = r.sky[0], .sampler = r.samplers[3]},
										{.texture = r.white_array, .sampler = r.samplers[3]},
										{.texture = r.sky_array, .sampler = r.samplers[3]},
										{.texture = r.sky[0], .sampler = r.samplers[3]}}, 5);
		draw_indexed(pass, 6 * r.sky_layers, 1, 0, 0, 0);
	}
	push_vertex_uniform(cmd, 1, ub, sizeof ub);
	for (int o = r.sky_layers; o < 6; o++) {
		int f = r.sky_order[o];
		SDL_GPUTextureSamplerBinding tex[5] = {{.texture = r.sky[f], .sampler = r.samplers[3]},
						       {.texture = r.sky[f], .sampler = r.samplers[3]},
						       {.texture = r.white_array, .sampler = r.samplers[3]},
						       {.texture = r.white_array, .sampler = r.samplers[3]},
						       {.texture = r.sky[f], .sampler = r.samplers[3]}};
		bind_fragment_samplers(pass, tex, 5);
		draw_indexed(pass, 6, 1, o * 6, 0, 0);
	}
}

void R_AddBrushModel(int model, const float origin[3], const float angles[3])
{
	if (r.num_ents == (int)(sizeof r.ents / sizeof *r.ents))
		return;
	r.ents[r.num_ents].model = model;
	memcpy(r.ents[r.num_ents].origin, origin, 12);
	memcpy(r.ents[r.num_ents].angles, angles, 12);
	r.num_ents++;
}


// a model's LOD 0 into GPU buffers once: its surfaces' vertices with their bone weights (model.vert
// skins them), the indices surface after surface; every LOD (model_lod picks one per frame)
// a model's surfaces merged per LOD: opaque ones that can share a draw (array_image's key: one
// texture array per group, the layer per vertex) or that have the same material, together in the
// index buffer; the others as they are, in their order
static void upload_gmodel(const xmodel_t *m)
{
	int nv = 0, ni = 0, ns = 0;
	for (int l = 0; l < m->num_lods; l++)
		for (int s = 0; s < m->lods[l].num_surfs; s++, ns++)
			nv += m->lods[l].surfs[s].num_verts, ni += m->lods[l].surfs[s].num_indices;
	if (!nv || !ni)
		return;
	r.gmodels = realloc(r.gmodels, (r.num_gmodels + 1) * sizeof *r.gmodels);
	struct gmodel_s *g = &r.gmodels[r.num_gmodels++];
	g->model = m, g->num_surfs = 0;
	g->surfs = calloc(ns, sizeof *g->surfs);
	gvert_t *v = calloc(nv, sizeof *v);
	uint32_t *idx = malloc(ni * sizeof *idx), vb = 0, ib = 0;
	struct {
		const xsurf_t *sf;
		const material_t *mat;
		uint32_t vbase;
		SDL_GPUTexture *tex;
		char key[192]; // "": alone
		int done;
	} *in = calloc(ns, sizeof *in);
	for (int l = 0, s = 0; l < m->num_lods; l++)
		for (int k = 0; k < m->lods[l].num_surfs; k++, s++) {
			const xsurf_t *sf = &m->lods[l].surfs[k];
			const material_t *mat = surf_material(sf);
			in[s].sf = sf, in[s].mat = drawn(mat) ? mat : NULL, in[s].vbase = vb;
			if (in[s].mat && in[s].mat->sort <= SORT_OPAQUE && !(in[s].tex = array_image(in[s].mat, -1, 0, in[s].key)))
				snprintf(in[s].key, sizeof in[s].key, "%p", (const void *)in[s].mat);
			for (int i = 0; i < sf->num_verts; i++) {
				const xvert_t *x = &sf->verts[i];
				gvert_t *o = &v[vb + i];
				for (int w = 0; w < x->num_weights && w < 4; w++) {
					memcpy(o->bone_pos[w], x->bone_pos[w], 12);
					o->weight[w] = x->weight[w];
					o->bone[w] = x->bone[w];
				}
				memcpy(o->bone_normal, x->bone_normal, 12);
				memcpy(o->uv, x->uv, 8);
			}
			vb += sf->num_verts;
		}
	for (int l = 0, first = 0; l < m->num_lods; first += m->lods[l++].num_surfs) {
		g->lod_first[l] = g->num_surfs;
		for (int s = first; s < first + m->lods[l].num_surfs; s++) {
			if (in[s].done)
				continue;
			SDL_GPUTexture *tex[64];
			int nt = 0;
			typeof(*g->surfs) *o = &g->surfs[g->num_surfs++];
			o->mat = in[s].mat, o->first = ib;
			for (int t = s; t < first + m->lods[l].num_surfs; t++) {
				if (t != s && (!in[s].key[0] || strcmp(in[t].key, in[s].key) || in[t].done))
					continue;
				int layer = 0;
				while (layer < nt && tex[layer] != in[t].tex)
					layer++;
				if (layer == nt) {
					if (nt == 64)
						continue; // ponytail: a 65th image of one group in a surface of its own
					tex[nt++] = in[t].tex;
				}
				in[t].done = 1;
				for (int i = 0; i < in[t].sf->num_verts; i++)
					v[in[t].vbase + i].layer = (float)layer;
				for (int i = 0; i < in[t].sf->num_indices; i++)
					idx[ib++] = in[t].vbase + in[t].sf->indices[i];
			}
			o->count = ib - o->first;
			if (nt > 1)
				o->group = texture_array(tex, nt);
		}
	}
	g->lod_first[m->num_lods] = g->num_surfs;
	g->vbuf = create_buffer(SDL_GPU_BUFFERUSAGE_VERTEX, v, nv * sizeof *v);
	g->ibuf = create_buffer(SDL_GPU_BUFFERUSAGE_INDEX, idx, ni * sizeof *idx);
	free(v), free(idx), free(in);
}

static xmodel_t *entity_model_flush(const char *name, int flush)
{
	if (!Q_stricmpn(name, "xmodel/", 7))
		name += 7;
	xmodel_t *m = NameCache_Find(&r.xmodel_recent, name, 0);
	if (!m && (m = NameTab_Find(&r.xmodel_names, name)))
		NameCache_Add(&r.xmodel_recent, name, 0, m);
	if (m)
		return m != &r.no_model && m->num_lods ? m : NULL;
	m = cached_model(&r.xmodels, &r.num_xmodels, name);
	NameTab_Add(&r.xmodel_names, name, m ? m : &r.no_model);
	if (m && m->num_lods) { // new: its images and buffers now, not mid-frame
		for (int s = 0; s < m->lods[0].num_surfs; s++)
			load_material_images(surf_material(&m->lods[0].surfs[s]));
		upload_gmodel(m);
		if (flush) // mid-game: before its first draw; a batch flushes once
			flush_uploads();
	}
	return m && m->num_lods ? m : NULL;
}

static xmodel_t *entity_model(const char *name) { return entity_model_flush(name, 1); }

int R_RegisterModels(const char *const *names, int n)
{
	if (!r.map[0])
		return 0;
	const char **todo = calloc(n + 1, sizeof *todo);
	int nt = 0;
	for (int i = 0; i < n; i++) {
		const char *name = Q_stricmpn(names[i], "xmodel/", 7) ? names[i] : names[i] + 7;
		if (*name && !NameTab_Find(&r.xmodel_names, name))
			todo[nt++] = name;
	}
	prefetch_models(&r.xmodels, &r.num_xmodels, todo, nt);
	free(todo);
	for (int i = 0; i < n; i++) { // the models first, their images queued, decoded together
		const char *name = Q_stricmpn(names[i], "xmodel/", 7) ? names[i] : names[i] + 7;
		const xmodel_t *m = *name && !NameTab_Find(&r.xmodel_names, name) ? cached_model(&r.xmodels, &r.num_xmodels, name) : NULL;
		for (int s = 0; m && m->num_lods && s < m->lods[0].num_surfs; s++)
			queue_material_images(surf_material(&m->lods[0].surfs[s]));
	}
	predecode();
	int count = 0;
	for (int i = 0; i < n; i++)
		count += *names[i] && entity_model_flush(names[i], 0);
	flush_uploads();
	predecode_done();
	return count;
}

static const struct gmodel_s *find_gmodel(const xmodel_t *m)
{
	for (int i = 0; i < r.num_gmodels; i++) // ponytail: linear, a few dozen models a map
		if (r.gmodels[i].model == m)
			return &r.gmodels[i];
	return NULL;
}

void R_AddDObj(const char *const *models, const char *const *tags, int n, const xanim_tree_t *tree, const dobj_ctrl_t *ctrls,
	       int nctrl, const float origin[3], const float axis[3][3], const float lighting_origin[3], int first_person, int ent)
{
	if (!r.map[0] || r.num_dobjs == (int)(sizeof r.dobjs / sizeof *r.dobjs))
		return;
	typeof(r.dobjs[0]) *o = &r.dobjs[r.num_dobjs];
	o->num_models = 0;
	for (int i = 0; i < n && o->num_models < DOBJ_MODELS; i++) {
		const xmodel_t *m = entity_model(models[i]);
		if (!m) {
			if (!i)
				return; // no base model
			continue;
		}
		o->models[o->num_models] = m;
		SDL_strlcpy(o->tags[o->num_models++], tags && tags[i] ? tags[i] : "", sizeof o->tags[0]);
	}
	o->tree = tree;
	memcpy(o->origin, origin, sizeof o->origin);
	memcpy(o->axis, axis, sizeof o->axis);
	memcpy(o->lighting_origin, lighting_origin, sizeof o->lighting_origin);
	o->first_person = first_person, o->ent = ent;
	o->num_ctrls = nctrl < 16 ? nctrl : 16;
	memcpy(o->ctrls, ctrls, o->num_ctrls * sizeof *ctrls);
	r.num_dobjs++;
}

void R_AnglesToAxis(const float angles[3], float axis[3][3]) { angle_axis(angles, axis); }

static void dyn_upload(SDL_GPUCommandBuffer *cmd, dynbuf_t *db, const geometry_t *g);

static void add_ment(int ent, const char *name, const float origin[3], const float axis[3][3], float scale)
{
	if (!r.map[0] || !name || r.num_ments == (int)(sizeof r.ments / sizeof *r.ments))
		return;
	xmodel_t *m = entity_model(name);
	if (!m)
		return;
	r.ments[r.num_ments].model = m;
	memcpy(r.ments[r.num_ments].origin, origin, 12);
	memcpy(r.ments[r.num_ments].axis, axis, sizeof r.ments->axis);
	r.ments[r.num_ments].scale = scale;
	r.ments[r.num_ments].ent = ent;
	r.num_ments++;
}

void R_AddScaledModel(const char *name, const float origin[3], const float axis[3][3], float scale)
{
	add_ment(-1, name, origin, axis, scale);
}
void R_AddModel(const char *name, const float origin[3], const float axis[3][3]) { add_ment(-1, name, origin, axis, 1); }
void R_AddEntityModel(int ent, const char *name, const float origin[3], const float axis[3][3])
{
	add_ment(ent, name, origin, axis, 1);
}

void R_AddPoly(const char *material, int n, const poly_vert_t *pv, int lightmap, int depth_hack)
{
	R_AddPolyUsage(material, MAT_VERTEX, n, pv, lightmap, depth_hack);
}

// usage: the implicit material's kind for a name without a script (MAT_2D: blended by alpha, the
// cgame's sprites registered as 2D pictures)
void R_AddPolyUsage(const char *material, int usage, int n, const poly_vert_t *pv, int lightmap, int depth_hack)
{
	if (!r.map[0] || !material || n < 3 || r.num_polys == (int)(sizeof r.polys / sizeof *r.polys) ||
	    r.num_poly_verts + n > (int)(sizeof r.poly_verts / sizeof *r.poly_verts))
		return;
	const material_t *m = NULL;
	for (int i = 0; i < r.num_poly_mats && !m; i++)
		if (r.poly_mats[i].ptr == material && r.poly_mats[i].usage == usage && !strcmp(r.poly_mats[i].name, material))
			m = r.poly_mats[i].mat;
	if (!m) {
		m = R_FindMaterial(material, usage);
		images_now(m);
		if (r.num_poly_mats == (int)(sizeof r.poly_mats / sizeof *r.poly_mats))
			r.num_poly_mats = 0; // start over
		typeof(r.poly_mats[0]) *c = &r.poly_mats[r.num_poly_mats++];
		c->ptr = material, c->mat = m, c->usage = usage;
		SDL_strlcpy(c->name, material, sizeof c->name);
	}
	if (!drawn(m))
		return;
	r.polys[r.num_polys++] =
	    (typeof(r.polys[0])){.mat = m, .first = r.num_poly_verts, .n = n, .lightmap = lightmap < 0 ? -1 : 0, .depth_hack = depth_hack};
	for (int i = 0; i < n; i++) {
		bsp_vert_t *v = &r.poly_verts[r.num_poly_verts++];
		memset(v, 0, sizeof *v);
		memcpy(v->pos, pv[i].xyz, sizeof v->pos);
		memcpy(v->uv, pv[i].st, sizeof v->uv);
		memcpy(v->lm_uv, pv[i].lm, sizeof v->lm_uv);
		if (lightmap >= 0)
			v->lm_uv[0] += 2.0f * lightmap; // its page (stage.vert)
		v->normal[2] = 1;
		memcpy(v->rgba, pv[i].rgba, 4);
	}
}

static int poly_order(const void *a, const void *b) // by material sort, then as added
{
	int i = *(const int *)a, j = *(const int *)b;
	float x = r.polys[i].mat->sort, y = r.polys[j].mat->sort;
	return x < y ? -1 : x > y ? 1 : i - j;
}

// the polys as triangle fans: the world pass's first, then the depth-hacked ones (model 1); by
// their materials' sorts like the original's surfaces (marks under the effects' blends)
static const geometry_t *build_polys(SDL_GPUCommandBuffer *cmd, float time, const uint8_t *surf_vis)
{
	static geometry_t g;
	static int order[sizeof r.polys / sizeof *r.polys];
	g.num_verts = g.num_indices = g.num_items = 0;
	add_deformed(&g, time, surf_vis);
	for (int i = 0; i < r.num_polys; i++)
		order[i] = i;
	qsort(order, (size_t)r.num_polys, sizeof *order, poly_order);
	for (int pass = 0; pass < 2; pass++)
		for (int o = 0; o < r.num_polys; o++) {
			const typeof(r.polys[0]) *p = &r.polys[order[o]];
			if (p->depth_hack != pass)
				continue;
			geo_reserve(&g, p->n, (p->n - 2) * 3);
			item_t *last = g.num_items ? &g.items[g.num_items - 1] : NULL;
			if (!last || last->mat != p->mat || last->model != pass || last->lightmap != p->lightmap)
				g.items[g.num_items++] =
				    (item_t){.mat = p->mat, .lightmap = p->lightmap, .model = pass, .first = g.num_indices};
			uint32_t base = g.num_verts;
			memcpy(&g.verts[g.num_verts], &r.poly_verts[p->first], p->n * sizeof *g.verts);
			g.num_verts += p->n;
			for (int k = 2; k < p->n; k++) {
				g.indices[g.num_indices++] = base;
				g.indices[g.num_indices++] = base + k - 1;
				g.indices[g.num_indices++] = base + k;
			}
			g.items[g.num_items - 1].count += (p->n - 2) * 3;
		}
	r.num_polys = r.num_poly_verts = 0;
	dyn_upload(cmd, &r.dynfx, &g);
	return &g;
}

void R_DrawQuadPic(const float pts[4][2], const float uv[4][2], const char *material, const float rgba[4])
{
	if (!r.dev) // no window (tests): nothing to draw
		return;
	if (r.num_pics == (int)(sizeof r.pics / sizeof *r.pics) || !material || !*material)
		return;
	const material_t *m = R_FindMaterial(material, MAT_2D);
	if (!m->num_stages)
		return;
	images_now(m);
	typeof(r.pics[0]) *p = &r.pics[r.num_pics++];
	p->mat = m;
	p->full = r.pics_full;
	p->anchor = r.pics_anchor ? r.pics_anchor - 1 : 1;
	if (r.pics_anchor) { // the HUD's full-width pictures (fades, flashes) cover a wide window too
		float lo = pts[0][0], hi = pts[0][0];
		for (int k = 1; k < 4; k++)
			lo = pts[k][0] < lo ? pts[k][0] : lo, hi = pts[k][0] > hi ? pts[k][0] : hi;
		p->full |= lo <= 0 && hi >= 640;
	}
	memcpy(p->pts, pts, sizeof p->pts);
	memcpy(p->uv, uv, sizeof p->uv);
	for (int k = 0; k < 4; k++) {
		float c = rgba ? rgba[k] : 1;
		p->rgba[k] = (uint8_t)(c < 0 ? 0 : c > 1 ? 255 : c * 255 + 0.5f);
	}
}

// the sun's flare and glare/blind cover (r_sun.c): the first 2D of the frame (RB_RenderFlares runs
// at the end of the 3D view), stretched over the window
static void sun_pictures(const float origin[3], const float angles[3], float fov_x, float fov_y, uint32_t w, uint32_t h)
{
	sun_pic_t sp[2];
	int n = R_SunPics(origin, angles, fov_x, fov_y, (int)w, (int)h, (int)SDL_GetTicks(), sp);
	if (!n)
		return;
	int queued = r.num_pics, full = r.pics_full, anchor = r.pics_anchor;
	r.pics_full = 1, r.pics_anchor = 0;
	for (int i = 0; i < n; i++)
		R_DrawStretchPic(sp[i].x, sp[i].y, sp[i].w, sp[i].h, 0, 0, 1, 1, sp[i].material, sp[i].rgba);
	r.pics_full = full, r.pics_anchor = anchor;
	int added = r.num_pics - queued;
	if (added > 0) { // in front of what the frame queued before
		typeof(r.pics[0]) tmp[2];
		memcpy(tmp, &r.pics[queued], added * sizeof *tmp);
		memmove(&r.pics[added], &r.pics[0], queued * sizeof *tmp);
		memcpy(&r.pics[0], tmp, added * sizeof *tmp);
	}
}

void R_DrawStretchPic(float x, float y, float w, float h, float s1, float t1, float s2, float t2, const char *material,
		      const float rgba[4])
{
	const float pts[4][2] = {{x, y}, {x + w, y}, {x + w, y + h}, {x, y + h}}, uv[4][2] = {{s1, t1}, {s2, t1}, {s2, t2}, {s1, t2}};
	R_DrawQuadPic(pts, uv, material, rgba);
}

void R_Set2DFullscreen(int on) { r.pics_full = on; }

void R_Set2DAnchor(int anchor) { r.pics_anchor = anchor + 1; }

int R_HudAnchor(float x, float w)
{
	static cvar_t *on;
	if (!on)
		on = Cvar_Get("cg_hudAnchor", "1", CVAR_ARCHIVE);
	if (!on->integer)
		return 1;
	float cx = x + w * 0.5f;
	if (x < 100 && x + w < 320)
		return 0;
	if (x > 540 || (x > 320 && cx > 640 * 2.0f / 3))
		return 2;
	return cx < 640 / 3.0f ? 0 : cx > 640 * 2.0f / 3 ? 2 : 1;
}

// this frame's 2D as quads in pixels: the 640x480 virtual screen fit into the middle (4:3), or
// stretched over the window for pictures drawn in full-screen mode
static const geometry_t *build_pics(SDL_GPUCommandBuffer *cmd, uint32_t w, uint32_t h)
{
	static geometry_t g;
	g.num_verts = g.num_indices = g.num_items = 0;
	float scale = w * 3 < h * 4 ? w / 640.0f : h / 480.0f, x0 = (w - 640 * scale) / 2, y0 = (h - 480 * scale) / 2;
	for (int i = 0; i < r.num_pics; i++) {
		const typeof(r.pics[0]) *p = &r.pics[i];
		geo_reserve(&g, 4, 6);
		item_t *last = g.num_items ? &g.items[g.num_items - 1] : NULL;
		if (!last || last->mat != p->mat)
			g.items[g.num_items++] = (item_t){.mat = p->mat, .lightmap = -1, .first = g.num_indices};
		uint32_t base = g.num_verts;
		for (int c = 0; c < 4; c++) {
			bsp_vert_t *v = &g.verts[g.num_verts++];
			memset(v, 0, sizeof *v);
			if (p->full)
				v->pos[0] = p->pts[c][0] * (w / 640.0f), v->pos[1] = p->pts[c][1] * (h / 480.0f);
			else
				v->pos[0] = x0 * p->anchor + p->pts[c][0] * scale, v->pos[1] = y0 + p->pts[c][1] * scale;
			v->uv[0] = p->uv[c][0], v->uv[1] = p->uv[c][1];
			v->normal[2] = 1;
			memcpy(v->rgba, p->rgba, 4);
		}
		static const int tri[6] = {0, 2, 1, 0, 3, 2};
		for (int k = 0; k < 6; k++)
			g.indices[g.num_indices++] = base + tri[k];
		g.items[g.num_items - 1].count += 6;
	}
	r.num_pics = 0;
	dyn_upload(cmd, &r.dyn2d, &g);
	return &g;
}

// copies g's vertices and indices into db (grown as needed) in cmd
static void dyn_upload(SDL_GPUCommandBuffer *cmd, dynbuf_t *db, const geometry_t *g)
{
	uint32_t vbytes = g->num_verts * sizeof *g->verts, ibytes = g->num_indices * sizeof *g->indices;
	if (!vbytes || !ibytes)
		return;
	if (vbytes > db->vcap || ibytes > db->icap) {
		SDL_ReleaseGPUBuffer(r.dev, db->vbuf);
		SDL_ReleaseGPUBuffer(r.dev, db->ibuf);
		SDL_ReleaseGPUTransferBuffer(r.dev, db->tb);
		db->vcap = vbytes > db->vcap ? vbytes * 2 : db->vcap;
		db->icap = ibytes > db->icap ? ibytes * 2 : db->icap;
		db->vbuf = SDL_CreateGPUBuffer(r.dev, &(SDL_GPUBufferCreateInfo){.usage = SDL_GPU_BUFFERUSAGE_VERTEX, .size = db->vcap});
		db->ibuf = SDL_CreateGPUBuffer(r.dev, &(SDL_GPUBufferCreateInfo){.usage = SDL_GPU_BUFFERUSAGE_INDEX, .size = db->icap});
		db->tb = SDL_CreateGPUTransferBuffer(r.dev, &(SDL_GPUTransferBufferCreateInfo){
			.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD, .size = db->vcap + db->icap});
	}
	uint8_t *p = SDL_MapGPUTransferBuffer(r.dev, db->tb, true);
	memcpy(p, g->verts, vbytes);
	memcpy(p + db->vcap, g->indices, ibytes);
	SDL_UnmapGPUTransferBuffer(r.dev, db->tb);
	SDL_GPUCopyPass *copy = SDL_BeginGPUCopyPass(cmd);
	SDL_UploadToGPUBuffer(copy, &(SDL_GPUTransferBufferLocation){.transfer_buffer = db->tb},
			      &(SDL_GPUBufferRegion){.buffer = db->vbuf, .size = vbytes}, true);
	SDL_UploadToGPUBuffer(copy, &(SDL_GPUTransferBufferLocation){.transfer_buffer = db->tb, .offset = db->vcap},
			      &(SDL_GPUBufferRegion){.buffer = db->ibuf, .size = ibytes}, true);
	SDL_EndGPUCopyPass(copy);
}

// this frame's xmodel entities in world space, lit at their origin like the original's
// R_SetupEntityLighting (0x4b7320: the lighting origin, else the origin; the static models'
// light picking), copied to the GPU in cmd. Returns g with the items to draw
// a model entity's uniform: placement (axis scaled) and its lights in model.vert's layout
static int add_uentity(const float origin[3], const float axis[3][3], float scale, const ent_light_t *lit, int palette)
{
	if (r.num_uents == r.cap_uents) {
		r.cap_uents = r.cap_uents ? r.cap_uents * 2 : 64;
		r.uents = realloc(r.uents, r.cap_uents * sizeof *r.uents);
	}
	uentity_t *u = &r.uents[r.num_uents].u;
	memset(u, 0, sizeof *u);
	memcpy(u->origin, origin, 12);
	u->origin[3] = (float)palette;
	for (int k = 0; k < 3; k++)
		for (int c = 0; c < 3; c++)
			u->axis[k][c] = axis[k][c] * scale;
	if (lit->fullbright) {
		float f = 1.0f / (1 << Cvar_Get("r_overBrightBits", "1", CVAR_ARCHIVE | CVAR_LATCH)->integer);
		u->ambient[0] = u->ambient[1] = u->ambient[2] = f, u->ambient[3] = -1;
	} else {
		memcpy(u->ambient, lit->ambient, 12);
		u->ambient[3] = (float)lit->num;
		for (int i = 0; i < lit->num; i++) {
			const light_t *l = lit->lights[i];
			float w = lit->weights[i];
			memcpy(u->lights[i].pos, l->pos, 16);
			for (int k = 0; k < 3; k++)
				u->lights[i].ambient[k] = l->ambient[k] * w, u->lights[i].diffuse[k] = l->diffuse[k] * w;
			memcpy(u->lights[i].spot, l->spot_dir, 12);
			u->lights[i].spot[3] = l->spot_cutoff != 180 ? cosf(l->spot_cutoff * (float)(M_PI / 180)) : -3;
			memcpy(u->lights[i].att, l->att, 12);
			u->lights[i].att[3] = l->spot_exp;
		}
	}
	return r.num_uents++;
}

// palette room for n bones: their first index
static int add_palette(int n)
{
	if (r.num_palette + n > r.cap_palette) {
		r.cap_palette = (r.num_palette + n) * 2;
		r.palette = realloc(r.palette, r.cap_palette * 2 * sizeof *r.palette);
	}
	r.num_palette += n;
	return r.num_palette - n;
}

// the view's LOD scale and origin this frame (lod_setup)
static float lod_scale, lod_origin[3];

// the LOD distance (0x4ea0c0, static models too): from the view, scaled by the view's LOD scale,
// biased, divided by the model's scale; the squares summed on the x87 and the CRT's sqrt (double)
static float lod_distance(const float origin[3], float scale)
{
	static cvar_t *lodbias;
	if (!lodbias)
		lodbias = Cvar_Get("r_lodbias", "0", CVAR_ARCHIVE);
	float d[3] = {lod_origin[0] - origin[0], lod_origin[1] - origin[1], lod_origin[2] - origin[2]};
	float len = (float)sqrt(((double)d[0] * d[0] + (double)d[1] * d[1]) + (double)d[2] * d[2]);
	float dist = lod_scale * len + lodbias->value;
	if (scale != 0)
		dist /= scale;
	return dist;
}

// a model's LOD at origin (scale: its own), -1 past its last (XModelGetLodForDist 0x48bd70)
static int model_lod(const xmodel_t *m, const float origin[3], float scale)
{
	float dist = lod_distance(origin, scale);
	for (int l = 0; l < m->num_lods; l++)
		if (m->lods[l].dist == 0 || dist < m->lods[l].dist)
			return l;
	return -1;
}

// lodScale (0x4e9cb0): tan(the smaller fov / 2) / tan(40) * r_lodscale
static void lod_setup(const float origin[3], float fov_x, float fov_y)
{
	static cvar_t *lodscale;
	if (!lodscale)
		lodscale = Cvar_Get("r_lodscale", "1", CVAR_ARCHIVE);
	lod_scale = tanf((fov_x < fov_y ? fov_x : fov_y) * (float)(M_PI / 360)) / tanf(40 * (float)(M_PI / 180)) * lodscale->value;
	memcpy(lod_origin, origin, sizeof lod_origin);
}

static void add_mdraws(const struct gmodel_s *gm, int uent, int first_person, int lod)
{
	for (int s = gm->lod_first[lod]; s < gm->lod_first[lod + 1]; s++) {
		if (!gm->surfs[s].mat || !gm->surfs[s].count)
			continue;
		if (r.num_mdraws == r.cap_mdraws) {
			r.cap_mdraws = r.cap_mdraws ? r.cap_mdraws * 2 : 256;
			r.mdraws = realloc(r.mdraws, r.cap_mdraws * sizeof *r.mdraws);
		}
		r.mdraws[r.num_mdraws++] = (struct mdraw_s){.mat = gm->surfs[s].mat, .gm = gm, .surf = s, .uent = uent, .first_person = first_person};
	}
}

static int mdraw_cmp(const void *a, const void *b)
{
	const struct mdraw_s *x = a, *y = b;
	if (x->first_person != y->first_person)
		return x->first_person - y->first_person;
	if (x->mat->sort != y->mat->sort)
		return x->mat->sort < y->mat->sort ? -1 : 1;
	if (x->mat != y->mat)
		return x->mat < y->mat ? -1 : 1;
	if (x->gm != y->gm)
		return x->gm < y->gm ? -1 : 1;
	if (x->surf != y->surf) // a surface's instances together
		return x->surf - y->surf;
	return x->uent - y->uent;
}

// this frame's xmodel entities: posed on the CPU (bones only), skinned and lit on the GPU
// (model.vert), lit at their origin like the original's R_SetupEntityLighting (0x4b7320: the
// lighting origin, else the origin; the static models' light picking). The bone palette goes
// up in cmd; r.mdraws lists the surfaces in draw order
// the entity's skeleton: built once per set of models and tags, then only posed
static dobj_t *skeleton(const typeof(r.dobjs[0]) *o)
{
	for (int i = 0; i < r.num_skeletons; i++) {
		struct skeleton *k = &r.skeletons[i];
		if (k->num_models != o->num_models || memcmp(k->models, o->models, o->num_models * sizeof *o->models))
			continue;
		int m = 1;
		while (m < o->num_models && !strcmp(k->tags[m], o->tags[m]))
			m++;
		if (m >= o->num_models)
			return k->d;
	}
	r.skeletons = realloc(r.skeletons, (r.num_skeletons + 1) * sizeof *r.skeletons);
	struct skeleton *k = &r.skeletons[r.num_skeletons++];
	memcpy(k->models, o->models, sizeof k->models);
	memcpy(k->tags, o->tags, sizeof k->tags);
	k->num_models = o->num_models;
	k->d = Z_Malloc(sizeof *k->d);
	const char *tags[DOBJ_MODELS];
	for (int m = 0; m < o->num_models; m++)
		tags[m] = o->tags[m];
	DObj_Create(k->d, o->models, tags, o->num_models);
	return k->d;
}

// data for a storage buffer this frame (grown as needed)
static void storage_upload(SDL_GPUCopyPass *copy, struct storage *st, const void *data, uint32_t bytes)
{
	if (!bytes)
		return;
	if (bytes > st->cap) {
		SDL_ReleaseGPUBuffer(r.dev, st->buf);
		SDL_ReleaseGPUTransferBuffer(r.dev, st->tb);
		st->cap = bytes * 2;
		st->buf = SDL_CreateGPUBuffer(r.dev, &(SDL_GPUBufferCreateInfo){.usage = SDL_GPU_BUFFERUSAGE_GRAPHICS_STORAGE_READ, .size = st->cap});
		st->tb = SDL_CreateGPUTransferBuffer(r.dev, &(SDL_GPUTransferBufferCreateInfo){.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD,
											     .size = st->cap});
	}
	memcpy(SDL_MapGPUTransferBuffer(r.dev, st->tb, true), data, bytes);
	SDL_UnmapGPUTransferBuffer(r.dev, st->tb);
	SDL_UploadToGPUBuffer(copy, &(SDL_GPUTransferBufferLocation){.transfer_buffer = st->tb},
			      &(SDL_GPUBufferRegion){.buffer = st->buf, .size = bytes}, true);
}

// this frame's visibility, before anything is built (R_SetupFrustum, then the portal walk): the
// frustum's side planes and which cells and world surfaces the camera sees
static struct {
	float planes[5][4]; // left, right, top, bottom, the far plane (when there is one)
	int num_planes;
	int cells; // the walk ran: cell_vis/surf_vis hold, else everything in the frustum is visible
	float key[14]; // the view it was made for: origin, angles, fovs, lodscale, lodbias, r_noportals, r_portalbevels, map, far
	int same; // this frame's view is the last one's: the walk and the world's draws stand
} vis;

static int sky_seen(void) // the walk reached a sky surface (no walk: everything in the frustum)
{
	for (int i = 0; vis.cells && i < r.num_sky_soups; i++)
		if (r.surf_vis[r.sky_soups[i]])
			return 1;
	return !vis.cells;
}

static void view_vis(const float origin[3], const float angles[3], float fov_x, float fov_y)
{
	// the walk's far plane (0x4e1670): r_zfar, else a cull fog's end
	float far = zfar() ? zfar() : r.fog.mode == 1 ? r.fog.end : 0;
	float key[14] = {origin[0], origin[1], origin[2], angles[0], angles[1], angles[2], fov_x, fov_y,
			 Cvar_VariableValue("r_lodscale"), Cvar_VariableValue("r_lodbias"), Cvar_VariableValue("r_noportals"),
			 Cvar_VariableValue("r_portalbevels"), (float)r.world_gen, far};
	vis.same = !memcmp(key, vis.key, sizeof key);
	if (vis.same)
		return; // the same view: last frame's planes, walk and draws hold
	memcpy(vis.key, key, sizeof key);
	float axis[3][3];
	angle_axis(angles, axis); // forward, left, up
	float hx = fov_x * (float)(M_PI / 360), hy = fov_y * (float)(M_PI / 360);
	for (int p = 0; p < 4; p++) { // left, right, top, bottom
		float sn = p < 2 ? sinf(hx) : sinf(hy), cs = p < 2 ? cosf(hx) : cosf(hy), sg = p & 1 ? -1.0f : 1.0f;
		const float *side = p < 2 ? axis[1] : axis[2];
		for (int k = 0; k < 3; k++)
			vis.planes[p][k] = axis[0][k] * sn + side[k] * cs * sg;
		vis.planes[p][3] = vis.planes[p][0] * origin[0] + vis.planes[p][1] * origin[1] + vis.planes[p][2] * origin[2];
	}
	vis.num_planes = 4;
	if (far > 0) { // 0x4e4610: what lies wholly beyond it is culled; what crosses it is drawn whole
		for (int k = 0; k < 3; k++)
			vis.planes[4][k] = -axis[0][k];
		vis.planes[4][3] = -(axis[0][0] * origin[0] + axis[0][1] * origin[1] + axis[0][2] * origin[2]) - far - 0.001f;
		vis.num_planes = 5;
	}
	vis.cells = r.surf_vis && R_CellsMark(origin, (const float (*)[3])axis, (const float (*)[4])vis.planes, vis.num_planes, far,
					      r.surf_vis, r.cell_vis);
}

// an entity seen this frame (0x4e3b70: in the frustum, in a cell the walk reached)
static int entity_visible(const float origin[3], float radius)
{
	float mn[3], mx[3];
	for (int k = 0; k < 3; k++)
		mn[k] = origin[k] - radius, mx[k] = origin[k] + radius;
	for (int p = 0; p < vis.num_planes; p++) {
		float d = 0;
		for (int k = 0; k < 3; k++)
			d += vis.planes[p][k] * (vis.planes[p][k] >= 0 ? mx[k] : mn[k]);
		if (d < vis.planes[p][3])
			return 0;
	}
	if (!vis.cells)
		return 1;
	int cells[16], n = R_CellsInBox(mn, mx, cells, 16);
	for (int i = 0; i < n; i++)
		if (r.cell_vis[cells[i]])
			return 1;
	return !n; // in no cell's box: not filtered
}

static float model_radius(const xmodel_t *m)
{
	float r2 = 0;
	for (int k = 0; k < 3; k++) {
		float e = fmaxf(fabsf(m->mins[k]), fabsf(m->maxs[k]));
		r2 += e * e;
	}
	return sqrtf(r2);
}

// a tag of an entity placed this frame (bone b's model-space rotation q and position t): for
// R_EntityTag from the next frame on
static void record_tag(int ent, int first_person, int name, const float q[4], const float t[3], const float origin[3],
		       const float (*ax)[3])
{
	if (r.num_tags == (int)(sizeof r.tags / sizeof *r.tags))
		return;
	typeof(r.tags[0]) *f = &r.tags[r.num_tags++];
	f->ent = ent, f->first_person = first_person, f->name = name;
	for (int k = 0; k < 3; k++) {
		float u[3] = {k == 0, k == 1, k == 2}, v[3];
		Quat_Rotate(q, u, v); // the bone's axis k in model space
		for (int c = 0; c < 3; c++) {
			f->origin[c] = origin[c] + t[0] * ax[0][c] + t[1] * ax[1][c] + t[2] * ax[2][c];
			f->axis[k][c] = v[0] * ax[0][c] + v[1] * ax[1][c] + v[2] * ax[2][c];
		}
	}
}

static void build_model_ents(SDL_GPUCommandBuffer *cmd)
{
	r.num_palette = r.num_uents = r.num_mdraws = 0;
	r.num_tags = 0;
	for (int e = 0; e < r.num_ments; e++) {
		const struct gmodel_s *gm = find_gmodel(r.ments[e].model);
		if (!gm)
			continue;
		const xmodel_t *m = r.ments[e].model;
		int lod = model_lod(m, r.ments[e].origin, r.ments[e].scale);
		if (lod < 0 || !entity_visible(r.ments[e].origin, model_radius(m) * (r.ments[e].scale > 0 ? r.ments[e].scale : 1)))
			continue;
		int p = add_palette(m->num_bones);
		for (int b = 0; b < m->num_bones; b++) { // the base pose
			memcpy(r.palette[(p + b) * 2], m->bones[b].wq, 16);
			memcpy(r.palette[(p + b) * 2 + 1], m->bones[b].wt, 12);
			r.palette[(p + b) * 2 + 1][3] = 0;
		}
		for (int t = 0; r.ments[e].ent >= 0 && t < r.num_tag_names; t++) // its tags in the base pose
			for (int b = 0; b < m->num_bones; b++)
				if (!strcmp(m->bones[b].name, r.tag_names[t])) {
					record_tag(r.ments[e].ent, 0, t, m->bones[b].wq, m->bones[b].wt, r.ments[e].origin, r.ments[e].axis);
					break;
				}
		ent_light_t lit;
		R_SetupStaticModelLighting(r.ments[e].origin, &lit);
		add_mdraws(gm, add_uentity(r.ments[e].origin, r.ments[e].axis, r.ments[e].scale, &lit, p), 0, lod);
	}
	r.num_ments = 0;
	for (int e = 0; e < r.num_dobjs; e++) {
		if (!r.dobjs[e].first_person) { // the view's own weapon is always there
			float radius = 0;
			for (int m = 0; m < r.dobjs[e].num_models; m++)
				radius = fmaxf(radius, model_radius(r.dobjs[e].models[m]));
			if (!entity_visible(r.dobjs[e].origin, radius + 32)) // + room for the anims
				continue;
		}
		dobj_t *d = skeleton(&r.dobjs[e]);
		XAnim_SetUser(0);
		DObj_PoseTree(d, r.dobjs[e].tree, r.dobjs[e].ctrls, r.dobjs[e].num_ctrls);
		if (Cvar_VariableIntegerValue("cl_animdebug") == 2 && !r.dobjs[e].first_person && r.dobjs[e].ent < 64) {
			// the feet in model space, each frame (spikes: a pose that jumps for a frame)
			int lf = DObj_Bone(d, "bip01 l foot"), rf = DObj_Bone(d, "bip01 r foot");
			if (lf >= 0 && rf >= 0) {
				Com_LogPrintf("feet %llu ent %d: %.2f %.2f %.2f %.2f %.2f %.2f\n", (unsigned long long)SDL_GetTicks(), r.dobjs[e].ent,
					      d->t[lf][0], d->t[lf][1], d->t[lf][2], d->t[rf][0], d->t[rf][1], d->t[rf][2]);
			}
		}
		for (int t = 0; t < r.num_tag_names; t++) {
			int b = DObj_Bone(d, r.tag_names[t]);
			if (b >= 0)
				record_tag(r.dobjs[e].ent, r.dobjs[e].first_person, t, d->q[b], d->t[b], r.dobjs[e].origin, r.dobjs[e].axis);
		}
		ent_light_t lit;
		R_SetupStaticModelLighting(r.dobjs[e].lighting_origin, &lit);
		int uent = -1;
		for (int m = 0; m < d->num_models; m++) { // each model's bones from the skeleton (its map)
			const struct gmodel_s *gm = find_gmodel(d->models[m]);
			int lod = gm ? model_lod(d->models[m], r.dobjs[e].origin, 0) : -1; // each model its own (0x50e3e0)
			if (Cvar_VariableIntegerValue("cl_animdebug") && r.dobjs[e].ent >= 0 && r.dobjs[e].ent < 64 && m < 4) {
				static int last_lod[64][4];
				if (last_lod[r.dobjs[e].ent][m] != lod + 1)
					Com_LogPrintf("anim: ent %d model %d %s lod %d\n", r.dobjs[e].ent, m, d->models[m]->name, lod);
				last_lod[r.dobjs[e].ent][m] = lod + 1;
			}
			if (lod < 0)
				continue;
			int nb = d->models[m]->num_bones, p = add_palette(nb);
			for (int b = 0; b < nb; b++) {
				int sb = d->map[m][b < 128 ? b : 0];
				memcpy(r.palette[(p + b) * 2], d->q[sb], 16);
				memcpy(r.palette[(p + b) * 2 + 1], d->t[sb], 12);
				r.palette[(p + b) * 2 + 1][3] = 0;
			}
			uent = add_uentity(r.dobjs[e].origin, r.dobjs[e].axis, 1, &lit, p);
			add_mdraws(gm, uent, r.dobjs[e].first_person, lod); // the first-person weapon sorts last, own pass
		}
	}
	r.num_dobjs = 0;
	if (!r.num_mdraws)
		return;
	qsort(r.mdraws, r.num_mdraws, sizeof *r.mdraws, mdraw_cmp);
	// runs of one surface of one model with one material: one instanced draw each
	if (r.num_mdraws > r.cap_inst)
		r.inst = realloc(r.inst, (r.cap_inst = r.num_mdraws * 2) * sizeof *r.inst);
	for (int i = 0, head = 0; i < r.num_mdraws; i++) {
		struct mdraw_s *d = &r.mdraws[i], *h = &r.mdraws[head];
		r.inst[i] = d->uent;
		if (i && d->first_person == h->first_person && d->mat == h->mat && d->gm == h->gm && d->surf == h->surf) {
			h->num_inst++, d->num_inst = 0;
			continue;
		}
		head = i, d->first_inst = i, d->num_inst = 1;
	}
	if (r.num_uents > r.cap_ent_data)
		r.ent_data = realloc(r.ent_data, (r.cap_ent_data = r.num_uents * 2) * sizeof(uentity_t));
	uentity_t *ed = r.ent_data;
	for (int i = 0; i < r.num_uents; i++)
		ed[i] = r.uents[i].u;
	SDL_GPUCopyPass *copy = SDL_BeginGPUCopyPass(cmd);
	storage_upload(copy, &r.palette_st, r.palette, r.num_palette * 2 * sizeof *r.palette);
	storage_upload(copy, &r.ents_st, r.ent_data, r.num_uents * sizeof(uentity_t));
	storage_upload(copy, &r.inst_st, r.inst, r.num_mdraws * sizeof *r.inst);
	SDL_EndGPUCopyPass(copy);
}

// draws r.mdraws[*i..] while first_person matches: buffers bound and the entity uniform pushed
// when they change
static void draw_mdraws(SDL_GPUCommandBuffer *cmd, SDL_GPURenderPass *pass, int *i, int first_person, float time)
{
	const struct gmodel_s *bound = NULL;
	if (*i < r.num_mdraws && r.mdraws[*i].first_person == first_person)
		SDL_BindGPUVertexStorageBuffers(pass, 0, (SDL_GPUBuffer *[3]){r.palette_st.buf, r.ents_st.buf, r.inst_st.buf}, 3);
	for (; *i < r.num_mdraws && r.mdraws[*i].first_person == first_person; (*i)++) {
		const struct mdraw_s *d = &r.mdraws[*i];
		if (!d->num_inst) // drawn with the run's first
			continue;
		if (d->gm != bound) {
			bound = d->gm;
			SDL_BindGPUVertexBuffers(pass, 0, &(SDL_GPUBufferBinding){.buffer = d->gm->vbuf}, 1);
			SDL_BindGPUIndexBuffer(pass, &(SDL_GPUBufferBinding){.buffer = d->gm->ibuf}, SDL_GPU_INDEXELEMENTSIZE_32BIT);
		}
		push_vertex_uniform(cmd, 2, (const int32_t[4]){d->first_inst}, 16);
		instances = (uint32_t)d->num_inst, draw_group = d->gm->surfs[d->surf].group;
		draw_stages(cmd, pass, d->mat, -1, d->gm->surfs[d->surf].first, d->gm->surfs[d->surf].count, time, PK_SKINNED);
		instances = 1, draw_group = NULL;
	}
}

int R_EntityTag(int ent, int first_person, const char *tag, float origin[3], float axis[3][3])
{
	int t = 0;
	while (t < r.num_tag_names && strcmp(r.tag_names[t], tag))
		t++;
	if (t == r.num_tag_names) { // recorded from the next frame on
		if (t < (int)(sizeof r.tag_names / sizeof *r.tag_names))
			SDL_strlcpy(r.tag_names[r.num_tag_names++], tag, sizeof r.tag_names[0]);
		return 0;
	}
	for (int i = 0; i < r.num_tags; i++)
		if (r.tags[i].ent == ent && r.tags[i].first_person == first_person && r.tags[i].name == t) {
			memcpy(origin, r.tags[i].origin, 12);
			if (axis)
				memcpy(axis, r.tags[i].axis, sizeof r.tags[i].axis);
			return 1;
		}
	return 0;
}

int R_TagFlash(int ent, int first_person, float out[3]) { return R_EntityTag(ent, first_person, "tag_flash", out, NULL); }

// the view uniform for an entity: view_proj times its model matrix, the eye's origin and forward
// in the entity's space (texture environment maps, fog distance)
static void entity_view(const uview_t *world, const float origin[3], const float angles[3], uview_t *out)
{
	float axis[3][3], model[16] = {0};
	angle_axis(angles, axis);
	for (int c = 0; c < 3; c++) {
		for (int k = 0; k < 3; k++)
			model[c * 4 + k] = axis[c][k];
		model[12 + c] = origin[c];
	}
	model[15] = 1;
	for (int c = 0; c < 4; c++)
		for (int row = 0; row < 4; row++) {
			float s = 0;
			for (int k = 0; k < 4; k++)
				s += world->m[k * 4 + row] * model[c * 4 + k];
			out->m[c * 4 + row] = s;
		}
	float d[3] = {world->origin[0] - origin[0], world->origin[1] - origin[1], world->origin[2] - origin[2]};
	for (int k = 0; k < 3; k++) {
		out->origin[k] = d[0] * axis[k][0] + d[1] * axis[k][1] + d[2] * axis[k][2];
		out->forward[k] = world->forward[0] * axis[k][0] + world->forward[1] * axis[k][1] + world->forward[2] * axis[k][2];
	}
	out->origin[3] = world->origin[3];
}

static void resize_targets(uint32_t w, uint32_t h)
{
	if (w == r.width && h == r.height)
		return;
	if (r.depth)
		SDL_ReleaseGPUTexture(r.dev, r.depth);
	if (r.scene)
		SDL_ReleaseGPUTexture(r.dev, r.scene);
	if (r.saved)
		SDL_ReleaseGPUTexture(r.dev, r.saved);
	SDL_GPUTextureCreateInfo ci = {.type = SDL_GPU_TEXTURETYPE_2D,
				       .format = r.depth_format,
				       .usage = SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET,
				       .width = w,
				       .height = h,
				       .layer_count_or_depth = 1,
				       .num_levels = 1};
	r.depth = SDL_CreateGPUTexture(r.dev, &ci);
	ci.format = SCENE_FORMAT;
	ci.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
	r.scene = SDL_CreateGPUTexture(r.dev, &ci);
	ci.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
	r.saved = SDL_CreateGPUTexture(r.dev, &ci);
	r.saved_valid = 0;
	r.width = w, r.height = h;
}

void R_TakeSpeeds(double out[5])
{
	memcpy(out, speeds, sizeof speeds);
	memset(speeds, 0, sizeof speeds);
}

// the world this frame: surfaces outside the view left out, and the static models (R_AddStaticModelSurfaces 0x505260): each one's LOD for its
// distance from the view (0x4ea0c0: times lodScale = tan(the smaller fov / 2) / tan(40) * r_lodscale,
// plus r_lodbias, over its scale; XModelGetLodForDist 0x48bd70: the first LOD whose distance is
// beyond it or 0, none past the last), none outside the view; their pieces of that LOD become each
// batch's indirect draws (adjacent ones merged)
// a box in front of the view's planes (its corner furthest along each normal)
static int box_in_view(const float (*planes)[4], const float mins[3], const float maxs[3])
{
	for (int p = 0; p < vis.num_planes; p++) {
		float d = 0;
		for (int k = 0; k < 3; k++)
			d += planes[p][k] * (planes[p][k] >= 0 ? maxs[k] : mins[k]);
		if (d < planes[p][3])
			return 0;
	}
	return 1;
}

static void world_draws(SDL_GPUCommandBuffer *cmd, const float origin[3], const float angles[3], float fov_x,
			       float fov_y)
{
	(void)origin, (void)angles, (void)fov_x, (void)fov_y; // view_vis's; the LODs from lod_setup's view
	if (vis.same && r.num_cmds)
		return; // the same view: last frame's commands are in the indirect buffer still
	float (*planes)[4] = vis.planes;
	int cells = vis.cells;
	for (int i = 0; i < r.num_statics; i++) {
		struct static_inst *si = &r.statics[i];
		si->lod = -1;
		if (si->num_cells < 0) {
			float mn[3], mx[3];
			for (int k = 0; k < 3; k++)
				mn[k] = si->center[k] - si->radius, mx[k] = si->center[k] + si->radius;
			si->num_cells = R_CellsInBox(mn, mx, si->cells, 8);
		}
		if (cells && si->num_cells > 0) { // in no cell the walk reached
			int seen = 0;
			for (int c = 0; c < si->num_cells && !seen; c++)
				seen = r.cell_vis[si->cells[c]];
			if (!seen)
				continue;
		}
		int in = 1;
		for (int p = 0; p < vis.num_planes && in; p++)
			in = planes[p][0] * si->center[0] + planes[p][1] * si->center[1] + planes[p][2] * si->center[2] - planes[p][3] >=
			     -si->radius;
		if (!in)
			continue;
		float dist = lod_distance(si->origin, si->scale);
		for (int l = 0; l < si->num_lods && si->lod < 0; l++)
			if (si->lod_dist[l] == 0 || dist < si->lod_dist[l])
				si->lod = l;
	}
	r.num_cmds = 0;
	for (int b = 0; b < r.num_batches; b++) {
		batch_t *bt = &r.batches[b];
		bt->first_cmd = (uint32_t)r.num_cmds, bt->num_cmds = 0;
		for (int k = bt->first_piece; k < bt->first_piece + bt->num_pieces; k++) {
			const struct piece *pc = &r.pieces[k];
			if (pc->inst >= 0 ? r.statics[pc->inst].lod != pc->lod
			    : cells && pc->soup ? !r.surf_vis[pc->soup - 1] // the walk tested it against the frustum already
						 : !box_in_view(planes, pc->mins, pc->maxs))
				continue;
			SDL_GPUIndexedIndirectDrawCommand *last = bt->num_cmds ? &r.cmds[r.num_cmds - 1] : NULL;
			if (last && last->first_index + last->num_indices == pc->first) {
				last->num_indices += pc->count;
				continue;
			}
			if (r.num_cmds == r.cap_cmds)
				r.cmds = realloc(r.cmds, (r.cap_cmds = r.cap_cmds ? r.cap_cmds * 2 : 1024) * sizeof *r.cmds);
			r.cmds[r.num_cmds++] = (SDL_GPUIndexedIndirectDrawCommand){.num_indices = pc->count, .num_instances = 1,
										  .first_index = pc->first};
			bt->num_cmds++;
		}
	}
	uint32_t bytes = (uint32_t)r.num_cmds * sizeof *r.cmds;
	if (!bytes)
		return;
	dynbuf_t *db = &r.indirect;
	if (bytes > db->vcap) {
		SDL_ReleaseGPUBuffer(r.dev, db->vbuf);
		SDL_ReleaseGPUTransferBuffer(r.dev, db->tb);
		db->vcap = bytes * 2;
		db->vbuf = SDL_CreateGPUBuffer(r.dev, &(SDL_GPUBufferCreateInfo){.usage = SDL_GPU_BUFFERUSAGE_INDIRECT, .size = db->vcap});
		db->tb = SDL_CreateGPUTransferBuffer(r.dev, &(SDL_GPUTransferBufferCreateInfo){.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD,
											     .size = db->vcap});
	}
	memcpy(SDL_MapGPUTransferBuffer(r.dev, db->tb, true), r.cmds, bytes);
	SDL_UnmapGPUTransferBuffer(r.dev, db->tb);
	SDL_GPUCopyPass *copy = SDL_BeginGPUCopyPass(cmd);
	SDL_UploadToGPUBuffer(copy, &(SDL_GPUTransferBufferLocation){.transfer_buffer = db->tb},
			      &(SDL_GPUBufferRegion){.buffer = db->vbuf, .size = bytes}, true);
	SDL_EndGPUCopyPass(copy);
}

static float view_fov;
void R_SetFov(float fov_x) { view_fov = fov_x; }

// ---- screenshots: the frame's present pass once more into a texture that is read back (the frame
// waits for the GPU)

static struct {
	int pending, w, h;
	uint8_t *rgb;
} shot;

void R_RequestScreenShot(void) { shot.pending = 1; }

uint8_t *R_TakeScreenShot(int *w, int *h)
{
	uint8_t *p = shot.rgb;
	shot.rgb = NULL;
	*w = shot.w, *h = shot.h;
	return p;
}

static void read_screen(SDL_GPUCommandBuffer *cmd, uint32_t w, uint32_t h, const float scale[4])
{
	shot.pending = 0;
	SDL_GPUTextureFormat fmt = SDL_GetGPUSwapchainTextureFormat(r.dev, r.window);
	int bgr = fmt == SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM || fmt == SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM_SRGB;
	if (!bgr && fmt != SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM && fmt != SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM_SRGB) {
		Com_Printf("screenshot: can't read a swapchain of format %d\n", (int)fmt);
		SDL_SubmitGPUCommandBuffer(cmd);
		return;
	}
	SDL_GPUTexture *t = SDL_CreateGPUTexture(r.dev, &(SDL_GPUTextureCreateInfo){.type = SDL_GPU_TEXTURETYPE_2D,
										      .format = fmt,
										      .usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET,
										      .width = w,
										      .height = h,
										      .layer_count_or_depth = 1,
										      .num_levels = 1});
	SDL_GPUTransferBuffer *tb = SDL_CreateGPUTransferBuffer(
		r.dev, &(SDL_GPUTransferBufferCreateInfo){.usage = SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD, .size = w * h * 4});
	SDL_GPURenderPass *pass = SDL_BeginGPURenderPass(
		cmd, &(SDL_GPUColorTargetInfo){.texture = t, .load_op = SDL_GPU_LOADOP_DONT_CARE, .store_op = SDL_GPU_STOREOP_STORE}, 1, NULL);
	reset_gpu_state();
	last_draw.m = NULL;
	bind_pipeline(pass, r.present);
	push_fragment_uniform(cmd, 0, scale, 4 * sizeof *scale);
	bind_fragment_samplers(pass, &(SDL_GPUTextureSamplerBinding){.texture = r.scene, .sampler = r.samplers[3]}, 1);
	SDL_DrawGPUPrimitives(pass, 3, 1, 0, 0);
	SDL_EndGPURenderPass(pass);
	SDL_GPUCopyPass *copy = SDL_BeginGPUCopyPass(cmd);
	SDL_DownloadFromGPUTexture(copy, &(SDL_GPUTextureRegion){.texture = t, .w = w, .h = h, .d = 1},
				   &(SDL_GPUTextureTransferInfo){.transfer_buffer = tb});
	SDL_EndGPUCopyPass(copy);
	SDL_GPUFence *fence = SDL_SubmitGPUCommandBufferAndAcquireFence(cmd);
	if (fence) {
		SDL_WaitForGPUFences(r.dev, true, &fence, 1);
		SDL_ReleaseGPUFence(r.dev, fence);
		const uint8_t *p = SDL_MapGPUTransferBuffer(r.dev, tb, false);
		free(shot.rgb);
		shot.rgb = p ? malloc((size_t)w * h * 3) : NULL;
		for (size_t i = 0; shot.rgb && i < (size_t)w * h; i++) {
			shot.rgb[i * 3] = p[i * 4 + (bgr ? 2 : 0)];
			shot.rgb[i * 3 + 1] = p[i * 4 + 1];
			shot.rgb[i * 3 + 2] = p[i * 4 + (bgr ? 0 : 2)];
		}
		if (p)
			SDL_UnmapGPUTransferBuffer(r.dev, tb);
		shot.w = (int)w, shot.h = (int)h;
	}
	SDL_ReleaseGPUTransferBuffer(r.dev, tb);
	SDL_ReleaseGPUTexture(r.dev, t);
}

void R_RenderView(const float origin[3], const float angles[3])
{
	Uint64 t0 = SDL_GetTicksNS();
	update_samplers(); // r_textureMode / anisotropy changed
	SDL_GPUCommandBuffer *cmd = SDL_AcquireGPUCommandBuffer(r.dev);
	SDL_GPUTexture *swap;
	uint32_t w, h;
	if (!SDL_WaitAndAcquireGPUSwapchainTexture(cmd, r.window, &swap, &w, &h) || !swap) {
		SDL_SubmitGPUCommandBuffer(cmd); // minimized
		return;
	}
	Uint64 t1 = SDL_GetTicksNS();
	last_draw.m = NULL; // a new command buffer: nothing bound or pushed yet
	resize_targets(w, h);
	memcpy(r.eye, origin, sizeof r.eye);
	float fov_x = view_fov > 0 ? view_fov : Cvar_Get("cg_fov", "80", CVAR_ARCHIVE)->value;
	float fov_y = atanf(tanf(fov_x * (float)M_PI / 360) * 3 / 4) * 360 / (float)M_PI;
	// Hor+: the horizontal fov at this aspect
	float view_fov_x = atanf(tanf(fov_y * (float)M_PI / 360) * (float)w / (float)h) * 360 / (float)M_PI;
	lod_setup(origin, view_fov_x, fov_y);
	view_vis(origin, angles, view_fov_x, fov_y);
	build_model_ents(cmd);
	float time = (float)(SDL_GetTicks() % 3600000) / 1000; // ponytail: the client's time once cgame exists
	angle_axis(angles, deform_axis);
	sun_pictures(origin, angles, view_fov_x, fov_y, w, h);
	const geometry_t *polys = build_polys(cmd, time, vis.cells ? r.surf_vis : NULL), *pics = build_pics(cmd, w, h);
	water_uploads(cmd, (int)(time * 1000));
	world_draws(cmd, origin, angles, view_fov_x, fov_y);
	Uint64 t2 = SDL_GetTicksNS();
	speeds[0] += (t1 - t0) / 1e6, speeds[1] += (t2 - t1) / 1e6;
	// r_fastsky (RB_StageIteratorSky 0x4e84d0): no sky box; the view cleared to the fog's color, or
	// without fog grey at half identityLight (0x4d625b; ponytail: the original's third color source,
	// 0x16c4c50 when 0x1407300 > 0, not identified)
	static cvar_t *fastsky;
	if (!fastsky)
		fastsky = Cvar_Get("r_fastsky", "0", CVAR_ARCHIVE);
	float grey = fastsky->integer ? 0.25f : 0;
	SDL_GPURenderPass *pass = SDL_BeginGPURenderPass(
		cmd,
		&(SDL_GPUColorTargetInfo){.texture = r.scene,
					  // the fog's color (not halved like a stage's: overbright doubles it), seen where nothing draws
					  .clear_color = {r.fog.mode ? r.fog.color[0] : grey, r.fog.mode ? r.fog.color[1] : grey, r.fog.mode ? r.fog.color[2] : grey, 1},
					  .load_op = SDL_GPU_LOADOP_CLEAR,
					  .store_op = SDL_GPU_STOREOP_STORE},
		1,
		&(SDL_GPUDepthStencilTargetInfo){.texture = r.depth,
						 .clear_depth = 0,
						 .load_op = SDL_GPU_LOADOP_CLEAR,
						 .store_op = SDL_GPU_STOREOP_DONT_CARE,
						 .stencil_load_op = SDL_GPU_LOADOP_DONT_CARE,
						 .stencil_store_op = SDL_GPU_STOREOP_DONT_CARE});
	reset_gpu_state();
	// Hor+: cg_fov is horizontal at 4:3, keep its vertical angle on any aspect. The sky box only
	// when the walk reached a sky surface (the original draws it where they are; an r_zfar walk
	// that stops short leaves the clear)
	// ponytail: the whole box, not only the sky surfaces' part of the screen. It goes after the
	// opaque world (depth 0: only on pixels nothing covered; ~0.4 ms of a 2.1 ms hurtgen frame
	// when drawn first), before the first batch that blends over what is behind it
	int sky = r.sky_vbuf && sky_seen() && !fastsky->integer;
	if (sky && !r.num_batches)
		draw_sky(cmd, pass, angles, fov_y, (float)w / h);
	if (r.num_batches) {
		uview_t view = {{0}, {0}, {0}};
		R_ViewMatrix(view.m, origin, angles, fov_y, (float)w / h);
		memcpy(view.origin, origin, 12);
		view.origin[3] = time;
		float p = angles[0] * (float)M_PI / 180, y = angles[1] * (float)M_PI / 180;
		view.forward[0] = cosf(p) * cosf(y), view.forward[1] = cosf(p) * sinf(y), view.forward[2] = -sinf(p);
		push_vertex_uniform(cmd, 0, &view, sizeof view);
		SDL_BindGPUVertexBuffers(pass, 0, (SDL_GPUBufferBinding[]){{.buffer = r.vbuf}, {.buffer = r.tbuf}}, 2);
		SDL_BindGPUIndexBuffer(pass, &(SDL_GPUBufferBinding){.buffer = r.ibuf}, SDL_GPU_INDEXELEMENTSIZE_32BIT);
		float dl[MAX_DLIGHTS][2][4];
		int ndl = frame_dlights(dl, NULL, NULL);
		for (int i = 0; i <= r.model_batches[1]; i++) {
			const batch_t *bt = &r.batches[i];
			if (sky && (i == r.model_batches[1] || !opaque(bt->mat))) {
				sky = 0;
				draw_sky(cmd, pass, angles, fov_y, (float)w / h);
				push_vertex_uniform(cmd, 0, &view, sizeof view);
				SDL_BindGPUVertexBuffers(pass, 0, (SDL_GPUBufferBinding[]){{.buffer = r.vbuf}, {.buffer = r.tbuf}}, 2);
				SDL_BindGPUIndexBuffer(pass, &(SDL_GPUBufferBinding){.buffer = r.ibuf}, SDL_GPU_INDEXELEMENTSIZE_32BIT);
			}
			if (i == r.model_batches[1])
				break;
			if (bt->num_pieces) { // the world: this frame's visible pieces and LODs
				if (!bt->num_cmds)
					continue;
				indirect.buf = r.indirect.vbuf, indirect.first = bt->first_cmd, indirect.count = bt->num_cmds;
				draw_group = bt->group >= 0 ? r.groups[bt->group] : NULL;
				draw_stages(cmd, pass, bt->mat, bt->lightmap, bt->first_index, bt->num_indices, time, 0);
				indirect.count = 0, draw_group = NULL;
				if (ndl && bt->dlight && bt->group >= 0) // a merged group: each member with its own image
					for (int k = bt->first_member; k < bt->first_member + bt->num_members; k++)
						draw_dlights(cmd, pass, &r.members[k], dl, ndl, time);
				else if (ndl && bt->dlight)
					draw_dlights(cmd, pass, bt, dl, ndl, time);
				continue;
			}
			draw_stages(cmd, pass, bt->mat, bt->lightmap, bt->first_index, bt->num_indices, time, 0);
			if (ndl && bt->dlight)
				draw_dlights(cmd, pass, bt, dl, ndl, time);
		}
		// ponytail: entities after the whole world, not merged into its sort order
		for (int e = 0; e < r.num_ents; e++) {
			int model = r.ents[e].model;
			if (model <= 0 || model >= r.num_models)
				continue;
			uview_t ev = {{0}, {0}, {0}};
			entity_view(&view, r.ents[e].origin, r.ents[e].angles, &ev);
			push_vertex_uniform(cmd, 0, &ev, sizeof ev);
			ndl = r.num_dlights ? frame_dlights(dl, r.ents[e].origin, r.ents[e].angles) : 0;
			for (int i = r.model_batches[model]; i < r.model_batches[model + 1]; i++) {
				const batch_t *bt = &r.batches[i];
				draw_stages(cmd, pass, bt->mat, bt->lightmap, bt->first_index, bt->num_indices, time, 0);
				if (ndl && bt->dlight)
					draw_dlights(cmd, pass, bt, dl, ndl, time);
			}
		}
		int i = 0;
		if (r.num_mdraws) {
			push_vertex_uniform(cmd, 0, &view, sizeof view);
			draw_mdraws(cmd, pass, &i, 0, time);
		}
		int pi = 0; // effects and marks, in the order they came
		if (polys->num_items) {
			push_vertex_uniform(cmd, 0, &view, sizeof view);
			SDL_BindGPUVertexBuffers(pass, 0, &(SDL_GPUBufferBinding){.buffer = r.dynfx.vbuf}, 1);
			SDL_BindGPUIndexBuffer(pass, &(SDL_GPUBufferBinding){.buffer = r.dynfx.ibuf}, SDL_GPU_INDEXELEMENTSIZE_32BIT);
			for (; pi < polys->num_items && !polys->items[pi].model; pi++)
				draw_stages(cmd, pass, polys->items[pi].mat, polys->items[pi].lightmap, polys->items[pi].first, polys->items[pi].count, time, 0);
		}
		if (i < r.num_mdraws || pi < polys->num_items) { // the first-person weapon: over the scene, near plane 0.1
			// (the original's depth hack: its own projection, depth range 0..0.2)
			SDL_EndGPURenderPass(pass);
			pass = SDL_BeginGPURenderPass(
				cmd,
				&(SDL_GPUColorTargetInfo){.texture = r.scene, .load_op = SDL_GPU_LOADOP_LOAD, .store_op = SDL_GPU_STOREOP_STORE},
				1,
				&(SDL_GPUDepthStencilTargetInfo){.texture = r.depth,
								 .clear_depth = 0,
								 .load_op = SDL_GPU_LOADOP_CLEAR,
								 .store_op = SDL_GPU_STOREOP_DONT_CARE,
								 .stencil_load_op = SDL_GPU_LOADOP_DONT_CARE,
								 .stencil_store_op = SDL_GPU_STOREOP_DONT_CARE});
			reset_gpu_state();
			last_draw.m = NULL; // a new pass
			uview_t fp = view;
			fp.m[12 + 2] = 0.1f;
			push_vertex_uniform(cmd, 0, &fp, sizeof fp);
			draw_mdraws(cmd, pass, &i, 1, time);
			if (pi < polys->num_items) { // depthHack effects (the view weapon's flash light) with it
				SDL_BindGPUVertexBuffers(pass, 0, &(SDL_GPUBufferBinding){.buffer = r.dynfx.vbuf}, 1);
				SDL_BindGPUIndexBuffer(pass, &(SDL_GPUBufferBinding){.buffer = r.dynfx.ibuf}, SDL_GPU_INDEXELEMENTSIZE_32BIT);
				for (; pi < polys->num_items; pi++)
					draw_stages(cmd, pass, polys->items[pi].mat, polys->items[pi].lightmap, polys->items[pi].first, polys->items[pi].count, time, 0);
			}
		}
	}
	r.num_ents = r.num_dlights = 0;
	// shell shock (the cgame between the scene and the 2D: 0x3002e900): the last saved screen over
	// this one at alpha min(0.01^(age / ms), 0.99) (RB 0x4d86b0), then this one saved (0x4d8620)
	int now = (int)SDL_GetTicks();
	if (r.blend_ms > 0 && r.saved_valid && now - r.saved_time < r.blend_ms) {
		double a = pow(0.01, (double)(now - r.saved_time) / r.blend_ms);
		float parms[4] = {1, (float)lrint((a > 0.99 ? 0.99 : a) * 255 + 9.313226e-10) / 255, 0, 0};
		bind_pipeline(pass, r.screen_blend);
		push_fragment_uniform(cmd, 0, parms, sizeof parms);
		bind_fragment_samplers(pass, &(SDL_GPUTextureSamplerBinding){.texture = r.saved, .sampler = r.samplers[3]}, 1);
		SDL_DrawGPUPrimitives(pass, 3, 1, 0, 0);
		last_draw.m = NULL;
	}
	if (r.save_screen) {
		SDL_EndGPURenderPass(pass);
		SDL_GPUCopyPass *copy = SDL_BeginGPUCopyPass(cmd);
		SDL_CopyGPUTextureToTexture(copy, &(SDL_GPUTextureLocation){.texture = r.scene},
					    &(SDL_GPUTextureLocation){.texture = r.saved}, w, h, 1, false);
		SDL_EndGPUCopyPass(copy);
		r.saved_time = now, r.saved_valid = 1;
		pass = SDL_BeginGPURenderPass(
			cmd,
			&(SDL_GPUColorTargetInfo){.texture = r.scene, .load_op = SDL_GPU_LOADOP_LOAD, .store_op = SDL_GPU_STOREOP_STORE},
			1,
			&(SDL_GPUDepthStencilTargetInfo){.texture = r.depth,
							 .clear_depth = 0,
							 .load_op = SDL_GPU_LOADOP_CLEAR,
							 .store_op = SDL_GPU_STOREOP_DONT_CARE,
							 .stencil_load_op = SDL_GPU_LOADOP_DONT_CARE,
							 .stencil_store_op = SDL_GPU_STOREOP_DONT_CARE});
		reset_gpu_state();
		last_draw.m = NULL;
	}
	r.blend_ms = r.save_screen = 0;
	if (pics->num_items) { // 2D over everything, in the order it was drawn
		uview_t ortho = {{0}, {0}, {0}};
		ortho.m[0] = 2.0f / w, ortho.m[5] = -2.0f / h, ortho.m[12] = -1, ortho.m[13] = 1, ortho.m[15] = 1;
		push_vertex_uniform(cmd, 0, &ortho, sizeof ortho);
		SDL_BindGPUVertexBuffers(pass, 0, &(SDL_GPUBufferBinding){.buffer = r.dyn2d.vbuf}, 1);
		SDL_BindGPUIndexBuffer(pass, &(SDL_GPUBufferBinding){.buffer = r.dyn2d.ibuf}, SDL_GPU_INDEXELEMENTSIZE_32BIT);
		r.drawing_2d = 1;
		for (int i = 0; i < pics->num_items; i++)
			draw_stages(cmd, pass, pics->items[i].mat, -1, pics->items[i].first, pics->items[i].count, time, PK_NO_DEPTH_TEST);
		r.drawing_2d = 0;
	}
	SDL_EndGPURenderPass(pass);

	pass = SDL_BeginGPURenderPass(cmd,
				      &(SDL_GPUColorTargetInfo){.texture = swap,
								.load_op = SDL_GPU_LOADOP_DONT_CARE,
								.store_op = SDL_GPU_STOREOP_STORE},
				      1, NULL);
	reset_gpu_state();
	float scale[4] = {(float)(1 << Cvar_Get("r_overBrightBits", "1", CVAR_ARCHIVE | CVAR_LATCH)->integer), 1, 0, 0};
	bind_pipeline(pass, r.present);
	push_fragment_uniform(cmd, 0, scale, sizeof scale);
	bind_fragment_samplers(pass, &(SDL_GPUTextureSamplerBinding){.texture = r.scene, .sampler = r.samplers[3]}, 1);
	SDL_DrawGPUPrimitives(pass, 3, 1, 0, 0);
	SDL_EndGPURenderPass(pass);
	Uint64 t3 = SDL_GetTicksNS();
	if (shot.pending)
		read_screen(cmd, w, h, scale); // submits
	else
		SDL_SubmitGPUCommandBuffer(cmd);
	speeds[2] += (t3 - t2) / 1e6, speeds[0] += (SDL_GetTicksNS() - t3) / 1e6;
}

SDL_Window *R_Window(void) { return r.window; }
void R_FreeWorld(void)
{
	free_world();
	R_SunClear();
}
void R_BlendSavedScreen(int ms) { r.blend_ms = ms; }
void R_SaveScreen(void) { r.save_screen = 1; }
