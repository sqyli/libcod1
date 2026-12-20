// libcod1 engine: client input -> usercmds, like the original's CL input (CoDMP.exe 0x40a490..0x40b8d0).
// Buttons are Q3 kbuttons: up to two keys hold one, a press/release carries the key and its time,
// and the movement keys count the part of the frame they were held (CL_KeyState). The stance
// lives in the cvar cl_stance (0 stand, 1 crouch, 2 prone; the cgame resets it on respawn),
// overridden while +movedown or +prone is held (cl_stanceTemp). Aiming down the sights is
// cl_run == +speed held (default binds: MOUSE2 "toggle cl_run").
#include <math.h>
#include "bg.h"
#include "common.h"
#include "con.h"
#include "net.h"
#include "ui_menu.h"
#include <stdlib.h>
#include <string.h>

typedef struct {
	int down[2];	   // keys holding it, -1 = typed at the console
	unsigned downtime; // when it went down, 0 = at the start of the frame
	unsigned msec;	   // held this long since the last command (released presses)
	int active, was_pressed;
} kbutton_t;

static kbutton_t in_left, in_right, in_forward, in_back, in_lookup, in_lookdown, in_moveleft, in_moveright, in_strafe,
	in_speed, in_jump, in_movedown, in_up;
static kbutton_t in_buttons[8], in_wbuttons[8]; // usercmd buttons / wbuttons bits
#define in_prone in_wbuttons[6] // its bit is then overridden by the stance
static float viewangles[3];			 // pitch (down positive), yaw, roll; degrees
static int frame_time, frame_msec, last_client = -1;
static int gostand_time;
static int in_mlooking;
static cvar_t *m_filter, *cl_mouseaccel, *cl_showmouserate, *cl_freelook;
static cvar_t *cl_stance, *cl_run, *cl_yawspeed, *cl_pitchspeed, *cl_anglespeedkey, *cl_gostandjumptime;

// in_keydebug: a button command as it arrives, the key's event time against the client's clock
static void key_debug(const kbutton_t *b)
{
	if (Cvar_VariableIntegerValue("in_keydebug"))
		Com_LogPrintf("button: %s %s, event time %s, now %d; held %d by keys %d %d\n", Cmd_Argv(0), Cmd_Argv(1), Cmd_Argv(2),
			   CL_RealTime(), b->active, b->down[0], b->down[1]);
}

static void key_down(kbutton_t *b)
{
	key_debug(b);
	const char *c = Cmd_Argv(1);
	int k = Cmd_Argc() > 1 && c[0] ? atoi(c) : -1;
	if (k == b->down[0] || k == b->down[1])
		return; // repeating
	if (!b->down[0])
		b->down[0] = k;
	else if (!b->down[1])
		b->down[1] = k;
	else {
		Com_Printf("Three keys down for a button!\n");
		return;
	}
	if (b->active)
		return;
	b->downtime = (unsigned)atoi(Cmd_Argc() > 2 ? Cmd_Argv(2) : "");
	b->active = b->was_pressed = 1;
}

static void key_up(kbutton_t *b)
{
	key_debug(b);
	const char *c = Cmd_Argv(1);
	if (Cmd_Argc() <= 1 || !c[0]) { // typed at the console: release it
		b->down[0] = b->down[1] = b->active = 0;
		return;
	}
	int k = atoi(c);
	if (b->down[0] == k)
		b->down[0] = 0;
	else if (b->down[1] == k)
		b->down[1] = 0;
	else
		return; // not holding it
	if (b->down[0] || b->down[1])
		return; // another key still holds it
	b->active = 0;
	unsigned up = (unsigned)atoi(Cmd_Argc() > 2 ? Cmd_Argv(2) : "");
	b->msec += up ? up - b->downtime : (unsigned)frame_msec / 2;
}

// the part of the frame the button was held, 0..1 (0x40a5a0)
static double key_state(kbutton_t *b)
{
	int msec = (int)b->msec;
	b->msec = 0;
	if (b->active) {
		if (!b->downtime)
			msec = frame_time;
		else
			msec += frame_time - (int)b->downtime;
		b->downtime = (unsigned)frame_time;
	}
	double v = (double)msec / (unsigned)frame_msec;
	return v < 0 ? 0 : v > 1 ? 1 : v;
}

static int stance_locked(void) { return in_prone.active || in_movedown.active; }
static void stance_set(const char *v) { Cvar_Set("cl_stance", v); }
static void stance_temp(void) { Cvar_Set("cl_stanceTemp", stance_locked() ? "1" : "0"); }

#define KB(name, b)                                                                                                    \
	static void name##_down(void) { key_down(b); }                                                                \
	static void name##_up(void) { key_up(b); }
KB(left, &in_left)
KB(right, &in_right)
KB(forward, &in_forward)
KB(back, &in_back)
KB(lookup, &in_lookup)
KB(lookdown, &in_lookdown)
KB(moveleft, &in_moveleft)
KB(moveright, &in_moveright)
KB(strafe, &in_strafe)
KB(speed, &in_speed)
KB(attack, &in_buttons[0])
KB(dropweapon, &in_buttons[2])
KB(melee, &in_buttons[5])
KB(activate, &in_buttons[6])
KB(reload, &in_wbuttons[3])
KB(leanleft, &in_wbuttons[4])
KB(leanright, &in_wbuttons[5])

// standing: jump; crouched: stand up; prone: crouch (0x40a670)
static void moveup_down(void)
{
	key_down(&in_up);
	if (stance_locked())
		return;
	if (cl_stance->integer > 1)
		stance_set("1");
	else if (cl_stance->integer > 0)
		stance_set("0");
	else
		key_down(&in_jump);
}

static void moveup_up(void)
{
	key_up(&in_up);
	key_up(&in_jump);
}

static void movedown_down(void) { key_down(&in_movedown), stance_temp(); }
static void movedown_up(void) { key_up(&in_movedown), stance_temp(); }
static void prone_down(void) { key_down(&in_prone), stance_temp(); }
static void prone_up(void) { key_up(&in_prone), stance_temp(); }

// standing (or a second press within cl_goStandJumpTime): jump; else stand up (0x40ad40)
static void gostand_down(void)
{
	key_down(&in_up);
	int jt = cl_gostandjumptime->integer;
	if (jt > 0 ? frame_time - gostand_time < jt : !cl_stance->integer) {
		key_down(&in_jump);
		gostand_time = 0;
		return;
	}
	gostand_time = frame_time;
	if (!stance_locked())
		stance_set("0");
}

static void lowerstance_f(void)
{
	if (!stance_locked() && cl_stance->integer < 2)
		stance_set(cl_stance->integer < 1 ? "1" : "2");
}

static void raisestance_f(void)
{
	if (!stance_locked() && cl_stance->integer > 0)
		stance_set(cl_stance->integer > 1 ? "1" : "0");
}

static void togglecrouch_f(void)
{
	if (!stance_locked())
		stance_set(cl_stance->integer != 1 ? "1" : "0");
}

static void toggleprone_f(void)
{
	if (!stance_locked())
		stance_set(cl_stance->integer != 2 ? "2" : "0");
}

static void goprone_f(void)
{
	if (!stance_locked())
		stance_set("2");
}

static void gocrouch_f(void)
{
	if (!stance_locked())
		stance_set("1");
}

static void setangles_f(void)
{
	if (Cmd_Argc() < 3) {
		Com_Printf("usage: setangles <pitch> <yaw> [roll]\n");
		return;
	}
	for (int i = 0; i < 3; i++)
		viewangles[i] = atof(Cmd_Argv(i + 1));
}

// what the cgame does on a respawn (CG_Respawn 0x30028a70) and at its start
void CL_ResetStance(void)
{
	Cvar_Set("cl_stance", "0");
	Cvar_Set("cl_run", "1");
}

static void centerview_f(void), mlook_down(void), mlook_up(void);

void CL_InitInput(void)
{
	static const struct {
		const char *name;
		xcommand_t down, up;
	} kb[] = {
		{"moveup", moveup_down, moveup_up},	   {"movedown", movedown_down, movedown_up},
		{"left", left_down, left_up},		   {"right", right_down, right_up},
		{"forward", forward_down, forward_up},	   {"back", back_down, back_up},
		{"lookup", lookup_down, lookup_up},	   {"lookdown", lookdown_down, lookdown_up},
		{"strafe", strafe_down, strafe_up},	   {"moveleft", moveleft_down, moveleft_up},
		{"moveright", moveright_down, moveright_up}, {"speed", speed_down, speed_up},
		{"attack", attack_down, attack_up},	   {"melee", melee_down, melee_up},
		{"activate", activate_down, activate_up},   {"reload", reload_down, reload_up},
		{"leanleft", leanleft_down, leanleft_up},   {"leanright", leanright_down, leanright_up},
		{"dropweapon", dropweapon_down, dropweapon_up}, {"prone", prone_down, prone_up},
		{"gostand", gostand_down, moveup_up},
	};
	char name[32];
	for (size_t i = 0; i < sizeof kb / sizeof *kb; i++) {
		snprintf(name, sizeof name, "+%s", kb[i].name);
		Cmd_AddCommand(name, kb[i].down);
		name[0] = '-';
		Cmd_AddCommand(name, kb[i].up);
	}
	Cmd_AddCommand("lowerstance", lowerstance_f);
	Cmd_AddCommand("raisestance", raisestance_f);
	Cmd_AddCommand("togglecrouch", togglecrouch_f);
	Cmd_AddCommand("toggleprone", toggleprone_f);
	Cmd_AddCommand("goprone", goprone_f);
	Cmd_AddCommand("gocrouch", gocrouch_f);
	Cmd_AddCommand("setangles", setangles_f);
	Cmd_AddCommand("centerview", centerview_f);
	Cmd_AddCommand("+mlook", mlook_down);
	Cmd_AddCommand("-mlook", mlook_up);
	cl_yawspeed = Cvar_Get("cl_yawspeed", "140", CVAR_ARCHIVE);
	cl_pitchspeed = Cvar_Get("cl_pitchspeed", "140", CVAR_ARCHIVE);
	cl_anglespeedkey = Cvar_Get("cl_anglespeedkey", "1.5", 0);
	cl_run = Cvar_Get("cl_run", "1", CVAR_TEMP);
	cl_stance = Cvar_Get("cl_stance", "0", CVAR_TEMP);
	Cvar_Get("cl_stanceTemp", "0", CVAR_TEMP);
	cl_gostandjumptime = Cvar_Get("cl_goStandJumpTime", "0", CVAR_ARCHIVE);
	Cvar_Get("sensitivity", "5", CVAR_ARCHIVE);
	Cvar_Get("m_pitch", "0.022", CVAR_ARCHIVE);
	Cvar_Get("m_yaw", "0.022", CVAR_ARCHIVE);
	m_filter = Cvar_Get("m_filter", "0", CVAR_ARCHIVE);
	cl_mouseaccel = Cvar_Get("cl_mouseAccel", "0", CVAR_ARCHIVE);
	cl_showmouserate = Cvar_Get("cl_showmouserate", "0", 0);
	cl_freelook = Cvar_Get("cl_freelook", "1", CVAR_ARCHIVE);
	Cvar_Get("m_side", "0.25", CVAR_ARCHIVE);
	Cvar_Get("m_forward", "0.25", CVAR_ARCHIVE);
}

static int mounted; // the last command's playerstate was on a turret (EF_TURRET)

// the cgame's (CL_CgameSystemCalls): 0x55 its sensitivity scale (zoom * shell shock), 0xf0 max
// view speeds in degrees per second (shell shock; 0 none), 0x57 stunned (shell shock: wbuttons 0x04,
// pmove slows the move to 0.4)
static float sens_scale = 1, max_speed[2];
static int stunned;
void CL_SetSensitivity(float scale) { sens_scale = scale; }
void CL_SetMaxViewSpeeds(float pitch, float yaw) { max_speed[0] = pitch, max_speed[1] = yaw; }
void CL_SetStunned(int on) { stunned = on; }

static int move(kbutton_t *b, float scale) { return (int)(key_state(b) * scale); } // truncated (_ftol2)
static signed char clamp_move(int v) { return (signed char)(v < -128 ? -128 : v > 127 ? 127 : v); }

// the mouse's motion summed over the frame (CL_MouseEvent), two frames kept for m_filter
static float mouse_dx[2], mouse_dy[2];
static int mouse_index;
void CL_MouseMove(float dx, float dy) { mouse_dx[mouse_index] += dx, mouse_dy[mouse_index] += dy; }

// at most frame msec x the max view speed (if any) either way
static float speed_limit(float d, float max_speed)
{
	if (max_speed == 0)
		return d;
	float limit = (float)(unsigned)frame_msec * max_speed * 0.001f;
	return d < -limit ? -limit : d > limit ? limit : d;
}

// CL_MouseMove 0x40b240, once per command: m_filter averages this frame's motion with the last's;
// the scale is the cgame's (zoom x shell shock) x (sensitivity + cl_mouseAccel x the motion's
// rate per msec), on a turret a fixed 2.5 across and twice the motion up and down; none with
// PMF_IGNORE_INPUT. Across: the yaw (m_yaw), +strafe moves sideways (m_side) instead; up and
// down: the pitch (m_pitch) with +mlook or cl_freelook and no +strafe, else forward and back
// (m_forward). The max view speeds limit the turn; no pitch limit here (pmove clamps the view
// through delta_angles)
static void mouse_move(usercmd_t *c, const playerstate_t *ps)
{
	float mx, my;
	if (m_filter->integer)
		mx = (mouse_dx[0] + mouse_dx[1]) * 0.5f, my = (mouse_dy[0] + mouse_dy[1]) * 0.5f;
	else
		mx = mouse_dx[mouse_index], my = mouse_dy[mouse_index];
	mouse_index ^= 1;
	mouse_dx[mouse_index] = mouse_dy[mouse_index] = 0;
	// (the original's frames last at least 1 ms; ours can repeat a millisecond: no rate then)
	float rate = frame_msec ? (float)sqrt((double)mx * mx + (double)my * my) / (float)(unsigned)frame_msec : 0;
	float accel = sens_scale * (rate * cl_mouseaccel->value + Cvar_VariableValue("sensitivity"));
	if (rate != 0 && cl_showmouserate->integer)
		Com_Printf("%f : %f\n", rate, accel);
	if (ps && ps->pm_flags & PMF_IGNORE_INPUT)
		return;
	if (mounted)
		accel = 2.5f, my += my;
	else
		my *= accel;
	mx *= accel;
	if (mx == 0 && my == 0)
		return;
	if (in_strafe.active)
		c->right = clamp_move(c->right + (int)(mx * Cvar_VariableValue("m_side")));
	else
		viewangles[1] -= speed_limit(mx * Cvar_VariableValue("m_yaw"), max_speed[1]);
	if ((in_mlooking || cl_freelook->integer) && !in_strafe.active)
		viewangles[0] += speed_limit(my * Cvar_VariableValue("m_pitch"), max_speed[0]);
	else
		c->forward = clamp_move(c->forward - (int)(my * Cvar_VariableValue("m_forward")));
}

// centerview 0x40ab60 (and -mlook without cl_freelook): the pitch back level, against the
// snapshot's delta angles
static void centerview_f(void)
{
	const playerstate_t *ps = CL_SnapPlayerState();
	if (ps)
		viewangles[0] = -((float)ps->delta_angles[0] * (360.0f / 65536));
}
static void mlook_down(void) { in_mlooking = 1; }
static void mlook_up(void)
{
	in_mlooking = 0;
	if (!cl_freelook->integer)
		centerview_f();
}


// +left/+right/+lookup/+lookdown turn (CL_AdjustAngles 0x40ade0)
static void adjust_angles(void)
{
	// ponytail: the original scales by the client frame's msec, ours by the time since the last command
	float speed = (float)frame_msec * (in_speed.active ? cl_anglespeedkey->value : 1) * 0.001f;
	if (!in_strafe.active) {
		viewangles[1] -= (float)key_state(&in_right) * cl_yawspeed->value * speed;
		viewangles[1] += (float)key_state(&in_left) * cl_yawspeed->value * speed;
	}
	viewangles[0] -= (float)key_state(&in_lookup) * cl_pitchspeed->value * speed;
	viewangles[0] += (float)key_state(&in_lookdown) * cl_pitchspeed->value * speed;
}

// buttons from their kbuttons, held or pressed since the last command (CL_CmdButtons 0x40b600)
static void cmd_buttons(usercmd_t *c)
{
	for (int i = 0; i < 8; i++) {
		if (in_buttons[i].active || in_buttons[i].was_pressed)
			c->buttons |= 1 << i;
		in_buttons[i].was_pressed = 0;
		if (in_wbuttons[i].active || in_wbuttons[i].was_pressed)
			c->wbuttons |= 1 << i;
		in_wbuttons[i].was_pressed = 0;
	}
	// talking while a key catcher is up (console, chat, a menu) unless cl_bypassMouseInput: pmove
	// then takes no input and others see the chat icon (EF_TALK)
	if ((Con_IsOpen() || Con_ChatOpen() || UI_Active()) && !Cvar_VariableIntegerValue("cl_bypassMouseInput"))
		c->buttons |= BUTTON_TALK;
	if (stunned) // (0x40b600)
		c->wbuttons |= WBUTTON_STUNNED;
}

// stance bits, ADS, moves (CL_KeyMove 0x40ae90); ps NULL before the first snapshot
static void key_move(usercmd_t *c, const playerstate_t *ps)
{
	int wb = c->wbuttons & 0x3f;
	if (in_prone.active)
		wb |= WBUTTON_PRONE | 2;
	else if (in_movedown.active)
		wb |= WBUTTON_CROUCH | 2;
	else
		wb |= cl_stance->integer == 1 ? WBUTTON_CROUCH : cl_stance->integer == 2 ? WBUTTON_PRONE : 0;
	c->wbuttons = (uint8_t)wb;
	if (cl_run->integer == in_speed.active)
		c->buttons |= BUTTON_ADS;
	else
		c->buttons &= ~BUTTON_ADS;
	int side = 0, up = 0, fwd;
	if (in_strafe.active)
		side = move(&in_right, 127) + move(&in_left, -127);
	side += move(&in_moveright, 127) + move(&in_moveleft, -127);
	int pm_type = ps ? ps->pm_type : 0;
	if (pm_type == PM_NOCLIP || pm_type == PM_UFO || pm_type == PM_SPECTATOR)
		up = move(&in_up, 127);
	up += move(&in_jump, 127);
	if (wb & WBUTTON_CROUCH) {
		if (in_movedown.active)
			up += move(&in_movedown, -127);
		else
			up -= 127;
	} else if (wb & WBUTTON_PRONE)
		up -= 127;
	fwd = move(&in_forward, 127) + move(&in_back, -127);
	if (ps && ps->eflags & 0xc000) // on a turret
		return;
	c->forward = clamp_move(fwd);
	c->right = clamp_move(side);
	c->up = clamp_move(up);
}

static float angle_delta[3];
void CL_SetAngleDelta(const float delta[3]) { memcpy(angle_delta, delta, sizeof angle_delta); }

void CL_CreateCmd(usercmd_t *c, int server_time, const playerstate_t *ps)
{
	if (ps && ps->client_num != last_client) { // a respawn for the cgame (following someone else)
		if (last_client >= 0)
			CL_ResetStance();
		last_client = ps->client_num;
	}
	mounted = ps && ps->eflags & 0xc000;
	int now = CL_RealTime();
	frame_msec = now - frame_time; // CL_CreateNewCommands 0x40b8d0
	if (frame_msec > 200)
		frame_msec = 200;
	frame_time = now;
	adjust_angles();
	memset(c, 0, sizeof *c);
	c->server_time = server_time;
	cmd_buttons(c);
	key_move(c, ps);
	mouse_move(c, ps);
	for (int i = 0; i < 3; i++) // CL_FinishMove 0x40b690: plus the cgame's delta (recoil)
		c->angles[i] = ANGLE2SHORT(viewangles[i] + angle_delta[i]);
	if (Cvar_VariableValue("cl_bot"))
		CL_BotCmd(c);
}
