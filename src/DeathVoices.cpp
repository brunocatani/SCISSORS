#include "DeathVoices.h"
#include "HookSites.h"
#include <F4SE/F4SE.h>
#include <REL/Relocation.h>
#include <RE/Bethesda/Actor.h>
#include <RE/Bethesda/ActorValueInfo.h>
#include <RE/Bethesda/BSTEvent.h>
#include <RE/Bethesda/Events.h>
#include <RE/Bethesda/TESDataHandler.h>
#include <RE/NetImmerse/NiCollisionObject.h>
#include <Windows.h>
#include <array>
#include <cstring>
#include <mutex>
#include <spdlog/spdlog.h>

namespace scissors::death_voices {
    namespace {
        constexpr char kPatch[]="SCISSORS_BrutalDeath.esp";
        constexpr std::uint32_t kValueLocal=0x800; // SCISSORS_DeathVoice
        constexpr const char* kVoices[]{"undecided","silent","quiet","loud"};
        // A blow this far past what he had left ends him before he can make a
        // sound, wherever it lands: at least twice his remaining health and at
        // least his whole health bar.
        constexpr float kOverkillOfRemaining=2.0f;

        const RE::ActorValueInfo* value{};  // the patch's, null without it
        const RE::ActorValueInfo* health{};

        // Verdicts of recent deaths and NPCs who lost a limb, by form ID: the
        // hit thread and the dismemberment write, the Update thread reads.
        // Entries age out; a death fall asks within a second or two.
        struct Entry {std::uint32_t form{};Voice voice{};std::uint64_t tick{};};
        constexpr std::uint64_t kVerdictMs=10000,kMaimedMs=600000;
        std::mutex tableLock;
        std::array<Entry,32> verdicts{};std::size_t nextVerdict{};
        std::array<Entry,32> maimedList{};std::size_t nextMaimed{};
        bool isMaimed(std::uint32_t form) noexcept {
            const auto now=GetTickCount64();
            std::scoped_lock lock(tableLock);
            for(const auto& e:maimedList)if(e.form==form&&now-e.tick<=kMaimedMs)return true;
            return false;
        }
        void record(std::uint32_t form,Voice voice) noexcept {
            std::scoped_lock lock(tableLock);
            verdicts[nextVerdict]={form,voice,GetTickCount64()};nextVerdict=(nextVerdict+1)%verdicts.size();
        }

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
        // patch did its job. Only a dead speaker's lines: one hit and still
        // standing carries a verdict while the hit is handled, and his barks
        // then (a grunt, a combat line) are no death lines. Lives for the
        // process; the source never outlives it.
        class LineLog final:public RE::BSTEventSink<TopicInfoEvent> {
        public:
            RE::BSEventNotifyControl ProcessEvent(const TopicInfoEvent& event,RE::BSTEventSource<TopicInfoEvent>*) override {
                if(event.type!=0||!value)return RE::BSEventNotifyControl::kContinue;
                auto* actor=event.speaker?event.speaker->As<RE::Actor>():nullptr;
                if(!actor)return RE::BSEventNotifyControl::kContinue;
                if(!actor->IsDead(false))return RE::BSEventNotifyControl::kContinue;
                const float voice=actor->GetActorValue(*value);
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

        // The struck bone: SCISSORS' own strikes put the limb's collision object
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

    }

    void bind() noexcept {
        value=nullptr;
        health=RE::ActorValue::GetSingleton()?RE::ActorValue::GetSingleton()->health:nullptr;
        if(!health){spdlog::error("Death voices: no Health value; killing blows go unjudged");return;}
        auto* data=RE::TESDataHandler::GetSingleton();
        if(!data||!data->LookupModByName(kPatch)) {spdlog::info("Death voices: {} not loaded; death lines stay as the voice mod picks them",kPatch);return;}
        value=data->LookupForm<RE::ActorValueInfo>(kValueLocal,kPatch);
        if(!value){spdlog::error("Death voices: {} has no SCISSORS_DeathVoice value; death lines stay as the voice mod picks them",kPatch);return;}
        static bool logging=false;
        if(!logging) {
            if(auto* source=lineSource()){source->RegisterSink(&lineLog);logging=true;}
            else spdlog::warn("Death voices: topic-info source preflight failed; the lines said go unlogged");
        }
        spdlog::info("Death voices: {} bound; killing blows choose silent, quiet or loud lines",kPatch);
    }

    Voice verdict(std::uint32_t form) noexcept {
        const auto now=GetTickCount64();
        std::scoped_lock lock(tableLock);
        for(const auto& e:verdicts)if(e.form==form&&now-e.tick<=kVerdictMs)return e.voice;
        return Voice::Undecided;
    }

    void maimed(std::uint32_t form) noexcept {
        std::scoped_lock lock(tableLock);
        for(auto& e:maimedList)if(e.form==form){e.tick=GetTickCount64();return;}
        maimedList[nextMaimed]={form,Voice::Loud,GetTickCount64()};nextMaimed=(nextMaimed+1)%maimedList.size();
    }

    void bledOut(RE::Actor* target) noexcept {
        if(!target||target->IsDead(false))return;
        if(value&&target->GetActorValue(*value)!=static_cast<float>(Voice::Loud))target->SetBaseActorValue(*value,static_cast<float>(Voice::Loud));
        record(target->GetFormID(),Voice::Loud);
        spdlog::info("Death voice: actor={:08X} bled out -> loud",target->GetFormID());
    }

    namespace {
        // FO4VR 1.2.72 raw disassembly: the hit queue at 140DB176D calls the
        // hit handling 140E526D0 (actor in RCX, HitData in RDX; R8 and R9 pass
        // through). The handling applies the damage (DoDamage 140DCA920, whose
        // ModActorValue kills) and every effect of the hit.
        constexpr std::uintptr_t kHitCall=0xDB176D,kHitHandling=0xE526D0;
        using HitHandling=void(*)(RE::Actor*,RE::HitData*,std::uintptr_t,std::uintptr_t);
        HitHandling hitHandling{};
        bool installed{};

        struct Verdict {Voice voice{};const char* bone{};float damage{},remaining{},whole{};bool given{},maimed{};};
        // A living NPC about to take a blow carries what that blow would say if it kills.
        Verdict judge(RE::Actor* target,const RE::HitData* data) noexcept {
            if(!health||!target||!data||target->IsDead(false)||data->healthDamage<=0.0f)return {};
            Verdict v{};
            v.bone=part(*data);v.damage=data->healthDamage;
            v.remaining=target->GetActorValue(*health);v.whole=target->GetPermanentActorValue(*health);
            v.voice=decide(v.bone,v.damage,v.remaining,v.whole);v.given=true;
            // A lost arm or leg screams, whatever finishes him (but a head shot or overkill).
            if(v.voice==Voice::Quiet&&isMaimed(target->GetFormID())){v.voice=Voice::Loud;v.maimed=true;}
            if(value&&target->GetActorValue(*value)!=static_cast<float>(v.voice))target->SetBaseActorValue(*value,static_cast<float>(v.voice));
            return v;
        }
        void settle(RE::Actor* target,const Verdict& v) noexcept {
            if(target->IsDead(false)) {
                record(target->GetFormID(),v.voice);
                spdlog::info("Death voice: actor={:08X} bone={} damage={:.1f} health={:.1f}/{:.1f}{} -> {}",target->GetFormID(),v.bone,v.damage,v.remaining,v.whole,
                    v.maimed?" maimed":"",kVoices[static_cast<std::size_t>(v.voice)]);
                return;
            }
            if(value)target->SetBaseActorValue(*value,0.0f); // survived: only a killing blow stays
        }
        void hit(RE::Actor* target,RE::HitData* data,std::uintptr_t r8,std::uintptr_t r9) noexcept {
            const auto verdict=judge(target,data);
            hitHandling(target,data,r8,r9);
            if(verdict.given)settle(target,verdict);
        }
    }

    bool install() {
        if(installed)return true;
        const auto base=REL::Module::get().base();
        const auto callee=hook_sites::callee(base+kHitCall,base+kHitHandling,"Death voices");
        if(!callee) {
            spdlog::error("Death voices: hit call-site mismatch at RVA {:X}; death lines stay as the voice mod picks them",kHitCall);return false;
        }
        // mov rax,rsp; mov [rax+10h],rdx; push rbp
        constexpr std::array<std::uint8_t,8> kHandlingPrologue{0x48,0x8B,0xC4,0x48,0x89,0x50,0x10,0x55};
        if(!hook_sites::callable(base+kHitHandling,kHandlingPrologue)) {
            spdlog::error("Death voices: hit handling preflight failed; death lines stay as the voice mod picks them");return false;
        }
        hitHandling=reinterpret_cast<HitHandling>(callee);
        try {
            F4SE::GetTrampoline().write_call<5>(base+kHitCall,reinterpret_cast<std::uintptr_t>(&hit));
            FlushInstructionCache(GetCurrentProcess(),nullptr,0);
        }catch(...) {spdlog::error("Death voices: hit hook installation failed; death lines stay as the voice mod picks them");return false;}
        installed=true;return true;
    }
    void clearSession() noexcept {std::scoped_lock lock(tableLock);verdicts={};maimedList={};nextVerdict=nextMaimed=0;}
}
