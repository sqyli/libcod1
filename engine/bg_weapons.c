// libcod1 engine: weapon info shared by client and server. The server publishes the sorted weapon
// file names as configstring 7; weapon n (1-based) is the n-th (BG_SetupWeaponInfo). Files are
// "WEAPONFILE\\key\\value\\..." under weapons/mp/. Only what pmove and the client need is read.
#include "bg.h"
#include "common.h"
#include <stdio.h>
#include <stdlib.h>
#include <stddef.h>
#include <string.h>

weapon_info_t bg_weapons[BG_MAX_WEAPONS];
int bg_num_weapons;
int bg_ammo_clip_sizes[BG_MAX_AMMO];
int bg_ammo_max[BG_MAX_AMMO], bg_shared_ammo_caps[BG_MAX_AMMO];

// the fields pmove reads (bg_weaponInfoFields); weaponType/weaponClass are names
enum { F_STRING, F_INT, F_BOOL, F_FLOAT, F_SECONDS, F_TYPE, F_CLASS, F_SLOT, F_RETICLE, F_STANCE, F_EXPLTYPE };
#define W(f) offsetof(weapon_info_t, f)
static const struct {
	const char *key;
	size_t offset;
	int type;
} fields[] = {
	{"weaponType", W(weapon_type), F_TYPE}, {"weaponClass", W(weapon_class), F_CLASS},
	{"ammoName", W(ammo_name), F_STRING}, {"clipName", W(clip_name), F_STRING},
	{"altWeapon", W(alt_weapon), F_STRING}, {"worldModel", W(world_model), F_STRING}, {"maxAmmo", W(max_ammo), F_INT}, {"clipSize", W(clip_size), F_INT},
	{"meleeDamage", W(melee_damage), F_INT}, {"fireDelay", W(fire_delay), F_SECONDS},
	{"meleeDelay", W(melee_delay), F_SECONDS}, {"fireTime", W(fire_time), F_SECONDS},
	{"rechamberTime", W(rechamber_time), F_SECONDS}, {"rechamberBoltTime", W(rechamber_bolt_time), F_SECONDS},
	{"holdFireTime", W(hold_fire_time), F_SECONDS}, {"meleeTime", W(melee_time), F_SECONDS},
	{"reloadTime", W(reload_time), F_SECONDS}, {"reloadEmptyTime", W(reload_empty_time), F_SECONDS},
	{"reloadAddTime", W(reload_add_time), F_SECONDS}, {"reloadStartTime", W(reload_start_time), F_SECONDS},
	{"reloadStartAddTime", W(reload_start_add_time), F_SECONDS}, {"reloadEndTime", W(reload_end_time), F_SECONDS},
	{"dropTime", W(drop_time), F_SECONDS}, {"raiseTime", W(raise_time), F_SECONDS},
	{"altDropTime", W(alt_drop_time), F_SECONDS}, {"altRaiseTime", W(alt_raise_time), F_SECONDS},
	{"fuseTime", W(fuse_time), F_SECONDS}, {"adsTransInTime", W(ads_trans_in_time), F_SECONDS},
	{"adsTransOutTime", W(ads_trans_out_time), F_SECONDS}, {"adsReloadTransTime", W(ads_reload_trans_time), F_SECONDS},
	{"moveSpeedScale", W(move_speed_scale), F_FLOAT}, {"semiAuto", W(semi_auto), F_BOOL},
	{"boltAction", W(bolt_action), F_BOOL}, {"aimDownSight", W(aim_down_sight), F_BOOL},
	{"weaponSlot", W(weapon_slot), F_SLOT}, {"slotStackable", W(slot_stackable), F_BOOL},
	{"clipOnly", W(clip_only), F_BOOL}, {"cookOffHold", W(cook_off_hold), F_BOOL}, {"adsFire", W(ads_fire), F_BOOL},
	{"noPartialReload", W(no_partial_reload), F_BOOL}, {"segmentedReload", W(segmented_reload), F_BOOL},
	{"reloadAmmoAdd", W(reload_ammo_add), F_INT}, {"reloadStartAdd", W(reload_start_add), F_INT},
	{"hipSpreadStandMin", W(hip_spread_stand_min), F_FLOAT}, {"hipSpreadDuckedMin", W(hip_spread_ducked_min), F_FLOAT},
	{"hipSpreadProneMin", W(hip_spread_prone_min), F_FLOAT}, {"hipSpreadMax", W(hip_spread_max), F_FLOAT},
	{"hipSpreadDecayRate", W(hip_spread_decay_rate), F_FLOAT}, {"hipSpreadFireAdd", W(hip_spread_fire_add), F_FLOAT},
	{"hipSpreadTurnAdd", W(hip_spread_turn_add), F_FLOAT}, {"hipSpreadMoveAdd", W(hip_spread_move_add), F_FLOAT},
	{"hipSpreadDuckedDecay", W(hip_spread_ducked_decay), F_FLOAT},
	{"hipSpreadProneDecay", W(hip_spread_prone_decay), F_FLOAT},
	{"reticleCenter", W(reticle_center), F_STRING}, {"reticleSide", W(reticle_side), F_STRING},
	{"reticleCenterSize", W(reticle_center_size), F_FLOAT}, {"reticleSideSize", W(reticle_side_size), F_FLOAT},
	{"reticleMinOfs", W(reticle_min_ofs), F_FLOAT}, {"hipReticleSidePos", W(hip_reticle_side_pos), F_FLOAT},
	{"adsCrosshairInFrac", W(ads_crosshair_in_frac), F_FLOAT}, {"adsCrosshairOutFrac", W(ads_crosshair_out_frac), F_FLOAT},
	{"adsZoomFov", W(ads_zoom_fov), F_FLOAT}, {"adsZoomInFrac", W(ads_zoom_in_frac), F_FLOAT},
	{"adsZoomOutFrac", W(ads_zoom_out_frac), F_FLOAT}, {"adsOverlayShader", W(ads_overlay_shader), F_STRING},
	{"killIcon", W(kill_icon), F_STRING}, {"wideKillIcon", W(wide_kill_icon), F_BOOL},
	{"hudIcon", W(hud_icon), F_STRING}, {"ammoIcon", W(ammo_icon), F_STRING}, {"wideListIcon", W(wide_list_icon), F_BOOL},
	{"displayName", W(display_name), F_STRING}, {"modeName", W(mode_name), F_STRING},
	{"gunModel", W(gun_model), F_STRING}, {"handModel", W(hand_model), F_STRING},
	{"viewFlashEffect", W(view_flash_effect), F_STRING}, {"worldFlashEffect", W(world_flash_effect), F_STRING},
	{"shellEjectEffect", W(shell_eject_effect), F_STRING}, {"lastShotEjectEffect", W(last_shot_eject_effect), F_STRING},
	{"projExplosionEffect", W(proj_explosion_effect), F_STRING}, {"projTrailEffect", W(proj_trail_effect), F_STRING},
	{"projectileModel", W(projectile_model), F_STRING}, {"projectileDLight", W(projectile_dlight), F_FLOAT},
	{"projectileRed", W(projectile_color[0]), F_FLOAT}, {"projectileGreen", W(projectile_color[1]), F_FLOAT},
	{"projectileBlue", W(projectile_color[2]), F_FLOAT},
	{"standMoveF", W(stand_move[0]), F_FLOAT},
	{"standMoveR", W(stand_move[1]), F_FLOAT},
	{"standMoveU", W(stand_move[2]), F_FLOAT},
	{"duckedOfsF", W(ducked_ofs[0]), F_FLOAT},
	{"duckedOfsR", W(ducked_ofs[1]), F_FLOAT},
	{"duckedOfsU", W(ducked_ofs[2]), F_FLOAT},
	{"duckedMoveF", W(ducked_move[0]), F_FLOAT},
	{"duckedMoveR", W(ducked_move[1]), F_FLOAT},
	{"duckedMoveU", W(ducked_move[2]), F_FLOAT},
	{"proneOfsF", W(prone_ofs[0]), F_FLOAT},
	{"proneOfsR", W(prone_ofs[1]), F_FLOAT},
	{"proneOfsU", W(prone_ofs[2]), F_FLOAT},
	{"proneMoveF", W(prone_move[0]), F_FLOAT},
	{"proneMoveR", W(prone_move[1]), F_FLOAT},
	{"proneMoveU", W(prone_move[2]), F_FLOAT},
	{"posMoveRate", W(pos_move_rate), F_FLOAT},
	{"posProneMoveRate", W(pos_prone_move_rate), F_FLOAT},
	{"standMoveMinSpeed", W(stand_move_min_speed), F_FLOAT},
	{"duckedMoveMinSpeed", W(ducked_move_min_speed), F_FLOAT},
	{"proneMoveMinSpeed", W(prone_move_min_speed), F_FLOAT},
	{"adsViewBobMult", W(ads_view_bob_mult), F_FLOAT},
	{"hipViewKickPitchMin", W(hip_view_kick[0]), F_FLOAT}, {"hipViewKickPitchMax", W(hip_view_kick[1]), F_FLOAT},
	{"hipViewKickYawMin", W(hip_view_kick[2]), F_FLOAT}, {"hipViewKickYawMax", W(hip_view_kick[3]), F_FLOAT},
	{"hipViewKickCenterSpeed", W(hip_view_kick[4]), F_FLOAT},
	{"adsViewKickPitchMin", W(ads_view_kick[0]), F_FLOAT}, {"adsViewKickPitchMax", W(ads_view_kick[1]), F_FLOAT},
	{"adsViewKickYawMin", W(ads_view_kick[2]), F_FLOAT}, {"adsViewKickYawMax", W(ads_view_kick[3]), F_FLOAT},
	{"adsViewKickCenterSpeed", W(ads_view_kick[4]), F_FLOAT},
	{"swayMaxAngle", W(sway[0]), F_FLOAT},
	{"adsSwayMaxAngle", W(ads_sway[0]), F_FLOAT},
	{"swayLerpSpeed", W(sway[1]), F_FLOAT},
	{"adsSwayLerpSpeed", W(ads_sway[1]), F_FLOAT},
	{"swayPitchScale", W(sway[2]), F_FLOAT},
	{"adsSwayPitchScale", W(ads_sway[2]), F_FLOAT},
	{"swayYawScale", W(sway[3]), F_FLOAT},
	{"adsSwayYawScale", W(ads_sway[3]), F_FLOAT},
	{"swayHorizScale", W(sway[4]), F_FLOAT},
	{"adsSwayHorizScale", W(ads_sway[4]), F_FLOAT},
	{"swayVertScale", W(sway[5]), F_FLOAT},
	{"adsSwayVertScale", W(ads_sway[5]), F_FLOAT},
	{"swayShellShockScale", W(sway_shellshock), F_FLOAT},
	{"adsOverlayReticle", W(ads_overlay_reticle), F_RETICLE}, {"modeIcon", W(mode_icon), F_STRING},
	{"adsOverlayWidth", W(ads_overlay_width), F_FLOAT}, {"adsOverlayHeight", W(ads_overlay_height), F_FLOAT},
	{"adsAimPitch", W(ads_aim_pitch), F_FLOAT}, {"adsBobFactor", W(ads_bob_factor), F_FLOAT},
	{"gunMaxPitch", W(gun_max[0]), F_FLOAT}, {"gunMaxYaw", W(gun_max[1]), F_FLOAT},
	{"hipGunKickPitchMin", W(hip_gun_kick[0]), F_FLOAT}, {"hipGunKickPitchMax", W(hip_gun_kick[1]), F_FLOAT},
	{"hipGunKickYawMin", W(hip_gun_kick[2]), F_FLOAT}, {"hipGunKickYawMax", W(hip_gun_kick[3]), F_FLOAT},
	{"hipGunKickAccel", W(hip_gun_kick[4]), F_FLOAT}, {"hipGunKickSpeedMax", W(hip_gun_kick[5]), F_FLOAT},
	{"hipGunKickSpeedDecay", W(hip_gun_kick[6]), F_FLOAT}, {"hipGunKickStaticDecay", W(hip_gun_kick[7]), F_FLOAT},
	{"adsGunKickPitchMin", W(ads_gun_kick[0]), F_FLOAT}, {"adsGunKickPitchMax", W(ads_gun_kick[1]), F_FLOAT},
	{"adsGunKickYawMin", W(ads_gun_kick[2]), F_FLOAT}, {"adsGunKickYawMax", W(ads_gun_kick[3]), F_FLOAT},
	{"adsGunKickAccel", W(ads_gun_kick[4]), F_FLOAT}, {"adsGunKickSpeedMax", W(ads_gun_kick[5]), F_FLOAT},
	{"adsGunKickSpeedDecay", W(ads_gun_kick[6]), F_FLOAT}, {"adsGunKickStaticDecay", W(ads_gun_kick[7]), F_FLOAT},
	{"standRotP", W(stand_rot[0]), F_FLOAT}, {"standRotY", W(stand_rot[1]), F_FLOAT}, {"standRotR", W(stand_rot[2]), F_FLOAT},
	{"duckedRotP", W(ducked_rot[0]), F_FLOAT}, {"duckedRotY", W(ducked_rot[1]), F_FLOAT}, {"duckedRotR", W(ducked_rot[2]), F_FLOAT},
	{"proneRotP", W(prone_rot[0]), F_FLOAT}, {"proneRotY", W(prone_rot[1]), F_FLOAT}, {"proneRotR", W(prone_rot[2]), F_FLOAT},
	{"standRotMinSpeed", W(rot_min_speed[0]), F_FLOAT}, {"duckedRotMinSpeed", W(rot_min_speed[1]), F_FLOAT},
	{"proneRotMinSpeed", W(rot_min_speed[2]), F_FLOAT},
	{"posRotRate", W(pos_rot_rate), F_FLOAT}, {"posProneRotRate", W(pos_prone_rot_rate), F_FLOAT},
	{"adsIdleAmount", W(ads_idle_amount), F_FLOAT}, {"hipIdleAmount", W(hip_idle_amount), F_FLOAT},
	{"idleCrouchFactor", W(idle_crouch_factor), F_FLOAT}, {"idleProneFactor", W(idle_prone_factor), F_FLOAT},
	{"idleAnim", W(view_anims[1]), F_STRING},
	{"emptyIdleAnim", W(view_anims[2]), F_STRING},
	{"fireAnim", W(view_anims[3]), F_STRING},
	{"holdFireAnim", W(view_anims[4]), F_STRING},
	{"lastShotAnim", W(view_anims[5]), F_STRING},
	{"rechamberAnim", W(view_anims[6]), F_STRING},
	{"meleeAnim", W(view_anims[7]), F_STRING},
	{"reloadAnim", W(view_anims[8]), F_STRING},
	{"reloadEmptyAnim", W(view_anims[9]), F_STRING},
	{"reloadStartAnim", W(view_anims[10]), F_STRING},
	{"reloadEndAnim", W(view_anims[11]), F_STRING},
	{"raiseAnim", W(view_anims[12]), F_STRING},
	{"dropAnim", W(view_anims[13]), F_STRING},
	{"altRaiseAnim", W(view_anims[14]), F_STRING},
	{"altDropAnim", W(view_anims[15]), F_STRING},
	{"adsFireAnim", W(view_anims[16]), F_STRING},
	{"adsLastShotAnim", W(view_anims[17]), F_STRING},
	{"adsRechamberAnim", W(view_anims[18]), F_STRING},
	{"adsUpAnim", W(view_anims[19]), F_STRING},
	{"adsDownAnim", W(view_anims[20]), F_STRING},
	{"fireSound", W(fire_sound), F_STRING}, {"lastShotSound", W(last_shot_sound), F_STRING},
	{"rechamberSound", W(rechamber_sound), F_STRING}, {"reloadSound", W(reload_sound), F_STRING},
	{"reloadEmptySound", W(reload_empty_sound), F_STRING}, {"reloadStartSound", W(reload_start_sound), F_STRING},
	{"reloadEndSound", W(reload_end_sound), F_STRING}, {"raiseSound", W(raise_sound), F_STRING},
	{"putawaySound", W(putaway_sound), F_STRING}, {"altSwitchSound", W(alt_switch_sound), F_STRING},
	{"pullbackSound", W(pullback_sound), F_STRING}, {"pickupSound", W(pickup_sound), F_STRING},
	{"ammoPickupSound", W(ammo_pickup_sound), F_STRING}, {"projExplosionSound", W(proj_explosion_sound), F_STRING},
	{"projectileSound", W(projectile_sound), F_STRING},
	{"noteTrackSoundA", W(note_sounds[0]), F_STRING}, {"noteTrackSoundB", W(note_sounds[1]), F_STRING},
	{"noteTrackSoundC", W(note_sounds[2]), F_STRING}, {"noteTrackSoundD", W(note_sounds[3]), F_STRING},
	{"rifleBullet", W(rifle_bullet), F_BOOL},
	// the game's
	{"radiantName", W(classname), F_STRING}, {"loopFireSound", W(loop_fire_sound), F_STRING},
	{"stopFireSound", W(stop_fire_sound), F_STRING}, {"startAmmo", W(start_ammo), F_INT},
	{"sharedAmmoCapName", W(shared_ammo_cap_name), F_STRING}, {"sharedAmmoCap", W(shared_ammo_cap), F_INT},
	{"damage", W(damage), F_INT}, {"dropAmmoMin", W(drop_ammo_min), F_INT}, {"dropAmmoMax", W(drop_ammo_max), F_INT},
	{"explosionRadius", W(explosion_radius), F_INT}, {"explosionInnerDamage", W(explosion_inner_damage), F_INT},
	{"explosionOuterDamage", W(explosion_outer_damage), F_INT}, {"projectileSpeed", W(projectile_speed), F_INT},
	{"projectileSpeedUp", W(projectile_speed_up), F_INT}, {"projExplosionType", W(proj_explosion_type), F_EXPLTYPE},
	{"projImpactExplode", W(proj_impact_explode), F_BOOL}, {"twoHanded", W(two_handed), F_BOOL},
	{"adsTransBlendTime", W(ads_trans_blend_time), F_SECONDS}, {"adsSpread", W(ads_spread), F_FLOAT},
	{"leftArc", W(left_arc), F_FLOAT}, {"rightArc", W(right_arc), F_FLOAT}, {"topArc", W(top_arc), F_FLOAT},
	{"bottomArc", W(bottom_arc), F_FLOAT}, {"accuracy", W(accuracy), F_FLOAT}, {"vertTurnSpeed", W(vert_turn_speed), F_FLOAT},
	{"horTurnSpeed", W(hor_turn_speed), F_FLOAT}, {"convergenceTime", W(convergence_time), F_FLOAT},
	{"maxRange", W(max_range), F_FLOAT}, {"animHorRotateInc", W(anim_hor_rotate_inc), F_FLOAT},
	{"playerPositionDist", W(player_position_dist), F_FLOAT}, {"stance", W(stance), F_STANCE},
	{"useHintString", W(use_hint_string), F_STRING}, {"script", W(script), F_STRING},
	{"aiEffectiveRange", W(ai_effective_range), F_FLOAT}, {"aiMissRange", W(ai_miss_range), F_FLOAT},
};

static int name_index(const char *v, const char *const *names, int n)
{
	for (int i = 0; i < n; i++)
		if (!Q_stricmp(v, names[i]))
			return i;
	return 0;
}

static void set_field(weapon_info_t *w, const char *key, const char *v)
{
	static const char *types[] = {"bullet", "grenade", "projectile"};
	static const char *reticles[] = {"none", "crosshair", "FG42", "Springfield", "Gewehr43"};
	static const char *classes[] = {"rifle", "mg", "smg", "pistol", "grenade", "rocketlauncher", "turret", "non-player"};
	static const char *stances[] = {"stand", "duck", "prone"};
	static const char *expl_types[] = {"grenade", "rocket", "molotov", "none"};
	for (size_t i = 0; i < sizeof fields / sizeof *fields; i++) {
		if (strcmp(fields[i].key, key))
			continue;
		void *p = (char *)w + fields[i].offset;
		switch (fields[i].type) {
		case F_STRING: SDL_strlcpy(p, v, 64); break;
		case F_INT: case F_BOOL: *(int *)p = atoi(v); break;
		case F_FLOAT: *(float *)p = atof(v); break;
		// atof * 1000.0f, truncated, at the x87 precision the MSVC runtime sets (53-bit: a double):
		// "0.3" -> 300; a Linux server (64-bit x87) gets 299 (quirks.md)
		case F_SECONDS: *(int *)p = (int)(atof(v) * 1000.0f); break;
		case F_TYPE: *(int *)p = name_index(v, types, 3); break;
		case F_RETICLE: *(int *)p = name_index(v, reticles, 5); break;
		case F_CLASS: *(int *)p = name_index(v, classes, 8); break;
		case F_SLOT: *(int *)p = name_index(v, bg_weapon_slot_names, WEAPSLOT_COUNT); break;
		case F_STANCE: *(int *)p = name_index(v, stances, 3); break;
		case F_EXPLTYPE: *(int *)p = name_index(v, expl_types, 4); break;
		}
		return;
	}
}

// "WEAPONFILE\key\value\..."
static void parse_weapon(weapon_info_t *w, const char *s)
{
	char key[64], val[256];
	const char *p = strchr(s, '\\');
	while (p) {
		const char *k = p + 1, *v = strchr(k, '\\');
		if (!v)
			break;
		const char *e = strchr(v + 1, '\\');
		int kl = v - k, vl = e ? (int)(e - v - 1) : (int)strlen(v + 1);
		snprintf(key, sizeof key, "%.*s", kl, k);
		snprintf(val, sizeof val, "%.*s", vl, v + 1);
		set_field(w, key, val);
		p = e;
	}
}

void BG_SetupWeapons(const char *list)
{
	char names[8192], path[256], ammo_names[BG_MAX_AMMO][64], clip_names[BG_MAX_AMMO][64], cap_names[BG_MAX_AMMO][64];
	int num_ammo = 1, num_clips = 1, num_caps = 0;
	memset(bg_weapons, 0, sizeof bg_weapons);
	memset(bg_ammo_clip_sizes, 0, sizeof bg_ammo_clip_sizes);
	memset(bg_ammo_max, 0, sizeof bg_ammo_max);
	memset(bg_shared_ammo_caps, 0, sizeof bg_shared_ammo_caps);
	strcpy(ammo_names[0], "none");
	strcpy(clip_names[0], "none");
	bg_num_weapons = 0;
	SDL_strlcpy(names, list, sizeof names);
	for (char *tok = strtok(names, " "); tok && bg_num_weapons < BG_MAX_WEAPONS - 1; tok = strtok(NULL, " ")) {
		weapon_info_t *w = &bg_weapons[++bg_num_weapons];
		SDL_strlcpy(w->name, tok, sizeof w->name);
		snprintf(path, sizeof path, "weapons/mp/%s", tok);
		void *buf;
		if (FS_ReadFile(path, &buf) < 0) {
			Com_Printf("BG_SetupWeapons: no %s\n", path);
			continue;
		}
		parse_weapon(w, buf);
		FS_FreeFile(buf);
		// BG_SetupTransitionTimes
		w->ads_trans_in_rate = w->ads_trans_in_time > 0 ? 1.0f / w->ads_trans_in_time : 0.0033333334f;
		w->ads_trans_out_rate = w->ads_trans_out_time > 0 ? 1.0f / w->ads_trans_out_time : 0.0020000001f;
		// ammo types and clips, numbered in the order the weapons introduce them
		int a, c;
		for (a = 0; a < num_ammo && Q_stricmp(ammo_names[a], w->ammo_name); a++)
			;
		if (a == num_ammo && num_ammo < BG_MAX_AMMO) {
			SDL_strlcpy(ammo_names[num_ammo++], w->ammo_name, 64);
			bg_ammo_max[a] = w->max_ammo; // the first weapon's (0x2000e3d0)
		}
		w->ammo_index = a < BG_MAX_AMMO ? a : 0;
		// shared ammo caps (0x2000e660): by name, the first weapon's cap; -1 none
		w->shared_ammo_cap_index = -1;
		if (*w->shared_ammo_cap_name) {
			int k;
			for (k = 0; k < num_caps && Q_stricmp(cap_names[k], w->shared_ammo_cap_name); k++)
				;
			if (k == num_caps && num_caps < BG_MAX_AMMO) {
				SDL_strlcpy(cap_names[num_caps++], w->shared_ammo_cap_name, 64);
				bg_shared_ammo_caps[k] = w->shared_ammo_cap;
			}
			w->shared_ammo_cap_index = k < BG_MAX_AMMO ? k : -1;
		}
		for (c = 0; c < num_clips && Q_stricmp(clip_names[c], w->clip_name); c++)
			;
		if (c == num_clips && num_clips < BG_MAX_AMMO) {
			SDL_strlcpy(clip_names[num_clips++], w->clip_name, 64);
			bg_ammo_clip_sizes[c] = w->clip_size;
		}
		w->clip_index = c < BG_MAX_AMMO ? c : 0;
	}
	for (int i = 1; i <= bg_num_weapons; i++) { // alternate weapon (rifle grenade, folding stock)
		weapon_info_t *w = &bg_weapons[i];
		for (int j = 1; j <= bg_num_weapons && *w->alt_weapon; j++)
			if (!Q_stricmp(bg_weapons[j].name, w->alt_weapon))
				w->alt_weapon_index = j;
	}
}

const char *const bg_weapon_slot_names[WEAPSLOT_COUNT] = {"", "primary", "primaryb", "pistol", "grenade", "smokegrenade"};

static int owns(const playerstate_t *ps, int w)
{
	return ps->weapons[w >> 5] >> (w & 31) & 1;
}

// a slot whose holder doesn't keep a stackable weapon out (empty, or stackable itself)
static int stack_free(const playerstate_t *ps, int slot)
{
	int w = (signed char)ps->weaponslots[slot];
	return !w || bg_weapons[w].slot_stackable;
}

// BG_GetStackSlotForWeapon (game 0x46cc8, cgame 0x3000f6e0): the bar slot a stackable weapon
// stands for: a primary the given slot (1 or 2) when it's free of a non-stackable, else 1, else 2;
// a pistol or grenade its own slot when free of one; 0 otherwise
int BG_GetStackSlotForWeapon(const playerstate_t *ps, int weapon, int slot)
{
	const weapon_info_t *wi = &bg_weapons[weapon];
	int s = wi->weapon_slot;
	if (!wi->slot_stackable || !s)
		return 0;
	if (s <= WEAPSLOT_PRIMARYB) {
		if ((slot == WEAPSLOT_PRIMARY || slot == WEAPSLOT_PRIMARYB) && stack_free(ps, slot))
			return slot;
		return stack_free(ps, WEAPSLOT_PRIMARY) ? WEAPSLOT_PRIMARY : stack_free(ps, WEAPSLOT_PRIMARYB) ? WEAPSLOT_PRIMARYB : 0;
	}
	return s < WEAPSLOT_COUNT && stack_free(ps, s) ? s : 0;
}

// BG_IsPlayerWeaponInSlot
int BG_WeaponInSlot(const playerstate_t *ps, int weapon, int follow_alt)
{
	if (!owns(ps, weapon))
		return 0;
	int w = weapon;
	do {
		const weapon_info_t *wi = &bg_weapons[w];
		int slot = wi->weapon_slot;
		if (!slot || slot >= WEAPSLOT_COUNT)
			return 0;
		if (slot <= WEAPSLOT_PRIMARYB) {
			if (ps->weaponslots[WEAPSLOT_PRIMARY] == w)
				return WEAPSLOT_PRIMARY;
			if (ps->weaponslots[WEAPSLOT_PRIMARYB] == w)
				return WEAPSLOT_PRIMARYB;
		} else if (ps->weaponslots[slot] == w)
			return slot;
		if (follow_alt && wi->alt_weapon_index)
			w = wi->alt_weapon_index;
	} while (w != weapon);
	return 0;
}

// BG_SetPlayerWeaponForSlot: only into a slot of the weapon's kind
int BG_SetWeaponForSlot(playerstate_t *ps, int slot, int weapon)
{
	if (!owns(ps, weapon))
		return 0;
	int kind = bg_weapons[weapon].weapon_slot;
	if (!kind || kind >= WEAPSLOT_COUNT)
		return 0;
	if (kind <= WEAPSLOT_PRIMARYB ? slot != WEAPSLOT_PRIMARY && slot != WEAPSLOT_PRIMARYB : slot != kind)
		return 0;
	ps->weaponslots[slot] = weapon;
	return 1;
}
