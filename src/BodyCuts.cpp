#include "PCH.h"
#include "BodyCuts.h"
#include "Decals.h"
#include "HookSites.h"
#include <RE/Bethesda/Actor.h>
#include <RE/NetImmerse/NiAVObject.h>
#include <REL/Relocation.h>
#include <Windows.h>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <vector>

namespace scissors::body_cuts {
    namespace {
        // Renderer (the static object every draw passes) and its index buffer
        // factory: (renderer, index count, indices) -> holder, refcount at +0x38,
        // released through (renderer, holder).
        constexpr std::uintptr_t kRenderer=0x6239340,kCreateIndices=0x1D901B0,kReleaseBuffer=0x1D90210;
        constexpr std::array<std::uint8_t,8> kCreateBytes{0x48,0x83,0xEC,0x48,0x48,0x8B,0x49,0x18};
        constexpr std::array<std::uint8_t,6> kReleaseBytes{0xF0,0xFF,0x4A,0x38,0x75,0x09};
        // Class vtables, each read from its constructor's LEA, and the slot.
        constexpr std::uintptr_t kSubIndexVtable=0x2E757C8,kSubIndexVtableLea=0x1D56532;
        constexpr std::uintptr_t kDynamicVtable=0x2E5B248,kDynamicVtableLea=0x1C439A4;
        constexpr std::size_t kCustomIndexSlot=0x200;
        constexpr std::uintptr_t kNoCustomIndices=0x1C320A0,kSubIndexCustomIndices=0x1D571A0;
        // The sub-index getter: MOV RAX,[RCX+0x1B8]; RET. Its setter writes the count at +0x1C0.
        constexpr std::array<std::uint8_t,8> kGetterBytes{0x48,0x8B,0x81,0xB8,0x01,0x00,0x00,0xC3};
        constexpr std::uintptr_t kSetterCountWrite=0x1D56BF4;
        constexpr std::array<std::uint8_t,6> kSetterCountBytes{0x89,0x83,0xC0,0x01,0x00,0x00};
        constexpr std::size_t kCustomIndices=0x1B8,kCustomCount=0x1C0,kTriangles=0x1A0;

        using CreateIndices=void*(*)(void* renderer,std::uint32_t count,const void* indices);
        using ReleaseBuffer=void(*)(void* renderer,void* holder);
        using CustomIndices=void*(*)(RE::NiAVObject* shape);
        CreateIndices createIndices{};ReleaseBuffer releaseBuffer{};CustomIndices dynamicOriginal{};
        std::uintptr_t base{};
        bool installed{};

        enum class Kind {None,SubIndex,Dynamic};
        Kind kindOf(const RE::NiAVObject* shape) {
            if(!shape)return Kind::None;
            const auto vtable=*reinterpret_cast<const std::uintptr_t*>(shape);
            if(vtable==base+kSubIndexVtable)return Kind::SubIndex;
            if(vtable==base+kDynamicVtable)return Kind::Dynamic;
            return Kind::None;
        }
        template<class T> T& at(const void* object,std::size_t offset){return *reinterpret_cast<T*>(reinterpret_cast<std::uintptr_t>(object)+offset);}

        // A cut shape: the list it draws and the buffer made from it.
        constexpr std::size_t kMaxCuts=24;
        struct Cut {
            RE::NiPointer<RE::NiAVObject> shape;Kind kind{};
            std::vector<std::uint16_t> indices;void* holder{};std::uint64_t touched{};
        };
        std::array<Cut,kMaxCuts> cuts{};
        // What the slot hook reads: a FaceGen shape and its buffer, by slot.
        struct Published {std::atomic<const RE::NiAVObject*> shape{};std::atomic<void*> holder{};};
        std::array<Published,kMaxCuts> published{};
        // Buffers waiting for their release.
        constexpr std::uint64_t kReleaseUpdates=8;
        struct Buried {void* holder{};std::uint64_t at{};};
        std::array<Buried,64> buried{};std::size_t buriedCount{};
        std::uint64_t updates{},touchClock{};
        std::uint64_t cutsMade{},trianglesRemoved{};

        void* customIndicesHook(RE::NiAVObject* shape) {
            for(const auto& p:published)if(p.shape.load(std::memory_order_acquire)==shape)return p.holder.load(std::memory_order_acquire);
            return dynamicOriginal(shape);
        }
        void releaseNow(void* holder) {if(holder)releaseBuffer(reinterpret_cast<void*>(base+kRenderer),holder);}
        void bury(void* holder) {
            if(!holder)return;
            if(buriedCount==buried.size()){releaseNow(buried[0].holder);std::memmove(&buried[0],&buried[1],(buried.size()-1)*sizeof(Buried));--buriedCount;}
            buried[buriedCount++]={holder,updates};
        }
        // Drops a cut: a FaceGen shape draws its own list again; a sub-index
        // shape keeps the list in its field (its own, released with it).
        void drop(std::size_t slot) {
            auto& c=cuts[slot];
            if(c.kind==Kind::Dynamic) {
                published[slot].shape.store(nullptr,std::memory_order_release);
                bury(published[slot].holder.exchange(nullptr,std::memory_order_acq_rel));
            }
            c=Cut{};
        }
        std::size_t slotFor(RE::NiAVObject* shape) {
            for(std::size_t i=0;i<cuts.size();++i)if(cuts[i].shape.get()==shape)return i;
            std::size_t pick=0;
            for(std::size_t i=0;i<cuts.size();++i) {
                if(!cuts[i].shape){pick=i;break;}
                if(cuts[i].touched<cuts[pick].touched)pick=i;
            }
            if(cuts[pick].shape)drop(pick);
            return pick;
        }
        float hash(std::uint32_t n) {
            n=(n^61u)^(n>>16);n*=9u;n^=n>>4;n*=0x27D4EB2Du;n^=n>>15;
            return static_cast<float>(n&0xFFFFu)/65535.0f;
        }
        // How far into the crater's depth beyond its radius it reaches.
        constexpr float kDepthScale=1.3f,kRagged=0.3f;
    }

    bool install() {
        if(installed)return true;
        try {
            base=REL::Module::get().base();
            const auto lea=[](std::uintptr_t site){std::int32_t d{};std::memcpy(&d,reinterpret_cast<const void*>(site+3),4);return site+7+d;};
            const auto bytes=[](std::uintptr_t rva,const auto& expected){return std::memcmp(reinterpret_cast<const void*>(base+rva),expected.data(),expected.size())==0;};
            const bool classes=*reinterpret_cast<const std::uint8_t*>(base+kSubIndexVtableLea)==0x48&&lea(base+kSubIndexVtableLea)==base+kSubIndexVtable&&
                *reinterpret_cast<const std::uint8_t*>(base+kDynamicVtableLea)==0x48&&lea(base+kDynamicVtableLea)==base+kDynamicVtable;
            const bool subIndex=*reinterpret_cast<const std::uintptr_t*>(base+kSubIndexVtable+kCustomIndexSlot)==base+kSubIndexCustomIndices&&
                bytes(kSubIndexCustomIndices,kGetterBytes)&&bytes(kSetterCountWrite,kSetterCountBytes);
            const auto dynamicSlot=hook_sites::slotCallee(base+kDynamicVtable+kCustomIndexSlot,base+kNoCustomIndices,"Body cuts");
            if(!classes||!subIndex||!dynamicSlot||!hook_sites::callable(base+kCreateIndices,kCreateBytes)||!hook_sites::callable(base+kReleaseBuffer,kReleaseBytes)) {
                spdlog::error("Body cuts: the shape classes or the renderer's index buffers did not verify; craters remove nothing");return false;
            }
            createIndices=reinterpret_cast<CreateIndices>(base+kCreateIndices);releaseBuffer=reinterpret_cast<ReleaseBuffer>(base+kReleaseBuffer);
            dynamicOriginal=reinterpret_cast<CustomIndices>(dynamicSlot);
            const auto hook=reinterpret_cast<std::uintptr_t>(&customIndicesHook);
            REL::safe_write(base+kDynamicVtable+kCustomIndexSlot,&hook,sizeof(hook));
            installed=true;spdlog::info("Body cuts: sub-index and FaceGen shapes can draw cut index lists");return true;
        }catch(...){spdlog::error("Body cuts: install failed; craters remove nothing");return false;}
    }

    void cut(RE::Actor& actor,const RE::NiPoint3& centre,const RE::NiPoint3& into,float radius) noexcept {
        if(!installed||!(radius>0.0f))return;
        try {
            auto* root=actor.Get3D();
            if(!root)return;
            const float length=std::sqrt(into.x*into.x+into.y*into.y+into.z*into.z);
            if(!(length>1e-4f))return;
            const RE::NiPoint3 axis{into.x/length,into.y/length,into.z/length};
            const decals::SkinSession posedOnce;
            std::array<decals::BindPoint,8> found{};
            const std::size_t count=decals::bindPoints(root,centre,radius,found.data(),found.size());
            for(std::size_t f=0;f<count;++f) {
                auto* shape=found[f].shape;
                const Kind kind=kindOf(shape);
                decals::PosedShape posed{};
                const bool posedOk=decals::posedShape(shape,posed);
                spdlog::info("BODY_CUT_TRACE shape={} name={} vtable={:X} type={} kind={} posed={} indices={} triangles={} distance={:.2f}",static_cast<const void*>(shape),
                    shape->name.c_str()?shape->name.c_str():"",*reinterpret_cast<const std::uintptr_t*>(shape)-base,at<std::uint8_t>(shape,0x198),static_cast<int>(kind),
                    posedOk,posed.indices.size(),at<std::uint32_t>(shape,kTriangles),found[f].distance);
                if(kind==Kind::None)continue;
                if(!posedOk||posed.indices.empty())continue;
                const std::size_t slot=slotFor(shape);
                auto& c=cuts[slot];
                // The list it draws now: the last cut's, unless the engine has
                // given a sub-index shape another since (a dismemberment).
                const bool ours=c.shape.get()==shape&&c.holder&&(kind==Kind::Dynamic||at<void*>(shape,kCustomIndices)==c.holder);
                std::vector<std::uint16_t> list=ours?c.indices:std::vector<std::uint16_t>(posed.indices.begin(),posed.indices.end());
                if(kind==Kind::Dynamic&&list.size()!=static_cast<std::size_t>(at<std::uint32_t>(shape,kTriangles))*3)continue;
                std::uint32_t removed{};
                for(std::size_t t=0;t+2<list.size();t+=3) {
                    const auto i0=list[t],i1=list[t+1],i2=list[t+2];
                    if(i0==i1&&i1==i2)continue;
                    if(i0>=posed.world.size()||i1>=posed.world.size()||i2>=posed.world.size())continue;
                    const auto &a=posed.world[i0],&b=posed.world[i1],&d=posed.world[i2];
                    const RE::NiPoint3 q{(a.x+b.x+d.x)/3.0f-centre.x,(a.y+b.y+d.y)/3.0f-centre.y,(a.z+b.z+d.z)/3.0f-centre.z};
                    const float along=q.x*axis.x+q.y*axis.y+q.z*axis.z;
                    const float lateral=q.x*q.x+q.y*q.y+q.z*q.z-along*along;
                    const float rim=radius*(1.0f+kRagged*(hash(static_cast<std::uint32_t>(t/3)*2654435761u^static_cast<std::uint32_t>(cutsMade))-0.5f));
                    const float deep=radius*kDepthScale;
                    if(lateral/(rim*rim)+along*along/(deep*deep)>=1.0f)continue;
                    list[t+1]=i0;list[t+2]=i0;++removed;
                }
                spdlog::info("BODY_CUT_TRACE shape={} removed={} of {}",static_cast<const void*>(shape),removed,list.size()/3);
                if(!removed)continue;
                void* holder=createIndices(reinterpret_cast<void*>(base+kRenderer),static_cast<std::uint32_t>(list.size()),list.data());
                if(!holder)continue;
                if(kind==Kind::SubIndex) {
                    void* old=at<void*>(shape,kCustomIndices);
                    at<void*>(shape,kCustomIndices)=holder;at<std::uint32_t>(shape,kCustomCount)=static_cast<std::uint32_t>(list.size());
                    bury(old);
                }else {
                    void* old=published[slot].holder.exchange(holder,std::memory_order_acq_rel);
                    published[slot].shape.store(shape,std::memory_order_release);
                    bury(old);
                }
                c.shape.reset(shape);c.kind=kind;c.indices=std::move(list);c.holder=holder;c.touched=++touchClock;
                ++cutsMade;trianglesRemoved+=removed;
            }
        }catch(...){spdlog::error("Body cuts: cutting a crater failed");}
    }

    bool indexFor(const RE::NiAVObject* shape,void*& holder,std::uint32_t& count) noexcept {
        for(const auto& c:cuts)if(c.shape.get()==shape&&c.kind==Kind::Dynamic&&c.holder) {
            holder=c.holder;count=static_cast<std::uint32_t>(c.indices.size());return true;
        }
        return false;
    }
    bool isCut(const RE::NiAVObject* shape) noexcept {
        for(const auto& c:cuts)if(c.shape.get()==shape&&c.holder)return true;
        return false;
    }

    void update() noexcept {
        try {
            ++updates;
            // A shape that left the scene (his 3D was rebuilt or unloaded) loses its cut.
            for(std::size_t i=0;i<cuts.size();++i)if(cuts[i].shape&&!cuts[i].shape->parent)drop(i);
            std::size_t kept=0;
            for(std::size_t i=0;i<buriedCount;++i) {
                if(updates-buried[i].at>=kReleaseUpdates)releaseNow(buried[i].holder);
                else buried[kept++]=buried[i];
            }
            buriedCount=kept;
            static std::uint64_t reported{};
            if(cutsMade!=reported&&updates%300==0){reported=cutsMade;spdlog::info("BODY_CUTS cuts={} trianglesRemoved={}",cutsMade,trianglesRemoved);}
        }catch(...){}
    }
    void clearSession() noexcept {
        try {for(std::size_t i=0;i<cuts.size();++i)if(cuts[i].shape)drop(i);}catch(...){}
    }
}
