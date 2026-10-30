#pragma once
#include "Services.h"
#include <array>

namespace RE { class Actor; }

namespace redux::held_actors {
    // Load time: verifies the engine functions. False leaves held-NPC
    // behaviour off; grabbing still works.
    bool install();
    // Game data ready: binds the escort quest of SCISSORS_Redux.esp.
    void bindPlugin();

    /*
     * PLANCK's behaviour for a live NPC a ROCK hand holds by a limb of its
     * active ragdoll, on FO4's own systems:
     * - follow: a quest alias gives him a Follow-player package, so the AI
     *   walks him after the player (FO4 has no keep-offset);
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
        // World retire and disconnect: every alias Redux filled is cleared.
        void clear() noexcept;
        // A loaded save may carry an alias filled when it was made.
        void loaded() noexcept;
    private:
        enum class Mood : std::uint8_t {Normal,Miffed,VeryMiffed,Assaulted};
        struct Held {
            RE::ObjectRefHandle handle{};
            std::uint32_t form{};
            std::uint32_t hands{};          // bit 0 right, bit 1 left
            float grabbedSeconds{};         // PLANCK's accumulated grab time
            float sinceTouched{};
            float sinceLine{};
            float releaseGrace{};
            float pendingKnock{};
            const char* knockReason{""};
            Mood mood{Mood::Normal};
            int alias{-1};
            bool dialogue{};
        };
        struct HandMotion {RE::NiPoint3 local{};RE::NiPoint3 velocity{};bool valid{};std::uint32_t heldForm{};};
        Held* find(std::uint32_t form) noexcept;
        void follow(Held& held,bool on) noexcept;
        void knockDown(RE::Actor* actor,const RE::NiPoint3& direction,float force,const char* reason) noexcept;
        void releaseHand(Services& api,const rock::api::grab::HandInteractionState& state) noexcept;
        std::array<Held,2> _held{};
        std::array<HandMotion,2> _hands{};
        float _footCooldown{};
        bool _aliasesFilled{};
    };
}
