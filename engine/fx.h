// libcod1 engine: effects (fx/*.efx). See fx.c.
#pragma once

#define FX_MAX_EFFECTS 128 // ids 1..127 (CFxScheduler::PlayEffect's check)

typedef struct {
	int ent, first_person; // the entity whose model carries the tag (first_person: the view weapon)
	char tag[32];
} fx_bolt_t;

void FX_Init(void);			// drops every effect and template (a new map)
int FX_Register(const char *name);	// "fx/x.efx" or "fx/x": its id, 0 when it fails to load
const char *FX_Name(int id);		// "" for none
// plays effect id at origin: axis[0] is its forward (NULL: up, CFxScheduler::PlayEffect 0x4936c0)
void FX_Play(int id, const float origin[3], const float axis[3][3]);
void FX_PlayDir(int id, const float origin[3], const float dir[3]); // axis from dir (0x4a1800)
// on an entity's tag, followed by the primitives flagged "relative" (FX_PlayEntityEffectID)
void FX_PlayBolted(int id, const fx_bolt_t *bolt);
// advances every effect to time (the cgame's, ms) and adds them to the next frame; view: the camera
// (sprites face it, cullrange is measured from it)
void FX_Frame(int time, const float view_origin[3], const float view_axis[3][3]);
int FX_Active(void);  // live primitives and scheduled spawns (tests)
int FX_Spawned(void); // primitives created since FX_Init (tests)

// a decal primitive: the cgame's impact mark (CreateEffect case 7 -> cgame export 0xe)
typedef void (*fx_mark_fn)(const char *material, const float origin[3], const float dir[3], float rotation,
			   const float rgba[4], float radius, int life);
void FX_SetMarkHandler(fx_mark_fn fn);
