#pragma once
#include "PhysicsMath.h"
#include <ROCK/Diagnostics.h>
#include <ROCK/TransformMath.h>
#include <array>

namespace redux::melee_visualization {
    inline constexpr std::uint64_t kLifetimeMs=4000;
    inline constexpr float kMarkerRadiusGame=1.5f;
    inline constexpr float kNormalLengthGame=8.0f;
    using Lines=std::array<rock::api::diagnostics::DebugOverlayLineV1,6>;

    // The center is the submitted physics point, with no skin/surface offset.
    // Rebuild from the live bone pose so NPC animation carries the diagnostic.
    inline bool build(const RE::NiTransform& bone,const RE::NiPoint3& localPoint,
        const RE::NiPoint3& localNormal,Lines& lines) {
        if(!physics_math::isFiniteTransform(bone))return false;
        const auto point=rock::transform_math::localPointToWorld(bone,localPoint);
        auto normal=rock::transform_math::localVectorToWorld(bone,localNormal);
        if(!physics_math::isFinitePoint(point)||!physics_math::isFinitePoint(normal))return false;
        const float length=std::sqrt(normal.x*normal.x+normal.y*normal.y+normal.z*normal.z);
        if(!std::isfinite(length)||length<0.000001f)return false;
        normal=normal/length;
        // A tangent perpendicular to the normal; choose a non-parallel axis.
        RE::NiPoint3 tangent=std::abs(normal.z)<0.9f?
            RE::NiPoint3{normal.y,-normal.x,0}:RE::NiPoint3{0,normal.z,-normal.y};
        tangent=tangent/std::sqrt(tangent.x*tangent.x+tangent.y*tangent.y+tangent.z*tangent.z);
        const auto tip=point+normal*kNormalLengthGame;
        const auto wing=tip-normal*2.0f;
        const auto line=[&](std::size_t index,const RE::NiPoint3& start,const RE::NiPoint3& end) {
            auto& value=lines[index];value={};
            value.startGame[0]=start.x;value.startGame[1]=start.y;value.startGame[2]=start.z;
            value.endGame[0]=end.x;value.endGame[1]=end.y;value.endGame[2]=end.z;
            value.color[0]=1.0f;value.color[1]=0.85f;value.color[2]=0.05f;value.color[3]=1.0f;
        };
        constexpr float r=kMarkerRadiusGame;
        line(0,point-RE::NiPoint3{r,0,0},point+RE::NiPoint3{r,0,0});
        line(1,point-RE::NiPoint3{0,r,0},point+RE::NiPoint3{0,r,0});
        line(2,point-RE::NiPoint3{0,0,r},point+RE::NiPoint3{0,0,r});
        line(3,point,tip);
        line(4,tip,wing+tangent*1.25f);
        line(5,tip,wing-tangent*1.25f);
        return true;
    }
}
