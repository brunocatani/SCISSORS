#include "PCH.h"
#include "VanillaGore.h"
#include "HookSites.h"
#include <RE/Bethesda/Actor.h>
#include <RE/Bethesda/Events.h>
#include <Windows.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>

namespace scissors::vanilla_gore {
    namespace {
        // (actor, HitData, weapon instance, damage type, bloody mess, force dismember, force explode).
        using Dismember=void(*)(RE::Actor*,RE::HitData*,void*,std::int32_t,bool,bool,bool);
        constexpr std::uintptr_t kDismember=0xDEE700;
        constexpr std::uintptr_t kSeverSite=0xE5380B,kExplodeSite=0xE538D1,kKillSite=0xE53929;
        constexpr std::size_t kHitFlags=0xC4;
        constexpr std::uint32_t kExplosion=1u<<20;
        Dismember severCallee{},explodeCallee{},killCallee{};
        // The spawner (VanillaSpray.cpp has its arguments): cell, time, model,
        // three rotation angles, position, scale, flags, attach-to 3D.
        using Spawn=void*(*)(void*,float,const char*,const float*,const float*,float,std::uint32_t,RE::NiAVObject*);
        constexpr std::uintptr_t kSpawn=0x722870;
        constexpr std::array<std::uint8_t,8> kSpawnPrologue{0x48,0x8B,0xC4,0x48,0x89,0x58,0x08,0x48};
        constexpr const char* kBurstModel="Effects\\GoreExplosionLimbRed01.nif";
        Spawn spawn{};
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
        if(!sever||!explode||!killing||!hook_sites::callable(base+kSpawn,kSpawnPrologue)) {
            spdlog::error("Vanilla gore: a call site did not verify; the engine keeps its dismemberment and craters play no burst");return false;
        }
        severCallee=reinterpret_cast<Dismember>(sever);explodeCallee=reinterpret_cast<Dismember>(explode);killCallee=reinterpret_cast<Dismember>(killing);
        spawn=reinterpret_cast<Spawn>(base+kSpawn);
        try {
            auto& trampoline=F4SE::GetTrampoline();
            trampoline.write_call<5>(base+kSeverSite,reinterpret_cast<std::uintptr_t>(&scissors::vanilla_gore::sever));
            trampoline.write_call<5>(base+kExplodeSite,reinterpret_cast<std::uintptr_t>(&blowOff));
            trampoline.write_call<5>(base+kKillSite,reinterpret_cast<std::uintptr_t>(&kill));
            FlushInstructionCache(GetCurrentProcess(),nullptr,0);
        }catch(...){spdlog::error("Vanilla gore: installing the hooks failed");spawn=nullptr;return false;}
        installed=true;spdlog::info("Vanilla gore: dismember sites and the gore burst ready");return true;
    }
    void enable(bool value) noexcept {enabled.store(value&&installed,std::memory_order_release);}
    void burst(RE::Actor& actor,const RE::NiPoint3& point,const RE::NiPoint3& outward) noexcept {
        try {
            if(!spawn||!actor.parentCell)return;
            const float length=std::sqrt(outward.x*outward.x+outward.y*outward.y+outward.z*outward.z);
            if(!(length>1e-4f))return;
            // The effect's angles (radians): pitch from the outward direction's rise, heading round Z.
            const float rotation[3]{-std::asin(std::clamp(outward.z/length,-1.0f,1.0f)),0.0f,std::atan2(outward.x,outward.y)};
            const float position[3]{point.x,point.y,point.z};
            (void)spawn(actor.parentCell,1.0f,kBurstModel,rotation,position,1.0f,7,nullptr);
        }catch(...){spdlog::error("Vanilla gore: playing the gore burst failed");}
    }
}
