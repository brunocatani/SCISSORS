#include "PCH.h"
#include "DeathForce.h"
#include "Configuration.h"
#include "HookSites.h"
#include <Windows.h>
#include <algorithm>
#include <atomic>
#include <cstring>

namespace scissors::death_force {
    namespace {
        constexpr std::uintptr_t kForce=0x64EBE0,kForceSite=0xE59D2B;
        // A blow this heavy keeps the engine's whole force.
        constexpr float kHeavyDamage=120.0f;
        using Force=float(*)(float damage,bool ranged);
        Force original{};
        bool installed{};
        std::atomic<bool> enabled{};

        float force(float damage,bool ranged) {
            const float engine=original(damage,ranged);
            if(!enabled.load(std::memory_order_acquire)||!(std::abs(damage)<kHeavyDamage))return engine;
            const float applied=engine*std::clamp(Configuration::instance().tuning(config::Number::DeathThrow),0.0f,1.0f);
            try{spdlog::info("Death force: blow={:.1f} {} engine={:.1f} applied={:.1f}",damage,ranged?"ranged":"close",engine,applied);}catch(...){}
            return applied;
        }
        template<std::size_t N> bool bytesAt(std::uintptr_t address,const std::array<std::uint8_t,N>& expected) {
            return std::memcmp(reinterpret_cast<const void*>(address),expected.data(),N)==0;
        }
    }
    bool install() {
        if(installed)return true;
        const auto base=REL::Module::get().base();
        // movaps xmm1,xmm0; test dl,dl; jz +22h; movss xmm4,[rip+..]
        constexpr std::array<std::uint8_t,11> kForcePrologue{0x0F,0x28,0xC8,0x84,0xD2,0x74,0x22,0xF3,0x0F,0x10,0x25};
        const auto callee=hook_sites::callee(base+kForceSite,base+kForce,"Death force");
        // The call's arguments: movzx edx,byte [rsp+110h] (ranged) ... movaps xmm0,xmm13 (damage).
        if(!hook_sites::callable(base+kForce,kForcePrologue)||
           !bytesAt(base+kForceSite-0x19,std::array<std::uint8_t,8>{0x0F,0xB6,0x94,0x24,0x10,0x01,0x00,0x00})||
           !bytesAt(base+kForceSite-0x4,std::array<std::uint8_t,4>{0x41,0x0F,0x28,0xC5})||
           !callee) {
            spdlog::error("Death force preflight failed; a killed body keeps the engine's whole throw");return false;
        }
        original=reinterpret_cast<Force>(callee);
        try {
            (void)F4SE::GetTrampoline().write_call<5>(base+kForceSite,reinterpret_cast<std::uintptr_t>(&force));
            FlushInstructionCache(GetCurrentProcess(),nullptr,0);
        }catch(...){spdlog::error("Death force hook installation failed");return false;}
        installed=true;spdlog::info("Death force ready: the throw's force call site verified");return true;
    }
    void enable(bool value) noexcept {enabled.store(value&&installed,std::memory_order_release);}
}
