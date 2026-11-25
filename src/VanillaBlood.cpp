#include "PCH.h"
#include "VanillaBlood.h"
#include "HookSites.h"
#include <RE/Bethesda/BSLock.h>
#include <RE/Bethesda/TESBoundObjects.h>
#include <RE/Bethesda/TESDataHandler.h>
#include <Windows.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cstring>
#include <string>
#include <vector>

namespace scissors::vanilla_blood {
    namespace {
        // The addon particle manager (global 1460F1D40) and its lookup of an
        // addon index's master particle system (141D580A0, which takes the
        // manager's own lock); the engine's spin lock (140024E10, BSSpinLock
        // lock: owner thread +0, count +4), which NiParticleSystem's update
        // (141CD75D0) holds at +0x1B0 while it moves the particles.
        constexpr std::uintptr_t kManager=0x60F1D40,kLookup=0x1D580A0,kLock=0x24E10;
        constexpr std::array<std::uint8_t,18> kLookupPrologue{0x48,0x89,0x5C,0x24,0x08,0x48,0x89,0x74,0x24,0x10,0x57,0x48,0x83,0xEC,0x20,0x48,0x8B,0xF1};
        constexpr std::array<std::uint8_t,13> kLockPrologue{0x48,0x89,0x74,0x24,0x18,0x57,0x48,0x83,0xEC,0x20,0x48,0x8B,0xF9};
        // Vtables: BSMasterParticleSystem, NiParticleSystem, NiPSysData.
        constexpr std::uintptr_t kMasterVtable=0x2E78698,kSystemVtable=0x2E694C8,kDataVtable=0x2E6AF98;
        // BSMasterParticleSystem: its particle systems +0x198, count +0x1A8 (141D7CC80).
        constexpr std::size_t kMasterSystems=0x198,kMasterSystemCount=0x1A8;
        // NiParticleSystem: data +0x1A0, update lock +0x1B0, world-space flag +0x1EE (141CD7FD0).
        constexpr std::size_t kSystemData=0x1A0,kSystemLock=0x1B0,kSystemWorldSpace=0x1EE;
        // NiPSysData: capacity +0x12, live count +0x14, positions +0x38 (12 bytes
        // each), particle info +0x90 (0x20 each: velocity +0x00, age +0x0C,
        // lifespan +0x10), read by the position (141CF6D50) and age-death
        // (141CEA0F0) modifiers.
        constexpr std::size_t kDataCapacity=0x12,kDataCount=0x14,kDataPositions=0x38,kDataInfo=0x90,kInfoStride=0x20,kInfoLifespan=0x10;
        constexpr std::uint32_t kMaxSystems=64;
        constexpr std::uint16_t kMaxParticles=8192;

        using Lookup=void*(*)(void* manager,std::uint32_t index);
        using Lock=void(*)(void* lock,const char* id);
        Lookup lookup{};Lock lockFn{};
        std::vector<std::uint32_t> addons; // master blood addon indices, written once at bind
        std::atomic<bool> ready{},faulted{};

        template<class T> T at(std::uintptr_t base,std::size_t offset){T v;std::memcpy(&v,reinterpret_cast<const void*>(base+offset),sizeof(T));return v;}
        bool is(std::uintptr_t object,std::uintptr_t vtable){return object&&at<std::uintptr_t>(object,0)==REL::Module::get().base()+vtable;}

        // One world-space system's particles; the caller holds its update lock.
        std::size_t copyLocked(std::uintptr_t system,Particle* out,std::size_t room) {
            const auto data=at<std::uintptr_t>(system,kSystemData);
            if(!is(data,kDataVtable))return 0;
            const auto capacity=at<std::uint16_t>(data,kDataCapacity),count=at<std::uint16_t>(data,kDataCount);
            const auto positions=at<std::uintptr_t>(data,kDataPositions),info=at<std::uintptr_t>(data,kDataInfo);
            if(count>capacity||capacity>kMaxParticles||!positions||!info)return 0;
            std::size_t n=0;
            for(std::uint16_t i=0;i<count&&n<room;++i) {
                Particle& p=out[n++];
                std::memcpy(&p.position,reinterpret_cast<const void*>(positions+i*12u),12);
                std::memcpy(&p.velocity,reinterpret_cast<const void*>(info+i*kInfoStride),12);
                p.key=at<std::uint32_t>(info+i*kInfoStride,kInfoLifespan);
                p.system=system;
            }
            return n;
        }
        // Takes the system's update lock, so the copy never sees a particle half
        // moved or a death's swap; the lock is released whatever the read does.
        std::size_t copySystem(std::uintptr_t system,Particle* out,std::size_t room) {
            auto* lock=reinterpret_cast<RE::BSSpinLock*>(system+kSystemLock);
            lockFn(lock,nullptr);
            std::size_t n=0;
            __try {n=copyLocked(system,out,room);}
            __except(EXCEPTION_EXECUTE_HANDLER) {n=0;faulted.store(true,std::memory_order_relaxed);}
            lock->unlock();
            return n;
        }
        // The particle systems of one master system, checked hop by hop.
        std::uint32_t systemsOf(std::uintptr_t master,std::array<std::uintptr_t,kMaxSystems>& systems) {
            std::uint32_t found=0;
            __try {
                if(!is(master,kMasterVtable))return 0;
                const auto count=at<std::uint32_t>(master,kMasterSystemCount);
                const auto list=at<std::uintptr_t>(master,kMasterSystems);
                if(!list||count>kMaxSystems)return 0;
                for(std::uint32_t i=0;i<count;++i) {
                    const auto system=at<std::uintptr_t>(list,i*8u);
                    if(is(system,kSystemVtable)&&at<std::uint8_t>(system,kSystemWorldSpace))systems[found++]=system;
                }
            }__except(EXCEPTION_EXECUTE_HANDLER){faulted.store(true,std::memory_order_relaxed);return 0;}
            return found;
        }
        bool blood(const char* model) {
            if(!model)return false;
            std::string path(model);
            std::transform(path.begin(),path.end(),path.begin(),[](unsigned char c){return static_cast<char>(std::tolower(c));});
            // Ghoul pus, glowing ones' blood and robots' clear fluid are not red blood.
            return path.find("blood")!=std::string::npos&&path.find("pus")==std::string::npos&&path.find("glow")==std::string::npos&&path.find("clear")==std::string::npos;
        }
    }
    void bind() noexcept {
        try {
            if(ready.load(std::memory_order_acquire))return;
            const auto base=REL::Module::get().base();
            if(!hook_sites::callable(base+kLookup,kLookupPrologue)||!hook_sites::callable(base+kLock,kLockPrologue)) {
                spdlog::error("Vanilla blood: the addon particle lookup or the spin lock is not the verified code; stains follow SCISSORS' own drops only");return;
            }
            lookup=reinterpret_cast<Lookup>(base+kLookup);lockFn=reinterpret_cast<Lock>(base+kLock);
            auto* data=RE::TESDataHandler::GetSingleton();
            if(!data)return;
            for(auto* addon:data->GetFormArray<RE::BGSAddonNode>()) {
                // ADDN DNAM flag 1: the addon is a master particle system.
                if(addon&&(addon->data.flags&1)&&blood(addon->GetModel()))addons.push_back(addon->index);
            }
            ready.store(!addons.empty(),std::memory_order_release);
            spdlog::info("Vanilla blood: {} master blood addons followed",addons.size());
        }catch(...){spdlog::error("Vanilla blood: binding the blood addons failed");}
    }
    std::size_t sample(std::span<Particle> out) noexcept {
        if(!ready.load(std::memory_order_acquire))return 0;
        if(faulted.load(std::memory_order_relaxed)) {
            ready.store(false,std::memory_order_release);
            spdlog::error("Vanilla blood: reading a blood particle system faulted; the game's squirts no longer stain");
            return 0;
        }
        auto* manager=*reinterpret_cast<void**>(REL::Module::get().base()+kManager);
        if(!manager)return 0;
        std::size_t n=0;
        std::array<std::uintptr_t,kMaxSystems> systems{};
        for(const auto index:addons) {
            // Held for the read: the manager keeps its own reference, this one
            // keeps the system alive should the manager let it go meanwhile.
            RE::NiPointer<RE::NiObject> master{static_cast<RE::NiObject*>(lookup(manager,index))};
            if(!master)continue;
            const auto count=systemsOf(reinterpret_cast<std::uintptr_t>(master.get()),systems);
            for(std::uint32_t i=0;i<count&&n<out.size();++i)n+=copySystem(systems[i],out.data()+n,out.size()-n);
        }
        return n;
    }
}
