#pragma once
#include "NativeMeleeBridge.h"
#include "Services.h"
#include <RE/NetImmerse/NiPoint.h>
#include <cstdint>

// Blood on the player's weapons from the wounds they open, kept on that item
// (surface_paint's item paint) wherever it goes: held, holstered and drawn
// again, dropped (ROCK's drop, a blade left lodged in a body), picked up
// into a hand, saved and loaded. A dropped weapon picked up into the
// inventory instead loses its blood. Both ROCK weapon slots take it: the primary under the
// first-person skeleton's Weapon node, the second under WeaponLeft.
//
// Identity: the native item key PAPER, DIAMOND and ROCK's loose item state
// use, {weapon form, inventory owner, ExtraUniqueID}, read from the equipped
// stack of the slot's equip index (equipped stack matched by its instance data,
// or the one equipped stack of count 1; ambiguous: no identity) and given an
// ID from the engine's allocator the first time blood lands on it. The
// engine's unique-ID change events move it to {weapon, dropped reference, 0}
// on a drop and between containers. A pickup by the player (a unique-ID move
// from a dropped reference, or ContainerChanged) moves it back only into a
// hand: within a second the weapon must be equipped in a ROCK slot, as the
// stack the event named, or else as the one equipped stack of it with no
// blood yet; a weapon that went into the inventory loses its blood. A pickup
// whose event names no reference is the dropped copy a hand had pulled,
// caught or held within two seconds, when that is one copy and its reference
// has left the world; any other moves nothing, and that weapon's blood stays
// with the reference it lay on.
//
// Floor blood: world stains are painted over whatever lies in them, so a
// weapon lying in blood shows it without owning any. When a hand takes a loose
// weapon (ROCK's hand interaction state: selecting or touching, then pulling,
// catching or holding), the stains it rested in are laid on it as its own
// blood, where each lay on it, at each stain's age. Blood pools are not taken.
//
// Where blood goes, in ROCK's weapon space (the slot's equipment node's
// frame), from PhysicalMelee's contact and blade frame:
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
// The player's hands (his own skinned shapes, FRIK's body: bare hands,
// gloves, sleeves; surface paint classes each by what he wears there) take
// blood, laid near the point on his skin nearest where it happened, never on
// his hair, and never as a wound (Blood leaves the player unwounded):
// knuckles: a bare-fist strike that split the skin or landed on fresh blood;
// palm and fingers: a hand touching an NPC (any palm or finger contact
//   PhysicalMelee records, a strike or not) or holding one (ROCK's grab, at
//   its surface anchor, checked twice a second), where fresh blood or an open
//   wound lies on his skin (surface_paint::wetBloodAt);
// the weapon hand, a little: a stab driven to the guard (a skewer, or a depth
//   within kGuardShare of the blade's length), at the guard.
// Hand blood ages as all blood does and stays until its slot gives way; it
// saves with the body paint (BPNT, the player as a saved form).
//
// Thread model: wounded, handTouch and the identity event sinks only copy
// values into locked queues (hit thread, ROCK's update thread, engine event
// threads); update applies them on the game thread, which alone touches
// surface paint and engine objects.
namespace scissors::weapon_blood {
    enum class Kind : std::uint8_t {Stab,Cut,Blunt};
    struct Wound {
        std::uint32_t target{},weaponForm{},slot{},swing{};  // slot: the ROCK weapon slot, or the hand (0 right, 1 left) when hand is set
        Kind kind{};native_melee::Phase phase{};
        bool hand{};           // a free hand's strike (bare fist): blood on its knuckles, not a weapon
        bool split{};          // a blunt blow that split his skin
        float depth{},severity{};
        RE::NiPoint3 point{};  // world, where it struck
        native_melee::WeaponMark mark{};
    };
    // kGameDataReady: verifies the identity natives and registers the event sinks.
    void install() noexcept;
    // Hit thread: a player weapon or fist strike that opened a wound (or drove a blade deeper).
    void wounded(const Wound& wound) noexcept;
    // Any thread: a palm or finger of the player's hand (0 right, 1 left) touching this actor at point (world).
    void handTouch(std::uint32_t target,const RE::NiPoint3& point,std::uint32_t hand) noexcept;
    // Game thread, each Blood update before surface paint publishes.
    void update(Services& services) noexcept;
    // Game thread, first frame of a loaded or new game.
    void clearSession() noexcept;
}
