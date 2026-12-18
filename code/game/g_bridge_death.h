#pragma once

// ---------------------------------------------------------------------------
// UE5 bridge — death stash (pillar_12a ragdoll/dismemberment handoff)
//
// The killing-blow data (means-of-death, attacker, knockback, hit point) is
// only in scope inside G_Damage's kill branch (g_combat.cpp), but the bridge
// event is emitted from cgame's health edge-detect (CG_Player) — which, in SP's
// single process, can read game-side state directly. This parallel array is
// the drop point between the two.
//
// PARALLEL ARRAY BY DESIGN: gentity_t is savegame-serialized, so nothing may
// be added to it. This array is invisible to savegames; a death whose stash
// entry is missing (e.g. the direct GEntity_DieFunc calls that bypass
// G_Damage: scripted kills, sand-creature eats, Mark1 self-destruct)
// degrades gracefully to a zero-impulse event.
//
// FRESHNESS IS A SEQUENCE NUMBER, NOT A TIMESTAMP. cg.time (cgame, driven by
// cg.snap->serverTime) and level.time (game module) are NOT the same clock —
// snapshot interpolation/extrapolation and SP force-slowmo timescale can push
// them apart by more than any fixed window, and empirically every death missed
// a levelTime-window check (verified 2026-07-13). A monotonic counter bumped
// once per stash write, compared against the last sequence cgame consumed for
// that entity slot, is immune to clock-domain differences entirely.
// ---------------------------------------------------------------------------

#include "../qcommon/q_shared.h"   // vec3_t, MAX_GENTITIES

typedef struct bridgeDeathInfo_s {
	int    mod;            // means of death (MOD_*)
	int    attackerNum;    // attacker entity number (ENTITYNUM_NONE if none)
	vec3_t dir;            // knockback direction (normalized; zero if none)
	float  knockback;      // magnitude after weapon scaling (flechette x12 etc.)
	vec3_t point;          // hit location (world; zero if unknown)
	int    hitLoc;         // HL_* hit location — names the struck limb (dismemberment prereq)
	int    seq;            // monotonic write generation (never 0 — see BridgeDeathStashNextSeq);
	                       // cgame compares against its own last-consumed seq per slot
} bridgeDeathInfo_t;

// Next value to assign to bridgeDeathInfo_t::seq — starts at 1 so 0 unambiguously
// means "never written" (POD-zeroed array at startup). Defined in g_combat.cpp.
extern int g_bridgeDeathStashSeq;

// Defined in g_combat.cpp; written in G_Damage's kill branch immediately before
// GEntity_DieFunc. Read (and freshness-checked) by cgame's death edge-detect.
extern bridgeDeathInfo_t g_bridgeDeathInfo[MAX_GENTITIES];

// Set by cgame when it sends CHARACTER_DEATH for this slot: UE now owns the visible body,
// so NPC_RemoveBody may free the JKA corpse early (g_bridgeCorpseRemoveMs). Cleared in
// G_FreeEntity and G_InitGame. Savegame corpses never get it, so they keep vanilla removal.
// Defined in g_combat.cpp.
extern qboolean g_bridgeCorpseHandedOff[MAX_GENTITIES];
