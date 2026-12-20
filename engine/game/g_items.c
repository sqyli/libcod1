// libcod1 engine: items (g_items_mp.c 0x20022990..0x20024db0, bg_misc's item list 0x2006bb68): 64
// weapon slots filled from the weapon files, then the fixed ammo and health items; registration
// (configstring 8), map items dropped to the floor, picking up.
#include "g_local.h"
#include "server.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

// bg_itemlist: slot 0 empty, 1..64 the weapons (BG_FillInWeaponItems), then the fixed ones
gitem_t bg_itemlist[] = {
	{0},
#define EMPTY {""}
	EMPTY, EMPTY, EMPTY, EMPTY, EMPTY, EMPTY, EMPTY, EMPTY, EMPTY, EMPTY, EMPTY, EMPTY, EMPTY, EMPTY, EMPTY, EMPTY,
	EMPTY, EMPTY, EMPTY, EMPTY, EMPTY, EMPTY, EMPTY, EMPTY, EMPTY, EMPTY, EMPTY, EMPTY, EMPTY, EMPTY, EMPTY, EMPTY,
	EMPTY, EMPTY, EMPTY, EMPTY, EMPTY, EMPTY, EMPTY, EMPTY, EMPTY, EMPTY, EMPTY, EMPTY, EMPTY, EMPTY, EMPTY, EMPTY,
	EMPTY, EMPTY, EMPTY, EMPTY, EMPTY, EMPTY, EMPTY, EMPTY, EMPTY, EMPTY, EMPTY, EMPTY, EMPTY, EMPTY, EMPTY, EMPTY,
#undef EMPTY
	{"item_ammo_stielhandgranate_open", "grenade_pickup", "xmodel/ammo_stielhandgranate1", NULL,
	 "gfx/icons/hud@steilhandgrenate", "gfx/icons/hud@steilhandgrenate", "Stielhandgranate_mp Ammo Open", 10, IT_AMMO, -1, -1, -1},
	{"item_ammo_stielhandgranate_closed", "grenade_pickup", "xmodel/ammo_stielhandgranate2", NULL,
	 "gfx/icons/hud@steilhandgrenate", "gfx/icons/hud@steilhandgrenate", "Stielhandgranate_mp Ammo Closed", 10, IT_AMMO, -1, -1, -1},
	{"item_health_small", "health_pickup_small", "xmodel/health_small", NULL, "icons/iconh_small", NULL, "Small Health", 10, IT_HEALTH},
	{"item_health", "health_pickup_medium", "xmodel/health_medium", NULL, "icons/iconh_med", NULL, "Med Health", 25, IT_HEALTH},
	{"item_health_large", "health_pickup_large", "xmodel/health_large", NULL, "icons/iconh_large", NULL, "Large Health", 50, IT_HEALTH},
	{NULL},
};
#define NUM_ITEMS ((int)(sizeof bg_itemlist / sizeof *bg_itemlist) - 1)

int BG_FindWeaponIndexForName(const char *name)
{
	for (int i = 1; i <= bg_num_weapons; i++)
		if (!Q_stricmp(bg_weapons[i].name, name))
			return i;
	return 0;
}

// G_GetWeaponIndexForName 0x2000f140: the same, a developer message when missing
int G_GetWeaponIndexForName(const char *name)
{
	int i = BG_FindWeaponIndexForName(name);
	if (!i)
		G_DPrintf("Couldn't find weapon \"%s\"\n", name);
	return i;
}

// BG_FindItem 0x20004f80: a weapon by its file name; the fixed items by pickup name or classname
gitem_t *BG_FindItem(const char *name)
{
	for (int i = 1; i < NUM_ITEMS; i++) {
		if (i <= bg_num_weapons) {
			if (!Q_stricmp(bg_weapons[i].name, name))
				return &bg_itemlist[i];
			continue;
		}
		if (bg_itemlist[i].pickup_name && !Q_stricmp(bg_itemlist[i].pickup_name, name))
			return &bg_itemlist[i];
		if (bg_itemlist[i].classname && !Q_stricmp(bg_itemlist[i].classname, name))
			return &bg_itemlist[i];
	}
	return NULL;
}

// BG_FillInWeaponItems 0x2000e270: weapon n's item from its file; ammo items to the first weapon
// whose name starts their pickup name
static void BG_FillInWeaponItems(void)
{
	int i = 1;
	for (; i <= bg_num_weapons; i++) {
		const weapon_info_t *w = &bg_weapons[i];
		bg_itemlist[i] = (gitem_t){w->classname, w->pickup_sound, w->world_model, NULL, w->hud_icon, w->ammo_icon,
					   w->display_name, w->start_ammo, IT_WEAPON, i, w->ammo_index, w->clip_index};
	}
	for (; i < NUM_ITEMS; i++) {
		gitem_t *it = &bg_itemlist[i];
		if (it->type != IT_AMMO)
			continue;
		for (int w = 1; w <= bg_num_weapons; w++)
			if (!Q_stricmpn(bg_weapons[w].name, it->pickup_name, (int)strlen(bg_weapons[w].name))) {
				it->tag = w, it->ammo_index = bg_weapons[w].ammo_index, it->clip_index = bg_weapons[w].clip_index;
				break;
			}
		if (it->tag == -1) {
			G_Printf("^3WARNING^7: Could not find weapon for ammo item %s\n", it->pickup_name);
			it->tag = 1, it->ammo_index = bg_weapons[1].ammo_index, it->clip_index = bg_weapons[1].clip_index;
		}
	}
}

static int compare_weapon_names(const void *a, const void *b) { return Q_stricmp(*(char *const *)a, *(char *const *)b); }

// BG_SetupWeaponInfo 0x2000ece0 (its prints are G_DPrintf: developer only), the game's half:
// weapons/mp's files sorted (case-insensitive) as
// configstring 7, weapon n the n-th of them
void G_SetupWeaponInfo(void)
{
	G_DPrintf("----------------------\n");
	G_DPrintf("Game: BG_SetupWeaponInfo\n");
	int count;
	char **files = FS_ListFiles("weapons/mp", "", &count);
	if (count < 1)
		G_Error("No weapon files found in %s\n", "weapons/mp");
	if (count > 63)
		G_Error("Too many weapon files (max %i, found %i)\n", 63, count);
	char *names[64];
	int n = 0;
	for (char **f = files; f && *f && n < 63; f++) {
		const char *name = strrchr(*f, '/') ? strrchr(*f, '/') + 1 : *f;
		G_DPrintf("Getting weapon file \"%s/%s\" for parsing\n", "weapons/mp", name);
		names[n++] = CopyString(name);
	}
	FS_FreeFileList(files);
	qsort(names, (size_t)n, sizeof *names, compare_weapon_names);
	char list[0x2000] = "";
	for (int i = 0; i < n; i++) {
		if (i)
			strcat(list, " ");
		strcat(list, names[i]);
		free(names[i]);
	}
	SV_SetConfigstring(CS_WEAPONFILES, list);
	BG_SetupWeapons(list);
	BG_FillInWeaponItems();
	for (int w = 1; w <= bg_num_weapons; w++) // 0x2000ec50
		if (bg_weapons[w].use_hint_string[0] && (bg_weapons[w].use_hint_index = G_HintStringIndex(bg_weapons[w].use_hint_string)) < 0)
			G_Error("\x15Too many different hintstring values on weapons. Max allowed is %i different strings", 32);
	G_DPrintf("----------------------\n");
}

// -- registration (configstring 8: each item's bit, 4 to a hex digit)

static int item_registered[NUM_ITEMS + 1];

void G_ClearRegisteredItems(void)
{
	memset(item_registered, 0, sizeof item_registered);
	item_registered[0] = 1;
}

int G_ItemRegistered(int index) { return item_registered[index]; }

// RegisterItem 0x200245d0: its models precached; a weapon's alt chain with it
void G_RegisterItem(int index, int dirty)
{
	if (item_registered[index])
		return;
	if (!level.initializing) {
		const char *name = bg_itemlist[index].pickup_name;
		if ((!name || !*name) && index <= bg_num_weapons)
			name = bg_weapons[index].display_name;
		if (!name || !*name)
			name = "<<unknown>>";
		Scr_Error("game tried to register the item '%s' after initialization finished\n", name);
	}
	item_registered[index] = 1;
	if (bg_itemlist[index].type == IT_WEAPON) {
		for (int w = index;;) {
			item_registered[w] = 1;
			G_ModelIndex(bg_weapons[w].world_model);
			G_ModelIndex(bg_weapons[w].projectile_model);
			w = bg_weapons[w].alt_weapon_index;
			if (!w || w == index)
				break;
		}
	} else {
		if (bg_itemlist[index].world_model)
			G_ModelIndex(bg_itemlist[index].world_model);
		if (bg_itemlist[index].model2)
			G_ModelIndex(bg_itemlist[index].model2);
	}
	if (dirty)
		level.registered_items_dirty = 1;
}

void G_SaveRegisteredItems(void) // 0x20024520
{
	char s[NUM_ITEMS / 4 + 2];
	int n = 0, bits = 0, k = 0;
	level.registered_items_dirty = 0;
	for (int i = 0; i < NUM_ITEMS; i++) {
		if (item_registered[i])
			bits += 1 << k;
		if (++k == 4) {
			s[n++] = (char)(bits > 9 ? 'a' + bits - 10 : '0' + bits);
			bits = k = 0;
		}
	}
	if (k)
		s[n++] = (char)(bits > 9 ? 'a' + bits - 10 : '0' + bits);
	s[n] = 0;
	SV_SetConfigstring(CS_ITEMS, s);
}

// -- spawning

// FinishSpawningItem 0x200241c0: down to the floor (4096 at most; a start in solid tries 15
// lower, then the item goes), turned to the slope
static void FinishSpawningItem(gentity_t *ent)
{
	if (!(ent->spawnflags & 1)) { // not suspended
		float mins[3] = {-1, -1, ent->item->type == IT_WEAPON ? -1.0f : 0.0f}, maxs[3] = {1, 1, ent->item->type == IT_WEAPON ? 1.0f : 2.0f};
		float end[3] = {ent->r.current_origin[0], ent->r.current_origin[1], ent->r.current_origin[2] - 4096.0f};
		ent->r.svflags |= SVF_CAPSULE;
		ent->s.eflags |= EF_CAPSULE;
		trace_t tr;
		SV_Trace(&tr, ent->r.current_origin, mins, maxs, end, ent->s.number, 0x411, 1, 0, NULL, 0);
		if (tr.startsolid) {
			float start[3] = {ent->r.current_origin[0], ent->r.current_origin[1], ent->r.current_origin[2] - 15.0f};
			SV_Trace(&tr, start, mins, maxs, end, ent->s.number, 0x411, 1, 0, NULL, 0);
			if (tr.startsolid) {
				G_Printf("FinishSpawningItem: %s startsolid at %s\n", SL_ConvertToString(ent->classname), vtos(ent->r.current_origin));
				G_FreeEntity(ent);
				return;
			}
		}
		G_SetOrigin(ent, tr.endpos);
		ent->s.ground_entity_num = tr.entity_num;
		if (tr.fraction < 1) {
			float angles[3];
			G_ItemLandAngles(tr.normal, ent->r.current_angles, angles);
			if (bg_itemlist[ent->s.index].type == IT_WEAPON)
				angles[2] += 90.0f;
			G_SetAngle(ent, angles);
		}
	} else
		G_SetOrigin(ent, ent->r.current_origin);
	SV_LinkEntity((sv_gentity_t *)ent);
}

static void RespawnItem(gentity_t *ent);
void Touch_Item_Auto(gentity_t *self, gentity_t *other, int touch_mode);

// 0x200241b0: a map item's use respawns it
static void Use_Item(gentity_t *ent, gentity_t *other, gentity_t *activator)
{
	(void)other, (void)activator;
	RespawnItem(ent);
}

// G_SpawnItem 0x200246e0: map items finish 200 ms later; script ones at once
void G_SpawnItem(gentity_t *ent, gitem_t *item)
{
	const char *s;
	G_SpawnString("random", "0", &s);
	ent->random = (float)atof(s);
	G_SpawnString("wait", "0", &s);
	ent->wait = (float)atof(s);
	G_RegisterItem((int)(item - bg_itemlist), 0);
	ent->item = item;
	ent->model = (uint8_t)(*item->world_model ? G_ModelIndex(item->world_model) : 0);
	if (G_SpawnString("noise", NULL, &s))
		ent->noise_index = (uint8_t)G_SoundAliasIndex(s);
	VectorSet(ent->r.mins, -1, -1, item->type == IT_WEAPON ? -1.0f : 0.0f);
	VectorSet(ent->r.maxs, 1, 1, item->type == IT_WEAPON ? 1.0f : 2.0f);
	ent->r.svflags |= SVF_CAPSULE;
	ent->s.eflags |= EF_CAPSULE;
	ent->r.contents = CONTENTS_ITEM_SPAWNED;
	ent->touch = Touch_Item_Auto;
	ent->s.etype = ET_ITEM;
	ent->s.index = (int)(item - bg_itemlist);
	G_DObjUpdate(ent);
	ent->s.client_num = ENTITYNUM_WORLD;
	ent->use = Use_Item;
	ent->flags |= FL_SUPPORTS_LINKTO;
	if (level.spawning) {
		G_SetAngle(ent, ent->r.current_angles);
		ent->nextthink = level.time + 200;
		ent->think = FinishSpawningItem;
		return;
	}
	if (!(ent->spawnflags & 1)) {
		ent->s.ground_entity_num = ENTITYNUM_NONE;
		if (item->type == IT_WEAPON)
			ent->r.current_angles[2] += 90.0f;
	}
	G_SetAngle(ent, ent->r.current_angles);
	G_SetOrigin(ent, ent->r.current_origin);
	SV_LinkEntity((sv_gentity_t *)ent);
}

// -- weapons in hand (bg_misc 0x2000f1b0..0x2000f5f0)

static int owns_weapon(const playerstate_t *ps, int w) { return ps->weapons[w >> 5] >> (w & 31) & 1; }

// BG_GetEmptySlotForWeapon 0x2000f590: a primary's free slot (1 then 2), the others' own
int BG_GetEmptySlotForWeapon(const playerstate_t *ps, int weapon)
{
	int kind = bg_weapons[weapon].weapon_slot;
	if (kind == WEAPSLOT_PRIMARY || kind == WEAPSLOT_PRIMARYB)
		return !ps->weaponslots[WEAPSLOT_PRIMARY] ? WEAPSLOT_PRIMARY : !ps->weaponslots[WEAPSLOT_PRIMARYB] ? WEAPSLOT_PRIMARYB : 0;
	if (kind >= 3 && kind <= 5 && !ps->weaponslots[kind])
		return kind;
	return 0;
}

// BG_GivePlayerWeapon 0x2000f1b0: owned (not rechambering), into a free slot of its kind, with
// its alt weapons (quirk: the alts clear the given weapon's rechamber bit again, not theirs);
// turrets and non-player weapons never
int BG_GivePlayerWeapon(playerstate_t *ps, int weapon)
{
	if (owns_weapon(ps, weapon))
		return 0;
	const weapon_info_t *w = &bg_weapons[weapon];
	if (w->weapon_class == 6 || w->weapon_class == 7)
		return 0;
	G_RegisterItem(weapon, 1);
	int word = weapon >> 5;
	uint32_t bit = 1u << (weapon & 31);
	ps->weapons[word] |= bit;
	ps->weapon_rechamber[word] &= ~bit;
	int kind = w->weapon_slot;
	if (kind == WEAPSLOT_PRIMARY || kind == WEAPSLOT_PRIMARYB) {
		if (!ps->weaponslots[WEAPSLOT_PRIMARY])
			ps->weaponslots[WEAPSLOT_PRIMARY] = (uint8_t)weapon;
		else if (!ps->weaponslots[WEAPSLOT_PRIMARYB])
			ps->weaponslots[WEAPSLOT_PRIMARYB] = (uint8_t)weapon;
	} else if (kind >= 3 && kind <= 5 && !ps->weaponslots[kind])
		ps->weaponslots[kind] = (uint8_t)weapon;
	for (int a = w->alt_weapon_index; a && !owns_weapon(ps, a); a = bg_weapons[a].alt_weapon_index) {
		G_RegisterItem(a, 1);
		ps->weapons[a >> 5] |= 1u << (a & 31);
		ps->weapon_rechamber[word] &= ~bit;
	}
	return 1;
}

// BG_TakePlayerWeapon 0x2000f300: out of its slot (a stackable one's slot goes to another owned
// weapon not in a slot), with its alt chain
int BG_TakePlayerWeapon(playerstate_t *ps, int weapon)
{
	if (!owns_weapon(ps, weapon))
		return 0;
	const weapon_info_t *w = &bg_weapons[weapon];
	int slot = BG_WeaponInSlot(ps, weapon, 1);
	if (slot) {
		int repl = 0;
		if (w->slot_stackable)
			for (int i = 1; i <= bg_num_weapons; i++)
				if (owns_weapon(ps, i) && !BG_WeaponInSlot(ps, i, 1)) {
					repl = i;
					break;
				}
		ps->weaponslots[slot] = (uint8_t)repl;
	}
	ps->weapons[weapon >> 5] &= ~(1u << (weapon & 31));
	for (int a = w->alt_weapon_index; a && owns_weapon(ps, a); a = bg_weapons[a].alt_weapon_index)
		ps->weapons[a >> 5] &= ~(1u << (a & 31));
	return 1;
}

// -- ammo (0x20022990, 0x200229f0)

// 0x20022990: the clip topped up from the pool
static void Fill_Clip(playerstate_t *ps, int weapon)
{
	if (weapon < 1 || weapon > bg_num_weapons)
		return;
	const weapon_info_t *w = &bg_weapons[weapon];
	int n = bg_ammo_clip_sizes[w->clip_index] - ps->ammoclip[w->clip_index];
	if (ps->ammo[w->ammo_index] < n)
		n = ps->ammo[w->ammo_index];
	ps->ammo[w->ammo_index] -= n;
	ps->ammoclip[w->clip_index] += n;
}

// Add_Ammo 0x200229f0: into the pool (clip-only weapons straight into the clip), capped, the shared
// cap taken off; the ammo gained
int Add_Ammo(gentity_t *ent, int weapon, int count, int fill_clip)
{
	playerstate_t *ps = &ent->client->ps.ps;
	const weapon_info_t *w = &bg_weapons[weapon];
	int ai = w->ammo_index, ci = w->clip_index;
	int old_ammo = ps->ammo[ai], old_clip = ps->ammoclip[ci];
	ps->ammo[ai] = old_ammo + count;
	if (w->clip_only)
		BG_GivePlayerWeapon(ps, weapon);
	if (fill_clip || w->clip_only) {
		Fill_Clip(ps, weapon);
		if (w->clip_only)
			ps->ammo[ai] = 0;
	}
	if (!w->clip_only && ps->ammo[ai] > bg_ammo_max[ai])
		ps->ammo[ai] = bg_ammo_max[ai];
	if (ps->ammoclip[ci] > bg_ammo_clip_sizes[ci])
		ps->ammoclip[ci] = bg_ammo_clip_sizes[ci];
	if (w->shared_ammo_cap_index >= 0) {
		int room = BG_WeaponAmmoRoom(ps, weapon);
		if (room < 0) {
			if (!w->clip_only) {
				ps->ammo[ai] += room;
				if (ps->ammo[ai] < 0)
					ps->ammo[ai] = 0;
			} else {
				ps->ammoclip[ci] += room;
				if (ps->ammoclip[ci] < 1) {
					ps->ammoclip[ci] = 0;
					BG_TakePlayerWeapon(ps, weapon);
					return 0;
				}
			}
		}
	}
	return ps->ammoclip[ci] + ps->ammo[ai] - old_clip - old_ammo;
}

#define pickup_message(other, reliable, ...) SV_SendServerCommand(&sv.clients[(other) - g_entities], reliable, __VA_ARGS__)

// Pickup_Ammo 0x20022bd0
static int Pickup_Ammo(gentity_t *ent, gentity_t *other)
{
	int n = ent->count ? ent->count : ent->item->quantity;
	if (!Add_Ammo(other, ent->item->tag, n, 0))
		return 0;
	const weapon_info_t *w = &bg_weapons[ent->item->tag];
	pickup_message(other, 0, w->clip_only ? "f \"GAME_PICKUP_CLIPONLY_AMMO\x14%s\"" : "f \"GAME_PICKUP_AMMO\x14%s\"",
				   w->display_name);
	Scr_AddEntity(other);
	Scr_NotifyNum(ent->s.number, 0, scr_const.trigger, 1);
	return 40;
}

// the ammo a weapon item holds when the map gives none: dropAmmoMin..Max, else a random part of a clip
static int roll_drop_ammo(const weapon_info_t *w)
{
	int hi = w->drop_ammo_max, lo = w->drop_ammo_min;
	if (hi < lo)
		hi ^= lo, lo ^= hi, hi ^= lo;
	int n;
	if (!hi && !lo) {
		int clip = bg_ammo_clip_sizes[w->clip_index];
		float f = (float)(((double)G_Rand() * (1.0f / 32768) + 1.0f) * (clip - 1) * 0.5f);
		return G_RoundBias(f, 9.313225746154785e-10) + 1;
	}
	if (hi < 0)
		return 0;
	n = hi != lo ? G_Rand() % (hi - lo) + lo : lo;
	return n < 1 ? 0 : n;
}

gentity_t *Drop_Weapon(gentity_t *ent, int weapon, const char *tag);

// Pickup_Weapon 0x20022cb0: a new weapon goes into a free slot or replaces the held one's kind
// (the old one dropped where the pickup lay); an owned one only gives ammo (EV_AMMO_PICKUP),
// staying with what's left while g_weaponAmmoPools
static int Pickup_Weapon(gentity_t *ent, gentity_t *other, int *event, int touch_mode)
{
	int weapon = ent->item->tag;
	const weapon_info_t *w = &bg_weapons[weapon];
	gentity_t *dropped = NULL;
	int ammo, clip;
	if (ent->count < 0)
		ammo = 0;
	else {
		if (!ent->count)
			ent->count = roll_drop_ammo(w);
		if (ent->count > bg_ammo_max[w->ammo_index])
			ent->count = bg_ammo_max[w->ammo_index];
		ammo = ent->count;
	}
	if (ent->clip_count < 0)
		clip = 0;
	else {
		if (!ent->clip_count) {
			if (ent->count < 0)
				ent->clip_count = 0;
			else {
				int cs = bg_ammo_clip_sizes[w->clip_index];
				ent->clip_count = ent->count < cs ? ent->count : cs;
				ammo = ent->count - ent->clip_count;
				ent->count = ammo;
			}
		}
		if (ent->clip_count > bg_ammo_clip_sizes[w->clip_index])
			ent->clip_count = bg_ammo_clip_sizes[w->clip_index];
		clip = ent->clip_count;
	}
	playerstate_t *ps = &other->client->ps.ps;
	if (!owns_weapon(ps, weapon)) {
		int cur = ps->weapon;
		if (cur) {
			if (!owns_weapon(ps, cur))
				return 0;
			if (!BG_WeaponInSlot(ps, cur, 1) && !BG_GetStackSlotForWeapon(ps, cur, bg_weapons[cur].weapon_slot) &&
			    !BG_GetEmptySlotForWeapon(ps, weapon)) {
				G_DPrintf("WARNING: cannot swap out a debug weapon (can result from too many weapons given to the player)\n");
				return 0;
			}
		}
		if (!BG_GetEmptySlotForWeapon(ps, weapon)) {
			cur = ps->weapon;
			int cur_kind = bg_weapons[cur].weapon_slot;
			if (!BG_GetStackSlotForWeapon(ps, weapon, cur_kind)) {
				int kind = w->weapon_slot;
				if (kind == cur_kind)
					dropped = Drop_Weapon(other, cur, NULL);
				else if (kind != 3 && kind != 4 && kind != 5) {
					// the DLL tests the new weapon's own ammo for both primary slots (quirk)
					if (ps->ammo[w->ammo_index] || ps->ammoclip[w->clip_index]) {
						pickup_message(other, 0, "f \"GAME_CANT_GET_PRIMARY_WEAP_MESSAGE\"");
						return 0;
					}
					dropped = Drop_Weapon(other, ps->weaponslots[WEAPSLOT_PRIMARY], NULL);
				} else
					dropped = Drop_Weapon(other, ps->weaponslots[kind], NULL);
				if (!dropped)
					return 0;
				G_SetOrigin(dropped, ent->r.current_origin);
				G_SetAngle(dropped, ent->r.current_angles);
				SV_LinkEntity((sv_gentity_t *)dropped);
			}
		}
		BG_GivePlayerWeapon(ps, weapon);
		if (!touch_mode)
			pickup_message(other, 1, "a %i", weapon);
		if (clip >= 0) {
			int cs = bg_ammo_clip_sizes[w->clip_index];
			if (cs < clip)
				ammo += clip - cs, clip = cs;
			ps->ammoclip[w->clip_index] = clip;
		}
		Add_Ammo(other, weapon, ammo, clip == -1);
		if (dropped)
			Scr_AddEntity(dropped);
		else
			Scr_AddUndefined();
	} else {
		*event = EV_AMMO_PICKUP;
		int got = Add_Ammo(other, weapon, ammo + clip, 0);
		if (got)
			pickup_message(other, 0,
				       w->clip_only ? "f \"GAME_PICKUP_CLIPONLY_AMMO\x14%s\"" : "f \"GAME_PICKUP_AMMO\x14%s\"",
				       w->display_name);
		if (got != ammo + clip) {
			int left = ent->count - got;
			ent->count = left;
			if (left < 1) {
				int c = ent->clip_count;
				ent->clip_count = c + left;
				ent->count = -1;
				if (c + left < 1)
					ent->clip_count = -1;
			}
			if ((ent->count > 0 || ent->clip_count > 0) && g_weaponAmmoPools.integer)
				return 0;
		}
		Scr_AddUndefined();
	}
	Scr_AddEntity(other);
	Scr_NotifyNum(ent->s.number, 0, scr_const.trigger, 2);
	return ent->spawnflags & 8 ? g_weaponrespawn.integer : -1;
}

// Pickup_Health 0x20023280: quantity percent of the max health (5 and 100: up to twice it),
// rounded to whole percents
static int Pickup_Health(gentity_t *ent, gentity_t *other)
{
	int max = other->client->ps.ps.stats[STAT_MAX_HEALTH], q = ent->item->quantity;
	int cap = q == 5 || q == 100 ? max * 2 : max;
	int amount = ent->count ? ent->count : q;
	int old = other->health;
	other->health = old - (int)((double)max * amount * -0.01f);
	if (other->health > cap)
		other->health = cap;
	else {
		int p_new = (int)((double)(other->health * 100) / max);
		p_new = p_new < 1 ? 1 : p_new > 100 ? 100 : p_new;
		int p_old = (int)((double)(old * 100) / max);
		if (p_old < 1)
			p_old = 1;
		p_old += amount;
		if (p_old > 100)
			p_old = 100;
		if (p_new != p_old)
			other->health = max * p_old / 100;
	}
	other->client->ps.ps.stats[STAT_HEALTH] = other->health;
	pickup_message(other, 0, "f \"GAME_PICKUP_HEALTH\x15%i\"", amount);
	Scr_AddEntity(other);
	Scr_NotifyNum(ent->s.number, 0, scr_const.trigger, 1);
	return -1;
}

// RespawnItem 0x20023400: one of its team at random, back and visible
static void RespawnItem(gentity_t *ent)
{
	if (ent->team) {
		if (!ent->teammaster)
			G_Error("RespawnItem: bad teammaster");
		gentity_t *m = ent->teammaster;
		int n = 0;
		for (gentity_t *e = m; e; e = e->teamchain)
			n++;
		for (int k = G_Rand() % n; k > 0; k--)
			m = m->teamchain;
		ent = m;
	}
	ent->r.contents = CONTENTS_ITEM_RESPAWNED;
	ent->flags &= ~FL_NOCLIENT;
	ent->r.svflags &= ~SVF_NOCLIENT;
	SV_LinkEntity((sv_gentity_t *)ent);
	G_AddEvent(ent, EV_ITEM_RESPAWN, 0);
	ent->nextthink = 0;
}

// Touch_Item 0x200234d0 (Touch_Item_Auto 0x200234b0 arms it): a living player that may take it;
// refusals explain themselves (only on touch, not to the dropper); the pickup event (quiet with
// the item's noise), then gone: for good (wait -1), until its respawn, or freed (dropped items)
void Touch_Item(gentity_t *ent, gentity_t *other, int touch_mode)
{
	int event = EV_ITEM_PICKUP;
	if (!ent->active)
		return;
	ent->active = 0;
	if (!other->client || other->health < 1)
		return;
	if (!BG_CanItemBeGrabbed(&ent->s, &other->client->ps.ps, touch_mode)) {
		if (touch_mode || ent->s.client_num == other->s.number || ent->item->type != IT_WEAPON)
			return;
		int weapon = ent->item->tag;
		if (owns_weapon(&other->client->ps.ps, weapon)) {
			pickup_message(other, 0, "f \"GAME_PICKUP_CANTCARRYMOREAMMO\x14%s\"", bg_weapons[weapon].display_name);
			return;
		}
		static const char *const msgs[6] = {NULL, "f \"GAME_CANT_GET_PRIMARY_WEAP_MESSAGE\"",
			"f \"GAME_CANT_GET_PRIMARY_WEAP_MESSAGE\"", "f \"GAME_CANT_GET_PISTOL_WEAP_MESSAGE\"",
			"f \"GAME_CANT_GET_GRENADE_WEAP_MESSAGE\"", "f \"GAME_CANT_GET_SMOKER_WEAP_MESSAGE\""};
		int kind = bg_weapons[weapon].weapon_slot;
		if (kind >= 1 && kind <= 5)
			pickup_message(other, 0, "%s", msgs[kind]);
		return;
	}
	if (ent->item->type == IT_WEAPON)
		G_LogPrintf("Weapon: %i %s\n", other->s.number, bg_weapons[ent->item->tag].name);
	else
		G_LogPrintf("Item: %i %s\n", other->s.number, ent->item->classname);
	int respawn;
	switch (ent->item->type) {
	case IT_WEAPON:
		respawn = Pickup_Weapon(ent, other, &event, touch_mode);
		break;
	case IT_AMMO:
		respawn = Pickup_Ammo(ent, other);
		break;
	case IT_HEALTH:
		respawn = Pickup_Health(ent, other);
		break;
	default:
		return;
	}
	if (!respawn)
		return;
	if (ent->noise_index) {
		event = EV_ITEM_PICKUP_QUIET;
		G_AddEvent(other, EV_SOUND_ALIAS, ent->noise_index);
	}
	if (other->client->sess.predict_item_pickup)
		G_AddPredictableEvent(other, event, ent->s.index);
	else
		G_AddEvent(other, event, ent->s.index);
	if (ent->wait == -1) {
		ent->flags |= FL_NOCLIENT;
		ent->s.eflags |= EF_NODRAW;
		ent->r.contents = 0;
		ent->unlink_after_event = 1;
		return;
	}
	if (ent->wait != 0)
		respawn = (int)ent->wait;
	if (ent->random != 0) {
		respawn += (int)(((double)G_Rand() * (1.0f / 32768) * 2 - 1.0f) * ent->random);
		if (respawn < 1)
			respawn = 1;
	}
	if (ent->flags & FL_DROPPED_ITEM)
		ent->free_after_event = 1;
	ent->r.svflags |= SVF_NOCLIENT;
	ent->flags |= FL_NOCLIENT;
	ent->r.contents = 0;
	if (respawn < 1)
		ent->nextthink = 0, ent->think = NULL;
	else
		ent->nextthink = respawn * 1000 + level.time, ent->think = RespawnItem;
	if (ent->flags & FL_DROPPED_ITEM)
		ent->think = G_FreeEntity, ent->nextthink = level.time + 100;
	SV_LinkEntity((sv_gentity_t *)ent);
}

void Touch_Item_Auto(gentity_t *self, gentity_t *other, int touch_mode)
{
	self->active = 1;
	Touch_Item(self, other, touch_mode);
}

// 0x20023890: a slot among the 32 dropped items: a free one, one whose item is gone, else the
// one farthest from intermission players (quirk: pm_type 5 only, so in play the first) is freed
static int G_DroppedItemSlot(void)
{
	float best = 0;
	int pick = 0;
	for (int i = 0; i < 32; i++) {
		int n = level.dropped_items[i];
		if (!n)
			return i;
		if (!g_entities[n].inuse) {
			level.dropped_items[i] = 0;
			return i;
		}
		float nearest = 99999.0f;
		for (int c = 0; c < level.maxclients; c++) {
			const gclient_t *cl = &level.clients[c];
			if (cl->sess.connected != CON_CONNECTED || cl->ps.ps.pm_type != PM_INTERMISSION)
				continue;
			const float *a = g_entities[n].r.current_origin, *b = cl->ps.ps.origin;
			double dx = (double)a[0] - b[0], dy = (double)a[1] - b[1], dz = (double)a[2] - b[2];
			float d = (float)sqrt((dx * dx + dy * dy) + dz * dz);
			if (d < nearest)
				nearest = d;
		}
		if (best < nearest)
			best = nearest, pick = i;
	}
	gentity_t *old = &g_entities[level.dropped_items[pick]];
	old->think = G_FreeEntity;
	old->nextthink = level.time + 1;
	return pick;
}

static void DroppedItemClearOwner(gentity_t *self) { self->s.client_num = ENTITYNUM_WORLD; } // 0x20023a10

// LaunchItem 0x20023a20: a falling item from origin; its dropper can't take it for a second
static gentity_t *LaunchItem(gitem_t *item, const float origin[3], const float velocity[3], int owner)
{
	G_RegisterItem((int)(item - bg_itemlist), 1);
	gentity_t *e = G_Spawn();
	level.dropped_items[G_DroppedItemSlot()] = e->s.number;
	e->s.etype = ET_ITEM;
	e->s.index = (int)(item - bg_itemlist);
	Scr_SetString(&e->classname, 0);
	e->classname = SL_GetString(item->classname, 0);
	e->item = item;
	VectorSet(e->r.mins, -1, -1, item->type == IT_WEAPON ? -1.0f : 0.0f);
	VectorSet(e->r.maxs, 1, 1, item->type == IT_WEAPON ? 1.0f : 2.0f);
	e->r.svflags |= SVF_CAPSULE;
	e->s.eflags |= EF_CAPSULE;
	e->r.contents = CONTENTS_ITEM_SPAWNED;
	e->clipmask = 0x81;
	e->s.client_num = owner;
	e->model = (uint8_t)(*item->world_model ? G_ModelIndex(item->world_model) : 0);
	G_DObjUpdate(e);
	e->touch = Touch_Item_Auto;
	G_SetOrigin(e, origin);
	e->s.pos.type = TR_GRAVITY;
	e->s.pos.time = level.time;
	VectorCopy(velocity, e->s.pos.delta);
	e->think = DroppedItemClearOwner;
	e->nextthink = level.time + 1000;
	e->flags = FL_DROPPED_ITEM;
	SV_LinkEntity((sv_gentity_t *)e);
	return e;
}

// Drop_Item 0x20023c10: tossed 150 along the yaw (+ angle), 200 +-50 up, from the box's middle
gentity_t *Drop_Item(gentity_t *ent, gitem_t *item, float angle, int no_velocity)
{
	float yaw = ent->r.current_angles[1] + angle, v[3];
	if (no_velocity)
		VectorClear(v);
	else {
		float a = yaw * DEG2RAD_F, cy = (float)cos(a), sy = (float)sin(a);
		float f[3] = {1.0f * cy, 1.0f * sy, -0.0f}; // pitch 0: cos 1, sin 0
		for (int i = 0; i < 3; i++)
			v[i] = f[i] * 150.0f;
		float r = (float)G_Rand();
		v[2] = (float)(((double)r / 32768.0f * 2 - 1.0f) * 50.0f + v[2] + 200.0f);
	}
	float o[3] = {ent->r.current_origin[0], ent->r.current_origin[1],
		      (float)(((double)ent->r.maxs[2] - ent->r.mins[2]) * 0.5f + ent->r.current_origin[2])};
	return LaunchItem(item, o, v, ent->s.number);
}

// Drop_Weapon 0x20023d80: the held ammo goes with it (a clip-only weapon with an empty clip is just
// taken); a non-player's rolls dropAmmoMin..Max; thrown from tag (EV_DROPWEAPON: tag_weapon_right)
gentity_t *Drop_Weapon(gentity_t *ent, int weapon, const char *tag)
{
	playerstate_t *ps = ent->client ? &ent->client->ps.ps : NULL;
	if (ps && !owns_weapon(ps, weapon)) {
		BG_TakePlayerWeapon(ps, weapon);
		return NULL;
	}
	const weapon_info_t *w = &bg_weapons[weapon];
	if (w->clip_only && !ps->ammoclip[w->clip_index]) {
		BG_TakePlayerWeapon(ps, weapon);
		return NULL;
	}
	gentity_t *e = Drop_Item(ent, &bg_itemlist[weapon], 0, 0);
	int ammo, clip;
	if (ps) {
		ammo = ps->ammo[w->ammo_index];
		ps->ammo[w->ammo_index] = 0;
		clip = ps->ammoclip[w->clip_index];
		ps->ammoclip[w->clip_index] = 0;
		BG_TakePlayerWeapon(ps, weapon);
	} else {
		int hi = w->drop_ammo_max, lo = w->drop_ammo_min, n;
		if (hi < lo)
			hi ^= lo, lo ^= hi, hi ^= lo;
		if (!hi && !lo) {
			int cs = bg_ammo_clip_sizes[w->clip_index];
			float f = (float)(((double)G_Rand() * (1.0f / 32768) + 1.0f) * (cs - 1) * 0.5f);
			n = G_RoundBias(f, 9.313225746154785e-10) + 1;
			float g = (float)(((double)G_Rand() * (1.0f / 32768) * 0.5f + 0.25f) * n);
			clip = G_RoundBias(g, 9.313225746154785e-10);
			ammo = n - clip;
		} else if (hi < 0)
			ammo = clip = 0;
		else {
			n = hi != lo ? G_Rand() % (hi - lo) + lo : lo;
			if (n < 1)
				ammo = clip = 0;
			else {
				int cs = bg_ammo_clip_sizes[w->clip_index];
				clip = cs ? G_Rand() % cs : 0;
				if (n <= clip)
					ammo = 0, clip = n;
				else
					ammo = n - clip;
			}
		}
	}
	e->count = ammo ? ammo : -1;
	e->clip_count = clip ? clip : -1;
	if (!tag)
		return e;
	float hand[3];
	if (G_DObjGetWorldTagPos(ent, tag, hand)) {
		float c[3];
		c[0] = (float)(((double)ent->r.maxs[0] + ent->r.mins[0]) * 0.5f) + ent->r.current_origin[0];
		c[1] = (float)(((double)ent->r.maxs[1] + ent->r.mins[1]) * 0.5f + ent->r.current_origin[1]);
		c[2] = (float)(ent->r.maxs[2] + ent->r.mins[2]) * 0.5f + ent->r.current_origin[2];
		trace_t tr;
		SV_Trace(&tr, c, e->r.mins, e->r.maxs, hand, ent->s.number, 0x411, 1, 0, NULL, 0);
		VectorCopy(tr.endpos, e->s.pos.base);
		VectorCopy(tr.endpos, e->r.current_origin);
		e->s.pos.time = level.time;
	}
	G_SetAngle(e, ent->r.current_angles);
	float s0 = (float)(((double)G_Rand() * (1.0f / 32768) * 2 - 1.0f) * 50.0f);
	float s1 = (float)(((double)G_Rand() * (1.0f / 32768) * 2 - 1.0f) * 40.0f);
	int r2 = G_Rand();
	e->s.apos.type = TR_LINEAR;
	e->s.apos.time = level.time;
	e->s.apos.delta[0] = s0, e->s.apos.delta[1] = s1;
	e->s.apos.delta[2] = (float)(((double)r2 * (1.0f / 32768) * 2 - 1.0f) * 60.0f);
	return e;
}


// G_ItemLandAngles (FinishSpawningItem 0x200241c0, G_BounceItem): the facing kept, the item laid
// onto the surface: left = normal x forward, forward = left x normal
void G_ItemLandAngles(const float normal[3], const float angles[3], float out[3])
{
	float f[3], axis[3][3];
	BG_AngleVectors(angles, f, NULL, NULL);
	const float *n = normal;
	float *l = axis[1], *nf = axis[0];
	l[0] = (float)((double)f[2] * n[1] - (double)f[1] * n[2]);
	l[1] = (float)((double)f[0] * n[2] - (double)f[2] * n[0]);
	l[2] = (float)((double)f[1] * n[0] - (double)f[0] * n[1]);
	nf[0] = (float)((double)l[1] * n[2] - (double)l[2] * n[1]);
	nf[1] = (float)((double)l[2] * n[0] - (double)l[0] * n[2]);
	nf[2] = (float)((double)l[0] * n[1] - (double)l[1] * n[0]);
	VectorCopy(n, axis[2]);
	G_AxisToAngles((const float(*)[3])axis, out);
}

// G_BounceItem 0x200249e0: reflected, x physics_bounce; resting on a floor below 40 up (lifted
// 0.5..1, laid on it, weapons on their side); stuck in solid: dropped 128 straight down
static void G_BounceItem(gentity_t *ent, trace_t *tr)
{
	float dt = (float)(level.time - level.previous_time), vel[3];
	BG_EvaluateTrajectoryDelta(&ent->s.pos, level.previous_time + (int)((double)dt * tr->fraction), vel);
	const float *n = tr->normal;
	float dot = (float)(((double)vel[0] * n[0] + (double)vel[2] * n[2]) + (double)vel[1] * n[1]);
	float k = dot * -2.0f;
	float *d = ent->s.pos.delta;
	for (int i = 0; i < 3; i++)
		d[i] = (float)((double)k * n[i] + vel[i]);
	for (int i = 0; i < 3; i++)
		d[i] = d[i] * ent->physics_bounce;
	if (tr->startsolid) {
		float down[3] = {ent->r.current_origin[0], ent->r.current_origin[1], ent->r.current_origin[2] - 128.0f};
		VectorClear(d);
		SV_Trace(tr, ent->r.current_origin, ent->r.mins, ent->r.maxs, down, ent->s.number, 0x411,
			 (ent->s.eflags & EF_CAPSULE) != 0, 0, NULL, 0);
	}
	if (n[2] > 0 && d[2] < 40.0f) {
		float r = (float)G_Rand();
		float lift = (float)(((double)r / 32768.0f + 1.0f) * 0.5f);
		tr->endpos[2] = lift + tr->endpos[2];
		G_SetOrigin(ent, tr->endpos);
		ent->s.ground_entity_num = tr->entity_num;
		float angles[3];
		G_ItemLandAngles(tr->normal, ent->r.current_angles, angles);
		if (bg_itemlist[ent->s.index].type == IT_WEAPON)
			angles[2] += 90.0f;
		G_SetAngle(ent, angles);
		SV_LinkEntity((sv_gentity_t *)ent);
		return;
	}
	for (int i = 0; i < 3; i++)
		ent->r.current_origin[i] = ent->r.current_origin[i] + n[i];
	VectorCopy(ent->r.current_origin, ent->s.pos.base);
	ent->s.pos.time = level.time;
}

// G_RunItem 0x20024db0: falling without ground; the step (a capsule with EF_CAPSULE), the think,
// then the bounce (gone in CONTENTS_NODROP)
void G_RunItem(gentity_t *ent)
{
	if (ent->s.ground_entity_num == ENTITYNUM_NONE && ent->s.pos.type != TR_GRAVITY) {
		ent->s.pos.type = TR_GRAVITY;
		ent->s.pos.time = level.time;
	}
	if (ent->s.pos.type == TR_STATIONARY || ent->s.pos.type == TR_STATIONARY_8) {
		if (ent->nextthink > 0 && ent->nextthink <= level.time) {
			ent->nextthink = 0;
			if (!ent->think)
				G_Error("NULL ent->think");
			ent->think(ent);
		}
		return;
	}
	float origin[3];
	BG_EvaluateTrajectory(&ent->s.pos, level.time, origin);
	int mask = ent->clipmask ? ent->clipmask : 0x491;
	trace_t tr;
	SV_Trace(&tr, ent->r.current_origin, ent->r.mins, ent->r.maxs, origin, ent->r.owner_num, mask,
		 (ent->s.eflags & EF_CAPSULE) != 0, 0, NULL, 0);
	VectorCopy(tr.endpos, ent->r.current_origin);
	if (tr.startsolid)
		tr.fraction = 0;
	SV_LinkEntity((sv_gentity_t *)ent);
	G_RunThink(ent);
	if (!ent->inuse || tr.fraction == 1)
		return;
	if (SV_PointContents(ent->r.current_origin, -1, CONTENTS_NODROP)) {
		G_FreeEntity(ent);
		return;
	}
	G_BounceItem(ent, &tr);
}
