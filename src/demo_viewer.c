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

// Engine side of the ImGui demo viewer (drawn by menu_imgui.cpp).
// Collects the kills of the demo being played, builds a top-down map of the
// world model's floors, and gives the viewer seeking and speed control.

#include "quakedef.h"
#include "gl_model.h"
#include "menu.h"
#include "vx_tracker.h"
#include "sbar.h"
#include "menu_ui_bridge.h"

#define VIEWER_MAX_KILLS 4096

void MUI_PlainText(char *dst, const char *src, size_t size);
float CL_GetDemoLength(void);

typedef enum {
	SCAN_IDLE,      // nothing to do
	SCAN_FORWARD,   // seeking to the end of the demo, collecting kills on the way
	SCAN_RETURN     // going back to where the viewer was opened
} scan_state_t;

static struct {
	char demoname[MAX_OSPATH];
	mui_viewer_kill_t kills[VIEWER_MAX_KILLS];
	int kill_count;
	scan_state_t scan;
	qbool scanned;
	qbool scan_pending;      // asked for before the demo was active
	double scan_return_time;
	float paused_speed;

	// top-down map of the current world model
	const model_t *map_model;
	mui_viewer_map_t map;
	float *map_xy;
	float *map_z;
	int *map_first;
	int *map_verts;
	float *wall_xyz, *wall_normal;
	int *wall_first, *wall_verts;
	unsigned int map_revision;
} viewer;

static qbool viewer_speed_set;             // the viewer changed cl_demospeed
static double viewer_match_start = -1;   // demo seconds of the countdown end, -1 unknown

// Heatmap: alive player positions every VIEWER_SAMPLE_STEP demo seconds.
#define VIEWER_SAMPLE_STEP 0.2
#define VIEWER_MAX_SAMPLES (1 << 19)
static mui_viewer_sample_t *viewer_samples;
static int viewer_sample_count;
static double viewer_sample_last[MAX_CLIENTS];

#define VIEWER_MAX_ITEMS 4096
static mui_viewer_item_t viewer_items[VIEWER_MAX_ITEMS];
static int viewer_item_count;

static int director_slots[4], director_n;   // camera director lineup
static void DemoViewer_AutoFrame(void);
int MUI_Viewer_AutoState(void);

// split screen views seen during the last frame (center as a screen fraction, player)
static struct { float cx, cy; int slot; } viewer_views[4];
static int viewer_view_count;

qbool CL_MultiviewGetCrosshairCoordinates(qbool use_screen_coords, float *cross_x, float *cross_y, qbool *half_size);

void DemoViewer_RecordView(void)
{
	float x, y;
	qbool half;
	int v = CL_MultiviewCurrentView() - 1;
	if (v < 0 || v >= 4 || !CL_MultiviewGetCrosshairCoordinates(true, &x, &y, &half)) {
		return;
	}
	viewer_views[v].cx = x / VID_RenderWidth2D();
	viewer_views[v].cy = y / VID_RenderHeight2D();
	viewer_views[v].slot = cl.spec_track;
	viewer_view_count = CL_MultiviewActiveViews();
}

int MUI_Viewer_Views(float rects[4][4], int slots[4])
{
	int i, n = viewer_view_count;
	if (!CL_MultiviewEnabled() || CL_MultiviewInsetEnabled() || n < 2 || n > 4) {
		return 0;
	}
	for (i = 0; i < n; i++) {
		// 2 views: side by side (cl_mvsidebyside) or stacked full width; 3: the top one full width; else quarters
		qbool side = n == 2 && cl_mvsidebyside.integer;
		qbool wide = !side && (n == 2 || (n == 3 && fabs(viewer_views[i].cx - 0.5f) < 0.05f));
		float w = wide ? 1.0f : 0.5f, h = side ? 1.0f : 0.5f;
		rects[i][0] = viewer_views[i].cx - w / 2;
		rects[i][1] = viewer_views[i].cy - h / 2;
		rects[i][2] = w;
		rects[i][3] = h;
		slots[i] = viewer_views[i].slot;
	}
	return n;
}

static void DemoViewer_ClearSamples(void)
{
	int i;
	director_n = 0;
	viewer_item_count = 0;
	viewer_sample_count = 0;
	for (i = 0; i < MAX_CLIENTS; i++) {
		viewer_sample_last[i] = -1000;
	}
}

// Spectating on a server (broadcast_viewer without QTV): only the followed player's
// stats come from the server; the rest is KTX team info (//tinfo) when it is sent.
static qbool DemoViewer_Observe(void)
{
	return !cls.demoplayback && cls.state == ca_active && cl.spectator;
}

static double DemoViewer_Time(void)
{
	if (DemoViewer_Observe()) {
		return cls.realtime;
	}
	if (!cls.demoplayback || demostarttime < 0) {
		return 0;
	}
	return max(0, cls.demotime - demostarttime);
}

// Time of the message being parsed: while seeking, cls.demotime is the seek target.
static double DemoViewer_PacketTime(void)
{
	if (DemoViewer_Observe()) {
		return cls.realtime;
	}
	if (!cls.demoplayback || demostarttime < 0) {
		return 0;
	}
	return max(0, cls.demopackettime - demostarttime);
}

static void DemoViewer_Reset(void)
{
	viewer.kill_count = 0;
	viewer.scan = SCAN_IDLE;
	viewer.scanned = false;
	viewer.scan_pending = false;
	viewer.paused_speed = 0;
}

// A new demo resets everything (a rewind replays the same demo, so it keeps the kills).
static void DemoViewer_CheckDemo(void)
{
	const char *key = cls.demoplayback ? cls.demoname : DemoViewer_Observe() ? va("observe:%s", cls.servername) : "";

	if (!key[0]) {
		if (viewer.demoname[0]) {
			viewer.demoname[0] = 0;
			DemoViewer_Reset();
		}
		return;
	}
	if (strcmp(viewer.demoname, key)) {
		strlcpy(viewer.demoname, key, sizeof(viewer.demoname));
		DemoViewer_Reset();
		viewer_match_start = -1;
		DemoViewer_ClearSamples();
		// cl_demospeed is archived: a speed the viewer picked in the last demo must not
		// carry over (a speed the player set himself is left alone)
		if (viewer_speed_set && cl_demospeed.value != 1) {
			viewer_speed_set = false;
			Cvar_SetValue(&cl_demospeed, 1);
		}
	}
}

// Countdown over (cl_parse.c): remember where the match clock starts in this demo.
void DemoViewer_MatchStart(void)
{
	if (cls.demoplayback || DemoViewer_Observe()) {
		viewer_match_start = DemoViewer_PacketTime();
	}
}

static void DemoViewer_CopyName(char *out, size_t size, int slot)
{
	if (slot < 0 || slot >= MAX_CLIENTS) {
		out[0] = 0;
		return;
	}
	MUI_PlainText(out, cl.players[slot].name, size);
}

// Called by fragstats.c for every obituary. Rewinding replays the start of the demo,
// so the same kill can be reported more than once: keep the list sorted and unique.
void DemoViewer_AddKill(int killer, int victim, int weapon, int type)
{
	mui_viewer_kill_t *k;
	double t;
	int i;

	if ((!cls.demoplayback || cls.nqdemoplayback) && !DemoViewer_Observe()) {
		return;
	}
	DemoViewer_CheckDemo();

	t = DemoViewer_PacketTime();
	for (i = viewer.kill_count - 1; i >= 0 && viewer.kills[i].time > t - 0.05; i--) {
		k = &viewer.kills[i];
		if (fabs(k->time - t) < 0.05 && k->killer_slot == killer && k->victim_slot == victim && k->type == type) {
			return;
		}
	}
	if (viewer.kill_count >= VIEWER_MAX_KILLS) {
		return;
	}

	// insertion point: after every kill at or before t
	for (i = viewer.kill_count; i > 0 && viewer.kills[i - 1].time > t; i--) {
		;
	}
	memmove(&viewer.kills[i + 1], &viewer.kills[i], (viewer.kill_count - i) * sizeof(viewer.kills[0]));
	viewer.kill_count++;

	k = &viewer.kills[i];
	memset(k, 0, sizeof(*k));
	k->time = t;
	k->type = type;
	k->killer_slot = killer;
	k->victim_slot = victim;
	k->weapon_index = weapon;
	if (killer >= 0 && killer < MAX_CLIENTS) {
		int items = cl.players[killer].stats[STAT_ITEMS];
		k->powerups = ((items & IT_QUAD) ? MUI_POWERUP_QUAD : 0) | ((items & IT_INVULNERABILITY) ? MUI_POWERUP_PENT : 0);
	}
	DemoViewer_CopyName(k->killer, sizeof(k->killer), killer);
	DemoViewer_CopyName(k->victim, sizeof(k->victim), victim);
	if (killer >= 0 && killer < MAX_CLIENTS) {
		k->killer_color = Sbar_ColorForMap(cl.players[killer].topcolor);
	}
	if (victim >= 0 && victim < MAX_CLIENTS) {
		k->victim_color = Sbar_ColorForMap(cl.players[victim].topcolor);
	}
	// fragfile short names can carry colour codes ("rl &c06fQ&r"): plain text only
	MUI_PlainText(k->weapon, weapon >= 0 && GetWeaponTextName(weapon) ? GetWeaponTextName(weapon) : "", sizeof(k->weapon));
}

//
// map
//

static void DemoViewer_FreeMap(void)
{
	Q_free(viewer.map_xy);
	Q_free(viewer.map_z);
	Q_free(viewer.map_first);
	Q_free(viewer.map_verts);
	Q_free(viewer.wall_xyz);
	Q_free(viewer.wall_normal);
	Q_free(viewer.wall_first);
	Q_free(viewer.wall_verts);
	memset(&viewer.map, 0, sizeof(viewer.map));
	viewer.map_model = NULL;
}

static const float *DemoViewer_SurfaceVertex(const model_t *m, const msurface_t *s, int i)
{
	int lindex = m->surfedges[s->firstedge + i];
	const medge_t *e = &m->edges[lindex >= 0 ? lindex : -lindex];
	return m->vertexes[lindex >= 0 ? e->v[0] : e->v[1]].position;
}

// Floors of the world (surfaces facing up), projected from above.
static void DemoViewer_BuildMap(const model_t *m)
{
	int i, j, polys = 0, verts = 0, first, last;
	qbool have_bounds = false;

	DemoViewer_FreeMap();
	viewer.map_model = m;
	viewer.map.revision = ++viewer.map_revision;
	if (!m || !m->surfaces || !m->surfedges) {
		return;
	}

	first = m->firstmodelsurface;
	last = first + m->nummodelsurfaces;

	for (i = first; i < last; i++) {
		const msurface_t *s = &m->surfaces[i];
		float nz = s->plane->normal[2] * ((s->flags & SURF_PLANEBACK) ? -1 : 1);
		if (nz < 0.7f || (s->flags & SURF_DRAWSKY) || s->numedges < 3) {
			continue;
		}
		polys++;
		verts += s->numedges;
	}
	if (!polys) {
		return;
	}

	viewer.map_xy = Q_malloc(verts * 2 * sizeof(float));
	viewer.map_z = Q_malloc(polys * sizeof(float));
	viewer.map_first = Q_malloc(polys * sizeof(int));
	viewer.map_verts = Q_malloc(polys * sizeof(int));

	polys = verts = 0;
	for (i = first; i < last; i++) {
		const msurface_t *s = &m->surfaces[i];
		float nz = s->plane->normal[2] * ((s->flags & SURF_PLANEBACK) ? -1 : 1);
		float z = 0;
		if (nz < 0.7f || (s->flags & SURF_DRAWSKY) || s->numedges < 3) {
			continue;
		}
		viewer.map_first[polys] = verts;
		viewer.map_verts[polys] = s->numedges;
		for (j = 0; j < s->numedges; j++) {
			const float *v = DemoViewer_SurfaceVertex(m, s, j);
			viewer.map_xy[verts * 2] = v[0];
			viewer.map_xy[verts * 2 + 1] = v[1];
			z += v[2];
			verts++;
			if (!have_bounds) {
				VectorCopy(v, viewer.map.mins);
				VectorCopy(v, viewer.map.maxs);
				have_bounds = true;
			}
			else {
				int k;
				for (k = 0; k < 3; k++) {
					viewer.map.mins[k] = min(viewer.map.mins[k], v[k]);
					viewer.map.maxs[k] = max(viewer.map.maxs[k], v[k]);
				}
			}
		}
		viewer.map_z[polys] = z / s->numedges;
		polys++;
	}

	viewer.map.poly_count = polys;
	viewer.map.poly_first = viewer.map_first;
	viewer.map.poly_verts = viewer.map_verts;
	viewer.map.poly_z = viewer.map_z;
	viewer.map.xy = viewer.map_xy;

	// walls (not floors, not ceilings, not sky) for the 3D view
	polys = verts = 0;
	for (i = first; i < last; i++) {
		const msurface_t *s = &m->surfaces[i];
		float nz = s->plane->normal[2] * ((s->flags & SURF_PLANEBACK) ? -1 : 1);
		if (nz >= 0.7f || nz <= -0.7f || (s->flags & SURF_DRAWSKY) || s->numedges < 3) {
			continue;
		}
		polys++;
		verts += s->numedges;
	}
	if (!polys) {
		return;
	}
	viewer.wall_xyz = Q_malloc(verts * 3 * sizeof(float));
	viewer.wall_normal = Q_malloc(polys * 3 * sizeof(float));
	viewer.wall_first = Q_malloc(polys * sizeof(int));
	viewer.wall_verts = Q_malloc(polys * sizeof(int));
	polys = verts = 0;
	for (i = first; i < last; i++) {
		const msurface_t *s = &m->surfaces[i];
		float sign = (s->flags & SURF_PLANEBACK) ? -1 : 1;
		float nz = s->plane->normal[2] * sign;
		if (nz >= 0.7f || nz <= -0.7f || (s->flags & SURF_DRAWSKY) || s->numedges < 3) {
			continue;
		}
		viewer.wall_first[polys] = verts;
		viewer.wall_verts[polys] = s->numedges;
		for (j = 0; j < 3; j++) {
			viewer.wall_normal[polys * 3 + j] = s->plane->normal[j] * sign;
		}
		for (j = 0; j < s->numedges; j++) {
			VectorCopy(DemoViewer_SurfaceVertex(m, s, j), &viewer.wall_xyz[verts * 3]);
			verts++;
		}
		polys++;
	}
	viewer.map.wall_count = polys;
	viewer.map.wall_first = viewer.wall_first;
	viewer.map.wall_verts = viewer.wall_verts;
	viewer.map.wall_xyz = viewer.wall_xyz;
	viewer.map.wall_normal = viewer.wall_normal;
}

const mui_viewer_map_t *MUI_Viewer_Map(void)
{
	const model_t *m = (cls.state >= ca_onserver) ? cl.worldmodel : NULL;
	if (m != viewer.map_model) {
		DemoViewer_BuildMap(m);
	}
	return &viewer.map;
}

//
// bridge
//

void MUI_Viewer_Status(mui_viewer_status_t *out)
{
	float length;

	DemoViewer_CheckDemo();
	memset(out, 0, sizeof(*out));
	out->active = (cls.demoplayback && !cls.nqdemoplayback) || DemoViewer_Observe();
	if (!out->active) {
		return;
	}
	out->live = cls.mvdplayback == QTV_PLAYBACK || DemoViewer_Observe();
	out->observe = DemoViewer_Observe();
	if (out->live) {
		out->tracked = cl.spectator ? Cam_TrackNum() : cl.playernum;
		out->kill_count = viewer.kill_count;
		strlcpy(out->map, host_mapname.string, sizeof(out->map));
		out->time = DemoViewer_Time();
		out->match_start = viewer_match_start;
		out->speed = 1;
		out->mvd = true;
		return;
	}
	length = CL_GetDemoLength();
	out->length = length > 0 ? length : 0;
	out->time = DemoViewer_Time();
	out->match_start = viewer_match_start;
	out->speed = Demo_GetSpeed();
	out->paused = out->speed == 0;
	out->seeking = cls.demoseeking != DST_SEEKING_NONE || cls.demorewinding;
	out->scanning = viewer.scan != SCAN_IDLE;
	out->scanned = viewer.scanned;
	out->scan_progress = (out->length > 0 && viewer.scan == SCAN_FORWARD) ? min(1.0, DemoViewer_PacketTime() / out->length) : 0;
	out->mvd = cls.mvdplayback != 0;
	out->tracked = cl.spectator ? Cam_TrackNum() : cl.playernum;
	out->kill_count = viewer.kill_count;
	strlcpy(out->map, host_mapname.string, sizeof(out->map));
	strlcpy(out->demo, COM_SkipPath(cls.demoname), sizeof(out->demo));
}

const mui_viewer_kill_t *MUI_Viewer_Kills(int *count)
{
	DemoViewer_CheckDemo();
	*count = viewer.kill_count;
	return viewer.kills;
}

int MUI_Viewer_Players(mui_viewer_player_t *out, int max_players)
{
	const player_state_t *state = cl.frames[cl.parsecount & UPDATE_MASK].playerstate;
	int i, n = 0;

	extern ti_player_t ti_clients[MAX_CLIENTS];
	qbool observe = DemoViewer_Observe();
	int tracked = observe ? Cam_TrackNum() : -1;

	if ((!cls.demoplayback && !observe) || cls.state < ca_active) {
		return 0;
	}
	for (i = 0; i < MAX_CLIENTS && n < max_players; i++) {
		const player_info_t *info = &cl.players[i];
		mui_viewer_player_t *p;
		if (!info->name[0] || info->spectator) {
			continue;
		}
		p = &out[n++];
		memset(p, 0, sizeof(*p));
		p->slot = i;
		MUI_PlainText(p->name, info->name, sizeof(p->name));
		MUI_PlainText(p->team, info->team, sizeof(p->team));
		p->frags = info->frags;
		if (cls.mvdplayback) {
			int items = info->stats[STAT_ITEMS];
			p->powerups = ((items & IT_QUAD) ? MUI_POWERUP_QUAD : 0) | ((items & IT_INVULNERABILITY) ? MUI_POWERUP_PENT : 0)
				| ((items & IT_INVISIBILITY) ? MUI_POWERUP_RING : 0);
			p->health = info->stats[STAT_HEALTH];
			p->armor = info->stats[STAT_ARMOR];
			p->armor_type = (items & IT_ARMOR3) ? 3 : (items & IT_ARMOR2) ? 2 : (items & IT_ARMOR1) ? 1 : 0;
			p->has_rl = (items & IT_ROCKET_LAUNCHER) != 0;
			p->has_lg = (items & IT_LIGHTNING) != 0;
			p->items = items;
			p->active_weapon = info->stats[STAT_ACTIVEWEAPON];
			p->ammo = info->stats[STAT_AMMO];
			p->shells = info->stats[STAT_SHELLS];
			p->nails = info->stats[STAT_NAILS];
			p->rockets = info->stats[STAT_ROCKETS];
			p->cells = info->stats[STAT_CELLS];
		}
		if (observe) {
			// followed player: exact stats; others: KTX team info if fresh
			const ti_player_t *ti = &ti_clients[i];
			qbool fresh = ti->time > 0 && r_refdef2.time - ti->time < TI_TIMEOUT;
			int items = i == tracked ? cl.stats[STAT_ITEMS] : fresh ? ti->items : 0;
			if (i == tracked || fresh) {
				p->powerups = ((items & IT_QUAD) ? MUI_POWERUP_QUAD : 0) | ((items & IT_INVULNERABILITY) ? MUI_POWERUP_PENT : 0)
					| ((items & IT_INVISIBILITY) ? MUI_POWERUP_RING : 0);
				p->armor_type = (items & IT_ARMOR3) ? 3 : (items & IT_ARMOR2) ? 2 : (items & IT_ARMOR1) ? 1 : 0;
				p->has_rl = (items & IT_ROCKET_LAUNCHER) != 0;
				p->has_lg = (items & IT_LIGHTNING) != 0;
				p->items = items;
			}
			if (i == tracked) {
				p->health = cl.stats[STAT_HEALTH];
				p->armor = cl.stats[STAT_ARMOR];
				p->active_weapon = cl.stats[STAT_ACTIVEWEAPON];
				p->ammo = cl.stats[STAT_AMMO];
				p->shells = cl.stats[STAT_SHELLS];
				p->nails = cl.stats[STAT_NAILS];
				p->rockets = cl.stats[STAT_ROCKETS];
				p->cells = cl.stats[STAT_CELLS];
			}
			else if (fresh) {
				p->health = ti->health;
				p->armor = ti->armor;
				p->shells = ti->shells;
				p->nails = ti->nails;
				p->rockets = ti->rockets;
				p->cells = ti->cells;
			}
			else {
				p->health = info->dead ? 0 : 100;   // unknown: shown as alive
			}
		}
		p->top_color = Sbar_ColorForMap(info->topcolor);
		p->bottom_color = Sbar_ColorForMap(info->bottomcolor);
		p->visible = state[i].messagenum == cl.parsecount;
		p->alive = !info->dead && (!cls.mvdplayback || info->stats[STAT_HEALTH] > 0);
		p->x = state[i].origin[0];
		p->y = state[i].origin[1];
		p->z = state[i].origin[2];
		if (observe && !p->visible && i != tracked && ti_clients[i].time > 0 && r_refdef2.time - ti_clients[i].time < TI_TIMEOUT) {
			p->x = ti_clients[i].org[0];   // out of sight: team info position
			p->y = ti_clients[i].org[1];
			p->z = ti_clients[i].org[2];
			p->visible = true;
		}
		p->yaw = state[i].viewangles[YAW];
	}
	return n;
}

void MUI_Viewer_Seek(double seconds)
{
	double length = CL_GetDemoLength();

	if (!cls.demoplayback || cls.state < ca_active || viewer.scan != SCAN_IDLE) {
		return;
	}
	if (length > 0) {
		seconds = min(seconds, length - 1);
	}
	CL_Demo_Jump(max(0, seconds), 0, DST_SEEKING_NORMAL);
}

// one player full screen: leave split screen first, then follow him
void MUI_Viewer_TrackSingle(int slot)
{
	if (cls.demoplayback || DemoViewer_Observe()) {
		Cvar_SetValue(&cl_multiview, 0);
		MUI_Viewer_Track(slot);
	}
}

void MUI_Viewer_Track(int slot)
{
	if ((cls.demoplayback || DemoViewer_Observe()) && slot >= 0 && slot < MAX_CLIENTS && cl.players[slot].name[0]) {
		// same as the track command: leave free fly too (a spectator often starts there)
		cl.autocam = CAM_TRACK;
		Cam_Lock(slot);
		cl.ideal_track = slot;
		cl.spec_locked = true;
	}
}

void MUI_Viewer_SetSpeed(float speed)
{
	viewer_speed_set = true;
	Cvar_SetValue(&cl_demospeed, bound(0, speed, 20));
}

void MUI_Viewer_TogglePause(void)
{
	float speed = Demo_GetSpeed();

	viewer_speed_set = true;

	if (speed > 0) {
		viewer.paused_speed = speed;
		Cvar_SetValue(&cl_demospeed, 0);
	}
	else {
		Cvar_SetValue(&cl_demospeed, viewer.paused_speed > 0 ? viewer.paused_speed : 1);
	}
}

// Seeks through the whole demo once so the kill list and timeline are complete,
// then returns to where the viewer was opened.
void MUI_Viewer_Scan(void)
{
	double length = CL_GetDemoLength();

	DemoViewer_CheckDemo();
	if (viewer.scan != SCAN_IDLE || viewer.scanned || !cls.demoplayback || !cls.mvdplayback
		|| cls.mvdplayback == QTV_PLAYBACK) {
		return;
	}
	if (cls.state < ca_active || cls.demoseeking || cls.demorewinding) {
		viewer.scan_pending = true;   // DemoViewer_Frame starts it later
		return;
	}
	viewer.scan_pending = false;
	if (length <= 3) {
		return;
	}
	viewer.scan_return_time = DemoViewer_Time();
	viewer.scan = SCAN_FORWARD;
	CL_Demo_Jump(length - 2, 0, DST_SEEKING_NORMAL);
}

// Every frame (from M_ImGui_Frame), whether the viewer is shown or not.
static qbool DemoViewer_KillMatches(const mui_viewer_kill_t *k, const char *filter)
{
	return !filter || !filter[0] || !strcmp(k->killer, filter) || !strcmp(k->victim, filter);
}

// Previous / next kill. Right after a step the playhead sits in the 3 s lead-in
// of that kill (or just past it), so step by index from it; otherwise pick by time.
// filter: player name, or NULL / "" for every kill. Returns the kill index or -1.
int MUI_Viewer_StepKill(int dir, const char *filter)
{
	static int last = -1;
	static char last_demo[MAX_OSPATH];
	double now = DemoViewer_Time();
	int i, pick = -1;

	if (viewer.scan != SCAN_IDLE) {
		return -1;
	}
	if (strcmp(last_demo, viewer.demoname)) {
		strlcpy(last_demo, viewer.demoname, sizeof(last_demo));
		last = -1;
	}
	if (last >= viewer.kill_count || (last >= 0 && (now < viewer.kills[last].time - 3.5 || now > viewer.kills[last].time + 1.5))) {
		last = -1;
	}

	if (last >= 0) {
		for (i = last + dir; i >= 0 && i < viewer.kill_count; i += dir) {
			if (DemoViewer_KillMatches(&viewer.kills[i], filter)) {
				pick = i;
				break;
			}
		}
	}
	else {
		for (i = 0; i < viewer.kill_count; i++) {
			if (!DemoViewer_KillMatches(&viewer.kills[i], filter)) {
				continue;
			}
			if (dir > 0 && viewer.kills[i].time > now + 0.5) {
				pick = i;
				break;
			}
			if (dir < 0 && viewer.kills[i].time < now - 0.5) {
				pick = i;
			}
		}
	}
	if (pick < 0) {
		Com_Printf("demo_viewer: no %s kill\n", dir > 0 ? "next" : "previous");
		return -1;
	}
	last = pick;
	MUI_Viewer_Track(viewer.kills[pick].killer_slot >= 0 ? viewer.kills[pick].killer_slot : viewer.kills[pick].victim_slot);
	MUI_Viewer_Seek(viewer.kills[pick].time - 3.0);
	Com_Printf("demo_viewer: kill %d/%d at %.1f (from %.1f)\n", pick + 1, viewer.kill_count, viewer.kills[pick].time, now);
	return pick;
}

static void DemoViewer_Next_f(void) { MUI_Viewer_StepKill(1, Cmd_Argc() > 1 ? Cmd_Argv(1) : NULL); }
static void DemoViewer_Prev_f(void) { MUI_Viewer_StepKill(-1, Cmd_Argc() > 1 ? Cmd_Argv(1) : NULL); }

static double viewer_open_at;   // curtime of the request, 0 = none

void MUI_Viewer_OpenOnStart(void)
{
	viewer_open_at = curtime;
}

void DemoViewer_Frame(void)
{
	DemoViewer_CheckDemo();
	DemoViewer_AutoFrame();
	if (viewer_open_at) {
		if (curtime - viewer_open_at > 30) {
			viewer_open_at = 0;   // the demo never started
		}
		else if (cls.demoplayback && cls.state >= ca_active && !cls.demoseeking && !cls.demorewinding && M_ImGui_Enabled()) {
			viewer_open_at = 0;
			M_ImGui_Open(MUI_PAGE_VIEWER);
		}
	}
	if (viewer.scan_pending && cls.demoplayback && cls.state >= ca_active && !cls.demoseeking && !cls.demorewinding) {
		MUI_Viewer_Scan();
	}
	if (viewer.scan == SCAN_IDLE) {
		return;
	}
	if (!cls.demoplayback) {
		viewer.scan = SCAN_IDLE;
		return;
	}
	if (cls.demoseeking || cls.demorewinding || cls.state < ca_active) {
		return;
	}
	if (viewer.scan == SCAN_FORWARD) {
		viewer.scan = SCAN_RETURN;
		CL_Demo_Jump(viewer.scan_return_time, 0, DST_SEEKING_NORMAL);
	}
	else {
		viewer.scan = SCAN_IDLE;
		viewer.scanned = true;
	}
}

// Typed in the console, the menu would be dropped when the console closes
// (it goes back to what was open before it): make the menu that target.
static void DemoViewer_OpenPage(void)
{
	qbool from_console = key_dest == key_console;

	M_ImGui_Open(MUI_PAGE_VIEWER);
	if (from_console) {
		key_dest_beforecon = key_menu;
	}
}

static void DemoViewer_f(void)
{
	if (!cls.demoplayback) {
		Com_Printf("demo_viewer: not playing a demo\n");
		return;
	}
	if (cls.mvdplayback == QTV_PLAYBACK) {
		Com_Printf("demo_viewer: live stream, use broadcast_viewer\n");
		return;
	}
	if (!M_ImGui_Enabled()) {
		Com_Printf("demo_viewer: needs the new menus (menu_classic 0)\n");
		return;
	}
	if (M_ImGui_IsOpen() && MenuUI_CurrentPage() == MUI_PAGE_VIEWER) {
		M_LeaveMenus();
		return;
	}
	DemoViewer_OpenPage();
}

// Team names go to the UI as plain text (a tag like "fi" + a coloured char would not
// match there), so every team comparison here uses the plain form too.
static const char *DemoViewer_Team(int slot)
{
	static char plain[4][32];
	static int next;
	char *t = plain[next++ & 3];
	MUI_PlainText(t, cl.players[slot].team, sizeof(plain[0]));
	return t;
}

// A demo the viewer can work with is playing (its HUD and key passthrough need one).
int DemoViewer_Supported(void)
{
	return (cls.demoplayback && cls.state >= ca_active) || DemoViewer_Observe();
}

// QTV stream playing (broadcast_viewer)
int MUI_ViewerLive(void)
{
	return (cls.demoplayback && cls.mvdplayback == QTV_PLAYBACK) || DemoViewer_Observe();
}

// Camera number: 1-4 = team A, 5-8 = team B (by slot order), -1 if none.
int MUI_Viewer_CameraSlot(int number)
{
	char team_a[32], team_b[32];
	int i, n = 0, want_b = number > 4, index = (number - 1) % 4;

	if (number < 1 || number > 8 || (!cls.demoplayback && !DemoViewer_Observe())) {
		return -1;
	}
	MUI_Viewer_Teams(team_a, team_b, sizeof(team_a));
	for (i = 0; i < MAX_CLIENTS; i++) {
		const player_info_t *p = &cl.players[i];
		if (!p->name[0] || p->spectator || strcmp(DemoViewer_Team(i), want_b ? team_b : team_a)) {
			continue;
		}
		if (n++ == index) {
			return i;
		}
	}
	return -1;
}

extern int MenuUI_BroadcastCommand(const char *what, const char *arg);

// viewer_cam <1-8>: that player full screen (1-4 team A, 5-8 team B)
static void DemoViewer_Cam_f(void)
{
	int slot = MUI_Viewer_CameraSlot(Q_atoi(Cmd_Argv(1)));
	if (Cmd_Argc() < 2) {
		Com_Printf("usage: viewer_cam <1-8>  (1-4 team A, 5-8 team B)\n");
		return;
	}
	if (slot < 0) {
		Com_Printf("viewer_cam: no player %s\n", Cmd_Argv(1));
		return;
	}
	MUI_Viewer_AutoTouch();
	Cvar_SetValue(&cl_multiview, 0);
	MUI_Viewer_Track(slot);
}

// viewer_auto [0|1]: auto director, toggles without an argument
static void DemoViewer_Auto_f(void)
{
	MUI_Viewer_AutoSet(Cmd_Argc() > 1 ? Q_atoi(Cmd_Argv(1)) : -1);
	Com_Printf("viewer_auto %d\n", MUI_Viewer_AutoState() ? 1 : 0);
}

// viewer_split a | b | mix | off
static void DemoViewer_Split_f(void)
{
	const char *m = Cmd_Argv(1);
	MUI_Viewer_AutoTouch();
	if (DemoViewer_Observe()) {
		Com_Printf("viewer_split: not on a server, only demos and QTV can split the screen\n");
		return;
	}
	if (!strcmp(m, "a")) MUI_Viewer_SplitTeams(1);
	else if (!strcmp(m, "b")) MUI_Viewer_SplitTeams(2);
	else if (!strcmp(m, "mix")) MUI_Viewer_SplitTeams(3);
	else if (!strcmp(m, "off")) Cvar_SetValue(&cl_multiview, 0);
	else Com_Printf("usage: viewer_split a | b | mix | off\n");
}

// viewer_map left|right|up|down|reset: turn the 3D map
static void DemoViewer_Map_f(void)
{
	if (!MenuUI_BroadcastCommand("map", Cmd_Argv(1))) {
		Com_Printf("usage: viewer_map left | right | up | down | reset\n");
	}
}

static void DemoViewer_Broadcast_f(void)
{
	MenuUI_BroadcastCommand("broadcast", Cmd_Argv(1));
}

// viewer_hud score|clock|feed|team|stats|weapons|ammo|powerup|pov|all|none
static void DemoViewer_Hud_f(void)
{
	if (Cmd_Argc() < 2 || !MenuUI_BroadcastCommand("hud", Cmd_Args())) {
		Com_Printf("usage: viewer_hud <piece> [0|1]; piece: score | clock | feed | team | stats | weapons | ammo | powerup | pov | map | map3d | heat | all | none\n");
	}
}

// viewer_panel 0 | 1 | 2: broadcast window never (binds only), on mouse move, always
static void DemoViewer_Panel_f(void)
{
	if (Cmd_Argc() < 2) {
		Com_Printf("usage: viewer_panel 0 | 1 | 2  (0 binds only, 1 shows on mouse move, 2 always)\n");
		return;
	}
	MenuUI_BroadcastCommand("panel", Cmd_Argv(1));
}

static void DemoViewer_Pause_f(void)
{
	if (cls.demoplayback && cls.mvdplayback != QTV_PLAYBACK) {
		MUI_Viewer_TogglePause();
	}
}

// broadcast_viewer: the broadcast mode over a live game (QTV for now)
static void BroadcastViewer_f(void)
{
	if (!MUI_ViewerLive()) {
		Com_Printf(cls.demoplayback ? "broadcast_viewer: a demo is playing, use demo_viewer\n"
			: "broadcast_viewer: needs a QTV stream or spectating a server\n");
		return;
	}
	if (!M_ImGui_Enabled()) {
		Com_Printf("broadcast_viewer: needs the new menus (menu_classic 0)\n");
		return;
	}
	if (M_ImGui_IsOpen() && MenuUI_CurrentPage() == MUI_PAGE_VIEWER) {
		M_LeaveMenus();
		return;
	}
	DemoViewer_OpenPage();
	MenuUI_BroadcastCommand("broadcast", "1");   // after opening: closed, it would queue broadcast_viewer again
}

void DemoViewer_Init(void)
{
	Cmd_AddCommand("viewer_panel", DemoViewer_Panel_f);
	Cmd_AddCommand("viewer_pause", DemoViewer_Pause_f);
	Cmd_AddCommand("viewer_cam", DemoViewer_Cam_f);
	Cmd_AddCommand("viewer_split", DemoViewer_Split_f);
	Cmd_AddCommand("viewer_auto", DemoViewer_Auto_f);
	Cmd_AddCommand("viewer_broadcast", DemoViewer_Broadcast_f);
	Cmd_AddCommand("viewer_hud", DemoViewer_Hud_f);
	Cmd_AddCommand("broadcast_viewer", BroadcastViewer_f);
	Cmd_AddCommand("viewer_map", DemoViewer_Map_f);
	Cmd_AddCommand("demo_viewer", DemoViewer_f);
	Cmd_AddCommand("demo_viewer_next", DemoViewer_Next_f);
	Cmd_AddCommand("demo_viewer_prev", DemoViewer_Prev_f);
}

float MUI_Viewer_CvarValue(const char *name)
{
	cvar_t *var = Cvar_Find(name);
	return var ? var->value : 0;
}

// Split screen by team: mode 1 / 2 = the four players of the first / second team,
// mode 3 = two of each, alternating. Team names come back through team_a / team_b.
extern cvar_t cl_multiview;
void CL_MultiviewSetTrackSlot(int trackSlot, int player);

int MUI_Viewer_Teams(char *team_a, char *team_b, size_t size)
{
	int i;

	team_a[0] = team_b[0] = 0;
	for (i = 0; i < MAX_CLIENTS; i++) {
		if (!cl.players[i].name[0] || cl.players[i].spectator || !cl.players[i].team[0]) {
			continue;
		}
		if (!team_a[0]) {
			strlcpy(team_a, DemoViewer_Team(i), size);
		}
		else if (!team_b[0] && strcmp(team_a, DemoViewer_Team(i))) {
			strlcpy(team_b, DemoViewer_Team(i), size);
		}
	}
	return team_a[0] && team_b[0];
}

static int DemoViewer_Lineup(int mode, int slots[4]);

int MUI_Viewer_DirectorSlots(int out[4])
{
	int i;
	if (!director_n) {
		director_n = DemoViewer_Lineup(3, director_slots);   // default: 2 + 2
	}
	for (i = 0; i < director_n; i++) {
		out[i] = director_slots[i];
	}
	return director_n;
}

void MUI_Viewer_Camera(int index)
{
	int i;
	int tmp[4];
	if (!cls.demoplayback || MUI_Viewer_DirectorSlots(tmp) < 1) {
		return;
	}
	if (index >= 0 && index < director_n) {
		Cvar_SetValue(&cl_multiview, 0);
		MUI_Viewer_Track(director_slots[index]);
		return;
	}
	Cbuf_AddText("mvd_autotrack 0; cl_chasecam 1\n");
	{
		extern cvar_t cl_mvinset;
		Cvar_SetValue(&cl_mvinset, 0);   // the inset layout ignores the chosen views
		Cvar_SetValue(&cl_mvsidebyside, 1);
	}
	Cvar_SetValue(&cl_multiview, director_n);
	for (i = 0; i < director_n; i++) {
		CL_MultiviewSetTrackSlot(i, director_slots[i]);
	}
}

static int DemoViewer_Lineup(int mode, int slots[4])
{
	char team_a[32], team_b[32];
	int a[4], b[4], na = 0, nb = 0, n = 0, i;

	if (!cls.demoplayback || !MUI_Viewer_Teams(team_a, team_b, sizeof(team_a))) {
		return 0;
	}
	for (i = 0; i < MAX_CLIENTS; i++) {
		if (!cl.players[i].name[0] || cl.players[i].spectator) {
			continue;
		}
		if (!strcmp(DemoViewer_Team(i), team_a) && na < 4) {
			a[na++] = i;
		}
		else if (!strcmp(DemoViewer_Team(i), team_b) && nb < 4) {
			b[nb++] = i;
		}
	}
	if (mode == 1) {
		for (i = 0; i < na; i++) slots[n++] = a[i];
	}
	else if (mode == 2) {
		for (i = 0; i < nb; i++) slots[n++] = b[i];
	}
	else {
		for (i = 0; i < 2; i++) {
			if (i < na) slots[n++] = a[i];
			if (i < nb) slots[n++] = b[i];
		}
	}
	return n < 2 ? 0 : n;
}

void MUI_Viewer_SplitTeams(int mode)
{
	int slots[4], n = DemoViewer_Lineup(mode, slots), i;
	if (!n) {
		return;
	}
	for (i = 0; i < n; i++) {
		director_slots[i] = slots[i];
	}
	director_n = n;
	MUI_Viewer_Camera(-1);
}

static double DemoViewer_PacketTime(void);
static qbool DemoViewer_Observe(void);
static double DemoViewer_Time(void);

// Auto director: when nobody has touched the cameras for a while, follow the player worth
// watching (powerups, fights, frags, stack) and, in a split, the best player of each
// view's team. Manual camera use hands control back for VIEWER_AUTO_IDLE seconds.
#define VIEWER_AUTO_IDLE 10.0
#define VIEWER_AUTO_HOLD 4.0
static qbool viewer_auto = true;
static double viewer_auto_touch = -1000;           // cls.realtime of the last manual camera use
static double viewer_auto_switch[4];               // per view, cls.realtime of the last cut
static int viewer_auto_stack[MAX_CLIENTS];         // health + armor seen last tick
static double viewer_auto_hurt[MAX_CLIENTS];       // demo time the player last lost health/armor

void MUI_Viewer_AutoTouch(void)
{
	viewer_auto_touch = cls.realtime;
}

int MUI_Viewer_AutoState(void)   // 0 off, 1 on and waiting, 2 directing
{
	return !viewer_auto ? 0 : cls.realtime - viewer_auto_touch < VIEWER_AUTO_IDLE ? 1 : 2;
}

void MUI_Viewer_AutoSet(int on)
{
	viewer_auto = on < 0 ? !viewer_auto : on != 0;
}

// ponytail: hand-tuned weights, expose as cvars if casters want to tune them
static float DemoViewer_AutoScore(int i, double now)
{
	int items = cl.players[i].stats[STAT_ITEMS], k;
	int health = cl.players[i].stats[STAT_HEALTH];
	float score = 0;

	if (!cl.players[i].name[0] || cl.players[i].spectator) {
		return -100000;
	}
	if (!DemoViewer_Observe()) {   // observe: only the followed player's stats are real
		if (health <= 0) {
			return -10000;
		}
		score += health + cl.players[i].stats[STAT_ARMOR];
		score += (items & (IT_ROCKET_LAUNCHER | IT_LIGHTNING)) ? 150 : 0;
		score += (items & IT_QUAD) ? 400 : 0;
		score += (items & IT_INVULNERABILITY) ? 500 : 0;
		score += now - viewer_auto_hurt[i] < 2 ? 150 : 0;   // in a fight
	}
	for (k = 0; k < viewer.kill_count; k++) {   // fragging right now
		if (viewer.kills[k].killer_slot == i && viewer.kills[k].victim_slot != i
			&& viewer.kills[k].time <= now && viewer.kills[k].time > now - 5) {
			score += 200;
		}
	}
	return score;
}

// best player of a team (plain team name) not in skip[0..nskip), -1 if none alive
static int DemoViewer_AutoBest(const char *team, const int *skip, int nskip, double now)
{
	int i, k, best = -1;
	float best_score = -5000;   // the dead (-10000) never qualify
	for (i = 0; i < MAX_CLIENTS; i++) {
		qbool used = false;
		for (k = 0; k < nskip; k++) used |= skip[k] == i;
		if (!used && !strcmp(DemoViewer_Team(i), team) && DemoViewer_AutoScore(i, now) > best_score) {
			best_score = DemoViewer_AutoScore(i, now);
			best = i;
		}
	}
	return best;
}

// Layout: one standout (powerup, clearly ahead) or a quiet moment = single view;
// action on both sides = 2 views (best of each team); a big fight = 4 views (2 + 2).
#define VIEWER_AUTO_LAYOUT_HOLD 8.0
static void DemoViewer_AutoLayout(double now)
{
	static double layout_switch = -1000;
	char team_a[32], team_b[32];
	int i, k, action = 0, want, have, top = -1, slots[4], n = 0;
	float top_score = -1e9f, second = -1e9f;

	if (DemoViewer_Observe() || !cls.mvdplayback || cls.realtime - layout_switch < VIEWER_AUTO_LAYOUT_HOLD
		|| !MUI_Viewer_Teams(team_a, team_b, sizeof(team_a))) {
		return;
	}
	for (i = 0; i < MAX_CLIENTS; i++) {
		float sc = DemoViewer_AutoScore(i, now);
		qbool fragging = false;
		if (sc < -5000) {
			continue;
		}
		for (k = 0; k < viewer.kill_count; k++) {
			fragging |= viewer.kills[k].killer_slot == i && viewer.kills[k].time <= now && viewer.kills[k].time > now - 5;
		}
		action += (now - viewer_auto_hurt[i] < 2 || fragging);
		if (sc > top_score) { second = top_score; top_score = sc; top = i; }
		else if (sc > second) second = sc;
	}
	want = top_score - second >= 300 ? 1 : action >= 4 ? 4 : action >= 2 ? 2 : 1;
	have = CL_MultiviewEnabled() ? director_n : 1;
	if (want == have) {
		return;
	}
	layout_switch = cls.realtime;
	for (k = 0; k < 4; k++) {
		viewer_auto_switch[k] = cls.realtime;
	}
	if (want == 1) {
		Cvar_SetValue(&cl_multiview, 0);
		MUI_Viewer_Track(top);
		return;
	}
	for (k = 0; k < want / 2; k++) {   // a, b, a, b like the 2 + 2 lineup
		int a = DemoViewer_AutoBest(team_a, slots, n, now);
		if (a >= 0) slots[n++] = a;
		{
			int b = DemoViewer_AutoBest(team_b, slots, n, now);
			if (b >= 0) slots[n++] = b;
		}
	}
	if (n < 2) {
		return;
	}
	for (k = 0; k < n; k++) {
		director_slots[k] = slots[k];
	}
	director_n = n;
	MUI_Viewer_Camera(-1);
}

static void DemoViewer_AutoFrame(void)
{
	static double last;
	double now;
	int i, v;

	if (!viewer_auto || !MenuUI_BroadcastActive() || cl.standby || cl.countdown || cls.demoseeking
		|| cls.realtime - last < 0.5) {
		return;
	}
	last = cls.realtime;
	now = DemoViewer_Time();
	for (i = 0; i < MAX_CLIENTS; i++) {
		int stack = cl.players[i].stats[STAT_HEALTH] + cl.players[i].stats[STAT_ARMOR];
		if (stack < viewer_auto_stack[i]) {
			viewer_auto_hurt[i] = now;
		}
		if (viewer_auto_hurt[i] > now) {
			viewer_auto_hurt[i] = -1000;   // rewound
		}
		viewer_auto_stack[i] = stack;
	}
	if (cls.realtime - viewer_auto_touch < VIEWER_AUTO_IDLE) {
		return;
	}

	DemoViewer_AutoLayout(now);
	if (CL_MultiviewEnabled() && director_n >= 2) {
		// each view keeps its team, takes that team's best player not already on screen
		for (v = 0; v < director_n; v++) {
			int cur = director_slots[v], best = cur, w;
			float best_score;
			if (cls.realtime - viewer_auto_switch[v] < VIEWER_AUTO_HOLD) {
				continue;
			}
			best_score = DemoViewer_AutoScore(cur, now) + 100;   // stay unless clearly better
			for (i = 0; i < MAX_CLIENTS; i++) {
				qbool used = false;
				for (w = 0; w < director_n; w++) used |= director_slots[w] == i;
				if (used || strcmp(DemoViewer_Team(i), DemoViewer_Team(cur))) {
					continue;
				}
				if (DemoViewer_AutoScore(i, now) > best_score) {
					best_score = DemoViewer_AutoScore(i, now);
					best = i;
				}
			}
			if (best != cur) {
				director_slots[v] = best;
				CL_MultiviewSetTrackSlot(v, best);
				viewer_auto_switch[v] = cls.realtime;
			}
		}
		return;
	}
	if (!CL_MultiviewEnabled() && cls.realtime - viewer_auto_switch[0] >= VIEWER_AUTO_HOLD) {
		int cur = cl.spec_track, best = cur;
		float best_score = (cur >= 0 && cur < MAX_CLIENTS) ? DemoViewer_AutoScore(cur, now) + 100 : -1e9f;
		for (i = 0; i < MAX_CLIENTS; i++) {
			if (DemoViewer_AutoScore(i, now) > best_score) {
				best_score = DemoViewer_AutoScore(i, now);
				best = i;
			}
		}
		if (best != cur && best >= 0) {
			MUI_Viewer_Track(best);
			viewer_auto_switch[0] = cls.realtime;
		}
	}
}

// From CL_ParsePlayerinfo for every MVD player update, scan included. A rewind
// replays times already sampled, so only times past the last sample count.
void DemoViewer_PlayerSample(int slot, const float *origin)
{
	mui_viewer_sample_t *s;
	double t;

	if (!cls.mvdplayback || slot < 0 || slot >= MAX_CLIENTS) {
		return;
	}
	if (!cl.players[slot].name[0] || cl.players[slot].spectator || cl.players[slot].stats[STAT_HEALTH] <= 0) {
		return;
	}
	DemoViewer_CheckDemo();
	t = DemoViewer_PacketTime();
	if (t < viewer_sample_last[slot] + VIEWER_SAMPLE_STEP) {
		return;
	}
	if (!viewer_samples) {
		viewer_samples = Q_malloc(VIEWER_MAX_SAMPLES * sizeof(*viewer_samples));
	}
	if (viewer_sample_count >= VIEWER_MAX_SAMPLES) {
		return;
	}
	viewer_sample_last[slot] = t;
	s = &viewer_samples[viewer_sample_count++];
	s->time = (float)t;
	s->x = origin[0];
	s->y = origin[1];
	s->z = origin[2];
	s->slot = (unsigned char)slot;
}

const mui_viewer_sample_t *MUI_Viewer_Samples(int *count)
{
	*count = viewer_sample_count;
	return viewer_samples;
}

// From CL_ParseStat (MVD): a powerup bit, an armor value or the mega bit that
// appears means a pickup. Rewinds replay them: same type, slot and time = skip.
void DemoViewer_StatChange(int slot, int stat, int old_value, int value)
{
	int types[4], n = 0, i, j;
	double t;

	if (!cls.mvdplayback || slot < 0 || slot >= MAX_CLIENTS || old_value == value) {
		return;
	}
	if (!cl.players[slot].name[0] || cl.players[slot].spectator) {
		return;
	}
	if (stat == STAT_ITEMS) {
		int added = value & ~old_value;
		if (added & IT_QUAD) types[n++] = MUI_ITEM_QUAD;
		if (added & IT_INVULNERABILITY) types[n++] = MUI_ITEM_PENT;
		if (added & IT_INVISIBILITY) types[n++] = MUI_ITEM_RING;
		if (added & IT_SUPERHEALTH) types[n++] = MUI_ITEM_MEGA;
	}
	else if (stat == STAT_ARMOR && value > old_value) {
		if (value == 200) types[n++] = MUI_ITEM_RA;
		else if (value == 150) types[n++] = MUI_ITEM_YA;
	}
	if (!n) {
		return;
	}
	DemoViewer_CheckDemo();
	t = DemoViewer_PacketTime();
	for (j = 0; j < n; j++) {
		mui_viewer_item_t *it;
		qbool dup = false;
		for (i = viewer_item_count - 1; i >= 0 && viewer_items[i].time > t - 0.05; i--) {
			// same pickup seen again (after a seek); a later one of the same kind is not a duplicate
			if (viewer_items[i].type == types[j] && viewer_items[i].slot == slot && fabs(viewer_items[i].time - t) < 0.05) {
				dup = true;
				break;
			}
		}
		if (dup || viewer_item_count >= VIEWER_MAX_ITEMS) {
			continue;
		}
		for (i = viewer_item_count; i > 0 && viewer_items[i - 1].time > t; i--) {
			;
		}
		memmove(&viewer_items[i + 1], &viewer_items[i], (viewer_item_count - i) * sizeof(viewer_items[0]));
		viewer_item_count++;
		it = &viewer_items[i];
		memset(it, 0, sizeof(*it));
		it->time = t;
		it->type = types[j];
		it->slot = slot;
		it->color = Sbar_ColorForMap(cl.players[slot].topcolor);
		MUI_PlainText(it->player, cl.players[slot].name, sizeof(it->player));
	}
}

const mui_viewer_item_t *MUI_Viewer_Items(int *count)
{
	*count = viewer_item_count;
	return viewer_items;
}
