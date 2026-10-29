#pragma once
#include "Services.h"
#include <ROCK/Core.h>

// Wounds and blood spatter for every hit on an NPC, in place of the vanilla
// blood decals (Docs/SCISSORS_Redux/docs/BloodAndWounds.md).
//
// Thread model: the native hit handler runs on the thread that processes the
// hit. There Redux lets the vanilla handler play its mist and sound with its
// two decal placements suppressed (thread-local flag), places the wound
// decal in that same context, and copies the hit into a locked queue. The
// game thread (ROCK frame callback) spawns droplets, casts their arcs through
// ROCK's world raycast within its per-frame budget and places the stains.
namespace redux::blood {
    bool install(); // load time, after decals::install
    // Game data ready: binds the wound texture sets of SCISSORS_Redux.esp.
    void bindArt() noexcept;
    void enable(bool value) noexcept;
    void update(Services& services,const rock::api::core::Snapshot& frame) noexcept;
}
