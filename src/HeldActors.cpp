#include "HeldActors.h"
#include "ActiveRagdoll.h"
#include <RE/Fallout.h>
#include <REL/Relocation.h>
#include <spdlog/spdlog.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <string_view>

namespace redux::held_actors {
    namespace {
        using namespace std::string_view_literals;
        namespace grab=rock::api::grab;

        // FO4VR 1.2.72 engine functions, each reached from its Papyrus native
        // (ghidra_fo4vr, raw disassembly); the prologues are checked at load.
        struct Function {std::uintptr_t rva;std::string_view prologue;const char* name;};
        // ObjectReference.PushActorAway -> AIProcess push: queues the native
        // knockdown task (the handoff in ActiveRagdoll gives the actor back).
        constexpr Function kPushActorAway{0xEC82A0,"\x48\x83\xec\x38\x48\x83\x79\x08\x00"sv,"push actor away"};
        // Actor.SendAssaultAlarm body: victim, attacker, flag.
        constexpr Function kAssaultAlarm{0xDD46B0,"\x44\x88\x44\x24\x18\x55\x41\x55\x41\x56"sv,"assault alarm"};
        // Same native, afterwards: process, actor, target, null.
        constexpr Function kStartCombat{0xE8F700,"\x48\x8b\xc4\x53\x56\x57"sv,"start combat"};
        // Actor.EvaluatePackage: actor, 0, reset AI.
        constexpr Function kEvaluatePackage{0xDD0440,"\x40\x53\x56\x57\x48\x83\xec\x60"sv,"evaluate package"};
        // ReferenceAlias.ForceRefTo: quest, alias ID, reference (quest running).
        constexpr Function kForceAlias{0x5C5B70,"\x40\x55\x56\x41\x57\x48\x83\xec\x30"sv,"force alias"};
        // ReferenceAlias.Clear: quest, alias (optional alias).
        constexpr Function kClearAlias{0x5C5A00,"\x48\x85\xd2\x0f\x84\x83\x00\x00\x00"sv,"clear alias"};
        // ObjectReference.Say: speaker, topic, null, speak-as, target, in head.
        constexpr Function kSay{0x1493100,"\x48\x89\x5c\x24\x10\x48\x89\x6c\x24\x18\x56\x57"sv,"say"};
        constexpr Function kFunctions[]{kPushActorAway,kAssaultAlarm,kStartCombat,kEvaluatePackage,kForceAlias,kClearAlias,kSay};

        using PushActorAway=void(*)(RE::AIProcess*,RE::Actor*,const RE::NiPoint3*,float);
        using AssaultAlarm=void(*)(RE::Actor*,RE::Actor*,bool);
        using StartCombat=void(*)(RE::AIProcess*,RE::Actor*,RE::Actor*,void*);
        using EvaluatePackage=void(*)(RE::Actor*,bool,bool);
        using ForceAlias=void(*)(RE::TESQuest*,std::uint32_t,RE::TESObjectREFR*);
        using ClearAlias=void(*)(RE::TESQuest*,RE::BGSBaseAlias*);
        using Say=void(*)(RE::TESObjectREFR*,RE::TESForm*,void*,RE::Actor*,RE::TESObjectREFR*,bool);
        PushActorAway pushActorAway{};AssaultAlarm assaultAlarm{};StartCombat startCombat{};EvaluatePackage evaluatePackage{};
        ForceAlias forceAlias{};ClearAlias clearAlias{};Say say{};
        bool installed{};

        // SCISSORS_Redux.esp: a start-enabled quest whose two optional
        // aliases carry ReduxHeldNpcFollowPlayer (FollowPlayer template,
        // near follow 50-90 units).
        constexpr char kPlugin[]="SCISSORS_Redux.esp";
        constexpr std::uint32_t kEscortQuest=0xB00;
        RE::TESQuest* escort{};
        std::array<RE::BGSBaseAlias*,2> aliases{};
        // Fallout4.esm ActorCollideWithActor topics: the vanilla lines an NPC
        // says when the player bumps into him.
        constexpr std::uint32_t kBumpTopics[]{0x0004789A,0x000711BE};
        // Actor+0x2D0 bit 30: the Papyrus assault native skips starting
        // combat for such actors.
        constexpr std::uint32_t kNoCombatFlag=1u<<30;

        // PLANCK defaults, in seconds unless named otherwise.
        constexpr float kMiffedSeconds=0.2f,kVeryMiffedSeconds=3.5f,kAssaultSeconds=7.0f,kMaxGrabSeconds=20.0f;
        constexpr float kStopDelaySeconds=2.0f,kLineCooldownSeconds=2.5f,kKnockdownGrabSeconds=10.0f;
        constexpr float kYankMetresPerSecond=1.5f,kUnitsPerMetre=70.0f;
        constexpr float kGrabKnockdownHealth=6.0f;
        constexpr float kActionPointsPerSecond=3.0f,kHostileActionPointsPerSecond=10.0f,kHealthInfluence=0.8f;
        // The escort stays while the hand lets go and grabs again.
        constexpr float kReleaseGraceSeconds=1.0f;
        // A held foot or calf this far (horizontally) from the actor's root
        // pulls his leg out from under him: PLANCK's 35-unit bone displacement
        // measured against the standing pose.
        constexpr float kFootYankGame=50.0f,kFootYankCooldownSeconds=2.0f,kPendingKnockSeconds=0.3f;
        constexpr std::string_view kFootBones[]{"LLeg_Foot"sv,"RLeg_Foot"sv,"LLeg_Calf"sv,"RLeg_Calf"sv};

        constexpr rock::api::Hand handOf(std::size_t index){return index==0?rock::api::Hand::Right:rock::api::Hand::Left;}
        float length(const RE::NiPoint3& v){return std::sqrt(v.x*v.x+v.y*v.y+v.z*v.z);}
        float healthFraction(RE::Actor* actor) {
            auto* values=RE::ActorValue::GetSingleton();if(!values||!values->health)return 1.0f;
            const float base=actor->GetPermanentActorValue(*values->health);
            return base>0.0f?std::clamp(actor->GetActorValue(*values->health)/base,0.0f,1.0f):1.0f;
        }
        bool footBone(Services& api,std::uint32_t body) {
            havok::BodySample sample{};
            if(!api.read(body,sample)||!sample.identity.ownerNode)return false;
            const std::string_view name=reinterpret_cast<RE::NiAVObject*>(sample.identity.ownerNode)->name.c_str();
            return std::ranges::find(kFootBones,name)!=std::end(kFootBones);
        }
        bool footPulled(Services& api,std::uint32_t body,RE::Actor* actor) {
            havok::BodySample sample{};if(!api.read(body,sample))return false;
            const auto root=actor->GetPosition();const float x=sample.world.translate.x-root.x,y=sample.world.translate.y-root.y;
            return x*x+y*y>kFootYankGame*kFootYankGame;
        }
        RE::Actor* liveActor(std::uint32_t form) {
            auto* object=form?RE::TESForm::GetFormByID(form):nullptr;auto* actor=object?object->As<RE::Actor>():nullptr;
            return actor&&!actor->IsDeleted()&&!actor->IsDisabled()&&!actor->IsDead(false)&&actor->Get3D()?actor:nullptr;
        }
    }

    bool install() {
        if(installed)return true;
        const auto base=REL::Module::get().base();
        for(const auto& function:kFunctions)
            if(std::memcmp(reinterpret_cast<const void*>(base+function.rva),function.prologue.data(),function.prologue.size())!=0) {
                spdlog::error("Held NPC binary preflight failed at {} (0x{:X}); held NPCs stay unaffected",function.name,function.rva);return false;
            }
        pushActorAway=reinterpret_cast<PushActorAway>(base+kPushActorAway.rva);assaultAlarm=reinterpret_cast<AssaultAlarm>(base+kAssaultAlarm.rva);
        startCombat=reinterpret_cast<StartCombat>(base+kStartCombat.rva);evaluatePackage=reinterpret_cast<EvaluatePackage>(base+kEvaluatePackage.rva);
        forceAlias=reinterpret_cast<ForceAlias>(base+kForceAlias.rva);clearAlias=reinterpret_cast<ClearAlias>(base+kClearAlias.rva);
        say=reinterpret_cast<Say>(base+kSay.rva);
        installed=true;spdlog::info("Held NPC behaviour ready: push, assault alarm, combat, package, alias and dialogue functions verified");return true;
    }
    void bindPlugin() {
        escort=nullptr;aliases={};
        auto* data=RE::TESDataHandler::GetSingleton();
        auto* quest=data&&data->LookupModByName(kPlugin)?data->LookupForm<RE::TESQuest>(kEscortQuest,kPlugin):nullptr;
        if(!quest||quest->aliases.size()<aliases.size()){spdlog::error("{} escort quest {:06X} missing; held NPCs will not follow",kPlugin,kEscortQuest);return;}
        for(std::size_t i=0;i<aliases.size();++i)aliases[i]=quest->aliases[static_cast<std::uint32_t>(i)];
        escort=quest;spdlog::info("Held NPC escort bound: quest {:08X} with {} aliases",quest->GetFormID(),aliases.size());
    }

    Runtime::Held* Runtime::find(std::uint32_t form) noexcept {
        for(auto& held:_held)if(held.form==form)return &held;
        return nullptr;
    }
    void Runtime::follow(Held& held,bool on) noexcept {
        if(!escort||on==(held.alias>=0))return;
        auto* actor=liveActor(held.form);
        if(on) {
            // The quest must be running (StartGameEnabled) to take a reference.
            if(!actor||!(escort->data.flags&1))return;
            int free=0;for(const auto& other:_held)if(other.alias==free)free=1;
            for(const auto& other:_held)if(other.alias==free)return;
            forceAlias(escort,aliases[free]->aliasID,actor);evaluatePackage(actor,false,false);held.alias=free;_aliasesFilled=true;
        } else {
            clearAlias(escort,aliases[held.alias]);held.alias=-1;
            if(actor)evaluatePackage(actor,false,false);
        }
        spdlog::info("Held NPC {:08X} {} the player",held.form,on?"follows":"stops following");
    }
    void Runtime::knockDown(RE::Actor* actor,const RE::NiPoint3& direction,float force,const char* reason) noexcept {
        auto* process=actor?actor->currentProcess:nullptr;if(!process)return;
        RE::NiPoint3 away{direction.x,direction.y,0.0f};float size=length(away);
        if(size<1e-3f){const auto player=RE::PlayerCharacter::GetSingleton()->GetPosition(),self=actor->GetPosition();away={self.x-player.x,self.y-player.y,0.0f};size=length(away);}
        if(size>1e-3f)away*=1.0f/size;
        // The push comes from behind the motion, so he falls along it.
        const auto self=actor->GetPosition();const RE::NiPoint3 source{self.x-away.x*100.0f,self.y-away.y*100.0f,self.z};
        pushActorAway(process,actor,&source,force);
        if(auto* held=find(actor->GetFormID()))held->grabbedSeconds=(std::min)(held->grabbedSeconds+kKnockdownGrabSeconds,kMaxGrabSeconds);
        spdlog::info("Held NPC {:08X} knocked down: {} force={:.1f}",actor->GetFormID(),reason,force);
    }
    void Runtime::releaseHand(Services& api,const grab::HandInteractionState& state) noexcept {
        grab::ForceReleaseRequest request{};request.hand=state.hand;request.targetFormId=state.targetFormId;request.targetBodyId=state.primaryBodyId;
        request.worldGeneration=state.worldGeneration;request.skeletonGeneration=state.skeletonGeneration;request.providerGeneration=state.providerGeneration;
        std::uint64_t command{};const auto status=api.grab->requestForceRelease(api.owner,&request,&command);
        if(status!=Status::Ok)spdlog::warn("Held NPC release refused: hand={} status={}",static_cast<unsigned>(state.hand),static_cast<unsigned>(status));
    }
    void Runtime::clear() noexcept {
        // Clearing an empty alias is a no-op in the engine.
        if(escort&&_aliasesFilled)for(auto* alias:aliases)clearAlias(escort,alias);
        _aliasesFilled=false;_held={};_hands={};_footCooldown=0;
    }
    void Runtime::loaded() noexcept {_aliasesFilled=true;clear();}

    void Runtime::update(Services& api,const ni::Frame& frame) {
        auto* player=RE::PlayerCharacter::GetSingleton();
        if(!installed||!api.grab||!api.hands||!api.settings.activeRagdoll||!frame.worldReady||!player){clear();return;}
        if(frame.menuBlocked)return;
        const float delta=std::isfinite(frame.deltaSeconds)?std::clamp(frame.deltaSeconds,0.0f,0.1f):0.0f;
        _footCooldown=(std::max)(0.0f,_footCooldown-delta);
        for(auto& held:_held)held.hands=0;

        // Hand motion relative to the player body: PLANCK's room-space speed.
        std::array<grab::HandInteractionState,2> states{};
        const auto origin=player->GetPosition();
        for(std::size_t i=0;i<2;++i) {
            auto& motion=_hands[i];
            rock::api::hands::HandFrame hand{};
            if(api.hands->getHandFrame(api.owner,handOf(i),&hand)==Status::Ok) {
                const auto position=fromApi(hand.transform).translate-origin;
                if(motion.valid&&delta>0.0f){const auto velocity=(position-motion.local)*(1.0f/delta);motion.velocity=motion.velocity*0.5f+velocity*0.5f;}
                motion.local=position;motion.valid=true;
            } else motion={};
            auto& state=states[i];
            const bool holding=api.grab->getHandInteractionState(api.owner,handOf(i),&state)==Status::Ok&&
                (state.flags&static_cast<std::uint32_t>(grab::HandInteractionFlag::Valid))&&state.phase==grab::HandInteractionPhase::Holding;
            auto* actor=holding?liveActor(state.targetFormId):nullptr;
            // Live-limb grabs only: the active ragdoll owns the actor.
            if(actor&&active_ragdoll::owns(actor)) {
                auto* held=find(state.targetFormId);
                if(!held)for(auto& slot:_held)if(!slot.form){slot={};slot.handle=actor->GetHandle();slot.form=state.targetFormId;held=&slot;
                    // PLANCK: a nearly dead actor collapses when grabbed.
                    if(actor->GetActorValue(*RE::ActorValue::GetSingleton()->health)<kGrabKnockdownHealth){releaseHand(api,state);held->pendingKnock=kPendingKnockSeconds;held->knockReason="grabbed at low health";}
                    break;}
                if(held) {
                    held->hands|=1u<<i;
                    if(_footCooldown<=0&&footBone(api,state.primaryBodyId)) {
                        if(footPulled(api,state.primaryBodyId,actor)) {
                            // ROCK lets go first; the push follows once the hold ended.
                            releaseHand(api,state);_footCooldown=kFootYankCooldownSeconds;
                            held->pendingKnock=kPendingKnockSeconds;held->knockReason="foot yank";
                            spdlog::info("Held NPC {:08X} foot yanked",held->form);
                        }
                    }
                }
                motion.heldForm=state.targetFormId;
            } else if(motion.heldForm) {
                // Let go: a fast hand yanks him off his feet.
                const float speed=length(motion.velocity)/kUnitsPerMetre;
                auto* released=liveActor(motion.heldForm);
                if(released&&speed>kYankMetresPerSecond)
                    knockDown(released,motion.velocity,std::clamp((speed-kYankMetresPerSecond)*2.0f,0.0f,4.0f),"yanked on release");
                motion.heldForm=0;
            }
        }

        const auto* values=RE::ActorValue::GetSingleton();
        float actionPoints=0;std::uint32_t costHands=0;
        for(auto& held:_held) {
            if(!held.form)continue;
            auto* actor=liveActor(held.form);
            if(!actor||actor->GetHandle()!=held.handle){follow(held,false);held={};continue;}
            // A pending knockdown pushes once ROCK's hold has ended, so the
            // native ragdoll never takes bodies ROCK still drives.
            if(held.pendingKnock>0) {
                held.pendingKnock-=delta;
                if(held.hands&&held.pendingKnock>0)continue;
                if(!held.hands)knockDown(actor,actor->GetPosition()-player->GetPosition(),0.0f,held.knockReason);
                else spdlog::warn("Held NPC {:08X} {} skipped: the hand did not let go",held.form,held.knockReason);
                held.pendingKnock=0;
            }
            const bool touched=held.hands!=0;
            if(touched){held.releaseGrace=kReleaseGraceSeconds;held.sinceTouched=0;held.grabbedSeconds+=delta;}
            else {held.releaseGrace-=delta;held.sinceTouched+=delta;if(held.sinceTouched>=kStopDelaySeconds)held.grabbedSeconds-=delta;}
            held.grabbedSeconds=std::clamp(held.grabbedSeconds,0.0f,kMaxGrabSeconds);
            const bool teammate=RE::IsPlayerTeammate(*actor);
            const bool hostile=actor->GetHostileToActor(player);
            // Hostile actors fight instead of being led.
            follow(held,(touched||held.releaseGrace>0)&&!hostile);
            if(!teammate) {
                const auto previous=held.mood;
                switch(held.mood) {
                case Mood::Normal:if(!hostile&&held.grabbedSeconds>kMiffedSeconds)held.mood=Mood::Miffed;break;
                case Mood::Miffed:
                    if(held.grabbedSeconds<=kMiffedSeconds)held.mood=Mood::Normal;
                    else if(held.grabbedSeconds>kVeryMiffedSeconds)held.mood=Mood::VeryMiffed;
                    break;
                case Mood::VeryMiffed:
                    if(held.grabbedSeconds<=kVeryMiffedSeconds)held.mood=Mood::Miffed;
                    else if(held.grabbedSeconds>kAssaultSeconds&&!hostile) {
                        assaultAlarm(actor,player,false);
                        if(actor->currentProcess&&!(actor->niFlags.flags&kNoCombatFlag))startCombat(actor->currentProcess,actor,player,nullptr);
                        held.mood=Mood::Assaulted;
                    }
                    break;
                case Mood::Assaulted:if(!hostile){held.grabbedSeconds=0;held.mood=Mood::Normal;}break;
                }
                if(held.mood!=previous)spdlog::info("Held NPC {:08X} mood {} -> {} after {:.1f} s",held.form,static_cast<int>(previous),static_cast<int>(held.mood),held.grabbedSeconds);
                held.sinceLine+=delta;
                if(touched&&!hostile&&(held.mood==Mood::Miffed||held.mood==Mood::VeryMiffed)&&held.sinceLine>=kLineCooldownSeconds) {
                    if(auto* topic=RE::TESForm::GetFormByID(kBumpTopics[held.dialogue?1:0]))say(actor,topic,nullptr,nullptr,player,false);
                    held.dialogue=!held.dialogue;held.sinceLine=0;
                }
                if(touched&&values&&values->health) {
                    const float cost=(hostile?kHostileActionPointsPerSecond:kActionPointsPerSecond)*(healthFraction(actor)*kHealthInfluence+1.0f-kHealthInfluence);
                    actionPoints+=cost;costHands|=held.hands;
                }
            }
            if(!touched&&held.releaseGrace<=0&&held.mood==Mood::Normal&&held.grabbedSeconds<=0){follow(held,false);held={};}
        }

        // PLANCK's grabbed-actor stamina cost, as Action Points.
        if(api.settings.heldNpcActionPoints&&actionPoints>0&&values&&values->actionPoints) {
            player->ModActorValue(RE::ACTOR_VALUE_MODIFIER::kDamage,*values->actionPoints,-actionPoints*delta);
            if(player->GetActorValue(*values->actionPoints)<=0.0f) {
                for(std::size_t i=0;i<2;++i)if(costHands&(1u<<i))releaseHand(api,states[i]);
                spdlog::info("Held NPC dropped: out of Action Points");
            }
        }
    }
}
