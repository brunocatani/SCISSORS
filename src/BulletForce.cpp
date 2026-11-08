#include "PCH.h"
#include "BulletForce.h"
#include "HookSites.h"
#include <Windows.h>

namespace scissors::bullet_force {
    namespace {
        constexpr std::uintptr_t kPush=0x105A780,kPushSite=0x105181C;
        // The push reads exactly these: the projectile's cell (0x14105A795) and record
        // (0x14105A842), and that record's force (0x14105A861). The record and ammunition
        // fields are also how the engine builds a projectile's hit (0x1410430C0).
        constexpr std::size_t kCell=0xB8,kRecord=0xE0,kAmmo=0x248,kRecordForce=0x100;
        using Push=void(*)(void* projectile,const float* impact,const float* direction,std::uint32_t body);
        Push original{};
        bool installed{};

        // Flying BRICKS' Weapons of Fate preset, its default: each vanilla round's caliber
        // (data/BallisticRegistry.json vanillaAmmo -> caliber -> trajectory impactForce).
        struct Row {const char* plugin;std::uint32_t local;float force;};
        constexpr std::array kRows{
            Row{"Fallout4.esm",0x01F276,16.0f},     // 10mm
            Row{"Fallout4.esm",0x245D6A,16.0f},     // 10mm, companion
            Row{"Fallout4.esm",0x01F278,16.0f},     // 5.56
            Row{"Fallout4.esm",0x01F66C,16.0f},     // 5mm
            Row{"Fallout4.esm",0x1943D0,16.0f},     // 5mm, non-playable
            Row{"Fallout4.esm",0x01F279,35.0f},     // .50
            Row{"Fallout4.esm",0x01F66A,23.0f},     // .45
            Row{"Fallout4.esm",0x245D6B,23.0f},     // .45, companion
            Row{"Fallout4.esm",0x01F66B,25.0f},     // .308
            Row{"Fallout4.esm",0x245D53,25.0f},     // .308, companion
            Row{"Fallout4.esm",0x01F673,10.0f},     // shotgun shell, each pellet
            Row{"Fallout4.esm",0x245D68,10.0f},     // shotgun shell, companion
            Row{"Fallout4.esm",0x04CE87,12.0f},     // .38
            Row{"Fallout4.esm",0x09221C,20.0f},     // .44
            Row{"DLCCoast.esm",0x02C8B1,25.0f},     // .45-70
            Row{"DLCCoast.esm",0x04D39C,25.0f},     // .45-70, companion
            Row{"DLCCoast.esm",0x054449,12.0f},     // .38, workshop teammate
            Row{"DLCNukaWorld.esm",0x037897,20.0f}, // 7.62
            Row{"DLCNukaWorld.esm",0x0496EB,20.0f}, // 7.62, companion
        };
        struct Entry {const void* ammo;float force;};
        std::array<Entry,kRows.size()> table{};
        std::size_t tableCount{};
        std::atomic<bool> bound{},enabled{};

        float caliberForce(const void* ammo) noexcept {
            if(!ammo||!enabled.load(std::memory_order_acquire))return 0.0f;
            for(std::size_t i=0;i<tableCount;++i)if(table[i].ammo==ammo)return table[i].force;
            return 0.0f;
        }
        void push(void* projectile,const float* impact,const float* direction,std::uint32_t body) {
            if(projectile) {
                const auto base=reinterpret_cast<std::uintptr_t>(projectile);
                const auto* record=*reinterpret_cast<const std::byte* const*>(base+kRecord);
                const float force=caliberForce(*reinterpret_cast<const void* const*>(base+kAmmo));
                if(force>0.0f&&record&&*reinterpret_cast<const float*>(record+kRecordForce)!=force) {
                    // Only the fields the push reads, on this thread's stack for this call.
                    alignas(16) std::array<std::byte,kRecordForce+sizeof(float)> standInRecord{};
                    alignas(16) std::array<std::byte,kAmmo> standIn{};
                    std::memcpy(standInRecord.data()+kRecordForce,&force,sizeof(force));
                    std::memcpy(standIn.data()+kCell,reinterpret_cast<const void*>(base+kCell),sizeof(void*));
                    const void* recordAddress=standInRecord.data();
                    std::memcpy(standIn.data()+kRecord,&recordAddress,sizeof(recordAddress));
                    original(standIn.data(),impact,direction,body);
                    return;
                }
            }
            original(projectile,impact,direction,body);
        }
        template<std::size_t N> bool bytesAt(std::uintptr_t address,const std::array<std::uint8_t,N>& expected) {
            return std::memcmp(reinterpret_cast<const void*>(address),expected.data(),N)==0;
        }
    }
    bool install() {
        if(installed)return true;
        const auto base=REL::Module::get().base();
        constexpr std::array<std::uint8_t,18> kPushPrologue{0x44,0x89,0x4C,0x24,0x20,0x41,0x54,0x41,0x55,0x41,0x57,0x48,0x81,0xEC,0xA0,0x00,0x00,0x00};
        const auto callee=hook_sites::callee(base+kPushSite,base+kPush,"Bullet force");
        // The body checks read the fields the stand-in projectile must carry.
        if(!hook_sites::callable(base+kPush,kPushPrologue)||
           !bytesAt(base+kPush+0x15,std::array<std::uint8_t,7>{0x48,0x8B,0x89,0xB8,0x00,0x00,0x00})||
           !bytesAt(base+kPush+0xC2,std::array<std::uint8_t,7>{0x49,0x8B,0x87,0xE0,0x00,0x00,0x00})||
           !bytesAt(base+kPush+0xE1,std::array<std::uint8_t,8>{0xF3,0x0F,0x10,0xB0,0x00,0x01,0x00,0x00})||
           !callee) {
            spdlog::error("Bullet force preflight failed; every round keeps its record's force");return false;
        }
        original=reinterpret_cast<Push>(callee);
        try {
            (void)F4SE::GetTrampoline().write_call<5>(base+kPushSite,reinterpret_cast<std::uintptr_t>(&push));
            FlushInstructionCache(GetCurrentProcess(),nullptr,0);
        }catch(...){spdlog::error("Bullet force hook installation failed");return false;}
        installed=true;spdlog::info("Bullet force ready: impact push call site verified");return true;
    }
    void bindAmmunition() {
        if(!installed||bound.load(std::memory_order_acquire))return;
        if(GetModuleHandleW(L"Flying_BRICKS.dll")) {
            spdlog::info("Bullet force: Flying BRICKS is loaded and sets each caliber's force itself; SCISSORS leaves rounds alone");return;
        }
        try {
            auto* data=RE::TESDataHandler::GetSingleton();
            for(const auto& row:kRows) {
                const auto* ammo=data&&data->LookupModByName(row.plugin)?data->LookupForm<RE::TESAmmo>(row.local,row.plugin):nullptr;
                if(ammo)table[tableCount++]={ammo,row.force};
            }
        }catch(...){tableCount=0;spdlog::error("Bullet force: ammunition lookup failed; every round keeps its record's force");return;}
        bound.store(true,std::memory_order_release);
        spdlog::info("Bullet force: {} of {} vanilla rounds push with their caliber's force",tableCount,kRows.size());
    }
    void enable(bool value) noexcept {enabled.store(value&&installed&&bound.load(std::memory_order_acquire),std::memory_order_release);}
    float effectiveForce(const RE::TESAmmo* ammo,const RE::BGSProjectile* record) noexcept {
        const float force=caliberForce(ammo);
        return force>0.0f?force:record?record->data.force:-1.0f;
    }
}
