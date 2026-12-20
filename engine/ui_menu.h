// libcod1 engine: menu files (ui_mp/*.menu, the menu lists *.txt): the HUD and the menus. See ui_menu.c.
#pragma once

#define MENU_MAX_ITEMS 128 // MenuParse_itemDef 0x400186e0: menu->itemCount < 0x80 (a mod weapon menu has 109)

// event scripts are kept as Q3's PC_Script_Parse writes them: tokens of more than one character
// quoted, each followed by a blank ("\"close\" \"main\" ; ")
typedef struct {
	char name[64], group[64], text[256], background[64], cvar[64], cvartest[64];
	char *enable_cvar; // showCvar/hideCvar/enableCvar/disableCvar values
	int cvar_flags;	   // MENU_CVAR_*
	char *action, *accept, *on_focus, *leave_focus, *mouse_enter, *mouse_exit, *mouse_enter_text, *mouse_exit_text;
	float rect[4]; // relative to the menu
	int visible, decoration, ownerdraw, type, style, border, textstyle, textalign, textfont, autowrapped;
	float textscale, textalignx, textaligny, bordersize;
	float forecolor[4], backcolor[4], bordercolor[4];
	// editFieldDef_t (sliders, binds, edit fields): cvarFloat's range, maxChars...
	float min, max, def;
	int max_chars, max_chars_goto_next, max_paint_chars, paint_offset;
	struct menu_multi_s *multi; // cvarStrList / cvarFloatList
	struct menu_listbox_s *lb;  // list boxes (listBoxDef_t)
	float special;		    // feeder: FEEDER_* (itemDef special)
	float outlinecolor[4];	    // a list box's selected row
	int ownerdraw_flags;	    // ownerdrawFlag: UI_SHOW_* (shown when the UI says so)
	int horizontal;		    // horizontalscroll (WINDOW_HORIZONTAL)
	int lb_flags;		    // runtime: the list box part under the cursor (LB_*)
	// runtime; cursor_pos: an edit field's cursor, a list box's selected row (itemDef cursorPos)
	int focus, mouse_over, mouse_over_text, cursor_pos;
	int fading, next_fade; // fadein 1 / fadeout -1 (WINDOW_FADINGIN/OUT), its next step's time
	char focus_sound[64];  // focusSound: an alias played when it takes the focus (else itemFocusSound)
} menu_item_t;

typedef struct menu_listbox_s { // listBoxDef_t
	int start, end, padding, cursor; // startPos, endPos, drawPadding, cursorPos (the row under the mouse)
	float element_w, element_h;
	int element_style, num_columns; // LISTBOX_TEXT / LISTBOX_IMAGE
	struct {
		int pos, width, max_chars;
	} columns[16];
	char *double_click;
	int not_selectable;
} menu_listbox_t;

// the list box part under the cursor (WINDOW_LB_*)
enum { LB_LEFTARROW = 0x800, LB_RIGHTARROW = 0x1000, LB_THUMB = 0x2000, LB_PGUP = 0x4000, LB_PGDN = 0x8000 };
enum { FEEDER_MAPS = 1, FEEDER_SERVERS, FEEDER_ALLMAPS = 4, FEEDER_PLAYER_LIST = 7, FEEDER_MODS = 9, FEEDER_SERVERSTATUS = 13 };

typedef struct menu_multi_s { // multiDef_t
	char *label[32], *str[32];
	float value[32];
	int count, strdef;
} menu_multi_t;

typedef struct {
	char name[64], background[64];
	float rect[4];
	int fullscreen, visible, style, border, ownerdraw, ui; // ui: loaded by the UI (not the HUD)
	int oob_click, popup; // outOfBoundsClick: closes on a click outside; popup
	float bordersize, forecolor[4], backcolor[4], bordercolor[4], focuscolor[4], disablecolor[4];
	char *on_open, *on_close, *on_esc;
	struct {
		int key;
		char *script;
	} exec_keys[48];
	int num_exec_keys, focus; // focus: runtime (WINDOW_HASFOCUS)
	int cursor_item;	  // runtime: the item Item_SetFocus last took (-1: none)
	float fade_clamp, fade_amount, fade_in_amount;
	int fade_cycle;
	menu_item_t items[MENU_MAX_ITEMS];
	int num_items;
	char sound_loop[64]; // soundLoop: an alias played when it opens
} menu_t;

enum { MENU_CVAR_ENABLE = 1, MENU_CVAR_DISABLE = 2, MENU_CVAR_SHOW = 4, MENU_CVAR_HIDE = 8 };
enum {
	ITEM_TYPE_TEXT, ITEM_TYPE_BUTTON, ITEM_TYPE_EDITFIELD = 4, ITEM_TYPE_LISTBOX = 6, ITEM_TYPE_OWNERDRAW = 8,
	ITEM_TYPE_NUMERICFIELD, ITEM_TYPE_SLIDER, ITEM_TYPE_YESNO, ITEM_TYPE_MULTI, ITEM_TYPE_BIND,
	ITEM_TYPE_UPREDITFIELD = 15
};

// item style / window style (ui_mp/menudef.h)
enum { WINDOW_STYLE_EMPTY, WINDOW_STYLE_FILLED, WINDOW_STYLE_GRADIENT, WINDOW_STYLE_SHADER };

// loads a menu file, or a list of them (loadMenu { "file" }); 0 when missing. The HUD's menus
// (Menu_Load) and the UI's (UI_LoadMenus) share the list; m->ui tells them apart.
int Menu_Load(const char *path);
int UI_LoadMenus(const char *path);
menu_t *Menu_Find(const char *name);
int Menu_Count(void);
menu_t *Menu_Get(int i);
// the point size of a font (assetGlobalDef: font, smallFont, bigFont...) picked like the UI's
// UI_GetFontInfo by its index (0: by scale, 2 big, 3 small, 4 bold by scale, 5 console) and scale
int Menu_Font(int font, float scale);
int Menu_FontSize(float scale); // Menu_Font(0, scale)
// draws a menu: backgrounds and texts, ownerdraw items through the callback (x y w h: screen
// virtual coordinates)
typedef void (*ownerdraw_t)(const menu_item_t *item, float x, float y, float w, float h);
void Menu_Paint(menu_t *m, ownerdraw_t draw);
void Menu_PaintForced(menu_t *m, ownerdraw_t draw); // even an invisible one (Menu_Paint(menu, qtrue))

// ---- the UI (ui_shared.c's runtime as the UI module has it): open menus, the cursor, focus,
// event scripts. A focused visible menu catches the keys (KEYCATCH_UI).
int UI_Active(void);
int UI_Open(const char *name); // Menus_OpenByName; 0 when there is no such menu
void UI_Close(const char *name);
void UI_CloseAll(void);
void UI_KeyEvent(int key, int down); // keys, and typed characters as K_CHAR_FLAG | ch
void UI_MouseMove(float dx, float dy); // relative motion, 1:1 in 640x480 units
void UI_Draw(int realtime);	       // the visible UI menus, then the cursor
void UI_RunScript(menu_t *m, menu_item_t *it, const char *script); // (tests)
void UI_Cursor(float *x, float *y);
void UI_SetCursor(float x, float y);
const char *UI_FocusedMenu(void); // NULL when none
void UI_Init(void); // the UI's menus (ui_mp/menus.txt, ui_mp/ingame.txt), once
void Menu_SetFeederSelection(menu_t *m, float feeder, int index); // m NULL: the focused menu

// ---- ui_servers.c: the UI module's side of the list boxes (feeders), its uiScripts and
// ownerdraws, and the server browser with the client's server lists (LAN_*)
int UI_FeederCount(float feeder);
// a row's column text; *pic a material drawn instead (NULL: the text)
const char *UI_FeederItemText(float feeder, int index, int column, const char **pic);
const char *UI_FeederItemImage(float feeder, int index); // LISTBOX_IMAGE rows; NULL: none
void UI_FeederSelection(float feeder, int index);
int UI_MenuScript(int argc, char argv[][256]); // uiScript <name> [args]; 0: unknown
// UI ownerdraws (UI_NETSOURCE...): text at x y (the baseline) in font size `font`, pictures in the
// item's rect; 0: not one of them
int UI_OwnerDraw(int id, const float rect[4], float x, float y, int font, float scale, const float color[4], int style);
int UI_OwnerDrawKey(int id, int key); // a key on a focused ownerdraw item; 1: taken
int UI_OwnerDrawVisible(int flags);   // ownerdrawFlag UI_SHOW_*
void UI_DrawConnectScreen(void);	      // while connecting/loading (UI_DrawConnectScreen 0x4000e4e0)
void UI_DrawLoadingScreen(float frac);	      // the levelshot and progress bar, then the connect screen
void UI_ServersFrame(void);	      // the browser's refresh (UI_DoServerRefresh), each UI frame
