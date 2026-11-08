#pragma once
#include "Services.h"
#include <RE/Bethesda/BSPointerHandle.h>
#include <RE/NetImmerse/NiPoint.h>
#include <array>
#include <cstdint>

namespace RE { class Actor; class NiAVObject; }

// A dying body fights the fall (with bActiveRagdollShotImpacts). The engine's
// death ragdoll stays the engine's: its add runs inside the kill function and
// nothing about it is delayed. Once its bodies are dynamic, SCISSORS acts on them
// with impulses only, so stopping at any moment leaves a normal corpse:
// - a support force under the pelvis and chest that decays over about a
//   second, external and honest about it, because a dead ragdoll has no muscles;
// - the torso kept over the feet, weakening, so he tips instead of folding at once;
// - the knees pushed forward as the support fades, or straight legs hold him up
//   like stilts;
// - a hand to the wound and the other braced toward the fall, as impulses paired
//   against the torso, which act like his own muscles and add no outside force;
// - once he is down, unless he died at once, he fights it: bouts of effort
//   (curling up, kicking, trying to rise on his elbows, rolling, reaching
//   out and dragging himself), each a set of muscle drives that pull a limb
//   toward a target in his own frame, paired against what it hangs from,
//   with rests between that grow as he weakens, and a few last twitches. How
//   long and how hard follows death_voices' verdict: loud deaths (belly,
//   pelvis, limbs, a lost limb) fight longest, quiet ones (neck, chest)
//   briefly, a head shot or overkill not at all; fRagdollDeathSpasmChance
//   decides whether a body fights at all.
// A head shot drops him at once. A very heavy hit gets no support. A hand that
// grabs him ends it, because he is then the player's to move.
//
// A killing hit can throw the whole body along the shot, 4 to 6 m/s from a pistol,
// and no support survives that. The first such throw goes back but for a share
// (fRagdollDeathThrow) as one change to every body, so it bends nothing and leaves
// the speed he was already moving at. A very heavy hit keeps its whole throw.
//
// Thread model: ROCK's NativeInteraction Update, under the world write lock.
// Bodies are read back and compared by identity each update; whatever vanished
// (a severed limb) is left out, and a lost pelvis or chest ends the fall.
namespace scissors::death_falls {
    // Frame thread, from the bench's telemetry setting: while on, falls log their height every 0.1 s.
    void trace(bool on) noexcept;
    class Runtime {
    public:
        // An owner died, moving at this root velocity (game units per second).
        void died(RE::ObjectRefHandle handle,std::uint32_t form,const RE::NiPoint3& rootVelocity) noexcept;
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
            bool confirmed{},hasHit{},pushed{},throwTaken{};
            RE::NiPoint3 point{},direction{};   // the last hit, game units and its travel
            RE::NiPoint3 walked{};              // how he was moving as he died, game units per second
            float damage{};
            std::array<Body,kParts> bodies{};
            std::size_t wound{kParts},grip{kParts};
            RE::NiPoint3 forward{};             // his facing at death
            float ground{};                     // where his feet stood, Havok units
            float waited{},elapsed{},downAt{},fallSeconds{},support{},upright{},dyingSeconds{},spasm{},nextSpasm{},nextTrace{};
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
