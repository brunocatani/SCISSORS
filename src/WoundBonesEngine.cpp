#include "WoundBones.h"
#include "Decals.h"
#include <RE/Bethesda/Actor.h>
#include <RE/Bethesda/BSFixedString.h>
#include <RE/NetImmerse/NiAVObject.h>
#include <cstdint>
#include <cstring>

// Finding the wound bones in an actor's scene: the part of wound_bones that
// reads the engine. WoundBones.cpp holds the arithmetic.
namespace scissors::wound_bones {
    namespace {
        // NiAVObject's name at +0x10; NiNode children (as Decals' walk): IsNode
        // slot +0x20, the array at +0x168, its count at +0x172.
        constexpr std::size_t kName=0x10,kChildren=0x168,kChildCount=0x172,kIsNodeSlot=0x20;
        constexpr int kMaxDepth=40;
        template<class T> T& at(void* object,std::size_t offset){return *reinterpret_cast<T*>(static_cast<std::byte*>(object)+offset);}
        template<class T> T vcall(void* object,std::size_t slot){return reinterpret_cast<T(*)(void*)>(at<void**>(object,0)[slot/8])(object);}
        // left: the bones not found yet. The walk ends with the last of them,
        // so the meshes that follow the skeleton in his scene are not walked.
        void find(void* object,Bones& found,std::size_t& left,int depth) {
            if(!left||!object||depth>kMaxDepth||decals::isDecalNode(static_cast<const RE::NiAVObject*>(object)))return;
            const char* name=at<RE::BSFixedString>(object,kName).c_str();
            if(name&&*name)
                for(std::size_t i=0;i<kBones.size();++i)if(!found[i]&&_stricmp(name,kBones[i])==0){found[i]=static_cast<RE::NiAVObject*>(object);--left;}
            if(void* node=vcall<void*>(object,kIsNodeSlot)) {
                auto** children=at<void**>(node,kChildren);
                const auto count=at<std::uint16_t>(node,kChildCount);
                for(std::uint16_t i=0;children&&left&&i<count;++i)find(children[i],found,left,depth+1);
            }
        }
    }

    bool of(RE::Actor& actor,Bones& bones) noexcept {
        bones.fill(nullptr);
        auto* root=actor.Get3D();if(!root)return false;
        std::size_t left=bones.size();
        find(root,bones,left,0);
        return bones[kTorso]!=nullptr;
    }
}
