#include "FittedShapes.h"
#include "Decals.h"
#include <RE/NetImmerse/NiAVObject.h>
#include <RE/NetImmerse/NiNode.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <vector>

namespace scissors::fitted {
    namespace {
        constexpr std::size_t kDirections=64;
        // A vertex also shapes a limb that moves it by this share of its weight.
        constexpr float kShare=0.3f;
        // Fewer vertices than this, or a hull thinner than kThinnest game
        // units along any axis, is no limb's shape: the native one stays.
        constexpr std::uint32_t kFewest=12;
        constexpr float kThinnest=0.5f;
        // How far up the skeleton a bone looks for the limb it belongs to.
        constexpr int kAncestors=32;
        constexpr std::size_t kMaxBones=512,kMaxNodes=512;

        // Evenly spread unit directions (a Fibonacci sphere).
        const std::array<RE::NiPoint3,kDirections>& directions() {
            static const auto result=[] {
                std::array<RE::NiPoint3,kDirections> d{};
                const float golden=3.14159265f*(3.0f-std::sqrt(5.0f));
                for(std::size_t i=0;i<kDirections;++i) {
                    const float z=1.0f-2.0f*(static_cast<float>(i)+0.5f)/static_cast<float>(kDirections);
                    const float r=std::sqrt((std::max)(0.0f,1.0f-z*z)),a=golden*static_cast<float>(i);
                    d[i]={r*std::cos(a),r*std::sin(a),z};
                }
                return d;
            }();
            return result;
        }
        // One limb's skin, kept as its farthest vertex in each direction.
        struct Cloud {
            std::array<float,kDirections> reach;
            std::array<RE::NiPoint3,kDirections> point{};
            std::uint32_t vertices{};
            Cloud(){reach.fill(-std::numeric_limits<float>::infinity());}
            void add(const RE::NiPoint3& local) {
                const auto& d=directions();
                for(std::size_t k=0;k<kDirections;++k) {
                    const float along=d[k].x*local.x+d[k].y*local.y+d[k].z*local.z;
                    if(along>reach[k]){reach[k]=along;point[k]=local;}
                }
                ++vertices;
            }
        };
        // Every skinned shape drawn under root.
        template<class Visit> void eachSkinned(RE::NiAVObject* root,Visit&& visit) {
            std::array<RE::NiAVObject*,kMaxNodes> nodes{};nodes[0]=root;
            std::size_t cursor=0,queued=1;
            while(cursor<queued) {
                auto* node=nodes[cursor++];
                if(node->GetAppCulled()||decals::isDecalNode(node))continue;
                if(node->IsGeometry()){visit(node);continue;}
                if(auto* branch=node->IsNode()) {
                    const auto& children=branch->GetRuntimeData().children;
                    for(std::size_t i=0;i<children.size()&&queued<nodes.size();++i)
                        if(auto* child=children[static_cast<std::uint16_t>(i)].get())nodes[queued++]=child;
                }
            }
        }
    }

    std::uint64_t worn(RE::NiAVObject* root) {
        if(!root)return 0;
        std::uint64_t hash=1469598103934665603ull;
        std::array<RE::NiAVObject*,kMaxBones> bones{};
        eachSkinned(root,[&](RE::NiAVObject* shape) {
            const auto count=decals::skinBones(shape,bones.data(),bones.size());
            if(!count)return;
            for(const std::uint64_t value:{static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(shape)),static_cast<std::uint64_t>(count)})
                hash=(hash^value)*1099511628211ull;
        });
        return hash;
    }

    void build(const Services& api,RE::NiAVObject* root,std::span<RE::NiAVObject* const> limbs,
        std::span<RPS::Runtime::Physics::ShapeHandle> out,Report& report) {
        report={};
        for(auto& shape:out)shape.reset();
        if(!root||limbs.empty()||limbs.size()>out.size()||limbs.size()>static_cast<std::size_t>((std::numeric_limits<std::int16_t>::max)()))return;
        std::vector<Cloud> clouds(limbs.size());
        std::vector<RE::NiTransform> frames(limbs.size());
        for(std::size_t l=0;l<limbs.size();++l)if(limbs[l])frames[l]=limbs[l]->world;
        // In the limb's frame at the size he is drawn: a body has no scale.
        const auto local=[&](std::size_t limb,const RE::NiPoint3& world) {
            const auto p=math::worldPointToLocal(frames[limb],world);const float scale=frames[limb].scale;
            return RE::NiPoint3{p.x*scale,p.y*scale,p.z*scale};
        };
        const decals::SkinSession posedOnce;
        std::array<RE::NiAVObject*,kMaxBones> bones{};
        std::array<std::int16_t,kMaxBones> owner{};
        std::vector<decals::Influence> influences;
        eachSkinned(root,[&](RE::NiAVObject* shape) {
            if(decals::hair(shape))return;
            const auto count=decals::skinBones(shape,bones.data(),bones.size());
            decals::PosedShape posed{};
            if(!count||!decals::posedShape(shape,posed)||!decals::skinInfluences(shape,influences)||influences.size()!=posed.world.size())return;
            ++report.shapes;
            for(std::size_t b=0;b<count;++b) {
                owner[b]=-1;
                const RE::NiAVObject* node=bones[b];
                for(int hop=0;node&&hop<kAncestors&&owner[b]<0;++hop,node=node->parent)
                    for(std::size_t l=0;l<limbs.size();++l)if(limbs[l]==node){owner[b]=static_cast<std::int16_t>(l);break;}
            }
            for(std::size_t v=0;v<influences.size();++v) {
                std::array<std::int16_t,4> limb{};std::array<float,4> share{};std::size_t used=0;float total=0.0f,stored=0.0f;
                for(const float weight:influences[v].weight)stored+=weight;
                // A record whose weights do not add up to one was not read as skinning data.
                if(std::abs(stored-1.0f)>0.1f){++report.unowned;continue;}
                for(int k=0;k<4;++k) {
                    const float weight=influences[v].weight[k];const std::size_t slot=influences[v].bone[k];
                    if(!(weight>0.0f)||slot>=count||owner[slot]<0)continue;
                    total+=weight;
                    std::size_t at=0;while(at<used&&limb[at]!=owner[slot])++at;
                    if(at==used){limb[used]=owner[slot];share[used]=0.0f;++used;}
                    share[at]+=weight;
                }
                if(!used){++report.unowned;continue;}
                const float most=*std::max_element(share.begin(),share.begin()+static_cast<std::ptrdiff_t>(used));
                const auto& world=posed.world[v];
                if(!std::isfinite(world.x)||!std::isfinite(world.y)||!std::isfinite(world.z))continue;
                for(std::size_t i=0;i<used;++i)if(share[i]==most||share[i]>=kShare*total) {
                    const auto index=static_cast<std::size_t>(limb[i]);
                    clouds[index].add(local(index,world));
                }
                ++report.vertices;
            }
        });
        const float toHavok=api.havok.gameToHavok();
        const RPS::Runtime::Physics::ShapeFactory factory{api.havok.module()};
        for(std::size_t l=0;l<limbs.size();++l) {
            if(!limbs[l])continue;
            const auto& cloud=clouds[l];
            std::array<RPS::Runtime::Physics::Vector4,kDirections> points{};std::size_t count=0;
            RE::NiPoint3 low{},high{};
            if(cloud.vertices>=kFewest)for(std::size_t k=0;k<kDirections;++k) {
                const auto& p=cloud.point[k];
                bool known=false;
                for(std::size_t i=0;i<k&&!known;++i)known=cloud.point[i].x==p.x&&cloud.point[i].y==p.y&&cloud.point[i].z==p.z;
                if(known)continue;
                if(!count)low=high=p;
                low={(std::min)(low.x,p.x),(std::min)(low.y,p.y),(std::min)(low.z,p.z)};
                high={(std::max)(high.x,p.x),(std::max)(high.y,p.y),(std::max)(high.z,p.z)};
                points[count++]={p.x*toHavok,p.y*toHavok,p.z*toHavok,0.0f};
            }
            const bool solid=count>=4&&high.x-low.x>=kThinnest&&high.y-low.y>=kThinnest&&high.z-low.z>=kThinnest;
            if(solid)out[l]=factory.buildConvex({points.data(),count},0.0f);
            if(out[l])++report.hulls;else ++report.kept;
        }
    }
}
