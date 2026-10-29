#pragma once
#include <RE/Bethesda/Actor.h>
#include <RE/NetImmerse/NiAVObject.h>
#include <cstdint>

namespace redux::native_melee {
    struct Strike {
        RE::Actor* target{}; // Borrowed for this synchronous call only.
        RE::NiAVObject* node{};
        RE::NiPoint3 point{},normal{},velocity{};
        std::uint32_t weaponForm{};
        std::uint32_t weaponSlot{}; // ROCK weapon slot: 0 primary (right), 1 secondary (left)
    };
    bool install();
    void enable(bool);
    bool apply(const Strike&);
    bool isWeaponContact(RE::Actor*,RE::NiAVObject*);
    void report(); // Game thread only; consumes rate-limited atomic counters.
}
