#pragma once
#include <ROCK/Client.h>
#include <ROCK/Collision.h>
#include <ROCK/Grab.h>
#include <ROCK/Hands.h>
#include <ROCK/NativeInteraction.h>
#include <ROCK/Touch.h>
#include <ROCK/TransformMath.h>
#include "Configuration.h"
#include "Havok.h"
#include "WorldDraw.h"
#include <RE/NetImmerse/NiTransform.h>

namespace scissors::stumbles { class Runtime; }

namespace scissors {
    namespace ni=rock::api::native_interaction;
    namespace math=rock::transform_math;
    using Status=rock::api::Status;
    inline constexpr std::uint32_t kWeaponSlots=rock::api::kMaxWeaponSlots;

    struct Services {
        rock::api::OwnerToken owner{};
        const ni::Api* native{};
        const rock::api::hands::Api* hands{}; // Tracked hand poses and weapon roles for unarmed strikes.
        const rock::api::collision::Api* collision{}; // World raycasts for blood spatter; optional.
        const rock::api::grab::Api* grab{}; // Which hand holds a live NPC, and letting go; optional.
        const rock::api::touch::Api* touch{}; // Hands latch onto power armor wearers; optional.
        // The balance of the NPCs the active ragdoll drives, for what holds
        // one (a hand, a blade). Frame-thread callbacks only.
        stumbles::Runtime* balance{};
        havok::Runtime havok;
        WorldDraw draw;
        Settings settings;
        std::uint64_t configurationRevision{};
        void refreshSettings();
        bool read(std::uint32_t id,havok::BodySample& value) const {return havok.read(id,value);}
    };
    inline RE::NiPoint3 fromApi(const rock::api::Point3& p){return {p.x,p.y,p.z};}
    inline rock::api::Point3 toApi(const RE::NiPoint3& p){return {p.x,p.y,p.z};}
    inline RE::NiTransform fromApi(const rock::api::Transform& value) {return ni::unpackTransform<RE::NiTransform>(value);}
    inline rock::api::Transform toApi(const RE::NiTransform& value) {return ni::packTransform(value);}
}
