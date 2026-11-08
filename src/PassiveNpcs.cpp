#include "PassiveNpcs.h"
#include <RE/Bethesda/Actor.h>
#include <RE/Bethesda/ProcessLists.h>
#include <REL/Relocation.h>
#include <Windows.h>
#include <algorithm>
#include <cstring>
#include <spdlog/spdlog.h>

namespace scissors::passive_npcs {
    namespace {
        // Console command execute functions (FO4VR 1.2.72 command table, raw
        // disassembly 30 Oct 2026). Only the reference argument is read, and
        // only by StopCombatAlarmOnActor.
        using Execute=bool(*)(const void*,const char*,RE::TESObjectREFR*,RE::TESObjectREFR*,void*,void*,float*,std::uint32_t*);
        // ToggleCombatAI (tcai, 14372F870) flips the byte 14377E698 (1 = on),
        // which the combat controller's update test 14088FF30 reads.
        // ToggleDetection (tdetect, 14372DD90) flips ProcessLists+0x30 and, when
        // turning it off, clears the player's detection state.
        // StopCombatAlarmOnActor (1437214A0) stops the actor's combat and its
        // alarm through ProcessLists (140F86AE0).
        constexpr std::uintptr_t kToggleCombatAi=0x50B420,kToggleDetection=0x5089D0,kStopCombatAlarm=0x4DD5E0;
        constexpr std::uintptr_t kCombatAiOn=0x377E698;
        // Actor+0x328 is the combat controller, present only in combat (the
        // console's StopCombat 1404DD560 tests it the same way).
        constexpr std::uintptr_t kCombatController=0x328;
        // Turning detection off clears the player's detection through his
        // process (Actor+0x300), which it dereferences unchecked.
        constexpr std::uintptr_t kProcess=0x300;
        constexpr std::uint64_t kSweepMs=250,kReportMs=5000;
        Execute toggleCombatAi{},toggleDetection{},stopCombatAlarm{};
        const std::uint8_t* combatAiOn{};
        bool installed{},active{},tookCombatAi{},tookDetection{};
        std::uint64_t lastSweep{},lastReport{};
        std::uint32_t stoppedSinceReport{};
        template<class T> T field(const void* object,std::uintptr_t offset) {
            T value{};std::memcpy(&value,static_cast<const std::byte*>(object)+offset,sizeof(value));return value;
        }
        bool call(Execute execute,RE::TESObjectREFR* reference) {
            float result{};std::uint32_t offset{};
            return execute(nullptr,nullptr,reference,nullptr,nullptr,nullptr,&result,&offset);
        }
        bool detectionOn() {auto* processes=RE::ProcessLists::GetSingleton();return processes&&processes->runDetection;}
        template<std::size_t N> bool prefix(std::uintptr_t base,std::uintptr_t rva,const std::array<std::uint8_t,N>& expected) {
            return std::memcmp(reinterpret_cast<void*>(base+rva),expected.data(),N)==0;
        }
        void restore() {
            // Turning detection back on reads no process state.
            if(tookCombatAi&&!*combatAiOn)call(toggleCombatAi,nullptr);
            if(tookDetection&&!detectionOn())call(toggleDetection,nullptr);
            tookCombatAi=tookDetection=false;
        }
    }
    bool install() {
        if(installed)return true;
        const auto base=REL::Module::get().base();
        // The RIP displacements pin the combat AI byte and the ProcessLists singleton.
        if(!prefix(base,kToggleCombatAi,std::array<std::uint8_t,11>{0x48,0x83,0xec,0x28,0x80,0x3d,0x6d,0x32,0x27,0x03,0x00})||
           !prefix(base,kToggleDetection,std::array<std::uint8_t,15>{0x48,0x83,0xec,0x38,0x48,0x8b,0x0d,0x8d,0x7f,0x42,0x05,0x80,0x79,0x30,0x00})||
           !prefix(base,kStopCombatAlarm,std::array<std::uint8_t,12>{0x48,0x83,0xec,0x38,0x49,0x8b,0xc0,0x4d,0x85,0xc0,0x74,0x61})) {
            spdlog::error("Passive NPCs preflight failed; bDebugPassiveNpcs unavailable");return false;
        }
        toggleCombatAi=reinterpret_cast<Execute>(base+kToggleCombatAi);toggleDetection=reinterpret_cast<Execute>(base+kToggleDetection);
        stopCombatAlarm=reinterpret_cast<Execute>(base+kStopCombatAlarm);combatAiOn=reinterpret_cast<const std::uint8_t*>(base+kCombatAiOn);
        installed=true;return true;
    }
    void update(bool enabled) noexcept {
        try {
            const bool next=enabled&&installed;
            if(next!=active) {
                active=next;
                if(!active){restore();spdlog::info("Passive NPCs off: detection and combat AI restored");return;}
                spdlog::info("Passive NPCs on: AI detection and combat AI off, combat stopped on every NPC");
            }
            if(!active)return;
            // The console toggles flip a state, so each is called only when the
            // state is on; one the user turned off by hand stays theirs.
            if(*combatAiOn){call(toggleCombatAi,nullptr);tookCombatAi=true;}
            auto* processes=RE::ProcessLists::GetSingleton();auto* player=RE::PlayerCharacter::GetSingleton();
            if(!processes||!player||!field<void*>(player,kProcess))return;
            if(processes->runDetection){call(toggleDetection,nullptr);tookDetection=true;}
            const auto now=GetTickCount64();
            if(now-lastSweep<kSweepMs)return;
            lastSweep=now;
            const auto& handles=processes->highActorHandles;const auto limit=(std::min)(handles.size(),256u);
            for(decltype(handles.size()) i=0;i<limit;++i) {
                auto actor=handles[i].get();
                if(!actor||actor.get()==player||actor->IsDeleted())continue;
                if(!field<void*>(actor.get(),kCombatController))continue;
                call(stopCombatAlarm,actor.get());++stoppedSinceReport;
            }
            if(stoppedSinceReport&&now-lastReport>=kReportMs) {
                spdlog::info("Passive NPCs: stopped combat {} time(s) in the last {} s",stoppedSinceReport,(now-lastReport)/1000);
                stoppedSinceReport=0;lastReport=now;
            }
        }catch(...){spdlog::error("Passive NPCs update failed");}
    }
}
