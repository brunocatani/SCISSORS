#pragma once
#include <RE/Bethesda/BGSTextureSet.h>
#include <RE/Bethesda/TESForms.h>
#include <RE/NetImmerse/NiAVObject.h>
#include <cstdint>

// The game's own decal placement (BGSDecalManager), driven with an explicit
// frame instead of the vanilla random roll. Engine facts and offsets:
// Docs/SCISSORS_Redux/docs/BloodAndWounds.md.
namespace redux::decals {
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
    // context the vanilla placement uses). Returns false when refused. A
    // skinned decal also covers the face parts it reaches (FaceGen heads,
    // which the engine's walk skips), through static copies of those parts.
    bool place(const Placement& placement) noexcept;
    // Game thread. While on, decals neither expire nor give way to newer ones
    // (the engine's decal count, per-actor, per-frame and lifetime settings are
    // overridden); off restores the values the INIs loaded.
    void keepAll(bool on) noexcept;
    // The actor's decal node (BGSDecalNode, a child of its fade node), which
    // holds a node and meshes for every kept wound. Scene walks for limbs,
    // bones or body parts skip it: it grows without bound while decals stay.
    bool isDecalNode(const RE::NiAVObject* object) noexcept;
}
