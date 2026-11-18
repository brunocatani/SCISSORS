#pragma once
#include <RE/NetImmerse/NiPoint.h>
#include <cstdint>

namespace RE { class Actor; class NiAVObject; }

// Real removal: a crater takes the skin (and the armour over it) out of an
// NPC's mesh, so what is behind it shows through the gap. Nothing in the
// shared mesh changes; each struck shape draws its own index list.
//
// The engine already draws a shape from a per-shape index list: a
// dismembered BSSubIndexTriShape's custom index buffer (+0x1B8, its index
// count at +0x1C0; vfunc 0x200 returns it, 141D571A0), which the geometry draw
// (142891890, reached for sub-index and dynamic shapes from 1428909C0) and the
// depth and shadow batches (the record builder at 142814EA0) bind instead of
// the renderer data's own. A cut builds that list from the shape's current
// one with every triangle inside the crater collapsed onto its first vertex
// (the draw ranges of the shape's segments stay valid, because no index
// moves), through the renderer's index buffer factory (141D901B0, a CPU copy
// kept at +0x08 for the decal builder's readback). A sub-index shape takes it
// in its own field as the engine's setter (141D56BA0) does; a FaceGen head
// (BSDynamicTriShape), whose vfunc 0x200 returns nothing, gets it from that
// vtable slot, which answers for the cut heads only.
//
// Thread model: cut, update and clearSession run on the game thread. The
// slot hook runs on render threads and reads one table of atomics. A buffer
// replaced or dropped is released (141D90210) only kReleaseUpdates game
// updates later, because a draw on the render thread may still hold it.
namespace scissors::body_cuts {
    bool install();
    // Every sub-index and FaceGen shape of his within `radius` of `centre`
    // loses the triangles whose posed centre lies inside the crater: an
    // ellipsoid `radius` across and deeper along `into`, its rim ragged.
    void cut(RE::Actor& actor,const RE::NiPoint3& centre,const RE::NiPoint3& into,float radius) noexcept;
    // The cut index list a FaceGen shape draws with (sub-index shapes carry
    // theirs in their own field). Game thread.
    bool indexFor(const RE::NiAVObject* shape,void*& holder,std::uint32_t& count) noexcept;
    bool isCut(const RE::NiAVObject* shape) noexcept;
    void update() noexcept;
    void clearSession() noexcept;
}
