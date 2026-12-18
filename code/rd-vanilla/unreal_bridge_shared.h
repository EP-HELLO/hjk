/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Jedi Knight Luminous contributors
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy of this software and
 * associated documentation files (the "Software"), to deal in the Software without restriction,
 * including without limitation the rights to use, copy, modify, merge, publish, distribute,
 * sublicense, and/or sell copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all copies or
 * substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT
 * NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND
 * NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM,
 * DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT
 * OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 *
 * ===========================================================================================
 *
 * unreal_bridge_shared.h — the JKA <-> UE shared-memory contract (CANONICAL COPY)
 *
 * Edit THIS copy only (OpenJK code/rd-vanilla/). The SP renderer target's CMake POST_BUILD step
 * runs sync_bridge_header.ps1 (beside this file), which overwrites the UE plugin's copy at
 *   Plugins/unrealJKBridge/Source/unrealJKBridge/Public/unreal_bridge_shared.h
 * and marks it read-only. Build OpenJK first, then UE.
 *
 * ===========================================================================================
 * CONTENTS
 *   1. Constants            mapping name, schema version, capacities
 *   2. Shared value types   BridgeVec3, BridgeTransform, helpers
 *   3. Shared vocabularies  Force Sense kinds, packed force levels
 *   4. Frame lane           world entities, characters, effects, camera, HUD, JKAFrameData
 *   5. Event ring           one-shot events (OpenJK -> UE)
 *   6. Save ring            saves written (OpenJK -> UE)
 *   7. Input ring           keys / chars / mouse (UE -> OpenJK)
 *   8. Shell command ring   console commands / cvar writes (UE -> OpenJK)
 *   9. Shared memory root   JKABridgeHeader, JKABridgeData
 *  10. Layout checks
 *
 * ===========================================================================================
 * CONVENTIONS
 *
 * SCHEMA VERSION. Bump JKA_BRIDGE_SCHEMA_VERSION on ANY change to a struct, a capacity or an
 * enum value. UE refuses to attach when the version or sizeof(JKABridgeData) disagrees, so a
 * one-sided rebuild fails loudly instead of reading shifted fields.
 *
 * MIRRORED VALUES — NEVER RENUMBER. Only rd-vanilla and the UE plugin include this file. The
 * other OpenJK modules cannot (module boundary) and hand-copy values instead, with no compile-
 * time check:
 *   cgame/cg_local.h   JKAEventType, JKACosmeticType, JKABodyFXBit + bodyFX packing,
 *                      JKASenseKind, JKA_FORCE_LEVEL_BITS
 *   cgame/cg_view.cpp  JKA_WHEEL_WEAPONS
 *   game/g_main.cpp    JKA_MAX_INLINE_MODELS
 *   client/cl_main.cpp JKAInputEventType, JKAShellCmdType
 * Changing any of these here means changing the mirror too.
 *
 * COORDINATES are raw JKA world space and units. UE converts.
 *
 * instanceId / ownerInstanceId is the entity's ghoul2 pointer cast to uint64. It is the same
 * value on every lane, so a blade, cosmetic or event pairs with its SkeletalEntityData.
 *
 * RAW STATE, NOT LOOKS. The bridge carries what UE cannot know (what exists, where, in what
 * state). Colours, sizes, intensities and effect choice are UE-side style tables.
 *
 * RE-DESCRIBED STATE vs EVENTS. Anything that is a CONDITION (a door unlocked, a key carried,
 * a breakable destroyed) is re-stated every frame on the frame lane, never sent as an event.
 * JKA's savegame serialises the whole gentity_t, so after a save load, map change or bridge
 * reconnect, re-described state is already correct; an event-driven UE accumulator would
 * disagree with JKA. The event ring is only for OCCURRENCES that must fire exactly once.
 *
 * WHO WRITES. OpenJK writes everything except the input and shell rings, which only UE
 * writes. UE keeps to this by discipline: the mapping is opened read/write so those rings
 * can be filled at all.
 *
 * RINGS. Every ring is publish-after-fill: the producer fills slots[writeSeq % N], issues a
 * release fence, then bumps the monotonic writeSeq. The consumer keeps its own read bookmark
 * (never stored here) and processes (readSeq, writeSeq].
 * ===========================================================================================
 */

#pragma once

#include <stdint.h>
#include <stddef.h>


// ===========================================================================================
// 1. Constants
// ===========================================================================================

#define JKA_BRIDGE_NAME            "Local\\JKA_Bridge"   // named file mapping both sides open
#define JKA_BRIDGE_MAGIC           0x4A4B4252u          // 'JKBR' — JKABridgeHeader::magic
#define JKA_BRIDGE_SCHEMA_VERSION  4                  // bump on any layout or enum change

// Frame-lane capacities. Overflowing entries are dropped with a warning in the OpenJK log.
#define JKA_MAX_INLINE_MODELS      512   // MIRRORED in game/g_main.cpp
#define JKA_MAX_MESH_ENTITIES      128
#define JKA_MAX_SKELETAL_ENTITIES  128
#define JKA_MAX_BONES_PER_ENTITY   72
#define JKA_MAX_SABER_BLADES       64    // player + several dueling NPCs x blades
#define JKA_MAX_PROJECTILES        128   // in-flight bolts in a firefight
#define JKA_MAX_ENTITY_COSMETICS   64    // trip-mine lasers/LEDs; WP_RemoveOldTraps caps live mines at 10

// Ring depths.
#define JKA_MAX_EVENTS             256
#define JKA_MAX_SAVE_EVENTS        8     // worst real burst is 2 per server frame (level entry: auto + auto_<map>)
#define JKA_MAX_INPUT_EVENTS       256
#define JKA_MAX_SHELL_COMMANDS     32    // largest burst is the ~15-command New Game commit

// String sizes.
#define JKA_MAX_MODEL_NAME         64    // MAX_QPATH
#define JKA_MAX_TARGET_NAME        64    // entity targetname, MAX_QPATH sizing
#define JKA_MAX_OS_PATH            512   // absolute OS path; FS_BuildOSPath's buffer is MAX_OSPATH (256), doubled
#define JKA_MAX_SHELL_CMD_NAME     64    // console command line, or a cvar NAME
#define JKA_MAX_SHELL_CMD_VALUE    256   // cvar VALUE


// ===========================================================================================
// 2. Shared value types
// ===========================================================================================

// float[3] as a struct, so UE reads named fields.
typedef struct {

	float x, y, z;

} BridgeVec3;

// World-space position + orientation (JKA axis convention: forward, right, up).
typedef struct {

	BridgeVec3 origin;
	BridgeVec3 axisForward;
	BridgeVec3 axisRight;
	BridgeVec3 axisUp;

} BridgeTransform;

static inline BridgeVec3 BridgeVec3FromArray(const float v[3])
{
	BridgeVec3 out;
	out.x = v[0];
	out.y = v[1];
	out.z = v[2];
	return out;
}

// axis[0] = forward, axis[1] = right, axis[2] = up.
static inline BridgeTransform BridgeTransformFromArrays(const float origin[3], const float axis[3][3])
{
	BridgeTransform out;
	out.origin      = BridgeVec3FromArray(origin);
	out.axisForward = BridgeVec3FromArray(axis[0]);
	out.axisRight   = BridgeVec3FromArray(axis[1]);
	out.axisUp      = BridgeVec3FromArray(axis[2]);
	return out;
}


// ===========================================================================================
// 3. Shared vocabularies
// ===========================================================================================

// What the player's Force Sense highlights an entity as this frame — JKA's own
// CG_AddForceSightShell decision (level, range, team, alive / key carrier, forcevisible),
// resolved OpenJK-side. Kinds follow JKA's shell colours. MIRRORED in cgame/cg_local.h.
// Used by SkeletalEntityData::senseKind and MeshEntityData::senseKind.
typedef enum {
	JKA_SENSE_NONE    = 0,
	JKA_SENSE_ENEMY   = 1,  // red
	JKA_SENSE_ALLY    = 2,  // green
	JKA_SENSE_NEUTRAL = 3,  // yellow (items, explosives, neutral NPCs)
	JKA_SENSE_HINT    = 4,  // blue (forcevisible entities, key carriers)
} JKASenseKind;

// ps.forcePowerLevel[] packed 2 bits per power in forcePowers_t order (FP_HEAL at bits 0-1 ...
// FP_SEE at bits 30-31), each clamped 0..3. MIRRORED in cgame/cg_local.h.
// Read power p as (levels >> (p * JKA_FORCE_LEVEL_BITS)) & JKA_FORCE_LEVEL_MASK.
// Used by SkeletalEntityData::forcePowerLevels and PlayerStatusData::forcePowerLevels.
#define JKA_FORCE_LEVEL_BITS  2
#define JKA_FORCE_LEVEL_MASK  3


// ===========================================================================================
// 4. Frame lane
// ===========================================================================================
// Persistent state, double-buffered and latest-wins (see JKABridgeData::buffers). Every array
// is rebuilt from scratch each frame; UE mark-and-sweeps actors against it.

// -------------------------------------------------------------------------------------------
// 4a. World entities
// -------------------------------------------------------------------------------------------

// One inline (brush) model for one frame: func_door, func_plat, func_rotating... modelIndex is
// the N of the BSP sub-model name '*N'. Only what cgame submitted — a mover outside the PVS has
// no entry; presence is JKAFrameData::inlineModelPresent.
typedef struct {

	int             modelIndex;
	BridgeTransform transform;

	// animMap frame for a shader driven by ENTITY STATE rather than time: the locked-door lock
	// light (frame 0 red, frame 1 green), func_usable panels, turret bases. -1 = not driving a
	// shader index (RF_SETANIMINDEX clear), which is nearly every entity. Re-described state.
	int             shaderFrame;

} InlineModelData;

// MeshEntityData::renderFlags bits. Bridge-owned values, NOT JKA's RF_* — the writer translates.
typedef enum {
	BRIDGE_MESHFLAG_NONE       = 0,
	BRIDGE_MESHFLAG_VIEW_MODEL = 1 << 0,  // RF_FIRST_PERSON — the player's own held weapon
} BridgeMeshFlags;

// One streamed MD3 entity for one frame: pickups, animated world props (bombs, generators,
// wall switches), allowlisted runtime-placed props, and the first-person view model.
typedef struct {

	char            modelName[JKA_MAX_MODEL_NAME];
	BridgeTransform transform;

	// MD3 vertex-animation state, JKA's own blend (LerpMeshVertexes). backLerp is streamed
	// because UE and JKA run at independent rates, so UE cannot reconstruct JKA's sub-frame
	// phase. Re-described state, so a half-played animation survives a save load. A single-
	// frame model (every pickup) reports frame = oldFrame = 0, backLerp = 0.
	int             frame;          // target frame              (ent->frame)
	int             oldFrame;       // frame being blended from  (ent->oldframe)
	float           backLerp;       // 0.0 = frame, 1.0 = oldFrame

	// BridgeMeshFlags. Must be per-entity: the view model, the world pickup and an NPC-held
	// weapon are the SAME MD3 and can all be on screen at once.
	int             renderFlags;

	int             senseKind;      // JKASenseKind

	// Entity-driven animMap frame, same meaning as InlineModelData::shaderFrame: s.frame when
	// the entity has EF_SHADER_ANIM, -1 otherwise. JKA overloads s.frame and disambiguates on
	// that flag, so with EF_SHADER_ANIM set the vertex frame above is not meaningful. The
	// shield / ammo floor units use it as on/off (frame 1 = empty).
	int             shaderFrame;

} MeshEntityData;

// -------------------------------------------------------------------------------------------
// 4b. Characters (Ghoul2)
// -------------------------------------------------------------------------------------------

// One bone. UE resolves bones by NAME against its own parsed GLA (which carries parents and
// rest poses); the GLA bind inverse is already folded into the matrix.
typedef struct {

	char  boneName[64];
	float matrix[3][4];   // component space, identityMatrix stripped, column-vector convention

} BridgeBoneData;

// SkeletalEntityData::bodyFXBits — the effect state JKA draws ON a body. Each bit mirrors a test
// cgame already makes when drawing the effect (CG_BridgeStampBodyFX, cg_players.cpp).
// MIRRORED in cgame/cg_local.h, together with every bodyFX define below.
//
// Layout: bits 0-7 flags · 8-9 push cast counter · 10-11 pushed counter · 12-17 receiver
// levels · 18-19 caster poses.
typedef enum {
	JKA_BODYFX_CLOAK_REVEALED = 1 << 0,  // cloakBlend > 0, but the player's Force Sight reveals them
	JKA_BODYFX_DRAINED        = 1 << 1,  // drain victim: EF_FORCE_DRAINED || PW_DRAINED
	JKA_BODYFX_GRIPPED        = 1 << 2,  // grip victim: EF_FORCE_GRIPPED
	JKA_BODYFX_PUSHED         = 1 << 3,  // push/pull victim: gent->forcePushTime > cg.time
	JKA_BODYFX_PUSH_HAND_L    = 1 << 4,  // caster's push/pull hand window: PW_FORCE_PUSH
	JKA_BODYFX_PUSH_HAND_R    = 1 << 5,  // caster's push/pull hand window: PW_FORCE_PUSH_RHAND
	JKA_BODYFX_DISINTEGRATING = 1 << 6,  // PW_DISRUPTION (disruptor alt-fire death)
	JKA_BODYFX_PULL           = 1 << 7,  // with a PUSH_HAND bit: the cast is a pull (torsoAnim == BOTH_FORCEPULL).
	                                     // Read it when the hand bit turns on — the anim ends before the hand window does.
} JKABodyFXBit;

// Push/pull cast counter (0 while no PUSH_HAND bit is set). Steps each time a new cast re-arms
// PW_FORCE_PUSH(_RHAND): a quick recast only extends the hand window, so the hand bits alone
// never turn off and on again between casts.
#define JKA_BODYFX_PUSH_CAST_SHIFT     8
#define JKA_BODYFX_PUSH_CAST_MASK      0x3

// Pushed counter (0 while PUSHED is off). Steps each time a push/pull freshly arms the victim's
// forcePushTime: a second push inside the window keeps PUSHED on.
#define JKA_BODYFX_PUSHED_COUNT_SHIFT  10
#define JKA_BODYFX_PUSHED_COUNT_MASK   0x3

// Receiver levels: the level (1..3) of the power acting on this body, taken from whoever cast
// it; 0 = unknown, or the state is off.
//   PUSHED_LEVEL — the pusher's Push (or Pull) level, latched with pushDir; while PUSHED.
//   SHOCK_LEVEL  — the attacker's Lightning level at the last hit; while shockTimeLeft > 0.
//   DRAIN_LEVEL  — the drainer's Drain level; while DRAINED.
#define JKA_BODYFX_PUSHED_LEVEL_SHIFT  12
#define JKA_BODYFX_SHOCK_LEVEL_SHIFT   14
#define JKA_BODYFX_DRAIN_LEVEL_SHIFT   16
#define JKA_BODYFX_LEVEL_MASK          0x3

// Caster poses.
#define JKA_BODYFX_LIGHTNING_2H        (1 << 18)  // torsoAnim BOTH_FORCE_2HANDEDLIGHTNING*: beams stream from between the hands
#define JKA_BODYFX_DRAIN_GRAB          (1 << 19)  // torsoAnim BOTH_FORCE_DRAIN_GRAB_*: no ranged drain beams; the grabbed victim is DRAINED

// One Ghoul2 character (or bolted Ghoul2 item) for one frame. The per-entity flags arrive at the
// renderer as RF_BRIDGE_* renderfx bits / refEntity_t::bridge* fields stamped in CG_Player; a
// bolted weapon shares its owner's refEntity, so it streams the owner's body state too.
typedef struct {

	// --- Identity ---------------------------------------------------------------------------
	char            modelName[JKA_MAX_MODEL_NAME];
	char            skinName[JKA_MAX_MODEL_NAME];  // resolved .skin or the player's '|' macro; empty = UE uses model_default
	uint64_t        instanceId;
	BridgeTransform transform;                     // follows the legs, not the aim (see aimDir)

	// --- State flags (body refEntity only; a bolted weapon streams 0) ----------------------
	int             isPlayer;    // the local player (RF_BRIDGE_PLAYER)

	// gent->health <= 0 (RF_BRIDGE_DEAD). UE's ragdoll suppression keys on it: dead + already
	// ragdolled = JKA's corpse (suppress); alive under a previously-dead instanceId = a new entity
	// in a recycled slot.
	int             isDead;

	// An NPC carrying a security/goodie key (gent->NPC && gent->message, RF_BRIDGE_KEYCARRIER).
	// JKA draws the key as a Ghoul2 surface toggle UE never sees, so UE places its own dropped-key
	// prop at the corpse. Raw ("carrying", not "carrying and dead") — UE combines it with isDead.
	// Re-described: drops to 0 the frame after the key is picked up.
	int             carriesKey;

	// A destroyed emplaced gun / E-web (gent->health <= 0, RF_BRIDGE_DESTROYED, stamped in
	// CG_General). JKA shows the wreck as Ghoul2 surfaces turned off, which UE never sees, so UE
	// applies the model's authored destroyed look. Separate from isDead, which drives ragdolls.
	// Re-described: a save loaded from before the gun blew up streams 0 again.
	int             isDestroyed;

	// refEntity_t::shaderRGBA — the customization accent colour (g_char_color_*), 0-255 RGBA.
	// JKA's `rgbGen lightingDiffuseEntity` multiplies by it; customization textures are pale bases
	// meant to be tinted. Every skeletal entity, not just the player. 255,255,255,255 = no tint
	// (the writer also maps an unset all-zero RGB to no tint).
	uint8_t         entityRGBA[4];

	// --- Body FX (re-described; all zero = none) --------------------------------------------
	int             forcePowersActive;  // ps.forcePowersActive verbatim (forcePowers_t bits)
	int             bodyFXBits;         // JKABodyFXBit + packed counters/levels
	float           cloakBlend;         // 0 = visible .. 1 = fully cloaked (PW_UNCLOAKING, direction resolved)
	float           shockTimeLeft;      // seconds left on PW_SHOCKED; 0 = not shocked
	uint32_t        forcePowerLevels;   // packed, JKA_FORCE_LEVEL_BITS
	int             senseKind;          // JKASenseKind
	BridgeVec3      aimDir;             // forward of ps.viewangles, unit; 0,0,0 = none. No bone holds the aim.
	BridgeVec3      pushDir;            // while PUSHED: the way the push moves the victim (reversed for a pull),
	                                    // unit, latched when the push arms; 0,0,0 = unknown pusher

	// --- Skeleton ---------------------------------------------------------------------------
	int             boneCount;
	BridgeBoneData  bones[JKA_MAX_BONES_PER_ENTITY];

} SkeletalEntityData;

// -------------------------------------------------------------------------------------------
// 4c. Effects
// -------------------------------------------------------------------------------------------

// One saber blade for one frame, from CG_AddSaberBladeGo. UE keys it on
// (ownerInstanceId, saberNum, bladeNum). tip = base + dir * length.
typedef struct {

	uint64_t   ownerInstanceId;

	// The instance carrying the hilt model (&scent->gent->ghoul2). Equals ownerInstanceId while
	// the saber is held; the thrown saber's own instance while it is in flight. UE finds the hilt
	// actor with it (instanceId + saberModel, the skeletal lane's key for a bolted weapon).
	uint64_t   hiltInstanceId;

	int        saberNum;        // 0/1 — dual wield
	int        bladeNum;        // blade on that saber (staff = 2+)
	int        colorEnum;       // saber_colors_t: 0 RED 1 ORANGE 2 YELLOW 3 GREEN 4 BLUE 5 PURPLE
	BridgeVec3 base;            // muzzlePoint
	BridgeVec3 dir;             // muzzleDir, unit
	float      length;          // current length (ignition lerp + flicker baked in)
	float      radius;          // blade thickness

	// bladeInfo_t::active. 0 while retracting: the blade keeps streaming until length reaches 0.
	int        active;

	// bladeInfo_t::lengthMax — full length, from the saber's .sab entry. Per saber NAME, not per
	// hilt: several entries share one hilt with different lengths (saber_reborn: 32 or 40).
	float      lengthMax;

	// Swing-trail persistence in ms, normalised at the stream site: >0 = trailing this long,
	// 0 = no trail. JKA's trail.duration alone is NOT an on/off test (DeactivateTrail clears
	// inAction but leaves duration), so the writer resolves both fields into this one. Varies
	// per saber move (saberMoveData[].trailLength), so special attacks trail longer for free.
	// Raw: JKA's own /5 on-screen scaling is art direction, applied UE-side.
	int        trailDuration;

	// Hilt model path verbatim, e.g. "models/weapons2/saber_desann/saber_w.glm"; empty when the
	// saber has no sabers.cfg entry. Full path on purpose: the useful key is the parent DIRECTORY
	// (15 of 31 stock hilts are named saber_w.glm), and UE derives it.
	char       saberModel[JKA_MAX_MODEL_NAME];

} SaberBladeData;

// One in-flight projectile (blaster bolt / missile) for one frame, from CG_Missile. UE keys it on
// entityNum and styles it from (weapon, altFire). "Projectile", not "bolt" — bolt is Ghoul2's
// attachment term.
typedef struct {

	int        entityNum;   // cent->currentState.number — stable for the missile's life
	int        weapon;      // weapon_t
	int        altFire;     // 0 = primary, 1 = alt
	BridgeVec3 origin;      // cent->lerpOrigin
	BridgeVec3 dir;         // normalised trajectory velocity

} ProjectileData;

// EntityCosmeticData::type. MIRRORED in cgame/cg_local.h.
typedef enum {
	// Trip mine (wp_trip_mine.cpp). Map-placed mines are always tripwire; proximity mode only
	// comes from a player alt-fire throw.
	COSMETIC_TRIPMINE_LASER    = 0,  // start = beam origin (6.6u off the face), end = traced hit point
	COSMETIC_TRIPMINE_PROX_LED = 1,  // point type — end == start
} JKACosmeticType;

// Cosmetic geometry hanging off a streamed entity, keyed by (ownerInstanceId, type). Comes from
// cgame (which already traced the endpoint) rather than as an RF_BRIDGE_* flag, because that
// idiom only carries booleans. Absence is the off state, so a script toggle or arming delay
// needs no message.
typedef struct {

	uint64_t   ownerInstanceId;
	int        type;            // JKACosmeticType
	BridgeVec3 start;
	BridgeVec3 end;             // == start for point types

} EntityCosmeticData;

// -------------------------------------------------------------------------------------------
// 4d. Camera
// -------------------------------------------------------------------------------------------

typedef struct {

	BridgeTransform transform;

	// View frustum in degrees. JKA derives fovY from fovX and its own viewport aspect, so both
	// are streamed and UE reconstructs JKA's true aspect.
	float fovX;
	float fovY;

} CameraData;

// -------------------------------------------------------------------------------------------
// 4e. HUD — local player status
// -------------------------------------------------------------------------------------------

// Weapons covered by PlayerStatusData::weaponAmmoPercent: weapon_t 0..15 (up to WP_ATST_SIDE).
// MIRRORED in cgame/cg_view.cpp.
#define JKA_WHEEL_WEAPONS 16

// Everything the UE HUD needs about the LOCAL player, from cg.snap->ps. Zeroed wholesale by
// Bridge_BeginFrame, so a frame where cgame never reached its sample point reads valid == 0
// with zeros, never stale values. During a viewEntity takeover it describes whatever cgame is
// drawing, which is what the HUD should follow.
//
// Values that need JKA game tables or live traces (ammo -1, maxAmmo, canUse, viewMode) are
// resolved OpenJK-side so UE never carries a copy of those rules.
typedef struct {

	// 1 when a live player ps was sampled this frame; 0 in menus, on loading screens and before
	// the first snapshot. UE hides the HUD on 0.
	int        valid;

	// --- Vitals (Bridge_WritePlayerStatus) ------------------------------------------------
	int        health;              // ps.stats[STAT_HEALTH]
	int        armor;               // ps.stats[STAT_ARMOR] — JKA's shield

	// ps.stats[STAT_MAX_HEALTH] — the max for BOTH the health and armor bars, exactly as JKA's
	// own HUD uses it (cg_draw.cpp:506). The campaign varies it.
	int        maxHealth;

	int        forcePower;          // ps.forcePower, current pool
	int        forcePowerMax;       // ps.forcePowerMax, grows over the campaign
	int        forcePowersKnown;    // ps.forcePowersKnown — FP_* BITFIELD; UE hides the force bar on 0

	int        ammo;                // current weapon's ammo; -1 = weapon uses none (saber, melee)
	int        maxAmmo;             // ammoData[ammoIndex].max for the CURRENT weapon (changes on switch); 0 with ammo == -1

	int        weapon;              // ps.weapon (weapon_t)
	int        saberStyle;          // ps.saberAnimLevel
	int        selectedForcePower;  // cg.forcepowerSelect; -1 = none

	// cg.zoomMode: 0 none, 1 BINOCULARS, 2 DISRUPTOR, 3 light-amp goggles (binoculars and
	// disruptor are the opposite of what you would guess). Picks the overlay; the zoom FOV itself
	// rides CameraData.
	int        zoomMode;

	// 1 = something USEable is in front of the player (JKA's useableHint, CG_UseIcon). Resolved by
	// calling CanUseInfrontOf at the sample site, gated on health > 0 like JKA's HUD. NOT read
	// from cgame's cg_usingInFrontOf, which keeps its last value on death.
	int        canUse;

	// Whose eyes the player is looking through (ps.viewEntity + its classname):
	//   0 = own body   1 = misc_camera   2 = misc_panel_turret   3 = other viewEntity (droid)
	// A mode, not a bool: JKA hides its whole HUD for misc_camera but keeps it for the turret and
	// droid views. Also selects the overlay (workingCamera / brokenCamera / droid_view).
	int        viewMode;

	// in_camera — an ICARUS cinematic is running; JKA's HUD draws only the saber clash flare.
	// Independent of viewMode (camera taken away vs POV relocated).
	int        inCinematic;

	// --- Position (Bridge_WritePlayerOrigin) ----------------------------------------------
	// ps.origin, for UE's player trigger proxy (JKA streams no player model in first person).
	BridgeVec3 origin;

	// --- Crosshair (Bridge_WriteCrosshair) ------------------------------------------------
	// ⚠ ONE JKA FRAME OLD: JKA computes it in CG_Draw2D, after this frame was published.
	BridgeVec3 crosshairPoint;      // hit point of JKA's aim trace (muzzle, or eyes for saber / baton / none)
	// What is under the crosshair, by CG_DrawCrosshair's rules:
	//   0 neutral (world / nothing / cloaked / neutral NPC)  1 enemy  2 ally
	//   3 force-usable (mind-trickable NPC, push/pull door or func_static in range)
	//   4 custom — the entity's own startRGBA, in crosshairRGB
	int        crosshairTarget;
	int        crosshairRGB;        // 0xRRGGBB, only for crosshairTarget 4
	int        crosshairVisible;    // 0 = JKA drew no crosshair (dead, cinematic, misc_camera, scoped, cg_drawCrosshair 0)

	// --- HUD text (Bridge_WriteHUDText) ---------------------------------------------------
	int        centerPrintTime;     // cg.centerPrintTime (0 = none); a new print = a new time
	char       centerPrint[256];    // resolved through the string package; may carry ^N codes and \n; truncated
	int        objectiveUpdated;    // missionInfo_Updated — "New objective information" showing

	// --- Force state (Bridge_WritePlayerForce) --------------------------------------------
	// Here as well as on SkeletalEntityData because the player's body is not streamed in first person.
	int        forcePowersActive;   // ps.forcePowersActive verbatim
	uint32_t   forcePowerLevels;    // packed, JKA_FORCE_LEVEL_BITS
	int        bodyFXBits;          // caster-pose bits only (LIGHTNING_2H, DRAIN_GRAB) — CG_BridgeCasterPoseBits

	// --- Inventory (Bridge_WritePlayerInventory) ------------------------------------------
	// Bit N = weapon_t N. Never set above WP_STUN_BATON (MAX_PLAYER_WEAPONS).
	int        weaponsOwned;        // ps.stats[STAT_WEAPONS] verbatim
	int        weaponsSelectable;   // owned AND passes CG_WeaponUsable without the switch debounce
	int        weaponLocked;        // 1 = every weapon switch would be refused (script lock, ATST, emplaced gun, droid view)

	// --- Weapon ammo (Bridge_WritePlayerAmmo) ---------------------------------------------
	// Indexed by weapon_t: percent of that weapon's ammo capacity left, 0..100;
	// -1 = not owned, or the weapon uses no ammo.
	int        weaponAmmoPercent[JKA_WHEEL_WEAPONS];

	// --- View state (Bridge_WriteViewState) -----------------------------------------------
	int        thirdPerson;         // cg.renderingThirdPerson

	// ms since the local player began charging a weapon (cg.time - weaponChargeTime); -1 = not
	// charging. Set only for the charges JKA draws a muzzle glow for (CG_AddViewWeapon):
	// bryar / blaster pistol alt, bowcaster primary, DEMP2 alt. Uncapped; JKA's glow saturates at 1000.
	// Bridge_BeginFrame's memset leaves 0 when cgame never reached the sample point: gate on valid.
	int        weaponChargeMs;

} PlayerStatusData;

// -------------------------------------------------------------------------------------------
// 4f. The frame
// -------------------------------------------------------------------------------------------

// One complete snapshot for a single frame. Only ever accessed through JKABridgeData::buffers.
// UE copies only the populated prefix of each array.
typedef struct {

	CameraData          JKACameraData;

	// --- World entities -------------------------------------------------------------------
	int                 inlineModelCount;
	InlineModelData     inlineModels[JKA_MAX_INLINE_MODELS];

	// Which inline models EXIST this frame: bit N = model *N present. A clear bit means destroyed
	// (G_FreeEntity — a sabered func_breakable, shattered func_glass) or hidden (SVF_NOCLIENT).
	// Separate from inlineModels[] because that array only holds what cgame submitted (PVS-bound),
	// while this is authored by the GAME module from its full entity list — every model reports
	// every frame, seen or not. Re-described state. Read with BridgeInlineModelIsPresent.
	//
	// ⚠ ALL BITS SET IS THE SAFE DEFAULT. rd-vanilla arms it to 0xFF at startup and on every
	// world reset, so until the game module publishes, every model renders. A wrongly-visible
	// grate is cosmetic; a wrongly-invisible one deletes level geometry.
	// ⚠ Bit 0 is worldspawn. Consumers must guard it — a stray zero would hide the level.
	uint8_t             inlineModelPresent[JKA_MAX_INLINE_MODELS / 8];

	int                 meshEntityCount;
	MeshEntityData      meshEntities[JKA_MAX_MESH_ENTITIES];

	// --- Characters -----------------------------------------------------------------------
	int                 skeletalEntityCount;
	SkeletalEntityData  skeletalEntities[JKA_MAX_SKELETAL_ENTITIES];

	// --- Effects --------------------------------------------------------------------------
	int                 saberBladeCount;
	SaberBladeData      saberBlades[JKA_MAX_SABER_BLADES];

	int                 projectileCount;
	ProjectileData      projectiles[JKA_MAX_PROJECTILES];

	int                 entityCosmeticCount;
	EntityCosmeticData  entityCosmetics[JKA_MAX_ENTITY_COSMETICS];

	// --- Timing ---------------------------------------------------------------------------

	// Monotonic, bumped once per published frame, never reset. UE compares it with the last
	// consumed value to detect frames it re-read because OpenJK had not republished.
	long long           frameCounter;

	// The game moment this frame depicts, in ms: refdef.time = cg.time, the clock Ghoul2 poses
	// are evaluated against. Inside the frame (and so inside the publishSeq seqlock) so it always
	// matches the copied poses — unlike JKABridgeData::levelTime. Game time, so timescale carries
	// through. Goes BACKWARDS on a level load and stands still while paused.
	int32_t             frameTimeMs;

	// JKA's `timescale` cvar: Force Speed ramps it to 0.75 / 0.5 / 0.25, scripts and dev tools set
	// it, > 1 during a cutscene skip. Excludes the weapon wheel's slow motion (applied in Com_Frame).
	// UE mirrors it as world time dilation.
	float               timescale;

	// --- Instrumentation ------------------------------------------------------------------

	// captureQpc of the NEWEST input event consumed by the drain that fed this frame; 0 if none.
	// UE logs (now - this) for input -> UE-has-the-resulting-world-state latency.
	long long           newestConsumedInputQpc;

	// --- HUD ------------------------------------------------------------------------------
	PlayerStatusData    playerStatus;

} JKAFrameData;


// ===========================================================================================
// 5. Event ring (OpenJK -> UE)
// ===========================================================================================
// Occurrences that exist for ~1 frame and must fire EXACTLY once (muzzle flashes, impacts,
// deaths, breaks). The latest-wins frame lane would drop them on a skipped frame, so they ride
// their own ring. UE resyncs this ring on a world reset — queued events describe the dead world.

// Coarse event key. Domain-ranged so new types slot in without renumbering. MIRRORED in
// cgame/cg_local.h. Types marked GAME are raised from the game module and stamped by their writer.
typedef enum {
	// Weapons: 0-99 -> UAC_JKAWeaponFXManager
	EVENT_MUZZLE_FLASH    = 0,
	EVENT_IMPACT_WALL     = 1,
	EVENT_IMPACT_PLAYER   = 2,
	EVENT_EXPLOSION       = 3,    // explosive-weapon wall hit (rocket / thermal / trip mine / det pack)
	EVENT_BEAM            = 4,    // hitscan beam (disruptor / concussion)

	// Saber combat: 100-149 -> UAC_JKASaberManager
	EVENT_SABER_CLASH     = 100,
	EVENT_BOLT_DEFLECT    = 101,  // GAME (G_MissileImpact, WP_SaberInFlightReflectCheck). Styled by the
	                              // BOLT, so UAC_JKAWeaponFXManager plays it despite the saber range.

	// Death / gore: 150-199 -> UAC_JKASkeletalEntityManager
	EVENT_DISINTEGRATION  = 150,
	EVENT_CHARACTER_DEATH = 153,  // once per character death, from cgame's health edge-detect

	// Force: 200-299 -> UAC_JKAForcePowerManager (none yet)

	// Environment: 300-399 -> UAC_JKAEnvironmentFXManager
	EVENT_ACTIVATION      = 300,  // GAME (G_UseTargets2, JKA's activation chokepoint): a named group was switched
	EVENT_BREAKABLE_BREAK = 301,  // GAME (funcBBrushDieGo, misc_model_breakable_die, funcGlassDie): one per break.
	                              // Trigger only — the debris look is tuned UE-side.

	// Shell: 400-499 -> UJKAShellSubsystem
	EVENT_LEVEL_END       = 400,  // GAME (target_level_change_use, or shell_levelend) with ui_bridgeShell on.
	                              // JKA did NOT open its own menu or play the victory line. The map is mapName.
} JKAEventType;

// One event. Every writer starts from a ZEROED slot, so any field a type does not use reads 0.
//
// Field use by type ('-' = 0):
//
//   type             weapon       altFire      origin          dir                 other fields
//   ---------------  -----------  -----------  --------------  ------------------  ------------------------------
//   MUZZLE_FLASH     weapon_t     alt fire     muzzle          muzzle direction    instanceId = shooter (0 = unknown,
//                                                                                  e.g. emplaced gun); state = 1 first-
//                                                                                  person view weapon, 0 world model
//   IMPACT_WALL      weapon_t     alt fire     impact point    surface normal      -
//   EXPLOSION        weapon_t     alt fire     impact point    surface normal      -
//   IMPACT_PLAYER    weapon_t     alt fire     impact point*   travel direction*   instanceId = entity hit;
//                                                                                  hasHitSurface / hitSurfaceIndex
//   BEAM             weapon_t     alt fire     START point     END point (!)       -
//   SABER_CLASH      -            -            clash point     -                   -
//   BOLT_DEFLECT     bolt weapon  bolt alt     contact point   bolt's INCOMING     instanceId = deflecting character;
//                                                              direction           state = 1 reflected, 0 sparked off
//   DISINTEGRATION   weapon_t     -            entity origin   -                   -
//   CHARACTER_DEATH  MOD_*        HL_* hit     hit point       knockback dir       instanceId = dying entity;
//                                 location                     (0 = none)          attackerInstanceId; magnitude
//   ACTIVATION       -            -            entity origin   -                   targetName = group key;
//                                                                                  state = post-use result
//   BREAKABLE_BREAK  inline model material_t   bbox centre     away from attacker  state = MOD_* (MOD_UNKNOWN for
//                    index; -1 =                               (else up); glass:   use/script breaks);
//                    MD3 prop                                  damage direction    hasHitPoint / hitPoint
//   LEVEL_END        -            -            -               -                   targetName = level-change target,
//                                                                                  e.g. "+ingameMissionSelect"
//
//   * IMPACT_PLAYER with hasHitSurface = 1: origin is JKA's per-poly hit point ON the mesh and dir
//     is the TRUE outward surface normal (CCollisionRecord). With 0 they are the bounding-volume
//     point and the bolt's travel direction, and UE falls back to its own trace.
typedef struct {

	// --- Common ---------------------------------------------------------------------------
	int        type;                // JKAEventType
	int        weapon;              // see the table
	int        altFire;             // see the table
	BridgeVec3 origin;
	BridgeVec3 dir;

	// The entity this event is ABOUT (IMPACT_PLAYER, BOLT_DEFLECT, CHARACTER_DEATH); 0 = none.
	// Never infer the type from a nonzero instanceId — switch on `type`.
	uint64_t   instanceId;

	// --- CHARACTER_DEATH ------------------------------------------------------------------
	uint64_t   attackerInstanceId;  // killer; 0 = none / world
	float      magnitude;           // knockback strength (damage-derived, weapon-scaled); UE scales per-MOD

	// --- ACTIVATION / BREAKABLE_BREAK / BOLT_DEFLECT --------------------------------------
	// ACTIVATION: the state AFTER the use function ran (1 on/looping, 0 off, -1 not derivable for
	// the classname) — not intent, because fx_runner_use toggles. Others: see the table.
	int        state;

	// --- ACTIVATION / LEVEL_END -----------------------------------------------------------
	// A string rather than a registry index: activations are rare and drawn from a vocabulary UE
	// already knows from its own entity-lump parse.
	char       targetName[JKA_MAX_TARGET_NAME];

	// --- IMPACT_PLAYER --------------------------------------------------------------------
	// The GLM surface index of JKA's per-poly Ghoul2 hit (mdxmSurface_t::thisSurfaceIndex, LOD-
	// independent); addresses UE's imported surface arrays 1:1, so no name crosses the bridge.
	// Only meaningful when hasHitSurface — 0 is a valid surface index.
	int32_t    hitSurfaceIndex;
	int32_t    hasHitSurface;       // 1 = hitSurfaceIndex is real and origin/dir carry the per-poly hit

	// --- BREAKABLE_BREAK ------------------------------------------------------------------
	// The killing blow, separate from origin because origin (bbox centre) is the only position
	// UE has for an MD3 prop.
	BridgeVec3 hitPoint;
	int32_t    hasHitPoint;         // 0 = use-/script-broken, no hit point

} JKAEventData;

typedef struct {

	volatile long long writeSeq;    // monotonic, never reset
	JKAEventData       slots[JKA_MAX_EVENTS];

} JKAEventRing;


// ===========================================================================================
// 6. Save ring (OpenJK -> UE)
// ===========================================================================================
// One slot per SUCCESSFUL SG_WriteSavegame (sv_savegame.cpp), published after the file has been
// renamed into place, so UE can write its own record beside every JKA save. A ring because level
// entry writes two saves in one server frame.
//
// ⚠ UE MUST NEVER RESYNC THIS ON A WORLD RESET — the opposite of the event ring. A save is never
// stale: SV_LoadTransition_f writes hub/<map> and changes map at once, so the save and the epoch
// bump can arrive in the same tick and the save must still be recorded.

typedef struct {

	char    saveName[JKA_MAX_MODEL_NAME];  // the name `load` takes; may contain '/' (hub/<map>)

	// Absolute OS path of the .sav as written. Not derivable from saveName without mirroring
	// SavedGame::generate_path ('/' -> '_': hub/t1_fatal -> saves/hub_t1_fatal.sav).
	char    savePath[JKA_MAX_OS_PATH];

	char    mapName[JKA_MAX_MODEL_NAME];
	int32_t levelTime;                     // sv.time at write (autosaves write no clock chunk)
	int32_t isAutosave;                    // published anyway; UE filters

} JKASaveEvent;

typedef struct {

	volatile long long writeSeq;    // monotonic, never reset
	JKASaveEvent       slots[JKA_MAX_SAVE_EVENTS];

} JKASaveRing;


// ===========================================================================================
// 7. Input ring (UE -> OpenJK)
// ===========================================================================================
// UE fills it; OpenJK drains it once per frame from IN_Frame and re-queues each event through
// Sys_QueEvent.
//
// ⚠ THE ONE HARD RULE: drain FULLY every frame. A partial drain shows up as input latency that
// grows over time — what captureQpc exists to catch.

// Bridge-owned mirrors of OpenJK's SE_* values. MIRRORED in client/cl_main.cpp.
typedef enum {
	JKA_INPUT_KEY   = 0,   // value = keynum (fakeAscii_t, client/keycodes.h), value2 = down (1/0)
	JKA_INPUT_CHAR  = 1,   // value = typed character
	JKA_INPUT_MOUSE = 2,   // value = dx, value2 = dy (relative)
} JKAInputEventType;

typedef struct {

	int        type;        // JKAInputEventType
	int        value;
	int        value2;

	// Raw QueryPerformanceCounter ticks at capture — a LATENCY DIAGNOSTIC, not gameplay data. QPC
	// is consistent across processes on one machine, so each side divides by its own frequency.
	// OpenJK measures at the drain (Sys_QueEvent coalesces mouse events and keeps only the latest
	// ms time) and echoes the newest consumed value in JKAFrameData::newestConsumedInputQpc.
	long long  captureQpc;

} JKAInputEvent;

typedef struct {

	volatile long long writeSeq;    // monotonic, never reset
	JKAInputEvent      slots[JKA_MAX_INPUT_EVENTS];

} JKAInputRing;


// ===========================================================================================
// 8. Shell command ring (UE -> OpenJK)
// ===========================================================================================
// Console commands and cvar writes, so UE can drive JKA's meta-game (start a map, save, load,
// pause). Drained with the input ring. Strings, not a typed RPC per menu action: every meta-game
// operation already has a console spelling, so new capability = new console command on the GPL
// side, with no schema change. Resist adding an opcode per feature.
//
// ⚠ ORDER MATTERS AND FAILS SILENTLY. Cvars before the `map` that consumes them, playerState
// pokes before the transition that serialises them — only satisfied because the ring keeps UE's
// write order. Never batch, reorder or coalesce.
//
// Before sending anything it cannot afford to lose, UE waits for JKABridgeData::shellReady.

// MIRRORED in client/cl_main.cpp.
typedef enum {
	// name = a console command line, appended to the command buffer verbatim and run at JKA's next
	// safe point, as if typed. UNFORCED for cvars: `set cl_paused 1` is refused (CVAR_ROM).
	JKA_SHELL_CONSOLE = 0,

	// name/value = a direct Cvar_Set(), the FORCED setter. Required — cl_paused is CVAR_ROM, and
	// this is how JKA's own menus set it — but it can write ANY cvar, including ROM/INIT/LATCH.
	// Accepted for a local, single-user mapping. Prefer JKA_SHELL_CONSOLE when force is not needed.
	JKA_SHELL_SETCVAR = 1,
} JKAShellCmdType;

typedef struct {

	int  type;                              // JKAShellCmdType
	char name[JKA_MAX_SHELL_CMD_NAME];      // CONSOLE: the whole command line. SETCVAR: cvar name.
	char value[JKA_MAX_SHELL_CMD_VALUE];    // SETCVAR: the value. Empty for CONSOLE.

} JKAShellCommand;

typedef struct {

	volatile long long writeSeq;    // monotonic, never reset
	JKAShellCommand    slots[JKA_MAX_SHELL_COMMANDS];

} JKAShellCommandRing;


// ===========================================================================================
// 9. Shared memory root
// ===========================================================================================

// At offset 0. Bridge_Init writes the fields, then magic LAST (after a release fence), so a
// reader that sees the magic sees the rest. UE refuses to attach unless all four match its own
// build; magic == 0 means OpenJK has not finished initialising yet.
typedef struct {

	volatile uint32_t magic;          // JKA_BRIDGE_MAGIC
	uint32_t          schemaVersion;  // JKA_BRIDGE_SCHEMA_VERSION
	uint32_t          bridgeSize;     // sizeof(JKABridgeData)
	uint32_t          frameSize;      // sizeof(JKAFrameData)

} JKABridgeHeader;

// Small, stable regions first; the large frame buffers last.
typedef struct {

	JKABridgeHeader  header;

	// --- Frame publication ----------------------------------------------------------------
	// OpenJK builds buffers[1 - writeIndex], bumps publishSeq, then flips writeIndex.
	// UE reads buffers[writeIndex].
	volatile int32_t writeIndex;

	// Seqlock marker for the double buffer. The instant a publish flips writeIndex, the NEXT JKA
	// frame starts rebuilding the slot UE may still be copying (counters reset, playerStatus
	// memset), and UE's copy is neither atomic nor instant — so a fast JKA can hand UE a half-
	// built frame. UE latches this before its copy and re-reads it after; any change discards the
	// copy. MONOTONIC on purpose: writeIndex toggles 0 -> 1 -> 0, so two publishes inside one copy
	// would pass an index check (ABA). frameCounter cannot serve either — a slot being rebuilt
	// still holds its last published counter.
	volatile int64_t publishSeq;

	// --- World lifetime -------------------------------------------------------------------

	// Monotonic, bumped once per world respawn (map change, devmap, save load) from
	// RE_RegisterMedia_LevelLoadBegin. NEVER reset. A counter rather than a flag: it is level-
	// triggered, so a late or stalled UE still sees the change, and 4 -> 7 resets once (three
	// resets and one need identical cleanup). Only the DIFFERENCE carries meaning; resetting it
	// could collide with a value UE remembers. Outside the frame buffers because a missed world
	// reset is unrecoverable.
	int32_t          worldEpoch;

	// psMapName verbatim. Written BEFORE worldEpoch is bumped, so a reader that sees the new epoch
	// sees the matching name. The load-reason fields below follow the same rule.
	char             mapName[JKA_MAX_MODEL_NAME];

	// Why the world was rebuilt, so UE can read the .sav JKA just loaded.
	//
	// ⚠ CONSUME-ONCE. Published from staging copies that are cleared after each world reset, so a
	// plain `map` reports 0 / empty instead of the last save loaded — a stale value would parse a
	// real, valid, WRONG save file and pass every guard.

	// SavedGameJustLoaded_e verbatim (g_public.h:77): 0 = eNO (map change / restart), 1 = eFULL
	// (entities restored from file — the only case a census applies to), 2 = eAUTO (autosave —
	// only the player restored). ⚠ eFULL is 1 and eAUTO is 2; compare against the enum.
	int32_t          loadReason;

	// sLastSaveFileLoaded: pathless base name, no extension; MAY contain '/' (hub/<map>), which a
	// path join must pass through. Empty when loadReason == 0.
	char             saveName[JKA_MAX_MODEL_NAME];

	// Absolute OS directory the saves live in, trailing separator: FS_BuildOSPath(fs_homepath,
	// fs_gamedir, "saves/"). Streamed because writes go to homepath only while reads fall back to
	// basepath; a UE-side guess could read a file JKA would never overwrite.
	char             saveDirectory[JKA_MAX_OS_PATH];

	// sv.time in ms — the same number as the game module's level.time. Rewinds on a save load (it
	// is restored from the TIME chunk), which lets a scene cue tell "already happened" from "not
	// yet" in the restored world.
	// ⚠ Written per frame from SV_Frame, NOT at the epoch: SV_SpawnServer bumps the epoch before
	// the TIME chunk is read back. The restored clock arrives a frame AFTER the epoch, so restore
	// decisions must defer a frame. A dropped sample is harmless.
	int32_t          levelTime;

	// Set to worldEpoch when the player enters the world (SV_ClientEnterWorld): the loading screen
	// drops and the level is LIVE. "Started" means levelStartedEpoch == worldEpoch — level-
	// triggered, so it cannot be missed. Fires for every load cause. Not reset by Bridge_Init; a
	// fresh mapping reads 0 == 0, harmless because UE only acts after an epoch CHANGE.
	volatile int32_t levelStartedEpoch;

	// --- Shell handshake ------------------------------------------------------------------
	// 1 once OpenJK's shell drain has run its FIRST pass; 0 until then. That pass ADOPTS the ring's
	// writeSeq instead of draining it (a new OpenJK must not replay an old session's map changes),
	// so anything UE sends before this is set is skipped silently. Reset by Bridge_Init, because UE
	// can hold the mapping open across OpenJK processes.
	volatile int32_t shellReady;

	// --- Rings ----------------------------------------------------------------------------
	JKAEventRing        events;   // OpenJK -> UE; UE resyncs on a world reset
	JKASaveRing         saves;    // OpenJK -> UE; never resynced
	JKAInputRing        input;    // UE -> OpenJK
	JKAShellCommandRing shell;    // UE -> OpenJK

	// --- Frame double buffer --------------------------------------------------------------
	JKAFrameData        buffers[2];

} JKABridgeData;


// --- Inline model presence ---------------------------------------------------------------
// An out-of-range index reads back as PRESENT (render it): streamed indices are game state and
// treated as untrusted. The game module sets the bits with its own copy of this shift.
static inline int BridgeInlineModelIsPresent(const uint8_t bits[JKA_MAX_INLINE_MODELS / 8], int modelIndex)
{
	if (modelIndex < 0 || modelIndex >= JKA_MAX_INLINE_MODELS) {
		return 1;
	}
	return (bits[modelIndex >> 3] & (uint8_t)(1u << (modelIndex & 7))) != 0;
}


// ===========================================================================================
// 10. Layout checks
// ===========================================================================================
// Both sides compile these. 64-bit ring counters and seqlock markers are read and written as
// plain aligned accesses, which are only atomic on x86-64 when naturally aligned.
#ifdef __cplusplus
static_assert(offsetof(JKABridgeData, header) == 0,             "JKABridgeHeader must sit at offset 0");
static_assert(offsetof(JKABridgeData, publishSeq) % 8 == 0,     "publishSeq must be 8-byte aligned");
static_assert(offsetof(JKABridgeData, events) % 8 == 0,         "events.writeSeq must be 8-byte aligned");
static_assert(offsetof(JKABridgeData, saves) % 8 == 0,          "saves.writeSeq must be 8-byte aligned");
static_assert(offsetof(JKABridgeData, input) % 8 == 0,          "input.writeSeq must be 8-byte aligned");
static_assert(offsetof(JKABridgeData, shell) % 8 == 0,          "shell.writeSeq must be 8-byte aligned");
static_assert(sizeof(JKABridgeData) < 0xFFFFFFFFull,            "bridgeSize must fit JKABridgeHeader's uint32");
static_assert((JKA_MAX_INLINE_MODELS % 8) == 0,                 "inlineModelPresent is a whole number of bytes");
#endif
