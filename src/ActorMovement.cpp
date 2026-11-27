#include "ActorMovement.h"
#include "HookSites.h"
#include <RE/Fallout.h>
#include <REL/Relocation.h>
#include <spdlog/spdlog.h>
#include <string_view>

namespace scissors::movement {
    namespace {
        using namespace std::string_view_literals;
        // FO4VR 1.2.72 (ghidra_fo4vr, raw disassembly); the prologue is
        // checked at load. ObjectReference.PushActorAway -> AIProcess push:
        // process, actor, source point, force; queues the native knockdown task.
        constexpr std::uintptr_t kPush=0xEC82A0;
        constexpr std::string_view kPushPrologue="\x48\x83\xec\x38\x48\x83\x79\x08\x00"sv;
        using Push=void(*)(RE::AIProcess*,RE::Actor*,const RE::NiPoint3*,float);
        Push pushActor{};
    }

    bool install() {
        if(pushActor)return true;
        const auto base=REL::Module::get().base();
        // A function SCISSORS calls: its prologue, or another plugin's detour at the entry.
        if(!hook_sites::callable(base+kPush,{reinterpret_cast<const std::uint8_t*>(kPushPrologue.data()),kPushPrologue.size()})) {
            spdlog::error("NPC knockdown preflight failed at push actor away (0x{:X}); held NPCs are never knocked down",kPush);return false;
        }
        pushActor=reinterpret_cast<Push>(base+kPush);
        spdlog::info("NPC knockdown ready: push function verified");return true;
    }
    bool installed() noexcept {return pushActor!=nullptr;}

    bool knockDown(RE::Actor* actor,const RE::NiPoint3& from,float force) noexcept {
        auto* process=pushActor&&actor?actor->currentProcess:nullptr;
        if(!process)return false;
        pushActor(process,actor,&from,force);return true;
    }
}
