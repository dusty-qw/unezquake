/*
Copyright (C) 2026 unezQuake team

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.

See the GNU General Public License for more details.
*/

// Plain C interface between the Dear ImGui menus (menu_imgui.cpp, C++) and the
// engine (menu_ui_bridge.c). The engine headers can't be included from C++, so
// everything the menus need goes through here as plain data.

#ifndef __MENU_UI_BRIDGE_H__
#define __MENU_UI_BRIDGE_H__

#ifdef __cplusplus
extern "C" {
#endif

typedef int mui_bool;

//
// client
//

typedef struct mui_client_state_s {
	mui_bool connected;        // connecting or connected to a server, or playing a demo
	mui_bool active;           // fully in game
	mui_bool demoplayback;
	mui_bool can_join;         // join/observe make sense: on a server or watching QTV
	mui_bool spectator;        // observing a server, or watching QTV
	mui_bool background_scene; // the menu background map is being rendered
	mui_bool console_down;
	char map[64];
	char server[128];
	char player_name[64];
	char scene_map[64];        // name of the background map
	double realtime;
} mui_client_state_t;

void MUI_GetClientState(mui_client_state_t *out);
mui_bool MUI_MenuIsOpen(void);

void MUI_Command(const char *text);       // appended to the command buffer, newline added
void MUI_PlaySound(const char *sample);
void MUI_CloseMenu(void);                 // leave the menu (to the game or the console)
mui_bool MUI_ReturnToExternalMenu(void);  // close a built-in page over MenuQC, if any
void MUI_ToggleConsole(void);
void MUI_Quit(void);                      // quits immediately, confirmation is up to the menu
mui_bool MUI_ConfirmQuit(void);           // cl_confirmquit
float MUI_MenuScale(void);                // menu_scale
mui_bool MUI_ShowNews(void);              // menu_news
int MUI_MenuFont(void);                   // menu_font
void MUI_SetShowNews(mui_bool show);
const char *MUI_Version(void);
void MUI_Disconnect(void);
void MUI_SetClipboard(const char *text);

// loads a file through the quake filesystem (paks included), free with MUI_FreeFile
void *MUI_LoadFile(const char *path, int *size);
void MUI_FreeFile(void *data);

// palette index as 0xRRGGBB
unsigned int MUI_PaletteColor(int index);

// GL texture name of textures/levelshots/<map>, 0 if there is none
unsigned int MUI_MapPreviewTexture(const char *map, int *width, int *height);
void MUI_FlushTextures(void);
// GL texture name of textures/menu/logo, 0 if there is none
unsigned int MUI_LogoTexture(int *width, int *height);
int MUI_Viewer_StepKill(int dir, const char *filter);
void MUI_Viewer_OpenOnStart(void);
void MUI_PlainText(char *dst, const char *src, size_t size);   // strips Quake chars and &cRGB / &r
int MUI_Viewer_Teams(char *team_a, char *team_b, size_t size);   // 1 if the demo has two teams
void MUI_Viewer_SplitTeams(int mode);
// camera director: the players of the last split; index 0..n-1 = that one full screen, -1 = all
int MUI_Viewer_DirectorSlots(int out[4]);
int MUI_Viewer_CameraSlot(int number);
void MUI_Viewer_AutoTouch(void);      // manual camera use: auto director waits
int MUI_Viewer_AutoState(void);       // 0 off, 1 waiting, 2 directing
void MUI_Viewer_AutoSet(int on);      // -1 toggles
void MUI_Viewer_TrackSingle(int slot);   // 1-4 team A, 5-8 team B; -1 if none
// split screen views as screen fractions: x, y, w, h and the player slot; returns the count
int MUI_Viewer_Views(float rects[4][4], int slots[4]);
void MUI_Viewer_Camera(int index);   // split screen: 1 first team, 2 second team, 3 two of each   // open the viewer once the next demo is playing
float MUI_Viewer_CvarValue(const char *name);
unsigned int MUI_WeaponIcon(const char *shortname, int weapon_index, float uv[4], int *width, int *height);

//
// server browser
//

#define MUI_MAX_SERVER_PLAYERS 32

typedef struct mui_player_s {
	char name[32];
	char team[16];
	int frags;
	int ping;
	int time;
	int top_color, bottom_color;  // palette indexes, see MUI_PaletteColor
	mui_bool spectator;
} mui_player_t;

typedef struct mui_server_s {
	char address[64];
	char name[96];
	char map[32];
	char gamedir[32];
	char mode[24];
	char status[48];
	int ping;                  // -1 if the server didn't answer
	int players;
	int max_players;
	int spectators;
	int max_spectators;
	int timelimit;
	int fraglimit;
	mui_bool proxy;            // qizmo / qwfwd / QTV relay: not a game server
	mui_bool in_progress;      // a match is being played (or it's an ffa with people in it)
	mui_bool has_qtv;
	int player_count;
	mui_player_t player[MUI_MAX_SERVER_PLAYERS];
} mui_server_t;

typedef struct mui_browser_status_s {
	mui_bool refreshing;       // pinging servers or updating sources
	mui_bool updating_sources;
	float progress;            // 0..1
	int server_count;
	unsigned int revision;     // changes whenever the list contents may have changed
} mui_browser_status_t;

void MUI_Browser_Status(mui_browser_status_t *out);
// Copies up to max servers from the client-owned view, including partial refresh results.
int MUI_Browser_Snapshot(mui_server_t *out, int max);
// full: force source reloads; -1: open with the backend's sb_autoupdate policy.
void MUI_Browser_Refresh(mui_bool full);
void MUI_Browser_Join(const char *address);
void MUI_Browser_Observe(const char *address);
void MUI_Browser_WatchQTV(const char *address);
void MUI_Browser_AddServer(const char *address);

//
// demos
//

typedef struct mui_file_s {
	char name[196];
	int size;
	int time;                  // unix time of last modification
	mui_bool is_dir;
} mui_file_t;

// root directory for demos (demo_dir, or the game directory)
const char *MUI_Demos_Root(void);
// lists demos and directories of <root>/<subdir>, returns the number of entries
int MUI_Demos_List(const char *subdir, mui_file_t *out, int max);
void MUI_Demos_Play(const char *subdir, const char *name);
int MUI_Demos_ListPath(const char *path, mui_file_t *out, int max);   // absolute folder
void MUI_Demos_PlayPath(const char *file);                               // absolute file
const char *MUI_Demos_Home(void);
const char *MUI_Demos_Drives(void);                                       // "CDE" on Windows, "" elsewhere

//
// demo viewer (demo_viewer.c)
//

typedef enum {
	MUI_KILL_FRAG,             // killer and victim
	MUI_KILL_TEAMKILL,         // killer and victim
	MUI_KILL_SUICIDE,          // victim only
	MUI_KILL_DEATH             // victim only, killed by the world
} mui_kill_type_t;

typedef struct mui_viewer_kill_s {
	double time;               // seconds from the start of the demo
	int type;                  // mui_kill_type_t
	int killer_slot, victim_slot; // -1 if none
	int killer_color, victim_color; // palette indexes (top colors)
	char killer[32];
	char victim[32];
	char weapon[32];
	int powerups;               // killer had: 1 quad, 2 pent (bit flags)
	int weapon_index;           // fragfile weapon class, -1 if none
} mui_viewer_kill_t;

#define MUI_POWERUP_QUAD 1
#define MUI_POWERUP_PENT 2
#define MUI_POWERUP_RING 4

typedef struct mui_viewer_player_s {
	int slot;
	char name[32];
	char team[16];
	int frags;
	int top_color, bottom_color;
	mui_bool visible;          // position updated in the last packet
	mui_bool alive;
	float x, y, z, yaw;
	int powerups;              // MUI_POWERUP_* flags right now (MVD only)
	int health, armor;         // MVD only
	int armor_type;            // 0 none, 1 green, 2 yellow, 3 red
	mui_bool has_rl, has_lg;
	int items;                 // IT_* bits (MVD only)
	int active_weapon;         // IT_* bit of the weapon in hand
	int ammo, shells, nails, rockets, cells;
} mui_viewer_player_t;

// One heatmap sample: where an alive player was at a demo time.
typedef struct mui_viewer_sample_s {
	float time;
	float x, y, z;
	unsigned char slot;
} mui_viewer_sample_t;

const mui_viewer_sample_t *MUI_Viewer_Samples(int *count);   // in demo time order per player

// Item pickups seen in the MVD stats of each player.
typedef enum {
	MUI_ITEM_QUAD,
	MUI_ITEM_PENT,
	MUI_ITEM_RING,
	MUI_ITEM_RA,
	MUI_ITEM_YA,
	MUI_ITEM_MEGA,
	MUI_ITEM_COUNT
} mui_item_type_t;

typedef struct mui_viewer_item_s {
	double time;               // demo seconds
	int type;                  // mui_item_type_t
	int slot;
	int color;                 // palette index (top color)
	char player[32];
} mui_viewer_item_t;

const mui_viewer_item_t *MUI_Viewer_Items(int *count);

typedef struct mui_viewer_status_s {
	mui_bool active;           // a demo the viewer can handle is playing
	mui_bool live;             // QTV stream or server observe: no timeline, broadcast mode only
	mui_bool observe;          // spectating a server: no split screen, partial player info
	mui_bool mvd;
	mui_bool paused, seeking;
	mui_bool scanning, scanned;
	float scan_progress;       // 0..1
	double time, length;       // seconds
	float speed;
	int tracked;               // player slot being watched
	int kill_count;
	double match_start;        // demo seconds where the match clock starts (after countdown), -1 unknown
	char map[64];
	char demo[128];
} mui_viewer_status_t;

// Floors of the world model seen from above. Polygon i uses poly_verts[i] points of xy
// (x, y pairs) starting at point poly_first[i]. Pointers stay valid until revision changes.
typedef struct mui_viewer_map_s {
	unsigned int revision;
	int poly_count;
	const int *poly_first;
	const int *poly_verts;
	const float *poly_z;       // average height of each polygon
	const float *xy;
	float mins[3], maxs[3];
	// walls for the 3D view: wall i uses wall_verts[i] points of xyz from wall_first[i]
	int wall_count;
	const int *wall_first;
	const int *wall_verts;
	const float *wall_xyz;
	const float *wall_normal;  // 3 floats per wall (outward facing)
} mui_viewer_map_t;

void MUI_Viewer_Status(mui_viewer_status_t *out);
const mui_viewer_kill_t *MUI_Viewer_Kills(int *count);
int MUI_Viewer_Players(mui_viewer_player_t *out, int max_players);
const mui_viewer_map_t *MUI_Viewer_Map(void);
void MUI_Viewer_Seek(double seconds);
void MUI_Viewer_Track(int slot);
void MUI_Viewer_SetSpeed(float speed);
void MUI_Viewer_TogglePause(void);
void MUI_Viewer_Scan(void);    // seek through the demo once to collect every kill

// directories of the classic menu's "Import config" and "Load script"
const char *MUI_ConfigsDir(void);
const char *MUI_ScriptsDir(void);

// lists files with one of the extensions (".cfg|.txt") in dir, returns the number of entries
int MUI_ListFiles(const char *dir, const char *extensions_regex, mui_file_t *out, int max);

//
// settings: the same pages as the classic options menu
//

typedef enum {
	MUI_SETTING_SEPARATOR,
	MUI_SETTING_NUMBER,
	MUI_SETTING_INTNUMBER,
	MUI_SETTING_BOOL,
	MUI_SETTING_CUSTOM,
	MUI_SETTING_NAMED,
	MUI_SETTING_ENUM,
	MUI_SETTING_ACTION,
	MUI_SETTING_STRING,
	MUI_SETTING_COLOR,
	MUI_SETTING_SKIN,
	MUI_SETTING_BIND,
	MUI_SETTING_IGNORED        // markers and blanks
} mui_setting_type_t;

typedef enum {
	MUI_ACTION_GENERIC,
	MUI_ACTION_IMPORT_CONFIG,  // the classic menu opens a file browser for these,
	MUI_ACTION_EXPORT_CONFIG,  // the new menu provides its own
	MUI_ACTION_LOAD_SCRIPT
} mui_action_kind_t;

typedef struct mui_setting_info_s {
	mui_setting_type_t type;
	const char *label;
	const char *description;   // may be NULL
	const char *variable;      // cvar name, may be NULL
	mui_bool advanced;
	mui_bool available;        // false if the cvar couldn't be found
	float min, max, step;
	int option_count;          // named, enum and color settings
	mui_action_kind_t action;
} mui_setting_info_t;

void MUI_Settings_OnShow(void);
int MUI_Settings_PageCount(void);
const char *MUI_Settings_PageName(int page);
int MUI_Settings_Count(int page);
void MUI_Settings_Info(int page, int index, mui_setting_info_t *out);

mui_bool MUI_Settings_Advanced(void);
void MUI_Settings_SetAdvanced(mui_bool advanced);

float MUI_Settings_GetValue(int page, int index);
void MUI_Settings_SetValue(int page, int index, float value);
const char *MUI_Settings_GetString(int page, int index);
void MUI_Settings_SetString(int page, int index, const char *value);
mui_bool MUI_Settings_CanReset(int page, int index);
void MUI_Settings_Reset(int page, int index);
mui_bool MUI_Settings_IsDefault(int page, int index);

// named, enum and color settings: option -1 means a custom value
int MUI_Settings_GetOption(int page, int index);
void MUI_Settings_SetOption(int page, int index, int option);
const char *MUI_Settings_OptionName(int page, int index, int option);
// player colors (setting values 0..16) as 0xRRGGBB
unsigned int MUI_Settings_PlayerColor(int color);

const char *MUI_Settings_CustomValue(int page, int index);
void MUI_Settings_CustomToggle(int page, int index, mui_bool back);
void MUI_Settings_Action(int page, int index);

// key bindings: names of up to two keys bound to the command ("" if none)
void MUI_Settings_BindKeys(int page, int index, char *key1, char *key2, int size);
void MUI_Settings_Unbind(int page, int index);
// the next key press is bound to the setting (escape cancels)
void MUI_Settings_StartBinding(int page, int index);
mui_bool MUI_Settings_IsBinding(void);
void MUI_Settings_CancelBinding(void);

//
// menu.c / vid_sdl2.c side, implemented by menu_imgui.cpp
//

enum {
	MUI_PAGE_HOME,
	MUI_PAGE_QUICKPLAY,
	MUI_PAGE_SERVERS,
	MUI_PAGE_DEMOS,
	MUI_PAGE_SETTINGS,
	MUI_PAGE_QUIT,
	MUI_PAGE_VIEWER            // demo viewer, drawn over the demo being played
};

typedef struct {
	mui_bool show_cursor, capture_mouse, text_input;
	int cursor_shape;
	int ime_x, ime_y, ime_w, ime_h;
} menu_ui_input_policy_t;

void MenuUI_VidInit(void *sdl_window, void *gl_context, int gl_major_version, mui_bool forwarded_input);
void MenuUI_ResetInput(mui_bool focused, unsigned int modifiers);
void MenuUI_InputPolicy(menu_ui_input_policy_t *policy);
void MenuUI_VidShutdown(void);
// returns true if the event was consumed by the menu and must not reach the game
mui_bool MenuUI_ProcessEvent(const void *sdl_event);
// draws the menu (if open) on top of the finished frame
void MenuUI_Render(void);
void MenuUI_SetPage(int page);
int MenuUI_CurrentPage(void);
int MenuUI_ViewerPassesKeys(void);
int MenuUI_BroadcastActive(void);

#ifdef __cplusplus
}
#endif

#endif // __MENU_UI_BRIDGE_H__
