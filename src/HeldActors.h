#pragma once
#include "Services.h"
#include <array>

namespace RE { class Actor; }

namespace scissors::held_actors {
    // Load time, after movement::install: verifies the engine functions.
    // False leaves held-NPC behaviour off; grabbing still works.
    bool install();

    /*
     * PLANCK's behaviour for a live NPC a ROCK hand holds by a limb of its
     * active ragdoll, on FO4's own systems:
     * - led by the hand: his movement controller's planner direct control
     *   (the engine's replacement for path following, unused by vanilla)
     *   walks him to keep the place the hand wants the held limb where it
     *   was relative to his root, PLANCK's keep-offset, through a hand lead
     *   (movement::lead), which takes him over from a shot stumble. He keeps
     *   facing the player and steps whichever way that takes. A held foot or
     *   a seated actor is not led; released, his own AI movement resumes;
     * - aggression: holding him makes him complain (the vanilla
     *   bumped-into lines), then sound an assault alarm;
     * - knockdown: letting go with a fast hand, or dragging his foot far
     *   from under him, knocks him down through the native push;
     * - Action Points: holding drains the player's AP and lets go at zero
     *   (bHeldNpcCostsActionPoints).
     * Runs in ROCK's NativeInteraction update (game thread).
     */
    class Runtime {
    public:
        void update(Services& api,const ni::Frame& frame);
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
            RE::NiPoint3 wanted{};          // where the hand wants that limb this update (world)
            RE::NiPoint3 wantedVelocity{};  // how fast that point moves, smoothed
            RE::NiPoint3 rest{};            // that point's horizontal offset from his root when grabbed (world)
            float grabbedSeconds{};         // PLANCK's accumulated grab time
            float sinceTouched{};
            float sinceLine{};
            float pendingKnock{};
            const char* knockReason{""};
            Mood mood{Mood::Normal};
            bool steering{};
            bool restValid{};
            bool wantedValid{};
            bool footHeld{};
            bool dialogue{};
            bool steerRefused{};            // logged once per hold
        };
        struct HandMotion {RE::NiPoint3 local{};RE::NiPoint3 velocity{};bool valid{};std::uint32_t heldForm{},gripBody{};RE::NiPoint3 gripOffset{};float gripDistance{};};
        Held* find(std::uint32_t form) noexcept;
        void steer(Held& held,RE::Actor* actor,const RE::NiPoint3& player,bool facesPlayer) noexcept;
        void release(Held& held,RE::Actor* actor) noexcept;
        void knockDown(RE::Actor* actor,const RE::NiPoint3& direction,float force,const char* reason) noexcept;
        void releaseHand(Services& api,const rock::api::grab::HandInteractionState& state) noexcept;
        std::array<Held,2> _held{};
        std::array<HandMotion,2> _hands{};
        float _footCooldown{};
    };
}
