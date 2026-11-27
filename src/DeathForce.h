#pragma once

// The engine throws a killed actor's whole ragdoll along the blow that killed him.
//
// FO4VR 1.2.72 raw disassembly: 140E59AE0 gives the ragdoll a speed of
// force * multiplier / (mass * fDeathForceMassMult + fDeathForceMassBase) along
// the blow. The force comes from 14064EBE0 (damage in XMM0, ranged in DL), called
// once, at 140E59D2B: fDeathForceForceMin to ForceMax over fDeathForceDamageMin
// to DamageMax, or the four Ranged settings for a shot. A shot reaches its largest
// force at 10 damage, so a pistol round throws a body as far as a rifle's, 4 to
// 6 m/s on every body at once. 140E59AE0 runs for a killing blow in the hit
// handling (140E5347F through 140E599C0), for a spell's stored force in the kill
// function (140E04F3D) and for a spell projectile that strikes a dead target
// (141059698).
//
// SCISSORS owns the call at 140E59D2B and lets through RagdollDeathThrow of the
// force, for every actor and every blow, whether SCISSORS drives his ragdoll or
// not. No blow is exempt: a heavy round's own push on the body it strikes is the
// impact push (BulletForce.h), and a round that keeps the whole throw sends a
// body flying under automatic fire.
//
// Thread model: the call runs on whichever thread handles the hit or the kill and
// reads two atomics.
namespace scissors::death_force {
    bool install();                  // Load time; false leaves every throw the engine's.
    void enable(bool value) noexcept;
}
