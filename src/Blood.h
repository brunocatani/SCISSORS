#pragma once
#include "Services.h"
#include <RE/NetImmerse/NiPoint.h>
#include <ROCK/Core.h>
#include <cstdint>

namespace RE { class Actor; class HitData; class TBO_InstanceData; class TESObjectWEAP; }

// Wounds and blood spatter for every hit on an NPC, on top of the vanilla
// blood decals.
//
// Thread model: actor_hits calls onHit on the thread that processes the hit,
// after the vanilla handler placed its own decals, mist and sound. There SCISSORS
// places the wound decal in the same context and copies the hit into a locked
// queue. The game thread (ROCK frame callback) spawns droplets, casts their
// arcs through ROCK's world raycast within its per-frame budget and places
// the stains.
namespace scissors::blood {
    bool install(); // load time, after actor_hits::install and decals::install
    // Hit thread: one hit on an actor, after the vanilla handler, which took
    // vanillaHandlerTicks (QueryPerformanceCounter) for the profile report.
    void onHit(RE::Actor* target,RE::HitData* data,std::int64_t vanillaHandlerTicks) noexcept;
    // Game data ready: binds the wound texture sets of SCISSORS.esp.
    void bindArt() noexcept;
    void enable(bool value) noexcept;
    // CraterMeshCuts: new craters also cut his mesh (body_cuts) and show the gore inside (gore_insides). Game thread.
    void enableCraterCuts(bool value) noexcept;
    void update(Services& services,const rock::api::core::Snapshot& frame) noexcept;
    // A closed swing across an actor (PhysicalMelee): its first and last
    // contact and the latest contact normal (out of him), world space now,
    // its contact count and how long it lasted. A cut its strike left waiting
    // is laid from start to end on the next update. Any thread.
    struct SwingPath {
        std::uint32_t swing{},target{},contacts{};
        RE::NiPoint3 start{},end{},normal{};
        std::uint64_t milliseconds{};
    };
    void swingPath(const SwingPath& path) noexcept;
    // The engine dismembered this limb (the engine's body-part type) of this
    // actor (dismemberments): the stump bleeds from the bone it was cut at. Any thread.
    void severed(std::uint32_t target,std::uint32_t limb) noexcept;
    // Cuts rather than clubs, by the keywords and animation types wounds read,
    // so other mods' blades count. Any thread after game data ready.
    bool bladed(const RE::TESObjectWEAP* weapon,const RE::TBO_InstanceData* instance) noexcept;
    // Game thread, first frame after a save load or new game: queued hits, flying drops, stains,
    // cuts waiting for their swing and every pool belong to actors of the old session.
    void clearSession() noexcept;
}
