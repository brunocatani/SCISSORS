#pragma once
#include "NativeMeleeBridge.h"
#include <RE/NetImmerse/NiPoint.h>
#include <cstdint>

// Blood on the player's weapon from the wounds it opens, kept on that item
// (surface_paint's item paint) wherever it goes: held, holstered and drawn
// again, dropped (ROCK's drop, a blade left lodged in a body), picked up,
// saved and loaded.
//
// Identity: the native item key PAPER, DIAMOND and ROCK's loose item state
// use, {weapon form, inventory owner, ExtraUniqueID}, read from the equipped
// stack in ROCK's primary slot (equipped stack matched by its instance data,
// or the one equipped stack of count 1; ambiguous: no identity) and given an
// ID from the engine's allocator the first time blood lands on it. The
// engine's unique-ID change events move it to {weapon, dropped reference, 0}
// on a drop and between containers; a pickup moves it back when
// ContainerChanged names the reference and the new ID, or names the
// reference alone and the player then holds exactly one stack of that weapon,
// of count 1 (it can be no other). A pickup whose event names no reference
// moves nothing: that weapon's blood stays with the reference it lay on.
//
// Where blood goes, in ROCK's weapon space (the Weapon node's frame), from
// PhysicalMelee's contact and blade frame:
// stab (contact, entry, deep insertion, skewer): a coat round the blade from
//   its tip back to the depth reached (a skewer's whole length), heavier at
//   the tip, cut off in a clean line where the skin stopped it;
// cut: a smear along the struck edge, centred where the edge met him and
//   spanning every strike of the same swing, over the edge and the faces
//   near it;
// blunt and bash: a round splat at the struck point, only when the blow split
//   the skin or landed where fresh blood already lay.
// No runs or drips on weapons: the run machinery walks skinned body meshes
//   only, and a downward smear without a surface walk is not blood running.
// Shooting never bloodies a gun.
//
// Thread model: wounded and the identity event sinks only copy values into
// locked queues (hit thread, engine event threads); update applies them on
// the game thread, which alone touches surface paint and engine objects.
namespace scissors::weapon_blood {
    enum class Kind : std::uint8_t {Stab,Cut,Blunt};
    struct Wound {
        std::uint32_t target{},weaponForm{},slot{},swing{};
        Kind kind{};native_melee::Phase phase{};
        bool split{};          // a blunt blow that split his skin
        float depth{},severity{};
        RE::NiPoint3 point{};  // world, where it struck
        native_melee::WeaponMark mark{};
    };
    // kGameDataReady: verifies the identity natives and registers the event sinks.
    void install() noexcept;
    // Hit thread: a player weapon strike that opened a wound (or drove a blade deeper).
    void wounded(const Wound& wound) noexcept;
    // Game thread, each Blood update before surface paint publishes.
    void update() noexcept;
    // Game thread, first frame of a loaded or new game.
    void clearSession() noexcept;
}
