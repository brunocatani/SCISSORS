#include "ActorHits.h"
#include "Blood.h"
#include "DeathVoices.h"
#include "RagdollImpacts.h"
#include <F4SE/F4SE.h>
#include <REL/Relocation.h>
#include <RE/Bethesda/Actor.h>
#include <RE/Bethesda/Events.h>
#include <Windows.h>
#include <array>
#include <cstring>
#include <spdlog/spdlog.h>

namespace redux::actor_hits {
    namespace {
        // FO4VR 1.2.72 raw disassembly, checked 29 Oct and 2 Nov 2026: the hit
        // processing calls the handler at 140E54376 with (target, damage,
        // HitData) only when the damage is positive and HitData+0xC4 has
        // neither bit 15 nor bit 16 (bash, timed bash).
        constexpr std::uintptr_t kHitSite=0xE54376,kHandler=0xDF56F0;
        using Handler=void(*)(RE::Actor*,float,RE::HitData*);
        Handler handler{};
        bool ready{};
        // A damage mod's token number for a hit armor fully held, sent so the engine still plays its impact (Flying_BRICKS
        // uses 0.001): the strike left no wound.
        constexpr float kWoundlessDamage=0.01f;
        void hook(RE::Actor* target,float damage,RE::HitData* data) noexcept {
            if(target&&data)death_voices::before(target,damage,*data);
            LARGE_INTEGER start{},end{};QueryPerformanceCounter(&start);
            handler(target,damage,data);
            QueryPerformanceCounter(&end);
            death_voices::after(target);
            if(damage>=kWoundlessDamage)blood::onHit(target,data,end.QuadPart-start.QuadPart);
            if(target&&data)ragdoll_impacts::onHit(target,damage,*data);
        }
    }
    bool install() {
        if(ready)return true;
        const auto base=REL::Module::get().base();
        std::array<std::uint8_t,5> bytes{};std::memcpy(bytes.data(),reinterpret_cast<void*>(base+kHitSite),5);
        std::int32_t offset{};std::memcpy(&offset,bytes.data()+1,4);
        if(bytes[0]!=0xE8||base+kHitSite+5+offset!=base+kHandler) {
            spdlog::error("Actor hit call-site mismatch at RVA {:X}; blood effects and ragdoll impacts disabled",kHitSite);return false;
        }
        if(std::memcmp(reinterpret_cast<void*>(base+kHandler),"\x48\x8b\xc4\x4c\x89\x40\x18\x55",8)!=0) {
            spdlog::error("Actor hit handler preflight failed; blood effects and ragdoll impacts disabled");return false;
        }
        handler=reinterpret_cast<Handler>(base+kHandler);
        try {
            F4SE::GetTrampoline().write_call<5>(base+kHitSite,reinterpret_cast<std::uintptr_t>(&hook));
            FlushInstructionCache(GetCurrentProcess(),nullptr,0);
        }catch(...) {spdlog::error("Actor hit hook installation failed; blood effects and ragdoll impacts disabled");return false;}
        ready=true;spdlog::info("Actor hit hook ready: hit handler verified");return true;
    }
    bool installed() noexcept {return ready;}
}
