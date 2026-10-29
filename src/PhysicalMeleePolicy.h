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
    // A hand must move faster than a weapon: gentle touches and pushes are
    // not punches.
    inline constexpr float kMinimumSpeedMeters=1.0f;
    inline constexpr float kMinimumHandSpeedMeters=2.0f;
    inline constexpr std::uint64_t kMaximumContactAgeMs=100;
    struct Admission {
        bool contact{},strikingSurface{},identityCurrent{},worldCurrent{};
        float speedMeters{};
        std::uint64_t ageMs{};
        float minimumSpeedMeters{kMinimumSpeedMeters};
    };
    inline bool accepts(const Admission& a) {
        return a.contact&&a.strikingSurface&&a.identityCurrent&&a.worldCurrent&&
            a.ageMs<=kMaximumContactAgeMs&&std::isfinite(a.speedMeters)&&
            a.speedMeters>=a.minimumSpeedMeters;
    }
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
