#pragma once
#include <RE/NetImmerse/NiPoint.h>

namespace RE { class Actor; }
namespace F4SE { class SerializationInterface; }

// Surface paint: blood, wounds and other marks SCISSORS writes into the
// scene's surfaces before lighting, so they are lit like the surface itself.
// SCISSORS owns it alone and publishes no interface for it.
//
// The pass runs inside the engine's deferred renderer, right after the
// G-buffer is complete and before decals and lighting read it: SCISSORS
// replaces the G-buffer end job's call slot (its std::function _Do_call), calls
// the engine's job first, then paints. Evidence:
// DOCS_STORAGE/SCISSORS/17-11-2026/FO4VR_Render_Hook_Research.md.
//
// Bodies: each painted skinned shape is drawn again with SCISSORS' shaders,
// skinned from the shape's own bone palette exactly as the engine's skinned
// vertex shader does it (both eyes in one instanced draw), and its stains are
// evaluated per pixel in the shape's bind space, so they stay on the skin
// however he moves. Only the albedo is written for now.
//
// Thread model: soak, publish and clearSession run on the game thread. The
// hook runs on the engine's render submission thread with the renderer lock
// held, once per world frame, while the game thread waits for the queue; it
// reads only the snapshot publish made for that frame.
// Paint outlives its shape: when a painted shape leaves the scene (his 3D
// rebuilt as he gets up, changes clothes or his cell reloads) its marks and
// holes are kept by actor, shape name and triangle count, and go back onto
// that shape when it is in the scene again (restore). They are in its bind
// space, so they land where they were. The co-save carries them (save, load).
namespace scissors::surface_paint {
    // Load time. Verifies every engine site the pass reads or replaces and
    // installs the hook; false leaves surface paint off.
    bool install() noexcept;
    // Any thread after load: the pass is installed, so the wounds, bruises
    // and soaks laid below are drawn. Set once at load, before any hit.
    bool installed() noexcept;
    // kGameDataReady, main thread. Loads the game's own flesh textures (the
    // human meat cap and collar texture sets of Fallout4.esm) that line wound
    // cavities; without them the cavities keep flat colours.
    void loadFlesh() noexcept;
    // Game thread. Blood soaks into the skin around point (world), radius in
    // game units, strength 0..1, on every body shape of the actor it reaches.
    void soak(RE::Actor& actor,const RE::NiPoint3& point,float radius,float strength) noexcept;
    // Game thread. A bruise under the skin around point, as soak lays blood:
    // a red flush that spreads and darkens to blue-purple over minutes, never wet.
    void bruise(RE::Actor& actor,const RE::NiPoint3& point,float radius,float strength) noexcept;
    // Game thread. The trauma halo round an opening: a bruise as above, but
    // only on bare skin (decals::Surfaces::BareSkin), never on clothing,
    // armour or hair. haloAlong lays one capsule from `from` to `to` (world,
    // on the skin) on every bare-skin shape both ends reach.
    void halo(RE::Actor& actor,const RE::NiPoint3& point,float radius,float strength) noexcept;
    void haloAlong(RE::Actor& actor,const RE::NiPoint3& from,const RE::NiPoint3& to,float radius,float strength) noexcept;
    // Game thread. Fine blood droplets round a shot wound on every surface
    // within radius (skin, clothing and hair alike), densest at point and
    // thinning to none at radius; strength 0..1 is how many there are.
    void speckle(RE::Actor& actor,const RE::NiPoint3& point,float radius,float strength) noexcept;
    // Game thread. One mark on a shape: a capsule from `from` to `to` in the
    // shape's bind space (decals::PosedShape::bind). A shape keeps its last 1024
    // marks. The handle lets the caller move the mark's end while it is the
    // same mark; once replaced, extend does nothing.
    struct Mark {std::uint32_t slot{},index{},generation{};};
    // What made an opening, which decides the damaged skin round it: its
    // torn lip at the edge and the band past it (kHoleShader).
    // BulletEntry: a tight abrasion collar, nearly black at the edge.
    // BulletExit, Crater: everted and torn, a wide irregular raw red lip.
    // Slit (a stab, a cut's link): a thin wet dark-red lip, almost no band.
    // Split (a blunt blow's split): bruised, swollen-looking red-purple edges.
    enum class HoleProfile : std::uint32_t {BulletEntry,BulletExit,Crater,Slit,Split};
    // Game thread. A wound's opening on the skin nearest point (world): a
    // cavity along `into` (world, into the body), elliptical with
    // radiusAcross along `across` and radiusSide perpendicular to it,
    // narrowing toward depth (game units); ragged: how far its edge wanders,
    // in radii (0.25 a clean puncture, more for a torn exit). The profile
    // shapes its surround, whose width paint takes from the profile and the
    // radii in game units. A shape keeps its last 256.
    void hole(RE::Actor& actor,const RE::NiPoint3& point,const RE::NiPoint3& into,const RE::NiPoint3& across,float radiusAcross,float radiusSide,float depth,float ragged,HoleProfile profile) noexcept;
    Mark mark(RE::Actor& actor,RE::NiAVObject* shape,const RE::NiPoint3& from,const RE::NiPoint3& to,float radius,float strength) noexcept;
    void extend(const Mark& handle,const RE::NiPoint3& to,float strength) noexcept;
    // Game thread. A run's trail carried onto the hair overlay lying over the
    // skin at `to` (world), which would hide it: extends `open` while it is
    // still on that overlay, else starts a new mark there from `from`. An
    // empty handle where no overlay lies.
    Mark hairTrail(RE::Actor& actor,const Mark& open,const RE::NiPoint3& from,const RE::NiPoint3& to,float radius,float strength) noexcept;
    // Game thread, every frame: what the next world render paints.
    void publish() noexcept;
    // Game thread, first frame after a save load or new game.
    void clearSession() noexcept;
    // Game thread, each update before publish: kept paint back onto shapes in the scene again.
    void restore() noexcept;
    // Co-save (game thread): every shape's paint, ages in seconds; load stages
    // it (record version), and the next restore after the session's clear adopts it.
    void save(const F4SE::SerializationInterface& io) noexcept;
    void load(const F4SE::SerializationInterface& io,std::uint32_t version) noexcept;
    void revert() noexcept;
}
