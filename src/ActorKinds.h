#pragma once
#include "Services.h"
#include <cstdint>

namespace RE { class Actor; }

// How SCISSORS treats a living actor's body, from his race's own data, so
// DLC and mod races sort themselves: the race's size class (RACE DATA, the
// one the engine uses for size-based rules) and its actor-type keywords.
namespace scissors::actor_kinds {
    enum class Kind : std::uint8_t {
        // Humans (children included), ghouls, super mutants, synths and small
        // or medium creatures (dogs, cats, mole rats, insects): active ragdoll
        // drives his own ragdoll.
        Ragdoll,
        // Machines (ActorTypeRobot, ActorTypeTurret, ActorTypeLibertyPrime),
        // races sized Large or Extra Large (deathclaws, yao guai, brahmin,
        // behemoths, mirelurk queens) and power armor wearers: his limbs stay
        // keyframed SCISSORS bodies the hand latches onto without moving him.
        Heavy,
        // No race to read: neither, until he has one.
        Unknown,
    };
    // The race's kind alone.
    [[nodiscard]] Kind ofRace(const RE::Actor* actor);
    // The race's kind, Heavy while he wears power armor. Update callback only
    // (power armor reads ROCK's Grab interface).
    [[nodiscard]] Kind classify(const Services& api,RE::Actor* actor);
    [[nodiscard]] const char* name(Kind kind) noexcept;
}
