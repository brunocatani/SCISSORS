#pragma once
#include "Services.h"
#include <RE/Bethesda/BSPointerHandle.h>
#include <RE/NetImmerse/NiPoint.h>
#include <array>
#include <cstdint>

namespace RE { class Actor; }

// Active ragdoll for every NPC actor_kinds sorts as Ragdoll: humans and children, ghouls,
// super mutants, synths and small or medium creatures (PLANCK's method on
// FO4VR's Havok Behavior driver). Features that need human bones (leg IK,
// death falls, arm static pass, joint rooms) find them by name and leave any
// other skeleton to its native ragdoll setup. SCISSORS adds the actor's own ragdoll to the world through the graph
// manager and, in hkbRagdollDriver::driveToPose, turns on the keyframe
// hierarchy (track 13) and powered (track 15) controls so the native driver
// pulls dynamic limbs toward the animation; native postPhysics maps the
// simulated pose back. Locomotion, AI, knock state and graph sync stay native:
// SCISSORS never writes them. A hold or a procedural shot stagger only replaces
// an owned actor's move displacement (steer) and the pose the drive targets
// (pose); an authored shot reaction only turns the move its animation makes (warp).
namespace scissors::active_ragdoll {
    // Load time: verifies the driveToPose call site and the graph-manager
    // functions, then patches the call site. False leaves the feature off.
    bool install();
    // Any thread: the actor's ragdoll is in the world, driven by SCISSORS.
    // Compares the address only.
    bool owns(const void* actor) noexcept;
    // Update and selection (frame thread): the owner's ragdoll names this body as
    // a limb in its bone map. This is what makes a body a limb, never its layer:
    // the same limbs can be on Biped (8) or BipedNoCC (33).
    bool isLimb(const void* actor,std::uint32_t body) noexcept;
    // A body was given another shape (NpcCollision fits limbs to the NPC's
    // skin). The shape is the witness that a lifted body is still the one
    // whose weight has to go back, so it follows the body here. Called with
    // the world's write lock held, right after the engine's setBodyShape.
    void bodyReshaped(std::uint32_t body,std::uintptr_t was,std::uintptr_t now) noexcept;
    // The actor's sit/sleep state is set (sitting, sleeping, furniture):
    // Actor+0x134 bits 19-20, as ActorState slot 0x25 reads them.
    bool seated(const RE::Actor* actor) noexcept;

    // Impacts (RagdollImpacts), Update thread after Runtime::update. The
    // driver keys its per-bone controls by the bones of the ragdoll skeleton
    // (hkaSkeleton), which differs from the animation skeleton.
    inline constexpr std::uint32_t kMaxRagdollBones=32;
    // How far the skeleton read got: the first check that failed.
    enum class SkeletonStage : std::uint8_t {NotOwned,Unverified,NoDriver,NoInterface,InterfaceClass,NoRagdoll,NoSkeleton,BoneCount,NoParents,BoneMap,Bone,Ready};
    const char* toString(SkeletonStage stage) noexcept;
    inline constexpr std::uint32_t kNoRagdollBody=0x7FFFFFFF;
    struct RagdollSkeleton {
        std::size_t owner{};
        std::uint32_t count{};
        std::array<std::int16_t,kMaxRagdollBones> parents{}; // -1 for the root; parents precede children
        std::array<std::uint32_t,kMaxRagdollBones> bodies{}; // hknp body id of each bone (kNoRagdollBody: none)
        // Diagnostics of a failed read: the stage, the interface's vtable
        // (RVA), the bone count read and the first implausible bone.
        SkeletonStage stage{SkeletonStage::NotOwned};
        std::uintptr_t vtable{};
        std::int32_t rawCount{},badBone{-1},badParent{};
    };
    // False unless the actor is owned and its first graph's ragdoll skeleton
    // passes every plausibility check; out.stage names the check that failed.
    bool ragdollSkeleton(const void* actor,RagdollSkeleton& out) noexcept;
    // The bone of the owner's first graph gives way by strength (0..1) and
    // recovers within kLooseRecoverMs; whichever of this and what is left of
    // an earlier loosening is stronger wins. count is the skeleton's.
    inline constexpr std::uint32_t kLooseRecoverMs=450;
    void loosen(std::size_t owner,std::uint32_t count,std::uint32_t bone,float strength,std::uint32_t recoverMs=kLooseRecoverMs) noexcept;
    // Update thread, after Runtime::update: the owners that died since the last call.
    struct Death {RE::ObjectRefHandle handle{};std::uint32_t form{};};
    inline constexpr std::size_t kMaxDeaths=8;
    std::size_t takeDeaths(std::array<Death,kMaxDeaths>& out) noexcept;
    // The limb on this body gives way to the hand holding it, and with it the
    // chain the hand pulls on: the bones from it up to the root and the legs
    // standing on the root, nearer ones more, and further ones as pull (0..1,
    // how hard the hand is drawing the limb away) rises. The pull rises within
    // a quarter second and eases off slowly, so a shaken hand does not slacken
    // and tighten him with every swing. Limbs that only hang off that chain (the
    // arms of a pulled head or torso, what is below a held bone) keep their
    // drive whole. A bone that gives way to a hold stays damped, unlike a
    // struck one, so it neither swings against the hand nor overshoots its
    // pose on the way back. Called every update of the hold, from the Update
    // thread; the give eases out within 0.8 s after it stops. Returns the
    // pull in effect (0 when the actor is not owned).
    float giveWay(const void* actor,std::uint32_t body,float pull) noexcept;
    // Impacts evidence, Update thread: postPhysics measures how far the
    // simulation turns the owner's animation bone of this name away from the
    // animation (angle between its animated and mapped-back local rotation).
    // False when the bone is not in the owner's animation skeleton.
    bool watch(std::size_t owner,const char* bone) noexcept;
    // The watched bone's turn now and its peak since watch(), in degrees.
    struct Turn {float now{},peak{};};
    Turn watched(std::size_t owner) noexcept;

    // Reactions (ShotStumbles), Update thread. Both authorities belong to
    // the owner of that actor and end with it (release, hand-back, death).
    //
    // Root authority: while steered, the actor's own move (Actor vfunc
    // +0x568, the early route's or the deferred late one) goes at this horizontal world
    // velocity (game units per second) instead of the AI's step, through his
    // character controller, so walls and other actors still stop and push
    // him, whatever his AI, his package or his animation wants (a hostile
    // NPC in combat too). His heading turns at `turn` (radians per second;
    // zero keeps his facing) instead of the AI's turn. Unless `attacks`, he
    // starts no attack (bindActions): a stagger is no time to aim, while an
    // NPC held by a hand or a blade fights on. With `walks`, his animation is
    // told he moves at `walk` (horizontal world velocity; zero: he stands)
    // instead of at what his AI moves him: the engine keeps an actor's
    // movement speed and direction in his process, his animation graph reads
    // both every update (its Speed and Direction channels) and plays his own
    // locomotion for them, starting and stopping it as the speed crosses its
    // threshold. Without `walks` the graph keeps the AI's. Null ends it.
    // False: not owned or unavailable.
    struct Steering {RE::NiPoint3 velocity{};float turn{};bool attacks{};bool walks{};RE::NiPoint3 walk{};};
    bool steer(const void* actor,const Steering* steering) noexcept;
    // Root warp: an authored reaction (a stagger, a hit reaction) moves him by
    // its own root motion, made for a hit from straight ahead, behind or a
    // side and a body that stood still. While warped, each of his own moves
    // keeps the animation's step but turns it about the vertical so its travel
    // runs along `along` (unit, horizontal, world), by at most `most` radians,
    // and adds `carry` (horizontal world velocity, the speed he had and is
    // losing). Which way the clip carries him is read from the clip itself as
    // it plays (the travel of his moves since `begins`), so any clip of any
    // race or mod is turned the same way; one that stays on the spot is left
    // alone. His turn stays the animation's. A steering wins over a warp.
    // Null ends it. False: not owned.
    struct Warp {RE::NiPoint3 along{};float most{};RE::NiPoint3 carry{};bool begins{};};
    bool warp(const void* actor,const Warp* warp) noexcept;
    // The engine's default object in this row when the engine's own table
    // names the row `name` and it holds an action; null otherwise. After the
    // game's forms have loaded.
    void* defaultAction(std::uint32_t row,const char* name) noexcept;
    // How the owner's animation moves him, read from the pose the drive is
    // given: the horizontal velocity of his root over the foot he stands on
    // (the lower ankle; a walk cycle's standing foot slides back under the
    // root as fast as the walk travels), in his model space (+x right, +y
    // forward), game units per second at scale 1, smoothed. Measured only
    // while a pose plan is active. False: not owned or no pose read within
    // the last quarter second.
    bool stride(const void* actor,RE::NiPoint3& velocity) noexcept;
    // Pose authority: a procedural pose the drive targets in place of the
    // animation's, blended by weight. Model space of the actor's skeleton
    // (+x right, +y forward, +z up, game units at scale 1); feet are indexed
    // right (0), left (1). The legs reach their ankle targets by two-bone IK
    // with the knees toward forward, the feet keep the skeleton's reference
    // (standing) orientation pitched by footPitch, the pelvis sinks by
    // pelvisDrop and the torso tilts by lean (direction times radians). Above
    // the legs, the spine bends forward by hunch (radians, over Spine2 and
    // Chest) and each arm (right, left) reaches for its hand target by its
    // armWeight, by two-bone IK with the elbow down; zero leaves the animation's.
    // `legs` (0..1) is the share of the plan's legs and pelvis drop: at zero
    // his animation's own legs stand, while lean, hunch and arms still apply.
    struct PosePlan {
        float weight{},pelvisDrop{};
        float leanX{},leanY{};
        std::array<RE::NiPoint3,2> ankles{};
        std::array<float,2> footPitch{};
        float hunch{};
        std::array<float,2> armWeight{};
        std::array<RE::NiPoint3,2> hands{};
        float legs{1.0f};
    };
    // Null ends it.
    bool pose(const void* actor,const PosePlan* plan) noexcept;
    // The drive has found the leg bones and the reference pose of this
    // owner's animation skeleton, so pose() can move his legs.
    bool poseReady(const void* actor) noexcept;
    // The owner's root's horizontal world velocity, smoothed over a few
    // updates, in game units per second (zero when not owned).
    RE::NiPoint3 rootVelocity(const void* actor) noexcept;
    // Load-time result of the whole preflight: every site active ragdoll
    // uses checked out, or it is off.
    bool available() noexcept;
    // Game data ready: binds the attack actions a steered actor may not
    // start (his left, right and dual attacks, power and sync attacks,
    // melee, every fire action and throws; releases still end an attack
    // under way). Without them, steered actors attack as usual.
    void bindActions() noexcept;
    // Frame thread, from the bench's telemetry setting: while on, each owner's
    // bone tracking (the pose the drive aimed at against the pose the bodies
    // reached, per bone), how often his graph runs and how far his bone nodes
    // sit from that pose are logged every two seconds.
    void trace(bool on) noexcept;
    // Update thread, for death_falls' trace: logs any actor's hip, knee and ankle angles
    // beside the limits they are under, with each joint's motor and friction switches.
    void traceLegs(Services& api,const ni::Frame& frame,RE::Actor* actor,float fallAt);

    class Runtime {
    public:
        static constexpr std::size_t kActorCapacity=8,kGraphCapacity=4,kMaxArmBodies=12,kMaxFootBodies=8;
        // ROCK NativeInteraction Update: game frame thread, outside the physics step.
        void update(Services&,const ni::Frame&);
        // Releases every owned actor, logging why. Native removal runs only
        // while the actor's world is still live (Update and the disable path).
        void clear(bool worldLive,const char* why);
        // ROCK's Retire: also sent for interrupted frames (Pip-Boy and other
        // menus) while the world lives on. SCISSORS' ragdolls are then removed,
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
            float travelled{},turned{},heading{}; // tracking report: since the last one
            std::uint32_t liftTries{};bool weightless{}; // his bodies' gravity is off (see liftWeight)
            bool jointsWide{}; // his joints have room for the animation's poses (see widenJoints)
            float lostCheck{},lostSeconds{}; // how long his pelvis has been off his root
            // His arm bodies and, for a rig without foot IK, his feet, once his bone map
            // has been read (see publishLimbs).
            bool limbsKnown{};std::array<std::uint32_t,kMaxArmBodies> arms{};std::uint32_t armCount{};
            std::array<std::uint32_t,kMaxFootBodies> feet{};std::uint32_t footCount{};
        };
        struct Cooldown {std::uint32_t form{};float seconds{};};
        std::array<Owned,kActorCapacity> _owned{};
        // Refused actors and far special idles: a reach of 50 m sees many.
        std::array<Cooldown,32> _cooldowns{};
        std::uintptr_t _world{};
        float _discovery{},_logInterval{},_scanReport{},_trackingReport{},_probeReport{},_jointReport{};
        // Why discovery passed over actors since the last report (game thread).
        struct ScanCounts {std::uint32_t seen{},heavy{},unknown{},knocked{},blocked{},outOfReach{},farIdle{};float nearest{-1};std::uint32_t nearestForm{};} _scan{};
        // FarIdle: a special idle or seated actor beyond the near reach, passed
        // over quietly; the scan tries the next actor.
        enum class Acquired {Added,Refused,FarIdle};
        Acquired acquire(Services&,const ni::Frame&,RE::Actor*,RE::ActorHandle,float distance2);
        struct Placed {float gap{};std::uint32_t count{};};
        Placed placeBodies(Services&,const RE::Actor*,RE::NiAVObject* root);
        void release(Owned&,bool removeNative,const char* reason);
        void publishLimbs(Services&,Owned&,const RE::Actor*);
        // Tells ROCK which bodies pass static bodies: the living owners' feet
        // without foot IK, and their arms while settings allow it. Update only
        // (ROCK refuses it elsewhere).
        void publishStaticPass(Services&,bool armsAllowed);
        std::array<std::uint32_t,ni::kMaxStaticContactPassBodies> _staticPass{};std::uint32_t _staticPassCount{};
        void discover(Services&,const ni::Frame&);
        void block(std::uint32_t form,float seconds);
        void reportTracking(const ni::Frame&,float delta);
        void probeSkeletons(const ni::Frame&);
    };
}
