// libcod1 engine: the GSC virtual machine (retail scr_vm.cpp, scr_variable.cpp): values, objects,
// threads and their scheduling, the interpreter. Semantics follow the original (docs/engine-notes.md
// "GSC"): casts and operators as CastWeakerPair/CheckEquality, the 24-bit clock, threads due at one
// time run newest queued first, a notify's waiters wake in start order after the notifier's step,
// a runtime error below developer 1 leaves the failed instruction's result undefined and runs on.
#include "scr_local.h"
#include <ctype.h>
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

scr_getfunction_t scr_game_getfunction, scr_game_getmethod;
scr_objectfield_t scr_game_setfield, scr_game_getfield;

void *scr_builtins[1024];
int scr_num_builtins;

int Scr_RegisterBuiltin(void *fn)
{
	for (int i = 0; i < scr_num_builtins; i++)
		if (scr_builtins[i] == fn)
			return i;
	if (scr_num_builtins == (int)(sizeof scr_builtins / sizeof *scr_builtins))
		Com_Error("Scr_RegisterBuiltin: too many builtins");
	scr_builtins[scr_num_builtins] = fn;
	return scr_num_builtins++;
}

const char *const var_typename[VAR_COUNT] = {"undefined", "string", "localized string", "vector", "float", "int",
					     "codepos", "object", "key/value", "function", "stack", "animation",
					     "thread", "entity", "struct", "array", "dead thread", "dead entity",
					     "dead object"};

// ---- objects: 16-bit ids (0 = none), reference counted

#define MAX_OBJECTS 65536
#define KEY_FIELD 0ull	 // struct/entity fields: lowercase name handle
#define KEY_INT 1ull	 // array index
#define KEY_STRING 2ull	 // array key string (exact)
#define MAKE_KEY(kind, v) ((kind) << 32 | (uint32_t)(v))

typedef struct fiber_s fiber_t;

typedef struct {
	uint64_t key;
	scr_value_t val;
} child_t;

typedef struct {
	fiber_t *fiber;
	uint16_t event; // lowercase name
	uint8_t endon;
} reg_t;

typedef struct {
	uint8_t type; // VAR_THREAD..VAR_DEADOBJECT, 0 = free
	int refs;
	uint16_t classnum;
	int entnum;
	child_t *children;
	int num, cap;
	int *hash; // index + 1 into children, open addressing
	int hash_cap;
	reg_t *regs; // waittill/endon registrations on this object, in start order
	int num_regs, regs_cap;
	fiber_t *fiber; // VAR_THREAD
} object_t;

static object_t *objects;
static uint16_t free_ids[MAX_OBJECTS];
static int num_free_ids;
static int num_objects;

static int vm_inited;
static int loading_scripts;

int Scr_ObjectType(uint16_t id) { return id ? objects[id].type : VAR_UNDEFINED; }

static uint16_t alloc_object(int type)
{
	if (!num_free_ids)
		Com_Error("exceeded maximum number of script variables");
	uint16_t id = free_ids[--num_free_ids];
	memset(&objects[id], 0, sizeof objects[id]);
	objects[id].type = (uint8_t)type;
	objects[id].refs = 0;
	num_objects++;
	return id;
}

static void kill_fiber(fiber_t *f);
static void terminate_notify_list(uint16_t id);
static void release_children(object_t *o);

static void free_object(uint16_t id)
{
	object_t *o = &objects[id];
	terminate_notify_list(id);
	release_children(o);
	free(o->children);
	free(o->hash);
	free(o->regs);
	memset(o, 0, sizeof *o);
	free_ids[num_free_ids++] = id;
	num_objects--;
}

void Scr_AddRefToObject(uint16_t id)
{
	if (id)
		objects[id].refs++;
}

void Scr_RemoveRefToObject(uint16_t id)
{
	if (!id)
		return;
	if (--objects[id].refs <= 0 && objects[id].type)
		free_object(id);
}

void Scr_AddRefToValue(const scr_value_t *v)
{
	if (v->type == VAR_STRING || v->type == VAR_ISTRING)
		SL_AddRefToString(v->u.str);
	else if (v->type == VAR_OBJECT)
		Scr_AddRefToObject(v->u.obj);
}

static void release_ref(scr_ref_t *r);

void Scr_RemoveRefToValue(const scr_value_t *v)
{
	if (v->type == VAR_REF)
		release_ref((scr_ref_t *)&v->u.ref);
	else if (v->type == VAR_STRING || v->type == VAR_ISTRING)
		SL_RemoveRefToString(v->u.str);
	else if (v->type == VAR_OBJECT)
		Scr_RemoveRefToObject(v->u.obj);
}

static void release_key(uint64_t key)
{
	if (key >> 32 == KEY_STRING)
		SL_RemoveRefToString((uint16_t)key);
}

static void release_children(object_t *o)
{
	// values may free other objects (and so touch this array): take them out first
	child_t *c = o->children;
	int n = o->num;
	o->children = NULL, o->num = o->cap = 0;
	free(o->hash);
	o->hash = NULL, o->hash_cap = 0;
	for (int i = 0; i < n; i++) {
		release_key(c[i].key);
		Scr_RemoveRefToValue(&c[i].val);
	}
	free(c);
}

static unsigned key_hash(uint64_t key) { return (unsigned)((key * 0x9E3779B97F4A7C15ull) >> 40); }

static void rehash(object_t *o, int cap)
{
	free(o->hash);
	o->hash = calloc((size_t)cap, sizeof *o->hash);
	o->hash_cap = cap;
	for (int i = 0; i < o->num; i++) {
		unsigned h = key_hash(o->children[i].key) & (unsigned)(cap - 1);
		while (o->hash[h])
			h = (h + 1) & (unsigned)(cap - 1);
		o->hash[h] = i + 1;
	}
}

static child_t *find_child(uint16_t id, uint64_t key)
{
	object_t *o = &objects[id];
	if (!o->hash_cap) {
		for (int i = 0; i < o->num; i++)
			if (o->children[i].key == key)
				return &o->children[i];
		return NULL;
	}
	unsigned mask = (unsigned)o->hash_cap - 1;
	for (unsigned h = key_hash(key) & mask; o->hash[h]; h = (h + 1) & mask)
		if (o->children[o->hash[h] - 1].key == key)
			return &o->children[o->hash[h] - 1];
	return NULL;
}

// the child for key, created undefined when missing (takes a key string reference)
static child_t *get_child(uint16_t id, uint64_t key)
{
	child_t *c = find_child(id, key);
	if (c)
		return c;
	object_t *o = &objects[id];
	if (o->num == o->cap) {
		o->cap = o->cap ? o->cap * 2 : 4;
		o->children = realloc(o->children, (size_t)o->cap * sizeof *o->children);
	}
	if (key >> 32 == KEY_STRING)
		SL_AddRefToString((uint16_t)key);
	c = &o->children[o->num++];
	c->key = key;
	c->val.type = VAR_UNDEFINED;
	if (o->num > 8 && o->num * 2 > o->hash_cap)
		rehash(o, o->hash_cap ? o->hash_cap * 2 : 32);
	else if (o->hash_cap) {
		unsigned mask = (unsigned)o->hash_cap - 1, h = key_hash(key) & mask;
		while (o->hash[h])
			h = (h + 1) & mask;
		o->hash[h] = o->num;
	}
	return c;
}

static void remove_child(uint16_t id, uint64_t key)
{
	child_t *c = find_child(id, key);
	if (!c)
		return;
	object_t *o = &objects[id];
	scr_value_t v = c->val;
	release_key(c->key);
	*c = o->children[--o->num]; // ponytail: swap-remove (no script sees array order)
	if (o->hash_cap)
		rehash(o, o->hash_cap);
	Scr_RemoveRefToValue(&v);
}

static uint16_t alloc_array(void) { return alloc_object(VAR_ARRAY); }

uint16_t Scr_AllocArray(void) // 0x471580: one reference, the caller's
{
	uint16_t id = alloc_array();
	objects[id].refs = 1;
	return id;
}

static void copy_array(uint16_t from, uint16_t to)
{
	object_t *o = &objects[from];
	for (int i = 0; i < o->num; i++) {
		child_t *c = get_child(to, o->children[i].key);
		o = &objects[from];
		c->val = o->children[i].val;
		Scr_AddRefToValue(&c->val);
	}
}

// ---- runtime errors

typedef struct fiber_s {
	uint16_t thread; // VAR_THREAD object
	scr_value_t *stack;
	int sp, stack_cap;
	struct frame_s {
		int pc, base, func;
		scr_value_t self;
	} *frames;
	int num_frames, frames_cap;
	int op_pc;	 // where the current instruction starts (error recovery)
	int op_sp;
	int state;	 // FIBER_*
	int due;	 // FIBER_WAIT_TIME
	int killed;	 // ended while on the native stack: unwinds at the next check
	int running;	 // on the native stack (in run_fiber)
	scr_value_t *wake_args; // a waittill's notify arguments, pushed when it resumes
	int num_wake_args;
	int waittill_outs;
	uint16_t wait_obj; // FIBER_WAIT_NOTIFY
	uint16_t *reg_objs; // objects holding this fiber's registrations
	int num_reg_objs, reg_objs_cap;
	struct fiber_s *next_due; // time queue
	struct fiber_s *prev_all, *next_all;
} fiber_t;

enum { FIBER_RUN, FIBER_WAIT_TIME, FIBER_WAIT_NOTIFY, FIBER_DEAD };

static fiber_t *all_fibers;
static fiber_t *cur_fiber; // the innermost running one
static jmp_buf *error_jump; // the innermost run's recovery point
static char error_message[1024];

static void print_runtime_error(const char *msg)
{
	int dev = Cvar_VariableIntegerValue("developer");
	if (!dev && !Cvar_VariableIntegerValue("logfile"))
		return;
	Com_Printf("******* script runtime error *******\n%s", msg);
	if (cur_fiber) {
		const char *file, *text;
		int pos, line = Scr_SourceLine(cur_fiber->op_pc, &file, &text, &pos);
		if (line) {
			int start = pos;
			while (start > 0 && text[start - 1] != '\n')
				start--;
			int end = start;
			while (text[end] && text[end] != '\n' && text[end] != '\r')
				end++;
			Com_Printf(": (file '%s.gsc', line %d)\n%.*s\n%*s*", file, line, end - start, text + start, pos - start, "");
		}
	}
	Com_Printf("\n************************************\n");
}

// Scr_Error 0x47df40: outside a script a plain ERR_DROP with the message; in one, developer 1 ends the
// game (ERR_DROP), below the instruction fails and the thread runs on
void Scr_Error(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(error_message, sizeof error_message, fmt, ap);
	va_end(ap);
	if (!error_jump) // no script running (the game's own calls): the message alone (0x47df40)
		Com_Error("%s", error_message);
	print_runtime_error(error_message);
	if (Cvar_VariableIntegerValue("developer"))
		Com_Error("script runtime error\n(see console for details)");
	longjmp(*error_jump, 1);
}

// ---- values

static int vec_eq(const float *a, const float *b) { return a[0] == b[0] && a[1] == b[1] && a[2] == b[2]; }

static uint16_t string_for_int(int i)
{
	char s[32];
	snprintf(s, sizeof s, "%i", i);
	return SL_GetString(s, 0);
}

static uint16_t string_for_float(float f)
{
	return SL_GetString(Q_MsvcFloat(f, 6, 1), 0); // %g: 1e-005
}

static uint16_t string_for_vector(const float *v)
{
	char s[128];
	snprintf(s, sizeof s, "(%s, %s, %s)", Q_MsvcFloat(v[0], 2, 0), Q_MsvcFloat(v[1], 2, 0), Q_MsvcFloat(v[2], 2, 0));
	return SL_GetString(s, 0);
}

static int is_zero(const char *s) // IsZero 0x475a?: the text spells 0
{
	if (*s <= ' ') {
		while (*s && *s <= ' ')
			s++;
		if (!*s)
			return 0;
	}
	if (*s == '-' || *s == '+')
		s++;
	if (*s == '0')
		return 1;
	return *s == '.' && s[1] == '0';
}

static void release(scr_value_t *v)
{
	Scr_RemoveRefToValue(v);
	v->type = VAR_UNDEFINED;
}

static int cast_bool(scr_value_t *v)
{
	if (v->type == VAR_INTEGER) {
		v->u.i = v->u.i != 0;
		return 1;
	}
	if (v->type == VAR_FLOAT) {
		v->type = VAR_INTEGER;
		v->u.i = v->u.f != 0.0f;
		return 1;
	}
	if (v->type == VAR_STRING) {
		const char *s = SL_ConvertToString(v->u.str);
		long n = atol(s);
		uint16_t h = v->u.str;
		if (n || is_zero(s)) {
			v->type = VAR_INTEGER, v->u.i = n != 0;
			SL_RemoveRefToString(h);
			return 1;
		}
		snprintf(error_message, sizeof error_message, "cannot cast \"%s\" to bool", s);
		release(v);
		return 0;
	}
	snprintf(error_message, sizeof error_message, "cannot cast %s to bool", var_typename[v->type]);
	release(v);
	return 0;
}

static int cast_int(scr_value_t *v)
{
	switch (v->type) {
	case VAR_INTEGER:
		return 1;
	case VAR_FLOAT:
		v->type = VAR_INTEGER, v->u.i = (int)v->u.f;
		return 1;
	case VAR_STRING: {
		const char *s = SL_ConvertToString(v->u.str);
		long n = atol(s);
		if (!n && !is_zero(s)) {
			snprintf(error_message, sizeof error_message, "cannot cast \"%s\" to int", s);
			release(v);
			return 0;
		}
		uint16_t h = v->u.str;
		v->type = VAR_INTEGER, v->u.i = (int)n;
		SL_RemoveRefToString(h);
		return 1;
	}
	}
	snprintf(error_message, sizeof error_message, "cannot cast %s to int", var_typename[v->type]);
	release(v);
	return 0;
}

static int cast_float(scr_value_t *v)
{
	switch (v->type) {
	case VAR_FLOAT:
		return 1;
	case VAR_INTEGER:
		v->type = VAR_FLOAT, v->u.f = (float)v->u.i;
		return 1;
	case VAR_STRING: {
		const char *s = SL_ConvertToString(v->u.str);
		double f = atof(s);
		if (f == 0.0 && !is_zero(s)) {
			snprintf(error_message, sizeof error_message, "cannot cast \"%s\" to float", s);
			release(v);
			return 0;
		}
		uint16_t h = v->u.str;
		v->type = VAR_FLOAT, v->u.f = (float)f;
		SL_RemoveRefToString(h);
		return 1;
	}
	}
	snprintf(error_message, sizeof error_message, "cannot cast %s to float", var_typename[v->type]);
	release(v);
	return 0;
}

static int cast_string(scr_value_t *v)
{
	switch (v->type) {
	case VAR_STRING:
		return 1;
	case VAR_INTEGER:
		v->u.str = string_for_int(v->u.i);
		break;
	case VAR_FLOAT:
		v->u.str = string_for_float(v->u.f);
		break;
	case VAR_VECTOR: {
		float vec[3] = {v->u.v[0], v->u.v[1], v->u.v[2]};
		v->u.str = string_for_vector(vec);
		break;
	}
	default:
		snprintf(error_message, sizeof error_message, "cannot cast %s to string", var_typename[v->type]);
		release(v);
		return 0;
	}
	v->type = VAR_STRING;
	return 1;
}

static void raise(void) // the message set by the caller (copied: Scr_Error formats into error_message)
{
	char msg[sizeof error_message];
	SDL_strlcpy(msg, error_message, sizeof msg);
	Scr_Error("%s", msg);
}

// CastWeakerPair: a number meeting a string becomes its text, an int meeting a float a float
static int cast_pair(scr_value_t *a, scr_value_t *b)
{
	int ta = a->type, tb = b->type;
	if (ta == tb)
		return 1;
	scr_value_t *lo = ta < tb ? a : b, *hi = ta < tb ? b : a;
	if (lo->type == VAR_STRING && (hi->type == VAR_VECTOR || hi->type == VAR_FLOAT || hi->type == VAR_INTEGER))
		return cast_string(hi);
	if (lo->type == VAR_FLOAT && hi->type == VAR_INTEGER) {
		hi->type = VAR_FLOAT, hi->u.f = (float)hi->u.i;
		return 1;
	}
	snprintf(error_message, sizeof error_message, "pair has unmatching types '%s' and '%s'", var_typename[ta], var_typename[tb]);
	release(a);
	release(b);
	return 0;
}

#define FLOAT_EQ_EPSILON 0.000001

// a == b (CheckEquality): result in a
static int check_equality(scr_value_t *a, scr_value_t *b, int not)
{
	if (!cast_pair(a, b))
		return 0;
	int eq;
	switch (a->type) {
	case VAR_UNDEFINED:
		eq = 1;
		break;
	case VAR_STRING:
	case VAR_ISTRING:
		eq = a->u.str == b->u.str;
		break;
	case VAR_VECTOR:
		eq = vec_eq(a->u.v, b->u.v);
		break;
	case VAR_FLOAT:
		eq = fabs((double)(a->u.f - b->u.f)) < FLOAT_EQ_EPSILON;
		break;
	case VAR_INTEGER:
		eq = a->u.i == b->u.i;
		break;
	case VAR_OBJECT:
		eq = a->u.obj == b->u.obj;
		break;
	case VAR_ANIMATION:
		eq = a->u.anim == b->u.anim;
		break;
	default:
		snprintf(error_message, sizeof error_message, "pair has unmatching types '%s' and '%s'", var_typename[a->type],
			 var_typename[b->type]);
		release(a);
		release(b);
		return 0;
	}
	release(a);
	release(b);
	a->type = VAR_INTEGER;
	a->u.i = not ? !eq : eq;
	return 1;
}

// ---- the game's class fields and entities

typedef struct {
	uint16_t id;	    // the class map object (its children: lowercase name -> offset)
	uint16_t entities;  // array: entnum -> entity object
} class_t;

static class_t classes[16];
static int num_classes;
static uint16_t level_id, anim_id;
static scr_value_t game_value; // `game`: an array value that lives across levels

static int class_offset(int classnum, uint16_t lower_name)
{
	if (classnum >= num_classes || !classes[classnum].id)
		return -1;
	child_t *c = find_child(classes[classnum].id, MAKE_KEY(KEY_FIELD, lower_name));
	return c ? c->val.u.i : -1;
}

// ---- the parameter stack the game reads (Scr_Get*) and writes (Scr_Add*)

static scr_value_t pstack[4096];
static int psp;		// next free
static int param_base;	// the current call's parameters: pstack[param_base..psp), index 0 on top
static int num_params;	// still unread by an Add
static int num_added;

// a Com_Error out of a running script (the frame loop's recovery): no run in progress any more
void Scr_AbortRuns(void)
{
	cur_fiber = NULL, error_jump = NULL;
	psp = param_base = num_params = num_added = 0;
}

static void push_param(const scr_value_t *v)
{
	if (psp == (int)(sizeof pstack / sizeof *pstack))
		Com_Error("Internal script stack overflow");
	pstack[psp++] = *v;
}

// the first Add releases the call's parameters (IncInParam)
static void add_value(const scr_value_t *v)
{
	while (num_params) {
		release(&pstack[--psp]);
		num_params--;
	}
	push_param(v);
	num_added++;
}

static scr_value_t *param(unsigned index)
{
	if (index >= (unsigned)num_params)
		Scr_Error("parameter %d does not exist", index + 1);
	return &pstack[psp - 1 - (int)index];
}

// ---- fibers

static int scr_clock; // 24-bit
#define CLOCK_MASK 0xffffff

typedef struct timeslot_s {
	int time;
	fiber_t *head;
	struct timeslot_s *next;
} timeslot_t;
static timeslot_t *slots; // ascending by insertion, any order of time

static timeslot_t *get_slot(int time, int create)
{
	timeslot_t **p = &slots;
	for (; *p; p = &(*p)->next)
		if ((*p)->time == time)
			return *p;
	if (!create)
		return NULL;
	timeslot_t *s = calloc(1, sizeof *s);
	s->time = time;
	*p = s;
	return s;
}

static void queue_fiber(fiber_t *f, int time) // newest first
{
	timeslot_t *s = get_slot(time, 1);
	f->due = time;
	f->next_due = s->head;
	s->head = f;
}

static void unqueue_fiber(fiber_t *f)
{
	timeslot_t *s = get_slot(f->due, 0);
	if (!s)
		return;
	for (fiber_t **p = &s->head; *p; p = &(*p)->next_due)
		if (*p == f) {
			*p = f->next_due;
			break;
		}
}

static fiber_t *new_fiber(const scr_value_t *self)
{
	fiber_t *f = calloc(1, sizeof *f);
	f->thread = alloc_object(VAR_THREAD);
	objects[f->thread].fiber = f;
	objects[f->thread].refs = 1; // the fiber's
	f->stack_cap = 64;
	f->stack = malloc((size_t)f->stack_cap * sizeof *f->stack);
	f->frames_cap = 8;
	f->frames = malloc((size_t)f->frames_cap * sizeof *f->frames);
	(void)self;
	f->next_all = all_fibers;
	if (all_fibers)
		all_fibers->prev_all = f;
	all_fibers = f;
	return f;
}

static void push(fiber_t *f, const scr_value_t *v)
{
	if (f->sp == f->stack_cap) {
		if (f->stack_cap >= 65536)
			Scr_Error("script stack overflow (too many embedded function calls)");
		f->stack_cap *= 2;
		f->stack = realloc(f->stack, (size_t)f->stack_cap * sizeof *f->stack);
	}
	f->stack[f->sp++] = *v;
}

// the fiber's registrations on obj: all, or (waittills_only) its waittill, the endons kept
static void remove_regs(fiber_t *f, uint16_t obj, int waittills_only)
{
	object_t *o = &objects[obj];
	int n = 0;
	for (int i = 0; i < o->num_regs; i++)
		if (o->regs[i].fiber != f || (waittills_only && o->regs[i].endon))
			o->regs[n++] = o->regs[i];
		else
			SL_RemoveRefToString(o->regs[i].event);
	o->num_regs = n;
}

static void remove_regs_of(fiber_t *f, uint16_t obj) { remove_regs(f, obj, 0); }

// objects a fiber registered on (its endons and its waittill)
static void unregister_fiber(fiber_t *f)
{
	for (int i = 0; i < f->num_reg_objs; i++)
		if (objects[f->reg_objs[i]].type)
			remove_regs_of(f, f->reg_objs[i]);
	f->num_reg_objs = 0;
}

static void free_fiber_values(fiber_t *f)
{
	for (int i = 0; i < f->sp; i++)
		release(&f->stack[i]);
	f->sp = 0;
	for (int i = 0; i < f->num_frames; i++)
		release(&f->frames[i].self);
	f->num_frames = 0;
	for (int i = 0; i < f->num_wake_args; i++)
		release(&f->wake_args[i]);
	free(f->wake_args);
	f->wake_args = NULL, f->num_wake_args = 0;
}

static void destroy_fiber(fiber_t *f)
{
	if (f->state == FIBER_WAIT_TIME)
		unqueue_fiber(f);
	unregister_fiber(f);
	free_fiber_values(f);
	f->state = FIBER_DEAD;
	objects[f->thread].type = VAR_DEADTHREAD;
	objects[f->thread].fiber = NULL;
	if (f->prev_all)
		f->prev_all->next_all = f->next_all;
	else
		all_fibers = f->next_all;
	if (f->next_all)
		f->next_all->prev_all = f->prev_all;
	uint16_t thread = f->thread;
	free(f->stack);
	free(f->frames);
	free(f->reg_objs);
	free(f);
	Scr_RemoveRefToObject(thread);
}

static void kill_fiber(fiber_t *f)
{
	if (f->state == FIBER_DEAD)
		return;
	if (f->running) { // on the native stack: it unwinds itself
		f->killed = 1;
		unregister_fiber(f);
		if (f->state == FIBER_WAIT_TIME)
			unqueue_fiber(f);
		return;
	}
	destroy_fiber(f);
}

// an object going away ends every thread waiting on it or endon'd to it (VM_TerminateNotifyList)
static void terminate_notify_list(uint16_t id)
{
	object_t *o = &objects[id];
	while (o->num_regs) {
		fiber_t *f = o->regs[0].fiber;
		kill_fiber(f);
		o = &objects[id];
		if (o->num_regs && o->regs[0].fiber == f) // still there (a running fiber): drop it by hand
			remove_regs_of(f, id);
	}
}

// ---- notify

static void wake(fiber_t *f, const scr_value_t *args, int argc)
{
	f->state = FIBER_WAIT_TIME; // queued for now: an endon before it runs takes it off the queue
	f->wait_obj = 0;
	f->num_wake_args = argc;
	f->wake_args = argc ? malloc((size_t)argc * sizeof *args) : NULL;
	for (int i = 0; i < argc; i++) {
		f->wake_args[i] = args[i];
		Scr_AddRefToValue(&args[i]);
	}
}

// args[0] is the notify's first argument
static void vm_notify(uint16_t obj, uint16_t event, const scr_value_t *args, int argc)
{
	object_t *o = &objects[obj];
	if (!o->num_regs)
		return;
	reg_t list[1024];
	int n = 0;
	for (int i = 0; i < o->num_regs && n < 1024; i++)
		if (o->regs[i].event == event)
			list[n++] = o->regs[i];
	// endons: every thread but the notifying one ends (retail: a thread survives its own)
	for (int i = 0; i < n; i++)
		if (list[i].endon && list[i].fiber != cur_fiber)
			kill_fiber(list[i].fiber);
	// waiters, newest first onto the queue: they run in start order
	fiber_t *woken[1024];
	int num_woken = 0;
	for (int i = 0; i < n; i++) {
		fiber_t *f = list[i].fiber;
		if (list[i].endon || f->state != FIBER_WAIT_NOTIFY || f->wait_obj != obj || f->killed)
			continue;
		if (f->waittill_outs < 0) { // waittillmatch: the values must match
			int want = -f->waittill_outs - 1, ok = want <= argc;
			for (int k = 0; k < want && ok; k++) {
				scr_value_t a = f->stack[f->sp - 1 - k], b = args[k];
				Scr_AddRefToValue(&a);
				Scr_AddRefToValue(&b);
				ok = check_equality(&a, &b, 0) && a.u.i;
			}
			if (!ok)
				continue;
		}
		woken[num_woken++] = f;
	}
	for (int i = num_woken - 1; i >= 0; i--) {
		fiber_t *f = woken[i];
		remove_regs(f, obj, 1); // VM_Notify: the bucket entry only, its endons stay
		wake(f, args, f->waittill_outs > 0 ? (argc < f->waittill_outs ? argc : f->waittill_outs) : 0);
		queue_fiber(f, scr_clock);
	}
}

static void add_reg(uint16_t obj, fiber_t *f, uint16_t event, int endon)
{
	object_t *o = &objects[obj];
	if (o->num_regs == o->regs_cap) {
		o->regs_cap = o->regs_cap ? o->regs_cap * 2 : 4;
		o->regs = realloc(o->regs, (size_t)o->regs_cap * sizeof *o->regs);
	}
	SL_AddRefToString(event);
	o->regs[o->num_regs++] = (reg_t){f, event, (uint8_t)endon};
	for (int i = 0; i < f->num_reg_objs; i++)
		if (f->reg_objs[i] == obj)
			return;
	if (f->num_reg_objs == f->reg_objs_cap) {
		f->reg_objs_cap = f->reg_objs_cap ? f->reg_objs_cap * 2 : 4;
		f->reg_objs = realloc(f->reg_objs, (size_t)f->reg_objs_cap * sizeof *f->reg_objs);
	}
	f->reg_objs[f->num_reg_objs++] = obj;
}

static uint16_t event_name(scr_value_t *v) // case-folded, +1 reference
{
	return SL_GetLowercaseString(SL_ConvertToString(v->u.str), 0);
}

void Scr_NotifyObject(uint16_t obj, uint16_t name, int argc) // args on the parameter stack
{
	scr_value_t args[256] = {0};
	int n = argc < 256 ? argc : 256;
	for (int i = 0; i < n; i++)
		args[i] = pstack[psp - 1 - i];
	uint16_t event = SL_GetLowercaseString(SL_ConvertToString(name), 0);
	vm_notify(obj, event, args, n);
	SL_RemoveRefToString(event);
	for (int i = 0; i < argc; i++)
		release(&pstack[--psp]);
	num_added = num_added > argc ? num_added - argc : 0; // the args were added values (delete: Scr_AddEntity, then a notify)
}

// ---- the interpreter

static int rd8(int pc) { return scr_code[pc]; }
static int rd16(int pc)
{
	uint16_t v;
	memcpy(&v, scr_code + pc, 2);
	return v;
}
static int rd32(int pc)
{
	int32_t v;
	memcpy(&v, scr_code + pc, 4);
	return v;
}

// operand bytes and the stack effect of each instruction (error recovery)
static int op_length(int op, int pc)
{
	switch (op) {
	case OP_INT: case OP_FLOAT: case OP_FUNCPTR: case OP_ANIMATION: case OP_JUMP: case OP_JUMP_FALSE:
	case OP_JUMP_FALSE_KEEP: case OP_JUMP_TRUE_KEEP:
		return 4;
	case OP_STRING: case OP_ISTRING: case OP_FIELD: case OP_REF_FIELD:
		return 2;
	case OP_LOCAL: case OP_REF_LOCAL: case OP_CALL_PTR: case OP_CALL_METHOD_PTR: case OP_THREAD_PTR:
	case OP_THREAD_METHOD_PTR: case OP_WAITTILL: case OP_WAITTILLMATCH: case OP_NOTIFY:
		return 1;
	case OP_CALL: case OP_CALL_METHOD: case OP_THREAD: case OP_THREAD_METHOD: case OP_BUILTIN: case OP_BUILTIN_METHOD:
		return 5;
	case OP_SWITCH: // count, default, end, then count x (type, value, target)
		return 10 + rd16(pc) * 9;
	}
	return 0;
}

static void op_effect(int op, int pc, int *pops, int *pushes)
{
	*pops = 0, *pushes = 0;
	switch (op) {
	case OP_UNDEF: case OP_INT: case OP_FLOAT: case OP_STRING: case OP_ISTRING: case OP_ANIMATION:
	case OP_FUNCPTR: case OP_SELF: case OP_LEVEL: case OP_GAME: case OP_ANIM: case OP_EMPTY_ARRAY: case OP_LOCAL:
	case OP_REF_LOCAL: case OP_REF_GAME:
		*pushes = 1;
		return;
	case OP_VECTOR:
		*pops = 3, *pushes = 1;
		return;
	case OP_FIELD: case OP_SIZE: case OP_REF_FIELD: case OP_NOT: case OP_BITNOT: case OP_NEG: case OP_CAST_INT:
	case OP_CAST_FLOAT: case OP_CAST_BOOL: case OP_JUMP_FALSE_KEEP: case OP_JUMP_TRUE_KEEP:
		*pops = 1, *pushes = 1;
		return;
	case OP_INDEX: case OP_REF_INDEX:
	case OP_OR: case OP_XOR: case OP_AND: case OP_EQ: case OP_NE: case OP_LT: case OP_GT: case OP_LE: case OP_GE:
	case OP_SHL: case OP_SHR: case OP_ADD: case OP_SUB: case OP_MUL: case OP_DIV: case OP_MOD:
		*pops = 2, *pushes = 1;
		return;
	case OP_POP: case OP_CLEAR: case OP_INC: case OP_DEC: case OP_JUMP_FALSE: case OP_SWITCH: case OP_WAIT:
		*pops = 1;
		return;
	case OP_STORE: case OP_ENDON:
		*pops = 2;
		return;
	case OP_WAITTILL:
		*pops = 2, *pushes = rd8(pc);
		return;
	case OP_WAITTILLMATCH: case OP_NOTIFY:
		*pops = rd8(pc) + 2;
		return;
	case OP_CALL: case OP_THREAD: case OP_BUILTIN:
		*pops = rd8(pc + 4), *pushes = 1;
		return;
	case OP_CALL_METHOD: case OP_THREAD_METHOD: case OP_BUILTIN_METHOD:
		*pops = rd8(pc + 4) + 1, *pushes = 1;
		return;
	case OP_CALL_PTR: case OP_THREAD_PTR:
		*pops = rd8(pc) + 1, *pushes = 1;
		return;
	case OP_CALL_METHOD_PTR: case OP_THREAD_METHOD_PTR:
		*pops = rd8(pc) + 2, *pushes = 1;
		return;
	}
}

static scr_value_t pop(fiber_t *f) { return f->stack[--f->sp]; }

static scr_value_t *top(fiber_t *f) { return &f->stack[f->sp - 1]; }

static void push_int(fiber_t *f, int i)
{
	scr_value_t v = {.type = VAR_INTEGER};
	v.u.i = i;
	push(f, &v);
}

static struct frame_s *frame(fiber_t *f) { return &f->frames[f->num_frames - 1]; }

// calls: the arguments are the top argc values, the first on top
static void enter_function(fiber_t *f, int func, int argc, const scr_value_t *self)
{
	scr_function_t *fn = &scr_functions[func];
	int base = f->sp - argc;
	for (int i = 0, j = argc - 1; i < j; i++, j--) { // slot i = argument i
		scr_value_t t = f->stack[base + i];
		f->stack[base + i] = f->stack[base + j];
		f->stack[base + j] = t;
	}
	while (f->sp > base + fn->num_params && f->sp > base + fn->num_locals) // extra arguments
		release(&f->stack[--f->sp]);
	scr_value_t undef = {.type = VAR_UNDEFINED};
	while (f->sp < base + fn->num_locals)
		push(f, &undef);
	if (f->num_frames == f->frames_cap) {
		if (f->frames_cap >= 512)
			Scr_Error("script stack overflow (too many embedded function calls)");
		f->frames_cap *= 2;
		f->frames = realloc(f->frames, (size_t)f->frames_cap * sizeof *f->frames);
	}
	struct frame_s *fr = &f->frames[f->num_frames++];
	fr->pc = fn->code;
	fr->base = base;
	fr->func = func;
	fr->self = *self;
	Scr_AddRefToValue(&fr->self);
}

static void run_fiber(fiber_t *f);

static int object_of(const scr_value_t *v, int want_entity)
{
	if (v->type != VAR_OBJECT)
		Scr_Error("%s is not %s", var_typename[v->type], want_entity ? "an entity" : "an object");
	int t = objects[v->u.obj].type;
	if (want_entity ? t != VAR_ENTITY : (t != VAR_STRUCT && t != VAR_ENTITY))
		Scr_Error("%s is not %s", var_typename[t], want_entity ? "an entity" : "an object");
	return v->u.obj;
}

// ---- fields and refs

static void get_entity_field(uint16_t obj, int offset, scr_value_t *out)
{
	int saved_base = param_base, saved_params = num_params, saved_added = num_added, saved_psp = psp;
	param_base = psp, num_params = 0, num_added = 0;
	scr_game_getfield(objects[obj].classnum, objects[obj].entnum, offset);
	out->type = VAR_UNDEFINED;
	if (num_added) {
		*out = pstack[psp - 1];
		psp--;
	}
	while (psp > saved_psp)
		release(&pstack[--psp]);
	param_base = saved_base, num_params = saved_params, num_added = saved_added;
}

static void set_entity_field(uint16_t obj, int offset, const scr_value_t *v) // takes v's reference
{
	int saved_base = param_base, saved_params = num_params, saved_added = num_added, saved_psp = psp;
	push_param(v);
	param_base = saved_psp, num_params = 1, num_added = 0;
	scr_game_setfield(objects[obj].classnum, objects[obj].entnum, offset);
	while (psp > saved_psp)
		release(&pstack[--psp]);
	param_base = saved_base, num_params = saved_params, num_added = saved_added;
}

static void get_field(uint16_t obj, uint16_t name, scr_value_t *out)
{
	object_t *o = &objects[obj];
	if (o->type == VAR_ENTITY) {
		int offset = class_offset(o->classnum, name);
		if (offset >= 0) {
			get_entity_field(obj, offset, out);
			return;
		}
	}
	child_t *c = find_child(obj, MAKE_KEY(KEY_FIELD, name));
	out->type = VAR_UNDEFINED;
	if (c) {
		*out = c->val;
		Scr_AddRefToValue(out);
	}
}

static scr_value_t *ref_slot(fiber_t *f, scr_ref_t *r) // NULL: an entity's code field
{
	switch (r->kind) {
	case 0: // local
		return &f->stack[frame(f)->base + r->obj];
	case 1: // game
		return &game_value;
	case 2: // field
		if (objects[r->obj].type == VAR_ENTITY && class_offset(objects[r->obj].classnum, (uint16_t)r->key) >= 0)
			return NULL;
		return &get_child(r->obj, MAKE_KEY(KEY_FIELD, (uint16_t)r->key))->val;
	default: // index
		return &get_child(r->obj, MAKE_KEY(r->key_type == VAR_INTEGER ? KEY_INT : KEY_STRING, (uint32_t)r->key))->val;
	}
}

static void release_ref(scr_ref_t *r)
{
	if (r->kind >= 2)
		Scr_RemoveRefToObject(r->obj);
	if (r->kind == 3 && r->key_type == VAR_STRING)
		SL_RemoveRefToString((uint16_t)r->key);
}

static void store_ref(fiber_t *f, scr_ref_t *r, scr_value_t *v) // takes v
{
	scr_value_t *slot = ref_slot(f, r);
	if (!slot) {
		set_entity_field(r->obj, class_offset(objects[r->obj].classnum, (uint16_t)r->key), v);
		return;
	}
	scr_value_t old = *slot;
	*slot = *v;
	Scr_RemoveRefToValue(&old);
}

static void load_ref(fiber_t *f, scr_ref_t *r, scr_value_t *out)
{
	scr_value_t *slot = ref_slot(f, r);
	if (!slot) {
		get_entity_field(r->obj, class_offset(objects[r->obj].classnum, (uint16_t)r->key), out);
		return;
	}
	*out = *slot;
	Scr_AddRefToValue(out);
}

static void clear_ref(fiber_t *f, scr_ref_t *r)
{
	scr_value_t undef = {.type = VAR_UNDEFINED};
	switch (r->kind) {
	case 2:
		if (!ref_slot(f, r)) {
			store_ref(f, r, &undef);
			return;
		}
		remove_child(r->obj, MAKE_KEY(KEY_FIELD, (uint16_t)r->key));
		return;
	case 3:
		remove_child(r->obj, MAKE_KEY(r->key_type == VAR_INTEGER ? KEY_INT : KEY_STRING, (uint32_t)r->key));
		return;
	}
	store_ref(f, r, &undef);
}

// container[key] as a place: the container becomes an array (or its own copy of one)
static void ref_index(fiber_t *f, scr_ref_t *container, scr_value_t *key, scr_ref_t *out)
{
	scr_value_t v;
	if (key->type != VAR_INTEGER && key->type != VAR_STRING)
		Scr_Error("%s is not an array index", var_typename[key->type]);
	if (key->type == VAR_INTEGER && (key->u.i < -0x800000 || key->u.i > 0x7fffff))
		Scr_Error("array index %d out of range", key->u.i);
	scr_value_t *slot = ref_slot(f, container);
	if (!slot) { // an entity's code field (the game's): its array in place (player.pers), never a copy
		get_entity_field(container->obj, class_offset(objects[container->obj].classnum, (uint16_t)container->key), &v);
		if (v.type != VAR_OBJECT || objects[v.u.obj].type != VAR_ARRAY) {
			release(&v);
			Scr_Error("%s is not an array", var_typename[v.type == VAR_OBJECT ? objects[v.u.obj].type : v.type]);
		}
		out->kind = 3;
		out->obj = v.u.obj; // the getter's reference
		out->key_type = (uint8_t)key->type;
		out->key = key->type == VAR_INTEGER ? key->u.i : key->u.str;
		if (key->type == VAR_STRING)
			SL_AddRefToString(key->u.str);
		return;
	}
	v = *slot;
	if (v.type == VAR_UNDEFINED) {
		uint16_t a = alloc_array();
		objects[a].refs = 1;
		slot->type = VAR_OBJECT, slot->u.obj = a;
	} else if (v.type == VAR_OBJECT && objects[v.u.obj].type == VAR_ARRAY) {
		if (objects[v.u.obj].refs > 1) { // shared: this place gets its own copy
			uint16_t a = alloc_array();
			objects[a].refs = 1;
			copy_array(v.u.obj, a);
			slot = ref_slot(f, container);
			slot->u.obj = a;
			Scr_RemoveRefToObject(v.u.obj);
		}
	} else if (v.type == VAR_STRING)
		Scr_Error("string characters cannot be individually changed");
	else if (v.type == VAR_VECTOR)
		Scr_Error("vector components cannot be individually changed");
	else
		Scr_Error("%s is not an array", var_typename[v.type == VAR_OBJECT ? objects[v.u.obj].type : v.type]);
	slot = ref_slot(f, container);
	out->kind = 3;
	out->obj = slot->u.obj;
	Scr_AddRefToObject(out->obj);
	out->key_type = (uint8_t)key->type;
	out->key = key->type == VAR_INTEGER ? key->u.i : key->u.str;
	if (key->type == VAR_STRING)
		SL_AddRefToString(key->u.str);
}

static void index_value(scr_value_t *c, scr_value_t *key, scr_value_t *out)
{
	out->type = VAR_UNDEFINED;
	if (c->type == VAR_OBJECT && objects[c->u.obj].type == VAR_ARRAY) {
		child_t *ch;
		if (key->type == VAR_INTEGER)
			ch = find_child(c->u.obj, MAKE_KEY(KEY_INT, (uint32_t)key->u.i));
		else if (key->type == VAR_STRING)
			ch = find_child(c->u.obj, MAKE_KEY(KEY_STRING, key->u.str));
		else
			Scr_Error("%s is not an array index", var_typename[key->type]);
		if (ch) {
			*out = ch->val;
			Scr_AddRefToValue(out);
		}
		return;
	}
	if (c->type == VAR_STRING) {
		if (key->type != VAR_INTEGER)
			Scr_Error("%s is not a string index", var_typename[key->type]);
		const char *s = SL_ConvertToString(c->u.str);
		if (key->u.i < 0 || key->u.i >= (int)strlen(s))
			Scr_Error("string index %d out of range", key->u.i);
		out->type = VAR_STRING;
		out->u.str = SL_GetStringOfLen(s + key->u.i, 1, 0);
		return;
	}
	if (c->type == VAR_VECTOR) {
		if (key->type != VAR_INTEGER)
			Scr_Error("%s is not a vector index", var_typename[key->type]);
		if (key->u.i < 0 || key->u.i > 2)
			Scr_Error("vector index %d out of range", key->u.i);
		out->type = VAR_FLOAT;
		out->u.f = c->u.v[key->u.i];
		return;
	}
	Scr_Error("%s is not an array", var_typename[c->type == VAR_OBJECT ? objects[c->u.obj].type : c->type]);
}


// ---- operators

static void binary(int op, scr_value_t *a, scr_value_t *b)
{
	if (op == OP_EQ || op == OP_NE) {
		if (!check_equality(a, b, op == OP_NE))
			raise();
		return;
	}
	if (op == OP_OR || op == OP_XOR || op == OP_AND || op == OP_SHL || op == OP_SHR) {
		if (a->type != VAR_INTEGER || b->type != VAR_INTEGER) {
			snprintf(error_message, sizeof error_message, "pair has unmatching types '%s' and '%s'", var_typename[a->type],
				 var_typename[b->type]);
			release(a);
			release(b);
			raise();
		}
		uint32_t x = (uint32_t)a->u.i, y = (uint32_t)b->u.i;
		a->u.i = op == OP_OR ? (int)(x | y) : op == OP_XOR ? (int)(x ^ y) : op == OP_AND ? (int)(x & y)
			: op == OP_SHL ? (int)(x << (y & 31)) : a->u.i >> (y & 31);
		return;
	}
	if (!cast_pair(a, b))
		raise();
	if (op >= OP_LT && op <= OP_GE) {
		int r;
		if (a->type == VAR_FLOAT) {
			float x = a->u.f, y = b->u.f;
			r = op == OP_LT ? x < y : op == OP_GT ? y < x : op == OP_LE ? x <= y : y <= x;
		} else if (a->type == VAR_INTEGER) {
			int x = a->u.i, y = b->u.i;
			r = op == OP_LT ? x < y : op == OP_GT ? y < x : op == OP_LE ? x <= y : y <= x;
		} else {
			snprintf(error_message, sizeof error_message, "pair has unmatching types '%s' and '%s'", var_typename[a->type],
				 var_typename[b->type]);
			release(a);
			release(b);
			raise();
		}
		a->type = VAR_INTEGER, a->u.i = r;
		return;
	}
	if (a->type == VAR_INTEGER) {
		int x = a->u.i, y = b->u.i;
		if ((op == OP_DIV || op == OP_MOD) && !y) {
			a->u.i = 0;
			Scr_Error("divide by 0");
		}
		a->u.i = op == OP_ADD ? (int)((unsigned)x + (unsigned)y) : op == OP_SUB ? (int)((unsigned)x - (unsigned)y)
			: op == OP_MUL ? (int)((unsigned)x * (unsigned)y) : op == OP_DIV ? (x == INT32_MIN && y == -1 ? x : x / y)
			: (y == -1 ? 0 : x % y);
		return;
	}
	if (a->type == VAR_FLOAT && op != OP_MOD) {
		float x = a->u.f, y = b->u.f;
		if (op == OP_DIV && y == 0.0f) {
			a->u.f = 0;
			Scr_Error("divide by 0");
		}
		a->u.f = op == OP_ADD ? x + y : op == OP_SUB ? x - y : op == OP_MUL ? x * y : x / y;
		return;
	}
	if (a->type == VAR_VECTOR && (op == OP_ADD || op == OP_SUB)) {
		for (int i = 0; i < 3; i++)
			a->u.v[i] = op == OP_ADD ? a->u.v[i] + b->u.v[i] : a->u.v[i] - b->u.v[i];
		return;
	}
	if (a->type == VAR_STRING && op == OP_ADD) {
		const char *x = SL_ConvertToString(a->u.str), *y = SL_ConvertToString(b->u.str);
		size_t lx = strlen(x), ly = strlen(y);
		if (lx + ly + 1 > 0x4000) {
			release(a);
			release(b);
			Scr_Error("string concatenation too long");
		}
		char buf[0x4000];
		memcpy(buf, x, lx);
		memcpy(buf + lx, y, ly + 1);
		uint16_t s = SL_GetStringOfLen(buf, (int)(lx + ly), 0);
		release(a);
		release(b);
		a->type = VAR_STRING, a->u.str = s;
		return;
	}
	snprintf(error_message, sizeof error_message, "pair has unmatching types '%s' and '%s'", var_typename[a->type],
		 var_typename[b->type]);
	release(a);
	release(b);
	raise();
}

static int op_budget; // ops left before "potential infinite loop"

// runs f until it suspends, ends or is killed
static void execute(fiber_t *f)
{
	for (;;) {
		if (f->killed || !f->num_frames)
			return;
		struct frame_s *fr = frame(f);
		int pc = fr->pc;
		int op = scr_code[pc++];
		f->op_pc = pc - 1;
		f->op_sp = f->sp;
		fr->pc = pc + op_length(op, pc);
		if (--op_budget < 0) {
			Com_Printf("WARNING: potential infinite loop in script - killing thread.\n");
			f->killed = 1;
			return;
		}
		scr_value_t a, b, v;
		switch (op) {
		case OP_END:
		case OP_RETURN: {
			v.type = VAR_UNDEFINED;
			if (op == OP_RETURN)
				v = pop(f);
			while (f->sp > fr->base)
				release(&f->stack[--f->sp]);
			release(&fr->self);
			f->num_frames--;
			if (!f->num_frames) {
				release(&v);
				return; // the thread ends
			}
			push(f, &v);
			break;
		}
		case OP_UNDEF:
			v.type = VAR_UNDEFINED;
			push(f, &v);
			break;
		case OP_INT:
			push_int(f, rd32(pc));
			break;
		case OP_FLOAT: {
			int32_t bits = rd32(pc);
			v.type = VAR_FLOAT;
			memcpy(&v.u.f, &bits, 4);
			push(f, &v);
			break;
		}
		case OP_STRING:
		case OP_ISTRING:
			v.type = op == OP_STRING ? VAR_STRING : VAR_ISTRING;
			v.u.str = (uint16_t)rd16(pc);
			SL_AddRefToString(v.u.str);
			push(f, &v);
			break;
		case OP_ANIMATION:
			v.type = VAR_ANIMATION;
			v.u.anim = (uint32_t)rd32(pc);
			push(f, &v);
			break;
		case OP_FUNCPTR:
			v.type = VAR_FUNCTION;
			v.u.func = rd32(pc);
			push(f, &v);
			break;
		case OP_SELF:
			v = fr->self;
			Scr_AddRefToValue(&v);
			push(f, &v);
			break;
		case OP_LEVEL:
		case OP_ANIM:
			v.type = VAR_OBJECT;
			v.u.obj = op == OP_LEVEL ? level_id : anim_id;
			Scr_AddRefToValue(&v);
			push(f, &v);
			break;
		case OP_GAME:
			v = game_value;
			Scr_AddRefToValue(&v);
			push(f, &v);
			break;
		case OP_EMPTY_ARRAY:
			v.type = VAR_OBJECT;
			v.u.obj = alloc_array();
			objects[v.u.obj].refs = 1;
			push(f, &v);
			break;
		case OP_LOCAL:
			v = f->stack[fr->base + rd8(pc)];
			Scr_AddRefToValue(&v);
			push(f, &v);
			break;
		case OP_VECTOR: {
			scr_value_t c[3];
			c[2] = pop(f), c[1] = pop(f), c[0] = pop(f);
			for (int i = 2; i >= 0; i--)
				if (!cast_float(&c[i])) {
					for (int k = 0; k < 3; k++)
						release(&c[k]);
					raise();
				}
			v.type = VAR_VECTOR;
			for (int i = 0; i < 3; i++)
				v.u.v[i] = c[i].u.f;
			push(f, &v);
			break;
		}
		case OP_FIELD:
			a = *top(f);
			object_of(&a, 0);
			get_field(a.u.obj, (uint16_t)rd16(pc), &v);
			f->sp--;
			release(&a);
			push(f, &v);
			break;
		case OP_SIZE:
			a = pop(f);
			v.type = VAR_INTEGER;
			if (a.type == VAR_STRING)
				v.u.i = (int)strlen(SL_ConvertToString(a.u.str));
			else if (a.type == VAR_OBJECT)
				v.u.i = objects[a.u.obj].type == VAR_ARRAY ? objects[a.u.obj].num : 1;
			else {
				release(&a);
				Scr_Error("size cannot be applied to %s", var_typename[a.type]);
			}
			release(&a);
			push(f, &v);
			break;
		case OP_INDEX:
			b = f->stack[f->sp - 1], a = f->stack[f->sp - 2];
			index_value(&a, &b, &v);
			f->sp -= 2;
			release(&a);
			release(&b);
			push(f, &v);
			break;
		case OP_POP:
			release(&f->stack[--f->sp]);
			break;
		case OP_REF_LOCAL:
			v.type = VAR_REF;
			memset(&v.u.ref, 0, sizeof v.u.ref);
			v.u.ref.kind = 0, v.u.ref.obj = (uint16_t)rd8(pc);
			push(f, &v);
			break;
		case OP_REF_GAME:
			v.type = VAR_REF;
			memset(&v.u.ref, 0, sizeof v.u.ref);
			v.u.ref.kind = 1;
			push(f, &v);
			break;
		case OP_REF_FIELD:
			a = *top(f);
			object_of(&a, 0);
			f->sp--;
			v.type = VAR_REF;
			memset(&v.u.ref, 0, sizeof v.u.ref);
			v.u.ref.kind = 2, v.u.ref.obj = a.u.obj, v.u.ref.key = (uint16_t)rd16(pc);
			push(f, &v); // keeps a's object reference
			break;
		case OP_REF_INDEX: {
			b = f->stack[f->sp - 1], a = f->stack[f->sp - 2];
			scr_ref_t r;
			ref_index(f, &a.u.ref, &b, &r);
			f->sp -= 2;
			release_ref(&a.u.ref);
			release(&b);
			v.type = VAR_REF;
			v.u.ref = r;
			push(f, &v);
			break;
		}
		case OP_STORE:
			a = pop(f); // ref
			b = pop(f);
			store_ref(f, &a.u.ref, &b);
			release_ref(&a.u.ref);
			break;
		case OP_CLEAR:
			a = pop(f);
			clear_ref(f, &a.u.ref);
			release_ref(&a.u.ref);
			break;
		case OP_INC:
		case OP_DEC:
			a = *top(f);
			load_ref(f, &a.u.ref, &v);
			if (v.type != VAR_INTEGER) {
				release(&v);
				Scr_Error("%s must be applied to an int (applied to %s)", op == OP_INC ? "++" : "--", var_typename[v.type]);
			}
			v.u.i += op == OP_INC ? 1 : -1;
			f->sp--;
			store_ref(f, &a.u.ref, &v);
			release_ref(&a.u.ref);
			break;
		case OP_OR: case OP_XOR: case OP_AND: case OP_EQ: case OP_NE: case OP_LT: case OP_GT: case OP_LE: case OP_GE:
		case OP_SHL: case OP_SHR: case OP_ADD: case OP_SUB: case OP_MUL: case OP_DIV: case OP_MOD:
			b = f->stack[f->sp - 1], a = f->stack[f->sp - 2];
			f->sp -= 2;
			f->op_sp = f->sp + 2; // values now in a and b: recovery must not release them twice
			f->stack[f->sp].type = f->stack[f->sp + 1].type = VAR_UNDEFINED;
			binary(op, &a, &b);
			push(f, &a);
			break;
		case OP_NOT:
			v = pop(f);
			f->stack[f->sp].type = VAR_UNDEFINED;
			if (!cast_bool(&v))
				raise();
			v.u.i = !v.u.i;
			push(f, &v);
			break;
		case OP_CAST_BOOL:
			v = pop(f);
			f->stack[f->sp].type = VAR_UNDEFINED;
			if (!cast_bool(&v))
				raise();
			push(f, &v);
			break;
		case OP_BITNOT:
			v = *top(f);
			if (v.type != VAR_INTEGER)
				Scr_Error("~ cannot be applied to \"%s\"", var_typename[v.type]);
			top(f)->u.i = ~v.u.i;
			break;
		case OP_NEG:
			b = pop(f);
			f->stack[f->sp].type = VAR_UNDEFINED;
			a.type = VAR_INTEGER, a.u.i = 0;
			binary(OP_SUB, &a, &b);
			push(f, &a);
			break;
		case OP_CAST_INT:
		case OP_CAST_FLOAT:
			v = pop(f);
			f->stack[f->sp].type = VAR_UNDEFINED;
			if (!(op == OP_CAST_INT ? cast_int(&v) : cast_float(&v)))
				raise();
			push(f, &v);
			break;
		case OP_JUMP:
			fr->pc = pc + 4 + rd32(pc);
			break;
		case OP_JUMP_FALSE:
			v = pop(f);
			f->stack[f->sp].type = VAR_UNDEFINED;
			if (!cast_bool(&v))
				raise();
			if (!v.u.i)
				fr->pc = pc + 4 + rd32(pc);
			break;
		case OP_JUMP_FALSE_KEEP:
		case OP_JUMP_TRUE_KEEP:
			v = pop(f);
			f->stack[f->sp].type = VAR_UNDEFINED;
			if (!cast_bool(&v))
				raise();
			if (v.u.i == (op == OP_JUMP_TRUE_KEEP)) {
				push(f, &v);
				fr->pc = pc + 4 + rd32(pc);
			}
			break;
		case OP_SWITCH: {
			v = pop(f);
			f->stack[f->sp].type = VAR_UNDEFINED;
			if (v.type != VAR_INTEGER && v.type != VAR_STRING) {
				release(&v);
				Scr_Error("cannot switch on %s", var_typename[v.type]);
			}
			int count = rd16(pc), target = rd32(pc + 2);
			for (int i = 0; i < count; i++) {
				int at = pc + 10 + i * 9;
				if (scr_code[at] == v.type && rd32(at + 1) == (v.type == VAR_INTEGER ? v.u.i : v.u.str)) {
					target = rd32(at + 5);
					break;
				}
			}
			release(&v);
			fr->pc = target;
			break;
		}
		case OP_CALL:
		case OP_CALL_METHOD:
		case OP_CALL_PTR:
		case OP_CALL_METHOD_PTR:
		case OP_THREAD:
		case OP_THREAD_METHOD:
		case OP_THREAD_PTR:
		case OP_THREAD_METHOD_PTR: {
			int ptr = op == OP_CALL_PTR || op == OP_CALL_METHOD_PTR || op == OP_THREAD_PTR || op == OP_THREAD_METHOD_PTR;
			int method = op == OP_CALL_METHOD || op == OP_CALL_METHOD_PTR || op == OP_THREAD_METHOD || op == OP_THREAD_METHOD_PTR;
			int thread = op >= OP_THREAD && op <= OP_THREAD_METHOD_PTR;
			int func = ptr ? -1 : rd32(pc), argc = ptr ? rd8(pc) : rd8(pc + 4);
			if (ptr) {
				if (top(f)->type != VAR_FUNCTION)
					Scr_Error("%s is not a function pointer", var_typename[top(f)->type]);
				func = pop(f).u.func;
			}
			scr_value_t self = fr->self;
			if (method)
				self = pop(f);
			else
				Scr_AddRefToValue(&self);
			if (thread) {
				fiber_t *t = new_fiber(&self);
				for (int i = argc - 1; i >= 0; i--) // first argument on top
					push(t, &f->stack[f->sp - 1 - i]);
				f->sp -= argc;
				enter_function(t, func, argc, &self);
				release(&self);
				v.type = VAR_UNDEFINED;
				push(f, &v);
				run_fiber(t);
			} else {
				enter_function(f, func, argc, &self);
				release(&self);
			}
			break;
		}
		case OP_BUILTIN:
		case OP_BUILTIN_METHOD: {
			void *fn = scr_builtins[rd32(pc)];
			int argc = rd8(pc + 4), entnum = 0;
			if (op == OP_BUILTIN_METHOD) {
				a = *top(f);
				int id = object_of(&a, 1);
				entnum = objects[id].entnum;
				f->sp--;
				release(&a);
			}
			int saved_base = param_base, saved_params = num_params, saved_added = num_added, saved_psp = psp;
			for (int i = argc - 1; i >= 0; i--) // first argument on top
				push_param(&f->stack[f->sp - 1 - i]);
			f->sp -= argc;
			f->op_sp = f->sp + argc + (op == OP_BUILTIN_METHOD); // recovery keeps what lies below
			param_base = saved_psp, num_params = argc, num_added = 0;
			f->running = 2; // the builtin may run other threads: errors here come back to this run
			if (op == OP_BUILTIN_METHOD)
				((scr_method_t)fn)(entnum);
			else
				((scr_builtin_t)fn)();
			f->running = 1;
			v.type = VAR_UNDEFINED;
			if (num_added)
				v = pstack[--psp];
			while (psp > saved_psp)
				release(&pstack[--psp]);
			param_base = saved_base, num_params = saved_params, num_added = saved_added;
			push(f, &v);
			break;
		}
		case OP_WAIT: {
			v = pop(f);
			f->stack[f->sp].type = VAR_UNDEFINED;
			if (!cast_float(&v))
				raise();
			if (v.u.f < 0.0f || v.u.f != v.u.f)
				Scr_Error("negative wait of %s is not allowed", Q_MsvcFloat(v.u.f, 6, 1));
			if (!(v.u.f < 16777.0f))
				Scr_Error("wait of %.0f seconds is too long", (double)v.u.f);
			int ms = (int)((double)v.u.f * 1000.0 + 0.5); // x87: float * 1000 + 0.5 truncated, exact in double
			f->state = FIBER_WAIT_TIME;
			queue_fiber(f, (scr_clock + ms) & CLOCK_MASK);
			return;
		}
		case OP_WAITTILL:
		case OP_WAITTILLMATCH: {
			int n = rd8(pc);
			a = pop(f);
			b = pop(f);
			f->stack[f->sp].type = f->stack[f->sp + 1].type = VAR_UNDEFINED;
			f->op_sp = f->sp + 2;
			if (a.type != VAR_OBJECT) {
				release(&a);
				release(&b);
				Scr_Error("%s is not an object", var_typename[a.type]);
			}
			if (b.type != VAR_STRING) {
				release(&a);
				release(&b);
				Scr_Error("first parameter of waittill must evaluate to a string");
			}
			uint16_t event = event_name(&b);
			add_reg(a.u.obj, f, event, 0);
			SL_RemoveRefToString(event);
			f->state = FIBER_WAIT_NOTIFY;
			f->wait_obj = a.u.obj;
			f->waittill_outs = op == OP_WAITTILL ? n : -(n + 1);
			release(&a);
			release(&b);
			return;
		}
		case OP_NOTIFY: {
			int n = rd8(pc);
			a = pop(f);
			b = pop(f);
			f->stack[f->sp].type = f->stack[f->sp + 1].type = VAR_UNDEFINED;
			f->op_sp = f->sp + 2;
			if (a.type != VAR_OBJECT) {
				release(&a);
				release(&b);
				Scr_Error("%s is not an object", var_typename[a.type]);
			}
			if (b.type != VAR_STRING) {
				release(&a);
				release(&b);
				Scr_Error("first parameter of notify must evaluate to a string");
			}
			scr_value_t args[256];
			for (int i = 0; i < n && i < 256; i++)
				args[i] = f->stack[f->sp - 1 - i];
			uint16_t event = event_name(&b);
			f->running = 2;
			vm_notify(a.u.obj, event, args, n < 256 ? n : 256);
			f->running = 1;
			SL_RemoveRefToString(event);
			for (int i = 0; i < n; i++)
				release(&f->stack[--f->sp]);
			release(&a);
			release(&b);
			break;
		}
		case OP_ENDON: {
			a = pop(f);
			b = pop(f);
			f->stack[f->sp].type = f->stack[f->sp + 1].type = VAR_UNDEFINED;
			f->op_sp = f->sp + 2;
			if (a.type != VAR_OBJECT) {
				release(&a);
				release(&b);
				Scr_Error("%s is not an object", var_typename[a.type]);
			}
			if (b.type != VAR_STRING) {
				release(&a);
				release(&b);
				Scr_Error("first parameter of endon must evaluate to a string");
			}
			uint16_t event = event_name(&b);
			add_reg(a.u.obj, f, event, 1);
			SL_RemoveRefToString(event);
			release(&a);
			release(&b);
			break;
		}
		default:
			Com_Error("Scr: bad opcode %d at %d", op, pc - 1);
		}
	}
}

// a failed instruction: its operands go, its results read undefined, the next one runs
static void recover(fiber_t *f)
{
	int pops, pushes, op = scr_code[f->op_pc];
	op_effect(op, f->op_pc + 1, &pops, &pushes);
	int keep = f->op_sp - pops;
	if (keep < frame(f)->base)
		keep = frame(f)->base;
	while (f->sp > keep)
		release(&f->stack[--f->sp]);
	scr_value_t undef = {.type = VAR_UNDEFINED};
	while (f->sp < keep + pushes)
		push(f, &undef);
	frame(f)->pc = op == OP_SWITCH ? rd32(f->op_pc + 7) // the whole switch skipped, as the original
					: f->op_pc + 1 + op_length(op, f->op_pc + 1);
}

static void run_fiber(fiber_t *f)
{
	fiber_t *volatile saved_cur = cur_fiber;
	jmp_buf *volatile saved_jump = error_jump;
	int volatile saved_base = param_base, saved_params = num_params, saved_added = num_added, saved_psp = psp;
	jmp_buf jb;
	cur_fiber = f;
	f->running = 1;
	f->state = FIBER_RUN;
	if (f->num_wake_args || f->waittill_outs) { // a waittill's results, first on top
		if (f->waittill_outs > 0) {
			scr_value_t undef = {.type = VAR_UNDEFINED};
			for (int i = f->waittill_outs - 1; i >= 0; i--) {
				push(f, i < f->num_wake_args ? &f->wake_args[i] : &undef);
				if (i < f->num_wake_args)
					f->wake_args[i].type = VAR_UNDEFINED;
			}
		} else if (f->waittill_outs < 0) // waittillmatch: its match values go
			for (int i = 0; i < -f->waittill_outs - 1; i++)
				release(&f->stack[--f->sp]);
		for (int i = 0; i < f->num_wake_args; i++)
			release(&f->wake_args[i]);
		free(f->wake_args);
		f->wake_args = NULL, f->num_wake_args = 0, f->waittill_outs = 0;
	}
	if (!saved_jump)
		op_budget = 10000000; // ponytail: an op count per outermost run, retail measures time
	error_jump = &jb;
	while (setjmp(jb)) { // a runtime error below developer 1
		cur_fiber = f;
		error_jump = &jb;
		while (psp > saved_psp)
			release(&pstack[--psp]);
		param_base = saved_base, num_params = saved_params, num_added = saved_added;
		f->running = 1;
		recover(f);
	}
	execute(f);
	f->running = 0;
	cur_fiber = saved_cur;
	error_jump = saved_jump;
	if (f->killed || !f->num_frames)
		destroy_fiber(f);
}

// ---- scheduling

void Scr_RunCurrentThreads(void)
{
	timeslot_t *s;
	while ((s = get_slot(scr_clock, 0)) && s->head) {
		fiber_t *f = s->head;
		s->head = f->next_due;
		run_fiber(f);
	}
	for (timeslot_t **p = &slots; *p;) // drop the empty slot
		if ((*p)->time == scr_clock && !(*p)->head) {
			timeslot_t *dead = *p;
			*p = dead->next;
			free(dead);
		} else
			p = &(*p)->next;
}

// walks the clock to time a millisecond at a time, running each one's threads; time's own wait
void Scr_SetTime(int time)
{
	time &= CLOCK_MASK;
	if (time - scr_clock <= 0) { // behind (a wrap): jump, run nothing
		scr_clock = time;
		return;
	}
	while (scr_clock != time) {
		if (get_slot(scr_clock, 0))
			Scr_RunCurrentThreads();
		scr_clock = (scr_clock + 1) & CLOCK_MASK;
	}
}

// ---- the 102-slot interface (game_api.h)

int Scr_GetBool(unsigned index)
{
	scr_value_t *v = param(index);
	if (!cast_bool(v))
		raise();
	return v->u.i;
}

int Scr_GetInt(unsigned index)
{
	scr_value_t *v = param(index);
	if (!cast_int(v))
		raise();
	return v->u.i;
}

float Scr_GetFloat(unsigned index)
{
	scr_value_t *v = param(index);
	if (!cast_float(v))
		raise();
	return v->u.f;
}

unsigned Scr_GetConstString(unsigned index)
{
	scr_value_t *v = param(index);
	if (!cast_string(v))
		raise();
	return v->u.str;
}

const char *Scr_GetString(unsigned index) { return SL_ConvertToString((uint16_t)Scr_GetConstString(index)); }

unsigned Scr_GetConstIString(unsigned index)
{
	scr_value_t *v = param(index);
	if (v->type != VAR_ISTRING) {
		int t = v->type;
		release(v);
		Scr_Error("cannot cast %s to istring", var_typename[t]);
	}
	return v->u.str;
}

const char *Scr_GetIString(unsigned index) { return SL_ConvertToString((uint16_t)Scr_GetConstIString(index)); }

const char *Scr_GetDebugString(unsigned index)
{
	scr_value_t *v = param(index);
	int t = v->type == VAR_OBJECT ? objects[v->u.obj].type : v->type;
	if (v->type == VAR_ISTRING)
		return SL_ConvertToString(v->u.str);
	if (v->type == VAR_STRING || v->type == VAR_INTEGER || v->type == VAR_FLOAT || v->type == VAR_VECTOR) {
		cast_string(v);
		return SL_ConvertToString(v->u.str);
	}
	return var_typename[t];
}

// tree: the caller's tree pointer (NULL: any); the anim must belong to it
unsigned Scr_GetAnim(unsigned index, scr_animtree_t **tree)
{
	scr_value_t *v = param(index);
	if (v->type != VAR_ANIMATION) {
		int t = v->type;
		release(v);
		Scr_Error("cannot cast %s to anim", var_typename[t]);
	}
	if (!tree)
		return v->u.anim;
	scr_animtree_t *owner = Scr_GetAnims((int)(v->u.anim >> 16));
	if (owner == *tree)
		return v->u.anim;
	int node = v->u.anim & 0xffff;
	const char *name = !owner ? "<bad animtree>" : owner->entries[node].child_count ? "<non-leaf anim>"
		: SL_ConvertToString(owner->entries[node].name);
	release(v);
	Scr_Error("anim '%s' in animtree '%s' does not belong to the entity's animtree '%s'", name, owner ? owner->name : "?",
		  *tree ? (*tree)->name : "?");
}

scr_animtree_t *Scr_GetAnimTree(unsigned index)
{
	scr_value_t *v = param(index);
	if (v->type != VAR_INTEGER) {
		int t = v->type;
		release(v);
		Scr_Error("cannot cast %s to animtree", var_typename[t]);
	}
	scr_animtree_t *tree = Scr_GetAnims(v->u.i);
	if (!tree || v->u.i > Scr_NumAnimTrees()) {
		release(v);
		Scr_Error("bad anim tree");
	}
	return tree;
}

void Scr_GetVector(unsigned index, float *out)
{
	scr_value_t *v = param(index);
	if (v->type != VAR_VECTOR) {
		int t = v->type;
		release(v);
		Scr_Error("cannot cast %s to vector", var_typename[t]);
	}
	out[0] = v->u.v[0], out[1] = v->u.v[1], out[2] = v->u.v[2];
}

int Scr_GetFunc(unsigned index)
{
	scr_value_t *v = param(index);
	if (v->type != VAR_FUNCTION)
		Scr_Error("not a function");
	return v->u.func + 1; // a handle: never 0
}

int Scr_GetType(unsigned index) { return param(index)->type; }

int Scr_GetPointerType(unsigned index)
{
	scr_value_t *v = param(index);
	if (v->type != VAR_OBJECT)
		Scr_Error("parameter %d is not a pointer", index + 1);
	return objects[v->u.obj].type;
}

int Scr_GetEntityNum(unsigned index, unsigned *classnum)
{
	scr_value_t *v = param(index);
	if (v->type != VAR_OBJECT) {
		int t = v->type;
		release(v);
		Scr_Error("cannot cast %s to object", var_typename[t]);
	}
	if (objects[v->u.obj].type != VAR_ENTITY)
		Scr_Error("cannot cast %s to entity", var_typename[objects[v->u.obj].type]);
	*classnum = objects[v->u.obj].classnum;
	return objects[v->u.obj].entnum;
}

int Scr_GetNumParam(void) { return num_params; }

static void add_simple(int type, int32_t bits)
{
	scr_value_t v = {.type = type};
	v.u.i = bits;
	add_value(&v);
}

void Scr_AddBool(int b) { add_simple(VAR_INTEGER, b != 0); }
void Scr_AddInt(int i) { add_simple(VAR_INTEGER, i); }
void Scr_AddFloat(float f)
{
	int32_t bits;
	memcpy(&bits, &f, 4);
	add_simple(VAR_FLOAT, bits);
}
void Scr_AddAnim(unsigned anim) { add_simple(VAR_ANIMATION, (int32_t)anim); }
void Scr_AddUndefined(void) { add_simple(VAR_UNDEFINED, 0); }

void Scr_AddObject(unsigned id)
{
	scr_value_t v = {.type = VAR_OBJECT};
	v.u.obj = (uint16_t)id;
	Scr_AddRefToObject(v.u.obj);
	add_value(&v);
}

unsigned Scr_GetEntityId(int entnum, int classnum);

void Scr_AddEntityNum(int entnum, int classnum) { Scr_AddObject(Scr_GetEntityId(entnum, classnum)); }

void Scr_AddStruct(void)
{
	scr_value_t v = {.type = VAR_OBJECT};
	v.u.obj = alloc_object(VAR_STRUCT);
	objects[v.u.obj].refs = 1;
	add_value(&v);
}

void Scr_AddString(const char *s)
{
	scr_value_t v = {.type = VAR_STRING};
	v.u.str = SL_GetString(s, 0);
	add_value(&v);
}

void Scr_AddIString(const char *s)
{
	scr_value_t v = {.type = VAR_ISTRING};
	v.u.str = SL_GetString(s, 0);
	add_value(&v);
}

void Scr_AddConstString(unsigned h)
{
	scr_value_t v = {.type = VAR_STRING};
	v.u.str = (uint16_t)h;
	SL_AddRefToString(v.u.str);
	add_value(&v);
}

void Scr_AddVector(const float *in)
{
	scr_value_t v = {.type = VAR_VECTOR};
	v.u.v[0] = in[0], v.u.v[1] = in[1], v.u.v[2] = in[2];
	add_value(&v);
}

void Scr_MakeArray(void)
{
	scr_value_t v = {.type = VAR_OBJECT};
	v.u.obj = alloc_array();
	objects[v.u.obj].refs = 1;
	add_value(&v);
}

// the top value goes to the end of the array under it
void Scr_AddArray(void)
{
	scr_value_t v = pstack[--psp];
	num_added--;
	uint16_t a = pstack[psp - 1].u.obj;
	child_t *c = get_child(a, MAKE_KEY(KEY_INT, (uint32_t)objects[a].num));
	c->val = v;
}

void Scr_AddArrayStringIndexed(unsigned name)
{
	scr_value_t v = pstack[--psp];
	num_added--;
	uint16_t a = pstack[psp - 1].u.obj;
	child_t *c = get_child(a, MAKE_KEY(KEY_STRING, name));
	Scr_RemoveRefToValue(&c->val);
	c->val = v;
}

// -- loading

void Scr_BeginLoadScripts(void) { loading_scripts = 1; }

static void Scr_BeginLoadAnimTrees(void) {}
static void Scr_EndLoadAnimTrees(void) {}
static void Scr_PrecacheAnimTrees_api(void *alloc)
{
	(void)alloc;
	Scr_PrecacheAnimTrees();
}

int Scr_LoadScript(const char *filename)
{
	char name[MAX_QPATH];
	Scr_CanonicalFilename(name, filename, sizeof name);
	uint16_t h = SL_GetString(name, 0);
	int ok = Scr_CompileFile(h);
	SL_RemoveRefToString(h);
	return ok;
}

void Scr_EndLoadScripts(void)
{
	Scr_LinkFunctions();
	loading_scripts = 0;
}

int Scr_GetFunctionHandle(const char *filename, const char *name)
{
	char file[MAX_QPATH];
	Scr_CanonicalFilename(file, filename, sizeof file);
	uint16_t f = SL_FindString(file), n = SL_FindLowercaseString(name);
	if (!f || !n)
		return 0;
	int fn = Scr_FindFunction(f, n);
	return fn < 0 ? 0 : fn + 1;
}

// -- threads from the game: arguments on the parameter stack, first on top

static uint16_t exec_thread(int handle, int argc, const scr_value_t *self)
{
	if (handle <= 0 || handle > scr_num_functions)
		Com_Error("Scr_ExecThread: bad function handle %d", handle);
	fiber_t *t = new_fiber(self);
	for (int i = argc - 1; i >= 0; i--) {
		push(t, &pstack[psp - 1 - i]);
		pstack[psp - 1 - i].type = VAR_UNDEFINED;
	}
	psp -= argc;
	num_added = num_added > argc ? num_added - argc : 0;
	enter_function(t, handle - 1, argc, self);
	uint16_t id = t->thread;
	Scr_AddRefToObject(id); // ours until run_fiber is done
	run_fiber(t);
	return id;
}

static scr_value_t level_value(void)
{
	scr_value_t v = {.type = VAR_OBJECT};
	v.u.obj = level_id;
	return v;
}

unsigned Scr_ExecThread(int handle, int argc)
{
	scr_value_t self = level_value();
	return exec_thread(handle, argc, &self); // the game's reference: Scr_FreeThread
}

unsigned Scr_ExecEntThreadNum(int entnum, int classnum, int handle, int argc)
{
	scr_value_t self = {.type = VAR_OBJECT};
	self.u.obj = (uint16_t)Scr_GetEntityId(entnum, classnum);
	return exec_thread(handle, argc, &self);
}

void Scr_AddExecThread(int handle, int argc) { Scr_RemoveRefToObject(Scr_ExecThread(handle, argc)); }

void Scr_AddExecEntThreadNum(int entnum, int classnum, int handle, int argc)
{
	Scr_RemoveRefToObject((uint16_t)Scr_ExecEntThreadNum(entnum, classnum, handle, argc));
}

void Scr_FreeThread(unsigned id) { Scr_RemoveRefToObject((uint16_t)id); }

int Scr_IsThreadAlive(unsigned id) { return objects[id].type == VAR_THREAD; }

// -- errors from the game's builtins

static void Scr_GameError(const char *msg) { Scr_Error("%s", msg); }
static void Scr_ErrorWithDialogMessage(const char *msg, const char *dialog)
{
	(void)dialog;
	Scr_Error("%s", msg);
}
void Scr_ParamError(unsigned index, const char *msg)
{
	(void)index;
	Scr_Error("%s", msg);
}
void Scr_ObjectError(const char *msg) { Scr_Error("%s", msg); }

// -- entities and their classes

unsigned Scr_GetEntityId(int entnum, int classnum)
{
	if (classnum < 0 || classnum >= num_classes)
		Com_Error("Scr_GetEntityId: bad class %d", classnum);
	child_t *c = get_child(classes[classnum].entities, MAKE_KEY(KEY_INT, (uint32_t)entnum));
	if (c->val.type == VAR_OBJECT)
		return c->val.u.obj;
	uint16_t id = alloc_object(VAR_ENTITY);
	objects[id].classnum = (uint16_t)classnum;
	objects[id].entnum = entnum;
	objects[id].refs = 1; // the class table's
	c = get_child(classes[classnum].entities, MAKE_KEY(KEY_INT, (uint32_t)entnum));
	c->val.type = VAR_OBJECT, c->val.u.obj = id;
	return id;
}

// the entity is gone: its object turns dead in place, threads waiting on it or running on it end
void Scr_FreeEntityNum(int entnum, int classnum)
{
	if (!vm_inited || classnum >= num_classes)
		return;
	child_t *c = find_child(classes[classnum].entities, MAKE_KEY(KEY_INT, (uint32_t)entnum));
	if (!c)
		return;
	uint16_t id = c->val.u.obj;
	objects[id].type = VAR_DEADENTITY;
	Scr_AddRefToObject(id);
	terminate_notify_list(id);
	for (fiber_t *f = all_fibers, *next; f; f = next) { // threads whose self it is
		next = f->next_all;
		for (int i = 0; i < f->num_frames; i++)
			if (f->frames[i].self.type == VAR_OBJECT && f->frames[i].self.u.obj == id) {
				kill_fiber(f);
				break;
			}
	}
	release_children(&objects[id]);
	Scr_RemoveRefToObject(id);
	remove_child(classes[classnum].entities, MAKE_KEY(KEY_INT, (uint32_t)entnum));
}

void Scr_CopyEntityNum(int from, int to, int classnum)
{
	uint16_t a = (uint16_t)Scr_GetEntityId(from, classnum), b = (uint16_t)Scr_GetEntityId(to, classnum);
	object_t *o = &objects[a];
	for (int i = 0; i < o->num; i++) {
		child_t *c = get_child(b, o->children[i].key);
		o = &objects[a];
		scr_value_t old = c->val;
		c->val = o->children[i].val;
		Scr_AddRefToValue(&c->val);
		Scr_RemoveRefToValue(&old);
	}
}

void Scr_SetDynamicEntityField(int entnum, int classnum, unsigned name) // the value on the parameter stack
{
	uint16_t id = (uint16_t)Scr_GetEntityId(entnum, classnum);
	child_t *c = get_child(id, MAKE_KEY(KEY_FIELD, SL_FindLowercaseString(SL_ConvertToString((uint16_t)name))));
	scr_value_t old = c->val;
	c->val = pstack[--psp];
	num_added = 0;
	Scr_RemoveRefToValue(&old);
}


void Scr_SetClassMap(class_map_t *map, unsigned count)
{
	if (count > 16)
		Com_Error("Scr_SetClassMap: %u classes", count);
	for (unsigned i = 0; i < count; i++) {
		if (!classes[i].id) {
			classes[i].id = alloc_object(VAR_STRUCT);
			objects[classes[i].id].refs = 1;
			classes[i].entities = alloc_array();
			objects[classes[i].entities].refs = 1;
		}
		map[i].id = classes[i].id;
	}
	num_classes = (int)count;
}

void Scr_RemoveClassMap(void)
{
	for (int i = 0; i < num_classes; i++) {
		Scr_RemoveRefToObject(classes[i].entities);
		Scr_RemoveRefToObject(classes[i].id);
		classes[i].id = classes[i].entities = 0;
	}
	num_classes = 0;
}

void Scr_AddClassField(unsigned class_id, const char *name, unsigned offset)
{
	uint16_t n = SL_GetLowercaseString(name, 0);
	child_t *c = get_child((uint16_t)class_id, MAKE_KEY(KEY_FIELD, n));
	SL_AddRefToString(n); // the key's: kept for the class's life
	SL_RemoveRefToString(n);
	c->val.type = VAR_INTEGER;
	c->val.u.i = (int)offset;
}

int Scr_GetOffset(unsigned class_id, const char *name)
{
	uint16_t n = SL_FindLowercaseString(name);
	child_t *c = n ? find_child((uint16_t)class_id, MAKE_KEY(KEY_FIELD, n)) : NULL;
	return c ? c->val.u.i : -1;
}

// "fields" files (Scr_AddFields): name\0, the name's string handle (u16), type (s8) records
static char *field_buffer;
static int field_buffer_len;
int Scr_FindField(const char *name, int *type);

// every <path>/*.<ext>: "type name" pairs; only names the scripts use get a record (0x4754f0)
void Scr_AddFields(const char *path, const char *ext)
{
	free(field_buffer);
	field_buffer = NULL, field_buffer_len = 0;
	int count;
	char **files = FS_ListFiles(path, ext, &count);
	for (char **f = files; f && *f; f++) {
		char *text;
		if (FS_ReadFile(*f, (void **)&text) < 0)
			Com_Error("cannot find '%s'", *f);
		const char *p = text;
		for (;;) {
			const char *t = Com_Parse(&p);
			if (!*t)
				break;
			int type = !strcmp(t, "float") ? VAR_FLOAT : !strcmp(t, "int") ? VAR_INTEGER : !strcmp(t, "string") ? VAR_STRING : -1;
			if (type < 0)
				Com_Error("unknown type '%s' in '%s'", t, *f);
			t = Com_Parse(&p);
			if (!*t)
				Com_Error("missing field name in '%s'", *f);
			uint16_t name = SL_FindLowercaseString(t);
			if (!name)
				continue;
			int dummy;
			if (Scr_FindField(t, &dummy))
				Com_Error("duplicate key '%s' in '%s'", t, *f);
			char lower[256];
			int n = 0;
			for (; t[n] && n < 255; n++)
				lower[n] = (char)tolower((unsigned char)t[n]);
			lower[n++] = 0;
			field_buffer = realloc(field_buffer, (size_t)field_buffer_len + (size_t)n + 4);
			memcpy(field_buffer + field_buffer_len, lower, (size_t)n);
			memcpy(field_buffer + field_buffer_len + n, &name, 2);
			field_buffer[field_buffer_len + n + 2] = (char)type;
			field_buffer_len += n + 3;
			field_buffer[field_buffer_len] = 0;
		}
		FS_FreeFile(text);
	}
	FS_FreeFileList(files);
}

int Scr_FindField(const char *name, int *type)
{
	for (const char *p = field_buffer; p && p < field_buffer + field_buffer_len && *p;) {
		size_t n = strlen(p) + 1;
		if (!Q_stricmp(name, p)) {
			uint16_t off;
			memcpy(&off, p + n, 2);
			*type = (signed char)p[n + 2];
			return (short)off;
		}
		p += n + 3;
	}
	return 0;
}

// -- notifies from the game (arguments on the parameter stack)

void Scr_NotifyNum(int entnum, int classnum, unsigned name, unsigned argc)
{
	Scr_NotifyObject((uint16_t)Scr_GetEntityId(entnum, classnum), (uint16_t)name, (int)argc);
}

void Scr_NotifyId(unsigned id, unsigned name, unsigned argc) { Scr_NotifyObject((uint16_t)id, (uint16_t)name, (int)argc); }

// -- the system

void Scr_Init(void)
{
	if (!objects) {
		objects = calloc(MAX_OBJECTS, sizeof *objects);
		num_free_ids = 0;
		for (int i = MAX_OBJECTS - 1; i >= 1; i--)
			free_ids[num_free_ids++] = (uint16_t)i;
	}
	vm_inited = 1;
}

void Scr_InitSystem(int user, int time)
{
	(void)user;
	scr_clock = time & CLOCK_MASK;
	if (!level_id) {
		level_id = alloc_object(VAR_STRUCT);
		objects[level_id].refs = 1;
		anim_id = alloc_object(VAR_STRUCT);
		objects[anim_id].refs = 1;
	}
}

void Scr_AllocGameVariable(void)
{
	if (game_value.type == VAR_UNDEFINED) {
		game_value.type = VAR_OBJECT;
		game_value.u.obj = alloc_array();
		objects[game_value.u.obj].refs = 1;
	}
}

void Scr_FreeGameVariable(int complete)
{
	if (complete)
		release(&game_value);
}

void Scr_ShutdownSystem(void)
{
	while (all_fibers)
		kill_fiber(all_fibers);
	while (slots) {
		timeslot_t *s = slots;
		slots = s->next;
		free(s);
	}
	if (level_id) {
		Scr_RemoveRefToObject(level_id);
		Scr_RemoveRefToObject(anim_id);
		level_id = anim_id = 0;
	}
}

void Scr_FreeScripts(void)
{
	Scr_FreeCompiled();
	Scr_FreeAnimTrees();
	scr_num_builtins = 0;
}

int Scr_IsSystemActive(void) { return vm_inited && level_id; }

static void Scr_Shutdown(void) { vm_inited = 0; }
static void Scr_Abort(void) {}
void Scr_SetLoading(int loading) { loading_scripts = loading; }
void Scr_ResetTimeout(void) { op_budget = 10000000; }

unsigned Scr_CreateCanonicalFilename(const char *name)
{
	char buf[MAX_QPATH];
	Scr_CanonicalFilename(buf, name, sizeof buf);
	return SL_GetString(buf, 0);
}

static unsigned SL_GetString_api(const char *s, int user) { return SL_GetString(s, user); }
static unsigned SL_GetLowercaseString_api(const char *s, int user) { return SL_GetLowercaseString(s, user); }
static unsigned SL_FindLowercaseString_api(const char *s) { return SL_FindLowercaseString(s); }
static const char *SL_ConvertToString_api(unsigned h) { return SL_ConvertToString((uint16_t)h); }
static void Scr_SetString_api(uint16_t *to, unsigned h) { Scr_SetString(to, (uint16_t)h); }
static unsigned Scr_AllocString_api(const char *s) { return Scr_AllocString(s); }

static void *MT_Alloc(int size, int type)
{
	(void)type;
	return Z_Malloc((size_t)size);
}
static void MT_Free(void *p, unsigned size)
{
	(void)size;
	free(p);
}

// fills the game's table (game_api.h order); a slot left NULL stays the caller's stub
void Scr_FillImports(void **t)
{
	Scr_Init();
	void *fns[102] = {
		[0] = Scr_GetBool, [1] = Scr_GetInt, [2] = Scr_GetAnim, [3] = Scr_GetAnimTree, [4] = Scr_GetFloat,
		[5] = Scr_GetString, [6] = Scr_GetConstString, [7] = Scr_GetDebugString, [8] = Scr_GetIString,
		[9] = Scr_GetConstIString, [10] = Scr_GetVector, [11] = Scr_GetFunc, [12] = Scr_GetType,
		[13] = Scr_GetPointerType, [14] = Scr_GetEntityNum, [15] = Scr_GetNumParam, [16] = Scr_AddBool,
		[17] = Scr_AddInt, [18] = Scr_AddFloat, [19] = Scr_AddAnim, [20] = Scr_AddUndefined, [21] = Scr_AddEntityNum,
		[22] = Scr_AddStruct, [23] = Scr_AddString, [24] = Scr_AddIString, [25] = Scr_AddConstString,
		[26] = Scr_AddVector, [27] = Scr_AddObject, [28] = Scr_AddArray, [29] = Scr_AddArrayStringIndexed,
		[30] = Scr_MakeArray, [31] = Scr_BeginLoadScripts, [32] = Scr_BeginLoadAnimTrees, [33] = Scr_EndLoadScripts,
		[34] = Scr_EndLoadAnimTrees, [35] = Scr_PrecacheAnimTrees_api, [36] = Scr_FreeScripts,
		[37] = Scr_FreeGameVariable, [38] = Scr_ShutdownSystem, [39] = Scr_IsSystemActive,
		[40] = Scr_AddExecThread, [41] = Scr_AddExecEntThreadNum, [42] = Scr_ExecThread, [43] = Scr_ExecEntThreadNum,
		[44] = Scr_IsThreadAlive, [45] = Scr_GameError, [46] = Scr_ErrorWithDialogMessage, [47] = Scr_ParamError,
		[48] = Scr_ObjectError, [49] = Scr_SetDynamicEntityField, [50] = Scr_FreeEntityNum, [51] = Scr_GetEntityId,
		[52] = Scr_SetClassMap, [53] = Scr_RemoveClassMap, [56] = Scr_AddClassField, [57] = Scr_AddFields,
		[58] = Scr_FindField, [59] = Scr_GetOffset, [60] = Scr_CopyEntityNum, [61] = Scr_Init, [62] = Scr_Shutdown,
		[63] = Scr_Abort, [64] = Scr_SetLoading, [65] = Scr_InitSystem, [66] = Scr_AllocGameVariable,
		[79] = Scr_LoadScript, [80] = Scr_FindAnimTree, [81] = Scr_FindAnim, [82] = Scr_GetFunctionHandle, [83] = Scr_FreeThread, [86] = Scr_SetString_api,
		[87] = Scr_AllocString_api, [88] = Scr_NotifyNum, [89] = Scr_NotifyId, [90] = SL_ConvertToString_api,
		[91] = SL_GetString_api, [92] = SL_GetLowercaseString_api, [93] = SL_FindLowercaseString_api,
		[94] = Scr_CreateCanonicalFilename, [95] = Scr_SetTime, [96] = Scr_RunCurrentThreads,
		[97] = Scr_ResetTimeout, [98] = Scr_GetAnimsIndex, [99] = Scr_GetAnims, [100] = MT_Alloc, [101] = MT_Free,
	};
	for (int i = 0; i < 102; i++)
		if (fns[i])
			t[i] = fns[i];
}

// scriptUsage 0x470580 / stringUsage 0x46dbc0 (operator commands): the original reports its own
// allocator (script variable buckets per thread function and entity type; free buckets per size
// class); ours in the same frame with our figures: per object type, the count, the variables held,
// the endon registrations; the string table's live entries
void Scr_ScriptUsage_f(void)
{
	int count[VAR_COUNT] = {0}, vars[VAR_COUNT] = {0}, endons[VAR_COUNT] = {0};
	for (int id = 1; objects && id < MAX_OBJECTS; id++) {
		const object_t *o = &objects[id];
		if (!o->type || o->type >= VAR_COUNT)
			continue;
		count[o->type]++, vars[o->type] += o->num;
		for (int i = 0; i < o->num_regs; i++)
			endons[o->type] += o->regs[i].endon;
	}
	Com_Printf("********************************\n");
	for (int t = VAR_THREAD; t < VAR_COUNT; t++)
		if (count[t])
			Com_Printf("%s... count: %d, var usage: %d, endon usage: %d\n", var_typename[t], count[t], vars[t], endons[t]);
	Com_Printf("********************************\n");
}

void SL_StringUsage_f(void)
{
	Com_Printf("********************************\n");
	Com_Printf("total strings: %d of 65535\n", SL_NumStrings());
	Com_Printf("********************************\n");
}
