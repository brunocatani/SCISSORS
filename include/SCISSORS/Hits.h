#pragma once
#include "Abi.h"

#pragma pack(push, 8)
namespace scissors::api::hits {
    inline constexpr InterfaceId kInterfaceId = InterfaceId::Hits;
    inline constexpr std::uint32_t kMajor = 1;
    inline constexpr std::uint32_t kMinor = 0;

    /*
     * SCISSORS sizes a hit's wound, blood and physical push by the hit's
     * health damage. A mod that rewrites damage sometimes has to put a number
     * there that says something else: a token so the engine still plays the
     * impact of a round the armor held, or the target's whole health so a
     * lethal hit kills. A note tells SCISSORS what the hit really was.
     *
     * The note is matched to the engine's hit by its target and impact
     * location (within half a game unit), and is used once, by the first such
     * hit within half a second. Write it while the hit is being built, after
     * the engine has set the hit's impact location and before the actor takes
     * the hit.
     */
    enum class HitFlag : std::uint32_t
    {
        None = 0,
        // The hit broke no skin (armor held it): no wound, no blood.
        NoWound = 1u << 0,
        // effectDamage is set: it sizes the wound, the blood and the push in
        // place of the hit's health damage.
        EffectDamage = 1u << 1,
    };

    struct HitNote
    {
        std::uint32_t size{ sizeof(HitNote) };
        std::uint32_t version{ 1 };
        std::uint32_t targetFormId{ 0 };
        std::uint32_t flags{ 0 };
        // The hit's impact location (HitData's), world space, game units.
        Point3 location{};
        // Health damage the hit would deal by its own force; finite, >= 0.
        float effectDamage{ 0.0f };
    };

    struct Api
    {
        static constexpr InterfaceId interfaceId = kInterfaceId;
        static constexpr std::uint32_t majorVersion = kMajor;
        static constexpr std::uint32_t minorVersion = kMinor;
        // Any thread. The note is copied.
        Status(SCISSORS_CALL* noteHit)(const HitNote* note) noexcept;
    };

    static_assert(sizeof(HitNote) == 32 && sizeof(Api) == 8);
}
#pragma pack(pop)
