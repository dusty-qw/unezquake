/*
   ===========================================================================
   Copyright (C) 1999-2005 Id Software, Inc.

   This file is part of Quake III Arena source code.

   Quake III Arena source code is free software; you can redistribute it
   and/or modify it under the terms of the GNU General Public License as
   published by the Free Software Foundation; either version 2 of the License,
   or (at your option) any later version.

   Quake III Arena source code is distributed in the hope that it will be
   useful, but WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
   GNU General Public License for more details.

   You should have received a copy of the GNU General Public License
   along with Foobar; if not, write to the Free Software
   Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
   ===========================================================================

 */

#include "quakedef.h"
#include "sb_backend.h"

#include "csqc_client.h"
#include "menuqc.h"

#include <SDL3/SDL.h>

#if defined(__linux__) && defined(EZ_SDL_X11_SESSIONS)
#include <X11/Xlib.h>
#endif

#ifdef _WIN32
#include <windows.h>

#endif

#ifdef __APPLE__
#include <OpenGL/gl.h>
#include <OpenGL/OpenGL.h>
#include "in_osx.h"
#else
#include <GL/gl.h>
#endif

#include "ezquake-icon.c"
#include "keys.h"
#include "cl_session.h"
#ifdef _WIN32
#include "cl_session_win.h"
#endif
#include "tr_types.h"
#include "input.h"
#include "utils.h"
#include "textencoding.h"

#include "r_local.h"
#include "gl_framebuffer.h"
#include "r_texture.h"
#include "qmb_particles.h"
#include "r_state.h"
#include "r_buffers.h"
#include "r_renderer.h"
#include "r_program.h"
#include "menu.h"
#include "menu_ui_bridge.h"

SDL_GLContext GLM_SDL_CreateContext(SDL_Window* window);
SDL_GLContext GLC_SDL_CreateContext(SDL_Window* window);

#ifdef __linux__
// This is hack to ignore keyboard events we receive along with FOCUS_GAINED
// Without it the keys you press to switch back to ezQuake will fire, which is probably not desired
// SDL2 unblocked on TAKE_FOCUS, which SDL3 lacks, so unblock once the event queue that gained focus is drained
// Affects X11 only - might also be needed on FreeBSD/OSX?
static qbool block_keyboard_input = false;
static qbool unblock_keyboard_input = false;
#endif
#ifdef __APPLE__
static int deadkey_modifiers_held_down = 0;
static cvar_t in_ignore_deadkeys = { "in_ignore_deadkeys", "1", CVAR_SILENT };

#define APPLE_RALT_HELD_DOWN 1
#define APPLE_LALT_HELD_DOWN 2
#endif

#define	WINDOW_CLASS_NAME	"ezQuake"

#define VID_RENDERER_MIN 0
#define VID_RENDERER_MAX 1

#define VID_MULTISAMPLED   1
#define VID_ACCELERATED    2
#define VID_DEPTHBUFFER24  4
#define VID_GAMMACORRECTED 8

/* FIXME: This should be in a header file and it probably shouldn't be called TP_
 *        since there are a lot of triggers that has nothing to do with teamplay.
 *        Should probably split them
 */
extern void TP_ExecTrigger(const char *);

static void in_raw_callback(cvar_t *var, char *value, qbool *cancel);
static void in_grab_windowed_mouse_callback(cvar_t *var, char *value, qbool *cancel);
static void conres_changed_callback (cvar_t *var, char *string, qbool *cancel);
static void framebuffer_smooth_changed_callback(cvar_t* var, char* string, qbool* cancel);
static void vid_reload_callback(cvar_t* var, char* string, qbool* cancel);
static void GrabMouse(qbool grab, qbool raw);
static qbool session_alt_tab_enabled = true;
static qbool session_alt_tab_initialized;
#ifdef _WIN32
static qbool session_minimize_pending;
static int session_minimize_on_focus_loss; /* 0: never, 1: always, 2: SDL auto policy. */
#endif

#if defined(__linux__) && defined(EZ_SDL_X11_SESSIONS)
static qbool session_swap_control_checked;
static Display *session_swap_display;
static Window session_swap_window;
static int64_t (*session_swap_msc)(Display *, unsigned long, int64_t, int64_t, int64_t);
#endif
static void HandleEvents(void);
static void VID_UpdateConRes(void);
void IN_Restart_f(void);

static SDL_Window       *sdl_window;
static SDL_GLContext    sdl_context;

glconfig_t glConfig;
static qbool mouse_active = false;
qbool mouseinitialized = false; // unfortunately non static, lame...
float mx, my;
static int old_x = 0, old_y = 0;
// Relative motion summed from events, SDL3's own sum is written by its raw input thread on Windows
static float relative_x = 0, relative_y = 0;
extern double cursor_x, cursor_y;

qbool ActiveApp = true;
qbool Minimized = false;

double vid_vsync_lag;
double vid_last_swap_time;

typedef struct vid_mode_s {
	SDL_DisplayMode display_mode;
	int width;          // rendered size, in pixels
	int height;
	int refresh_rate;
	qbool high_density; // false: rendered in window coordinates, the system scales the frame up
} vid_mode_t;

static vid_mode_t *modelist;
static int modelist_count;

qbool vid_initialized = false;

static int last_working_width;
static int last_working_height;
static int last_working_hz;
static int last_working_display;
static qbool last_working_values = false;

// deferred events (Sys_SendDeferredKeyEvents)
static qbool wheelup_deferred = false;
static qbool wheeldown_deferred = false;

// vid_reload
#define CVAR_RELOAD_GFX_COMMAND "vid_reload"
static qbool vid_reload_pending = false;
static cvar_t vid_reload_auto = { "vid_reload_auto", "1", 0, vid_reload_callback };

static void vid_reload_callback(cvar_t* var, char* string, qbool* cancel)
{
	vid_reload_pending = false;

	if (atoi(string) != 0) {
		vid_reload_pending = Cvar_AnyModified(CVAR_RELOAD_GFX);
	}
}

//
// OS dependent cvar defaults
//
#ifdef __APPLE__
	#define CVAR_DEF1 "0"
#else
	#define CVAR_DEF1 "1"
#endif

#if defined(__linux__) || defined(__FreeBSD__)
	#define CVAR_DEF2 "0"
#else
	#define CVAR_DEF2 "1"
#endif

//
// cvars
//
extern cvar_t sys_inactivesleep;

// latched variables that can only change over a restart
cvar_t r_colorbits                = {"vid_colorbits",              "0",       CVAR_LATCH_GFX };
cvar_t r_24bit_depth              = {"vid_24bit_depth",            "1",       CVAR_LATCH_GFX };
cvar_t r_fullscreen               = {"vid_fullscreen",             "1",       CVAR_LATCH_GFX };
cvar_t r_displayRefresh           = {"vid_displayfrequency",       "0",       CVAR_LATCH_GFX | CVAR_AUTO };
cvar_t vid_displayNumber          = {"vid_displaynumber",          "0",       CVAR_LATCH_GFX | CVAR_AUTO };
cvar_t vid_usedesktopres          = {"vid_usedesktopres",          "1",       CVAR_LATCH_GFX | CVAR_AUTO };
cvar_t vid_win_borderless         = {"vid_win_borderless",         "0",       CVAR_LATCH_GFX };
cvar_t vid_width                  = {"vid_width",                  "0",       CVAR_LATCH_GFX | CVAR_AUTO };
cvar_t vid_height                 = {"vid_height",                 "0",       CVAR_LATCH_GFX | CVAR_AUTO };
cvar_t vid_win_width              = {"vid_win_width",              "640",     CVAR_LATCH_GFX };
cvar_t vid_win_height             = {"vid_win_height",             "480",     CVAR_LATCH_GFX };
cvar_t vid_minimize_on_focus_loss = {"vid_minimize_on_focus_loss", CVAR_DEF1, CVAR_LATCH_GFX };
// TODO: Move the in_* cvars
cvar_t in_raw                     = {"in_raw",                     "1",       CVAR_ARCHIVE | CVAR_SILENT, in_raw_callback};
cvar_t in_grab_windowed_mouse     = {"in_grab_windowed_mouse",     "1",       CVAR_ARCHIVE | CVAR_SILENT, in_grab_windowed_mouse_callback};
cvar_t vid_grab_keyboard          = {"vid_grab_keyboard",          "0",       CVAR_LATCH_GFX }; /* Needs vid_restart thus vid_.... */
#ifdef EZ_MULTIPLE_RENDERERS
cvar_t vid_renderer               = {"vid_renderer",               "1",       CVAR_LATCH_GFX };
#endif
cvar_t vid_gl_core_profile        = {"vid_gl_core_profile",        "0",       CVAR_LATCH_GFX };

cvar_t in_release_mouse_modes     = {"in_release_mouse_modes",     "2",       CVAR_SILENT };
cvar_t in_ignore_touch_events     = {"in_ignore_touch_events",     "1",       CVAR_SILENT };
#ifdef __linux__
cvar_t in_ignore_unfocused_keyb   = {"in_ignore_unfocused_keyb",   "0",       CVAR_SILENT };
#endif
cvar_t vid_vsync_lag_fix          = {"vid_vsync_lag_fix",          "0"                    };
cvar_t vid_vsync_lag_tweak        = {"vid_vsync_lag_tweak",        "1.0"                  };
cvar_t r_swapInterval             = {"vid_vsync",                  "0",       CVAR_SILENT };
cvar_t r_win_save_pos             = {"vid_win_save_pos",           "1",       CVAR_SILENT };
cvar_t r_win_save_size            = {"vid_win_save_size",          "1",       CVAR_SILENT };
cvar_t vid_xpos                   = {"vid_xpos",                   "3",       CVAR_SILENT };
cvar_t vid_ypos                   = {"vid_ypos",                   "39",      CVAR_SILENT };
cvar_t vid_win_displayNumber      = {"vid_win_displaynumber",      "0",       CVAR_SILENT };
cvar_t r_conwidth                 = {"vid_conwidth",               "0",       CVAR_NO_RESET | CVAR_SILENT | CVAR_AUTO, conres_changed_callback };
cvar_t r_conheight                = {"vid_conheight",              "0",       CVAR_NO_RESET | CVAR_SILENT | CVAR_AUTO, conres_changed_callback };
cvar_t r_conscale                 = {"vid_conscale",               "2.0",     CVAR_NO_RESET | CVAR_SILENT, conres_changed_callback };
cvar_t vid_flashonactivity        = {"vid_flashonactivity",        "1",       CVAR_SILENT };
cvar_t r_verbose                  = {"vid_verbose",                "0",       CVAR_SILENT };
cvar_t r_showextensions           = {"vid_showextensions",         "0",       CVAR_SILENT };
cvar_t gl_multisamples            = {"gl_multisamples",            "0",       CVAR_LATCH_GFX | CVAR_AUTO }; // It's here because it needs to be registered before window creation
cvar_t vid_gammacorrection        = {"vid_gammacorrection",        "0",       CVAR_LATCH_GFX };
cvar_t vid_software_palette       = {"vid_software_palette",       "1",       CVAR_NO_RESET | CVAR_LATCH_GFX };

cvar_t vid_framebuffer             = {"vid_framebuffer",               "2",       CVAR_NO_RESET | CVAR_LATCH_GFX, conres_changed_callback };
cvar_t vid_framebuffer_blit        = {"vid_framebuffer_blit",          "0",       CVAR_NO_RESET };
cvar_t vid_framebuffer_width       = {"vid_framebuffer_width",         "0",       CVAR_NO_RESET | CVAR_AUTO, conres_changed_callback };
cvar_t vid_framebuffer_height      = {"vid_framebuffer_height",        "0",       CVAR_NO_RESET | CVAR_AUTO, conres_changed_callback };
cvar_t vid_framebuffer_scale       = {"vid_framebuffer_scale",         "1",       CVAR_NO_RESET, conres_changed_callback };
cvar_t vid_framebuffer_depthformat = {"vid_framebuffer_depthformat",   "0",       CVAR_NO_RESET | CVAR_LATCH_GFX };
cvar_t gl_reverse_z                = {"gl_reverse_z",                  "1",       CVAR_LATCH_GFX };
cvar_t vid_framebuffer_hdr         = {"vid_framebuffer_hdr",           "0",       CVAR_NO_RESET | CVAR_LATCH_GFX };
cvar_t vid_framebuffer_hdr_tonemap = {"vid_framebuffer_hdr_tonemap",   "0" };
cvar_t vid_framebuffer_smooth      = {"vid_framebuffer_smooth",        "1",       CVAR_NO_RESET, framebuffer_smooth_changed_callback };
cvar_t vid_framebuffer_sshotmode   = {"vid_framebuffer_sshotmode",     "0" };
cvar_t vid_framebuffer_multisample = {"vid_framebuffer_multisample",   "0" };
cvar_t vid_framebuffer_fxaa        = {"vid_framebuffer_fxaa",          "0" };

static cvar_t *session_window_vars[SESSION_WINDOW_SETTINGS] = {
	&vid_width, &vid_height, &vid_win_width, &vid_win_height,
	&r_colorbits, &r_24bit_depth, &r_fullscreen, &r_displayRefresh,
	&vid_usedesktopres, &vid_win_borderless, &gl_multisamples,
	&vid_displayNumber, &vid_minimize_on_focus_loss, &vid_gammacorrection,
	&vid_xpos, &vid_ypos, &vid_win_displayNumber
};

void VID_SessionWindowSettings(session_video_settings_t *settings, qbool pending_only)
{
	int i;
	memset(settings, 0, sizeof(*settings));
	for (i = 0; i < SESSION_WINDOW_SETTINGS && session_window_vars[i]; ++i) {
		cvar_t *var = session_window_vars[i];
		const char *value = pending_only && (var->flags & CVAR_LATCH) ? var->latchedString : var->string;
		if (value) {
			strlcpy(settings->values[i], value, sizeof(settings->values[i]));
		}
	}
}

static void VID_ApplySessionWindowSettings(const session_video_settings_t *settings, qbool preserve_pending)
{
	int i;
	for (i = 0; i < SESSION_WINDOW_SETTINGS && session_window_vars[i]; ++i) {
		cvar_t *var = session_window_vars[i];
		if (settings->values[i][0] && (!preserve_pending || strcmp(settings->values[i], var->string))) {
			char value[sizeof(settings->values[i])];
			char *pending = preserve_pending ? var->latchedString : NULL;
			if (preserve_pending)
				var->latchedString = NULL;
			strlcpy(value, settings->values[i], sizeof(value));
			if (var->flags & CVAR_LATCH)
				Cvar_LatchedSet(var, value);
			else
				Cvar_SetIgnoreCallback(var, value);
			if (preserve_pending)
				var->latchedString = pending;
		}
	}
}

void VID_SessionSyncWindowSettings(const session_video_settings_t *settings)
{
	VID_ApplySessionWindowSettings(settings, true);
}

//
// function declaration
//

static qbool IN_IsFullscreen(void)
{
	/* Foreign wrappers use the window owner's actual fullscreen state. */
	return CL_SessionIsWorker() ? CL_SessionWindowIsFullscreen() : r_fullscreen.integer != 0;
}

// True if we need to release the mouse and let the OS show cursor again
static qbool IN_OSMouseCursorRequired(void)
{
	// the ImGui menus use the system cursor, even in fullscreen
	if (M_ImGui_IsOpen()) {
		return true;
	}

	// Explicit check here for key_game... really setting all modes is equivalent to "in_grab_windowed_mouse 0"
	qbool in_os_cursor_mode = (key_dest != key_game || cls.demoplayback) && (in_release_mouse_modes.integer & (1 << key_dest));

	// The CSQC cursor (#343 setcursormode 1) is drawn by the engine, so keep the
	// mouse grabbed; releasing it would also show the OS cursor.
	// CSQC_Client_CSQCCursor already checks key_dest == key_game.
	if (CSQC_Client_CSQCCursor()) {
		return false;
	}

	// Windowed & (not-grabbing mouse | in OS cursor mode)
	return (!IN_IsFullscreen() && (!in_grab_windowed_mouse.value || in_os_cursor_mode));
}

// True if we're in a mode where we need to keep track of mouse movement
qbool IN_MouseTrackingRequired(void)
{
	// CSQC cursor: the pointer position must be tracked in the game frame too.
	if (CSQC_Client_CSQCCursor()) {
		return true;
	}
	return (key_dest == key_menu || key_dest == key_hudeditor || key_dest == key_demo_controls);
}

// True if we need to display the internal Quake cursor to track the mouse
qbool IN_QuakeMouseCursorRequired(void)
{
	return mouse_active && IN_MouseTrackingRequired() && !IN_OSMouseCursorRequired();
}

static float session_mouse_x, session_mouse_y;
static float coordinator_cursor_x, coordinator_cursor_y;
static qbool coordinator_cursor_valid, coordinator_cursor_restore_pending, coordinator_cursor_sync_pending;
static qbool coordinator_input_valid;
static session_input_settings_t coordinator_input, coordinator_applied_input;
static qbool coordinator_input_applied;
static SDL_Cursor *coordinator_cursors[SDL_SYSTEM_CURSOR_COUNT];

static void IN_SnapMouseBackToCentre(void)
{
	// The mouse is in window coordinates, which aren't pixels on high density displays
	int width = 0, height = 0;

	if (CL_SessionIsWorker())
		return;
	SDL_GetWindowSize(sdl_window, &width, &height);
	SDL_WarpMouseInWindow(sdl_window, width / 2, height / 2);
	old_x = width / 2;
	old_y = height / 2;
}

static void in_raw_callback(cvar_t *var, char *value, qbool *cancel)
{
	if ((var == &in_raw) && (atoi(value) != in_raw.value)) {
		Cvar_SetValue(&in_raw, atoi(value));
		IN_Restart_f();
	}
}

static void in_grab_windowed_mouse_callback(cvar_t *val, char *value, qbool *cancel)
{
	GrabMouse((atoi(value) > 0 ? true : false), in_raw.integer);
}

static void GrabMouse(qbool grab, qbool raw)
{
	if (grab && !CL_SessionIsActive())
		return;
	if ((grab && mouse_active && raw == in_raw.integer) || (!grab && !mouse_active) || !mouseinitialized || !sdl_window) {
		return;
	}

	if (!IN_IsFullscreen() && in_grab_windowed_mouse.integer == 0) {
		if (!mouse_active) {
			return;
		}
		grab = 0;
	}

	if (CL_SessionIsWorker()) {
		mouse_active = grab;
		session_mouse_x = session_mouse_y = 0;
		return;
	}

	// set initial position
	if (!raw && grab) {
		// the first getState() will still return the old values so snapping back doesn't work...
		// ... open problem, people will get a jump if releasing mouse when re-grabbing with in_raw 0
		IN_SnapMouseBackToCentre();
	}

	SDL_SetWindowMouseGrab(sdl_window, grab);
	SDL_SetWindowRelativeMouseMode(sdl_window, (raw && grab));
	relative_x = relative_y = 0;

	// never show real cursor in fullscreen (unless the ImGui menus are open)
	if (IN_IsFullscreen() && !(M_ImGui_IsOpen() && !grab)) {
		SDL_HideCursor();
	} else {
		if (grab) {
			SDL_HideCursor();
		} else {
			SDL_ShowCursor();
		}
	}

	// Force rewrite of it
	SDL_SetCursor(NULL);

	mouse_active = grab;
}

void IN_StartupMouse(void)
{
	Cvar_Register(&in_raw);
	Cvar_Register(&in_grab_windowed_mouse);
	Cvar_Register(&in_release_mouse_modes);
	Cvar_Register(&in_ignore_touch_events);
#ifdef __APPLE__
	Cvar_Register(&in_ignore_deadkeys);

	if (in_raw.integer > 0) {
		if (OSX_Mouse_Init() != 0) {
			Com_Printf("warning: failed to initialize raw input mouse thread...\n");
			Cvar_SetValue(&in_raw, 0);
		}
	}
#endif

	mouseinitialized = true;

	Com_Printf("%s mouse input initialized\n", in_raw.integer > 0 ? "RAW" : "SDL");
	if (in_raw.integer == 0) {
		IN_SnapMouseBackToCentre();
	}
}

static qbool IN_KeyboardGrabRequired(void)
{
	return vid_grab_keyboard.integer && CL_SessionIsActive() && ActiveApp && !Minimized &&
		(mouse_active || M_ImGui_IsOpen());
}

static void IN_SetKeyboardGrab(qbool grab)
{
	/* Only the coordinator owns native capture for session workers. */
	if (CL_SessionIsWorker())
		return;
	if (sdl_window)
		SDL_SetWindowKeyboardGrab(sdl_window, grab);
}

void IN_ActivateMouse(void)
{
	GrabMouse(true, in_raw.integer);
	IN_SetKeyboardGrab(IN_KeyboardGrabRequired());
}

void IN_DeactivateMouse(void)
{
	GrabMouse(false, in_raw.integer);
	IN_SetKeyboardGrab(false);
}

static void IN_Frame(void)
{
	if (!sdl_window) {
		return;
	}

	/* SDL3's ImGui backend toggles text input for its fields. Restore the
	 * engine's continuous text input when returning to the console/game. */
	if (!CL_SessionIsWorker() && !M_ImGui_IsOpen() && !SDL_TextInputActive(sdl_window))
		SDL_StartTextInput(sdl_window);

	HandleEvents();

	if (CL_SessionIsWorker()) {
		session_input_settings_t settings;
		menu_ui_input_policy_t menu;
		MenuUI_InputPolicy(&menu);
		if (!CL_SessionIsActive() || !ActiveApp || Minimized || IN_OSMouseCursorRequired())
			IN_DeactivateMouse();
		else
			IN_ActivateMouse();
		memset(&settings, 0, sizeof(settings));
		settings.grab = mouse_active;
		settings.raw = in_raw.integer != 0;
		settings.keyboard_grab = IN_KeyboardGrabRequired();
		settings.show_cursor = (!IN_IsFullscreen() || M_ImGui_IsOpen()) && !mouse_active;
		settings.text_entry = key_dest == key_console || key_dest == key_message || M_ImGui_IsOpen() || MenuQC_HasKeys();
		settings.disable_win_keys = (int)Cvar_Value("sys_disableWinKeys");
		settings.session_hotkeys = Cvar_Value("cl_session_hotkeys") != 0;
		settings.capture_mouse = menu.capture_mouse;
		settings.text_input = key_dest == key_console || key_dest == key_message || menu.text_input || MenuQC_HasKeys();
		settings.cursor_shape = menu.cursor_shape;
		if (M_ImGui_IsOpen())
			settings.show_cursor = menu.show_cursor;
		settings.ime_x = menu.ime_x; settings.ime_y = menu.ime_y;
		settings.ime_w = menu.ime_w; settings.ime_h = menu.ime_h;
		CL_SessionInputSettings(&settings);
		mx = mouse_active ? session_mouse_x : 0;
		my = mouse_active ? session_mouse_y : 0;
		session_mouse_x = session_mouse_y = 0;
		return;
	}
	if (!CL_SessionIsActive() || !ActiveApp || Minimized || IN_OSMouseCursorRequired()) {
		/* Menus need an unconfined pointer, but must retain the configured
		 * keyboard grab so window-manager shortcuts don't steal their keys. */
		GrabMouse(false, in_raw.integer);
		IN_SetKeyboardGrab(IN_KeyboardGrabRequired());
		if (CL_SessionIsActive() && M_ImGui_IsOpen()) {
			SDL_ShowCursor();
		}
		return;
	}
	else {
		IN_ActivateMouse();
	}

	if (mouse_active && SDL_GetWindowRelativeMouseMode(sdl_window)) {
#ifdef __APPLE__
		OSX_Mouse_GetMouseMovement(&mx, &my);
#else
		mx = relative_x;
		my = relative_y;
#endif
	}
	relative_x = relative_y = 0;

}

void Sys_SendDeferredKeyEvents(void)
{
	if (wheelup_deferred) {
		Key_Event(K_MWHEELUP, false);
		wheelup_deferred = false;
	}
	if (wheeldown_deferred) {
		Key_Event(K_MWHEELDOWN, false);
		wheeldown_deferred = false;
	}
}

void Sys_SendKeyEvents(void)
{
	IN_Frame();

	if (sys_inactivesleep.integer > 0 && CL_SessionIsActive()) {
		// Yield the CPU a little
		if ((ISPAUSED && (!ActiveApp)) || Minimized || block_drawing) {
			if (!cls.download) {
				SDL_Delay(50);
			}
			scr_skipupdate = 1; // no point to draw anything
		} else if (!ActiveApp) { // Delay a bit less if just not active window
			if (!cls.download) {
				SDL_Delay(20);
			}
		}
	}
}

void IN_Restart_f(void)
{
	qbool old_mouse_active = mouse_active;

	IN_Shutdown();
	IN_Init();

	// if mouse was active before restart, try to re-activate it
	if (old_mouse_active) {
		IN_ActivateMouse();
	}
}

// Returns the SDL_DisplayID for a given display index (0-based), or first display on error
SDL_DisplayID VID_GetDisplayID(int index)
{
	int count = 0;
	SDL_DisplayID *displays = SDL_GetDisplays(&count);
	SDL_DisplayID id = 0;

	if (displays && count > 0) {
		id = displays[bound(0, index, count - 1)];
	}
	SDL_free(displays);
	return id;
}

// Converts co-ordinates for the whole desktop to co-ordinates for a specific display
static void VID_RelativePositionFromAbsolute(int* x, int* y, int* display)
{
	int count = 0;
	int i = 0;
	SDL_DisplayID *displays = SDL_GetDisplays(&count);

	for (i = 0; i < count; ++i)
	{
		SDL_Rect bounds;

		if (SDL_GetDisplayBounds(displays[i], &bounds))
		{
			if (*x >= bounds.x && *x < bounds.x + bounds.w && *y >= bounds.y && *y < bounds.y + bounds.h)
			{
				*x = *x - bounds.x;
				*y = *y - bounds.y;
				*display = i;
				SDL_free(displays);
				return;
			}
		}
	}

	SDL_free(displays);
	*display = 0;
}

// Converts co-ordinates for a specific display to those for whole desktop
static void VID_AbsolutePositionFromRelative(int* x, int* y, int* display)
{
	SDL_Rect bounds;
	SDL_DisplayID display_id = VID_GetDisplayID(*display);

	// Try and get bounds for the specified display - default back to main display if there's an issue
	if (!SDL_GetDisplayBounds(display_id, &bounds))
	{
		*display = 0;
		display_id = VID_GetDisplayID(0);
		if (!SDL_GetDisplayBounds(display_id, &bounds))
		{
			// Still an issue - reset back to top-left of screen
			Com_Printf("Error detecting resolution...\n");
			*x = *y = 0;
			return;
		}
	}

	// Adjust co-ordinates, making sure some of the window will always be visible
	*x = bounds.x + min(*x, bounds.w - 30);
	*y = bounds.y + min(*y, bounds.h - 30);
}

void VID_SessionSyncWindowGeometry(int x, int y, int width, int height)
{
	int displayNumber = 0;
	if (r_win_save_pos.integer) {
		VID_RelativePositionFromAbsolute(&x, &y, &displayNumber);
		Cvar_SetValue(&vid_win_displayNumber, displayNumber);
		Cvar_SetValue(&vid_xpos, x);
		Cvar_SetValue(&vid_ypos, y);
	}
	if (r_win_save_size.integer) {
		/* A real resize updates the saved current size, while preserving a
		 * separately requested resolution awaiting vid_restart. */
		char *pending_width = vid_win_width.latchedString;
		char *pending_height = vid_win_height.latchedString;
		vid_win_width.latchedString = vid_win_height.latchedString = NULL;
		Cvar_LatchedSetValue(&vid_win_width, width);
		Cvar_LatchedSetValue(&vid_win_height, height);
		vid_win_width.latchedString = pending_width;
		vid_win_height.latchedString = pending_height;
	}
}

static void window_event(SDL_Event *event)
{
	extern qbool scr_skipupdate;
	SDL_WindowFlags flags = SDL_GetWindowFlags(sdl_window);
	if (CL_SessionIsWorker() && (event->type == SDL_EVENT_WINDOW_FOCUS_GAINED ||
		event->type == SDL_EVENT_WINDOW_FOCUS_LOST || event->type == SDL_EVENT_WINDOW_RESTORED ||
		event->type == SDL_EVENT_WINDOW_MINIMIZED))
		return;

	MenuUI_ProcessEvent(event);

	switch (event->type) {
		case SDL_EVENT_WINDOW_MINIMIZED:
			Minimized = true;
			/* Fall through */
		case SDL_EVENT_WINDOW_FOCUS_LOST:
			ActiveApp = false;
#ifdef _WIN32
			if (CL_SessionIsCoordinator() && (flags & SDL_WINDOW_FULLSCREEN) &&
				!(flags & SDL_WINDOW_MINIMIZED) && session_minimize_on_focus_loss &&
				(session_minimize_on_focus_loss != 2 ||
				 SDL_GetWindowFullscreenMode(sdl_window) != NULL))
				session_minimize_pending = true;
#endif
#ifdef __linux__
			block_keyboard_input = in_ignore_unfocused_keyb.integer;
			unblock_keyboard_input = false;
#endif
#ifdef _WIN32
			Sys_ActiveAppChanged ();
#endif
			break;

		case SDL_EVENT_WINDOW_FOCUS_GAINED:
#ifdef __linux__
			if (CL_SessionIsWorker())
				block_keyboard_input = false;
			else
				unblock_keyboard_input = block_keyboard_input;
#endif
			if (!CL_SessionIsCoordinator())
				TP_ExecTrigger("f_focusgained");
			/* Fall through */
		case SDL_EVENT_WINDOW_RESTORED:
			Minimized = CL_SessionIsWorker() && CL_SessionWindowIsMinimized();
			ActiveApp = (flags & SDL_WINDOW_INPUT_FOCUS) && !Minimized;
#ifdef _WIN32
			/* Cancel an earlier minimize request on focus gain in event order.
			 * Sampled SDL flags may already reflect later queued events; a later
			 * focus loss can request minimization again before the queue drains.
			 * RESTORED alone still requires the window to have input focus. */
			if (event->type == SDL_EVENT_WINDOW_FOCUS_GAINED || ActiveApp)
				session_minimize_pending = false;
#endif
			scr_skipupdate = 0;
#ifdef _WIN32
			Sys_ActiveAppChanged ();
#endif
			break;

		case SDL_EVENT_WINDOW_MOVED:
			// SDL3 sets the fullscreen flag once the window manager confirms it, so also check the cvar
			if (!CL_SessionIsWorker() && !(flags & SDL_WINDOW_FULLSCREEN) && !r_fullscreen.integer && r_win_save_pos.integer) {
				int displayNumber = 0;
				int x = event->window.data1;
				int y = event->window.data2;

				VID_RelativePositionFromAbsolute(&x, &y, &displayNumber);

				Cvar_SetValue(&vid_win_displayNumber, displayNumber);
				Cvar_SetValue(&vid_xpos, x);
				Cvar_SetValue(&vid_ypos, y);
			}
			break;

		case SDL_EVENT_WINDOW_RESIZED:
			// Saved sizes are pixels; a separate pixel-size event handles rendering.
			break;
		case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
			// The fullscreen size can arrive after the first frame, so follow it in fullscreen too
			glConfig.vidWidth = event->window.data1;
			glConfig.vidHeight = event->window.data2;
			if (!CL_SessionIsWorker() && !(flags & SDL_WINDOW_FULLSCREEN) && !r_fullscreen.integer && r_win_save_size.integer) {
				Cvar_LatchedSetValue(&vid_win_width, event->window.data1);
				Cvar_LatchedSetValue(&vid_win_height, event->window.data2);
			}
			if (!CL_SessionIsCoordinator() && (!r_conwidth.integer || !r_conheight.integer))
				VID_UpdateConRes();
			if (renderer.InvalidateViewport)
				renderer.InvalidateViewport();
			break;

	}
}

// FIXME: APPLE K_F13-15 etc...

static const byte scantokey[128] = {
//  0               1               2               3               4               5               6                   7
//  8               9               A               B               C               D               E                   F
    0,              0,              0,              0,              'a',            'b',            'c',                'd',            // 0
    'e',            'f',            'g',            'h',            'i',            'j',            'k',                'l',
    'm',            'n',            'o',            'p',            'q',            'r',            's',                't',            // 1
    'u',            'v',            'w',            'x',            'y',            'z',            '1',                '2',
    '3',            '4',            '5',            '6',            '7',            '8',            '9',                '0',            // 2
    K_ENTER,        K_ESCAPE,       K_BACKSPACE,    K_TAB,          K_SPACE,        '-',            '=',                '[',
    ']',            '\\',           0,              ';',            '\'',           '`',            ',',                '.',            // 3
    '/' ,           K_CAPSLOCK,     K_F1,           K_F2,           K_F3,           K_F4,           K_F5,               K_F6,
    K_F7,           K_F8,           K_F9,           K_F10,          K_F11,          K_F12,          K_PRINTSCR,         K_SCRLCK,    // 4
    K_PAUSE,        K_INS,          K_HOME,         K_PGUP,         K_DEL,          K_END,          K_PGDN,             K_RIGHTARROW,
    K_LEFTARROW,    K_DOWNARROW,    K_UPARROW,      KP_NUMLOCK,     KP_SLASH,       KP_STAR,        KP_MINUS,           KP_PLUS,        // 5
    KP_ENTER,       KP_END,         KP_DOWNARROW,   KP_PGDN,        KP_LEFTARROW,   KP_5,           KP_RIGHTARROW,      KP_HOME,
    KP_UPARROW,     KP_PGUP,        KP_INS,         KP_DEL,         K_ISO,          K_MENU,         0,                  0,              // 6
    0,              0,              0,              0,              0,              0,              0,                  0,
    0,              0,              0,              0,              0,              0,              K_MENU,             0,              // 7
#ifdef __APPLE__
    K_LCTRL,        K_LSHIFT,       K_LALT,         K_CMD,          K_RCTRL,        K_RSHIFT,       K_RALT,             K_CMD,         // E
#else
    K_LCTRL,        K_LSHIFT,       K_LALT,         K_LWIN,         K_RCTRL,        K_RSHIFT,       K_RALT,             K_RWIN,         // E
#endif
};

byte Key_ScancodeToQuakeCode(int scancode)
{
	byte quakeCode = 0;
	if (scancode < 120)
		quakeCode = scantokey[scancode];
	else if (scancode >= 224 && scancode < 224 + 8)
		quakeCode = scantokey[scancode - 104];

	if (cl_keypad.integer == 1 && MenuQC_HasKeys()) {
		return quakeCode; // the menu module gets the keypad as the game does
	}

	if (cl_keypad.integer == 0 || key_dest == key_menu || (cl_keypad.integer == 2 && !(key_dest == key_console || key_dest == key_message))) {
		// compatibility mode without knowledge about keypad-keys:
		switch (quakeCode)
		{
		case KP_NUMLOCK:     quakeCode = K_PAUSE;          break;
		case KP_SLASH:       quakeCode = '/';              break;
		case KP_STAR:        quakeCode = '*';              break;
		case KP_MINUS:       quakeCode = '-';              break;
		case KP_HOME:        quakeCode = K_HOME;           break;
		case KP_UPARROW:     quakeCode = K_UPARROW;        break;
		case KP_PGUP:        quakeCode = K_PGUP;           break;
		case KP_LEFTARROW:   quakeCode = K_LEFTARROW;      break;
		case KP_5:           quakeCode = '5';              break;
		case KP_RIGHTARROW:  quakeCode = K_RIGHTARROW;     break;
		case KP_PLUS:        quakeCode = '+';              break;
		case KP_END:         quakeCode = K_END;            break;
		case KP_DOWNARROW:   quakeCode = K_DOWNARROW;      break;
		case KP_PGDN:        quakeCode = K_PGDN;           break;
		case KP_INS:         quakeCode = K_INS;            break;
		case KP_DEL:         quakeCode = K_DEL;            break;
		case KP_ENTER:       quakeCode = K_ENTER;          break;
		default:                                           break;
		}
	}
	else if (cl_keypad.integer == 1 && key_dest != key_game) {
		// Treat as normal return key
		if (quakeCode == KP_ENTER) {
			quakeCode = K_ENTER;
		}
	}

	return quakeCode;
}

byte Key_CharacterToQuakeCode(char ch)
{
	// Uses fact that SDLK_a == 'a'... is this okay?
	
	// Convert from key-code to scan-code to see what physical button they pressed
	SDL_Keymod modstate = SDL_KMOD_NONE;
	int scancode = SDL_GetScancodeFromKey(ch, &modstate);

	// SDL3 also finds characters typed with Shift or AltGr, which are not the key itself
	if (modstate != SDL_KMOD_NONE) {
		scancode = SDL_SCANCODE_UNKNOWN;
	}

	return Key_ScancodeToQuakeCode(scancode);
}

wchar Key_Event_TextInput(wchar unichar);

static void keyb_textinputevent(const char* text)
{
	int i = 0;
	int len = 0;
	wchar unichar = 0;

	// Only process text input messages here
	if (key_dest != key_console && key_dest != key_message && !MenuQC_HasKeys())
		return;

	if (!*text)
		return;

#ifdef __APPLE__
	// operating system is sending deadkey-modified input... ignore
	if (deadkey_modifiers_held_down) {
		return;
	}
#endif

#ifdef __linux__
	if (block_keyboard_input) {
		return;
	}
#endif

	if (MenuQC_TextInput(text)) {
		return;
	}

	len = strlen(text);
	for (i = 0; i < len; ++i)
	{
		unichar = TextEncodingDecodeUTF8((char*)text, &i);

		if (unichar)
			Key_Event_TextInput(unichar);
	}
}

static void keyb_event(SDL_KeyboardEvent *event)
{
	byte result = Key_ScancodeToQuakeCode(event->scancode);
	if (!CL_SessionIsActive())
		return;

#ifdef __APPLE__
	if (in_ignore_deadkeys.integer) {
		// Apologies for the guesswork, no Apple keyboard...
		int left_alt = (in_ignore_deadkeys.integer == 2 ? SDLK_LALT : SDLK_LGUI);
		int right_alt = (in_ignore_deadkeys.integer == 2 ? SDLK_RALT : SDLK_RGUI);

		if (event->key == left_alt) {
			deadkey_modifiers_held_down ^= APPLE_LALT_HELD_DOWN;
			deadkey_modifiers_held_down |= (event->down ? APPLE_LALT_HELD_DOWN : 0);
		}
		else if (event->key == right_alt) {
			deadkey_modifiers_held_down ^= APPLE_RALT_HELD_DOWN;
			deadkey_modifiers_held_down |= (event->down ? APPLE_RALT_HELD_DOWN : 0);
		}
	}
#endif

	if (result == 0) {
		Com_DPrintf("%s: unknown scancode %d\n", __func__, event->scancode);
		return;
	}

#ifdef __linux__
	// Let key-ups through, SDL3 releases held keys after FOCUS_LOST and blocking those leaves keys stuck
	if (block_keyboard_input && event->down) {
		Com_DPrintf("%s: scan-code %d, qchar %d: suppressed\n", __func__, event->scancode, result);
		return;
	}
#endif
	Key_Event(result, event->down);
	/* Reconcile left/right modifiers after Key_Event updates aggregate keys. */
	if (CL_SessionIsWorker())
		Key_SetModifiers(event->mod);
}

static void mouse_button_event(SDL_MouseButtonEvent *event)
{
	unsigned key;
	extern cvar_t cl_delay_input;

	switch (event->button) {
	case SDL_BUTTON_LEFT:
		key = K_MOUSE1;
		break;
	case SDL_BUTTON_RIGHT:
		key = K_MOUSE2;
		break;
	case SDL_BUTTON_MIDDLE:
		key = K_MOUSE3;
		break;
	case 8:
	case SDL_BUTTON_X1:
		key = K_MOUSE4;
		break;
	case 9:
	case SDL_BUTTON_X2:
		key = K_MOUSE5;
		break;
	default:
		Com_DPrintf("%s: unknown button %d\n", __func__, event->button);
		return;
	}

	if (cl_delay_input.value > 0) {
		IN_AddButtonToDelayBuffer(key, event->down);
	} else {
		Key_Event(key, event->down);
	}
}

static void mouse_wheel_event(SDL_MouseWheelEvent *event)
{
    extern cvar_t cl_delay_input;
    
    if (cl_delay_input.value > 0) {
        if (event->integer_y > 0) {
            IN_AddWheelToDelayBuffer(1);
        }
        else if (event->integer_y < 0) {
            IN_AddWheelToDelayBuffer(-1);
        }
    } else {
        if (event->integer_y > 0) {
            if (wheelup_deferred) {
                Key_Event(K_MWHEELUP, false);
            }
			Key_Event(K_MWHEELUP, true);
			wheelup_deferred = true;
		}
		else if (event->integer_y < 0) {
			if (wheeldown_deferred) {
				Key_Event(K_MWHEELDOWN, false);
			}
			Key_Event(K_MWHEELDOWN, true);
			wheeldown_deferred = true;
		}
	}
}

static void HandleInputEvent(SDL_Event event)
{
	qbool relative_mode = mouse_active && SDL_GetWindowRelativeMouseMode(sdl_window);
	qbool track_movement_through_state = mouse_active && !relative_mode;
	// Mouse motion is in window coordinates, the engine cursor is in pixels.
	float density = SDL_GetWindowPixelDensity(sdl_window);
	if (density <= 0)
		density = 1;
	if (CL_SessionIsWorker() && (event.type == SDL_EVENT_KEY_DOWN || event.type == SDL_EVENT_KEY_UP))
		Key_SetModifiers(event.key.mod);
	/* Both native SDL input and forwarded session input must reach the menu
	 * before the game. The menu lets releases through to clear held keys. */
	if (MenuUI_ProcessEvent(&event))
		return;
	if (CL_SessionIsWorker())
		track_movement_through_state = false;
	switch (event.type) {
		case SDL_EVENT_KEY_DOWN:
		case SDL_EVENT_KEY_UP:
#ifdef __APPLE__
			if (developer.integer == 2) {
				Con_Printf("key%s event, scan=%d, sym=%d, mod=%d\n", event.type == SDL_EVENT_KEY_DOWN ? "down" : "up", event.key.scancode, event.key.key, event.key.mod);
			}
#endif
			keyb_event(&event.key);
			break;
		case SDL_EVENT_TEXT_INPUT:
			keyb_textinputevent(event.text.text);
			break;
		case SDL_EVENT_MOUSE_MOTION:
			if (event.motion.which != SDL_TOUCH_MOUSEID || !in_ignore_touch_events.integer) {
				if (relative_mode) {
					relative_x += event.motion.xrel;
					relative_y += event.motion.yrel;
				}
				if (CL_SessionIsWorker() && mouse_active) {
					session_mouse_x += event.motion.xrel;
					session_mouse_y += event.motion.yrel;
				}
#ifdef __APPLE__
				if (developer.integer == 2) {
					Con_Printf("motion event, which=%d\n", event.motion.which);
				}
#endif
				if (!track_movement_through_state) {
					float factor = (IN_MouseTrackingRequired() ? cursor_sensitivity.value : 1);

					cursor_x += event.motion.xrel * factor * density;
					cursor_y += event.motion.yrel * factor * density;

					cursor_x = bound(0, cursor_x, VID_RenderWidth2D());
					cursor_y = bound(0, cursor_y, VID_RenderHeight2D());
				}
			}
			break;
		case SDL_EVENT_MOUSE_BUTTON_DOWN:
		case SDL_EVENT_MOUSE_BUTTON_UP:
#ifdef __APPLE__
			if (developer.integer == 2) {
				Con_Printf("mouse%s event, which=%d, button=%d\n", event.type == SDL_EVENT_MOUSE_BUTTON_DOWN ? "down" : "up", event.button.which, event.button.button);
			}
#endif
			if (event.button.which != SDL_TOUCH_MOUSEID || !in_ignore_touch_events.integer) {
				mouse_button_event(&event.button);
			}
			break;
		case SDL_EVENT_MOUSE_WHEEL:
			if (event.wheel.which != SDL_TOUCH_MOUSEID || !in_ignore_touch_events.integer) {
				mouse_wheel_event(&event.wheel);
			}
			break;
	}
}

unsigned int VID_InputModifiers(void)
{
	return SDL_GetModState();
}

void VID_SessionInputState(qbool focused, qbool minimized, qbool reset, unsigned int modifiers)
{
	qbool eligible = CL_SessionIsActive() && focused && !minimized;
	qbool gained = !ActiveApp && eligible;
	if (reset || ActiveApp != eligible) {
		Key_ClearStates();
		CL_ClearSessionInput();
		session_mouse_x = session_mouse_y = mx = my = 0;
		wheelup_deferred = wheeldown_deferred = false;
		MenuUI_ResetInput(eligible, eligible ? modifiers : 0);
	}
	if (reset || gained)
		Key_SetModifiers(eligible ? modifiers : 0);
	ActiveApp = eligible;
	Minimized = minimized;
	if (gained) {
		scr_skipupdate = false;
		TP_ExecTrigger("f_focusgained");
	}
}

void VID_SessionInputEvent(const SDL_Event *event)
{
	SDL_Event local_event = *event;
	Uint32 window_id;
	if (!CL_SessionIsActive() || !ActiveApp || Minimized || !sdl_window)
		return;

	/* SDL window IDs belong to a process. ImGui must see the worker's render
	 * window ID, not the coordinator's shared-window ID. */
	window_id = SDL_GetWindowID(sdl_window);
	switch (local_event.type) {
	case SDL_EVENT_KEY_DOWN: case SDL_EVENT_KEY_UP: local_event.key.windowID = window_id; break;
	case SDL_EVENT_TEXT_INPUT: local_event.text.windowID = window_id; break;
	case SDL_EVENT_TEXT_EDITING: local_event.edit.windowID = window_id; break;
	case SDL_EVENT_WINDOW_MOUSE_ENTER: case SDL_EVENT_WINDOW_MOUSE_LEAVE:
		local_event.window.windowID = window_id;
		MenuUI_ProcessEvent(&local_event);
		return;
	case SDL_EVENT_MOUSE_MOTION: local_event.motion.windowID = window_id; break;
	case SDL_EVENT_MOUSE_BUTTON_DOWN: case SDL_EVENT_MOUSE_BUTTON_UP: local_event.button.windowID = window_id; break;
	case SDL_EVENT_MOUSE_WHEEL: local_event.wheel.windowID = window_id; break;
	}
	HandleInputEvent(local_event);
}

static void VID_ApplySessionInputSettings(void)
{
	session_input_settings_t effective;
	qbool focused, visible;
	if (!sdl_window)
		return;
	focused = (SDL_GetWindowFlags(sdl_window) & SDL_WINDOW_INPUT_FOCUS) &&
		!(SDL_GetWindowFlags(sdl_window) & SDL_WINDOW_MINIMIZED);
	effective = coordinator_input;
	effective.grab = effective.grab && focused;
	effective.keyboard_grab = effective.keyboard_grab && focused;
	effective.raw = effective.raw && effective.grab;
	effective.capture_mouse = effective.capture_mouse && focused && !effective.grab;
	effective.text_entry = effective.text_entry && focused;
	effective.text_input = effective.text_input && focused;
	effective.show_cursor = effective.show_cursor || !focused;
	visible = coordinator_input_valid && focused && effective.show_cursor && !effective.grab;
	if (!focused)
		coordinator_cursor_sync_pending = true;
	if (coordinator_input_valid && focused && (coordinator_input.grab || !coordinator_input.show_cursor)) {
		/* Seed once before capture can recenter the pointer. Subsequent
		 * mouse-look motion must never replace the shared UI position. */
		if (!coordinator_cursor_valid) {
			SDL_GetMouseState(&coordinator_cursor_x, &coordinator_cursor_y);
			coordinator_cursor_valid = true;
		}
		coordinator_cursor_restore_pending = true;
	}
	if (!focused)
		effective.disable_win_keys = 0;
	if (coordinator_input_applied && !memcmp(&effective, &coordinator_applied_input, sizeof(effective)) &&
		!(visible && (coordinator_cursor_restore_pending || coordinator_cursor_sync_pending)))
		return;
	SDL_SetWindowMouseGrab(sdl_window, effective.grab);
	SDL_SetWindowKeyboardGrab(sdl_window, effective.keyboard_grab);
	SDL_SetWindowRelativeMouseMode(sdl_window, effective.raw);
	SDL_GetRelativeMouseState(NULL, NULL);
	if (effective.grab && !effective.raw &&
		(!coordinator_input_applied || !coordinator_applied_input.grab || coordinator_applied_input.raw)) {
		int width, height;
		SDL_GetWindowSize(sdl_window, &width, &height);
		SDL_WarpMouseInWindow(sdl_window, width / 2, height / 2);
	}
	SDL_CaptureMouse(effective.capture_mouse);
	int cursor = bound(0, effective.cursor_shape, SDL_SYSTEM_CURSOR_COUNT - 1);
	if (!coordinator_cursors[cursor])
		coordinator_cursors[cursor] = SDL_CreateSystemCursor((SDL_SystemCursor)cursor);
	SDL_SetCursor(coordinator_cursors[cursor]);
	if (effective.show_cursor)
		SDL_ShowCursor();
	else
		SDL_HideCursor();
	if (effective.text_input) {
		SDL_Rect rect = { effective.ime_x, effective.ime_y, effective.ime_w, effective.ime_h };
		SDL_StartTextInput(sdl_window);
		SDL_SetTextInputArea(sdl_window, &rect, 0);
	}
	else
		SDL_StopTextInput(sdl_window);
	if (visible && (coordinator_cursor_restore_pending || coordinator_cursor_sync_pending)) {
		SDL_Event motion;
		int width, height;
		SDL_GetWindowSize(sdl_window, &width, &height);
		if (width > 0 && height > 0) {
			if (!coordinator_cursor_restore_pending)
				SDL_GetMouseState(&coordinator_cursor_x, &coordinator_cursor_y);
			coordinator_cursor_x = bound(0, coordinator_cursor_x, width - 1);
			coordinator_cursor_y = bound(0, coordinator_cursor_y, height - 1);
			if (coordinator_cursor_restore_pending) {
				/* Discard queued recenter/relative motion from mouse look. */
				SDL_FlushEvent(SDL_EVENT_MOUSE_MOTION);
				SDL_WarpMouseInWindow(sdl_window, coordinator_cursor_x, coordinator_cursor_y);
			}
			/* A newly selected menu needs a position even if the mouse hasn't
			 * moved. Do not depend on SDL producing an event for a no-op warp. */
			memset(&motion, 0, sizeof(motion));
			motion.type = SDL_EVENT_MOUSE_MOTION;
			motion.motion.windowID = SDL_GetWindowID(sdl_window);
			motion.motion.x = coordinator_cursor_x;
			motion.motion.y = coordinator_cursor_y;
			CL_SessionsForwardInput(&motion);
			coordinator_cursor_valid = true;
			coordinator_cursor_restore_pending = coordinator_cursor_sync_pending = false;
		}
	}
#if defined(_WIN32) && !defined(WITHOUT_WINKEYHOOK)
	Sys_SessionInputPolicy(effective.disable_win_keys, CL_SessionWindowIsFullscreen(), effective.text_entry);
#endif
	coordinator_applied_input = effective;
	coordinator_input_applied = true;
}

void VID_SessionInputSettings(const session_input_settings_t *settings)
{
	coordinator_input_valid = settings != NULL;
	if (settings)
		coordinator_input = *settings;
	else {
		memset(&coordinator_input, 0, sizeof(coordinator_input));
		coordinator_input.show_cursor = true;
		coordinator_cursor_sync_pending = true;
	}
	VID_ApplySessionInputSettings();
}

static void HandleEvents(void)
{
	SDL_Event event;
	qbool track_movement_through_state = mouse_active && !SDL_GetWindowRelativeMouseMode(sdl_window);
	float density = SDL_GetWindowPixelDensity(sdl_window);
	if (density <= 0)
		density = 1;

	while (SDL_PollEvent(&event)) {
		/* Browser completions belong to this process, even in inactive sessions. */
		if (event.type >= SDL_EVENT_USER) {
			SB_BackendCompletionEvent(event.type);
			continue;
		}
		/* Discard events for windows retired by a video restart. */
		if ((event.type >= SDL_EVENT_WINDOW_FIRST && event.type <= SDL_EVENT_WINDOW_LAST) &&
			event.window.windowID != SDL_GetWindowID(sdl_window))
			continue;
		if (CL_SessionIsCoordinator()) {
			/* Track only visible native UI input, before a worker/menu consumes
			 * it. Ignore capture, inactive handoffs and synthetic touch input. */
			if (coordinator_input_valid && coordinator_applied_input.show_cursor && !coordinator_applied_input.grab &&
				!coordinator_cursor_restore_pending && CL_SessionWindowIsFocused() && !CL_SessionWindowIsMinimized() &&
				(event.type == SDL_EVENT_MOUSE_MOTION || event.type == SDL_EVENT_MOUSE_BUTTON_DOWN || event.type == SDL_EVENT_MOUSE_BUTTON_UP)) {
				Uint32 which = event.type == SDL_EVENT_MOUSE_MOTION ? event.motion.which : event.button.which;
				if (which != SDL_TOUCH_MOUSEID) {
					coordinator_cursor_x = event.type == SDL_EVENT_MOUSE_MOTION ? event.motion.x : event.button.x;
					coordinator_cursor_y = event.type == SDL_EVENT_MOUSE_MOTION ? event.motion.y : event.button.y;
					coordinator_cursor_valid = true;
				}
			}
			/* Defer fullscreen transitions out of native keyboard/focus callbacks.
			 * Handle Alt+Tab before forwarding to a worker or menu, using the
			 * owner's grab and focus state. */
			if (session_alt_tab_initialized && event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat &&
				event.key.windowID == SDL_GetWindowID(sdl_window) &&
				event.key.key == SDLK_TAB && (event.key.mod & SDL_KMOD_ALT) &&
				session_alt_tab_enabled && coordinator_applied_input.keyboard_grab &&
				(SDL_GetWindowFlags(sdl_window) & SDL_WINDOW_INPUT_FOCUS) &&
				!(SDL_GetWindowFlags(sdl_window) & SDL_WINDOW_MINIMIZED)) {
				/* Also allow escape from a grabbed windowed/borderless window. */
#ifdef _WIN32
				session_minimize_pending = true;
#endif
				continue;
			}
			/* Non-raw capture is sampled and recentered once per pump below. */
			if (event.type == SDL_EVENT_MOUSE_MOTION && coordinator_applied_input.grab && !coordinator_applied_input.raw)
				continue;
			if (CL_SessionsForwardInput(&event))
				continue;
		}
		if (CL_SessionIsWorker()) {
			if ((event.type < SDL_EVENT_WINDOW_FIRST || event.type > SDL_EVENT_WINDOW_LAST) || (event.type != SDL_EVENT_WINDOW_RESIZED &&
				event.type != SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED))
				continue;
		}
		if (!CL_SessionIsActive() && (event.type < SDL_EVENT_WINDOW_FIRST || event.type > SDL_EVENT_WINDOW_LAST) && event.type != SDL_EVENT_QUIT &&
			!(CL_SessionIsCoordinator() && event.type == SDL_EVENT_DROP_FILE)) {
			continue;
		}
		switch (event.type) {
		case SDL_EVENT_QUIT:
			if (!CL_SessionRequestQuit(true))
				Host_Quit();
			break;
		case SDL_EVENT_WINDOW_MINIMIZED:
		case SDL_EVENT_WINDOW_FOCUS_LOST:
		case SDL_EVENT_WINDOW_FOCUS_GAINED:
		case SDL_EVENT_WINDOW_RESTORED:
		case SDL_EVENT_WINDOW_MOVED:
		case SDL_EVENT_WINDOW_RESIZED:
		case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
		case SDL_EVENT_WINDOW_MOUSE_ENTER:
		case SDL_EVENT_WINDOW_MOUSE_LEAVE:
			window_event(&event);
			break;
		case SDL_EVENT_KEY_DOWN: case SDL_EVENT_KEY_UP: case SDL_EVENT_TEXT_INPUT: case SDL_EVENT_TEXT_EDITING:
		case SDL_EVENT_MOUSE_MOTION: case SDL_EVENT_MOUSE_BUTTON_DOWN: case SDL_EVENT_MOUSE_BUTTON_UP: case SDL_EVENT_MOUSE_WHEEL:
			HandleInputEvent(event);
			break;
		case SDL_EVENT_DROP_FILE: {
			CL_SessionDropFile(event.drop.data);
			break;
		}
		}
	}

#ifdef __linux__
	if (unblock_keyboard_input) {
		block_keyboard_input = unblock_keyboard_input = false;
	}
#endif

	if (CL_SessionIsWorker())
		return;
#ifdef _WIN32
	/* Finish native focus callbacks before changing fullscreen presentation. */
	if (session_minimize_pending) {
		session_minimize_pending = false;
		if (sdl_window && !(SDL_GetWindowFlags(sdl_window) & SDL_WINDOW_MINIMIZED))
			VID_Minimize();
	}
#endif
	if (track_movement_through_state) {
		float factor = (IN_MouseTrackingRequired() ? cursor_sensitivity.value : 1);
		float pos_x, pos_y;

		SDL_GetMouseState(&pos_x, &pos_y);

		mx = pos_x - old_x;
		my = pos_y - old_y;

		cursor_x = min(max(0, cursor_x + mx * factor * density), VID_RenderWidth2D());
		cursor_y = min(max(0, cursor_y + my * factor * density), VID_RenderHeight2D());

		IN_SnapMouseBackToCentre();
	}
}

/*****************************************************************************/

void VID_SoftRestart(void)
{
	// Release cached menu textures before their engine slots can be reused.
	MUI_FlushTextures();
	R_Shutdown(r_shutdown_reload);
	QMB_ShutdownParticles();
}

static void VID_DestroySDLWindow(SDL_Window *window)
{
#ifdef _WIN32
	if (CL_SessionIsWorker()) {
		Session_WinDestroyWindow(window);
		return;
	}
#endif
	SDL_DestroyWindow(window);
}

void VID_Shutdown(qbool restart)
{
	int i;
#ifdef _WIN32
	session_minimize_pending = false;
#endif
	// the menus own GL objects and textures, release them while the context still exists
	M_ImGui_VidReady(false);
	MenuUI_VidShutdown();

	IN_DeactivateMouse();

#if defined(__linux__) && defined(EZ_SDL_X11_SESSIONS)
	session_swap_control_checked = false;
	session_swap_msc = NULL;
#endif

	if (sdl_window && !CL_SessionIsWorker())
		SDL_StopTextInput(sdl_window);
	for (i = 0; i < SDL_SYSTEM_CURSOR_COUNT; ++i) {
		if (coordinator_cursors[i])
			SDL_DestroyCursor(coordinator_cursors[i]);
		coordinator_cursors[i] = NULL;
	}

	/* A detached worker can quit before it receives its replacement window. */
	if (sdl_context)
		R_Shutdown(restart ? r_shutdown_restart : r_shutdown_full);

	if (sdl_context) {
		SDL_GL_DestroyContext(sdl_context);
		sdl_context = NULL;
	}

	if (sdl_window) {
		CL_SessionsDetachWindow();
		VID_DestroySDLWindow(sdl_window);
		sdl_window = NULL;
	}

	if (SDL_WasInit(SDL_INIT_VIDEO) != 0) {
		SDL_QuitSubSystem(SDL_INIT_VIDEO);
	}

	memset(&glConfig, 0, sizeof(glConfig));

	Q_free(modelist);
	modelist_count = 0;
	vid_initialized = false;

	if (!restart && !CL_SessionIsCoordinator()) {
		QMB_ShutdownParticles();
	}
}

static void VID_SDL_SetHints(void)
{
	// Render 1:1 to physical pixels under fractional Wayland scaling instead of being scaled by the compositor
	SDL_SetHint(SDL_HINT_VIDEO_WAYLAND_SCALE_TO_DISPLAY, "1");
#ifdef _WIN32
	// The console and menu consume committed text; the native IME must show
	// composition and candidates, as SDL_HINT_IME_SHOW_UI did with SDL2.
	SDL_SetHint(SDL_HINT_IME_IMPLEMENTED_UI, "");
#endif
}

void VID_SDL_InitSubSystem(void)
{
	VID_SDL_SetHints();

	if (SDL_WasInit(SDL_INIT_VIDEO) == 0) {
		if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) {
			Sys_Error("Couldn't initialize SDL video: %s\n", SDL_GetError());
		}
	}
}

// This is called during video initialisation & vid_restart, but not vid_reload
// Do not include any cvars here that should take effect without full restart
static void VID_RegisterLatchCvars(void)
{
	int i;
	Cvar_SetCurrentGroup(CVAR_GROUP_VIDEO);

	for (i = 0; i < SESSION_WINDOW_SETTINGS && session_window_vars[i]; ++i) {
		if (session_window_vars[i]->flags & CVAR_LATCH)
			Cvar_Register(session_window_vars[i]);
	}
	Cvar_Register(&vid_grab_keyboard);
#ifdef EZ_MULTIPLE_RENDERERS
	Cvar_Register(&vid_renderer);
#endif
	Cvar_Register(&vid_gl_core_profile);
	Cvar_Register(&vid_framebuffer);
	Cvar_Register(&vid_software_palette);
	Cvar_Register(&vid_framebuffer_depthformat);
	Cvar_Register(&gl_reverse_z);
	Cvar_Register(&vid_framebuffer_hdr);

	Cvar_ResetCurrentGroup();
}

void VID_RegisterCvars(void)
{
	Cvar_SetCurrentGroup(CVAR_GROUP_VIDEO);

	Cvar_Register(&vid_vsync_lag_fix);
	Cvar_Register(&vid_vsync_lag_tweak);
	Cvar_Register(&r_win_save_pos);
	Cvar_Register(&r_win_save_size);
	Cvar_Register(&r_swapInterval);
	Cvar_Register(&r_verbose);
	Cvar_Register(&vid_xpos);
	Cvar_Register(&vid_ypos);
	Cvar_Register(&r_conwidth);
	Cvar_Register(&r_conheight);
	Cvar_Register(&r_conscale);
	Cvar_Register(&vid_flashonactivity);
	Cvar_Register(&r_showextensions);
	Cvar_Register(&vid_win_displayNumber);
#ifdef __linux__
	Cvar_Register(&in_ignore_unfocused_keyb);
#endif

	Cvar_Register(&vid_framebuffer_blit);
	Cvar_Register(&vid_framebuffer_width);
	Cvar_Register(&vid_framebuffer_height);
	Cvar_Register(&vid_framebuffer_scale);
	Cvar_Register(&vid_framebuffer_hdr_tonemap);
	Cvar_Register(&vid_framebuffer_smooth);
	Cvar_Register(&vid_framebuffer_sshotmode);
	Cvar_Register(&vid_framebuffer_multisample);
	Cvar_Register(&vid_framebuffer_fxaa);

	Cvar_Register(&vid_reload_auto);

	Cvar_ResetCurrentGroup();
}

// Returns valid display number
int VID_DisplayNumber(qbool fullscreen)
{
	int displayNumber = (fullscreen ? vid_displayNumber.value : vid_win_displayNumber.value);
	int count = 0;
	SDL_DisplayID *displays = SDL_GetDisplays(&count);
	SDL_free(displays);

	return max(0, min(count - 1, displayNumber));
}

// Display modes that would be listed the same can't be told apart by the cvars, the first one is kept
static void VID_AddMode(const SDL_DisplayMode *display_mode, qbool high_density)
{
	vid_mode_t mode;
	int i;

	mode.display_mode = *display_mode;
	mode.width = high_density ? VID_DisplayModePixelWidth(display_mode) : display_mode->w;
	mode.height = high_density ? VID_DisplayModePixelHeight(display_mode) : display_mode->h;
	mode.refresh_rate = VID_DisplayModeRefreshRate(display_mode);
	mode.high_density = high_density;

	for (i = 0; i < modelist_count; i++) {
		if (modelist[i].width == mode.width && modelist[i].height == mode.height && modelist[i].refresh_rate == mode.refresh_rate) {
			return;
		}
	}

	modelist[modelist_count++] = mode;
}

static int VID_CompareModes(const void *a, const void *b)
{
	const vid_mode_t *mode1 = (const vid_mode_t *)a;
	const vid_mode_t *mode2 = (const vid_mode_t *)b;

	if (mode1->width != mode2->width) {
		return mode2->width - mode1->width;
	}
	if (mode1->height != mode2->height) {
		return mode2->height - mode1->height;
	}
	return mode2->refresh_rate - mode1->refresh_rate;
}

static void VID_SetupModeList(void)
{
	int i;
	int count = 0;
	SDL_DisplayID display_id = VID_GetDisplayID(VID_DisplayNumber(r_fullscreen.integer == 1));
	SDL_DisplayMode **modes = SDL_GetFullscreenDisplayModes(display_id, &count);

	Q_free(modelist);
	modelist_count = 0;

	if (!modes || count <= 0) {
		Com_Printf("error getting display modes: %s\n", SDL_GetError());
		SDL_free(modes);
		return;
	}

	modelist = Q_calloc(2 * count, sizeof(*modelist));

	for (i = 0; i < count; i++) {
		VID_AddMode(modes[i], true);
	}
	// A high density mode can also be rendered at its size in window coordinates
	for (i = 0; i < count; i++) {
		if (modes[i]->pixel_density > 1.0f) {
			VID_AddMode(modes[i], false);
		}
	}
	SDL_free(modes);

	qsort(modelist, modelist_count, sizeof(*modelist), VID_CompareModes);
}

static void VID_SetupResolution(void)
{
	int display_nbr;

	if (r_fullscreen.integer) {
		display_nbr = VID_DisplayNumber(true);
		if (vid_usedesktopres.integer == 1) {
			const SDL_DisplayMode *display_mode = SDL_GetDesktopDisplayMode(VID_GetDisplayID(display_nbr));
			if (display_mode) {
				glConfig.vidWidth = last_working_width = VID_DisplayModePixelWidth(display_mode);
				glConfig.vidHeight = last_working_height = VID_DisplayModePixelHeight(display_mode);
				glConfig.displayFrequency = last_working_hz = VID_DisplayModeRefreshRate(display_mode);
				last_working_display = display_nbr;
				last_working_values = true;
				Cvar_AutoSetInt(&vid_width, glConfig.vidWidth);
				Cvar_AutoSetInt(&vid_height, glConfig.vidHeight);
				Cvar_AutoSetInt(&r_displayRefresh, VID_DisplayModeRefreshRate(display_mode));
				return;
			} else {
				Com_Printf("warning: failed to get desktop resolution\n");
			}
		}
		/* Note the fall through in case the above fails */

		if (vid_width.integer == 0 || vid_height.integer == 0) {
			/* Try some default if nothing is set and we failed to get desktop res */
			glConfig.vidWidth = 1024;
			glConfig.vidHeight = 768;
			glConfig.displayFrequency = 0;

			Cvar_LatchedSetValue(&vid_width, 1024);
			Cvar_LatchedSetValue(&vid_height, 768);
			Cvar_LatchedSetValue(&r_displayRefresh, 0);

			return;
		}

		/* USER specified resolution */
		glConfig.vidWidth = bound(320, vid_width.integer, vid_width.integer);
		glConfig.vidHeight = bound(200, vid_height.integer, vid_height.integer);
		glConfig.displayFrequency = r_displayRefresh.integer;

	} else { /* Windowed mode */
		if (vid_win_width.integer == 0 || vid_win_height.integer == 0) {
			Cvar_LatchedSetValue(&vid_win_width, 640);
			Cvar_LatchedSetValue(&vid_win_height, 480);
			Cvar_LatchedSetValue(&r_displayRefresh, 0);
		}

		glConfig.vidWidth = bound(320, vid_win_width.integer, vid_win_width.integer);
		glConfig.vidHeight = bound(240, vid_win_height.integer, vid_win_height.integer);
		glConfig.displayFrequency = 0;
	}
}

int VID_GetCurrentModeIndex(void)
{
	int i;

	int best_freq = 0;
	int best_idx = -1;

	for (i = 0; i < modelist_count; i++) {
		if (modelist[i].width == vid_width.integer && modelist[i].height == vid_height.integer) {
			if (modelist[i].refresh_rate == r_displayRefresh.integer) {
				Com_DPrintf("MATCHED: %dx%d hz:%d\n", vid_width.integer, vid_height.integer, modelist[i].refresh_rate);
				return i;
			}

			if (modelist[i].refresh_rate > best_freq) {
				best_freq = modelist[i].refresh_rate;
				best_idx = i;
			}
		}
	}

	/* width/height matched but not hz, using the best available */
	if (best_idx >= 0) {
		Cvar_AutoSetInt(&r_displayRefresh, modelist[best_idx].refresh_rate);
	}

	return best_idx;
}

int VID_GetCurrentRefreshRate(void)
{
	const SDL_DisplayMode *mode;
	SDL_DisplayID display = sdl_window ? SDL_GetDisplayForWindow(sdl_window) : 0;

	if (!display) {
		display = VID_GetDisplayID(VID_DisplayNumber(r_fullscreen.integer != 0));
	}
	mode = SDL_GetCurrentDisplayMode(display);
	if (mode && mode->refresh_rate > 0) {
		return VID_DisplayModeRefreshRate(mode);
	}
	mode = SDL_GetDesktopDisplayMode(display);
	if (mode && mode->refresh_rate > 0) {
		return VID_DisplayModeRefreshRate(mode);
	}
	if (glConfig.displayFrequency > 0) {
		return glConfig.displayFrequency;
	}
	return r_displayRefresh.integer;
}

int VID_GetModeIndexCount(void) {
	return modelist_count;
}

qbool VID_GetModeInfo(int index, int *width, int *height, int *refresh_rate)
{
	if (index < 0 || index >= modelist_count) {
		return false;
	}

	*width = modelist[index].width;
	*height = modelist[index].height;
	*refresh_rate = modelist[index].refresh_rate;

	return true;
}

// SDL3 reports the refresh rate as a float, SDL2 rounded it
int VID_DisplayModeRefreshRate(const SDL_DisplayMode *mode)
{
	return (int)SDL_lroundf(mode->refresh_rate);
}

// Display modes are sized in window coordinates, ezQuake's resolutions are in pixels
int VID_DisplayModePixelWidth(const SDL_DisplayMode *mode)
{
	return (int)SDL_lroundf(mode->w * mode->pixel_density);
}

int VID_DisplayModePixelHeight(const SDL_DisplayMode *mode)
{
	return (int)SDL_lroundf(mode->h * mode->pixel_density);
}

// Pixels per window coordinate on a display, 2 on macOS Retina displays
static float VID_DisplayPixelDensity(int displayNumber)
{
	const SDL_DisplayMode *mode = SDL_GetDesktopDisplayMode(VID_GetDisplayID(displayNumber));

	return (mode && mode->pixel_density > 0 ? mode->pixel_density : 1.0f);
}

static void VID_SDL_GL_SetupWindowAttributes(int options)
{
	SDL_GL_SetAttribute(SDL_GL_MULTISAMPLEBUFFERS, options & VID_MULTISAMPLED ? 1 : 0);
	SDL_GL_SetAttribute(SDL_GL_MULTISAMPLESAMPLES, options & VID_MULTISAMPLED ? bound(2, gl_multisamples.integer, 16) : 0);
	SDL_GL_SetAttribute(SDL_GL_ACCELERATED_VISUAL, options & VID_ACCELERATED ? 1 : 0);
	/* A context-free owner must provide a depth buffer for any engine that
	 * renders directly to the window, regardless of another engine's FBO use. */
	if (vid_framebuffer.integer && !CL_SessionIsCoordinator()) {
		SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 0);
	}
	else {
		SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, options & VID_DEPTHBUFFER24 ? 24 : 16);
	}
	SDL_GL_SetAttribute(SDL_GL_FRAMEBUFFER_SRGB_CAPABLE, options & VID_GAMMACORRECTED ? 1 : 0);
}

static SDL_GLContext VID_SDL_GL_SetupContextAttributes(void)
{
#ifdef EZ_MULTIPLE_RENDERERS
	if (vid_renderer.integer < VID_RENDERER_MIN || vid_renderer.integer > VID_RENDERER_MAX) {
#ifdef RENDERER_OPTION_CLASSIC_OPENGL
		Con_Printf("Invalid vid_renderer value detected, falling back to default.\n");
		Cvar_LatchedSetValue(&vid_renderer, VID_RENDERER_MIN);
#else
		Sys_Error("Invalid vid_renderer value detected");
#endif
	}
#endif

#ifdef RENDERER_OPTION_MODERN_OPENGL
	if (R_UseModernOpenGL()) {
		return GLM_SDL_CreateContext(sdl_window);
	}
#endif
#ifdef RENDERER_OPTION_CLASSIC_OPENGL
	if (R_UseImmediateOpenGL()) {
		return GLC_SDL_CreateContext(sdl_window);
	}
#endif
#ifdef RENDERER_OPTION_VULKAN
	if (R_UseVulkan()) {
		//return VK_SDL_CreateContext(sdl_window);
	}
#endif

	return NULL;
}

static int VID_SetWindowIcon(SDL_Window *sdl_window)
{
#ifdef __APPLE__
	// on OS X the icon is handled by the app bundle
	// it actually is higher resolution than the one here.
	return 0;
#else
	SDL_Surface *icon_surface = SDL_CreateSurfaceFrom(
		ezquake_icon.width, ezquake_icon.height, SDL_PIXELFORMAT_RGBA32,
		(void *)ezquake_icon.pixel_data,
		ezquake_icon.width * ezquake_icon.bytes_per_pixel);

	if (icon_surface) {
		SDL_SetWindowIcon(sdl_window, icon_surface);
		SDL_DestroySurface(icon_surface);
		return 0;
	}

	return -1;
#endif
}

static SDL_Window *VID_SDL_CreateWindowAt(int x, int y, int width, int height, SDL_WindowFlags flags)
{
	SDL_PropertiesID props = SDL_CreateProperties();
	SDL_Window *window;

	SDL_SetStringProperty(props, SDL_PROP_WINDOW_CREATE_TITLE_STRING, WINDOW_CLASS_NAME);
	SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_X_NUMBER, x);
	SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_Y_NUMBER, y);
	SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_WIDTH_NUMBER, width);
	SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_HEIGHT_NUMBER, height);
	SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_FLAGS_NUMBER, flags);
	window = SDL_CreateWindowWithProperties(props);
	SDL_DestroyProperties(props);

	return window;
}

static SDL_Window *VID_SDL_CreateWindow(SDL_WindowFlags flags)
{
	if (CL_SessionIsWorker())
		return CL_SessionCreateWindow();
	if (r_fullscreen.integer == 0) {
		int displayNumber = VID_DisplayNumber(false);
		int xpos = vid_xpos.integer;
		int ypos = vid_ypos.integer;

		float density;

		VID_AbsolutePositionFromRelative(&xpos, &ypos, &displayNumber);
		density = VID_DisplayPixelDensity(displayNumber);

		return VID_SDL_CreateWindowAt(xpos, ypos, (int)(glConfig.vidWidth / density + 0.5f), (int)(glConfig.vidHeight / density + 0.5f), flags);
	}
	else {
		float density = VID_DisplayPixelDensity(VID_DisplayNumber(true));
		int windowWidth = (int)(glConfig.vidWidth / density + 0.5f);
		int windowHeight = (int)(glConfig.vidHeight / density + 0.5f);
		int windowX = SDL_WINDOWPOS_CENTERED;
		int windowY = SDL_WINDOWPOS_CENTERED;
		int displayNumber = VID_DisplayNumber(true);
		SDL_Rect bounds;

		if (SDL_GetDisplayBounds(VID_GetDisplayID(displayNumber), &bounds)) {
			windowX = bounds.x;
			windowY = bounds.y;
			windowWidth = bounds.w;
			windowHeight = bounds.h;
		}
		else {
			Com_Printf("Couldn't determine bounds of display #%d, defaulting to main display\n", displayNumber);
		}

		return VID_SDL_CreateWindowAt(windowX, windowY, windowWidth, windowHeight, flags);
	}
}

static void VID_SetWindowResolution(void)
{
	if (CL_SessionIsWorker())
		return;
	if (r_fullscreen.integer > 0 && vid_usedesktopres.integer != 1) {
		int index = VID_GetCurrentModeIndex();

		if (index < 0) {
			Com_Printf("Couldn't find a matching video mode for the selected values, check video settings!\n");
			if (last_working_values == true) {
				Com_Printf("Using last known working settings: %dx%d@%dHz\n", last_working_width, last_working_height, last_working_hz);
				Cvar_LatchedSetValue(&vid_width, (float)last_working_width);
				Cvar_LatchedSetValue(&vid_height, (float)last_working_height);
				Cvar_LatchedSetValue(&r_displayRefresh, (float)last_working_hz);
				Cvar_LatchedSetValue(&vid_displayNumber, (float)last_working_display);
				Cvar_AutoSetInt(&vid_width, last_working_width);
				Cvar_AutoSetInt(&vid_height, last_working_height);
				Cvar_AutoSetInt(&r_displayRefresh, last_working_hz);
				Cvar_AutoSetInt(&vid_displayNumber, last_working_display);
			}
			else {
				Com_Printf("Using desktop resolution as fallback\n");
				Cvar_LatchedSet(&vid_usedesktopres, "1");
				Cvar_AutoSet(&vid_usedesktopres, "1");
			}
			VID_SetupResolution();
		}
		else {
			if (!SDL_SetWindowFullscreenMode(sdl_window, &modelist[index].display_mode)) {
				Com_Printf("sdl error: %s\n", SDL_GetError());
			}
			else {
				last_working_width = modelist[index].width;
				last_working_height = modelist[index].height;
				last_working_hz = modelist[index].refresh_rate;
				last_working_display = vid_displayNumber.integer;
				last_working_values = true;
			}
		}

		if (!SDL_SetWindowFullscreen(sdl_window, true)) {
			Com_Printf("Failed to change to fullscreen mode\n");
		}
	}

	if (!r_fullscreen.integer) {
		SDL_SetWindowMinimumSize(sdl_window, 320, 240);
	}
}

static qbool VID_ModeIsHighDensity(void)
{
	if (r_fullscreen.integer > 0 && vid_usedesktopres.integer != 1) {
		int index = VID_GetCurrentModeIndex();

		return (index < 0 || modelist[index].high_density);
	}

	return true;
}

static void VID_SDL_Init(void)
{
	SDL_WindowFlags flags;
	
	if (glConfig.initialized == true) {
		return;
	}

	VID_SDL_InitSubSystem();

	// Render at the full pixel resolution of high density displays such as Retina, so frames are
	// shown 1:1. ezQuake's resolutions are in pixels while SDL's window sizes, positions and display
	// modes are in window coordinates, which are only pixels elsewhere (Windows is per-monitor DPI
	// aware, Wayland scales to the display).
	flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_OPENGL | SDL_WINDOW_HIGH_PIXEL_DENSITY;
	if (r_fullscreen.integer > 0) {
		// Desktop fullscreen right away, exclusive modes are applied by VID_SetWindowResolution
		flags |= (vid_usedesktopres.integer == 1 ? SDL_WINDOW_FULLSCREEN : 0);
	}
	else {
		flags |= (vid_win_borderless.integer > 0 ? SDL_WINDOW_BORDERLESS : 0);
	}

	SDL_SetHint(SDL_HINT_VIDEO_MINIMIZE_ON_FOCUS_LOSS,
		CL_SessionIsWorker() ||
		vid_minimize_on_focus_loss.integer == 0 ? "0" : "1");
#ifdef __APPLE__
	SDL_SetHint(SDL_HINT_VIDEO_MAC_FULLSCREEN_SPACES, "0");
#endif
	if (CL_SessionIsWorker()) {
		SDL_SetHintWithPriority(SDL_HINT_MOUSE_AUTO_CAPTURE, "0", SDL_HINT_OVERRIDE);
	}
	if (CL_SessionIsCoordinator() && !strcmp(SDL_GetCurrentVideoDriver(), "windows")) {
#ifdef _WIN32
		const char *minimize_hint = SDL_getenv_unsafe(SDL_HINT_VIDEO_MINIMIZE_ON_FOCUS_LOSS);
		/* Re-read policy on vid_restart before disabling SDL's synchronous path. */
		SDL_SetHintWithPriority(SDL_HINT_VIDEO_MINIMIZE_ON_FOCUS_LOSS,
			minimize_hint ? minimize_hint : (vid_minimize_on_focus_loss.integer ? "1" : "0"), SDL_HINT_OVERRIDE);
		session_minimize_on_focus_loss = SDL_GetHintBoolean(SDL_HINT_VIDEO_MINIMIZE_ON_FOCUS_LOSS, true);
		if (minimize_hint && (!*minimize_hint || !SDL_strcasecmp(minimize_hint, "auto")))
			session_minimize_on_focus_loss = 2;
		/* SDL otherwise minimizes synchronously inside the native focus callback. */
		SDL_SetHintWithPriority(SDL_HINT_VIDEO_MINIMIZE_ON_FOCUS_LOSS, "0", SDL_HINT_OVERRIDE);
#endif
		/* Preserve the user's policy across vid_restart; defer minimizing out
		 * of SDL's low-level Windows keyboard hook. */
		if (!session_alt_tab_initialized) {
			session_alt_tab_enabled = SDL_GetHintBoolean("SDL_ALLOW_ALT_TAB_WHILE_GRABBED", true) == true;
			session_alt_tab_initialized = true;
		}
		SDL_SetHintWithPriority("SDL_ALLOW_ALT_TAB_WHILE_GRABBED", "0", SDL_HINT_OVERRIDE);
	}
#ifdef __APPLE__
	SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0");
#endif

	{
		int i;
		int vid_options[] = {
			// Try to get everything they ask for...
			VID_MULTISAMPLED | VID_ACCELERATED | VID_DEPTHBUFFER24 | VID_GAMMACORRECTED,
			// ... multisampled off
			VID_ACCELERATED | VID_DEPTHBUFFER24 | VID_GAMMACORRECTED,
			// ... give up on gamma corrected
			VID_MULTISAMPLED | VID_ACCELERATED | VID_DEPTHBUFFER24,
			VID_ACCELERATED | VID_DEPTHBUFFER24,
			// 
			VID_ACCELERATED | VID_DEPTHBUFFER24 | VID_GAMMACORRECTED,
			VID_ACCELERATED | VID_GAMMACORRECTED,
			VID_ACCELERATED,
			// Un-accelerated and at this point we're desperate
			VID_DEPTHBUFFER24,
			VID_GAMMACORRECTED,
			0
		};

		while (true) {
			for (i = 0, sdl_window = NULL; sdl_window == NULL && i < sizeof(vid_options) / sizeof(vid_options[0]); ++i) {
				if ((vid_options[i] & VID_MULTISAMPLED) && gl_multisamples.integer <= 0) {
					continue;
				}
				if ((vid_options[i] & VID_DEPTHBUFFER24) && !r_24bit_depth.integer) {
					continue;
				}
				if ((vid_options[i] & VID_ACCELERATED) && COM_CheckParm(cmdline_param_client_unaccelerated_visuals)) {
					continue;
				}
				if ((vid_options[i] & VID_GAMMACORRECTED) && vid_gammacorrection.integer == 0) {
					continue;
				}
				if (!(vid_options[i] & VID_GAMMACORRECTED) && vid_gammacorrection.integer == 2) {
					continue;
				}

				sdl_window = NULL;
				VID_SDL_GL_SetupWindowAttributes(vid_options[i]);
				VID_SetupModeList();
				VID_SetupResolution();
				sdl_window = VID_SDL_CreateWindow(VID_ModeIsHighDensity() ? flags : (flags & ~SDL_WINDOW_HIGH_PIXEL_DENSITY));

				if (sdl_window) {
					if (!r_fullscreen.integer) {
						// The window was sized in window coordinates, take the pixels it got
						SDL_GetWindowSizeInPixels(sdl_window, &glConfig.vidWidth, &glConfig.vidHeight);
					}

					VID_SetWindowResolution();
					/* The coordinator owns a GL-capable drawable, but no context
					 * or renderer. Every playable engine creates its own context. */
					if (CL_SessionIsCoordinator())
						break;

					// Try to create context and see what we get
					sdl_context = VID_SDL_GL_SetupContextAttributes();

					if (!sdl_context) {
						VID_DestroySDLWindow(sdl_window);
						sdl_window = NULL;
					}
					else {
						break;
					}
				}
			}

#if defined(RENDERER_OPTION_CLASSIC_OPENGL) && defined(EZ_MULTIPLE_RENDERERS)
			// FIXME: Implement falling back from Vulkan too
			if (!sdl_window && !R_UseImmediateOpenGL()) {
				Con_Printf("&cf00Error&r: failed to create rendering context, trying classic OpenGL...\n");

				Cvar_LatchedSetValue(&vid_renderer, 0);
				continue;
			}
#endif

			break;
		}

		if (!sdl_window) {
			Sys_Error("Failed to create SDL window/context: %s\n", SDL_GetError());
		}

		// Alert user if our mode doesn't match what they requested
		if (!(vid_options[i] & VID_MULTISAMPLED) && gl_multisamples.integer > 0) {
			Cvar_AutoSetInt(&gl_multisamples, 0);
			Com_Printf("WARNING: MSAA request failed - disabled\n");
		}

		if (!(vid_options[i] & VID_DEPTHBUFFER24) && r_24bit_depth.integer) {
			Cvar_AutoSetInt(&r_24bit_depth, 0);
			Com_Printf("WARNING: 24-bit depth buffer request failed\n");
		}

		if (!(vid_options[i] & VID_ACCELERATED) && !COM_CheckParm(cmdline_param_client_unaccelerated_visuals)) {
			Com_Printf("WARNING: Using unaccelerated graphics\n");
		}

		if (vid_gammacorrection.integer && !(vid_options[i] & VID_GAMMACORRECTED)) {
			Com_Printf("WARNING: Not able to apply gamma-correction\n");
			Cvar_LatchedSetValue(&vid_gammacorrection, 0);
		}
	}

	if (!CL_SessionIsWorker() && VID_SetWindowIcon(sdl_window) < 0) {
		Com_Printf("Failed to set window icon");
	}

	if (!CL_SessionIsWorker()) {
		// Console input: plain text, no capitalization or autocorrection by the input method
		SDL_PropertiesID props = SDL_CreateProperties();

		SDL_SetNumberProperty(props, SDL_PROP_TEXTINPUT_TYPE_NUMBER, SDL_TEXTINPUT_TYPE_TEXT);
		SDL_SetNumberProperty(props, SDL_PROP_TEXTINPUT_CAPITALIZATION_NUMBER, SDL_CAPITALIZE_NONE);
		SDL_SetBooleanProperty(props, SDL_PROP_TEXTINPUT_AUTOCORRECT_BOOLEAN, false);
		SDL_StartTextInputWithProperties(sdl_window, props);
		SDL_DestroyProperties(props);
	}

	r_swapInterval.modified = true;

	if (!CL_SessionIsCoordinator())
		R_Initialise();

	if (!CL_SessionIsCoordinator() && !M_ClassicMenus()) {
		MenuUI_VidInit(sdl_window, sdl_context, glConfig.majorVersion, CL_SessionIsWorker());
		M_ImGui_VidReady(true);
	}

	//always get/set refresh rate
	{
		int display_nbr = VID_DisplayNumber(true);
		const SDL_DisplayMode *display_mode = SDL_GetDesktopDisplayMode(VID_GetDisplayID(display_nbr));
		if (display_mode) {
			Cvar_AutoSetInt(&r_displayRefresh, VID_DisplayModeRefreshRate(display_mode));
		}
	}

	glConfig.initialized = true;
	if (CL_SessionIsWorker())
		SDL_GetWindowSizeInPixels(sdl_window, &glConfig.vidWidth, &glConfig.vidHeight);
	CL_SessionsAttachWindow(sdl_window);
	if (CL_SessionIsCoordinator()) {
		coordinator_input_applied = false;
		VID_SessionInputSettings(NULL);
	}
}

static void VID_SwapBuffersPlatform(void)
{
#ifdef _WIN32
	if (CL_SessionIsWorker()) {
		Session_WinSwapBuffers();
		return;
	}
#endif
#if defined(__linux__) && defined(EZ_SDL_X11_SESSIONS)
	if (r_swapInterval.integer == 1 && CL_SessionIsWorker()) {
		if (!session_swap_control_checked) {
			const char *(*query_extensions)(Display *, int);
			void *(*current_context)(void);
			const char *extensions, *extension;
			const char *name = "GLX_OML_sync_control";
			session_swap_control_checked = true;
			SDL_PropertiesID props = SDL_GetWindowProperties(sdl_window);
			session_swap_display = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_X11_DISPLAY_POINTER, NULL);
			session_swap_window = SDL_GetNumberProperty(props, SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0);
			query_extensions = (const char *(*)(Display *, int))SDL_GL_GetProcAddress("glXQueryExtensionsString");
			current_context = (void *(*)(void))SDL_GL_GetProcAddress("glXGetCurrentContext");
			if (query_extensions && current_context && current_context() &&
				session_swap_display && session_swap_window) {
				extensions = query_extensions(session_swap_display, DefaultScreen(session_swap_display));
				extension = extensions ? strstr(extensions, name) : NULL;
				if (extension && (extension == extensions || extension[-1] == ' ') &&
					(extension[strlen(name)] == ' ' || extension[strlen(name)] == '\0'))
					session_swap_msc = (int64_t (*)(Display *, unsigned long, int64_t, int64_t, int64_t))SDL_GL_GetProcAddress("glXSwapBuffersMscOML");
			}
		}
		if (session_swap_msc) {
			/* Mesa's implicit VSync target uses sent-minus-completed swap counts.
			 * Present completion events on this shared X window also come from
			 * other engines, whose serials can rewind that per-process counter.
			 * A resumed engine can then wait thousands of refreshes for a frame.
			 * Explicit MSC scheduling (divisor 1) targets the next refresh without
			 * deriving a deadline from those independent serial numbers. OML does
			 * not implicitly flush rendering commands, so flush them ourselves. */
			glFlush();
			if (session_swap_msc(session_swap_display, session_swap_window, 0, 1, 0) >= 0)
				return;
			Con_Printf("Session refresh scheduling failed; using SDL buffer swaps.\n");
			session_swap_msc = NULL;
		}
	}
#endif
	SDL_GL_SwapWindow(sdl_window);
}

void VID_SessionRelease(void)
{
	/* Release logical input before waiting for the renderer. Only the owner
	 * ever releases native capture. */
	VID_SessionInputState(false, CL_SessionWindowIsMinimized(), true, 0);
	glFinish();
}

void VID_SessionActivate(void)
{
	/* Discard the render window's native events before accepting owner input. */
	HandleEvents();
	session_mouse_x = session_mouse_y = 0;
	scr_skipupdate = 0;
	r_swapInterval.modified = true;
}

// Measure every presentation, including native session swaps that return early.
static void VID_SwapBuffers(void)
{
	double time_before_swap;

	time_before_swap = Sys_DoubleTime();

	VID_SwapBuffersPlatform();

	vid_last_swap_time = Sys_DoubleTime();
	vid_vsync_lag = vid_last_swap_time - time_before_swap;
}

void R_BeginRendering(int *x, int *y, int *width, int *height)
{

	*x = *y = 0;
	*width = glConfig.vidWidth;
	*height = glConfig.vidHeight;

	if (renderer.IsFramebufferEnabled3D()) {
		int scaled_width = VID_ScaledWidth3D();
		int scaled_height = VID_ScaledHeight3D();

		if (scaled_width && scaled_height) {
			*width = scaled_width;
			*height = scaled_height;
		}
	}

	if (cls.state != ca_active) {
		renderer.ClearRenderingSurface(true);
	}
}

void R_EndRendering(void)
{
	if (CL_SessionIsActive() && r_swapInterval.modified) {
		if (r_swapInterval.integer == 0) {
			if (!SDL_GL_SetSwapInterval(0)) {
				Con_Printf("vsync: Failed to disable vsync...\n");
			}
            // MacOS vsync fix
            #ifdef __APPLE__
            GLint                       sync = 0;
            CGLContextObj               ctx = CGLGetCurrentContext();
            CGLSetParameter(ctx, kCGLCPSwapInterval, &sync);
            #endif
		} else if (r_swapInterval.integer == -1) {
			if (!SDL_GL_SetSwapInterval(-1)) {
				Con_Printf("vsync: Failed to enable late swap tearing (vid_vsync -1), setting vid_vsync 1 instead...\n");
				Cvar_SetValueByName("vid_vsync", 1);
			}
		}

		if (r_swapInterval.integer == 1) {
			if (!SDL_GL_SetSwapInterval(1)) {
				Con_Printf("vsync: Failed to enable vsync...\n");
			}
		}

		r_swapInterval.modified = false;
    }

	if (CL_SessionIsActive() && (!scr_skipupdate || block_drawing)) {
		VID_SwapBuffers();
	}

	buffers.EndFrame();
}

void VID_SetCaption (char *text)
{
	if (CL_SessionSetCaption(text))
		return;
	if (!sdl_window) {
		return;
	}

	SDL_SetWindowTitle(sdl_window, text);
}

void VID_NotifyActivity(void)
{
	if (!sdl_window || ActiveApp || !vid_flashonactivity.value) {
		return;
	}

	SDL_FlashWindow(sdl_window, SDL_FLASH_BRIEFLY);
}

void VID_Minimize (void)
{
	if (CL_SessionRequestWindowAction(false))
		return;
	if (!sdl_window) {
		return;
	}

	if (CL_SessionIsCoordinator()) {
		/* Release native capture before entering the shared window's focus
		 * transition. Keep the requested settings for the next activation. */
		SDL_SetWindowKeyboardGrab(sdl_window, false);
		SDL_SetWindowMouseGrab(sdl_window, false);
		SDL_SetWindowRelativeMouseMode(sdl_window, false);
		SDL_CaptureMouse(false);
#if defined(_WIN32) && !defined(WITHOUT_WINKEYHOOK)
		Sys_SessionInputPolicy(0, CL_SessionWindowIsFullscreen(), false);
#endif
		coordinator_input_applied = false;
	}
	SDL_MinimizeWindow(sdl_window);
}

void VID_Restore (void)
{
	if (CL_SessionRequestWindowAction(true))
		return;
	if (!sdl_window || SDL_GetKeyboardFocus() == sdl_window) {
		return;
	}

	// On Windows, SDL_RestoreWindow leaves a minimized fullscreen window as it is, and a
	// background program is refused focus. Forced, SDL_RaiseWindow restores and focuses it.
	SDL_SetHint(SDL_HINT_FORCE_RAISEWINDOW, "1");
	SDL_RestoreWindow(sdl_window);
	SDL_RaiseWindow(sdl_window);
}

static void VID_ParseCmdLine(void)
{
	int i, w = 0, h = 0, display = 0;

	if (COM_CheckParm(cmdline_param_client_windowedmode) || COM_CheckParm(cmdline_param_client_startwindowed)) {
		Cvar_LatchedSetValue(&r_fullscreen, 0);
	}

	if ((i = COM_CheckParm(cmdline_param_client_video_frequency)) && i + 1 < COM_Argc()) {
		Cvar_LatchedSetValue(&r_displayRefresh, Q_atoi(COM_Argv(i + 1)));
	}

	if ((i = COM_CheckParm(cmdline_param_client_video_bpp)) && i + 1 < COM_Argc()) {
		Cvar_LatchedSetValue(&r_colorbits, Q_atoi(COM_Argv(i + 1)));
	}

	if (COM_CheckParm(cmdline_param_client_video_nodesktopres)) {
		Cvar_LatchedSetValue(&vid_usedesktopres, 0);
	}

	w = ((i = COM_CheckParm(cmdline_param_client_video_width))  && i + 1 < COM_Argc()) ? Q_atoi(COM_Argv(i + 1)) : 0;
	h = ((i = COM_CheckParm(cmdline_param_client_video_height)) && i + 1 < COM_Argc()) ? Q_atoi(COM_Argv(i + 1)) : 0;

	display = ((i = COM_CheckParm(cmdline_param_client_video_displaynumber)) && i + 1 < COM_Argc()) ? Q_atoi(COM_Argv(i + 1)) : 0;
	if (i) {
		if (COM_CheckParm(cmdline_param_client_windowedmode)) {
			Cvar_LatchedSetValue(&vid_win_displayNumber, display);
		} else {
			Cvar_LatchedSetValue(&vid_displayNumber, display);
		}
	}

	if (w && h) {
		if (COM_CheckParm(cmdline_param_client_windowedmode)) {
			Cvar_LatchedSetValue(&vid_win_width,  w);
			Cvar_LatchedSetValue(&vid_win_height, h);
		}
		else {
			Cvar_LatchedSetValue(&vid_width, w);
			Cvar_LatchedSetValue(&vid_height, h);
		}
	} // else if (w || h) { Sys_Error("Must specify both -width and -height\n"); }

	if ((i = COM_CheckParm(cmdline_param_client_video_conwidth)) && i + 1 < COM_Argc()) {
		Cvar_SetIgnoreCallback(&r_conwidth, COM_Argv(i + 1));
	}

	if ((i = COM_CheckParm(cmdline_param_client_video_conheight)) && i + 1 < COM_Argc()) {
		Cvar_SetIgnoreCallback(&r_conheight, COM_Argv(i + 1));
	}

#if defined(EZ_MULTIPLE_RENDERERS) && defined(RENDERER_OPTION_MODERN_OPENGL)
	if (COM_CheckParm(cmdline_param_client_video_glsl_renderer)) {
		Cvar_LatchedSetValue(&vid_renderer, 1);
	}
#endif
}

void GFX_Init(void);
void ReloadPaletteAndColormap(void);

static void VID_Startup(void)
{
	qbool old_con_suppress = con_suppress;

	// force models to reload (just flush, no actual loading code here)
	Cache_Flush();

	// shut up warnings during GFX_Init();
	con_suppress = !developer.integer;
	// reload 2D textures, particles textures, some other textures and gfx.wad
	GFX_Init();

	// reload skins
	Skin_Skins_f();

	con_suppress = old_con_suppress;

	// we need done something like for map reloading, for example reload textures for brush models
	R_NewMap(true);
	CL_SpraysRefreshRendererTextures();

	// window may be re-created, so caption need to be forced to update
	CL_UpdateCaption(true);

	// last chance
	CachePics_AtlasFrame();
	// compile all programs
	R_ProgramCompileAll();

	Cvar_ClearAllModifiedFlags(CVAR_RELOAD_GFX);

	// Common tail of vid_restart and vid_reload.
	CSQC_Client_RendererRestarted(R_RendererDescription());
	MenuQC_RendererRestarted(R_RendererDescription());
}

void VID_ReloadCvarChanged(cvar_t* var)
{
	if (!vid_reload_auto.integer) {
		Con_Printf("%s needs %s to immediately take effect.\n", var->name, CVAR_RELOAD_GFX_COMMAND);
	}
	else {
		vid_reload_pending = true;
	}
}

static void VID_Reload_f(void)
{
	if (!host_initialized) { // sanity
		Com_Printf("Can't do %s yet\n", Cmd_Argv(0));
		return;
	}

	VID_SoftRestart();
	ReloadPaletteAndColormap();
	VID_Startup();
	vid_reload_pending = false;
}

void VID_ReloadCheck(void)
{
	if (vid_reload_pending && host_initialized) {
		VID_Reload_f();
	}
}

void VID_SessionRestart(const session_video_settings_t *settings, qbool apply_pending)
{
	struct saved_latch { cvar_t *var; char *value; } *saved = NULL;
	cvar_t *var;
	int i, count = 0;
	if (CL_SessionIsCoordinator()) {
		VID_Shutdown(true);
		VID_SessionSyncWindowSettings(settings);
		VID_SDL_Init();
		vid_initialized = true;
		return;
	}
	/* A shared-window rebuild is not permission to apply another session's
	 * pending renderer changes. Keep those latches through reinitialization. */
	if (!apply_pending) {
		for (var = Cvar_Next(NULL); var; var = Cvar_Next(var))
			if ((var->flags & CVAR_LATCH_GFX) && var->latchedString)
				++count;
		if (count)
			saved = Q_malloc(count * sizeof(*saved));
		for (var = Cvar_Next(NULL), i = 0; var; var = Cvar_Next(var)) {
			if ((var->flags & CVAR_LATCH_GFX) && var->latchedString) {
				saved[i].var = var;
				saved[i++].value = var->latchedString;
				var->latchedString = NULL;
			}
		}
	}
	/* Workers have already torn down graphics before acknowledging DETACHED. */
	if (vid_initialized)
		VID_Shutdown(true);
	VID_ApplySessionWindowSettings(settings, false);
	ReloadPaletteAndColormap();
	Key_ClearStates();
	CL_ClearSessionInput();
	VID_Init(host_basepal);
	VID_Startup();
	for (i = 0; i < count; ++i) {
		Q_free(saved[i].var->latchedString);
		saved[i].var->latchedString = saved[i].value;
	}
	Q_free(saved);
}

static void VID_Restart_f(void)
{
	if (CL_SessionIsWorker() && host_initialized && !host_everything_loaded) {
		CL_SessionRestartVideo();
		return;
	}
	if (!CL_SessionIsActive()) {
		Con_Printf("Select this session before restarting its renderer.\n");
		return;
	}
	if (!host_initialized) { // sanity
		Com_Printf("Can't do %s yet\n", Cmd_Argv(0));
		return;
	}

	if (CL_SessionRestartVideo())
		return;
	VID_Shutdown(true);

	ReloadPaletteAndColormap();

	// keys can get stuck because SDL2 doesn't send keyup event when the video system is down
	Key_ClearStates();
	CL_ClearSessionInput();

	VID_Init(host_basepal);

	VID_Startup();
}

static void VID_DisplayList_f(void)
{
	int count = 0;
	int i;
	SDL_DisplayID *displays = SDL_GetDisplays(&count);

	for (i = 0; i < count; i++) {
		const char *displayname = SDL_GetDisplayName(displays[i]);
		if (displayname == NULL) {
			displayname = "Unknown";
		}
		Com_Printf("%d: %s\n", i, displayname);
	}
	SDL_free(displays);
}

static void VID_ModeList_f(void)
{
	int i = 0;

	if (modelist == NULL || modelist_count <= 0) {
		Com_Printf("error: no modes available\n");
		return;
	}
	
	for (; i < modelist_count; i++) {
		Com_Printf("%dx%d@%dHz\n", modelist[i].width, modelist[i].height, modelist[i].refresh_rate);
	}
}

void VID_RegisterCommands(void) 
{
	if (!host_initialized) {
		Cmd_AddCommand("vid_gfxinfo", VID_GfxInfo_f);
		Cmd_AddCommand("vid_restart", VID_Restart_f);
		Cmd_AddCommand(CVAR_RELOAD_GFX_COMMAND, VID_Reload_f);
		Cmd_AddCommand("vid_displaylist", VID_DisplayList_f);
		Cmd_AddCommand("vid_modelist", VID_ModeList_f);
		Cmd_AddLegacyCommand("vid_framebuffer_palette", vid_software_palette.name);
	}
}

static void VID_UpdateConRes(void)
{
	qbool set_width = false;
	qbool set_height = false;

	int vidWidth = glConfig.vidWidth;
	int vidHeight = glConfig.vidHeight;

	int effective_width = vid_framebuffer.integer == 1 ? VID_ScaledWidth3D() : 0;
	int effective_height = vid_framebuffer.integer == 1 ? VID_ScaledHeight3D() : 0;

	if (effective_width && effective_height) {
		vidWidth = effective_width;
		vidHeight = effective_height;

		Cvar_AutoSetInt(&vid_framebuffer_width, effective_width);
		Cvar_AutoSetInt(&vid_framebuffer_height, effective_height);
	}
	else {
		Cvar_AutoReset(&vid_framebuffer_width);
		Cvar_AutoReset(&vid_framebuffer_height);
	}

	// Default
	if (r_conwidth.integer == 0 && r_conheight.integer == 0) {
		vid.width = vid.conwidth = bound(320, (int)(vidWidth  / r_conscale.value), vidWidth);
		vid.height = vid.conheight = bound(200, (int)(vidHeight / r_conscale.value), vidHeight);

		set_width = set_height = true;
	}
	else if (r_conwidth.integer == 0) {
		double ar_w = (double)vidWidth/(double)vidHeight;

		vid.height = vid.conheight = bound(200, r_conheight.integer, vidHeight);
		vid.width = vid.conwidth = bound(320, (int)(r_conheight.integer*ar_w + 0.5), vidWidth);

		set_width = true;
	}
	else if (r_conheight.integer == 0) {
		double ar_h = (double)vidHeight/(double)vidWidth;

		vid.height = vid.conheight = bound(200, (int)(r_conwidth.integer*ar_h + 0.5), vidHeight);
		vid.width = vid.conwidth = bound(320, r_conwidth.integer, vidWidth);

		set_height = true;
	}
	else {
		// User specified, use that but check boundaries
		vid.width = vid.conwidth = bound(320, r_conwidth.integer,  vidWidth);
		vid.height = vid.conheight = bound(200, r_conheight.integer, vidHeight);

		Cvar_SetValue(&r_conwidth, vid.conwidth);
		Cvar_SetValue(&r_conheight, vid.conheight);
	}

	if (set_width) {
		Cvar_AutoSetInt(&r_conwidth, vid.conwidth);
	}
	if (set_height) {
		Cvar_AutoSetInt(&r_conheight, vid.conheight);
	}

	vid.aspect = (double) vidWidth / (double) vidHeight;

	vid.numpages = 2; // ??
	Draw_AdjustConback();
	vid.recalc_refdef = 1;
	Con_CheckResize();
}

void GL_FramebufferSetFiltering(qbool linear);

static void framebuffer_smooth_changed_callback(cvar_t* var, char* string, qbool* cancel)
{
	if (string[0] == '\0' || string[1] != '\0' || !(string[0] == '0' || string[0] == '1')) {
		Com_Printf("Value of %s must be 0 or 1\n", var->name);
		*cancel = true;
		return;
	}

	GL_FramebufferSetFiltering(string[0] == '1');
}

static void conres_changed_callback(cvar_t *var, char *string, qbool *cancel)
{
	/* Cvar_SetValue won't trigger a recursive callback since we're in the callback,
	 * but it's required to set the values here first to make them apply, and then cancel
	 * set to true will force the caller to return immediatly when this callback returns...
	 */
	if (var == &r_conwidth) {
		Cvar_SetValue(&r_conwidth, Q_atoi(string));
	}
	else if (var == &r_conheight) {
		Cvar_SetValue(&r_conheight, Q_atoi(string));
	}
	else if (var == &r_conscale) {
		Cvar_SetValue(&r_conscale, Q_atof(string));
	}
	else if (var == &vid_framebuffer) {
		Cvar_SetValue(&vid_framebuffer, Q_atof(string));
	}
	else if (var == &vid_framebuffer_width) {
		Cvar_SetValue(&vid_framebuffer_width, Q_atof(string));
	}
	else if (var == &vid_framebuffer_height) {
		Cvar_SetValue(&vid_framebuffer_height, Q_atof(string));
	}
	else if (var == &vid_framebuffer_scale) {
		Cvar_SetValue(&vid_framebuffer_scale, Q_atof(string));
	}
	else {
		Com_Printf("Called with unknown variable: %s\n", var->name ? var->name : "unknown");
	}

	VID_UpdateConRes();
	*cancel = true;
}

void VID_Init(unsigned char *palette)
{
	vid.colormap = host_colormap;

	Check_Gamma(palette);
	VID_SetPalette(palette);

	VID_RegisterLatchCvars();

	if (!host_initialized) {
		VID_RegisterCvars();
		VID_RegisterCommands();
		VID_ParseCmdLine();
	}

	VID_SDL_Init();

	// print info
	if (!host_initialized || r_verbose.integer) {
		VID_GfxInfo_f();
	}

	VID_UpdateConRes();

	vid_initialized = true;
}

void VID_CoordinatorInit(void)
{
	VID_RegisterLatchCvars();
	VID_RegisterCvars();
	VID_ParseCmdLine();
	SDL_SetHint(SDL_HINT_APP_NAME, "ezQuake");
	VID_SDL_Init();
	vid_initialized = true;
}

void VID_CoordinatorFrame(void)
{
	/* Only workers execute bindings/gameplay; the owner handles native input. */
	VID_ApplySessionInputSettings();
	HandleEvents();
	VID_ApplySessionInputSettings();
	if (coordinator_applied_input.grab && !coordinator_applied_input.raw) {
		SDL_Event event;
		float x, y;
		int width, height;
		SDL_GetWindowSize(sdl_window, &width, &height);
		SDL_GetMouseState(&x, &y);
		if (x != width / 2 || y != height / 2) {
			memset(&event, 0, sizeof(event));
			event.type = SDL_EVENT_MOUSE_MOTION;
			event.motion.xrel = x - width / 2;
			event.motion.yrel = y - height / 2;
			CL_SessionsForwardInput(&event);
			SDL_WarpMouseInWindow(sdl_window, width / 2, height / 2);
		}
	}
	SDL_GetRelativeMouseState(NULL, NULL);
}

int VID_ScaledWidth3D(void)
{
	if (vid_framebuffer_scale.value > 0) {
		return glConfig.vidWidth / max(vid_framebuffer_scale.value, 0.25);
	}
	else if (vid_framebuffer_width.integer > 0) {
		return max(vid_framebuffer_width.integer, 320);
	}
	return glConfig.vidWidth;
}

int VID_ScaledHeight3D(void)
{
	if (vid_framebuffer_scale.value > 0) {
		return glConfig.vidHeight / max(vid_framebuffer_scale.value, 0.25);
	}
	else if (vid_framebuffer_height.integer > 0) {
		return max(vid_framebuffer_height.integer, 200);
	}
	return glConfig.vidHeight;
}

int VID_RenderWidth2D(void)
{
	if (vid_framebuffer.integer == USE_FRAMEBUFFER_3DONLY) {
		return glConfig.vidWidth;
	}
	return glwidth;
}

int VID_RenderHeight2D(void)
{
	if (vid_framebuffer.integer == USE_FRAMEBUFFER_3DONLY) {
		return glConfig.vidHeight;
	}
	return glheight;
}
