#pragma once
#include "Services.h"
#include <RPS/Runtime/Shape.h>
#include <cstdint>
#include <span>

namespace RE { class NiAVObject; }

// NPC limb shapes cut from the body the NPC actually has. A race's ragdoll
// shapes are one fixed set of capsules and boxes: they know nothing of the
// body mesh (vanilla, CBBE, Fusion Girl, BodyTalk, any preset), of what he
// wears, of his height or of a skeleton with scaled bones, and Havok bodies
// carry no scale, so they stand off the skin in one place and lie inside it
// in another. A fitted shape is the convex hull of the skin that follows the
// limb's bone, in that bone's frame, at the size he is drawn.
//
// Everything here runs in ROCK's NativeInteraction Update callback.
namespace scissors::fitted {
    // What the actor is skinned with now: it changes when a part of his 3D
    // is replaced (clothes, armour, a rebuilt head), which is when his limbs
    // have to be fitted again.
    [[nodiscard]] std::uint64_t worn(RE::NiAVObject* root);

    struct Report {
        std::uint32_t shapes{};    // skinned shapes read
        std::uint32_t vertices{};  // vertices that follow a limb
        std::uint32_t unowned{};   // vertices no limb's bone moves
        std::uint32_t hulls{};     // limbs fitted
        std::uint32_t kept{};      // limbs left with their native shape
    };
    // The hull of each limb, as he is posed now. limbs[i] is the bone node
    // limb i's body follows (a body's frame is its node's, without the
    // node's scale); out[i] is left empty where too little skin follows the
    // limb for a hull, and the limb then keeps its native shape.
    //
    // Each vertex goes to the limb its bones follow: a bone with no body of
    // its own (fingers, twist bones, breast and belly bones, the face) counts
    // for the nearest limb above it in the skeleton, whatever the skeleton
    // is. A vertex shapes the limb that moves it most, and any other that
    // moves it by kShare or more, so neighbouring hulls meet across a joint.
    // Hair is left out: a hand passes through it.
    //
    // A hull is the farthest vertex in each of kDirections directions, so it
    // lies on or inside the drawn surface everywhere and is never air around
    // it. Being convex it still bridges a hollow between two bulges of one
    // limb (between the breasts, between the buttocks).
    void build(const Services& api,RE::NiAVObject* root,std::span<RE::NiAVObject* const> limbs,
        std::span<RPS::Runtime::Physics::ShapeHandle> out,Report& report);
}
