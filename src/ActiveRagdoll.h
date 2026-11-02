#pragma once
#include "Services.h"
#include <RE/Bethesda/BSPointerHandle.h>
#include <array>
#include <cstdint>

// Active ragdoll for human NPCs (PLANCK's method on FO4VR's Havok Behavior
// driver). Redux adds the actor's own ragdoll to the world through the graph
// manager and, in hkbRagdollDriver::driveToPose, turns on the keyframe
// hierarchy (track 13) and powered (track 15) controls so the native driver
// pulls dynamic limbs toward the animation; native postPhysics maps the
// simulated pose back. Locomotion, AI, knock state and graph sync stay native:
// Redux never writes them. Design and evidence: Docs/SCISSORS_Redux/docs/ActiveRagdoll.md.
namespace redux::active_ragdoll {
    // Load time: verifies the driveToPose call site and the graph-manager
    // functions, then patches the call site. False leaves the feature off.
    bool install();
    // Any thread: the actor's ragdoll is in the world, driven by Redux.
    // Compares the address only.
    bool owns(const void* actor) noexcept;

    // Impacts (RagdollImpacts), Update thread after Runtime::update. The
    // driver keys its per-bone controls by the bones of the ragdoll skeleton
    // (hkaSkeleton), which differs from the animation skeleton.
    inline constexpr std::uint32_t kMaxRagdollBones=32;
    struct RagdollSkeleton {
        std::size_t owner{};
        std::uint32_t count{};
        std::array<std::int16_t,kMaxRagdollBones> parents{}; // -1 for the root; parents precede children
        std::array<const char*,kMaxRagdollBones> names{};    // into the skeleton: valid only during this update
    };
    // False unless the actor is owned and its first graph's ragdoll skeleton
    // passes every plausibility check.
    bool ragdollSkeleton(const void* actor,RagdollSkeleton& out) noexcept;
    // The bone of the owner's first graph gives way by strength (0..1) and
    // recovers within kLooseRecoverMs; whichever of this and what is left of
    // an earlier loosening is stronger wins. count is the skeleton's.
    inline constexpr std::uint32_t kLooseRecoverMs=450;
    void loosen(std::size_t owner,std::uint32_t count,std::uint32_t bone,float strength) noexcept;

    class Runtime {
    public:
        static constexpr std::size_t kActorCapacity=8,kGraphCapacity=4;
        // ROCK NativeInteraction Update: game frame thread, outside the physics step.
        void update(Services&,const ni::Frame&);
        // Releases every owned actor. Native removal runs only while the actor's
        // world is still live (Update and the disable path).
        void clear(bool worldLive);
        // ROCK's Retire: also sent for interrupted frames (Pip-Boy and other
        // menus) while the world lives on. Redux's ragdolls are then removed,
        // never left in the world undriven; a lost world is only forgotten.
        void retire(const ni::Frame&);
    private:
        struct Owned {
            RE::ActorHandle handle{};
            std::uint32_t form{};
            std::uintptr_t root{},manager{};
            std::array<std::uintptr_t,kGraphCapacity> graphs{},drivers{};
            std::uint32_t graphCount{};
            bool assignedWorld{},limpWhenDown{};
            RE::NiPoint3 position{}; // last update's, to tell placement from movement
        };
        struct Cooldown {std::uint32_t form{};float seconds{};};
        std::array<Owned,kActorCapacity> _owned{};
        std::array<Cooldown,kActorCapacity> _cooldowns{};
        std::uintptr_t _world{};
        float _discovery{},_logInterval{},_scanReport{};
        // Why discovery passed over actors since the last report (game thread).
        struct ScanCounts {std::uint32_t seen{},notHuman{},knocked{},blocked{},outOfReach{};float nearest{-1};std::uint32_t nearestForm{};} _scan{};
        void acquire(const ni::Frame&,RE::Actor*,RE::ActorHandle);
        void release(Owned&,bool removeNative,const char* reason);
        void discover(const ni::Frame&);
        void block(std::uint32_t form);
    };
}
