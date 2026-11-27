#pragma once
#include "Services.h"
#include <RE/NetImmerse/NiAVObject.h>
#include <RE/NetImmerse/NiSmartPointer.h>
#include <RE/NetImmerse/NiTransform.h>
#include <RPS/Runtime/Shape.h>
#include <cstdint>
#include <span>

// NPC limb shapes cut from the body the NPC actually has. A race's ragdoll
// shapes are one fixed set of capsules and boxes: they know nothing of the
// body mesh (vanilla, CBBE, Fusion Girl, BodyTalk, any preset), of what he
// wears, of his height or of a skeleton with moved or scaled bones (a knee
// fix's offset nodes), and Havok bodies carry no scale, so they stand off the
// skin in one place and lie inside it in another. A fitted shape is the
// convex hull of the skin that follows a bone, in that bone's frame, at the
// size he is drawn.
//
// Everything here runs in ROCK's NativeInteraction Update callback.
namespace scissors::fitted {
    // What the actor is skinned with now: it changes when a part of his 3D
    // is replaced (clothes, armour, a rebuilt head), which is when his limbs
    // have to be fitted again.
    [[nodiscard]] std::uint64_t worn(RE::NiAVObject* root);

    // Where a bone is read: its node, or, for a bone the engine keeps
    // without a node, its row of the flat bone array on the node at the top
    // of his skeleton (`owner` is then that node). Holding it keeps the
    // owner alive.
    struct Anchor {RE::NiPointer<RE::NiAVObject> owner;std::int32_t row{-1};};
    // The bone's world transform now; false when it cannot be read.
    [[nodiscard]] bool world(const Anchor&,RE::NiTransform& out) noexcept;
    [[nodiscard]] const char* name(const Anchor&) noexcept;

    // The node that holds his flat bone array and how many bones lie in it
    // (0 without one). Anchor{tree,row} is then bone `row`. Never ask the
    // engine for a bone by name instead: it would create a node for it.
    [[nodiscard]] std::int32_t bones(RE::NiAVObject* root,RE::NiPointer<RE::NiAVObject>& tree) noexcept;
    // What places a bone in the world: its transform in its parent's frame
    // and that parent's world transform. A row is rebuilt as parent world x
    // local on every update of the skeleton (141C214B0); a bone with a node
    // is placed by the node's local transform instead. `identity` names the
    // bone the anchor stood for when it was read: rows can leave the array,
    // and the same index then holds another bone.
    // `parentRow` is its parent's row in the array, -1 for a bone that hangs
    // from the array's own node or lies in no array.
    struct Placement {RE::NiTransform local{},parent{};std::uintptr_t identity{};std::int32_t parentRow{-1};};
    [[nodiscard]] bool placement(const Anchor&,Placement& out) noexcept;
    // Sets the bone's transform in its parent's frame; the skeleton's next
    // update carries it to the world and the skin. False, and nothing
    // written, when the anchor no longer stands for `identity`.
    bool place(const Anchor&,const RE::NiTransform& local,std::uintptr_t identity) noexcept;
    // Whether two anchors stand for the same bone now, one by its node and
    // the other by its row included.
    [[nodiscard]] bool same(const Anchor&,const Anchor&) noexcept;

    // A part of a limb that takes a body of its own, which follows `bone`.
    struct Extra {Anchor bone;std::size_t limb{};RPS::Runtime::Physics::ShapeHandle shape;};
    inline constexpr std::size_t kMaxExtras=24;

    struct Report {
        std::uint32_t shapes{};    // skinned shapes read
        std::uint32_t vertices{};  // vertices that follow a limb
        std::uint32_t unowned{};   // vertices no limb's bone moves
        std::uint32_t unread{};    // of those, vertices whose weights were not skinning data
        std::uint32_t rows{};      // bones in his flat bone array; 0 when it was not found
        std::uint32_t nodeless{};  // skin slots sorted through a row, their bone having no node
        std::uint32_t limbless{};  // skin slots whose bone hangs below no limb
        std::uint32_t unbound{};   // skin slots with neither a node nor a row
        std::uint32_t hulls{};     // limbs fitted
        std::uint32_t kept{};      // limbs left with their native shape
        std::uint32_t chains{};    // long chains found (tails), a body per bone
        std::uint32_t bulges{};    // soft parts found (breasts, buttocks), a body each
        std::uint32_t extras{};    // bodies those take
    };
    // The hull of each limb, as he is posed now. limbs[i] is the bone node
    // limb i's body follows (a body's frame is its node's, without the
    // node's scale); out[i] is left empty where too little skin follows the
    // limb for a hull, and the limb then keeps its native shape.
    //
    // Each vertex goes to the limb its bones follow: a bone with no body of
    // its own (fingers, twist bones, offset nodes, the face) counts for the
    // nearest limb above it in the skeleton, whatever the skeleton is, with
    // no bone names. The skeleton is read from the engine's flat bone array
    // where a bone has a row in it, because most of a body mesh's bones
    // have no node to walk up from, and from the scene graph otherwise. A vertex shapes the limb that moves it most, and
    // any other that moves it by kShare or more, so neighbouring hulls meet
    // across a joint. Hair is left out: a hand passes through it.
    //
    // A hull is the farthest vertex in each of kDirections directions, so it
    // lies on or inside the drawn surface everywhere and is never air around
    // it.
    //
    // Two kinds of bone below a limb are not folded into it, found by shape
    // alone. Neither has a limb below it in the skeleton.
    // - A chain: skin that reaches kOutside or more out of the rest of the
    //   limb's hull, slender (kSlender times longer than it is thick) and
    //   that far off the lines from the limb to the limbs below it (which
    //   leaves out twist bones). A tail, a wing, a horn. One hull folded
    //   over it would be a wedge of air that never follows it, so its skin
    //   leaves the limb's hull and each of its bones takes its own.
    // - A bulge: skin that stands kBulge or more out of the rest of the
    //   limb's hull and kBulgeOff off the limb's lines, not slender, and
    //   the smaller part of the limb. A breast, a buttock, a belly, a
    //   face, the toes. It takes one hull that follows its bone, so it
    //   moves with whatever moves that bone (jiggle physics). Its skin
    //   stays in the limb's hull as well: only hands and weapons meet a
    //   part's body, and a shot through it has to land on the limb.
    // A slender part that reaches less than kOutside (a finger) stays with
    // its limb. At most kMaxExtras parts; the rest stay with their limb.
    void build(const Services& api,RE::NiAVObject* root,std::span<RE::NiAVObject* const> limbs,
        std::span<RPS::Runtime::Physics::ShapeHandle> out,std::span<Extra> extras,Report& report);
}
