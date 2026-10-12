#pragma once
#include "Services.h"
#include "NpcCollisionSource.h"
#include <RE/Bethesda/BSPointerHandle.h>
#include <array>

namespace redux {
    class NpcCollision {
        struct Limb {
            ni::BodyIdentity source{};
            Body body;
            std::array<char,40> name{};
            bool enabled{},failed{},seen{};
        };
        struct Actor {
            RE::ActorHandle handle{};
            std::uint32_t form{};
            std::uintptr_t root{};
            std::array<Limb,npc::kBodyCapacity> limbs{};
        };
        std::array<Actor,npc::kActorCapacity> _actors{};
        std::uintptr_t _world{};
        float _discovery{},_sourceAge{},_logInterval{};
        std::size_t _lastActive{},_lastPooled{};
        std::uint32_t _driveFailures{},_staleSuppressions{};
        std::array<ni::BodyVisual,ni::kMaxVisualBodies> _visuals{};
        void release(Services&,Actor&);
        void discover(Services&,const ni::Frame&);
        void scan(Services&,Actor&,RE::NiAVObject*);
    public:
        bool resolveSupplement(Services&,std::uint32_t,RE::ActorHandle&,ni::BodyIdentity&) const;
        void clear(Services&);
        void update(Services&,const ni::Frame&);
        void step(Services&,const ni::Frame&);
        void draw(Services&,const ni::Frame&);
    };
}
