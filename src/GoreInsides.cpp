#include "PCH.h"
#include "GoreInsides.h"
#include "HookSites.h"
#include "WoundBones.h"
#include <RE/Bethesda/Actor.h>
#include <RE/Bethesda/BSGeometry.h>
#include <RE/NetImmerse/NiAVObject.h>
#include <RE/NetImmerse/NiNode.h>
#include <REL/Relocation.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

namespace scissors::gore_insides {
    namespace {
        // The model database: (path under Meshes, NiPointer<NiNode>* out, args
        // {0, 0xED}) -> 0 when loaded; the node is the cached one, shared.
        using Demand=int(*)(const char* path,RE::NiPointer<RE::NiNode>* out,const std::uint64_t* args);
        constexpr std::uintptr_t kDemand=0x1D0DEE0;
        constexpr std::array<std::uint8_t,18> kDemandBytes{0x48,0x89,0x5C,0x24,0x08,0x57,0x48,0x83,0xEC,0x30,0x48,0x8B,0xDA,0x48,0x8D,0x54,0x24,0x20};
        // NiObject's clone (node, process) -> a new tree, and the process's two
        // globals (F4VR-CommonFramework's getClonedNiNodeForNifFile).
        struct CloneProcess {
            std::uint64_t unk00{},unk08{},unk10{};std::uint64_t* unk18{};std::uint64_t unk20{},unk28{},unk30{},unk38{},unk40{};std::uint64_t* unk48{};
            std::uint64_t unk50{},unk58{};std::uint8_t copyType{1},affected{0},dynamicEffect{0};char append{'$'};RE::NiPoint3 scale{1.0f,1.0f,1.0f};
        };
        using Clone=RE::NiNode*(*)(const RE::NiNode* node,CloneProcess* process);
        constexpr std::uintptr_t kClone=0x1C13FF0,kCloneList1=0x36FF560,kCloneList2=0x36FF564;
        constexpr std::array<std::uint8_t,24> kCloneBytes{0x48,0x89,0x5C,0x24,0x08,0x48,0x89,0x74,0x24,0x10,0x57,0x48,0x83,0xEC,0x20,0x48,0x8B,0x01,0x48,0x8B,0xFA,0x48,0x8B,0xF1};

        // A piece: one shape of the model, by its child indices from the root,
        // and its rest bound in the bone's frame once the copy's root is set.
        struct Piece {std::array<std::uint8_t,4> path{};std::uint8_t depth{};RE::NiPoint3 centre;float radius{};};
        struct Model {
            const char* path;const char* bone;const char* name;float scale;
            RE::NiPointer<RE::NiNode> loaded{};RE::NiTransform root{};std::vector<Piece> pieces{};
        };
        // A little under the skin: the gore was made for one body, his may be slimmer.
        std::array<Model,2> models{{
            {"Gore\\GoreHumanTorso.nif","SPINE1","SCISSORS gore torso",0.8f},
            {"Gore\\GoreHumanHead01.nif","HEAD","SCISSORS gore head",0.85f},
        }};
        // A crater shows the piece it reaches best (distance over bound radius)
        // and any other its point lies within this share of the radius of: the
        // bounds are spheres and the big pieces overlap, so a gut shot reaching
        // the pelvis meat's sphere must not open it too.
        constexpr float kReach=0.45f;
        Demand demand{};Clone clone{};std::uintptr_t base{};
        bool installed{};

        void stripPhysics(RE::NiAVObject* object,int depth) {
            if(!object||depth>16)return;
            object->collisionObject.reset();
            if(auto* node=object->IsNode())for(auto& child:node->children)stripPhysics(child.get(),depth+1);
        }
        // Every shape under object, its bound carried up through the frames
        // above it into the one up maps to (the engine's composition: a child's
        // world rotation is its local times its parent's, wound_bones::toWorld).
        void mapPieces(const RE::NiAVObject* object,const RE::NiTransform& up,Piece at,std::vector<Piece>& out) {
            if(!object)return;
            if(const auto* node=const_cast<RE::NiAVObject*>(object)->IsNode()) {
                if(at.depth>=at.path.size())return;
                const auto count=node->children.size();
                for(auto i=decltype(count){0};i<count&&i<256;++i) {
                    const auto* child=node->children[i].get();
                    if(!child)continue;
                    Piece next=at;next.path[next.depth++]=static_cast<std::uint8_t>(i);
                    RE::NiTransform composed{};
                    composed.translate=wound_bones::toWorld(up,child->local.translate);
                    composed.rotate=child->local.rotate*up.rotate;
                    composed.scale=up.scale*child->local.scale;
                    mapPieces(child,composed,next,out);
                }
                return;
            }
            auto* shape=const_cast<RE::NiAVObject*>(object)->IsGeometry();
            if(!shape)return;
            const auto& bound=shape->GetRuntimeData().modelBound;
            at.centre=wound_bones::toWorld(up,bound.center);at.radius=bound.fRadius*up.scale;
            out.push_back(at);
        }
        RE::NiAVObject* follow(RE::NiAVObject* root,const Piece& piece) {
            auto* object=root;
            for(std::uint8_t i=0;i<piece.depth&&object;++i) {
                auto* node=object->IsNode();
                if(!node||piece.path[i]>=node->children.size())return nullptr;
                object=node->children[piece.path[i]].get();
            }
            return object;
        }
        float length(const RE::NiPoint3& v) {return std::sqrt(v.x*v.x+v.y*v.y+v.z*v.z);}
    }

    bool install() {
        if(installed)return true;
        base=REL::Module::get().base();
        if(!hook_sites::callable(base+kDemand,kDemandBytes)||!hook_sites::callable(base+kClone,kCloneBytes)) {
            spdlog::error("Gore insides: the model database or the clone did not verify; craters show no gore inside");return false;
        }
        demand=reinterpret_cast<Demand>(base+kDemand);clone=reinterpret_cast<Clone>(base+kClone);
        installed=true;return true;
    }

    void prepare() noexcept {
        if(!installed)return;
        for(auto& m:models) {
            try {
                const std::uint64_t args[2]{0,0xED};
                RE::NiPointer<RE::NiNode> node;
                if(demand(m.path,&node,args)!=0||!node){spdlog::warn("Gore insides: {} did not load; craters there show no gore inside",m.path);continue;}
                // The pieces about an identity root first, for their centre;
                // then the root scaled about that centre. The identity root
                // drops the torso's own root rotation (SPINE1's rest rotation),
                // leaving its pieces in SPINE1's frame.
                RE::NiTransform identity{};identity.rotate.MakeIdentity();identity.scale=1.0f;
                std::vector<Piece> rest;mapPieces(node.get(),identity,{},rest);
                if(rest.empty()){spdlog::warn("Gore insides: {} has no shapes",m.path);continue;}
                RE::NiPoint3 pivot{};
                for(const auto& p:rest){pivot.x+=p.centre.x;pivot.y+=p.centre.y;pivot.z+=p.centre.z;}
                const float n=static_cast<float>(rest.size());pivot={pivot.x/n,pivot.y/n,pivot.z/n};
                m.root=identity;m.root.scale=m.scale;
                m.root.translate={pivot.x*(1.0f-m.scale),pivot.y*(1.0f-m.scale),pivot.z*(1.0f-m.scale)};
                m.pieces.clear();mapPieces(node.get(),m.root,{},m.pieces);
                m.loaded=node;
                spdlog::info("Gore insides: {} loaded, {} pieces in {}'s frame about ({:.1f}, {:.1f}, {:.1f})",m.path,m.pieces.size(),m.bone,pivot.x,pivot.y,pivot.z);
            }catch(...){spdlog::error("Gore insides: loading {} failed",m.path);}
        }
    }

    void open(RE::Actor& actor,const RE::NiPoint3& at,const RE::NiPoint3& into,float radius) noexcept {
        if(!installed)return;
        try {
            auto* root=actor.Get3D();
            if(!root)return;
            const float along=length(into);
            const RE::NiPoint3 inside=along>0.0f?RE::NiPoint3{at.x+into.x/along*radius,at.y+into.y/along*radius,at.z+into.z/along*radius}:at;
            for(auto& m:models) {
                if(!m.loaded||m.pieces.empty())continue;
                auto* boneObject=root->GetObjectByName(RE::BSFixedString(m.bone));
                auto* bone=boneObject?boneObject->IsNode():nullptr;
                if(!bone)continue;
                const auto q=wound_bones::toLocal(bone->world,inside);
                std::vector<std::size_t> shown;std::size_t best=m.pieces.size();float bestScore=1.0e30f;
                for(std::size_t i=0;i<m.pieces.size();++i) {
                    const auto& p=m.pieces[i];
                    const float d=length({q.x-p.centre.x,q.y-p.centre.y,q.z-p.centre.z});
                    if(d>p.radius+radius)continue;
                    if(d<kReach*p.radius)shown.push_back(i);
                    const float score=d/std::max(p.radius,1.0f);
                    if(score<bestScore){bestScore=score;best=i;}
                }
                if(best<m.pieces.size()&&std::find(shown.begin(),shown.end(),best)==shown.end())shown.push_back(best);
                if(shown.empty())continue;
                const RE::BSFixedString name(m.name);
                RE::NiAVObject* copy{};
                for(auto& child:bone->children)if(child&&child->name==name){copy=child.get();break;}
                if(!copy) {
                    CloneProcess process{};
                    process.unk18=reinterpret_cast<std::uint64_t*>(base+kCloneList1);process.unk48=reinterpret_cast<std::uint64_t*>(base+kCloneList2);
                    RE::NiPointer<RE::NiNode> made(clone(m.loaded.get(),&process));
                    if(!made)continue;
                    stripPhysics(made.get(),0);
                    made->name=name;made->local=m.root;
                    for(const auto& p:m.pieces)if(auto* s=follow(made.get(),p))s->SetAppCulled(true);
                    bone->AttachChild(made.get(),true);
                    copy=made.get();
                }
                std::size_t opened=0;
                for(const auto i:shown)if(auto* s=follow(copy,m.pieces[i]);s&&s->GetAppCulled()){s->SetAppCulled(false);++opened;}
                if(opened)spdlog::info("Gore insides: {:08X} {} shows {} more pieces (nearest piece {}, crater at ({:.1f}, {:.1f}, {:.1f}) in its frame)",
                    actor.GetFormID(),m.bone,opened,best,q.x,q.y,q.z);
            }
        }catch(...){spdlog::error("Gore insides: opening the gore failed");}
    }
}
