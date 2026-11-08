#pragma once
#include "Services.h"
#include "NpcCollisionSource.h"
#include "ShapeView.h"
#include <RE/Bethesda/BSPointerHandle.h>
#include <array>

namespace scissors {
    class NpcCollision {
        struct Limb {
            ni::BodyIdentity source{};
            havok::OwnedBody body;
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
        ShapeView _view;
        void release(Services&,Actor&);
        void discover(Services&,const ni::Frame&);
        // Why scanned collision objects did not become limbs; logged once per
        // first discovery of an actor so a broken read path is diagnosable.
        struct ScanTrace {
            std::uint32_t collisions{},resolveFailed{},readFailed{},notLimb{};
            havok::ReadFailure firstResolve{},firstRead{};
            std::uint32_t firstFilter{},firstFlags{};
        };
        void scan(Services&,Actor&,RE::NiAVObject*,ScanTrace*);
    public:
        bool resolveSupplement(Services&,std::uint32_t,RE::ActorHandle&,ni::BodyIdentity&) const;
        // inUpdate: called from ROCK's Update callback, where the obstacle mask may change.
        void clear(Services&,bool inUpdate);
        void update(Services&,const ni::Frame&);
        void step(Services&,const ni::Frame&);
        // Game thread (Core frame): publishes the NPC shape views through RPS UI.
        void draw(Services&);
    };
}
