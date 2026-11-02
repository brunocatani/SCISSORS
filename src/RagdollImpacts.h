#pragma once
#include "Services.h"
#include <cstdint>

namespace RE { class Actor; class HitData; }

// Shots on active ragdolls (bActiveRagdoll with bActiveRagdollShotImpacts).
// A shot that hits a human NPC whose ragdoll Redux drives pushes the ragdoll
// body it struck: an impulse at the hit, along the shot, sized by the hit's
// damage. The drive loosens that bone and its neighbours, which then recover
// (active_ragdoll::loosen), so the limb swings with the impact before the
// animation takes it back. Damage, stagger, knockdown and death stay native.
//
// Thread model: onHit runs on the thread that processes the hit and only
// copies the shot into a locked queue. Runtime::update runs in ROCK's
// NativeInteraction Update after the active ragdoll's own update, outside the
// physics step, and applies the impulses under the world write lock.
namespace redux::ragdoll_impacts {
    // Frame callback: whether shots are taken (published for the hit thread).
    void enable(bool value) noexcept;
    // Hit thread (actor_hits): copies a shot on an actor whose ragdoll Redux drives.
    void onHit(RE::Actor* target,float damage,const RE::HitData& data) noexcept;

    class Runtime {
    public:
        void update(Services&,const ni::Frame&);
        // ROCK's Retire: queued shots belong to the world that ended.
        void clear() noexcept;
        struct Shot; // one queued shot (RagdollImpacts.cpp)
    private:
        // Update thread only; reported every few seconds.
        struct Counts {std::uint64_t applied{},missed{},notOwned{},noLimbs{},guardFailed{},impulseFailed{},unmapped{},dropped{};} _counts{};
        float _report{},_detailBudget{};
        bool _mappingReported{};
        // The shots of one actor from this update's batch.
        void process(Services&,const Shot* const* shots,std::size_t count);
    };
}
