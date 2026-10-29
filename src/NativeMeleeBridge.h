#pragma once
#include <RE/Bethesda/Actor.h>
#include <RE/NetImmerse/NiAVObject.h>
#include "BladePolicy.h"
#include <cstdint>

namespace redux::native_melee {
    // How a player weapon form strikes physically. Native keeps the game's
    // own hits: automatic melee (continuous damage) and thrown weapons.
    // Blade: knife/sword families with a profiled blade surface. Body: every
    // other weapon, a gun as a bash, and no weapon (form 0) as unarmed.
    enum class Owner { Native, Blade, Body };
    Owner classify(std::uint32_t weaponForm); // Game thread.
    struct Strike {
        RE::Actor* target{}; // Borrowed for this synchronous call only.
        RE::NiAVObject* node{};
        RE::NiPoint3 point{},normal{},velocity{};
        std::uint32_t weaponForm{};
        std::uint32_t weaponSlot{}; // ROCK weapon slot: 0 primary (right), 1 secondary (left)
        bool unarmed{}; // A free hand: the race's unarmed weapon, not an equipped one.
        float damageScale{1}; // physical_melee::damageScale of the stroke's closing speed.
        blade::Stroke stroke{}; // Unknown unless a profiled blade struck.
    };
    bool install();
    void enable(bool);
    // Damage the native HitData held when the impact builder ran, after the
    // stroke's damage scale: before the target's resistances, after weapon,
    // perk and limb scaling.
    struct Damage { float weapon{}, limb{}; };
    bool apply(const Strike&, Damage* damage = nullptr);
    bool isWeaponContact(RE::Actor*,RE::NiAVObject*);
    // The strike whose native hit is running on this thread, if any (the
    // blood handler runs inside it).
    const Strike* activeStrike() noexcept;
    void report(); // Game thread only; consumes rate-limited atomic counters.
}
