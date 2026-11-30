#pragma once
#include "Services.h"
#include <RE/NetImmerse/NiPoint.h>
#include <ROCK/Core.h>
#include <cstdint>
#include <span>

namespace RE { class Actor; }

// Blood pools: the blood an NPC's wounds hold runs out onto the ground once
// he lies dead and still. The ground under him is sampled into a heightfield
// with ROCK's Surfaces raycasts, and the blood is a film on that heightfield
// that runs to lower neighbours: it spreads, slows as it thins, runs downhill,
// gathers in hollows and drips off edges. The world pass (world_paint) draws
// each pool's film into the G-buffer, handed over whenever it moves. Drops in
// flight are still meshes, copies of Meshes/SCISSORS/BloodPool.nif.
//
// Thread model: game thread only (the blood update in ROCK's frame callback).
namespace scissors::blood_pools {
    bool install() noexcept; // load time: checks every engine function the pools call
    // kGameDataReady, main thread: loads the pool template once, so no pool
    // reads a file in a frame (the first load took 16 ms on the bench).
    void prepare() noexcept;
    // A bleeding wound on an actor: the world point on his skin now and the
    // blood it lets out, in cubic game units.
    void wounded(RE::Actor& actor,const RE::NiPoint3& point,float volume) noexcept;
    // A stump: the world point where a head, arm or leg was cut off. It pours
    // far faster than a wound (most of it within its jet's ten seconds) and
    // lets out more than a body's wounds can, so the pool under it grows fast.
    void severed(RE::Actor& actor,const RE::NiPoint3& point) noexcept;
    // Steps every pool. Raycasts come out of the caller's per-frame budget;
    // blood turned off removes every pool.
    void update(Services& services,const rock::api::core::Snapshot& frame,std::uint32_t& raycasts,bool enabled) noexcept;
    // Game thread, first frame after a save load or new game: every pool and victim was the old session's.
    void clearSession() noexcept;

    // Blood drops in flight, drawn with the pools' material: each victim's
    // drops are one shape under his root, rebuilt every frame (as a pool
    // build, a new shape each time), each drop a small body stretched along
    // its travel. Game thread, every frame; an empty list removes them all.
    // linked: a stream's piece still joined to the one before it, drawn as a
    // tube from tail to position instead of a drop along its velocity.
    struct AirborneDrop {RE::NiPoint3 position{},velocity{};float size{};std::uint32_t victim{};RE::NiPoint3 tail{};bool linked{};};
    void drawDrops(std::span<const AirborneDrop> drops) noexcept;
}
