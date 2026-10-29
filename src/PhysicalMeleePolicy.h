#pragma once
#include <array>
#include <cmath>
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
    // the target toward the striker). Total speed let a weapon sliding along a
    // body, or pulled out of it, strike: replays of the user's melee captures
    // (29 Oct 2026) had admitted contacts at 82-86 degrees to the surface
    // closing at 0.06-0.31 m/s, while every deliberate swing closed at
    // 0.93 m/s or more (median 2.2). A hand must close faster than a weapon:
    // pushes and touches are not punches.
    inline constexpr float kMinimumClosingSpeedMeters=0.8f;
    inline constexpr float kMinimumHandClosingSpeedMeters=1.5f;
    inline constexpr std::uint64_t kMaximumContactAgeMs=100;
    struct Admission {
        bool contact{},strikingSurface{},identityCurrent{},worldCurrent{};
        float closingSpeedMeters{};
        std::uint64_t ageMs{};
        float minimumClosingSpeedMeters{kMinimumClosingSpeedMeters};
    };
    inline bool accepts(const Admission& a) {
        return a.contact&&a.strikingSurface&&a.identityCurrent&&a.worldCurrent&&
            a.ageMs<=kMaximumContactAgeMs&&std::isfinite(a.closingSpeedMeters)&&
            a.closingSpeedMeters>=a.minimumClosingSpeedMeters;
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
    // Latch the actor, not each bone. Compound/duplicate callbacks cannot turn
    // a single continuous contact into repeated health or limb damage.
    class ContactEpisodes {
        struct Slot {std::uint32_t actor{};std::uint64_t lastFrame{};bool hit{};};
        std::array<Slot,16> _slots{};
    public:
        void clear(){_slots={};}
        bool visit(std::uint32_t actor,std::uint64_t frame,bool qualified) {
            if(!actor||!frame)return false;
            Slot* slot=nullptr;
            for(auto& value:_slots) {
                if(value.actor&&frame>value.lastFrame&&frame-value.lastFrame>2)value={};
                if(value.actor==actor)slot=&value;
            }
            if(!slot)for(auto& value:_slots)if(!value.actor){slot=&value;value.actor=actor;break;}
            if(!slot)return false;
            slot->lastFrame=frame;
            if(!qualified||slot->hit)return false;
            slot->hit=true;return true;
        }
    };
}
