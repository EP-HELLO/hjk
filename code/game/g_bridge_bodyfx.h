#pragma once

// ---------------------------------------------------------------------------
// UE5 bridge — receiver levels (pillar_05 body-FX lane)
//
// A shocked or drained body never records who did it, so the level of the power acting on it is
// written here where the hit happens (wp_saber.cpp) and packed into bodyFXBits by cgame
// (CG_BridgeStampBodyFX). Push needs no entry: cgame reads the pusher through forcePuller.
//
// PARALLEL ARRAYS BY DESIGN: gentity_t is savegame-serialized, so nothing may be added to it.
// Not saved: after a load a level reads 0 until the next hit. Cleared in G_FreeEntity and InitGame.
// ---------------------------------------------------------------------------

#include "../qcommon/q_shared.h"   // MAX_GENTITIES

extern int g_bridgeShockLevel[MAX_GENTITIES];   // attacker's FP_LIGHTNING level at the last hit
extern int g_bridgeDrainLevel[MAX_GENTITIES];   // drainer's FP_DRAIN level when the drain took hold
// Ranged drain (ForceDrainDamage) leaves no flag on the victim, so the bridge holds it DRAINED
// until this level.time after each hit. Hits land every 200 ms (ForceShootDrain debounce).
extern int g_bridgeDrainHitTime[MAX_GENTITIES];
#define BRIDGE_DRAIN_HIT_HOLD_MS 350
