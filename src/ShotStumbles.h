#pragma once
#include "Services.h"
#include <RE/NetImmerse/NiPoint.h>
#include <array>
#include <cstdint>

namespace RE { class Actor; }

// Balance of active ragdolls hit by shots (bActiveRagdollShotStumbles).
// Each shot pushes the NPC's body along the shot: a velocity from the hit's
// damage, the share of the struck limb that reaches his balance (body and
// legs most, arms least) and the mass of his ragdoll. He stands as long as
// he can stop over his feet: a standing body stops within v / w0 of where it
// is (its capture point; w0 = sqrt(g / centre-of-mass height)). Pushed past
// his support, his body travels on while braking, and he walks the distance
// it travelled, still facing the way he faced, however late his walk starts;
// quick hits add up, and a push no step can catch knocks him down (the
// native knockdown). The struck limb's own swing is RagdollImpacts'.
//
// Thread model: ROCK's NativeInteraction Update, after the shot impulses and
// outside the world lock. Steps go through movement::lead (Owner::Stumble);
// a hand that grabs him takes over and ends the stumble.
namespace redux::stumbles {
    class Runtime {
    public:
        // One applied shot: travel direction (game axes), damage, struck limb
        // name (null: body), the ragdoll's total mass (kg, 0: unknown).
        void push(RE::Actor* actor,const RE::NiPoint3& direction,float damage,const char* limb,float bodyMass) noexcept;
        void update(const ni::Frame& frame,bool enabled) noexcept;
        // World retire, disconnect and off: every stumble ends.
        void clear() noexcept;
    private:
        struct Body {
            const void* actor{};
            std::uint32_t form{};
            RE::ObjectRefHandle handle{};
            RE::NiPoint3 velocity{};   // horizontal, metres per second
            RE::NiPoint3 start{};      // root position when the steps began
            RE::NiPoint3 owed{};       // metres the push has carried his body since then
            float facing{};            // heading kept while stepping
            float elapsed{},sincePush{},peak{};
            std::uint32_t pushes{};
            bool stepping{};
            // Knocked down: the native push only queues the knockdown, so
            // pushes are ignored until the engine takes him (kFallenSeconds).
            bool fallen{};
        };
        Body* find(const void* actor,std::uint32_t form) noexcept;
        void end(Body& body,RE::Actor* actor,const char* why) noexcept;
        std::array<Body,8> _bodies{};
        float _logBudget{};
    };
}
