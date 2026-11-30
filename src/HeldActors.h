#pragma once
#include "Services.h"
#include <array>

namespace RE { class Actor; }

namespace scissors::held_actors {
    // Load time: verifies the engine functions. False leaves held-NPC
    // behaviour off; grabbing still works.
    bool install();

    /*
     * PLANCK's behaviour for a live NPC a ROCK hand holds by a limb of its
     * active ragdoll, on FO4's own systems:
     * - taken along by the hand: his balance (stumbles::Runtime::hold) keeps
     *   his root where the held limb sits at the place the hand wants it as
     *   it sat when taken, PLANCK's keep-offset, through the active
     *   ragdoll's root authority: his own step is replaced, so he goes with
     *   the hand, calm or hostile, and steps to keep his feet under him. He
     *   keeps his facing, or turns to the player (HeldNpcFacesPlayer). A
     *   held foot or a seated actor is not taken along; let go, he catches
     *   himself and his own movement resumes;
     * - aggression: holding him makes him complain (the vanilla
     *   bumped-into lines), then sound an assault alarm;
     * - knockdown: letting go with a fast hand, or dragging his foot far
     *   from under him, knocks him down through the native push;
     * - Action Points: holding drains the player's AP and lets go at zero
     *   (HeldNpcCostsActionPoints).
     * Runs in ROCK's NativeInteraction update (game thread).
     */
    class Runtime {
    public:
        void update(Services& api,const ni::Frame& frame);
        // World retire and disconnect.
        void clear() noexcept;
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
            bool steering{};                // the hand takes him along (logged at each change)
            bool restValid{};
            bool wantedValid{};
            bool footHeld{};
            bool dialogue{};
            bool steerRefused{};            // logged once per hold
        };
        // unownedForm: the live NPC in this hand whom no active ragdoll drives, logged once.
        // sinceTrace, recover*: telemetry only, the hold's trace clock and the limb let go last.
        // toldForm: the living NPC the Events interface was told this hand holds.
        struct HandMotion {
            RE::NiPoint3 local{};RE::NiPoint3 velocity{};bool valid{};std::uint32_t heldForm{},gripBody{},unownedForm{};RE::NiPoint3 gripOffset{};float gripDistance{};
            float sinceTrace{},recoverSeconds{};std::uint32_t recoverBody{},recoverForm{},toldForm{};
        };
        Held* find(std::uint32_t form) noexcept;
        void steer(Services& api,Held& held,RE::Actor* actor,const RE::NiPoint3& player,bool facesPlayer) noexcept;
        // The hand no longer takes him along (logged); the hold on his balance lapses by itself.
        void release(Held& held) noexcept;
        void knockDown(RE::Actor* actor,const RE::NiPoint3& direction,float force,const char* reason) noexcept;
        void releaseHand(Services& api,const rock::api::grab::HandInteractionState& state) noexcept;
        std::array<Held,2> _held{};
        std::array<HandMotion,2> _hands{};
        float _footCooldown{};
    };
}
