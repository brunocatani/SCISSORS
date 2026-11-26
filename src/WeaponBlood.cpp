#include "WeaponBlood.h"
#include "SurfacePaint.h"
#include <ROCK/TransformMath.h>
#include <RE/Bethesda/Events.h>
#include <RE/Bethesda/PlayerCharacter.h>
#include <REL/Relocation.h>
#include <spdlog/spdlog.h>
#include <Windows.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <mutex>

namespace scissors::weapon_blood {
    namespace {
        namespace math=rock::transform_math;
        using Key=surface_paint::ItemKey;
        using Vec=RE::NiPoint3;
        constexpr std::uint32_t kPlayer=0x14;

        // ---- Natives (FO4VR 1.2.72; the bytes PAPER and DIAMOND check) ----
        // ExtraDataList: read the unique ID and its owner (98830), write them
        // (98880); a reference's next unique ID (3E3A10). The unique-ID change
        // packet is built at 420360 and dispatched through the source 42CA50
        // returns; ContainerChanged's packet at 41D940, its source from 42ABB0.
        constexpr std::uintptr_t kReadUnique=0x98830,kWriteUnique=0x98880,kNextUnique=0x3E3A10;
        constexpr std::uintptr_t kIdentityPacket=0x420360,kIdentitySource=0x42CA50,kContainerPacket=0x41D940,kContainerSource=0x42ABB0;
        constexpr std::array<std::uint8_t,13> kReadBytes{0x48,0x89,0x5C,0x24,0x08,0x57,0x48,0x83,0xEC,0x20,0x48,0x8B,0xFA};
        constexpr std::array<std::uint8_t,15> kWriteBytes{0x48,0x89,0x5C,0x24,0x10,0x48,0x89,0x6C,0x24,0x18,0x56,0x41,0x56,0x41,0x57};
        constexpr std::array<std::uint8_t,12> kNextBytes{0x4C,0x8B,0xDC,0x53,0x56,0x57,0x48,0x83,0xEC,0x60,0x33,0xF6};
        constexpr std::array<std::uint8_t,17> kIdentityPacketBytes{0x48,0x83,0xEC,0x38,0x8B,0x44,0x24,0x60,0x89,0x54,0x24,0x20,0x44,0x89,0x4C,0x24,0x24};
        constexpr std::array<std::uint8_t,10> kIdentitySourceBytes{0x48,0x83,0xEC,0x28,0x8B,0x05,0x8E,0xDA,0x60,0x05};
        constexpr std::array<std::uint8_t,16> kContainerPacketBytes{0x48,0x83,0xEC,0x48,0x8B,0x44,0x24,0x70,0x89,0x4C,0x24,0x20,0x89,0x54,0x24,0x24};
        constexpr std::array<std::uint8_t,10> kContainerSourceBytes{0x48,0x83,0xEC,0x28,0x8B,0x05,0x4E,0xE5,0x60,0x05};
        std::uintptr_t base{};
        bool identityReady{};
        template<std::size_t N> bool bytesAt(std::uintptr_t rva,const std::array<std::uint8_t,N>& bytes) {
            const bool same=std::memcmp(reinterpret_cast<const void*>(base+rva),bytes.data(),N)==0;
            if(!same)spdlog::error("Weapon blood: native bytes differ at {:X}",rva);
            return same;
        }
        // The packet 420360 builds (DIAMOND's layout).
        struct IdentityEvent {std::uint32_t oldOwner{},newOwner{},weapon{};std::uint16_t oldId{},newId{};};
        static_assert(sizeof(IdentityEvent)==16&&offsetof(IdentityEvent,oldId)==12);
        // A ContainerChanged that may move a weapon into a container (the item, its
        // reference, the containers and the count), filtered on the game thread.
        struct Pickup {std::uint32_t weapon{},reference{},container{},unique{},from{},count{};};
        struct Touch {std::uint32_t target{},hand{};Vec point{};};

        // ---- Queues: values only, filled on any thread ----
        std::mutex lock;
        std::array<Wound,32> wounds{};std::size_t woundCount{};
        std::array<Touch,32> touches{};std::size_t touchCount{};
        std::array<IdentityEvent,256> identities{};std::size_t identityCount{};
        std::array<Pickup,64> pickups{};std::size_t pickupCount{};
        std::uint64_t queueFull{};

        struct Sinks : RE::BSTEventSink<IdentityEvent>,RE::BSTEventSink<RE::TESContainerChangedEvent> {
            RE::BSEventNotifyControl ProcessEvent(const IdentityEvent& value,RE::BSTEventSource<IdentityEvent>*) noexcept override {
                std::scoped_lock guard(lock);
                if(identityCount<identities.size())identities[identityCount++]=value;else ++queueFull;
                return RE::BSEventNotifyControl::kContinue;
            }
            RE::BSEventNotifyControl ProcessEvent(const RE::TESContainerChangedEvent& value,RE::BSTEventSource<RE::TESContainerChangedEvent>*) noexcept override {
                if(!value.newContainerFormID||(value.newContainerFormID!=kPlayer&&!value.referenceFormID))return RE::BSEventNotifyControl::kContinue;
                std::scoped_lock guard(lock);
                if(pickupCount<pickups.size())pickups[pickupCount++]={value.baseObjectFormID,value.referenceFormID,value.newContainerFormID,value.uniqueID,
                    value.oldContainerFormID,static_cast<std::uint32_t>(value.itemCount)};else ++queueFull;
                return RE::BSEventNotifyControl::kContinue;
            }
        };
        Sinks sinks; // resident: the engine's sources keep it until the game ends

        // ---- Report (game thread) ----
        // hand*: the hand rules' events that laid blood (knuckles, touches,
        // holds, guard) and the marks they laid; handsDry: touches and holds
        // where no fresh blood lay.
        struct Counts {std::uint64_t wounds{},marks{},noIdentity{},notHeld{},noNode{},rekeyed{},pickedUp{},pickupRefused{},
            knuckles{},touched{},held{},guard{},handMarks{},handsDry{};} counts;
        std::uint64_t lastReport{};
        void report() {
            const auto now=GetTickCount64();
            if(now-lastReport<5000)return;
            lastReport=now;
            if(!counts.wounds&&!counts.rekeyed&&!counts.pickedUp&&!counts.pickupRefused&&!counts.knuckles&&!counts.touched&&!counts.held&&!counts.guard&&
                !counts.handMarks&&!counts.handsDry&&!queueFull)return;
            spdlog::info("WEAPON_BLOOD wounds={} marks={} noIdentity={} notHeld={} noNode={} identityMoves={} pickups={} pickupsRefused={} "
                "hands: knuckles={} touches={} holds={} guard={} marks={} dry={} queueFull={}",
                counts.wounds,counts.marks,counts.noIdentity,counts.notHeld,counts.noNode,counts.rekeyed,counts.pickedUp,counts.pickupRefused,
                counts.knuckles,counts.touched,counts.held,counts.guard,counts.handMarks,counts.handsDry,queueFull);
            counts={};queueFull=0;
        }

        // ---- The held weapon (game thread) ----
        RE::EquippedItem* equippedItem(RE::PlayerCharacter& player,std::uint32_t slot) {
            auto* process=player.currentProcess;auto* data=process?process->middleHigh:nullptr;
            if(!data||data->equippedItems.empty()||data->equippedItems.size()>8)return nullptr;
            for(auto& item:data->equippedItems)
                if(item.equipIndex.index==slot&&item.item.object&&item.item.object->formType==RE::ENUM_FORM_ID::kWEAP&&item.data)return &item;
            return nullptr;
        }
        using Read=void(*)(RE::ExtraDataList*,std::uint16_t*,std::uint32_t*);
        using Write=void(*)(RE::ExtraDataList*,std::uint16_t,std::uint32_t);
        using Next=std::uint16_t(*)(RE::TESObjectREFR*);
        // A stack's unique ID, given one from the allocator when assign is set and it has none.
        Key keyOf(RE::PlayerCharacter& player,RE::ExtraDataList* extra,std::uint32_t weapon,bool assign) {
            std::uint16_t unique{};std::uint32_t owner{};
            reinterpret_cast<Read>(base+kReadUnique)(extra,&unique,&owner);
            if(!unique&&assign) {
                unique=reinterpret_cast<Next>(base+kNextUnique)(&player);
                if(!unique)return {};
                reinterpret_cast<Write>(base+kWriteUnique)(extra,unique,player.GetFormID());
                player.AddChange(0x20);
                reinterpret_cast<Read>(base+kReadUnique)(extra,&unique,&owner);
            }
            if(!unique)return {};
            return {weapon,owner,unique};
        }
        // The equipped stack of the item in slot (PAPER's rule): the equipped
        // stack whose instance data is the equipped item's, of count 1, or the
        // only equipped stack when it has count 1. Anything else: none.
        Key heldIdentity(RE::PlayerCharacter& player,RE::EquippedItem& item,bool assign) {
            auto* list=player.inventoryList;
            if(!identityReady||!list||list->data.size()>65535)return {};
            RE::BSTSmartPointer<RE::ExtraDataList> extra,only;
            std::uint32_t equipped{},exact{},onlyCount{};
            {
                const RE::BSAutoReadLock guard{list->rwLock};
                for(const auto& entry:list->data) {
                    if(entry.object!=item.item.object)continue;
                    std::uint32_t visited{};
                    for(auto* stack=entry.stackData.get();stack&&visited++<65535;stack=stack->nextStack.get()) {
                        if(!stack->IsEquipped())continue;
                        ++equipped;only=stack->extra;onlyCount=stack->count;
                        if(stack->extra&&item.item.instanceData&&stack->count==1) {
                            const auto* instance=stack->extra->GetByType<RE::ExtraInstanceData>();
                            if(instance&&instance->data.get()==item.item.instanceData.get()){extra=stack->extra;++exact;}
                        }
                    }
                }
            }
            if(!extra&&equipped==1&&onlyCount==1)extra=only;
            if(exact>1||!extra)return {};
            return keyOf(player,extra.get(),item.item.object->GetFormID(),assign);
        }
        // The only stack of weapon the player carries, when it is one item.
        Key soleStack(RE::PlayerCharacter& player,std::uint32_t weapon) {
            auto* list=player.inventoryList;
            if(!identityReady||!list||list->data.size()>65535)return {};
            RE::BSTSmartPointer<RE::ExtraDataList> extra;
            std::uint32_t stacks{},count{};
            {
                const RE::BSAutoReadLock guard{list->rwLock};
                for(const auto& entry:list->data) {
                    if(!entry.object||entry.object->GetFormID()!=weapon)continue;
                    std::uint32_t visited{};
                    for(auto* stack=entry.stackData.get();stack&&visited++<65535;stack=stack->nextStack.get()){++stacks;count=stack->count;extra=stack->extra;}
                }
            }
            if(stacks!=1||count!=1||!extra)return {};
            return keyOf(player,extra.get(),weapon,true);
        }
        struct Held {
            std::uint32_t form{};Key key{};std::uint64_t checked{};
            RE::NiNode* skeleton{};RE::NiPointer<RE::NiAVObject> node;
        } held;
        constexpr std::uint64_t kHeldCheckMs=500;
        // The first-person skeleton's Weapon node, which ROCK places at the
        // weapon's pose each frame: weapon space is its frame.
        RE::NiAVObject* weaponNode(RE::PlayerCharacter& player) {
            auto* skeleton=player.firstPerson3D.get();
            if(skeleton!=held.skeleton||!held.node||!held.node->parent) {
                held.skeleton=skeleton;
                held.node.reset(skeleton?skeleton->GetObjectByName(RE::BSFixedString("Weapon")):nullptr);
            }
            return held.node.get();
        }

        // ---- Where blood goes (weapon space) ----
        // Stab: the coat's radius takes in the blade's whole cross-section
        // (half its diagonal) plus kCoatMargin; a first touch coats at least
        // kStabLeast. Cut: a smear kCutHalf either side of each strike, along
        // the struck edge, kCutShare of the blade's width round it (no less
        // than kCutLeast). Blunt: a splat kSplat plus kSplatGrowth at full
        // severity.
        constexpr float kCoatMargin=0.15f,kStabLeast=1.5f,kStabStrength=0.95f;
        constexpr float kCutHalf=1.0f,kCutShare=0.45f,kCutLeast=0.3f,kCutMost=1.2f,kCutStrength=0.8f;
        constexpr float kSplat=0.9f,kSplatGrowth=0.8f,kSplatStrength=0.7f,kWetEnough=0.15f,kWetReach=3.0f;
        // A swing's span along the blade (distance from the tip, negative
        // toward the guard) and the edge it struck with, so each strike of the
        // swing lays the smear from its first contact to its latest.
        struct SwingSpan {std::uint32_t swing{};float low{},high{};float side{};};
        std::array<SwingSpan,8> spans{};std::size_t nextSpan{};
        SwingSpan& spanOf(std::uint32_t swing,float at,float side) {
            for(auto& s:spans)if(swing&&s.swing==swing){s.low=std::min(s.low,at);s.high=std::max(s.high,at);return s;}
            auto& s=spans[nextSpan++%spans.size()];
            s={swing,at,at,side};
            return s;
        }
        Vec add(const Vec& a,const Vec& b){return {a.x+b.x,a.y+b.y,a.z+b.z};}
        Vec sub(const Vec& a,const Vec& b){return {a.x-b.x,a.y-b.y,a.z-b.z};}
        Vec mul(const Vec& a,float s){return {a.x*s,a.y*s,a.z*s};}
        float dot(const Vec& a,const Vec& b){return a.x*b.x+a.y*b.y+a.z*b.z;}

        std::size_t lay(const Wound& w,const Key& key,RE::NiAVObject* node) {
            const auto& m=w.mark;
            const auto& frame=node->world;
            if(!(frame.scale>1e-4f)||!std::isfinite(frame.scale))return 0;
            // Weapon space is the Weapon node's own frame, which coatItem takes.
            const auto coat=[&](const Vec& from,const Vec& to,float radius,float strength) {
                return surface_paint::coatItem(key,node,from,to,radius,strength,true);
            };
            if(w.kind==Kind::Stab&&m.blade) {
                // The depth is in game units, the blade in weapon space.
                const float depth=w.phase==native_melee::Phase::Skewer?m.length:std::clamp(std::max(w.depth/frame.scale,kStabLeast),0.0f,m.length);
                return coat(m.tip,sub(m.tip,mul(m.axis,depth)),0.5f*std::hypot(m.width,m.thickness)+kCoatMargin,kStabStrength);
            }
            if(w.kind==Kind::Cut&&m.blade) {
                const float at=std::clamp(dot(sub(m.contact,m.tip),m.axis),-m.length,0.0f);
                const Vec line=add(m.tip,mul(m.axis,at));
                const float side=dot(sub(m.contact,line),m.edge)<0.0f?-1.0f:1.0f;
                const auto& span=spanOf(w.swing,at,side);
                const float high=std::min(span.high+kCutHalf,0.0f),low=std::max(span.low-kCutHalf,-m.length);
                const Vec edge=mul(m.edge,span.side*0.5f*m.width);
                return coat(add(add(m.tip,mul(m.axis,high)),edge),add(add(m.tip,mul(m.axis,low)),edge),std::clamp(kCutShare*m.width,kCutLeast,kCutMost),kCutStrength);
            }
            // A blunt face, a bash, or a blade whose profile is unknown: where it struck.
            const float severity=std::clamp(w.severity,0.0f,1.0f);
            return coat(m.contact,m.contact,kSplat+kSplatGrowth*severity,kSplatStrength+(1.0f-kSplatStrength)*severity);
        }

        // ---- The player's hands ----
        // Every hand mark lies on his skin within kHandReach of where it
        // happened. Knuckles: kKnuckleRadius, plus kKnuckleGrowth at full
        // severity. Touch and hold: fresh blood of wet w (at least kWetEnough)
        // lays kTouchRadius plus kTouchGrowth w, strength kTouchStrength up to
        // 1 at w = 1; a hand takes one touch every kTouchEveryMs, a hold one
        // every kHoldEveryMs. Guard: a stab past kGuardShare of the blade's
        // length lays kGuardRadius at kGuardStrength within kGuardReach of the
        // guard, where the weapon hand grips.
        constexpr float kHandReach=2.5f,kKnuckleRadius=1.0f,kKnuckleGrowth=0.6f,kKnuckleStrength=0.7f;
        constexpr float kTouchRadius=0.9f,kTouchGrowth=0.8f,kTouchStrength=0.4f;
        constexpr std::uint64_t kTouchEveryMs=250,kHoldEveryMs=500;
        constexpr float kGuardShare=0.9f,kGuardRadius=1.2f,kGuardStrength=0.45f,kGuardReach=3.0f;
        struct HandClock {std::uint64_t touched{},held{};};
        std::array<HandClock,2> handClocks{};
        RE::Actor* actorOf(std::uint32_t id) {
            auto* form=id&&id!=kPlayer?RE::TESForm::GetFormByID(id):nullptr;
            return form?form->As<RE::Actor>():nullptr;
        }
        void wetHand(RE::PlayerCharacter& player,RE::Actor& target,const Vec& point,std::uint64_t& counter) {
            const float wet=surface_paint::wetBloodAt(target,point,kWetReach);
            if(wet<kWetEnough){++counts.handsDry;return;}
            counts.handMarks+=surface_paint::handSoak(player,point,kHandReach,kTouchRadius+kTouchGrowth*wet,kTouchStrength+(1.0f-kTouchStrength)*wet);
            ++counter;
        }
        void knuckles(RE::PlayerCharacter& player,const Wound& w) {
            if(!w.split) {
                auto* target=actorOf(w.target);
                if(!target||surface_paint::wetBloodAt(*target,w.point,kWetReach)<kWetEnough)return;
            }
            const float severity=std::clamp(w.severity,0.0f,1.0f);
            counts.handMarks+=surface_paint::handSoak(player,w.point,kHandReach,kKnuckleRadius+kKnuckleGrowth*severity,kKnuckleStrength+(1.0f-kKnuckleStrength)*severity);
            ++counts.knuckles;
        }
        void guardBlood(RE::PlayerCharacter& player,const Wound& w,RE::NiAVObject* node) {
            const auto& m=w.mark;const auto& frame=node->world;
            if(w.kind!=Kind::Stab||!m.blade||!(frame.scale>1e-4f))return;
            if(w.phase!=native_melee::Phase::Skewer&&w.depth/frame.scale<kGuardShare*m.length)return;
            const auto at=math::localPointToWorld(frame,sub(m.tip,mul(m.axis,m.length)));
            counts.handMarks+=surface_paint::handSoak(player,at,kGuardReach,kGuardRadius,kGuardStrength);
            ++counts.guard;
        }
        // Touches queued since the last update, and every hand ROCK says holds an NPC by his surface.
        void touchesAndHolds(Services& services,RE::PlayerCharacter& player,std::uint64_t now) {
            std::array<Touch,32> batch{};std::size_t count{};
            {std::scoped_lock guard(lock);count=touchCount;std::copy_n(touches.begin(),count,batch.begin());touchCount=0;}
            for(std::size_t i=0;i<count;++i) {
                const auto& t=batch[i];
                auto& clock=handClocks[t.hand&1];
                if(now-clock.touched<kTouchEveryMs)continue;
                auto* target=actorOf(t.target);
                if(!target)continue;
                clock.touched=now;
                wetHand(player,*target,t.point,counts.touched);
            }
            if(!services.grab)return;
            namespace grab=rock::api::grab;
            for(std::uint32_t h=0;h<2;++h) {
                auto& clock=handClocks[h];
                if(now-clock.held<kHoldEveryMs)continue;
                grab::HandInteractionState state{};
                if(services.grab->getHandInteractionState(services.owner,h==0?rock::api::Hand::Right:rock::api::Hand::Left,&state)!=Status::Ok)continue;
                const auto has=[&](grab::HandInteractionFlag f){return (state.flags&static_cast<std::uint32_t>(f))!=0;};
                static std::array<std::uint64_t,2> traced{};
                if(has(grab::HandInteractionFlag::Valid)&&state.phase!=grab::HandInteractionPhase::Idle&&now-traced[h]>=2000) {
                    // Trace (hand blood): what ROCK reports while a hand interacts.
                    traced[h]=now;
                    spdlog::info("HAND_TRACE hold: hand={} phase={} flags={:08X} target={:08X} actor={}",h,static_cast<int>(state.phase),state.flags,state.targetFormId,actorOf(state.targetFormId)!=nullptr);
                }
                if(!has(grab::HandInteractionFlag::Valid)||state.phase!=grab::HandInteractionPhase::Holding||!has(grab::HandInteractionFlag::SurfaceAnchorValid))continue;
                auto* target=actorOf(state.targetFormId);
                if(!target)continue;
                clock.held=now;
                wetHand(player,*target,fromApi(state.surfaceAnchorGame),counts.held);
            }
        }

        void applyIdentities(RE::PlayerCharacter& player) {
            std::array<IdentityEvent,256> moved{};std::size_t movedCount{};
            std::array<Pickup,64> picked{};std::size_t pickedCount{};
            {
                std::scoped_lock guard(lock);
                movedCount=identityCount;std::copy_n(identities.begin(),movedCount,moved.begin());identityCount=0;
                pickedCount=pickupCount;std::copy_n(pickups.begin(),pickedCount,picked.begin());pickupCount=0;
            }
            const auto isWeapon=[](std::uint32_t id){auto* form=id?RE::TESForm::GetFormByID(id):nullptr;return form&&form->formType==RE::ENUM_FORM_ID::kWEAP;};
            for(std::size_t i=0;i<movedCount;++i) {
                const auto& e=moved[i];
                const Key from{e.weapon,e.oldOwner,e.oldId},to{e.weapon,e.newOwner,e.newId};
                if(isWeapon(e.weapon))spdlog::info("WEAPON_TRACE identity: weapon {:08X} {:08X}/{} -> {:08X}/{} painted={}",e.weapon,e.oldOwner,e.oldId,e.newOwner,e.newId,
                    surface_paint::itemPainted(from));
                if(!from.valid()||!to.valid()||from==to||!surface_paint::itemPainted(from))continue;
                surface_paint::rekeyItem(from,to);++counts.rekeyed;
                spdlog::info("Weapon blood: weapon {:08X} moved from {:08X}/{} to {:08X}/{}",e.weapon,e.oldOwner,e.oldId,e.newOwner,e.newId);
                if(held.key==from)held.checked=0;
            }
            for(std::size_t i=0;i<pickedCount;++i) {
                const auto& p=picked[i];
                if(!isWeapon(p.weapon))continue;
                std::array<Key,4> left{};
                const auto leftCount=surface_paint::droppedItems(p.weapon,left.data(),left.size());
                spdlog::info("WEAPON_TRACE container: weapon {:08X} from {:08X} to {:08X} count={} reference={:08X} unique={} droppedPaint={}",
                    p.weapon,p.from,p.container,p.count,p.reference,p.unique,leftCount);
                if(!p.reference) {
                    // A weapon came into the player's inventory without its reference
                    // named: which dropped copy it was cannot be told, so its blood stays.
                    if(p.container==kPlayer&&leftCount) {
                        ++counts.pickupRefused;
                        spdlog::info("Weapon blood: weapon {:08X} came into the player's inventory but the event names no reference; the blood of {} dropped cop{} stays with {:08X}{}",
                            p.weapon,leftCount,leftCount==1?"y":"ies",left[0].owner,leftCount>1?" and the others":"");
                    }
                    continue;
                }
                if(p.from||p.count!=1)continue;
                const Key dropped{p.weapon,p.reference,0};
                if(!surface_paint::itemPainted(dropped))continue;
                Key to{};
                if(p.unique)to={p.weapon,p.container,p.unique};
                else if(p.container==kPlayer)to=soleStack(player,p.weapon);
                if(!to.valid()) {
                    ++counts.pickupRefused;
                    spdlog::info("Weapon blood: weapon {:08X} from {:08X} picked up but its stack cannot be told apart; its blood stays with the reference",p.weapon,p.reference);
                    continue;
                }
                surface_paint::rekeyItem(dropped,to);++counts.pickedUp;held.checked=0;
                spdlog::info("Weapon blood: weapon {:08X} picked up from {:08X} as {:08X}/{}",p.weapon,p.reference,to.owner,to.unique);
            }
        }
    }

    void install() noexcept {
        try {
            base=REL::Module::get().base();
            identityReady=bytesAt(kReadUnique,kReadBytes)&&bytesAt(kWriteUnique,kWriteBytes)&&bytesAt(kNextUnique,kNextBytes);
            const bool events=identityReady&&bytesAt(kIdentityPacket,kIdentityPacketBytes)&&bytesAt(kIdentitySource,kIdentitySourceBytes)&&
                bytesAt(kContainerPacket,kContainerPacketBytes)&&bytesAt(kContainerSource,kContainerSourceBytes);
            if(!identityReady){spdlog::error("Weapon blood: the item identity natives did not verify; weapons take no blood");return;}
            auto* identitySource=events?reinterpret_cast<RE::BSTEventSource<IdentityEvent>*(*)()>(base+kIdentitySource)():nullptr;
            auto* containerSource=events?reinterpret_cast<RE::BSTEventSource<RE::TESContainerChangedEvent>*(*)()>(base+kContainerSource)():nullptr;
            if(!identitySource||!containerSource) {
                // Without the moves a dropped weapon's blood would follow nothing: no weapon blood at all.
                identityReady=false;
                spdlog::error("Weapon blood: the item identity events did not verify; weapons take no blood");return;
            }
            identitySource->RegisterSink(static_cast<RE::BSTEventSink<IdentityEvent>*>(&sinks));
            containerSource->RegisterSink(static_cast<RE::BSTEventSink<RE::TESContainerChangedEvent>*>(&sinks));
            spdlog::info("Weapon blood: item identity natives verified, identity and pickup events registered");
        }catch(...){identityReady=false;spdlog::error("Weapon blood: install failed; weapons take no blood");}
    }
    void wounded(const Wound& wound) noexcept {
        if(!identityReady&&!wound.hand)return;
        std::scoped_lock guard(lock);
        if(woundCount<wounds.size())wounds[woundCount++]=wound;else ++queueFull;
    }
    void handTouch(std::uint32_t target,const RE::NiPoint3& point,std::uint32_t hand) noexcept {
        std::scoped_lock guard(lock);
        if(touchCount<touches.size())touches[touchCount++]={target,hand,point};else ++queueFull;
    }
    void clearSession() noexcept {
        std::scoped_lock guard(lock);
        woundCount=identityCount=pickupCount=touchCount=0;
        held={};spans={};handClocks={};
    }
    void update(Services& services) noexcept {
        try {
            auto* player=RE::PlayerCharacter::GetSingleton();
            if(!player){surface_paint::heldItem({},nullptr);return;}
            const auto now=GetTickCount64();
            touchesAndHolds(services,*player,now);
            if(identityReady)applyIdentities(*player);
            auto* node=identityReady?weaponNode(*player):nullptr;
            auto* item=identityReady?equippedItem(*player,0):nullptr;
            const std::uint32_t form=item?item->item.object->GetFormID():0;
            if(form!=held.form||now-held.checked>=kHeldCheckMs) {
                held.form=form;held.checked=now;
                held.key=item?heldIdentity(*player,*item,false):Key{};
            }
            surface_paint::heldItem(held.key,node);
            std::array<Wound,32> batch{};std::size_t count{};
            {std::scoped_lock guard(lock);count=woundCount;std::copy_n(wounds.begin(),count,batch.begin());woundCount=0;}
            for(std::size_t i=0;i<count;++i) {
                const auto& w=batch[i];
                if(w.hand){knuckles(*player,w);continue;}
                ++counts.wounds;
                // Only the weapon ROCK's primary slot holds, the one under the Weapon node.
                if(w.slot!=0||!item||w.weaponForm!=form){++counts.notHeld;continue;}
                if(!node){++counts.noNode;continue;}
                guardBlood(*player,w,node);
                if(w.kind==Kind::Blunt&&!w.split) {
                    auto* target=RE::TESForm::GetFormByID(w.target);
                    auto* actor=target?target->As<RE::Actor>():nullptr;
                    if(!actor||surface_paint::wetBloodAt(*actor,w.point,kWetReach)<kWetEnough)continue;
                }
                if(!held.key.valid()) {
                    held.key=heldIdentity(*player,*item,true);
                    surface_paint::heldItem(held.key,node);
                }
                if(!held.key.valid()){++counts.noIdentity;continue;}
                const auto laid=lay(w,held.key,node);
                counts.marks+=laid;surface_paint::countWeaponMarks(static_cast<std::uint32_t>(laid));
                {
                    const auto& m=w.mark;
                    constexpr const char* kKinds[]{"stab","cut","blunt"};
                    spdlog::info("WEAPON_TRACE wound: kind={} phase={} blade={} depth={:.1f} contact=({:.2f},{:.2f},{:.2f}) tip=({:.2f},{:.2f},{:.2f}) axis=({:.2f},{:.2f},{:.2f}) length={:.1f} width={:.2f} laid={}",
                        kKinds[static_cast<std::size_t>(w.kind)],static_cast<int>(w.phase),m.blade,w.depth,m.contact.x,m.contact.y,m.contact.z,m.tip.x,m.tip.y,m.tip.z,
                        m.axis.x,m.axis.y,m.axis.z,m.length,m.width,laid);
                }
            }
            report();
        }catch(...){spdlog::error("Weapon blood: update failed");}
    }
}
