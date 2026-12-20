// libcod1 engine: command buffer, tokenizer, commands (Quake 3 semantics)
#include "common.h"
#include <stdlib.h>
#include <string.h>

// ---- command buffer

#define CBUF_SIZE (128 * 1024)
static char cbuf[CBUF_SIZE];
static int cbuf_len;
static int cmd_wait;

void Cbuf_AddText(const char *text)
{
	int n = strlen(text);
	if (cbuf_len + n >= CBUF_SIZE) {
		Com_Printf("Cbuf_AddText: overflow\n");
		return;
	}
	memcpy(cbuf + cbuf_len, text, n);
	cbuf_len += n;
}

void Cbuf_InsertText(const char *text)
{
	int n = strlen(text);
	if (cbuf_len + n + 1 >= CBUF_SIZE) {
		Com_Printf("Cbuf_InsertText overflowed\n");
		return;
	}
	memmove(cbuf + n + 1, cbuf, cbuf_len);
	memcpy(cbuf, text, n);
	cbuf[n] = '\n';
	cbuf_len += n + 1;
}

int Cbuf_Waiting(void) { return cmd_wait > 0; }

// one line at a time: ends at a newline, or a ';' outside quotes
void Cbuf_Execute(void)
{
	char line[MAX_STRING_CHARS * 4];
	while (cbuf_len) {
		if (cmd_wait > 0) { // leave the rest for the next frame
			cmd_wait--;
			return;
		}
		int i, quotes = 0;
		for (i = 0; i < cbuf_len; i++) {
			if (cbuf[i] == '"')
				quotes++;
			if (!(quotes & 1) && cbuf[i] == ';')
				break;
			if (cbuf[i] == '\n' || cbuf[i] == '\r')
				break;
		}
		int n = i < (int)sizeof line - 1 ? i : (int)sizeof line - 1;
		memcpy(line, cbuf, n);
		line[n] = 0;
		if (i == cbuf_len)
			cbuf_len = 0;
		else {
			i++;
			cbuf_len -= i;
			memmove(cbuf, cbuf + i, cbuf_len);
		}
		Cmd_ExecuteString(line);
	}
}

// ---- tokenizer

static int argc;
static char *argv[MAX_STRING_TOKENS];
static char tokenized[MAX_STRING_CHARS + MAX_STRING_TOKENS];
static char cmd_line[MAX_STRING_CHARS];

void Cmd_TokenizeString(const char *text)
{
	argc = 0;
	SDL_strlcpy(cmd_line, text ? text : "", sizeof cmd_line);
	if (!text)
		return;
	char *out = tokenized;
	for (;;) {
		if (argc == MAX_STRING_TOKENS)
			return;
		for (;;) { // whitespace and comments (fix: the original's signed compare also skipped bytes from 0x80)
			while (*text && (unsigned char)*text <= ' ')
				text++;
			if (!*text)
				return;
			if (text[0] == '/' && text[1] == '/')
				return;
			if (text[0] == '/' && text[1] == '*') {
				while (*text && !(text[0] == '*' && text[1] == '/'))
					text++;
				if (!*text)
					return;
				text += 2;
				continue;
			}
			break;
		}
		argv[argc++] = out;
		if (*text == '"') {
			text++;
			while (*text && *text != '"')
				*out++ = *text++;
			*out++ = 0;
			if (!*text)
				return;
			text++;
			continue;
		}
		while ((unsigned char)*text > ' ') {
			if (text[0] == '"')
				break;
			if (text[0] == '/' && (text[1] == '/' || text[1] == '*'))
				break;
			*out++ = *text++;
		}
		*out++ = 0;
		if (!*text)
			return;
	}
}

int Cmd_Argc(void) { return argc; }
const char *Cmd_Argv(int i) { return i >= 0 && i < argc ? argv[i] : ""; }

const char *Cmd_ArgsFrom(int first)
{
	static char buf[MAX_STRING_CHARS];
	buf[0] = 0;
	for (int i = first; i < argc; i++) {
		strncat(buf, argv[i], sizeof buf - strlen(buf) - 1);
		if (i != argc - 1)
			strncat(buf, " ", sizeof buf - strlen(buf) - 1);
	}
	return buf;
}

const char *Cmd_Args(void) { return Cmd_ArgsFrom(1); }

// ---- commands

typedef struct cmd_function_s {
	struct cmd_function_s *next;
	char *name;
	xcommand_t fn;
} cmd_function_t;

static cmd_function_t *cmds;

void Cmd_AddCommand(const char *name, xcommand_t fn)
{
	for (cmd_function_t *c = cmds; c; c = c->next)
		if (!strcmp(name, c->name)) {
			if (fn)
				Com_Printf("Cmd_AddCommand: %s already defined\n", name);
			return;
		}
	cmd_function_t *c = Z_Malloc(sizeof *c);
	c->name = CopyString(name);
	c->fn = fn;
	c->next = cmds;
	cmds = c;
}

void Cmd_CommandCompletion(void (*callback)(const char *))
{
	for (cmd_function_t *c = cmds; c; c = c->next)
		callback(c->name);
}

void Cmd_RemoveCommand(const char *name)
{
	for (cmd_function_t **p = &cmds; *p; p = &(*p)->next)
		if (!strcmp(name, (*p)->name)) {
			cmd_function_t *c = *p;
			*p = c->next;
			free(c->name);
			free(c);
			return;
		}
}

int (*Cmd_Forward)(const char *text);

void Cmd_ExecuteString(const char *text)
{
	Cmd_TokenizeString(text);
	if (!argc)
		return;
	for (cmd_function_t **p = &cmds; *p; p = &(*p)->next) {
		cmd_function_t *c = *p;
		if (Q_stricmp(argv[0], c->name))
			continue;
		*p = c->next; // most recently used first
		c->next = cmds;
		cmds = c;
		if (c->fn)
			c->fn();
		return;
	}
	if (Cvar_Command())
		return;
	if (Cmd_Forward && Cmd_Forward(text))
		return;
	Com_Printf("Unknown command \"%s\"\n", argv[0]);
}

static void Cmd_Exec_f(void)
{
	if (Cmd_Argc() != 2) {
		Com_Printf("exec <filename> : execute a script file\n");
		return;
	}
	char name[MAX_OSPATH];
	SDL_strlcpy(name, Cmd_Argv(1), sizeof name);
	if (!strchr(name, '.'))
		strncat(name, ".cfg", sizeof name - strlen(name) - 1);
	void *f;
	if (FS_ReadFile(name, &f) < 0) {
		Com_Printf("couldn't exec %s\n", name);
		return;
	}
	Com_Printf("execing %s\n", name);
	Cbuf_InsertText(f);
	FS_FreeFile(f);
}

static void Cmd_Vstr_f(void)
{
	if (Cmd_Argc() != 2) {
		Com_Printf("vstr <variablename> : execute a variable command\n");
		return;
	}
	Cbuf_InsertText(Cvar_VariableString(Cmd_Argv(1)));
}

static void Cmd_Echo_f(void) // 0x428560: each argument and a space
{
	for (int i = 1; i < argc; i++)
		Com_Printf("%s ", argv[i]);
	Com_Printf("\n");
}

static void Cmd_Wait_f(void) { cmd_wait = Cmd_Argc() == 2 ? atoi(Cmd_Argv(1)) : 1; }

void Cmd_Init(void)
{
	Cmd_AddCommand("exec", Cmd_Exec_f);
	Cmd_AddCommand("vstr", Cmd_Vstr_f);
	Cmd_AddCommand("echo", Cmd_Echo_f);
	Cmd_AddCommand("wait", Cmd_Wait_f);
}
