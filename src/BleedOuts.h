#pragma once
#include "Services.h"
#include <ROCK/Core.h>
#include <cstdint>

namespace RE { class Actor; }

// An NPC who loses an arm or a leg (any dismemberment, Dismemberments.h) bleeds out: his health
// drains to nothing over seconds (a leg's artery faster than an arm), through
// the engine's own damage call with the player as attacker, so his death,
// essential protection, kill credit and aggression stay the engine's. Each
// further severed limb adds its own bleed. The blow that ends him is the
// bleed, which death_voices hears as a loud death, so the death fall fights it
// for long. Hits meanwhile still take their health and only shorten it.
//
// Thread model: severed may be called from any thread (a locked list). update
// runs on the frame callback's thread, where SCISSORS' native hits run, outside
// any physics lock. Bleeds pause while the wound test mode (DebugInvincibleNpcs)
// promises that NPCs take no damage, and end with disconnect.
namespace scissors::bleed_outs {
    // Load time: checks the engine's damage function.
    bool install();
    // A living NPC lost this limb (the engine's body-part type).
    void severed(RE::Actor* target,std::uint32_t limb) noexcept;
    void update(Services& api,const rock::api::core::Snapshot& frame) noexcept;
    void clear() noexcept;
}
