#include "ActorHits.h"
#include "Blood.h"
#include "Decals.h"
#include "HookSites.h"
#include "Profile.h"
#include "Provider.h"
#include "RagdollImpacts.h"
#include <F4SE/F4SE.h>
#include <REL/Relocation.h>
#include <RE/Bethesda/Actor.h>
#include <RE/Bethesda/Events.h>
#include <Windows.h>
#include <array>
#include <cstring>
#include <spdlog/spdlog.h>

namespace scissors::actor_hits {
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
        // uses 0.001): the strike left no wound. A mod that binds the Hits interface says so in its note; this
        // reads the token of one that does not.
        constexpr float kWoundlessDamage=0.01f;
        void hook(RE::Actor* target,float damage,RE::HitData* data) noexcept {
            // One pose for the whole hit: the vanilla handler's face share and
            // the wound cross the same skin in one call chain, and each posed
            // every mesh for itself (about 2 ms and 1.2 ms a head hit).
            const decals::SkinSession posedOnce;
            LARGE_INTEGER start{},end{};QueryPerformanceCounter(&start);
            {const profile::Scope vanilla{profile::Section::HitVanilla};handler(target,damage,data);}
            QueryPerformanceCounter(&end);
            // A damage mod may have said what this hit really was (the Hits interface): a round the
            // armor held leaves no wound, and a hit whose number was raised to kill is sized by its own force.
            provider::HitNote note{};
            const bool noted=target&&data&&provider::takeHitNote(target->GetFormID(),{data->impactData.location.x,data->impactData.location.y,data->impactData.location.z},note);
            const bool sized=noted&&note.hasEffectDamage;
            if(damage>=kWoundlessDamage&&!(noted&&note.noWound)) {
                const profile::Scope wound{profile::Section::HitWound};blood::onHit(target,data,end.QuadPart-start.QuadPart,sized?note.effectDamage:-1.0f);
            }
            if(target&&data)ragdoll_impacts::onHit(target,sized?note.effectDamage:damage,*data);
        }
    }
    bool install() {
        if(ready)return true;
        const auto base=REL::Module::get().base();
        const auto callee=hook_sites::callee(base+kHitSite,base+kHandler,"Actor hits");
        if(!callee) {
            spdlog::error("Actor hit call-site mismatch at RVA {:X}; blood effects and ragdoll impacts disabled",kHitSite);return false;
        }
        constexpr std::array<std::uint8_t,8> kHandlerPrologue{0x48,0x8b,0xc4,0x4c,0x89,0x40,0x18,0x55};
        if(!hook_sites::callable(base+kHandler,kHandlerPrologue)) {
            spdlog::error("Actor hit handler preflight failed; blood effects and ragdoll impacts disabled");return false;
        }
        handler=reinterpret_cast<Handler>(callee);
        try {
            F4SE::GetTrampoline().write_call<5>(base+kHitSite,reinterpret_cast<std::uintptr_t>(&hook));
            FlushInstructionCache(GetCurrentProcess(),nullptr,0);
        }catch(...) {spdlog::error("Actor hit hook installation failed; blood effects and ragdoll impacts disabled");return false;}
        ready=true;spdlog::info("Actor hit hook ready: hit handler verified");return true;
    }
    bool installed() noexcept {return ready;}
}
