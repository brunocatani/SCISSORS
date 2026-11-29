#pragma once
#include <RE/NetImmerse/NiPoint.h>
#include <cstdint>
#include <span>

namespace F4SE { class SerializationInterface; }
struct ID3D11Device;
struct ID3D11DeviceContext;
struct ID3D11RenderTargetView;
struct ID3D11ShaderResourceView;

// World paint: blood on floors, walls and objects, painted into the G-buffer
// before lighting by SCISSORS' own pass (TTWVR's world blood map, method doc
// 04), so it is lit, wet and dries like the surface it lies on, with no decal
// limits. surface_paint's hook draws it right after the bodies.
//
// Flow, per pixel of the scene (doc 04): the world position from depth; the
// surface's facing from the smaller of the neighbouring steps (a neighbour
// across an edge, a body on the floor, is the bigger one); the stains filed
// in the pixel's 35.5549-unit world cube (TTWVR's cube) evaluated
// analytically, each kept to its own surface (distance from its plane and
// facing), composited front to back (keep *= 1 - alpha, stopping below
// 0.002); a pixel with no blood is clipped and never rewritten. TTWVR finds a
// pixel's stains through sparse texture pages; here each cube's stains are a
// list in a hash table, newest first, which the game thread extends stain by
// stain and the render thread updates in place (only what changed).
//
// The stains' art is the blood art's world stain families as one texture
// array (tools/build_world_stains.py), layer = the catalogue variant.
//
// Thread model: stain, publish and clearSession run on the game thread;
// render runs on the render submission thread inside surface_paint's hook
// and reads only what publish handed over, taken under a lock held for the
// hand-over alone.
namespace scissors::world_paint {
    // Load time: reads the stain art. False leaves world paint off.
    bool install() noexcept;
    // Game thread. A stain on the surface at point facing normal: travel is
    // the drop's motion along the surface (the art's top), width across it
    // and length along it in game units (the art's whole canvas), layer the
    // catalogue variant.
    void stain(const RE::NiPoint3& point,const RE::NiPoint3& normal,const RE::NiPoint3& travel,float width,float length,std::uint16_t layer) noexcept;
    // Game thread. The kept stains of the player's space whose centres lie
    // within radius of centre, newest first, up to capacity: where each lies,
    // the way its surface faces, its canvas half extents and its age in
    // seconds. For blood that leaves the floor with what lay in it
    // (weapon_blood). Returns how many were written.
    struct Near {RE::NiPoint3 point,normal;float halfWidth{},halfLength{},age{};};
    std::size_t stainsNear(const RE::NiPoint3& centre,float radius,Near* out,std::size_t capacity) noexcept;
    // Game thread. A blood pool's film (blood_pools' simulation): grid x grid
    // points `cell` apart centred on origin, row by row; per point the film
    // depth (game units, negative off the floor) and the ground height
    // relative to origin.z. age: seconds since it began, for its darkening
    // and drying. slot: the pool's own slot, below kMaxPools.
    inline constexpr std::size_t kMaxPools=8;
    void pool(std::size_t slot,const RE::NiPoint3& origin,std::span<const float> depth,std::span<const float> ground,int grid,float cell,float age) noexcept;
    void removePool(std::size_t slot) noexcept;
    // Game thread, every frame: the stains and pools of the player's current space.
    void publish() noexcept;
    void clearSession() noexcept;
    // Render thread, inside surface_paint's pass with its state saved:
    // targets are albedo, material and specular, depth the scene depth's SRV.
    struct Frame {
        ID3D11DeviceContext* context{};ID3D11Device* device{};
        ID3D11RenderTargetView* targets[3]{};ID3D11ShaderResourceView* depth{};
        unsigned width{},height{};bool stereo{};float clock{};
    };
    bool pending() noexcept;          // render thread: anything to draw this frame, or its objects to make or a whole grid to take
    void render(const Frame& frame) noexcept;
    // Co-save (game thread): every kept stain with its space and age; load
    // stages them (record version and length), adopted by the next publish
    // after the session's clear, so a restarted game keeps its floors' blood.
    void save(const F4SE::SerializationInterface& io) noexcept;
    void load(const F4SE::SerializationInterface& io,std::uint32_t version,std::uint32_t length) noexcept;
    void revert() noexcept;
}
