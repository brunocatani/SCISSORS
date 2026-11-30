#pragma once
#include <RE/NetImmerse/NiPoint.h>
#include <cstddef>
#include <cstdint>
#include <vector>

// Which triangles a crater takes out of a posed shape. It reads only the index
// list and the posed points handed to it: BodyCuts.cpp hands it the engine's
// shapes, the offline lab its own.
namespace scissors::body_cuts {
    // How far into the crater's depth beyond its radius it reaches, and how ragged its rim is.
    inline constexpr float kDepthScale=1.3f,kRagged=0.3f;
    inline float craterHash(std::uint32_t n) {
        n=(n^61u)^(n>>16);n*=9u;n^=n>>4;n*=0x27D4EB2Du;n^=n>>15;
        return static_cast<float>(n&0xFFFFu)/65535.0f;
    }
    // Collapses onto its first vertex every triangle of `list` whose posed
    // centre lies inside the crater: an ellipsoid `radius` across about
    // `centre` and deeper along the unit `axis`, its rim ragged by `seed`. No
    // index moves, so the draw ranges over the list stay valid. Returns how
    // many triangles it took.
    template<class Points>
    std::uint32_t collapse(std::vector<std::uint16_t>& list,const Points& world,const RE::NiPoint3& centre,const RE::NiPoint3& axis,float radius,std::uint32_t seed) {
        std::uint32_t removed{};
        for(std::size_t t=0;t+2<list.size();t+=3) {
            const auto i0=list[t],i1=list[t+1],i2=list[t+2];
            if(i0==i1&&i1==i2)continue;
            if(i0>=world.size()||i1>=world.size()||i2>=world.size())continue;
            const auto &a=world[i0],&b=world[i1],&d=world[i2];
            const RE::NiPoint3 q{(a.x+b.x+d.x)/3.0f-centre.x,(a.y+b.y+d.y)/3.0f-centre.y,(a.z+b.z+d.z)/3.0f-centre.z};
            const float along=q.x*axis.x+q.y*axis.y+q.z*axis.z;
            const float lateral=q.x*q.x+q.y*q.y+q.z*q.z-along*along;
            const float rim=radius*(1.0f+kRagged*(craterHash(static_cast<std::uint32_t>(t/3)*2654435761u^seed)-0.5f));
            const float deep=radius*kDepthScale;
            if(lateral/(rim*rim)+along*along/(deep*deep)>=1.0f)continue;
            list[t+1]=i0;list[t+2]=i0;++removed;
        }
        return removed;
    }
}
