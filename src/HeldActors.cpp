#include "HeldActors.h"
#include "Provider.h"
#include "NativeMeleeBridge.h"
#include "ActiveRagdoll.h"
#include "ActorMovement.h"
#include "Profile.h"
#include "ShotStumbles.h"
#include <RE/Fallout.h>
#include <REL/Relocation.h>
#include <spdlog/spdlog.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <string_view>

namespace scissors::held_actors {
    namespace {
        using namespace std::string_view_literals;
        namespace grab=rock::api::grab;

        // FO4VR 1.2.72 engine functions, each reached from its Papyrus native
        // (ghidra_fo4vr, raw disassembly); the prologues are checked at load.
        struct Function {std::uintptr_t rva;std::string_view prologue;const char* name;};
        // Actor.SendAssaultAlarm body: victim, attacker, flag.
        constexpr Function kAssaultAlarm{0xDD46B0,"\x44\x88\x44\x24\x18\x55\x41\x55\x41\x56"sv,"assault alarm"};
        // Same native, afterwards: process, actor, target, null.
        constexpr Function kStartCombat{0xE8F700,"\x48\x8b\xc4\x53\x56\x57"sv,"start combat"};
        // ObjectReference.Say: speaker, topic, null, speak-as, target, in head.
        constexpr Function kSay{0x1493100,"\x48\x89\x5c\x24\x10\x48\x89\x6c\x24\x18\x56\x57"sv,"say"};
        constexpr Function kFunctions[]{kAssaultAlarm,kStartCombat,kSay};

        using AssaultAlarm=void(*)(RE::Actor*,RE::Actor*,bool);
        using StartCombat=void(*)(RE::AIProcess*,RE::Actor*,RE::Actor*,void*);
        using Say=void(*)(RE::TESObjectREFR*,RE::TESForm*,void*,RE::Actor*,RE::TESObjectREFR*,bool);
        AssaultAlarm assaultAlarm{};StartCombat startCombat{};Say say{};
        bool installed{};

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
        // How fast the place the hand wants the held limb moves, smoothed by
        // this share an update: his balance is taken there at that speed.
        constexpr float kWantedVelocitySmoothing=0.2f;
        // A held foot or calf this far (horizontally) from the actor's root
        // pulls his leg out from under him: PLANCK's 35-unit bone displacement
        // measured against the standing pose.
        constexpr float kFootYankGame=50.0f,kFootYankCooldownSeconds=2.0f,kPendingKnockSeconds=0.3f;
        constexpr std::string_view kFootBones[]{"LLeg_Foot"sv,"RLeg_Foot"sv,"LLeg_Calf"sv,"RLeg_Calf"sv};
        // The hand this far from where it took hold (14 cm) pulls with the whole body's give.
        constexpr float kFullPullGame=10.0f;
        // Telemetry: a hold's trace line every tenth of a second, and the limb's way back for this long after it.
        constexpr float kTraceSeconds=0.1f,kRecoveryTraceSeconds=1.5f;

        constexpr rock::api::Hand handOf(std::size_t index){return index==0?rock::api::Hand::Right:rock::api::Hand::Left;}
        float length(const RE::NiPoint3& v){return std::sqrt(v.x*v.x+v.y*v.y+v.z*v.z);}
        float healthFraction(RE::Actor* actor) {
            auto* values=RE::ActorValue::GetSingleton();if(!values||!values->health)return 1.0f;
            const float base=actor->GetPermanentActorValue(*values->health);
            return base>0.0f?std::clamp(actor->GetActorValue(*values->health)/base,0.0f,1.0f):1.0f;
        }
        bool bodyPosition(Services& api,std::uint32_t body,RE::NiPoint3& out) {
            havok::BodySample sample{};if(!api.read(body,sample))return false;
            out=sample.world.translate;return true;
        }
        bool footBone(Services& api,std::uint32_t body) {
            havok::BodySample sample{};
            if(!api.read(body,sample)||!sample.identity.ownerNode)return false;
            const std::string_view name=reinterpret_cast<RE::NiAVObject*>(sample.identity.ownerNode)->name.c_str();
            return std::ranges::find(kFootBones,name)!=std::end(kFootBones);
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
        assaultAlarm=reinterpret_cast<AssaultAlarm>(base+kAssaultAlarm.rva);
        startCombat=reinterpret_cast<StartCombat>(base+kStartCombat.rva);say=reinterpret_cast<Say>(base+kSay.rva);
        installed=true;spdlog::info("Held NPC behaviour ready: assault alarm, combat and dialogue functions verified");return true;
    }

    Runtime::Held* Runtime::find(std::uint32_t form) noexcept {
        for(auto& held:_held)if(held.form==form)return &held;
        return nullptr;
    }
    void Runtime::steer(Services& api,Held& held,RE::Actor* actor,const RE::NiPoint3& player,bool facesPlayer) noexcept {
        if(!actor||!api.balance||!held.hands||!held.wantedValid) {
            if(!held.steerRefused){held.steerRefused=true;spdlog::warn("Held NPC {:08X} is not taken along: no hand position for body {}",held.form,held.body);}
            release(held);return;
        }
        // PLANCK: a held foot stays planted so it can be pulled out from under him.
        if(held.footHeld){release(held);return;}
        const auto root=actor->GetPosition();
        // The hand's wanted place, not the limb's: the limb's joints and the
        // rest of his body decide where it ends up, so it reports a pull late.
        // The rest stays in the world's axes: a rest turning with him would
        // throw the limb around and move him for it.
        if(!held.restValid){held.rest={held.wanted.x-root.x,held.wanted.y-root.y,0.0f};held.restValid=true;}
        // His root belongs where the limb sits at the hand's place as it sat
        // when taken. His balance takes him there (stumbles::Runtime::hold):
        // calm or hostile, whatever he was doing.
        // HeldNpcFacesPlayer: he turns to whoever holds him; otherwise he keeps his facing.
        const float face=std::atan2(player.x-root.x,player.y-root.y);
        // Not held: seated (he stays in his furniture), or no body is free.
        if(!api.balance->hold(actor,stumbles::Holder::Hands,{held.wanted.x-held.rest.x,held.wanted.y-held.rest.y,root.z},held.wantedVelocity,facesPlayer?&face:nullptr)) {
            release(held);return;
        }
        if(!held.steering) {
            held.steering=true;
            spdlog::info("Held NPC {:08X} taken along by the hand: rest offset ({:.0f}, {:.0f})",held.form,held.rest.x,held.rest.y);
        }
    }
    void Runtime::release(Held& held) noexcept {
        if(!held.steering)return;
        held.steering=false;
        spdlog::info("Held NPC {:08X} no longer taken along by the hand",held.form);
    }
    void Runtime::knockDown(RE::Actor* actor,const RE::NiPoint3& direction,float force,const char* reason) noexcept {
        if(!actor||!actor->currentProcess)return;
        if(auto* held=find(actor->GetFormID()))release(*held);
        RE::NiPoint3 away{direction.x,direction.y,0.0f};float size=length(away);
        if(size<1e-3f){const auto player=RE::PlayerCharacter::GetSingleton()->GetPosition(),self=actor->GetPosition();away={self.x-player.x,self.y-player.y,0.0f};size=length(away);}
        if(size>1e-3f)away*=1.0f/size;
        // The push comes from behind the motion, so he falls along it.
        const auto self=actor->GetPosition();const RE::NiPoint3 source{self.x-away.x*100.0f,self.y-away.y*100.0f,self.z};
        if(!movement::knockDown(actor,source,force))return;
        if(auto* held=find(actor->GetFormID()))held->grabbedSeconds=(std::min)(held->grabbedSeconds+kKnockdownGrabSeconds,kMaxGrabSeconds);
        spdlog::info("Held NPC {:08X} knocked down: {} force={:.1f}",actor->GetFormID(),reason,force);
        provider::knockedDown(actor->GetFormID(),force);
    }
    void Runtime::releaseHand(Services& api,const grab::HandInteractionState& state) noexcept {
        grab::ForceReleaseRequest request{};request.hand=state.hand;request.targetFormId=state.targetFormId;request.targetBodyId=state.primaryBodyId;
        request.worldGeneration=state.worldGeneration;request.skeletonGeneration=state.skeletonGeneration;request.providerGeneration=state.providerGeneration;
        std::uint64_t command{};const auto status=api.grab->requestForceRelease(api.owner,&request,&command);
        if(status!=Status::Ok&&status!=Status::RequestQueued)spdlog::warn("Held NPC release refused: hand={} status={}",static_cast<unsigned>(state.hand),static_cast<unsigned>(status));
    }
    void Runtime::clear() noexcept {
        for(auto& held:_held)release(held);
        for(std::uint32_t i=0;i<_hands.size();++i)if(_hands[i].toldForm)provider::released(_hands[i].toldForm,i);
        _held={};_hands={};_footCooldown=0;
    }

    void Runtime::update(Services& api,const ni::Frame& frame) {
        auto* player=RE::PlayerCharacter::GetSingleton();
        if(!installed||!api.grab||!api.hands||!api.settings.loaded||!frame.worldReady||!player){clear();return;}
        if(frame.menuBlocked)return;
        const float delta=std::isfinite(frame.deltaSeconds)?std::clamp(frame.deltaSeconds,0.0f,0.1f):0.0f;
        _footCooldown=(std::max)(0.0f,_footCooldown-delta);
        for(auto& held:_held){held.hands=0;held.wantedValid=false;}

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
            // Events: this hand took a living NPC, or no longer holds the one it had.
            if(const std::uint32_t now=actor?state.targetFormId:0u;now!=motion.toldForm) {
                if(motion.toldForm)provider::released(motion.toldForm,static_cast<std::uint32_t>(i));
                if(now) {
                    havok::BodySample limb{};
                    auto* node=api.read(state.primaryBodyId,limb)?reinterpret_cast<RE::NiAVObject*>(limb.identity.ownerNode):nullptr;
                    provider::held(now,static_cast<std::uint32_t>(i),native_melee::bodyPart(actor,node));
                }
                motion.toldForm=now;
            }
            // Evidence, once per hand and NPC: the hand holds a live NPC the
            // active ragdoll does not drive, so nothing here takes him along.
            if(actor&&!active_ragdoll::owns(actor)&&motion.unownedForm!=state.targetFormId) {
                motion.unownedForm=state.targetFormId;
                spdlog::info("Held NPC {:08X} is in the {} hand but no active ragdoll of his is driven: he is not taken along",state.targetFormId,i==0?"right":"left");
            }
            if(!holding)motion.unownedForm=0;
            // Live-limb grabs only: the active ragdoll owns the actor.
            if(actor&&active_ragdoll::owns(actor)) {
                auto* held=find(state.targetFormId);
                if(!held) {
                    Held* slot=nullptr;
                    for(auto& candidate:_held)if(!candidate.form){slot=&candidate;break;}
                    // Both slots can remember NPCs no hand is on (an assaulted one stays
                    // until he calms down): the one let go longest ago makes room, or the
                    // NPC now in the hand would be neither led nor counted.
                    if(!slot)for(auto& candidate:_held)
                        if(candidate.sinceTouched>0&&!candidate.steering&&candidate.pendingKnock<=0&&(!slot||candidate.sinceTouched>slot->sinceTouched))slot=&candidate;
                    if(slot) {
                        if(slot->form)spdlog::info("Held NPC {:08X} forgotten after {:.1f} s untouched: {:08X} takes his place",slot->form,slot->sinceTouched,state.targetFormId);
                        *slot={};slot->handle=actor->GetHandle();slot->form=state.targetFormId;held=slot;
                        spdlog::info("Held NPC {:08X} taken: body={} hostile={} teammate={} seated={}",slot->form,state.primaryBodyId,actor->GetHostileToActor(player),RE::IsPlayerTeammate(*actor),active_ragdoll::seated(actor));
                        // PLANCK: a nearly dead actor collapses when grabbed.
                        if(actor->GetActorValue(*RE::ActorValue::GetSingleton()->health)<kGrabKnockdownHealth){releaseHand(api,state);held->pendingKnock=kPendingKnockSeconds;held->knockReason="grabbed at low health";}
                    }
                }
                if(held) {
                    // The first hand on him steers; a new limb sets a new rest, and
                    // whether it is a foot (which is never led) goes with the limb.
                    if(!held->hands&&held->body!=state.primaryBodyId) {
                        release(*held);held->body=state.primaryBodyId;held->restValid=false;
                        held->footHeld=footBone(api,state.primaryBodyId);
                    }
                    held->hands|=1u<<i;
                    // How far the hand has drawn away from the limb since it took hold.
                    RE::NiPoint3 limb{};float pull=0.0f,gap=0.0f;
                    if(motion.valid&&bodyPosition(api,state.primaryBodyId,limb)) {
                        const auto handWorld=motion.local+origin;
                        const float apart=length(limb-handWorld);
                        if(motion.gripBody!=state.primaryBodyId) {
                            motion.gripBody=state.primaryBodyId;motion.gripOffset=limb-handWorld;motion.gripDistance=apart;
                            if(held->body==state.primaryBodyId)held->footHeld=footBone(api,state.primaryBodyId);
                        }
                        gap=apart-motion.gripDistance;pull=gap/kFullPullGame;
                        if(held->body==state.primaryBodyId) {
                            const auto wanted=handWorld+motion.gripOffset;
                            if(!held->restValid||delta<=0.0f)held->wantedVelocity={};
                            else held->wantedVelocity+=((wanted-held->wanted)*(1.0f/delta)-held->wantedVelocity)*kWantedVelocitySmoothing;
                            held->wanted=wanted;held->wantedValid=true;
                        }
                    }
                    const float given=active_ragdoll::giveWay(actor,state.primaryBodyId,pull);
                    // Evidence, with telemetry on: how the held limb answers the hand. A limb that
                    // swings against a still hand shows as a gap and a limb speed that keep
                    // changing sign and size; a body that lets go and firms up in turns as a pull
                    // that climbs and falls with them.
                    if(profile::enabled.load(std::memory_order_relaxed)&&(motion.sinceTrace+=delta)>=kTraceSeconds) {
                        motion.sinceTrace=0;
                        havok::BodySample sample{};const bool read=api.read(state.primaryBodyId,sample)&&sample.motionValid;
                        spdlog::info("Held NPC trace: actor={:08X} hand={} body={} gap={:.1f}gu asked={:.2f} pull={:.2f} limb={:.2f}m/s hand={:.2f}m/s steering={}",
                            state.targetFormId,i==0?"right":"left",state.primaryBodyId,gap,pull,given,read?length(sample.linearVelocity)/kUnitsPerMetre:-1.0f,
                            length(motion.velocity)/kUnitsPerMetre,held->steering);
                    }
                    if(_footCooldown<=0&&footBone(api,state.primaryBodyId)) {
                        RE::NiPoint3 foot{};const auto root=actor->GetPosition();
                        if(bodyPosition(api,state.primaryBodyId,foot)&&(foot.x-root.x)*(foot.x-root.x)+(foot.y-root.y)*(foot.y-root.y)>kFootYankGame*kFootYankGame) {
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
                motion.recoverBody=motion.gripBody;motion.recoverForm=motion.heldForm;motion.recoverSeconds=0;
                motion.heldForm=0;motion.gripBody=0;
            }
            // Evidence, with telemetry on: how fast the limb goes back to its pose once let go.
            if(motion.recoverBody&&!holding) {
                motion.recoverSeconds+=delta;
                havok::BodySample sample{};
                if(!profile::enabled.load(std::memory_order_relaxed)||motion.recoverSeconds>kRecoveryTraceSeconds||!api.read(motion.recoverBody,sample)||!sample.motionValid)motion.recoverBody=0;
                else if((motion.sinceTrace+=delta)>=kTraceSeconds) {
                    motion.sinceTrace=0;
                    spdlog::info("Held NPC recovery: actor={:08X} body={} t={:.2f}s limb={:.2f}m/s",motion.recoverForm,motion.recoverBody,motion.recoverSeconds,length(sample.linearVelocity)/kUnitsPerMetre);
                }
            } else if(holding)motion.recoverBody=0;
        }

        const auto* values=RE::ActorValue::GetSingleton();
        float actionPoints=0;std::uint32_t costHands=0;
        for(auto& held:_held) {
            if(!held.form)continue;
            auto* actor=liveActor(held.form);
            if(!actor||actor->GetHandle()!=held.handle){release(held);held={};continue;}
            // A pending knockdown pushes once ROCK's hold has ended, so the
            // native ragdoll never takes bodies ROCK still drives.
            if(held.pendingKnock>0) {
                held.pendingKnock-=delta;release(held);
                if(held.hands&&held.pendingKnock>0)continue;
                if(!held.hands)knockDown(actor,actor->GetPosition()-player->GetPosition(),0.0f,held.knockReason);
                else spdlog::warn("Held NPC {:08X} {} skipped: the hand did not let go",held.form,held.knockReason);
                held.pendingKnock=0;
            }
            const bool touched=held.hands!=0;
            if(touched){held.sinceTouched=0;held.grabbedSeconds+=delta;}
            else {held.restValid=false;held.sinceTouched+=delta;if(held.sinceTouched>=kStopDelaySeconds)held.grabbedSeconds-=delta;}
            held.grabbedSeconds=std::clamp(held.grabbedSeconds,0.0f,kMaxGrabSeconds);
            const bool teammate=RE::IsPlayerTeammate(*actor);
            const bool hostile=actor->GetHostileToActor(player);
            // Calm or hostile, he goes where the hand takes him; a hostile one fights on.
            if(touched)steer(api,held,actor,origin,api.settings.heldNpcFacesPlayer);else release(held);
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
            if(!touched&&held.mood==Mood::Normal&&held.grabbedSeconds<=0)held={};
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
