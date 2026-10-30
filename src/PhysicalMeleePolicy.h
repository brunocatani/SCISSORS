#pragma once
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace redux::physical_melee {
    // Physical contact owns every player melee hit it can produce: weapons,
    // gun bashes and unarmed strikes. Projectiles and NPC attacks stay native.
    inline bool suppressesNative(bool enabled,bool player,bool physicallyOwned,bool projectile) {
        return enabled&&player&&physicallyOwned&&!projectile;
    }
    template<class Node> bool withinEquipmentTree(const Node* hit,const Node* equipmentRoot) {
        if(!equipmentRoot)return false;
        for(unsigned depth=0;hit&&depth<64;++depth,hit=hit->parent)if(hit==equipmentRoot)return true;
        return false;
    }
    // Motion qualifies a stroke; it never substitutes for a current manifold.
    // The motion that counts is the closing speed: the striker's tracked
    // velocity into the struck surface along the contact normal (-v.n, n from
    // the target toward the striker), at the moment contact begins.
    //
    // As Blade & Sorcery (Damager.TryHit on collision enter, minimum velocity
    // per material) and PLANCK (per-type hit speed thresholds, a hand-speed
    // floor, a per-target cooldown until contact stops), a stroke is judged
    // only in the first kImpactWindowMs of a contact with an actor; touching,
    // resting or pushing afterwards never strikes. A new judgement needs
    // kSeparationMs without contact (PLANCK hitCooldownTimeStoppedColliding).
    //
    // Floors from the user's melee captures (29 Oct 2026), closing speed in
    // the impact window: knife strikes 1.27-9.6 m/s, pistol bashes 2.7-6.5,
    // touches and grazes 0.15-0.9. A gun only bashes when driven hard; a hand
    // must close faster than a weapon (pushes and touches are not punches).
    enum class Kind : std::uint8_t { Melee, Bash, Hand };
    inline constexpr float kMinimumMeleeClosingSpeedMeters=1.2f;
    inline constexpr float kMinimumBashClosingSpeedMeters=2.5f;
    inline constexpr float kMinimumHandClosingSpeedMeters=1.5f;
    inline constexpr float minimumClosingSpeed(Kind kind) {
        return kind==Kind::Bash?kMinimumBashClosingSpeedMeters:kind==Kind::Hand?kMinimumHandClosingSpeedMeters:kMinimumMeleeClosingSpeedMeters;
    }
    // PLANCK hitRequiredHandSpeedRoomspace over numControllerVelocitySmoothingFrames:
    // the striker's own mean speed, locomotion removed, so turning or walking
    // a held weapon into someone is not a swing.
    inline constexpr float kMinimumStrikerSpeedMeters=1.0f;
    inline constexpr std::size_t kStrikerSpeedFrames=5;
    inline constexpr std::uint64_t kMaximumContactAgeMs=100;
    inline constexpr std::uint64_t kImpactWindowMs=50;
    inline constexpr std::uint64_t kSeparationMs=200;
    struct Admission {
        bool contact{},strikingSurface{},identityCurrent{},worldCurrent{};
        float closingSpeedMeters{};
        std::uint64_t ageMs{};
        Kind kind{Kind::Melee};
        float strikerSpeedMeters{};
    };
    inline bool accepts(const Admission& a) {
        return a.contact&&a.strikingSurface&&a.identityCurrent&&a.worldCurrent&&
            a.ageMs<=kMaximumContactAgeMs&&std::isfinite(a.closingSpeedMeters)&&
            a.closingSpeedMeters>=minimumClosingSpeed(a.kind)&&
            std::isfinite(a.strikerSpeedMeters)&&a.strikerSpeedMeters>=kMinimumStrikerSpeedMeters;
    }
    // The native damage multiplier of a stroke, applied where the engine
    // applies an attack's own damage multiplier (HitData health and physical
    // damage before resistances, perks and criticals). Full native damage at
    // the closing speed of a firm deliberate swing; a tap at the admission
    // floor does about a third, a hard swing up to half again.
    inline constexpr float kFullDamageClosingSpeedMeters=2.5f;
    inline constexpr float kMaximumDamageScale=1.5f;
    inline float damageScale(float closingSpeedMeters) {
        if(!std::isfinite(closingSpeedMeters)||closingSpeedMeters<=0)return 0;
        const float scale=closingSpeedMeters/kFullDamageClosingSpeedMeters;
        return scale<kMaximumDamageScale?scale:kMaximumDamageScale;
    }
    // A blade driven home deals one full native hit however slowly it went in,
    // as Blade & Sorcery's insertion damage (penetrationDamage) is flat.
    inline constexpr float kInsertionDamageScale=1.0f;
    // Blade & Sorcery's bad-angle blunt fallback (badAngleDamage): a blade
    // landing flat or moving backwards along itself is a weak blunt hit.
    inline constexpr float kFlatDamageScale=0.25f;
    // One judgement per contact with an actor (any limb), by contact time:
    // a qualified contact within kImpactWindowMs of the contact's start
    // strikes once; the contact ends after kSeparationMs without one.
    class ContactEpisodes {
        struct Slot {std::uint32_t actor{};std::uint64_t first{},last{};bool hit{};};
        std::array<Slot,16> _slots{};
    public:
        void clear(){_slots={};}
        bool visit(std::uint32_t actor,std::uint64_t timeMs,bool qualified) {
            if(!actor||!timeMs)return false;
            Slot* slot=nullptr;
            for(auto& value:_slots) {
                if(value.actor&&timeMs>=value.last&&timeMs-value.last>kSeparationMs)value={};
                if(value.actor==actor)slot=&value;
            }
            if(!slot)for(auto& value:_slots)if(!value.actor){slot=&value;value={actor,timeMs,timeMs,false};break;}
            if(!slot)return false;
            if(timeMs>slot->last)slot->last=timeMs;
            if(!qualified||slot->hit||timeMs<slot->first||timeMs-slot->first>kImpactWindowMs)return false;
            slot->hit=true;return true;
        }
    };
}
