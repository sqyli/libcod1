// libcod1 engine: message lines over the game (game/bold messages, kill feed, chat). See con.c.
#pragma once

// now: the client's real time, ms (the windows' clock); time: the server time (the chat's)
void Con_GameMessage(int now, int channel, const char *text); // channel 1: game message, 2: bold
void Con_DeathMessage(int now, const char *attacker, const float acolor[3], const char *victim, const float vcolor[3],
		      const char *icon, float icon_w, float icon_h, const float icolor[3]);
void Con_DrawMessages(int now);
void Con_Subtitle(int now, const char *text, int duration, int width); // a sound alias' subtitle (window 3)
void CG_AddChat(int time, const char *text);
void CG_DrawChat(int time);
// event 201 (EV_OBITUARY): otherEntityNum, attackerEntityNum, eventParm (weapon, or 0x80 | MOD)
void CG_Obituary(int now, int target, int attacker, int parm);
void CG_CenterPrint(int time, const char *s, int y, float charw, int priority); // CG 0x300159e0
void CG_DrawCenterPrint(int time);
void CG_ClearCenterPrint(void);
void CG_ClearChat(void); // a new gamestate
const char *CG_CenterPrintText(void); // tests
const char *Con_Line(int back); // a buffer line back from the current one, with ^ colors (tests)
// the console: Com_Printf's text, the drop-down with its edit line (toggleconsole, `~)
void Con_Init(void);
void Con_Print(const char *text);
void Con_Close(void); // a new gamestate, the cgame started, a disconnect (0x40a3b0)
int Con_IsOpen(void); // KEYCATCH_CONSOLE: keys go to Con_Key / Con_CharEvent
void Con_ToggleConsole_f(void);
void Con_Key(int key, int active); // active: in a game (plain lines are said, else run)
void Con_CharEvent(int ch); // typed characters, Latin-1; control characters ^A ^C ^E ^H ^V (also the UI's)
extern int key_overstrike; // Insert toggles it (console, chat, the UI's edit fields)
void Con_DrawConsole(int msec); // every frame: slide and draw (over everything)
const char *Con_FieldText(int *cursor); // the edit line (tests)
int Con_Scrolled(void); // lines scrolled back (tests)
// chat input (messagemode/messagemode2: KEYCATCH_MESSAGE): keys go to Con_ChatKey, characters
// to Con_CharEvent
int Con_ChatOpen(void);
const char *Con_ChatText(void); // NULL when closed (tests)
void Con_ChatKey(int key);
void Con_DrawChatField(int y); // the cgame's syscall 0x1e, y = 100
