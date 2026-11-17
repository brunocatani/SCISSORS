#pragma once
#include <RE/NetImmerse/NiPoint.h>
#include <RE/NetImmerse/NiTransform.h>
#include <array>
#include <cstddef>

namespace RE { class Actor; class NiAVObject; }

// The bones a wound is carried on, so blood keeps coming from where the wound
// is however the body moves or falls (blood pools, bleeding sites). A wound is
// kept as a bone index and a point in that bone's frame; the bone nodes are
// looked up again whenever they are needed and never kept, because the actor's
// 3D can be rebuilt at any time.
//
// Thread model: game thread only (the blood update in ROCK's frame callback).
namespace scissors::wound_bones {
    inline constexpr std::array<const char*,18> kBones{"Head","Neck","Chest","SPINE2","SPINE1","Pelvis",
        "LArm_UpperArm","LArm_ForeArm1","LArm_Hand","RArm_UpperArm","RArm_ForeArm1","RArm_Hand",
        "LLeg_Thigh","LLeg_Calf","LLeg_Foot","RLeg_Thigh","RLeg_Calf","RLeg_Foot"};
    inline constexpr std::size_t kTorso=4; // SPINE1
    using Bones=std::array<RE::NiAVObject*,kBones.size()>;

    // This frame's bone nodes of his 3D (null where his skeleton has none);
    // false without a 3D or a torso bone.
    bool of(RE::Actor& actor,Bones& bones) noexcept;
    // The bone whose node lies nearest to a world point (the torso when none is found).
    std::size_t nearest(const Bones& bones,const RE::NiPoint3& point) noexcept;

    // The engine applies a child's local vector through its parent's columns:
    // world = T + R^T (s v) (ROCK MeshGrab transformPoint, from the engine's
    // compose path). R v puts a wound taken while he stood on the wrong side of
    // the bone once he lies down.
    RE::NiPoint3 toWorld(const RE::NiTransform& frame,const RE::NiPoint3& local) noexcept;
    RE::NiPoint3 toLocal(const RE::NiTransform& frame,const RE::NiPoint3& world) noexcept;
    // Directions (normals) between the same frames: rotation only.
    RE::NiPoint3 directionToWorld(const RE::NiTransform& frame,const RE::NiPoint3& local) noexcept;
    RE::NiPoint3 directionToLocal(const RE::NiTransform& frame,const RE::NiPoint3& world) noexcept;
}
