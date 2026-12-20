// libcod1 engine: the in-game HUD (ui_mp/hud.txt and its ownerdraws). See cg_hud.c.
#pragma once
#include "bg.h"

// ps: the player's own state, NULL while spectating or dead (only the server's HUD elements then);
// time: the client's server time, ms
void CG_DrawHUD(const playerstate_t *ps, int time, const float view_origin[3], const float view_angles[3]);
void CG_TeamColor(int team, float c[4]); // a team's color (rgb; alpha 1)
void CG_ScoresOpened(void);  // +scores on a closed scoreboard: back to its top
int CG_ScoreboardKey(int key); // a key pressed with the scoreboard held: 1 when it scrolled it
int CG_CrosshairPlayer(void); // the player under the crosshair in the last second, else -1 (messagemode3)
// a hint text: "[%s]" (any case) -> "[keys]", then the next "%s" -> name (NULL: none) (tests)
const char *CG_HintFill(const char *s, const char *keys, const char *name);
// a hit from yaw/pitch (0..255; 255 255: no direction) for damage (CG_DamageFeedback); snap_time:
// the snapshot's server time, time: the client's
void CG_DamageFeedback(int yaw, int pitch, int damage, int snap_time, int time);
void CG_UpdateAdsLatch(const playerstate_t *ps); // once a frame with the view weapon
int CG_AdsRising(void); // the sight going up since it left 0 or 1 (the zoom and overlay parts by it)
int CG_InScope(const playerstate_t *ps); // looking through a sight overlay
void CG_DamageKick(const playerstate_t *ps, int time, float angles[3]); // the first-person view's pitch/roll kick
void CG_ClearDamage(void); // map restart
