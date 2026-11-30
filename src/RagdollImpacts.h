#pragma once
#include "DeathFalls.h"
#include "Services.h"
#include "ShotStumbles.h"
#include <RE/NetImmerse/NiPoint.h>
#include <array>
#include <cstdint>

namespace RE { class Actor; class HitData; }

// Hits on active ragdolls. With ActiveRagdollShotImpacts a hit, shot or
// blow, on a human NPC whose ragdoll SCISSORS drives pushes the
// ragdoll body it struck: an impulse at the hit, along its travel, sized by
// the hit's damage, with a smaller shove on the bodies around it. The drive
// loosens that bone and its neighbours and softens the rest of the body, all
// of which then recover (active_ragdoll::loosen), so he flinches as one body
// before the animation takes it back. With ActiveRagdollShotStumbles each hit
// also pushes his balance (stumbles::Runtime), which answers a hard enough push
// with the game's own stagger or hit reaction animation, or with its procedural
// stagger (ActiveRagdollAuthoredReactions). A hit that
// kills him starts his fall (death_falls::Runtime), with or without the pushes.
//
// Thread model: onHit runs on the thread that processes the hit and only
// copies the shot into a locked queue. Runtime::update runs in ROCK's
// NativeInteraction Update after the active ragdoll's own update, outside the
// physics step, and applies the impulses under the world write lock; the
// balance pushes follow after the lock is released.
namespace scissors::ragdoll_impacts {
    // Frame callback: whether hits are taken (published for the hit thread),
    // and whether a hit on a living NPC pushes him. Death falls need only the first.
    void enable(bool hits,bool pushes) noexcept;
    // Frame callback: whether shots push balance (stumbles).
    void enableStumbles(bool value) noexcept;
    // Hit thread, before the engine starts the hit's stagger animation: true when
    // SCISSORS answers this hit's push itself, by either of its reactions (shot impacts
    // and stumbles on, an actor SCISSORS drives who is not seated,
    // and a hit onHit receives: the engine keeps a bash from it).
    bool answersStagger(const RE::Actor* target,const RE::HitData& data) noexcept;
    // Hit thread (actor_hits): copies a shot on an actor whose ragdoll SCISSORS drives.
    void onHit(RE::Actor* target,float damage,const RE::HitData& data) noexcept;

    class Runtime {
    public:
        void update(Services&,const ni::Frame&);
        // ROCK's Retire: queued shots belong to the world that ended.
        void clear() noexcept;
        // The balance of the NPCs it drives, for what holds one (hands, blades).
        stumbles::Runtime& balance() noexcept {return _stumbles;}
        struct Shot; // one queued shot (RagdollImpacts.cpp)
    private:
        // Update thread only; reported every few seconds.
        struct Counts {std::uint64_t applied{},missed{},notOwned{},noLimbs{},guardFailed{},impulseFailed{},unmapped{},dropped{};} _counts{};
        float _report{},_detailBudget{};
        bool _mappingReported{};
        std::uint32_t _skeletonReported{}; // bit per SkeletonStage logged in this report window
        // The struck limb of a shot, followed for a moment: how far it moved
        // in its actor's root frame, and how far the simulation turned its
        // bone away from the animation (postPhysics, one limb per actor at a
        // time). One log line per shot; evidence that the impact moved it.
        struct Response {
            const void* actor{};std::uint32_t form{};
            ni::BodyIdentity identity{};
            std::array<char,24> limb{};
            std::uintptr_t root{}; // the actor's 3D when struck; another 3D ends the follow
            RE::NiPoint3 start{};
            float elapsed{},peak{},peakAt{},loosened{},turnPeak{},turnPeakAt{};
            std::size_t owner{};
            bool active{},turning{};
        };
        std::array<Response,8> _responses{};
        stumbles::Runtime _stumbles;
        death_falls::Runtime _falls;
        void follow(Services&,float delta);
        // The shots of one actor from this update's batch.
        void process(Services&,const Shot* const* shots,std::size_t count);
    };
}
