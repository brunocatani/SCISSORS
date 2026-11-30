#include "PCH.h"
#include "Provider.h"
#include "Dismemberments.h"
#include "BleedOuts.h"
#include "Blood.h"
#include "DeathVoices.h"
#include "HookSites.h"
#include <RE/Bethesda/Actor.h>
#include <RE/Bethesda/BSPointerHandle.h>
#include <Windows.h>
#include <array>
#include <cstring>

namespace scissors::dismemberments {
    namespace {
        // 140E1AA80 (ctx: +0x08 the actor; R13 the BGSBodyPart, +0x115 its
        // type) builds the job at RSP+0x40 (RBP = RSP+0x100) and queues it at
        // 140E1B267. The job's actor handle is +0x40 and its part type +0x8C,
        // read back by the queue itself (140293EB0: a type above 15 is dropped
        // unless +0x9D is set) and written the same way by 140DEE180's jobs.
        constexpr std::uintptr_t kSite=0xE1B267,kQueue=0x293EB0;
        struct Expected {std::uintptr_t rva;std::array<std::uint8_t,8> bytes;std::size_t size;};
        constexpr std::array kLayout{
            Expected{0xE1B0A4,{0x41,0x0F,0xB6,0x85,0x15,0x01,0x00,0x00},8}, // MOVZX EAX,byte [R13+0x115]
            Expected{0xE1B0BD,{0x89,0x45,0xCC},3},                          // MOV [RBP-0x34],EAX: job +0x8C
            Expected{0xE1B14F,{0x89,0x45,0x80},3},                          // MOV [RBP-0x80],EAX: job +0x40
            Expected{0xE1B262,{0x48,0x8D,0x54,0x24,0x40},5},                // LEA RDX,[RSP+0x40]
        };
        constexpr std::size_t kHandle=0x40,kPart=0x8C,kKeep=0x9D;
        constexpr std::int32_t kLastKept=15;
        using Queue=void(*)(void* manager,const std::byte* job);
        Queue queueCallee{};
        bool installed{};

        // BGSBodyPartDefs::LIMB_ENUM: arms 6 to 9, legs 10 to 15.
        constexpr bool armOrLeg(std::uint32_t part) {return part>=6&&part<=15;}

        void queue(void* manager,const std::byte* job) {
            queueCallee(manager,job);
            try {
                std::int32_t part{};std::memcpy(&part,job+kPart,sizeof(part));
                if(part<0||(part>kLastKept&&job[kKeep]==std::byte{0}))return; // the queue dropped it
                // The engine's own handle in the job, read in place.
                static_assert(sizeof(RE::ObjectRefHandle)==sizeof(std::uint32_t));
                const auto reference=reinterpret_cast<const RE::ObjectRefHandle*>(job+kHandle)->get();
                auto* actor=reference?reference->As<RE::Actor>():nullptr;
                if(!actor)return;
                const auto form=actor->GetFormID();const auto limb=static_cast<std::uint32_t>(part);
                blood::severed(form,limb);
                provider::severed(form,part,!actor->IsDead(false));
                if(armOrLeg(limb)&&!actor->IsDead(false)){death_voices::maimed(form);bleed_outs::severed(actor,limb);}
                spdlog::info("Dismembered: actor={:08X} part={}",form,limb);
            }catch(...){}
        }
    }

    bool install() {
        if(installed)return true;
        const auto base=REL::Module::get().base();
        for(const auto& e:kLayout)if(std::memcmp(reinterpret_cast<const void*>(base+e.rva),e.bytes.data(),e.size)!=0) {
            spdlog::error("Dismemberments: the part job's layout did not verify at {:X}; dismemberments get no stump or bleed",e.rva);return false;
        }
        const auto callee=hook_sites::callee(base+kSite,base+kQueue,"Dismemberments");
        if(!callee){spdlog::error("Dismemberments: the queue call did not verify; dismemberments get no stump or bleed");return false;}
        queueCallee=reinterpret_cast<Queue>(callee);
        try {
            F4SE::GetTrampoline().write_call<5>(base+kSite,reinterpret_cast<std::uintptr_t>(&queue));
            FlushInstructionCache(GetCurrentProcess(),nullptr,0);
        }catch(...){spdlog::error("Dismemberments: installing the hook failed");return false;}
        installed=true;spdlog::info("Dismemberments: the part queue call is hooked");return true;
    }
}
