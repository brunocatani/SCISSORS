#pragma once
#include "Services.h"
#include "NpcCollisionSource.h"
#include "PowerArmor.h"
#include "ShapeView.h"
#include <RE/Bethesda/BSPointerHandle.h>
#include <array>

namespace scissors {
    class NpcCollision {
        struct Limb {
            ni::BodyIdentity source{};
            havok::OwnedBody body;
            std::array<char,40> name{};
            std::uintptr_t shape{};      // the body's shape: the source's, or a power armor hull
            std::uint32_t generation{};  // advances with every body created, for its touch target
            bool enabled{},failed{},seen{};
        };
        struct Actor {
            RE::ActorHandle handle{};
            std::uint32_t form{};
            std::uintptr_t root{};
            power_armor::Wearing wearing{};
            // A machine, a large creature or a power armor wearer: his
            // bodies are latch anchors (publishTouchTargets).
            bool heavy{};
            std::array<Limb,npc::kBodyCapacity> limbs{};
        };
        std::array<Actor,npc::kActorCapacity> _actors{};
        // A dead wearer is too heavy to drag for a player out of power armor:
        // his corpse's dynamic bodies are latch targets instead.
        struct Corpse {
            RE::ActorHandle handle{};
            std::uint32_t form{};
            std::uintptr_t root{};
            std::array<ni::BodyIdentity,24> bodies{};
            std::size_t count{};
        };
        std::array<Corpse,npc::kActorCapacity> _corpses{};
        bool _playerInArmor{};
        void discoverCorpses(Services&,const ni::Frame&);
        std::uintptr_t _world{};
        float _discovery{},_sourceAge{},_logInterval{};
        std::size_t _lastActive{},_lastPooled{};
        std::uint32_t _driveFailures{},_staleSuppressions{};
        bool _touchPublished{},_touchFailureLogged{};
        std::array<rock::api::touch::TouchGrabTarget,rock::api::touch::kMaxTargets> _touchTargets{};
        ShapeView _view;
        power_armor::Shells _shells;
        void release(Services&,Actor&);
        void discover(Services&,const ni::Frame&);
        // A heavy actor's limb bodies as touch-grab anchors: the hand latches
        // on and follows him, with no force on him.
        void publishTouchTargets(Services&,const ni::Frame&);
        void clearTouchTargets(Services&);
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
