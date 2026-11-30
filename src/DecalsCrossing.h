#pragma once
#include "Decals.h"
#include "SkinSearch.h"
#include <cmath>
#include <cstdint>
#include <span>

// Where a line crosses one posed mesh, the search crossSkin runs on each mesh
// of an actor. It reads only the mesh handed to it: Decals.cpp hands it the
// engine's meshes as it poses them, the offline lab its own.
namespace scissors::decals {
    namespace crossing_detail {
        inline RE::NiPoint3 cross(const RE::NiPoint3& a,const RE::NiPoint3& b) {return {a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x};}
        inline float dot(const RE::NiPoint3& a,const RE::NiPoint3& b) {return a.x*b.x+a.y*b.y+a.z*b.z;}
        inline bool unit(RE::NiPoint3 value,RE::NiPoint3& out) {
            const float length=std::sqrt(dot(value,value));
            if(!std::isfinite(length)||length<1.0e-5f)return false;
            out={value.x/length,value.y/length,value.z/length};return true;
        }
    }
    // The mesh's nearest and farthest triangle hits within [0, length] of the
    // line from `start` along the unit `direction`, added to what the meshes
    // before it gave `crossing`; for a line that has crossed no skin, the
    // vertex nearest it within `reach`. vertices: how many of the posed
    // positions are the mesh's.
    inline void crossPosed(const skin_search::Mesh<RE::NiPoint3>& search,std::span<const skin_search::Box> boxes,std::uint32_t vertices,
        const RE::NiPoint3& start,const RE::NiPoint3& direction,float length,float reach,Crossing& crossing) {
        using crossing_detail::cross;using crossing_detail::dot;using crossing_detail::unit;
        const std::uint32_t triangles=search.triangles;
        const auto* indices=search.indices.data();
        const auto point=[&](std::uint16_t i)->const RE::NiPoint3&{return search.world[i];};
        const auto minus=[](const RE::NiPoint3& a,const RE::NiPoint3& b){return RE::NiPoint3{a.x-b.x,a.y-b.y,a.z-b.z};};
        // This mesh's nearest and farthest crossing, among the triangles
        // that have a normal; each takes the line's entry or exit only
        // when it lies beyond what the meshes before it gave.
        const auto normalOf=[&](std::uint32_t t,RE::NiPoint3& normal) {
            const auto p0=point(indices[t*3]);
            if(!unit(cross(minus(point(indices[t*3+1]),p0),minus(point(indices[t*3+2]),p0)),normal))return false;
            if(dot(normal,direction)>0.0f)normal={-normal.x,-normal.y,-normal.z}; // against the line
            return true;
        };
        skin_search::Crossed first{},last{};
        if(skin_search::crossings(search,boxes,start,direction,length,first,last,
            [](const RE::NiPoint3& e1,const RE::NiPoint3& e2){RE::NiPoint3 normal{};return unit(cross(e1,e2),normal);})) {
            RE::NiPoint3 normal{};
            if((!crossing.found||first.distance<crossing.entry)&&normalOf(first.triangle,normal)){crossing.entry=first.distance;crossing.entryNormal=normal;}
            if((!crossing.found||last.distance>crossing.exit)&&normalOf(last.triangle,normal)){crossing.exit=last.distance;crossing.exitNormal={-normal.x,-normal.y,-normal.z};}
            crossing.found=true;
            // Skin triangles wind out of the body, so the line comes
            // out of him where it crosses one from behind.
            skin_search::Crossed nearest{},farthest{};
            if(skin_search::crossings(search,boxes,start,direction,length,nearest,farthest,
                [&](const RE::NiPoint3& e1,const RE::NiPoint3& e2){return dot(cross(e1,e2),direction)>0.0f;})&&
                (!crossing.leaves||farthest.distance>crossing.leave)&&normalOf(farthest.triangle,normal)) {
                crossing.leaves=true;crossing.leave=farthest.distance;crossing.leaveNormal={-normal.x,-normal.y,-normal.z};
            }
        }
        // The vertex nearest the line, for a line that crosses no skin.
        std::uint32_t nearest=vertices;float best=crossing.nearby?crossing.nearDistance*crossing.nearDistance:reach*reach;
        for(std::uint32_t i=0;!crossing.found&&best>0.0f&&i<vertices;++i) {
            const auto rel=minus(point(static_cast<std::uint16_t>(i)),start);const float along=dot(rel,direction);
            if(along<0.0f||along>length)continue;
            const RE::NiPoint3 aside{rel.x-direction.x*along,rel.y-direction.y*along,rel.z-direction.z*along};
            const float d2=dot(aside,aside);
            if(d2<best){best=d2;nearest=i;}
        }
        if(nearest<vertices) {
            // Outward normal: skin triangles wind (v1-v0)x(v2-v0) out of
            // the body (bench: forehead and scalp, 29 Oct 2026).
            RE::NiPoint3 sum{};
            for(std::uint32_t t=0;t<triangles;++t) {
                const auto i0=indices[t*3],i1=indices[t*3+1],i2=indices[t*3+2];
                if(i0!=nearest&&i1!=nearest&&i2!=nearest)continue;
                if(i0>=vertices||i1>=vertices||i2>=vertices)continue;
                const auto p0=point(i0);const auto n=cross(minus(point(i1),p0),minus(point(i2),p0));
                sum={sum.x+n.x,sum.y+n.y,sum.z+n.z};
            }
            RE::NiPoint3 normal{};
            if(unit(sum,normal)){crossing.nearby=true;crossing.nearDistance=std::sqrt(best);crossing.nearPoint=point(static_cast<std::uint16_t>(nearest));crossing.nearNormal=normal;}
        }
    }
}
