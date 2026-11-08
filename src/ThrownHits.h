#pragma once
#include <cstdint>

namespace RE { class HitData; }

// Hits from what the player throws, reported by the engine.
//
// An actor's character controller records every hurtful body that touches it
// (141E24560: contact point, normal, velocity, collision object). The actor's
// movement update turns each record into a HitData (140E37500), whose builder
// (141043740) finds the struck limb by a ray through the actor's own bodies,
// and queues it as a hit. SCISSORS leaves that chain to the engine and supplies
// only what it gets wrong for a throw: the hurtful test refuses bodies under
// fPhysicsDamage1Mass (10), the damage needs 500 game units/s and knows nothing
// of the item, the limb ray follows the capsule's normal instead of the throw,
// and the hit has no attacker.
//
// ROCK's Grab events say which references left the player's hands; grenades
// and mines stay with their own impact path.
//
// Thread model: grabbed and released run on ROCK's frame thread, and clear when
// SCISSORS disconnects. The hurtful test runs on Havok step threads and the builder
// on actor movement threads, reading the table's atomics; struckLock guards each
// throw's list of struck actors.
namespace scissors::thrown_hits {
    bool install(); // Load time, after native_melee::install; false leaves throws to the engine.
    void grabbed(bool left,std::uint32_t referenceForm) noexcept;
    void released(bool left,std::uint32_t referenceForm) noexcept;
    void clear() noexcept;
    // Any thread: the hit came from an object the player threw.
    bool isThrown(const RE::HitData& data) noexcept;
}
