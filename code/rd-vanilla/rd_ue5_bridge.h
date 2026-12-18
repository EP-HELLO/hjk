#pragma once

#include "tr_public.h"   // for refdef_t and refEntity_t
#include "unreal_bridge_shared.h"

void Bridge_Init();
void Bridge_Shutdown();

// Called once at the start of each frame (from R_InitNextFrame).
// Resets the entity accumulation state in the write slot.
void Bridge_BeginFrame();

// Called once per entity (from RE_AddRefEntityToScene).
// Processes entity information internally.
// tr_scene.cpp calls this unconditionally;
void Bridge_AccumulateEntity(const refEntity_t* ent);

// Called from G2_BridgeExtractBoneData in tr_ghoul2.cpp once all bone data for
// an entity has been extracted into a local array. Handles all bridge guards and
// writes everything to the frame buffer in one pass.
void Bridge_CommitGhoul2Entity(
	const refEntity_t*		ent,
	const char*				modelFileName,
	const char*				skinName,
	const BridgeBoneData*	bones,
	int						boneCount);


// Called once per saber blade being drawn (from RE_BridgeSaber, which cgame
// reaches via the CG_R_BRIDGE_SABER syscall at the CG_AddSaberBladeGo draw site).
// Appends one blade to the write slot. base/dir are JKA world space.
// trailDuration is already normalised by the caller (inAction ? duration : 0) — see the
// SaberBladeData comment. saberModel may be NULL (saber with no sabers.cfg entry).
void Bridge_AccumulateSaber(
	uint64_t      ownerInstanceId,
	int           saberNum,
	int           bladeNum,
	const float   base[3],
	const float   dir[3],
	float         length,
	float         radius,
	int           color,
	int           trailDuration,
	const char*   saberModel,
	uint64_t      hiltInstanceId,
	int           active,
	float         lengthMax);

// Called once per in-flight projectile being drawn (from RE_BridgeProjectile,
// which cgame reaches via the CG_R_BRIDGE_PROJECTILE syscall at the CG_Missile
// draw site). Appends one projectile to the write slot. origin/dir are JKA world space.
void Bridge_AccumulateProjectile(
	int           entityNum,
	int           weapon,
	int           altFire,
	const float   origin[3],
	const float   dir[3]);

// Called once per persistent per-entity cosmetic being drawn (from RE_BridgeEntityCosmetic,
// which cgame reaches via the CG_R_BRIDGE_ENTITY_COSMETIC syscall at the trip-mine draw
// site in CG_General). Appends one cosmetic to the write slot; start/end are JKA world
// space, and end == start for point types. ownerInstanceId is the owning entity's ghoul2
// pointer, matching SkeletalEntityData.instanceId — see EntityCosmeticData.
void Bridge_AccumulateEntityCosmetic(
	uint64_t      ownerInstanceId,
	int           type,
	const float   start[3],
	const float   end[3]);

// Called once per frame with the local player's HUD state (pillar 02 — HUD lane),
// from cgame's CG_DrawActiveFrame via RE_BridgePlayerStatus. Overwrites a single
// fixed slot on the current frame rather than appending — there is one local
// player, so there is no count and no overflow case. The caller has already
// resolved the ammo index and the viewEntity choice; this is a dumb copy.
// ⚠ maxHealth/maxAmmo are APPENDED LAST rather than placed beside the values they scale.
// The struct groups them logically (it is synced whole by the build); this argument list
// does not, because it crosses the cgame/engine module boundary where a stale caller
// shifts every positional slot after the insertion point. New params go last, same rule
// as refexport_t.
void Bridge_WritePlayerStatus(
	int health,
	int armor,
	int forcePower,
	int forcePowerMax,
	int forcePowersKnown,
	int ammo,
	int weapon,
	int saberStyle,
	int selectedForcePower,
	int zoomMode,
	int maxHealth,
	int maxAmmo,
	int canUse,
	int viewMode,
	int inCinematic);

// The local player's ps.origin into the same PlayerStatusData slot. Separate from
// Bridge_WritePlayerStatus because that one crosses the cgame boundary as flat ints.
void Bridge_WritePlayerOrigin(const float origin[3]);

// HUD pass 2 — crosshair and HUD text into the same PlayerStatusData slot, from the same
// cgame block. Neither sets valid (the status call owns that).
void Bridge_WriteCrosshair(const float point[3], int target, int rgb, int visible);
void Bridge_WriteHUDText(int centerPrintTime, const char* centerPrint, int objectiveUpdated);

// Pillar 05 force powers — the local player's active powers + packed levels, beside the HUD lane.
void Bridge_WritePlayerForce(int forcePowersActive, int forcePowerLevels, int bodyFXBits);

// Pillar 14a weapon wheel — owned / selectable weapon bitfields + the weapon lock, beside the HUD lane.
void Bridge_WritePlayerInventory(int weaponsOwned, int weaponsSelectable, int weaponLocked);

// Pillar 14a weapon wheel — ammo left per weapon (percent, -1 = none), count entries from weapon_t 0.
void Bridge_WritePlayerAmmo(const int* ammoPercent, int count);
void Bridge_WriteViewState(int thirdPerson, int weaponChargeMs);

// Called once per one-shot event being emitted (from RE_BridgeEvent, which cgame
// reaches via the CG_R_BRIDGE_EVENT syscall at muzzle/impact/etc. sites). Appends
// one event to the top-level sequence-counted ring (Pillar 05 Phase C). origin/dir
// are JKA world space. type is a JKAEventType.
void Bridge_AccumulateEvent(
	int           type,
	int           weapon,
	int           altFire,
	const float   origin[3],
	const float   dir[3]);

// Every event writer starts from a zeroed ring slot (Bridge_BeginEvent), so each fills only
// the fields its type uses — see the JKAEventData table in unreal_bridge_shared.h.

// Character-death variant (ragdoll / dismemberment handoff) — fills the identity and
// impulse fields. Reached from RE_BridgeDeathEvent via the CG_R_BRIDGE_DEATH_EVENT
// syscall at the cgame health edge-detect.
// weapon carries the MOD_* means-of-death; altFire the HL_* hit location.
void Bridge_AccumulateDeathEvent(
	int           type,
	int           mod,
	int           hitLoc,
	const float   origin[3],
	const float   dir[3],
	uint64_t      instanceId,
	uint64_t      attackerInstanceId,
	float         magnitude);

// Subject-identity variant (character impact decals) — carries the instanceId of the
// entity the event is ABOUT, plus JKA's per-poly hit surface when it has one. Reached
// from RE_BridgeEntityEvent via the CG_R_BRIDGE_ENTITY_EVENT syscall. Named for the
// general case: any cgame event that needs a subject entity uses this shape.
void Bridge_AccumulateEntityEvent(
	int           type,
	int           weapon,
	int           altFire,
	const float   origin[3],
	const float   dir[3],
	uint64_t      instanceId,
	int           hitSurfaceIndex);   // GLM surface index, or -1 for "no record" (raises hasHitSurface when >= 0)

// Activation variant (environment FX) — fills targetName/state.
//
// UNIQUE AMONG THE BRIDGE WRITERS: this one is reached from the GAME module, not
// cgame — G_UseTargets2 → gi.BridgeActivation → SV_BridgeActivation (sv_game.cpp)
// → re.BridgeActivation → here. The game DLL has no renderer access of its own
// (g_public.h exposes none), so it borrows the engine's, exactly as it already
// does for the whole G2API surface.
//
// The caller passes NO event type — this writer stamps EVENT_ACTIVATION itself, so
// the game module never needs a copy of the JKAEventType enum. That is deliberate:
// JKAEventType already has one hand-maintained mirror (cgBridgeEventType_t) and a
// third in a third module would be the worst change available here.
void Bridge_AccumulateActivation(
	const char*   targetName,
	int           state,
	const float   origin[3]);

// Breakable variant (pillar_07c) — one event per break. Reached from the GAME module
// exactly as the activation writer above is, and stamps EVENT_BREAKABLE_BREAK itself for
// the same reason. Carries no new schema fields: modelIndex rides `weapon` and material
// rides `altFire` and mod rides `state` (see the EVENT_BREAKABLE_BREAK comment in
// unreal_bridge_shared.h). hitPoint is ignored unless hasHitPoint.
void Bridge_AccumulateBreakable(
	int           modelIndex,
	int           material,
	int           mod,
	const float   origin[3],
	const float   dir[3],
	int           hasHitPoint,
	const float   hitPoint[3]);

// Bolt-deflect variant (pillar_07a) — a bolt met a saber blade. Reached from the GAME
// module like the breakable writer, and stamps EVENT_BOLT_DEFLECT itself. No new schema
// fields: the deflector rides `instanceId` and reflected-or-not rides `state` (see the
// EVENT_BOLT_DEFLECT comment in unreal_bridge_shared.h).
void Bridge_AccumulateBoltDeflect(
	int           weapon,
	int           altFire,
	const float   origin[3],
	const float   dir[3],
	uint64_t      deflectorInstanceId,
	int           reflected);

// Level-end variant (pillar_14 end-of-level screen) — the level is over and JKA has NOT opened
// its own menu. Reached from the GAME module like the writers above; stamps EVENT_LEVEL_END.
// targetName = the level change's target ("+ingameMissionSelect").
void Bridge_AccumulateLevelEnd(const char* target);

// Called once at the end of each real frame (from RE_RenderScene).
// Writes camera data, then flips the double buffer so UE5 sees the complete frame.
void Bridge_WriteFrame(const refdef_t* fd);

// --- Input lane: the REVERSE direction (UE5 -> OpenJK) ----------------------
//
// Called once per frame from IN_Frame (shared/sdl/sdl_input.cpp) via
// re.BridgeDrainInput, immediately after IN_ProcessEvents. Drains every pending
// input event UE5 has written into the ring.
//
// OWNERSHIP SPLIT, and the reason this doesn't just call Sys_QueEvent directly:
// rd-vanilla is a separate DLL and has no access to engine symbols. The bridge owns
// the shared memory (so the drain lives here, keeping ALL bridge code in one home —
// spec option (a)), but the engine owns the event queue, so each translated event
// goes back out through ri.BridgeQueueInputEvent. Renderer calls engine service via
// refimport: exactly what refimport_t is for.
//
// Gated caller-side on the in_bridgeInput cvar, so the normal dev workflow (focus the
// JKA window to play) is completely unaffected when it's off.
void Bridge_DrainInput();

// Console surface for the latency question this lane exists to answer:
// UE-capture -> JKA-consumption, as min/mean/max + a distribution.
// Distribution rather than a mean because for aim, jitter is more perceptible than
// magnitude. Watch for the number GROWING OVER TIME — that means the ring is
// accumulating and the drain isn't keeping up.
void Bridge_PrintInputStats();
void Bridge_ResetInputStats();

// --- Shell command lane (Pillar 02) -----------------------------------------
//
// The bridge's SECOND reverse ring: console commands and cvar writes from UE, so UE
// can own the menus and drive JKA's meta-game (map / save / load / pause) without
// JKA's own menu system being rendered at all.
//
// Same ownership split as Bridge_DrainInput above — this owns the shared memory, the
// engine owns Cbuf_AddText and Cvar_Set, so each entry goes back out through
// ri.BridgeExecuteCommand.
//
// Gated caller-side on the ui_bridgeShell cvar, separately from in_bridgeInput: the
// two lanes fail in completely different ways and being able to run one without the
// other is what makes a failure bisectable.
void Bridge_DrainShell();

// --- World lifetime ---------------------------------------------------------
//
// Called as the first action of RE_RegisterMedia_LevelLoadBegin (tr_model.cpp).
// Bumps JKABridgeData.worldEpoch, publishes the map name, and clears the registry.
//
// This is the signal UE needs to distinguish state it RE-DESCRIBES every frame
// (camera, entities, bones, sabers, projectiles — self-correcting via mark-and-sweep,
// needs nothing) from state it ACCUMULATES from one-shot events (ragdolls + their
// timers, the FX activation latch, decals, inline components — nothing ever corrects
// these, so they go stale across a map change or save load).
//
// That split is the durable rule: if it is re-described every frame it needs no
// lifecycle management; if it is derived from a one-shot event it does. Classify
// every new event consumer on arrival.
void Bridge_WorldReset(const char* psMapName);

// Called from SV_LoadGame (sv_savegame.cpp) after eSavedGameJustLoaded and
// sLastSaveFileLoaded are set, and BEFORE SV_SpawnServer bumps the epoch.
//
// Records a PENDING load reason only — Bridge_WorldReset publishes it and clears it.
// The clear is the point: a `map` command reaches SV_SpawnServer with nobody having
// called this, and without the clear the bridge would keep advertising the previous
// load's save name for a world that never came from it.
//
// psSaveName may contain a forward slash (hub/<mapname>). psSaveDirectory is an
// absolute OS directory with a trailing separator — pass FS_BuildOSPath's result
// straight in; it is copied here, so the caller's rotating static buffer is safe.
void Bridge_SetPendingLoadReason(int reason, const char* psSaveName, const char* psSaveDirectory);

// Called once per server frame from SV_Frame with sv.time.
//
// NOT on the epoch path deliberately: SV_SpawnServer resets sv.time to 1000 before
// the savegame's TIME chunk is read back, so anything published at the epoch would
// ship 1000 on every load. See JKABridgeData::levelTime.
void Bridge_SetLevelTime(int levelTime);

// Called from the end of SG_WriteSavegame (sv_savegame.cpp), success path only, after
// the file is renamed into place. Publishes one JKASaveEvent to the save ring.
//
// Copies every string, so FS_BuildOSPath's rotating static buffer is safe to pass.
// Autosaves are published too — UE filters them.
void Bridge_PublishSaveWritten(const char* psSaveName, const char* psSavePath,
	const char* psMapName, int levelTime, int isAutosave);

// Called when the player enters the world (sv_client.cpp, right after
// SV_ClientEnterWorld). Sets levelStartedEpoch = worldEpoch — see JKABridgeData.
void Bridge_LevelStarted();

// Called once per GAME frame from the end of G_RunFrame, via the
// gi.BridgeInlinePresence -> SV_BridgeInlinePresence -> re.BridgeInlinePresence chain.
//
// UNLIKE Bridge_SetLevelTime, the caller is the GAME MODULE, not the server — the walk
// needs g_entities, which only the game DLL has. That is also why this cannot be derived
// renderer-side at all: rd-vanilla sees only what cgame submitted this frame, so it can
// never tell a destroyed brush from one outside the PVS.
//
// Stages only; Bridge_BeginFrame copies the block into every emitted frame.
// bits must point at JKA_MAX_INLINE_MODELS / 8 bytes.
void Bridge_SetInlinePresence(const uint8_t* bits);
