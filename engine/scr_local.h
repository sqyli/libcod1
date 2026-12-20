// libcod1 engine: the GSC script system (script/* in the Mac 1.3 dump; CoDMP.exe 1.1 0x469000-0x481000).
// Our own design behind the original's interface (game_api.h's 102 functions): the game DLL only sees
// type numbers, 16-bit string handles, 16-bit object ids, function handles and thread ids.
// Values follow retail semantics (docs/engine-notes.md "GSC"): arrays are copy-on-write values,
// structs/entities references; identifiers and field names fold case, strings and array keys don't.
#pragma once
#include "common.h"
#include "xanim.h"
#include <stdint.h>

// value types: retail numbering (var_typename 0x5757c8), visible through Scr_GetType
enum {
	VAR_UNDEFINED,
	VAR_STRING,
	VAR_ISTRING,
	VAR_VECTOR,
	VAR_FLOAT,
	VAR_INTEGER,
	VAR_CODEPOS,
	VAR_OBJECT,
	VAR_KEYVALUE,
	VAR_FUNCTION,
	VAR_STACK,
	VAR_ANIMATION,
	// object types (Scr_GetPointerType)
	VAR_THREAD,
	VAR_ENTITY,
	VAR_STRUCT,
	VAR_ARRAY,
	VAR_DEADTHREAD,
	VAR_DEADENTITY,
	VAR_DEADOBJECT,
	VAR_COUNT,
	VAR_REF = 32, // internal: an assignable place (compiler's lvalues), never seen by scripts
};

extern const char *const var_typename[VAR_COUNT];

typedef struct {
	uint8_t kind; // REF_LOCAL, REF_FIELD, REF_INDEX
	uint16_t obj; // REF_FIELD/REF_INDEX: the object; REF_LOCAL: the slot
	uint8_t key_type; // REF_INDEX: VAR_INTEGER or VAR_STRING
	int32_t key; // field name (string handle), array index or key string
} scr_ref_t;

typedef struct {
	int type;
	union {
		int32_t i;
		float f;
		uint16_t str; // VAR_STRING, VAR_ISTRING (holds a reference)
		float v[3];
		uint16_t obj; // VAR_OBJECT (holds a reference)
		int32_t func; // VAR_FUNCTION: function index
		uint32_t anim; // VAR_ANIMATION: tree << 16 | anim
		scr_ref_t ref;
	} u;
} scr_value_t;

// scr_string.c: interned strings, 16-bit handles (0 = none), reference counted
void SL_Init(void);
uint16_t SL_GetString(const char *s, int user);	  // exact text, +1 reference
uint16_t SL_GetStringOfLen(const char *s, int len, int user);
uint16_t SL_GetLowercaseString(const char *s, int user); // lowercased, +1 reference
uint16_t SL_FindString(const char *s);		  // no reference; 0 when missing
uint16_t SL_FindLowercaseString(const char *s);
const char *SL_ConvertToString(uint16_t h);
int SL_GetStringLen(uint16_t h);
void SL_AddRefToString(uint16_t h);
void SL_RemoveRefToString(uint16_t h);
void Scr_SetString(uint16_t *to, uint16_t h); // the game's string fields: references moved
uint16_t Scr_AllocString(const char *s);
int SL_NumStrings(void);
void Scr_ScriptUsage_f(void); // the scriptUsage / stringUsage operator commands
void SL_StringUsage_f(void);

// scr_vm.c: values and objects
void Scr_AddRefToValue(const scr_value_t *v);
void Scr_RemoveRefToValue(const scr_value_t *v);
void Scr_AddRefToObject(uint16_t id);
void Scr_RemoveRefToObject(uint16_t id);
uint16_t Scr_AllocArray(void);
int Scr_ObjectType(uint16_t id);

// scr_compile.c: one function of a loaded script
typedef struct {
	uint16_t file;	 // canonical filename (string handle)
	uint16_t name;	 // lowercase name
	int code;	 // offset in scr_code
	int num_params, num_locals;
} scr_function_t;

extern uint8_t *scr_code;
extern int scr_code_len;
extern scr_function_t *scr_functions;
extern int scr_num_functions;

int Scr_CompileFile(uint16_t filename); // <name>.gsc and the files it references; 0 when missing (a compile error drops)
int Scr_CompileText(const char *name, const char *text); // a script from memory (tests)
int Scr_LinkFunctions(void);		// after loading: fills in cross-file calls (unknown function: error)
int Scr_FindFunction(uint16_t file, uint16_t name); // index or -1
int Scr_SourceLine(int code_pos, const char **file, const char **text, int *src); // the line of a code offset, 0 unknown
void Scr_CanonicalFilename(char *out, const char *in, int size); // lowercase, '/' separated
void Scr_FreeCompiled(void);

// bytecode (scr_compile.c emits, scr_vm.c runs)
enum {
	OP_END, // return undefined
	OP_RETURN,
	OP_UNDEF,
	OP_INT,	  // i32
	OP_FLOAT, // f32
	OP_STRING,	 // u16
	OP_ISTRING,	 // u16
	OP_ANIMATION, // u32 tree << 16 | node (filled in when the trees are built)
	OP_VECTOR,	 // pops z, y, x
	OP_FUNCPTR,	 // i32 function index
	OP_SELF,
	OP_LEVEL,
	OP_GAME,
	OP_ANIM,
	OP_EMPTY_ARRAY,
	OP_LOCAL, // u8 slot
	OP_FIELD, // u16 name: pops the object
	OP_SIZE,
	OP_INDEX, // pops key, container
	OP_POP,
	OP_DUP,
	// lvalues
	OP_REF_LOCAL, // u8
	OP_REF_GAME,
	OP_REF_FIELD, // u16 name: pops the object
	OP_REF_INDEX, // pops key, container ref; creates/copies the array
	OP_LOAD_REF,  // pops ref, pushes its value (keeps nothing)
	OP_STORE,     // pops ref, then the value under it
	OP_CLEAR,     // pops ref: x = undefined (the key goes away)
	OP_DUP_REF,   // the ref under the top value
	// operators
	OP_OR,
	OP_XOR,
	OP_AND,
	OP_EQ,
	OP_NE,
	OP_LT,
	OP_GT,
	OP_LE,
	OP_GE,
	OP_SHL,
	OP_SHR,
	OP_ADD,
	OP_SUB,
	OP_MUL,
	OP_DIV,
	OP_MOD,
	OP_NOT,
	OP_BITNOT,
	OP_NEG,
	OP_CAST_INT,
	OP_CAST_FLOAT,
	OP_CAST_BOOL,
	OP_INC,
	OP_DEC,
	// control
	OP_JUMP,	  // i32 relative to the next op
	OP_JUMP_FALSE,	  // i32: pops a bool
	OP_JUMP_FALSE_KEEP, // i32: && (false: keeps 0 and jumps, else pops)
	OP_JUMP_TRUE_KEEP,  // i32: ||
	OP_SWITCH, // u16 count, i32 default (or end), i32 end, then count x (u8 type, i32 value, i32 target)
	// calls: arguments pushed last first
	OP_CALL,	     // i32 function, u8 argc (self kept)
	OP_CALL_METHOD,	     // i32 function, u8 argc: pops self after the args
	OP_CALL_PTR,	     // u8 argc: pops the function value
	OP_CALL_METHOD_PTR,  // u8 argc: pops function value, then self
	OP_THREAD,	     // i32 function, u8 argc
	OP_THREAD_METHOD,    // i32 function, u8 argc
	OP_THREAD_PTR,	     // u8 argc
	OP_THREAD_METHOD_PTR, // u8 argc
	OP_BUILTIN,	     // i32 builtin index, u8 argc
	OP_BUILTIN_METHOD,   // i32 builtin index, u8 argc: pops self
	// threads
	OP_WAIT,
	OP_WAITTILL,	  // u8 out count: pops object, event; resumes with the notify's first <count> args pushed (first on top)
	OP_WAITTILLMATCH, // u8 argc: pops object, event, then the values to match
	OP_NOTIFY,	  // u8 argc: pops object, event, then the args
	OP_ENDON,	  // pops event, object
	OP_NOP,
};

// builtins: resolved through the game's Scr_GetFunction/Scr_GetMethod at compile time
typedef void (*scr_builtin_t)(void);
typedef void (*scr_method_t)(int entref);
extern void *scr_builtins[];
extern int scr_num_builtins;
int Scr_RegisterBuiltin(void *fn);

// the game's callbacks (GAME_SCR_*), set by the exchange
typedef void *(*scr_getfunction_t)(const char **name, int *developer);
typedef void (*scr_objectfield_t)(int classnum, int entnum, int offset);
extern scr_getfunction_t scr_game_getfunction, scr_game_getmethod;
extern scr_objectfield_t scr_game_setfield, scr_game_getfield;

__attribute__((noreturn)) void Scr_Error(const char *fmt, ...) PRINTF(1, 2); // runtime
// scr_anim.c: animation trees
typedef struct {
	const char *name;
	int num_nodes;
	struct {
		uint16_t child_count, parent; // child_count 0: a clip
		uint16_t flags, first_child;  // groups
		uint16_t name;		      // clips: lowercase name
		const xanim_t *anim;	      // clips: NULL when the file is missing
	} entries[];
} scr_animtree_t;
int Scr_UsingTree(const char *name); // #using_animtree: the tree's number (1 up)
void Scr_UseAnimInCode(int tree, uint16_t anim, int code_at);
void Scr_FindAnim(const char *tree, const char *anim, void *ref);
void Scr_PrecacheAnimTrees(void);
scr_animtree_t *Scr_GetAnims(int index);
int Scr_GetAnimsIndex(const scr_animtree_t *tree);
scr_animtree_t *Scr_FindAnimTree(const char *name);
int Scr_NumAnimTrees(void);
void Scr_FreeAnimTrees(void);

void Scr_FillImports(void **table); // the game's 102 script functions (game_api.h order)
void Scr_NotifyObject(uint16_t obj, uint16_t name, int argc);
void Scr_AddConstString(unsigned h); // onto the parameter stack (a reference added)
void Scr_RunCurrentThreads(void);
void Scr_SetTime(int time);
__attribute__((noreturn)) void Scr_CompileError(int pos, const char *fmt, ...) PRINTF(2, 3);

// the script API the game uses (game_api.h's table; retail names). Parameters: index 0 is the first
typedef struct {
	uint16_t id, pad; // out: the class's object
	const char *name;
} class_map_t;
int Scr_GetBool(unsigned index);
int Scr_GetInt(unsigned index);
float Scr_GetFloat(unsigned index);
unsigned Scr_GetConstString(unsigned index);
const char *Scr_GetString(unsigned index);
unsigned Scr_GetConstIString(unsigned index);
const char *Scr_GetIString(unsigned index);
const char *Scr_GetDebugString(unsigned index);
unsigned Scr_GetAnim(unsigned index, scr_animtree_t **tree);
scr_animtree_t *Scr_GetAnimTree(unsigned index);
void Scr_GetVector(unsigned index, float *out);
int Scr_GetFunc(unsigned index);
int Scr_GetType(unsigned index);
int Scr_GetPointerType(unsigned index);
int Scr_GetEntityNum(unsigned index, unsigned *classnum);
int Scr_GetNumParam(void);
void Scr_AddBool(int b);
void Scr_AddInt(int i);
void Scr_AddFloat(float f);
void Scr_AddAnim(unsigned anim);
void Scr_AddUndefined(void);
void Scr_AddObject(unsigned id);
void Scr_AddEntityNum(int entnum, int classnum);
void Scr_AddStruct(void);
void Scr_AddString(const char *s);
void Scr_AddIString(const char *s);
void Scr_AddVector(const float *v);
void Scr_MakeArray(void);
void Scr_AddArray(void);
void Scr_AddArrayStringIndexed(unsigned name);
void Scr_BeginLoadScripts(void);
int Scr_LoadScript(const char *filename);
void Scr_EndLoadScripts(void);
int Scr_GetFunctionHandle(const char *filename, const char *name);
unsigned Scr_ExecThread(int handle, int argc);
unsigned Scr_ExecEntThreadNum(int entnum, int classnum, int handle, int argc);
void Scr_AddExecThread(int handle, int argc);
void Scr_AddExecEntThreadNum(int entnum, int classnum, int handle, int argc);
void Scr_FreeThread(unsigned id);
int Scr_IsThreadAlive(unsigned id);
__attribute__((noreturn)) void Scr_ParamError(unsigned index, const char *msg);
__attribute__((noreturn)) void Scr_ObjectError(const char *msg);
unsigned Scr_GetEntityId(int entnum, int classnum);
void Scr_FreeEntityNum(int entnum, int classnum);
void Scr_CopyEntityNum(int from, int to, int classnum);
void Scr_SetDynamicEntityField(int entnum, int classnum, unsigned name);
void Scr_SetClassMap(class_map_t *map, unsigned count);
void Scr_RemoveClassMap(void);
void Scr_AddClassField(unsigned class_id, const char *name, unsigned offset);
int Scr_GetOffset(unsigned class_id, const char *name);
int Scr_FindField(const char *name, int *type);
void Scr_AddFields(const char *path, const char *ext);
void Scr_NotifyNum(int entnum, int classnum, unsigned name, unsigned argc);
void Scr_NotifyId(unsigned id, unsigned name, unsigned argc);
void Scr_Init(void);
void Scr_InitSystem(int user, int time);
void Scr_AllocGameVariable(void);
void Scr_FreeGameVariable(int complete);
void Scr_ShutdownSystem(void);
void Scr_FreeScripts(void);
int Scr_IsSystemActive(void);
void Scr_SetLoading(int loading);
void Scr_ResetTimeout(void);
unsigned Scr_CreateCanonicalFilename(const char *name);
