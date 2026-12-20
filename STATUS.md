# Status

What is left to do. How each part was matched to the original, and what was done when:
`docs/engine-notes.md` (also: what differs from the original on purpose). Reproduced bugs and
oddities: `docs/quirks.md`. Last updated 2026-12-20; every "later" or "to verify" goes here at once.

## State
- Phase 1, the loader (`build/libcod1-loader`): done. The original MP 1.1 and SP 1.3 run natively
  through our Win32 layer.
- Phase 2, our engine: MP 1.1 complete, client and server (`libcod1`, `libcod1_ded`), Linux and
  Windows, drop-in builds (`make linux`, `make win`; 1.1 and 1.5 installs). Every part checked
  against the original (`make conformance`). MP only for now; SP waits.

## To do
1. Windows: a run on real Windows (only Wine so far); D3D12 (DXIL shaders) so Windows doesn't need Vulkan.
2. To confirm in play:
   - no more hitches (log flushes, in_keydebug/cl_netdebug), load times (mp_harbor ~200 ms now;
     before: 2345 ms on mp_stalingrad), a new player no longer stalling the game;
   - ground layers/decals through walls on NVIDIA (depth pull instead of depth bias);
   - the view after a server switch; the download rate boost (90000 during UDP downloads).
3. Open bugs:
   - Disconnecting from our own listen server: a gray band over the main menu's top 320 px.
   - Server browser ping: ours 12 vs the original's 1 on a local server (how ours times getinfo).
   - The gun ~0.6 deg right of the original's at rest (engine-notes "The gun offset").
   - shot0000.jpg (a loading screen with garbled glyphs, 2026-11-29): which client unknown.
   - Reload: no partial reload seen in play (M1 Garand and Lee-Enfield never do in stock files): which weapon?
   - Flaky tests: sv_killcam (timing), bots.sh "100+ prediction checks" at SECS=60, net_live once after make test.
4. Not mirrored yet from the original:
   - cgame snapshots: the immediate transition on a map restart (snapshot flags bit 4), cg.time
     raised to the shown snapshot's time (0x3003043d).
   - Sun: its sprite, r_fastsky's sun-only sky, players/models hiding it. Subtitles: when the HUD draws window 3.
   - The authorize server (getchallenge answered at once); g_debugLocDamage's boxes.
   - RotU's `patch` map: lightmap-0-of-none surfaces (ours vertex lit).
5. Unchecked against the original:
   - bg_ladder_yawcap and the foliage sounds (server-tunable movement); bots.sh replays off by
     0.001..0.04 next to other players (alone: bit-exact).
   - Test clients alone on a server: first frames after spawn (SV_BotFrame 0x45b030 timing).
   - GSC getentarray with an unsupported key ("potential infinite loop" 117x vs 2x); sv_min/maxPing;
     the original client's cp on our pure server across a map change; a test client after a map
     change; svFlags 4 and static model traces (0x482dc0, 0x41fe00).
   - Paths no stock content uses: sound blend entities, view-model notetrack sounds, cube maps
     outside water, perLight bump, other NV combiners, one turb per bundle.
6. Ideas, to discuss:
   - GSC extensions for mods; a server-side anti-cheat (wallhack/aimbot checks).
   - Faster UDP downloads from our server on a LAN (today ~40 KB/s: 1 block per snapshot); a
     built-in HTTP file server in libcod1_ded (TCP on the game port, referenced paks only).
   - Windows: find the install from the registry (InstallPath) when not started from it.
   - Hiding control bytes in player names (client-side QoL).
7. Later: bot navigation; MP 1.2-1.5 (protocol, netfields, pmove fixes); server-side 1.2+ fixes
   (docs/patches.md); SP (cgame, game logic, AI, saves; `make smoke ONLY=sp13`); co-op; macOS.

## Notes
- Tests: `make test` after every change; `make quick` or `make conformance ONLY=<tags>`; full runs
  only on request. Tests render on the Intel iGPU (libcod1: `r_lowpower 1`; Wine: VK_DRIVER_FILES=intel).
- Tools: re/scripts/gdc.sh (game DLL decompilation), asm.py [exe] (disassembly with strings), pedump.py.
- Debug cvars: cl_netdebug, in_keydebug, cl_animdebug, com_speeds.
