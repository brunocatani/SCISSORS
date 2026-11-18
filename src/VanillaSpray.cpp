#include "PCH.h"
#include "VanillaSpray.h"
#include "HookSites.h"
#include <RE/Bethesda/Actor.h>
#include <RE/Bethesda/TESObjectREFRs.h>
#include <Windows.h>
#include <atomic>

namespace scissors::vanilla_spray {
    namespace {
        // The spawner (140722870): cell (RCX), the effect's time (XMM1), the
        // model path (R8), its rotation (R9: three angles for 140722870, a
        // matrix for 140722A80), then on the stack the position, a scale, the
        // flags (7 from both callers) and the struck reference's 3D. Neither
        // caller reads the result.
        using Spawn=void*(*)(void* cell,float seconds,const char* model,const void* rotation,const void* position,float scale,std::uint32_t flags,RE::NiAVObject* target);
        constexpr std::uintptr_t kSpawn=0x722870,kSpawnMatrix=0x722A80;
        constexpr std::uintptr_t kHandlerSite=0xDF6147,kImpactSite=0x105A51E,kImpactMatrixSite=0x105A4E4;
        Spawn handlerSpawn{},impactSpawn{},impactMatrixSpawn{};
        std::atomic<bool> enabled{};
        bool installed{};

        // A projectile's impact plays its flesh spray only on an actor.
        bool onActor(RE::NiAVObject* target) noexcept {
            if(!target)return false;
            auto* reference=RE::TESObjectREFR::FindReferenceFor3D(target);
            return reference&&reference->As<RE::Actor>();
        }
        void* handler(void* cell,float seconds,const char* model,const void* rotation,const void* position,float scale,std::uint32_t flags,RE::NiAVObject* target) {
            if(enabled.load(std::memory_order_acquire))return nullptr;
            return handlerSpawn(cell,seconds,model,rotation,position,scale,flags,target);
        }
        void* impact(void* cell,float seconds,const char* model,const void* rotation,const void* position,float scale,std::uint32_t flags,RE::NiAVObject* target) {
            if(enabled.load(std::memory_order_acquire)&&onActor(target))return nullptr;
            return impactSpawn(cell,seconds,model,rotation,position,scale,flags,target);
        }
        void* impactMatrix(void* cell,float seconds,const char* model,const void* rotation,const void* position,float scale,std::uint32_t flags,RE::NiAVObject* target) {
            if(enabled.load(std::memory_order_acquire)&&onActor(target))return nullptr;
            return impactMatrixSpawn(cell,seconds,model,rotation,position,scale,flags,target);
        }
    }
    bool install() {
        if(installed)return true;
        const auto base=REL::Module::get().base();
        const auto handlerCallee=hook_sites::callee(base+kHandlerSite,base+kSpawn,"Vanilla spray");
        const auto impactCallee=hook_sites::callee(base+kImpactSite,base+kSpawn,"Vanilla spray");
        const auto matrixCallee=hook_sites::callee(base+kImpactMatrixSite,base+kSpawnMatrix,"Vanilla spray");
        if(!handlerCallee||!impactCallee||!matrixCallee) {
            spdlog::error("Vanilla spray: a spawner call site did not verify; the game's blood spray stays");return false;
        }
        handlerSpawn=reinterpret_cast<Spawn>(handlerCallee);impactSpawn=reinterpret_cast<Spawn>(impactCallee);
        impactMatrixSpawn=reinterpret_cast<Spawn>(matrixCallee);
        try {
            auto& trampoline=F4SE::GetTrampoline();
            trampoline.write_call<5>(base+kHandlerSite,reinterpret_cast<std::uintptr_t>(&handler));
            trampoline.write_call<5>(base+kImpactSite,reinterpret_cast<std::uintptr_t>(&impact));
            trampoline.write_call<5>(base+kImpactMatrixSite,reinterpret_cast<std::uintptr_t>(&impactMatrix));
            FlushInstructionCache(GetCurrentProcess(),nullptr,0);
        }catch(...){spdlog::error("Vanilla spray: installing the hooks failed; the game's blood spray stays");return false;}
        installed=true;spdlog::info("Vanilla spray: hooks ready");return true;
    }
    void enable(bool value) noexcept {enabled.store(value&&installed,std::memory_order_release);}
}
