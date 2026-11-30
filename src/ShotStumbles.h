#pragma once
#include "Services.h"
#include <RE/Bethesda/BSPointerHandle.h>
#include <RE/NetImmerse/NiPoint.h>
#include <array>
#include <cstdint>

namespace RE { class Actor; class NiAVObject; }

// Balance of active ragdolls: pushed by shots (ActiveRagdollShotStumbles) and
// held by hands and blades (always, with the active ragdoll).
//
// Shots are answered in one of two ways, by the developer setting
// ActiveRagdollAuthoredReactions, kept side by side until one is chosen and
// compared in game by turning it; SCISSORS logs each change. Both read the
// same push, and the other is removed once one is chosen.
//
// On, by the game's authored animations. Each hit gives his
// body a speed along the shot: from its damage, the share of the struck limb
// that reaches his balance (body and legs most, arms least) and the mass of
// his ragdoll. The speeds of quick hits add up while they brake. Under a
// small push nothing more happens than the struck limb's own swing
// (RagdollImpacts). Past it SCISSORS starts the game's reaction itself, in
// place of the stagger the hit would have started (ragdoll_impacts::
// answersStagger), with what the game otherwise takes from the attacker's
// place and the weapon's stagger level:
// - the side he was struck from, read from the push, and for a moving body
//   from his own speed and the push together, so a runner struck from ahead
//   still stumbles forward;
// - the level, small, medium or large by the push, never under the level the
//   hits carried themselves;
// - the limb the hardest hit landed on.
// A medium push on a standing body plays his race's hit reaction for that
// limb and side (the clips the game keeps for a crippled limb); everything
// else, and a race without one, plays its stagger. The game picks the clip
// from those three, through its own action and idle tree, for his race,
// weapon grip, stance and injuries, so every authored variant and every
// animation mod is in reach and none is listed here.
//
// The clip is made for a hit from straight ahead, behind or a side on a body
// that stood still. While it plays, the active ragdoll turns its travel onto
// the push's line and adds the speed he had, which he loses within a moment
// (active_ragdoll::warp); the drive follows the clip's pose as any other, and
// the struck limb's swing rides on it. The reaction ends when the game clears
// his staggered flag. A stagger the game starts itself (an explosion, a bash)
// is left alone.
//
// Off, by SCISSORS' procedural stagger.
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
//
// A hand on one of his limbs or a blade in him holds that same body (hold):
// instead of braking, the body is drawn to where the holder wants his root,
// as fast as that place moves, so he goes where he is pulled or pushed and
// nowhere else. A held body keeps its speed, so his feet walk under it
// rather than catch a fall: a step as soon as they would trail it, at a
// walk's rhythm for that speed (longer and quicker steps the faster), each
// landing ahead of the body, no two alike. Every swing foot, a catch step's
// too, leaves toes down, comes in toes up, and the hips ride over the
// standing foot. That stepping is what his legs do until his own walk does
// it better: a held body's animation is told the pace and direction his root
// is taken at (active_ragdoll::Steering::walks), so his graph plays his own
// locomotion, forward, sideways or backward, and while that animation moves
// him the way he is taken (active_ragdoll::stride) its legs carry him and
// the stepping rests; an animation that does not walk that way (an idle that
// holds him, a pace his walk cannot play) leaves the legs to the stepping. A
// skeleton held by its root alone walks by its animation the same way. This
// is the whole of
// a hold: root authority replaces his own step, so no package, idle, bump
// reaction, flight or fight walks him off a hand or a blade. A request to
// his movement controller (planner direct control) did: it lost to every
// animation-driven idle and to combat, and a held NPC walked away while the
// hand fell behind. A held NPC still attacks; let go, the body brakes and he
// catches himself, so one thrown aside staggers on. A skeleton whose legs
// the drive cannot pose (a creature's) is held by its root alone. A shot on
// a body in a hold, or let go a moment ago, pushes that body: an authored
// reaction's own travel would pull against the hold.
//
// Thread model: ROCK's NativeInteraction callbacks on the frame thread
// (Update for pushes, hands and the step; the weapon update for blades),
// outside the world lock.
namespace scissors::stumbles {
    // Load time: verifies the engine's stagger start and the setters it is fed
    // through. False leaves shot reactions off and the game's own stagger on.
    bool install();
    // After the game's forms have loaded: the stagger and hit reaction actions.
    void bindActions() noexcept;
    // The authored reactions can run (install and the stagger action).
    bool ready() noexcept;
    // Frame callback: which answers a shot (ActiveRagdollAuthoredReactions). On
    // without ready(), the procedural stagger still answers.
    void authoredReactions(bool value) noexcept;
    // What holds him: his root follows the mean of what each wants.
    enum class Holder : std::uint8_t {Hands,BladeRight,BladeLeft,Count};
    class Runtime {
    public:
        // One hit: travel direction (game axes), damage (0: it reached no limb),
        // struck limb name (null: body), the ragdoll's total mass (kg, 0:
        // unknown), where it landed and the stagger level the hit itself carried (0 to 4).
        void push(RE::Actor* actor,const RE::NiPoint3& direction,float damage,const char* limb,float bodyMass,const RE::NiPoint3& point,std::uint32_t stagger) noexcept;
        // Every update while the holder has him: where it wants his root
        // (world; the height is ignored) and how fast that place moves (game
        // units per second). face: the heading he turns to; null keeps his
        // facing. It lapses kHoldLapseSeconds after the last call. Only an
        // actor the active ragdoll owns and who is not seated is held; false
        // when he is not.
        bool hold(RE::Actor* actor,Holder holder,const RE::NiPoint3& root,const RE::NiPoint3& velocity,const float* face=nullptr) noexcept;
        // Every update. A stagger under way when shot stumbles are turned off
        // still ends by itself; the setting only stops new pushes (the caller's).
        void update(const ni::Frame& frame) noexcept;
        // World retire and disconnect: every stagger and hold ends at once.
        void clear() noexcept;
    private:
        struct Foot {
            RE::NiPoint3 at{};          // ankle, world: planted, or where the swing has carried it
            RE::NiPoint3 from{},to{};   // swing start and landing
            float time{},duration{},lift{};
            // This swing's step length against the usual (it varies), its toe
            // pitch at full swing, signed by its direction along his facing,
            // and the foot's pitch now (radians, toes up positive).
            float reach{1.0f},toe{},pitch{};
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
            // Holds: each holder's latest wish and how long ago it came; the
            // mean of the live ones (held), and the heading he turns to.
            struct Tether {RE::NiPoint3 root{},velocity{};float age{1.0e9f};};
            std::array<Tether,static_cast<std::size_t>(Holder::Count)> tethers{};
            RE::NiPoint3 tether{},tetherVelocity{};
            float face{},stanceHeading{};
            // firm: a blade holds him (kFirmSlackGame).
            bool held{},faces{},firm{};
            // His own walk: his animation is told to walk (latched on his
            // pace), its legs carry him, how long the other answer has stood,
            // the plan's share of his legs (eased), and the evidence: time
            // told to walk, time carried, the one report of a walk not taken.
            bool walking{},carried{},walkReported{};
            float carrySwitch{},legShare{1.0f},walkingSeconds{},carriedSeconds{};
            bool legs{true};                            // the drive poses his legs; else he is moved by his root alone
            bool legsTried{};                           // a hold by the root alone has asked once more for his legs
        };
        Body* find(const void* actor,std::uint32_t form) noexcept;
        void react(Body& body,RE::Actor* actor,const char* limb,float damage,const RE::NiPoint3& point,const RE::NiPoint3& along) noexcept;
        // legs: his legs must be posable (a stagger steps or does not start);
        // a hold without them moves his root alone.
        bool begin(Body& body,RE::Actor* actor,bool legs,const char* cause) noexcept;
        void step(Body& body,const RE::NiPoint3& root,float heading,float delta) noexcept;
        // rootVelocity, turn, attacks: his root authority this update (active_ragdoll::Steering).
        void publish(Body& body,RE::Actor* actor,const RE::NiPoint3& root,float heading,const RE::NiPoint3& rootVelocity,float turn,bool attacks,float delta) noexcept;
        void end(Body& body,RE::Actor* actor,const char* why) noexcept;
        // One NPC's shots and the authored reaction that answers them.
        struct Reaction {
            const void* actor{};
            std::uint32_t form{};
            std::uintptr_t root{};                   // his 3D when the first push came
            RE::NiPoint3 push{},last{};              // the speed his hits gave him that no reaction has answered (world, game units/s); the last hit's direction
            float strongest{};                       // the largest single push among them, on `part`
            std::int32_t part{};                     // the graph's body part of that limb
            std::uint32_t level{},pushes{};          // the highest stagger level the hits carried themselves; how many hits
            RE::NiPoint3 along{},carry{},start{};    // playing: the line he goes along, the speed he carries, his root when it began
            float elapsed{};
            bool playing{};
        };
        Reaction* reaction(const void* actor,std::uint32_t form) noexcept;
        void answer(Reaction& reaction,RE::Actor* actor,std::uint32_t level) noexcept;
        void answerPushes(float delta) noexcept;
        void drop(Reaction& reaction,const char* why) noexcept;
        std::array<Body,8> _bodies{};
        std::array<Reaction,8> _reactions{};
        float _logBudget{};
    };
}
