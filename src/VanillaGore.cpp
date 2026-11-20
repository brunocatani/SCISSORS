#include "PCH.h"
#include "VanillaGore.h"
#include "HookSites.h"
#include <RE/Bethesda/Actor.h>
#include <RE/Bethesda/Events.h>
#include <Windows.h>
#include <atomic>

namespace scissors::vanilla_gore {
    namespace {
        // (actor, HitData, weapon instance, damage type, bloody mess, force dismember, force explode).
        using Dismember=void(*)(RE::Actor*,RE::HitData*,void*,std::int32_t,bool,bool,bool);
        constexpr std::uintptr_t kDismember=0xDEE700;
        constexpr std::uintptr_t kSeverSite=0xE5380B,kExplodeSite=0xE538D1,kKillSite=0xE53929;
        constexpr std::size_t kHitFlags=0xC4;
        constexpr std::uint32_t kExplosion=1u<<20;
        Dismember severCallee{},explodeCallee{},killCallee{};
        std::atomic<bool> enabled{};
        bool installed{};
        thread_local const RE::HitData* handled{};

        bool explosive(const RE::HitData* hit) noexcept {
            return hit&&(*reinterpret_cast<const std::uint32_t*>(reinterpret_cast<std::uintptr_t>(hit)+kHitFlags)&kExplosion)!=0;
        }
        // The limb paths build a fresh HitData; the hit they come from is the one handled.
        void sever(RE::Actor* actor,RE::HitData* hit,void* weapon,std::int32_t type,bool mess,bool force,bool explode) {
            if(enabled.load(std::memory_order_acquire)&&!explosive(handled))return;
            severCallee(actor,hit,weapon,type,mess,force,explode);
        }
        void blowOff(RE::Actor* actor,RE::HitData* hit,void* weapon,std::int32_t type,bool mess,bool force,bool explode) {
            if(enabled.load(std::memory_order_acquire)&&!explosive(handled))return;
            explodeCallee(actor,hit,weapon,type,mess,force,explode);
        }
        // The killing blow passes its own HitData.
        void kill(RE::Actor* actor,RE::HitData* hit,void* weapon,std::int32_t type,bool mess,bool force,bool explode) {
            if(enabled.load(std::memory_order_acquire)&&!explosive(hit))return;
            killCallee(actor,hit,weapon,type,mess,force,explode);
        }
    }
    HitScope::HitScope(const RE::HitData* hit) noexcept:previous(handled){handled=hit;}
    HitScope::~HitScope(){handled=previous;}

    bool install() {
        if(installed)return true;
        const auto base=REL::Module::get().base();
        const auto sever=hook_sites::callee(base+kSeverSite,base+kDismember,"Vanilla gore");
        const auto explode=hook_sites::callee(base+kExplodeSite,base+kDismember,"Vanilla gore");
        const auto killing=hook_sites::callee(base+kKillSite,base+kDismember,"Vanilla gore");
        if(!sever||!explode||!killing) {
            spdlog::error("Vanilla gore: a call site did not verify; the engine keeps its dismemberment");return false;
        }
        severCallee=reinterpret_cast<Dismember>(sever);explodeCallee=reinterpret_cast<Dismember>(explode);killCallee=reinterpret_cast<Dismember>(killing);
        try {
            auto& trampoline=F4SE::GetTrampoline();
            trampoline.write_call<5>(base+kSeverSite,reinterpret_cast<std::uintptr_t>(&scissors::vanilla_gore::sever));
            trampoline.write_call<5>(base+kExplodeSite,reinterpret_cast<std::uintptr_t>(&blowOff));
            trampoline.write_call<5>(base+kKillSite,reinterpret_cast<std::uintptr_t>(&kill));
            FlushInstructionCache(GetCurrentProcess(),nullptr,0);
        }catch(...){spdlog::error("Vanilla gore: installing the hooks failed");return false;}
        installed=true;spdlog::info("Vanilla gore: dismember sites ready");return true;
    }
    void enable(bool value) noexcept {enabled.store(value&&installed,std::memory_order_release);}
}
