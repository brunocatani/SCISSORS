#pragma once
#include <RE/NetImmerse/NiPoint.h>
#include <cstddef>
#include <cstdint>
#include <span>

// The game's own blood squirts where they fly, so SCISSORS stains every
// surface they visibly land on. The impact effects of a blood hit carry
// AddOn nodes; each blood addon (ADDN) with a master particle system is one
// world-space BSMasterParticleSystem the engine keeps per addon index and
// every impact emits into (1402C7D00 -> 1402C7570 -> 141D580A0). Its child
// particle systems are read under the spin lock their own update holds.
//
// Thread model: bind at game data ready on the main thread; sample on the
// game thread (ROCK frame callback). No state is kept between calls but the
// bound addon indices and the verified engine entries.
namespace scissors::vanilla_blood {
    struct Particle {
        RE::NiPoint3 position{},velocity{}; // game units, units per second
        std::uintptr_t system{};            // the particle system it lives in, identity only
        std::uint32_t key{};                // its lifespan's bits: constant for the particle's life
    };
    // Game data ready: finds the master blood addons and verifies the engine entries.
    void bind() noexcept;
    // Game thread: the live particles of the game's blood addons, up to out.size().
    std::size_t sample(std::span<Particle> out) noexcept;
}
