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
        // A vertex also shapes whatever moves it by this share of its weight.
        constexpr float kShare=0.3f;
        // Fewer vertices than this, or a hull thinner than kThinnest game
        // units along any axis, is nothing's shape.
        constexpr std::uint32_t kFewest=12;
        constexpr float kThinnest=0.5f;
        // Game units: how far a chain reaches out of its limb, and off the
        // limb's own lines; how far a bulge stands out; and how many times
        // longer than thick a slender part is.
        constexpr float kOutside=6.0f,kBulge=2.5f,kBulgeOff=4.0f,kSlender=1.8f;
        // A limb with no limb below it (a head, a hand, a foot) has its line
        // on from the limb above it, this long.
        constexpr float kEndLine=20.0f;
        // How far up the skeleton a bone looks for the limb it belongs to.
        constexpr int kAncestors=32;
        constexpr std::size_t kMaxBones=512,kMaxNodes=512;

        float dot(const RE::NiPoint3& a,const RE::NiPoint3& b){return a.x*b.x+a.y*b.y+a.z*b.z;}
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
        // Skin kept as its farthest vertex in each direction, in one frame.
        struct Cloud {
            std::array<float,kDirections> reach;
            std::array<RE::NiPoint3,kDirections> point{};
            std::uint32_t vertices{};
            Cloud(){reach.fill(-std::numeric_limits<float>::infinity());}
            void add(const RE::NiPoint3& local) {
                const auto& d=directions();
                for(std::size_t k=0;k<kDirections;++k)if(const float along=dot(d[k],local);along>reach[k]){reach[k]=along;point[k]=local;}
                ++vertices;
            }
            // Another cloud of the same frame.
            void take(const Cloud& other) {
                if(!other.vertices)return;
                for(std::size_t k=0;k<kDirections;++k)if(other.reach[k]>reach[k]){reach[k]=other.reach[k];point[k]=other.point[k];}
                vertices+=other.vertices;
            }
        };
        // How far a cloud stands out of another of the same frame, and where.
        struct Standing {float out{-std::numeric_limits<float>::infinity()};RE::NiPoint3 tip{};};
        Standing standingOut(const Cloud& part,const Cloud& rest) {
            const auto& d=directions();
            Standing s{};
            for(std::size_t j=0;j<kDirections;++j)for(std::size_t k=0;k<kDirections;++k)
                if(const float past=dot(d[k],part.point[j])-rest.reach[k];past>s.out){s.out=past;s.tip=part.point[j];}
            return s;
        }
        // A cloud's smallest width over the directions.
        float thinnest(const Cloud& cloud) {
            const auto& d=directions();
            float least=std::numeric_limits<float>::infinity();
            for(std::size_t k=0;k<kDirections;++k) {
                float low=cloud.reach[k];
                for(std::size_t j=0;j<kDirections;++j)low=(std::min)(low,dot(d[k],cloud.point[j]));
                least=(std::min)(least,cloud.reach[k]-low);
            }
            return least;
        }
        float distanceToSegment(const RE::NiPoint3& p,const RE::NiPoint3& end) {
            const float length=dot(end,end);
            const float t=length>1.0e-6f?std::clamp(dot(p,end)/length,0.0f,1.0f):0.0f;
            const RE::NiPoint3 off{p.x-end.x*t,p.y-end.y*t,p.z-end.z*t};
            return std::sqrt(dot(off,off));
        }
        // In a node's frame at the size he is drawn: a body has no scale.
        RE::NiPoint3 localIn(const RE::NiTransform& frame,const RE::NiPoint3& world) {
            const auto p=math::worldPointToLocal(frame,world);
            return {p.x*frame.scale,p.y*frame.scale,p.z*frame.scale};
        }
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
        // One bone some shape is skinned to, below (or at) a limb.
        struct Bone {
            RE::NiAVObject* node{};
            std::int16_t limb{-1};
            std::int16_t parent{-1}; // the nearest bone above it below the same limb
            std::int16_t part{-1};   // the part that takes its skin; -1: its limb
            std::uint8_t hops{};     // nodes between it and its limb's node
            bool leads{};            // a limb hangs below it
            Cloud cloud;             // the skin it moves most, in its limb's frame
        };
        // A chain bone's or a bulge's own hull, in its bone's frame.
        // A chain's skin leaves its limb's hull; a bulge's stays in it as well.
        struct Part {std::int16_t bone{-1};bool chain{};RE::NiTransform frame{};Cloud cloud;};
        // One vertex as its bones move it.
        struct Vertex {
            const RE::NiPoint3* world{};
            std::int16_t limb{-1},bone{-1};      // the limb that moves it most, and that limb's bone that does
            std::array<std::int16_t,4> bones{};  // per stored weight: its bone, -1 when no limb's
            std::array<float,4> weights{};
            std::array<std::int16_t,4> limbs{};  // the limbs that move it and each one's share
            std::array<float,4> shares{};
            std::size_t limbCount{};
            float total{};
        };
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
        std::span<RPS::Runtime::Physics::ShapeHandle> out,std::span<Extra> extras,Report& report) {
        report={};
        for(auto& shape:out)shape.reset();
        for(auto& extra:extras)extra={};
        if(!root||limbs.empty()||limbs.size()>out.size()||limbs.size()>static_cast<std::size_t>((std::numeric_limits<std::int16_t>::max)()))return;
        std::vector<RE::NiTransform> frames(limbs.size());
        for(std::size_t l=0;l<limbs.size();++l)if(limbs[l])frames[l]=limbs[l]->world;
        std::vector<Bone> bones;bones.reserve(256);
        const auto boneOf=[&](RE::NiAVObject* node)->std::int16_t {
            for(std::size_t i=0;i<bones.size();++i)if(bones[i].node==node)return static_cast<std::int16_t>(i);
            if(bones.size()>=static_cast<std::size_t>((std::numeric_limits<std::int16_t>::max)()))return -1;
            Bone bone{};bone.node=node;
            const RE::NiAVObject* at=node;
            for(int hop=0;at&&hop<kAncestors&&bone.limb<0;++hop,at=at->parent)
                for(std::size_t l=0;l<limbs.size();++l)if(limbs[l]==at){bone.limb=static_cast<std::int16_t>(l);bone.hops=static_cast<std::uint8_t>(hop);break;}
            bones.push_back(bone);
            return static_cast<std::int16_t>(bones.size()-1);
        };
        // Every vertex of his skin with the bones that move it; twice when he has parts.
        const decals::SkinSession posedOnce;
        std::array<RE::NiAVObject*,kMaxBones> skin{};
        std::array<std::int16_t,kMaxBones> slots{};
        std::vector<decals::Influence> influences;
        const auto eachVertex=[&](bool count,auto&& visit) {
            eachSkinned(root,[&](RE::NiAVObject* shape) {
                if(decals::hair(shape))return;
                const auto boneCount=decals::skinBones(shape,skin.data(),skin.size());
                decals::PosedShape posed{};
                if(!boneCount||!decals::posedShape(shape,posed)||!decals::skinInfluences(shape,influences)||influences.size()!=posed.world.size())return;
                if(count)++report.shapes;
                for(std::size_t b=0;b<boneCount;++b)slots[b]=skin[b]?boneOf(skin[b]):std::int16_t{-1};
                for(std::size_t v=0;v<influences.size();++v) {
                    Vertex vertex{};vertex.world=&posed.world[v];
                    float stored=0.0f;
                    for(const float weight:influences[v].weight)stored+=weight;
                    const auto& world=posed.world[v];
                    // A record whose weights do not add up to one was not read as skinning data.
                    const bool readable=std::abs(stored-1.0f)<=0.1f&&std::isfinite(world.x)&&std::isfinite(world.y)&&std::isfinite(world.z);
                    for(int k=0;k<4;++k) {
                        vertex.bones[k]=-1;vertex.weights[k]=influences[v].weight[k];
                        const std::size_t slot=influences[v].bone[k];
                        if(!readable||!(vertex.weights[k]>0.0f)||slot>=boneCount||slots[slot]<0||bones[slots[slot]].limb<0)continue;
                        vertex.bones[k]=slots[slot];
                        const auto limb=bones[slots[slot]].limb;
                        vertex.total+=vertex.weights[k];
                        std::size_t at=0;while(at<vertex.limbCount&&vertex.limbs[at]!=limb)++at;
                        if(at==vertex.limbCount){vertex.limbs[at]=limb;vertex.shares[at]=0.0f;++vertex.limbCount;}
                        vertex.shares[at]+=vertex.weights[k];
                    }
                    if(!vertex.limbCount){if(count)++report.unowned;continue;}
                    std::size_t most=0;
                    for(std::size_t i=1;i<vertex.limbCount;++i)if(vertex.shares[i]>vertex.shares[most])most=i;
                    vertex.limb=vertex.limbs[most];
                    float heaviest=0.0f;
                    for(int k=0;k<4;++k)if(vertex.bones[k]>=0&&bones[vertex.bones[k]].limb==vertex.limb&&vertex.weights[k]>heaviest){heaviest=vertex.weights[k];vertex.bone=vertex.bones[k];}
                    if(count)++report.vertices;
                    visit(vertex);
                }
            });
        };
        // Each bone's skin in its limb's frame, and what other limbs share of a limb's skin.
        std::vector<Cloud> shared(limbs.size());
        eachVertex(true,[&](const Vertex& v) {
            bones[v.bone].cloud.add(localIn(frames[v.limb],*v.world));
            for(std::size_t i=0;i<v.limbCount;++i)if(v.limbs[i]!=v.limb&&v.shares[i]>=kShare*v.total)
                shared[v.limbs[i]].add(localIn(frames[v.limbs[i]],*v.world));
        });
        // The skeleton between the bones: each bone's nearest bone above it,
        // the bones a limb hangs below, and each limb's lines to the limbs
        // below it (in its frame).
        const auto known=[&](const RE::NiAVObject* node)->std::int16_t {
            for(std::size_t i=0;i<bones.size();++i)if(bones[i].node==node)return static_cast<std::int16_t>(i);
            return -1;
        };
        for(auto& bone:bones) {
            if(bone.limb<0||!bone.hops)continue;
            const RE::NiAVObject* at=bone.node->parent;
            for(int hop=1;at&&hop<bone.hops&&bone.parent<0;++hop,at=at->parent)bone.parent=known(at);
        }
        std::vector<std::vector<RE::NiPoint3>> lines(limbs.size());
        std::vector<std::int16_t> above(limbs.size(),-1);
        for(std::size_t m=0;m<limbs.size();++m) {
            if(!limbs[m])continue;
            const RE::NiAVObject* at=limbs[m]->parent;
            for(int hop=0;at&&hop<kAncestors;++hop,at=at->parent) {
                const auto found=std::find(limbs.begin(),limbs.end(),at);
                if(found!=limbs.end()) {
                    const auto l=static_cast<std::size_t>(found-limbs.begin());
                    above[m]=static_cast<std::int16_t>(l);lines[l].push_back(localIn(frames[l],limbs[m]->world.translate));break;
                }
                if(const auto bone=known(at);bone>=0)bones[bone].leads=true;
            }
        }
        for(std::size_t l=0;l<limbs.size();++l) {
            if(!limbs[l]||!lines[l].empty()||above[l]<0)continue;
            const auto from=localIn(frames[l],limbs[above[l]]->world.translate);
            if(const float length=std::sqrt(dot(from,from));length>1.0e-3f)lines[l].push_back({-from.x*kEndLine/length,-from.y*kEndLine/length,-from.z*kEndLine/length});
        }
        const auto below=[&](std::int16_t bone,std::int16_t top) {
            for(int hop=0;bone>=0&&hop<kAncestors;++hop,bone=bones[bone].parent)if(bone==top)return true;
            return false;
        };
        // Chains and bulges, from the bones nearest their limb down.
        std::vector<Part> parts;parts.reserve(extras.size());
        std::vector<std::int16_t> order;
        for(std::size_t i=0;i<bones.size();++i)if(bones[i].limb>=0&&bones[i].hops&&!bones[i].leads)order.push_back(static_cast<std::int16_t>(i));
        std::stable_sort(order.begin(),order.end(),[&](std::int16_t a,std::int16_t b){return bones[a].hops<bones[b].hops;});
        const auto partFor=[&](std::int16_t bone,bool chain) {
            Part part{};part.bone=bone;part.chain=chain;part.frame=bones[bone].node->world;
            parts.push_back(part);
            return static_cast<std::int16_t>(parts.size()-1);
        };
        for(const auto top:order) {
            if(parts.size()>=extras.size())break;
            if(bones[top].part>=0)continue;
            const auto limb=bones[top].limb;
            Cloud part,rest;
            rest.take(shared[limb]);
            for(std::size_t i=0;i<bones.size();++i) {
                if(bones[i].limb!=limb||bones[i].part>=0)continue;
                (below(static_cast<std::int16_t>(i),top)?part:rest).take(bones[i].cloud);
            }
            if(part.vertices<kFewest||rest.vertices<kFewest)continue;
            const auto standing=standingOut(part,rest);
            if(!(standing.out>=kBulge))continue;
            // How far it stands off the limb's own lines: skin along a line
            // is the limb's own length (the far half of a thigh, a twist bone's).
            float off=std::sqrt(dot(standing.tip,standing.tip));
            for(const auto& line:lines[limb])off=(std::min)(off,distanceToSegment(standing.tip,line));
            if(standing.out>=kSlender*thinnest(part)) {
                // Slender: a chain when it is long.
                if(standing.out<kOutside||off<kOutside)continue;
                ++report.chains;
                // A body per bone, from the top down; a bone with too little
                // skin of its own, or past the last body, goes with the one above it.
                for(const auto index:order) {
                    if(bones[index].limb!=limb||bones[index].part>=0||!below(index,top))continue;
                    const auto upper=bones[index].parent>=0&&index!=top?bones[bones[index].parent].part:std::int16_t{-1};
                    const bool own=index==top||(bones[index].cloud.vertices>=kFewest&&parts.size()<extras.size());
                    bones[index].part=own?partFor(index,true):upper;
                }
            }
            else if(off>=kBulgeOff&&part.vertices<=rest.vertices) {
                ++report.bulges;
                const auto own=partFor(top,false);
                for(std::size_t i=0;i<bones.size();++i)if(bones[i].limb==limb&&bones[i].part<0&&below(static_cast<std::int16_t>(i),top))bones[i].part=own;
            }
        }
        // Each part's skin in its own bone's frame. The limb keeps what its
        // other bones also move, and a part what it moves of its neighbours' skin.
        std::vector<Cloud> kept(limbs.size());
        if(!parts.empty())eachVertex(false,[&](const Vertex& v) {
            const auto own=bones[v.bone].part;
            if(own>=0) {
                parts[own].cloud.add(localIn(parts[own].frame,*v.world));
                float rest=0.0f;
                for(int k=0;k<4;++k)if(v.bones[k]>=0&&bones[v.bones[k]].limb==v.limb&&bones[v.bones[k]].part<0)rest+=v.weights[k];
                if(parts[own].chain&&rest>=kShare*v.total)kept[v.limb].add(localIn(frames[v.limb],*v.world));
            }
            for(int k=0;k<4;++k) {
                if(v.bones[k]<0||v.weights[k]<kShare*v.total)continue;
                const auto other=bones[v.bones[k]].part;
                if(other<0||other==own)continue;
                bool done=false;
                for(int j=0;j<k&&!done;++j)done=v.bones[j]>=0&&v.weights[j]>=kShare*v.total&&bones[v.bones[j]].part==other;
                if(!done)parts[other].cloud.add(localIn(parts[other].frame,*v.world));
            }
        });
        const float toHavok=api.havok.gameToHavok();
        const RPS::Runtime::Physics::ShapeFactory factory{api.havok.module()};
        const auto hull=[&](const Cloud& cloud)->RPS::Runtime::Physics::ShapeHandle {
            std::array<RPS::Runtime::Physics::Vector4,kDirections> points{};std::size_t count=0;
            RE::NiPoint3 low{},high{};
            if(cloud.vertices<kFewest)return {};
            for(std::size_t k=0;k<kDirections;++k) {
                const auto& p=cloud.point[k];
                bool repeated=false;
                for(std::size_t i=0;i<k&&!repeated;++i)repeated=cloud.point[i].x==p.x&&cloud.point[i].y==p.y&&cloud.point[i].z==p.z;
                if(repeated)continue;
                if(!count)low=high=p;
                low={(std::min)(low.x,p.x),(std::min)(low.y,p.y),(std::min)(low.z,p.z)};
                high={(std::max)(high.x,p.x),(std::max)(high.y,p.y),(std::max)(high.z,p.z)};
                points[count++]={p.x*toHavok,p.y*toHavok,p.z*toHavok,0.0f};
            }
            if(count<4||high.x-low.x<kThinnest||high.y-low.y<kThinnest||high.z-low.z<kThinnest)return {};
            return factory.buildConvex({points.data(),count},0.0f);
        };
        for(std::size_t l=0;l<limbs.size();++l) {
            if(!limbs[l])continue;
            Cloud cloud;
            cloud.take(shared[l]);cloud.take(kept[l]);
            for(const auto& bone:bones)if(bone.limb==static_cast<std::int16_t>(l)&&(bone.part<0||!parts[bone.part].chain))cloud.take(bone.cloud);
            out[l]=hull(cloud);
            if(out[l])++report.hulls;else ++report.kept;
        }
        for(const auto& part:parts) {
            auto shape=hull(part.cloud);
            if(!shape)continue;
            auto& extra=extras[report.extras++];
            extra.bone=bones[part.bone].node;extra.limb=static_cast<std::size_t>(bones[part.bone].limb);extra.shape=std::move(shape);
        }
    }
}
