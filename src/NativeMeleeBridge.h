#pragma once
#include <RE/Bethesda/Actor.h>
#include <RE/NetImmerse/NiAVObject.h>
#include "BladePolicy.h"
#include <cstdint>

namespace scissors::native_melee {
    // How a player weapon form strikes physically. Native keeps the game's
    // own hits: automatic melee (continuous damage) and thrown weapons.
    // Blade: knife/sword families with a profiled blade surface, and every
    // other hand-held melee weapon whose record does not make it a club (it
    // is then measured for a blade). Body: a melee weapon whose impact data
    // set is one of the game's club sets, hand-to-hand weapons, and no
    // weapon (form 0) as unarmed. Bash: a gun (or any other non-melee
    // weapon) struck with its whole body as a bash.
    enum class Owner { Native, Blade, Body, Bash };
    // instance: the weapon's instance data when known (its mods can change
    // the impact data set); the form's own data otherwise. Game thread.
    Owner classify(std::uint32_t weaponForm,const RE::TBO_InstanceData* instance=nullptr);
    // As classify, with the instance data of the player's weapon in that
    // ROCK weapon slot when it is this form. Game thread.
    Owner classifyEquipped(std::uint32_t weaponForm,std::uint32_t weaponSlot);
    // The weight of the player's weapon in that ROCK weapon slot: its instance
    // data's when it is this form (its mods can change it), else the form's
    // own. Zero for no weapon. Game thread.
    float equippedWeight(std::uint32_t weaponForm,std::uint32_t weaponSlot);
    // A stroke's contact; a blade already inside driven past the part's deep
    // depth or out through its far side, or a blade that entered without a
    // stroke (BladePenetration); a blade's edge drawn along the skin.
    enum class Phase : std::uint8_t { Contact, Deep, Skewer, Entry, Draw };
    // Where a weapon met him, in ROCK's weapon space (the weapon root's frame,
    // the space ROCK builds the weapon's bodies and blade sources in), for the
    // blood his wound leaves on the weapon (weapon_blood). weapon: contact is
    // set; blade: a profiled or measured blade's centre line (tip, unit axis
    // toward it, unit edge axis), length, width across the edges and thickness.
    struct WeaponMark {
        bool weapon{},blade{};
        RE::NiPoint3 contact{},tip{},axis{},edge{};
        float length{},width{},thickness{};
    };
    struct Strike {
        RE::Actor* target{}; // Borrowed for this synchronous call only.
        RE::NiAVObject* node{};
        // Insertions: point is the entry and normal points back out along the blade.
        RE::NiPoint3 point{},normal{},velocity{};
        std::uint32_t weaponForm{};
        std::uint32_t weaponSlot{}; // ROCK weapon slot: 0 primary (right), 1 secondary (left)
        bool unarmed{}; // A free hand: the race's unarmed weapon, not an equipped one.
        float damageScale{1}; // physical_melee::damageScale of the stroke's closing speed.
        blade::Stroke stroke{}; // Unknown unless a profiled blade struck.
        bool sever{}; // Dismember the struck limb after the hit, by the engine's own rules.
        RE::NiPoint3 edge{}; // Unit, across a profiled blade's edges (its width); zero otherwise.
        Phase phase{};
        float depth{}; // Insertions: how far the tip is past the entry, game units.
        std::uint32_t swing{}; // PhysicalMelee's swing this strike belongs to; 0 for none.
        // A blade's full width across its edges and its thickness, game units; zero for anything else.
        float bladeWidth{},bladeThickness{};
        // The blade that struck: its profile's family, or the one its measured
        // length gives a blade no profile matches; None for anything else.
        blade::Family family{};
        WeaponMark mark{};
        bool crush{}; // A heavy club's blow hard enough to burst a head (physical_melee::crushes): the struck head explodes after the hit.
    };
    bool install();
    void enable(bool);
    // Damage the native HitData held when the impact builder ran, after the
    // stroke's damage scale: before the target's resistances, after weapon,
    // perk and limb scaling.
    struct Damage { float weapon{}, limb{}; };
    bool apply(const Strike&, Damage* damage = nullptr);
    bool isWeaponContact(RE::Actor*,RE::NiAVObject*);
    // The engine's body part type (BGSBodyPartDefs) of the part this node of the actor belongs to; -1 when it
    // maps to none or the bridge is not installed. Game thread.
    std::int32_t bodyPart(RE::Actor*,RE::NiAVObject*);
    // A strike apply() submitted, without its borrowed pointers. The actor hit
    // processing (140E526D0, where the blood handler runs) can run after
    // apply() returns: wounds were logged 6-10 ms after their strikes
    // (29 Oct 2026), when the submitting call is gone.
    struct Submitted {
        std::uint32_t target{};
        RE::NiPoint3 point{},normal{},velocity{},edge{};
        bool unarmed{};
        blade::Stroke stroke{};
        Phase phase{};
        float depth{};
        std::uint32_t swing{};
        float bladeWidth{},bladeThickness{};
        // The striker: a ROCK weapon slot, or the hand (0 right, 1 left) for unarmed.
        std::uint32_t weaponSlot{},weaponForm{};
        WeaponMark mark{};
        blade::Family family{}; // Strike's
    };
    // Any thread: the latest strike on this actor whose point is the hit's
    // impact location (the impact builder writes it from the strike), at most
    // half a second old.
    bool submitted(std::uint32_t target,const RE::NiPoint3& location,Submitted& result) noexcept;
    void report(); // Game thread only; consumes rate-limited atomic counters.
}
