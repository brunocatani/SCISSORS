#pragma once
#include "Services.h"
#include <RE/Bethesda/BSPointerHandle.h>
#include <RE/NetImmerse/NiPoint.h>
#include <array>
#include <cstdint>

namespace RE { class Actor; class NiAVObject; }

// Balance of active ragdolls hit by shots (bActiveRagdollShotStumbles).
// Each shot pushes the NPC's body along the shot: a velocity from the hit's
// damage, the share of the struck limb that reaches his balance (body and
// legs most, arms least) and the mass of his ragdoll. The body travels on
// while braking (it stops within v^2 / 2a); his feet catch it. A step starts
// when the place the body will stop lies outside his feet, and lands where
// the body will be, part of the way to where it stops, in the stance he had
// when the stagger began; a last step brings the feet back to that stance
// around him. A push too small to carry him off his feet takes no step at
// all, only the lean. Quick hits lengthen the stagger, never knock him down.
// The struck limb's own swing is RagdollImpacts'.
//
// The stagger moves him through the active ragdoll's two authorities: his
// root goes at the body's velocity through his own character controller
// (active_ragdoll::steer), and his legs, pelvis and torso take the steps
// (active_ragdoll::pose: planted feet stay where they landed, the swing foot
// lifts and carries, the pelvis sinks while stepping, the torso leans the
// way the body falls). Both blend in and out, and both end with the stagger.
//
// Where the hit landed shapes the pose: a torso hit bends him over, by damage,
// and his free (left) hand may go to the wound; a head hit does less of both; a
// leg hit sinks him as the knee gives; a struck arm drops, since a loosened arm
// has no weight to droop with. While he steps, the free arm goes out for balance.
//
// Thread model: ROCK's NativeInteraction Update, after the shot impulses and
// outside the world lock. A hand that holds him (movement lead) ends it.
namespace scissors::stumbles {
    class Runtime {
    public:
        // One applied hit: travel direction (game axes), damage, struck limb
        // name (null: body), the ragdoll's total mass (kg, 0: unknown), where it landed.
        void push(RE::Actor* actor,const RE::NiPoint3& direction,float damage,const char* limb,float bodyMass,const RE::NiPoint3& point) noexcept;
        void update(const ni::Frame& frame,bool enabled) noexcept;
        // World retire, disconnect and off: every stagger ends at once.
        void clear() noexcept;
    private:
        struct Foot {
            RE::NiPoint3 at{};          // ankle, world: planted, or where the swing has carried it
            RE::NiPoint3 from{},to{};   // swing start and landing
            float time{},duration{},lift{};
            bool swinging{};
        };
        struct Body {
            const void* actor{};
            std::uint32_t form{};
            RE::ObjectRefHandle handle{};
            std::uintptr_t root{};                   // his 3D when the stagger began
            std::array<RE::NiAVObject*,2> ankles{};  // foot bone nodes of that 3D (right, left)
            RE::NiPoint3 centre{},velocity{};        // body over the ground (world) and its velocity, game units
            RE::NiPoint3 start{},pushed{};           // root when it began; direction of the last push
            std::array<Foot,2> feet{};               // right, left
            float ankleHeight{},scale{1.0f};
            // His stance when it began: each foot's place around the body (along
            // his right and forward), how far the feet stood apart, and how far
            // the body already stood off the line between them, balanced.
            std::array<float,2> stanceRight{},stanceForward{};
            float stanceWidth{},stanceSlack{};
            const char* reason{};                    // why it is ending
            float weight{},whip{},leanX{},leanY{},drop{};
            float elapsed{},sincePush{},sinceLanding{},peak{},slip{};
            std::uint32_t pushes{},steps{},settleSteps{};
            int lastSwing{-1};
            bool settled{},ending{};
            // The body's answer to where it was hit (right, left for arrays).
            float hunch{},hunchWanted{},buckle{};
            std::array<float,2> armWeight{},armHold{};
            std::array<bool,2> armDropped{};
            std::array<RE::NiPoint3,2> handTargets{};   // model space, eased
            int clutchArm{-1};
            RE::NiAVObject* woundNode{};                // a bone node of that 3D
            RE::NiPoint3 woundLocal{};                  // where the wrist goes, on that bone
        };
        Body* find(const void* actor,std::uint32_t form) noexcept;
        void react(Body& body,RE::Actor* actor,const char* limb,float damage,const RE::NiPoint3& point,const RE::NiPoint3& along) noexcept;
        bool begin(Body& body,RE::Actor* actor) noexcept;
        void step(Body& body,const RE::NiPoint3& root,float heading,float delta) noexcept;
        void publish(Body& body,RE::Actor* actor,const RE::NiPoint3& root,float heading,const RE::NiPoint3& rootVelocity,float delta) noexcept;
        void end(Body& body,RE::Actor* actor,const char* why) noexcept;
        std::array<Body,8> _bodies{};
        float _logBudget{};
    };
}
