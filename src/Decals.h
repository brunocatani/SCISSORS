#pragma once
#include <RE/Bethesda/BGSTextureSet.h>
#include <RE/Bethesda/TESForms.h>
#include <RE/NetImmerse/NiAVObject.h>
#include <array>
#include <cstdint>
#include <span>
#include <vector>

// The game's own decal placement (BGSDecalManager), driven with an explicit
// frame instead of the vanilla random roll.
namespace scissors::decals {
    // Load time. Verifies every native entry point and installs the skinned
    // decal rotation override; place() refuses to run without it.
    bool install();
    struct Placement {
        RE::NiPoint3 position{};
        RE::NiPoint3 into{};    // unit projection direction, into the surface
        // Unit direction on the surface that the texture's top points along:
        // the cut, or the travel of the blood (decal art convention).
        RE::NiPoint3 along{};
        float length{}, width{}, depth{}; // length along `along`; skinned decals are square (length)
        RE::BGSTextureSet* textures{};
        // Quarter of a 2x2 atlas, 0..3; 0xFF for a record flagged No
        // Subtextures (as the vanilla handler sets it).
        std::uint8_t subTexture{};
        float colour[3]{1.0f,1.0f,1.0f};
        bool alphaBlend{true}, alphaTest{}, parallax{}, multiplicative{};
        float shininess{}, parallaxScale{};
        std::uint8_t parallaxPasses{};
        // Skinned decal on this subtree when set; world decal otherwise.
        RE::NiAVObject* skin{};
        std::uint32_t bodyParts{}; // skinned: bit (limb + 1) per hit limb
        RE::TESObjectCELL* cell{};
    };
    // Game thread, or the native hit thread inside the blood handler (the same
    // context the vanilla placement uses). Returns false when refused. These
    // decals stay off faces: surface paint opens SCISSORS' wounds there.
    bool place(const Placement& placement) noexcept;
    // Game thread, every frame. Face copies waiting for the decal builder
    // follow the head bone, so their decals land where the hit was however
    // the head moves before the build.
    void followHeads() noexcept;
    // Game thread. While on, decals neither expire nor give way to newer ones
    // (the engine's decal count, per-actor, per-frame and lifetime settings are
    // overridden), and every vanilla skinned decal also covers the face parts
    // it reaches (FaceGen heads, which the engine's walk skips) through static
    // copies of those parts, and projects along its hit instead of across it.
    // Off restores the values the INIs loaded and leaves faces to the engine.
    // On for BloodEffects, whose wounds must stay, and on its own for
    // GameBloodFixes: none of it needs the hit hook or surface paint. Stays
    // off when install() failed.
    void keepAll(bool on) noexcept;
    // Where a line from `start` along `direction` meets an actor's skin as
    // currently posed, within `length`: distances to the first crossing (the
    // entry) and the last (the exit), with the skin's normals facing out of
    // the body there. A line that crosses no skin (through hair, which is
    // alpha tested and takes no decal) reports the skin vertex nearest to it
    // within `reach`, with its outward normal. Skinned meshes are posed on the
    // CPU the way the decal builder poses them, FaceGen parts included. Same
    // threads as place().
    struct Crossing {
        bool found{},nearby{};
        float entry{},exit{},nearDistance{};
        RE::NiPoint3 entryNormal{},exitNormal{},nearPoint{},nearNormal{};
        // The last crossing at which the line comes out of him (a triangle
        // wound out of the body along the line), its distance and outward
        // normal. The exit above is only the last skin met: on a line that
        // ends inside him that is the near side of a layer or part it went
        // into (the body under a chest plate), not a way out.
        bool leaves{};
        float leave{};
        RE::NiPoint3 leaveNormal{};
        // Why a search found what it found: the meshes it met, by outcome.
        // culled: hidden by the engine; other: not opaque skinned geometry;
        // boundMissed: the mesh's bound does not reach the line (boundMiss:
        // the smallest distance by which one missed); unreadable: no pose
        // without the GPU; posed: skinned and tested.
        std::uint16_t culled{},other{},boundMissed{},unreadable{},posed{};
        float boundMiss{-1.0f};
    };
    bool crossSkin(RE::NiAVObject* skin,const RE::NiPoint3& start,const RE::NiPoint3& direction,float length,float reach,Crossing& crossing) noexcept;
    // Every opaque, statically skinned shape of the subtree whose posed skin
    // passes within `reach` of `point`: the shape and the point carried into
    // its bind space (the stored vertex frame the skinning shader reads) through
    // the nearest posed triangle. Face parts are keyed to their dynamic positions.
    // Same threads as crossSkin; returns how many were written.
    // triangle and weights: the nearest posed triangle (index into the shape's
    // drawn index list / 3) and the point's barycentric weights on it.
    struct BindPoint {RE::NiAVObject* shape{};RE::NiPoint3 bind{};float distance{};std::uint32_t triangle{};RE::NiPoint3 weights{};};
    // Skin: opaque shapes only (bodies, clothing, armour). SkinAndHair: also
    // hair (hair: overlays and strands), which takes its own copy of the
    // paint where it lies. BareSkin: only the opaque shapes that are bare
    // skin (bareSkin). HairOverlay: hair overlays alone (hairOverlay), so a
    // query for them poses no other shape.
    enum class Surfaces : std::uint8_t {Skin,SkinAndHair,BareSkin,HairOverlay};
    std::size_t bindPoints(RE::NiAVObject* skin,const RE::NiPoint3& point,float reach,Surfaces surfaces,BindPoint* out,std::size_t capacity) noexcept;
    // Hair: skinned geometry whose lighting shader tints it from the hair
    // palette (shader flag bit 4) or the hair tint (bit 18), with an alpha
    // property, no eye data. Vanilla FaceGen heads carry it as separate
    // BSDynamicTriShapes (HairFemale31, HairMale15_Hairline, BigBeard12...),
    // chargen heads as BSSubIndexTriShapes. Two kinds, by the alpha
    // property's flags:
    // - an overlay (hairOverlay: blends, bit 0; the hairlines, alpha 10ED):
    //   blended into the G-buffer's albedo, writing depth, so it hides the
    //   paint on the skin below it;
    // - strands (hairStrands: tests, bit 9, and does not blend; the hair and
    //   beards themselves, alpha 12EC, threshold 90): drawn alpha tested into
    //   the G-buffer.
    // Same threads as bindPoints.
    bool hairOverlay(const RE::NiAVObject* shape) noexcept;
    bool hairStrands(const RE::NiAVObject* shape) noexcept;
    bool hair(const RE::NiAVObject* shape) noexcept;
    // Where a line from `start` along `direction`, within `length`, crosses
    // the actor's hair as posed now: per hair shape it crosses, the first and
    // last crossing's distance and bind point (a full head of hair is layered
    // cards a few units deep). Same threads as crossSkin; returns how many
    // were written.
    struct HairCrossing {RE::NiAVObject* shape{};float first{},last{};RE::NiPoint3 firstBind{},lastBind{};};
    std::size_t crossHair(RE::NiAVObject* skin,const RE::NiPoint3& start,const RE::NiPoint3& direction,float length,HairCrossing* out,std::size_t capacity) noexcept;
    // Bare skin: a skinned shape whose lighting shader renders it with the
    // engine's skin-tint or face material (the race's skin colour), which the
    // engine picks from the skin-tint and face shader flags; clothing, armour
    // and hair never take it. Skin that keeps another material (a super
    // mutant's body: the creature template) is not bare skin. Same threads as bindPoints.
    bool bareSkin(const RE::NiAVObject* shape) noexcept;
    // A FaceGen part (positions in its dynamic block): heads, mouths, eyes, hair. Same threads as bindPoints.
    bool faceGenShape(const RE::NiAVObject* shape) noexcept;
    // One statically skinned shape as this thread's open SkinSession poses it:
    // world positions, stored (bind) positions and normals (normals empty when
    // the shape stores none), and the index list it draws (a dismembered
    // shape's visible triangles only). Valid until the session closes.
    struct PosedShape {
        std::span<const RE::NiPoint3> world,bind,normals;std::span<const std::uint16_t> indices;
    };
    bool posedShape(RE::NiAVObject* shape,PosedShape& out) noexcept;
    // A skinned shape's bone nodes, slot by slot, as its vertices index them
    // (BSSkin::Instance: the array at +0x10, its live count at +0x20, the
    // layout the native iterator at 1402888E0 reads, checked at first use).
    // Returns how many were written; 0 for an unskinned shape or one with
    // more bones than `capacity`. Any thread that may read the scene.
    //
    // A slot is null for a bone that has no node: the engine keeps an
    // actor's bones in one flat array (BSFlattenedBoneTree) and makes a node
    // only for those something asked for, so most of a body's `_skin` bones
    // have none. `worlds`, when given, takes each slot's world transform as
    // skinning reads it (the array at +0x28): the node's (node +0x70), or
    // the bone's row of the flat array (row +0x40), which is how such a bone
    // is found. The binder at 1401CD1C0 writes both arrays slot by slot.
    std::size_t skinBones(const RE::NiAVObject* shape,RE::NiAVObject** out,std::size_t capacity,const RE::NiTransform** worlds=nullptr) noexcept;
    // The bones that move each vertex of a skinned shape: four bone slots
    // (skinBones) and their weights, from the stored vertex records
    // (BLENDWEIGHT four halves, BLENDINDICES four bytes after them). False
    // for a shape without skinning data or CPU copies. Same threads as posedShape.
    struct Influence {std::array<std::uint8_t,4> bone{};std::array<float,4> weight{};};
    bool skinInfluences(RE::NiAVObject* shape,std::vector<Influence>& out) noexcept;
    // The index buffer holder and index count the shape draws with: a
    // dismembered sub-index shape's custom buffer (hidden parts left out),
    // else its own. Holder layout: ID3D11Buffer* +0x00, byte offset +0x48.
    // Game thread.
    struct IndexSource {void* holder{};std::uint32_t count{};};
    IndexSource indexSource(RE::NiAVObject* shape) noexcept;
    // While one is alive on a thread, crossSkin and place on that thread pose
    // each skinned mesh once and reuse it. Open one around a single hit's or
    // placement's synchronous work only, never across frames: the actor's
    // pose and meshes must not change while it is open. Sessions nest.
    // Time spent posing meshes on the CPU since the last call, by step
    // (read-back, skinning, decoding the stored vertices), in QPC ticks, any thread.
    struct SkinTimes {std::uint64_t meshes{},vertices{},readBack{},skin{},decode{};};
    SkinTimes takeSkinTimes() noexcept;
    class SkinSession {
    public:
        SkinSession() noexcept;
        ~SkinSession();
        SkinSession(const SkinSession&)=delete;SkinSession& operator=(const SkinSession&)=delete;
    };
    // The actor's decal node (BGSDecalNode, a child of its fade node), which
    // holds a node and meshes for every kept wound. Scene walks for limbs,
    // bones or body parts skip it: it grows without bound while decals stay.
    bool isDecalNode(const RE::NiAVObject* object) noexcept;
}
