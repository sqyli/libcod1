# Quirks of the original (MP 1.1)

Odd behaviour, bugs and questionable design found while matching the original. Our engine reproduces
all of them on purpose: 1.1 servers and clients must compute the same movement. Each entry
notes whether fixing it would change gameplay or the netcode (it then needs both sides or a
server option) and whether a later patch changed it (`docs/patches.md` has the patch notes).
Add an entry whenever you meet a new one.

Legend: **Fix scope**: client-only (safe), server+client (changes pmove/collision results:
prediction errors against stock servers), cosmetic.

## Floating point (32-bit x87): what we mirror and why

The originals are 32-bit x87 code. Intermediates stay in FPU registers and get rounded only when
stored to a float, and register precision depends on the build. The Windows binaries' MSVC runtime
sets the x87 to **53-bit** (double) precision at startup; the Linux dedicated server (gcc, glibc
default) runs at **64-bit** (extended). Our parity reference is the Windows dedicated server (under
our loader), so a value the original keeps in a register is a `double` here (exactly 53-bit), and a
value it stores is a `float`. (We first used `long double`, i.e. the Linux server's precision; no
fixture could tell the two apart, and `double` is the Windows behaviour by construction.)

The same C source gets different precision at different call sites: MSVC inlines a function in one
place (all values stored) and calls it in another (values kept in registers), reorders dot products,
and turns `x / 1.001` into `x * (float)(1 / 1.001)`. So the mirroring is per site, read from the
Windows game_mp_x86.dll / CoDMP.exe instructions, and checked bit for bit by tests/pmove_replay.c.

Builds: our engine computes in SSE2 (x64, and the 32-bit rig with -mfpmath=sse), which is strict
IEEE, so a `(double)` written at a site gives the same bits on every target. `-ffp-contract=off`
keeps compilers from fusing a*b+c (FMA with -march=native, always on ARM), which would skip a rounding.
Mirroring is required in shared and server code (pmove, bg_*, collision, game logic: prediction and
net compatibility depend on it); client-only cosmetic code (renderer, HUD, effects) may drop it.
Found with non-default server movement cvars (mp11_harbor_tunable): the view height lerp's restart
time (0x20009965: duration * percent * 0.01f in 53-bit, truncated; a float product rounded 189.99999 to
190) and its curve lerp (0x200093c0: the fraction kept in a register). Example found late: AngleNormalize360/180 (cgame 0x3003c3d0, game 0x20015f70) truncate the x87
product of the float angle and 182.04445f; a float product truncated differently ~0.14% of the time.

If a later patch, another compiler or a decision of ours changes the precision (a fixed-precision
engine, or a 1.1 server built differently), revisit every line here; the replay fixtures show which
ones matter. A Linux 1.1 server (64-bit x87) computes some of these differently from a Windows one,
so a client can't predict both exactly.

| What | Original (Windows) | Ours | Where |
|---|---|---|---|
| Weapon times in seconds -> ms | `(int)(atof * 1000.0f)` truncated at the FPU precision: Windows "0.3" -> 300, Linux server -> 299; "0.7" 700 vs 699 | double | bg_weapons.c F_SECONDS |
| PM_ClipVelocity, called (slide move with gravity, step slide x2) | backoff in a register, dot summed y, z, x, `/ 1.001` | double, per-site order | bg_pmove.c clip_velocity CLIP_CALL |
| PM_ClipVelocity, inlined in the walk move (velocity x2, forward, right) | backoff in a register, `* 0.99900097f` instead of `/ 1.001`, dot orders y,z,x / y,x,z | CLIP_REG | bg_pmove.c |
| PM_ClipVelocity, inlined in the slide move crease loop (4 copies) | every value stored as a float, dot orders y,x,z / x,z,y / z,y,x | CLIP_FLOAT | bg_pmove.c |
| Brush trace (CM_TraceThroughBrush 0x4230c0) | d1 stored, d2 in a register; entering: denom stored, `d1 - 0.125` in a register; leaving: denom in a register; capsule start point and pushed plane distance in registers; dot summed z, y, x | float/double per value | cm.c side_dists, clip_plane |
| Trace delta | `end + offset` in a register minus the stored start | double | cm.c CM_Trace |
| Trace endpos | `delta * fraction + start`, one rounding | double | cm.c |
| Slide end point | `origin + time_left * velocity`, one rounding | double | bg_pmove.c slide_move |
| Accelerate | `velocity += accelspeed * wishdir`, one rounding | double | bg_pmove.c accelerate |
| Patch facet plane test | distances and hit fraction in registers | double | cm_patch.c check_facet_plane |
| Patch building compares | compares against double constants (0.1, 0.0001, 0.02) | double | cm_patch.c near/plane_equal/snap |
| Terrain collide build and sweeps (face, corner sphere, edge cylinder) | transcribed store by store from 0x420ec0 | double registers, float stores | cm_terrain.c |
| Aim spread (PM_AdjustAimSpreadScale) | stance-scaled decay rate in a register, `rate * frametime` stored; `1 / frametime` stored; turn terms in registers, running sum stored per axis but used unrounded; the whole increase in a register | double/float per value | bg_pmove.c adjust_aim_spread |
| ADS lerp | `frac + (double)msec * rate` | double | bg_pmove.c update_ads_lerp |
| vectoangles/vectoyaw/vectopitch | `180 * atan2 / (float)M_PI` in double | double | bg_pmove.c |
| SnapVector (velocity) | through an integer: never -0 | `(float)(int)lrintf` | bg_pmove.c PmoveSingle |
| Step event height | Windows Q_ftol (nearest, ties up), Linux 1.1d round(dz + 0.5) | lrintf (nearest even); only differs on exact .5 | bg_pmove.c step_slide_move |
| sin/cos in AngleVectors | x87 fsin/fcos | sinf/cosf: not seen to differ yet | bg_pmove.c, cm.c |
| Terrain face sweep (0x420f50) | dot products z, y, x; d_end in a register; d_start and dd stored (dd from the unrounded d_start); fraction and hit point in registers; edge test b1 stored, b2 not | double/float per value | cm_terrain.c face loop, face_mask |
| slide move time_left | `time_left - fraction * time_left`, product in a register | double | bg_pmove.c slide_move |
| Terrain edge sweep (0x421286) | hit fraction compared unrounded, stored as a float; `t - 1e-5` in a register | double/float per value | cm_terrain.c sweep_edge |
| Terrain edge setup | PerpendicularVector's projection `t - (n * inv) * d` with the product in a register; radial[1] = axis x radial[0] in registers | double | cm_terrain.c perpendicular, CM_GenerateTerrainCollide |
| VectorNormalize (game 0x20013830, exe 0x42db90) | squares summed in a register, stored, then sqrt | double sum, float store | bg_pmove.c normalize2, cm_patch.c normalize |
| Friction (0x20007170), Accelerate (0x200072a0), PM_CmdScale (0x20007360), PM_CmdScale_Walk (0x20007420), view height lerp fraction (0x20009450) | everything in registers until the velocity stores; walk scale stores s after the run/walk/lean scales; friction multiplies `control * (frametime * friction)` | double | bg_pmove.c |
| Walk/air move wishvel, slick gravity, walk speed | summed in registers, one rounding | double | bg_pmove.c walk_move, air_move |
| Slide move plane tests (0x2000cc19) | only "into" and the crease projections are stored; the 0.1/0 tests compare unrounded sums in per-test orders; crease cross product in registers; gravity `end_vel - g * frametime` in one rounding | dot_reg orders | bg_pmove.c slide_move |
| Brush trace, box (not capsule) planes (0x423650) | pushed plane distance and d2 in registers, d1 stored, own sum orders | double | cm.c side_dists |
| Patch planes (CM_PlaneFromPoints 0x41a540, CM_FindPlane 0x41b000) | edges stored, cross product and distance in registers; plane tests in registers against double 0.1 | double | cm_patch.c plane_from_points, find_plane |
| Point traces through patches (0x41cbd0) and terrain (0x420d50) | per plane: d1 stored, d2 in a register; hit fractions in registers; terrain hit z kept unrounded for one edge test | double/float per value | cm_patch.c / cm_terrain.c trace_point |
| Sight traces through brushes (0x4250c0) | d1 stored; d2, pushed plane distance and crossing fractions in registers; the d1 > 0 branch stores d1 - d2 and compares the unrounded fraction, the other keeps d1 - d2 unrounded; capsule: start +- sphere offset in registers, end +- offset stored; per-site sum orders | double/float per value | cm.c sight_plane, sight_brush |
| Vec3NormalizeFast (0x42dd30) | squares summed in a register, stored; Newton step in registers, stored; scaled per component | double/float per value | r_light.c normalize_fast |
| Light vis corner traces (0x4b5190, 0x4b4ff0) | `dir * k + corner` in one rounding | double | r_light.c madd |
| Static model axis and bounds (AnglesToAxis 0x430640, 0x5029d0) | axis products and bounds dot products in registers (ours: still ~1/7 of the centers 1 ulp off, the posed vertices; no cache difference seen) | double | r_main.c angle_axis, add_static_models |

## Movement (pmove)

| Quirk | Where | Fix scope | Later patches |
|---|---|---|---|
| Physics depends on the FPU; see "Floating point" above. | bg_pmove.c, cm*.c | server+client | - |
| Velocity is snapped to integers every pmove step (Q3 heritage) while origin is not: jump height and speed depend on the client's frame rate (the classic 125/250/333 fps jumps). | PmoveSingle end | server+client | not fixed in 1.5 as far as we know |
| No landing slowdown after a jump in MP 1.1 (bunny hopping); 1.2 added one (SP 1.3 has it). | PM_CrashLand / walk | server+client | 1.2 |
| Prone+lean sees around corners, prone/jump spam exploit, ladder right after landing. | PM_CheckDuck, lean, ladder | server+client | 1.3 |
| Any landing from a jump (jump peak still set) sets PMF_TIME_HARDLAND for 200 ms, which doubles friction and blocks the next jump, even for a 1-unit drop. | PM_CrashLand | server+client | - |
| Jump step: the cap on upward velocity after stepping onto a ledge mid-jump runs even when the step result was thrown away. | PM_StepSlideMove | server+client | - |
| Step event height is rounded differently by the Windows (Q_ftol, nearest) and Linux 1.1d (round of dz+0.5) builds; the speed bleed after a step only happens when that integer is non-zero, so the two servers can differ for 0.5 < dz < 1. We use nearest. | PM_StepSlideMove | server+client | - |
| Windows and Linux 1.1 servers parse weapon times differently (53- vs 64-bit x87, table above): e.g. a 0.3 s ADS transition is 300 ms on one and 299 ms on the other, so ADS, reload and fire timings can differ by a millisecond between servers, and a client predicts one of them wrong. | BG weapon parsing | server+client | - |
| BG_TakePlayerWeapon refills the slot of a stackable weapon from the first other owned weapon in no slot, but its loop tests the taken weapon's own stackable flag and slot kind instead of each candidate's, so a weapon of any kind can land in that slot. No stock 1.1 weapon is stackable. | BG_TakePlayerWeapon | server+client | ? |
| PM_UFOMove adds `127 * (wbuttons & 16)` / `-127 * (wbuttons & 32)` to the signed-char upmove: the button mask, not a bool, so the value wraps (lean right gives +32, lean left -16 net). | PM_UFOMove | dev-only (ufo cheat) | - |
| The view height lerp tables carry an origin adjust column that is all zeros: the code that moves the player along with it never runs. | PM_ViewHeightAdjust | none (dead code) | - |
| The weapon-state check for "prone move override" lists RELOADING but not the other reload states. | PmoveSingle | server+client | ? |

## Collision (cm)

| Quirk | Where | Fix scope | Later patches |
|---|---|---|---|
| Box traces against terrain are "faked with capsule collision" (the original prints that once): radius = the box's x half-size, so a box is treated as a vertical capsule. | CM_TraceThroughTerrainCollide 0x421b20 | server+client | - |
| Terrain collides with only one of the capsule's two spheres: the lower one, or the upper one when a terrain piece only faces down. A capsule straddling a floor and a ceiling of the same piece can pass through one of them. | 0x420ec0 | server+client | - |
| Terrain sphere/edge hits check the *previous* trace fraction (not the new hit) against 1e-5 to decide "start solid". A hit right after another very close one reads start solid. | 0x420ec0 (asm 0x4214f6, 0x42163c) | server+client | - |
| Terrain edges shared by two triangles are only dropped when nearly coplanar *and* the other triangle bends away; edges inside flat terrain otherwise stay and add needless cylinder tests. | CM_GenerateTerrainCollide | server+client | - |
| Sight traces with a box (not a point) never hit curved patches: the facet loop of CM_SightTraceThroughPatchCollide runs with its entry fraction stuck at -1, so its "entered" test (`0 <= -1`) always fails. | 0x41d710 | server+client | - |
| A sight trace given a curve or terrain piece as its hint (the last hit, passed back by SV_SightTrace's callers) reads that piece's "clear" (1) as a hit: it reports blocked (by brush 0, or with 1) exactly when the line misses that piece, and walks the tree when it hits. | CM_BoxSightTrace 0x4266ab | server+client | - |
| The hint test marks a terrain piece's corners and edges checked; the tree walk of the same sight trace then skips them, so a line blocked only by a terrain edge or corner reads clear when that piece was the hint. | 0x426130, 0x420ec0 | server+client | - |
| cm_noCurves 1 also turns terrain off (curves and terrain share the leaf surface list). | 0x4238dc, 0x422858, 0x425652 | dev (cheat) | - |
| CM_PointContents only looks at brushes: water or clip on patches/terrain is invisible to it. | 0x421f00 | server+client | - |
| Submodels read their leaf surface range from the model record's bytes 32..40, the AABB tree range in the file format. Harmless on stock maps as far as seen. | CMod_LoadSubmodels | load-time | - |
| Patch facets can get more than 26 border planes: the original prints "too many bevels" and writes past the array. We cap at 32. | CM_AddFacetBevels | load-time | - |
| A patch border plane with points on both sides ("mixed plane sides") is silently taken as outward. | CM_SetBorderInward | load-time | - |
| Point traces (bullets) skip curved patches unless cm_playerCurveClip is set (archived cvar, default 1), so a client setting changes local bullet traces. | CM_TracePointThroughPatchCollide | client | - |
| The BSP walk uses a fixed 2048 offset for non-axial planes instead of the trace's real extents: correct but visits many more leafs (slow). | CM_TraceThroughTree | performance only | - |

## Client / engine (Windows layer)

| Quirk | Where | Fix scope | Later patches |
|---|---|---|---|
| The command tokenizer compares signed chars against '!': every byte from 0x80 is whitespace, so a non-ASCII value is split or lost (`set t é` sets nothing, a name with "é" loses it). Fixed in ours (unsigned compare). | Cmd_TokenizeString 0x4286d0 | client-only | - |
| Server downloads land in main/ next to the stock paks and are loaded from then on for every server and for local games (a mod's pk3 replaces weapon files, menus, sounds). Tests run on build/mp11-stock (tests/stock.sh) for this reason. Fixed in ours: downloads go to <game>/downloads/ under fs_homepath and load only while the server references them (sv_referencedPaks); files already in main/ load as before. | FS_Startup / downloads | client | ? |
| `textures/sfx/pondwater` (SP, scripts/water.shader in pak4 and again in the 1.3 pak9) gives `tcMod turb` 3 numbers instead of 4, so the renderer warns "missing tcMod turb" and drops that stage's ripple. Our shader parser: accept 3 and default the frequency. | R shader parse | cosmetic | not fixed in 1.3 |
| cgame registers Quake 3's `railCore` shader (railgun trail; `cg_railTrailTime` is a leftover too) and scripts/sfx.shader still defines it, but its image gfx/misc/railcorethin_mono.tga was never shipped: "Couldn't load image" warning at every map load, nothing uses it. | CG_RegisterGraphics, sfx.shader | cosmetic (drop the registration) | - |
| `screenshot` reads the back buffer between frames, i.e. after the swap: it relies on the driver keeping the last frame there (undefined in GL; black on some drivers). The loader serves it from a copy of the last frame. | screenshot cmd 0x4b25a0 -> 0x4b0f90 | client | - |
| Screenshots apply the gamma ramp in software, assuming the screen shows the frame through hardware gamma: with hardware gamma unavailable they come out brighter than the screen. | R_TakeScreenshot | client | - |
| A fatal error (Sys_Error) waits in a GetMessage loop until the user closes the error console; with no console window shown, the process waits forever. The loader answers with a quit. | Sys_Error | client | - |
| The crosshair spread ticks convert degrees to screen units linearly with fov_x (`spread * 640 / fov_x`), and fov_y vertically: not round even at 4:3 (~7% wider), and with a wider fov_x (Hor+) the full-width scale stretches it further. Hor+ feeds it a 4:3-equivalent fov_x. | CG_DrawCrosshair cgame 0x30016c16 | client | - |
| Keys without a VK table entry go through MapVirtualKeyA(vk, 2), so binds for punctuation follow the keyboard layout while letter binds follow the VK (the loader gives letters by key position: WASD stays WASD on AZERTY). | MapKey 0x466b70 | client | - |
| Key names are written upper case (`bind F`, Key_KeynumToString toupper) while letter keys are lower case: `bind` lowers a single upper-case letter, `unbind F` doesn't, so it unbinds the unused key 70 and F stays bound. `unbind`/`unbindall` store an empty binding rather than none. Ours copies both. | Key_StringToKeynum 0x40d4c0, bind 0x40d800, unbind 0x40d770 | client | ? |
| `cl_goStandJumpTime` > 0 turns +gostand into stand-then-double-tap-to-jump, but a first press while already standing only records the time: no jump until a second press within the window. | +gostand 0x40ad40 | client | ? |

## Renderer: model lighting

| Quirk | Where | Fix scope | Later patches |
|---|---|---|---|
| The light vis cache key holds the grid corner's x, y (10 bits each) and the cluster; z only picks the bucket. Two corners of one column in one cluster that land in the same bucket share an entry. | R_SampleLightVisibility 0x4b5420 | cosmetic | ? |
| A corner the map's cache lacks is traced once, at load, for the first static model that needs it (the list runs from the last misc_model entity back), and its "outside" test traces from that model's center to the corner. Later models reuse the answer whatever their own center. | 0x4b5190, 0x5050a0 | cosmetic | ? |
| When a model's corners cover less than 98% of its cell, the visible lights are scaled up to the total except the sun, which gets `1 - total + weight`. | R_GetStaticLightContributions 0x4b6210 | cosmetic | ? |
| The two sky lights of r_diffuseSunQuality 2 sum to 0.5..1 of the sky color (ambient 0.75 plus 0.25 from above, minus 0.25 from below). The upper one's luminance is written twice (+0x1ac: alpha, then the luminance). | R_PickFinalLights 0x4b69f0 | cosmetic | ? |
| `lightingPrecalc` (misc_model key, the compiler's sun term) only becomes the entity color; `rgbGen lightingDiffuse` (every model shader type) ignores it and uses the GL lights. | R_LoadMiscModel 0x4dbae0, 0x504cc0 | cosmetic | ? |
| R_MergeLights (folds lights beyond r_maxEntLights into one) never runs with stock settings: the picker keeps at most r_maxEntLights lights already. | 0x4b5ed0 | cosmetic | - |

## Renderer: fog

| Quirk | Where | Fix scope | Later patches |
|---|---|---|---|
| waterMap (the procedural wave normal map): the amplitude is applied twice, gravity unsquared in the Phillips damping (exp(-1 / (k^2 V^4 / g))), the "cosine" read 255 entries ahead in the 1024-entry sine table, the height is the complex result's magnitude, both FFT passes take the width's size. The loader's extension list hid GL_NV_texture_shader/register_combiners from the original (fixed 2026-10-18), so under the loader it drew the 2-unit water until then. | 0x507270, 0x507430, 0x507520, 0x5075b0 | cosmetic | ? |
| A fog transition (setExpFog/setCullFog with a time) only fades once one has run since the map loaded: the first one after a load is instant (the from-state is the target until R_SetFrameFog has blended once). A fade-out (G_setfog with one value) turns the fog off at once. Exp and linear fogs never blend into each other. | R_SetFog 0x4d2b50, R_SetFrameFog 0x4d39e0 | cosmetic | ? |

## Renderer: models and animation

| Quirk | Where | Fix scope | Later patches |
|---|---|---|---|
| The view model's reloadEnd clip is stretched to the weapon's reloadTime, not reloadEndTime (every other timed clip uses its own time). | view model setup cgame 0x30034cf0 | cosmetic | ? |
| An xanim's rotation keys are lerped component-wise (no shortest-path flip at sample time), then normalized; the loader puts each key in its predecessor's hemisphere and applies the file's per-bone flip bit, so within a clip that is safe. Blending two clips still lerps their keys as they are. | sampler 0x484280, loader 0x4833a0 | cosmetic | ? |
| The torso's yaw target while moving is the view yaw plus 0.3 of the movement direction, except when prone, firing (eFlags 0x400) or with eFlags 0x200, where it is the view yaw. The idle legs keep their yaw until the view is 40 degrees away, then swing all the way. | CG_PlayerAngles 0x300040e0 | cosmetic | ? |
| A lean rolls the head by the lean alone: the view's own roll is subtracted from the torso and then dropped. | BG_Player_DoControllers | cosmetic | ? |
| con_miniconlines resizes the mini console's ring under its lines at every draw: lines already in it may reorder or vanish until it refills. | 0x409eb0 | cosmetic | - |
| The weapon files' view rotation offsets (standRot*/duckedRot*/proneRot*, posRotRate, posProneRotRate, *RotMinSpeed) never turn the gun model (its rotation offset is zeroed every frame); they only feed the gun's aim (0x300120c0), which places the crosshair and the sight overlay while aiming, along with the gun kick (*GunKick*), idle sway and a bob. The gun kick spring advances only through that aim: it never moves the model either. | CG_CalculateWeaponPosition 0x300367d0, CG_AddViewWeapon 0x300371f0 -> 0x30012bf0 | cosmetic | ? |
| Prone players' legs face the view yaw (lerped every frame) plus the movement direction (the snapshot's, per snapshot): turning while prone, the legs saw back and forth between snapshots. | CG_PlayerAngles 0x300040e0 (clientInfo 0x3e8 from the lerped angles, 0x3dc = es movementDir at 0x3001d296) | cosmetic | ? |
| The gun-to-eye offset while aiming down the sights (the gun's origin minus the view origin, times the ADS fraction, for weapons with field 0x2cc set) is computed every frame and never read: nothing loads 0x3020cb88..90, nor gets a pointer to it. | 0x30036900 (called at the end of CG_CalculateWeaponPosition 0x300367d0), cleared 0x300375e1 | none (dead code) | - |
| The gun's move offset stops only in weapon state 5 (WEAPON_RELOADING): the other reload states (start, end, interrupts) keep it. | 0x300362c0 | cosmetic | ? |
| The aiming view bob (adsViewBobMult) uses fixed amplitudes 0.03/0.0075/0.007 and a cap of 45, not the cg_bobAmplitude*/cg_bobMax cvars of the normal bob (same defaults). | 0x30012dc0 | cosmetic | ? |
| Leaning moves the eye only (along the right of a 16-degree-per-lean roll); the view itself never rolls. At intermission (pm_type 5) the eye is the origin itself: no view height, no floor. | CG_OffsetFirstPersonView 0x30032ae0, AddLeanToPosition | cosmetic | ? |
| MP 1.1's default view hands (viewmodel_hands_new, a weapon file's handModel) carry a 4x4 white placeholder skin; the character scripts' setViewmodel (playerstate viewmodelIndex) picks the nation's hands. | character/mp_*.gsc, viewhands@default.jpg | - | - |

## HUD and messages

| Quirk | Where | Fix scope | Later patches |
|---|---|---|---|
| The scoreboard is drawn twice a frame (CG_Draw2D calls its painter, which returns whether it is up, at two places): its 0.55 panel darkens to 0.2 and its texts and rules are doubled. | CG_Draw2D 0x30018810, 0x3002b650 | cosmetic | ? |
| Kill feed names: every byte from 0x80 (accented letters) is stored sign-extended, so its cell gets color 0xff, which the console painter writes out as "^/" before it: such names show a literal "^/". Fixed in ours (unsigned byte). | CL_AddDeathMessageText 0x409590 (movsx), R_Text_GetConsoleString 0x4df5b0 | cosmetic | ? |
| A kill feed line is written into the console buffer without a length check: past con_linewidth (vidWidth / 8 - 2 cells; at 640 wide 78, color and icon cells included) it runs into the next line, which the line feed then clears: long names are cut. | CL_DeathMessagePrint (cgame syscall 4) | cosmetic | ? |
| Chat lines are 271-byte slots filled up to 90 visible characters without counting the ^ color codes: a line with very many codes runs into the next slot. Ours wraps early instead. | CG_AddToChat cgame 0x3002c920 | client | ? |
| "You killed X" is printed when the predicted playerstate's clientNum is the attacker: while following a player, his kills show "You killed" on the spectator's screen. Ours tests our own client number. | CG_Obituary 0x3001d6c0 | client | ? |
| Center print lines longer than 75 characters (no blank after the 75th) are cut, the rest of the line is skipped; a literal "\\n" counts as a line for the vertical centering but is drawn as text. | 0x300159e0, 0x30015b40 | cosmetic | ? |
| Console: Down past the newest history entry recalls slot (next % 32), an empty line until 32 commands were entered, then the command from 32 lines ago. | Console_Key 0x40d050 (Q3's too) | cosmetic | ? |
| Console: Ctrl+Home (Con_Top) scrolls to line totallines, past the current line when the buffer has not wrapped yet: the view shows blank rows (or the oldest wrapped text) instead of the first lines. | 0x40a380 | cosmetic | ? |
| Console: the input field is measured in the console font's 8-pixel cells against vidWidth - 32 pixels, so on wide windows the line is wider than the 4:3 HUD; all its text (version string, arrows, ]) is drawn stretched over the whole window, not the 4:3 area. Our loader's HUD-aspect patch pillarboxes it into 4:3 on the original. | 0x409f30, 0x40c500 | cosmetic | ? |
| Console: the text cursor past the end of the line is drawn at the pen plus the last glyph's offset in its cell, not its own. | RB 0x4d7d60 | cosmetic | ? |
| Menus: a click anywhere in a slider item (its label too) sets the cvar to (cursor - bar's left) / 96 of the range plus the minimum, unclamped: a click on the label gives a value below the minimum (sensitivity can go negative). Only dragging the thumb clamps to the bar. Fixed in ours: clicks clamp too. | Item_Slider_HandleKey UI 0x40012f30 | cosmetic | ? |
| Menus: a focused bind item (cursor over it) takes every key, Escape too: the menu's onESC doesn't run while the cursor is on a bind item; each key also runs the item's action. | Item_Bind_HandleKey UI 0x40015410 (Q3's too) | cosmetic | ? |
| Menus: the last bind item clicked (g_bindItem) is never reset: it keeps pulsing dark red instead of the focus color whenever it has the focus, after the binding too. | UI 0x40015230 | cosmetic | ? |
| Menus: editing a text field (click or Enter) switches the shared overstrike mode on: typing overwrites from the start of the field until Insert is pressed (the console's mode changes too). | Menu_HandleKey UI 0x400136b0 | cosmetic | ? |
| Menus: a `uiScript` reads only its name (and the one argument of ServerSort/update/orders): the words after it run as the next commands, so stock menus leave out the ";" (options_sound's onOpen: `uiScript loadControls` then `exec ...`). | UI_RunMenuScript UI 0x4000a5f0 (Q3's) | - | - |
| List boxes: the area under the thumb counts as "page down" with a rect whose height is the list's bottom y on the screen, not its length (ui_shared.c's Item_ListBox_OverLB). Image rows of vertical lists use up the element *width* of the height left. | UI 0x40011840, 0x400159b0 | cosmetic | ? |
| List boxes: the mouse sets the hovered row (listBoxDef cursorPos), the up/down keys move the selection (the item's cursorPos) without touching it; a double click runs only when the hovered row is the selection, so after arrowing to another row the next click on it selects, the one after that joins. | UI 0x40011da0 | cosmetic | ? |
| Server browser: while a ping is out, every refresh frame writes the server's info from its ping slot with ping 0 (CL_GetPing): a favorite shows the previous occupant's info until its own answer comes; a timed-out one keeps that stale info for good (the slot's info is never cleared). | CL_GetPing CoDMP.exe 0x4139f0 (Q3's) | client | ? |
| Server browser: the Game Type filter's bound check lets ui_joinGametype be one past the last game type (`>` count): it then shows and filters as "All". Sorting by host name compares the raw names, color codes included (Q3 cleaned them). Fixed in ours as 1.3 did: letters only, ties by ping. | UI 0x400088b0, LAN_CompareServers 0x417d40 | cosmetic | ? |
| Menus: fadein raises an item's text alpha by the menu's fadeInAmount, which is 0 unless the menu or assetGlobalDef sets it; no stock file does. fadein so shows an item at the alpha it has, and an item faded out (alpha down to 0, then hidden) stays invisible after later fadeins. Shader-only items don't fade at all (fadeout leaves them up). | Fade 0x4000f880, Menu_Init 0x400168d0 | cosmetic | ? |
| Menus: Tab/arrows start from the menu's cursorItem: with none yet, Tab skips the first item and Up the last; after a round where no item takes the focus, Tab leaves cursorItem past the end and does nothing until the mouse focuses an item. Each key first refocuses the item under the mouse, so the cycle starts there. | Menu_SetNext/PrevCursorItem 0x40013240/0x40013160 | cosmetic | ? |
| Server status popup and callvote/create server lists: index checks use `>` count (the selected server, ui_currentNetMap, ui_netGametype): one past the end passes (an empty address, an "All"-less game type name). voteTypeMap has no check at all. | UI 0x4000c500, 0x400089e0, 0x40008820 | cosmetic | ? |
| Server browser: ServerSort uses the UI module's qsort (MSVC 7.1: median of three, max-selection below 9 entries): servers that compare equal end up in its order, which is not stable. Ours runs the same algorithm. | UI 0x4001a230 | cosmetic | - |

## Sound

| Quirk | Where | Fix scope | Later patches |
|---|---|---|---|
| Surface type 22 is named "asphalt" (the infoParms name SurfaceTypeToName returns), but the alias files spell it "asphault" (step_run_asphault, bullet_small_asphault...): steps, landings and bullet hits on asphalt find no alias and are silent. Fixed in ours: sound lookups use "asphault". | SurfaceTypeToName 0x401cc0, iw_sound.csv | client-only | not fixed in 1.5 |
| The game set is named after cgs.mapname with "maps/" and ".bsp" cut: "mp/mp_harbor". A loadspec word "mp_harbor" never matches (it is preceded by '/'), so MP rows load only with an empty loadspec or "all_mp". | Com_LoadSoundAliases 0x433e90, 0x432d20 | client-only | ? |
| loadspec "all_mp" counts only when it is the whole text (or what follows the last partial match of the set's name): "all_mp" rows load into the menu set too, "all_mp dam" loads nowhere but dam. "!x" loads everywhere but x, and again not when the rest is exactly "all_mp". | Com_SoundAliasLoadSpec 0x432d20 | client-only | ? |
| Equal name and sequence in two alias files: the merge sort keeps the row from the file whose name sorts last (the other is dropped silently); within one file it is an error. | Com_SortTempSoundAliases_r 0x433750 | client-only | - |
| Every sound plays at 0.8 of its alias volume (the random vol_min..vol_max, then * 0.8), on top of mss_volume (default 0.8). A looping sound played again (continued) takes vol_min * 0.8 instead of a new random volume. | MSS_ChoosePitchAndVolume 0x44d5c0, MSS_ContinueLoopingSound 0x44d250 | cosmetic | - |
| A non-auto sound stops whatever its entity plays on the same alias channel, so one entity's menu/weapon/voice... sounds cut each other off (40 clicks from the listener: one plays). | MSS_PlaySoundAlias_Internal 0x44d670, MSS_StopEntityChannel 0x44c7e0 | client-only | - |
| A 3D sound farther than its dist_max at the start never plays, even when its entity comes closer (looping ones are retried each frame). | 0x44d670 | client-only | - |
| Miles' loader halves a sound's rate (and drops samples) until it is <= mss_khz: 48 kHz files (17 stock) play from 24 kHz data at 44 kHz output. Ours mixes them at their own rate. | MSS_LoadSoundFile 0x44fc10 | cosmetic | - |
| "s <n>" (CG_LocalSound) accepts n = 256 (inclusive bound): configstring 524 + 256 = 780 is the first effect name, not a sound. Ours keeps the bound. | CG_ServerCommand 0x3002e084 | client-only | - |
| The ambient track slots are 1 and 2 (it starts at 2, then 3 - slot), not 2 and 3; MSS_StopSounds' "keep the ambient" flag 4 keeps stream slots 1 and 2 accordingly. | MSS_PlayAmbientAlias 0x44dc80, MSS_StopSounds 0x44fa40 | - | - |
| "whizby" is registered (CG_RegisterSounds) but never played: no bullet whizbys in MP. | 0x30020a00 | client-only | - |
| EV_DEATH, EV_ITEM_RESPAWN/POP and EV_PLAYER_TELEPORT_IN/OUT play sound handles nothing registers (0): silent. | CG_EntityEvent 0x3001dc10 | client-only | - |
| A .shock file's channel volumes land on other channels: cg_shock_volume_weapon sets the item channel, voice the body channel, item the voice channel, body the weapon channel (auto, menu, local, music, announcer, shellshock are right). Ours reproduces it. | CG_ShellShockFromCvars 0x3002eb30 | client-only | ? |
| With cg_shock_soundLoopFadeTime 0 the shellshock_loop/_silent blend is the sound's fade-in/out fraction (a leftover variable), not 0. Unreachable through a .shock file (fade times are at least 1 ms). | 0x3002f2d0 | - | - |
| A .shock file must name all 27 cg_shock_* cvars; cg_shock_viewKickFadeTime (in every stock file) is not one ("unknown cvar" warning; the kick always fades over 3 s). A server shock whose file is missing or short drops the client ("couldn't register shell shock"). | 0x438eb0, 0x3002eb30, CG_RegisterGraphics 0x30020da0 | client-only | ? |
| Miles' reverb takes its input one mixing buffer late (it processes before the block's sounds are mixed), on top of the room's pre-delay. Ours: the pre-delay only. | mss32.dll 0x2112c3f0, 0x2112bd40 | cosmetic | - |
| Voice chats (server j/k/l from vsay/vsay_team) read mp/axis_chat.voice and mp/allies_chat.voice, which no stock pk3 has: they do nothing. | 0x30020a00, 0x3002d940 | client-only | - |
| A fixed item's ammo pickup sound is its pickup sound (grenade_pickup, health_pickup_*); weapons have their own (weap_ammo_pickup fallback). | 0x30036080, CG_RegisterWeapon 0x30034cf0 | client-only | - |

## Effects (EffectsCore, Raven's FX system)

| Quirk | Where | Fix scope | Later patches |
|---|---|---|---|
| A primitive spawned late (its delay passed between frames) is moved ahead as vel += t * accel, then org += (t + t*t/2) * vel: the advanced velocity times a wrong factor instead of t*vel + t*t/2*accel. Ours copies it. | CreateEffect 0x494050 | cosmetic | ? |
| A bounce adds the frame's acceleration to the velocity a second time (fraction * frame time) before reflecting it. Ours copies it. | CParticle::UpdateOrigin 0x48df20 | cosmetic | ? |
| size2's "wave" parm is compared against the wrong mask (0xc0000 == 0x800 never holds), so with nonUniformScale it is taken as a time like nonlinear/clamp. Ours copies it. | CParticle constructor 0x49f360 | cosmetic | ? |
| cameraShake primitives roll their values and do nothing (the port left the shake out). | CreateEffect case 12 | cosmetic | ? |
| Any primitive's empty effect list (impactfx, emitfx, ...) with the flag set plays fx/error.efx (id 0 = the error effect); fx/error.efx itself emits fx/test/morsecode_dot. | PlayEffect 0x493870 | cosmetic | ? |
| An emitter's 0x154 move (fStack_9c..94) is only set for a bolted emitter with useModel: there the bolt's move since the last emission times the elapsed seconds (not divided), and 0x154 starts at the bolt's world origin while the path is local (mixed spaces): it emits every 12 ms step at its tag. Every other emitter adds uninitialised stack (another primitive's update leftovers; seen: z NaN, y -3.6e16 or 4.28e14) into 0x154, so after its first emission every 12 ms step passes the distance test (NaN compares as far: fcomp/test ah,5/jp); a bolted one without useModel also gets it in its positions: its effects land off the map. Ours: every step after the first for unbolted ones, none spawned for bolted ones without useModel. | CEmitter update 0x48f9e0, init 0x4a02c0 | cosmetic (denser runner trails) | ? |
| Bullet hits on players (EV_BULLET_HIT_CLIENT_*) play no effect, only the sound and the tracer chance. | CG_EntityPreEvent 0x3001e820 | cosmetic | ? |

## Network / other

| Quirk | Where | Fix scope | Later patches |
|---|---|---|---|
| An integer delta field is compared as 32 bits but sent as its low `bits`: a value with only higher bits set goes out as "changed, nonzero" followed by zeros (a thrown grenade's eFlags, 24 bits: 26 bits for nothing), and the client stores 0, so those bits never arrive. Ours reads 0 too and keeps a mark to write the same bits back. | MSG_WriteDeltaEntity (cod_lnxded 0x807c4c8) | server | - |
| FS_AddGameDirectory sorts "mp_*" paks as "zz_*" and opens every "zz_*" name as "mp_*": a pak really named zz_x.pk3 never loads (mp_x.pk3 is tried instead), "sp_*" paks are skipped. Ours does the same. | 0x42bd30 | client and server | - |
| No pk3 is loaded from fs_homepath (only its loose files): a download into a separate home would be fetched again on every connect. Ours loads home paks (after the base path's) so downloads work there too. | 0x42bd30 callers | client | - |
| Any loose (non-pak) file read that isn't a .cfg/.menu/.svg/.game/.dm_1/.dat taints the pure checksums with a random number until exit: the next pure server drops the client as unpure. Ours does the same (developer 1 names the file). | FS_FOpenFileRead 0x429a70, 0x43c050 | client | - |
| "cp" has no server id (Q3 sends one); its first two arguments are the paks holding cgame_mp_x86.dll and ui_mp_x86.dll, which the server requires to be in a pak on its side. The client builds the command from an obfuscated format (first two characters shifted). | CL_SendPureChecksums 0x40fac0, SV_VerifyPaks 0x808674c (lnxded) | client and server | - |
| Startup commands: every "+..." command line entry whose text starts with "set" is left to the +set pass, which only runs exact "set": "+setviewpos", "+seta", "+setu" are silently dropped (Q3's Com_AddStartupCommands prefix test; ours keeps it). | Com_AddStartupCommands | client | - |
| mp_harbor S&D: the armored door (`script_brushmodel` *2 at x -9638, kept by sd's `_gameobjects`) is sent to a spectator 50 units from it on either side but not from (-9850 -8003 40), 210 units away with the doorway in plain view: both clients then show the doorway open. Cause not looked into (snapshot culling of an entity whose BSP `origin` key, -8746 -5639 286, is far from its brushes; trBase on the wire is 0 0 0). | server snapshot entity culling | server | ? |
| The first-person eye never goes below origin + 8 (skipped on a mounted gun, eFlags 0xc000): a spectator (pmove sets view height 0) sees from 8 units up. Ours copies it. | CG_OffsetFirstPersonView cgame 0x30032ae0 | cosmetic | - |
| Addresses print the port as a signed short (BigShort with %i): a client on an ephemeral port shows as "127.0.0.1:-28820" in status, its userinfo "ip" and the logs. Ours prints the same; our NET_StringToAdr takes a negative port back (wraps to 16 bits). | NET_AdrToString 0x449150 | client and server | ? |
| map_rotate with a gametype change calls the game's vmMain 15 (GAME_SET_SAVEPERSIST 0) before setting g_gametype: a rotation to another gametype drops the game's saved state. | SV_MapRotate_f 0x4522dc | server | - |
| The server takes one client command a second (sv_floodprotect): commands sent closer together (a bind with "say hi; kill") are dropped. | server SV_ClientCommand | server | - |
| A dynamic light's extra stage is a copy of the surface's collapsed diffuse x lightmap stage with the dlight image for the lightmap, keeping its rgbGen: the light's color and z fade come in as vertex colors, so a stage with rgbGen identity lights as a white blob at full strength. The lights project straight down Z (r_dlightQuality 0): walls get stripes of the blob's cross-section. Ours copies both. | CreateDlightStage 0x4fb3c0, ProjectDlightTexture 0x4ff690 | cosmetic | - |

## Renderer: visibility (cells and portals)

| Quirk | Where | Fix scope | Later patches |
|---|---|---|---|
| Occluder edges (lump 14) hold their two vertex numbers in a byte, written by the map compiler as the map-wide index mod 256; the loader adds them to the occluder's first vertex anyway, so every occluder after the first (but #32, #64, ...) builds its silhouette planes from another occluder's corners or past the array (mp_depot: 46 boxes). The original culls portals with those shapes. Ours reads the byte relative to the first vertex (the boxes' real edges) and drops an occluder it can't close: only what is hidden is skipped. | occluder load 0x4dcd00, R_AddCellOccluders 0x4e2860 | cosmetic | - |
| The portal walk keeps one active-occluder list, rebuilt at each cell it enters: back from a neighbor, a cell tests its remaining portals against the neighbor's occluders. Ours keeps a list per cell visit. | R_RecursivePortalWalk 0x4e44d0 | cosmetic | - |
| A camera within 0.001 of a portal's plane (portal dist - 0.001; the camera's leaf picked with d <= 0) is in the cell behind, yet that cell's portals on the plane count as facing away: the walk never leaves the cell (mp_carentan y = 736: everything past it gone). | R_CellForCamera 0x4e2be0, 0x4e44d0 | cosmetic | ? |
| Within a unit of a portal plane the walk goes through with unclipped planes, and it follows every path, not every cell. mp_carentan's roof at z 268 holds 98 portals between cells 0, 1, 6, 7, 13, 15: a camera grazing it walks into the same cells again and again, through each portal with the same planes and through the slivers the clipped ones leave along the roof: millions of visits a frame without a limit. Ours enters a cell once per set of planes (lossless: 203 -> 134 visits half a unit below the roof) and past 512 visits draws everything in the frustum (half a unit above; normal play peaks at 289); the original has no limit. | 0x4e2ee0, 0x4e44d0 | cosmetic | ? |
| The snapshot cull's cluster scan past an entity's 16 link clusters (Q3's): it runs from the last listed cluster to the last leaf's, a hit on the last one itself counts as unseen and running off the end without a hit as seen. | SV_AddEntitiesVisibleFromPoint 0x45c6b0 | none known | - |
| A locational trace's hit on a player's (or a svFlags 4 model's) bones never sets the result's allsolid: it ORs a stack byte nothing wrote in that call into the caller's. Ours takes it as 0. | SV_PointTraceToEntity 0x45f300 (0x45f65c) | none known | - |
| A static model hit (LocationalTrace's misc_models) copies its whole local trace, whose material and part name/class were never written: stack leftovers. Ours: 0. | 0x41fe00 | none known | - |
| DObjGetBoneIndex looks the name up lowercased (SL_FindLowercaseString) but bone names are interned as the model file spells them: a bone with capitals is never found by name. | 0x456270, 0x46fa50 | none known (game asks for lowercase tags) | - |
| The server's refusal of stock pak downloads never fires: FS_idPak compares the whole name with "main/pak%d" (no extension) but clients ask for "main/pak6.pk3", so a client asking for a stock pak gets it (clients never ask: they skip stock paks themselves). Ours the same. | SV_WriteDownloadToClient 0x4545a0, FS_idPak 0x43b6b0 | none known | - |
| Master heartbeats always go to port 20510, even with "sv_masterN host:port": the "has a port" test is strstr(":", name) (arguments swapped), never true. Ours the same. | SV_MasterHeartbeat 0x459ba0 (0x459c6c) | a master on another port gets nothing | yes |
| On a listen server (com_cl_running: a client in the same process) no client is flood-protected, not only the local one; and the "client text ignored" line prints the tokenizer's last Cmd_Argv(0), not the ignored command. Ours the same (cl_running). | SV_ClientCommand 0x455060 (0x4551ba) | spam from remote clients on a listen server | yes |
- Game module (game_mp_x86.dll 1.1), reproduced in engine/game/: `setcvar` / `makecvarserverinfo` build a
  copy of the value with quotes and high characters replaced, then set the original (0x2002faa0);
  `logprint` passes the joined text to G_LogPrintf as the format (0x20031a90: '%' in it is read as a
  conversion; ours prints it as text); trigger_multiple/trigger_damage with random >= wait set random =
  wait - 100 (seconds minus FRAMETIME ms, 0x20039d70); `istouching` between two brush models says
  "not touching" only when the boxes are apart on every axis at once (0x200306d0); `attach` of a model
  already on that tag detaches it, then errors (0x2002ff00).

- Game module, more (2026-11-07): a HUD element's `reset` and a new element leave from_x/from_y/
  move_start_time/move_time as they were (0x20021440: a freed slot keeps its old move); setText/
  setValue/the timers clear the other content fields; only the first 31 elements of each kind reach
  a client. `headiconteam` set to anything but none/allies/axis means spectator, and "spectator"
  itself is the error (0x20019640). The compass friend info (0x2001a660) scales an axis too far
  only when its scale differs from the other's (two equal scales leave both unscaled, then clamped).
  The client sort (CalculateRanks) is MSVC's qsort.
- Player anim scripts (bg_animation, 0x20001000..): a condition line's bit names accumulate (MINUS
  takes away the earlier names too) and its second bit word is never cleared, so a bitflags
  condition after another one keeps the first one's upper word (never matters: those bits never
  match); a command's second body part uses the first part's duration, and counts as played only
  by the first part's body part; a torso-only command never counts as played (BG_ExecuteCommand
  0x20002ef0); `both` clears the torso anim; the weapon name table is built once per process (a
  changed weapon list keeps the old names); both passes over the script add their items to the one
  2048 table; once parsed, the parse errors no longer name the file.
- Players' end frame (2026-11-08, g_active.c / g_main.c): StuckInClient 0x200185f0 returns "not stuck"
  as soon as its loop meets a client in use without PMF_PLAYING (a spectator below the pair's
  numbers turns the push-apart off), dereferences a slot's client before testing it, and pushes
  with an uninitialized stack word as the direction's z (ours: 0). Cursor hints 0x20025760: the
  ladder hint (8) reads playerstate +0x3ac, which nothing writes in MP 1.1, and needs the world as a
  candidate, which the entity list never gives: dead. The candidates' sort (0x200252f0) compares the
  truncated score difference: scores under 1 apart are equal (MSVC qsort order). A search that
  meets no hint leaves the hint entity at the last candidate's number (not 0x3ff).
- Damage (2026-11-08, g_combat.c): G_Damage 0x20020620 normalizes dir before checking it, so a NULL
  dir on a damageable non-player (a mover crushing a turret, falling damage reaches players only)
  crashes the DLL; ours treats it as no direction (pain's copy of point likewise). finishPlayerDamage
  0x2001b910 spawns the blood events at vPoint even when the script left it undefined (an
  uninitialized stack vector; ours: the origin of the map). player_die 0x200202b0 resends the
  scoreboard (DeathmatchScoreboardMessage, not StopFollowing) to spectators following the dead
  player. LookAtKiller faces the attacker first, the inflictor second. The candidates sort and
  CanDamage's player points: see engine-notes. TeleportPlayer 0x20027290's knockback branch tests
  (eFlags | 0xc000) == 0: never true, dead.
- Turrets (2026-11-08): G_DObjGetLocalTagMatrix 0x2003ba40 returns the matrix array + bone x 64 without
  checking the array, so a missing DObj with bone > 0 passes its NULL test (ours: NULL). turret
  think and fire count 50 ms a frame (sv_fps fixed). 0x20028620 (a ReturnToDefaultPos wrapper) is
  never called.
- Missiles (2026-11-08): fire_rocket normalizes the caller's direction in place; G_RunMissile's 1.5-unit
  floor snap replaces the step's trace, so the impact sees the snap trace; G_MissileImpact tests the
  SP classnames "WP" and "flamebarrel" (event 194); grenade spin draws from the script generator
  (randomint's), not the CRT rand the landing uses.
- Items (2026-11-08): Pickup_Weapon's primary swap checks the NEW weapon's ammo for both primary slots
  (nonzero: "can't get primary", else slot 1's weapon is dropped); the dropped-item queue measures
  only intermission players (pm_type 5), so in play a full queue frees its first item;
  BG_GivePlayerWeapon's alt chain clears the given weapon's rechamber bit again, not the alt's.
- The view model's notetrack sounds (cgame 0x30034330): the alias found for a noteTrackSoundA..D notetrack isn't reset between the frame's notetracks, so every later notetrack of that frame (whatever its name) plays it again. engine/cg_ents.c.
- FS_Path's "%d files in pk3 files" counts every pak loaded since the start: each map load's FS_Restart adds the same paks again (29626, then 59252, ...). engine/files.c pak_files_loaded.
- gameCompleteStatus (0x459d20) keeps its own master addresses (0x8e2248) but shares the sv_master cvars' modified flag with the heartbeat (0x8e21e0): the map start's heartbeat resolves and clears it, so gameCompleteStatus prints "Sending gameCompleteStatus to <master>" and sends to a zeroed address (nowhere). Its packet would be the getstatus text under "gameCompleteStatus", argv 1 as "hTuV", no pswrd. engine/sv_main.c master_adr.
- Votes and complaints (MP 1.1 game Cmd_Vote_f 0x2001f340): "yes" is the first character 'y' or the second 'Y' / '1' (so "Y" and "1" alone vote no; "yes", "xY", "x1" vote yes). engine/game/g_cmds.c vote_yes.
- `gc <client> <order>` (0x2001e9d0) accepts orders 0..7 but the DLL's table has 7 strings: order 7 reads the image's first bytes ("MZ\x90") and says that. engine/game/g_cmds.c.
- The game DLL's `%g` is MSVC's: three exponent digits (mp_chateau's fog, configstring 12, is "0 1 1e-005 0 0 0 0"; glibc prints "1e-05"). engine/common.c Q_MsvcExponents, on the fog string, setReverb's command and GSC's float to string.
