#include "TestTargets.h"
#include <RE/Bethesda/Actor.h>
#include <Windows.h>
#include <array>
#include <atomic>
#include <cstring>
#include <spdlog/spdlog.h>

namespace redux::test_targets {
    namespace {
        std::atomic<bool> enabled{};
        bool installed{};
        // Callees of the actor hit processing 140E526D0 (FO4VR 1.2.72, raw
        // disassembly 29 Oct 2026). Its blood handler runs only while the hit
        // carries health damage (HitData+0x90 > 0), so the hit keeps its damage
        // and these calls drop the effects instead.
        using DoDamage=std::uint64_t(*)(RE::Actor*,float,RE::Actor*);       // health: ModActorValue damage, returns IsDead
        using LimbDamage=void(*)(RE::Actor*,std::int32_t,void*,float,RE::Actor*); // damage modifier on a limb condition
        using Stagger=void(*)(RE::Actor*,std::int32_t,void*,const float*);   // stagger magnitude + stagger action
        using Controller=void*(*)(RE::Actor*);                               // character controller for the hit push
        DoDamage doDamage{};LimbDamage limbDamage{};Stagger stagger{};Controller controller{};
        bool target(RE::Actor* actor) noexcept {
            return enabled.load(std::memory_order_acquire)&&actor&&actor!=RE::PlayerCharacter::GetSingleton();
        }
        std::uint64_t noDamage(RE::Actor* actor,float damage,RE::Actor* attacker) noexcept {
            // Zero damage still returns the native dead/alive answer.
            return doDamage(actor,target(actor)?0.0f:damage,attacker);
        }
        void noLimbDamage(RE::Actor* actor,std::int32_t modifier,void* value,float delta,RE::Actor* attacker) noexcept {
            if(!target(actor))limbDamage(actor,modifier,value,delta,attacker);
        }
        void noStagger(RE::Actor* actor,std::int32_t magnitude,void* action,const float* hit) noexcept {
            if(!target(actor))stagger(actor,magnitude,action,hit);
        }
        // No controller: 140E526D0 skips the hit push (TEST RAX,RAX; JZ).
        void* noPush(RE::Actor* actor) noexcept {return target(actor)?nullptr:controller(actor);}
        constexpr std::uintptr_t kDoDamage=0xDCA920,kLimbDamage=0xE481E0,kStagger=0xDF7730,kController=0xDC42E0;
    }
    bool install() {
        if(installed)return true;
        const auto base=REL::Module::get().base();
        struct Site {std::uintptr_t rva,target,hook;};
        const std::array sites{
            Site{0xE52993,kDoDamage,reinterpret_cast<std::uintptr_t>(&noDamage)},
            Site{0xE52EBB,kLimbDamage,reinterpret_cast<std::uintptr_t>(&noLimbDamage)},
            Site{0xE531C1,kLimbDamage,reinterpret_cast<std::uintptr_t>(&noLimbDamage)},
            Site{0xE535E1,kStagger,reinterpret_cast<std::uintptr_t>(&noStagger)},
            Site{0xE53980,kStagger,reinterpret_cast<std::uintptr_t>(&noStagger)},
            Site{0xE53C62,kController,reinterpret_cast<std::uintptr_t>(&noPush)},
        };
        for(const auto& site:sites) {
            std::array<std::uint8_t,5> bytes{};std::memcpy(bytes.data(),reinterpret_cast<void*>(base+site.rva),5);
            std::int32_t offset{};std::memcpy(&offset,bytes.data()+1,4);
            if(bytes[0]!=0xE8||base+site.rva+5+offset!=base+site.target) {
                spdlog::error("Test targets call-site mismatch at RVA {:X}; bDebugInvincibleNpcs unavailable",site.rva);return false;
            }
        }
        // The push skip relies on the null test right after the controller call.
        if(std::memcmp(reinterpret_cast<void*>(base+0xE53C67),"\x48\x85\xc0\x74",4)!=0) {
            spdlog::error("Test targets push preflight failed; bDebugInvincibleNpcs unavailable");return false;
        }
        doDamage=reinterpret_cast<DoDamage>(base+kDoDamage);limbDamage=reinterpret_cast<LimbDamage>(base+kLimbDamage);
        stagger=reinterpret_cast<Stagger>(base+kStagger);controller=reinterpret_cast<Controller>(base+kController);
        std::size_t patched=0;std::array<std::array<std::uint8_t,5>,sites.size()> before{};
        try {
            for(const auto& site:sites) {
                std::memcpy(before[patched].data(),reinterpret_cast<void*>(base+site.rva),5);
                F4SE::GetTrampoline().write_call<5>(base+site.rva,site.hook);++patched;
            }
            FlushInstructionCache(GetCurrentProcess(),nullptr,0);
        }catch(...) {
            for(std::size_t i=0;i<patched;++i)REL::safe_write(base+sites[i].rva,before[i].data(),5);
            FlushInstructionCache(GetCurrentProcess(),nullptr,0);
            spdlog::error("Test targets hook installation failed; original call sites restored");return false;
        }
        installed=true;spdlog::info("Test targets ready: damage, limb damage, stagger and push calls of the hit processing verified");return true;
    }
    void enable(bool value) noexcept {
        const bool next=value&&installed;
        if(enabled.exchange(next,std::memory_order_acq_rel)!=next)
            try{spdlog::info("Invincible NPCs {}",next?"on: hits deal no damage, stagger or push":"off");}catch(...){}
    }
}
