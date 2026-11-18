#include "PCH.h"
#include "GoreInsides.h"
#include "HookSites.h"
#include <RE/Bethesda/Actor.h>
#include <RE/NetImmerse/NiAVObject.h>
#include <RE/NetImmerse/NiNode.h>
#include <REL/Relocation.h>
#include <array>
#include <cstdint>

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

        struct Model {const char* path;const char* bone;const char* name;float scale;RE::NiPointer<RE::NiNode> loaded;};
        // A little under the skin: the gore was made for one body, his may be slimmer.
        std::array<Model,2> models{{
            {"Gore\\GoreHumanHead01.nif","Head","SCISSORS gore head",0.9f,{}},
            {"Gore\\GoreHumanTorso.nif","COM","SCISSORS gore torso",0.9f,{}},
        }};
        Demand demand{};Clone clone{};std::uintptr_t base{};
        bool installed{};

        void stripPhysics(RE::NiAVObject* object,int depth) {
            if(!object||depth>16)return;
            object->collisionObject.reset();
            if(auto* node=object->IsNode())for(auto& child:node->children)stripPhysics(child.get(),depth+1);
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
            auto& m=models[static_cast<std::size_t>(part)];
            auto* root=actor.Get3D();
            if(!m.loaded||!root)return;
            auto* boneObject=root->GetObjectByName(RE::BSFixedString(m.bone));
            auto* bone=boneObject?boneObject->IsNode():nullptr;
            if(!bone)return;
            const RE::BSFixedString name(m.name);
            for(auto& child:bone->children)if(child&&child->name==name)return;
            CloneProcess process{};
            process.unk18=reinterpret_cast<std::uint64_t*>(base+kCloneList1);process.unk48=reinterpret_cast<std::uint64_t*>(base+kCloneList2);
            RE::NiPointer<RE::NiNode> copy(clone(m.loaded.get(),&process));
            if(!copy)return;
            stripPhysics(copy.get(),0);
            copy->name=name;
            copy->local.scale=m.scale;
            // The models are authored in his model frame (Z up the spine, Y
            // forward) at the bone, not in the bone's own frame: keep their
            // root rotation under his root's orientation, as seen from the bone.
            copy->local.rotate=bone->world.rotate.Transpose()*root->world.rotate*copy->local.rotate;
            bone->AttachChild(copy.get(),true);
            spdlog::info("Gore insides: {} placed in {:08X} at {}",m.path,actor.GetFormID(),m.bone);
        }catch(...){spdlog::error("Gore insides: placing the gore failed");}
    }
}
