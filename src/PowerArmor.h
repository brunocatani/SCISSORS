#pragma once
#include "Services.h"
#include "PowerArmorShells.h"
#include <RPS/Runtime/Shape.h>
#include <array>
#include <cstdint>

namespace RE { class Actor; }

// A living actor in power armor is a walking tank: his limb bodies take the
// suit's hulls (PowerArmorShells.h) instead of the thin native capsules, his
// ragdoll is never driven, and a hand latches onto him without moving him.
// Everything here runs in ROCK's NativeInteraction Update callback.
namespace scissors::power_armor {
    struct Wearing {
        bool inArmor{};
        std::uint8_t pieces{}; // bit per shells::Region
        [[nodiscard]] bool covers(shells::Region region) const {return (pieces>>static_cast<unsigned>(region))&1u;}
        bool operator==(const Wearing&) const=default;
    };

    // ROCK's classification (Grab queryPowerArmorTarget, the engine's own
    // in-power-armor test) and the pieces worn: biped slots 30 (helmet) and
    // 41-45 (torso, arms, legs) holding armor with ArmorTypePower. Without
    // ROCK's Grab interface nobody counts as in power armor.
    [[nodiscard]] Wearing worn(const Services& api,RE::Actor* actor);
    [[nodiscard]] bool inArmor(const Services& api,RE::Actor* actor);

    // The hulls of a wearer's collision bodies, built once per hull and kept
    // until the world retires. Bodies hold their own reference to a shape.
    class Shells {
    public:
        // The hull for the body on node `body` for what is worn; nullptr where
        // the native shape stays (a head without a helmet, a body with no hull).
        [[nodiscard]] const void* shape(const Services& api,const char* body,const Wearing& wearing);
        void clear() noexcept;
    private:
        std::array<RPS::Runtime::Physics::ShapeHandle,shells::kShells.size()*2> _shapes{};
        std::array<bool,shells::kShells.size()*2> _failed{};
    };
}
