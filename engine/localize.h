// libcod1 engine: localized strings (localizedstrings/<language>/*.str). See localize.c.
#pragma once

// the text for a key ("DM_KILL_OTHER_PLAYERS", optionally "KEY\x15arg..."); the key itself when
// unknown. The result lives until the next call.
void Loc_Init(void);
void Loc_LoadDownloaded(void); // a new gamestate: the strings of the downloaded paks in use
const char *Loc_String(const char *key);
const char *Loc_Find(const char *key); // NULL when unknown (SEH_StringEd_GetString)
// a game message (server prints): runs of keys (after 0x14, and at the start) and literal text
// (after 0x15), each "%s" filled by the run after it, like SEH_LocalizeTextMessage. The result
// lives until the second next call.
const char *Loc_Message(const char *text);
