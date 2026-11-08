#pragma once
#include <cstdint>

namespace RE { class TESAmmo; class BGSProjectile; }

// A ballistic round pushes what it strikes with its caliber's force.
//
// The engine's own impact push (Projectile 0x14105A780, called once from
// ProcessImpacts at 0x14105181C) gives a dynamic body it strikes a point impulse
// at the impact, along the round's travel, of its gameplay impulse settings times
// the force of the projectile record. Vanilla records carry 3 to 8 for every
// caliber. Flying BRICKS rewrites its own records' force per caliber, and with
// an active ragdoll that push is what makes a limb whip with the round: a
// measured chest hit spun at 18 rad/s with force 16 and 7 with force 8.
//
// Without Flying BRICKS, the call site goes through SCISSORS, which hands the
// engine's push a stand-in projectile whose record carries the caliber's force
// from Flying BRICKS' table, keyed by the round's ammunition (Projectile+0x248).
// Everything else is the engine's: the conditions, the layer and mass scaling,
// the world lock and the timing. No record is changed. With Flying BRICKS loaded,
// the call site passes straight through, because its records already carry it.
//
// Thread model: the push runs on whichever thread processes projectile impacts;
// it reads the table (written once at kGameDataReady, before any game loads)
// and two atomics.
namespace scissors::bullet_force {
    bool install();             // Load time; false leaves every round's push to the engine.
    void bindAmmunition();      // kGameDataReady, on the main thread.
    void enable(bool value) noexcept;
    // The force the engine's push uses for a round of this ammunition fired as this record.
    float effectiveForce(const RE::TESAmmo* ammo,const RE::BGSProjectile* record) noexcept;
}
