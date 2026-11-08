#pragma once
#include "Services.h"
#include <algorithm>
#include <cmath>

namespace scissors::physics_math {
    inline constexpr float kDivergenceTeleportDistanceGameUnits=80.0f;
    inline bool isFinitePoint(const RE::NiPoint3& p){return std::isfinite(p.x)&&std::isfinite(p.y)&&std::isfinite(p.z);}
    inline bool isFiniteTransform(const RE::NiTransform& t) {
        if(!isFinitePoint(t.translate)||!std::isfinite(t.scale)||std::abs(t.scale)<=0.0001f)return false;
        for(int row=0;row<3;++row)for(int column=0;column<3;++column)if(!std::isfinite(t.rotate.entry[row][column]))return false;
        return true;
    }
    inline float translationDeltaGameUnits(const RE::NiTransform& a,const RE::NiTransform& b){const auto d=a.translate-b.translate;return std::sqrt(d.x*d.x+d.y*d.y+d.z*d.z);}
    inline float rotationDeltaDegrees(const RE::NiTransform& a,const RE::NiTransform& b) {
        float sum=0;for(int i=0;i<3;++i)for(int j=0;j<3;++j)sum+=a.rotate.entry[i][j]*b.rotate.entry[i][j];
        return std::acos(std::clamp((sum-1)*0.5f,-1.0f,1.0f))*57.29577951308232f;
    }
}
