#include "PCH.h"
#include "GoreInsides.h"
#include "HookSites.h"
#include <RE/Bethesda/Actor.h>
#include <RE/NetImmerse/NiAVObject.h>
#include <RE/NetImmerse/NiNode.h>
#include <REL/Relocation.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <span>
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

        struct Model {const char* path;RE::NiPointer<RE::NiNode> loaded;};
        std::array<Model,2> models{{{"Gore\\GoreHumanHead01.nif",{}},{"Gore\\GoreHumanTorso.nif",{}}}};
        // What each part shows, by the model's shapes: a belly shot the guts
        // (the organ mass and the organ bits on the lower bones,
        // GoreOrgans.BGSM), a chest shot the ribcage, the lung and the bones,
        // a head shot the skull's pieces. A little under the skin: the gore
        // was made for one body, his may be slimmer.
        constexpr std::array<const char*,3> kGuts{"GoreOrgans001:0","Object004:0","Object005:0"};
        constexpr std::array<const char*,6> kChest{"CritSkeletonWithMeat001:0","BonesLowerLeft:0","Object004:1","LowerRightRibs:0","UpperRightBones:0","RightLung:0"};
        struct Piece {std::size_t model;const char* bone;const char* name;float scale;std::span<const char* const> keep;};
        const std::array<Piece,3> pieces{{
            {0,"Head","SCISSORS gore head",0.85f,{}},
            {1,"COM","SCISSORS gore guts",0.75f,kGuts},
            {1,"COM","SCISSORS gore chest",0.75f,kChest},
        }};
        Demand demand{};Clone clone{};std::uintptr_t base{};
        bool installed{};

        void stripPhysics(RE::NiAVObject* object,int depth) {
            if(!object||depth>16)return;
            object->collisionObject.reset();
            if(auto* node=object->IsNode())for(auto& child:node->children)stripPhysics(child.get(),depth+1);
        }
        // The copy's shapes the piece does not show, found by the model's own
        // names (the clone may rename), walking both trees together.
        struct Drop {RE::NiNode* parent;RE::NiAVObject* child;};
        void unwanted(const RE::NiAVObject* original,RE::NiAVObject* copy,std::span<const char* const> keep,std::vector<Drop>& out,int depth) {
            const auto* from=original?original->IsNode():nullptr;auto* to=copy?copy->IsNode():nullptr;
            if(!from||!to||depth>16)return;
            const auto count=std::min(from->children.size(),to->children.size());
            for(auto i=decltype(count){0};i<count;++i) {
                const auto* o=from->children[i].get();auto* c=to->children[i].get();
                if(!o||!c)continue;
                if(o->IsNode()){unwanted(o,c,keep,out,depth+1);continue;}
                const bool wanted=std::any_of(keep.begin(),keep.end(),[&](const char* n){return o->name==RE::BSFixedString(n);});
                if(!wanted)out.push_back({to,c});
            }
        }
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
                if(demand(m.path,&node,args)==0&&node){m.loaded=node;spdlog::info("Gore insides: {} loaded",m.path);}
                else spdlog::warn("Gore insides: {} did not load; that part shows no gore inside",m.path);
            }catch(...){spdlog::error("Gore insides: loading {} failed",m.path);}
        }
    }

    void place(RE::Actor& actor,Part part) noexcept {
        if(!installed)return;
        try {
            const auto& piece=pieces[static_cast<std::size_t>(part)];
            auto& m=models[piece.model];
            auto* root=actor.Get3D();
            if(!m.loaded||!root)return;
            auto* boneObject=root->GetObjectByName(RE::BSFixedString(piece.bone));
            auto* bone=boneObject?boneObject->IsNode():nullptr;
            if(!bone)return;
            const RE::BSFixedString name(piece.name);
            for(auto& child:bone->children)if(child&&child->name==name)return;
            CloneProcess process{};
            process.unk18=reinterpret_cast<std::uint64_t*>(base+kCloneList1);process.unk48=reinterpret_cast<std::uint64_t*>(base+kCloneList2);
            RE::NiPointer<RE::NiNode> copy(clone(m.loaded.get(),&process));
            if(!copy)return;
            stripPhysics(copy.get(),0);
            if(!piece.keep.empty()) {
                std::vector<Drop> drops;unwanted(m.loaded.get(),copy.get(),piece.keep,drops,0);
                for(const auto& d:drops)d.parent->DetachChild(d.child);
            }
            copy->name=name;
            copy->local.scale=piece.scale;
            // The models are authored at the bone in a frame upside down to his
            // model frame (their spine runs down its Z): their root rotation,
            // turned half round his X, under his root's orientation, as seen
            // from the bone.
            RE::NiMatrix3 upright{};
            upright.entry[0]={1.0f,0.0f,0.0f,0.0f};upright.entry[1]={0.0f,-1.0f,0.0f,0.0f};upright.entry[2]={0.0f,0.0f,-1.0f,0.0f};
            copy->local.rotate=bone->world.rotate.Transpose()*root->world.rotate*upright*copy->local.rotate;
            bone->AttachChild(copy.get(),true);
            spdlog::info("Gore insides: {} placed in {:08X} at {}",piece.name,actor.GetFormID(),piece.bone);
        }catch(...){spdlog::error("Gore insides: placing the gore failed");}
    }
}
