#include "WoundBones.h"
#include <RE/NetImmerse/NiAVObject.h>

// wound_bones' arithmetic on bone frames. Finding the bones in an actor's
// scene is WoundBonesEngine.cpp's.
namespace scissors::wound_bones {
    namespace {
        using Vec=RE::NiPoint3;
        Vec sub(const Vec& a,const Vec& b){return {a.x-b.x,a.y-b.y,a.z-b.z};}
        float dot(const Vec& a,const Vec& b){return a.x*b.x+a.y*b.y+a.z*b.z;}
    }

    std::size_t nearest(const Bones& bones,const RE::NiPoint3& point) noexcept {
        std::size_t best=kTorso;float distance=1.0e30f;
        for(std::size_t i=0;i<bones.size();++i) {
            if(!bones[i])continue;
            const Vec offset=sub(point,bones[i]->world.translate);
            if(dot(offset,offset)<distance){distance=dot(offset,offset);best=i;}
        }
        return best;
    }
    RE::NiPoint3 toWorld(const RE::NiTransform& frame,const RE::NiPoint3& local) noexcept {
        const Vec scaled{local.x*frame.scale,local.y*frame.scale,local.z*frame.scale};
        const Vec turned=frame.rotate.Transpose()*scaled;
        return {frame.translate.x+turned.x,frame.translate.y+turned.y,frame.translate.z+turned.z};
    }
    RE::NiPoint3 toLocal(const RE::NiTransform& frame,const RE::NiPoint3& world) noexcept {
        const float s=frame.scale!=0.0f?frame.scale:1.0f;
        const Vec turned=frame.rotate*sub(world,frame.translate);
        return {turned.x/s,turned.y/s,turned.z/s};
    }
    RE::NiPoint3 directionToWorld(const RE::NiTransform& frame,const RE::NiPoint3& local) noexcept {return frame.rotate.Transpose()*local;}
    RE::NiPoint3 directionToLocal(const RE::NiTransform& frame,const RE::NiPoint3& world) noexcept {return frame.rotate*world;}
}
