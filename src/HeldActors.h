#pragma once
#include "Services.h"
#include <array>

namespace RE { class Actor; }

namespace redux::held_actors {
    // Load time: verifies the engine functions. False leaves held-NPC
    // behaviour off; grabbing still works.
    bool install();
    // Game data ready: checks the engine's interface name, which static
    // initialization creates.
    void bindNames();

    // A blade one weapon slot holds inside a live NPC, this frame: the actor,
    // where the hand carries the entry point (world, game units) and the
    // blade's horizontal heading (FO4 convention: forward = (sin h, cos h)),
    // valid while the blade is not near vertical.
    struct Stab {
        std::uint32_t actor{};
        RE::NiPoint3 hand{};
        float heading{};
        bool headingValid{};
        bool valid{};
    };

    /*
     * PLANCK's behaviour for a live NPC a ROCK hand holds by a limb of its
     * active ragdoll, on FO4's own systems:
     * - led by the hand: his movement controller's planner direct control
     *   (the engine's replacement for path following, unused by vanilla)
     *   walks him to keep the held limb where it was relative to his body,
     *   PLANCK's keep-offset; an idle he is in when grabbed is broken with
     *   the engine's quiet bump, as PLANCK does, and his idle's later
     *   animation-driven requests are not applied while he is led;
     *   released, his own AI movement resumes;
     * - aggression: holding him makes him complain (the vanilla
     *   bumped-into lines), then sound an assault alarm;
     * - knockdown: letting go with a fast hand, or dragging his foot far
     *   from under him, knocks him down through the native push;
     * - Action Points: holding drains the player's AP and lets go at zero
     *   (bHeldNpcCostsActionPoints).
     * A blade inside a live NPC holds him the same way, hostile or not: he
     * walks to keep the entry point where the hand carries it and faces where
     * the blade turns him (the knife leads, his own turning never drags the
     * hand), at most at a walk. Once stabbed he is slowed (SpeedMult) so he
     * cannot run, until a while after the blade leaves.
     * Runs in ROCK's NativeInteraction update and weapon update (both on
     * ROCK's physics-frame thread).
     */
    class Runtime {
    public:
        void update(Services& api,const ni::Frame& frame);
        // Weapon update of a slot: its stab this frame (invalid: none).
        void stab(std::uint32_t slot,const Stab& stab) noexcept;
        // World retire and disconnect.
        void clear() noexcept;
        // Before a save: the controller saves its movement mode, so no actor
        // may be saved under direct control. The next update takes it again.
        void releaseMovement() noexcept;
    private:
        enum class Mood : std::uint8_t {Normal,Miffed,VeryMiffed,Assaulted};
        struct Held {
            RE::ObjectRefHandle handle{};
            std::uint32_t form{};
            std::uint32_t hands{};          // bit 0 right, bit 1 left
            std::uint32_t body{};           // the held limb that steers him
            RE::NiPoint3 rest{};            // its offset in his frame when grabbed (right, forward)
            float grabbedSeconds{};         // PLANCK's accumulated grab time
            float sinceTouched{};
            float sinceLine{};
            float pendingKnock{};
            float bumpWait{};               // until the next idle bump
            const char* knockReason{""};
            Mood mood{Mood::Normal};
            bool steering{};
            bool restValid{};
            bool dialogue{};
        };
        struct HandMotion {RE::NiPoint3 local{};RE::NiPoint3 velocity{};bool valid{};std::uint32_t heldForm{};};
        // One per weapon slot: the actor its blade leads.
        struct Stabbed {
            RE::ObjectRefHandle handle{};
            std::uint32_t form{};
            RE::NiPoint3 rest{};            // the entry point's offset in his frame when stabbed (right, forward)
            float facing{};                 // the heading the blade gives him
            float bladeHeading{};           // the blade's last heading, to integrate its turn
            float bumpWait{};
            bool bladeHeadingValid{};
            bool steering{};
        };
        // Actors slowed by a stab: SpeedMult damage Redux applied and restores.
        struct Slowed {
            RE::ObjectRefHandle handle{};
            std::uint32_t form{};
            float seconds{};                // left after the last blade left him
            float applied{};
        };
        Held* find(std::uint32_t form) noexcept;
        bool stabbing(std::uint32_t form) const noexcept;
        void steerStab(Stabbed& stabbed,const Stab& input,RE::Actor* actor) noexcept;
        void releaseStab(Stabbed& stabbed,RE::Actor* actor) noexcept;
        void slow(RE::Actor* actor) noexcept;
        void updateSlowed(float delta) noexcept;
        void restoreSlowed() noexcept;
        void updateStabs(float delta) noexcept;
        void clearGrabs() noexcept;
        // Publishes the led actors to the animation-driven handler.
        void publishLed() noexcept;
        void steer(Services& api,Held& held,RE::Actor* actor) noexcept;
        void release(Held& held,RE::Actor* actor) noexcept;
        void knockDown(RE::Actor* actor,const RE::NiPoint3& direction,float force,const char* reason) noexcept;
        void releaseHand(Services& api,const rock::api::grab::HandInteractionState& state) noexcept;
        std::array<Held,2> _held{};
        std::array<Stab,2> _stabInputs{};
        std::array<std::uint32_t,2> _stabAges{};  // updates since the slot's last weapon update
        std::array<Stabbed,2> _stabbed{};
        std::array<Slowed,4> _slowed{};
        std::array<HandMotion,2> _hands{};
        float _footCooldown{};
        float _delta{};
    };
}
