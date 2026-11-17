#pragma once
#include <RE/NetImmerse/NiPoint.h>
#include <cstddef>
#include <cstdint>

namespace RE { class Actor; }

// Blood running down the body (TTWVR's runs: DOCS_STORAGE/SCISSORS/17-11-2026/
// TTWVR_Gore/06). A run is one blood front walking across a skinned shape's
// triangles as the shape is posed this frame: downhill is gravity projected
// onto the triangle, it crosses edges into the neighbouring triangle, wanders
// a little, slows and thins as it ages and spends its volume. Its trail is
// painted into the shape's bind space through surface_paint, so what it left
// stays on the skin while new blood follows the body's current pose: raise
// the arm and fresh blood runs toward the elbow.
//
// A run ends where the skin levels out (it pools there), in a hollow or
// crease, at the edge of its shape, when its time or volume is spent, or by
// falling off where the skin faces down (the caller turns that into a drip).
//
// Game thread only.
namespace scissors::body_runs {
    // A run on the actor's skin nearest point (world, within a few units),
    // volume: how far it can run, game units. False when no skin was found
    // or every run is in use.
    bool start(RE::Actor& actor,const RE::NiPoint3& point,float volume,std::uint32_t seed) noexcept;
    // Where a run left the skin, falling (world).
    struct Fall {RE::NiPoint3 point{};std::uint32_t victim{};};
    // Every frame: walks every run dt seconds and writes the falls.
    std::size_t update(float dt,Fall* falls,std::size_t capacity) noexcept;
    // Save load, new game, blood off.
    void clear() noexcept;
}
