/*
Copyright (C) 1996-1997 Id Software, Inc.
This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
See the GNU General Public License for more details.
You should have received a copy of the GNU General Public License
along with this program; if not, write to the Free Software
Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA  02111-1307, USA.
*/
// cl.input.c  -- builds an intended movement command to send to the server

#include "quakedef.h"
#include "cl_session.h"
#include "movie.h"
#include "gl_model.h"
#include "teamplay.h"
#include "utils.h"
#include "input.h"
#include "keys.h"
#include "pmove.h"		// PM_FLY etc
#include "rulesets.h"
#include "cl_easyaircontrol.h"
#include "cl_mouseaccel.h"
#include "csqc_client.h"

static void IN_AttackUp_CommonHide(void);
void IN_SafeSwitch(void);

cvar_t cl_autohop = { "cl_autohop", "0", 0, Rulesets_OnChange_cl_autohop };
cvar_t cl_anglespeedkey = { "cl_anglespeedkey","1.5" };
cvar_t cl_backspeed = { "cl_backspeed","400" };
cvar_t cl_c2spps = { "cl_c2spps","0" };
cvar_t cl_c2sImpulseBackup = { "cl_c2sImpulseBackup","3" };
cvar_t cl_c2sdupe = { "cl_c2sdupe", "0" };
cvar_t cl_forwardspeed = { "cl_forwardspeed","400" };
cvar_t cl_smartjump = { "cl_smartjump", "1" };
cvar_t cl_socd = { "cl_socd", "1", 0, Rulesets_OnChange_cl_iDrive };
cvar_t cl_movespeedkey = { "cl_movespeedkey","2.0" };
cvar_t cl_nodelta = { "cl_nodelta","0" };
cvar_t cl_pitchspeed = { "cl_pitchspeed","150" };
cvar_t cl_upspeed = { "cl_upspeed","400" };
cvar_t cl_safestrafe = {"cl_safestrafe", "0"};
cvar_t cl_safestrafe_print = {"cl_safestrafe_print", "0"};
cvar_t cl_safeswitch = {"cl_safeswitch", "0"};
cvar_t cl_safeswitch_order = {"cl_safeswitch_order", ""};
cvar_t cl_sidespeed = { "cl_sidespeed","400" };
cvar_t cl_smartspawn = {"cl_smartspawn", "0"};
cvar_t cl_yawspeed = { "cl_yawspeed","140" };
cvar_t cl_delay_input = { "cl_delay_input", "0" };
cvar_t cl_weaponhide = { "cl_weaponhide", "0" };
cvar_t cl_weaponpreselect = { "cl_weaponpreselect", "0" };
cvar_t cl_weaponforgetorder = { "cl_weaponforgetorder", "0" };
cvar_t cl_weaponhide_axe = { "cl_weaponhide_axe", "0" };
cvar_t freelook = { "freelook","1" };
cvar_t lookspring = { "lookspring","0" };
cvar_t lookstrafe = { "lookstrafe","0" };

cvar_t sensitivity = { "sensitivity","12" };
cvar_t cursor_sensitivity = { "scr_cursor_sensitivity", "1" };
cvar_t m_pitch = { "m_pitch","0.022" };
cvar_t m_yaw = { "m_yaw","0.022" };
cvar_t m_forward = { "m_forward","1" };
cvar_t m_side = { "m_side","0.8" };
cvar_t m_accel = { "m_accel", "0" };
cvar_t m_accel_offset = { "m_accel_offset", "0" };
cvar_t m_accel_power = { "m_accel_power", "2" };
cvar_t m_accel_senscap = { "m_accel_senscap", "0" };
cvar_t m_accel_type = { "m_accel_type", "0" };
cvar_t m_accel_legacy = { "m_accel_legacy", "0" };
cvar_t m_accel_classic_offset = { "m_accel_classic_offset", "0" };
cvar_t m_accel_classic_accel = { "m_accel_classic_accel", "0" };
cvar_t m_accel_classic_exponent = { "m_accel_classic_exponent", "2.0" };
cvar_t m_accel_classic_cap = { "m_accel_classic_cap", "0" };
cvar_t m_accel_linear_offset = { "m_accel_linear_offset", "0" };
cvar_t m_accel_linear_accel = { "m_accel_linear_accel", "0" };
cvar_t m_accel_linear_cap = { "m_accel_linear_cap", "0" };
cvar_t m_accel_natural_offset = { "m_accel_natural_offset", "0" };
cvar_t m_accel_natural_accel = { "m_accel_natural_accel", "0" };
cvar_t m_accel_natural_limit = { "m_accel_natural_limit", "2.0" };
cvar_t m_accel_jump_input = { "m_accel_jump_input", "0" };
cvar_t m_accel_jump_output = { "m_accel_jump_output", "2.0" };
cvar_t m_accel_jump_smooth = { "m_accel_jump_smooth", "0.5" };
cvar_t m_accel_sync_speed = { "m_accel_sync_speed", "6.0" };
cvar_t m_accel_sync_motivity = { "m_accel_sync_motivity", "1.5" };
cvar_t m_accel_sync_smooth = { "m_accel_sync_smooth", "0.5" };
cvar_t m_accel_sync_gamma = { "m_accel_sync_gamma", "1.0" };
cvar_t m_accel_sync_min = { "m_accel_sync_min", "0.1" };
cvar_t m_accel_sync_max = { "m_accel_sync_max", "5.0" };
cvar_t m_accel_power_scale = { "m_accel_power_scale", "1.0" };
cvar_t m_accel_power_exponent = { "m_accel_power_exponent", "0.05" };
cvar_t m_accel_power_offset = { "m_accel_power_offset", "0" };
cvar_t m_accel_power_cap = { "m_accel_power_cap", "0" };
cvar_t m_accel_custom_points = { "m_accel_custom_points", "", CVAR_NONE, OnChange_m_accel_custom_points };
cvar_t m_accel_smooth = { "m_accel_smooth", "0" };
cvar_t m_accel_smooth_halflife = { "m_accel_smooth_halflife", "0" };
cvar_t m_accel_cap_type = { "m_accel_cap_type", "0" };
cvar_t m_accel_distance_mode = { "m_accel_distance_mode", "0" };
cvar_t m_showspeed = { "m_showspeed", "0" };

#ifdef JSS_CAM
cvar_t cam_zoomspeed = { "cam_zoomspeed", "300" };
cvar_t cam_zoomaccel = { "cam_zoomaccel", "2000" };
#endif

extern cvar_t cl_independentPhysics;
extern cvar_t cl_easyaircontrol;
extern qbool physframe;
extern double physframetime;
extern double extraphysframetime;

#define CL_INPUT_WEAPONHIDE() ((cl_weaponhide.integer == 1) \
	|| ((cl_weaponhide.integer == 2) && (cl.deathmatch == 1)))

/*
===============================================================================
KEY BUTTONS
Continuous button event tracking is complicated by the fact that two different
input sources (say, mouse button 1 and the control key) can both press the
same button, but the button should only be released when both of the
pressing key have been released.
When a key event issues a button command (+forward, +attack, etc), it appends
its key number as a parameter to the command so it can be matched up with
the release.
state bit 0 is the current state of the key
state bit 1 is edge triggered on the up to down transition
state bit 2 is edge triggered on the down to up transition
===============================================================================
*/

kbutton_t in_mlook, in_klook;
kbutton_t in_left, in_right, in_forward, in_back;
kbutton_t in_lookup, in_lookdown, in_moveleft, in_moveright;
kbutton_t in_strafe, in_speed, in_use, in_jump, in_autohop, in_attack, in_attack2;

static int in_ar_weapon_orders[MAX_ANTIROLLOVER_LEVELS][MAXWEAPONS];
static int in_ar_keycodes[MAX_ANTIROLLOVER_LEVELS];
static int in_ar_count;

kbutton_t in_up, in_down;


int in_impulse;

// What IN_Move added to the moves of the last built command.
static int device_move[3];

void CL_ClearSessionInput(void)
{
	extern float mx, my;
	/* +mlook can be a persistent config setting rather than a held key. */
	kbutton_t *buttons[] = { &in_klook, &in_left, &in_right,
		&in_forward, &in_back, &in_lookup, &in_lookdown, &in_moveleft,
		&in_moveright, &in_strafe, &in_speed, &in_use, &in_jump,
		&in_autohop, &in_attack, &in_attack2, &in_up, &in_down };
	int i;
	for (i = 0; i < sizeof(buttons) / sizeof(buttons[0]); ++i)
		memset(buttons[i], 0, sizeof(*buttons[i]));
	in_ar_count = 0;
	in_impulse = 0;
	memset(device_move, 0, sizeof(device_move));
	mx = my = 0;
}

#define VOID_KEY (-1)
#define NULL_KEY (-2)

void KeyDown_common(kbutton_t* b, int k)
{
	if (k != NULL_KEY) {
		if (k == b->down[0] || k == b->down[1])
			return;		// repeating key

		if (!b->down[0]) {
			b->down[0] = k;
		}
		else if (!b->down[1]) {
			b->down[1] = k;
		}
		else {
			Com_Printf("Three keys down for a button!\n");
			return;
		}
	}

	if (b->state & 1)
		return;		// still down
	b->state |= 1 + 2;	// down + impulse down
	b->downtime = curtime;
}

qbool KeyUp_common(kbutton_t* b, int k)
{
	if (k == VOID_KEY || k == NULL_KEY) { // typed manually at the console, assume for unsticking, so clear all
		b->down[0] = b->down[1] = 0;
		b->state &= ~1;		// now up
		b->state |= 4; 		// impulse up
		b->uptime = curtime;
		return true;
	}

	if (b->down[0] == k)
		b->down[0] = 0;
	else if (b->down[1] == k)
		b->down[1] = 0;
	else
		return true;		// key up without coresponding down (menu pass through)

	if (b->down[0] || b->down[1])
		return false;		// some other key is still holding it down

	if (!(b->state & 1))
		return true;		// still up (this should not happen)
	b->state &= ~1;		// now up
	b->state |= 4; 		// impulse up
	b->uptime = curtime;
	return true;
}

void KeyDown(kbutton_t* b)
{
	int k = VOID_KEY;
	char* c = Cmd_Argv(1);
	if (*c) {
		k = atoi(c);
	}

	KeyDown_common(b, k);
}

// returns whether the button is now up, will not be if other key is holding it down
qbool KeyUp(kbutton_t* b)
{
	int k = VOID_KEY;
	char* c = Cmd_Argv(1);
	if (*c) {
		k = atoi(c);
	}

	return KeyUp_common(b, k);
}


void IN_KLookDown(void)
{
	KeyDown(&in_klook);
}
void IN_KLookUp(void)
{
	KeyUp(&in_klook);
}

void IN_MLookDown(void)
{
	KeyDown(&in_mlook);
}
void IN_MLookUp(void)
{
	if (concussioned) {
		return;
	}

	KeyUp(&in_mlook);

	if (!mlook_active && lookspring.value) {
		V_StartPitchDrift();
	}
}

#define PROTECTEDKEY()                                 \
	if (allow_scripts.integer == 0) {                  \
		Com_Printf("Movement scripts are disabled\n"); \
		return;                                        \
	}

void IN_UpDown(void) { PROTECTEDKEY(); KeyDown(&in_up); }
void IN_UpUp(void) { PROTECTEDKEY(); KeyUp(&in_up); }
void IN_DownDown(void) { PROTECTEDKEY(); KeyDown(&in_down); }
void IN_DownUp(void) { PROTECTEDKEY(); KeyUp(&in_down); }
void IN_LeftDown(void) { PROTECTEDKEY(); KeyDown(&in_left); }
void IN_LeftUp(void) { PROTECTEDKEY(); KeyUp(&in_left); }
void IN_RightDown(void) { PROTECTEDKEY(); KeyDown(&in_right); }
void IN_RightUp(void) { PROTECTEDKEY(); KeyUp(&in_right); }
void IN_ForwardDown(void) { PROTECTEDKEY(); KeyDown(&in_forward); }
void IN_ForwardUp(void) { PROTECTEDKEY(); KeyUp(&in_forward); }
void IN_BackDown(void) { PROTECTEDKEY(); KeyDown(&in_back); }
void IN_BackUp(void) { PROTECTEDKEY(); KeyUp(&in_back); }
void IN_LookupDown(void) { PROTECTEDKEY(); KeyDown(&in_lookup); }
void IN_LookupUp(void) { PROTECTEDKEY(); KeyUp(&in_lookup); }
void IN_LookdownDown(void) { PROTECTEDKEY(); KeyDown(&in_lookdown); }
void IN_LookdownUp(void) { PROTECTEDKEY(); KeyUp(&in_lookdown); }
void IN_MoveleftDown(void) { PROTECTEDKEY(); KeyDown(&in_moveleft); }
void IN_MoveleftUp(void) { PROTECTEDKEY(); KeyUp(&in_moveleft); }
void IN_MoverightDown(void) { PROTECTEDKEY(); KeyDown(&in_moveright); }
void IN_MoverightUp(void) { PROTECTEDKEY(); KeyUp(&in_moveright); }

void IN_SpeedDown(void) { KeyDown(&in_speed); }
void IN_SpeedUp(void) { KeyUp(&in_speed); }
void IN_StrafeDown(void) { KeyDown(&in_strafe); }
void IN_StrafeUp(void) { KeyUp(&in_strafe); }

// Returns true if given command is a protected movement command and was executed successfully
qbool Key_TryMovementProtected(const char* cmd, qbool down, int key)
{
	typedef void (*KeyPress_fnc) (kbutton_t* b, int key);
	KeyPress_fnc f = down ? KeyDown_common : (KeyPress_fnc)KeyUp_common;
	kbutton_t* b = NULL;

	if (strcmp(cmd, "+forward") == 0) b = &in_forward;
	else if (strcmp(cmd, "+back") == 0) b = &in_back;
	else if (strcmp(cmd, "+moveleft") == 0) b = &in_moveleft;
	else if (strcmp(cmd, "+moveright") == 0) b = &in_moveright;
	else if (strcmp(cmd, "+left") == 0) b = &in_left;
	else if (strcmp(cmd, "+right") == 0) b = &in_right;
	else if (strcmp(cmd, "+lookup") == 0) b = &in_lookup;
	else if (strcmp(cmd, "+lookdown") == 0) b = &in_lookdown;
	else if (strcmp(cmd, "+moveup") == 0) b = &in_up;
	else if (strcmp(cmd, "+movedown") == 0) b = &in_down;

	if (b) {
		f(b, key);
		return true;
	}
	else {
		return false;
	}
}

void IN_AttackDown(void)
{
	int best;
	if (cl_weaponpreselect.value && (best = IN_BestWeapon(false)))
	{
		in_impulse = best;
	}

	KeyDown(&in_attack);
}

// Checks if we have a keycode at the end, e.g. +fire 8 5 3 120
// if it's >= 32, treat is as keycodes, otherwise an impulse
static qbool IN_IsLastArgKeyCode(void)
{
	return atoi(Cmd_Argv(Cmd_Argc() - 1)) >= 32;
}

static void IN_AntiRolloverFireKeyDown(int key_code)
{
	// Actual firing has already happened in +fire_ar handler, so just store here...

	if (key_code) {
		int i;

		// shouldn't happen, but prevent duplicates
		for (i = 0; i < in_ar_count; ++i) {
			if (in_ar_keycodes[i] == key_code) {
				return;
			}
		}

		// add to the stack
		if (in_ar_count < sizeof(in_ar_keycodes) / sizeof(in_ar_keycodes[0])) {
			in_ar_keycodes[in_ar_count] = key_code;
			memcpy(in_ar_weapon_orders[in_ar_count], cl.weapon_order, sizeof(in_ar_weapon_orders[in_ar_count]));
			++in_ar_count;
		}
	}
}

static void IN_AntiRolloverFireKeyUp(int key_code)
{
	int i;
	qbool removed = false;

	if (in_ar_count > 0 && in_ar_keycodes[in_ar_count - 1] == key_code) {
		// Found in most recent position: use weaponlist from previously pressed button
		--in_ar_count;

		if (in_ar_count > 0) {
			int prev = in_ar_count - 1;

			memcpy(cl.weapon_order, in_ar_weapon_orders[prev], sizeof(cl.weapon_order));
			in_impulse = IN_BestWeapon(false);
			KeyDown_common(&in_attack, NULL_KEY);
		}
		else {
			KeyUp_common(&in_attack, NULL_KEY);
			IN_AttackUp_CommonHide();
		}
	}
	else {
		// Not the most recent, so just remove from the list silently
		for (i = 0; i < in_ar_count - 1; ++i) {
			if (in_ar_keycodes[i] == key_code) {
				memcpy(&in_ar_keycodes[i], &in_ar_keycodes[i + 1], sizeof(in_ar_keycodes[0]) * (in_ar_count - 1 - i));
				memcpy(&in_ar_weapon_orders[i], &in_ar_weapon_orders[i + 1], sizeof(in_ar_weapon_orders[0]) * (in_ar_count - 1 - i));
				--i;
				--in_ar_count;
				removed = true;
			}
		}

		if (!removed && in_ar_count <= 0 && KeyUp_common(&in_attack, NULL_KEY)) {
			IN_AttackUp_CommonHide();
		}
	}
}

void IN_FireDown(void)
{
	int key_code = VOID_KEY;
	int last_arg_idx = Cmd_Argc() - 1;
	int i;
	qbool anti_rollover = !strcasecmp(Cmd_Argv(0), "+fire_ar");

	if (Cmd_Argc() < 2) {
		Com_Printf("Usage: %s <weapon number>\n", Cmd_Argv(0));
		return;
	}

	if (IN_IsLastArgKeyCode()) {
		key_code = Q_atoi(Cmd_Argv(last_arg_idx));
		last_arg_idx--;
	}

	for (i = 1; i <= last_arg_idx && i <= MAXWEAPONS; i++) {
		int desired_impulse = Q_atoi(Cmd_Argv(i));
		cl.weapon_order[i - 1] = desired_impulse;
	}

	for (; i <= MAXWEAPONS; i++) {
		cl.weapon_order[i - 1] = 0;
	}

	in_impulse = IN_BestWeapon(false);

	if (anti_rollover && key_code) {
		KeyDown_common(&in_attack, NULL_KEY);
		IN_AntiRolloverFireKeyDown(key_code);
	}
	else {
		KeyDown_common(&in_attack, key_code);
	}
}

// The impulse selected by releasing fire, without changing pending input.
static int IN_AttackUp_HideImpulse(int impulse)
{
	if (CL_INPUT_WEAPONHIDE()) {
		if (cl_weaponhide_axe.integer) {
			return 1;
		}
		// Prefer shotgun when it has ammo, otherwise axe.
		return ((cl.stats[STAT_ITEMS] & IT_SHOTGUN) && cl.stats[STAT_SHELLS] >= 1) ? 2 : 1;
	}
	return impulse;
}

static void IN_AttackUp_CommonHide(void)
{
	in_impulse = IN_AttackUp_HideImpulse(in_impulse);
}

void IN_FireUp(void)
{
	int key_code = VOID_KEY;
	qbool anti_rollover = !strcasecmp(Cmd_Argv(0), "-fire_ar");

	if (IN_IsLastArgKeyCode()) {
		key_code = Q_atoi(Cmd_Argv(Cmd_Argc() - 1));
	}

	if (key_code && anti_rollover) {
		IN_AntiRolloverFireKeyUp(key_code);
	}
	else if (KeyUp_common(&in_attack, key_code)) {
		IN_AttackUp_CommonHide();
	}
}


void IN_AttackUp(void)
{
	qbool up = KeyUp(&in_attack);
	if (up) {
		IN_AttackUp_CommonHide();
	}
}

void IN_UseDown(void) { KeyDown(&in_use); }
void IN_UseUp(void) { KeyUp(&in_use); }
void IN_Attack2Down(void) { KeyDown(&in_attack2); }
void IN_Attack2Up(void) { KeyUp(&in_attack2); }


static qbool IN_ShouldJumpBeMoveUp(void)
{
	int pmt;

	if (cls.state != ca_active || !cl_smartjump.value)
		return false;
	else if (cls.demoplayback && !cls.mvdplayback)
		return false; // use jump instead of up in demos unless its MVD and I have no idea why QWD have this restriction.
	else if (cl.spectator)
		return (Cam_TrackNum() == -1); // NOTE: cl.spectator is non false during MVD playback, so this code executed.
	else if (cl.stats[STAT_HEALTH] <= 0)
		return false;
	else if (cl.validsequence && (
		((pmt = cl.frames[cl.validsequence & UPDATE_MASK].playerstate[cl.playernum].pm_type) == PM_FLY)
		|| pmt == PM_SPECTATOR || pmt == PM_OLD_SPECTATOR))
		return true;
	else if (cl.waterlevel >= 2 && !(cl.teamfortress && (in_forward.state & 1)))
		return true;
	else
		return false;
}

void IN_JumpDown(void)
{
	kbutton_t *jumporautohop = cl_autohop.integer ? &in_autohop : &in_jump;
	qbool up = IN_ShouldJumpBeMoveUp();
	KeyDown(up ? &in_up : jumporautohop);

	if (cl_autohop.integer)
	{
		if (!up)
			in_autohop.state |= 8; // Pogo: ON
		else
			in_autohop.state &= ~8; // Pogo: OFF
	}
}

void IN_JumpUp(void)
{
	kbutton_t *jumporautohop = cl_autohop.integer ? &in_autohop : &in_jump;

	if (cl_smartjump.value)
		KeyUp(&in_up);

	KeyUp(jumporautohop);

	if (cl_autohop.integer)
		in_autohop.state &= ~8; // Pogo: OFF
}

void IN_ResetAutohopState(void)
{
	KeyUp_common(&in_jump, VOID_KEY);
	KeyUp_common(&in_autohop, VOID_KEY);
	in_autohop.state &= ~8;
}

// called within 'impulse' or 'weapon' commands, remembers it's first 10 (MAXWEAPONS) arguments
void IN_RememberWpOrder(void)
{
	int i, c;
	c = Cmd_Argc() - 1;

	for (i = 0; i < MAXWEAPONS; i++)
		cl.weapon_order[i] = (i < c) ? Q_atoi(Cmd_Argv(i + 1)) : 0;
}

static int IN_BestWeapon_Common(int implicit, int* weapon_order, qbool persist, qbool rendering_only, qbool ignore_lg);

// picks the best available (carried & having some ammunition) weapon according to users current preference
// or if the intersection (whished * carried) is empty
// select the top wished weapon
int IN_BestWeapon(qbool rendering_only)
{
	return IN_BestWeapon_Common(cl.weapon_order[0], cl.weapon_order, cl_weaponforgetorder.integer != 1, rendering_only, false);
}

// picks the best available (carried & having some ammunition) weapon according to users current preference
// or if the intersection (whished * carried) is empty
// select the current weapon
int IN_BestWeaponReal(qbool rendering_only)
{
	return IN_BestWeapon_Common(in_impulse, cl.weapon_order, cl_weaponforgetorder.integer != 1, rendering_only, false);
}

// finds the best weapon from the carried weapons; if none is found, returns implicit
static int IN_BestWeapon_Common(int implicit, int* weapon_order, qbool persist, qbool rendering_only, qbool ignore_lg)
{
	int i, imp, items;
	int best = implicit;

	items = cl.stats[STAT_ITEMS];

	for (i = MAXWEAPONS - 1; i >= 0; i--) 	{
		imp = weapon_order[i];
		if (imp < 1 || imp > 8)
			continue;

		switch (imp) 		{
		case 1:
			if (items & IT_AXE)
				best = 1;
			break;
		case 2:
			if (items & IT_SHOTGUN && cl.stats[STAT_SHELLS] >= 1)
				best = 2;
			break;
		case 3:
			if (items & IT_SUPER_SHOTGUN && cl.stats[STAT_SHELLS] >= 2)
				best = 3;
			break;
		case 4:
			if (items & IT_NAILGUN && cl.stats[STAT_NAILS] >= 1)
				best = 4;
			break;
		case 5:
			if (items & IT_SUPER_NAILGUN && cl.stats[STAT_NAILS] >= 2)
				best = 5;
			break;
		case 6:
			if (items & IT_GRENADE_LAUNCHER && cl.stats[STAT_ROCKETS] >= 1)
				best = 6;
			break;
		case 7:
			if (items & IT_ROCKET_LAUNCHER && cl.stats[STAT_ROCKETS] >= 1)
				best = 7;
			break;
		case 8:
			if (items & IT_LIGHTNING && cl.stats[STAT_CELLS] >= 1 && !ignore_lg)
				best = 8;
		}
	}

	if (!rendering_only) {
		/* If weapon order shouldn't persist, set the first element
		 * of the order to the most recently selected weapon
		 */
		if (!persist) {
			weapon_order[0] = best;
			weapon_order[1] = (cl_weaponhide_axe.integer || best == 2 ? 1 : 2);
			weapon_order[2] = (weapon_order[1] == 1 ? 0 : 1);
			weapon_order[3] = 0;
		}
	}

	return best;
}

void IN_Impulse(void)
{
	int best;

	in_impulse = Q_atoi(Cmd_Argv(1));

	if (Cmd_Argc() <= 2)
		return;

	// If more than one argument, select immediately the best weapon.
	IN_RememberWpOrder();
	if ((best = IN_BestWeapon(false))) {
		in_impulse = best;
	}
}

// This is the same command as impulse but cl_weaponpreselect can be used in here, while for impulses cannot be used.
void IN_Weapon(void)
{
	int c, best, mode, first;

	if ((c = Cmd_Argc() - 1) < 1) {
		Com_Printf("Usage: %s w1 [w2 [w3..]]\nWill pre-select best available weapon from given sequence.\n", Cmd_Argv(0));
		return;
	}

	first = Q_atoi(Cmd_Argv(1));
	if (first == 10) {
		int best_temp = IN_BestWeapon(false);
		int temp_order[10] = {
			best_temp % 8 + 1,
			(best_temp + 1) % 8 + 1,
			(best_temp + 2) % 8 + 1,
			(best_temp + 3) % 8 + 1,
			(best_temp + 4) % 8 + 1,
			(best_temp + 5) % 8 + 1,
			(best_temp + 6) % 8 + 1,
			(best_temp + 7) % 8 + 1,
			0,
			0
		};

		cl.weapon_order[0] = best = IN_BestWeapon_Common(1, temp_order, false, false, false);
	}
	else if (first == 12) {
		int best_temp = IN_BestWeapon(false);
		int temp_order[10] = {
			8 - ((8 - best_temp + 1) % 8),
			8 - ((8 - best_temp + 2) % 8),
			8 - ((8 - best_temp + 3) % 8),
			8 - ((8 - best_temp + 4) % 8),
			8 - ((8 - best_temp + 5) % 8),
			8 - ((8 - best_temp + 6) % 8),
			8 - ((8 - best_temp + 7) % 8),
			8 - ((8 - best_temp + 8) % 8),
			0,
			0
		};

		cl.weapon_order[0] = best = IN_BestWeapon_Common(1, temp_order, false, false, false);
	}
	else {
		// read user input
		IN_RememberWpOrder();

		best = IN_BestWeapon(false);
	}

	mode = (int)cl_weaponpreselect.value;

	// cl_weaponpreselect behaviour:
	// 0: select best weapon right now
	// 1: always only pre-select; switch to it on +attack
	// 2: user is holding +attack -> select, otherwise just pre-select
	// 3: same like 1, but only in deathmatch 1
	// 4: same like 2, but only in deathmatch 1
	if (mode == 3) {
		mode = (cl.deathmatch == 1) ? 1 : 0;
	}
	else if (mode == 4) {
		mode = (cl.deathmatch == 1) ? 2 : 0;
	}

	switch (mode) 	{
	case 2:
		if ((in_attack.state & 3) && best) // user is holding +attack and there is some weapon available
			in_impulse = best;
		break;
	case 1: break;	// don't select weapon immediately
	default: case 0:	// no pre-selection
		if (best)
			in_impulse = best;

		break;
	}
}

void IN_SafeSwitch(void)
{
	static qbool underwater;
	int best, mode, i, c;

	if (!cl_safeswitch.value || (cl_safeswitch.value == 2 && !check_ktx_ca_wo()))
		return;

	if (cl.teamfortress)
		return;

	if (underwater && cl.waterlevel < 1)
	{
		underwater = false; // we are now out of water
		return;
	}

	if (!underwater && cl.waterlevel >= 2)
	{
		underwater = true; // we are now underwater

		if (cl.weapon_order[0] != 8) // is LG selected?
			return;

		if (cl_safeswitch_order.string[0])
		{
			Cmd_TokenizeString(cl_safeswitch_order.string);
			c = Cmd_Argc() - 1;

			for (i = 0; i < MAXWEAPONS; i++)
				cl.weapon_order[i] = (i < c) ? Q_atoi(Cmd_Argv(i)) : 0;
		}

		best = IN_BestWeapon_Common(1, cl.weapon_order, false, false, true);

		mode = (int)cl_weaponpreselect.value;

		if (mode == 3) {
			mode = (cl.deathmatch == 1) ? 1 : 0;
		}
		else if (mode == 4) {
			mode = (cl.deathmatch == 1) ? 2 : 0;
		}

		switch (mode) 	{
		case 2:
			if ((in_attack.state & 3) && best) // user is holding +attack and there is some weapon available
				in_impulse = best;
			break;
		case 1: break;	// don't select weapon immediately
		default: case 0:	// no pre-selection
			if (best)
				in_impulse = best;

			break;
		}
	}
}

/*
Returns 0.25 if a key was pressed and released during the frame,
0.5 if it was pressed and held
0 if held then released, and
1.0 if held for the entire time
Leaves the impulse bits set.
*/
static float CL_PeekKeyState(kbutton_t *key, qbool lookbutton)
{
	float val;
	qbool impulsedown, impulseup, down;

	impulsedown = key->state & 2;
	impulseup = key->state & 4;
	down = key->state & 1;
	val = 0.0;

	if (impulsedown && !impulseup) 	{
		if (down)
			val = lookbutton ? 0.5 : 1.0;	// pressed and held this frame
		else
			val = 0;	// I_Error ();
	}
	if (impulseup && !impulsedown) 	{
		if (down)
			val = 0.0;	// I_Error ();
		else
			val = 0.0;	// released this frame
	}
	if (!impulsedown && !impulseup) 	{
		if (down)
			val = 1.0;	// held the entire frame
		else
			val = 0.0;	// up the entire frame
	}
	if (impulsedown && impulseup) 	{
		if (down)
			val = 0.75;	// released and re-pressed this frame
		else
			val = 0.25;	// pressed and released this frame
	}

	return val;
}

// As CL_PeekKeyState, and clears the impulse bits.
float CL_KeyState(kbutton_t* key, qbool lookbutton)
{
	float val = CL_PeekKeyState(key, lookbutton);

	key->state &= 1;	// clear impulses

	return val;
}

//==========================================================================

void CL_Rotate_f(void)
{
	if (Cmd_Argc() != 2) {
		Com_Printf("Usage: %s <degrees>\n", Cmd_Argv(0));
		return;
	}

	if ((cl.fpd & FPD_LIMIT_YAW) || allow_scripts.value < 2) {
		return;
	}

	cl.viewangles[YAW] += atof(Cmd_Argv(1));
	cl.viewangles[YAW] = anglemod(cl.viewangles[YAW]);
}

// Moves the local angle positions.
void CL_AdjustAngles(void)
{
	float basespeed, speed, up, down, frametime;

	frametime = (cl_independentPhysics.value == 0 ? cls.trueframetime : physframetime);
	if (Movie_IsCapturing()) {
		frametime = Movie_InputFrametime();
	}

	basespeed = ((in_speed.state & 1) ? cl_anglespeedkey.value : 1);

	if (!(in_strafe.state & 1)) {
		speed = basespeed * cl_yawspeed.value;
		if ((cl.fpd & FPD_LIMIT_YAW) || allow_scripts.value < 2)
			speed = bound(-900, speed, 900);
		speed *= frametime;
		cl.viewangles[YAW] -= speed * CL_KeyState(&in_right, true);
		cl.viewangles[YAW] += speed * CL_KeyState(&in_left, true);
		if (cl.viewangles[YAW] < 0)
			cl.viewangles[YAW] += 360.0;
		else if (cl.viewangles[YAW] > 360)
			cl.viewangles[YAW] -= 360.0;
	}

	speed = basespeed * cl_pitchspeed.value;
	if ((cl.fpd & FPD_LIMIT_PITCH) || allow_scripts.value == 0)
		speed = bound(-700, speed, 700);
	speed *= frametime;
	if (in_klook.state & 1) 	{
		V_StopPitchDrift();
		cl.viewangles[PITCH] -= speed * CL_KeyState(&in_forward, true);
		cl.viewangles[PITCH] += speed * CL_KeyState(&in_back, true);
	}


	up = CL_KeyState(&in_lookup, true);
	down = CL_KeyState(&in_lookdown, true);
	cl.viewangles[PITCH] -= speed * up;
	cl.viewangles[PITCH] += speed * down;
	if (up || down)
		V_StopPitchDrift();

	if (cl.viewangles[PITCH] > cl.maxpitch)
		cl.viewangles[PITCH] = cl.maxpitch;
	if (cl.viewangles[PITCH] < cl.minpitch)
		cl.viewangles[PITCH] = cl.minpitch;

	//cl.viewangles[PITCH] = bound(cl.min!pitch, cl.viewangles[PITCH], cl.ma!xpitch);
	cl.viewangles[ROLL] = bound(-50, cl.viewangles[ROLL], 50);
}

// Adds the key movement to cmd. keystate is CL_KeyState or CL_PeekKeyState.
static void CL_KeyMove(usercmd_t *cmd, float (*keystate)(kbutton_t *key, qbool lookbutton))
{
	float sidespeed = (float)fabs(cl_sidespeed.value);
	float upspeed = (float)fabs(cl_upspeed.value);
	float forwardspeed = (float)fabs(cl_forwardspeed.value);
	float backspeed = (float)fabs(cl_backspeed.value);
	float speedmodifier = (float)fabs(cl_movespeedkey.value);

	if (cl_socd.integer) {
		float s1, s2;

		if (in_strafe.state & 1) {
			s1 = keystate(&in_right, false);
			s2 = keystate(&in_left, false);

			if (s1 && s2) {
				if (in_right.downtime > in_left.downtime) {
					if (cl_socd.integer == 1)
						s2 = 0;
					else if (cl_socd.integer == 2)
						s1 = 0;	// Prioritize moveleft
					else
						s2 = 0;	// Prioritize moveright	
				}
				if (in_right.downtime < in_left.downtime) {
					if (cl_socd.integer == 1)
						s1 = 0;
					else if (cl_socd.integer == 2)
						s1 = 0; // Prioritize moveleft
					else
						s2 = 0;	// Prioritize moveright
				}
			}

			cmd->sidemove += sidespeed * s1;
			cmd->sidemove -= sidespeed * s2;
		}

		s1 = keystate(&in_moveright, false);
		s2 = keystate(&in_moveleft, false);

		if (s1 && s2) {
			if (in_moveright.downtime > in_moveleft.downtime) {
				if (cl_socd.integer == 1)
					s2 = 0;
				else if (cl_socd.integer == 2)
					s1 = 0;	// Prioritize moveleft
				else
					s2 = 0;	// Prioritize moveright	
			}
			if (in_moveright.downtime < in_moveleft.downtime){
				if (cl_socd.integer == 1)
					s1 = 0;
				else if (cl_socd.integer == 2)
					s1 = 0;	// Prioritize moveleft
				else
					s2 = 0;	// Prioritize moveright	
			}
		}

		cmd->sidemove += sidespeed * s1;
		cmd->sidemove -= sidespeed * s2;

		s1 = keystate(&in_up, false);
		s2 = keystate(&in_down, false);

		if (s1 && s2) {
			if (in_up.downtime > in_down.downtime)
				s2 = 0;
			if (in_up.downtime < in_down.downtime)
				s1 = 0;
		}

		cmd->upmove += upspeed * s1;
		cmd->upmove -= upspeed * s2;

		if (!(in_klook.state & 1)) {
			s1 = keystate(&in_forward, false);
			s2 = keystate(&in_back, false);

			if (s1 && s2) 			{
				if (in_forward.downtime > in_back.downtime)
					s2 = 0;
				if (in_forward.downtime < in_back.downtime)
					s1 = 0;
			}

			cmd->forwardmove += forwardspeed * s1;
			cmd->forwardmove -= backspeed * s2;
		}
	}
	else {
		if (in_strafe.state & 1) {
			cmd->sidemove += sidespeed * keystate(&in_right, false);
			cmd->sidemove -= sidespeed * keystate(&in_left, false);
		}

		cmd->sidemove += sidespeed * keystate(&in_moveright, false);
		cmd->sidemove -= sidespeed * keystate(&in_moveleft, false);

		cmd->upmove += upspeed * keystate(&in_up, false);
		cmd->upmove -= upspeed * keystate(&in_down, false);

		if (!(in_klook.state & 1)) {
			cmd->forwardmove += forwardspeed * keystate(&in_forward, false);
			cmd->forwardmove -= backspeed * keystate(&in_back, false);
		}
	}

	// adjust for speed key
	if (in_speed.state & 1) {
		cmd->forwardmove *= speedmodifier;
		cmd->sidemove *= speedmodifier;
		cmd->upmove *= speedmodifier;
	}
}

// Send the intended movement message to the server.
void CL_BaseMove(usercmd_t* cmd)
{
	CL_AdjustAngles();

	memset(cmd, 0, sizeof(*cmd));

	VectorCopy(cl.viewangles, cmd->angles);

	CL_KeyMove(cmd, CL_KeyState);

#ifdef JSS_CAM
	{
		static float zoomspeed = 0;
		extern cvar_t cam_thirdperson, cam_lockpos;

		if ((cls.demoplayback || cl.spectator) && cam_thirdperson.integer && !cam_lockpos.integer) {
			zoomspeed -= CL_KeyState(&in_forward, false) * cls.trueframetime * cam_zoomaccel.value;
			zoomspeed += CL_KeyState(&in_back, false) * cls.trueframetime * cam_zoomaccel.value;
			if (!CL_KeyState(&in_forward, false) && !CL_KeyState(&in_back, false)) {
				if (zoomspeed > 0) {
					zoomspeed -= cls.trueframetime * cam_zoomaccel.value;
					if (zoomspeed < 0)
						zoomspeed = 0;
				}
				else if (zoomspeed < 0) {
					zoomspeed += cls.trueframetime * cam_zoomaccel.value;
					if (zoomspeed > 0)
						zoomspeed = 0;
				}
			}
			zoomspeed = bound(-cam_zoomspeed.value, zoomspeed, cam_zoomspeed.value);

			if (zoomspeed) {
				extern cvar_t cam_dist;
				float dist = cam_dist.value;

				dist += cls.trueframetime * zoomspeed;
				if (dist < 0) {
					dist = 0;
				}
				Cvar_SetValue(&cam_dist, dist);
			}
		}
	}
#endif // JSS_CAM
}

int MakeChar(int i)
{
	i &= ~3;
	if (i < -127 * 4)
		i = -127 * 4;
	if (i > 127 * 4)
		i = 127 * 4;
	return i;
}

// Sets the buttons, impulse and angles of cmd and rounds it to what is sent. Consumes no input.
static void CL_FillMove(usercmd_t *cmd)
{
	int i;
	int impulse = in_impulse;
	qbool game_input_active = (key_dest == key_game);

	// figure button bits
	if (game_input_active && (in_attack.state & 3)) {
		if (cl_smartspawn.integer && !cl.spectator && (cl.stats[STAT_HEALTH] <= 0)) {
			kbutton_t attack = in_attack;

			cmd->buttons |= BUTTON_JUMP;
			// Preview the release, including weapon hiding, on a copy.
			if (KeyUp(&attack))
				impulse = IN_AttackUp_HideImpulse(impulse);
		} else {
			cmd->buttons |= BUTTON_ATTACK;
		}
	}

	if (in_jump.state & 3)
		cmd->buttons |= 2;

	if (in_autohop.state & 1) {
		if (in_autohop.state & 8 || cl.onground)
			cmd->buttons |= BUTTON_JUMP;
	}

	if (in_use.state & 3)
		cmd->buttons |= 4;

	if (game_input_active && (in_attack2.state & 3))
		cmd->buttons |= 8;

	VectorCopy(cl.viewangles, cmd->angles);

	// shaman RFE 1030281 {
	// KTPro's KFJump == impulse 156
	// KTPro's KRJump == impulse 164
	if (*Info_ValueForKey(cl.serverinfo, "kmod") && (
		((impulse == 156) && (cl.fpd & FPD_LIMIT_YAW || allow_scripts.value < 2)) ||
		((impulse == 164) && (cl.fpd & FPD_LIMIT_PITCH || allow_scripts.value == 0))
		)
		) {
		cmd->impulse = 0;
		cmd->impulse_pred = 0;
	}
	else {
		cmd->impulse = impulse;
		cmd->impulse_pred = impulse;
	}

	// } shaman RFE 1030281

	// chop down so no extra bits are kept that the server wouldn't get
	cmd->forwardmove = MakeChar(cmd->forwardmove);
	cmd->sidemove = MakeChar(cmd->sidemove);
	cmd->upmove = MakeChar(cmd->upmove);

	for (i = 0; i < 3; i++) {
		cmd->angles[i] = (Q_rint(cmd->angles[i] * 65536.0 / 360.0) & 65535) * (360.0 / 65536.0);
	}
}

// Fraction of a millisecond that is not in the msec of a built command yet.
static double extramsec = 0;

// cls.framecount when CL_FinishMove last ran.
static int finishmove_framecount = -1;

// Seconds of frame time for the command built in this frame.
static double CL_MoveFrameTime(void)
{
	float frametime;

	frametime = cls.trueframetime;
	if (Movie_IsCapturing()) {
		frametime = Movie_InputFrametime();
	}

	return (cl_independentPhysics.value == 0 ? frametime : physframetime); //#fps
}

void CL_FinishMove(usercmd_t* cmd)
{
	int ms;

	// Only building a command consumes input; getinputstate must leave it intact.
	CL_FillMove(cmd);

	if (key_dest != key_game) {
		// Held fire must not resume when the console or menu closes.
		if (in_attack.state & 1)
			KeyUp_common(&in_attack, NULL_KEY);
		if (in_attack2.state & 1)
			KeyUp_common(&in_attack2, NULL_KEY);
	}
	else if ((in_attack.state & 3) && cl_smartspawn.integer && !cl.spectator && cl.stats[STAT_HEALTH] <= 0) {
		IN_AttackUp();
	}

	if (in_autohop.state & 1)
		in_autohop.state ^= 8; // Toggle Pogo state once per built command.
	in_autohop.state &= ~2;

	in_attack.state &= ~2;
	in_jump.state &= ~2;
	in_use.state &= ~2;
	in_attack2.state &= ~2;
	in_impulse = 0;

	// send milliseconds of time to apply the move
	//#fps	extramsec += cls.frametime * 1000;
	extramsec += CL_MoveFrameTime() * 1000;
	finishmove_framecount = cls.framecount;
	ms = extramsec;
	extramsec -= ms;

	if (ms > 250) {
		ms = 100;		// time was unreasonable
	}

	cmd->msec = ms;
}

void CL_SendClientCommand(qbool reliable, char* format, ...)
{
	va_list		argptr;
	char		string[2048];

	if (cls.demoplayback || cls.state == ca_disconnected) {
		return;	// no point.
	}

	va_start(argptr, format);
	vsnprintf(string, sizeof(string), format, argptr);
	va_end(argptr);

	if (reliable) {
		MSG_WriteByte(&cls.netchan.message, clc_stringcmd);
		MSG_WriteString(&cls.netchan.message, string);
	}
	else {
		MSG_WriteByte(&cls.cmdmsg, clc_stringcmd);
		MSG_WriteString(&cls.cmdmsg, string);
	}
}

int cmdtime_msec = 0;

static void CL_PrintSafestrafeFrames(const usercmd_t *cmd)
{
	static int last_enabled = 0;

	if (!cl_safestrafe_print.integer) {
		last_enabled = 0;
		return;
	}

	if (!last_enabled) {
		cl.safestrafe.print_frames_since = 0;
		cl.safestrafe.print_last_dir = 0;
		last_enabled = 1;
	}

	int current_dir = (cmd->sidemove > 0) - (cmd->sidemove < 0);

	if (cl.safestrafe.print_last_dir != 0) {
		cl.safestrafe.print_frames_since++;
	}

	// Hard cap to avoid treating long idle gaps as direction changes.
	if (current_dir == 0 && cl.safestrafe.print_last_dir != 0 &&
		cl.safestrafe.print_frames_since > 10) {
		cl.safestrafe.print_last_dir = 0;
		cl.safestrafe.print_frames_since = 0;
		return;
	}

	if (current_dir != 0) {
		if (cl.safestrafe.print_last_dir != 0 &&
			current_dir != cl.safestrafe.print_last_dir) {
			int frames_between = cl.safestrafe.print_frames_since - 1;
			if (frames_between < 0)
				frames_between = 0;
			Com_Printf("frames between strafes: %d\n", frames_between);
		}

		cl.safestrafe.print_last_dir = current_dir;
		cl.safestrafe.print_frames_since = 0;
	}
}

void CL_ApplySafestrafe(usercmd_t *cmd)
{
	int required_frames = max(movevars.safestrafe, cl_safestrafe.value);

	if (required_frames <= 0)
		return;
	
	float current_move = cmd->sidemove;
	
	// Handle pending stop frames
	if (cl.safestrafe.pending_frames > 0) {
		cmd->sidemove = 0;
		cl.safestrafe.pending_frames--;
		cl.safestrafe.stop_frames++;
		cl.safestrafe.last_sidemove = 0;
		return;
	}
	
	// Determine directions
	int current_dir = (current_move > 0) - (current_move < 0);
	int previous_dir = (cl.safestrafe.last_sidemove > 0) - 
	                   (cl.safestrafe.last_sidemove < 0);
	
	// Check for direction change
	if (current_dir != 0 && previous_dir != 0 && 
	    current_dir != previous_dir) {
		// Direct direction change - enforce stop frames
		cl.safestrafe.pending_frames = required_frames - 1;
		if (cl.safestrafe.pending_frames < 0)
			cl.safestrafe.pending_frames = 0;
		cl.safestrafe.pending_direction = current_move;
		cl.safestrafe.stop_frames = 1;
		cmd->sidemove = 0;
	}
	else if (current_dir != 0 && previous_dir == 0) {
		// Starting movement after stop
		if (cl.safestrafe.stop_frames < required_frames) {
			// Not enough stop frames
			cl.safestrafe.pending_direction = current_move;
			cl.safestrafe.stop_frames++;
			cl.safestrafe.pending_frames = 
				required_frames - cl.safestrafe.stop_frames;
			if (cl.safestrafe.pending_frames < 0)
				cl.safestrafe.pending_frames = 0;
			cmd->sidemove = 0;
		}
		else {
			// Enough stop frames - allow movement
			cl.safestrafe.stop_frames = 0;
		}
	}
	else if (current_dir == 0) {
		// Currently stopped
		cl.safestrafe.stop_frames++;
	}
	
	// Update last move
	cl.safestrafe.last_sidemove = cmd->sidemove;
}

// Set while CL_DropChatButtons drops buttons.
static qbool chat_buttons_pending;

// As CL_DropChatButtons, but returns chat_buttons_pending instead of setting it.
static qbool CL_MaskChatButtons(usercmd_t *cmd)
{
	qbool pending = chat_buttons_pending;

	if (Info_ValueForKey(cls.userinfo, "chat")[0]) {
		pending = true;
	}
	else if (pending && (!cls.netchan.message.cursize || !cls.netchan.reliable_length)) {
		pending = false;
	}

	if (pending) {
		cmd->buttons &= 2;
	}

	return pending;
}

// A server drops every button except jump from the commands of a player whose userinfo says they are
// in the console or away. Send what it will act on, so that prediction replays the same commands,
// and keep doing so until the setinfo that clears the flag is on its way.
static void CL_DropChatButtons(usercmd_t *cmd)
{
	chat_buttons_pending = CL_MaskChatButtons(cmd);
}

static short CL_AddMove(short move, int add)
{
	return (short)bound(-32768, move + add, 32767);
}

// Fills cmd with what CL_SendCmd would build now, before CSQC_Input_Frame, without consuming input,
// and returns its length in seconds: the time that no built command covers yet.
// Mouse and joystick movement is that of the last built command. Turns by held look keys and by
// Cam_Track are left out.
float CL_PendingCmd(usercmd_t *cmd)
{
	double length;

	memset(cmd, 0, sizeof(*cmd));

	CL_KeyMove(cmd, CL_PeekKeyState);

	cmd->forwardmove = CL_AddMove(cmd->forwardmove, device_move[0]);
	cmd->sidemove = CL_AddMove(cmd->sidemove, device_move[1]);
	cmd->upmove = CL_AddMove(cmd->upmove, device_move[2]);

	// as Cam_Track for a tracking spectator
	if (cl.spectator && cl.autocam && cl.spec_locked) {
		cmd->forwardmove = cmd->sidemove = cmd->upmove = 0;
	}

	if (cl_easyaircontrol.value && !cl.onground && cl.waterlevel < 2 && cl.standby)
		CL_EasyAirControl(cmd);

	if ((movevars.safestrafe > 0 || cl_safestrafe.value > 0) && !cl.spectator) {
		int pending_frames = cl.safestrafe.pending_frames;
		float pending_direction = cl.safestrafe.pending_direction;
		int stop_frames = cl.safestrafe.stop_frames;
		float last_sidemove = cl.safestrafe.last_sidemove;

		CL_ApplySafestrafe(cmd);

		cl.safestrafe.pending_frames = pending_frames;
		cl.safestrafe.pending_direction = pending_direction;
		cl.safestrafe.stop_frames = stop_frames;
		cl.safestrafe.last_sidemove = last_sidemove;
	}

	CL_FillMove(cmd);
	CL_MaskChatButtons(cmd);
	if (!CL_SessionIsActive()) {
		cmd->forwardmove = cmd->sidemove = cmd->upmove = 0;
		cmd->buttons = cmd->impulse = cmd->impulse_pred = 0;
	}

	length = extraphysframetime + extramsec / 1000;
	if (physframe && finishmove_framecount != cls.framecount) {
		// this physics frame's time, until its command is built
		length += CL_MoveFrameTime();
	}
	length = max(0, length);
	if ((int)(length * 1000) > 250) {
		length = 0.1; // as CL_FinishMove
	}
	cmd->msec = (byte)(length * 1000);

	return (float)length;
}

void CL_SendCmd(void)
{
	sizebuf_t buf;
	byte data[1024];

	usercmd_t* cmd, * oldcmd;
	int i, checksumIndex, lost;

	qbool dontdrop;
	static float pps_balance = 0;
	static int dropcount = 0;

	if (cls.demoplayback && !cls.mvdplayback) {
		CL_CalcNet();
		return; // sendcmds come from the demo
	}

#ifdef FTE_PEXT_CHUNKEDDOWNLOADS
	CL_SendChunkDownloadReq();
#endif

	// save this command off for prediction
	i = cls.netchan.outgoing_sequence & UPDATE_MASK;
	cmd = &cl.frames[i].cmd;
	cl.frames[i].senttime = cls.realtime;
	cl.frames[i].receivedtime = -1;		// we haven't gotten a reply yet

	// update network stats table
	i = cls.netchan.outgoing_sequence & NETWORK_STATS_MASK;
	network_stats[i].delta = 0;     // filled-in later
	network_stats[i].sentsize = 0;  // filled-in later
	network_stats[i].senttime = cls.realtime;
	network_stats[i].receivedtime = -1;

	// get basic movement from keyboard
	CL_BaseMove(cmd);

	// allow mice or other external controllers to add to the move

	qbool physics_frame = (cl_independentPhysics.value == 0 ||
		(physframe && cl_independentPhysics.value != 0));

	if (physics_frame) {
		usercmd_t keymove = *cmd;

		IN_Move(cmd);
		device_move[0] = cmd->forwardmove - keymove.forwardmove;
		device_move[1] = cmd->sidemove - keymove.sidemove;
		device_move[2] = cmd->upmove - keymove.upmove;
	}
	else {
		device_move[0] = device_move[1] = device_move[2] = 0;
	}

	// if we are spectator, try autocam
	if (cl.spectator) {
		Cam_Track(cmd);
	}

	if (cl_easyaircontrol.value && !(cl.onground) && !(cl.waterlevel >= 2) && cl.standby)
		CL_EasyAirControl(cmd);

	// Apply safestrafe if enabled on server
	if ((movevars.safestrafe > 0 || cl_safestrafe.value > 0) && !cl.spectator)
		CL_ApplySafestrafe(cmd);

	CL_PrintSafestrafeFrames(cmd);

	CL_FinishMove(cmd);

	Cam_FinishMove(cmd);
	if (!CL_SessionIsActive()) {
		cmd->forwardmove = cmd->sidemove = cmd->upmove = 0;
		cmd->buttons = cmd->impulse = cmd->impulse_pred = 0;
	}

	if (cls.mvdplayback) {
		cmdtime_msec += cmd->msec;
		CL_CalcPlayerFPS(&cl.players[cl.playernum], cmd->msec);
		cls.netchan.outgoing_sequence++;
		return;
	}

	CL_SpraysUploadNext();

	// Live path only, current frame only: the two backup frames below are not
	// passed to the module. Record after CSQC_Input_Frame so the #345 history
	// holds the cmd as modified.
	CL_DropChatButtons(cmd);
	CSQC_Client_InputFrame(cmd);
	CL_DropChatButtons(cmd);
	if (!CL_SessionIsActive()) {
		cmd->forwardmove = cmd->sidemove = cmd->upmove = 0;
		cmd->buttons = cmd->impulse = cmd->impulse_pred = 0;
	}
	CSQC_Client_RecordInput(cmd);
	// Interpolation must use the duration that CSQC left in the sent command.
	cmdtime_msec += cmd->msec;

	SZ_Init(&buf, data, sizeof(data));

	SZ_Write(&buf, cls.cmdmsg.data, cls.cmdmsg.cursize);

	if (cls.cmdmsg.overflowed) {
		Com_DPrintf("cls.cmdmsg overflowed\n");
	}

	SZ_Clear(&cls.cmdmsg);

	// begin a client move command
	MSG_WriteByte(&buf, clc_move);

	// save the position for a checksum byte
	checksumIndex = buf.cursize;
	MSG_WriteByte(&buf, 0);

	// write our lossage percentage
	lost = CL_CalcNet();
	MSG_WriteByte(&buf, (byte)lost);

	// send this and the previous two cmds in the message, so if the last packet was dropped, it can be recovered
	dontdrop = false;

	i = (cls.netchan.outgoing_sequence - 2) & UPDATE_MASK;
	cmd = &cl.frames[i].cmd;

	if (cl_c2sImpulseBackup.value >= 2) {
		dontdrop = dontdrop || cmd->impulse;
	}

	MSG_WriteDeltaUsercmd(&buf, &nullcmd, cmd, cls.mvdprotocolextensions1);
	oldcmd = cmd;

	i = (cls.netchan.outgoing_sequence - 1) & UPDATE_MASK;
	cmd = &cl.frames[i].cmd;

	if (cl_c2sImpulseBackup.value >= 3) {
		dontdrop = dontdrop || cmd->impulse;
	}

	MSG_WriteDeltaUsercmd(&buf, oldcmd, cmd, cls.mvdprotocolextensions1);
	oldcmd = cmd;

	i = (cls.netchan.outgoing_sequence) & UPDATE_MASK;
	cmd = &cl.frames[i].cmd;
	if (cl_c2sImpulseBackup.value >= 1)
		dontdrop = dontdrop || cmd->impulse;
	MSG_WriteDeltaUsercmd(&buf, oldcmd, cmd, cls.mvdprotocolextensions1);

	// calculate a checksum over the move commands
	buf.data[checksumIndex] = COM_BlockSequenceCRCByte(
		buf.data + checksumIndex + 1, buf.cursize - checksumIndex - 1,
		cls.netchan.outgoing_sequence);

	// request delta compression of entities
	if (!(cls.fteprotocolextensions2 & FTE_PEXT2_REPLACEMENTDELTAS)
		&& cls.netchan.outgoing_sequence - cl.validsequence >= UPDATE_BACKUP - 1) {
		cl.validsequence = 0;
		cl.delta_sequence = 0;
	}

	if (cl.delta_sequence && !cl_nodelta.value && cls.state == ca_active) {
		cl.frames[cls.netchan.outgoing_sequence & UPDATE_MASK].delta_sequence = cl.delta_sequence;
		MSG_WriteByte(&buf, clc_delta);
		MSG_WriteByte(&buf, cl.delta_sequence & 255);

		// network stats table
		network_stats[cls.netchan.outgoing_sequence & NETWORK_STATS_MASK].delta = 1;
	}
	else {
		cl.frames[cls.netchan.outgoing_sequence & UPDATE_MASK].delta_sequence = -1;
	}

	if (cls.demorecording) {
		CL_WriteDemoCmd(cmd);
	}

	if (cl_c2spps.value) {
		pps_balance += cls.frametime;
		// never drop more than 2 messages in a row -- that'll cause PL
		// and don't drop if one of the last two movemessages have an impulse
		if (pps_balance > 0 || dropcount >= 2 || dontdrop) {
			float	pps;
			pps = cl_c2spps.value;
			if (pps < 10) pps = 10;
			if (pps > 72) pps = 72;
			pps_balance -= 1 / pps;
			// bound pps_balance. FIXME: is there a better way?
			if (pps_balance > 0.1) pps_balance = 0.1;
			if (pps_balance < -0.1) pps_balance = -0.1;
			dropcount = 0;
		}
		else {
			// don't count this message when calculating PL
			cl.frames[i].receivedtime = -3;
			// drop this message
			cls.netchan.outgoing_sequence++;
			dropcount++;
			return;
		}
	}
	else {
		pps_balance = 0;
		dropcount = 0;
	}

#ifdef FTE_PEXT2_VOICECHAT
	S_Voip_Transmit(clc_voicechat, &buf);
#endif

	cl.frames[cls.netchan.outgoing_sequence & UPDATE_MASK].sentsize = buf.cursize + 8;    // 8 = PACKET_HEADER
	// network stats table
	network_stats[cls.netchan.outgoing_sequence & NETWORK_STATS_MASK].sentsize = buf.cursize + 8;

	//send duplicated packets, if set
	cls.netchan.dupe = bound(0, cl_c2sdupe.value, MAX_DUPLICATE_PACKETS);

	// deliver the message
	Netchan_Transmit(&cls.netchan, buf.cursize, buf.data);
}

void CL_InitInput(void)
{
	Cmd_AddCommand("+moveup", IN_UpDown);
	Cmd_AddCommand("-moveup", IN_UpUp);
	Cmd_AddCommand("+movedown", IN_DownDown);
	Cmd_AddCommand("-movedown", IN_DownUp);
	Cmd_AddCommand("+left", IN_LeftDown);
	Cmd_AddCommand("-left", IN_LeftUp);
	Cmd_AddCommand("+right", IN_RightDown);
	Cmd_AddCommand("-right", IN_RightUp);
	Cmd_AddCommand("+forward", IN_ForwardDown);
	Cmd_AddCommand("-forward", IN_ForwardUp);
	Cmd_AddCommand("+back", IN_BackDown);
	Cmd_AddCommand("-back", IN_BackUp);
	Cmd_AddCommand("+lookup", IN_LookupDown);
	Cmd_AddCommand("-lookup", IN_LookupUp);
	Cmd_AddCommand("+lookdown", IN_LookdownDown);
	Cmd_AddCommand("-lookdown", IN_LookdownUp);
	Cmd_AddCommand("+strafe", IN_StrafeDown);
	Cmd_AddCommand("-strafe", IN_StrafeUp);
	Cmd_AddCommand("+moveleft", IN_MoveleftDown);
	Cmd_AddCommand("-moveleft", IN_MoveleftUp);
	Cmd_AddCommand("+moveright", IN_MoverightDown);
	Cmd_AddCommand("-moveright", IN_MoverightUp);
	Cmd_AddCommand("+speed", IN_SpeedDown);
	Cmd_AddCommand("-speed", IN_SpeedUp);
	Cmd_AddCommand("+attack", IN_AttackDown);
	Cmd_AddCommand("-attack", IN_AttackUp);
	Cmd_AddCommand("+fire", IN_FireDown);
	Cmd_AddCommand("-fire", IN_FireUp);
	Cmd_AddCommand("+fire_ar", IN_FireDown);
	Cmd_AddCommand("-fire_ar", IN_FireUp);
	Cmd_AddCommand("+attack2", IN_Attack2Down);
	Cmd_AddCommand("-attack2", IN_Attack2Up);
	Cmd_AddCommand("+use", IN_UseDown);
	Cmd_AddCommand("-use", IN_UseUp);
	Cmd_AddCommand("+jump", IN_JumpDown);
	Cmd_AddCommand("-jump", IN_JumpUp);
	Cmd_AddCommand("impulse", IN_Impulse);
	Cmd_AddCommand("weapon", IN_Weapon);
	Cmd_AddCommand("+klook", IN_KLookDown);
	Cmd_AddCommand("-klook", IN_KLookUp);
	Cmd_AddCommand("+mlook", IN_MLookDown);
	Cmd_AddCommand("-mlook", IN_MLookUp);
	Cmd_AddCommand("rotate", CL_Rotate_f);

	Cvar_SetCurrentGroup(CVAR_GROUP_INPUT_KEYBOARD);

	Cvar_Register(&cl_smartjump);
	Cvar_Register(&cl_weaponhide);
	Cvar_Register(&cl_weaponpreselect);
	Cvar_Register(&cl_weaponforgetorder);
	Cvar_Register(&cl_weaponhide_axe);
	Cvar_Register(&cl_upspeed);
	Cvar_Register(&cl_forwardspeed);
	Cvar_Register(&cl_backspeed);
	Cvar_Register(&cl_safestrafe);
	Cvar_Register(&cl_safestrafe_print);
	Cvar_Register(&cl_safeswitch);
	Cvar_Register(&cl_safeswitch_order);
	Cvar_Register(&cl_sidespeed);
	Cvar_Register(&cl_smartspawn);
	Cvar_Register(&cl_movespeedkey);
	Cvar_Register(&cl_yawspeed);
	Cvar_Register(&cl_pitchspeed);
	Cvar_Register(&cl_autohop);
	Cvar_Register(&cl_anglespeedkey);
	Cvar_Register(&cl_socd);
	Cvar_Register(&cl_easyaircontrol);
	Cvar_Register(&cl_delay_input);

	Cvar_SetCurrentGroup(CVAR_GROUP_INPUT_MISC);
	Cvar_Register(&lookspring);
	Cvar_Register(&lookstrafe);
	Cvar_Register(&sensitivity);
	Cvar_Register(&freelook);

	Cvar_SetCurrentGroup(CVAR_GROUP_MENU);
	Cvar_Register(&cursor_sensitivity);

	Cvar_SetCurrentGroup(CVAR_GROUP_INPUT_MOUSE);
	Cvar_Register(&m_pitch);
	Cvar_Register(&m_yaw);
	Cvar_Register(&m_forward);
	Cvar_Register(&m_side);
	Cvar_Register(&m_accel);
	Cvar_Register(&m_accel_power);
	Cvar_Register(&m_accel_offset);
	Cvar_Register(&m_accel_senscap);
	Cvar_Register(&m_accel_type);
	Cvar_Register(&m_accel_legacy);
	Cvar_Register(&m_accel_classic_offset);
	Cvar_Register(&m_accel_classic_accel);
	Cvar_Register(&m_accel_classic_exponent);
	Cvar_Register(&m_accel_classic_cap);
	Cvar_Register(&m_accel_linear_offset);
	Cvar_Register(&m_accel_linear_accel);
	Cvar_Register(&m_accel_linear_cap);
	Cvar_Register(&m_accel_natural_offset);
	Cvar_Register(&m_accel_natural_accel);
	Cvar_Register(&m_accel_natural_limit);
	Cvar_Register(&m_accel_jump_input);
	Cvar_Register(&m_accel_jump_output);
	Cvar_Register(&m_accel_jump_smooth);
	Cvar_Register(&m_accel_sync_speed);
	Cvar_Register(&m_accel_sync_motivity);
	Cvar_Register(&m_accel_sync_smooth);
	Cvar_Register(&m_accel_sync_gamma);
	Cvar_Register(&m_accel_sync_min);
	Cvar_Register(&m_accel_sync_max);
	Cvar_Register(&m_accel_power_scale);
	Cvar_Register(&m_accel_power_exponent);
	Cvar_Register(&m_accel_power_offset);
	Cvar_Register(&m_accel_power_cap);
	Cvar_Register(&m_accel_custom_points);
	Cvar_Register(&m_accel_smooth);
	Cvar_Register(&m_accel_smooth_halflife);
	Cvar_Register(&m_accel_cap_type);
	Cvar_Register(&m_accel_distance_mode);
	Cvar_Register(&m_showspeed);

	Cvar_SetCurrentGroup(CVAR_GROUP_NETWORK);
	Cvar_Register(&cl_nodelta);
	Cvar_Register(&cl_c2sImpulseBackup);
	Cvar_Register(&cl_c2spps);
	Cvar_Register(&cl_c2sdupe);
	Cvar_ResetCurrentGroup();

#ifdef JSS_CAM
	Cvar_SetCurrentGroup(CVAR_GROUP_SPECTATOR);
	Cvar_Register(&cam_zoomspeed);
	Cvar_Register(&cam_zoomaccel);
	Cvar_ResetCurrentGroup();
#endif // JSS_CAM
}

void IN_ClearProtectedKeys(void)
{
	// Pretend the user entered -moveleft etc at the console
	KeyUp_common(&in_up, VOID_KEY);
	KeyUp_common(&in_down, VOID_KEY);
	KeyUp_common(&in_left, VOID_KEY);
	KeyUp_common(&in_right, VOID_KEY);
	KeyUp_common(&in_forward, VOID_KEY);
	KeyUp_common(&in_back, VOID_KEY);
	KeyUp_common(&in_lookup, VOID_KEY);
	KeyUp_common(&in_lookdown, VOID_KEY);
	KeyUp_common(&in_moveleft, VOID_KEY);
	KeyUp_common(&in_moveright, VOID_KEY);
}
