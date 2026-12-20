// libcod1 engine: key numbers, names and bindings (CL keys, CoDMP.exe 0x40d4c0..0x40e170)
#pragma once
struct SDL_IOStream; // SDL_iostream.h
#include <stdio.h>

enum {
	K_TAB = 9, K_ENTER = 13, K_ESCAPE = 27, K_SPACE = 32, K_BACKSPACE = 127,
	K_COMMAND = 150, K_CAPSLOCK, K_POWER, K_PAUSE, K_UPARROW, K_DOWNARROW, K_LEFTARROW, K_RIGHTARROW,
	K_ALT, K_CTRL, K_SHIFT, K_INS, K_DEL, K_PGDN, K_PGUP, K_HOME, K_END, K_F1, // F1..F12 = 167..178
	K_KP_HOME = 182, // keypad 182..199 in the table's order
	K_KP_UPARROW = 183, K_KP_PGUP = 184, K_KP_LEFTARROW = 185, K_KP_RIGHTARROW = 187, K_KP_END = 188, K_KP_DOWNARROW = 189,
	K_KP_PGDN = 190,
	K_KP_ENTER = 191, K_KP_INS = 192, K_KP_DEL = 193,
	K_MOUSE1 = 200, K_MOUSE2, K_MOUSE3, K_MOUSE4, K_MOUSE5, K_MWHEELDOWN, K_MWHEELUP,
	K_CHAR_FLAG = 0x400, // a typed character (WM_CHAR), for the UI
};

int Key_StringToKeynum(const char *s); // -1 if not a key
const char *Key_KeynumToString(int key, int translate); // translate: the KEY_* names (localizable)
const char *Key_Binding(int key); // NULL if unbound
void Key_SetBinding(int key, const char *cmd);
void Key_Event(int key, int down, int time); // runs the key's binding, or the console's keys
int Key_IsDown(int key);
// the first "[{command}]" in a localized text replaced by the keys bound to it ("F", "F or X"),
// like the cgame's 0x300229b0; unchanged if the command is not in the controls menu's list or unbound
const char *Key_InsertBindings(const char *text);
// the keys bound to a controls-menu command ("F", "F or X"; 0x30046940), else KEY_UNBOUND translated;
// *bound: how many (0..2)
const char *Key_CommandKeys(const char *cmd, int *bound);
// the first two keys bound to a controls-menu command (-1: none); the command's index, -1 if not one
int Key_CommandKeyNums(const char *cmd, int keys[2]);
void Key_Init(void);
void Key_WriteBindings(struct SDL_IOStream *f); // "unbindall", then "bind <key> "<command>"" in key order (0x40d9a0)
