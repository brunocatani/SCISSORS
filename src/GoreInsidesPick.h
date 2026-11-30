#pragma once
#include <RE/NetImmerse/NiPoint.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <vector>

// Which gore models go inside a crater and which of their pieces it shows. It
// reads only the bounds handed to it: GoreInsides.cpp hands it the pieces of
// the models the engine loaded, the offline lab the ones it cooked.
namespace scissors::gore_insides {
    // A gore model of the game's, the bone its pieces are placed in the frame
    // of, and its size against the body's: a little under the skin, because
    // the gore was made for one body and his may be slimmer.
    struct Spec {const char* path;const char* bone;float scale;};
    inline constexpr std::array<Spec,2> kSpecs{{
        {"Gore\\GoreHumanTorso.nif","SPINE1",0.8f},
        {"Gore\\GoreHumanHead01.nif","HEAD",0.85f},
    }};
    // A crater shows the piece it reaches best (distance over bound radius)
    // and any other its point lies within this share of the radius of: the
    // bounds are spheres and the big pieces overlap, so a gut shot reaching
    // the pelvis meat's sphere must not open it too.
    inline constexpr float kReach=0.45f;
    // The point a crater is judged by: its radius deep along `into`.
    inline RE::NiPoint3 inside(const RE::NiPoint3& at,const RE::NiPoint3& into,float radius) {
        const float along=std::sqrt(into.x*into.x+into.y*into.y+into.z*into.z);
        return along>0.0f?RE::NiPoint3{at.x+into.x/along*radius,at.y+into.y/along*radius,at.z+into.z/along*radius}:at;
    }
    // The pieces (each with a `centre` and a `radius`: its rest bound in the
    // bone's frame) a crater of this radius about q, in that frame, shows.
    // Returns the piece it reaches best, or pieces.size() when it reaches none.
    template<class Pieces>
    std::size_t pick(const Pieces& pieces,const RE::NiPoint3& q,float radius,std::vector<std::size_t>& shown) {
        shown.clear();
        std::size_t best=pieces.size();float bestScore=1.0e30f;
        for(std::size_t i=0;i<pieces.size();++i) {
            const auto& p=pieces[i];
            const RE::NiPoint3 offset{q.x-p.centre.x,q.y-p.centre.y,q.z-p.centre.z};
            const float d=std::sqrt(offset.x*offset.x+offset.y*offset.y+offset.z*offset.z);
            if(d>p.radius+radius)continue;
            if(d<kReach*p.radius)shown.push_back(i);
            const float score=d/std::max(p.radius,1.0f);
            if(score<bestScore){bestScore=score;best=i;}
        }
        if(best<pieces.size()&&std::find(shown.begin(),shown.end(),best)==shown.end())shown.push_back(best);
        return best;
    }
}
