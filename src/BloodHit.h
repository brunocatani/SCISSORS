#pragma once
#include "BladePolicy.h"
#include "BloodArtCatalogue.h"
#include "NativeMeleeBridge.h"
#include <RE/NetImmerse/NiPoint.h>
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace RE { class Actor; class BGSTextureSet; class HitData; class NiAVObject; class TESObjectCELL; }

// One hit as blood works with it, and the cut between blood's two halves.
// Blood.cpp plans and lays wounds, spatter and bleeding from a Hit and reads
// nothing from the engine's forms or actors itself: what it needs from them it
// asks through `host`. BloodEngine.cpp answers from the game and reads each
// native hit into a Hit; the offline lab answers from its own actor and
// describes its hits itself, so both run the same planning.
namespace scissors::blood {
    using Vec=RE::NiPoint3;
    // A strike that opens the skin where it lands (not a blade already inside).
    inline bool opens(native_melee::Phase phase) {
        return phase==native_melee::Phase::Contact||phase==native_melee::Phase::Entry||phase==native_melee::Phase::Draw;
    }
    inline constexpr float kGamePerMeter=69.99f;

    inline Vec add(const Vec& a,const Vec& b){return {a.x+b.x,a.y+b.y,a.z+b.z};}
    inline Vec sub(const Vec& a,const Vec& b){return {a.x-b.x,a.y-b.y,a.z-b.z};}
    inline Vec mul(const Vec& a,float s){return {a.x*s,a.y*s,a.z*s};}
    inline float dot(const Vec& a,const Vec& b){return a.x*b.x+a.y*b.y+a.z*b.z;}
    inline Vec cross(const Vec& a,const Vec& b){return {a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x};}
    inline float length(const Vec& a){return std::sqrt(dot(a,a));}
    inline bool unit(const Vec& value,Vec& out) {
        const float l=length(value);if(!std::isfinite(l)||l<1.0e-4f)return false;
        out=mul(value,1.0f/l);return true;
    }
    inline Vec perpendicular(const Vec& n) {
        Vec out{};unit(cross(std::abs(n.z)<0.9f?Vec{0,0,1}:Vec{1,0,0},n),out);return out;
    }
    // The part of v lying in the surface with unit normal n, as a unit vector.
    inline bool onSurface(const Vec& v,const Vec& n,Vec& out){return unit(sub(v,mul(n,dot(v,n))),out);}
    // xorshift32: spatter shape only, never gameplay state.
    struct Random {
        std::uint32_t state{0x9E3779B9u};
        float next(){state^=state<<13;state^=state>>17;state^=state<<5;return static_cast<float>(state>>8)*(1.0f/16777216.0f);}
        float range(float a,float b){return a+(b-a)*next();}
    };

    // What made a wound decides how it looks, as Blade & Sorcery's damager
    // types do: read from the hit's ammo, the weapon's mod-association
    // keywords (ma_*, which survive mods and leveled copies), a creature's
    // unarmed weapon form, and only then the animation type, which alone
    // misleads (the Super Sledge is a two-handed "sword").
    enum class Cause : std::uint8_t {
        Ballistic,Shotgun,Laser,Plasma,Flame,Syringe,Shrapnel,PlasmaBlast,Bloodless,
        Knife,Sword,Machete,Shishkebab,Axe,Ripper,
        Fist,BoxingGlove,Knuckles,PowerFist,Gauntlet,
        LightBlunt,Blunt,Sledge,SuperSledge,GunBash,
        Bite,SmallBite,Scratch,Claw,Pincer,Sting,Crush,HeavyCrush,None};
    inline constexpr const char* kCauses[]{"ballistic","shotgun","laser","plasma","flame","syringe","shrapnel","plasma blast","bloodless",
        "knife","sword","machete","shishkebab","axe","ripper","fist","boxing glove","knuckles","power fist","gauntlet",
        "light blunt","blunt","sledgehammer","super sledge","gun bash","bite","small bite","scratch","claw","pincer","sting","crush","heavy crush","none"};

    // How a wound is drawn: its art family and size (t across the family's
    // visible range), how the art's top is laid on the skin and how its
    // spatter flies.
    // Lay: Motion along the stroke across the skin (cuts, grazes, rakes);
    // Upright, bleeding down (gunshots); Spin, at random (round marks);
    // Edge along the blade's width (a stab's slit); Across the stroke (the
    // split under a bar or a rifle butt lies along it, across its swing).
    enum class Lay : std::uint8_t {Motion,Upright,Spin,Edge,Across};
    enum class Spray : std::uint8_t {Burn,Cut,Stab,Blunt,Punch,Shot};
    inline constexpr const char* kSprays[]{"burn","cut","stab","blunt","punch","shot"};
    struct Plan {art::Family family{};float t{};Lay lay{};Spray spray{};bool valid{};};

    // One hit, copied on the hit thread for the game thread. Velocity is the
    // striker's (or projectile's) travel in game units per second.
    // weapon and ammo: the forms the native hit carries, logged with its wound.
    // skin: point lies on the posed skin, not on a collision capsule; exit:
    // where a bullet's line leaves the skin; grazes: a bullet that only
    // skimmed it. range: from the attacker, game units (0: unknown).
    // swing: PhysicalMelee's swing of the strike (0: not SCISSORS' strike).
    // damage: the hit's health damage, which sizes the blood it lets out.
    // prior: blows this target took shortly before this one (melee only), which deepen it.
    // humanHead: his race wears the human head (humans and ghouls, not
    // feral ghouls), the only head whose face blunt blows injure (faceBlow).
    // line, lineDirection, lineToSkin: the stroke's line onSkin searched
    // (its start, unit direction) and how far along it the skin begins (the
    // whole search for a line through hair alone): the hair it crossed
    // first bleeds where it did (surface_paint::throughHair).
    // Where a hit landed, as the engine's body part for it says: what a
    // round has to break there besides flesh (leaves).
    enum class Spot : std::uint8_t {Torso,Head,Limb};
    inline constexpr const char* kSpots[]{"torso","head","limb"};
    // BGSBodyPartDefs::LIMB_ENUM: the head's parts are 1, 2, 5 and 16
    // (head, eye, second head part, brain), arms 6 to 9, legs 10 to 15.
    constexpr Spot spotOf(std::uint32_t limb) {
        if(limb==1||limb==2||limb==5||limb==16)return Spot::Head;
        return limb>=6&&limb<=15?Spot::Limb:Spot::Torso;
    }
    struct Hit {
        Vec point,outward,velocity,exit,exitOutward,edge,line,lineDirection;float lineToSkin{};
        // spot: the body part struck. handgun: fired from a weapon with
        // the pistol keyword, which sizes a round the registry does not know.
        Spot spot{};bool handgun{};
        Cause cause{};Plan plan{};blade::Stroke stroke{};native_melee::Phase phase{};
        std::uint32_t target{},weapon{},ammo{},swing{},prior{};float depth{},range{},damage{},bladeWidth{},bladeThickness{};
        bool skin{},exits{},grazes{},ghoul{},humanHead{};
        bool stays{}; // a round that had a body to cross and stopped in it (leaves)
        bool unstruck{}; // blood::entered's stab: no hit thread placed its wound
        // The skin it struck is power armour (surface_paint::plating):
        // it marks the plate (plateDamage) and nothing bleeds: no wound
        // decal, spatter, bleeding site, soak, run, pool or weapon blood.
        bool plated{};
    };

    // Hit thread, inside the caller's decals::SkinSession: one hit read into
    // `hit` (strike: SCISSORS' own melee strike behind it, or null) finds its
    // place on the skin, takes its wound plan, is queued for the game thread
    // and has its wound placed. False when it leaves no wound and no blood.
    bool struck(RE::Actor& target,Hit& hit,const native_melee::Submitted* strike,Random& random);

    // What blood asks the engine. Any thread a hit or the update runs on.
    namespace host {
        // The actor's 3D and cell (either null: nothing is laid on him).
        RE::NiAVObject* skinOf(RE::Actor& actor);
        RE::TESObjectCELL* cellOf(RE::Actor& actor);
        // The actor of a form ID, or null; woundable: only while he can still be wounded (loaded, with 3D).
        RE::Actor* actorOf(std::uint32_t form);
        RE::Actor* woundable(std::uint32_t form);
        std::uint32_t formOf(RE::Actor& actor);
        bool dead(RE::Actor& actor);
        // The clock blood's motion runs on (drops, bleeding, runs), in seconds.
        double seconds();
        bool player(RE::Actor& actor);
        // Machines and Gen 1-2 synths have no skin or blood.
        bool bloodless(RE::Actor& actor);
        // A round's diameter (inches) and energy (ft lb) by its ammunition form; false for one the registry does not know.
        bool round(std::uint32_t ammoForm,float& diameter,float& energy);
        // The wound art of SCISSORS.esp, once artReady: a family's variant.
        bool artReady();
        RE::BGSTextureSet* art(std::size_t family,std::uint32_t variant);
        // One native hit read into `hit`: where, how fast, by what, on whom.
        // True when it is SCISSORS' own melee strike, then copied into `submitted`.
        bool read(RE::Actor& target,RE::HitData& data,float effectDamage,Random& random,Hit& hit,native_melee::Submitted& submitted);
    }
}
