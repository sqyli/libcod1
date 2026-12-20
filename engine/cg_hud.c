// libcod1 engine: the in-game HUD. ui_mp/hud.txt lays it out (menus of items); the items with an
// ownerdraw are painted here like the cgame's CG_OwnerDraw (0x30026bb0) does.
#include "cg_hud.h"
#include "common.h"
#include "q_math.h"
#include "keys.h"
#include "con.h"
#include "localize.h"
#include "net.h"
#include "renderer.h"
#include "snd.h"
#include "ui_menu.h"
#include <SDL3/SDL_timer.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
	CG_PLAYER_WEAPON_NAME = 81,
	CG_PLAYER_WEAPON_NAME_BACK = 82,
	CG_PLAYER_WEAPON_MODE_ICON = 83,
	CG_PLAYER_AMMO_VALUE = 5,
	CG_PLAYER_AMMO_BACKDROP = 6,
	CG_PLAYER_STANCE = 20,
	CG_PLAYER_AMMOCLIP_VALUE = 70,
	CG_PLAYER_COMPASS = 84,
	CG_PLAYER_COMPASS_BACK = 85,
	CG_PLAYER_COMPASS_POINTERS = 86,
	CG_PLAYER_COMPASS_FRIENDS = 88,
	CG_PLAYER_BAR_HEALTH = 89,
	CG_DRAW_SHADER = 91,
	CG_CURSORHINT = 72,
};
#define CS_NORTHYAW 11
#define CS_SHADERS 1500

static const playerstate_t *ps;
static int now, loaded, weapon_time, last_weapon = -1;
static float view_org[3], view_yaw; // the refdef's
static int ads_rising; // the sight's direction since it left 0 or 1 (0x30036bd0)

// ---- text in an item's scale, style and color, at its rect's left baseline
static float item_text(const menu_item_t *it, float x, float y, const char *s)
{
	return R_DrawText(x, y, Menu_FontSize(it->textscale), it->textscale, it->forecolor, s, it->textstyle);
}

static float item_text_width(const menu_item_t *it, const char *s)
{
	return R_TextWidth(Menu_FontSize(it->textscale), it->textscale, s);
}

// ---- health bar (0x300248c0): health / max health of the width and the image; the color from
// the item's (dark green when full: red and blue fall off above half health, green below); the
// health just lost stays red and shrinks 0.0012 of the bar per ms
static void health_bar(const menu_item_t *it, float x, float y, float w, float h)
{
	static float shown;
	static int hold, client = -1;
	float f = ps->stats[0] && ps->stats[2] ? (float)ps->stats[0] / ps->stats[2] : 0;
	f = f < 0 ? 0 : f > 1 ? 1 : f;
	if (f > 0) {
		float c[4] = {it->forecolor[0], it->forecolor[1], it->forecolor[2], it->forecolor[3]};
		if (f <= 0.5f)
			c[1] = (f + 0.2f) * c[1] + 0.3f;
		else
			c[0] = 2 * (1 - f) * c[0], c[2] = 2 * (1 - f) * c[2];
		R_DrawStretchPic(x, y, f * w, h, 0, 0, f, 1, it->background, c);
	}
	static int last_time;
	int frametime = now - last_time;
	last_time = now;
	if (client != ps->client_num) {
		shown = f, hold = 1, client = ps->client_num;
	} else if (shown <= f) {
		shown = f, hold = 1;
	} else if (!hold) {
		shown -= frametime * 0.0012f;
		if (shown <= f)
			shown = f, hold = 1;
	} else
		hold = hold - frametime < 0 ? 0 : hold - frametime;
	if (f < shown) {
		static const float red[4] = {1, 0, 0, 1};
		R_DrawStretchPic(x + f * w, y, (shown - f) * w, h, f, 0, shown, 1, it->background, red);
	}
}

// ---- ammo (0x30025ab0): the clip at the left, " | " in the middle, the reserve at the right
static void ammo_value(const menu_item_t *it, float x, float y, float w)
{
	int wpn = ps->weapon;
	if (wpn <= 0 || wpn > bg_num_weapons)
		return;
	const weapon_info_t *wi = &bg_weapons[wpn];
	int clip = wi->clip_only ? -1 : ps->ammoclip[wi->clip_index];
	// ponytail: weapons sharing an ammo cap (sharedAmmoCapIndex) sum theirs in the original
	int reserve = wi->clip_only ? ps->ammoclip[wi->clip_index] : ps->ammo[wi->ammo_index];
	char a[16], b[16];
	snprintf(a, sizeof a, "%d", clip > 999 ? 999 : clip);
	snprintf(b, sizeof b, "%d", reserve > 999 ? 999 : reserve);
	if (clip < 0) {
		if (reserve >= 0)
			item_text(it, (w - item_text_width(it, b)) * 0.5f + x, y, b);
		return;
	}
	if (reserve < 0) {
		item_text(it, (w - item_text_width(it, a)) * 0.5f + x, y, a);
		return;
	}
	item_text(it, x, y, a);
	item_text(it, x + w - item_text_width(it, b), y, b);
	item_text(it, (w - item_text_width(it, "|")) * 0.5f + x, y, "|");
}

// ---- compass (0x30024800, 0x30019bd0): the face turns with the view like a needle: the offset
// from the target (view yaw - the map's north) swings back under a constant pull with friction,
// in steps of at most 5 ms; a frame gap over 500 ms snaps it
static float compass_angle(void)
{
	static float angle, vel;
	static int last = -1;
	float target = (float)((int)lrintf((ps->viewangles[1] - (float)atof(CL_ConfigString(CS_NORTHYAW))) * (65536.0f / 360)) & 65535) *
		       (360.0f / 65536);
	int t = now - last;
	if (last < 0 || now < last || t > 500) {
		last = now, angle = target, vel = 0;
		return angle;
	}
	last = now;
	float diff = angle - target;
	diff -= floorf((diff + 180) / 360) * 360;
	while (t > 0) {
		int step = t < 6 ? t : 5;
		t -= step;
		float dt = step * 0.001f;
		if (fabsf(diff) < 0.25f && fabsf(vel) < 1) {
			vel = 0;
			return angle = target;
		}
		diff = (float)((int)lrintf((vel * dt + diff) * (65536.0f / 360)) & 65535) * (360.0f / 65536);
		if (diff > 180)
			diff -= 360;
		if (diff > 0)
			vel -= dt * 1000;
		else if (diff < 0)
			vel += dt * 1000;
		vel -= 2 * vel * dt;
		if (vel > 0) {
			if (diff > 0)
				vel -= vel * dt * 3.5f;
			vel -= dt;
			if (vel < 0)
				vel = 0;
		} else {
			if (diff < 0)
				vel -= vel * dt * 3.5f;
			vel += dt;
			if (vel > 0)
				vel = 0;
		}
		vel = vel > 30000 ? 30000 : vel < -30000 ? -30000 : vel;
	}
	angle = (float)((int)lrintf((diff + target) * (65536.0f / 360)) & 65535) * (360.0f / 65536);
	return angle;
}

// a picture turned by angle (degrees) about its center (0x30019330: R_DrawQuadPic)
static void rotated_pic(float x, float y, float w, float h, float angle, const char *material, const float *color)
{
	float a = angle * (float)M_PI / 180, c = cosf(a), s = sinf(a), hw = w * 0.5f, hh = h * 0.5f;
	float cx = x + hw, cy = y + hh, pts[4][2];
	static const float corner[4][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}}, uv[4][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
	for (int i = 0; i < 4; i++) {
		pts[i][0] = cx + corner[i][0] * hw * c - corner[i][1] * hw * s;
		pts[i][1] = cy + corner[i][0] * hh * s + corner[i][1] * hh * c;
	}
	R_DrawQuadPic(pts, uv, material, color);
}

// ---- compass pointers: objectives (0x30024d20) and teammates (0x30013540), placed around the
// compass's center by their yaw from the view (pointer_yaw: springy with cg_hudCompassSpringyPointers)
// and pulled in toward it below cg_hudCompassMaxRange
static float hud_cvar(const char *name, const char *def) { return Cvar_Get(name, def, CVAR_ARCHIVE)->value; }

// a yaw difference in degrees through the original's 16-bit angle (truncated)
static float short_angle(double a) { return (float)((int)(a * (65536.0 / 360)) & 65535) * (360.0f / 65536); }

static float vectoyaw(float x, float y) // 0x3003a380
{
	if (x == 0 && y == 0)
		return 0;
	float yaw = (float)(atan2(y, x) * 180 / M_PI);
	return yaw < 0 ? yaw + 360 : yaw;
}



// the yaw the pointers are placed by (0x30019f00): the view's, or with cg_hudCompassSpringyPointers
// a damped spring toward it, stepped 5 ms at a time (reset after a gap over 500 ms)
static float pointer_yaw(void)
{
	static float yaw, vel;
	static int last;
	if (!Cvar_Get("cg_hudCompassSpringyPointers", "0", CVAR_ARCHIVE)->integer)
		return yaw = view_yaw;
	if (last == now)
		return yaw;
	int dt = now - last;
	if (dt < 0 || dt > 500) {
		last = now, vel = 0;
		return yaw = view_yaw;
	}
	last = now;
	double delta = AngleSubtract(yaw, view_yaw);
	if (fabs(delta) > 10)
		delta = (int)delta < 0 ? -10 : 10;
	while (dt >= 1) {
		int step = dt < 6 ? dt : 5;
		dt -= step;
		float f = step * 0.001f;
		if (fabs(delta) < 0.5 && fabsf(vel) < 2.0) {
			vel = 0;
			return yaw = view_yaw;
		}
		delta = AngleNormalize180((float)(vel * f + delta));
		if (delta > 0)
			vel -= f * 1500;
		else if (delta < 0)
			vel += f * 1500;
		vel -= f * vel * 3;
		if (vel > 0) {
			if (delta > 0)
				vel -= f * vel * 5;
			vel -= f + f;
			if (vel < 0) {
				vel = 0;
				continue;
			}
		} else {
			if (delta < 0)
				vel -= f * vel * 5;
			vel += f + f;
			if (vel > 0) {
				vel = 0;
				continue;
			}
		}
		vel = vel > 2000 ? 2000 : vel < -2000 ? -2000 : vel;
	}
	return yaw = AngleNormalize360((float)(delta + view_yaw));
}

typedef struct {
	float cx, cy, size; // the compass's center
	float max_range, min_range, min_radius, obj_range, min_alpha;
} compass_t;

static compass_t compass_setup(float x, float y, float w, float h)
{
	compass_t c;
	c.size = hud_cvar("cg_hudCompassSize", "1.0");
	c.cx = c.size * w * 0.5f + x;
	c.cy = c.size * h * 0.5f + y - (c.size - 1) * 160;
	c.max_range = hud_cvar("cg_hudCompassMaxRange", "1024");
	c.min_range = hud_cvar("cg_hudCompassMinRange", "0");
	c.min_radius = hud_cvar("cg_hudCompassMinRadius", "0");
	c.obj_range = hud_cvar("cg_hudObjectiveMaxRange", "2048");
	c.min_alpha = hud_cvar("cg_hudObjectiveMinAlpha", "1");
	return c;
}

static void compass_pointers(float x, float y, float w, float h, const float *color)
{
	float pyaw = pointer_yaw(); // stepped first, as the original
	const playerstate_t *sp = CL_SnapPlayerState();
	if (!sp || !CL_ClientName(sp->client_num)[0]) // the cgame's clientinfo valid
		return;
	compass_t c = compass_setup(x, y, w, h);
	float max_h = hud_cvar("cg_hudObjectiveMaxHeight", "70"), min_h = hud_cvar("cg_hudObjectiveMinHeight", "-70");
	cl_objective_t obj[16];
	CL_Objectives(obj);
	for (int i = 0; i < 16; i++) {
		if (obj[i].state != 4) // active
			continue;
		float o[3], d[3];
		memcpy(o, obj[i].origin, sizeof o);
		if (obj[i].ent != 1023)
			CL_EntityOrigin(obj[i].ent, o); // ponytail: an absent entity keeps the objective's origin (the cgame's last lerpOrigin)
		for (int k = 0; k < 3; k++)
			d[k] = o[k] - view_org[k];
		float a = short_angle((double)vectoyaw(d[0], d[1]) - pyaw), dist = sqrtf(d[1] * d[1] + d[0] * d[0]);
		float col[4] = {color[0], color[1], color[2], 1}, scale = 1;
		if (dist > c.max_range) {
			if (dist < c.obj_range) {
				float f = c.obj_range - c.max_range != 0 ? (dist - c.max_range) / (c.obj_range - c.max_range) : 0;
				col[3] = 1 - (1 - c.min_alpha) * f;
			} else
				col[3] = c.min_alpha;
		}
		if (dist <= c.min_range)
			scale = c.min_radius;
		else if (dist < c.max_range) {
			float f = c.max_range - c.min_range != 0 ? (c.max_range - dist) / (c.max_range - c.min_range) : 0;
			scale = 1 - (1 - c.min_radius) * f;
		}
		float r = (float)(c.size * scale * 43.75), rad = a * (float)M_PI / 180, iw = c.size * 20;
		// the icon's _up/_down variant above/below the height window (0x30024c40)
		int v = d[2] > max_h ? 1 : d[2] < min_h ? 2 : 0;
		static const char *defaults[3] = {"hudObjective", "hudObjectiveUp", "hudObjectiveDown"}, *suffix[3] = {"", "_up", "_down"};
		char name[64];
		const char *cs = obj[i].icon > 0 && obj[i].icon < 128 ? CL_ConfigString(CS_SHADERS + obj[i].icon) : "";
		if (cs[0] && strlen(cs) < sizeof name - 5) {
			SDL_strlcpy(name, cs, sizeof name);
			name[strcspn(name, ".")] = 0;
			strcat(name, suffix[v]); // fits: the 64-byte copy is cut first
		} else
			SDL_strlcpy(name, defaults[v], sizeof name);
		R_DrawStretchPic(c.cx - iw * 0.5f - sinf(rad) * r, c.cy - iw * 0.5f - cosf(rad) * r, iw, iw, 0, 0, 1, 1, name, col);
	}
}

// teammates: the ones in the snapshot, and the one the server's iCompassFriendInfo names each frame
// (6 bits client, 9 + 9 bits x/y offset in 4-unit steps, 8 bits yaw); seen within 800 ms. A talking
// one (eFlags 0x80000) flashes the chat icon for 3 s.
static struct {
	int time;
	float x, y, yaw; // absolute, or a unit direction when out of the offset's range
	int talk_until;
} friends[64];

static void compass_friends(float x, float y, float w, float h, const float *color)
{
	float pyaw = pointer_yaw(); // stepped first, as the original
	const playerstate_t *sp = CL_SnapPlayerState();
	if (!sp)
		return;
	int team = CL_ClientTeam(sp->client_num);
	if (!CL_ClientName(sp->client_num)[0] || team == 3 || team == 0)
		return;
	cl_player_t pl[64];
	for (int i = 0, n = CL_Players(pl, 64); i < n; i++) {
		int c = pl[i].num;
		if ((pl[i].eflags & 1) || !CL_ClientName(c)[0] || CL_ClientTeam(c) != team)
			continue;
		friends[c].time = now, friends[c].x = pl[i].origin[0], friends[c].y = pl[i].origin[1], friends[c].yaw = pl[i].yaw;
		if ((pl[i].eflags & 0x80000) && friends[c].talk_until <= now)
			friends[c].talk_until = now + 3000;
	}
	if (sp->compass_friend_info) {
		int fi = sp->compass_friend_info, c = fi & 63;
		float dx = (float)(((fi >> 6) & 0x1ff) * 4 - 1020), dy = (float)(((fi >> 15) & 0x1ff) * 4 - 1020);
		friends[c].time = now;
		if (dx == 1024 || dx == -1020 || dy == 1024 || dy == -1020) { // out of range: a direction
			float l = sqrtf(dy * dy + dx * dx);
			if (l != 0)
				dx /= l, dy /= l;
			friends[c].x = dx, friends[c].y = dy;
		} else { // from our origin moved by the lean (0x3003f4e0: lean * 16 degrees of roll, 20 units)
			float lean = (2 - fabsf(sp->leanf)) * sp->leanf, yaw = sp->viewangles[1] * 0.017453292f,
			      roll = lean * 16 * 0.017453292f;
			friends[c].x = cosf(roll) * sinf(yaw) * lean * 20 + sp->origin[0] + dx;
			friends[c].y = cosf(roll) * cosf(yaw) * -1 * lean * 20 + sp->origin[1] + dy;
		}
		friends[c].yaw = (float)(signed char)(fi >> 24) * 1.40625f;
		if ((sp->eflags & 0x100000) && friends[c].talk_until <= now)
			friends[c].talk_until = now + 3000;
	}
	compass_t cp = compass_setup(x, y, w, h);
	float iw = cp.size * 10;
	for (int c = 0; c < 64; c++) {
		if (friends[c].time > now)
			friends[c].time = 0;
		if (friends[c].time < now - 800 || c == sp->client_num)
			continue;
		float a, dist, alpha;
		if (fabsf(friends[c].x) > 1 || fabsf(friends[c].y) > 1) {
			float dx = friends[c].x - view_org[0], dy = friends[c].y - view_org[1];
			a = short_angle((double)vectoyaw(dx, dy) - pyaw);
			dist = sqrtf(dy * dy + dx * dx);
			float d = dist > cp.obj_range ? cp.obj_range : dist < cp.max_range ? cp.max_range : dist;
			alpha = (cp.min_alpha - 1) * ((d - cp.max_range) / (cp.obj_range - cp.max_range)) + 1;
			dist = dist > cp.max_range ? cp.max_range : dist < cp.min_range ? cp.min_range : dist;
		} else {
			a = short_angle((double)vectoyaw(friends[c].x, friends[c].y) - pyaw);
			dist = cp.max_range;
			alpha = (1 - cp.min_alpha) * 0.5f + cp.min_alpha;
		}
		float r = ((1 - cp.min_radius) * ((dist - cp.min_range) / (cp.max_range - cp.min_range)) + cp.min_radius) * cp.size * 43.75f,
		      rad = a * (float)M_PI / 180, px = cp.cx - iw * 0.5f - sinf(rad) * r, py = cp.cy - iw * 0.5f - cosf(rad) * r,
		      col[4] = {color[0], color[1], color[2], alpha};
		if (friends[c].talk_until > now && (friends[c].talk_until - now) % 500 >= 250)
			R_DrawStretchPic(px, py, iw, iw, 0, 0, 1, 1, "gfx/hud/hud@objective_friendly_chat.tga", col);
		else
			rotated_pic(px, py, iw, iw, short_angle((double)view_yaw - friends[c].yaw), "gfx/hud/hud@objective_friendly.tga", col);
	}
}

// the weapon's name for 1800 ms after a change, fading over the last 100 (0x30019a30); NULL hidden
static const char *weapon_name(float *alpha)
{
	int left = 1800 - (now - weapon_time);
	const weapon_info_t *wi = &bg_weapons[ps->weapon];
	if (ps->weapon <= 0 || ps->weapon > bg_num_weapons || left <= 0)
		return NULL;
	*alpha = (left < 100 ? left * 0.01f : 1) * Cvar_Get("cg_hudAlpha", "1.0", CVAR_ARCHIVE)->value;
	static char name[256];
	SDL_strlcpy(name, Loc_String(wi->display_name), sizeof name);
	if (wi->mode_name[0]) {
		size_t n = strlen(name);
		snprintf(name + n, sizeof name - n, " / %s", Loc_String(wi->mode_name));
	}
	return name;
}

// white for duration ms after start, fading over the last 100, * cg_hudAlpha (0x30019a30); 0 hidden
static int fade(int duration, int start, float c[4])
{
	if (!start || now - start >= duration)
		return 0;
	int left = duration - (now - start);
	c[0] = c[1] = c[2] = 1;
	c[3] = (left < 100 ? left * 0.01f : 1) * hud_cvar("cg_hudAlpha", "1.0");
	return 1;
}

// ---- damage feedback (CG_DamageFeedback 0x300287f0): a kick of the view, a red flash and up to
// eight hit direction icons (the oldest slot reused)
static struct {
	int time, duration;
	float yaw;
} hits[8];
static int flash_until, kick_time;
static float kick_pitch, kick_roll, view_ang[3];

void CG_DamageFeedback(int yaw, int pitch, int damage, int snap_time, int time)
{
	float kick = damage * 0.2f, fwd[3], right[3];
	kick = kick < 5 ? 5 : kick > 90 ? 90 : kick;
	if (yaw == 255 && pitch == 255) // no direction
		kick_roll = 0, kick_pitch = -kick;
	else {
		float y = yaw / 255.0f * 360, p = pitch / 255.0f * 360 * ((float)M_PI / 180);
		float dir[3] = {cosf(p) * cosf(y * ((float)M_PI / 180)), cosf(p) * sinf(y * ((float)M_PI / 180)), -sinf(p)};
		BG_AngleVectors(view_ang, fwd, right, NULL); // the refdef's axis: right = -axis[1]
		kick_roll = (right[0] * dir[0] + right[1] * dir[1] + right[2] * dir[2]) * kick;
		kick_pitch = (fwd[0] * dir[0] + fwd[1] * dir[1] + fwd[2] * dir[2]) * kick;
		int k = 0;
		for (int i = 1; i < 8; i++)
			if (hits[i].time < hits[k].time)
				k = i;
		hits[k].time = snap_time;
		hits[k].duration = (int)hud_cvar("cg_hudDamageIconTime", "2000");
		// ponytail: the +-10 degree jitter comes from our rand(), not MSVC's sequence
		hits[k].yaw = short_angle(y + ((rand() & 0x7fff) / 32768.0f - 0.5f) * 20);
	}
	flash_until = time + 500;
	kick_time = snap_time;
}

void CG_ClearDamage(void)
{
	memset(hits, 0, sizeof hits);
	flash_until = kick_time = 0;
	kick_pitch = kick_roll = 0;
}

// pitch and roll of the first-person view (0x30012cb0 from CG_OffsetFirstPersonView): in over 100 ms,
// back over 400; less while aiming down an overlay sight
void CG_DamageKick(const playerstate_t *p, int time, float angles[3])
{
	if (!kick_time)
		return;
	const weapon_info_t *wi = &bg_weapons[p->weapon];
	float f = p->weapon_pos_frac * 0.5f, scale = 1 - f, t = (float)(time - kick_time), r;
	if (p->weapon_pos_frac != 0 && wi->ads_overlay_reticle)
		scale *= f + 1;
	if (t >= 100) {
		r = 1 - (t - 100) * 0.0025f;
		if (r <= 0)
			return;
		r = 1 - r;
		r = 1 - (2 - fabsf(r)) * r;
	} else
		r = (2 - fabsf(t * 0.01f)) * t * 0.01f;
	angles[0] += r * scale * kick_pitch;
	angles[2] += r * scale * kick_roll;
}

// the same kick on the gun's aim (0x300127e0): in over 100 ms and back over 400 at full sight, half
// that at the hip; pitch half, yaw and roll from the roll
void CG_DamageKickGun(const playerstate_t *p, int time, float angles[3])
{
	if (!kick_time)
		return;
	const weapon_info_t *wi = &bg_weapons[p->weapon];
	float scale = (p->weapon_pos_frac + 1) * 0.5f, in = 100 * scale, out = scale * 400, t = (float)(time - kick_time), r;
	if (p->weapon_pos_frac != 0 && wi->ads_overlay_reticle)
		scale *= 1 - p->weapon_pos_frac * 0.75f;
	if (in <= t) {
		r = 1 - (t - in) / out;
		if (r <= 0)
			return;
		r = 1 - r;
		r = 1 - (2 - fabsf(r)) * r;
	} else
		r = (2 - fabsf(t / in)) * (t / in);
	r *= scale;
	angles[0] += r * kick_pitch * 0.5f;
	angles[1] -= r * kick_roll;
	angles[2] += r * kick_roll * 0.5f;
}

// the sight's direction since it left 0 or 1, for sights only (0x30036bd0, from CG_AddViewWeapon)
void CG_UpdateAdsLatch(const playerstate_t *p)
{
	static float last;
	if (p->weapon <= 0 || p->weapon > bg_num_weapons || !bg_weapons[p->weapon].aim_down_sight)
		return;
	float frac = p->weapon_pos_frac;
	if (frac != 1 && frac != 0 && (last == 1 || last == 0) && frac != last)
		ads_rising = last <= frac;
	last = frac;
}

int CG_AdsRising(void) { return ads_rising; }

// looking through a sight overlay (0x30015f20): past 1% of the zoom part of the sight's travel;
// *f how far into that part
static int scope_frac(const playerstate_t *p, float *f)
{
	*f = 0;
	if (!p || p->weapon <= 0 || p->weapon > bg_num_weapons || p->weapon_pos_frac == 0)
		return 0;
	const weapon_info_t *wi = &bg_weapons[p->weapon];
	if (!wi->ads_overlay_shader[0] && !wi->ads_overlay_reticle)
		return 0;
	float z = ads_rising ? wi->ads_zoom_in_frac : wi->ads_zoom_out_frac;
	*f = p->weapon_pos_frac - (1 - z);
	if (*f > 0)
		*f /= z;
	return *f > 0.01f;
}

int CG_InScope(const playerstate_t *p)
{
	float f;
	return scope_frac(p, &f);
}

static int in_scope(void) { return CG_InScope(ps); }

static void aim_point(float *x, float *y);

// the red flash (0x30017250) and the hit direction icons around the middle (0x300172f0)
static void damage_feedback(void)
{
	if (now < flash_until) {
		float a = fabsf((flash_until - now) * 0.002f * kick_pitch);
		a = a > 5 ? 5 : a;
		R_DrawStretchPic(-10, -10, 650, 490, 0, 0, 1, 1, "white", (const float[4]){0.2f, 0, 0, a * 0.2f * 0.7f});
	}
	float mx = 320, my = 240; // in a sight overlay: around the aim point, with cg_hudDamageIconInScope
	if (in_scope()) {
		if (!Cvar_Get("cg_hudDamageIconInScope", "0", CVAR_ARCHIVE)->integer)
			return;
		aim_point(&mx, &my);
		mx += 320, my += 240;
	}
	float hw = hud_cvar("cg_hudDamageIconWidth", "128") * 0.5f, off = hud_cvar("cg_hudDamageIconOffset", "32"),
	      bottom = off + hud_cvar("cg_hudDamageIconHeight", "64");
	const float corner[4][2] = {{-hw, off}, {hw, off}, {hw, bottom}, {-hw, bottom}};
	static const float uv[4][2] = {{1, 1}, {0, 1}, {0, 0}, {1, 0}};
	float fwd[3];
	BG_AngleVectors(view_ang, fwd, NULL, NULL);
	for (int i = 0; i < 8; i++) {
		int e = now - hits[i].time;
		if (e <= 0 || e >= hits[i].duration)
			continue;
		float a = (vectoyaw(fwd[0], fwd[1]) - hits[i].yaw) * ((float)M_PI / 180), c = cosf(a), s = sinf(a), pts[4][2];
		float alpha = 2 - (float)(e + e) / hits[i].duration;
		for (int k = 0; k < 4; k++)
			pts[k][0] = c * corner[k][0] - s * corner[k][1] + mx, pts[k][1] = s * corner[k][0] + c * corner[k][1] + my;
		R_DrawQuadPic(pts, uv, "hudHitDirection", (const float[4]){1, 1, 1, alpha > 1 ? 1 : alpha});
	}
}

// ---- the player under the crosshair (0x30016e50) and his name (0x30016f70)
static int xhair_client, xhair_time;

int CG_CrosshairPlayer(void) { return xhair_time + 1000 < now ? -1 : xhair_client; } // (0x300206d0)

static void crosshair_name(const playerstate_t *snap, const float view_angles[3])
{
	float fwd[3], end[3], c[4];
	if (Cvar_Get("cg_drawCrosshair", "1", CVAR_ARCHIVE)->integer < 0 ||
	    !Cvar_Get("cg_drawCrosshairNames", "1", CVAR_ARCHIVE)->integer)
		return;
	BG_AngleVectors(view_angles, fwd, NULL, NULL);
	for (int k = 0; k < 3; k++)
		end[k] = view_org[k] + fwd[k] * 8192;
	int e = CL_TraceEntity(view_org, end, snap->client_num, 0x2000001);
	if (e < 64)
		xhair_client = e, xhair_time = now;
	if (!fade(150, xhair_time, c))
		return;
	int team = CL_ClientTeam(snap->client_num); // our team (3: spectators see everyone)
	if (!*CL_ClientName(snap->client_num) || !team || (team != 3 && CL_ClientTeam(xhair_client) != team))
		return;
	char name[64];
	int n = 0;
	for (const char *s = CL_ClientName(xhair_client); *s && n < 63; s++) // Q_CleanStr
		if (*s == '^' && s[1] && s[1] != '^')
			s++;
		else if (*s >= 0x20 && *s <= 0x7e)
			name[n++] = *s;
	name[n] = 0;
	if (!n) // not present (or only colors)
		return;
	if (xhair_client == snap->stats[3]) { // the health of the one we look at, from the server
		float f = snap->stats[4] * 0.01f;
		f = f > 1 ? 1 : f < 0 ? 0 : f;
		if (f <= 0.5f)
			c[0] = 1, c[1] = f + f, c[2] = 0;
		else
			c[0] = (1 - f) + (1 - f), c[1] = 1, c[2] = 0;
	}
	c[3] *= 0.6f;
	R_DrawText(345, 217, Menu_FontSize(0.25f), 0.25f, c, name, 3);
}

// ---- cursor hints (ownerdraw 72, 0x300251f0): the snapshot's hint (icon, text, progress bar)
// held and faded out cg_hintFadeTime ms after the server stops sending it
static const char *const hint_icons[10] = {NULL, NULL, "hintActivate", "hintNoActivate", "hintDoor", "hintNoDoor",
					   "hintMg42", "hintHealth", "hintLadder", "hintFriendly"};
static int hint, hint_time, hint_val, hint_string;

// "[%s]" -> "[keys]" (case-insensitive, as the original only is for the server's strings), then
// the next "%s" -> name. The original builds a format string for va(); filled by hand here.
const char *CG_HintFill(const char *s, const char *keys, const char *name)
{
	static char out[1024];
	const char *p = s;
	while (*p && Q_stricmpn(p, "[%s]", 4))
		p++;
	if (*p)
		snprintf(out, sizeof out, "%.*s%s%s", (int)(p - s + 1), s, keys, p + 3);
	else
		SDL_strlcpy(out, s, sizeof out);
	char *q;
	if (name && (q = strstr(out, "%s"))) {
		char tail[1024];
		SDL_strlcpy(tail, q + 2, sizeof tail);
		snprintf(q, sizeof out - (q - out), "%s%s", name, tail);
	}
	return out;
}

// the text for a key as stored ("%s" kept; 0x30022840 without the loc_warnings markers)
static const char *loc_raw(const char *key)
{
	const char *t = Loc_Find(key);
	return t ? t : key;
}

static const char *weapon_display(int w, char *out, size_t size)
{
	SDL_strlcpy(out, w > 0 && w <= bg_num_weapons ? Loc_String(bg_weapons[w].display_name) : "", size);
	return out;
}

static void cursor_hint(const menu_item_t *it, float x, float y, float w, float h)
{
	int mode = (int)hud_cvar("cg_cursorHints", "4");
	const playerstate_t *snap = CL_SnapPlayerState();
	if (!mode)
		return;
	if (snap && snap->cursor_hint) // (0x30016f10)
		hint = snap->cursor_hint, hint_time = now, hint_val = snap->cursor_hint_val, hint_string = snap->cursor_hint_string;
	if (hint < 2 || hint > 137)
		return;
	const weapon_info_t *wi = hint >= 10 ? &bg_weapons[hint < 74 ? hint - 9 : hint - 73] : NULL;
	if (wi && wi - bg_weapons > bg_num_weapons)
		return;
	const char *icon = !wi ? hint_icons[hint] : hint < 74 ? wi->hud_icon : wi->ammo_icon;
	float c[4], s = 0, wide = 0, wmul = 1;
	if (!fade((int)hud_cvar("cg_hintFadeTime", "100"), hint_time, c)) {
		hint = 0;
		return;
	}
	if (mode == 3)
		c[3] *= (sinf(now * 0.0066666668f) + 1) * 0.5f;
	else if (mode == 2)
		s = (hint_time % 1000) * 0.01f;
	else if (mode < 2)
		s = (sinf(now * 0.0066666668f) + 1) * 0.5f * 10;
	int bound;
	char keys[256], a[256], b[256];
	const char *text = NULL;
	SDL_strlcpy(keys, Key_CommandKeys("+activate", &bound), sizeof keys);
	if (hint >= 10 && hint < 74) { // a weapon lying around: pick it up, or swap it for ours
		int idx = hint - 9, slot = 0, t = wi->weapon_slot;
		if (wi->wide_list_icon)
			wmul = 2, wide = w * -0.5f;
		if (t == WEAPSLOT_PRIMARY || t == WEAPSLOT_PRIMARYB) // a free slot (0x3000f680)
			slot = !ps->weaponslots[WEAPSLOT_PRIMARY] ? 1 : !ps->weaponslots[WEAPSLOT_PRIMARYB] ? 2 : 0;
		else if (t >= WEAPSLOT_PISTOL && t <= WEAPSLOT_SMOKEGRENADE && !ps->weaponslots[t])
			slot = t;
		if (slot)
			text = CG_HintFill(loc_raw("CGAME_PICKUPNEWWEAPON"), keys, weapon_display(idx, a, sizeof a));
		else {
			int cur = CL_CurrentWeapon(), with = bg_weapons[cur].weapon_slot == t ? cur : (signed char)ps->weaponslots[t];
			if (with == idx)
				return;
			char swap[1024];
			SDL_strlcpy(swap, CG_HintFill(loc_raw("CGAME_SWAPWEAPONS"), keys, NULL), sizeof swap);
			static char out[2048];
			weapon_display(with, a, sizeof a);
			weapon_display(idx, b, sizeof b);
			snprintf(out, sizeof out, "%s %s %s %s", swap, a, loc_raw("CGAME_FOR"), b);
			text = out;
		}
	} else if (hint >= 74)
		text = CG_HintFill(loc_raw("CGAME_PICKUPAMMO"), keys, weapon_display(hint - 73, a, sizeof a));
	else if (hint_string >= 0) { // the server's text (cs 1212 + n), "[%s]" -> the use keys
		const char *cs = CL_ConfigString(1212 + hint_string);
		if (*cs) {
			char loc[1024];
			SDL_strlcpy(loc, Key_InsertBindings(loc_raw(cs)), sizeof loc);
			text = CG_HintFill(loc, bound ? keys : loc_raw("KEY_USE"), NULL);
		}
	} else if (hint == 7)
		text = CG_HintFill(loc_raw("CGAME_PICKUPHEALTH"), keys, NULL);
	if (!icon || !*icon)
		icon = "hintActivate"; // weapons without an icon (cgame registration)
	if (text) {
		int size = Menu_FontSize(it->textscale);
		R_DrawText(x + (w - R_TextWidth(size, it->textscale, text)) * 0.5f, y - R_TextHeight(size, it->textscale), size,
			   it->textscale, c, text, it->textstyle);
	}
	R_DrawStretchPic(x - s * 0.5f + wide, y - s * 0.5f, wmul * w + s, h + s, 0, 0, 1, 1, icon, c);
	if (hint_val)
		R_DrawStretchPic(x, y + h + 4, w * hint_val * (1 / 255.0f), 8, 0, 0, 1, 1, "white",
				 (const float[4]){0, 0, 1, 0.5f * hud_cvar("cg_hudAlpha", "1.0")});
}

static void owner_draw(const menu_item_t *it, float x, float y, float w, float h)
{
	float alpha;
	const char *name;
	switch (it->ownerdraw) {
	case CG_DRAW_SHADER:
		R_DrawStretchPic(x, y, w, h, 0, 0, 1, 1, it->background, it->forecolor);
		break;
	case CG_PLAYER_BAR_HEALTH:
		health_bar(it, x, y, w, h);
		break;
	case CG_PLAYER_AMMO_BACKDROP:
		if (ps->weapon > 0)
			R_DrawStretchPic(x, y, w, h, 0, 0, 1, 1, it->background, it->forecolor);
		break;
	case CG_PLAYER_AMMO_VALUE:
		ammo_value(it, x, y, w);
		break;
	case CG_PLAYER_COMPASS: // the dial turns; (cg_hudCompassSize 1: the items as laid out)
		rotated_pic(x, y, w, h, compass_angle(), it->background, it->forecolor);
		break;
	case CG_PLAYER_COMPASS_BACK:
		R_DrawStretchPic(x, y, w, h, 0, 0, 1, 1, it->background, it->forecolor);
		break;
	case CG_PLAYER_WEAPON_NAME: // right-aligned 28 in from the rect's right (0x30023c30)
		if ((name = weapon_name(&alpha))) {
			float c[4] = {it->forecolor[0], it->forecolor[1], it->forecolor[2], it->forecolor[3] * alpha};
			R_DrawText(x + w - item_text_width(it, name) - 28, y, Menu_FontSize(it->textscale), it->textscale, c, name,
				   it->textstyle);
		}
		break;
	case CG_PLAYER_WEAPON_NAME_BACK: // the text's width + 36, on the same right edge (0x30023d50)
		if ((name = weapon_name(&alpha))) {
			float c[4] = {it->forecolor[0], it->forecolor[1], it->forecolor[2], alpha}, bw = item_text_width(it, name) + 36;
			R_DrawStretchPic(x + w - bw, y, bw, h, 0, 0, 1, 1, it->background, c);
		}
		break;
	case CG_PLAYER_WEAPON_MODE_ICON: { // the selected (else held) weapon's modeIcon (0x30023e90)
		int sel = CL_CurrentWeapon(), wpn = ps->weapon;
		if (sel > 0 && sel <= bg_num_weapons && ps->weapons[sel >> 5] >> (sel & 31) & 1)
			wpn = sel;
		float c[4];
		if ((ps->weapon || fade(1800, weapon_time, c)) && wpn > 0 && wpn <= bg_num_weapons && bg_weapons[wpn].mode_icon[0])
			R_DrawStretchPic(x, y, w, h, 0, 0, 1, 1, bg_weapons[wpn].mode_icon, it->forecolor);
		break;
	}
	case CG_PLAYER_STANCE: // (0x30023f50) the stance flash and key hints need cg_hudStanceHintPrints, 0 by default
		R_DrawStretchPic(x, y, w, h, 0, 0, 1, 1,
				 ps->pm_flags & 1 ? "hudStanceProne" : ps->pm_flags & 2 ? "hudStanceCrouch" : "hudStanceStand",
				 it->forecolor);
		break;
	case CG_PLAYER_COMPASS_POINTERS:
		compass_pointers(x, y, w, h, it->forecolor);
		break;
	case CG_PLAYER_COMPASS_FRIENDS:
		compass_friends(x, y, w, h, it->forecolor);
		break;
	case CG_CURSORHINT:
		cursor_hint(it, x, y, w, h);
		break;
	}
}

// ---- server HUD elements (CG 0x3001f920 / 0x3001f120): the archived then the current array,
// drawn in ascending sort. Fields: hudelem_wire_t f[k] = objective_fields[6 + k]
enum { HE_COLOR, HE_TYPE, HE_FONTSCALE, HE_Y, HE_X, HE_ALIGNY, HE_ALIGNX, HE_TIME, HE_FONT, HE_TEXT, HE_SHADER,
       HE_WIDTH, HE_HEIGHT, HE_SORT, HE_FROMCOLOR, HE_FADESTART, HE_FADETIME, HE_SCALESTART, HE_SCALETIME,
       HE_FROMHEIGHT, HE_VALUE, HE_LABEL, HE_FROMWIDTH, HE_MOVESTART, HE_MOVETIME, HE_FROMX, HE_FROMY, HE_DURATION };
enum { HE_TEXT_TYPE = 1, HE_VALUE_TYPE, HE_SHADER_TYPE, HE_TIMER_DOWN, HE_TIMER_UP, HE_TENTHS_DOWN, HE_TENTHS_UP,
       HE_CLOCK_DOWN, HE_CLOCK_UP };
#define CS_LOCALIZED 1244

static float hfloat(const hudelem_wire_t *e, int k)
{
	float v;
	memcpy(&v, &e->f[k], 4);
	return v;
}

// a value moving from `from` to `to` over `duration` ms from `start` (no clamp before the start)
static float tween(float from, float to, int start, int duration)
{
	if (duration <= 0 || now - start >= duration)
		return to;
	return from + (to - from) * (now - start) / (float)duration;
}

// a timer element's milliseconds (0x3001ec70)
static int timer_ms(const hudelem_wire_t *e)
{
	int t = e->f[HE_TIME];
	switch (e->f[HE_TYPE]) {
	case HE_TIMER_DOWN: return t - now + 999;
	case HE_TENTHS_DOWN: return t - now + 99;
	case HE_CLOCK_DOWN: return t - now;
	default: return now - t;
	}
}

static void draw_hudelem(const hudelem_wire_t *e)
{
	int type = e->f[HE_TYPE], font = e->f[HE_FONT];
	float fs = hfloat(e, HE_FONTSCALE), scale = font ? fs / 3 : fs * 0.25f, cell = font == 1 ? 16 : font == 2 ? 8 : 0;
	float fh = font ? 16 : R_TextHeight(16, scale);
	char label[512] = "", text[512] = "";
	if (e->f[HE_LABEL])
		SDL_strlcpy(label, Key_InsertBindings(Loc_String(CL_ConfigString(CS_LOCALIZED + e->f[HE_LABEL]))), sizeof label);
	if (type == HE_TEXT_TYPE && e->f[HE_TEXT])
		SDL_strlcpy(text, Key_InsertBindings(Loc_String(CL_ConfigString(CS_LOCALIZED + e->f[HE_TEXT]))), sizeof text);
	else if (type == HE_VALUE_TYPE)
		snprintf(text, sizeof text, "%s", Q_MsvcFloat(hfloat(e, HE_VALUE), 6, 1)); // MSVC's %g
	else if (type >= HE_TIMER_DOWN && type <= HE_TENTHS_UP) {
		int ms = timer_ms(e), s = ms < 0 ? 0 : ms / 1000;
		if (type <= HE_TIMER_UP)
			snprintf(text, sizeof text, s >= 3600 ? "%i:%02i:%02i" : "%i:%02i", s >= 3600 ? s / 3600 : s / 60,
				 s >= 3600 ? s / 60 % 60 : s % 60, s % 60);
		else
			snprintf(text, sizeof text, "%i:%02i.%i", s / 60, s % 60, ms < 0 ? 0 : ms / 100 % 10);
	}
	if (label[0] && type == HE_TEXT_TYPE && text[0]) { // the text goes in the label's %s, or after it
		char merged[512], *at = strstr(label, "%s");
		if (at)
			snprintf(merged, sizeof merged, "%.*s%s%s", (int)(at - label), label, text, at + 2);
		else
			snprintf(merged, sizeof merged, "%s%s", label, text);
		SDL_strlcpy(text, merged, sizeof text), label[0] = 0;
	}
	float lw = label[0] ? (cell ? strlen(label) * cell : R_TextWidth(16, scale, label)) : 0, w = 0, h = fh;
	float sw = 0, sh = 0;
	if (type == HE_SHADER_TYPE) {
		float to_w = e->f[HE_WIDTH] ? e->f[HE_WIDTH] : fh, to_h = e->f[HE_HEIGHT] ? e->f[HE_HEIGHT] : fh;
		sw = tween(e->f[HE_FROMWIDTH] ? e->f[HE_FROMWIDTH] : fh, to_w, e->f[HE_SCALESTART], e->f[HE_SCALETIME]);
		sh = tween(e->f[HE_FROMHEIGHT] ? e->f[HE_FROMHEIGHT] : fh, to_h, e->f[HE_SCALESTART], e->f[HE_SCALETIME]);
		w = sw, h = sh > fh ? sh : fh;
	} else if (text[0])
		w = cell ? strlen(text) * cell : R_TextWidth(16, scale, text);
	float x = tween(e->f[HE_FROMX], e->f[HE_X], e->f[HE_MOVESTART], e->f[HE_MOVETIME]),
	      y = tween(e->f[HE_FROMY], e->f[HE_Y], e->f[HE_MOVESTART], e->f[HE_MOVETIME]);
	x -= (lw + w) * (e->f[HE_ALIGNX] == 1 ? 0.5f : e->f[HE_ALIGNX] == 2 ? 1 : 0);
	y -= h * (e->f[HE_ALIGNY] == 1 ? 0.5f : e->f[HE_ALIGNY] == 2 ? 1 : 0);
	float color[4], from[4];
	for (int k = 0; k < 4; k++) {
		color[k] = (e->f[HE_COLOR] >> (8 * k) & 255) / 255.0f;
		from[k] = (e->f[HE_FROMCOLOR] >> (8 * k) & 255) / 255.0f;
		color[k] = tween(from[k], color[k], e->f[HE_FADESTART], e->f[HE_FADETIME]);
	}
	float baseline = y + (h - fh) * 0.5f + fh;
	R_Set2DAnchor(R_HudAnchor(x, lw + w));
	if (label[0])
		R_DrawTextCell(x, baseline, 16, scale, color, label, 0, cell);
	x += lw;
	if (type == HE_SHADER_TYPE) // aligned by its own height
		R_DrawStretchPic(x, y + (h - sh) * (e->f[HE_ALIGNY] == 1 ? 0.5f : e->f[HE_ALIGNY] == 2 ? 1 : 0), sw, sh, 0, 0,
				 1, 1, CL_ConfigString(CS_SHADERS + e->f[HE_SHADER]), color);
	else if (text[0]) // ponytail: the clock types (8, 9: face + needle) are not drawn
		R_DrawTextCell(x, baseline, 16, scale, color, text, 0, cell);
}

static int sort_cmp(const void *a, const void *b)
{
	float x = hfloat(a, HE_SORT), y = hfloat(b, HE_SORT);
	return x < y ? -1 : x > y;
}

// ---- crosshair (0x30016760) and sight overlay (0x30015fe0). While aiming down a sight both sit
// where the gun points (its aim: CL_GunAim) projected on the screen (0x30015d70); the crosshair
// itself stays in the middle (only lifted by adsAimPitch) unless cg_crosshairDynamic.
// on a turret (0x30016610): its weapon's reticleCenter, reticleCenterSize square in the middle
static void turret_crosshair(void)
{
	int w = CL_TurretWeapon();
	float alpha = Cvar_Get("cg_crosshairAlpha", "1.0", CVAR_ARCHIVE)->value;
	if (w <= 0 || w > bg_num_weapons || !bg_weapons[w].reticle_center[0] || alpha <= 0)
		return;
	float s = (float)(int)bg_weapons[w].reticle_center_size, c[4] = {1, 1, 1, alpha};
	R_DrawStretchPic(320 - s * 0.5f, 240 - s * 0.5f, s, s, 0, 0, 1, 1, bg_weapons[w].reticle_center, c);
}

static float fov_y_of(float fov_x) { return atanf(tanf(fov_x * (float)M_PI / 360) * 0.75f) * 360 / (float)M_PI; }

// the gun's aim on the virtual screen, from its middle (0x30015d70); 0 when not aiming
static void aim_point(float *x, float *y)
{
	float a[3];
	*x = *y = 0;
	if (!CL_GunAim(a))
		return;
	float p = a[0] * (float)(M_PI / 180), yaw = a[1] * (float)(M_PI / 180);
	float fwd = cosf(p) * cosf(yaw), left = cosf(p) * sinf(yaw), up = -sinf(p); // in the view's frame
	float fov_x = CL_Fov(), fov_y = fov_y_of(fov_x);
	if (fwd <= 0)
		return;
	*x = left / (tanf(fov_x * (float)(M_PI / 360)) * fwd) * -320;
	*y = up / (tanf(fov_y * (float)(M_PI / 360)) * fwd) * -240;
}

// the sight overlay: four mirrored quarters of adsOverlayShader (adsOverlayWidth x Height each)
// around the aim point, its edge texel over the rest of the screen, then the reticle drawn as
// lines, all fading in over the zoom; returns 1 less that fade (the crosshair's share)
static float sight_overlay(void)
{
	float f;
	if (!scope_frac(ps, &f))
		return 1;
	const weapon_info_t *wi = &bg_weapons[ps->weapon];
	float px, py;
	aim_point(&px, &py);
	const float w = wi->ads_overlay_width, h = wi->ads_overlay_height, cx = px + 320, cy = py + 240;
	float c[4] = {1, 1, 1, f};
	R_Set2DAnchor(-1); // plain centered 4:3: no stretching of what spans the width
	if (wi->ads_overlay_shader[0]) {
		const char *m = wi->ads_overlay_shader;
		const float l = cx - w, t = cy - h, r = cx + w, b = cy + h, e = 2000; // e: past a wide window's sides
		R_DrawStretchPic(l, t, w, h, 0, 0, 1, 1, m, c);
		R_DrawStretchPic(cx, t, w, h, 1, 0, 0, 1, m, c);
		R_DrawStretchPic(l, cy, w, h, 0, 1, 1, 0, m, c);
		R_DrawStretchPic(cx, cy, w, h, 1, 1, 0, 0, m, c);
		R_DrawStretchPic(l - e, -e, e, 480 + 2 * e, 0, 0, 0, 1, m, c);
		R_DrawStretchPic(r, -e, e, 480 + 2 * e, 0, 0, 0, 1, m, c);
		R_DrawStretchPic(l, t - e, w + w, e, 0, 0, 1, 0, m, c);
		R_DrawStretchPic(l, b, w + w, e, 0, 0, 1, 0, m, c);
	}
	c[0] = c[1] = c[2] = 0; // the line reticles are black
	switch (wi->ads_overlay_reticle) {
	case 1: { // crosshair: the weapon's reticleCenter, white
		float sz = (float)(int)wi->reticle_center_size, wc[4] = {1, 1, 1, f};
		R_DrawStretchPic(px + (640 - sz) * 0.5f, py + (480 - sz) * 0.5f, sz, sz, 0, 0, 1, 1, wi->reticle_center, wc);
		break;
	}
	case 2: // FG42, Gewehr43: a post up from below, a bar each side
	case 4:
		R_DrawStretchPic(cx - 1, cy, 3, h * 0.9f, 0, 0, 1, 1, "hudSoftLine", c);
		R_DrawStretchPic(cx - w * 0.9f, cy - 1, w * 0.75f, 3, 0, 0, 1, 1, "hudSoftLineH", c);
		R_DrawStretchPic(cx + w * 0.15f, cy - 1, w * 0.75f, 3, 0, 0, 1, 1, "hudSoftLineH", c);
		break;
	case 3: // Springfield: a full cross
		R_DrawStretchPic(cx - 1, cy - h * 0.9f, 3, h * 1.8f, 0, 0, 1, 1, "hudSoftLine", c);
		R_DrawStretchPic(cx - w * 0.9f, cy - 1, w * 1.8f, 3, 0, 0, 1, 1, "hudSoftLineH", c);
		break;
	}
	R_Set2DAnchor(1);
	return 1 - f;
}

// the hip spread's minimum: the stance's, blended while the eye moves between stances (0x3000fa50)
static float spread_min(const weapon_info_t *wi)
{
	const float stand = wi->hip_spread_stand_min, duck = wi->hip_spread_ducked_min, prone = wi->hip_spread_prone_min;
	int target = ps->view_height_lerp_target;
	if ((float)target == ps->view_height_current || !ps->view_height_lerp_time)
		return ps->pm_flags & PMF_PRONE ? prone : ps->pm_flags & PMF_DUCKED ? duck : stand;
	float f = (float)(now - ps->view_height_lerp_time) /
		  (float)BG_ViewHeightLerpTime(ps, target, ps->view_height_lerp_down);
	f = f < 0 ? 0 : f > 1 ? 1 : f;
	if (target == ps->prone_view_height)
		return (prone - duck) * f + duck;
	if (target == ps->stand_view_height)
		return (stand - duck) * f + duck;
	return ps->view_height_lerp_down ? (duck - stand) * f + stand : (duck - prone) * f + prone;
}

static void crosshair(void)
{
	static int last_pulse;
	if (ps->eflags & 0xc000) {
		if (ps->viewlocked_ent != 1023)
			turret_crosshair();
		return;
	}
	if (ps->weapon <= 0 || ps->weapon > bg_num_weapons)
		return;
	const weapon_info_t *wi = &bg_weapons[ps->weapon];
	float scope = sight_overlay(), ca = Cvar_Get("cg_crosshairAlpha", "1.0", CVAR_ARCHIVE)->value;
	float alpha = scope * ca;
	if (alpha < 0.01f || !Cvar_Get("cg_drawCrosshair", "1", CVAR_ARCHIVE)->integer || Cvar_VariableIntegerValue("cl_paused"))
		return;
	const float frac = ps->weapon_pos_frac;
	const int draw_gun = Cvar_Get("cg_drawGun", "1", CVAR_ARCHIVE)->integer;
	if (frac == 1 && draw_gun)
		return;
	int ws = ps->weapon_state; // none while raising, dropping, reloading (1, 2, 5) or changing (10, 11)
	if (ws == 10 || ws == 11 || ws == 5 || ws == 1 || ws == 2)
		return;
	float px, py, shrink = 1, lift = 0;
	aim_point(&px, &py);
	const float fov_x = CL_Fov(), fov_y = fov_y_of(fov_x);
	float color[4] = {1, 1, 1, alpha};
	if (ps->cursor_hint == 9) // a friendly player under it
		color[0] = color[2] = 0.25f;
	if (frac != 0) {
		float x = ads_rising ? wi->ads_crosshair_in_frac : wi->ads_crosshair_out_frac, t = frac - (1 - x);
		if (t > 0 && (t /= x) > 0)
			shrink = 1 - 0.5f * t, lift = 480 / fov_y * wi->ads_aim_pitch * t;
		if (!draw_gun) { // no gun to look along: the reticle grows in where it points
			if (shrink < 1 && wi->reticle_center[0]) {
				float sz = (1.5f - shrink) * (float)(int)wi->reticle_center_size;
				R_DrawStretchPic(px + (640 - sz) * 0.5f, py + (480 - sz) * 0.5f, sz, sz, 0, 0, 1, 1, wi->reticle_center, color);
			}
			if (frac == 1)
				return;
		}
	}
	if (!Cvar_Get("cg_crosshairDynamic", "0", CVAR_ARCHIVE)->integer)
		px = 0, py = lift;
	if (wi->reticle_center[0]) {
		float sz = (float)(int)wi->reticle_center_size;
		int left = ps->grenade_time_left;
		if (wi->weapon_type == 1 && left && wi->cook_off_hold) { // a cooking grenade: a beep each second, the dot pulses
			if (last_pulse % 1000 < left % 1000 && left / 1000 < 4) {
				static const char *const pulse[4] = {"player_grenade_pulse_0", "player_grenade_pulse_1",
								     "player_grenade_pulse_2", "player_grenade_pulse_3"};
				S_PlayLocal(pulse[left / 1000], SND_GAME);
			}
			sz += (float)(left % 1000) * 0.01f;
			last_pulse = left;
		}
		sz *= shrink;
		R_DrawStretchPic(px + (640 - sz) * 0.5f, py + (480 - sz) * 0.5f, sz, sz, 0, 0, 1, 1, wi->reticle_center, color);
	}
	if (!wi->reticle_side[0])
		return;
	float arm_alpha = (1 - ps->aim_spread_scale / 255) * scope * ca, min_alpha = Cvar_Get("cg_crosshairAlphaMin", "0.7", CVAR_ARCHIVE)->value;
	float arm_color[4] = {color[0], color[1], color[2], arm_alpha < min_alpha ? min_alpha : arm_alpha};
	float min = spread_min(wi), spread = ((wi->hip_spread_max - min) * ps->aim_spread_scale / 255 + min) * shrink;
	float ox = spread * 640 / fov_x, oy = spread * 480 / fov_y;
	if (ox < wi->reticle_min_ofs)
		ox = wi->reticle_min_ofs;
	if (oy < wi->reticle_min_ofs)
		oy = wi->reticle_min_ofs;
	float sz = wi->reticle_side_size * shrink, pull = wi->hip_reticle_side_pos * sz;
	// top, right, bottom, left: direction, corner (in arm sizes), nudge, texture turn
	static const float dir[4][2] = {{0, -1}, {1, 0}, {0, 1}, {-1, 0}}, corner[4][2] = {{-0.5f, -1}, {0, -0.5f}, {-0.5f, 0}, {-1, -0.5f}},
			   nudge[4][2] = {{0, -1}, {0, 0}, {0, 0}, {-1, 0}};
	static const float uv[4][4][2] = {
		{{0, 0}, {1, 0}, {1, 1}, {0, 1}}, // as drawn
		{{0, 1}, {0, 0}, {1, 0}, {1, 1}}, // turned 90 degrees
		{{0, 1}, {1, 1}, {1, 0}, {0, 0}}, // flipped
		{{1, 0}, {1, 1}, {0, 1}, {0, 0}}, // turned the other way
	};
	if (sz > 0)
		for (int a = 0; a < 4; a++) {
			float o = (a & 1 ? ox : oy) - pull, x = 320 + px + dir[a][0] * o + corner[a][0] * sz + nudge[a][0],
			      y = 240 + py + dir[a][1] * o + corner[a][1] * sz + nudge[a][1];
			const float pts[4][2] = {{x, y}, {x + sz, y}, {x + sz, y + sz}, {x, y + sz}};
			R_DrawQuadPic(pts, uv[a], wi->reticle_side, arm_color);
		}
}

// ---- scoreboard (CG 0x3002b650 and helpers): a dark panel with rules, the gametype and map,
// the objective text, column titles, then team blocks (the leading team first, then the other,
// no team, spectators): a banner with the team's name, player count, score and ping, then one
// 12-unit row per player. Re-requested every 2 s while up.
static const struct {
	int type;  // 4 status icon, 0 name, 1 score, 2 deaths, 3 ping
	float width; // of the board's width
	const char *title;
	int right; // right-aligned
} columns[5] = {{4, 0.05f, "", 0}, {0, 0.41f, "", 0}, {1, 0.16f, "CGAME_SB_SCORE", 1}, {2, 0.2f, "CGAME_SB_DEATHS", 1},
		{3, 0.18f, "CGAME_SB_PING", 1}};

static float sb_text(float x, float y, float scale, const float *color, const char *s)
{
	return R_DrawText(x, y, Menu_FontSize(scale), scale, color, s, 3);
}

static float sb_width(float scale, const char *s) { return R_TextWidth(Menu_FontSize(scale), scale, s); }
static float sb_height(float scale) { return R_TextHeight(Menu_FontSize(scale), scale); }

// CG 0x3002a810: g_TeamColor_Axis (team 1) / g_TeamColor_Allies (2), clamped to 0..1; else white
void CG_TeamColor(int team, float c[4])
{
	c[0] = c[1] = c[2] = c[3] = 1;
	const char *v = team == 1 ? Cvar_VariableString("g_TeamColor_Axis") : team == 2 ? Cvar_VariableString("g_TeamColor_Allies") : "";
	if (*v)
		sscanf(v, "%f %f %f", &c[0], &c[1], &c[2]);
	for (int i = 0; i < 3; i++)
		c[i] = c[i] < 0 ? 0 : c[i] > 1 ? 1 : c[i];
}

// a team's banner and totals (0x3002a970); returns the y under it
static float sb_team_header(float y, int team, int count, float width)
{
	static const char *const banner_cvars[4] = {"g_ScoresBanner_None", "g_ScoresBanner_Axis", "g_ScoresBanner_Allies",
						    "g_ScoresBanner_Spectators"};
	char players[64], arg[16], label[160];
	snprintf(arg, sizeof arg, "%d", count);
	snprintf(players, sizeof players, "%s\x15%s", count == 1 ? "CGAME_SB_PLAYER" : "CGAME_SB_PLAYERS", arg);
	SDL_strlcpy(players, Loc_String(players), sizeof players);
	if (team == 0)
		SDL_strlcpy(label, players, sizeof label);
	else {
		const char *name = team == 1 ? Cvar_VariableString("g_TeamName_Axis") : team == 2 ? Cvar_VariableString("g_TeamName_Allies")
										    : "CGAME_SPECTATORS";
		char n[64];
		SDL_strlcpy(n, Loc_String(name), sizeof n);
		snprintf(label, sizeof label, "%s (%s)", n, players);
	}
	static const float white[4] = {1, 1, 1, 1};
	const char *banner = Cvar_VariableString(banner_cvars[team & 3]);
	if (*banner)
		R_DrawStretchPic(129, y, width, 32, 0, 0, 1, 1, banner, white);
	float c[4];
	CG_TeamColor(team, c);
	sb_text(133, y + 18, 0.32f, c, label);
	if (team == 1 || team == 2) { // the team's score and average ping in their columns
		const cl_scores_t *s = CL_Scores();
		int ping = 0, n = 0;
		for (int i = 0; i < s->num; i++)
			if (s->rows[i].team == team)
				ping += s->rows[i].ping, n++;
		float x = 129;
		for (int k = 0; k < 5; k++) {
			if (columns[k].type == 1 || columns[k].type == 3) {
				char v[16];
				snprintf(v, sizeof v, "%d", columns[k].type == 1 ? s->team_score[team] : n ? ping / n : 0);
				float off = columns[k].right ? width * columns[k].width - sb_width(0.32f, v) : 0;
				sb_text(x + off, y + 18, 0.32f, c, v);
			}
			x += width * columns[k].width;
		}
	}
	return y + 24;
}

// one player's row (0x3002ace0)
static float sb_row(float y, const cl_score_t *r, int odd, float width, float alpha)
{
	if (y + 12 > 432)
		return y;
	float band[4] = {1, 1, 1, alpha * 0.2f}, dark[4] = {0, 0, 0, alpha * 0.15f}, white[4] = {1, 1, 1, alpha};
	if (r->client == CL_ClientNum())
		R_DrawStretchPic(129, y, width, 12, 0, 0, 1, 1, "white", band);
	else if (odd)
		R_DrawStretchPic(129, y, width, 12, 0, 0, 1, 1, "white", dark);
	float x = 129;
	for (int k = 0; k < 5; k++) {
		float cw = width * columns[k].width;
		char v[64] = "";
		switch (columns[k].type) {
		case 4:
			if (r->icon > 0 && r->icon <= 8) {
				const char *icon = CL_ConfigString(20 + r->icon);
				if (*icon)
					R_DrawStretchPic(x + (columns[k].right ? cw - 13 : 0), y, 13, 13, 0, 0, 1, 1, icon, white);
			}
			break;
		case 0: SDL_strlcpy(v, CL_ClientName(r->client), sizeof v); break;
		case 1: if (r->team != 3) snprintf(v, sizeof v, "%d", r->score); break;
		case 2: if (r->team != 3) snprintf(v, sizeof v, "%d", r->deaths); break;
		case 3: snprintf(v, sizeof v, "%d", r->ping); break;
		}
		if (v[0]) {
			size_t n = strlen(v); // cut to the column
			while (n > 0 && sb_width(0.22f, v) > cw)
				v[--n] = 0;
			sb_text(x + (columns[k].right ? cw - sb_width(0.22f, v) : 0), y + 10.5f, 0.22f, white, v);
		}
		x += cw;
	}
	return y + 12;
}

// the scroll (0x3020c03c: the first entry drawn; team headers count as entries) and whether the
// last frame ran out of room (0x3020c040)
static int sb_scroll, sb_stopped;

void CG_ScoresOpened(void) { sb_scroll = 0; } // +scores on a closed board

// CG_KeyEvent 0x30027180 with the board held: PgUp/keypad PgUp/wheel up and their downs scroll by
// cg_scoreboardScrollStep; 1 when the key was taken
int CG_ScoreboardKey(int key)
{
	int step = Cvar_Get("cg_scoreboardScrollStep", "3", CVAR_ARCHIVE)->integer;
	if (key == K_MWHEELUP || key == K_PGUP || key == K_KP_PGUP) {
		if (sb_scroll > 0 && (sb_scroll -= step) < 0)
			sb_scroll = 0;
		return 1;
	}
	if (key == K_MWHEELDOWN || key == K_PGDN || key == K_KP_PGDN) { // 0x3002b720
		const cl_scores_t *s = CL_Scores();
		if (sb_stopped && (sb_scroll += step) > s->num - 1)
			sb_scroll = s->num - 1;
		return 1;
	}
	return 0;
}

// the objective (0x3002a1e0): lines broken at the last blank before 375 wide, at "\n" or a newline
static float sb_objective(float y, const char *text, const float white[4])
{
	y += 4;
	const char *start = text, *end = text, *blank = NULL;
	char line[1024];
	while (*start) {
		if (*start == ' ') {
			end = ++start, blank = NULL;
			continue;
		}
		if (*start == '\n' || (start[0] == '\\' && start[1] == 'n')) {
			start += *start == '\n' ? 1 : 2;
			y += 12, end = start, blank = NULL;
			continue;
		}
		const char *next = end + 1;
		int n = (int)(next - start);
		if (!*next || *next == '\n' || (next[0] == '\\' && next[1] == 'n')) {
			snprintf(line, sizeof line, "%.*s", n, start);
			sb_text(129, y + 9, 0.24f, white, line);
			y += 12;
			if (!*next)
				break;
			start = end = *next == '\n' ? next + 1 : next + 2, blank = NULL;
			continue;
		}
		snprintf(line, sizeof line, "%.*s", n, start);
		if (sb_width(0.24f, line) < 375) {
			end = next;
			if (*next == ' ')
				blank = next;
			continue;
		}
		if (blank) {
			snprintf(line, sizeof line, "%.*s", (int)(blank - start), start);
			sb_text(129, y + 9, 0.24f, white, line);
		}
		start = end = blank ? blank + 1 : end, blank = NULL;
		y += 12;
	}
	return y;
}

// the scroll bar (0x3002b170) beside the rows, from top down to the bottom rule
static void sb_scrollbar(float top, int total, int drawn, float alpha)
{
	const float track[4] = {1, 1, 1, alpha * 0.5f}, thumb[4] = {1, 1, 1, alpha * 0.25f}, icon[4] = {1, 1, 1, alpha};
	float h = 432 - top - 1;
	R_DrawStretchPic(505, top, 8, h, 0, 0, 1, 1, "black", track);
	float ty = top + 1, th = h - 2;
	if (sb_scroll && total)
		ty += (float)sb_scroll / total * th;
	if (drawn - sb_scroll > 1 && total > 1)
		th = (float)(drawn - sb_scroll) / total * th;
	R_DrawStretchPic(506, ty, 6, th, 0, 0, 1, 1, "white", thumb);
	if (sb_scroll > 0) {
		R_DrawStretchPic(521, top, 16, 16, 0, 0, 1, 1, "hudScoreboardScroll_UpArrow", icon);
		R_DrawStretchPic(521, top + 18, 16, 16, 0, 0, 1, 1, "hudScoreboardScroll_UpKey", icon);
	}
	if (drawn < total) {
		R_DrawStretchPic(521, 415, 16, 16, 0, 0, 1, 1, "hudScoreboardScroll_DownArrow", icon);
		R_DrawStretchPic(521, 397, 16, 16, 0, 0, 1, 1, "hudScoreboardScroll_DownKey", icon);
	}
}

static void scoreboard(void)
{
	static int last_request = -100000;
	if (now - last_request > 2000 || now < last_request)
		last_request = now, CL_RequestScores();
	const float alpha = 1;
	float black[4] = {1, 1, 1, alpha * 0.55f}, rule[4] = {1, 1, 1, alpha * 0.1f}, white[4] = {1, 1, 1, alpha};
	R_DrawStretchPic(120, 22, 400, 430, 0, 0, 1, 1, "black", black);
	static const float rules[6][4] = {{123, 25, 394, 2}, {123, 447, 394, 2}, {123, 27, 2, 420},
					  {515, 27, 2, 420}, {125, 51, 390, 1}, {125, 432, 390, 1}};
	for (int i = 0; i < 6; i++)
		R_DrawStretchPic(rules[i][0], rules[i][1], rules[i][2], rules[i][3], 0, 0, 1, 1, "white", rule);
	// title: the gametype at the left, the map at the right (both shrink to fit 386 together)
	static const char *const gametypes[][2] = {{"dm", "DM_DEATHMATCH"}, {"tdm", "TDM_TEAM_DEATHMATCH"},
						   {"sd", "SD_SEARCH_AND_DESTROY"}, {"re", "RE_RETRIEVAL"},
						   {"bel", "BEL_BEHIND_ENEMY_LINES"}};
	char info[1024], gt[32] = "", map[64] = "", title[128];
	SDL_strlcpy(info, CL_ConfigString(0), sizeof info);
	for (char *p = info; *p == '\\';) { // \key\value pairs
		char *k = p + 1, *v = strchr(k, '\\');
		if (!v)
			break;
		*v++ = 0;
		char *e = strchr(v, '\\');
		if (e)
			*e = 0;
		if (!Q_stricmp(k, "g_gametype"))
			SDL_strlcpy(gt, v, sizeof gt);
		else if (!Q_stricmp(k, "mapname"))
			SDL_strlcpy(map, v, sizeof map);
		if (!e)
			break;
		*e = '\\', p = e;
	}
	SDL_strlcpy(title, gt, sizeof title);
	for (size_t i = 0; i < sizeof gametypes / sizeof *gametypes; i++)
		if (!Q_stricmp(gt, gametypes[i][0]))
			SDL_strlcpy(title, Loc_String(gametypes[i][1]), sizeof title);
	const char *m = map; // as the serverinfo has it ("mp_harbor")
	float ms = 0.41f;
	while (sb_width(ms, m) + sb_width(0.41f, title) + 4 > 386 && ms > 0.075f)
		ms -= 0.025f;
	sb_text(129, 51 - (24 - sb_height(0.41f)) * 0.5f, 0.41f, white, title);
	sb_text(511 - (sb_width(ms, m) + 4), 51 - (24 - sb_height(ms)) * 0.5f, ms, white, m);
	// the server's name along the bottom
	char host[128] = "";
	const char *h = strstr(CL_ConfigString(0), "\\sv_hostname\\");
	if (h) {
		h += 13;
		size_t n = strcspn(h, "\\");
		snprintf(host, sizeof host, "%.*s", (int)n, h);
	}
	// the server's name at the left, its address at the right (both shrink to fit 386 together)
	const char *addr = CL_ServerAddress();
	float hs = 0.2f;
	while (sb_width(hs, host) + sb_width(hs, addr) + 4 > 386 && hs > 0.075f)
		hs -= 0.01f;
	float hy = 447 - (14 - sb_height(hs)) * 0.5f;
	sb_text(129, hy, hs, white, host);
	sb_text(511 - (sb_width(hs, addr) + 4), hy, hs, white, addr);

	// the objective (cg_objectiveText), then the column titles
	float y = 52;
	const char *objective = Cvar_VariableString("cg_objectiveText");
	if (*objective) {
		char text[1024];
		SDL_strlcpy(text, Key_InsertBindings(Loc_String(objective)), sizeof text);
		y = sb_objective(y, text, white) + 2;
		R_DrawStretchPic(125, y, 390, 1, 0, 0, 1, 1, "white", rule);
		y += 1;
	}
	const cl_scores_t *s = CL_Scores();
	int count[4] = {0};
	for (int i = 0; i < s->num; i++)
		count[s->rows[i].team & 3]++;
	// the height of it all and its entries (0x3002a740): a team pair counts 2, the others 1, a row 1
	float need = count[1] || count[2] ? 66 : 10;
	int total = (count[1] || count[2] ? 2 : 0) + (count[0] ? 1 : 0) + (count[3] ? 1 : 0) + s->num;
	need += (count[0] ? 28 : 0) + (count[3] ? 28 : 0) + 12 * s->num;
	int fits = need <= 432 - y;
	float width = fits ? 383 : 375;
	float x = 129;
	y += 4;
	for (int k = 0; k < 5; k++) {
		if (columns[k].title[0]) {
			const char *t = Loc_String(columns[k].title);
			sb_text(x + (columns[k].right ? width * columns[k].width - sb_width(0.3f, t) : 0), y + 10.5f, 0.3f, white, t);
		}
		x += width * columns[k].width;
	}
	y += 14;
	float top = y;
	static int leader = 1;
	if (s->team_score[1] > s->team_score[2])
		leader = 1;
	else if (s->team_score[2] > s->team_score[1])
		leader = 2;
	int order[4] = {leader, 3 - leader, 0, 3};
	int entry = 0; // entries before the scroll are skipped; none drawn past 432
	sb_stopped = 0;
	for (int b = 0; b < 4; b++) {
		int team = order[b];
		if (b < 2 ? !count[1] && !count[2] : !count[team]) // both team banners when either has players
			continue;
		if (!sb_stopped && entry++ >= sb_scroll) {
			if (y + 24 > 432)
				sb_stopped = 1, entry--;
			else
				y = sb_team_header(y, team, count[team], width);
		}
		for (int i = 0, odd = 0; i < s->num; i++) {
			if (s->rows[i].team != team)
				continue;
			int shade = odd; // alternates over the team's rows, drawn or not (0x3002b0d0)
			odd ^= 1;
			if (sb_stopped || entry++ < sb_scroll)
				continue;
			if (y + 12 > 432) {
				sb_stopped = 1, entry--;
				continue;
			}
			y = sb_row(y, &s->rows[i], shade, width, alpha);
		}
		y += 4;
	}
	if (!fits)
		sb_scrollbar(top, total, entry, alpha);
	if (total - 1 < sb_scroll)
		sb_scroll = total - 1;
}

// ---- spectating (CG_Draw2D 0x30018810): "SPECTATOR" (0x30018070, pm_type 4), the follow keys
// (0x30018550: cg_descriptiveText, neither playing nor in a killcam) and the followed player's name
// (0x30018710), the last two with the scoreboard down
static const float white[4] = {1, 1, 1, 1};

static void spectator_text(void)
{
	float s = 1.0f / 3;
	const char *t = loc_raw("CGAME_SPECTATOR");
	R_DrawText((640 - (float)(int)R_TextWidth(Menu_Font(0, s), s, t)) * 0.5f, 458, Menu_Font(4, s), s, white, t, 3);
}

static void follow_help(const playerstate_t *snap)
{
	if (!Cvar_Get("cg_descriptiveText", "1", CVAR_ARCHIVE)->integer || snap->pm_flags & (PMF_ARCHIVED | PMF_PLAYING))
		return;
	float s = 0.208333f; // 0x3e555555
	int bound;
	const char *k = Key_CommandKeys("+attack", &bound);
	R_DrawText(240, 426, Menu_Font(0, s), s, white, CG_HintFill(loc_raw("CGAME_FOLLOWNEXTPLAYER"), bound ? k : "+attack", NULL), 3);
	k = Key_CommandKeys("+melee", &bound);
	R_DrawText(240, 436, Menu_Font(0, s), s, white, CG_HintFill(loc_raw("CGAME_FOLLOWPREVIOUSPLAYER"), bound ? k : "+melee", NULL), 3);
	if (!(snap->pm_flags & PMF_FOLLOW))
		return;
	k = Key_CommandKeys("toggle cl_run", &bound);
	if (!bound)
		k = Key_CommandKeys("+speed", &bound);
	if (bound)
		R_DrawText(240, 446, Menu_Font(0, s), s, white, CG_HintFill(loc_raw("CGAME_FOLLOWSTOP"), k, NULL), 3);
}

static void following(const playerstate_t *snap)
{
	if (!(snap->pm_flags & PMF_FOLLOW))
		return;
	const char *name = CL_ClientName(snap->client_num);
	char msg[128];
	snprintf(msg, sizeof msg, "CGAME_FOLLOWING\x15: %s", name[0] ? name : "?");
	const char *t = Loc_Message(msg);
	float s = 1.0f / 3;
	R_DrawText((float)(640 - (int)R_TextWidth(Menu_Font(0, s), s, t)) * 0.5f, 414, Menu_Font(0, s), s, white, t, 3);
}

// cg_drawFPS 1 (CG_DrawFPS 0x30014a00): over the last 32 frames of real time, top right in 16-unit
// cells: "<average>fps(<slowest>-<fastest>,<mean deviation in ms>)", rounded. ponytail: no graph
// (cg_drawFPS 2+)
static void draw_fps(void)
{
	static int times[32], count, last;
	int t = (int)SDL_GetTicks(), sum = 0, lo = 0x7fffffff, hi = 0;
	times[count++ & 31] = t - last;
	last = t;
	if (count < 32)
		return;
	for (int i = 0; i < 32; i++)
		sum += times[i], lo = times[i] < lo ? times[i] : lo, hi = times[i] > hi ? times[i] : hi;
	float avg = sum * 0.03125f, dev = 0;
	for (int i = 0; i < 32; i++)
		dev += fabsf(times[i] - avg);
	dev *= 0.03125f;
	char s[64];
	snprintf(s, sizeof s, "%ifps(%i-%i,%i)", (int)lrintf(32000.0f / (sum ? sum : 1)), (int)lrintf(1000.0f / (hi ? hi : 1)),
		 (int)lrintf(1000.0f / (lo > 0 ? lo : 1)), (int)lrintf(dev));
	static const float white[4] = {1, 1, 1, 1};
	float scale = 1.0f / 3;
	R_DrawTextCell(620 - strlen(s) * 16.0f, 2 + 16 - 2, Menu_Font(4, scale), scale, white, s, 3, 16);
}

void CG_DrawHUD(const playerstate_t *p, int time, const float view_origin[3], const float view_angles[3])
{
	memcpy(view_org, view_origin, sizeof view_org);
	memcpy(view_ang, view_angles, sizeof view_ang);
	view_yaw = view_angles[1];
	if (!loaded) {
		loaded = Menu_Load("ui_mp/hud.txt") ? 1 : -1;
		Cvar_Get("cg_drawStatus", "1", CVAR_ARCHIVE); // ponytail: registered for the options menu, not used yet
	}
	if (loaded < 0 || !Cvar_Get("cg_draw2D", "1", CVAR_ARCHIVE)->integer)
		return;
	ps = p, now = time;
	R_Set2DAnchor(1); // centered unless placed otherwise below
	if (p && p->weapon != last_weapon) // ponytail: the original also restarts it on its weapon events
		last_weapon = p->weapon, weapon_time = now;
	const playerstate_t *snap = CL_SnapPlayerState();
	if (snap)
		damage_feedback();
	if (p && p->pm_type < 6) // alive (CG_Draw2D 0x30018810)
		crosshair();
	if (snap && snap->pm_type == PM_SPECTATOR)
		spectator_text();
	if (snap && snap->pm_type < 6 && snap->pm_type != 5) // alive or spectating
		crosshair_name(snap, view_angles);
	for (int i = 0; p && i < Menu_Count(); i++) // the player's own HUD, dead too
		if (!Menu_Get(i)->ui)
			Menu_Paint(Menu_Get(i), owner_draw);
	static hudelem_wire_t elems[2 * MAX_HUDELEMS];
	int n = CL_HudElems(elems, 2 * MAX_HUDELEMS);
	// ponytail: qsort is not stable either (the original's order of equal sorts is unspecified)
	qsort(elems, n, sizeof *elems, sort_cmp);
	for (int i = 0; i < n; i++)
		draw_hudelem(&elems[i]);
	R_Set2DAnchor(1);
	if (snap && snap->pm_type != PM_INTERMISSION && !CL_ShowScores())
		follow_help(snap), following(snap);
	if (Cvar_Get("cg_drawFPS", "0", CVAR_ARCHIVE)->integer)
		R_Set2DAnchor(R_HudAnchor(620, 0)), draw_fps(), R_Set2DAnchor(1);
	CG_DrawChat(now);
	if (CL_ShowScores()) { // twice, like CG_Draw2D 0x30018810 (docs/quirks.md)
		scoreboard();
		scoreboard();
	} else {
		CG_DrawCenterPrint(now);
		Con_DrawChatField(100); // syscall 0x1e
		Con_DrawMessages(CL_RealTime());
	}
	R_Set2DAnchor(-1);
}
