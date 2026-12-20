// libcod1 engine: script movers (g_scr_mover_mp.c 0x200354a0..0x200369e0). script_brushmodel/model/origin
// move and rotate only from scripts: moveto/rotateto take a total time and optional accel/decel
// times and become up to three trajectories in a row (TR_ACCELERATE to pos1, TR_LINEAR_STOP to
// pos2, TR_DECELERATE to pos3), chained by Reached_ScriptMover; "movedone"/"rotatedone" at the end.
// The DLL keeps each stage's state in the door fields: the origin's in speed/wait/delay and
// pos1..3, the angles' in closespeed/angle/random and movedir/rotate/target_angles.
// Float operations as the DLL's x87 code (53-bit: double here) with its float stores.
#include "g_local.h"
#include "server.h"
#include <math.h>

// the stage times and the stages' end points of one trajectory (origin or angles)
typedef struct {
	float *speed, *wait, *delay; // top speed; the linear and the decel stage's seconds
	float *pos1, *pos2, *pos3;   // where accel, linear and decel end
} mover_stages_t;

static mover_stages_t pos_stages(gentity_t *e)
{
	return (mover_stages_t){&e->speed, &e->wait, &e->delay, e->pos1, e->pos2, e->pos3};
}

static mover_stages_t apos_stages(gentity_t *e)
{
	return (mover_stages_t){&e->closespeed, &e->angle, &e->random, e->movedir, e->rotate, e->target_angles};
}

// a linear stage's delta: d * 1000 / duration. The DLL keeps the quotient on the x87 stack for x
// and reloads its float for y and z; z's d is a float (st ran out)
static void linear_delta(trajectory_t *tr, double dx, double dy, float dz)
{
	double k = 1000.0f / (double)tr->duration;
	float kf = (float)k;
	tr->delta[0] = (float)(k * dx);
	tr->delta[1] = (float)((double)kf * dy);
	tr->delta[2] = (float)((double)kf * dz);
}

// ScriptMover_Updatemove 0x200354a0: the next stage when one ends; 1 when the move is over
static int ScriptMover_Updatemove(trajectory_t *tr, const mover_stages_t *m)
{
	if (tr->type == TR_ACCELERATE && *m->wait > 0) {
		tr->time = level.time;
		tr->duration = (int)((double)*m->wait * 1000.0f);
		VectorCopy(m->pos1, tr->base);
		tr->type = TR_LINEAR_STOP;
		linear_delta(tr, (double)m->pos2[0] - m->pos1[0], (double)m->pos2[1] - m->pos1[1], m->pos2[2] - m->pos1[2]);
		return 0;
	}
	if ((tr->type == TR_ACCELERATE || tr->type == TR_LINEAR_STOP) && *m->delay > 0) {
		tr->time = level.time;
		tr->duration = (int)((double)*m->delay * 1000.0f);
		VectorCopy(m->pos2, tr->base);
		float dir[3];
		VectorSubtract(m->pos3, m->pos2, dir);
		VectorNormalize(dir);
		tr->type = TR_DECELERATE;
		for (int i = 0; i < 3; i++)
			tr->delta[i] = dir[i] * *m->speed;
		return 0;
	}
	if (tr->type == TR_GRAVITY)
		BG_EvaluateTrajectory(tr, level.time, tr->base);
	else
		VectorCopy(m->pos3, tr->base);
	tr->time = level.time;
	tr->type = TR_STATIONARY;
	return 1;
}

// Reached_ScriptMover 0x20035640
static void Reached_ScriptMover(gentity_t *ent)
{
	if (ent->s.pos.type && ent->s.pos.time + ent->s.pos.duration <= level.time) {
		mover_stages_t m = pos_stages(ent);
		int done = ScriptMover_Updatemove(&ent->s.pos, &m);
		BG_EvaluateTrajectory(&ent->s.pos, level.time, ent->r.current_origin);
		SV_LinkEntity((sv_gentity_t *)ent);
		if (done)
			Scr_NotifyNum(ent->s.number, 0, scr_const.movedone, 0);
	}
	if (ent->s.apos.type && ent->s.apos.time + ent->s.apos.duration <= level.time) {
		mover_stages_t m = apos_stages(ent);
		int done = ScriptMover_Updatemove(&ent->s.apos, &m);
		BG_EvaluateTrajectory(&ent->s.apos, level.time, ent->r.current_angles);
		SV_LinkEntity((sv_gentity_t *)ent);
		if (done) {
			float *a = ent->r.current_angles;
			a[0] = G_AngleNormalize180(a[0]);
			a[1] = G_AngleNormalize360(a[1]);
			a[2] = G_AngleNormalize180(a[2]);
			Scr_NotifyNum(ent->s.number, 0, scr_const.rotatedone, 0);
		}
	}
}

// ScriptMover_SetupMove 0x200357c0: to dest in total seconds, accelerating for accel and slowing
// down for decel; cur is the origin or the angles. The distance is taken from cur before the
// running trajectory updates it.
static void ScriptMover_SetupMove(trajectory_t *tr, const float dest[3], float total, float accel, float decel,
				  float *cur, const mover_stages_t *m)
{
	float d[3];
	VectorSubtract(dest, cur, d);
	if (tr->type)
		BG_EvaluateTrajectory(tr, level.time, cur);
	if (accel == 0 && decel == 0) {
		tr->time = level.time;
		tr->duration = (int)((double)total * 1000.0f);
		*m->wait = total;
		*m->delay = 0;
		VectorCopy(dest, m->pos3);
		double k = 1000.0f / (double)tr->duration;
		VectorCopy(cur, tr->base);
		tr->type = TR_LINEAR_STOP;
		for (int i = 0; i < 3; i++)
			tr->delta[i] = (float)((double)d[i] * k);
		BG_EvaluateTrajectory(tr, level.time, cur);
		return;
	}
	*m->wait = (float)((double)total - accel - decel);
	*m->delay = decel;
	double len = sqrt((double)d[2] * d[2] + (double)d[1] * d[1] + (double)d[0] * d[0]);
	float v = (float)((len + len) / ((double)total + total - accel - decel));
	*m->speed = v;
	float vel[3];
	G_VectorNormalize2(d, vel);
	for (int i = 0; i < 3; i++)
		vel[i] = v * vel[i];
	if (accel != 0) {
		tr->time = level.time;
		tr->duration = (int)((double)accel * 1000.0f);
		VectorCopy(cur, tr->base);
		VectorCopy(vel, tr->delta);
		tr->type = TR_ACCELERATE;
		BG_EvaluateTrajectory(tr, level.time + tr->duration, m->pos1);
	} else {
		VectorCopy(cur, m->pos1);
		tr->time = level.time;
		VectorCopy(cur, tr->base);
		if (*m->wait != 0) {
			tr->duration = (int)((double)*m->wait * 1000.0f);
			tr->type = TR_LINEAR_STOP;
			double w = *m->wait;
			linear_delta(tr, (double)vel[0] * w, (double)vel[1] * w, (float)((double)vel[2] * w));
		} else {
			tr->duration = (int)((double)*m->delay * 1000.0f);
			VectorCopy(vel, tr->delta);
			tr->type = TR_DECELERATE;
		}
	}
	for (int i = 0; i < 3; i++)
		m->pos2[i] = (float)((double)vel[i] * *m->wait + m->pos1[i]);
	VectorCopy(dest, m->pos3);
	BG_EvaluateTrajectory(tr, level.time, cur);
}

// ScriptMover_SetupMoveSpeed 0x20035af0: at vel (per second) for total seconds, the same stages
static void ScriptMover_SetupMoveSpeed(trajectory_t *tr, const float vel[3], float total, float accel, float decel,
				       float *cur, const mover_stages_t *m)
{
	if (tr->type)
		BG_EvaluateTrajectory(tr, level.time, cur);
	if (accel == 0 && decel == 0) {
		tr->time = level.time;
		tr->duration = (int)((double)total * 1000.0f);
		*m->wait = total;
		*m->delay = 0;
		VectorCopy(cur, tr->base);
		VectorCopy(vel, tr->delta);
		tr->type = TR_LINEAR_STOP;
		BG_EvaluateTrajectory(tr, level.time, cur);
		BG_EvaluateTrajectory(tr, level.time + tr->duration, m->pos3);
		return;
	}
	*m->wait = (float)((double)total - accel - decel);
	*m->delay = decel;
	*m->speed = (float)sqrt(((double)vel[2] * vel[2] + (double)vel[1] * vel[1]) + (double)vel[0] * vel[0]);
	tr->time = level.time;
	VectorCopy(cur, tr->base);
	VectorCopy(vel, tr->delta);
	if (accel != 0) {
		tr->duration = (int)((double)accel * 1000.0f);
		tr->type = TR_ACCELERATE;
		BG_EvaluateTrajectory(tr, level.time + tr->duration, m->pos1);
	} else {
		VectorCopy(cur, m->pos1);
		if (*m->wait != 0) {
			tr->duration = (int)((double)*m->wait * 1000.0f);
			tr->type = TR_LINEAR_STOP;
		} else {
			tr->duration = (int)((double)*m->delay * 1000.0f);
			tr->type = TR_DECELERATE;
		}
	}
	for (int i = 0; i < 3; i++)
		m->pos2[i] = (float)((double)*m->wait * vel[i] + m->pos1[i]);
	if (*m->delay != 0) {
		trajectory_t decel_tr = {TR_DECELERATE, level.time, (int)((double)*m->delay * 1000.0f), {0}, {0}};
		VectorCopy(m->pos2, decel_tr.base);
		VectorCopy(vel, decel_tr.delta);
		BG_EvaluateTrajectory(&decel_tr, level.time + decel_tr.duration, m->pos3);
	} else
		VectorCopy(m->pos2, m->pos3);
	BG_EvaluateTrajectory(tr, level.time, cur);
}

// ScriptMover_Move 0x20035df0, ScriptMover_Rotate 0x20035ec0, ScriptMover_RotateSpeed 0x20035f20
static void ScriptMover_Move(gentity_t *ent, const float dest[3], float total, float accel, float decel)
{
	mover_stages_t m = pos_stages(ent);
	ScriptMover_SetupMove(&ent->s.pos, dest, total, accel, decel, ent->r.current_origin, &m);
	SV_LinkEntity((sv_gentity_t *)ent);
}

static void ScriptMover_Rotate(gentity_t *ent, const float dest[3], float total, float accel, float decel)
{
	mover_stages_t m = apos_stages(ent);
	ScriptMover_SetupMove(&ent->s.apos, dest, total, accel, decel, ent->r.current_angles, &m);
	SV_LinkEntity((sv_gentity_t *)ent);
}

// ScriptMover_GravityMove 0x20035e50: thrown at vel for total seconds
static void ScriptMover_GravityMove(gentity_t *ent, const float vel[3], float total)
{
	trajectory_t *tr = &ent->s.pos;
	tr->time = level.time;
	tr->duration = (int)((double)total * 1000.0f);
	VectorCopy(ent->r.current_origin, tr->base);
	VectorCopy(vel, tr->delta);
	tr->type = TR_GRAVITY;
	BG_EvaluateTrajectory(tr, level.time, ent->r.current_origin);
	SV_LinkEntity((sv_gentity_t *)ent);
}

// InitScriptMover 0x20035f80
static void InitScriptMover(gentity_t *ent)
{
	G_SpawnConstantLight(ent);
	VectorCopy(ent->r.current_origin, ent->s.pos.base);
	ent->s.pos.type = TR_STATIONARY;
	ent->s.apos.type = TR_STATIONARY;
	VectorCopy(ent->r.current_angles, ent->s.apos.base);
	ent->flags |= FL_SUPPORTS_LINKTO;
	ent->reached = Reached_ScriptMover;
	ent->r.svflags = 0x80;
	ent->s.etype = ET_SCRIPTMOVER;
}

void SP_script_brushmodel(gentity_t *ent) // 0x200360f0
{
	SV_SetBrushModel((sv_gentity_t *)ent);
	InitScriptMover(ent);
	ent->r.contents = 1;
	SV_LinkEntity((sv_gentity_t *)ent);
}

void SP_script_model(gentity_t *ent) // 0x20036120
{
	G_DObjUpdate(ent);
	InitScriptMover(ent);
	ent->r.svflags |= 4;
	ent->r.contents = 0x2080;
	SV_LinkEntity((sv_gentity_t *)ent);
}

void SP_script_origin(gentity_t *ent) // 0x20036160: visible only as a light
{
	InitScriptMover(ent);
	ent->r.contents = 0;
	SV_LinkEntity((sv_gentity_t *)ent);
	if (ent->s.constant_light)
		ent->s.eflags |= EF_NODRAW;
	else
		ent->r.svflags |= 1;
}

// -- the methods (0x20055860)

// the method's entity (the DLL takes the plain number)
static gentity_t *ScriptEnt_Get(int entnum)
{
	if ((unsigned)entnum >= MAX_GENTITIES)
		Scr_Error("%i is not a valid entity number", entnum);
	gentity_t *e = &g_entities[entnum];
	if (e->classname != scr_const.script_brushmodel && e->classname != scr_const.script_model &&
	    e->classname != scr_const.script_origin)
		Scr_Error("entity %i is not a script_brushmodel, script_model, or script_origin", entnum);
	return e;
}

// ScriptEntCmdGetCommandTimes 0x200361a0: total time, [accel time, [decel time]]
static void ScriptEntCmdGetCommandTimes(float *total, float *accel, float *decel)
{
	*total = Scr_GetFloat(1);
	if (*total <= 0)
		Scr_ParamError(1, "total time must be positive");
	int n = Scr_GetNumParam();
	*accel = *decel = 0;
	if (n >= 3) {
		*accel = Scr_GetFloat(2);
		if (*accel < 0)
			Scr_ParamError(2, "accel time must be nonnegative");
		if (n > 3) {
			*decel = Scr_GetFloat(3);
			if (*decel < 0)
				Scr_ParamError(3, "decel time must be nonnegative");
		}
	}
	if (*total < (float)((double)*accel + *decel))
		Scr_Error("accel time plus decel time is greater than total time");
}

static void ScriptEntCmd_MoveTo(int entref) // 0x20036270
{
	gentity_t *e = ScriptEnt_Get(entref);
	if (e->flags & FL_TEAMSLAVE)
		return;
	float dest[3], total, accel, decel;
	Scr_GetVector(0, dest);
	ScriptEntCmdGetCommandTimes(&total, &accel, &decel);
	ScriptMover_Move(e, dest, total, accel, decel);
}

static void ScriptEntCmd_GravityMove(int entref) // 0x20036330
{
	gentity_t *e = ScriptEnt_Get(entref);
	if (e->flags & FL_TEAMSLAVE)
		return;
	float vel[3];
	Scr_GetVector(0, vel);
	ScriptMover_GravityMove(e, vel, Scr_GetFloat(1));
}

// ScriptEnt_MoveAxis 0x200363e0 / ScriptEnt_RotateAxis 0x20036630: by a distance along one axis
static void ScriptEnt_MoveAxis(int entref, int axis, int rotate)
{
	gentity_t *e = ScriptEnt_Get(entref);
	if (e->flags & FL_TEAMSLAVE)
		return;
	float by = Scr_GetFloat(0), total, accel, decel, dest[3];
	ScriptEntCmdGetCommandTimes(&total, &accel, &decel);
	VectorCopy(rotate ? e->r.current_angles : e->r.current_origin, dest);
	dest[axis] = by + dest[axis];
	(rotate ? ScriptMover_Rotate : ScriptMover_Move)(e, dest, total, accel, decel);
}

static void ScriptEntCmd_MoveX(int entref) { ScriptEnt_MoveAxis(entref, 0, 0); }
static void ScriptEntCmd_MoveY(int entref) { ScriptEnt_MoveAxis(entref, 1, 0); }
static void ScriptEntCmd_MoveZ(int entref) { ScriptEnt_MoveAxis(entref, 2, 0); }
static void ScriptEntCmd_RotatePitch(int entref) { ScriptEnt_MoveAxis(entref, 0, 1); }
static void ScriptEntCmd_RotateYaw(int entref) { ScriptEnt_MoveAxis(entref, 1, 1); }
static void ScriptEntCmd_RotateRoll(int entref) { ScriptEnt_MoveAxis(entref, 2, 1); }

// rotateto 0x20036500: the nearest way round to each angle
static void ScriptEntCmd_RotateTo(int entref)
{
	gentity_t *e = ScriptEnt_Get(entref);
	if (e->flags & FL_TEAMSLAVE)
		return;
	float to[3], dest[3], total, accel, decel;
	Scr_GetVector(0, to);
	ScriptEntCmdGetCommandTimes(&total, &accel, &decel);
	for (int i = 0; i < 3; i++)
		dest[i] = (float)((double)G_AngleDelta(to[i], e->r.current_angles[i]) + e->r.current_angles[i]);
	ScriptMover_Rotate(e, dest, total, accel, decel);
}

static void ScriptEntCmd_RotateVelocity(int entref) // 0x20036750
{
	gentity_t *e = ScriptEnt_Get(entref);
	if (e->flags & FL_TEAMSLAVE)
		return;
	float vel[3], total, accel, decel;
	Scr_GetVector(0, vel);
	ScriptEntCmdGetCommandTimes(&total, &accel, &decel);
	mover_stages_t m = apos_stages(e);
	ScriptMover_SetupMoveSpeed(&e->s.apos, vel, total, accel, decel, e->r.current_angles, &m);
	SV_LinkEntity((sv_gentity_t *)e);
}

// solid 0x20036810 / notsolid 0x200368c0: brush models only (others: a developer print). No relink.
static void ScriptEnt_SetSolid(int entref, int contents)
{
	gentity_t *e = ScriptEnt_Get(entref);
	if (e->classname == scr_const.script_origin)
		G_DPrintf("cannot use the solid/notsolid commands on a script_origin entity");
	else if (e->classname == scr_const.script_model)
		G_DPrintf("cannot use the solid/notsolid commands on a script_model entity");
	else
		e->r.contents = contents;
}

static void ScriptEntCmd_Solid(int entref) { ScriptEnt_SetSolid(entref, 1); }
static void ScriptEntCmd_NotSolid(int entref) { ScriptEnt_SetSolid(entref, 0); }

static const scr_method_def_t scriptent_methods[] = {
	{"moveto", ScriptEntCmd_MoveTo}, {"movex", ScriptEntCmd_MoveX}, {"movey", ScriptEntCmd_MoveY},
	{"movez", ScriptEntCmd_MoveZ}, {"movegravity", ScriptEntCmd_GravityMove}, {"rotateto", ScriptEntCmd_RotateTo},
	{"rotatepitch", ScriptEntCmd_RotatePitch}, {"rotateyaw", ScriptEntCmd_RotateYaw},
	{"rotateroll", ScriptEntCmd_RotateRoll}, {"rotatevelocity", ScriptEntCmd_RotateVelocity},
	{"solid", ScriptEntCmd_Solid}, {"notsolid", ScriptEntCmd_NotSolid},
};

// ScriptEnt_GetMethod 0x20036970
const scr_method_def_t *ScriptEnt_GetMethod(const char **name)
{
	return Scr_FindMethodIn(scriptent_methods, sizeof scriptent_methods / sizeof *scriptent_methods, name);
}
