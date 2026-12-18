/*
===========================================================================
Copyright (C) 1999 - 2005, Id Software, Inc.
Copyright (C) 2000 - 2013, Raven Software, Inc.
Copyright (C) 2001 - 2013, Activision, Inc.
Copyright (C) 2005 - 2015, ioquake3 contributors
Copyright (C) 2013 - 2015, OpenJK contributors

This file is part of the OpenJK source code.

OpenJK is free software; you can redistribute it and/or modify it
under the terms of the GNU General Public License version 2 as
published by the Free Software Foundation.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, see <http://www.gnu.org/licenses/>.
===========================================================================
*/

#include "../server/exe_headers.h"

#include "tr_local.h"

#include "rd_ue5_bridge.h"

int			r_firstSceneDrawSurf;

int			r_numdlights;
int			r_firstSceneDlight;

int			r_numentities;
int			r_firstSceneEntity;

int			r_numpolys;
int			r_firstScenePoly;

int			r_numpolyverts;

int			skyboxportal;
int			drawskyboxportal;

/*
====================
R_InitNextFrame

====================
*/
void R_InitNextFrame( void ) {
	// --- UE5 Bridge ---
	Bridge_BeginFrame();
	// --- End UE5 Bridge ---

	backEndData->commands.used = 0;

	r_firstSceneDrawSurf = 0;

	r_numdlights = 0;
	r_firstSceneDlight = 0;

	r_numentities = 0;
	r_firstSceneEntity = 0;

	r_numpolys = 0;
	r_firstScenePoly = 0;

	r_numpolyverts = 0;
}


/*
====================
RE_ClearScene

====================
*/
void RE_ClearScene( void ) {
	r_firstSceneDlight = r_numdlights;
	r_firstSceneEntity = r_numentities;
	r_firstScenePoly = r_numpolys;
	tr.refdef.rdflags &= ~(RDF_doLAGoggles|RDF_doFullbright);	//probably not needed since it gets copied over in RE_RenderScene
	tr.refdef.doLAGoggles = qfalse;
}

/*
===========================================================================

DISCRETE POLYS

===========================================================================
*/

/*
=====================
R_AddPolygonSurfaces

Adds all the scene's polys into this view's drawsurf list
=====================
*/
void R_AddPolygonSurfaces( void ) {
	int			i;
	shader_t	*sh;
	srfPoly_t	*poly;

	tr.currentEntityNum = REFENTITYNUM_WORLD;
	tr.shiftedEntityNum = tr.currentEntityNum << QSORT_REFENTITYNUM_SHIFT;

	for ( i = 0, poly = tr.refdef.polys; i < tr.refdef.numPolys ; i++, poly++ ) {
		sh = R_GetShaderByHandle( poly->hShader );
		R_AddDrawSurf( ( surfaceType_t * )poly, sh, poly->fogIndex, qfalse );
	}
}

/*
=====================
RE_AddPolyToScene

=====================
*/
void RE_AddPolyToScene( qhandle_t hShader , int numVerts, const polyVert_t *verts ) {
	srfPoly_t	*poly;
	int			i;
	int			fogIndex = 0;
	fog_t		*fog;
	vec3_t		bounds[2];

	if ( !tr.registered ) {
		return;
	}

	if ( !hShader ) {
#ifndef FINAL_BUILD
		Com_DPrintf( S_COLOR_YELLOW"WARNING: RE_AddPolyToScene: NULL poly shader\n");
#endif
		return;
	}

	if ( r_numpolyverts + numVerts >= MAX_POLYVERTS || r_numpolys >= MAX_POLYS ) {
      /*
      NOTE TTimo this was initially a PRINT_WARNING
      but it happens a lot with high fighting scenes and particles
      since we don't plan on changing the const and making for room for those effects
      simply cut this message to developer only
      */
		ri.Printf( PRINT_DEVELOPER, S_COLOR_YELLOW  "WARNING: RE_AddPolyToScene: r_max_polys or r_max_polyverts reached\n");
		return;
	}

	poly = &backEndData->polys[r_numpolys];
	poly->surfaceType = SF_POLY;
	poly->hShader = hShader;
	poly->numVerts = numVerts;
	poly->verts = &backEndData->polyVerts[r_numpolyverts];

	memcpy( poly->verts, verts, numVerts * sizeof( *verts ) );
	r_numpolys++;
	r_numpolyverts += numVerts;

	// see if it is in a fog volume
	if ( !tr.world || tr.world->numfogs == 1) {
		fogIndex = 0;
	} else {
		// find which fog volume the poly is in
		VectorCopy( poly->verts[0].xyz, bounds[0] );
		VectorCopy( poly->verts[0].xyz, bounds[1] );
		for ( i = 1 ; i < poly->numVerts ; i++ ) {
			AddPointToBounds( poly->verts[i].xyz, bounds[0], bounds[1] );
		}
		for ( int fI = 1 ; fI < tr.world->numfogs ; fI++ ) {
			fog = &tr.world->fogs[fI];
			if ( bounds[0][0] >= fog->bounds[0][0]
				&& bounds[0][1] >= fog->bounds[0][1]
				&& bounds[0][2] >= fog->bounds[0][2]
				&& bounds[1][0] <= fog->bounds[1][0]
				&& bounds[1][1] <= fog->bounds[1][1]
				&& bounds[1][2] <= fog->bounds[1][2] )
			{//completely in this one
				fogIndex = fI;
				break;
			}
			else if ( ( bounds[0][0] >= fog->bounds[0][0] && bounds[0][1] >= fog->bounds[0][1] && bounds[0][2] >= fog->bounds[0][2] &&
						bounds[0][0] <= fog->bounds[1][0] && bounds[0][1] <= fog->bounds[1][1] && bounds[0][2] <= fog->bounds[1][2]) ||
				( bounds[1][0] >= fog->bounds[0][0] && bounds[1][1] >= fog->bounds[0][1] && bounds[1][2] >= fog->bounds[0][2] &&
					bounds[1][0] <= fog->bounds[1][0] && bounds[1][1] <= fog->bounds[1][1] && bounds[1][2] <= fog->bounds[1][2] ) )
			{//partially in this one
				if ( tr.refdef.fogIndex == fI || R_FogParmsMatch( tr.refdef.fogIndex, fI ) )
				{//take new one only if it's the same one that the viewpoint is in
					fogIndex = fI;
					break;
				}
				else if ( !fogIndex )
				{//didn't find one yet, so use this one
					fogIndex = fI;
				}
			}
		}
	}
	poly->fogIndex = fogIndex;
}


//=================================================================================


/*
=====================
RE_AddRefEntityToScene

=====================
*/
void RE_AddRefEntityToScene( const refEntity_t *ent ) {

	if ( !tr.registered ) {
		return;
	}
	if ( r_numentities >= MAX_REFENTITIES ) {
#ifndef FINAL_BUILD
		ri.Printf( PRINT_WARNING, "WARNING: RE_AddRefEntityToScene: too many entities\n");
#endif
		return;
	}
	if ( ent->reType < 0 || ent->reType >= RT_MAX_REF_ENTITY_TYPE ) {
		Com_Error( ERR_DROP, "RE_AddRefEntityToScene: bad reType %i", ent->reType );
	}

	backEndData->entities[r_numentities].e = *ent;
	backEndData->entities[r_numentities].lightingCalculated = qfalse;

	r_numentities++;

	// --- UE5 Bridge ---
	// Gather all entities added to the scene 
	// for proccessing in the ue bridge
	Bridge_AccumulateEntity(ent);
	// --- End UE5 Bridge ---
}


/*
=====================
RE_AddLightToScene

=====================
*/
void RE_AddLightToScene( const vec3_t org, float intensity, float r, float g, float b ) {
	dlight_t	*dl;

	if ( !tr.registered ) {
		return;
	}
	if ( r_numdlights >= MAX_DLIGHTS ) {
		return;
	}
	if ( intensity <= 0 ) {
		return;
	}
	dl = &backEndData->dlights[r_numdlights++];
	VectorCopy (org, dl->origin);
	dl->radius = intensity;
	dl->color[0] = r;
	dl->color[1] = g;
	dl->color[2] = b;
}


/*
=====================
RE_BridgeSaber

Pillar 05 effects bridge — cgame's CG_AddSaberBladeGo reaches this via the
CG_R_BRIDGE_SABER syscall to stream one saber blade. ownerGhoul2 is the owning
entity's &cent->gent->ghoul2; cast it to the same opaque instanceId the skeletal
stream uses so UE5 can pair the blade to its character. hiltGhoul2 (the entity
carrying the hilt model — the thrown saber while in flight) is cast the same way.
Thin export — all the real work is in Bridge_AccumulateSaber.
=====================
*/
void RE_BridgeSaber( void *ownerGhoul2, int saberNum, int bladeNum, const vec3_t base, const vec3_t dir, float length, float radius, int color, int trailDuration, const char *saberModel, void *hiltGhoul2, int active, float lengthMax ) {
	Bridge_AccumulateSaber( (uint64_t)(uintptr_t)ownerGhoul2, saberNum, bladeNum, base, dir, length, radius, color, trailDuration, saberModel,
		(uint64_t)(uintptr_t)hiltGhoul2, active, lengthMax );
}


/*
=====================
RE_BridgeProjectile

Pillar 05 effects bridge (Phase B) — cgame's CG_Missile reaches this via the
CG_R_BRIDGE_PROJECTILE syscall to stream one in-flight projectile (blaster bolt /
missile). Thin export — all the real work is in Bridge_AccumulateProjectile.
=====================
*/
void RE_BridgeProjectile( int entityNum, int weapon, int altFire, const vec3_t origin, const vec3_t dir ) {
	Bridge_AccumulateProjectile( entityNum, weapon, altFire, origin, dir );
}


/*
=====================
RE_BridgeEntityCosmetic

Pillar 07b — cgame's CG_General reaches this via the CG_R_BRIDGE_ENTITY_COSMETIC
syscall to stream one persistent per-entity cosmetic (the trip mine's laser beam or
proximity LED). ownerGhoul2 is the owning entity's &cent->gent->ghoul2; cast it to the
same opaque instanceId the skeletal stream uses so UE5 can pair the cosmetic to its
actor. Thin export — all the real work is in Bridge_AccumulateEntityCosmetic.
=====================
*/
void RE_BridgeEntityCosmetic( void *ownerGhoul2, int type, const vec3_t start, const vec3_t end ) {
	Bridge_AccumulateEntityCosmetic( (uint64_t)(uintptr_t)ownerGhoul2, type, start, end );
}


/*
=====================
RE_BridgeEvent

Pillar 05 effects bridge (Phase C) — cgame reaches this via the CG_R_BRIDGE_EVENT
syscall to emit one one-shot event (muzzle flash, impact, …) into the event ring.
Thin export — all the real work is in Bridge_AccumulateEvent.
=====================
*/
void RE_BridgeEvent( int type, int weapon, int altFire, const vec3_t origin, const vec3_t dir ) {
	Bridge_AccumulateEvent( type, weapon, altFire, origin, dir );
}


/*
=====================
RE_BridgeEntityEvent

Pillar 07b character impact decals — cgame reaches this via the
CG_R_BRIDGE_ENTITY_EVENT syscall to emit a one-shot event that also names the
entity it is about. The subject's ghoul2 arrives as void* and is cast to the
shared instanceId here, exactly like RE_BridgeSaber and RE_BridgeDeathEvent.

A NULL subject casts to 0, which is the intended "no identity" value — the caller
does not need to special-case a hit on an entity with no gentity. Thin export;
all the real work is in Bridge_AccumulateEntityEvent.
=====================
*/
void RE_BridgeEntityEvent( int type, int weapon, int altFire, const vec3_t origin, const vec3_t dir, void *subjectGhoul2, int hitSurfaceIndex ) {
	Bridge_AccumulateEntityEvent( type, weapon, altFire, origin, dir,
		(uint64_t)(uintptr_t)subjectGhoul2, hitSurfaceIndex );
}


/*
=====================
RE_BridgeDeathEvent

pillar_12a ragdoll/dismemberment handoff — cgame's health edge-detect (CG_Player)
reaches this via the CG_R_BRIDGE_DEATH_EVENT syscall to emit one CHARACTER_DEATH
event with the killing-blow payload. The ghoul2 identities arrive as void* and are
cast to the shared instanceId here, exactly like RE_BridgeSaber. Thin export —
all the real work is in Bridge_AccumulateDeathEvent.
=====================
*/
void RE_BridgeDeathEvent( int type, int mod, int hitLoc, const vec3_t origin, const vec3_t dir, void *ownerGhoul2, void *attackerGhoul2, float magnitude ) {
	Bridge_AccumulateDeathEvent( type, mod, hitLoc, origin, dir,
		(uint64_t)(uintptr_t)ownerGhoul2, (uint64_t)(uintptr_t)attackerGhoul2, magnitude );
}


/*
=====================
RE_BridgePlayerStatus

Pillar 02 HUD lane — cgame's CG_DrawActiveFrame reaches this via the
CG_R_BRIDGE_PLAYER_STATUS syscall once per frame to publish the local player's
health/armor/force/ammo. Thin export — all the real work is in
Bridge_WritePlayerStatus.
=====================
*/
void RE_BridgePlayerStatus( int health, int armor, int forcePower, int forcePowerMax, int forcePowersKnown, int ammo, int weapon, int saberStyle, int selectedForcePower, int zoomMode, int maxHealth, int maxAmmo, int canUse, int viewMode, int inCinematic ) {
	Bridge_WritePlayerStatus( health, armor, forcePower, forcePowerMax, forcePowersKnown,
		ammo, weapon, saberStyle, selectedForcePower, zoomMode, maxHealth, maxAmmo, canUse,
		viewMode, inCinematic );
}


/*
=====================
RE_BridgePlayerOrigin

UE player trigger proxy — cgame reaches this via CG_R_BRIDGE_PLAYER_ORIGIN right after
the player-status call, once per frame. Thin export over Bridge_WritePlayerOrigin.
=====================
*/
void RE_BridgePlayerOrigin( const vec3_t origin ) {
	Bridge_WritePlayerOrigin( origin );
}


/*
=====================
RE_BridgeCrosshair / RE_BridgeHUDText

HUD pass 2 — cgame reaches these via CG_R_BRIDGE_CROSSHAIR / CG_R_BRIDGE_HUD_TEXT from the
player-status block, once per frame. Thin exports.
=====================
*/
void RE_BridgeCrosshair( const vec3_t point, int target, int rgb, int visible ) {
	Bridge_WriteCrosshair( point, target, rgb, visible );
}

void RE_BridgeHUDText( int centerPrintTime, const char *centerPrint, int objectiveUpdated ) {
	Bridge_WriteHUDText( centerPrintTime, centerPrint, objectiveUpdated );
}

/*
=====================
RE_BridgePlayerForce

Pillar 05 force powers — cgame reaches this via CG_R_BRIDGE_PLAYER_FORCE from the
player-status block, once per frame. Thin export over Bridge_WritePlayerForce.
=====================
*/
void RE_BridgePlayerForce( int forcePowersActive, int forcePowerLevels, int bodyFXBits ) {
	Bridge_WritePlayerForce( forcePowersActive, forcePowerLevels, bodyFXBits );
}

/*
=====================
RE_BridgePlayerInventory

Pillar 14a weapon wheel — cgame reaches this via CG_R_BRIDGE_PLAYER_INVENTORY from the
player-status block, once per frame. Thin export over Bridge_WritePlayerInventory.
=====================
*/
void RE_BridgePlayerInventory( int weaponsOwned, int weaponsSelectable, int weaponLocked ) {
	Bridge_WritePlayerInventory( weaponsOwned, weaponsSelectable, weaponLocked );
}

/*
=====================
RE_BridgePlayerAmmo

Pillar 14a weapon wheel — cgame reaches this via CG_R_BRIDGE_PLAYER_AMMO from the
player-status block, once per frame. Thin export over Bridge_WritePlayerAmmo.
=====================
*/
void RE_BridgePlayerAmmo( const int *ammoPercent, int count ) {
	Bridge_WritePlayerAmmo( ammoPercent, count );
}

/*
=====================
RE_BridgeViewState

Pillar 10 camera — cgame reaches this via CG_R_BRIDGE_VIEW_STATE from the player-status
block, once per frame. Thin export over Bridge_WriteViewState.
=====================
*/
void RE_BridgeViewState( int thirdPerson, int weaponChargeMs ) {
	Bridge_WriteViewState( thirdPerson, weaponChargeMs );
}


/*
=====================
RE_BridgeActivation

Pillar 05 environment FX step 3 — "a named group of entities was switched on/off".

UNLIKE EVERY OTHER RE_Bridge* EXPORT, the caller is the GAME module, not cgame:
G_UseTargets2 → gi.BridgeActivation → SV_BridgeActivation (sv_game.cpp) → here.
The game DLL has no renderer access of its own, so it borrows the engine's — the
same route it already uses for the entire G2API surface.

No event type is passed; Bridge_AccumulateActivation stamps EVENT_ACTIVATION so the
game module never needs a copy of JKAEventType. Thin export — all the real work is
in Bridge_AccumulateActivation.
=====================
*/
void RE_BridgeActivation( const char *targetName, int state, const vec3_t origin ) {
	Bridge_AccumulateActivation( targetName, state, origin );
}


/*
=====================
RE_BridgeLoadReason

Pillar 02/05 post-load census — stage why this world rebuild is happening.

UNLIKE RE_BridgeActivation, the caller is the SERVER (sv_savegame.cpp), not the game
module: sv_game.cpp already holds re. directly, so there is no gi./SV_ shim hop and
the game DLL is not rebuilt. Thin export — see Bridge_SetPendingLoadReason.
=====================
*/
void RE_BridgeLoadReason( int reason, const char *psSaveName, const char *psSaveDirectory ) {
	Bridge_SetPendingLoadReason( reason, psSaveName, psSaveDirectory );
}


/*
=====================
RE_BridgeLevelTime

sv.time, once per server frame from SV_Frame. Thin export.
=====================
*/
void RE_BridgeLevelTime( int levelTime ) {
	Bridge_SetLevelTime( levelTime );
}

/*
=====================
RE_BridgeSaveWritten

UE-side save state — a save file was just written. Caller is the SERVER
(SG_WriteSavegame), like RE_BridgeLoadReason. Thin export — see Bridge_PublishSaveWritten.
=====================
*/
void RE_BridgeSaveWritten( const char *psSaveName, const char *psSavePath, const char *psMapName, int levelTime, int isAutosave ) {
	Bridge_PublishSaveWritten( psSaveName, psSavePath, psMapName, levelTime, isAutosave );
}

/*
=====================
RE_BridgeLevelStarted

ue-save-state spec §14 — the player entered the world. Caller is the SERVER
(SV_ExecuteClientMessage's CS_PRIMED branch). Thin export — see Bridge_LevelStarted.
=====================
*/
void RE_BridgeLevelStarted( void ) {
	Bridge_LevelStarted();
}

/*
=====================
RE_BridgeInlinePresence

Pillar 06c — "these are the brush models that still exist in the world".

Caller is the GAME module, like RE_BridgeActivation and unlike RE_BridgeLevelTime:
G_RunFrame -> gi.BridgeInlinePresence -> SV_BridgeInlinePresence (sv_game.cpp) -> here.
The walk needs g_entities, which the renderer cannot see — and more to the point, the
renderer could not compute this even if it wanted to, since it only ever sees entities
cgame submitted this frame. Absence in that list means "not visible from here", not
"destroyed".

const unsigned char* rather than uint8_t* because tr_public.h is included by modules
that do not pull in the bridge header. Same bytes.

Thin export — all the real work is in Bridge_SetInlinePresence.
=====================
*/
void RE_BridgeInlinePresence( const unsigned char *bits ) {
	Bridge_SetInlinePresence( (const uint8_t *)bits );
}


/*
=====================
RE_BridgeBreakable

Pillar 07c — "this breakable just broke". Caller is the GAME module, like
RE_BridgeActivation: g_breakable.cpp die functions -> gi.BridgeBreakable ->
SV_BridgeBreakable (sv_game.cpp) -> here. Thin export — see Bridge_AccumulateBreakable.
=====================
*/
void RE_BridgeBreakable( int modelIndex, int material, int mod, const vec3_t origin, const vec3_t dir, int hasHitPoint, const vec3_t hitPoint ) {
	Bridge_AccumulateBreakable( modelIndex, material, mod, origin, dir, hasHitPoint, hitPoint );
}


/*
=====================
RE_BridgeBoltDeflect

Pillar 07a — "a bolt met a saber blade". Caller is the GAME module, like
RE_BridgeBreakable: g_missile.cpp / wp_saber.cpp -> gi.BridgeBoltDeflect ->
SV_BridgeBoltDeflect (sv_game.cpp) -> here. The deflector's ghoul2 arrives as void*
and is cast to the shared instanceId here, like RE_BridgeEntityEvent (NULL -> 0).
=====================
*/
void RE_BridgeBoltDeflect( int weapon, int altFire, const vec3_t origin, const vec3_t dir, void *deflectorGhoul2, int reflected ) {
	Bridge_AccumulateBoltDeflect( weapon, altFire, origin, dir,
		(uint64_t)(uintptr_t)deflectorGhoul2, reflected );
}


/*
=====================
RE_BridgeObjectDeath

Droid break-apart (pillar_03a droid break-apart spec §9) — a non-client Ghoul2 entity died
(the PSgun sentry). Caller is the GAME module: g_turret.cpp turret_die -> gi.BridgeObjectDeath
-> SV_BridgeObjectDeath -> here. Stamps CHARACTER_DEATH and reuses the character writer, so UE's
ordinary death handler finds the actor by instanceId. No hit location, no knockback magnitude.
=====================
*/
void RE_BridgeObjectDeath( int mod, const vec3_t origin, const vec3_t dir, void *ownerGhoul2, void *attackerGhoul2 ) {
	Bridge_AccumulateDeathEvent( EVENT_CHARACTER_DEATH, mod, /*hitLoc*/ 0, origin, dir,
		(uint64_t)(uintptr_t)ownerGhoul2, (uint64_t)(uintptr_t)attackerGhoul2, /*magnitude*/ 0.f );
}


/*
=====================
RE_BridgeLevelEnd

Pillar 14 end-of-level screen — the level is over. Caller is the GAME module:
g_target.cpp target_level_change_use (or shell_levelend) -> gi.BridgeLevelEnd ->
SV_BridgeLevelEnd -> here. The writer stamps EVENT_LEVEL_END.
=====================
*/
void RE_BridgeLevelEnd( const char *target ) {
	Bridge_AccumulateLevelEnd( target );
}


/*
=====================
RE_BridgeDrainInput

Pillar 02 input lane — drain UE5's forwarded input into the engine's event queue.

UNLIKE EVERY OTHER RE_Bridge* EXPORT, this one carries data INTO OpenJK rather than
out of it. It is called from IN_Frame (shared/sdl/sdl_input.cpp) rather than from a
cgame draw site, and it is gated caller-side on the in_bridgeInput cvar.

Thin export — all the real work is in Bridge_DrainInput.
=====================
*/
void RE_BridgeDrainInput( void ) {
	Bridge_DrainInput();
}

void RE_BridgePrintInputStats( void ) {
	Bridge_PrintInputStats();
}

void RE_BridgeResetInputStats( void ) {
	Bridge_ResetInputStats();
}


/*
=====================
RE_BridgeDrainShell

Pillar 02 shell lane — run the console commands and cvar writes UE sent over the
bridge's second reverse ring.

Like RE_BridgeDrainInput, and unlike every other RE_Bridge* export, this carries data
INTO OpenJK rather than out of it. Called from Com_Frame alongside the input drain and
gated caller-side on ui_bridgeShell.

Thin export — all the real work is in Bridge_DrainShell.
=====================
*/
void RE_BridgeDrainShell( void ) {
	Bridge_DrainShell();
}


/*
@@@@@@@@@@@@@@@@@@@@@
RE_RenderScene

Draw a 3D view into a part of the window, then return
to 2D drawing.

Rendering a scene may require multiple views to be rendered
to handle mirrors,
@@@@@@@@@@@@@@@@@@@@@
*/
extern int	recursivePortalCount;
void RE_RenderScene( const refdef_t *fd ) {
	viewParms_t		parms;
	int				startTime;
	static int		lastTime = 0;

	if ( !tr.registered ) {
		return;
	}
	GLimp_LogComment( "====== RE_RenderScene =====\n" );

	if ( r_norefresh->integer ) {
		return;
	}

	startTime = ri.Milliseconds();

	if (!tr.world && !( fd->rdflags & RDF_NOWORLDMODEL ) ) {
		Com_Error (ERR_DROP, "R_RenderScene: NULL worldmodel");
	}

//	memcpy( tr.refdef.text, fd->text, sizeof( tr.refdef.text ) );

	tr.refdef.x = fd->x;
	tr.refdef.y = fd->y;
	tr.refdef.width = fd->width;
	tr.refdef.height = fd->height;
	tr.refdef.fov_x = fd->fov_x;
	tr.refdef.fov_y = fd->fov_y;

	VectorCopy( fd->vieworg, tr.refdef.vieworg );
	VectorCopy( fd->viewaxis[0], tr.refdef.viewaxis[0] );
	VectorCopy( fd->viewaxis[1], tr.refdef.viewaxis[1] );
	VectorCopy( fd->viewaxis[2], tr.refdef.viewaxis[2] );

	tr.refdef.time = fd->time;
	tr.refdef.frametime = fd->time - lastTime;
	tr.refdef.rdflags = fd->rdflags;
	// Ignore my last there. This actually breaks the rest of the game as well, causing massive issues.
	// We need to figure out what's going on in fd->rdflags first :S .. I'm half-tempted to just revert
	// back to JK2 and use a qbool for it --eez

	if (fd->rdflags & RDF_SKYBOXPORTAL)
	{
		skyboxportal = 1;
	}
	else
	{
		// cdr - only change last time for the real render, not the portal
		lastTime = fd->time;
	}

	if (fd->rdflags & RDF_DRAWSKYBOX)
	{
		drawskyboxportal = 1;
	}
	else
	{
		drawskyboxportal = 0;
	}

	// copy the areamask data over and note if it has changed, which
	// will force a reset of the visible leafs even if the view hasn't moved
	tr.refdef.areamaskModified = qfalse;
	if ( ! (tr.refdef.rdflags & RDF_NOWORLDMODEL) ) {
		int		areaDiff;
		int		i;

		// compare the area bits
		areaDiff = 0;
		for (i = 0 ; i < MAX_MAP_AREA_BYTES/4 ; i++) {
			areaDiff |= ((int *)tr.refdef.areamask)[i] ^ ((int *)fd->areamask)[i];
			((int *)tr.refdef.areamask)[i] = ((int *)fd->areamask)[i];
		}

		if ( areaDiff ) {
			// a door just opened or something
			tr.refdef.areamaskModified = qtrue;
		}
	}


	// derived info

	tr.refdef.floatTime = tr.refdef.time * 0.001;

	tr.refdef.numDrawSurfs = r_firstSceneDrawSurf;
	tr.refdef.drawSurfs = backEndData->drawSurfs;

	tr.refdef.num_entities = r_numentities - r_firstSceneEntity;
	tr.refdef.entities = &backEndData->entities[r_firstSceneEntity];
	tr.refdef.num_dlights = r_numdlights - r_firstSceneDlight;
	tr.refdef.dlights = &backEndData->dlights[r_firstSceneDlight];

	tr.refdef.numPolys = r_numpolys - r_firstScenePoly;
	tr.refdef.polys = &backEndData->polys[r_firstScenePoly];

	// turn off dynamic lighting globally by clearing all the
	// dlights if it needs to be disabled or if vertex lighting is enabled
	if ( r_dynamiclight->integer == 0 ||
		 r_vertexLight->integer == 1 ) {
		tr.refdef.num_dlights = 0;
	}

	// a single frame may have multiple scenes draw inside it --
	// a 3D game view, 3D status bar renderings, 3D menus, etc.
	// They need to be distinguished by the light flare code, because
	// the visibility state for a given surface may be different in
	// each scene / view.
	tr.frameSceneNum++;
	tr.sceneCount++;

	// setup view parms for the initial view
	//
	// set up viewport
	// The refdef takes 0-at-the-top y coordinates, so
	// convert to GL's 0-at-the-bottom space
	//
	memset( &parms, 0, sizeof( parms ) );
	parms.viewportX = tr.refdef.x;
	parms.viewportY = glConfig.vidHeight - ( tr.refdef.y + tr.refdef.height );
	parms.viewportWidth = tr.refdef.width;
	parms.viewportHeight = tr.refdef.height;
	parms.isPortal = qfalse;

	parms.fovX = tr.refdef.fov_x;
	parms.fovY = tr.refdef.fov_y;

	VectorCopy( fd->vieworg, parms.ori.origin );
	VectorCopy( fd->viewaxis[0], parms.ori.axis[0] );
	VectorCopy( fd->viewaxis[1], parms.ori.axis[1] );
	VectorCopy( fd->viewaxis[2], parms.ori.axis[2] );

	VectorCopy( fd->vieworg, parms.pvsOrigin );

	recursivePortalCount = 0;
	R_RenderView( &parms );

	// the next scene rendered in this frame will tack on after this one
	r_firstSceneDrawSurf = tr.refdef.numDrawSurfs;
	r_firstSceneEntity = r_numentities;
	r_firstSceneDlight = r_numdlights;
	r_firstScenePoly = r_numpolys;

	tr.frontEndMsec += ri.Milliseconds() - startTime;
	RE_RenderWorldEffects();

	/// --- UE5 Bridge ---
	if (fd->rdflags & (RDF_NOWORLDMODEL | RDF_SKYBOXPORTAL)) return; // Guard against frame data that is not player camera data
	Bridge_WriteFrame(fd);
	// --- End UE5 Bridge ---
}
