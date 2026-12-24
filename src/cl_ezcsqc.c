/*
Copyright (C) 1996-1997 Id Software, Inc.
Copyright (C) 2007-2023 ezQuake team
Copyright (C) 2021-2023 Sam "Reki" Piper
Copyright (C) 2026 unezQuake team

Native parser/renderer for the small EZCSQC protocol used by KTX weapon and
projectile prediction. Authoritative game state remains server-side.

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.

See the included (GNU.txt) GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, write to the Free Software
Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA  02111-1307, USA.

*/

#include "quakedef.h"
#include "ezcsqc.h"
#include "pmove.h"
#include "qsound.h"
#include "gl_model.h"
#include "vx_stuff.h"
#include "cl_tent.h"
#include "input.h"

#ifdef FTE_PEXT_CSQC

extern cvar_t cl_rocket2grenade;
extern cvar_t gl_no24bit;

#define MAX_PREDWEPS 16
#define WEPANIM(wep, frame) (&(wep)->anim_states[(frame)])
#define LENGTH2S(length) ((float)(length) / 1000.0f)
#define EF_NAILTRAIL 0x40000000
#define EZCSQC_LOCAL_PROJECTILE_BASE MAX_EDICTS

/*
 * Weapon prediction uses server/saved rings plus render-time scratch states:
 * - ws_server: last server-authored weapon state for each parsed network frame
 * - ws_saved:  local prediction snapshots for later comparison/replay
 * - ws_predicted: scratch state rebuilt each render frame from ws_server + usercmds
 * - ws_presented: buffered state displayed in sync with predicted effects
 *
 * The client only uses this to choose local viewmodel frames/sounds. KTX remains
 * authoritative for hits, ammo, projectiles, damage, and final entity state.
 */
ezcsqc_weapon_state_t ws_server[UPDATE_BACKUP];
ezcsqc_weapon_state_t ws_predicted;
ezcsqc_weapon_state_t ws_saved[UPDATE_BACKUP];
static int ws_saved_sequence[UPDATE_BACKUP];
static unsigned int ws_saved_revision[UPDATE_BACKUP];
static ezcsqc_weapon_state_t ws_presented;
static ezcsqc_weapon_state_t ws_authoritative;
static int weapon_info_sequence;
static int weapon_info_fields;
static unsigned int weapon_state_revision;

/*
 * EZCSQC entities are not normal packet entities. mvdsv sends a compact stream
 * of entity numbers and type-specific payloads through svc_fte_csqcentities.
 * ezcsqc_networkedents maps server entity numbers to reusable local slots.
 */
ezcsqc_entity_t ezcsqc_entities[MAX_EDICTS];
ezcsqc_entity_t *ezcsqc_networkedents[MAX_EDICTS];
ezcsqc_world_t ezcsqc;
weppredsound_t *predictionsoundlist;

/* Weapon definitions are server-authored tables keyed by KTX weapon_index. */
static weppreddef_t wpredict_definitions[MAX_PREDWEPS];
static ezcsqc_entity_t *viewweapon;
static int projectile_ringbufferseek;
static int is_effectframe;
static int current_effect_flags;
static int last_effectframe;
static int last_sound_effectframe;
static int last_projectile_effectframe;
static int current_predframe;
static qbool setup_ready;
static double setup_warning_time;
static qbool setup_warning_printed;
static float lg_twidth;
static double predicted_lg_beam_echo_suppress_until;
static float respawn_attack_guard_until;
static qbool playable_weapon_update_pending;
static int playable_transition_sequence;
static int weapon_generation;

#define EZCSQC_EFFECT_SOUND		(1 << 0)
#define EZCSQC_EFFECT_PROJECTILE	(1 << 1)
#define EZCSQC_HITSCAN_REWIND_HORIZON	0.250
#define EZCSQC_PROJECTILE_REWIND_HORIZON	0.080
#define EZCSQC_GRENADE_HANDOFF_DIFF_LIMIT	128.0f
#define EZCSQC_PROJECTILE_HANDOFF_PERP_LIMIT	8.0f
#define EZCSQC_PROJECTILE_HANDOFF_PHASE_LIMIT	256.0f

static qbool Predraw_Projectile(ezcsqc_entity_t *self);
static void CL_EZCSQC_ProjectileBounce(ezcsqc_entity_t *proj, float dt, qbool update_angles);
static void CL_EZCSQC_SetGrenadeServerState(ezcsqc_entity_t *self, qbool reset_angles);
static qbool CL_EZCSQC_OwnerProjectile(ezcsqc_entity_t *self);

static ezcsqc_entity_t *CL_EZCSQC_Ent_Spawn(void)
{
	int i;
	double time_safety = Sys_DoubleTime() - 0.5;

	/* Avoid immediately reusing a slot that may still be referenced by render code. */
	for (i = 0; i < MAX_EDICTS; i++) {
		ezcsqc_entity_t *ent = &ezcsqc_entities[i];
		if (!ent->isfree || ent->freetime > time_safety) {
			continue;
		}
		memset(ent, 0, sizeof(*ent));
		return ent;
	}

	// Fall back to slot zero only under extreme pressure; callers overwrite it immediately.
	return &ezcsqc_entities[0];
}

static void CL_EZCSQC_DetachProjectileTrail(ezcsqc_entity_t *ent)
{
	if ((ent->drawmask & DRAWMASK_PROJECTILE) && !ent->local_projectile && ent->entnum > 0 && ent->entnum < CL_MAX_EDICTS) {
		centity_t *cent = &cl_entities[ent->entnum];
		int t;

		cent->current.modelindex = 0;
		cent->sequence = 0;
		for (t = 0; t < sizeof(cent->trails) / sizeof(cent->trails[0]); t++) {
			cent->trails[t].lasttime = 0;
		}
	}
}

static void CL_EZCSQC_EndProjectileVisual(ezcsqc_entity_t *ent)
{
	// Retain the trajectory for a late handoff, or the server mapping until removal.
	ent->projectile_ended = true;
	if (ent->local_projectile) {
		ent->endtime = cl.time + bound(0.5, cls.latency * 3 + 0.1, 2.0);
	}
	CL_EZCSQC_DetachProjectileTrail(ent);
}

static void CL_EZCSQC_Ent_Remove(ezcsqc_entity_t *ent)
{
	if (!ent || ent->isfree) {
		return;
	}

	if (cl_ezcsqc_debug.integer > 1) {
		Com_Printf("EZCSQC remove ent=%d drawmask=%x viewweapon=%d weapon_prediction=%d\n",
			ent->entnum, ent->drawmask, ent == viewweapon, ezcsqc.weapon_prediction);
	}

	// Removing the bound viewweapon disables native weapon prediction until KTX sends a new one.
	if (ent == viewweapon) {
		viewweapon = NULL;
		ezcsqc.weapon_prediction = false;
	}

	// Networked entities must be unhooked so a reused server entnum allocates cleanly.
	if (!ent->local_projectile && ent->entnum > 0 && ent->entnum < MAX_EDICTS && ezcsqc_networkedents[ent->entnum] == ent) {
		ezcsqc_networkedents[ent->entnum] = NULL;
	}

	// Detach packet-style trail follow state for server projectiles that used cl_entities[].
	CL_EZCSQC_DetachProjectileTrail(ent);

	ent->drawmask = 0;
	ent->predraw = NULL;
	ent->modelindex = 0;
	ent->isfree = true;
	ent->freetime = Sys_DoubleTime();
}

void CL_EZCSQC_InitializeEntities(void)
{
	int i;
	weppredsound_t *snd;

	// Clear all server protocol state and local prediction snapshots on reconnect/map load.
	memset(&ezcsqc, 0, sizeof(ezcsqc));
	memset(ws_server, 0, sizeof(ws_server));
	memset(&ws_predicted, 0, sizeof(ws_predicted));
	memset(ws_saved, 0, sizeof(ws_saved));
	memset(ws_saved_sequence, 0, sizeof(ws_saved_sequence));
	memset(ws_saved_revision, 0, sizeof(ws_saved_revision));
	memset(&ws_presented, 0, sizeof(ws_presented));
	memset(&ws_authoritative, 0, sizeof(ws_authoritative));
	weapon_info_sequence = -1;
	weapon_info_fields = 0;
	weapon_state_revision = 0;
	memset(wpredict_definitions, 0, sizeof(wpredict_definitions));

	setup_ready = false;
	viewweapon = NULL;
	last_effectframe = 0;
	last_sound_effectframe = 0;
	last_projectile_effectframe = 0;
	current_effect_flags = 0;
	current_predframe = 0;
	setup_warning_time = 0;
	setup_warning_printed = false;
	predicted_lg_beam_echo_suppress_until = 0;
	lg_twidth = 0;
	respawn_attack_guard_until = 0;
	playable_weapon_update_pending = false;
	playable_transition_sequence = 0;
	weapon_generation = -1;
	projectile_ringbufferseek = 0;

	// Mark every EZCSQC slot free; server entity mappings are rebuilt from CSQC updates.
	for (i = 0; i < MAX_EDICTS; i++) {
		memset(&ezcsqc_entities[i], 0, sizeof(ezcsqc_entities[i]));
		ezcsqc_entities[i].isfree = true;
		ezcsqc_networkedents[i] = NULL;
	}

	// Sound definitions are rebuilt from weapondef payloads, so drop the old echo list.
	snd = predictionsoundlist;
	while (snd) {
		weppredsound_t *next = snd->next;
		free(snd);
		snd = next;
	}
	predictionsoundlist = NULL;
}

qbool CL_EZCSQC_Active(void)
{
	return cl_pext_ezcsqc.integer &&
		(cls.fteprotocolextensions & FTE_PEXT_CSQC) &&
#ifdef MVD_PEXT1_EZCSQC
		(cls.mvdprotocolextensions1 & MVD_PEXT1_EZCSQC) &&
#endif
		ezcsqc.active &&
		setup_ready;
}

static qbool CL_EZCSQC_Negotiated(void)
{
	return cl_pext_ezcsqc.integer &&
		(cls.fteprotocolextensions & FTE_PEXT_CSQC) &&
#ifdef MVD_PEXT1_EZCSQC
		(cls.mvdprotocolextensions1 & MVD_PEXT1_EZCSQC) &&
#endif
		!cls.demoplayback;
}

static void CL_EZCSQC_CheckSetupWarning(void)
{
	if (!CL_EZCSQC_Negotiated() || setup_ready || cl.spectator) {
		setup_warning_time = 0;
		setup_warning_printed = false;
		return;
	}

	if (!setup_warning_time) {
		setup_warning_time = cls.realtime + 5.0;
	}

	if (!setup_warning_printed && cls.realtime >= setup_warning_time) {
		Com_Printf("WARNING: EZCSQC setup has not completed; native weapon prediction is disabled.\n");
		setup_warning_printed = true;
	}
}

static void CL_EZCSQC_InitProjectile(ezcsqc_entity_t *ent, int modelindex, int ownernum)
{
	float latency = cls.latency;
	frame_t *frame = &cl.frames[cl.parsecountmod];
	double roundtrip = frame->receivedtime - frame->senttime;
	model_t *model = cl.model_precache[modelindex];

	// The smoothed latency rises by only 1 ms per packet after joining.
	// Use the latest valid measurement too, so the visual survives until handoff.
	if (roundtrip >= 0 && roundtrip <= 1) {
		latency = max(latency, roundtrip);
	}

	/*
	 * Local predicted projectiles are short-lived visual bridges. They
	 * start immediately when weapon prediction fires; cl_predict_buffer already
	 * controls the intentional effect delay. Keep them alive roughly until KTX's
	 * authoritative CSQC projectile arrives and can take over the trail.
	 */
	ent->drawmask = DRAWMASK_PROJECTILE;
	ent->predraw = Predraw_Projectile;
	ent->modelindex = modelindex;
	ent->ownernum = ownernum;
	ent->modelflags = model->flags;
	ent->effects = model->flags;
	ent->starttime = cl.time;
	ent->simtime = cl.time;
	ent->endtime = cl.time + max(latency + 0.013f, 0.05f);
	ent->parttime = cl.time;
	ent->projectile_type = 0;
	ent->partcount = 0;

	if ((model->flags & EF_GRENADE) || model->modhint == MOD_GRENADE) {
		ent->projectile_type = 1;
		ent->endtime = cl.time + max(latency + 0.013f, 0.05f);
		ent->effects = EF_GRENADE;
	}
	else if (model->flags & EF_ROCKET) {
		ent->effects = EF_ROCKET;
	}
	else if (model->modhint == MOD_SPIKE) {
		ent->effects = 256;
		ent->modelflags |= EF_NAILTRAIL;
	}
	else {
		ent->effects = model->flags & (EF_ROCKET | EF_GRENADE | EF_TRACER | EF_TRACER2 | EF_TRACER3);
	}
}

static int CL_EZCSQC_ProjectileVisualEffects(ezcsqc_entity_t *ent)
{
	int effects;
	model_t *model;

	// Missing models cannot have reliable model flags or trail hints.
	if (!ent->modelindex || ent->modelindex >= MAX_MODELS || !cl.model_precache[ent->modelindex]) {
		return 0;
	}

	model = cl.model_precache[ent->modelindex];

	/*
	 * KTX may send zero effects when the model itself carries the visual
	 * behavior. Packet entities use model flags for trails/lights too, so merge
	 * the two sources here before deciding how to render the projectile.
	 */
	effects = ent->effects | model->flags;
	if (model->modhint == MOD_GRENADE) {
		effects |= EF_GRENADE;
	}
	if (model->modhint == MOD_SPIKE) {
		effects |= 256;
	}

	return effects;
}

static qbool CL_EZCSQC_ProjectilePointSolid(vec3_t point)
{
	return PM_PointContents_AllBSPs(point) == CONTENTS_SOLID;
}

static qbool CL_EZCSQC_ProjectileTraceBlocked(vec3_t start, vec3_t end)
{
	trace_t trace;
	vec3_t point;
	int i;

	// Point-blank shots can begin or end inside BSP solid before a line trace reports a hit.
	if (CL_EZCSQC_ProjectilePointSolid(start) || CL_EZCSQC_ProjectilePointSolid(end)) {
		return true;
	}

	// The normal trace catches world intersections along the simulated segment.
	trace = PM_TraceLine(start, end);
	if (trace.fraction < 1 || trace.startsolid || trace.allsolid) {
		return true;
	}

	// Sample interior points too, because short traces can miss some all-solid edge cases.
	for (i = 1; i < 4; i++) {
		VectorInterpolate(start, i * 0.25f, end, point);
		if (CL_EZCSQC_ProjectilePointSolid(point)) {
			return true;
		}
	}

	return false;
}

static qbool CL_EZCSQC_TraceHitPredictableBSP(trace_t *trace)
{
	// World and brush-model movers are deterministic BSP collision; player/entity hulls are not.
	return trace->e.entnum == 0 ||
		(trace->e.entnum > 0 && trace->e.entnum < pmove.numphysent && pmove.physents[trace->e.entnum].model);
}

static qbool CL_EZCSQC_PredictRocketSpawnTouch(int modelindex, vec3_t origin, vec3_t velocity, double prediction_time)
{
	model_t *model;
	vec3_t end, lookahead_end;
	trace_t trace;
	float speed;

	// Only rockets get local close-start explosion prediction.
	if (!cl_predict_explosions.integer) {
		return false;
	}
	if (!modelindex || modelindex >= MAX_MODELS) {
		return false;
	}

	model = cl.model_precache[modelindex];
	if (!model || !(model->flags & EF_ROCKET)) {
		return false;
	}

	// Degenerate projectile definitions should never synthesize explosions.
	speed = VectorLength(velocity);
	if (speed <= 1) {
		return false;
	}

	/* Server-authoritative classic newmis close-hit sweep. */
	VectorMA(origin, 0.05f, velocity, end);
	trace = PM_TraceLine(origin, end);
	if (trace.fraction < 1 || trace.startsolid || trace.allsolid) {
		if (CL_EZCSQC_TraceHitPredictableBSP(&trace)) {
			vec3_t predicted_origin, back;

			// KTX backs the explosion temp entity off the true impact point by 8 units.
			VectorScale(velocity, -8.0f / speed, back);
			VectorAdd(trace.endpos, back, predicted_origin);
			CL_PredictRocketExplosion(predicted_origin, trace.endpos, prediction_time);
		}
		if (cl_ezcsqc_debug.integer > 2) {
			Com_Printf("EZCSQC predicted rocket spawn-touch model=%d org=(%.1f %.1f %.1f) hit=(%.1f %.1f %.1f)\n",
				modelindex, origin[0], origin[1], origin[2],
				trace.endpos[0], trace.endpos[1], trace.endpos[2]);
		}
		return true;
	}

	/*
	 * MVDSV simple-projectile render lookahead is applied after the server-side
	 * newmis step has survived. Mirror that as a high-confidence BSP probe so
	 * close-but-not-instant own-rocket impacts do not wait on the server round trip.
	 */
	VectorMA(end, 0.02f, velocity, lookahead_end);
	trace = PM_TraceLine(end, lookahead_end);
	if (trace.fraction < 1 || trace.startsolid || trace.allsolid) {
		if (CL_EZCSQC_TraceHitPredictableBSP(&trace)) {
			vec3_t predicted_origin, back;

			// The render lookahead is still a high-confidence own-rocket BSP hit; predict effects too.
			VectorScale(velocity, -8.0f / speed, back);
			VectorAdd(trace.endpos, back, predicted_origin);
			CL_PredictRocketExplosion(predicted_origin, trace.endpos, prediction_time);
		}
		if (cl_ezcsqc_debug.integer > 2) {
			Com_Printf("EZCSQC predicted rocket spawn-lookahead model=%d org=(%.1f %.1f %.1f) hit=(%.1f %.1f %.1f)\n",
				modelindex, origin[0], origin[1], origin[2],
				trace.endpos[0], trace.endpos[1], trace.endpos[2]);
		}
		return true;
	}

	return false;
}

static double CL_EZCSQC_RocketImpactStateTime(ezcsqc_entity_t *self, vec3_t impact, vec3_t velocity, float speed)
{
	vec3_t diff, dir;
	float travel;

	// Movement kick must replay at the projectile impact time, not the current render frame.
	if (self->prediction_start_state_time <= 0 || speed <= 1) {
		return 0;
	}

	VectorCopy(velocity, dir);
	VectorScale(dir, 1.0f / speed, dir);
	VectorSubtract(impact, self->start, diff);
	travel = max(0, DotProduct(diff, dir));
	return self->prediction_start_state_time + travel / speed;
}

static qbool CL_EZCSQC_PredictOwnerRocketWorldImpact(ezcsqc_entity_t *self, vec3_t start, vec3_t end, int visual_effects)
{
	float speed;
	trace_t trace;
	vec3_t velocity;

	// Only the local player's own rockets get speculative world-impact effects.
	if (!cl_predict_explosions.integer || self->predicted_explosion || !(visual_effects & EF_ROCKET) || !CL_EZCSQC_OwnerProjectile(self)) {
		return false;
	}

	// Adopted projectiles use server velocity; local predictions use their predicted velocity.
	VectorCopy(self->local_projectile ? self->vel : self->s_velocity, velocity);
	speed = VectorLength(velocity);
	if (speed <= 1) {
		return false;
	}

	trace = PM_TraceLine(start, end);
	if (trace.fraction == 1 && !trace.startsolid && !trace.allsolid) {
		return false;
	}

	// World and brush-model hits are stable enough to predict; entity/player hits are left to the server.
	if (CL_EZCSQC_TraceHitPredictableBSP(&trace)) {
		vec3_t predicted_origin, back;
		double impact_state_time;

		/*
		 * Broader own-rocket prediction is limited to BSP collision.
		 * Predicting entity/player impacts here would create visible false positives.
		 */
		VectorScale(velocity, -8.0f / speed, back);
		VectorAdd(trace.endpos, back, predicted_origin);
		impact_state_time = CL_EZCSQC_RocketImpactStateTime(self, trace.endpos, velocity, speed);
		if (impact_state_time <= 0) {
			return true;
		}
		// Visual/audio use KTX's backed-off explosion point; kick uses the true impact.
		CL_PredictRocketExplosion(predicted_origin, trace.endpos, impact_state_time);
		self->predicted_explosion = true;
		if (cl_ezcsqc_debug.integer > 2) {
			Com_Printf("EZCSQC predicted owner rocket impact ent=%d start=(%.1f %.1f %.1f) hit=(%.1f %.1f %.1f)\n",
				self->entnum,
				start[0], start[1], start[2],
				trace.endpos[0], trace.endpos[1], trace.endpos[2]);
		}
	}

	return true;
}

static qbool CL_EZCSQC_OwnerProjectile(ezcsqc_entity_t *self)
{
	return self->local_projectile || self->ownernum == cl.playernum + 1;
}

static qbool CL_EZCSQC_ProjectileOriginTooCloseToDraw(ezcsqc_entity_t *self, vec3_t origin)
{
	vec3_t diff;

	if (!CL_EZCSQC_OwnerProjectile(self)) {
		return false;
	}

	VectorSubtract(origin, r_refdef.vieworg, diff);

	// Avoid drawing owner projectiles that are effectively inside the camera.
	if (DotProduct(diff, diff) < 8.0f * 8.0f) {
		return true;
	}

	return false;
}

static qbool CL_EZCSQC_ProjectileTooCloseToDraw(ezcsqc_entity_t *self)
{
	return CL_EZCSQC_ProjectileOriginTooCloseToDraw(self, self->origin);
}

static void CL_EZCSQC_ProjectileDebugDistances(ezcsqc_entity_t *self, vec3_t origin, float *travel, float *camdist)
{
	vec3_t diff;

	VectorSubtract(origin, self->start, diff);
	*travel = VectorLength(diff);
	VectorSubtract(origin, r_refdef.vieworg, diff);
	*camdist = VectorLength(diff);
}

static void CL_EZCSQC_DebugLocalProjectile(ezcsqc_entity_t *self, const char *event, vec3_t origin)
{
	float travel, camdist;

	if (cl_ezcsqc_debug.integer <= 2 || !self->local_projectile) {
		return;
	}

	CL_EZCSQC_ProjectileDebugDistances(self, origin, &travel, &camdist);
	Com_Printf("EZCSQC local projectile %s ent=%d model=%d type=%d age=%.3f end=%.3f draw=%d parts=%d travel=%.1f cam=%.1f org=(%.1f %.1f %.1f) vel=(%.1f %.1f %.1f)\n",
		event, self->entnum, self->modelindex, self->projectile_type,
		cl.time - self->starttime, self->endtime - cl.time, self->drawcount,
		self->partcount, travel, camdist, origin[0], origin[1], origin[2],
		self->vel[0], self->vel[1], self->vel[2]);
}

static void CL_EZCSQC_SeedProjectileTrail(ezcsqc_entity_t *self, vec3_t origin)
{
	centity_t *cent = &self->cent;
	int t;

	if (!self->local_projectile && self->entnum > 0 && self->entnum < CL_MAX_EDICTS) {
		cent = &cl_entities[self->entnum];
	}

	// Reset every trail stop to the same point so the next particle segment starts cleanly.
	self->trail_seeded = true;
	VectorCopy(origin, self->partorg);
	VectorCopy(origin, cent->old_origin);
	VectorCopy(origin, cent->lerp_origin);
	VectorCopy(origin, cent->current.origin);
	cent->sequence = cl.validsequence;

	for (t = 0; t < sizeof(cent->trails) / sizeof(cent->trails[0]); t++) {
		cent->trails[t].lasttime = 0;
		VectorCopy(origin, cent->trails[t].stop);
	}
}

static centity_t *CL_EZCSQC_ProjectileCentity(ezcsqc_entity_t *self, entity_state_t *state)
{
	centity_t *cent = &self->cent;

	/*
	 * Server-authored projectiles with real entity numbers should use the same
	 * cl_entities[] storage as packet entities. QMB dynamic nail trails store a
	 * cl_entities[] reference and follow cent->lerp_origin between trail spawns;
	 * embedded centity_t storage cannot support that follow mode.
	 */
	if (!self->local_projectile && self->entnum > 0 && self->entnum < CL_MAX_EDICTS) {
		int t;

		cent = &cl_entities[self->entnum];
		// Large discontinuities need a new trail number so old QMB followers detach.
		if (cent->current.modelindex != state->modelindex ||
			!VectorL2Compare(cent->current.origin, state->origin, 200)) {
			/*
			 * Match packet entity behavior: only reset trail history when the
			 * model changes or the origin jumps far enough that continuing the
			 * old trail would draw a bogus long segment.
			 */
			cent->trail_number = (cent->trail_number + 1) % 1000;
			for (t = 0; t < sizeof(cent->trails) / sizeof(cent->trails[0]); t++) {
				cent->trails[t].lasttime = 0;
				VectorCopy(self->partorg, cent->trails[t].stop);
			}
			VectorCopy(self->partorg, cent->old_origin);
			VectorCopy(state->origin, cent->lerp_origin);
		}
	}

	// Keep the centity current for render interpolation and QMB dynamic trail follow.
	cent->current = *state;
	cent->sequence = cl.validsequence;
	VectorCopy(state->origin, cent->current.origin);
	VectorCopy(state->origin, cent->lerp_origin);

	return cent;
}

static ezcsqc_entity_t *CL_EZCSQC_AllocLocalProjectile(void)
{
	int i;
	double time_safety = Sys_DoubleTime() - 0.5;

	/*
	 * Allocate predicted projectiles from the high end so they do not collide
	 * with low-numbered server CSQC entities. The entnum is deliberately outside
	 * the packet-entity range so predicted projectiles never look like authoritative
	 * cl_entities[] entries.
	 */
	for (i = MAX_EDICTS - 1; i >= 0; i--) {
		ezcsqc_entity_t *ent = &ezcsqc_entities[i];
		if (!ent->isfree || ent->freetime > time_safety) {
			continue;
		}
		// Local predicted projectiles live in the shared pool but outside the networked entnum range.
		memset(ent, 0, sizeof(*ent));
		ent->entnum = EZCSQC_LOCAL_PROJECTILE_BASE + i;
		ent->local_projectile = true;
		return ent;
	}

	return NULL;
}

static qbool CL_EZCSQC_AdoptOwnerLinearProjectile(ezcsqc_entity_t *local, ezcsqc_entity_t *server, vec3_t server_origin, vec3_t local_origin, float parallel, float perpendicular, float local_speed, const char *debug_name)
{
	ezcsqc_entity_t auth = *server;
	centity_t *cent = (auth.entnum > 0 && auth.entnum < CL_MAX_EDICTS) ? &cl_entities[auth.entnum] : &local->cent;
	vec3_t smooth_origin;

	if (server->ownernum != cl.playernum + 1 || perpendicular >= EZCSQC_PROJECTILE_HANDOFF_PERP_LIMIT) {
		return false;
	}

	// Owner rockets/nails keep the local visual object and adopt the server identity/state.
	if (local->has_last_draw_origin) {
		VectorCopy(local->last_draw_origin, smooth_origin);
	}
	else {
		VectorCopy(local_origin, smooth_origin);
	}

	CL_EZCSQC_Ent_Remove(server);

	local->entnum = auth.entnum;
	local->local_projectile = false;
	local->drawmask = DRAWMASK_PROJECTILE;
	local->predraw = Predraw_Projectile;
	local->frame = auth.frame;
	local->modelindex = auth.modelindex;
	local->alpha = auth.alpha;
	local->flags = auth.flags;
	local->modelflags = auth.modelflags;
	local->effects = auth.effects;
	local->ownernum = auth.ownernum;
	local->projectile_type = auth.projectile_type;
	VectorCopy(auth.angles, local->angles);
	VectorCopy(auth.s_origin, local->s_origin);
	VectorCopy(auth.s_velocity, local->s_velocity);
	VectorCopy(auth.s_velocity, local->vel);
	local->s_time = auth.s_time;

	local->handoff_smoothing = true;
	local->handoff_starttime = cl.time;
	local->handoff_endtime = cl.time + (local->has_last_draw_origin
		? bound(0.150, fabs(parallel) / max(local_speed, 1) * 6.0f, 0.300)
		: bound(0.026, fabs(parallel) / max(local_speed, 1) * 0.5f, 0.050));
	VectorCopy(smooth_origin, local->origin);
	VectorCopy(smooth_origin, local->handoff_origin);
	VectorSubtract(server_origin, smooth_origin, local->handoff_delta);
	VectorCopy(smooth_origin, local->oldorigin);

	if (local->partcount || local->trail_seeded) {
		local->trail_seeded = true;
		VectorCopy(local->partorg, local->trail_origin);
		VectorCopy(local->partorg, cent->old_origin);
		VectorCopy(local->partorg, cent->current.origin);
		VectorCopy(local->partorg, cent->lerp_origin);
		VectorCopy(local->partorg, cent->trails[0].stop);
		VectorCopy(local->partorg, cent->trails[1].stop);
		VectorCopy(local->partorg, cent->trails[2].stop);
		VectorCopy(local->partorg, cent->trails[3].stop);
		cent->current.number = auth.entnum;
		cent->current.modelindex = auth.modelindex;
		cent->sequence = cl.validsequence;
	}

	ezcsqc_networkedents[auth.entnum] = local;
	if (cl_ezcsqc_debug.integer > 2) {
		Com_Printf("EZCSQC local %s adopted server=%d start=(%.1f %.1f %.1f) end=(%.1f %.1f %.1f) duration=%.3f\n",
			debug_name, auth.entnum,
			smooth_origin[0], smooth_origin[1], smooth_origin[2],
			server_origin[0], server_origin[1], server_origin[2],
			local->handoff_endtime - local->handoff_starttime);
	}
	return true;
}

static qbool CL_EZCSQC_RemoveMatchedLocalProjectile(ezcsqc_entity_t *server)
{
	int i;
	int server_visual_effects = CL_EZCSQC_ProjectileVisualEffects(server);
	vec3_t server_origin, best_origin;
	ezcsqc_entity_t *best_local = NULL;
	float best_error = 1e30f;
	float best_parallel = 0, best_perpendicular = 0, best_speed = 0;

	/*
	 * When the authoritative KTX projectile arrives, find the matching predicted
	 * projectile. Compare current projected positions, not the last rendered
	 * local origin, because parsing can happen before the local projectile is
	 * drawn for this frame.
	 */
	if (server_visual_effects & EF_GRENADE) {
		ezcsqc_entity_t projected = *server;
		float dt;

		// Project grenades with the bounce path so matching compares visible endpoints.
		VectorCopy(projected.sim_origin, projected.origin);
		dt = max(cl.servertime - projected.simtime, 0);
		if (dt > 0) {
			CL_EZCSQC_ProjectileBounce(&projected, dt, false);
		}
		VectorCopy(projected.origin, server_origin);
	}
	else {
		// Non-bouncing projectiles can be compared with simple linear extrapolation.
		VectorMA(server->s_origin, max(cl.servertime - server->s_time, 0), server->s_velocity, server_origin);
	}

	for (i = 0; i < MAX_EDICTS; i++) {
		ezcsqc_entity_t *local = &ezcsqc_entities[i];
		vec3_t local_origin;
		vec3_t diff;
		vec3_t diff_parallel, diff_perp, local_dir;
		float local_speed;
		float parallel = 0;
		float perpendicular, distance;

		if (local->isfree || !local->local_projectile || local->ownernum != server->ownernum) {
			continue;
		}
		if (local->projectile_ended && server->ownernum != cl.playernum + 1) {
			continue;
		}
		if (local->modelindex && server->modelindex && local->modelindex != server->modelindex) {
			continue;
		}
		if (local->projectile_ended ? cl.time >= local->endtime : cl.time > local->endtime + 0.1f) {
			continue;
		}

		// Reconstruct where the predicted projectile should be at the current render time.
		if (local->projectile_type == 1) {
			/* Grenades are simulated incrementally because they can bounce. */
			VectorCopy(local->origin, local_origin);
		}
		else {
			vec3_t traveled;
			VectorCopy(local->start, local_origin);
			VectorScale(local->vel, cl.time - local->starttime, traveled);
			VectorAdd(local_origin, traveled, local_origin);
		}

		// Split the mismatch into along-trajectory and sideways error for safer matching.
		VectorSubtract(server_origin, local_origin, diff);
		distance = VectorLength(diff);
		VectorClear(diff_parallel);
		local_speed = VectorLength(local->vel);
		if (local_speed > 1) {
			VectorScale(local->vel, 1.0f / local_speed, local_dir);
			parallel = DotProduct(diff, local_dir);
			VectorScale(local_dir, parallel, diff_parallel);
		}
		VectorSubtract(diff, diff_parallel, diff_perp);
		perpendicular = VectorLength(diff_perp);

		if (local->projectile_type != 1 && server->ownernum == cl.playernum + 1) {
			vec3_t velocity_diff;

			// Collinear shots travelling in different directions are not the same shot.
			VectorSubtract(local->vel, server->s_velocity, velocity_diff);
			if (local_speed <= 1 || VectorLength(velocity_diff) > max(32, local_speed * 0.05f)) {
				continue;
			}
			// Completed shots require the same narrow trajectory corridor as adoption.
			if (local->projectile_ended && perpendicular >= EZCSQC_PROJECTILE_HANDOFF_PERP_LIMIT) {
				continue;
			}
		}

		if (local->projectile_type == 1) {
			if (distance > EZCSQC_GRENADE_HANDOFF_DIFF_LIMIT) {
				continue;
			}
		}
		// Accept larger owner rocket/nail phase gaps only when they are nearly collinear.
		else if (distance > 64) {
			if (server->ownernum != cl.playernum + 1 ||
				perpendicular >= EZCSQC_PROJECTILE_HANDOFF_PERP_LIMIT ||
				fabs(parallel) > EZCSQC_PROJECTILE_HANDOFF_PHASE_LIMIT) {
				continue;
			}
		}

		// Compare live and completed predictions together; array order is not shot order.
		if (distance < best_error ||
			(distance == best_error && best_local && best_local->projectile_ended && !local->projectile_ended)) {
			best_local = local;
			best_error = distance;
			VectorCopy(local_origin, best_origin);
			best_parallel = parallel;
			best_perpendicular = perpendicular;
			best_speed = local_speed;
		}
	}

	if (best_local) {
		ezcsqc_entity_t *local = best_local;
		vec3_t local_origin, diff;
		float parallel = best_parallel, perpendicular = best_perpendicular;
		float local_speed = best_speed, server_speed = VectorLength(server->s_velocity);

		VectorCopy(best_origin, local_origin);
		VectorSubtract(server_origin, local_origin, diff);
		if (local->projectile_ended) {
			vec3_t trace_end, phase_delta;
			float speed_squared = DotProduct(server->s_velocity, server->s_velocity);
			double trace_time = max(cl.servertime - server->s_time, 0);
			qbool blocked;

			/*
			 * A completed prediction may have hit geometry from an incorrect
			 * local origin. Only suppress authority if its own trajectory also
			 * reaches solid; a matching direction alone does not confirm a hit.
			 * Authority can still be behind an already predicted impact. Check
			 * its path through the local flight phase as well, so a delayed
			 * pre-impact update cannot resurrect a correctly completed shot.
			 */
			if (speed_squared > 1) {
				VectorSubtract(local_origin, server->s_origin, phase_delta);
				trace_time = max(trace_time, DotProduct(phase_delta, server->s_velocity) / speed_squared);
			}
			VectorMA(server->s_origin, trace_time + 0.02f, server->s_velocity, trace_end);
			blocked = CL_EZCSQC_ProjectileTraceBlocked(server->s_origin, trace_end);
			if (blocked) {
				CL_EZCSQC_EndProjectileVisual(server);
			}
			CL_EZCSQC_Ent_Remove(local);
			if (cl_ezcsqc_debug.integer > 2) {
				Com_Printf("EZCSQC completed projectile matched server=%d phase=%.1f perp=%.1f blocked=%d\n",
					server->entnum, parallel, perpendicular, blocked);
			}
			return blocked;
		}

		if (cl_ezcsqc_debug.integer > 2) {
			float local_travel, local_camdist;

			CL_EZCSQC_ProjectileDebugDistances(local, local_origin, &local_travel, &local_camdist);
			Com_Printf("EZCSQC local projectile handoff local=%d server=%d model=%d age=%.3f draw=%d parts=%d seeded=%d started=%d diff=%.1f parallel=%.1f perp=%.1f speed=%.1f server_speed=%.1f travel=%.1f cam=%.1f local=(%.1f %.1f %.1f) server=(%.1f %.1f %.1f)\n",
				local->entnum, server->entnum, local->modelindex,
				cl.time - local->starttime, local->drawcount, local->partcount,
				local->trail_seeded, local->trail_started, VectorLength(diff),
				parallel, perpendicular, local_speed, server_speed,
				local_travel, local_camdist,
				local_origin[0], local_origin[1], local_origin[2],
				server_origin[0], server_origin[1], server_origin[2]);
		}

		if ((server_visual_effects & EF_GRENADE) && server->ownernum == cl.playernum + 1) {
			ezcsqc_entity_t auth = *server;
			centity_t *cent = (auth.entnum > 0 && auth.entnum < CL_MAX_EDICTS) ? &cl_entities[auth.entnum] : &local->cent;
			vec3_t smooth_origin;
			vec3_t visual_angles;

			// Owner grenades adopt server authority but keep the local spin phase.
			if (local->has_last_draw_origin) {
				VectorCopy(local->last_draw_origin, smooth_origin);
			}
			else {
				VectorCopy(local_origin, smooth_origin);
			}
			VectorCopy(local->sim_angles, visual_angles);

			CL_EZCSQC_Ent_Remove(server);

			local->entnum = auth.entnum;
			local->local_projectile = false;
			local->drawmask = DRAWMASK_PROJECTILE;
			local->predraw = Predraw_Projectile;
			local->frame = auth.frame;
			local->modelindex = auth.modelindex;
			local->alpha = auth.alpha;
			local->flags = auth.flags;
			local->modelflags = auth.modelflags;
			local->effects = auth.effects;
			local->ownernum = auth.ownernum;
			local->projectile_type = 1;
			VectorCopy(auth.s_origin, local->s_origin);
			VectorCopy(auth.s_velocity, local->s_velocity);
			local->s_time = auth.s_time;

			CL_EZCSQC_SetGrenadeServerState(local, false);
			VectorCopy(visual_angles, local->angles);
			VectorCopy(visual_angles, local->sim_angles);
			local->angle_simtime = cl.time;

			local->handoff_smoothing = true;
			local->handoff_starttime = cl.time;
			local->handoff_endtime = cl.time + (local->has_last_draw_origin
				? bound(0.150, VectorLength(diff) / max(local_speed, 1) * 6.0f, 0.300)
				: bound(0.026, VectorLength(diff) / max(local_speed, 1) * 0.5f, 0.050));
			VectorCopy(smooth_origin, local->origin);
			VectorCopy(smooth_origin, local->handoff_origin);
			VectorSubtract(server_origin, smooth_origin, local->handoff_delta);
			VectorCopy(smooth_origin, local->oldorigin);

			if (local->partcount || local->trail_seeded) {
				local->trail_seeded = true;
				VectorCopy(local->partorg, local->trail_origin);
				VectorCopy(local->partorg, cent->old_origin);
				VectorCopy(local->partorg, cent->current.origin);
				VectorCopy(local->partorg, cent->lerp_origin);
				VectorCopy(local->partorg, cent->trails[0].stop);
				VectorCopy(local->partorg, cent->trails[1].stop);
				VectorCopy(local->partorg, cent->trails[2].stop);
				VectorCopy(local->partorg, cent->trails[3].stop);
				cent->current.number = auth.entnum;
				cent->current.modelindex = auth.modelindex;
				cent->sequence = cl.validsequence;
			}

			ezcsqc_networkedents[auth.entnum] = local;
			if (cl_ezcsqc_debug.integer > 2) {
				Com_Printf("EZCSQC local grenade adopted server=%d start=(%.1f %.1f %.1f) end=(%.1f %.1f %.1f) duration=%.3f\n",
					auth.entnum,
					smooth_origin[0], smooth_origin[1], smooth_origin[2],
					server_origin[0], server_origin[1], server_origin[2],
					local->handoff_endtime - local->handoff_starttime);
			}
			return true;
		}

		if (server_visual_effects & EF_ROCKET) {
			if (CL_EZCSQC_AdoptOwnerLinearProjectile(local, server, server_origin, local_origin, parallel, perpendicular, local_speed, "rocket")) {
				return true;
			}
		}
		if (server_visual_effects & 256) {
			if (CL_EZCSQC_AdoptOwnerLinearProjectile(local, server, server_origin, local_origin, parallel, perpendicular, local_speed, "nail")) {
				return true;
			}
		}

		if (cl_ezcsqc_debug.integer > 2) {
			Com_Printf("EZCSQC local projectile retire-without-adopt local=%d server=%d diff=%.1f perp=%.1f\n",
				local->entnum, server->entnum, VectorLength(diff), perpendicular);
		}
		// A matched prediction that did not adopt should disappear, leaving server authority clean.
		CL_EZCSQC_Ent_Remove(local);
		return false;
	}

	return false;
}

static void CL_EZCSQC_ProjectileClipVelocity(vec3_t vel, vec3_t norm, float f)
{
	vec3_t vel2;

	// Remove the component into the collision plane and scale it for Quake-style bounce.
	VectorScale(norm, DotProduct(vel, norm), vel2);
	VectorScale(vel2, f, vel2);
	VectorSubtract(vel, vel2, vel);

	// Snap tiny residual velocity to zero so grenades can come to rest.
	if (vel[0] > -0.1f && vel[0] < 0.1f) {
		vel[0] = 0;
	}
	if (vel[1] > -0.1f && vel[1] < 0.1f) {
		vel[1] = 0;
	}
	if (vel[2] > -0.1f && vel[2] < 0.1f) {
		vel[2] = 0;
	}
}

static void CL_EZCSQC_ProjectileAdvanceAngles(ezcsqc_entity_t *proj, float dt)
{
	if (proj->projectile_type == 1) {
		// Grenades keep a separate simulated angle phase across server corrections.
		VectorMA(proj->sim_angles, dt, proj->avel, proj->sim_angles);
		VectorCopy(proj->sim_angles, proj->angles);
	}
	else {
		// Non-grenade angular velocity is simple display state.
		VectorMA(proj->angles, dt, proj->avel, proj->angles);
	}
}

static void CL_EZCSQC_ProjectileBounce(ezcsqc_entity_t *proj, float dt, qbool update_angles)
{
	float gravity_value = movevars.gravity;
	float movetime, bump;

	// A grounded grenade stays still until the server gives it upward velocity again.
	if ((proj->flags & 512) && proj->vel[2] >= 1.0f / 32.0f) {
		proj->flags &= ~512;
	}
	else if (proj->flags & 512) {
		return;
	}

	// Apply half gravity before and after the move, matching the server integration shape.
	proj->vel[2] -= 0.5f * dt * gravity_value;
	if (update_angles) {
		CL_EZCSQC_ProjectileAdvanceAngles(proj, dt);
	}

	// Resolve a few bounces inside the render frame instead of tunneling through walls.
	movetime = dt;
	for (bump = 0; bump < 5 && movetime > 0; bump++) {
		vec3_t move, to;
		trace_t phytrace;
		float d, bouncefac, bouncestp;

		VectorScale(proj->vel, movetime, move);
		VectorAdd(proj->origin, move, to);
		phytrace = PM_TraceLine(proj->origin, to);
		VectorCopy(phytrace.endpos, proj->origin);

		if (phytrace.fraction == 1) {
			break;
		}

		// Continue with the unconsumed fraction after the collision.
		movetime *= 1 - min(1, phytrace.fraction);
		bouncefac = 0.5f;
		bouncestp = (60.0f / 800.0f) * gravity_value;

		CL_EZCSQC_ProjectileClipVelocity(proj->vel, phytrace.plane.normal, 1 + bouncefac);
		d = DotProduct(phytrace.plane.normal, proj->vel);
		// Shallow floor impacts below the stop threshold become a resting grenade.
		if (phytrace.plane.normal[2] > 0.7f && d < bouncestp && d > -bouncestp) {
			proj->flags |= 512;
			VectorClear(proj->vel);
			VectorClear(proj->avel);
		}
		else {
			proj->flags &= ~512;
		}
	}

	// Only airborne grenades receive the second half of gravity.
	if (!(proj->flags & 512)) {
		proj->vel[2] -= 0.5f * dt * gravity_value;
	}
}

static void CL_EZCSQC_SetGrenadeServerState(ezcsqc_entity_t *self, qbool reset_angles)
{
	// Position and velocity are authoritative; angle phase is client-owned unless reset.
	VectorCopy(self->s_origin, self->origin);
	VectorCopy(self->s_origin, self->sim_origin);
	if (reset_angles) {
		VectorCopy(self->angles, self->sim_angles);
		self->angle_simtime = cl.time;
	}
	else if (!self->angle_simtime) {
		self->angle_simtime = cl.time;
	}
	VectorCopy(self->s_velocity, self->vel);
	// A near-zero server velocity means the authoritative grenade is at rest.
	if (VectorLength(self->vel) < 1.0f) {
		VectorClear(self->vel);
		VectorClear(self->avel);
		self->flags |= 512;
	}
	else {
		VectorSet(self->avel, 300, 300, 300);
		self->flags &= ~512;
	}
	self->simtime = self->s_time;
	self->projectile_type = 1;
}

static void CL_EZCSQC_ApplyProjectileHandoffSmoothing(ezcsqc_entity_t *self, vec3_t authoritative_origin)
{
	if (self->handoff_smoothing) {
		if (cl.time < self->handoff_endtime) {
			float frac = (self->handoff_endtime > self->handoff_starttime)
				? (cl.time - self->handoff_starttime) / (self->handoff_endtime - self->handoff_starttime)
				: 1.0f;
			vec3_t correction;

			// Smoothstep the stored phase offset so the rendered projectile eases into authority.
			frac = bound(0, frac, 1);
			frac = frac * frac * (3 - 2 * frac);
			VectorScale(self->handoff_delta, 1 - frac, correction);
			VectorSubtract(authoritative_origin, correction, self->origin);
		}
		else {
			// Once the smoothing window ends, draw exactly at the authoritative endpoint.
			self->handoff_smoothing = false;
			VectorCopy(authoritative_origin, self->origin);
		}
	}
	else {
		VectorCopy(authoritative_origin, self->origin);
	}
}

static qbool Predraw_Projectile(ezcsqc_entity_t *self)
{
	float dt;
	int visual_effects;

	if (self->projectile_ended) {
		if (self->local_projectile && cl.time >= self->endtime) {
			CL_EZCSQC_Ent_Remove(self);
		}
		return false;
	}

	if (!CL_PredictProjectilesEnabled() && self->local_projectile) {
		return false;
	}

	if (!self->modelindex || self->modelindex >= MAX_MODELS || !cl.model_precache[self->modelindex]) {
		return false;
	}

	visual_effects = CL_EZCSQC_ProjectileVisualEffects(self);

	if (self->local_projectile) {
		double projectile_time = cl.time;

		/*
		 * Local projectiles exist only until the server-authored CSQC entity is
		 * visible. This mirrors legacy antilag's "predict until server arrives"
		 * behavior without using the removed legacy fake-projectile renderer.
		 */
		if (projectile_time < self->starttime) {
			return false;
		}
		if (projectile_time >= self->endtime) {
			CL_EZCSQC_DebugLocalProjectile(self, "expire", self->origin);
			CL_EZCSQC_Ent_Remove(self);
			return false;
		}

			if (self->projectile_type == 1) {
				double dt = max(projectile_time - self->simtime, 0);

				// Local grenades free-run with bounce physics until the server grenade arrives.
				self->simtime = projectile_time;
				if (dt > 0) {
					CL_EZCSQC_ProjectileBounce(self, dt, true);
				}
		}
		else {
			vec3_t traveled;
			vec3_t trace_start;
			vec3_t trace_end;

			// Rockets and nails are straight-line visuals phased from their local start time.
			VectorCopy(self->start, self->origin);
			VectorScale(self->vel, projectile_time - self->starttime, traveled);
			VectorAdd(self->origin, traveled, self->origin);
			VectorMA(self->origin, 0.02f, self->vel, trace_end);
			if (self->has_last_draw_origin) {
				VectorCopy(self->last_draw_origin, trace_start);
			}
			else {
				VectorCopy(self->start, trace_start);
			}

			/*
			 * Hits are still server-authoritative. This trace only prevents the
			 * local predicted projectile from visibly flying through nearby walls
			 * while waiting for KTX's remove/update message.
			 */
			// If the owner rocket hits static world locally, predict the impact before retiring it.
			if (CL_EZCSQC_PredictOwnerRocketWorldImpact(self, trace_start, trace_end, visual_effects) ||
				CL_EZCSQC_ProjectileTraceBlocked(self->start, trace_end)) {
				CL_EZCSQC_DebugLocalProjectile(self, "trace-remove", self->origin);
				CL_EZCSQC_EndProjectileVisual(self);
				return false;
			}
		}
		self->debug_predraw_count++;
		if (cl_ezcsqc_debug.integer > 2 && (self->debug_predraw_count <= 4 || cl.time >= self->debug_next_time)) {
			CL_EZCSQC_DebugLocalProjectile(self, "predraw", self->origin);
			self->debug_next_time = cl.time + 0.025;
		}
		return true;
	}

	{
		vec3_t previous_origin;

		// Remember the previous drawn point so extrapolated server rockets stop at walls.
		VectorCopy(self->oldorigin, previous_origin);
			dt = max(cl.servertime - self->s_time, 0);
			if (visual_effects & EF_GRENADE) {
				vec3_t authoritative_origin;

				// Server grenades receive sparse corrections, then bounce locally between them.
				VectorCopy(self->sim_origin, self->origin);
				dt = max(cl.servertime - self->simtime, 0);
				self->simtime = cl.servertime;
				if (dt > 0) {
					CL_EZCSQC_ProjectileBounce(self, dt, false);
				}
				VectorCopy(self->origin, authoritative_origin);
				VectorCopy(authoritative_origin, self->sim_origin);

				// Spin advances on render time so packet jitter does not make grenades tumble wildly.
				dt = max(cl.time - self->angle_simtime, 0);
				self->angle_simtime = cl.time;
				if (dt > 0) {
					CL_EZCSQC_ProjectileAdvanceAngles(self, min(dt, 0.050f));
				}
				CL_EZCSQC_ApplyProjectileHandoffSmoothing(self, authoritative_origin);
			}
		else {
			vec3_t authoritative_origin;
			vec3_t trace_end;

			// Server rockets/nails are extrapolated from the latest authoritative origin/time.
			VectorMA(self->s_origin, dt, self->s_velocity, authoritative_origin);
			CL_EZCSQC_ApplyProjectileHandoffSmoothing(self, authoritative_origin);
			VectorMA(self->origin, 0.02f, self->s_velocity, trace_end);
			/*
			 * Server projectiles are extrapolated between CSQC updates for
			 * smooth display. Stop non-bouncing visuals at the first local wall
			 * hit so extrapolation does not draw through geometry.
			 */
			if (CL_EZCSQC_ProjectileTraceBlocked(previous_origin, trace_end)) {
				// Adopted owner rockets can still predict their final world impact on retirement.
				CL_EZCSQC_PredictOwnerRocketWorldImpact(self, previous_origin, trace_end, visual_effects);
				if (CL_EZCSQC_OwnerProjectile(self)) {
					CL_EZCSQC_EndProjectileVisual(self);
				}
				else {
					CL_EZCSQC_Ent_Remove(self);
				}
				return false;
			}
		}
		VectorCopy(self->origin, self->oldorigin);
	}
	return true;
}

static qbool WeaponPred_SpawnProjectile(usercmd_t *u, player_state_t *ps, ezcsqc_weapon_state_t *ws, weppredanim_t *anim)
{
	vec3_t forward, right, up, velocity, origin;
	ezcsqc_entity_t *ent;
	int modelindex = anim->projectile_model;

	if (!CL_PredictProjectilesEnabled()) {
		return true;
	}
	if (!modelindex || modelindex >= MAX_MODELS || !cl.model_precache[modelindex]) {
		return false;
	}

	ent = CL_EZCSQC_AllocLocalProjectile();
	if (!ent) {
		if (cl_ezcsqc_debug.integer > 2) {
			Com_Printf("EZCSQC local projectile alloc failed model=%d frame=%d\n", modelindex, current_predframe);
		}
		return false;
	}

	/*
	 * This is the client-side visual counterpart to KTX's projectile spawn. It
	 * does not affect hits, collision, ammo, damage, or authoritative state.
	 */
	CL_EZCSQC_InitProjectile(ent, modelindex, cl.playernum + 1);

	/*
	 * KTX sends projectile vectors in weapon-local coordinates:
	 *   [0] right, [1] forward, [2] up for velocity
	 *   [0] right, [1] forward, [2] world-z for spawn offset
	 * Keep that convention here so the local visual projectile lines up with
	 * the authoritative CSQC projectile when the server update arrives.
	 */
	AngleVectors(u->angles, forward, right, up);
	VectorCopy(ps->origin, origin);
	VectorMA(origin, anim->projectile_offset[0], right, origin);
	VectorMA(origin, anim->projectile_offset[1], forward, origin);
	origin[2] += anim->projectile_offset[2];

	VectorClear(velocity);
	VectorMA(velocity, anim->projectile_velocity[0], right, velocity);
	VectorMA(velocity, anim->projectile_velocity[1], forward, velocity);
	VectorMA(velocity, anim->projectile_velocity[2], up, velocity);

	// Initialize common projectile motion state from the predicted weapon definition.
	vectoangles(velocity, ent->angles);
	VectorCopy(origin, ent->origin);
	VectorCopy(origin, ent->start);
	VectorCopy(velocity, ent->vel);
	VectorCopy(origin, ent->partorg);
	VectorClear(ent->avel);

	// Even point-blank impacts need a trajectory record for a late server projectile.
	if (CL_EZCSQC_PredictRocketSpawnTouch(modelindex, origin, velocity, ps->state_time)) {
		ent->starttime -= 0.05f;
		CL_EZCSQC_EndProjectileVisual(ent);
		return true;
	}

	if (ent->projectile_type == 1) {
		const float newmis_time = 0.05f;

		// Match the fixed native newmis phase
		ent->prediction_start_state_time = ps->state_time - newmis_time;
		VectorSet(ent->avel, 300, 300, 300);
		VectorCopy(ent->angles, ent->sim_angles);
		CL_EZCSQC_ProjectileBounce(ent, newmis_time, true);
	}
	else {
		float speed = VectorLength(velocity);
		if (speed > 1) {
			// Match KTX/native newmis: rockets and nails begin 0.05 seconds into flight.
			ent->prediction_start_state_time = ps->state_time - 0.05f;
			ent->starttime -= 0.05f;
			VectorMA(origin, 0.05f, velocity, ent->origin);
			VectorCopy(ent->origin, ent->partorg);
		}
		else {
			ent->prediction_start_state_time = ps->state_time;
		}
	}

	CL_EZCSQC_DebugLocalProjectile(ent, "spawn", ent->origin);

	if (cl_ezcsqc_debug.integer > 3) {
		Com_Printf("EZCSQC predicted projectile model=%d org=(%.1f %.1f %.1f) vel=(%.1f %.1f %.1f)\n",
			modelindex, origin[0], origin[1], origin[2], velocity[0], velocity[1], velocity[2]);
	}
	return true;
}

static qbool WeaponPred_PlayLGBeam(usercmd_t *u, player_state_t *ps)
{
	vec3_t start, end, forward;
	trace_t hittrace;

	if (!cl_predict_beam.integer || !CL_PredictWeaponAnimationEnabled()) {
		return true;
	}

	if (ps->waterlevel >= 2) {
		return true;
	}

	VectorCopy(ps->origin, start);
	start[2] += 16;
	VectorCopy(start, end);

	AngleVectors(u->angles, forward, NULL, NULL);
	VectorMA(end, 600, forward, end);
	hittrace = PM_TraceLine(start, end);

	// Match the legacy predictor's local TE_LIGHTNING2 beam for own LG fire.
	CL_CreateBeam(2, cl.playernum + 1, start, hittrace.endpos);
	predicted_lg_beam_echo_suppress_until = cl.time + max(cls.latency + 0.25, 0.35);
	return true;
}

static void CL_EZCSQC_AddPredictionSound(unsigned short index, unsigned short mask, byte chan)
{
	weppredsound_t *snd, *last = NULL;

	if (!index || index >= MAX_SOUNDS) {
		return;
	}

	// Keep one entry per predicted sound/mask/channel tuple for echo suppression.
	for (snd = predictionsoundlist; snd; snd = snd->next) {
		if (snd->index == index && snd->mask == mask && snd->chan == chan) {
			return;
		}
		last = snd;
	}

	/* This list lets CL_EZCSQC_Event_Sound suppress server echoes of predicted sounds. */
	snd = malloc(sizeof(*snd));
	if (!snd) {
		return;
	}

	snd->index = index;
	snd->mask = mask;
	snd->chan = chan;
	snd->next = NULL;
	if (last) {
		last->next = snd;
	}
	else {
		predictionsoundlist = snd;
	}
}

static void ParseWeaponDefPayload(const char *source, int entnum_for_error)
{
	int i, k;
	int raw;
	int sendflags = MSG_ReadByte();
	int raw_wep_index = MSG_ReadByte();
	int wep_index = bound(0, raw_wep_index, MAX_PREDWEPS - 1);
	weppreddef_t *wep = &wpredict_definitions[wep_index];
	qbool had_model = wep->modelindex != 0;

	// A corrupt weapon index means the remaining CSQC stream cannot be trusted.
	if (raw_wep_index < 0 || raw_wep_index >= MAX_PREDWEPS) {
		Host_Error("CL_EZCSQC_ParseWeaponDef: bad weapondef index %d flags=%02x ent=%d msg_readcount=%d msg_size=%d",
			raw_wep_index, sendflags, entnum_for_error, msg_readcount, net_message.cursize);
	}

	/*
	 * KTX sends numeric precache indexes, not names. Keep them as indexes so
	 * viewmodel and sound lookup follows the engine's normal precache tables.
	 */
	if (sendflags & WEAPONDEF_INIT) {
		wep->attack_time = MSG_ReadShort();
		raw = MSG_ReadShort();
		wep->modelindex = bound(0, raw, MAX_MODELS - 1);
	}

	if (sendflags & WEAPONDEF_FLAGS) {
		// Weapon flags bind Quake impulses/items to compact weapon_index values.
		wep->impulse = MSG_ReadByte();
		wep->itemflag = MSG_ReadByte();
		if (wep->itemflag != 255) {
			/* KTX transmits the item bit number to keep the payload small. */
			wep->itemflag = 1 << wep->itemflag;
		}
	}

	if (sendflags & WEAPONDEF_ANIM) {
		// Animation records drive the native viewmodel FSM and predicted effects.
		raw = MSG_ReadByte();
		wep->anim_number = bound(0, raw, WEPPRED_MAXSTATES);
		for (i = 0; i < wep->anim_number; i++) {
			weppredanim_t *anim = &wep->anim_states[i];

			// mdlframe is biased on the wire so negative looping markers fit in a byte.
			anim->mdlframe = MSG_ReadByte() - 127;
			anim->flags = MSG_ReadByte();
			if (anim->flags & WEPPREDANIM_MOREBYTES) {
				anim->flags |= MSG_ReadByte() << 8;
			}
			if (anim->flags & WEPPREDANIM_SOUND) {
				raw = MSG_ReadShort();
				anim->sound = bound(0, raw, MAX_SOUNDS - 1);
				anim->soundmask = MSG_ReadShort();
				// Register predicted sounds before replay can emit them.
				CL_EZCSQC_AddPredictionSound(anim->sound, anim->soundmask, WEPPREDANIM_HAS(anim->flags, WEPPREDANIM_SOUNDAUTO) ? 0 : 1);
			}
			if (WEPPREDANIM_HAS(anim->flags, WEPPREDANIM_SOUND2)) {
				raw = MSG_ReadShort();
				anim->sound2 = bound(0, raw, MAX_SOUNDS - 1);
				anim->soundmask2 = MSG_ReadShort();
				// Secondary sounds share the same frame but use the normal weapon channel.
				CL_EZCSQC_AddPredictionSound(anim->sound2, anim->soundmask2, 1);
			}
			if (anim->flags & WEPPREDANIM_PROJECTILE) {
				raw = MSG_ReadShort();
				anim->projectile_model = bound(0, raw, MAX_MODELS - 1);
				for (k = 0; k < 3; k++) {
					anim->projectile_velocity[k] = MSG_ReadShort();
				}
				// Offsets are signed bytes so alternating nails can spawn left or right.
				for (k = 0; k < 3; k++) {
					anim->projectile_offset[k] = (signed char)MSG_ReadByte();
				}
			}
			anim->nextanim = MSG_ReadByte();
			if (anim->flags & WEPPREDANIM_BRANCH) {
				anim->altanim = MSG_ReadByte();
			}
			anim->length = MSG_ReadByte() * 10;
		}
	}

	if (cl_ezcsqc_debug.integer > 3 || (cl_ezcsqc_debug.integer > 1 && !had_model && wep->modelindex)) {
		Com_Printf("EZCSQC weapondef %s index=%d flags=%02x model=%d attack_time=%d anims=%d impulse=%d item=%d\n",
			source, wep_index, sendflags,
			wep->modelindex, wep->attack_time, wep->anim_number, wep->impulse, wep->itemflag);
	}
}

static void EntUpdate_WeaponDef(ezcsqc_entity_t *self, qbool is_new)
{
	ParseWeaponDefPayload(is_new ? "new" : "update", self->entnum);
}

static qbool WeaponPred_DefinitionReady(int weapon_index);

static void WeaponPred_SetModel(ezcsqc_entity_t *self, ezcsqc_weapon_state_t *ws)
{
	int weapon_index = ws->weapon_index;
	weppreddef_t *wep = &wpredict_definitions[bound(0, weapon_index, MAX_PREDWEPS - 1)];

	// The predicted weapon entity only draws after its definition has arrived.
	if (WeaponPred_DefinitionReady(weapon_index)) {
		self->modelindex = wep->modelindex;
		self->frame = ws->frame;
	}
	else {
		self->modelindex = 0;
	}
}

static double WeaponPred_LegacyEffectDelay(qbool projectile_horizon)
{
	double horizon;

	if (!cl_predict_legacy.integer || Q_atoi(Info_ValueForKey(cl.serverinfo, "sv_antilag")) != 1) {
		return 0;
	}

	horizon = projectile_horizon ? EZCSQC_PROJECTILE_REWIND_HORIZON : EZCSQC_HITSCAN_REWIND_HORIZON;
	return max(cls.latency - horizon, 0);
}

static qbool WeaponPred_FrameDelayElapsed(int frame_num, double delay)
{
	frame_t *frame = &cl.frames[frame_num & UPDATE_MASK];

	return delay <= 0 || frame->senttime + delay <= cls.realtime;
}

static qbool WeaponPred_AnimUsesProjectileHorizon(weppredanim_t *anim)
{
	return !!(anim->flags & WEPPREDANIM_PROJECTILE);
}

static qbool WeaponPred_WeaponUsesProjectileHorizon(weppreddef_t *wep)
{
	int i;

	for (i = 0; i < wep->anim_number; i++) {
		if (wep->anim_states[i].flags & WEPPREDANIM_PROJECTILE) {
			return true;
		}
	}

	return false;
}

static qbool WeaponPred_EffectDelayElapsed(int frame_num, weppredanim_t *anim)
{
	return WeaponPred_FrameDelayElapsed(frame_num, WeaponPred_LegacyEffectDelay(WeaponPred_AnimUsesProjectileHorizon(anim)));
}

static qbool WeaponPred_IsLightningStartupFrame(weppreddef_t *wep, weppredanim_t *anim)
{
	return wep->itemflag == IT_LIGHTNING &&
		(anim->flags & (WEPPREDANIM_ATTACK | WEPPREDANIM_LGBEAM)) == (WEPPREDANIM_ATTACK | WEPPREDANIM_LGBEAM) &&
		!(anim->flags & WEPPREDANIM_BRANCH);
}

static void WeaponPred_AdvanceLightningFrame(ezcsqc_weapon_state_t *ws)
{
	ws->frame++;
	if (ws->frame >= 5) {
		ws->frame = 1;
	}
}

static qbool WeaponPred_StateDelayElapsed(int frame_num, ezcsqc_weapon_state_t *ws)
{
	weppreddef_t *wep = &wpredict_definitions[bound(0, ws->weapon_index, MAX_PREDWEPS - 1)];

	return WeaponPred_FrameDelayElapsed(frame_num, WeaponPred_LegacyEffectDelay(WeaponPred_WeaponUsesProjectileHorizon(wep)));
}

static qbool WeaponPred_DefinitionReady(int weapon_index)
{
	weppreddef_t *wep;

	// Weapon index 0 is reserved for uninitialized/no-weapon state.
	if (weapon_index <= 0 || weapon_index >= MAX_PREDWEPS) {
		return false;
	}

	wep = &wpredict_definitions[weapon_index];
	if (!wep->modelindex || !wep->anim_number) {
		return false;
	}

	return true;
}

static qbool WeaponPred_SoundEnabled(void)
{
	return CL_PredictWeaponSoundEnabled();
}

static void WeaponPred_PlaySoundIndex(int sound, int chan, ezcsqc_weapon_state_t *ws)
{
	if (WeaponPred_SoundEnabled() && sound > 0 && sound < MAX_SOUNDS && cl.sound_precache[sound]) {
		if (cl_ezcsqc_debug.integer > 1) {
			Com_Printf("EZCSQC predicted sound frame=%d sound=%d client_time=%.3f\n",
				current_predframe, sound, ws->client_time);
		}
		S_StartSound(cl.playernum + 1, chan, cl.sound_precache[sound], pmove.origin, 1, 0);
	}
}

static void WeaponPred_PlayEffects(usercmd_t *u, player_state_t *ps, ezcsqc_weapon_state_t *ws, weppreddef_t *wep, weppredanim_t *anim)
{
	/*
	 * Prediction replays several historical usercmds every render frame. Effects
	 * must fire only once for newly-crossed frames, not every replay.
	 */
	if (!is_effectframe) {
		return;
	}

	if (cl_nopred_weapon.integer) {
		if (cl_ezcsqc_debug.integer > 1 && (anim->flags & (WEPPREDANIM_SOUND | WEPPREDANIM_PROJECTILE))) {
			Com_Printf("EZCSQC effect suppressed: cl_nopred_weapon frame=%d flags=%x\n", current_predframe, anim->flags);
		}
		return;
	}

	if ((current_effect_flags & EZCSQC_EFFECT_SOUND) && (anim->flags & WEPPREDANIM_SOUND) &&
		WeaponPred_EffectDelayElapsed(current_predframe, anim)) {
		int chan = WEPPREDANIM_HAS(anim->flags, WEPPREDANIM_SOUNDAUTO) ? 0 : 1;
		qbool lg_sound_throttled = WEPPREDANIM_HAS(anim->flags, WEPPREDANIM_LTIME) && ws->client_time < lg_twidth;
		// Lightning throttles only the loop sound; beam/muzzle effects still run every LG tick.
		if (lg_sound_throttled && cl_ezcsqc_debug.integer > 1) {
			Com_Printf("EZCSQC sound suppressed: LG time gate frame=%d client_time=%.3f lg_twidth=%.3f\n",
				current_predframe, ws->client_time, lg_twidth);
		}
		// The cvar can enable all sounds or mask off specific predicted sound classes.
		if (!lg_sound_throttled) {
			WeaponPred_PlaySoundIndex(anim->sound, chan, ws);
			if (WEPPREDANIM_HAS(anim->flags, WEPPREDANIM_SOUND2)) {
				// LG restarts lstart rapidly, but lhit still follows the native loop cadence.
				if ((anim->flags & WEPPREDANIM_LGBEAM) && !WEPPREDANIM_HAS(anim->flags, WEPPREDANIM_LTIME)) {
					if (ws->client_time >= lg_twidth) {
						WeaponPred_PlaySoundIndex(anim->sound2, 1, ws);
						lg_twidth = ws->client_time + 0.6f;
					}
				}
				else {
					WeaponPred_PlaySoundIndex(anim->sound2, 1, ws);
				}
			}
		}
		if (WEPPREDANIM_HAS(anim->flags, WEPPREDANIM_LTIME) && !lg_sound_throttled) {
			// Remember the predicted LG window so repeated replay frames stay quiet.
			lg_twidth = ws->client_time + 0.6f;
		}
		last_sound_effectframe = max(last_sound_effectframe, current_predframe);
	}

	if ((current_effect_flags & EZCSQC_EFFECT_PROJECTILE) && (anim->flags & WEPPREDANIM_PROJECTILE) &&
		WeaponPred_EffectDelayElapsed(current_predframe, anim)) {
		if (!CL_PredictProjectilesEnabled()) {
			if (cl_ezcsqc_debug.integer > 1) {
				Com_Printf("EZCSQC projectile suppressed: cl_predict_projectiles=%d sv_antilag=%s frame=%d model=%d\n",
					cl_predict_projectiles.integer, Info_ValueForKey(cl.serverinfo, "sv_antilag"),
					current_predframe, anim->projectile_model);
			}
			last_projectile_effectframe = max(last_projectile_effectframe, current_predframe);
		}
		else {
			// Projectile effects create only the local visual bridge; KTX still owns authority.
			if (cl_ezcsqc_debug.integer > 1) {
				Com_Printf("EZCSQC predicted projectile effect frame=%d model=%d client_time=%.3f\n",
					current_predframe, anim->projectile_model, ws->client_time);
			}
			if (WeaponPred_SpawnProjectile(u, ps, ws, anim)) {
				last_projectile_effectframe = max(last_projectile_effectframe, current_predframe);
			}
		}
	}
	if ((current_effect_flags & EZCSQC_EFFECT_PROJECTILE) && (anim->flags & WEPPREDANIM_LGBEAM) &&
		WeaponPred_EffectDelayElapsed(current_predframe, anim)) {
		// LG uses the projectile effect gate for its one-frame predicted beam.
		if (WeaponPred_PlayLGBeam(u, ps)) {
			last_projectile_effectframe = max(last_projectile_effectframe, current_predframe);
		}
	}

	last_effectframe = min(last_sound_effectframe, last_projectile_effectframe);
}

static void WeaponPred_StartFrame(usercmd_t *u, player_state_t *ps, ezcsqc_weapon_state_t *ws, weppreddef_t *wep, int framenum)
{
	int nextanim;
	weppredanim_t *anim;

	if (framenum < 0 || framenum >= wep->anim_number) {
		ws->client_thinkindex = 0;
		ws->client_nextthink = 0;
		return;
	}

	anim = WEPANIM(wep, framenum);

	/*
	 * KTX stores client_thinkindex as the next scheduled weapon function, not
	 * the state currently being displayed. State 0 is the idle/player_run state.
	 */
	if (framenum == 0 && (anim->flags & WEPPREDANIM_DEFAULT)) {
		ws->client_thinkindex = 0;
		ws->client_nextthink = 0;
		if (anim->mdlframe >= 0) {
			ws->frame = anim->mdlframe;
		}
		return;
	}

	// Branch attack states check +attack when the scheduled state executes.
	if ((anim->flags & (WEPPREDANIM_ATTACK | WEPPREDANIM_BRANCH)) == (WEPPREDANIM_ATTACK | WEPPREDANIM_BRANCH) &&
		(!(u->buttons & BUTTON_ATTACK) || ws->impulse)) {
		if (anim->altanim >= 0 && anim->altanim < wep->anim_number && (WEPANIM(wep, anim->altanim)->flags & WEPPREDANIM_DEFAULT)) {
			WeaponPred_StartFrame(u, ps, ws, wep, anim->altanim);
		}
		else {
			// LG has no idle state in its definition; stop the loop and let a fresh press restart it.
			ws->client_thinkindex = 0;
			ws->client_nextthink = 0;
		}
		return;
	}

	// Entering a weapon state is when predicted sounds/projectiles should fire.
	WeaponPred_PlayEffects(u, ps, ws, wep, anim);

	if (WeaponPred_IsLightningStartupFrame(wep, anim)) {
		/*
		 * KTX plays lstart and immediately enters player_light1(), which advances
		 * v_light.mdl on the same attack instead of waiting for the next think.
		 */
		WeaponPred_AdvanceLightningFrame(ws);
	}
	else if (anim->mdlframe >= 0) {
		ws->frame = anim->mdlframe;
	}
	else {
		/* Negative mdlframe encodes a simple looping range from the draft protocol. */
		ws->frame++;
		if (ws->frame > -anim->mdlframe) {
			ws->frame = 1;
		}
	}

	// Branching attack states loop while +attack is held, otherwise they return idle.
	nextanim = anim->nextanim;
	if (anim->flags & WEPPREDANIM_ATTACK) {
		if ((anim->flags & WEPPREDANIM_BRANCH) && wep->itemflag == IT_LIGHTNING) {
			/*
			 * Native player_light1/2 schedule the next beam think at 100 ms
			 * but hold W_Attack off for 200 ms, preventing held LG from
			 * re-entering the lstart state every branch tick.
			 */
			ws->attack_finished = ws->client_time + 0.2f;
		}
		else if (anim->flags & WEPPREDANIM_BRANCH) {
			ws->attack_finished = ws->client_time + LENGTH2S(wep->attack_time);
		}
		else {
			ws->attack_finished = ws->client_time + LENGTH2S(wep->attack_time);
		}
	}

	ws->client_thinkindex = nextanim;
	ws->client_nextthink = anim->length ? ws->client_time + LENGTH2S(anim->length) : 0;
}

static void WeaponPred_WAttack(usercmd_t *u, player_state_t *ps, ezcsqc_weapon_state_t *ws)
{
	int i;
	weppreddef_t *wep = &wpredict_definitions[bound(0, ws->weapon_index, MAX_PREDWEPS - 1)];
	weppredanim_t *anim;

	// Do not start a new predicted attack until the weapon is ready and +attack is held.
	if (ws->client_time < ws->attack_finished || !(u->buttons & BUTTON_ATTACK)) {
		if (cl_ezcsqc_debug.integer > 3 && (u->buttons & BUTTON_ATTACK)) {
			Com_Printf("EZCSQC attack not ready frame=%d weapon=%d client_time=%.3f attack_finished=%.3f diff=%.3f think=%d\n",
				current_predframe, ws->weapon_index, ws->client_time, ws->attack_finished,
				ws->attack_finished - ws->client_time, ws->client_thinkindex);
		}
		return;
	}

	// Local +attack starts the visual shot; the server state only supplied the script.
	for (i = 0; i < wep->anim_number; i++) {
		anim = WEPANIM(wep, i);
		if (!(anim->flags & WEPPREDANIM_DEFAULT)) {
			continue;
		}
		if (!(anim->flags & WEPPREDANIM_ATTACK)) {
			break;
		}
		if (cl_ezcsqc_debug.integer > 3) {
			Com_Printf("EZCSQC default attack frame=%d weapon=%d anim=%d animflags=%x client_time=%.3f\n",
				current_predframe, ws->weapon_index, i, anim->flags, ws->client_time);
		}
		if (ws->weapon_index == 1) {
			float r;

			// KTX picks between axe frame groups deterministically from client_time.
			r = abs((((int)(ws->client_time * 931.75) << 11) + ((int)(ws->client_time) >> 6)) % 1000) / 1000.0f;
			WeaponPred_StartFrame(u, ps, ws, wep, ((r >= 0.25f && r < 0.5f) || r >= 0.75f) ? 5 : 1);
		}
		else {
			WeaponPred_StartFrame(u, ps, ws, wep, anim->nextanim);
		}
		// The default attack state authorizes the shot; state 1 carries the visible effect.
		ws->attack_finished = ws->client_time + LENGTH2S(wep->attack_time);
		break;
	}

	if (i == wep->anim_number && wep->anim_number > 0 && (WEPANIM(wep, 0)->flags & WEPPREDANIM_ATTACK)) {
		// Weapons without a default state, such as LG, start directly from state 0.
		WeaponPred_StartFrame(u, ps, ws, wep, 0);
	}
}

static void WeaponPred_Logic(usercmd_t *u, player_state_t *ps, ezcsqc_weapon_state_t *ws)
{
	float time_held;
	int frame_to_go = ws->client_thinkindex;
	weppreddef_t *wep = &wpredict_definitions[bound(0, ws->weapon_index, MAX_PREDWEPS - 1)];

	// No scheduled weapon think, invalid state, or it is not due yet.
	if (!ws->client_nextthink || frame_to_go < 0 || frame_to_go >= wep->anim_number || ws->client_time < ws->client_nextthink) {
		return;
	}

	// Temporarily evaluate the state at its scheduled think time.
	time_held = ws->client_time;
	ws->client_time = ws->client_nextthink;
	ws->client_nextthink = 0;

	// Restore the replay time after applying any scheduled state transition.
	WeaponPred_StartFrame(u, ps, ws, wep, frame_to_go);
	ws->client_time = time_held;
}

typedef enum {
	WEAPONPRED_SWITCH_UNRESOLVED,
	WEAPONPRED_SWITCH_BLOCKED,
	WEAPONPRED_SWITCH_APPLIED
} weaponpred_switch_result_t;

static qbool WeaponPred_CanUseWeapon(weppreddef_t *wep, ezcsqc_weapon_state_t *ws)
{
	int items = cl.stats[STAT_ITEMS];

	if (!(items & wep->itemflag)) {
		return false;
	}

	switch (wep->impulse) {
	case 2:
		return ws->ammo_shells >= 1;
	case 3:
		return ws->ammo_shells >= 2;
	case 4:
		return ws->ammo_nails >= 1;
	case 5:
		return ws->ammo_nails >= 2;
	case 6:
	case 7:
		return ws->ammo_rockets >= 1;
	case 8:
		return ws->ammo_cells >= 1;
	default:
		return true;
	}
}

static qbool WeaponPred_IsPlayablePMType(pmtype_t pm_type)
{
	return pm_type == PM_NORMAL || pm_type == PM_FLY;
}

static void WeaponPred_ClearPredictedLightningBeam(void)
{
	if (predicted_lg_beam_echo_suppress_until > 0) {
		CL_ClearBeam(cl.playernum + 1);
		predicted_lg_beam_echo_suppress_until = 0;
	}
	lg_twidth = 0;
}

static void WeaponPred_UpdatePlayableTransition(void)
{
	pmtype_t current_pm_type;
	pmtype_t previous_pm_type;

	if (cl.validsequence <= 0 || cl.oldvalidsequence <= 0) {
		return;
	}

	current_pm_type = cl.frames[cl.validsequence & UPDATE_MASK].playerstate[cl.playernum].pm_type;
	previous_pm_type = cl.frames[cl.oldvalidsequence & UPDATE_MASK].playerstate[cl.playernum].pm_type;

	if (!WeaponPred_IsPlayablePMType(previous_pm_type) && WeaponPred_IsPlayablePMType(current_pm_type) &&
		playable_transition_sequence != cl.validsequence) {
		/*
		 * Packet playerstate and the owner-only CSQC weapon baseline are not an
		 * atomic update. Wait for the first post-transition weapon update before
		 * replaying. Respawns are identified separately by the explicit generation
		 * encoded with WEAPONINFO_INDEX; update completeness is not provenance.
		 */
		playable_transition_sequence = cl.validsequence;
		playable_weapon_update_pending = true;
		WeaponPred_ClearPredictedLightningBeam();
	}
}

static weaponpred_switch_result_t WeaponPred_SwitchWeapon(int impulse, ezcsqc_weapon_state_t *ws)
{
	int i;

	// Weapon switches obey the same attack_finished gate as the server.
	if (ws->client_time < ws->attack_finished) {
		return WEAPONPRED_SWITCH_BLOCKED;
	}

	// Find the predicted weapon definition mapped to the requested impulse.
	for (i = 0; i < MAX_PREDWEPS; i++) {
		weppreddef_t *wep = &wpredict_definitions[i];
		if (wep->impulse != impulse) {
			continue;
		}

		if (!WeaponPred_CanUseWeapon(wep, ws)) {
			return WEAPONPRED_SWITCH_UNRESOLVED;
		}

		if (ws->weapon_index == i) {
			return WEAPONPRED_SWITCH_APPLIED;
		}

		// The beam tempent expires naturally; clearing here can erase a one-cell
		// tap before the renderer sees it when weaponhide switches immediately.
		if (wpredict_definitions[bound(0, ws->weapon_index, MAX_PREDWEPS - 1)].itemflag == IT_LIGHTNING &&
			wep->itemflag != IT_LIGHTNING) {
			lg_twidth = 0;
		}

		// Reset the predicted FSM to the new weapon's first frame.
		ws->weapon_index = i;
		ws->weapon = wep->itemflag;
		ws->client_thinkindex = 0;
		ws->client_nextthink = 0;
		ws->frame = WEPANIM(wep, 0)->mdlframe;
		return WEAPONPRED_SWITCH_APPLIED;
	}

	return WEAPONPRED_SWITCH_UNRESOLVED;
}

static void WeaponPred_Simulate(usercmd_t u, player_state_t ps, ezcsqc_weapon_state_t *ws)
{
	qbool had_impulse = false;
	weaponpred_switch_result_t switch_result = WEAPONPRED_SWITCH_APPLIED;

	// KTX can force prediction off while still letting time advance.
	if (ws->client_predflags == PRDFL_FORCEOFF) {
		WeaponPred_ClearPredictedLightningBeam();
		ws->client_time += u.msec * 0.001f;
		ws->impulse = 0;
		ws->attack_finished = max(ws->attack_finished, ws->client_time + 0.05f);
		return;
	}

	// Locked/non-playable movement states should not synthesize local attacks.
	if (ps.pm_type == PM_DEAD || ps.pm_type == PM_NONE || ps.pm_type == PM_LOCK) {
		WeaponPred_ClearPredictedLightningBeam();
		ws->impulse = 0;
		ws->attack_finished = ws->client_time + 0.05f;
		return;
	}

	// Replay the usercmd's elapsed time before evaluating weapon logic.
	ws->client_time += u.msec * 0.001f;
	if (u.impulse) {
		ws->impulse = u.impulse;
	}
	// KTX discards attacks and weapon switches for 50 ms after respawn.
	if (ws->client_time < respawn_attack_guard_until) {
		return;
	}
	// Run scheduled animation logic before accepting switches or attacks.
	WeaponPred_Logic(&u, &ps, ws);

	if (ws->impulse) {
		had_impulse = true;
		switch_result = WeaponPred_SwitchWeapon(ws->impulse, ws);

		// KTX keeps blocked weapon switches queued until attack_finished expires.
		if (switch_result != WEAPONPRED_SWITCH_BLOCKED) {
			ws->impulse = 0;
		}
	}

	// If this command carried an impulse, KTX consumes it before weapon attack.
	if (had_impulse) {
		// A timing-blocked switch remains queued and must not fire the old weapon.
		if (switch_result == WEAPONPRED_SWITCH_BLOCKED) {
			return;
		}
		// KTX consumes unavailable weapon impulses but still fires the current weapon.
	}

	WeaponPred_WAttack(&u, &ps, ws);
}

static qbool WeaponPred_Predraw(ezcsqc_entity_t *self)
{
	int i = 1;
	int effect_threshold;
	int slot = cl.validsequence & UPDATE_MASK;

	/*
	 * Match CL_PredictMove(): start from the last confirmed server frame and
	 * replay only unconfirmed local commands. Replaying cl.validsequence again
	 * duplicates the already-acknowledged command; replaying older commands can
	 * move attack_finished forward before the current +attack is processed.
	 */
	ws_predicted = ws_server[slot];
	/*
	 * A timing-only update can acknowledge a predicted shot whose server
	 * attack delta was lost. Keep its post-command firing state until an
	 * explicit attack update corrects it, instead of predicting a new shot
	 * from the inherited idle cooldown on every packet. Sequence/revision
	 * tags exclude wrapped slots, respawns and superseded server baselines.
	 */
	if (ws_saved_sequence[slot] == cl.validsequence && ws_saved_revision[slot] == weapon_state_revision &&
		ws_saved[slot].weapon_index == ws_predicted.weapon_index &&
		ws_saved[slot].attack_finished > ws_predicted.attack_finished) {
		ws_predicted.attack_finished = ws_saved[slot].attack_finished;
		ws_predicted.client_nextthink = ws_saved[slot].client_nextthink;
		ws_predicted.client_thinkindex = ws_saved[slot].client_thinkindex;
		ws_predicted.frame = ws_saved[slot].frame;
	}
	ws_presented = ws_predicted;
	effect_threshold = bound(
		cl.validsequence + 1,
		cls.netchan.outgoing_sequence - (cl_predict_buffer.integer + 1),
		cls.netchan.outgoing_sequence - 1);
	if (cl_ezcsqc_debug.integer > 3) {
		Com_Printf("EZCSQC pred range valid=%d outgoing=%d threshold=%d last_effect=%d buffer=%d\n",
			cl.validsequence, cls.netchan.outgoing_sequence, effect_threshold, last_effectframe, cl_predict_buffer.integer);
	}

	/*
	 * Rebuild the weapon state by replaying pending usercmds on top of the last
	 * server update. Newer commands are retained for prediction bookkeeping,
	 * while the rendered state stops at the same threshold as their effects.
	 */
	for (; i < UPDATE_BACKUP - 1 && cl.validsequence + i < cls.netchan.outgoing_sequence; i++) {
		frame_t *to = &cl.frames[(cl.validsequence + i) & UPDATE_MASK];
		int frame_num = cl.validsequence + i;
		current_predframe = frame_num;
		is_effectframe = false;
		current_effect_flags = 0;
		/*
		 * Only newly eligible frames may emit one-shot predicted effects.
		 * Legacy-delay modes hold back each local effect only after its matching
		 * server rewind horizon: 250 ms for instant/hitscan effects, 80 ms for
		 * projectile-bearing animations.
		 */
		if (frame_num <= effect_threshold && frame_num > last_sound_effectframe) {
			current_effect_flags |= EZCSQC_EFFECT_SOUND;
		}
		if (frame_num <= effect_threshold && frame_num > last_projectile_effectframe) {
			current_effect_flags |= EZCSQC_EFFECT_PROJECTILE;
		}
		if (current_effect_flags) {
			is_effectframe = true;
		}
		WeaponPred_Simulate(to->cmd, to->playerstate[cl.playernum], &ws_predicted);
		if (frame_num <= effect_threshold && WeaponPred_StateDelayElapsed(frame_num, &ws_predicted)) {
			ws_presented = ws_predicted;
		}
		// Store the state after this command for when the server acknowledges it.
		ws_saved[frame_num & UPDATE_MASK] = ws_predicted;
		ws_saved_sequence[frame_num & UPDATE_MASK] = frame_num;
		ws_saved_revision[frame_num & UPDATE_MASK] = weapon_state_revision;
	}

	WeaponPred_SetModel(self, &ws_presented);
	return false;
}

static void EntUpdate_WeaponInfo(ezcsqc_entity_t *self, qbool is_new)
{
	int sendflags = MSG_ReadByte();
	ezcsqc_weapon_state_t *ws_current = &ws_server[cls.netchan.incoming_sequence & UPDATE_MASK];
	qbool was_viewweapon = (ezcsqc.weapon_prediction && viewweapon == self);
	qbool completes_playable_transition;
	qbool generation_changed = false;

	if (!was_viewweapon) {
		// A replacement weapon-info entity needs its own complete baseline.
		memset(&ws_authoritative, 0, sizeof(ws_authoritative));
		weapon_info_fields = 0;
		weapon_info_sequence = -1;
		++weapon_state_revision;
	}

	WeaponPred_UpdatePlayableTransition();
	completes_playable_transition = playable_weapon_update_pending &&
		cl.validsequence == cls.netchan.incoming_sequence &&
		cl.validsequence >= playable_transition_sequence;

	/*
	 * mvdsv writes CSQC entities after packetentities, so CL_ParsePacketEntities()
	 * normally advances cl.validsequence for this server frame. Use the packet
	 * sequence even when its entity delta was rejected, so a weapon update
	 * cannot overwrite the preceding valid frame's baseline. Delta from the
	 * latest weapon update: a valid entity frame need not contain weapon info
	 * when the server deferred its CSQC tail. Its ring slot may be much older.
	 */
	*ws_current = ws_authoritative;

	if (sendflags & WEAPONINFO_INDEX) {
		int encoded_weapon_index;
		int received_generation;

		// Weapon index updates bind the server weapon to a previously sent definition.
		ws_current->impulse = MSG_ReadByte();
		encoded_weapon_index = MSG_ReadByte();
		received_generation = encoded_weapon_index >> WEAPONINFO_GENERATION_SHIFT;
		ws_current->weapon_index = encoded_weapon_index & WEAPONINFO_WEAPON_MASK;
		generation_changed = weapon_generation >= 0 && received_generation != weapon_generation;
		weapon_generation = received_generation;
	}
	if (sendflags & WEAPONINFO_AMMO_SHELLS) {
		ws_current->ammo_shells = MSG_ReadByte();
	}
	if (sendflags & WEAPONINFO_AMMO_NAILS) {
		ws_current->ammo_nails = MSG_ReadByte();
	}
	if (sendflags & WEAPONINFO_AMMO_ROCKETS) {
		ws_current->ammo_rockets = MSG_ReadByte();
	}
	if (sendflags & WEAPONINFO_AMMO_CELLS) {
		ws_current->ammo_cells = MSG_ReadByte();
	}
	if (sendflags & WEAPONINFO_ATTACK) {
		// Attack timing is the server baseline that local replay predicts from.
		ws_current->attack_finished = MSG_ReadFloat();
		ws_current->client_nextthink = MSG_ReadFloat();
		ws_current->client_thinkindex = MSG_ReadByte();
	}
	if (sendflags & WEAPONINFO_TIMING) {
		// Client time and frame keep the viewmodel FSM aligned to KTX.
		ws_current->client_time = MSG_ReadFloat();
		ws_current->frame = MSG_ReadByte();
	}
	if (sendflags & WEAPONINFO_PRED_PING) {
		// Pred flags include server-side permission to predict local attacks.
		ws_current->client_predflags = MSG_ReadByte();
		ws_current->client_ping = MSG_ReadByte() / 1000.0f;
	}
	if (ws_current->weapon_index == 1 && ws_current->frame >= 5 &&
		ws_current->client_thinkindex >= 2 && ws_current->client_thinkindex <= 4) {
		// KTX reuses axe think indices 2-4 for both viewmodel frame groups.
		ws_current->client_thinkindex += 4;
	}
	if (generation_changed) {
		// A generation change explicitly identifies KTX's post-respawn weapon state.
		weapon_info_fields = 0;
		++weapon_state_revision;
		respawn_attack_guard_until = ws_current->client_time + 0.05f;
		WeaponPred_ClearPredictedLightningBeam();
	}
	if (completes_playable_transition) {
		playable_weapon_update_pending = false;
	}
	if ((sendflags & WEAPONINFO_ATTACK) || ws_current->weapon_index != ws_authoritative.weapon_index ||
		((ws_current->client_predflags == PRDFL_FORCEOFF) != (ws_authoritative.client_predflags == PRDFL_FORCEOFF))) {
		// Server firing corrections, weapon changes and permission changes win.
		++weapon_state_revision;
	}
	weapon_info_fields |= sendflags;
	ws_authoritative = *ws_current;
	if (sendflags & WEAPONINFO_TIMING) {
		weapon_info_sequence = cls.netchan.incoming_sequence;
	}

	/*
	 * Do this for every weapon-info update, not only newly allocated EZCSQC
	 * slots. Servers are allowed to keep reusing an existing CSQC entity number,
	 * and the first weapon-info payload seen by this client may therefore arrive
	 * with is_new == false.
	 */
	self->drawmask = DRAWMASK_VIEWMODEL;
	self->predraw = WeaponPred_Predraw;
	ezcsqc.weapon_prediction = true;
	viewweapon = self;

	if (cl_ezcsqc_debug.integer > 3 || (cl_ezcsqc_debug.integer > 1 && !was_viewweapon)) {
		Com_Printf("EZCSQC weaponinfo %s ent=%d flags=%02x weapon_index=%d frame=%d client_time=%.3f attack_finished=%.3f predflags=%d ping=%.3f\n",
			is_new ? "new" : "update", self->entnum, sendflags, ws_current->weapon_index, ws_current->frame,
			ws_current->client_time, ws_current->attack_finished, ws_current->client_predflags, ws_current->client_ping);
	}
}

static void EntUpdate_Projectile(ezcsqc_entity_t *self, qbool is_new)
{
	int sendflags = MSG_ReadByte();

	/*
	 * Match KTX's post-port payload exactly. PROJECTILE_OWNER contains only the
	 * owner entity; the old quantized client_time byte is intentionally gone.
	 */
	if (sendflags & PROJECTILE_ORIGIN) {
		// Origin packets carry the authoritative state used for extrapolation.
		self->s_origin[0] = MSG_ReadCoord();
		self->s_origin[1] = MSG_ReadCoord();
		self->s_origin[2] = MSG_ReadCoord();
		self->s_velocity[0] = MSG_ReadCoord();
		self->s_velocity[1] = MSG_ReadCoord();
		self->s_velocity[2] = MSG_ReadCoord();
		self->s_time = MSG_ReadFloat();
		if (!cl.servertime_works) {
			// Legacy STAT_TIME updates can take five seconds to arrive on join.
			// This snapshot already contains an authoritative server timestamp.
			cl.servertime = self->s_time;
			cl.servertime_works = true;
		}
	}
	if (sendflags & PROJECTILE_MODEL) {
		model_t *model;
		// Model/effects determine the local trail, light, and grenade behavior.
		self->modelindex = MSG_ReadShort();
		self->effects = MSG_ReadShort();
		if (self->modelindex < 0 || self->modelindex >= MAX_MODELS || !cl.model_precache[self->modelindex]) {
			self->modelindex = 0;
			self->modelflags = 0;
		}
		else {
			model = cl.model_precache[self->modelindex];
			self->modelflags = model->flags;
			if ((self->effects & EF_GRENADE) || model->modhint == MOD_GRENADE) {
				// Grenades use bounce simulation between sparse server origin updates.
				self->projectile_type = 1;
				self->effects |= EF_GRENADE;
			}
			if (model->modhint == MOD_SPIKE) {
				// Spike models need an explicit nail-trail effect for the shared trail path.
				self->modelflags |= EF_NAILTRAIL;
				self->effects |= 256;
			}
		}
	}
	if (sendflags & PROJECTILE_ANGLES) {
		// Initial angles seed model orientation and grenade spin phase.
		self->angles[0] = MSG_ReadAngle();
		self->angles[1] = MSG_ReadAngle();
		self->angles[2] = MSG_ReadAngle();
	}
	if (sendflags & PROJECTILE_OWNER) {
		// Owner links server projectiles to matching local predictions.
		self->ownernum = MSG_ReadShort();
	}
	if (sendflags & PROJECTILE_SPAWN_ORIGIN) {
		vec3_t spawn_origin, diff;
		// Spawn origin is a trail seed, not a later correction target.
		spawn_origin[0] = MSG_ReadCoord();
		spawn_origin[1] = MSG_ReadCoord();
		spawn_origin[2] = MSG_ReadCoord();
		VectorSubtract(spawn_origin, self->s_origin, diff);
		/*
		 * KTX may keep sending the original spawn point on later updates.
		 * It is only a seed for a new trail; applying it after creation snaps
		 * the trail origin backward and makes the trail appear to restart.
		 */
		if (is_new && VectorLength(diff) < 150) {
			VectorCopy(spawn_origin, self->trail_origin);
		}
	}

	if (is_new) {
		// New projectiles become renderable EZCSQC entities with packet-style trail state.
		self->drawmask = DRAWMASK_PROJECTILE;
		self->predraw = Predraw_Projectile;
		if (!self->trail_origin[0] && !self->trail_origin[1] && !self->trail_origin[2]) {
			VectorCopy(self->s_origin, self->trail_origin);
		}
		VectorCopy(self->s_origin, self->oldorigin);
		VectorCopy(self->trail_origin, self->partorg);
		VectorCopy(self->trail_origin, self->cent.old_origin);
		VectorCopy(self->trail_origin, self->cent.lerp_origin);
		VectorCopy(self->trail_origin, self->cent.trails[0].stop);
		VectorCopy(self->trail_origin, self->cent.trails[1].stop);
		VectorCopy(self->trail_origin, self->cent.trails[2].stop);
		VectorCopy(self->trail_origin, self->cent.trails[3].stop);
		if (CL_EZCSQC_ProjectileVisualEffects(self) & EF_GRENADE) {
			CL_EZCSQC_SetGrenadeServerState(self, true);
		}
	}
	else if ((sendflags & PROJECTILE_ORIGIN) && (CL_EZCSQC_ProjectileVisualEffects(self) & EF_GRENADE)) {
		// Live grenade corrections reset physics state but keep client-owned spin continuity.
		CL_EZCSQC_SetGrenadeServerState(self, false);
	}

	if (is_new) {
		// Adopt or retire any matching local prediction once authority arrives.
		if (CL_EZCSQC_RemoveMatchedLocalProjectile(self)) {
			return;
		}

		if (!(CL_EZCSQC_ProjectileVisualEffects(self) & EF_GRENADE)) {
			vec3_t origin;

			// Drop non-bouncing projectiles that already hit local geometry before first draw.
			VectorMA(self->s_origin, max(cl.servertime - self->s_time, 0), self->s_velocity, origin);
			if (CL_EZCSQC_ProjectileTraceBlocked(self->s_origin, origin)) {
				CL_EZCSQC_Ent_Remove(self);
				return;
			}
		}
	}

	if (cl_ezcsqc_debug.integer > 3) {
		Com_Printf("EZCSQC projectile %s ent=%d flags=%02x model=%d effects=%d org=(%.1f %.1f %.1f) vel=(%.1f %.1f %.1f)\n",
			is_new ? "new" : "update", self->entnum, sendflags, self->modelindex, self->effects,
			self->s_origin[0], self->s_origin[1], self->s_origin[2],
			self->s_velocity[0], self->s_velocity[1], self->s_velocity[2]);
	}
}

/* Consume the pre-native KTX projectile payload (NENT_PROJECTILE=10). */
static void EntUpdate_LegacyProjectile(ezcsqc_entity_t *self, qbool is_new)
{
	int sendflags = MSG_ReadByte();
	if (sendflags & 1) {
		self->s_origin[0] = MSG_ReadCoord(); self->s_origin[1] = MSG_ReadCoord(); self->s_origin[2] = MSG_ReadCoord();
		self->s_velocity[0] = MSG_ReadCoord(); self->s_velocity[1] = MSG_ReadCoord(); self->s_velocity[2] = MSG_ReadCoord();
		self->s_time = MSG_ReadFloat();
	}
	if (sendflags & 2) {
		self->modelindex = MSG_ReadShort();
		self->effects = MSG_ReadShort();
	}
	if (sendflags & 4) {
		self->angles[0] = MSG_ReadAngle(); self->angles[1] = MSG_ReadAngle(); self->angles[2] = MSG_ReadAngle();
	}
	if (sendflags & 8) {
		/* Legacy QC ReadEntityNum() is a short, not a byte. */
		self->ownernum = MSG_ReadShort();
		(void)MSG_ReadByte(); /* legacy quantized antilag time */
	}
	if (is_new) {
		self->drawmask = DRAWMASK_PROJECTILE;
		self->predraw = Predraw_Projectile;
		VectorCopy(self->s_origin, self->trail_origin);
		VectorCopy(self->s_origin, self->oldorigin);
	}
}

/* Consume the pre-native KTX weapon prediction payload (NENT_WEAPONPRED=20).
 * The modern client deliberately does not enable prediction from this schema;
 * this routine only keeps the network stream aligned for legacy servers. */
static void EntUpdate_LegacyWeaponPred(void)
{
	int sendflags = MSG_ReadByte();
	if (sendflags & 1) { (void)MSG_ReadByte(); (void)MSG_ReadShort(); }
	if (sendflags & 2) (void)MSG_ReadByte();
	if (sendflags & 4) (void)MSG_ReadByte();
	if (sendflags & 8) (void)MSG_ReadByte();
	if (sendflags & 16) (void)MSG_ReadByte();
	if (sendflags & 32) { (void)MSG_ReadFloat(); (void)MSG_ReadFloat(); (void)MSG_ReadByte(); }
	if (sendflags & 64) { (void)MSG_ReadFloat(); (void)MSG_ReadByte(); }
	if (sendflags & 128) { (void)MSG_ReadByte(); (void)MSG_ReadByte(); }
}

static void CL_EZCSQC_Ent_Update(ezcsqc_entity_t *self, qbool is_new)
{
	int type = MSG_ReadByte();

	// Seeing any EZCSQC payload means the negotiated extension is active in practice.
	ezcsqc.active = true;
	if (cl_ezcsqc_debug.integer > 3) {
		Com_Printf("EZCSQC entity %s ent=%d type=%d\n", is_new ? "new" : "update", self->entnum, type);
	}

	// Dispatch by the first byte of each entity payload.
	switch (type) {
	case EZCSQC_LEGACY_PROJECTILE:
		EntUpdate_LegacyProjectile(self, is_new);
		break;
	case EZCSQC_LEGACY_WEAPONPRED:
		EntUpdate_LegacyWeaponPred();
		break;
	case EZCSQC_PROJECTILE:
		EntUpdate_Projectile(self, is_new);
		break;
	case EZCSQC_WEAPONINFO:
		EntUpdate_WeaponInfo(self, is_new);
		break;
	case EZCSQC_WEAPONDEF:
		EntUpdate_WeaponDef(self, is_new);
		break;
	default:
		Host_Error("CL_EZCSQC_Ent_Update: unknown entity type %d", type);
		break;
	}
}

void CL_EZCSQC_ParseEntities(void)
{
	int entnum;

	/*
	 * svc_fte_csqcentities is a sequence of:
	 *   short entnum, payload...
	 *   short entnum|0x8000 for removals
	 *   short 0 terminator
	 */
	while (!msg_badread) {
		qbool is_new = false;
		ezcsqc_entity_t *ent;

		// Entity words are unsigned on the wire; high bit marks removals.
		entnum = (unsigned short) MSG_ReadShort();
		if (!entnum) {
			return;
		}

		if (entnum & 0x8000) {
			ezcsqc_entity_t *removed;

			// Strip the remove bit before looking up the networked entity slot.
			entnum &= 0x7fff;
			if (entnum >= MAX_EDICTS) {
				Host_Error("CL_EZCSQC_ParseEntities: bad remove entity %d", entnum);
			}
			removed = ezcsqc_networkedents[entnum];
			if (cl_ezcsqc_debug.integer > 1) {
				Com_Printf("EZCSQC remove message ent=%d known=%d drawmask=%x model=%d projectile=%d local=%d\n",
					entnum, removed && !removed->isfree, removed ? removed->drawmask : 0,
					removed ? removed->modelindex : 0,
					removed ? !!(removed->drawmask & DRAWMASK_PROJECTILE) : 0,
					removed ? removed->local_projectile : 0);
			}
			CL_EZCSQC_Ent_Remove(ezcsqc_networkedents[entnum]);
			ezcsqc_networkedents[entnum] = NULL;
			continue;
		}

		if (entnum >= MAX_EDICTS) {
			Host_Error("CL_EZCSQC_ParseEntities: bad entity %d", entnum);
		}

		// Create a local slot on first sight of a server CSQC entity number.
		ent = ezcsqc_networkedents[entnum];
		if (!ent || ent->isfree) {
			ent = CL_EZCSQC_Ent_Spawn();
			ent->entnum = entnum;
			ezcsqc_networkedents[entnum] = ent;
			is_new = true;
		}

		CL_EZCSQC_Ent_Update(ent, is_new);
	}
}

void CL_EZCSQC_ParseSetup(void)
{
	int version = MSG_ReadByte();
	int count = MSG_ReadByte();
	int i;

	if (version != 1) {
		Host_Error("CL_EZCSQC_ParseSetup: unsupported setup version %d", version);
	}
	if (count < 0 || count > MAX_PREDWEPS) {
		Host_Error("CL_EZCSQC_ParseSetup: bad weapondef count %d", count);
	}

	for (i = 0; i < count; i++) {
		int type = MSG_ReadByte();

		if (type != EZCSQC_WEAPONDEF) {
			Host_Error("CL_EZCSQC_ParseSetup: unexpected setup type %d at record %d", type, i);
		}
		ParseWeaponDefPayload("setup", -1);
	}

	setup_ready = true;
	CL_SendClientCommand(true, "ezcsqc_ready 2");
}

static qbool CL_EZCSQC_HasCurrentWeaponState(void)
{
	return CL_EZCSQC_Active() && (weapon_info_fields & WEAPONINFO_ALL) == WEAPONINFO_ALL &&
		cl.validsequence > 0 && weapon_info_sequence == cl.validsequence &&
		cls.netchan.outgoing_sequence - cl.validsequence < UPDATE_BACKUP - 1 &&
		WeaponPred_DefinitionReady(ws_server[cl.validsequence & UPDATE_MASK].weapon_index);
}

static qbool CL_EZCSQC_CanPredictWeaponEffects(void)
{
	player_state_t *ps;
	ezcsqc_weapon_state_t *ws;

	// Missing weapon updates leave no current baseline for effects or echo suppression.
	if (!CL_EZCSQC_HasCurrentWeaponState()) {
		return false;
	}
	WeaponPred_UpdatePlayableTransition();
	if (playable_weapon_update_pending) {
		return false;
	}

	ps = &cl.frames[cl.validsequence & UPDATE_MASK].playerstate[cl.playernum];
	// Dead/locked/non-playable states do not run local weapon prediction, so server effects are authoritative.
	if (ps->pm_type == PM_DEAD || ps->pm_type == PM_NONE || ps->pm_type == PM_LOCK) {
		WeaponPred_ClearPredictedLightningBeam();
		return false;
	}

	ws = &ws_server[cl.validsequence & UPDATE_MASK];
	// KTX uses PRDFL_FORCEOFF for states like wipeout round_pause where server weapon effects still play.
	if (ws->client_predflags == PRDFL_FORCEOFF) {
		WeaponPred_ClearPredictedLightningBeam();
		return false;
	}

	return true;
}

qbool CL_EZCSQC_PredictedBeamActive(void)
{
	return ezcsqc.weapon_prediction && !cl_nopred_weapon.integer && cl_predict_beam.integer &&
		CL_EZCSQC_CanPredictWeaponEffects() && CL_PredictWeaponAnimationEnabled() &&
		cl.time <= predicted_lg_beam_echo_suppress_until;
}

qbool CL_EZCSQC_PredictedWeaponSoundsActive(void)
{
	return ezcsqc.weapon_prediction && !cl_nopred_weapon.integer && cl_predict_weaponsound.integer &&
		CL_EZCSQC_CanPredictWeaponEffects() && CL_PredictWeaponSoundEnabled();
}

qbool CL_EZCSQC_Event_Sound(int entnum, int channel, int soundnumber, float vol, float attenuation, vec3_t pos, float pitchmod, float flags)
{
	weppredsound_t *snd;
	sfx_t *server_sfx = NULL;

	(void)vol;
	(void)attenuation;
	(void)pos;
	(void)pitchmod;
	(void)flags;

	// Suppress only sounds the client could have predicted; otherwise preserve the server sound.
	if (!CL_EZCSQC_PredictedWeaponSoundsActive()) {
		return false;
	}
	if (soundnumber > 0 && soundnumber < MAX_SOUNDS) {
		server_sfx = cl.sound_precache[soundnumber];
	}
	if (entnum != cl.playernum + 1) {
		return false;
	}

	// Return true to tell normal sound parsing that prediction already played it.
	for (snd = predictionsoundlist; snd; snd = snd->next) {
		// SOUNDAUTO predictions use channel 0, but server echoes may arrive on a weapon channel.
		if ((snd->chan == channel || snd->chan == 0) &&
			(snd->index == soundnumber ||
			 (server_sfx && snd->index > 0 && snd->index < MAX_SOUNDS &&
			  cl.sound_precache[snd->index] && !strcmp(cl.sound_precache[snd->index]->name, server_sfx->name)))) {
			return true;
		}
	}

	return false;
}

static void CL_EZCSQC_DebugViewWeaponSkip(const char *reason)
{
	static const char *last_reason;
	static qbool last_attack_down;
	static double next_print_time;
	qbool attack_down;
	double now;

	if (cl_ezcsqc_debug.integer <= 1) {
		return;
	}

	// Use the newest queued command to report whether the user is actively firing.
	attack_down = (cls.netchan.outgoing_sequence > 0) &&
		(cl.frames[(cls.netchan.outgoing_sequence - 1) & UPDATE_MASK].cmd.buttons & BUTTON_ATTACK);
	now = Sys_DoubleTime();

	/*
	 * At debug level 2, persistent skip reasons should explain why prediction
	 * is unavailable without printing forever while the player is idle. When
	 * +attack is down, repeat the line once per second so firing-delay tests
	 * still show the active gate.
	 */
	if (cl_ezcsqc_debug.integer == 2 && !attack_down && reason == last_reason && !last_attack_down) {
		return;
	}
	if (reason == last_reason && attack_down == last_attack_down && now < next_print_time) {
		return;
	}

	last_reason = reason;
	last_attack_down = attack_down;
	next_print_time = now + 1.0;

	Com_Printf("EZCSQC viewweapon prediction skipped: %s attack=%d active=%d weapon_prediction=%d pmove_nopred_weapon=%d cl_nopred_weapon=%d predflags=%d viewweapon=%d isfree=%d spectator=%d demoplayback=%d intermission=%d\n",
		reason,
		attack_down,
		CL_EZCSQC_Active(),
		ezcsqc.weapon_prediction,
		pmove_nopred_weapon,
		cl_nopred_weapon.integer,
		pmove.client_predflags,
		viewweapon ? viewweapon->entnum : -1,
		viewweapon ? viewweapon->isfree : -1,
		cl.spectator,
		cls.demoplayback,
		cl.intermission);
}

qbool CL_EZCSQC_UpdateViewWeapon(int *modelindex, int *weaponframe)
{
	pmtype_t pm_type = cl.frames[cl.validsequence & UPDATE_MASK].playerstate[cl.playernum].pm_type;

	WeaponPred_UpdatePlayableTransition();

	if (!ezcsqc.weapon_prediction) {
		CL_EZCSQC_DebugViewWeaponSkip("no weapon prediction entity");
		return false;
	}
	if (!CL_EZCSQC_HasCurrentWeaponState()) {
		CL_EZCSQC_DebugViewWeaponSkip("waiting for current weapon state");
		return false;
	}
	if (playable_weapon_update_pending) {
		CL_EZCSQC_DebugViewWeaponSkip("waiting for post-transition weapon state");
		return false;
	}
	if (cl_nopred_weapon.integer) {
		CL_EZCSQC_DebugViewWeaponSkip("cl_nopred_weapon");
		return false;
	}
	if (!viewweapon) {
		CL_EZCSQC_DebugViewWeaponSkip("missing viewweapon");
		return false;
	}
	if (viewweapon->isfree) {
		CL_EZCSQC_DebugViewWeaponSkip("viewweapon is free");
		return false;
	}
	if (cl.spectator) {
		CL_EZCSQC_DebugViewWeaponSkip("spectator");
		return false;
	}
	// Dead players and trackent observers use non-playable movement states.
	if (pm_type != PM_NORMAL && pm_type != PM_FLY) {
		WeaponPred_ClearPredictedLightningBeam();
		CL_EZCSQC_DebugViewWeaponSkip("non-playable movement state");
		return false;
	}
	if (cls.demoplayback) {
		CL_EZCSQC_DebugViewWeaponSkip("demo playback");
		return false;
	}
	if (cl.intermission) {
		CL_EZCSQC_DebugViewWeaponSkip("intermission");
		return false;
	}

	// Freeze the last predicted weapon frame while paused; queued usercmds must not advance its FSM.
	if (viewweapon->predraw && !ISPAUSED) {
		viewweapon->predraw(viewweapon);
	}

	if (!CL_PredictWeaponAnimationEnabled()) {
		CL_EZCSQC_DebugViewWeaponSkip("weapon animation prediction disabled");
		return false;
	}

	// Missing model usually means weapon info arrived before the matching weapondef.
	if (!viewweapon->modelindex) {
		if (cl_ezcsqc_debug.integer > 1) {
			static double next_no_model_print_time;
			double now = Sys_DoubleTime();
			weppreddef_t *wep = &wpredict_definitions[bound(0, ws_presented.weapon_index, MAX_PREDWEPS - 1)];
			if (now >= next_no_model_print_time) {
				next_no_model_print_time = now + 1.0;
				Com_Printf("EZCSQC no predicted model: weapon_index=%d def_model=%d def_anims=%d def_attack=%d frame=%d client_time=%.3f attack_finished=%.3f\n",
					ws_presented.weapon_index, wep->modelindex, wep->anim_number, wep->attack_time,
					ws_presented.frame, ws_presented.client_time, ws_presented.attack_finished);
			}
		}
		CL_EZCSQC_DebugViewWeaponSkip("no predicted model");
		return false;
	}

	*modelindex = viewweapon->modelindex;
	*weaponframe = viewweapon->frame;
	return true;
}

static void CL_EZCSQC_RenderEntity(ezcsqc_entity_t *self)
{
	entity_t ent;
	entity_state_t state;
	customlight_t cst_lt = { 0 };
	centity_t *cent;
	qbool is_projectile = self->drawmask & DRAWMASK_PROJECTILE;
	int visual_effects = 0;

	if (!self->modelindex || self->modelindex >= MAX_MODELS || !cl.model_precache[self->modelindex]) {
		return;
	}

	if (is_projectile) {
		visual_effects = CL_EZCSQC_ProjectileVisualEffects(self);
		// Suppressed owner projectiles still seed trails so the first visible segment is clean.
		if (CL_EZCSQC_ProjectileTooCloseToDraw(self) && !(self->handoff_smoothing && self->trail_started)) {
			if (self->local_projectile && !self->debug_close_logged) {
				CL_EZCSQC_DebugLocalProjectile(self, "hidden-close", self->origin);
				self->debug_close_logged = true;
			}
			else if (!self->local_projectile && CL_EZCSQC_OwnerProjectile(self) && cl_ezcsqc_debug.integer > 2 && !self->debug_close_logged) {
				vec3_t diff;
				float camdist;
				VectorSubtract(self->origin, r_refdef.vieworg, diff);
				camdist = VectorLength(diff);
				Com_Printf("EZCSQC server projectile hidden-close ent=%d model=%d age=%.3f draw=%d parts=%d cam=%.1f org=(%.1f %.1f %.1f)\n",
					self->entnum, self->modelindex, cl.time - self->s_time,
					self->drawcount, self->partcount, camdist,
					self->origin[0], self->origin[1], self->origin[2]);
				self->debug_close_logged = true;
			}
			CL_EZCSQC_SeedProjectileTrail(self, self->origin);
			return;
		}
	}

	// Build a transient renderer entity from the EZCSQC state.
	memset(&ent, 0, sizeof(ent));
	memset(&state, 0, sizeof(state));
	ent.colormap = vid.colormap;
	VectorCopy(self->origin, ent.origin);
	VectorCopy(self->angles, ent.angles);
	ent.model = cl.model_precache[self->modelindex];
	ent.frame = self->frame;

	state.number = self->entnum;
	state.modelindex = self->modelindex;
	state.effects = visual_effects ? visual_effects : self->effects;
	state.frame = self->frame;
	VectorCopy(self->origin, state.origin);
	VectorCopy(self->angles, state.angles);

	/*
	 * Build the same transient entity/state pair CL_LinkPacketEntities() would
	 * pass to CL_AddParticleTrail(). Keeping this shape lets user trail cvars
	 * and model hints work the same way for EZCSQC and packet entities.
	 */
	cent = is_projectile ? CL_EZCSQC_ProjectileCentity(self, &state) : &self->cent;
	if (!is_projectile) {
		cent->current = state;
		VectorCopy(self->origin, cent->current.origin);
		VectorCopy(self->origin, cent->lerp_origin);
	}

	if (is_projectile && visual_effects && cl.time >= self->parttime) {
		// Throttle particle emission to the normal projectile trail cadence.
		self->parttime = cl.time + 0.013f;
		if (CL_EZCSQC_OwnerProjectile(self) && !self->trail_started) {
			CL_EZCSQC_SeedProjectileTrail(self, self->origin);
			self->trail_started = true;
		}
		if (!VectorLength(self->partorg)) {
			VectorCopy(self->origin, self->partorg);
		}

		self->partcount++;
		self->trail_seeded = true;
		self->trail_started = true;
		if (self->local_projectile && self->partcount == 1) {
			CL_EZCSQC_DebugLocalProjectile(self, "first-trail", self->origin);
		}
		if (self->local_projectile) {
			/*
			 * Local predicted projectiles use an embedded centity_t and do not
			 * have a stable cl_entities[] index for QMB to follow. Keep the
			 * legacy local-prediction stop-point update here, but leave
			 * server-authored projectiles to the normal packet-entity trail
			 * path below.
			 */
			VectorCopy(self->partorg, cent->old_origin);
			VectorCopy(self->partorg, cent->trails[0].stop);
			VectorCopy(self->partorg, cent->trails[1].stop);
			VectorCopy(self->partorg, cent->trails[2].stop);
			VectorCopy(self->partorg, cent->trails[3].stop);
			VectorCopy(self->origin, cent->current.origin);
			VectorCopy(self->origin, cent->lerp_origin);
		}
		VectorCopy(self->origin, self->partorg);

		/*
		 * Let CL_AddParticleTrail() pick the actual trail implementation from
		 * model hints, effects, and cvars. In particular, non-plasma nail trails
		 * become QMB dynamic trails when that particle mode is enabled.
		 */
		if (visual_effects & 256) {
			// Optional plasma nails use the custom fireball trail instead of normal nail trail.
			if (amf_nailtrail.integer && !gl_no24bit.integer && amf_nailtrail_plasma.integer) {
				byte color[3];
				color[0] = 0;
				color[1] = 70;
				color[2] = 255;
				FireballTrail(cent, color, 0.6, 0.3);
			}
			else if (self->local_projectile && amf_nailtrail.integer && !gl_no24bit.integer) {
				// QMB p_nailtrail follows cl_entities[]; local predictions have embedded centity_t storage.
			}
			else {
				CL_AddParticleTrail(&ent, cent, &cst_lt, &state, true);
			}
		}
		else {
			CL_AddParticleTrail(&ent, cent, &cst_lt, &state, true);
		}
	}

	/*
	 * Match packet entity ordering for cl_r2g: emit rocket trails/lights using
	 * the rocket model/effects first, then swap only the displayed model.
	 */
	if (is_projectile && (visual_effects & EF_ROCKET) && cl_rocket2grenade.integer && cl_modelindices[mi_grenade] != -1) {
		ent.model = cl.model_precache[cl_modelindices[mi_grenade]];
	}

	if (is_projectile && CL_EZCSQC_OwnerProjectile(self) && self->drawcount == 0 && cl_ezcsqc_debug.integer > 2) {
		if (self->local_projectile) {
			CL_EZCSQC_DebugLocalProjectile(self, "first-model-draw", self->origin);
		}
		else {
			vec3_t diff, base;
			float travel, camdist;

			if (VectorLength(self->trail_origin)) {
				VectorCopy(self->trail_origin, base);
			}
			else {
				VectorCopy(self->s_origin, base);
			}
			VectorSubtract(self->origin, base, diff);
			travel = VectorLength(diff);
			VectorSubtract(self->origin, r_refdef.vieworg, diff);
			camdist = VectorLength(diff);
			Com_Printf("EZCSQC server projectile first-model-draw ent=%d model=%d age=%.3f parts=%d travel=%.1f cam=%.1f org=(%.1f %.1f %.1f) vel=(%.1f %.1f %.1f)\n",
				self->entnum, self->modelindex, cl.time - self->s_time,
				self->partcount, travel, camdist,
				self->origin[0], self->origin[1], self->origin[2],
				self->s_velocity[0], self->s_velocity[1], self->s_velocity[2]);
		}
	}
	if (is_projectile) {
		// Save the last rendered model point for future local-to-server handoff smoothing.
		self->drawcount++;
		VectorCopy(self->origin, self->last_draw_origin);
		self->has_last_draw_origin = true;
	}

	// Submit the final model after trails/lights have been emitted.
	CL_AddEntity(&ent);
}

static void CL_EZCSQC_RenderEntities_Ring(int drawmask, int index)
{
	int i = index;

	/*
	 * Start at a moving point in the entity array so projectile trail particle
	 * emission is spread more evenly across entities when many are active.
	 */
	do {
		ezcsqc_entity_t *ent = &ezcsqc_entities[i];
		if (!ent->isfree && (ent->drawmask & drawmask)) {
			if (!ent->predraw || ent->predraw(ent)) {
				CL_EZCSQC_RenderEntity(ent);
			}
		}
		i = (i + 1) & (MAX_EDICTS - 1);
	} while (i != index);
}

void CL_EZCSQC_PrepareParticleFrame(void)
{
	int i;

	if (!ezcsqc.active) {
		return;
	}

	/*
	 * QMB advances existing dynamic trail particles before the view render path
	 * adds this frame's entities. Native packet entities already have their
	 * centity_t sequence/origin refreshed during packet parsing, but EZCSQC
	 * projectiles are extrapolated locally. Refresh only the follow state here
	 * so an existing p_nailtrail does not disconnect before UpdateView renders.
	 */
	for (i = 0; i < MAX_EDICTS; i++) {
		ezcsqc_entity_t *ent = &ezcsqc_entities[i];
		entity_state_t state;
		vec3_t origin;

		if (ent->isfree || ent->local_projectile || ent->projectile_ended || !(ent->drawmask & DRAWMASK_PROJECTILE)) {
			continue;
		}
		if (!ent->modelindex || ent->modelindex >= MAX_MODELS || !cl.model_precache[ent->modelindex]) {
			continue;
		}

		/*
		 * Do the same extrapolation used for rendering, but do not call predraw
		 * here. This pass must not remove entities, bounce grenades, or emit new
		 * particles; it only keeps the QMB follow target current.
		 */
		VectorMA(ent->s_origin, max(cl.servertime - ent->s_time, 0), ent->s_velocity, origin);
		if (CL_EZCSQC_ProjectileOriginTooCloseToDraw(ent, origin)) {
			CL_EZCSQC_SeedProjectileTrail(ent, origin);
			continue;
		}

		memset(&state, 0, sizeof(state));
		state.number = ent->entnum;
		state.modelindex = ent->modelindex;
		state.effects = CL_EZCSQC_ProjectileVisualEffects(ent);
		state.frame = ent->frame;
		VectorCopy(origin, state.origin);
		VectorCopy(ent->angles, state.angles);

		CL_EZCSQC_ProjectileCentity(ent, &state);
	}
}

void CL_EZCSQC_UpdateView(void)
{
	// Warn once if native EZCSQC was negotiated but the reliable setup handshake never completed.
	CL_EZCSQC_CheckSetupWarning();

	if (!ezcsqc.active && !ezcsqc.weapon_prediction) {
		if (cl_ezcsqc_debug.integer > 1) {
			Com_DPrintf("EZCSQC UpdateView skipped: inactive\n");
		}
		return;
	}

	CL_EZCSQC_RenderEntities_Ring(DRAWMASK_PROJECTILE, projectile_ringbufferseek = (projectile_ringbufferseek + 7) & (MAX_EDICTS - 1));
}

#endif
