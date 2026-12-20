// libcod1 engine: the GSC compiler (retail scr_parser/scr_yacc/scr_compiler.cpp). Our own lexer,
// recursive-descent parser and code generator for the original's language: every stock MP and SP
// script compiles (build/scr_check). Evaluation order as the original: call arguments last first,
// then the receiver; an assignment's value before its target.
#include "scr_local.h"
#include <ctype.h>
#include <limits.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

uint8_t *scr_code;
int scr_code_len;
static int code_size;
scr_function_t *scr_functions;
int scr_num_functions;
static int functions_size;

// ---- loaded files: their source kept for error positions

typedef struct {
	uint16_t name; // canonical, without .gsc
	char *text;
	int code_start, code_end;
	int state; // 1 compiling, 2 done
	int own_text; // Z_Malloc (Scr_CompileText), else FS_ReadFile's
} scr_file_t;

static scr_file_t *files;
static int num_files;

// call sites to link once every referenced file is in
typedef struct {
	int at;	       // code offset of the i32
	uint16_t file, name;
	int pos;       // source offset (error)
	int file_index; // where the call is
} fixup_t;

static fixup_t *fixups;
static int num_fixups, fixups_size;

static void *grow(void *p, int *size, int want, size_t elem)
{
	if (want <= *size)
		return p;
	int n = *size ? *size : 64;
	while (n < want)
		n *= 2;
	p = realloc(p, (size_t)n * elem);
	if (!p)
		Com_Error("Scr: out of memory");
	*size = n;
	return p;
}

// ---- errors

static jmp_buf compile_abort;
static int cur_file = -1; // files[] index being compiled

static int line_of(const char *text, int pos)
{
	int line = 1;
	for (int i = 0; i < pos && text[i]; i++)
		line += text[i] == '\n';
	return line;
}

void Scr_CompileError(int pos, const char *fmt, ...)
{
	char msg[1024];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(msg, sizeof msg, fmt, ap);
	va_end(ap);
	// Scr_CompileError 0x46ef60: the place (file, line, the line, a caret) with developer only
	Com_Printf("\n");
	Com_Printf("******* script compile error *******\n");
	if (cur_file >= 0 && Cvar_VariableIntegerValue("developer")) {
		const char *text = files[cur_file].text;
		int line = line_of(text, pos), start = pos;
		while (start > 0 && text[start - 1] != '\n')
			start--;
		int end = start;
		while (text[end] && text[end] != '\n' && text[end] != '\r')
			end++;
		char name[256];
		snprintf(name, sizeof name, "%s.gsc", SL_ConvertToString(files[cur_file].name));
		for (char *c = name; *c; c++) // the original's file names are Windows paths
			if (*c == '/')
				*c = '\\';
		Com_Printf("%s: (file '%s', line %d)\n%.*s\n%*s*\n", msg, name, line, end - start, text + start, pos - start, "");
	} else
		Com_Printf("%s\n", msg);
	Com_Printf("************************************\n");
	longjmp(compile_abort, 1);
}

// ---- lexer

enum {
	T_EOF = 256,
	T_IDENT,    // lowercase in tok_str
	T_PATH,	    // a\b\c (lowercase, '/' separated)
	T_INT,
	T_FLOAT,
	T_STRING,
	T_ISTRING,  // &"..."
	T_ANIMREF,  // %name
	T_COLONCOLON,
	T_EQ, T_NE, T_LE, T_GE, T_ANDAND, T_OROR, T_SHL, T_SHR, T_INC, T_DEC,
	T_ASSIGN_OP, // +=, -=, ... (tok_op = the operator's char or T_SHL/T_SHR)
	T_USING_ANIMTREE, T_ANIMTREE, T_DEV_BEGIN, T_DEV_END,
	// keywords
	T_IF, T_ELSE, T_WHILE, T_DO, T_FOR, T_SWITCH, T_CASE, T_DEFAULT, T_BREAK, T_CONTINUE, T_RETURN,
	T_WAIT, T_THREAD, T_WAITTILL, T_WAITTILLMATCH, T_NOTIFY, T_ENDON, T_UNDEFINED, T_SELF, T_LEVEL,
	T_GAME, T_ANIM, T_TRUE, T_FALSE,
};

static const struct {
	const char *word;
	int tok;
} keywords[] = {
	{"if", T_IF}, {"else", T_ELSE}, {"while", T_WHILE}, {"do", T_DO}, {"for", T_FOR}, {"switch", T_SWITCH},
	{"case", T_CASE}, {"default", T_DEFAULT}, {"break", T_BREAK}, {"continue", T_CONTINUE},
	{"return", T_RETURN}, {"wait", T_WAIT}, {"thread", T_THREAD}, {"waittill", T_WAITTILL},
	{"waittillmatch", T_WAITTILLMATCH}, {"notify", T_NOTIFY}, {"endon", T_ENDON}, {"undefined", T_UNDEFINED},
	{"self", T_SELF}, {"level", T_LEVEL}, {"game", T_GAME}, {"anim", T_ANIM},
};

static const char *src;
static int src_pos;
static int tok, tok_pos, tok_op;
static int tok_int;
static float tok_float;
static char tok_str[MAX_STRING_CHARS * 4];
static int prev_tok;
static uint16_t cur_animtree; // #using_animtree in force

static int ends_operand(int t) { return t == T_IDENT || t == T_INT || t == T_FLOAT || t == ')' || t == ']' || (t >= T_UNDEFINED && t <= T_FALSE); }

static void skip_space(void)
{
	for (;;) {
		char c = src[src_pos];
		if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v')
			src_pos++;
		else if (c == '/' && src[src_pos + 1] == '/')
			while (src[src_pos] && src[src_pos] != '\n')
				src_pos++;
		else if (c == '/' && src[src_pos + 1] == '*') {
			int start = src_pos;
			src_pos += 2;
			while (src[src_pos] && !(src[src_pos] == '*' && src[src_pos + 1] == '/'))
				src_pos++;
			if (!src[src_pos])
				Scr_CompileError(start, "unexpected end of file found");
			src_pos += 2;
		} else
			return;
	}
}

static int is_ident_start(int c) { return isalpha(c) || c == '_'; }
static int is_ident(int c) { return isalnum(c) || c == '_'; }

static void read_string(int quote_pos)
{
	int n = 0;
	src_pos++; // "
	while (src[src_pos] != '"') {
		char c = src[src_pos];
		if (!c || c == '\n')
			Scr_CompileError(quote_pos, "bad syntax");
		if (c == '\\' && src[src_pos + 1]) { // StringValue: \n \r \t, anything else itself
			c = src[++src_pos];
			c = c == 'n' ? '\n' : c == 'r' ? '\r' : c == 't' ? '\t' : c;
		}
		if (n < (int)sizeof tok_str - 1)
			tok_str[n++] = c;
		src_pos++;
	}
	src_pos++;
	tok_str[n] = 0;
}

static void next(void)
{
	prev_tok = tok;
again:
	skip_space();
	tok_pos = src_pos;
	int c = (unsigned char)src[src_pos];
	if (!c) {
		tok = T_EOF;
		return;
	}
	if (c == '/' && src[src_pos + 1] == '#') {
		src_pos += 2;
		if (!Cvar_VariableIntegerValue("developer_script")) { // the block is dropped
			int start = tok_pos;
			for (;;) {
				skip_space();
				if (!src[src_pos])
					Scr_CompileError(start, "unexpected end of file found");
				if (src[src_pos] == '#' && src[src_pos + 1] == '/')
					break;
				if (src[src_pos] == '"') {
					read_string(src_pos);
					continue;
				}
				src_pos++;
			}
			src_pos += 2;
			goto again;
		}
		tok = T_DEV_BEGIN;
		return;
	}
	if (c == '#' && src[src_pos + 1] == '/') {
		src_pos += 2;
		tok = T_DEV_END;
		return;
	}
	if (c == '#') {
		int n = 0;
		src_pos++;
		while (is_ident(src[src_pos]) && n < 63)
			tok_str[n++] = (char)tolower((unsigned char)src[src_pos++]);
		tok_str[n] = 0;
		if (!strcmp(tok_str, "using_animtree")) // (no #include in CoD 1: "bad syntax" as the original)
			tok = T_USING_ANIMTREE;
		else if (!strcmp(tok_str, "animtree"))
			tok = T_ANIMTREE;
		else
			Scr_CompileError(tok_pos, "bad syntax");
		return;
	}
	if (c == '"') {
		read_string(src_pos);
		tok = T_STRING;
		return;
	}
	if (c == '&' && src[src_pos + 1] == '"') {
		src_pos++;
		read_string(src_pos);
		tok = T_ISTRING;
		return;
	}
	if (c == '%' && !ends_operand(prev_tok) && is_ident_start(src[src_pos + 1])) { // an animation, not a modulo
		int n = 0;
		src_pos++;
		while (is_ident(src[src_pos]) && n < (int)sizeof tok_str - 1)
			tok_str[n++] = (char)tolower((unsigned char)src[src_pos++]);
		tok_str[n] = 0;
		tok = T_ANIMREF;
		return;
	}
	if (isdigit(c) || (c == '.' && isdigit((unsigned char)src[src_pos + 1]))) {
		int start = src_pos, is_float = 0;
		while (isdigit((unsigned char)src[src_pos]))
			src_pos++;
		if (src[src_pos] == '.') {
			is_float = 1;
			src_pos++;
			while (isdigit((unsigned char)src[src_pos]))
				src_pos++;
		}
		if (is_float) {
			tok_float = strtof(src + start, NULL); // sscanf %f
			tok = T_FLOAT;
		} else {
			long long v = strtoll(src + start, NULL, 10); // sscanf %d: saturates
			tok_int = v > INT_MAX ? INT_MAX : (int)v;
			tok = T_INT;
		}
		return;
	}
	if (is_ident_start(c)) {
		int n = 0, path = 0;
		for (;;) {
			while (is_ident(src[src_pos]) && n < (int)sizeof tok_str - 1)
				tok_str[n++] = (char)tolower((unsigned char)src[src_pos++]);
			if (src[src_pos] == '\\' && is_ident(src[src_pos + 1])) { // a path: maps\mp\_utility
				tok_str[n++] = '/';
				src_pos++;
				path = 1;
				continue;
			}
			break;
		}
		tok_str[n] = 0;
		if (path) {
			tok = T_PATH;
			return;
		}
		// true/false are the one case-sensitive spelling (retail: "TRUE" is a plain identifier)
		if (!strncmp(src + tok_pos, "true", 4) && n == 4) {
			tok = T_TRUE;
			return;
		}
		if (!strncmp(src + tok_pos, "false", 5) && n == 5) {
			tok = T_FALSE;
			return;
		}
		for (size_t i = 0; i < sizeof keywords / sizeof *keywords; i++)
			if (!strcmp(tok_str, keywords[i].word)) {
				tok = keywords[i].tok;
				return;
			}
		tok = T_IDENT;
		return;
	}
	char d = src[src_pos + 1], e = src[src_pos + 2];
	src_pos++;
	switch (c) {
	case ':':
		if (d == ':') {
			src_pos++;
			tok = T_COLONCOLON;
			return;
		}
		break;
	case '=':
		if (d == '=') {
			src_pos++;
			tok = T_EQ;
			return;
		}
		break;
	case '!':
		if (d == '=') {
			src_pos++;
			tok = T_NE;
			return;
		}
		break;
	case '<':
	case '>':
		if (d == c) {
			src_pos++;
			if (e == '=') {
				src_pos++;
				tok = T_ASSIGN_OP, tok_op = c == '<' ? T_SHL : T_SHR;
				return;
			}
			tok = c == '<' ? T_SHL : T_SHR;
			return;
		}
		if (d == '=') {
			src_pos++;
			tok = c == '<' ? T_LE : T_GE;
			return;
		}
		break;
	case '&':
		if (d == '&') {
			src_pos++;
			tok = T_ANDAND;
			return;
		}
		break;
	case '|':
		if (d == '|') {
			src_pos++;
			tok = T_OROR;
			return;
		}
		break;
	case '+':
		if (d == '+') {
			src_pos++;
			tok = T_INC;
			return;
		}
		break;
	case '-':
		if (d == '-') {
			src_pos++;
			tok = T_DEC;
			return;
		}
		break;
	}
	if (strchr("+-*/%&|^", c) && d == '=') {
		src_pos++;
		tok = T_ASSIGN_OP, tok_op = c;
		return;
	}
	if (strchr("(){}[],;:.=<>+-*/%&|^!~?", c)) {
		tok = c;
		return;
	}
	Scr_CompileError(tok_pos, "bad syntax");
}

static void expect(int t)
{
	if (tok != t)
		Scr_CompileError(tok_pos, "bad syntax");
	next();
}

static int accept(int t)
{
	if (tok != t)
		return 0;
	next();
	return 1;
}

// ---- syntax tree (one arena per file)

enum {
	N_INT, N_FLOAT, N_STRING, N_ISTRING, N_ANIMATION, N_UNDEF, N_SELF, N_LEVEL, N_GAME, N_ANIMOBJ,
	N_EMPTY_ARRAY, N_ANIMTREE, N_LOCAL, N_FIELD, N_INDEX, N_SIZE, N_VECTOR, N_BINOP, N_ANDAND, N_OROR, N_NOT, N_BITNOT,
	N_NEG, N_CAST_INT, N_CAST_FLOAT, N_FUNCREF, N_CALL,
	S_EXPR, S_ASSIGN, S_INC, S_DEC, S_BLOCK, S_IF, S_WHILE, S_DO, S_FOR, S_SWITCH, S_CASE, S_DEFAULT,
	S_BREAK, S_CONTINUE, S_RETURN, S_WAIT, S_WAITTILL, S_WAITTILLMATCH, S_NOTIFY, S_ENDON, S_EMPTY,
};

typedef struct node_s {
	int kind, pos;
	struct node_s *a, *b, *c, *d, *next;
	int op;		  // N_BINOP / S_ASSIGN: OP_*; N_CALL: flags
	int ival;
	float fval;
	uint16_t str;	  // strings, names
	uint16_t path;	  // N_CALL / N_FUNCREF: the file (0: this one)
} node_t;

enum { CALL_THREAD = 1, CALL_POINTER = 2, CALL_PATH = 4 }; // N_CALL flags

static char *arena;
static int arena_used, arena_size;

static node_t *new_node(int kind, int pos)
{
	if (arena_used + (int)sizeof(node_t) > arena_size) {
		// chained blocks: the old block's nodes stay valid (never moved)
		char **block = malloc(sizeof(char *) + 65536);
		*block = arena;
		arena = (char *)block;
		arena_used = sizeof(char *);
		arena_size = sizeof(char *) + 65536;
	}
	node_t *n = (node_t *)(arena + arena_used);
	arena_used += (int)((sizeof(node_t) + 7) & ~7u);
	memset(n, 0, sizeof *n);
	n->kind = kind, n->pos = pos;
	return n;
}

static void free_arena(void)
{
	while (arena) {
		char *prev = *(char **)arena;
		free(arena);
		arena = prev;
	}
	arena_used = arena_size = 0;
}

// strings the compiler makes: kept for the life of the compiled code
static uint16_t *code_strings;
static int num_code_strings, code_strings_size;

static uint16_t keep_string(const char *s, int lower)
{
	uint16_t h = lower ? SL_GetLowercaseString(s, 1) : SL_GetString(s, 1);
	code_strings = grow(code_strings, &code_strings_size, num_code_strings + 1, sizeof *code_strings);
	code_strings[num_code_strings++] = h;
	return h;
}

// ---- parser

static node_t *expression(void);
static node_t *unary(void);
static node_t *statement(void);

// the next non-blank character after the current token
static char peek_char(void)
{
	int p = src_pos;
	while (src[p] == ' ' || src[p] == '\t' || src[p] == '\n' || src[p] == '\r')
		p++;
	return src[p];
}

// argument list after '(' already read
static node_t *arguments(void)
{
	node_t *first = NULL, **link = &first;
	if (accept(')'))
		return NULL;
	do {
		*link = expression();
		link = &(*link)->next;
	} while (accept(','));
	expect(')');
	return first;
}

// a call's callee and arguments: name(...), path::name(...), ::name? (no), [[expr]](...)
static node_t *call_after_receiver(node_t *receiver, int flags, int pos)
{
	node_t *n = new_node(N_CALL, pos);
	n->a = receiver;
	n->op = flags;
	if (tok == '[') { // [[ expr ]]( ... )
		next();
		expect('[');
		n->c = expression();
		expect(']');
		expect(']');
		n->op |= CALL_POINTER;
	} else if (tok == T_PATH || (tok == T_IDENT && src[src_pos] == ':' && src[src_pos + 1] == ':')) {
		n->path = keep_string(tok_str, 1);
		next();
		expect(T_COLONCOLON);
		if (tok != T_IDENT)
			Scr_CompileError(tok_pos, "bad syntax");
		n->str = keep_string(tok_str, 1);
		n->op |= CALL_PATH;
		next();
	} else if (tok == T_COLONCOLON) {
		next();
		if (tok != T_IDENT)
			Scr_CompileError(tok_pos, "bad syntax");
		n->str = keep_string(tok_str, 1);
		next();
	} else if (tok == T_IDENT || tok == T_WAITTILL || tok == T_NOTIFY || tok == T_ENDON || tok == T_WAITTILLMATCH) {
		n->str = keep_string(tok_str, 1);
		next();
	} else
		Scr_CompileError(tok_pos, "bad syntax");
	expect('(');
	n->b = arguments();
	return n;
}


static node_t *primary(void)
{
	int pos = tok_pos;
	node_t *n;
	switch (tok) {
	case T_INT:
		n = new_node(N_INT, pos);
		n->ival = tok_int;
		next();
		return n;
	case T_FLOAT:
		n = new_node(N_FLOAT, pos);
		n->fval = tok_float;
		next();
		return n;
	case T_TRUE:
	case T_FALSE:
		n = new_node(N_INT, pos);
		n->ival = tok == T_TRUE;
		next();
		return n;
	case T_STRING:
		n = new_node(N_STRING, pos);
		n->str = keep_string(tok_str, 0);
		next();
		return n;
	case T_ISTRING:
		n = new_node(N_ISTRING, pos);
		n->str = keep_string(tok_str, 0);
		next();
		return n;
	case T_ANIMREF:
		n = new_node(N_ANIMATION, pos);
		n->str = keep_string(tok_str, 1);
		n->path = cur_animtree;
		next();
		return n;
	case T_UNDEFINED:
		next();
		return new_node(N_UNDEF, pos);
	case T_ANIMTREE:
		next();
		n = new_node(N_ANIMTREE, pos);
		n->path = cur_animtree;
		return n;
	case T_SELF:
		next();
		return new_node(N_SELF, pos);
	case T_LEVEL:
		next();
		return new_node(N_LEVEL, pos);
	case T_GAME:
		next();
		return new_node(N_GAME, pos);
	case T_ANIM:
		next();
		return new_node(N_ANIMOBJ, pos);
	case T_COLONCOLON: // ::func, a function pointer
		next();
		if (tok != T_IDENT)
			Scr_CompileError(tok_pos, "bad syntax");
		n = new_node(N_FUNCREF, pos);
		n->str = keep_string(tok_str, 1);
		next();
		return n;
	case T_PATH:
	case T_IDENT:
		if (tok == T_PATH || peek_char() == ':') {
			uint16_t path = keep_string(tok_str, 1);
			next();
			expect(T_COLONCOLON);
			if (tok != T_IDENT)
				Scr_CompileError(tok_pos, "bad syntax");
			uint16_t name = keep_string(tok_str, 1);
			next();
			if (tok != '(') { // path::func, a pointer
				n = new_node(N_FUNCREF, pos);
				n->str = name, n->path = path;
				return n;
			}
			next();
			n = new_node(N_CALL, pos);
			n->str = name, n->path = path, n->op = CALL_PATH;
			n->b = arguments();
			return n;
		}
		{
			uint16_t name = keep_string(tok_str, 1);
			next();
			if (accept('(')) {
				n = new_node(N_CALL, pos);
				n->str = name;
				n->b = arguments();
				return n;
			}
			n = new_node(N_LOCAL, pos);
			n->str = name;
			return n;
		}
	case T_THREAD:
		next();
		return call_after_receiver(NULL, CALL_THREAD, pos);
	case '[':
		if (src[src_pos] == '[')
			return call_after_receiver(NULL, 0, pos);
		next();
		expect(']');
		return new_node(N_EMPTY_ARRAY, pos);
	case '(': {
		next();
		// casts: (int) (float)
		if (tok == T_IDENT && (!strcmp(tok_str, "int") || !strcmp(tok_str, "float")) && src[src_pos] == ')') {
			int k = !strcmp(tok_str, "int") ? N_CAST_INT : N_CAST_FLOAT;
			next();
			expect(')');
			n = new_node(k, pos);
			n->a = unary();
			return n;
		}
		node_t *e = expression();
		if (accept(',')) { // (x, y, z)
			n = new_node(N_VECTOR, pos);
			n->a = e;
			n->b = expression();
			expect(',');
			n->c = expression();
			expect(')');
			return n;
		}
		expect(')');
		return e;
	}
	}
	Scr_CompileError(pos, "bad syntax");
}

static node_t *postfix(void)
{
	node_t *n = primary();
	for (;;) {
		int pos = tok_pos;
		if (tok == '.') {
			next();
			if (tok == T_IDENT && !strcmp(tok_str, "size")) {
				next();
				node_t *s = new_node(N_SIZE, pos);
				s->a = n;
				n = s;
				continue;
			}
			if (tok != T_IDENT && !(tok >= T_IF && tok <= T_FALSE))
				Scr_CompileError(tok_pos, "bad syntax");
			node_t *f = new_node(N_FIELD, pos);
			f->a = n;
			f->str = keep_string(tok_str, 1);
			next();
			n = f;
		} else if (tok == '[' && src[src_pos] != '[') {
			next();
			node_t *i = new_node(N_INDEX, pos);
			i->a = n;
			i->b = expression();
			expect(']');
			n = i;
		} else if (tok == T_THREAD || tok == T_PATH || (tok == '[' && src[src_pos] == '[') ||
			   (tok == T_IDENT && (peek_char() == '(' || peek_char() == ':'))) { // a method call
			int flags = accept(T_THREAD) ? CALL_THREAD : 0;
			n = call_after_receiver(n, flags, pos);
		} else
			return n;
	}
}

static node_t *unary(void)
{
	int pos = tok_pos, k;
	if (tok == '!')
		k = N_NOT;
	else if (tok == '~')
		k = N_BITNOT;
	else if (tok == '-')
		k = N_NEG;
	else
		return postfix();
	next();
	node_t *n = new_node(k, pos);
	n->a = unary();
	return n;
}

// binary levels, loosest first (C's): || && | ^ & (== !=) (< > <= >=) (<< >>) (+ -) (* / %)
static int binary_level(int t, int *op)
{
	switch (t) {
	case T_OROR: return 1;
	case T_ANDAND: return 2;
	case '|': *op = OP_OR; return 3;
	case '^': *op = OP_XOR; return 4;
	case '&': *op = OP_AND; return 5;
	case T_EQ: *op = OP_EQ; return 6;
	case T_NE: *op = OP_NE; return 6;
	case '<': *op = OP_LT; return 7;
	case '>': *op = OP_GT; return 7;
	case T_LE: *op = OP_LE; return 7;
	case T_GE: *op = OP_GE; return 7;
	case T_SHL: *op = OP_SHL; return 8;
	case T_SHR: *op = OP_SHR; return 8;
	case '+': *op = OP_ADD; return 9;
	case '-': *op = OP_SUB; return 9;
	case '*': *op = OP_MUL; return 10;
	case '/': *op = OP_DIV; return 10;
	case '%': *op = OP_MOD; return 10;
	}
	return 0;
}

static node_t *binary(int min)
{
	node_t *left = unary();
	for (;;) {
		int op = 0, level = binary_level(tok, &op);
		if (!level || level < min)
			return left;
		int pos = tok_pos, t = tok;
		next();
		node_t *n = new_node(t == T_OROR ? N_OROR : t == T_ANDAND ? N_ANDAND : N_BINOP, pos);
		n->op = op;
		n->a = left;
		n->b = binary(level + 1);
		left = n;
	}
}

static node_t *expression(void) { return binary(1); }

static int assign_op(int t)
{
	switch (t) {
	case '|': return OP_OR;
	case '^': return OP_XOR;
	case '&': return OP_AND;
	case T_SHL: return OP_SHL;
	case T_SHR: return OP_SHR;
	case '+': return OP_ADD;
	case '-': return OP_SUB;
	case '*': return OP_MUL;
	case '/': return OP_DIV;
	case '%': return OP_MOD;
	}
	return 0;
}

// expression statements: calls, assignments, ++/--, waittill/notify/endon; no ';' consumed
static node_t *simple_statement(void)
{
	int pos = tok_pos;
	node_t *e = expression();
	node_t *n;
	switch (tok) {
	case '=':
		next();
		n = new_node(S_ASSIGN, pos);
		n->a = e;
		n->b = expression();
		return n;
	case T_ASSIGN_OP:
		n = new_node(S_ASSIGN, pos);
		n->op = assign_op(tok_op);
		next();
		n->a = e;
		n->b = expression();
		return n;
	case T_INC:
	case T_DEC:
		n = new_node(tok == T_INC ? S_INC : S_DEC, pos);
		next();
		n->a = e;
		return n;
	case T_WAITTILL:
	case T_WAITTILLMATCH:
	case T_NOTIFY:
	case T_ENDON: {
		int k = tok == T_WAITTILL ? S_WAITTILL : tok == T_WAITTILLMATCH ? S_WAITTILLMATCH : tok == T_NOTIFY ? S_NOTIFY : S_ENDON;
		next();
		expect('(');
		n = new_node(k, pos);
		n->a = e;
		n->b = arguments();
		if (!n->b)
			Scr_CompileError(pos, "bad syntax");
		if (k == S_WAITTILL)
			for (node_t *o = n->b->next; o; o = o->next)
				if (o->kind != N_LOCAL)
					Scr_CompileError(o->pos, "bad syntax");
		if (k == S_ENDON && n->b->next)
			Scr_CompileError(pos, "bad syntax");
		return n;
	}
	}
	if (e->kind != N_CALL)
		Scr_CompileError(pos, "bad syntax");
	n = new_node(S_EXPR, pos);
	n->a = e;
	return n;
}

static node_t *block_body(int end_tok)
{
	node_t *first = NULL, **link = &first;
	while (tok != end_tok) {
		if (tok == T_EOF)
			Scr_CompileError(tok_pos, "unexpected end of file found");
		*link = statement();
		while (*link)
			link = &(*link)->next;
	}
	next();
	return first;
}

static node_t *statement(void)
{
	int pos = tok_pos;
	node_t *n;
	switch (tok) {
	case '{':
		next();
		n = new_node(S_BLOCK, pos);
		n->a = block_body('}');
		return n;
	case ';':
		next();
		return new_node(S_EMPTY, pos);
	case T_DEV_BEGIN:
		next();
		n = new_node(S_BLOCK, pos);
		n->a = block_body(T_DEV_END);
		return n;
	case T_IF:
		next();
		expect('(');
		n = new_node(S_IF, pos);
		n->a = expression();
		expect(')');
		n->b = statement();
		if (accept(T_ELSE))
			n->c = statement();
		return n;
	case T_WHILE:
		next();
		expect('(');
		n = new_node(S_WHILE, pos);
		n->a = expression();
		expect(')');
		n->b = statement();
		return n;
	case T_DO:
		next();
		n = new_node(S_DO, pos);
		n->b = statement();
		expect(T_WHILE);
		expect('(');
		n->a = expression();
		expect(')');
		expect(';');
		return n;
	case T_FOR:
		next();
		expect('(');
		n = new_node(S_FOR, pos);
		if (tok != ';')
			n->a = simple_statement();
		expect(';');
		if (tok != ';')
			n->b = expression();
		expect(';');
		if (tok != ')')
			n->c = simple_statement();
		expect(')');
		n->d = statement();
		return n;
	case T_SWITCH:
		next();
		expect('(');
		n = new_node(S_SWITCH, pos);
		n->a = expression();
		expect(')');
		expect('{');
		n->b = block_body('}');
		return n;
	case T_CASE: {
		next();
		n = new_node(S_CASE, pos);
		int neg = accept('-');
		if (tok == T_INT)
			n->ival = neg ? -tok_int : tok_int, n->op = VAR_INTEGER;
		else if (tok == T_STRING && !neg)
			n->str = keep_string(tok_str, 0), n->op = VAR_STRING;
		else
			Scr_CompileError(tok_pos, "bad syntax");
		next();
		expect(':');
		return n;
	}
	case T_DEFAULT:
		next();
		expect(':');
		return new_node(S_DEFAULT, pos);
	case T_BREAK:
		next();
		expect(';');
		return new_node(S_BREAK, pos);
	case T_CONTINUE:
		next();
		expect(';');
		return new_node(S_CONTINUE, pos);
	case T_RETURN:
		next();
		n = new_node(S_RETURN, pos);
		if (tok != ';')
			n->a = expression();
		expect(';');
		return n;
	case T_WAIT:
		next();
		n = new_node(S_WAIT, pos);
		n->a = expression();
		expect(';');
		return n;
	}
	n = simple_statement();
	expect(';');
	return n;
}

// ---- code generation

#define MAX_LOCALS 255

typedef struct {
	int breaks[256], num_breaks;
	int continues[256], num_continues;
	int is_switch;
} loop_t;

static uint16_t locals[MAX_LOCALS];
static int num_locals;
static loop_t loops[32];
static int num_loops;

// statement/call positions, for runtime errors
typedef struct {
	int code, file, src;
} srcpos_t;
static srcpos_t *srcpos;
static int num_srcpos, srcpos_size;

static void mark_pos(int src_offset)
{
	srcpos = grow(srcpos, &srcpos_size, num_srcpos + 1, sizeof *srcpos);
	srcpos[num_srcpos++] = (srcpos_t){scr_code_len, cur_file, src_offset};
}

static void emit_bytes(const void *p, int n)
{
	scr_code = grow(scr_code, &code_size, scr_code_len + n, 1);
	memcpy(scr_code + scr_code_len, p, (size_t)n);
	scr_code_len += n;
}

static void emit8(int v)
{
	uint8_t b = (uint8_t)v;
	emit_bytes(&b, 1);
}
static void emit16(int v)
{
	uint16_t w = (uint16_t)v;
	emit_bytes(&w, 2);
}
static void emit32(int v) { emit_bytes(&v, 4); }
static void emitf(float f) { emit_bytes(&f, 4); }

static void patch32(int at, int v) { memcpy(scr_code + at, &v, 4); }

static int emit_jump(int op) // returns where the offset goes
{
	emit8(op);
	emit32(0);
	return scr_code_len - 4;
}

static void land(int at) { patch32(at, scr_code_len - (at + 4)); } // jump target = here

static void jump_back(int op, int target)
{
	emit8(op);
	emit32(target - (scr_code_len + 4));
}

static int local_slot(uint16_t name, int create, int pos)
{
	for (int i = 0; i < num_locals; i++)
		if (locals[i] == name)
			return i;
	if (!create)
		return -1;
	if (num_locals == MAX_LOCALS)
		Scr_CompileError(pos, "too many local variables");
	locals[num_locals] = name;
	return num_locals++;
}

// this file's functions (pass 1), for plain name(...) calls
typedef struct {
	uint16_t name;
	node_t *params, *body;
	int pos;
} funcdef_t;
static funcdef_t *defs;
static int num_defs, defs_size;

static int defined_here(uint16_t name)
{
	for (int i = 0; i < num_defs; i++)
		if (defs[i].name == name)
			return 1;
	return 0;
}

// files referenced by path::func, loaded after this one
static uint16_t *wanted;
static int num_wanted, wanted_size;

static void want_file(uint16_t path)
{
	for (int i = 0; i < num_wanted; i++)
		if (wanted[i] == path)
			return;
	wanted = grow(wanted, &wanted_size, num_wanted + 1, sizeof *wanted);
	wanted[num_wanted++] = path;
}

static void emit_function_ref(uint16_t path, uint16_t name, int pos)
{
	uint16_t file = path ? path : files[cur_file].name;
	if (path)
		want_file(path);
	fixups = grow(fixups, &fixups_size, num_fixups + 1, sizeof *fixups);
	fixups[num_fixups++] = (fixup_t){scr_code_len, file, name, pos, cur_file};
	emit32(-1);
}

static void emit_expr(node_t *n);

static int emit_args(node_t *args) // last first
{
	node_t *list[256];
	int n = 0;
	for (node_t *a = args; a; a = a->next) {
		if (n == 255)
			Scr_CompileError(a->pos, "parameter count exceeds 256");
		list[n++] = a;
	}
	for (int i = n - 1; i >= 0; i--)
		emit_expr(list[i]);
	return n;
}

static void emit_call(node_t *n)
{
	int thread = n->op & CALL_THREAD, method = n->a != NULL;
	mark_pos(n->pos);
	if (n->op & CALL_POINTER) {
		int argc = emit_args(n->b);
		if (method)
			emit_expr(n->a);
		emit_expr(n->c);
		emit8(thread ? (method ? OP_THREAD_METHOD_PTR : OP_THREAD_PTR) : (method ? OP_CALL_METHOD_PTR : OP_CALL_PTR));
		emit8(argc);
		return;
	}
	if (!(n->op & CALL_PATH) && !defined_here(n->str)) { // a builtin from the game
		const char *name = SL_ConvertToString(n->str);
		int developer = 0;
		void *fn = method ? (scr_game_getmethod ? scr_game_getmethod(&name, &developer) : NULL)
				  : (scr_game_getfunction ? scr_game_getfunction(&name, &developer) : NULL);
		if (!fn)
			Scr_CompileError(n->pos, method ? "unknown (builtin) method '%s'" : "unknown (builtin) function '%s'", SL_ConvertToString(n->str));
		if (thread)
			Scr_CompileError(n->pos, "bad syntax");
		if (developer && !Cvar_VariableIntegerValue("developer_script")) { // compiled out: no args run
			emit8(OP_UNDEF);
			return;
		}
		int argc = emit_args(n->b);
		if (method)
			emit_expr(n->a);
		emit8(method ? OP_BUILTIN_METHOD : OP_BUILTIN);
		emit32(Scr_RegisterBuiltin(fn));
		emit8(argc);
		return;
	}
	int argc = emit_args(n->b);
	if (method)
		emit_expr(n->a);
	emit8(thread ? (method ? OP_THREAD_METHOD : OP_THREAD) : (method ? OP_CALL_METHOD : OP_CALL));
	emit_function_ref(n->op & CALL_PATH ? n->path : 0, n->str, n->pos);
	emit8(argc);
}

static void emit_ref(node_t *n);

static void emit_expr(node_t *n)
{
	switch (n->kind) {
	case N_INT:
		emit8(OP_INT);
		emit32(n->ival);
		return;
	case N_FLOAT:
		emit8(OP_FLOAT);
		emitf(n->fval);
		return;
	case N_STRING:
		emit8(OP_STRING);
		emit16(n->str);
		return;
	case N_ISTRING:
		emit8(OP_ISTRING);
		emit16(n->str);
		return;
	case N_ANIMATION:
		if (!n->path)
			Scr_CompileError(n->pos, "#using_animtree was not specified");
		emit8(OP_ANIMATION);
		Scr_UseAnimInCode(Scr_UsingTree(SL_ConvertToString(n->path)), n->str, scr_code_len);
		emit32(-1);
		return;
	case N_UNDEF:
		emit8(OP_UNDEF);
		return;
	case N_ANIMTREE:
		if (!n->path)
			Scr_CompileError(n->pos, "#using_animtree was not specified");
		emit8(OP_INT);
		emit32(Scr_UsingTree(SL_ConvertToString(n->path)));
		return;
	case N_SELF:
		emit8(OP_SELF);
		return;
	case N_LEVEL:
		emit8(OP_LEVEL);
		return;
	case N_GAME:
		emit8(OP_GAME);
		return;
	case N_ANIMOBJ:
		emit8(OP_ANIM);
		return;
	case N_EMPTY_ARRAY:
		emit8(OP_EMPTY_ARRAY);
		return;
	case N_LOCAL: {
		int slot = local_slot(n->str, 1, n->pos); // unset locals read undefined
		emit8(OP_LOCAL);
		emit8(slot);
		return;
	}
	case N_FIELD:
		emit_expr(n->a);
		mark_pos(n->pos);
		emit8(OP_FIELD);
		emit16(n->str);
		return;
	case N_SIZE:
		emit_expr(n->a);
		mark_pos(n->pos);
		emit8(OP_SIZE);
		return;
	case N_INDEX:
		emit_expr(n->a);
		emit_expr(n->b);
		mark_pos(n->pos);
		emit8(OP_INDEX);
		return;
	case N_VECTOR:
		emit_expr(n->a);
		emit_expr(n->b);
		emit_expr(n->c);
		mark_pos(n->pos);
		emit8(OP_VECTOR);
		return;
	case N_BINOP:
		emit_expr(n->a);
		emit_expr(n->b);
		mark_pos(n->pos);
		emit8(n->op);
		return;
	case N_ANDAND:
	case N_OROR: {
		emit_expr(n->a);
		mark_pos(n->pos);
		int j = emit_jump(n->kind == N_ANDAND ? OP_JUMP_FALSE_KEEP : OP_JUMP_TRUE_KEEP);
		emit_expr(n->b);
		mark_pos(n->pos);
		emit8(OP_CAST_BOOL);
		land(j);
		return;
	}
	case N_NOT:
	case N_BITNOT:
	case N_NEG:
	case N_CAST_INT:
	case N_CAST_FLOAT:
		emit_expr(n->a);
		mark_pos(n->pos);
		emit8(n->kind == N_NOT ? OP_NOT : n->kind == N_BITNOT ? OP_BITNOT : n->kind == N_NEG ? OP_NEG
			: n->kind == N_CAST_INT ? OP_CAST_INT : OP_CAST_FLOAT);
		return;
	case N_FUNCREF:
		emit8(OP_FUNCPTR);
		emit_function_ref(n->path, n->str, n->pos);
		return;
	case N_CALL:
		emit_call(n);
		return;
	}
	Scr_CompileError(n->pos, "bad syntax");
}

static void emit_ref(node_t *n)
{
	switch (n->kind) {
	case N_LOCAL:
		emit8(OP_REF_LOCAL);
		emit8(local_slot(n->str, 1, n->pos));
		return;
	case N_FIELD:
		if (n->a->kind == N_GAME)
			Scr_CompileError(n->pos, "not an object");
		emit_expr(n->a);
		mark_pos(n->pos);
		emit8(OP_REF_FIELD);
		emit16(n->str);
		return;
	case N_INDEX:
		if (n->a->kind == N_GAME)
			emit8(OP_REF_GAME);
		else if (n->a->kind == N_LEVEL || n->a->kind == N_SELF || n->a->kind == N_ANIMOBJ)
			Scr_CompileError(n->pos, "not an array, string, or vector");
		else
			emit_ref(n->a);
		emit_expr(n->b);
		mark_pos(n->pos);
		emit8(OP_REF_INDEX);
		return;
	}
	Scr_CompileError(n->pos, "bad syntax");
}

static void emit_statement(node_t *n);

static void emit_list(node_t *n)
{
	for (; n; n = n->next)
		emit_statement(n);
}

static void enter_loop(int is_switch)
{
	if (num_loops == 32)
		Scr_CompileError(0, "loops nested too deep");
	memset(&loops[num_loops], 0, sizeof loops[0]);
	loops[num_loops++].is_switch = is_switch;
}

static void leave_loop(int continue_target) // breaks land here, continues go to continue_target
{
	loop_t *l = &loops[--num_loops];
	for (int i = 0; i < l->num_breaks; i++)
		land(l->breaks[i]);
	for (int i = 0; i < l->num_continues; i++)
		patch32(l->continues[i], continue_target - (l->continues[i] + 4));
}

static void emit_condition_false_jump(node_t *cond, int *at)
{
	emit_expr(cond);
	mark_pos(cond->pos);
	*at = emit_jump(OP_JUMP_FALSE);
}

static void emit_statement(node_t *n)
{
	mark_pos(n->pos);
	switch (n->kind) {
	case S_EMPTY:
		return;
	case S_BLOCK:
		emit_list(n->a);
		return;
	case S_EXPR:
		emit_call(n->a);
		emit8(OP_POP);
		return;
	case S_ASSIGN:
		if (n->op) { // a op= b
			emit_expr(n->a);
			emit_expr(n->b);
			mark_pos(n->pos);
			emit8(n->op);
		} else if (n->b->kind == N_UNDEF) {
			emit_ref(n->a);
			emit8(OP_CLEAR);
			return;
		} else
			emit_expr(n->b);
		emit_ref(n->a);
		mark_pos(n->pos);
		emit8(OP_STORE);
		return;
	case S_INC:
	case S_DEC:
		emit_ref(n->a);
		mark_pos(n->pos);
		emit8(n->kind == S_INC ? OP_INC : OP_DEC);
		return;
	case S_IF: {
		int j;
		emit_condition_false_jump(n->a, &j);
		emit_statement(n->b);
		if (n->c) {
			int over = emit_jump(OP_JUMP);
			land(j);
			emit_statement(n->c);
			land(over);
		} else
			land(j);
		return;
	}
	case S_WHILE: {
		int top = scr_code_len, j;
		emit_condition_false_jump(n->a, &j);
		enter_loop(0);
		emit_statement(n->b);
		jump_back(OP_JUMP, top);
		land(j);
		leave_loop(top);
		return;
	}
	case S_DO: {
		int top = scr_code_len, j;
		enter_loop(0);
		emit_statement(n->b);
		int cont = scr_code_len;
		emit_condition_false_jump(n->a, &j);
		jump_back(OP_JUMP, top);
		land(j);
		leave_loop(cont);
		return;
	}
	case S_FOR: {
		if (n->a)
			emit_statement(n->a);
		int top = scr_code_len, j = -1;
		if (n->b)
			emit_condition_false_jump(n->b, &j);
		enter_loop(0);
		emit_statement(n->d);
		int cont = scr_code_len;
		if (n->c)
			emit_statement(n->c);
		jump_back(OP_JUMP, top);
		if (j >= 0)
			land(j);
		leave_loop(cont);
		return;
	}
	case S_SWITCH: {
		emit_expr(n->a);
		mark_pos(n->pos);
		int count = 0;
		for (node_t *c = n->b; c; c = c->next)
			count += c->kind == S_CASE;
		emit8(OP_SWITCH);
		emit16(count);
		int def = scr_code_len;
		emit32(-1);
		int end = scr_code_len; // past the switch: where a runtime error in it goes (the original's table sits there)
		emit32(0);
		int table = scr_code_len;
		for (int i = 0; i < count; i++) {
			emit8(0);
			emit32(0);
			emit32(0);
		}
		enter_loop(1);
		int k = 0;
		for (node_t *c = n->b; c; c = c->next) {
			if (c->kind == S_CASE) {
				int at = table + k++ * 9;
				for (int i = 0; i < k - 1; i++) {
					uint8_t t;
					int32_t v;
					memcpy(&t, scr_code + table + i * 9, 1);
					memcpy(&v, scr_code + table + i * 9 + 1, 4);
					if (t == c->op && v == (c->op == VAR_INTEGER ? c->ival : c->str))
						Scr_CompileError(c->pos, "duplicate case expression");
				}
				scr_code[at] = (uint8_t)c->op;
				patch32(at + 1, c->op == VAR_INTEGER ? c->ival : c->str);
				patch32(at + 5, scr_code_len);
			} else if (c->kind == S_DEFAULT) {
				int32_t d;
				memcpy(&d, scr_code + def, 4);
				if (d != -1)
					Scr_CompileError(c->pos, "multiple defaults");
				patch32(def, scr_code_len);
			} else
				emit_statement(c);
		}
		int32_t d;
		memcpy(&d, scr_code + def, 4);
		if (d == -1)
			patch32(def, scr_code_len);
		patch32(end, scr_code_len);
		leave_loop(0);
		return;
	}
	case S_CASE:
	case S_DEFAULT:
		Scr_CompileError(n->pos, "bad syntax");
	case S_BREAK:
	case S_CONTINUE: {
		int i = num_loops - 1;
		if (n->kind == S_CONTINUE) // a switch doesn't take continues
			while (i >= 0 && loops[i].is_switch)
				i--;
		if (i < 0)
			Scr_CompileError(n->pos, n->kind == S_BREAK ? "illegal break statement" : "illegal continue statement");
		loop_t *l = &loops[i];
		if (l->num_breaks >= 255 || l->num_continues >= 255)
			Scr_CompileError(n->pos, "too many breaks");
		int at = emit_jump(OP_JUMP);
		if (n->kind == S_BREAK)
			l->breaks[l->num_breaks++] = at;
		else
			l->continues[l->num_continues++] = at;
		return;
	}
	case S_RETURN:
		if (n->a) {
			emit_expr(n->a);
			emit8(OP_RETURN);
		} else
			emit8(OP_END);
		return;
	case S_WAIT:
		emit_expr(n->a);
		mark_pos(n->pos);
		emit8(OP_WAIT);
		return;
	case S_WAITTILL: {
		emit_expr(n->b); // the event
		emit_expr(n->a);
		mark_pos(n->pos);
		emit8(OP_WAITTILL);
		int outs = 0;
		for (node_t *o = n->b->next; o; o = o->next)
			outs++;
		emit8(outs);
		for (node_t *o = n->b->next; o; o = o->next) { // the woken thread finds the results pushed, first on top
			emit8(OP_REF_LOCAL);
			emit8(local_slot(o->str, 1, o->pos));
			emit8(OP_STORE);
		}
		return;
	}
	case S_WAITTILLMATCH:
	case S_NOTIFY: {
		int argc = emit_args(n->b) - 1; // event first, so on top
		emit_expr(n->a);
		mark_pos(n->pos);
		emit8(n->kind == S_NOTIFY ? OP_NOTIFY : OP_WAITTILLMATCH);
		emit8(argc);
		return;
	}
	case S_ENDON:
		emit_expr(n->b);
		emit_expr(n->a);
		mark_pos(n->pos);
		emit8(OP_ENDON);
		return;
	}
	Scr_CompileError(n->pos, "bad syntax");
}

// ---- files

void Scr_CanonicalFilename(char *out, const char *in, int size)
{
	int n = 0;
	while (*in == '/' || *in == '\\')
		in++;
	for (; *in && n < size - 1; in++) {
		char c = *in == '\\' ? '/' : (char)tolower((unsigned char)*in);
		if (c == '/' && n && out[n - 1] == '/')
			continue;
		out[n++] = c;
	}
	out[n] = 0;
}

static void compile_text(void)
{
	cur_animtree = 0;
	num_defs = 0;
	next();
	while (tok != T_EOF) {
		int pos = tok_pos;
		if (accept(T_USING_ANIMTREE)) {
			expect('(');
			if (tok != T_STRING)
				Scr_CompileError(tok_pos, "bad syntax");
			cur_animtree = keep_string(tok_str, 1);
			Scr_UsingTree(tok_str);
			next();
			expect(')');
			expect(';');
			continue;
		}
		if (tok != T_IDENT)
			Scr_CompileError(pos, "bad syntax");
		uint16_t name = keep_string(tok_str, 1);
		if (defined_here(name))
			Scr_CompileError(pos, "function '%s' already defined", SL_ConvertToString(name));
		next();
		expect('(');
		node_t *params = NULL, **link = &params;
		if (!accept(')')) {
			do {
				if (tok != T_IDENT)
					Scr_CompileError(tok_pos, "bad syntax");
				*link = new_node(N_LOCAL, tok_pos);
				(*link)->str = keep_string(tok_str, 1);
				link = &(*link)->next;
				next();
			} while (accept(','));
			expect(')');
		}
		expect('{');
		node_t *body = block_body('}');
		defs = grow(defs, &defs_size, num_defs + 1, sizeof *defs);
		defs[num_defs++] = (funcdef_t){name, params, body, pos};
	}
	for (int i = 0; i < num_defs; i++) {
		num_locals = 0;
		num_loops = 0;
		for (node_t *p = defs[i].params; p; p = p->next)
			if (num_locals < MAX_LOCALS)
				locals[num_locals++] = p->str; // a repeated name gets its own slot; the last wins lookups
		scr_functions = grow(scr_functions, &functions_size, scr_num_functions + 1, sizeof *scr_functions);
		scr_function_t *f = &scr_functions[scr_num_functions++];
		f->file = files[cur_file].name;
		f->name = defs[i].name;
		f->code = scr_code_len;
		f->num_params = num_locals;
		// last occurrence of a repeated parameter wins: search from the end
		for (int a = 0; a < num_locals; a++)
			for (int b = a + 1; b < num_locals; b++)
				if (locals[a] == locals[b])
					locals[a] = 0;
		emit_list(defs[i].body);
		emit8(OP_END);
		f->num_locals = num_locals;
	}
}

static int find_file(uint16_t name)
{
	for (int i = 0; i < num_files; i++)
		if (files[i].name == name)
			return i;
	return -1;
}

int Scr_FindFunction(uint16_t file, uint16_t name)
{
	for (int i = 0; i < scr_num_functions; i++)
		if (scr_functions[i].name == name && scr_functions[i].file == file)
			return i;
	return -1;
}

static int files_size;

static int compile(uint16_t name, char *text);

// compiles <name>.gsc and every file it references; links what can be linked
int Scr_CompileFile(uint16_t name)
{
	if (find_file(name) >= 0)
		return 1;
	char path[MAX_OSPATH];
	snprintf(path, sizeof path, "%s.gsc", SL_ConvertToString(name));
	void *text;
	if (FS_ReadFile(path, &text) < 0)
		return 0;
	return compile(name, text);
}

// a script from memory (tests): text is copied
int Scr_CompileText(const char *name, const char *text)
{
	uint16_t h = SL_GetString(name, 0);
	size_t n = strlen(text) + 1;
	int before = num_files;
	int ok = compile(h, memcpy(Z_Malloc(n), text, n));
	if (num_files > before)
		files[before].own_text = 1;
	SL_RemoveRefToString(h);
	return ok;
}

static int compile(uint16_t name, char *text)
{
	files = grow(files, &files_size, num_files + 1, sizeof *files);
	int index = num_files++;
	SL_AddRefToString(name);
	files[index] = (scr_file_t){name, text, scr_code_len, scr_code_len, 1, 0};
	int saved_file = cur_file;
	cur_file = index;
	src = text, src_pos = 0, tok = prev_tok = 0;
	num_wanted = 0;
	if (setjmp(compile_abort)) {
		free_arena();
		Com_Error("script compile error\n(see console for details)");
	}
	compile_text();
	free_arena();
	files[index].code_end = scr_code_len;
	files[index].state = 2;
	uint16_t refs[256];
	int num_refs = num_wanted < 256 ? num_wanted : 256;
	memcpy(refs, wanted, (size_t)num_refs * sizeof *refs);
	for (volatile int i = 0; i < num_refs; i++)
		if (!Scr_CompileFile(refs[i])) {
			cur_file = index;
			volatile int pos = 0;
			for (int f = 0; f < num_fixups; f++)
				if (fixups[f].file == refs[i] && fixups[f].file_index == index) {
					pos = fixups[f].pos;
					break;
				}
			if (setjmp(compile_abort))
				Com_Error("script compile error\n(see console for details)");
			Scr_CompileError(pos, "Couldn't find script file '%s.gsc'", SL_ConvertToString(refs[i]));
		}
	cur_file = saved_file;
	return 1;
}

// fills in every call to a function of a loaded file; 0 and an error for a missing one
int Scr_LinkFunctions(void)
{
	for (int i = 0; i < num_fixups; i++) {
		fixup_t *f = &fixups[i];
		int fn = Scr_FindFunction(f->file, f->name);
		if (fn < 0) {
			cur_file = f->file_index;
			if (setjmp(compile_abort))
				Com_Error("script compile error\n(see console for details)");
			Scr_CompileError(f->pos, "unknown function");
		}
		patch32(f->at, fn);
	}
	num_fixups = 0;
	cur_file = -1;
	return 1;
}

int Scr_SourceLine(int code_pos, const char **file, const char **text, int *src)
{
	int best = -1;
	for (int i = 0; i < num_srcpos && srcpos[i].code <= code_pos; i++)
		best = i;
	if (best < 0 || srcpos[best].file < 0)
		return 0;
	*file = SL_ConvertToString(files[srcpos[best].file].name);
	*text = files[srcpos[best].file].text;
	*src = srcpos[best].src;
	return line_of(*text, *src);
}

void Scr_FreeCompiled(void)
{
	for (int i = 0; i < num_files; i++) {
		if (files[i].own_text)
			free(files[i].text);
		else
			FS_FreeFile(files[i].text);
		SL_RemoveRefToString(files[i].name);
	}
	num_files = 0;
	for (int i = 0; i < num_code_strings; i++)
		SL_RemoveRefToString(code_strings[i]);
	num_code_strings = 0;
	scr_code_len = 0;
	scr_num_functions = 0;
	num_fixups = 0;
	num_srcpos = 0;
}
