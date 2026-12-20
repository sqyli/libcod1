# Patch differences that matter for the code

Targets: **MP 1.1** (`COD MP 1.1 build win-x86 Oct 8 2003`, net-compatible with stock 1.1 servers and clients) and **SP 1.3** (`COD 1.3 build win-x86 Mar 2 2004`, the last SP patch). Patches 1.4/1.5 were MP-only. Source: `Docs/readme_patch_1.5.rtf` in the 1.5 install (cumulative 1.2–1.5 notes), summarised here. 1.1 is the base for MP.

Engine code is shared, so wherever these differ the engine needs a per-target switch. Gameplay that lives in `.gsc` scripts or in game data (weapon files, hitboxes in models) comes with the pk3s and needs no code.

## Behaviour changes in engine/DLL code (check against the binaries)
| Patch | Change | Affects |
|---|---|---|
| 1.2 | Landing after a jump briefly reduces speed (anti bunny-hop) | pmove. MP 1.1 lacks it; SP 1.3 has it (shared bg code) |
| 1.2 | Grenade count by weapon class (sniper 1, bolt 3, other 2) | probably gsc; verify |
| 1.2 | Server info screen on connect, Allow Downloading, `scr_*` cvars, ban.txt, GUIDs in logs | MP client/server, not in 1.1 |
| 1.2 | Timedemo writes per-frame .csv | client |
| 1.2 | Script commands precacheTurret, spawnTurret, enableWeapon/disableWeapon (MP) | MP script VM builtins |
| 1.3 | Fixed: prone+lean seeing around corners, prone/jump spam movement exploit, skipped reload anims, PPSh/Sten ADS bullet path, sniper sway on high ping, climbing a ladder right after landing | pmove / bg weapons: present in SP 1.3, absent in MP 1.1 |
| 1.3 | ATI water render fix, "Pak Sum / Name Mismatch" with many paks (also SP) | renderer, filesystem |
| 1.3 | Max exec'd cfg 64K (was 16K) | qcommon |
| 1.3 | EAX 3 support | audio (EaxMan.dll; we don't need EAX) |
| 1.3 | screenshot/record no longer overwrite files | client |
| 1.4 | PunkBuster, mp_stalingrad | MP only, not in 1.1 |
| 1.5 | mp_tigertown, scripting/mod commands, HTTP redirect for downloads | MP only, not in 1.1 |

## Server hardening in libcod1_ded (2026-11-29; 1.1 clients unaffected)
Checks: tests/sv_pure.sh (downloads), tests/sv_hardening.sh.
- Downloads: only a pak the server loaded, by its "<game>/<name>.pk3" (sv_referencedPakNames), read from where it was loaded. The original opened any name under fs_homepath/fs_basepath: "main/config_mp.cfg" (rcon_password) or "../" paths went to whoever asked.
- Rate limits on connectionless packets: getinfo/getstatus/getchallenge/connect and rcon at most 10 a second per address, then 100 a second (queries) / 10 a second (rcon) overall; loopback never. The original answered every packet (an amplifier for spoofed floods) and took one rcon every 500 ms from anyone (a spammer locked the admin out).
- Player names and chat lose control bytes (0x14-0x16: the localization markers clients expand, so players could inject keys and inflate lines). The Q3 "msgboom" form (a server command over 1022 bytes) can't happen: reliable commands are cut at 1023 as in the original.
- Not taken: unpure joins (sv_pure 0 does that), dead chat and spectator noclip (gameplay options), GSC extensions (a separate job).

## QoL that doesn't break 1.1 compatibility (MP)
Client-only: widescreen/Hor+ FOV, HUD aspect, raw mouse input, fps cap/frame pacing, borderless/fullscreen, audio backend, renderer, server browser master list. Avoid anything that changes the network protocol, usercmd timing semantics or pmove results, because the server's simulation must match the client's prediction.

## Backport candidates for MP 1.1 (client-side, no pmove change)
From the 1.2-1.5 notes, sorted by where the fix lives. "1.5 bin" = read the fix in the 1.5 install's
CoDMP.exe / Main/*_mp_x86.dll before copying it. Targets: libcod1, and the loader (src/patches.c) where it's cheap.

**Client-only, safe** (engine/cgame/ui; a stock 1.1 server can't tell):
| Patch | Fix | Where | Notes |
|---|---|---|---|
| 1.3 | Server list: ties sorted by ping; servers listed with ping "1"; incomplete list; slow update | ui_servers / LAN | done: sort (1.5 0x419c00), system clock pings. Incomplete list = 1.5's 20000 global slots (1.1: 2048 + 2048 spare): not needed today, would change servercache.dat |
| 1.4 | servercache.dat corruption; server count fluctuating | ui_servers | done: the load checks sizes/counts (1.5 0x419000 does the same, ours did already); the save goes through a temp file + rename. The count fluctuation: no cause found in 1.5 |
| 1.2 | Password icon in the browser; pure/ff/killcam/modded/dedicated filters | UI | not applicable: 1.1 servers' infoResponse has none of those keys (cod_lnxded: pswrd/game only); the 1.5 browser is a redesign (hardware/PB/mod columns) |
| 1.3 | Scoreboard: own ping showed the followed player's ping while spectating | game (server): 1.5's 0x2001e930 asks the engine for the ping | server-side, for our server |
| 1.3 | Freelook from a followed player no longer capped to the ladder arc | cgame view | excluded: the ladder yaw clamp is in pmove (PM_UpdateViewAngles), the server runs it too |
| 1.3 | Sniper scope sway wrong on high ping | cgame view | not found: the view kick frame (1.1 0x300328b0 = 1.5 0x30034020) and CL_FinishMove are identical; 1.2+ adds a random ADS aim error (adsViewErrorMin/Max, 1.5 0x3002ade0), a new weapon field 1.1 files lack |
| 1.3 | Empty-weapon click heard map-wide | pak9 iw_sound2.csv: player_out_of_ammo local -> auto | done (snd.c, after the alias load) |
| 1.2 | Reload anim playing after respawn; gun not in the right hand after dying while reloading; MG42 view issues | cgame | done: the view weapon drops the last life's clip at a respawn (a weapAnim carried over stays seen), gun hand (b206c39); MG42 view data is server-side |
| 1.2 | Kar98 ADS position | weapon file (view offset) | not applicable: new view anims (viewmodel_kar98mp_*) only in 1.2's pak8; the other weapon file changes are gameplay (the server reads them too) |
| 1.2 | Compass: friendlies drawn over objectives | pak8 hud.menu item order | done (ui_menu.c menu_patches) |
| 1.2 | Popups (password, server info, favorite) reopened joinserver on close (its onOpen refreshed the list) | pak8 menus | done (menu_patches) |
| 1.2 | Scoreboard scrollable at the end of a map | cgame/ui | done (d39de05) |
| 1.2 | Ambient sounds carried into the next map's load; 1.5: `updatescreen` kills the ambient | sound | done (d39de05) |
| 1.2 | Trees vanishing when many effects go off | renderer | not in ours: static models have their own list (r.statics), effects can't push them out |
| 1.3 | screenshot/screenshotJPEG/record don't overwrite files | client | screenshots done as 1.1 (numbered ones never overwrite: the scan skips existing files; a named one overwrites, as in 1.1 and the 1.5 binary's same code); record: with demos |
| 1.3 | exec'd cfg limit 64K (was 16K) | cmd | ours: 128K buffer already |
| 1.3 | "Pak Sum / Name Mismatch" with many paks | files | done: systeminfo values read up to BIG_INFO_STRING (1.1: 1024 cut sv_referencedPakNames) |
| 1.3 | CD key not shown in the options menu | UI | with the CD key menu (STATUS: menus) |
| 1.2 | Server info screen on connect; timedemo .csv; Allow Downloading option | client | Allow Downloading done (menu_patches, plain text: 1.1 lacks MENU_ALLOW_DOWNLOAD); the rest are 1.2 features |
| 1.2 | No music in the MP menus (main.menu's play "music_mainmenu" commented out) | pak8 main.menu | not applied: taste, not a bug |
| 1.5 | jumptodemoend | demo playback | no demos in libcod1 yet |
| ext | HTTP downloads: modded servers put sv_wwwBaseURL in systeminfo; the client fetches <url>/<pak> (cl_wwwDownload), UDP otherwise | cl_main downloads | done: engine/http.c (libcurl via SDL_LoadObject, http/https only), UDP fallback when it fails or libcurl is missing; no "download" sent alongside (sending it makes such servers stream UDP too) |

Our own client-only quirk fixes (docs/quirks.md): asphalt surfaces silent ("asphault" aliases), MP loadspec names
never matching, per-server download folder, non-ASCII in the tokenizer and kill feed ("^/"), kill feed cut at
con_linewidth, scoreboard drawn twice, unused whizby, slider clicks below the minimum, Con_Top.

**Not client-only: excluded** (needs the server too, or prediction breaks):
pmove: landing slowdown (1.2), strafing off a ladder re-grabbing it (1.2), prone+lean, prone/jump spam, ladder
right after landing (1.3), S&D lean while planting (1.4). Weapon state (PM_Weapon, predicted): skipped reload
anims (1.3). Server/gsc (for our own server later, as options): PPSh/Sten ADS bullet path, hitboxes, grenade
counts, S&D/BEL/HQ fixes, votes, bans, timeouts, private clients, HTTP redirect, minefields, grenades on movers.
Anti-cheat cvars (cl_timenudge removed, r_colormiplevels/r_intensity cheat-protected): only with server-side checks.

## Paks per version (compared 2026-10-25: the 1.1 install against the 1.5 one)
The patches are additive: each adds paks that override earlier files by name (the search order puts later
names first). Byte-identical in both installs: pak1-pak6, localized_english_pak0/pak1. pak0 differs only
by 12 entries: 1.5's pak0 is 1.1's without textures/_development/ (11 test textures + the folder), so
the two pak0 files have different checksums (a pure 1.5 server expects its own pak0).
Added by the patches (1.5 install): pak8, pak9, paka, pakb (most likely one per patch 1.2-1.5),
localized_english_pak2/3/5 (localized strings, default_mp.cfg). They replace the three module DLLs (cgame,
game, ui), mp/playeranim.script, weapon files (pak8 25, pak9 9), character models, map scripts, ui_mp
menus and server_*.cfg, and add maps (mp_stalingrad, mp_tigertown and others), levelshots, xanims, sounds.
So a 1.2+ server's gameplay data (weapon timings, anim script) differs from 1.1's and comes with these
paks. (zzzzz_cod1_modes.pk3 in both installs isn't stock.)
