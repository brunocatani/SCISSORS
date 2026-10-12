#pragma once
#include <array>
#include <cmath>
#include <cstdint>

namespace redux::physical_melee {
    inline bool suppressesNative(bool enabled,bool player,bool supportedBlade,bool projectile) {
        return enabled&&player&&supportedBlade&&!projectile;
    }
    template<class Node> bool withinEquipmentTree(const Node* hit,const Node* equipmentRoot) {
        if(!equipmentRoot)return false;
        for(unsigned depth=0;hit&&depth<64;++depth,hit=hit->parent)if(hit==equipmentRoot)return true;
        return false;
    }
    // Motion qualifies a stroke; it never substitutes for a current manifold.
    inline constexpr float kMinimumSpeedMeters=1.0f;
    inline constexpr std::uint64_t kMaximumContactAgeMs=100;
    struct Admission {
        bool contact{},bladeSurface{},identityCurrent{},worldCurrent{};
        float speedMeters{};
        std::uint64_t ageMs{};
    };
    inline bool accepts(const Admission& a) {
        return a.contact&&a.bladeSurface&&a.identityCurrent&&a.worldCurrent&&
            a.ageMs<=kMaximumContactAgeMs&&std::isfinite(a.speedMeters)&&
            a.speedMeters>=kMinimumSpeedMeters;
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
