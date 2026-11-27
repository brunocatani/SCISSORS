#pragma once
#include "FittedShapes.h"
#include <RE/Bethesda/BSPointerHandle.h>
#include <RE/NetImmerse/NiPoint.h>
#include <RE/NetImmerse/NiTransform.h>
#include <array>
#include <atomic>
#include <cstdint>
#include <string>

// Soft tissue that swings. An NPC's breast, buttock, belly and genital bones
// are animated by nothing: the skeleton carries them rigidly with the chest
// and the pelvis. Each gets a spring here. The bone stays where the animation
// puts it while he moves steadily and swings off that place when he speeds
// up, stops, turns or lands a step, within a travel limit, and a hand that
// presses on the part's body pushes it in and holds it there.
//
// Only the bone's transform in its parent's frame is written (fitted::place);
// the engine carries it to the world and the skin on the skeleton's next
// update, and the part's collision body follows the bone as before. Every
// bone is put back when its actor is released.
//
// Everything runs in ROCK's NativeInteraction Update callback, which is also
// where the fitted shapes read the same bones. Pushes are recorded from
// ROCK's hand contact callback, which that Update drains.
namespace scissors::jiggle {
    // A body skeleton with every soft chain (breasts, buttocks, belly,
    // genitals, thighs) has 34 such bones.
    inline constexpr std::size_t kMaxBones=40;

    // How one kind of tissue swings. Lengths in game units.
    struct Tissue {
        const char* name;
        float hertz;    // how fast it swings back and forth
        float damping;  // 0 swings for ever, 1 settles without a swing
        float travel;   // the farthest it leaves its place, a whole chain together
        float follow;   // how much of its bone's acceleration throws it (0 to 1)
    };

    struct Report {
        std::uint32_t bones{};      // swinging now
        std::uint32_t lost{};       // bones whose row came to hold another bone
        float farthest{};           // the largest offset this update, game units
        std::uint32_t pushed{};     // bones a hand held this update
        // Whether the writes reach the drawn body: the largest offset the
        // last update asked for, the largest the skeleton then showed, and
        // the bones whose written transform the engine replaced with its own.
        float asked{},applied{};
        std::uint32_t rewritten{};
        std::array<char,40> rewrittenBone{};    // the first of them
        // Whether his skeleton is updated once for every update here: bone
        // updates in all, and those that found the bone's unswung place
        // exactly where the update before left it. A skeleton updated at
        // another pace shows as a large share of them while he walks, and
        // would make each bone's measured pace jump between zero and double.
        std::uint32_t updates{},still{};
    };

    class Body {
        struct Bone {
            fitted::Anchor at;
            std::uintptr_t identity{};
            const Tissue* tissue{};
            // The bone's transform in its parent's frame as the engine holds
            // it without the swing, and what the last update wrote there. A
            // local transform that is neither is the engine's own new value
            // (an animation that drives the bone after all) and becomes the
            // rest.
            RE::NiTransform rest{},written{};
            bool wrote{},started{},paced{};
            // A link of a chain takes this share of its tissue's travel and
            // throw: one over the chain's length.
            float share{1.0f};
            // Where the unswung bone stood at the last update and how fast it
            // moved; the swing as an offset from that place and its speed
            // against the bone's own, all in the world's axes.
            RE::NiPoint3 place{},pace{},offset{},speed{};
            // A hand on the part: the direction it presses in, how fast it
            // moves that way, how far it still is from the part, and how
            // long the press still counts.
            RE::NiPoint3 into{};
            float pressSpeed{},pressGap{},pressSeconds{};
        };
        std::array<Bone,kMaxBones> _bones{};
        std::size_t _count{};
        void put(Bone&);
    public:
        // Takes his soft-tissue bones, after putting back any it held.
        // Returns how many it found.
        std::size_t find(RE::NiAVObject* root);
        // Advances every spring by deltaSeconds and writes the bones.
        void update(float deltaSeconds,Report& report);
        // A hand touches the part that follows `bone`: `into` is the
        // direction from the hand into the part, `speed` the hand's speed
        // along it, game units a second (negative while it draws away), and
        // `gap` how far the hand still is from the part (negative where it
        // has sunk in).
        void press(const fitted::Anchor& bone,const RE::NiPoint3& into,float speed,float gap);
        // Puts every bone back where the engine had it and forgets them.
        void release();
        [[nodiscard]] std::size_t count() const {return _count;}
        // The bones' names, for the log line written when they are taken.
        [[nodiscard]] std::string names() const;
    };

    // A hand on a body, as ROCK's hand contact callback reported it: the
    // body, the direction from the hand into it, the hand's speed along that
    // direction (game units a second) and how far the hand still is from it.
    struct Touch {std::uintptr_t world{};std::uint32_t body{};RE::NiPoint3 into{};float speed{},gap{};};
    inline constexpr std::size_t kMaxTouches=32;

    // The living NPCs around the player whose soft tissue swings: the
    // nearest kMaxActors within kReachGame, found again every half second.
    // It reaches far past NPC collision, because a body is seen swinging
    // long before a hand can touch it.
    class Runtime {
        static constexpr std::size_t kMaxActors=24;
        struct Actor {
            RE::ActorHandle handle{};
            std::uint32_t form{};
            std::uintptr_t root{};
            Body body;
        };
        std::array<Actor,kMaxActors> _actors{};
        std::uintptr_t _world{};
        float _discovery{},_report{};
        Report _seen{};
        // Touches cross from the physics threads to the update under this
        // flag. A physics thread never waits for it: a touch that finds it
        // taken is dropped, and the next substep reports the hand again.
        std::atomic_flag _touchBusy=ATOMIC_FLAG_INIT;
        std::array<Touch,kMaxTouches> _touches{};
        std::size_t _touchCount{};
        void discover(const ni::Frame&);
        void release(Actor&);
    public:
        void update(const ni::Frame&);
        // ROCK's hand contact callback, any physics thread.
        void touched(const Services&,const ni::HandContact&);
        // Update callback: moves the touches recorded since the last call
        // into `out` and returns how many.
        std::size_t take(std::array<Touch,kMaxTouches>& out);
        // A hand on a part of that actor (Body::press); `gap` is how far the
        // hand still is from the part, game units, negative where it has
        // sunk in.
        void press(std::uint32_t form,const fitted::Anchor& bone,const RE::NiPoint3& into,float speed,float gap);
        // Puts every bone of every actor back.
        void clear();
    };
}
