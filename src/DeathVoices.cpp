#include "DeathVoices.h"
#include <REL/Relocation.h>
#include <RE/Bethesda/Actor.h>
#include <RE/Bethesda/ActorValueInfo.h>
#include <RE/Bethesda/BSTEvent.h>
#include <RE/Bethesda/Events.h>
#include <RE/Bethesda/TESDataHandler.h>
#include <RE/NetImmerse/NiCollisionObject.h>
#include <cstring>
#include <spdlog/spdlog.h>

namespace redux::death_voices {
    namespace {
        constexpr char kPatch[]="SCISSORS_Redux_BrutalDeath.esp";
        constexpr std::uint32_t kValueLocal=0x800; // SCISSORS_DeathVoice
        enum class Voice : std::uint8_t {Undecided=0,Silent=1,Quiet=2,Loud=3};
        constexpr const char* kVoices[]{"undecided","silent","quiet","loud"};
        // A blow this far past what he had left ends him before he can make a
        // sound, wherever it lands: at least twice his remaining health and at
        // least his whole health bar.
        constexpr float kOverkillOfRemaining=2.0f;

        const RE::ActorValueInfo* value{};
        const RE::ActorValueInfo* health{};

        // The engine's topic-info event (FO4VR 1.2.72 raw disassembly): the
        // sender at 14041FCB0 builds it on the stack from the speaker handle,
        // the info's form ID (info+0x14) and begin (0) or end (1); the Papyrus
        // fragment handler registers and unregisters its sink through the
        // source getter at 14042C690, which returns the source at 145A3A1F0.
        struct TopicInfoEvent {
            RE::NiPointer<RE::TESObjectREFR> speaker; // 00
            void* voice;                              // 08
            std::uint32_t info;                       // 10
            std::uint32_t type;                       // 14
            std::uint16_t flags;                      // 18
        };
        static_assert(offsetof(TopicInfoEvent,info)==0x10&&offsetof(TopicInfoEvent,type)==0x14);
        constexpr std::uintptr_t kSourceGetter=0x42C690,kSourceGuard=0x5A3A248,kSource=0x5A3A1F0;

        // Logs which line a dying NPC actually says, so a test can tell the
        // patch did its job. Lives for the process; the source never outlives it.
        class LineLog final:public RE::BSTEventSink<TopicInfoEvent> {
        public:
            RE::BSEventNotifyControl ProcessEvent(const TopicInfoEvent& event,RE::BSTEventSource<TopicInfoEvent>*) override {
                if(event.type!=0||!value)return RE::BSEventNotifyControl::kContinue;
                auto* actor=event.speaker?event.speaker->As<RE::Actor>():nullptr;
                if(!actor)return RE::BSEventNotifyControl::kContinue;
                const float voice=actor->GetActorValue(*value);
                if(voice==0.0f&&!actor->IsDead(false))return RE::BSEventNotifyControl::kContinue;
                const auto index=static_cast<std::size_t>(voice);
                spdlog::info("Death voice line: actor={:08X} line={:08X} value={}",actor->GetFormID(),event.info,index<4?kVoices[index]:"?");
                return RE::BSEventNotifyControl::kContinue;
            }
        };
        LineLog lineLog;

        RE::BSTEventSource<TopicInfoEvent>* lineSource() noexcept {
            const auto base=REL::Module::get().base();
            const auto* code=reinterpret_cast<const std::uint8_t*>(base+kSourceGetter);
            // sub rsp,28h; mov eax,[guard] ... lea rax,[source]; add rsp,28h; ret
            if(std::memcmp(code,"\x48\x83\xEC\x28\x8B\x05",6)!=0||std::memcmp(code+0x87,"\x48\x8D\x05",3)!=0)return nullptr;
            std::int32_t guard{},source{};std::memcpy(&guard,code+6,4);std::memcpy(&source,code+0x8A,4);
            if(base+kSourceGetter+10+guard!=base+kSourceGuard||base+kSourceGetter+0x8E+source!=base+kSource)return nullptr;
            return reinterpret_cast<RE::BSTEventSource<TopicInfoEvent>*(*)()>(base+kSourceGetter)();
        }

        // The struck bone: Redux's own strikes put the limb's collision object
        // into the hit (native_melee), the engine's shots their body's.
        const char* part(const RE::HitData& data) noexcept {
            RE::NiCollisionObject* collision{};
            static_assert(sizeof(data.impactData.colObj)==sizeof(collision));
            std::memcpy(&collision,&data.impactData.colObj,sizeof(collision));
            const auto* node=collision?collision->sceneObject:nullptr;
            const char* name=node?node->name.c_str():nullptr;
            return name&&*name?name:"none";
        }
        Voice decide(const char* bone,float damage,float remaining,float whole) noexcept {
            if(damage>=kOverkillOfRemaining*remaining&&damage>=whole)return Voice::Silent;
            if(_stricmp(bone,"Head")==0)return Voice::Silent;
            if(_stricmp(bone,"Neck")==0||_stricmp(bone,"Chest")==0||_stricmp(bone,"SPINE2")==0)return Voice::Quiet;
            return Voice::Loud;
        }

        // The blow in flight on this hit thread, from before to after.
        struct Pending {RE::Actor* target{};Voice voice{};const char* bone{};float damage{},remaining{},whole{};};
        thread_local Pending pending{};
    }

    void bind() noexcept {
        value=nullptr;
        auto* data=RE::TESDataHandler::GetSingleton();
        if(!data||!data->LookupModByName(kPatch)) {spdlog::info("Death voices: {} not loaded; death lines stay as the voice mod picks them",kPatch);return;}
        value=data->LookupForm<RE::ActorValueInfo>(kValueLocal,kPatch);
        health=RE::ActorValue::GetSingleton()?RE::ActorValue::GetSingleton()->health:nullptr;
        if(!value||!health){value=nullptr;spdlog::error("Death voices: {} has no SCISSORS_DeathVoice value; death lines stay as the voice mod picks them",kPatch);return;}
        static bool logging=false;
        if(!logging) {
            if(auto* source=lineSource()){source->RegisterSink(&lineLog);logging=true;}
            else spdlog::warn("Death voices: topic-info source preflight failed; the lines said go unlogged");
        }
        spdlog::info("Death voices: {} bound; killing blows choose silent, quiet or loud lines",kPatch);
    }

    void before(RE::Actor* target,float damage,const RE::HitData& data) noexcept {
        pending={};
        if(!value||!target||target->IsDead(false))return;
        const float remaining=target->GetActorValue(*health),whole=target->GetPermanentActorValue(*health);
        const char* bone=part(data);
        const auto voice=decide(bone,damage,remaining,whole);
        pending={target,voice,bone,damage,remaining,whole};
        if(target->GetActorValue(*value)!=static_cast<float>(voice))target->SetBaseActorValue(*value,static_cast<float>(voice));
    }

    void after(RE::Actor* target) noexcept {
        if(!value||!target||pending.target!=target)return;
        const auto blow=pending;pending={};
        if(target->IsDead(false)||target->GetActorValue(*health)<=0.0f) {
            spdlog::info("Death voice: actor={:08X} bone={} damage={:.1f} health={:.1f}/{:.1f} -> {}",target->GetFormID(),blow.bone,blow.damage,blow.remaining,blow.whole,
                kVoices[static_cast<std::size_t>(blow.voice)]);
            return;
        }
        target->SetBaseActorValue(*value,0.0f);
    }
}
