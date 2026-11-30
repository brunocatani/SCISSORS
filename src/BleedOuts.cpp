#include "BleedOuts.h"
#include "Provider.h"
#include "DeathVoices.h"
#include "HookSites.h"
#include <RE/Fallout.h>
#include <spdlog/spdlog.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <mutex>

namespace scissors::bleed_outs {
    namespace {
        // FO4VR 1.2.72 raw disassembly: the actor value modifier call that
        // DoDamage (140DCA920) makes for every hit's health, (actor, modifier,
        // value, delta, attacker); modifier 2 is damage, and the change it
        // makes kills at zero health. The test targets read its other callers
        // the same way.
        constexpr std::uintptr_t kModifyValue=0xE481E0;
        constexpr std::array<std::uint8_t,10> kModifyPrologue{0x48,0x89,0x5C,0x24,0x08,0x48,0x89,0x6C,0x24,0x10};
        constexpr std::int32_t kDamageModifier=2;
        using ModifyValue=void(*)(RE::Actor*,std::int32_t,const RE::ActorValueInfo*,float,RE::Actor*);
        ModifyValue modifyValue{};

        // Seconds from the cut to death at his health then: legs (body-part
        // types 10 to 15) carry the big artery.
        constexpr float kLegSecondsMin=8.0f,kLegSecondsMax=14.0f,kArmSecondsMin=12.0f,kArmSecondsMax=20.0f;
        // How often the drain is applied (s), so the engine's value change runs a few times a second, not every frame.
        constexpr float kTick=0.25f;
        constexpr std::uint64_t kGraceMs=1500; // the sever's own hit settles first

        struct Bleed {RE::ObjectRefHandle handle{};std::uint32_t form{};float perSecond{},owed{};std::uint64_t since{};bool used{};};
        std::mutex lock;
        std::array<Bleed,16> bleeds{};
        std::uint32_t random=0x2545F491u;
        float between(float low,float high) {
            random^=random<<13;random^=random>>17;random^=random<<5;
            return low+(high-low)*(static_cast<float>(random&0xFFFF)/65535.0f);
        }
        float timer{};
    }

    bool install() {
        const auto entry=REL::Module::get().base()+kModifyValue;
        if(!hook_sites::callable(entry,kModifyPrologue)) {spdlog::error("Bleeding out: damage function preflight failed; a severed limb does not bleed");return false;}
        modifyValue=reinterpret_cast<ModifyValue>(entry);return true;
    }

    void severed(RE::Actor* target,std::uint32_t limb) noexcept {
        if(!modifyValue||!target||target->IsDead(false))return;
        const auto* health=RE::ActorValue::GetSingleton()?RE::ActorValue::GetSingleton()->health:nullptr;
        if(!health)return;
        const float left=target->GetActorValue(*health);
        if(!(left>0.0f))return;
        const bool leg=limb>=10&&limb<=15;
        std::scoped_lock guard(lock);
        const float seconds=leg?between(kLegSecondsMin,kLegSecondsMax):between(kArmSecondsMin,kArmSecondsMax);
        const auto form=target->GetFormID();
        Bleed* slot=nullptr;
        for(auto& b:bleeds)if(b.used&&b.form==form){slot=&b;break;}
        if(!slot)for(auto& b:bleeds)if(!b.used){slot=&b;*slot={target->GetHandle(),form,0.0f,0.0f,GetTickCount64(),true};break;}
        if(!slot){spdlog::warn("Bleeding out: {} NPCs already bleed; {:08X} does not",bleeds.size(),form);return;}
        slot->perSecond+=left/seconds; // a second wound adds its own bleed
        spdlog::info("Bleeding out: actor={:08X} limb={} health={:.1f} dies in about {:.1f} s",form,limb,left,left/slot->perSecond);
        provider::bleedingStarted(form,static_cast<std::int32_t>(limb),left/slot->perSecond);
    }

    void clear() noexcept {
        std::scoped_lock guard(lock);
        for(const auto& b:bleeds)if(b.used)provider::bleedingEnded(b.form,false);
        bleeds={};
    }

    void update(Services& api,const rock::api::core::Snapshot& frame) noexcept {
        if(!modifyValue||frame.menuBlocking||api.settings.invincibleNpcs)return;
        const float delta=std::isfinite(frame.deltaSeconds)?std::clamp(frame.deltaSeconds,0.0f,0.1f):0.0f;
        if((timer+=delta)<kTick)return;
        const float step=timer;timer=0.0f;
        const auto* health=RE::ActorValue::GetSingleton()?RE::ActorValue::GetSingleton()->health:nullptr;
        auto* player=RE::PlayerCharacter::GetSingleton();
        if(!health)return;
        // Copied out, so the engine's damage (which can kill, add a ragdoll and send events) runs without the lock.
        struct Due {RE::ObjectRefHandle handle{};std::uint32_t form{};float amount{};};
        std::array<Due,16> due{};std::size_t count=0;
        {
            std::scoped_lock guard(lock);
            const auto now=GetTickCount64();
            for(auto& b:bleeds) {
                if(!b.used||now-b.since<kGraceMs)continue;
                b.owed+=b.perSecond*step;
                due[count++]={b.handle,b.form,b.owed};b.owed=0.0f;
            }
        }
        for(std::size_t i=0;i<count;++i) {
            auto object=due[i].handle.get();
            auto* actor=object?object->As<RE::Actor>():nullptr;
            const bool gone=!actor||actor->GetFormID()!=due[i].form||actor->IsDeleted()||actor->IsDead(false);
            if(!gone) {
                const float left=actor->GetActorValue(*health);
                // The bleed takes his last health: his death is heard as a loud one.
                if(due[i].amount>=left)death_voices::bledOut(actor);
                modifyValue(actor,kDamageModifier,health,-due[i].amount,player);
                const bool dead=actor->IsDead(false);
                if(!dead&&actor->GetActorValue(*health)>0.0f)continue;
                // An essential or protected NPC goes down instead of dying: the bleed has done what it can.
                spdlog::info("Bleeding out: actor={:08X} {}",due[i].form,dead?"bled to death":"bled out but cannot die");
            }
            provider::bleedingEnded(due[i].form,actor&&actor->GetFormID()==due[i].form&&actor->IsDead(false));
            std::scoped_lock guard(lock);
            for(auto& b:bleeds)if(b.used&&b.form==due[i].form)b={};
        }
    }
}
