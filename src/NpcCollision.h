#pragma once
#include "Services.h"
#include "FittedShapes.h"
#include "Jiggle.h"
#include "NpcCollisionSource.h"
#include "PowerArmor.h"
#include "ShapeView.h"
#include <RE/Bethesda/BSPointerHandle.h>
#include <RE/NetImmerse/NiAVObject.h>
#include <RE/NetImmerse/NiPoint.h>
#include <RE/NetImmerse/NiSmartPointer.h>
#include <RPS/Runtime/Shape.h>
#include <algorithm>
#include <array>

namespace scissors {
    class NpcCollision {
        struct Limb {
            ni::BodyIdentity source{};
            havok::OwnedBody body;
            std::array<char,40> name{};
            // The hull of his own skin on this limb (fitted::build); empty
            // where the limb keeps its native shape. SCISSORS' body is made
            // with it, and the engine's own limb body takes it while it is in
            // the world (the engine then holds its own reference, so the body
            // keeps the shape for its life, as a corpse too).
            RPS::Runtime::Physics::ShapeHandle fitted;
            RE::NiPoint3 last{};         // where its bone was at the last update
            std::uintptr_t shape{};      // the body's shape: the source's, a fitted hull or a power armor hull
            std::uint32_t generation{};  // advances with every body created, for its touch target
            // The supplemental body's life. None: no body. Pooled: a body that
            // collides with nothing, until the substep drive has placed it on its
            // source. Active: it collides and follows the source. Failed: creating,
            // placing, driving or filtering it failed; Update retires the body and
            // tries again after `retry`, which doubles with each failure in a row
            // (kRetrySeconds to kRetryMaxSeconds), so one bad substep does not cost
            // the limb its collision for as long as the actor stays in reach.
            enum class State : std::uint8_t {None,Pooled,Active,Failed};
            State state{State::None};
            std::uint8_t failures{};     // in a row; forgotten after kHealthySeconds of Active
            float retry{},healthy{};     // seconds until the next try; seconds Active
            bool seen{};                 // scan's mark: the source is still in his scene
            static constexpr float kRetrySeconds=1.0f,kRetryMaxSeconds=30.0f,kHealthySeconds=10.0f;
            bool active() const {return state==State::Active;}
            void fail() {
                state=State::Failed;healthy=0;
                retry=(std::min)(kRetryMaxSeconds,kRetrySeconds*static_cast<float>(1u<<(std::min)(failures,std::uint8_t{5})));
                if(failures<255)++failures;
            }
            // The body is gone for a reason that is no failure (collision off, armor changed).
            void reset() {state=State::None;failures=0;retry=healthy=0;}
        };
        struct Actor {
            RE::ActorHandle handle{};
            std::uint32_t form{};
            std::uintptr_t root{};
            power_armor::Wearing wearing{};
            // A machine, a large creature or a power armor wearer: his
            // bodies are latch anchors (publishTouchTargets).
            bool heavy{};
            // Fitted shapes: what he was skinned with (fitted::worn) and how
            // many limbs he had when they were built, how long a build has
            // been owed and how far his bones moved in the last update.
            std::uint64_t worn{};
            std::size_t fittedLimbs{};
            bool fittedBuilt{};
            float fitWait{},moved{};
            // The 3D his shapes were fitted on, held so that it stays that 3D
            // for as long as the fit is kept (Parked).
            RE::NiPointer<RE::NiAVObject> fittedRoot;
            std::array<Limb,npc::kBodyCapacity> limbs{};
            // A part of a limb with a body of its own (fitted::Extra): a tail
            // bone, a breast. No native body stands behind it: SCISSORS'
            // keyframed body follows the bone, read once an update, and a
            // strike on it is a strike on its limb.
            struct Extra {
                fitted::Anchor bone;
                RPS::Runtime::Physics::ShapeHandle shape;
                havok::OwnedBody body;
                havok::physics::Transform target{}; // where its bone stood at the last update
                std::size_t limb{};
                bool placed{},active{};             // target is this update's; the body collides
            };
            std::array<Extra,fitted::kMaxExtras> extras{};
        };
        void retire(Services&,Actor::Extra&);
        // Fits his limbs' shapes to his skin as he is posed now.
        void fit(Services&,Actor&,RE::NiAVObject* root);
        std::array<Actor,npc::kActorCapacity> _actors{};
        // The fit of an actor who left his slot (out of reach, or a nearer
        // one took it), kept while his 3D stays the one it was fitted on. A
        // fit is 6 to 10 ms in one frame, and with more than a slot's worth of
        // NPCs about, the same unchanged actors left and came back every few
        // seconds and were fitted again each time. The entry holds that 3D,
        // so a root pointer that matches is the same 3D, and it is dropped at
        // the next discovery once he has another (or none). A limb's shape is
        // filed by its bone node; a part keeps its anchor and its limb's node.
        // His slot takes the fit back only when what he is skinned with
        // (fitted::worn) and every limb still match; otherwise he is fitted anew.
        struct Parked {
            RE::ActorHandle handle{};
            std::uint32_t form{};
            RE::NiPointer<RE::NiAVObject> root;
            std::uint64_t worn{},used{};
            std::size_t fittedLimbs{};
            struct Limb {std::uintptr_t node{};RPS::Runtime::Physics::ShapeHandle shape;};
            std::array<Limb,npc::kBodyCapacity> limbs{};
            struct Part {fitted::Anchor bone;RPS::Runtime::Physics::ShapeHandle shape;std::uintptr_t limbNode{};};
            std::array<Part,fitted::kMaxExtras> parts{};
        };
        std::array<Parked,16> _parked{};
        std::uint64_t _parkClock{};
        void park(Actor&);
        bool unpark(Actor&,RE::NiAVObject* root);
        void dropStaleParked();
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
        // Update callback: the hands' touches since the last update press
        // the soft tissue of the parts whose bodies they touched.
        void press(jiggle::Runtime&) const;
        // inUpdate: called from ROCK's Update callback, where the obstacle mask may change.
        void clear(Services&,bool inUpdate);
        void update(Services&,const ni::Frame&);
        void step(Services&,const ni::Frame&);
        // Game thread (Core frame): publishes the NPC shape views through RPS UI.
        void draw(Services&);
    };
}
