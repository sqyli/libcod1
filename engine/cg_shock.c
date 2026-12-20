// libcod1 engine: shell shock, the cgame's side (CG 0x3002e990..0x3002f830). A shock is a
// scripts/<name>.shock file of the 27 cg_shock_* cvars (all required, 0x438eb0), loaded for the
// server's configstrings 1100 + n (G_ShellShockIndex) into slot n; slot 0 is the local
// `cg_shellshock <seconds> [name]`. The playerstate's shellshockIndex/Time/Duration pick the slot
// and when; each frame (0x3002f7d0) it drives:
//   sound (0x3002f2d0): the alias channels' volumes and Miles' reverb toward the shock's, faded in
//     over soundFadeInTime and out over soundFadeOutTime before its end (+ soundModEndDelay);
//     the looping shellshock_loop (blended to shellshock_loop_silent over soundLoopFadeTime before
//     the end + soundLoopEndDelay), then shellshock_end (shellshock_end_abort if cut short)
//   the mouse (0x3002f5b0): sensitivity scale and max turn speeds, faded out over mouse_fadeTime
//   the view kick (0x3002f6b0, applied 0x3002e7a0): the view turned toward (1, kick) by a
//     cubic over a 128-point noise table at 1 / viewKickPeriod, radius viewKickRadius, faded out
//     (smoothstep) over the last 3 s; the gun's sway scaled by swayShellShockScale the same way
//   the screen (0x3002e900): the last frame blended over this one over screenBlendTime ms,
//     shortened over the last screenBlendFadeTime
//   stunned (syscall 0x57) while it lasts: pmove slows the move
#include "bg.h"
#include "cg_player.h"
#include "common.h"
#include "net.h"
#include "renderer.h"
#include "snd.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

enum { C_SCREEN_BLEND_TIME, C_SCREEN_BLEND_FADE_TIME, C_KICK_PERIOD, C_KICK_RADIUS, C_SOUND, C_SOUND_FADE_IN,
       C_SOUND_FADE_OUT, C_LOOP_FADE, C_LOOP_END_DELAY, C_ROOM, C_WET, C_MOD_END_DELAY, C_VOLUME, // 10 volumes
       C_MOUSE = C_VOLUME + 10, C_MAX_PITCH, C_MAX_YAW, C_SENS, C_MOUSE_FADE, NUM_CVARS };
static const struct {
	const char *name, *value;
} cvar_defs[NUM_CVARS] = {{"cg_shock_screenBlendTime", "0.4"},
			  {"cg_shock_screenBlendFadeTime", "1"},
			  {"cg_shock_viewKickPeriod", ".75"},
			  {"cg_shock_viewKickRadius", ".05"},
			  {"cg_shock_sound", "1"},
			  {"cg_shock_soundFadeInTime", "0.25"},
			  {"cg_shock_soundFadeOutTime", "2.5"},
			  {"cg_shock_soundLoopFadeTime", "1.5"},
			  {"cg_shock_soundLoopEndDelay", "-3.0"},
			  {"cg_shock_soundRoomType", "underwater"},
			  {"cg_shock_soundWetLevel", "0.5"},
			  {"cg_shock_soundModEndDelay", "2"},
			  {"cg_shock_volume_auto", "0.1"},
			  {"cg_shock_volume_menu", "1.0"},
			  {"cg_shock_volume_weapon", "0.5"},
			  {"cg_shock_volume_voice", "0.2"},
			  {"cg_shock_volume_item", "0.1"},
			  {"cg_shock_volume_body", "0.1"},
			  {"cg_shock_volume_local", "1.0"},
			  {"cg_shock_volume_music", "1.0"},
			  {"cg_shock_volume_announcer", "1.0"},
			  {"cg_shock_volume_shellshock", "1.0"},
			  {"cg_shock_mouse", "1"},
			  {"cg_shock_mouse_maxpitchspeed", "90"},
			  {"cg_shock_mouse_maxyawspeed", "90"},
			  {"cg_shock_mouse_sensitivityscale", "0.5"},
			  {"cg_shock_mouse_fadeTime", "2"}};
static cvar_t *cvars[NUM_CVARS];
// the volume cvars' channels as 0x3002eb30 stores them (quirks.md: weapon/voice/item/body crossed)
static const int volume_channel[10] = {SND_AUTO, SND_CMENU, SND_ITEM, SND_BODY, SND_VOICE, SND_WEAPON, SND_LOCAL,
				       SND_MUSIC, SND_ANNOUNCER, SND_SHELLSHOCK};

typedef struct { // 0x7c bytes in the original
	int kick_fade;
	float kick_rate, kick_radius; // per ms
	int blend_fade, blend_time, sound, fade_in, fade_out;
	float wet;
	char room[16];
	float volume[SND_NUM_CHANNELS];
	int mod_end_delay, loop_fade, loop_end_delay, mouse, mouse_fade;
	float sens, max_pitch, max_yaw;
} shock_t;
static shock_t shocks[16];
static int local_start, local_duration; // cg_shellshock's
static int end_time, blending; // shellshock_end's start (0x3020d5bc); the screen was saved (0x3020d5cc)
static float sens_scale = 1, kick[2];
static const shock_t *cur; // this frame's (0x3020d5b0) and its time
static int cur_start, cur_duration;

static int ms(float seconds) { return (int)lrint(seconds * 1000 + 9.313226e-10); }
static int ms_min1(float seconds) { return ms(seconds) < 1 ? 1 : ms(seconds); }
static float clamp01(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }

static void register_cvars(void)
{
	if (!cvars[0])
		for (int i = 0; i < NUM_CVARS; i++)
			cvars[i] = Cvar_Get(cvar_defs[i].name, cvar_defs[i].value, CVAR_CHEAT);
}

// the cvars from scripts/<name>.shock (0x438eb0): "name value" lines, // comments; 0 if one is missing
static int load_file(const char *name)
{
	register_cvars();
	char path[128];
	snprintf(path, sizeof path, "scripts/%s.shock", name);
	void *buf;
	if (FS_ReadFile(path, &buf) < 0) {
		Com_Printf("^1couldn't open '%s'\n", path);
		return 0;
	}
	char seen[NUM_CVARS] = {0};
	int count = 0;
	for (const char *p = buf; *p;) {
		char key[64] = "", value[256] = "";
		p += strspn(p, " \t\r");
		if (p[0] == '/' && p[1] == '/')
			p += strcspn(p, "\n");
		else if (*p && *p != '\n') {
			int n = (int)strcspn(p, " \t\r\n");
			snprintf(key, sizeof key, "%.*s", n, p);
			p += n;
			p += strspn(p, " \t\r");
			if (*p == '"') {
				n = (int)strcspn(++p, "\"\n");
				snprintf(value, sizeof value, "%.*s", n, p);
				p += n + (p[n] == '"');
			} else {
				n = (int)strcspn(p, " \t\r\n");
				snprintf(value, sizeof value, "%.*s", n, p);
				p += n;
			}
			int i = 0;
			while (i < NUM_CVARS && Q_stricmp(key, cvar_defs[i].name))
				i++;
			if (i < NUM_CVARS) {
				Cvar_Set(cvar_defs[i].name, value);
				count += !seen[i], seen[i] = 1;
			} else
				Com_Printf("^3WARNING: unknown cvar '%s' in file '%s'\n", key, path);
			p += strcspn(p, "\n"); // the rest of the line
		}
		p += *p == '\n';
	}
	FS_FreeFile(buf);
	if (count == NUM_CVARS)
		return 1;
	Com_Printf("^1ERROR: the following cvars were not specified in file '%s'\n", path);
	for (int i = 0; i < NUM_CVARS; i++)
		if (!seen[i])
			Com_Printf("^1  %s\n", cvar_defs[i].name);
	return 0;
}

static void from_cvars(shock_t *s) // 0x3002eb30
{
	register_cvars();
	s->blend_fade = ms_min1(cvars[C_SCREEN_BLEND_FADE_TIME]->value);
	s->blend_time = ms_min1(cvars[C_SCREEN_BLEND_TIME]->value);
	s->kick_fade = 3000;
	float period = cvars[C_KICK_PERIOD]->value;
	s->kick_rate = 0.001f / (0.001f <= period ? period : 0.001f);
	s->kick_radius = cvars[C_KICK_RADIUS]->value;
	s->sound = cvars[C_SOUND]->integer != 0;
	s->fade_in = ms_min1(cvars[C_SOUND_FADE_IN]->value);
	s->fade_out = ms_min1(cvars[C_SOUND_FADE_OUT]->value);
	s->loop_fade = ms_min1(cvars[C_LOOP_FADE]->value);
	s->loop_end_delay = ms(cvars[C_LOOP_END_DELAY]->value);
	SDL_strlcpy(s->room, cvars[C_ROOM]->string, sizeof s->room);
	s->wet = clamp01(cvars[C_WET]->value);
	s->mod_end_delay = ms(cvars[C_MOD_END_DELAY]->value);
	for (int i = 0; i < 10; i++)
		s->volume[volume_channel[i]] = clamp01(cvars[C_VOLUME + i]->value);
	s->mouse = cvars[C_MOUSE]->integer != 0;
	s->mouse_fade = ms_min1(cvars[C_MOUSE_FADE]->value);
	s->max_pitch = cvars[C_MAX_PITCH]->value;
	s->max_yaw = cvars[C_MAX_YAW]->value;
	s->sens = cvars[C_SENS]->value;
}

int CG_RegisterShock(int slot, const char *name)
{
	if (slot < 0 || slot >= 16 || !load_file(name))
		return 0;
	from_cvars(&shocks[slot]);
	return 1;
}

// `cg_shellshock <seconds> [name]` (0x30013e70): slot 0 from the file or the cvars as they are
static void CG_ShellShock_f(void)
{
	if (Cmd_Argc() != 2 && Cmd_Argc() != 3) {
		Com_Printf("USAGE: cg_shellshock <duration> <filename?>\n");
		return;
	}
	if (Cmd_Argc() == 3 && !load_file(Cmd_Argv(2)))
		return;
	float seconds = (float)atof(Cmd_Argv(1));
	from_cvars(&shocks[0]);
	local_duration = ms(seconds);
	local_start = CL_ServerTime();
}

void CG_InitShock(void) // as the cgame starts (CG_RegisterCvars)
{
	if (cvars[0])
		return;
	register_cvars();
	Cmd_AddCommand("cg_shellshock", CG_ShellShock_f);
}

// ---- each frame

static void play(const char *alias, int start_ms)
{
	static const float origin[3];
	const snd_alias_t *a = S_PickAlias(alias, SND_GAME);
	if (a)
		S_PlayAlias(a, 1023, origin, start_ms);
}

static void sound_off(void) // 0x3002f190
{
	static const float ones[SND_NUM_CHANNELS] = {1, 1, 1, 1, 1, 1, 1, 1, 1, 1};
	S_FadeChannels(ones, 0);
	S_SetReverb("generic", 0, 0);
	if (end_time) {
		end_time = 0;
		play("shellshock_end_abort", 0);
	}
}

static void sound(const shock_t *s, int t, int duration, int time) // 0x3002f2d0
{
	if (!s->sound) {
		sound_off();
		return;
	}
	int left = s->mod_end_delay - t + s->fade_out + duration;
	float f;
	if (left < s->fade_out)
		f = (float)left / s->fade_out;
	else
		f = t >= s->fade_in ? 1 : (float)t / s->fade_in;
	f = f < 0 ? 0 : f;
	float vol[SND_NUM_CHANNELS];
	for (int k = 0; k < SND_NUM_CHANNELS; k++)
		vol[k] = (s->volume[k] - 1) * f + 1;
	S_FadeChannels(vol, 0);
	if (f == 0)
		S_SetReverb("generic", 0, 0);
	else
		S_SetReverb(s->room, f * s->wet, 0);
	int loop_left = s->loop_end_delay - t + s->loop_fade + duration;
	if (loop_left > 0) { // without a fade time the blend is the volume's fraction (as the original)
		if (s->loop_fade && (f = 1 - (float)loop_left / s->loop_fade) < 0)
			f = 0;
		static const float origin[3];
		const snd_alias_t *a = S_PickAlias("shellshock_loop", SND_GAME), *b = S_PickAlias("shellshock_loop_silent", SND_GAME);
		if (a && b)
			S_PlayBlended(a, b, f, 1023, origin);
	}
	int end = s->loop_end_delay - t + time + duration;
	if (time < end) {
		if (end_time) {
			end_time = 0;
			play("shellshock_end_abort", 0);
		}
	} else if (end != end_time) {
		end_time = end;
		play("shellshock_end", time - end);
	}
}

static void mouse(const shock_t *s, int t, int duration) // 0x3002f5b0
{
	int left = duration - t;
	if (!s->mouse || left < 1) {
		sens_scale = 1;
		CL_SetMaxViewSpeeds(0, 0);
		return;
	}
	float f = left < s->mouse_fade ? (float)left / s->mouse_fade : 1;
	if (f != 1) {
		sens_scale = (s->sens - 1) * f + 1;
		CL_SetMaxViewSpeeds(1 / f * s->max_pitch, 1 / f * s->max_yaw);
	} else {
		sens_scale = s->sens;
		CL_SetMaxViewSpeeds(s->max_pitch, s->max_yaw);
	}
}

static const float kick_table[131][2] = { // 0x300608f8 (the first 3 repeated)
	{-0.563551009f, -0.0044300002f}, {-0.282061994f, -0.757933021f}, {0.413046986f, 0.244246006f}, {0.527894974f, -0.72389698f},
	{-0.329777002f, 0.669799984f}, {-0.394248009f, -0.763090014f}, {0.126206994f, 0.497768998f}, {0.00498599978f, -0.01413f},
	{0.55991298f, 0.112824999f}, {-0.333088994f, -0.573283017f}, {0.335404009f, -0.107175998f}, {-0.569060028f, -0.213140994f},
	{-0.166676f, 0.785084009f}, {0.299591988f, 0.0375929996f}, {-0.516866982f, 0.510758996f}, {0.138008997f, 0.0348230004f},
	{-0.156167001f, 0.829047978f}, {-0.999458015f, 0.0203169994f}, {0.30002901f, 0.252943993f}, {0.0302150007f, -0.295731992f},
	{-0.917361975f, -0.0507109985f}, {0.0441769995f, -0.269288987f}, {0.588424027f, 0.362576991f}, {-0.379913002f, 0.619213998f},
	{0.204431996f, -0.0194230005f}, {0.018499f, 0.468079001f}, {0.916186988f, -0.247878f}, {0.00379900006f, 0.108209997f},
	{0.0573629998f, 0.606239974f}, {0.324595004f, 0.158732995f}, {-0.130529001f, -0.183387995f}, {0.715672016f, -0.363858014f},
	{0.984257996f, 0.106095999f}, {-0.00331300008f, 0.34553501f}, {-0.320351005f, -0.573935986f}, {0.0634550005f, -0.00323899998f},
	{-0.570173025f, -0.759312987f}, {0.106455997f, 0.283726007f}, {-0.668163002f, 0.142388001f}, {-0.501119018f, -0.720005989f},
	{-0.253280997f, 0.524031997f}, {-0.0640840009f, -0.165942997f}, {-0.194672003f, 0.43355f}, {-0.281800002f, -0.417744011f},
	{0.0457860008f, 0.40298599f}, {0.105063997f, -0.558937013f}, {0.312243998f, 0.688318014f}, {-0.263294011f, -0.256810993f},
	{0.659186006f, 0.070671998f}, {0.0936250016f, -0.0468120016f}, {-0.875020027f, 0.288509011f}, {0.329358995f, 0.105940998f},
	{-0.181309f, 0.259864986f}, {0.261597008f, -0.0740699992f}, {-0.29608199f, 0.0318580009f}, {0.0385840014f, 0.565946996f},
	{-0.253444999f, -0.71786499f}, {-0.211835995f, 0.336521f}, {0.89012301f, 0.00494999997f}, {-0.97982502f, -0.170790002f},
	{0.0453459993f, 0.0222399998f}, {-0.345795989f, 0.522711992f}, {0.108525001f, 0.165424004f}, {-0.572795987f, -0.473399013f},
	{0.368604988f, -0.865844011f}, {0.0755710006f, -0.327702999f}, {-0.466352999f, -0.565594018f}, {-0.358837008f, 0.610301971f},
	{0.603883982f, 0.440023005f}, {0.00246499991f, -0.144448996f}, {-0.294914991f, 0.799969971f}, {-0.0283470005f, -0.112071f},
	{-0.00947200041f, 0.686061025f}, {0.0711499974f, 0.0199100003f}, {0.962689996f, 0.0249259993f}, {0.309208006f, 0.87154901f},
	{-0.123782001f, -0.31230101f}, {-0.433055013f, -0.895981014f}, {0.962495029f, -0.263776988f}, {-0.511460006f, -0.359477997f},
	{-0.044013001f, 0.0202099998f}, {-0.109339997f, -0.761229992f}, {0.171002999f, -0.107460998f}, {0.418911994f, 0.435294002f},
	{0.444940001f, -0.139642999f}, {0.518573999f, 0.365965009f}, {-0.506996989f, 0.655596972f}, {0.510524988f, 0.508961022f},
	{-0.296173006f, -0.67583698f}, {0.851332009f, 0.307191998f}, {-0.0084739998f, -0.188743994f}, {0.552703023f, 0.427085996f},
	{0.0803340003f, -0.00280499994f}, {0.0356560014f, 0.610991001f}, {0.770592988f, 0.398874015f}, {-0.522136986f, 0.32436201f},
	{0.00604500016f, 0.0427879989f}, {0.482455999f, 0.848994017f}, {0.226058006f, -0.522367001f}, {-0.674606025f, -0.547814012f},
	{-0.441998005f, 0.598839998f}, {-0.183956996f, -0.270233989f}, {0.518850029f, 0.634945989f}, {0.430386007f, 0.125257f},
	{-0.185496002f, -0.264459014f}, {0.0236900002f, 0.312977999f}, {-0.444287002f, 0.849928021f}, {0.291978002f, -0.897678971f},
	{-0.0458259992f, -0.0471279994f}, {-0.114246003f, 0.51197499f}, {0.738133013f, 0.607667029f}, {-0.786889017f, -0.384056985f},
	{0.182992995f, 0.265085995f}, {-0.399450004f, -0.30903101f}, {-0.482894987f, 0.265662014f}, {0.0596709996f, 0.0977599993f},
	{0.793174028f, -0.0159719996f}, {0.201657996f, 0.492444992f}, {-0.707370996f, -0.0261899997f}, {-0.320881993f, 0.372280002f},
	{0.572812974f, -0.537254989f}, {0.337619007f, 0.116292998f}, {-0.606536984f, 0.173372999f}, {-0.166593f, -0.335112005f},
	{-0.583993018f, 0.182916f}, {-0.573518991f, -0.623347998f}, {-0.39270699f, 0.449474007f}, {0.151473999f, 0.840400994f},
	{-0.563551009f, -0.0044300002f}, {-0.282061994f, -0.757933021f}, {0.413046986f, 0.244246006f}
};

static void view_kick(const shock_t *s, int t, int duration) // 0x3002f6b0
{
	int left = duration - t;
	if (left < 1) {
		kick[0] = kick[1] = 0;
		return;
	}
	float f = left < s->kick_fade ? (float)left / s->kick_fade : 1;
	float amp = (3 - (f + f)) * f * f * s->kick_radius;
	float phase = (float)t * s->kick_rate;
	int i = (int)lrintf(phase - 0.5f);
	float x = phase - (float)i;
	const float(*p)[2] = &kick_table[(duration * 61 + i) & 127];
	for (int k = 0; k < 2; k++) {
		float a = p[3][k] - p[2][k] + p[1][k] - p[0][k];
		kick[k] = ((p[2][k] - p[0][k] + (a * x + (p[0][k] - p[1][k] - a)) * x) * x + p[1][k]) * amp;
	}
}

void CG_ShockFrame(const playerstate_t *ps, int time)
{
	int index = ps ? ps->shellshock_index : 0;
	cur = &shocks[index >= 0 && index < 16 ? index : 0];
	cur_start = index ? ps->shellshock_time : local_start;
	cur_duration = index ? ps->shellshock_duration : local_duration;
	int t = time - cur_start;
	if (!cur_start || t < 0) { // 0x3002f270
		sound_off();
		sens_scale = 1;
		CL_SetMaxViewSpeeds(0, 0);
		kick[0] = kick[1] = 0;
		CL_SetStunned(0);
		return;
	}
	sound(cur, t, cur_duration, time);
	mouse(cur, t, cur_duration);
	view_kick(cur, t, cur_duration);
	CL_SetStunned(t < cur_duration);
}

float CG_ShockSensitivity(void) { return sens_scale; }

// 0x3002e7a0: forward turned toward (1, left kick, up kick), the axis rebuilt around it
void CG_ShockView(float angles[3])
{
	if (kick[0] == 0 && kick[1] == 0)
		return;
	float f[3] = {1, kick[0], kick[1]}, l[3], u[3];
	float n = sqrtf(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]);
	for (int k = 0; k < 3; k++)
		f[k] /= n;
	l[0] = -f[1], l[1] = f[0], l[2] = 0; // (0, 0, 1) x f
	n = sqrtf(l[0] * l[0] + l[1] * l[1]);
	l[0] /= n, l[1] /= n;
	u[0] = f[1] * l[2] - f[2] * l[1], u[1] = f[2] * l[0] - f[0] * l[2], u[2] = f[0] * l[1] - f[1] * l[0];
	float axis[3][3], out[3][3];
	R_AnglesToAxis(angles, axis);
	const float *m[3] = {f, l, u};
	for (int i = 0; i < 3; i++)
		for (int j = 0; j < 3; j++)
			out[i][j] = m[i][0] * axis[0][j] + m[i][1] * axis[1][j] + m[i][2] * axis[2][j];
	// back to angles (forward, left, up rows)
	float yaw = atan2f(out[0][1], out[0][0]), pitch = atan2f(-out[0][2], sqrtf(out[0][0] * out[0][0] + out[0][1] * out[0][1]));
	float roll = atan2f(out[1][2], out[2][2]);
	angles[0] = pitch * (180 / (float)M_PI), angles[1] = yaw * (180 / (float)M_PI), angles[2] = roll * (180 / (float)M_PI);
}

// 0x300361f0: the gun's sway scale, 1 + (swayShellShockScale - 1) * smoothstep of the kick's fade
float CG_ShockSwayScale(const weapon_info_t *w, int time)
{
	int left = cur ? cur_duration - time + cur_start : 0;
	if (left < 1)
		return 1;
	float f = left < cur->kick_fade ? (float)left / cur->kick_fade : 1;
	return (w->sway_shellshock - 1) * (3 - (f + f)) * f * f + 1;
}

// 0x3002e900, between the scene and the 2D
void CG_ShockScreen(int time)
{
	int left = cur ? cur_start - time + cur_duration : 0;
	if (!cur || !cur_start || cur_duration <= 0 || left <= 0) {
		blending = 0;
		return;
	}
	int blend = cur->blend_time;
	if (left < cur->blend_fade)
		blend = (int)lrintf((float)left / cur->blend_fade * cur->blend_time + 9.313226e-10f);
	if (blending)
		R_BlendSavedScreen(blend);
	R_SaveScreen();
	blending = 1;
}
