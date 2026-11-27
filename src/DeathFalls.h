#pragma once
#include "Services.h"
#include <RE/Bethesda/BSPointerHandle.h>
#include <RE/NetImmerse/NiPoint.h>
#include <array>
#include <cstdint>

namespace RE { class Actor; class NiAVObject; }

// A killed body falls limp, then may fight death on the ground (with
// ActiveRagdollShotImpacts). The engine's death ragdoll stays the engine's: its
// add runs inside the kill function and nothing about it is delayed. Nothing
// holds him up, keeps him over his feet or bends his legs: he drops as the
// engine's ragdoll does. Once its bodies are dynamic, SCISSORS acts on them with
// impulses only, so stopping at any moment leaves a normal corpse:
// - the killing hit pushes the body it struck, and so does every later hit;
// - a hand may go to the wound, as impulses paired against the torso, which act
//   like his own muscles and add no outside force;
// - once he is down, unless he died at once, he fights it: bouts of effort
//   (curling up, kicking, trying to rise on his elbows, rolling, reaching
//   out and dragging himself), each a set of muscle drives that pull a limb
//   toward a target in his own frame, paired against what it hangs from,
//   with rests between that grow as he weakens, and a few last twitches. How
//   long and how hard follows death_voices' verdict: loud deaths (belly,
//   pelvis, limbs, a lost limb) fight longest, quiet ones (neck, chest)
//   briefly, a head shot or overkill not at all; RagdollDeathSpasmChance
//   decides whether a body fights at all.
// A hand that grabs him ends it, because he is then the player's to move.
// The engine's throw along a killing blow is cut where the engine makes it
// (DeathForce.h), for every actor, so nothing here takes speed back.
//
// Thread model: ROCK's NativeInteraction Update, under the world write lock.
// Bodies are read back and compared by identity each update; whatever vanished
// (a severed limb) is left out, and a lost pelvis or chest ends the fall.
namespace scissors::death_falls {
    // Frame thread, from the bench's telemetry setting: while on, falls log their height every 0.1 s.
    void trace(bool on) noexcept;
    class Runtime {
    public:
        // An owner died.
        void died(RE::ObjectRefHandle handle,std::uint32_t form) noexcept;
        // A hit on an actor no longer owned: the killing shot usually arrives
        // after the actor has been handed back, and later shots push the fall.
        void hit(RE::ObjectRefHandle handle,std::uint32_t form,const RE::NiPoint3& point,const RE::NiPoint3& direction,float damage) noexcept;
        void update(Services& api,const ni::Frame& frame);
        // World retire, disconnect and off.
        void clear() noexcept;
        enum Part : std::size_t {Pelvis,Spine1,Spine2,Chest,Neck,Head,ThighR,ThighL,CalfR,CalfL,FootR,FootL,UpperR,UpperL,ForeR,ForeL,HandR,HandL,kParts};
    private:
        enum class Stage : std::uint8_t {Free,Waiting,Falling,Down};
        struct Body {ni::BodyIdentity identity{};float mass{};bool present{};};
        struct Fall {
            RE::ObjectRefHandle handle{};
            std::uint32_t form{},random{};
            std::uintptr_t root{};              // his 3D, gone or swapped ends the fall
            Stage stage{Stage::Free};
            bool confirmed{},hasHit{},pushed{};
            // Traced only, never pushed: an actor SCISSORS did not drive, killed while the trace is on.
            bool watchOnly{};
            std::array<float,8> kneeRest{};     // each knee's thigh-to-calf turn as the fall began (right, left)
            RE::NiPoint3 point{},direction{};   // the last hit, game units and its travel
            float damage{};
            std::array<Body,kParts> bodies{};
            std::size_t wound{kParts},grip{kParts};
            RE::NiPoint3 forward{};             // his facing at death
            float ground{};                     // where his feet stood, Havok units
            float waited{},elapsed{},downAt{},dyingSeconds{},spasm{},nextSpasm{},nextTrace{};
            // The struggle: its strength (0 none), the bout under way and the rest before the next.
            std::uint8_t voice{},action{};
            float fights{},boutLeft{},boutLength{},rest{},phase{},side{};
            std::size_t crawlHand{kParts};
            bool pulling{};
        };
        Fall* find(std::uint32_t form) noexcept;
        Fall* claim(RE::ObjectRefHandle handle,std::uint32_t form) noexcept;
        bool collect(Services& api,Fall& fall,RE::NiAVObject* root);
        std::array<Fall,8> _falls{};
    };
}
