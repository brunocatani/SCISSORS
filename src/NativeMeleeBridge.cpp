#include "NativeMeleeBridge.h"
#include "Provider.h"
#include "HookSites.h"
#include "Profile.h"
#include "BladePolicy.h"
#include "PhysicalMeleePolicy.h"
#include <F4SE/F4SE.h>
#include <REL/Relocation.h>
#include <RE/Bethesda/Events.h>
#include <RE/Bethesda/TESBoundObjects.h>
#include <RE/Bethesda/TESForms.h>
#include <RE/NetImmerse/NiCollisionObject.h>
#include <RE/NetImmerse/NiNode.h>
#include <Windows.h>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <spdlog/spdlog.h>

namespace scissors::native_melee {
    namespace {
        using Hit=void(*)(RE::Actor*,RE::Actor*,std::uint32_t,void*);
        using Impact=void(*)(RE::HitData*,void*);
        // The native out-parameter at E5F8B0 constructs this exact pair. Its
        // instance reference is released by BSTSmartPointer at scope exit.
        struct Instance {RE::TESObjectWEAP* object{};RE::BSTSmartPointer<RE::TBO_InstanceData> data;};
        static_assert(sizeof(Instance)==16);
        using Equipped=Instance*(*)(RE::Actor*,Instance*,std::uint32_t);
        using Limb=std::uint32_t(*)(RE::Actor*,RE::NiAVObject*);
        using Parts=RE::BGSBodyPartData*(*)(RE::Actor*);
        using LimbDamage=float(*)(RE::Actor*,RE::BGSBodyPart*,float,void*);
        using Difficulty=float(*)(RE::Actor*,float);
        // The engine's dismemberment, as Papyrus Actor.Dismember (14140CB60)
        // calls it: a blank HitData (1042460, then 10433F0 with zeros) marked
        // fatal and dismember (+C4 |= 0x60) on one limb (+D0), handed to
        // 140DEE700 with its weapon instance (+58), damage type -1 and
        // (bloody mess, force dismember, force explode). The engine's hit
        // handler 140E526D0 builds its own dismember HitData the same way.
        using HitConstruct=void(*)(void*);
        using HitBlank=void(*)(void*,std::int32_t,std::int64_t,float);
        using HitDestruct=void(*)(void*);
        using Dismember=void(*)(RE::Actor*,void*,void*,std::int32_t,bool,bool,bool);
        constexpr std::uint32_t kHitFatal=0x20,kHitDismemberLimb=0x40,kHitExplodeLimb=0x80;
        constexpr std::size_t kHitWeapon=0x58,kHitFlags=0xC4,kHitLimb=0xD0;
        Hit hit{};Impact impact{};Equipped equipped{};Limb limb{};Parts parts{};
        LimbDamage limbDamage{};Difficulty difficulty{};
        HitConstruct hitConstruct{};HitBlank hitBlank{};HitDestruct hitDestruct{};Dismember dismember{};
        const std::uint32_t* defaultEquipIndex{};
        // The engine's fighting controls, as Papyrus Game.IsFightingControlsEnabled
        // reads them (its native 141446720: MOV RCX,[input enable manager];
        // MOV EDX,0x40; JMP 141BACD80): under the manager's lock (+0x110),
        // the flag is forced on (+0x120) or set in the cached mask (+0x118).
        // Scenes and quests turn them off (DisablePlayerControls; pre-war
        // Sanctuary) so the player cannot attack; SCISSORS' strikes call the
        // hit directly, past the input that check guards, so they ask it too.
        using UserEventEnabled=bool(*)(void*,std::uint32_t);
        constexpr std::uint32_t kFightingUserEvent=0x40;
        UserEventEnabled userEventEnabled{};
        void* const* inputEnableManager{};
        bool fightingEnabled() {
            auto* manager=inputEnableManager?*inputEnableManager:nullptr;
            return manager&&userEventEnabled(manager,kFightingUserEvent);
        }
        std::atomic<bool> enabled{};
        std::atomic<std::uint64_t> blocked{},failed{};
        bool installed{};
        // An unarmed strike passes an equip index no equipped weapon carries.
        // E57EB0 resolves the weapon by index (E5F8B0 -> E50A40 -> E803D0, a
        // value match over the process's equipped items, no bound); with no
        // WEAP there it builds the hit from the race's unarmed weapon (race
        // +0x5F8, else the default unarmed form), and the HitData builder
        // (1042950) reads the weapon only from that instance. Index 2 is not
        // always free, so the first free index from kUnarmedEquipIndex is
        // taken, as E5F8B0 itself reads it.
        constexpr std::uint32_t kUnarmedEquipIndex=2,kUnarmedEquipIndexLast=15;
        struct Context {const Strike* strike{};RE::BGSBodyPart* part{};bool applied{},built{},otherTarget{},lethal{};float weapon{},limb{};};
        // BGSBodyPartDefs::LIMB_ENUM of the parts a head is made of: head, eye, second head part, brain.
        constexpr bool isHeadLimb(std::uint32_t limbIndex) {return limbIndex==1||limbIndex==2||limbIndex==5||limbIndex==16;}
        // Armor this stiff holds an edge: the strike still lands, but nothing comes off through it. Tuning value,
        // about where hard armor pieces start. An outfit's body slot does not count: its rating covers the whole body.
        constexpr int kSeverStoppingRating=10;
        // Worn armor on a limb. Biped entries are game slot numbers minus 30; a power armor frame's skin has no rating.
        bool armored(RE::Actor* target,std::uint32_t limbIndex) {
            const auto biped=target->GetBiped();if(!biped)return false;
            const auto rated=[&](std::size_t slot) {
                const auto& worn=biped->object[slot];
                const auto* armor=worn.parent.object?worn.parent.object->As<RE::TESObjectARMO>():nullptr;
                if(!armor)return false;
                const auto* instance=static_cast<const RE::TESObjectARMO::InstanceData*>(worn.parent.instanceData.get());
                return (instance?instance->rating:armor->armorData.rating)>=kSeverStoppingRating;
            };
            switch(limbIndex) {
            case 1:case 2:case 5:case 16:return rated(0);
            case 6:case 7:return rated(7)||rated(12);
            case 8:case 9:case 17:return rated(8)||rated(13);
            case 10:case 11:case 12:case 23:return rated(9)||rated(14);
            case 13:case 14:case 15:case 24:return rated(10)||rated(15);
            default:return false;
            }
        }
        thread_local Context* current{};
        struct Recent {Submitted strike{};std::uint64_t time{};};
        std::mutex recentLock;
        std::array<Recent,16> recent{};std::size_t nextRecent{};
        constexpr std::uint64_t kRecentMs=500;
        void remember(const Strike& strike) {
            std::scoped_lock lock(recentLock);
            recent[nextRecent]={{strike.target->GetFormID(),strike.point,strike.normal,strike.velocity,strike.edge,strike.unarmed,strike.stroke,
                strike.phase,strike.depth,strike.swing,strike.bladeWidth,strike.bladeThickness,strike.weaponSlot,strike.weaponForm,strike.mark,strike.family},GetTickCount64()};
            nextRecent=(nextRecent+1)%recent.size();
        }
        std::uint32_t weapon(RE::Actor* actor,std::uint32_t index) {
            Instance instance;equipped(actor,&instance,index);
            return instance.object?instance.object->GetFormID():0;
        }
        bool weaponClash(RE::Actor* target,RE::NiAVObject* node) {
            Instance instance;equipped(target,&instance,*defaultEquipIndex);
            if(!instance.object)return false;
            const auto biped=target->GetBiped();if(!biped)return false;
            // Same live BIPOBJECT owner/clone contract used by the existing
            // equipped-weapon instance reader. Do not classify by node spelling
            // or let an attachment's ancestor arm turn a gun hit into flesh.
            for(const auto& part:biped->object)if(part.parent.object==instance.object&&
                physical_melee::withinEquipmentTree(node,part.partClone.get()))return true;
            return false;
        }
        // What each admission site called: the native hit, or another plugin's detour.
        std::array<Hit,5> admissionCallees{};
        void gate(Hit through,RE::Actor* attacker,RE::Actor* target,std::uint32_t index,void* projectile) noexcept {
            try {
                const bool player=attacker&&attacker==RE::PlayerCharacter::GetSingleton();
                const bool active=enabled.load(std::memory_order_acquire);
                const bool supported=active&&player&&!projectile&&classify(weapon(attacker,index))!=Owner::Native;
                if(physical_melee::suppressesNative(active,player,supported,projectile!=nullptr)) {
                    blocked.fetch_add(1,std::memory_order_relaxed);return;
                }
                through(attacker,target,index,projectile);
            }catch(...){failed.fetch_add(1,std::memory_order_relaxed);}
        }
        template<std::size_t Site> void gateAt(RE::Actor* attacker,RE::Actor* target,std::uint32_t index,void* projectile) noexcept {
            gate(admissionCallees[Site],attacker,target,index,projectile);
        }
        void fillImpact(RE::HitData* data,void* projectile) noexcept {
            // Hook only the melee builder's impact-resolution call. Other
            // attacks keep their original builder and every native side effect.
            auto* context=current;
            if(!context||projectile||!data||context->applied) {impact(data,projectile);return;}
            const auto attacker=data->aggressor.get(),target=data->target.get();
            context->built=true;
            if(attacker.get()!=RE::PlayerCharacter::GetSingleton()||target.get()!=context->strike->target) {
                context->otherTarget=true;impact(data,projectile);return;
            }
            const auto& strike=*context->strike;
            const auto copy=[](auto& output,const RE::NiPoint3& input){output.x=input.x;output.y=input.y;output.z=input.z;};
            copy(data->impactData.location,strike.point);copy(data->impactData.normal,strike.normal);copy(data->impactData.velocity,strike.velocity);
            // Native HitData owns +30. Its destructor at 141042530 releases a
            // NiRefObject (+08 count); retain the ORIGINAL limb collision object,
            // never the independently allocated supplemental body.
            RE::NiCollisionObject* previous{};
            static_assert(sizeof(data->impactData.colObj)==sizeof(previous));
            std::memcpy(&previous,&data->impactData.colObj,sizeof(previous));
            auto* collision=strike.node->collisionObject.get();
            if(previous!=collision) {
                if(collision)collision->IncRefCount();
                std::memcpy(&data->impactData.colObj,&collision,sizeof(collision));
                if(previous)previous->DecRefCount();
            }
            // The stroke's damage scale, where 1042950 applies the attack's own
            // multiplier (attackData+0x18 onto +0x90 and +0x98 just before this
            // call); every later stage reads these fields.
            data->healthDamage*=strike.damageScale;data->physicalDamage*=strike.damageScale;
            // The engine's dismemberment takes the head and leaves the body alive: its hit carries no damage. So
            // the strike that takes the head is the one that kills. Far past his health, because the later stages
            // still run on this number, including whatever armor and head scaling apply.
            if(context->lethal) {
                const auto* values=RE::ActorValue::GetSingleton();
                const float health=values&&values->health?strike.target->GetActorValue(*values->health):0.0f;
                const float killing=health*10.0f+1000.0f;
                data->healthDamage=(std::max)(data->healthDamage,killing);data->physicalDamage=(std::max)(data->physicalDamage,killing);
            }
            data->damageLimb=static_cast<RE::BGSBodyPartDefs::LIMB_ENUM>(context->part->data.type);
            // Same limb formula/difficulty stage used at 141045942..141045979.
            // The surrounding native builder still handles block/resistance,
            // weapon mods, perks, criticals and final health damage.
            data->targetedLimbDamage=difficulty(strike.target,
                limbDamage(strike.target,context->part,data->physicalDamage,data->damageTypes));
            context->weapon=data->physicalDamage;context->limb=data->targetedLimbDamage;
            context->applied=true;
        }
        struct CallSite {std::uintptr_t rva,target;std::array<std::uint8_t,5> before{};};
        std::array sites{
            CallSite{0xE54B91,0xE57EB0},CallSite{0xE5F77E,0xE57EB0},CallSite{0x10576CA,0xE57EB0},
            CallSite{0xE56E0A,0xE57EB0},CallSite{0xE60F9E,0xE57EB0},CallSite{0x1042FB7,0x1044FF0}
        };
        // explode: the part bursts instead of coming off. Both ways are the
        // Papyrus Actor.Dismember's (14140CB60): a blank HitData flagged 0x60
        // and forceDismember to sever, 0xA0 and forceExplode to explode. The
        // engine explodes only a part its body part data marks explodable
        // (140E1A6D0, +0x114 bit 3), as it severs only a severable one.
        void sever(RE::Actor* target,std::uint32_t limbIndex,bool explode) {
            alignas(16) std::array<std::byte,sizeof(RE::HitData)> storage{};
            void* data=storage.data();
            hitConstruct(data);hitBlank(data,0,0,0.0f);
            std::uint32_t flags{};std::memcpy(&flags,storage.data()+kHitFlags,sizeof(flags));
            flags|=kHitFatal|(explode?kHitExplodeLimb:kHitDismemberLimb);
            std::memcpy(storage.data()+kHitFlags,&flags,sizeof(flags));std::memcpy(storage.data()+kHitLimb,&limbIndex,sizeof(limbIndex));
            dismember(target,data,storage.data()+kHitWeapon,-1,false,!explode,explode);
            hitDestruct(data);
        }
        // The engine's own dismemberment of a hit. Its hit processing
        // (140E526D0) calls 140DEE700 at three sites once a blow has killed
        // him: 140E53929 with the hit's own HitData when the struck part's
        // condition is gone, whatever struck (a knife's cut, a stab or a gun
        // butt took a head whose condition its blows had spent); 140E5380B
        // for a perk's decapitation (entry point 0x8F: a blank HitData marked
        // dismember on limb 1); 140E538D1 for the torso's explosion (a blank
        // HitData marked explode). A SCISSORS strike severs by its own rule
        // alone (blade::severs, then sever() above), so for a hit that is one
        // of its strikes those calls are dropped. Every other hit (shots,
        // explosions, thrown weapons, NPC attacks) dismembers as the engine
        // decides.
        // A blank HitData carries no impact to know the strike by, so the two
        // sites that pass one read the hit's own from the handler's frame:
        // the handler keeps its HitData argument in its home slot, RBP+0x558
        // (MOV [RAX+0x10],RDX at 140E526D3 under LEA RBP,[RAX-0x548]; read
        // back at 140E52F78), and passes RBP+0x2A0 and RBP+0x380 (LEA RDX at
        // 140E537E9 and 140E538B2).
        // ownHit: from the HitData a site passes to the slot holding the hit's own; 0 where it passes the hit's own.
        struct DismemberSite {std::uintptr_t rva;std::ptrdiff_t ownHit;};
        constexpr std::array<DismemberSite,3> kDismemberSites{{{0xE5380B,0x558-0x2A0},{0xE538D1,0x558-0x380},{0xE53929,0}}};
        using HitDismember=void(*)(RE::Actor*,RE::HitData*,void*,std::int32_t,bool,bool,bool);
        std::array<HitDismember,3> dismemberCallees{};
        template<std::size_t Site> void dismemberAt(RE::Actor* target,RE::HitData* data,void* weaponInstance,std::int32_t damageType,
            bool bloodyMess,bool force,bool explode) noexcept {
            try {
                const RE::HitData* own=data;
                if constexpr(kDismemberSites[Site].ownHit!=0)
                    if(data)std::memcpy(&own,reinterpret_cast<const std::byte*>(data)+kDismemberSites[Site].ownHit,sizeof(own));
                Submitted strike{};
                if(target&&own&&submitted(target->GetFormID(),
                    RE::NiPoint3{own->impactData.location.x,own->impactData.location.y,own->impactData.location.z},strike)) {
                    std::int32_t struck{};std::memcpy(&struck,reinterpret_cast<const std::byte*>(own)+kHitLimb,sizeof(struck));
                    spdlog::info("PHYSICAL_MELEE engine dismemberment held: target={:08X} limb={} site={:X}",target->GetFormID(),struck,kDismemberSites[Site].rva);
                    return;
                }
            }catch(...){failed.fetch_add(1,std::memory_order_relaxed);}
            dismemberCallees[Site](target,data,weaponInstance,damageType,bloodyMess,force,explode);
        }
        // Load time. False, with the engine's calls as they were, when the handler is not the one read above.
        bool gateDismemberment(std::uintptr_t base) {
            struct Expected {std::uintptr_t rva;std::array<std::uint8_t,7> bytes;std::size_t size;};
            constexpr std::array kFrame{
                Expected{0xE52F78,{0x4C,0x8B,0xBD,0x58,0x05,0x00,0x00},7}, // MOV R15,[RBP+0x558]: the HitData argument's home slot
                Expected{0xE537E9,{0x48,0x8D,0x95,0xA0,0x02,0x00,0x00},7}, // LEA RDX,[RBP+0x2A0]
                Expected{0xE538B2,{0x48,0x8D,0x95,0x80,0x03,0x00,0x00},7}, // LEA RDX,[RBP+0x380]
                Expected{0xE53919,{0x49,0x8B,0xD7},3},                     // MOV RDX,R15: the hit's own
            };
            for(const auto& e:kFrame)if(std::memcmp(reinterpret_cast<const void*>(base+e.rva),e.bytes.data(),e.size)!=0)return false;
            std::array<std::uintptr_t,3> callees{};
            for(std::size_t i=0;i<callees.size();++i) {
                callees[i]=hook_sites::callee(base+kDismemberSites[i].rva,base+0xDEE700,"Physical melee");
                if(!callees[i])return false;
            }
            for(std::size_t i=0;i<callees.size();++i)dismemberCallees[i]=reinterpret_cast<HitDismember>(callees[i]);
            const std::array<std::uintptr_t,3> hooks{reinterpret_cast<std::uintptr_t>(&dismemberAt<0>),reinterpret_cast<std::uintptr_t>(&dismemberAt<1>),
                reinterpret_cast<std::uintptr_t>(&dismemberAt<2>)};
            try {
                for(std::size_t i=0;i<hooks.size();++i)F4SE::GetTrampoline().write_call<5>(base+kDismemberSites[i].rva,hooks[i]);
                FlushInstructionCache(GetCurrentProcess(),nullptr,0);
            }catch(...){return false;}
            return true;
        }
        // Functions SCISSORS calls (and one instruction it reads a global from): the
        // native bytes, or another plugin's detour there.
        template<std::size_t N> bool prefix(std::uintptr_t base,std::uintptr_t rva,const std::array<std::uint8_t,N>& expected) {
            return hook_sites::callable(base+rva,expected);
        }
    }
    bool install() {
        if(installed)return true;
        const auto base=REL::Module::get().base();
        // FO4VR 1.2.72, binary/disassembly checked 2026-10-12. No address-library
        // guesses, entry overwrite or copied prologue/relative branch trampoline.
        if(!prefix(base,0xE57EB0,std::array<std::uint8_t,14>{0x48,0x85,0xd2,0x0f,0x84,0x89,0x08,0,0,0x44,0x89,0x44,0x24,0x18})||
           !prefix(base,0x1044FF0,std::array<std::uint8_t,7>{0x48,0x8b,0xc4,0x55,0x53,0x41,0x55})||
           !prefix(base,0xE5F8B0,std::array<std::uint8_t,10>{0x48,0x89,0x5c,0x24,0x08,0x48,0x89,0x74,0x24,0x18})||
           !prefix(base,0xDED720,std::array<std::uint8_t,9>{0x40,0x53,0x56,0x41,0x56,0x48,0x83,0xec,0x20})||
           !prefix(base,0xDC06E0,std::array<std::uint8_t,6>{0x40,0x53,0x48,0x83,0xec,0x20})||
           !prefix(base,0x64F080,std::array<std::uint8_t,9>{0x48,0x83,0xec,0x58,0x0f,0x29,0x74,0x24,0x30})||
           !prefix(base,0xDDD8A0,std::array<std::uint8_t,10>{0x48,0x89,0x5c,0x24,0x08,0x57,0x48,0x83,0xec,0x30})||
           !prefix(base,0xEFF8EA,std::array<std::uint8_t,6>{0x8b,0x15,0xd8,0x4b,0xa4,0x04})||
           !prefix(base,0x1042460,std::array<std::uint8_t,10>{0x48,0x89,0x5c,0x24,0x08,0x57,0x48,0x83,0xec,0x20})||
           !prefix(base,0x10433F0,std::array<std::uint8_t,11>{0x48,0x89,0x5c,0x24,0x08,0x48,0x89,0x74,0x24,0x10,0x57})||
           !prefix(base,0x1042530,std::array<std::uint8_t,10>{0x48,0x89,0x5c,0x24,0x10,0x57,0x48,0x83,0xec,0x20})||
           !prefix(base,0xDEE700,std::array<std::uint8_t,10>{0x44,0x89,0x4c,0x24,0x20,0x4c,0x89,0x44,0x24,0x18})||
           !prefix(base,0x1446720,std::array<std::uint8_t,3>{0x48,0x8b,0x0d})||
           !prefix(base,0x1446727,std::array<std::uint8_t,6>{0xba,0x40,0x00,0x00,0x00,0xe9})||
           base+0x1446731+*reinterpret_cast<const std::int32_t*>(base+0x144672D)!=base+0x1BACD80||
           !prefix(base,0x1BACD80,std::array<std::uint8_t,22>{0x48,0x89,0x5c,0x24,0x08,0x48,0x89,0x74,0x24,0x10,0x57,0x48,0x83,0xec,0x20,0x48,0x8d,0x99,0x10,0x01,0x00,0x00})) {
            spdlog::error("Physical melee binary preflight failed; no melee hooks installed");return false;
        }
        inputEnableManager=reinterpret_cast<void* const*>(base+0x1446727+*reinterpret_cast<const std::int32_t*>(base+0x1446723));
        userEventEnabled=reinterpret_cast<UserEventEnabled>(base+0x1BACD80);
        std::array<std::uintptr_t,std::tuple_size_v<decltype(sites)>> callees{};
        for(std::size_t i=0;i<sites.size();++i) {
            auto& site=sites[i];
            std::memcpy(site.before.data(),reinterpret_cast<void*>(base+site.rva),5);
            callees[i]=hook_sites::callee(base+site.rva,base+site.target,"Physical melee");
            if(!callees[i]) {
                spdlog::error("Physical melee call-site mismatch at RVA {:X}; no hooks installed",site.rva);return false;
            }
        }
        static_assert(std::tuple_size_v<decltype(sites)> ==6);
        for(std::size_t i=0;i<admissionCallees.size();++i)admissionCallees[i]=reinterpret_cast<Hit>(callees[i]);
        // SCISSORS' own strikes call the native hit; the hooked builder site calls what it reached.
        hit=reinterpret_cast<Hit>(base+0xE57EB0);impact=reinterpret_cast<Impact>(callees[5]);
        equipped=reinterpret_cast<Equipped>(base+0xE5F8B0);limb=reinterpret_cast<Limb>(base+0xDED720);
        parts=reinterpret_cast<Parts>(base+0xDC06E0);limbDamage=reinterpret_cast<LimbDamage>(base+0x64F080);
        difficulty=reinterpret_cast<Difficulty>(base+0xDDD8A0);defaultEquipIndex=reinterpret_cast<const std::uint32_t*>(base+0x59444C8);
        hitConstruct=reinterpret_cast<HitConstruct>(base+0x1042460);hitBlank=reinterpret_cast<HitBlank>(base+0x10433F0);
        hitDestruct=reinterpret_cast<HitDestruct>(base+0x1042530);dismember=reinterpret_cast<Dismember>(base+0xDEE700);
        std::size_t patched=0;
        try {
            const std::array<std::uintptr_t,6> hooks{reinterpret_cast<std::uintptr_t>(&gateAt<0>),reinterpret_cast<std::uintptr_t>(&gateAt<1>),
                reinterpret_cast<std::uintptr_t>(&gateAt<2>),reinterpret_cast<std::uintptr_t>(&gateAt<3>),reinterpret_cast<std::uintptr_t>(&gateAt<4>),
                reinterpret_cast<std::uintptr_t>(&fillImpact)};
            for(std::size_t i=0;i<sites.size();++i) {
                F4SE::GetTrampoline().write_call<5>(base+sites[i].rva,hooks[i]);++patched;
            }
            FlushInstructionCache(GetCurrentProcess(),nullptr,0);
        }catch(...) {
            for(std::size_t i=0;i<patched;++i)REL::safe_write(base+sites[i].rva,sites[i].before.data(),5);
            FlushInstructionCache(GetCurrentProcess(),nullptr,0);
            spdlog::error("Physical melee hook installation failed; original call sites restored");return false;
        }
        if(!gateDismemberment(base))
            spdlog::error("Physical melee: the hit handler's dismemberment calls did not verify; the engine still dismembers on a strike's killing blow");
        installed=true;spdlog::info("Physical melee hooks ready: five admission sites and native impact builder verified");return true;
    }
    namespace {
        // What a weapon's own record says it does to flesh: its impact data
        // set, which also gives its hits their sound and decal (the blood
        // handler 140DF56F0 reads it at instance +0x58, else weapon +0x1F0).
        // Mods' melee weapons nearly all take one of the game's own sets, so
        // a wrench, a shovel or a hammer made with a club's set is a club
        // whatever its shape: a flat or tapered outline does not make it a
        // blade. Fallout4.esm IPDS: WPNzPipe, WPNzSledgehammer, WPNzBoard,
        // WPNzPoolCue, WPNzHydrant, WPNzBaton and WPNzBaseballBat ImpactSet.
        // The weapon's set is compared by address with those forms and never
        // read, so a set of another kind or a mod's own only fails to match.
        constexpr std::array<std::uint32_t,7> kBluntImpactSets{0x00231A82u,0x002313F4u,0x0022457Eu,0x0021FD09u,0x00100EF5u,0x000948FCu,0x00094303u};
        bool club(const RE::TESObjectWEAP& weapon,const RE::TBO_InstanceData* instance) {
            const auto* data=instance?static_cast<const RE::TESObjectWEAP::InstanceData*>(instance):&weapon.weaponData;
            const void* set=data->impactDataSet;
            if(!set)return false;
            for(const auto id:kBluntImpactSets)if(set==RE::TESForm::GetFormByID(id))return true;
            return false;
        }
    }
    Owner classifyEquipped(std::uint32_t weaponForm,std::uint32_t weaponSlot) {
        auto* player=RE::PlayerCharacter::GetSingleton();
        if(!installed||!player||!weaponForm||weaponSlot>1)return classify(weaponForm);
        Instance instance;equipped(player,&instance,weaponSlot==0?*defaultEquipIndex:1u);
        return instance.object&&instance.object->GetFormID()==weaponForm?classify(weaponForm,instance.data.get()):classify(weaponForm);
    }
    float equippedWeight(std::uint32_t weaponForm,std::uint32_t weaponSlot) {
        const auto* form=weaponForm?RE::TESForm::GetFormByID(weaponForm):nullptr;
        const auto* weapon=form?form->As<RE::TESObjectWEAP>():nullptr;
        if(!weapon)return 0.0f;
        float weight=weapon->weaponData.weight;
        if(auto* player=RE::PlayerCharacter::GetSingleton();installed&&player&&weaponSlot<=1) {
            Instance instance;equipped(player,&instance,weaponSlot==0?*defaultEquipIndex:1u);
            if(instance.object==weapon&&instance.data)weight=static_cast<const RE::TESObjectWEAP::InstanceData*>(instance.data.get())->weight;
        }
        // A weight no weapon has is no weight: nothing is heavy by a misread record.
        return std::isfinite(weight)&&weight>=0.0f&&weight<=1000.0f?weight:0.0f;
    }
    Owner classify(std::uint32_t weaponForm,const RE::TBO_InstanceData* instance) {
        if(!weaponForm)return Owner::Body;
        const auto* form=RE::TESForm::GetFormByID(weaponForm);
        const auto* weapon=form?form->As<RE::TESObjectWEAP>():nullptr;
        if(!weapon)return Owner::Native;
        // The weapon type is a value (+0x2CF, compared with 9 for guns in
        // E57EB0 and 1042950). CommonLib's IsMeleeWeapon/IsThrownWeapon test it
        // as a bit set and misclassify daggers and guns, so compare values.
        using Type=RE::WEAPON_TYPE;
        const auto type=weapon->weaponData.type.get();
        if(type==Type::kGrenade||type==Type::kMine)return Owner::Native;
        const bool melee=type==Type::kHandToHand||type==Type::kOneHandSword||type==Type::kOneHandDagger||type==Type::kOneHandAxe||
            type==Type::kOneHandMace||type==Type::kTwoHandSword||type==Type::kTwoHandAxe;
        if(melee&&weapon->weaponData.flags.all(RE::WEAPON_FLAGS::kAutomatic))return Owner::Native;
        if(blade::family(weaponForm)!=blade::Family::None)return Owner::Blade;
        // Any other melee weapon held in the hand may carry a blade, unless
        // its record makes it a club: it is measured from its collision
        // (BladeMeasure.h) and strikes with its whole body when no source of
        // it is a blade.
        if(melee&&type!=Type::kHandToHand)return club(*weapon,instance)?Owner::Body:Owner::Blade;
        return melee?Owner::Body:Owner::Bash;
    }
    void enable(bool value){enabled.store(value&&installed,std::memory_order_release);}
    bool submitted(std::uint32_t target,const RE::NiPoint3& location,Submitted& result) noexcept {
        const auto now=GetTickCount64();
        std::scoped_lock lock(recentLock);
        const Recent* best{};
        for(const auto& entry:recent) {
            const auto dx=entry.strike.point.x-location.x,dy=entry.strike.point.y-location.y,dz=entry.strike.point.z-location.z;
            if(!entry.time||entry.strike.target!=target||now-entry.time>kRecentMs||dx*dx+dy*dy+dz*dz>0.25f)continue;
            if(!best||entry.time>=best->time)best=&entry;
        }
        if(best)result=best->strike;
        return best!=nullptr;
    }
    bool isWeaponContact(RE::Actor* actor,RE::NiAVObject* node) {return installed&&actor&&node&&weaponClash(actor,node);}
    std::int32_t bodyPart(RE::Actor* actor,RE::NiAVObject* node) {
        if(!installed||!actor||!node)return -1;
        const auto index=limb(actor,node);auto* data=parts(actor);
        const auto* part=data&&index<26?data->partArray[index]:nullptr;
        return part&&part->data.type<26?static_cast<std::int32_t>(part->data.type):-1;
    }
    bool apply(const Strike& strike,Damage* damage) {
        auto* player=RE::PlayerCharacter::GetSingleton();
        // Each refusal is logged: strikes are deliberate and rare.
        const auto refuse=[&](const char* reason){
            spdlog::info("PHYSICAL_MELEE native refused: target={:08X} node={} reason={}",strike.target?strike.target->GetFormID():0u,
                strike.node&&strike.node->name.c_str()?strike.node->name.c_str():"",reason);
            return false;
        };
        if(!enabled.load(std::memory_order_acquire))return refuse("disabled");
        if(!fightingEnabled())return refuse("fighting-controls-disabled");
        if(current||!player||!strike.target||strike.target==player)return refuse("invalid-call");
        if(!strike.node||!strike.node->collisionObject)return refuse("node-without-collision");
        if((!strike.unarmed&&strike.weaponSlot>1)||!std::isfinite(strike.damageScale)||strike.damageScale<=0)return refuse("invalid-strike");
        // Native equip index of the strike: the engine default for the primary,
        // 1 for the second weapon. E57EB0 passes it through E5F8B0/E50A40 to
        // E803D0, which matches it by value against each equipped item's
        // index in the actor's process list; an absent index yields no weapon.
        auto equipIndex=strike.unarmed?kUnarmedEquipIndex:strike.weaponSlot==0?*defaultEquipIndex:1u;
        if(strike.unarmed) {
            const auto atFirst=weapon(player,equipIndex);
            while(equipIndex<=kUnarmedEquipIndexLast&&weapon(player,equipIndex))++equipIndex;
            if(equipIndex>kUnarmedEquipIndexLast)return refuse("no-free-unarmed-equip-index");
            static std::uint32_t reported{};
            if(atFirst&&atFirst!=reported) {
                reported=atFirst;
                spdlog::info("PHYSICAL_MELEE unarmed: equip index {} carries {:08X}; striking through index {}",kUnarmedEquipIndex,atFirst,equipIndex);
            }
        }
        if(weapon(player,equipIndex)!=(strike.unarmed?0u:strike.weaponForm))return refuse("equipped-weapon-mismatch");
        if(isWeaponContact(strike.target,strike.node))return refuse("weapon-contact");
        const auto index=limb(strike.target,strike.node);auto* data=parts(strike.target);
        auto* part=data&&index<26?data->partArray[index]:nullptr;
        if(!part||part->data.type>=26){spdlog::warn("PHYSICAL_MELEE rejected: unmapped limb target={:08X} node={}",strike.target->GetFormID(),strike.node->name.c_str());return false;}
        // The torso is the whole body to the engine; only limbs and heads sever.
        const auto struck=part->data.type;
        const bool severs=strike.sever&&struck!=0&&!armored(strike.target,struck);
        // A crushing blow takes only a head, and a rated helmet holds it as it holds an edge.
        const bool crushes=strike.crush&&isHeadLimb(struck)&&!armored(strike.target,struck);
        Context context{&strike,part,false};
        context.lethal=(severs||crushes)&&isHeadLimb(struck);
        // Before the hit: its processing may run inside hit() or later.
        remember(strike);
        struct Scope {Context* old;Scope(Context* value):old(current){current=value;}~Scope(){current=old;}} scope(&context);
        // This direct call bypasses only our admission gates. The native actor
        // hit path itself is intact, including hit events and strike effects.
        hit(player,strike.target,equipIndex,nullptr);
        if(damage)*damage={context.weapon,context.limb};
        if(!context.applied)(void)refuse(!context.built?"engine-built-no-hit":context.otherTarget?"engine-hit-other-target":"impact-not-applied");
        // A blow. A blade going into him is told by BladePenetration, not as three more blows.
        else if(strike.phase==Phase::Contact||strike.phase==Phase::Draw)
            provider::struck(strike.target->GetFormID(),static_cast<std::int32_t>(struck),strike.point,context.weapon,strike.unarmed?0u:strike.weaponForm,strike.weaponSlot,strike.unarmed);
        if((severs||crushes)&&context.applied) {
            // The stump, the bleed and the loud death follow the engine's dismemberment (dismemberments).
            // A slash that severs comes first: a blade never crushes (PhysicalMelee sets one or the other).
            sever(strike.target,struck,!severs);
            spdlog::info("PHYSICAL_MELEE sever: target={:08X} limb={} lethal={} crushed={}",strike.target->GetFormID(),struck,context.lethal,!severs);
        }else if((strike.sever&&struck!=0)||(strike.crush&&isHeadLimb(struck)))
            spdlog::info("PHYSICAL_MELEE sever stopped by armor: target={:08X} limb={}",strike.target->GetFormID(),struck);
        return context.applied;
    }
    void report() {
        const auto rejected=blocked.exchange(0,std::memory_order_relaxed),errors=failed.exchange(0,std::memory_order_relaxed);
        // A fault is told to everyone; the count of suppressed swings is the developer profiler's (DebugProfile).
        if(errors)spdlog::warn("Physical melee: {} native hit calls failed",errors);
        if(rejected&&profile::enabled.load(std::memory_order_relaxed))spdlog::info("PHYSICAL_MELEE native attempts suppressed={} boundaryErrors={}",rejected,errors);
    }
}
