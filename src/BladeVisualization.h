#pragma once
#include "PhysicsMath.h"
#include "WorldDraw.h"
#include <ROCK/TransformMath.h>
#include <array>
#include <vector>

namespace scissors::blade_visualization {
    // The blade test as PhysicalMelee runs it, on the live weapon body: the
    // profiled blade box, its contact margin, the tip zone at the blade's
    // current speed along itself, and where recent contacts landed on the
    // knife (counted inside the margin, ignored outside it).
    using Color=std::array<float,4>;
    inline constexpr Color kBlade{0.2f,1.0f,0.4f,1.0f};
    inline constexpr Color kMargin{0.2f,1.0f,0.4f,0.35f};
    inline constexpr Color kTip{1.0f,0.25f,0.2f,1.0f};
    inline constexpr Color kCounted{0.3f,0.9f,1.0f,1.0f};
    inline constexpr Color kIgnored{1.0f,0.6f,0.1f,1.0f};
    inline constexpr std::uint64_t kTouchLifetimeMs=2500;
    inline constexpr float kTouchSizeGame=0.6f;

    inline void line(const RE::NiPoint3& start,const RE::NiPoint3& end,const Color& color,std::vector<WorldDraw::Line>& out) {
        WorldDraw::Line value{};
        value.start[0]=start.x;value.start[1]=start.y;value.start[2]=start.z;
        value.end[0]=end.x;value.end[1]=end.y;value.end[2]=end.z;
        std::copy(color.begin(),color.end(),value.color);
        out.push_back(value);
    }
    // A blade-local box's twelve edges, placed by the blade frame.
    inline void box(const RE::NiTransform& blade,const RE::NiPoint3& low,const RE::NiPoint3& high,const Color& color,
        std::vector<WorldDraw::Line>& out) {
        std::array<RE::NiPoint3,8> corners{};
        for(int i=0;i<8;++i)corners[i]=rock::transform_math::localPointToWorld(blade,
            RE::NiPoint3{(i&1)?high.x:low.x,(i&2)?high.y:low.y,(i&4)?high.z:low.z});
        for(const auto& corner:corners)if(!physics_math::isFinitePoint(corner))return;
        constexpr std::array<std::array<int,2>,12> edges{{{0,1},{2,3},{4,5},{6,7},{0,2},{1,3},{4,6},{5,7},{0,4},{1,5},{2,6},{3,7}}};
        for(const auto& edge:edges)line(corners[edge[0]],corners[edge[1]],color,out);
    }
    // A three-axis cross at a blade-local point.
    inline void cross(const RE::NiTransform& blade,const RE::NiPoint3& local,const Color& color,std::vector<WorldDraw::Line>& out) {
        constexpr float s=kTouchSizeGame;
        const std::array<RE::NiPoint3,3> axes{RE::NiPoint3{s,0,0},RE::NiPoint3{0,s,0},RE::NiPoint3{0,0,s}};
        for(const auto& axis:axes) {
            const auto a=rock::transform_math::localPointToWorld(blade,local-axis),b=rock::transform_math::localPointToWorld(blade,local+axis);
            if(physics_math::isFinitePoint(a)&&physics_math::isFinitePoint(b))line(a,b,color,out);
        }
    }
}
