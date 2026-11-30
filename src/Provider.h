#pragma once
#include <RE/NetImmerse/NiPoint.h>
#include <cstdint>

// SCISSORS' public interfaces (include/SCISSORS: Events, Actors, Hits) and
// the one place the rest of SCISSORS tells them what happened.
//
// Thread model: every function here may be called from any thread except
// dispatch. A raise only queues the event and updates the published actor
// state under one lock; subscribers are called from dispatch alone, on the
// frame thread, outside every lock, so a callback never runs inside a physics
// step, an engine hit or another SCISSORS lock. hand: 0 right, 1 left.
namespace scissors::provider {
    void held(std::uint32_t actor,std::uint32_t hand,std::int32_t bodyPart) noexcept;
    void released(std::uint32_t actor,std::uint32_t hand) noexcept;
    void bladeEntered(std::uint32_t actor,std::uint32_t weaponSlot,std::uint32_t weaponForm,std::int32_t bodyPart,const RE::NiPoint3& wound,bool resumed) noexcept;
    void bladeLeft(std::uint32_t actor,std::uint32_t weaponSlot,std::uint32_t weaponForm,float deepest,bool lodged) noexcept;
    // striker: the weapon slot, or the hand of an unarmed blow.
    void struck(std::uint32_t actor,std::int32_t bodyPart,const RE::NiPoint3& point,float damage,std::uint32_t weaponForm,std::uint32_t striker,bool unarmed) noexcept;
    void thrownHit(std::uint32_t actor,std::int32_t bodyPart,const RE::NiPoint3& point,float damage,std::uint32_t itemForm) noexcept;
    void severed(std::uint32_t actor,std::int32_t bodyPart,bool alive) noexcept;
    void bleedingStarted(std::uint32_t actor,std::int32_t bodyPart,float seconds) noexcept;
    void bleedingEnded(std::uint32_t actor,bool died) noexcept;
    void knockedDown(std::uint32_t actor,float force) noexcept;

    // Frame thread, once a frame: hands the queued events to their subscribers.
    void dispatch() noexcept;
    // A save load or new game: queued events and every actor's state were the old game's.
    void clearSession() noexcept;

    // What another mod said of a hit before the engine processed it (Hits).
    struct HitNote {bool noWound{},hasEffectDamage{};float effectDamage{};};
    // The thread that processes the hit: the oldest note of this target at
    // this impact location, at most half a second old. It is used up.
    bool takeHitNote(std::uint32_t target,const RE::NiPoint3& location,HitNote& note) noexcept;
}
