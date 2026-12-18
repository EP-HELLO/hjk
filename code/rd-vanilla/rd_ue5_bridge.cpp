#include "../server/exe_headers.h" // Required inclusion for tr_local.h

#include "rd_ue5_bridge.h"

#include "tr_local.h"

#include <windows.h>
#include <atomic>   // std::atomic_thread_fence — publish-after-fill ordering for the event ring

// Handle to the shared memory object in the Windows kernel.
// Kept alive for the duration of the game session.
static HANDLE           g_hMapFile = NULL;

// Pointer into the mapped memory region — this is how we write to the struct.
// UE5 holds its own pointer to the same physical memory.
static JKABridgeData*   g_pBridgeData = NULL;

// Tracker to keep the current buffer slot to write too
static int32_t g_writeSlot = 0;

// Global variable for the current frame data for convenience
static JKAFrameData* g_currentFrame = NULL;

// Staged load reason, set by SV_LoadGame and consumed by the next Bridge_WorldReset.
// Zero/empty is the correct resting state: it is what a plain `map` command must
// publish. See Bridge_SetPendingLoadReason.
static int  s_pendingLoadReason = 0;
static char s_pendingSaveName[JKA_MAX_MODEL_NAME] = { 0 };
static char s_pendingSaveDirectory[JKA_MAX_OS_PATH] = { 0 };

// Inline brush model presence, staged between two DIFFERENT CLOCKS.
//
// The game module publishes this once per SERVER tick (end of G_RunFrame); every other
// bridge field is written once per RENDER frame. They are not the same rate, so the game
// cannot write into g_currentFrame — it would be scribbling into a latest-wins double
// buffer on someone else's schedule. It publishes here instead, and Bridge_BeginFrame
// copies this block into every frame it emits. That inverts "is it really sent every
// frame?" into a guarantee: it is present in every frame by construction, always carrying
// the latest value the game published, and it inherits the double buffer's tear-safety
// rather than needing its own.
//
// ⚠ ARMED TO ALL-ONES, NOT ZERO, and re-armed on every world reset. Zero means "hide every
// inline model in the level". Until the game module has published even once — bridge
// startup, the frames between SV_SpawnServer and the first G_RunFrame — all-present is both
// the safe answer and the true one. See the asymmetry note on JKAFrameData::inlineModelPresent.
static uint8_t s_inlineModelPresent[JKA_MAX_INLINE_MODELS / 8];
static bool    s_inlineModelPresentArmed = false;

// Arm (or re-arm) the staging block to "everything present".
static void Bridge_ArmInlinePresence()
{
	memset(s_inlineModelPresent, 0xFF, sizeof(s_inlineModelPresent));
	s_inlineModelPresentArmed = true;
}

// ---------------------------------------------------------------------------
// Mesh-entity model allowlist — the models UE must render that no RULE catches.
//
// Bridge_AccumulateEntity admits a MOD_MESH entity on two rules: it lives under
// models/items/ (a pickup), or its model has more than one frame (vertex-animated).
// Both are properties of the model itself, which is what makes them good rules.
// This list is for the residue: models that must stream for a reason no property
// of the model can express.
//
// TWO groups, and it is deliberately ONE list rather than a second path clause:
//
//  1. Models OpenJK assigns in GAME CODE, whose transform is derived at RUNTIME.
//     These carry no "model" key in the BSP entity lump, so UE's importer cannot
//     bake them either — the bridge is their only route in. Kept here (rather than
//     in UE's code-assigned table) precisely BECAUSE their transform is live:
//     misc_camera has an origin but no angle, since it aims at whatever entity its
//     "target" names, and its base model is spawned by G_Spawn() inside
//     SP_misc_camera so it is not in the lump at all.
//
//  2. Pickups that sit OUTSIDE models/items/ and so miss the whitelist. JKA is not
//     consistent about where a pickup's world model lives: 47 of the shipped item
//     world models are .md3, and a handful of them live under models/weapons2/ or
//     models/map_objects/ instead.
//
// An exact-path list is the right shape here and is NOT a repeat of the "guessing
// from a proxy" mistake the numFrames rule fixed. That was a PATH PREFIX standing in
// for a property ("models/map_objects/" meaning "animates"). These paths are not a
// proxy for the set — they ARE the set, enumerated.
//
// ⚠ models/weapons2/noweap.md3 is deliberately ABSENT. It is JKA's null-model
// placeholder (weapon_melee, weapon_turret, ammo_emplaced, the AT-ST guns...);
// admitting it would spawn invisible junk actors and burn lane slots. This is the
// single reason the list is exact paths and not a "models/weapons2/" prefix.
//
// ⚠ KEEP DISJOINT from UE's code-assigned model table
// (AJKABSPLevelActor::ResolveCodeAssignedModel). A model in BOTH renders TWICE —
// once baked by UE, once streamed by this lane — and UE's de-duplication will NOT
// catch it, because that test is numFrames > 1 and knows nothing about either list.
// The dividing rule: lump-present + static transform -> UE's table;
// runtime-derived transform -> here.
// ---------------------------------------------------------------------------
static const char* s_bridgeModelAllowlist[] =
{
	// --- 1. Code-assigned, runtime-derived transform ---
	"models/map_objects/kejim/impcam.md3",          // misc_camera      g_misc.cpp:903  (aims at its target)
	"models/map_objects/kejim/impcam_base.md3",     // misc_camera      g_misc.cpp:896  (G_Spawn'd child entity)
	"models/map_objects/imp_mine/ladyluck_gun.md3", // misc_panel_turret g_turret.cpp:2505

	// --- 2. Pickups stranded outside models/items/ (paths from ext_data/items.dat) ---
	"models/weapons2/thermal/thermal_pu.md3",       // weapon_thermal + ammo_thermal
	"models/weapons2/laser_trap/laser_trap_pu.md3", // weapon_trip_mine + ammo_tripmine
	"models/weapons2/detpack/det_pack_pu.md3",      // weapon_det_pack + ammo_detpack
	"models/weapons2/saber/saber_w.md3",            // weapon_saber
	"models/weapons2/jawa/jawa_gun.md3",            // weapon_jawa
	"models/weapons2/tusken_rifle/tusken_rifle.md3",// weapon_tusken_rifle
	"models/weapons2/tusken_staff/tusken_staff.md3",// weapon_tusken_staff
	"models/weapons2/sith_scepter/sith_scepter.md3",// weapon_scepter
	"models/weapons2/noghri_stick/noghri_stick.md3",// weapon_noghri_stick

	// Force holocrons (SP force pickups; not on t1_fatal, common elsewhere)
	"models/map_objects/force_holocrons/heal.md3",
	"models/map_objects/force_holocrons/jump.md3",
	"models/map_objects/force_holocrons/speed.md3",
	"models/map_objects/force_holocrons/push.md3",
	"models/map_objects/force_holocrons/pull.md3",
	"models/map_objects/force_holocrons/telepathy.md3",
	"models/map_objects/force_holocrons/grip.md3",
	"models/map_objects/force_holocrons/lightning.md3",
	"models/map_objects/force_holocrons/saberthrow.md3",
};

// ---------------------------------------------------------------------------
// Bridge_IsAllowlistedModel
//
// Case-insensitive SUBSTRING test, not an equality test, and both properties matter:
//   - substring, because model->name is stored verbatim as passed to
//     RE_RegisterModel (tr_model.cpp:645) with no normalisation, and several
//     G_ModelIndex call sites pass a LEADING SLASH ("/models/map_objects/...").
//     The existing models/items/ clause relies on the same property.
//   - case-insensitive, because JKA's own path spellings are inconsistent.
// Hand-rolled rather than using a Q_* helper so this file gains no new dependency.
// ---------------------------------------------------------------------------
static bool Bridge_IsAllowlistedModel(const char* modelName)
{
	if (!modelName || !modelName[0]) return false;

	for (size_t i = 0; i < ARRAY_LEN(s_bridgeModelAllowlist); ++i)
	{
		const char* needle = s_bridgeModelAllowlist[i];

		for (const char* hay = modelName; *hay; ++hay)
		{
			const char* h = hay;
			const char* n = needle;
			while (*n && *h && tolower((unsigned char)*h) == tolower((unsigned char)*n))
			{
				++h;
				++n;
			}
			if (!*n) return true; // ran out of needle — matched
		}
	}

	return false;
}

// ---------------------------------------------------------------------------
// Capacity warnings
// A full frame-lane array drops entries silently on the UE side, so each lane
// warns once per world (re-armed by Bridge_WorldReset) instead of every frame.
// ---------------------------------------------------------------------------
enum {
	BRIDGE_CAP_INLINE,
	BRIDGE_CAP_MESH,
	BRIDGE_CAP_SKELETAL,
	BRIDGE_CAP_SABER,
	BRIDGE_CAP_PROJECTILE,
	BRIDGE_CAP_COSMETIC,
	BRIDGE_CAP_COUNT
};
static bool s_capWarned[BRIDGE_CAP_COUNT];

static void Bridge_WarnCapacity(int lane, const char* capName, int cap, const char* detail)
{
	if (s_capWarned[lane]) return;
	s_capWarned[lane] = true;
	ri.Printf(PRINT_WARNING, "[UE5 Bridge] %s (%d) reached — further entries dropped this world%s%s\n",
		capName, cap, detail ? ": first dropped " : "", detail ? detail : "");
}

void Bridge_Init() {

	// R_Init runs again after every map load's renderer flush, but the bridge now survives
	// that flush (see RE_Shutdown) — already mapped means nothing to do. Re-running the
	// body would leak the handle and reset shellReady, which only the FIRST shell drain
	// ever sets back to 1.
	if (g_pBridgeData) {
		return;
	}

	// Create a named shared memory block in the Windows kernel.
	// INVALID_HANDLE_VALUE = backed by the system pagefile, not a real file.
	// JKA_BRIDGE_NAME is the lookup key UE5 uses to find the same block.
	// OpenJK must call this before UE5 launches — UE5 can only attach to a
	// block that already exists.
	g_hMapFile = CreateFileMapping(
		INVALID_HANDLE_VALUE,
		NULL,
		PAGE_READWRITE,
		0,
		sizeof(JKABridgeData),
		JKA_BRIDGE_NAME
	);

	if (g_hMapFile == NULL) {
		return;
	}

	// Map the kernel object into this process's address space.
	// After this, writing to g_pBridgeData is visible to UE5 immediately —
	// there is no copy or transfer step, both processes see the same memory.
	g_pBridgeData = (JKABridgeData*)MapViewOfFile(
		g_hMapFile,
		FILE_MAP_ALL_ACCESS,
		0, 0,
		sizeof(JKABridgeData)
	);

	if (!g_pBridgeData) {
		return;
	}

	// This process has not drained the shell ring yet — see JKABridgeData::shellReady.
	// The mapping may be one UE kept alive from a previous OpenJK, still reading 1.
	g_pBridgeData->shellReady = 0;

	// Schema header — magic LAST, after a release fence, so UE never sees the magic
	// beside a stale version or size. See JKABridgeHeader.
	g_pBridgeData->header.schemaVersion = JKA_BRIDGE_SCHEMA_VERSION;
	g_pBridgeData->header.bridgeSize    = (uint32_t)sizeof(JKABridgeData);
	g_pBridgeData->header.frameSize     = (uint32_t)sizeof(JKAFrameData);
	std::atomic_thread_fence(std::memory_order_release);
	g_pBridgeData->header.magic         = JKA_BRIDGE_MAGIC;
}

void Bridge_Shutdown() {
	if (g_pBridgeData) { UnmapViewOfFile(g_pBridgeData); g_pBridgeData = NULL; }
	if (g_hMapFile) { CloseHandle(g_hMapFile);     g_hMapFile = NULL; }
}


// ---------------------------------------------------------------------------
// Bridge_WorldReset
// Called as the FIRST action of RE_RegisterMedia_LevelLoadBegin (tr_model.cpp),
// which SV_SpawnServer calls as ITS first action — JKA's world-respawn chokepoint.
// The savegame path calls SV_SpawnServer unconditionally, so a save load and a map
// change are the same event here. That is the whole point: a save load is the case
// no UE-side heuristic and no teardown hook can see.
//
// Fires for: map, devmap, save load, restart, scripted transitions.
// Does NOT fire when a uimenu opens over a live level — correct, and non-obvious.
// A coarser hook would have torn down UE's world to display the tier-select screen.
//
// Ordering: this runs BEFORE the new world exists. The contract is "reset here, then
// let the new world describe itself" through the normal streaming channels, so no UE
// consumer ever has to reconcile old and new state simultaneously.
// ---------------------------------------------------------------------------
void Bridge_WorldReset(const char* psMapName) {
	if (!g_pBridgeData) return;

	// Name first, epoch second. UE treats the epoch as the signal, so publishing the
	// name ahead of it means anyone who sees the new epoch sees the matching name.
	if (psMapName && psMapName[0]) {
		Q_strncpyz(g_pBridgeData->mapName, psMapName, sizeof(g_pBridgeData->mapName));
	}
	else {
		g_pBridgeData->mapName[0] = '\0';
	}

	// Load reason, same rule: published BEFORE the epoch, so a reader that saw the new
	// epoch is guaranteed to see the matching values.
	//
	// CONSUME-ONCE. Everything below reads the pending copies and then clears them, so
	// a world rebuild with no preceding SV_LoadGame publishes eNO / empty rather than
	// whatever the last save load left behind. Getting this wrong is invisible: UE
	// would parse a real, valid, WRONG save file and every guard would pass.
	g_pBridgeData->loadReason = s_pendingLoadReason;
	Q_strncpyz(g_pBridgeData->saveName, s_pendingSaveName, sizeof(g_pBridgeData->saveName));
	Q_strncpyz(g_pBridgeData->saveDirectory, s_pendingSaveDirectory, sizeof(g_pBridgeData->saveDirectory));

	s_pendingLoadReason = 0;
	s_pendingSaveName[0] = '\0';
	s_pendingSaveDirectory[0] = '\0';

	g_pBridgeData->worldEpoch++;

	// Presence bits belong to the OLD world. Re-arm to all-present: the new level's brush
	// models are numbered from scratch, so a bit left clear by the previous map would hide a
	// model that exists in this one — during the window before the new level's first
	// G_RunFrame publishes, and with no way to tell it from a genuinely destroyed brush.
	Bridge_ArmInlinePresence();

	// A new world gets its own capacity warnings.
	memset(s_capWarned, 0, sizeof(s_capWarned));

	ri.Printf(PRINT_ALL, "[UE5 Bridge] World reset: epoch=%d map=%s reason=%d save=%s\n",
		g_pBridgeData->worldEpoch,
		g_pBridgeData->mapName,
		g_pBridgeData->loadReason,
		g_pBridgeData->saveName[0] ? g_pBridgeData->saveName : "(none)");
}

// ---------------------------------------------------------------------------
// Bridge_SetPendingLoadReason
// See the header. Stages the three load-reason fields; Bridge_WorldReset publishes
// and clears them a few lines later in the same call stack.
//
// Deliberately does NOT write g_pBridgeData directly. Publishing here would break the
// epoch's role as the single barrier — UE could observe a new save name against an old
// epoch and act on a world that has not been rebuilt yet.
// ---------------------------------------------------------------------------
void Bridge_SetPendingLoadReason(int reason, const char* psSaveName, const char* psSaveDirectory) {
	s_pendingLoadReason = reason;

	// Copied, not held: the caller passes FS_BuildOSPath's rotating static buffer.
	Q_strncpyz(s_pendingSaveName,
		(psSaveName && psSaveName[0]) ? psSaveName : "",
		sizeof(s_pendingSaveName));
	Q_strncpyz(s_pendingSaveDirectory,
		(psSaveDirectory && psSaveDirectory[0]) ? psSaveDirectory : "",
		sizeof(s_pendingSaveDirectory));
}

// ---------------------------------------------------------------------------
// Bridge_SetLevelTime
// One int per server frame. Cheap enough not to gate, and gating it on "changed"
// would buy nothing — sv.time advances every frame by construction.
// ---------------------------------------------------------------------------
void Bridge_SetLevelTime(int levelTime) {
	if (!g_pBridgeData) return;
	g_pBridgeData->levelTime = levelTime;
}

// ---------------------------------------------------------------------------
// Bridge_PublishSaveWritten
// See the header and JKASaveRing. One slot per save, publish-after-fill.
// ---------------------------------------------------------------------------
void Bridge_PublishSaveWritten(const char* psSaveName, const char* psSavePath,
	const char* psMapName, int levelTime, int isAutosave) {
	if (!g_pBridgeData) return;

	JKASaveRing* ring = &g_pBridgeData->saves;
	const long long seq = ring->writeSeq;
	JKASaveEvent* slot = &ring->slots[seq % JKA_MAX_SAVE_EVENTS];

	// Copied, not held: psSavePath is FS_BuildOSPath's rotating static buffer.
	Q_strncpyz(slot->saveName, (psSaveName && psSaveName[0]) ? psSaveName : "", sizeof(slot->saveName));
	Q_strncpyz(slot->savePath, (psSavePath && psSavePath[0]) ? psSavePath : "", sizeof(slot->savePath));
	Q_strncpyz(slot->mapName,  (psMapName  && psMapName[0])  ? psMapName  : "", sizeof(slot->mapName));
	slot->levelTime  = levelTime;
	slot->isAutosave = isAutosave;

	// Publish: ensure all slot writes above land before the writeSeq bump below.
	std::atomic_thread_fence(std::memory_order_release);
	ring->writeSeq = seq + 1;

	ri.Printf(PRINT_ALL, "[UE5 Bridge] Save written: '%s' map=%s levelTime=%d autosave=%d seq=%lld\n",
		slot->saveName, slot->mapName, levelTime, isAutosave, seq + 1);
}

// ---------------------------------------------------------------------------
// Bridge_LevelStarted
// See the header and JKABridgeData::levelStartedEpoch. One int, level-triggered.
// ---------------------------------------------------------------------------
void Bridge_LevelStarted() {
	if (!g_pBridgeData) return;

	g_pBridgeData->levelStartedEpoch = g_pBridgeData->worldEpoch;

	ri.Printf(PRINT_ALL, "[UE5 Bridge] Level started: epoch=%d map=%s\n",
		g_pBridgeData->worldEpoch, g_pBridgeData->mapName);
}

// ---------------------------------------------------------------------------
// Bridge_SetInlinePresence
// One 64-byte block per SERVER frame, from the game module's G_RunFrame walk.
//
// UNLIKE Bridge_SetLevelTime, this does NOT write into g_pBridgeData — it lands in the
// staging block, and Bridge_BeginFrame copies it into each emitted frame. The two clocks
// are the whole reason: see the s_inlineModelPresent comment.
//
// Deliberately NOT gated on "changed". The value is nearly always identical frame to
// frame, but a skip here would leave the staging block holding a value no one refreshed,
// which is indistinguishable from the producer having died. The copy is unconditional so
// that the block always means "what the game said most recently", never "what someone
// last bothered to write".
//
// ⚠ THE PRODUCER IS WHERE THE RISK LIVES. If the game module ever stops calling this, or
// calls it with a stale buffer, UE faithfully believes it — a permanently hidden door with
// nothing logged anywhere. There is no staleness detection here by design; adding a
// heartbeat would mean inventing a policy for what UE should do when it trips, and
// "render everything" is already the answer the armed default gives.
// ---------------------------------------------------------------------------
void Bridge_SetInlinePresence(const uint8_t* bits) {
	if (!bits) return;
	memcpy(s_inlineModelPresent, bits, sizeof(s_inlineModelPresent));
	s_inlineModelPresentArmed = true;
}

// ---------------------------------------------------------------------------
// Bridge_BeginFrame
// Called at the start of each frame from R_InitNextFrame. Selects the write slot
// and resets its per-frame state so no entries carry over from the last frame.
// ---------------------------------------------------------------------------
void Bridge_BeginFrame() {

	if (!g_pBridgeData) return;

	// Double-buffer write:
	// writeIndex points to the slot UE5 is currently reading.
	// We write to the OTHER slot so UE5 never sees a partially written frame.
	// 1 - writeIndex toggles cleanly between 0 and 1.
	g_writeSlot = 1 - g_pBridgeData->writeIndex;

	// Set the current frame global variable
	g_currentFrame = &g_pBridgeData->buffers[g_writeSlot];

	// Reset Counters
	g_currentFrame->inlineModelCount = 0;
	g_currentFrame->meshEntityCount = 0;
	g_currentFrame->skeletalEntityCount = 0;
	g_currentFrame->saberBladeCount = 0;
	g_currentFrame->projectileCount = 0;
	g_currentFrame->entityCosmeticCount = 0;

	// Local-player HUD block. Zeroed WHOLESALE, not just the valid flag: a frame
	// where cgame never reached its sample point (loading screen, menu, no snapshot
	// yet) must not ship last frame's health beside valid == 0, or anything that
	// reads the fields before checking the flag sees plausible stale data instead
	// of obvious zeros.
	memset(&g_currentFrame->playerStatus, 0, sizeof(g_currentFrame->playerStatus));

	// Presence bits ride along on every frame, unconditionally. NOT a counter to reset —
	// this is the one inline-model field the renderer does not author, so it is COPIED from
	// the game module's staging block rather than rebuilt from what cgame submitted.
	// Arms itself on first use so a frame emitted before any world reset still says
	// "everything present" instead of shipping a zeroed array that hides the level.
	if (!s_inlineModelPresentArmed) {
		Bridge_ArmInlinePresence();
	}
	memcpy(g_currentFrame->inlineModelPresent, s_inlineModelPresent, sizeof(s_inlineModelPresent));
}

// Writes inline model data directly into the destination slot in the frame buffer.
// Caller is responsible for bounds checking inlineModelCount before calling.
static void WriteInlineModelData(InlineModelData* dest, const model_t* model, const refEntity_t* ent)
{
	dest->modelIndex = atoi(model->name + 1);
	dest->transform = BridgeTransformFromArrays(ent->origin, ent->axis);

	// Entity-driven shader frame (a locked door's red/green lock light). cgame has already done the
	// translation before the renderer sees the entity — EF_SHADER_ANIM makes it set RF_SETANIMINDEX
	// and copy s.frame into skinNum (cg_ents.cpp:1406) — which is the same pair R_BindAnimatedImage
	// reads to pick an animMap frame (tr_shade.cpp:248). So no game-DLL work and no new lane.
	//
	// Streamed RAW: UE derives what a frame MEANS (frame 1 = unlocked/green). Normalising this to a
	// bLocked bool would invent a door-specific vocabulary the engine does not have and would stop
	// it generalising to func_usable panels and turret bases, which use the same mechanism.
	dest->shaderFrame = (ent->renderfx & RF_SETANIMINDEX) ? ent->skinNum : -1;
}

// Writes mesh entity data directly into the destination slot in the frame buffer.
// Caller is responsible for bounds checking meshEntityCount before calling.
static void WriteMeshEntityData(MeshEntityData* dest, const model_t* model, const refEntity_t* ent)
{
	Q_strncpyz(dest->modelName, model->name, sizeof(dest->modelName));
	dest->transform = BridgeTransformFromArrays(ent->origin, ent->axis);

	// MD3 vertex-animation state, streamed raw — UE derives what a frame MEANS. cgame has already
	// done the translation before the renderer sees the entity, so there is no game-DLL work here:
	// these are the same three values the vanilla back end feeds LerpMeshVertexes.
	//
	// Mirrors the renderer's own shortcut (tr_surface.cpp): when oldframe == frame there is nothing
	// to blend, and backlerp is stale left-over data rather than a meaningful 0. Normalising it
	// here keeps UE from lerping against a garbage weight on a prop that is sitting still.
	//
	// ⚠ The frame is NOT always in range yet. EF_ANIM_ALLFAST props (misc_model_breakable /
	// func_usable spawnflags 2 — the h_evil turbine) get ent.frame = cg.time / 100, an unbounded
	// count, plus RF_WRAP_FRAMES; EF_ANIM_ONCE gets RF_CAP_FRAMES. The vanilla back end applies
	// those later, in R_AddMD3Surfaces (tr_mesh.cpp:317). We run before it, so apply the same
	// normalisation here — otherwise UE clamps a frame in the thousands and the prop freezes.
	int frame    = ent->frame;
	int oldFrame = ent->oldframe;
	const int numFrames = model->md3[0] ? model->md3[0]->numFrames : 1;
	if (numFrames > 0)
	{
		if (ent->renderfx & RF_CAP_FRAMES)
		{
			if (frame    > numFrames - 1) frame    = numFrames - 1;
			if (oldFrame > numFrames - 1) oldFrame = numFrames - 1;
		}
		else if (ent->renderfx & RF_WRAP_FRAMES)
		{
			frame    %= numFrames;
			oldFrame %= numFrames;
		}
	}

	dest->frame    = frame;
	dest->oldFrame = oldFrame;
	dest->backLerp = (oldFrame == frame) ? 0.0f : ent->backlerp;

	// Translate JKA's RF_* into bridge-owned bits rather than streaming renderfx raw — see the
	// BridgeMeshFlags comment in the shared header for why.
	dest->renderFlags = BRIDGE_MESHFLAG_NONE;
	if (ent->renderfx & RF_FIRST_PERSON) dest->renderFlags |= BRIDGE_MESHFLAG_VIEW_MODEL;

	// Set only by a later Force Sight shell copy (Bridge_FoldSenseShellMesh).
	dest->senseKind = JKA_SENSE_NONE;

	// Entity-driven shader frame — same derivation as WriteInlineModelData. cgame lets shader anim
	// override the model frame (cg_ents.cpp:349), so this is independent of frame/oldFrame above.
	dest->shaderFrame = (ent->renderfx & RF_SETANIMINDEX) ? ent->skinNum : -1;
}

// ---------------------------------------------------------------------------
// Bridge_FoldSenseShellMesh (pillar_05 force powers, Sense)
// CG_AddForceSightShell re-adds an entity a second time with the shell shader and
// RF_BRIDGE_SENSE. That copy is the highlight, not an entity: mark the MD3 entry it was copied
// from (added just before it, same model + origin) and never stream the copy. No match (the body
// was not admitted to this lane) = nothing to highlight.
// ---------------------------------------------------------------------------
static void Bridge_FoldSenseShellMesh(const model_t* model, const refEntity_t* ent)
{
	// Same conversion the body entry went through, so the comparison is exact.
	const BridgeVec3 origin = BridgeTransformFromArrays(ent->origin, ent->axis).origin;
	for (int i = g_currentFrame->meshEntityCount - 1; i >= 0; --i)
	{
		MeshEntityData* e = &g_currentFrame->meshEntities[i];
		if (e->transform.origin.x == origin.x
			&& e->transform.origin.y == origin.y
			&& e->transform.origin.z == origin.z
			&& !Q_stricmp(e->modelName, model->name))
		{
			e->senseKind = ent->bridgeSenseKind;
			return;
		}
	}
}

// ---------------------------------------------------------------------------
// Bridge_AccumulateEntity
// Called once per entity from RE_AddRefEntityToScene.
// Owns all filtering logic — tr_scene.cpp calls this unconditionally.
// ---------------------------------------------------------------------------
void Bridge_AccumulateEntity(const refEntity_t* ent) {
	

	// We only care about 3D mesh entities.
	if (ent->reType != RT_MODEL) return;

	model_t* model = R_GetModelByHandle(ent->hModel);
	if (!model) return;

	// Inline models are brush entities (func_door, func_plat, func_rotating...).
	// id Tech 3 names them '*N' where N is their index in the BSP sub-model list.
	// This distinguishes them from regular MD3/Ghoul2 models which have file paths.
	// Force Sight shell copy (RF_BRIDGE_SENSE) — a highlight, never a second entity.
	// Inline models (forcevisible func_breakables) are not highlighted yet; just drop the copy.
	const bool bSenseShell = (ent->renderfx & RF_BRIDGE_SENSE) != 0;

	if (model->name[0] == '*')
	{
		if (bSenseShell) return;
		if (g_currentFrame->inlineModelCount >= JKA_MAX_INLINE_MODELS)
		{
			Bridge_WarnCapacity(BRIDGE_CAP_INLINE, "JKA_MAX_INLINE_MODELS", JKA_MAX_INLINE_MODELS, model->name);
			return;
		}
		WriteInlineModelData(
			&g_currentFrame->inlineModels[g_currentFrame->inlineModelCount], model, ent);
		g_currentFrame->inlineModelCount++;
		return;
	}

	
	// Mesh entitity models are identified by model name ex:"/models/item/medpac.md3"
	// Models currently being loaded, send their name and transform through the IPC bridge.
	if (model->type == MOD_MESH)
	{
		if (bSenseShell)
		{
			Bridge_FoldSenseShellMesh(model, ent);
			return;
		}

		// An RF_FIRST_PERSON early-return used to sit here. REMOVED 2026-08-24: its comment
		// claimed view models "have no meaningful world position", which is false —
		// CG_CalculateWeaponPosition (cg_weapons.cpp:823) starts from cg.refdef.vieworg and
		// offsets along cg.refdef.viewaxis, so the gun ships a real world transform in the same
		// space as every other entity. UE now tags it via BRIDGE_MESHFLAG_VIEW_MODEL instead.
		//
		// Worth recording: removing that gate alone changed NOTHING on screen, because the
		// admission rule below is a SECOND, independent filter and the gun failed all three of
		// its clauses. Anything new arriving on this lane must clear BOTH.

		// Admission is by the model's OWN frame count, not by its folder. The alternative — a
		// "models/map_objects/" path filter — was measured and rejected: t1_fatal places 678
		// file-models, which would flood a 128-slot lane, while only 7 of them actually animate.
		//
		// The renderer already has the answer in hand (model_t carries the parsed md3Header_t for
		// MOD_MESH), so there is no lookup cost. UE de-duplicates against its own baked BSP props
		// using this SAME numFrames > 1 test, which is the real reason to prefer it: admission and
		// de-duplication are then one rule evaluated on both sides of the bridge, and cannot drift
		// into disagreeing about which props are streamed.
		//
		// The items clause stays — pickups are single-frame and must keep streaming.
		//
		// The third clause is an exact-model ALLOWLIST for the residue neither rule can
		// reach: models OpenJK assigns in game code whose transform is derived at runtime
		// (the security cameras, which aim at their target), and pickups that live outside
		// models/items/ (thermal detonators, det packs, holocrons). See the list above for
		// why it is one exact list rather than another path prefix, and for the
		// keep-disjoint-from-UE's-table warning.
		//
		// The FOURTH clause is the first-person view model (added 2026-08-24). It needs its own
		// clause because the gun — models/weapons2/blaster_r/blaster.md3 and friends — is
		// single-frame, lives outside models/items/, and is deliberately NOT allowlisted (the
		// allowlist is for WORLD pickups, and adding the gun there would wrongly admit it in
		// third person too). Bounded by construction: one gun plus numBarrels barrels, for one
		// local player.
		const bool bIsItem      = strstr(model->name, "models/items/") != nullptr;
		const bool bIsAnimated  = model->md3[0] && model->md3[0]->numFrames > 1;
		const bool bIsAllowlist = Bridge_IsAllowlistedModel(model->name);
		const bool bIsViewModel = (ent->renderfx & RF_FIRST_PERSON) != 0;
		if (!bIsItem && !bIsAnimated && !bIsAllowlist && !bIsViewModel) return;

		if (g_currentFrame->meshEntityCount >= JKA_MAX_MESH_ENTITIES)
		{
			Bridge_WarnCapacity(BRIDGE_CAP_MESH, "JKA_MAX_MESH_ENTITIES", JKA_MAX_MESH_ENTITIES, model->name);
			return;
		}

		WriteMeshEntityData(
			&g_currentFrame->meshEntities[g_currentFrame->meshEntityCount], model, ent);
		g_currentFrame->meshEntityCount++;
		return;
	}
	
}

// ---------------------------------------------------------------------------
// Bridge_CommitGhoul2Entity
//
// Called from tr_ghoul2.cpp after all bone data for one ghoul2 model has been
// extracted into a local BridgeBoneData array. This function owns all bridge
// guards and does one contiguous write to the shared memory buffer.
//
// It is intentionally a thin writer — all coordinate-space work (identityMatInv
// strip, Multiply_3x4Matrix) happens in tr_ghoul2.cpp where CBoneCache is
// visible. By the time we get here the data is already in the form UE5 needs.
// ---------------------------------------------------------------------------
void Bridge_CommitGhoul2Entity(
	const refEntity_t* ent,
	const char* modelFileName,
	const char* skinName,
	const BridgeBoneData* bones,
	int                   boneCount)
{
	if (!g_pBridgeData)
		return;

	// KEPT deliberately when the MOD_MESH twin was removed 2026-08-24. The view model is a plain
	// MD3, never a ghoul2 entity: the only three RF_FIRST_PERSON setters in the tree are
	// cg_view.cpp:1503 (damage blob, an RT_SPRITE), cg_weapons.cpp:1196 (the gun) and :1240
	// (stun-baton tint). So this guard is believed dead — but it is free, and it is the correct
	// behaviour if a ghoul2 view model ever does appear, so there is nothing to gain by removing
	// it. Note this is NOT the gate that hides the player's own body in first person; that is
	// personalModel (RF_THIRD_PERSON) at tr_ghoul2.cpp:2802.
	if (ent->renderfx & RF_FIRST_PERSON)
		return;

	if (!modelFileName || !modelFileName[0])
		return;

	if (boneCount <= 0)
		return;

	JKAFrameData* frame = &g_pBridgeData->buffers[g_writeSlot];

	// pillar_05 Sense: a Force Sight shell copy (RF_BRIDGE_SENSE) is a highlight, not a second
	// entity — mark the entry for the same ghoul2 instance and do not commit the copy. The shell
	// is added after its body, so the body's entry is already here; no match = nothing to mark.
	if (ent->renderfx & RF_BRIDGE_SENSE)
	{
		const uint64_t id = (uint64_t)(uintptr_t)ent->ghoul2;
		for (int i = frame->skeletalEntityCount - 1; i >= 0; --i)
		{
			if (frame->skeletalEntities[i].instanceId == id)
				frame->skeletalEntities[i].senseKind = ent->bridgeSenseKind;
		}
		return;
	}

	if (frame->skeletalEntityCount >= JKA_MAX_SKELETAL_ENTITIES)
	{
		Bridge_WarnCapacity(BRIDGE_CAP_SKELETAL, "JKA_MAX_SKELETAL_ENTITIES", JKA_MAX_SKELETAL_ENTITIES, modelFileName);
		return;
	}

	SkeletalEntityData* dst =
		&frame->skeletalEntities[frame->skeletalEntityCount];

	// Entity identity --------------------------------------------------------

	// Asset path used by UE5 to resolve the GLB and skeleton (e.g. "models/items/psgun.glm")
	Q_strncpyz(dst->modelName, modelFileName, MAX_QPATH);

	// Resolved skin name (NPC variant .skin, or the player's '|'-delimited 3-part macro).
	// May be empty when the entity has no custom skin — UE5 then falls back to the
	// model_default.skin-beside-the-GLM convention.
	Q_strncpyz(dst->skinName, skinName ? skinName : "", sizeof(dst->skinName));

	// Ghoul2 pointer cast to integer — unique per live entity, stable across frames
	dst->instanceId = (uint64_t)(uintptr_t)ent->ghoul2;

	// UE Bridge: is this the local player? cgame stamps RF_BRIDGE_PLAYER on the player's
	// body refEntity in CG_Player; UE reads dst->isPlayer to tag the player actor. Easy to
	// miss this one line — it is the whole point of the RF_BRIDGE_PLAYER plumbing.
	dst->isPlayer = (ent->renderfx & RF_BRIDGE_PLAYER) ? 1 : 0;

	// UE Bridge (pillar_12a): is this entity dead? Stamped in CG_Player when
	// gent->health <= 0 (body refEntity only). Drives UE's exact ragdoll suppression —
	// see the schema comment on SkeletalEntityData::isDead.
	dst->isDead = (ent->renderfx & RF_BRIDGE_DEAD) ? 1 : 0;

	// UE Bridge (pillar_06b): is this entity carrying a key? Stamped in CG_Player when
	// gent->NPC && gent->message (body refEntity only). UE spawns its authored dropped-key
	// prop while this and isDead are both set — see SkeletalEntityData::carriesKey.
	dst->carriesKey = (ent->renderfx & RF_BRIDGE_KEYCARRIER) ? 1 : 0;

	// UE Bridge (pillar_03): is this a destroyed emplaced gun / E-web? Stamped in CG_General's
	// chair block — see SkeletalEntityData::isDestroyed.
	dst->isDestroyed = (ent->renderfx & RF_BRIDGE_DESTROYED) ? 1 : 0;

	// UE Bridge (pillar_04): entity colour modulation for `rgbGen lightingDiffuseEntity`.
	// Already sitting on the refEntity we were handed — cgame fills it in CG_Player from
	// client->renderInfo.customRGBA (the g_char_color_* customization cvars), so nothing
	// new has to be intercepted. UE multiplies BaseColor by this; 255s mean no tint.
	// An all-zero RGB means "never set" far more often than it means "tint this black":
	// customRGBA is defaulted to 0xFF in the NPC stat parse (NPC_stats.cpp) and only
	// overwritten by the g_char_color_* block when a colour was actually chosen, so any
	// entity that misses those paths arrives zeroed. Streaming that verbatim would
	// multiply BaseColor by 0 and render the character SOLID BLACK — severe, and hard to
	// trace back to here. A genuine all-black tint would render an invisible character,
	// which no JKA shader intends, so treating zero as "no tint" costs nothing real.
	const qboolean bHasTint = (ent->shaderRGBA[0] || ent->shaderRGBA[1] || ent->shaderRGBA[2])
		? qtrue : qfalse;
	dst->entityRGBA[0] = bHasTint ? ent->shaderRGBA[0] : 255;
	dst->entityRGBA[1] = bHasTint ? ent->shaderRGBA[1] : 255;
	dst->entityRGBA[2] = bHasTint ? ent->shaderRGBA[2] : 255;
	dst->entityRGBA[3] = bHasTint ? ent->shaderRGBA[3] : 255;

	// UE Bridge (pillar_05 body-FX lane): cloak / force shells / shock state, stamped in CG_Player
	// (CG_BridgeStampBodyFX). Every extra pass CG_AddRefEntityWithPowerups adds carries the same
	// stamp, so the duplicate commits it causes agree on these fields — no dedupe needed.
	dst->forcePowersActive = ent->bridgeForcePowers;
	dst->bodyFXBits        = ent->bridgeBodyFX;
	dst->cloakBlend        = ent->bridgeCloakBlend;
	dst->shockTimeLeft     = ent->bridgeShockTime;
	dst->forcePowerLevels  = (uint32_t)ent->bridgeForceLevels;
	dst->senseKind         = JKA_SENSE_NONE;   // set by a later Sense shell copy, above
	dst->aimDir.x          = ent->bridgeAimDir[0];
	dst->aimDir.y          = ent->bridgeAimDir[1];
	dst->aimDir.z          = ent->bridgeAimDir[2];
	dst->pushDir.x         = ent->bridgePushDir[0];
	dst->pushDir.y         = ent->bridgePushDir[1];
	dst->pushDir.z         = ent->bridgePushDir[2];

	// World transform for actor placement in UE5
	dst->transform = BridgeTransformFromArrays(ent->origin, ent->axis);

	// Bone data --------------------------------------------------------------

	dst->boneCount = boneCount;
	memcpy(dst->bones, bones, sizeof(BridgeBoneData) * boneCount);

	frame->skeletalEntityCount++;

	ri.Printf(PRINT_DEVELOPER,
		"[UE5 Bridge] Ghoul2 committed: '%s' instanceId=0x%llX boneCount=%d\n",
		dst->modelName, (unsigned long long)dst->instanceId, boneCount);
}

// ---------------------------------------------------------------------------
// Bridge_AccumulateSaber
// Appends one saber blade to the current write slot. Called during scene build
// (same phase as Bridge_AccumulateEntity), so g_currentFrame is already valid.
// Thin writer — cgame has already computed the world-space segment in CG_DoSaber.
// ---------------------------------------------------------------------------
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
	float         lengthMax)
{
	if (!g_pBridgeData || !g_currentFrame) return;

	if (g_currentFrame->saberBladeCount >= JKA_MAX_SABER_BLADES)
	{
		Bridge_WarnCapacity(BRIDGE_CAP_SABER, "JKA_MAX_SABER_BLADES", JKA_MAX_SABER_BLADES, NULL);
		return;
	}

	SaberBladeData* dst = &g_currentFrame->saberBlades[g_currentFrame->saberBladeCount];

	dst->ownerInstanceId = ownerInstanceId;
	dst->hiltInstanceId  = hiltInstanceId;
	dst->saberNum        = saberNum;
	dst->bladeNum        = bladeNum;
	dst->colorEnum       = color;
	dst->base            = BridgeVec3FromArray(base);
	dst->dir             = BridgeVec3FromArray(dir);
	dst->length          = length;
	dst->radius          = radius;
	dst->active          = active;
	dst->lengthMax       = lengthMax;
	dst->trailDuration   = trailDuration;

	// saberInfo_t::model is a char* and is NULL for a saber with no sabers.cfg entry
	// ("entry in sabers.cfg, if any"), so guard rather than passing NULL to Q_strncpyz.
	Q_strncpyz(dst->saberModel, saberModel ? saberModel : "", sizeof(dst->saberModel));

	g_currentFrame->saberBladeCount++;
}

// ---------------------------------------------------------------------------
// Bridge_AccumulateProjectile
// Appends one in-flight projectile to the current write slot. Called during
// scene build (same phase as Bridge_AccumulateEntity / Bridge_AccumulateSaber),
// so g_currentFrame is already valid. Thin writer — cgame has already computed
// the world-space origin/dir in CG_Missile.
// ---------------------------------------------------------------------------
void Bridge_AccumulateProjectile(
	int           entityNum,
	int           weapon,
	int           altFire,
	const float   origin[3],
	const float   dir[3])
{
	if (!g_pBridgeData || !g_currentFrame) return;

	if (g_currentFrame->projectileCount >= JKA_MAX_PROJECTILES)
	{
		Bridge_WarnCapacity(BRIDGE_CAP_PROJECTILE, "JKA_MAX_PROJECTILES", JKA_MAX_PROJECTILES, NULL);
		return;
	}

	ProjectileData* dst = &g_currentFrame->projectiles[g_currentFrame->projectileCount];

	dst->entityNum = entityNum;
	dst->weapon    = weapon;
	dst->altFire   = altFire;
	dst->origin    = BridgeVec3FromArray(origin);
	dst->dir       = BridgeVec3FromArray(dir);

	g_currentFrame->projectileCount++;
}

// ---------------------------------------------------------------------------
// Bridge_AccumulateEntityCosmetic
// Appends one persistent per-entity cosmetic to the current write slot (pillar 07b
// — trip-mine laser/LED). Called during scene build, same phase as the saber and
// projectile writers, so g_currentFrame is already valid. Thin writer — cgame has
// already computed both world points at the draw site.
// ---------------------------------------------------------------------------
void Bridge_AccumulateEntityCosmetic(
	uint64_t      ownerInstanceId,
	int           type,
	const float   start[3],
	const float   end[3])
{
	if (!g_pBridgeData || !g_currentFrame) return;

	if (g_currentFrame->entityCosmeticCount >= JKA_MAX_ENTITY_COSMETICS)
	{
		Bridge_WarnCapacity(BRIDGE_CAP_COSMETIC, "JKA_MAX_ENTITY_COSMETICS", JKA_MAX_ENTITY_COSMETICS, NULL);
		return;
	}

	EntityCosmeticData* dst = &g_currentFrame->entityCosmetics[g_currentFrame->entityCosmeticCount];

	dst->ownerInstanceId = ownerInstanceId;
	dst->type            = type;
	dst->start           = BridgeVec3FromArray(start);
	dst->end             = BridgeVec3FromArray(end);

	g_currentFrame->entityCosmeticCount++;
}

// ---------------------------------------------------------------------------
// Bridge_WritePlayerStatus
// Stores the local player's HUD state into the current write slot (pillar 02 —
// HUD lane). Called once per frame from cgame's CG_DrawActiveFrame, inside the
// same Bridge_BeginFrame -> Bridge_WriteFrame window as every other writer, so
// g_currentFrame is already valid.
//
// "Write", not "Accumulate": there is exactly ONE local player, so this
// OVERWRITES a single fixed slot rather than appending to a counted array.
// There is no count to bump and no overflow to guard.
//
// Takes flat ints and assembles the struct here, rather than accepting a
// PlayerStatusData* from cgame: unreal_bridge_shared.h is renderer-private, and
// mirroring a struct layout across the module boundary would fail as silent memory
// corruption rather than a wrong number. See the tr_public.h entry.
//
// The caller has already resolved everything JKA-specific (the ammo index lookup,
// the viewEntity choice) — the renderer has no business knowing JKA's weapon table.
// ---------------------------------------------------------------------------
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
	int inCinematic)
{
	if (!g_pBridgeData || !g_currentFrame) return;

	PlayerStatusData* dst = &g_currentFrame->playerStatus;

	dst->health             = health;
	dst->armor              = armor;
	dst->maxHealth          = maxHealth;
	dst->forcePower         = forcePower;
	dst->forcePowerMax      = forcePowerMax;
	dst->forcePowersKnown   = forcePowersKnown;
	dst->ammo               = ammo;
	dst->maxAmmo            = maxAmmo;
	dst->weapon             = weapon;
	dst->saberStyle         = saberStyle;
	dst->selectedForcePower = selectedForcePower;
	dst->zoomMode           = zoomMode;
	dst->canUse             = canUse;
	dst->viewMode           = viewMode;
	dst->inCinematic        = inCinematic;

	// Set here rather than trusting the caller: reaching this function IS the
	// proof that a live ps was sampled, and Bridge_BeginFrame's zero is the only
	// other author of this field. Nothing can produce a valid == 1 frame by
	// accident.
	g_currentFrame->playerStatus.valid = 1;
}

// ---------------------------------------------------------------------------
// Bridge_WritePlayerOrigin
// The local player's ps.origin, for UE's player trigger proxy. Called right after
// Bridge_WritePlayerStatus from the same cgame block, so it rides the same frame and the
// same valid flag. Deliberately does NOT set valid itself: the status call is the one
// place that asserts "a live ps was sampled".
// ---------------------------------------------------------------------------
void Bridge_WritePlayerOrigin(const float origin[3])
{
	if (!g_pBridgeData || !g_currentFrame || !origin) return;

	g_currentFrame->playerStatus.origin = BridgeVec3FromArray(origin);
}

// ---------------------------------------------------------------------------
// Bridge_WritePlayerForce
// The local player's active force powers and packed levels, for UE's screen effects.
// Own call because the player-status syscall is already at the 15-argument limit.
// Same cgame block and slot as Bridge_WritePlayerStatus; does not set valid.
// ---------------------------------------------------------------------------
void Bridge_WritePlayerForce(int forcePowersActive, int forcePowerLevels, int bodyFXBits)
{
	if (!g_pBridgeData || !g_currentFrame) return;

	g_currentFrame->playerStatus.forcePowersActive = forcePowersActive;
	g_currentFrame->playerStatus.forcePowerLevels  = (uint32_t)forcePowerLevels;
	g_currentFrame->playerStatus.bodyFXBits        = bodyFXBits;
}

// ---------------------------------------------------------------------------
// Bridge_WritePlayerInventory
// Weapon bitfields + lock for UE's weapon wheel (pillar_14a). Same cgame block and slot as
// Bridge_WritePlayerStatus; does not set valid.
// ---------------------------------------------------------------------------
void Bridge_WritePlayerInventory(int weaponsOwned, int weaponsSelectable, int weaponLocked)
{
	if (!g_pBridgeData || !g_currentFrame) return;

	PlayerStatusData* dst = &g_currentFrame->playerStatus;
	dst->weaponsOwned      = weaponsOwned;
	dst->weaponsSelectable = weaponsSelectable;
	dst->weaponLocked      = weaponLocked ? 1 : 0;
}

// ---------------------------------------------------------------------------
// Bridge_WritePlayerAmmo
// Ammo left per weapon for UE's weapon wheel (pillar_14a). Same cgame block and slot as
// Bridge_WritePlayerStatus; does not set valid. Entries past count stay -1.
// ---------------------------------------------------------------------------
void Bridge_WritePlayerAmmo(const int* ammoPercent, int count)
{
	if (!g_pBridgeData || !g_currentFrame) return;

	PlayerStatusData* dst = &g_currentFrame->playerStatus;
	for (int i = 0; i < JKA_WHEEL_WEAPONS; i++)
	{
		dst->weaponAmmoPercent[i] = (ammoPercent && i < count) ? ammoPercent[i] : -1;
	}
}

// ---------------------------------------------------------------------------
// Bridge_WriteViewState
// The local player's view state for UE's camera (pillar 10). Same cgame block and slot as
// Bridge_WritePlayerStatus; does not set valid. Also carries the weapon charge (pillar 07b).
// ---------------------------------------------------------------------------
void Bridge_WriteViewState(int thirdPerson, int weaponChargeMs)
{
	if (!g_pBridgeData || !g_currentFrame) return;

	g_currentFrame->playerStatus.thirdPerson    = thirdPerson ? 1 : 0;
	g_currentFrame->playerStatus.weaponChargeMs = weaponChargeMs < 0 ? -1 : weaponChargeMs;
}

// ---------------------------------------------------------------------------
// Bridge_WriteCrosshair / Bridge_WriteHUDText (HUD pass 2)
// Same cgame block, same slot as Bridge_WritePlayerStatus. Persistent state, re-described
// every frame; Bridge_BeginFrame's memset is the "nothing to show" default.
// ---------------------------------------------------------------------------
void Bridge_WriteCrosshair(const float point[3], int target, int rgb, int visible)
{
	if (!g_pBridgeData || !g_currentFrame) return;

	PlayerStatusData* dst = &g_currentFrame->playerStatus;
	dst->crosshairPoint   = point ? BridgeVec3FromArray(point) : BridgeVec3FromArray(vec3_origin);
	dst->crosshairTarget  = target;
	dst->crosshairRGB     = rgb;
	dst->crosshairVisible = (visible && point) ? 1 : 0;
}

void Bridge_WriteHUDText(int centerPrintTime, const char* centerPrint, int objectiveUpdated)
{
	if (!g_pBridgeData || !g_currentFrame) return;

	PlayerStatusData* dst = &g_currentFrame->playerStatus;
	dst->centerPrintTime  = centerPrint ? centerPrintTime : 0;
	Q_strncpyz(dst->centerPrint, centerPrint ? centerPrint : "", sizeof(dst->centerPrint));
	dst->objectiveUpdated = objectiveUpdated ? 1 : 0;
}

// ---------------------------------------------------------------------------
// Event ring writers
//
// Every writer below shares one discipline:
//   1. Bridge_BeginEvent hands out the next slot ZEROED. Ring slots are reused, so
//      starting from zero is what keeps a stale identity, targetName or hit point
//      from an earlier event leaking into this one — and every field a type does not
//      use reads 0, as the schema promises (see the JKAEventData table).
//   2. The writer fills only the fields its type uses.
//   3. Bridge_PublishEvent release-fences, THEN bumps writeSeq, so UE (which reads
//      writeSeq first) can never see a bumped sequence before the slot data.
//
// These write to g_pBridgeData->events, NOT g_currentFrame — events are decoupled from
// the per-frame double buffer so they survive frames UE skips. writeSeq is monotonic
// and is never reset in Bridge_BeginFrame.
// ---------------------------------------------------------------------------
static JKAEventData* Bridge_BeginEvent(int type)
{
	JKAEventRing* ring = &g_pBridgeData->events;
	JKAEventData* dst  = &ring->slots[ring->writeSeq % JKA_MAX_EVENTS];

	memset(dst, 0, sizeof(*dst));
	dst->type = type;
	return dst;
}

static void Bridge_PublishEvent()
{
	JKAEventRing* ring = &g_pBridgeData->events;

	std::atomic_thread_fence(std::memory_order_release);
	ring->writeSeq = ring->writeSeq + 1;
}

// ---------------------------------------------------------------------------
// Bridge_AccumulateEvent
// The plain cgame event: type + weapon/altFire key + origin/dir. No identity.
// ---------------------------------------------------------------------------
void Bridge_AccumulateEvent(
	int           type,
	int           weapon,
	int           altFire,
	const float   origin[3],
	const float   dir[3])
{
	if (!g_pBridgeData) return;

	JKAEventData* dst = Bridge_BeginEvent(type);
	dst->weapon  = weapon;
	dst->altFire = altFire;
	dst->origin  = BridgeVec3FromArray(origin);
	dst->dir     = BridgeVec3FromArray(dir);

	Bridge_PublishEvent();
}

// ---------------------------------------------------------------------------
// Bridge_AccumulateEntityEvent
// An event that also names the entity it is ABOUT (IMPACT_PLAYER). instanceId is the
// ghoul2 cast, matching SkeletalEntityData::instanceId, so UE resolves it to the actor
// it already draws for that entity.
//
// hitSurfaceIndex is the GLM surface of JKA's per-poly Ghoul2 hit, or -1 when the
// trace produced no record. Only a real index raises hasHitSurface — 0 is a valid
// surface, so the flag (not the index) is what tells UE origin/dir carry the hit.
// ---------------------------------------------------------------------------
void Bridge_AccumulateEntityEvent(
	int           type,
	int           weapon,
	int           altFire,
	const float   origin[3],
	const float   dir[3],
	uint64_t      instanceId,
	int           hitSurfaceIndex)
{
	if (!g_pBridgeData) return;

	JKAEventData* dst = Bridge_BeginEvent(type);
	dst->weapon     = weapon;
	dst->altFire    = altFire;
	dst->origin     = BridgeVec3FromArray(origin);
	dst->dir        = BridgeVec3FromArray(dir);
	dst->instanceId = instanceId;

	// MUZZLE_FLASH has no hit surface: the slot carries the first-person flag instead.
	if (type == EVENT_MUZZLE_FLASH)
	{
		dst->state = hitSurfaceIndex;
	}
	else if (hitSurfaceIndex >= 0)
	{
		dst->hitSurfaceIndex = hitSurfaceIndex;
		dst->hasHitSurface   = 1;
	}

	Bridge_PublishEvent();
}

// ---------------------------------------------------------------------------
// Bridge_AccumulateDeathEvent
// CHARACTER_DEATH: the means of death rides `weapon` (MOD_*) and the hit location
// rides `altFire` (HL_*), plus the dying entity, the attacker and the impulse.
// ---------------------------------------------------------------------------
void Bridge_AccumulateDeathEvent(
	int           type,
	int           mod,
	int           hitLoc,
	const float   origin[3],
	const float   dir[3],
	uint64_t      instanceId,
	uint64_t      attackerInstanceId,
	float         magnitude)
{
	if (!g_pBridgeData) return;

	JKAEventData* dst = Bridge_BeginEvent(type);
	dst->weapon             = mod;
	dst->altFire            = hitLoc;
	dst->origin             = BridgeVec3FromArray(origin);
	dst->dir                = BridgeVec3FromArray(dir);
	dst->instanceId         = instanceId;
	dst->attackerInstanceId = attackerInstanceId;
	dst->magnitude          = magnitude;

	Bridge_PublishEvent();
}


/*
=====================
Bridge_AccumulateActivation

"A named group of entities was switched" — from the GAME module's G_UseTargets2.
See rd_ue5_bridge.h for the route. Stamps its own type.
=====================
*/
void Bridge_AccumulateActivation(
	const char*   targetName,
	int           state,
	const float   origin[3])
{
	if (!g_pBridgeData) return;

	JKAEventData* dst = Bridge_BeginEvent(EVENT_ACTIVATION);
	dst->origin = BridgeVec3FromArray(origin ? origin : vec3_origin);
	dst->state  = state;
	// targetname is optional on a JKA entity, and Q_strncpyz has no NULL tolerance.
	Q_strncpyz(dst->targetName, targetName ? targetName : "", sizeof(dst->targetName));

	Bridge_PublishEvent();
}


/*
=====================
Bridge_AccumulateBreakable

One "this breakable broke" event, from the GAME module's die functions. See
rd_ue5_bridge.h for the route and the field reuse.
=====================
*/
void Bridge_AccumulateBreakable(
	int           modelIndex,
	int           material,
	int           mod,
	const float   origin[3],
	const float   dir[3],
	int           hasHitPoint,
	const float   hitPoint[3])
{
	// Breaks are rare, so log every one.
	OutputDebugString(va("[BridgeBreakableDiag] model=*%d material=%d mod=%d origin=(%.0f %.0f %.0f) dir=(%.2f %.2f %.2f) hit=%s(%.0f %.0f %.0f) ringOK=%d\n",
		modelIndex, material, mod,
		origin ? origin[0] : 0.0f, origin ? origin[1] : 0.0f, origin ? origin[2] : 0.0f,
		dir ? dir[0] : 0.0f, dir ? dir[1] : 0.0f, dir ? dir[2] : 0.0f,
		(hasHitPoint && hitPoint) ? "yes" : "no",
		hitPoint ? hitPoint[0] : 0.0f, hitPoint ? hitPoint[1] : 0.0f, hitPoint ? hitPoint[2] : 0.0f,
		(g_pBridgeData != NULL) ? 1 : 0));

	if (!g_pBridgeData) return;

	JKAEventData* dst = Bridge_BeginEvent(EVENT_BREAKABLE_BREAK);
	dst->weapon  = modelIndex;   // inline model index; -1 = MD3 prop
	dst->altFire = material;     // material_t
	dst->state   = mod;          // means of death (MOD_*)
	dst->origin  = BridgeVec3FromArray(origin ? origin : vec3_origin);
	dst->dir     = BridgeVec3FromArray(dir ? dir : vec3_origin);

	// The killing blow's world point, when it came through G_Damage.
	if (hasHitPoint && hitPoint)
	{
		dst->hitPoint    = BridgeVec3FromArray(hitPoint);
		dst->hasHitPoint = 1;
	}

	Bridge_PublishEvent();
}


/*
=====================
Bridge_AccumulateBoltDeflect

"A bolt met a saber blade" — from the GAME module. weapon/altFire are the BOLT's (the
recipe key), dir its incoming direction, instanceId the deflecting character.
=====================
*/
void Bridge_AccumulateBoltDeflect(
	int           weapon,
	int           altFire,
	const float   origin[3],
	const float   dir[3],
	uint64_t      deflectorInstanceId,
	int           reflected)
{
	if (!g_pBridgeData) return;

	JKAEventData* dst = Bridge_BeginEvent(EVENT_BOLT_DEFLECT);
	dst->weapon     = weapon;
	dst->altFire    = altFire;
	dst->origin     = BridgeVec3FromArray(origin ? origin : vec3_origin);
	dst->dir        = BridgeVec3FromArray(dir ? dir : vec3_origin);
	dst->instanceId = deflectorInstanceId;
	dst->state      = reflected ? 1 : 0;

	Bridge_PublishEvent();
}


/*
=====================
Bridge_AccumulateLevelEnd

"The level is over" — from the GAME module. See rd_ue5_bridge.h.
=====================
*/
void Bridge_AccumulateLevelEnd(const char* target)
{
	OutputDebugString(va("[BridgeLevelEndDiag] target='%s' ringOK=%d\n",
		target ? target : "<null>", (g_pBridgeData != NULL) ? 1 : 0));

	if (!g_pBridgeData) return;

	JKAEventData* dst = Bridge_BeginEvent(EVENT_LEVEL_END);
	Q_strncpyz(dst->targetName, target ? target : "", sizeof(dst->targetName));

	Bridge_PublishEvent();
}

// ---------------------------------------------------------------------------
// Input lane — the REVERSE direction (UE5 -> OpenJK)
// ---------------------------------------------------------------------------
// See rd_ue5_bridge.h for the ownership split. Short version: this function owns the
// shared memory and the measurement; it does NOT own the engine's event queue, so each
// translated event goes back out through ri.BridgeQueueInputEvent.

// Our read bookmark into the input ring. NOT in shared memory — same discipline as UE's
// readSeq bookmark on the event ring. -1 = not yet initialised.
static long long s_inputReadSeq = -1;

// Our read bookmark into the shell command ring — same discipline and same -1
// sentinel as s_inputReadSeq above, and separate because the two rings advance
// independently.
static long long s_shellReadSeq = -1;

// captureQpc of the newest input consumed by the most recent drain; 0 = none.
// Copied into the frame by Bridge_WriteFrame so UE can close the latency loop.
static long long s_newestConsumedInputQpc = 0;

// --- Latency statistics (diagnostic only) ---------------------------------
// Distribution, not just a mean: for aim, JITTER is more perceptible than magnitude.
// A steady 8 ms feels better than a 4 ms mean with 40 ms spikes.
#define BRIDGE_INPUT_NUM_BUCKETS 8
static long long s_inputStatCount   = 0;
static double    s_inputStatSumMs   = 0.0;
static double    s_inputStatMinMs   = 0.0;
static double    s_inputStatMaxMs   = 0.0;
static long long s_inputStatBuckets[BRIDGE_INPUT_NUM_BUCKETS];  // <1,<2,<4,<8,<16,<33,<66,>=66 ms
static long long s_inputStatOverruns = 0;

// Bucket upper bounds in ms; the final bucket is the overflow.
static const double s_inputBucketBoundsMs[BRIDGE_INPUT_NUM_BUCKETS] = {
	1.0, 2.0, 4.0, 8.0, 16.0, 33.0, 66.0, 0.0 /* >= 66 */
};

static double Bridge_QpcTicksToMs(long long ticks) {
	static LARGE_INTEGER freq = { 0 };
	if (freq.QuadPart == 0) {
		QueryPerformanceFrequency(&freq);
		if (freq.QuadPart == 0) return 0.0;
	}
	return (double)ticks * 1000.0 / (double)freq.QuadPart;
}

static void Bridge_RecordInputLatency(double ms) {
	if (s_inputStatCount == 0 || ms < s_inputStatMinMs) s_inputStatMinMs = ms;
	if (s_inputStatCount == 0 || ms > s_inputStatMaxMs) s_inputStatMaxMs = ms;
	s_inputStatCount++;
	s_inputStatSumMs += ms;

	for (int i = 0; i < BRIDGE_INPUT_NUM_BUCKETS; i++) {
		if (i == BRIDGE_INPUT_NUM_BUCKETS - 1 || ms < s_inputBucketBoundsMs[i]) {
			s_inputStatBuckets[i]++;
			break;
		}
	}
}

/*
=====================
Bridge_DrainInput

Called once per frame from IN_Frame (via re.BridgeDrainInput), immediately after
IN_ProcessEvents — so forwarded events enter the engine's queue at the same point in
the frame as SDL's own, and interleave identically to native input.

THE ONE HARD RULE: drain FULLY. Every event in (readSeq, writeSeq] goes out this call.
A partial drain accumulates, which reads as input latency that GROWS OVER TIME — the
single most likely way this lane fails, and exactly what the stats below will show.
=====================
*/
void Bridge_DrainInput() {

	if (!g_pBridgeData) return;

	JKAInputRing* ring = &g_pBridgeData->input;

	// Snapshot writeSeq once (our signal), then acquire-fence so the slot data written
	// before UE's release-fence is guaranteed visible. Mirror of UE's event-ring drain.
	const long long writeSeq = ring->writeSeq;
	std::atomic_thread_fence(std::memory_order_acquire);

	// First drain of the session: adopt the ring's current position rather than starting
	// at 0. The named mapping outlives a UE PIE stop/start, so a fresh OpenJK attaching to
	// a ring with a high writeSeq must NOT replay its whole history as a burst of input.
	if (s_inputReadSeq < 0) {
		s_inputReadSeq = writeSeq;
		return;
	}

	// Overrun guard — same shape as the event ring's. If we fell more than the ring depth
	// behind, the oldest slots have already been overwritten; skip forward rather than
	// read torn data. Should never fire at one drain per frame; if it does, that IS the
	// finding (UE is producing faster than JKA is consuming).
	if (writeSeq - s_inputReadSeq > JKA_MAX_INPUT_EVENTS) {
		const long long dropped = (writeSeq - s_inputReadSeq) - JKA_MAX_INPUT_EVENTS;
		s_inputStatOverruns += dropped;
		ri.Printf(PRINT_WARNING, "[UE5 Bridge] input ring overrun — dropped %lld events\n", dropped);
		s_inputReadSeq = writeSeq - JKA_MAX_INPUT_EVENTS;
	}

	if (s_inputReadSeq == writeSeq) return;   // nothing pending

	LARGE_INTEGER nowQpc;
	QueryPerformanceCounter(&nowQpc);

	for (long long seq = s_inputReadSeq; seq < writeSeq; seq++) {

		const JKAInputEvent* src = &ring->slots[seq % JKA_MAX_INPUT_EVENTS];

		// Measure BEFORE handing off. Sys_QueEvent coalesces sequential SE_MOUSE events
		// and keeps only the latest evTime, so the engine's own timestamps cannot carry
		// this — see the captureQpc comment in unreal_bridge_shared.h.
		if (src->captureQpc > 0) {
			Bridge_RecordInputLatency(Bridge_QpcTicksToMs(nowQpc.QuadPart - src->captureQpc));
			if (src->captureQpc > s_newestConsumedInputQpc) {
				s_newestConsumedInputQpc = src->captureQpc;
			}
		}

		// Hand off to the engine. No interpretation here — JKA's binding layer downstream
		// does everything, exactly as if SDL had posted the event.
		ri.BridgeQueueInputEvent(src->type, src->value, src->value2);
	}

	s_inputReadSeq = writeSeq;
}

/*
=====================
Bridge_DrainShell

Pillar 02 shell lane — the SECOND reverse ring. Console commands and cvar writes UE
sent so it can drive JKA's meta-game (map / save / load / pause) with JKA's own menu
system never rendered and never needed.

Structurally identical to Bridge_DrainInput above, minus the latency instrumentation:
this ring carries a handful of entries per MENU INTERACTION, not hundreds per second,
so per-entry timing would measure nothing worth knowing. Deliberately kept as its own
function rather than generalised with the input drain — the two share a SHAPE, not a
purpose, and merging them would put a payload switch in the middle of the hot path.

WARNING: ORDER IS LOAD-BEARING HERE and the failure is silent. Cvars must reach the
game before the `map` that consumes them at spawn. Drain strictly in sequence; never
batch, reorder or coalesce.
=====================
*/
void Bridge_DrainShell() {

	if (!g_pBridgeData) return;

	JKAShellCommandRing* ring = &g_pBridgeData->shell;

	// Snapshot writeSeq once, then acquire-fence so slot data written before UE's
	// release-fence is guaranteed visible. Mirror of the input drain.
	const long long writeSeq = ring->writeSeq;
	std::atomic_thread_fence(std::memory_order_acquire);

	// First drain of the session: adopt the ring's current position rather than
	// starting at 0. The named mapping outlives a UE PIE stop/start, so a fresh OpenJK
	// attaching to a ring with a high writeSeq must NOT replay its history — which
	// here would mean re-running every map change and save the last session issued.
	if (s_shellReadSeq < 0) {
		s_shellReadSeq = writeSeq;

		// From here on, anything UE pushes will be drained. UE waits for this before
		// sending commands it cannot lose (JKABridgeData::shellReady).
		g_pBridgeData->shellReady = 1;
		return;
	}

	// Overrun guard. Unlike the input ring's — where a dropped event is one lost
	// keystroke — a dropped entry here is a lost map change or an unwritten cvar, so
	// this warns unconditionally. If it ever fires, the ring is too shallow for the
	// burst that caused it.
	if (writeSeq - s_shellReadSeq > JKA_MAX_SHELL_COMMANDS) {
		const long long dropped = (writeSeq - s_shellReadSeq) - JKA_MAX_SHELL_COMMANDS;
		ri.Printf(PRINT_WARNING, "[UE5 Bridge] shell ring overrun - DROPPED %lld commands\n", dropped);
		s_shellReadSeq = writeSeq - JKA_MAX_SHELL_COMMANDS;
	}

	if (s_shellReadSeq == writeSeq) return;   // nothing pending

	for (long long seq = s_shellReadSeq; seq < writeSeq; seq++) {

		const JKAShellCommand* src = &ring->slots[seq % JKA_MAX_SHELL_COMMANDS];

		// Copy and force-terminate before anything downstream treats these as C
		// strings. Same reasoning as the input drain's keynum bounds check: our own
		// writers are trustworthy, another process's are not, and the cost is two
		// stores.
		char name[JKA_MAX_SHELL_CMD_NAME];
		char value[JKA_MAX_SHELL_CMD_VALUE];
		memcpy(name, src->name, sizeof(name));
		memcpy(value, src->value, sizeof(value));
		name[sizeof(name) - 1] = 0;
		value[sizeof(value) - 1] = 0;

		if (name[0] == 0) continue;   // empty slot - nothing to do

		// No interpretation here. What a shell command is ALLOWED to do is one
		// engine-side decision, made in CL_BridgeExecuteCommand.
		ri.BridgeExecuteCommand(src->type, name, value);
	}

	s_shellReadSeq = writeSeq;
}

/*
=====================
Bridge_PrintInputStats

Console: bridgeinput_stats. Diagnostic surface for the latency question this lane was
built to answer.
=====================
*/
void Bridge_PrintInputStats() {

	if (s_inputStatCount == 0) {
		ri.Printf(PRINT_ALL, "[UE5 Bridge] input: no events measured yet"
			" (is in_bridgeInput set, and is UE focused?)\n");
		return;
	}

	LARGE_INTEGER freq;
	QueryPerformanceFrequency(&freq);

	ri.Printf(PRINT_ALL, "[UE5 Bridge] UE-capture -> JKA-consumption latency\n");
	ri.Printf(PRINT_ALL, "  samples %lld   min %.2f ms   mean %.2f ms   max %.2f ms\n",
		s_inputStatCount,
		s_inputStatMinMs,
		s_inputStatSumMs / (double)s_inputStatCount,
		s_inputStatMaxMs);

	static const char* labels[BRIDGE_INPUT_NUM_BUCKETS] = {
		"  <1ms", "  <2ms", "  <4ms", "  <8ms", " <16ms", " <33ms", " <66ms", ">=66ms"
	};
	for (int i = 0; i < BRIDGE_INPUT_NUM_BUCKETS; i++) {
		ri.Printf(PRINT_ALL, "  %s : %lld (%.1f%%)\n", labels[i], s_inputStatBuckets[i],
			100.0 * (double)s_inputStatBuckets[i] / (double)s_inputStatCount);
	}

	if (s_inputStatOverruns > 0) {
		ri.Printf(PRINT_WARNING, "  RING OVERRUNS: %lld events dropped —"
			" the drain is not keeping up.\n", s_inputStatOverruns);
	}

	// Sanity check on the cross-process clock assumption: UE stamps raw QPC ticks and
	// divides by ITS frequency, we divide by ours. Same machine, so these must agree.
	ri.Printf(PRINT_ALL, "  (QPC frequency this process: %lld Hz)\n", (long long)freq.QuadPart);
}

void Bridge_ResetInputStats() {
	s_inputStatCount    = 0;
	s_inputStatSumMs    = 0.0;
	s_inputStatMinMs    = 0.0;
	s_inputStatMaxMs    = 0.0;
	s_inputStatOverruns = 0;
	for (int i = 0; i < BRIDGE_INPUT_NUM_BUCKETS; i++) s_inputStatBuckets[i] = 0;
	ri.Printf(PRINT_ALL, "[UE5 Bridge] input latency stats reset.\n");
}

static CameraData WriteCamera(const float origin[3], const float axis[3][3],
                              float fovX, float fovY) {

	CameraData cam;

	cam.transform = BridgeTransformFromArrays(origin, axis);

	// Stream JKA's view frustum so UE can match its projection (Pillar 10 Phase 1).
	cam.fovX = fovX;
	cam.fovY = fovY;

	return cam;
}


// ---------------------------------------------------------------------------
// Bridge_WriteFrame
// Called once per real frame from RE_RenderScene (after the portal guard).
// Writes camera data, then flips the double buffer so UE5 sees a complete frame.
// ---------------------------------------------------------------------------
void Bridge_WriteFrame(const refdef_t* fd) {

	if (!g_pBridgeData) return;

	// Camera information isn't passed to the renderer until the very end
	// so it must be written to the bridge here.
	g_currentFrame->JKACameraData = WriteCamera(fd->vieworg, fd->viewaxis, fd->fov_x, fd->fov_y);

	// --- Instrumentation ------------------------------------------------------
	// Monotonic across the session. UE compares against its last consumed value to
	// detect frames it re-read because OpenJK had not republished.
	static long long s_frameCounter = 0;
	g_currentFrame->frameCounter = ++s_frameCounter;

	// Timestamp of the poses in this frame (cg.time) — UE's interpolation clock.
	g_currentFrame->frameTimeMs = fd->time;

	// JKA's timescale (Force Speed slow motion) — UE matches it with world time dilation.
	static cvar_t* s_timescale = ri.Cvar_Get( "timescale", "1", 0 );
	g_currentFrame->timescale = s_timescale ? s_timescale->value : 1.0f;

	// Newest input consumed by the drain(s) that fed this frame. UE logs (now - this)
	// to get input -> UE-has-the-resulting-world-state. Cleared after publishing so a
	// frame that consumed no input reports 0 rather than repeating a stale stamp.
	g_currentFrame->newestConsumedInputQpc = s_newestConsumedInputQpc;
	s_newestConsumedInputQpc = 0;

	// Commit: publish the slot we just finished writing.
	//
	// Ordering is load-bearing and the three steps are not interchangeable:
	//
	//   1. Release fence — everything written above must be visible to the reader
	//      before anything below announces it. Same publish-after-fill discipline the
	//      event ring uses.
	//   2. Bump publishSeq BEFORE flipping writeIndex. The hazard this guards is
	//      Bridge_BeginFrame re-targeting the slot UE is copying, and that can only
	//      happen after the flip — so bumping first guarantees any reader whose copy
	//      could be disturbed observes the change. Bumping after the flip would leave
	//      a window where the slot is already being rebuilt but the seq still reads
	//      clean, which is the entire bug this is here to close.
	//   3. Flip writeIndex last, as before.
	std::atomic_thread_fence(std::memory_order_release);

	g_pBridgeData->publishSeq++;
	g_pBridgeData->writeIndex = g_writeSlot;
}
