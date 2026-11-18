#pragma once

// The game's own blood spray on an NPC hit, hidden while SCISSORS' drops
// carry the blood (HideVanillaBloodSpray with BloodEffects).
//
// Two engine paths play it, both through the impact effect spawner
// (140722870, or 140722A80 with a rotation matrix): the actor's blood handler
// (140DF56F0, call 140DF6147) plays its blood impact model, and a projectile's
// impact (141059FB0, calls 14105A51E and 14105A4E4) plays its weapon impact
// model for the material it struck, the flesh spray when that is an actor.
// The hooks skip those calls; the handler's skinned decal and its wall splat
// behind the actor, and the projectile's sound and decals, stay the engine's.
//
// Thread model: the spawner is called on whichever thread runs the hit or the
// impact; the hooks read one atomic.
namespace scissors::vanilla_spray {
    bool install();             // Load time; false leaves the game's spray on.
    void enable(bool value) noexcept;
}
