#include "ThrownHits.h"
#include "Provider.h"
#include "HookSites.h"
#include "ActiveRagdoll.h"
#include "Blood.h"
#include "ThrownHitPolicy.h"
#include <F4SE/F4SE.h>
#include <REL/Relocation.h>
#include <RE/Bethesda/Actor.h>
#include <RE/Bethesda/Events.h>
#include <RE/Bethesda/TESBoundObjects.h>
#include <RE/Bethesda/TESForms.h>
#include <RE/NetImmerse/NiCollisionObject.h>
#include <Windows.h>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <spdlog/spdlog.h>

namespace scissors::thrown_hits {
    namespace {
        // FO4VR 1.2.72 raw disassembly. The record of one hurtful body:
        // 141E24560 writes it, 140E37500 and 141043740 read it. Game units; the
        // builder reads the point with MOVAPS, so a copy keeps the alignment.
        struct alignas(16) Report {
            float point[4]; // 00
            float normal[4]; // 10, its length is kGamePerMeter
            float velocity[4]; // 20
            void* collision; // 30, bhkNPCollisionObject
        };
        constexpr std::uintptr_t kHurtfulSites[]{0x1E4C263,0x1E54D33},kHurtful=0x1E240C0;
        constexpr std::uintptr_t kBuilderSite=0xE3775A,kBuilder=0x1043740;
        constexpr std::uintptr_t kResolve=0x1044720,kFlags=0x1045FE0,kReference=0x3F0890;
        constexpr std::uintptr_t kParts=0xDC06E0,kLimbDamage=0x64F080,kDifficulty=0xDDD8A0;
        constexpr std::uintptr_t kPlayerHandle=0x5B043EC; // The value 141043740 writes as a telekinesis hit's attacker.
        // hknpBody: +40 flags (2 dynamic, 4 keyframed), +88 collision object (141E07990).
        // The collision object's owner node at +10 (140E37533).
        constexpr std::ptrdiff_t kBodyFlags=0x40,kBodyCollision=0x88,kCollisionOwner=0x10;
        // hknpMotion: +26 the inverse mass as a float's high half (141E240C0).
        // The native mass reader 141E08B00 answers 0 for every body but the
        // first on its motion, which leaves a rifle's other hulls with no mass.
        constexpr std::ptrdiff_t kMotionInverseMass=0x26;

        using Hurtful=bool(*)(const std::byte*,const void*);
        using Builder=void(*)(RE::HitData*,RE::TESObjectREFR*,RE::Actor*,float,Report*);
        using Resolve=void(*)(RE::HitData*,char,void*,void*);
        using Flags=void(*)(RE::HitData*);
        using Reference=RE::TESObjectREFR*(*)(void*);
        using Parts=RE::BGSBodyPartData*(*)(RE::Actor*);
        using LimbDamage=float(*)(RE::Actor*,RE::BGSBodyPart*,float,void*);
        using Difficulty=float(*)(RE::Actor*,float);
        // Per call site: each reaches the engine's test or another plugin's detour.
        std::array<Hurtful,std::size(kHurtfulSites)> hurtfulOriginals{};Builder builder{};Resolve resolve{};Flags flags{};Reference reference{};
        Parts parts{};LimbDamage limbDamage{};Difficulty difficulty{};
        const std::uint32_t* playerHandle{};
        bool ready{};

        // A hit's stagger level: 140DF7730 starts the native stagger above 0.
        constexpr auto kSmallStagger=static_cast<RE::STAGGER_MAGNITUDE>(1);
        // A throw counts for this long; afterwards the object is the engine's again.
        constexpr std::uint64_t kThrowMs=5000;
        constexpr std::size_t kThrows=16,kStruck=4;
        struct Thrown {
            std::atomic<std::uint32_t> form{};
            std::atomic<std::uint64_t> until{};
            std::atomic<float> mass{}; // Havok kg, seen by the hurtful test before any report.
            std::array<std::uint32_t,kStruck> struck{}; // struckLock
        };
        std::array<Thrown,kThrows> thrown{};
        std::atomic<std::uint64_t> latest{}; // Rejects every body while nothing is in flight.
        std::array<std::atomic<std::uint32_t>,2> held{}; // Right, left.
        std::size_t nextThrow{}; // ROCK's frame thread.
        std::mutex struckLock;

        Thrown* find(std::uint32_t form,std::uint64_t now) noexcept {
            if(!form)return nullptr;
            for(auto& entry:thrown)
                if(entry.form.load(std::memory_order_acquire)==form&&now<entry.until.load(std::memory_order_acquire))return &entry;
            return nullptr;
        }
        std::uint32_t ownerForm(void* collision) noexcept {
            if(!collision)return 0;
            auto* node=*reinterpret_cast<void**>(static_cast<std::byte*>(collision)+kCollisionOwner);
            auto* owner=node?reference(node):nullptr;
            return owner?owner->GetFormID():0;
        }
        // The engine's mass test, or a body the player threw.
        bool hurtful(const bool native,const std::byte* body,const void* motion) noexcept {
            const auto now=GetTickCount64();
            if(now>=latest.load(std::memory_order_acquire))return native;
            const auto flagsNow=*reinterpret_cast<const std::uint32_t*>(body+kBodyFlags);
            if((flagsNow&6)!=2)return native;
            auto* collision=*reinterpret_cast<void* const*>(body+kBodyCollision);
            auto* entry=find(ownerForm(collision),now);
            if(!entry)return native;
            std::uint32_t bits{};std::memcpy(&bits,static_cast<const std::byte*>(motion)+kMotionInverseMass,sizeof(std::uint16_t));bits<<=16;
            float inverse{};std::memcpy(&inverse,&bits,sizeof(inverse));
            entry->mass.store(std::isfinite(inverse)&&inverse>0.0f?1.0f/inverse:0.0f,std::memory_order_release);
            return true;
        }
        template<std::size_t Site> bool hurtfulAt(const std::byte* body,const void* motion) noexcept {
            return hurtful(hurtfulOriginals[Site](body,motion),body,motion);
        }
        // One hit per actor per throw: the record repeats while the two touch.
        bool claim(Thrown& entry,std::uint32_t target) noexcept {
            std::scoped_lock lock(struckLock);
            for(auto& struck:entry.struck) {
                if(struck==target)return false;
                if(!struck){struck=target;return true;}
            }
            return false;
        }
        struct Item {
            thrown_policy::Kind kind{thrown_policy::Kind::Weight};
            RE::TESObjectWEAP* weapon{};
            RE::BSTSmartPointer<RE::TBO_InstanceData> instance{};
            float weaponDamage{};
        };
        Item describe(RE::TESObjectREFR& source) {
            Item item{};
            auto* object=source.GetObjectReference();
            item.weapon=object?object->As<RE::TESObjectWEAP>():nullptr;
            if(!item.weapon)return item;
            if(source.extraList)
                if(const auto* extra=source.extraList->GetByType<RE::ExtraInstanceData>())item.instance=extra->data;
            const auto* data=item.instance?static_cast<const RE::TESObjectWEAP::InstanceData*>(item.instance.get()):&item.weapon->weaponData;
            item.weaponDamage=static_cast<float>(data->attackDamage);
            using Type=RE::WEAPON_TYPE;
            const auto type=item.weapon->weaponData.type.get();
            const bool melee=type==Type::kHandToHand||type==Type::kOneHandSword||type==Type::kOneHandDagger||type==Type::kOneHandAxe||
                type==Type::kOneHandMace||type==Type::kTwoHandSword||type==Type::kTwoHandAxe;
            if(melee)item.kind=blood::bladed(item.weapon,item.instance.get())?thrown_policy::Kind::Blade:thrown_policy::Kind::Melee;
            return item;
        }
        // Runs the builder for the contact and the limb, then takes the hit: its
        // first pass with no damage and no attacker has nothing to resolve, and
        // the native stages run again on what SCISSORS wrote.
        //
        // The object touches the NPC's capsule before any limb, and the record's
        // normal is that capsule's, mostly level: the builder's limb ray along it
        // finds whatever the capsule's surface faces, so a throw at the face took
        // the chest. On the throw's own line the same ray finds the limb the object
        // is flying at, and the hit's location and normal follow it.
        void strike(RE::HitData* hit,RE::TESObjectREFR& source,RE::Actor& target,const Thrown& entry,float scale,float speed,const Report& report) {
            Report flown=report;
            for(int axis=0;axis<3;++axis)flown.normal[axis]=report.velocity[axis]/speed*thrown_policy::kGamePerMeter;
            builder(hit,&source,&target,0.0f,&flown);
            const auto item=describe(source);
            const float objectMass=entry.mass.load(std::memory_order_acquire);
            const float base=thrown_policy::baseDamage(item.kind,item.weaponDamage,objectMass);
            const auto limb=static_cast<std::uint32_t>(hit->damageLimb.get());
            auto* data=parts(&target);
            auto* part=data&&limb<26?data->partArray[limb]:nullptr;
            const float located=part&&std::isfinite(part->data.damageMult)&&part->data.damageMult>0.0f?part->data.damageMult:1.0f;
            const float amount=base*scale*located;
            std::memcpy(&hit->aggressor,playerHandle,sizeof(*playerHandle));
            if(item.weapon){hit->weapon.object=item.weapon;hit->weapon.instanceData=item.instance;}
            hit->healthDamage=amount;hit->physicalDamage=amount;
            hit->targetedLimbDamage=part?difficulty(&target,limbDamage(&target,part,amount,hit->damageTypes)):0.0f;
            // An actor whose ragdoll SCISSORS drives stumbles by physics (ragdoll_impacts).
            if(!active_ragdoll::owns(&target))hit->stagger=kSmallStagger;
            resolve(hit,1,nullptr,nullptr);
            flags(hit);
            provider::thrownHit(target.GetFormID(),static_cast<std::int32_t>(limb),
                {hit->impactData.location.x,hit->impactData.location.y,hit->impactData.location.z},hit->healthDamage,
                source.GetObjectReference()?source.GetObjectReference()->GetFormID():0u);
            spdlog::info("THROWN hit: ref={:08X} item={:08X} kind={} target={:08X} limb={} located={:.2f} speed={:.2f}m/s mass={:.2f} weaponDamage={:.1f} base={:.1f} health={:.1f} limbDamage={:.1f} flags={:X} stagger={} contact=({:.1f},{:.1f},{:.1f}) at=({:.1f},{:.1f},{:.1f})",
                source.GetFormID(),source.GetObjectReference()?source.GetObjectReference()->GetFormID():0u,thrown_policy::name(item.kind),target.GetFormID(),static_cast<std::int32_t>(limb),located,
                speed/thrown_policy::kGamePerMeter,objectMass,item.weaponDamage,base,hit->healthDamage,hit->targetedLimbDamage,hit->flags.underlying(),static_cast<std::int32_t>(hit->stagger.underlying()),
                report.point[0],report.point[1],report.point[2],hit->impactData.location.x,hit->impactData.location.y,hit->impactData.location.z);
        }
        void build(RE::HitData* hit,RE::TESObjectREFR* source,RE::Actor* target,float damage,Report* report) noexcept {
            auto* entry=source&&report&&target?find(source->GetFormID(),GetTickCount64()):nullptr;
            if(!entry){builder(hit,source,target,damage,report);return;}
            // A thrown object never hurts the thrower it starts inside, and a slow
            // one, one not moving into the actor, or one that already struck him,
            // hurts nobody. The record repeats while they touch, so an object that
            // arrives slowly or sideways can still strike on a later one.
            const float speed=std::sqrt(report->velocity[0]*report->velocity[0]+report->velocity[1]*report->velocity[1]+report->velocity[2]*report->velocity[2]);
            const float scale=thrown_policy::speedScale(speed);
            const float closing=(report->velocity[0]*report->normal[0]+report->velocity[1]*report->normal[1]+report->velocity[2]*report->normal[2])/thrown_policy::kGamePerMeter;
            if(target==RE::PlayerCharacter::GetSingleton()||scale<=0.0f||closing<thrown_policy::kMinimumClosingMeters*thrown_policy::kGamePerMeter||!claim(*entry,target->GetFormID())) {
                builder(hit,source,target,0.0f,report);return;
            }
            try {strike(hit,*source,*target,*entry,scale,speed,*report);}
            catch(...) {
                hit->healthDamage=0.0f;
                try{spdlog::error("THROWN hit failed: ref={:08X} target={:08X}",source->GetFormID(),target->GetFormID());}catch(...){}
            }
        }
        // Entries of functions SCISSORS calls: the prologue, or another plugin's detour there.
        template<std::size_t N> bool prefix(std::uintptr_t base,std::uintptr_t rva,const std::array<std::uint8_t,N>& expected) {
            return hook_sites::callable(base+rva,expected);
        }
    }
    bool install() {
        if(ready)return true;
        const auto base=REL::Module::get().base();
        if(!prefix(base,kHurtful,std::array<std::uint8_t,8>{0x8B,0x41,0x40,0xA8,0x03,0x74,0x51,0xA8})||
           !prefix(base,kBuilder,std::array<std::uint8_t,10>{0x4C,0x8B,0xDC,0x55,0x56,0x57,0x48,0x83,0xEC,0x60})||
           !prefix(base,kResolve,std::array<std::uint8_t,10>{0x48,0x89,0x4C,0x24,0x08,0x55,0x53,0x56,0x57,0x41})||
           !prefix(base,kFlags,std::array<std::uint8_t,10>{0x4C,0x8B,0xDC,0x53,0x55,0x56,0x48,0x81,0xEC,0xB0})||
           !prefix(base,kReference,std::array<std::uint8_t,10>{0x48,0x89,0x5C,0x24,0x08,0x48,0x89,0x74,0x24,0x10})) {
            spdlog::error("Thrown hits preflight failed; throws stay with the engine");return false;
        }
        for(std::size_t i=0;i<std::size(kHurtfulSites);++i) {
            const auto callee=hook_sites::callee(base+kHurtfulSites[i],base+kHurtful,"Thrown hits");
            if(!callee){spdlog::error("Thrown hits call-site mismatch at RVA {:X}; throws stay with the engine",kHurtfulSites[i]);return false;}
            hurtfulOriginals[i]=reinterpret_cast<Hurtful>(callee);
        }
        const auto builderCallee=hook_sites::callee(base+kBuilderSite,base+kBuilder,"Thrown hits");
        if(!builderCallee){spdlog::error("Thrown hits call-site mismatch at RVA {:X}; throws stay with the engine",kBuilderSite);return false;}
        builder=reinterpret_cast<Builder>(builderCallee);
        resolve=reinterpret_cast<Resolve>(base+kResolve);flags=reinterpret_cast<Flags>(base+kFlags);
        reference=reinterpret_cast<Reference>(base+kReference);
        parts=reinterpret_cast<Parts>(base+kParts);limbDamage=reinterpret_cast<LimbDamage>(base+kLimbDamage);difficulty=reinterpret_cast<Difficulty>(base+kDifficulty);
        playerHandle=reinterpret_cast<const std::uint32_t*>(base+kPlayerHandle);
        try {
            static_assert(std::size(kHurtfulSites)==2);
            (void)F4SE::GetTrampoline().write_call<5>(base+kHurtfulSites[0],reinterpret_cast<std::uintptr_t>(&hurtfulAt<0>));
            (void)F4SE::GetTrampoline().write_call<5>(base+kHurtfulSites[1],reinterpret_cast<std::uintptr_t>(&hurtfulAt<1>));
            (void)F4SE::GetTrampoline().write_call<5>(base+kBuilderSite,reinterpret_cast<std::uintptr_t>(&build));
            FlushInstructionCache(GetCurrentProcess(),nullptr,0);
        }catch(...){spdlog::error("Thrown hits hook installation failed");return false;}
        ready=true;spdlog::info("Thrown hits ready: hurtful test and hit builder call sites verified");return true;
    }
    void grabbed(bool left,std::uint32_t form) noexcept {
        if(!ready||!form)return;
        held[left?1:0].store(form,std::memory_order_relaxed);
        // Back in a hand, what it touches is no longer a throw's doing.
        for(auto& entry:thrown)
            if(entry.form.load(std::memory_order_acquire)==form)entry.until.store(0,std::memory_order_release);
    }
    void released(bool left,std::uint32_t form) noexcept {
        if(!ready||!form)return;
        std::uint32_t expected=form;
        held[left?1:0].compare_exchange_strong(expected,0,std::memory_order_relaxed);
        // One hand of two let go: the object is still held.
        if(held[left?0:1].load(std::memory_order_relaxed)==form)return;
        try {
            auto* base=RE::TESForm::GetFormByID(form);
            auto* source=base?base->As<RE::TESObjectREFR>():nullptr;
            if(!source||source->As<RE::Actor>())return;
            auto* object=source->GetObjectReference();
            if(const auto* weapon=object?object->As<RE::TESObjectWEAP>():nullptr) {
                const auto type=weapon->weaponData.type.get();
                if(type==RE::WEAPON_TYPE::kGrenade||type==RE::WEAPON_TYPE::kMine)return;
            }
            const auto now=GetTickCount64();
            auto* entry=find(form,now);
            if(!entry) {
                entry=&thrown[nextThrow];
                nextThrow=(nextThrow+1)%thrown.size();
            }
            {
                std::scoped_lock lock(struckLock);
                entry->struck={};
            }
            entry->mass.store(0.0f,std::memory_order_release);
            entry->until.store(now+kThrowMs,std::memory_order_release);
            entry->form.store(form,std::memory_order_release);
            latest.store(now+kThrowMs,std::memory_order_release);
        }catch(...){}
    }
    void clear() noexcept {
        latest.store(0,std::memory_order_release);
        for(auto& entry:thrown){entry.form.store(0,std::memory_order_release);entry.until.store(0,std::memory_order_release);}
        for(auto& hand:held)hand.store(0,std::memory_order_relaxed);
    }
    bool isThrown(const RE::HitData& data) noexcept {
        const auto now=GetTickCount64();
        if(!ready||now>=latest.load(std::memory_order_acquire))return false;
        return find(ownerForm(data.impactData.colObj.get()),now)!=nullptr;
    }
}
