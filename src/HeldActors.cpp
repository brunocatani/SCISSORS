#include "HeldActors.h"
#include "ActiveRagdoll.h"
#include <RE/Fallout.h>
#include <REL/Relocation.h>
#include <spdlog/spdlog.h>
#include <algorithm>
#include <atomic>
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
        // ObjectReference.Say: speaker, topic, null, speak-as, target, in head.
        constexpr Function kSay{0x1493100,"\x48\x89\x5c\x24\x10\x48\x89\x6c\x24\x18\x56\x57"sv,"say"};
        // IMovementPlannerDirectControl on MovementControllerNPC: take control
        // (flag +0x1A3 switches the controller from movement state 2, path
        // follower and avoiders, to state 8, the Planner Direct Control
        // agent), movement angles, speed, release.
        constexpr Function kDirectAcquire{0xFA78F0,"\x48\x83\xec\x28\x80\x79\x63\x00"sv,"direct control acquire"};
        constexpr Function kDirectAngles{0xFA7970,""sv,"direct control angles"};
        constexpr Function kDirectSpeed{0xFA79F0,""sv,"direct control speed"};
        // Slot 4, face target: the same pitch/roll/heading array; the agent
        // keeps only the heading (+0x70) and flags it set (+0x60 = 1), so he
        // faces it instead of the way he walks (0x140FB9740). Release resets
        // the agent (0x140FB97D0 clears both), so a later grab faces his walk.
        constexpr Function kDirectFace{0xFA7A70,""sv,"direct control face"};
        constexpr Function kDirectRelease{0xFA7AF0,""sv,"direct control release"};
        // The engine's reaction to being bumped (Actor_GetBumpedEx in
        // PLANCK): actor, bumper, large, no dialogue. It gives him a
        // BumpReaction package (type 32), which ends the idle he plays; it
        // refuses while that package is already current. The setter stores
        // the bump direction the reaction plays (middle-high process +0x174).
        constexpr Function kBump{0xDD1880,"\x48\x89\x5c\x24\x10\x48\x89\x74\x24\x18\x57\x41\x54"sv,"bump reaction"};
        constexpr Function kBumpDirection{0xE9BBE0,"\x48\x8b\x41\x10\x48\x85\xc0\x74\x08\xf3\x0f\x11\x88\x74\x01\x00\x00"sv,"bump direction"};
        constexpr Function kFunctions[]{kPushActorAway,kAssaultAlarm,kStartCombat,kSay,kDirectAcquire,kBump,kBumpDirection};

        // MovementControllerNPC vtable and its IMovementPlannerDirectControl
        // vtable (slots 1-3 and 5 above); the engine's own BSFixedString
        // naming that interface for the controller's query (vtable slot 3).
        constexpr std::uintptr_t kControllerVtable=0x2D87B28,kPlannerDirectVtable=0x2D87CB8,kPlannerDirectName=0x5B34840;
        // The controller's movement-mode interface sits 0x18 below planner
        // direct control (+0x128 against +0x140). Its slot 1 forces
        // animation-driven movement (the graph's AnimationDrivenHandler calls
        // it when an idle starts); slot 2 re-selects motion-driven movement
        // by priority, direct control first (MotionDrivenHandler); slot 5
        // reports animation-driven (states 0, 4, 5, 9).
        constexpr std::uintptr_t kMovementModeVtable=0x2D87BB8,kAnimationDrivenQuery=0xFA61E0;
        constexpr std::ptrdiff_t kMovementModeFromPlannerDirect=-0x18;
        constexpr std::size_t kActorMovementController=0x318;
        constexpr std::string_view kPlannerDirectInterface="IMovementPlannerDirectControl"sv;

        using PushActorAway=void(*)(RE::AIProcess*,RE::Actor*,const RE::NiPoint3*,float);
        using AssaultAlarm=void(*)(RE::Actor*,RE::Actor*,bool);
        using StartCombat=void(*)(RE::AIProcess*,RE::Actor*,RE::Actor*,void*);
        using Say=void(*)(RE::TESObjectREFR*,RE::TESForm*,void*,RE::Actor*,RE::TESObjectREFR*,bool);
        using QueryInterface=void*(*)(void*,const RE::BSFixedString*);
        using DirectCall=void(*)(void*);
        using DirectAngles=void(*)(void*,const float*);
        using DirectSpeed=void(*)(void*,float);
        using Bump=void(*)(RE::Actor*,RE::Actor*,bool,bool);
        using BumpDirection=void(*)(RE::AIProcess*,float);
        using ModeQuery=bool(*)(void*);
        PushActorAway pushActorAway{};AssaultAlarm assaultAlarm{};StartCombat startCombat{};Say say{};
        DirectCall directAcquire{},directRelease{};DirectAngles directAngles{},directFace{};DirectSpeed directSpeed{};
        Bump bump{};BumpDirection bumpDirection{};ModeQuery animationDriven{};
        std::uintptr_t controllerVtable{},plannerDirectVtable{},movementModeVtable{};
        const RE::BSFixedString* plannerDirectName{};
        bool installed{};

        // The graph's AnimationDrivenHandler (vtable 0x142D8D028, slot 1:
        // handler, actor, tag; runs on animation worker threads) forces the
        // controller animation-driven when an idle starts, ignoring direct
        // control. His own package restarts its idle a couple of seconds
        // after any bump, so while Redux leads an actor the request is not
        // applied and he stays under direct control. Led actors are
        // published as form IDs for those threads. An idle asks every frame,
        // so held-off requests are only counted, and reported per lead.
        constexpr std::uintptr_t kAnimationDrivenHandlerSlot=0x2D8D028+8,kAnimationDrivenHandle=0xFF1DC0;
        // Grabbed (0, 1) and stabbed (2, 3) actors under direct control.
        std::array<std::atomic<std::uint32_t>,4> ledForms{};
        std::atomic<std::uint32_t> heldOffRequests{};
        using HandlerCall=bool(*)(void*,RE::Actor*,void*);
        HandlerCall animationDrivenOriginal{};
        bool led(std::uint32_t form) {
            for(const auto& slot:ledForms)if(form&&slot.load(std::memory_order_acquire)==form)return true;
            return false;
        }
        bool animationDrivenHandler(void* self,RE::Actor* actor,void* tag) {
            if(actor&&led(actor->GetFormID())){heldOffRequests.fetch_add(1,std::memory_order_relaxed);return true;}
            return animationDrivenOriginal(self,actor,tag);
        }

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
        // Steering (PLANCK's keep-offset on the hand): the actor walks to keep
        // the held limb where it was, relative to his body, when grabbed.
        // Speed in game units per second for each unit of error beyond the
        // dead zone, capped at a run.
        constexpr float kSteerDeadZoneGame=8.0f,kSteerGain=5.0f,kSteerMaxSpeed=350.0f;
        // PLANCK's keepOffsetRetryInterval: an actor whose idle keeps the
        // controller animation-driven is bumped out of it this often.
        constexpr float kIdleBumpSeconds=1.0f;
        // A held foot or calf this far (horizontally) from the actor's root
        // pulls his leg out from under him: PLANCK's 35-unit bone displacement
        // measured against the standing pose.
        constexpr float kFootYankGame=50.0f,kFootYankCooldownSeconds=2.0f,kPendingKnockSeconds=0.3f;
        constexpr std::string_view kFootBones[]{"LLeg_Foot"sv,"RLeg_Foot"sv,"LLeg_Calf"sv,"RLeg_Calf"sv};
        // A stabbed actor is led at most at a walk. Weapon updates that stop
        // arriving for this many updates end the stab.
        constexpr float kStabMaxSpeed=150.0f;
        constexpr std::uint32_t kStabMissingUpdates=2;
        // Stab slowdown: SpeedMult damage while stabbed and this long after
        // the blade left him; a run then covers about a walk.
        constexpr float kStabSlowAmount=60.0f,kStabSlowSeconds=8.0f;
        // Fallout4.esm actor values, checked before use.
        constexpr std::uint32_t kSpeedMultForm=0x000002DA,kCarryWeightForm=0x000002DC;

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
        // Release also reaches dead or knocked actors: their controller keeps the mode.
        RE::Actor* loadedActor(std::uint32_t form,RE::ObjectRefHandle handle) {
            auto* object=form?RE::TESForm::GetFormByID(form):nullptr;auto* actor=object?object->As<RE::Actor>():nullptr;
            return actor&&!actor->IsDeleted()&&actor->GetHandle()==handle?actor:nullptr;
        }
        RE::Actor* liveActor(std::uint32_t form) {
            auto* object=form?RE::TESForm::GetFormByID(form):nullptr;auto* actor=object?object->As<RE::Actor>():nullptr;
            return actor&&!actor->IsDeleted()&&!actor->IsDisabled()&&!actor->IsDead(false)&&actor->Get3D()?actor:nullptr;
        }
        // The actor's planner direct-control interface, or null when his
        // movement controller is missing or not an NPC controller.
        void* plannerDirect(RE::Actor* actor) {
            auto* controller=*reinterpret_cast<void**>(reinterpret_cast<std::byte*>(actor)+kActorMovementController);
            if(!controller||*static_cast<std::uintptr_t*>(controller)!=controllerVtable)return nullptr;
            const auto query=reinterpret_cast<QueryInterface>((*static_cast<std::uintptr_t**>(controller))[3]);
            auto* direct=query(controller,plannerDirectName);
            return direct&&*static_cast<std::uintptr_t*>(direct)==plannerDirectVtable?direct:nullptr;
        }
        // Heading (radians, FO4: forward = (sin h, cos h)) and local axes.
        RE::NiPoint3 forwardOf(float heading){return {std::sin(heading),std::cos(heading),0.0f};}
        RE::NiPoint3 rightOf(float heading){return {std::cos(heading),-std::sin(heading),0.0f};}
        float wrapAngle(float angle) {
            constexpr float kPi=3.14159265f;
            angle=std::fmod(angle+kPi,2.0f*kPi);
            return angle<0.0f?angle+kPi:angle-kPi;
        }
        // Papyrus mods follow a SpeedMult change with a CarryWeight change so
        // the movement speed is recomputed; Redux does the same with a
        // temporary nudge that nets to zero. Not verified in the FO4VR binary:
        // the slow log reports SpeedMult, and the in-game test checks that a
        // stabbed actor cannot run.
        bool speedValues(const RE::ActorValueInfo*& speed,const RE::ActorValueInfo*& carry) {
            const auto* values=RE::ActorValue::GetSingleton();
            speed=values?values->speedMult:nullptr;carry=values?values->carryWeight:nullptr;
            return speed&&carry&&speed->GetFormID()==kSpeedMultForm&&carry->GetFormID()==kCarryWeightForm;
        }
        void modifySpeed(RE::Actor* actor,float amount) {
            const RE::ActorValueInfo* speed{};const RE::ActorValueInfo* carry{};
            if(!speedValues(speed,carry))return;
            actor->ModActorValue(RE::ACTOR_VALUE_MODIFIER::kDamage,*speed,amount);
            actor->ModActorValue(RE::ACTOR_VALUE_MODIFIER::kTemporary,*carry,0.01f);
            actor->ModActorValue(RE::ACTOR_VALUE_MODIFIER::kTemporary,*carry,-0.01f);
        }
    }

    bool install() {
        if(installed)return true;
        const auto base=REL::Module::get().base();
        for(const auto& function:kFunctions)
            if(std::memcmp(reinterpret_cast<const void*>(base+function.rva),function.prologue.data(),function.prologue.size())!=0) {
                spdlog::error("Held NPC binary preflight failed at {} (0x{:X}); held NPCs stay unaffected",function.name,function.rva);return false;
            }
        // The interface vtables must hold exactly the verified functions.
        const auto* slots=reinterpret_cast<const std::uintptr_t*>(base+kPlannerDirectVtable);
        const auto* modeSlots=reinterpret_cast<const std::uintptr_t*>(base+kMovementModeVtable);
        if(*reinterpret_cast<const std::uintptr_t*>(base+kAnimationDrivenHandlerSlot)!=base+kAnimationDrivenHandle) {
            spdlog::error("Held NPC binary preflight failed at the animation-driven handler; held NPCs stay unaffected");return false;
        }
        if(slots[1]!=base+kDirectAcquire.rva||slots[2]!=base+kDirectAngles.rva||slots[3]!=base+kDirectSpeed.rva||slots[4]!=base+kDirectFace.rva||slots[5]!=base+kDirectRelease.rva||
            modeSlots[5]!=base+kAnimationDrivenQuery) {
            spdlog::error("Held NPC binary preflight failed at the movement controller vtables; held NPCs stay unaffected");return false;
        }
        pushActorAway=reinterpret_cast<PushActorAway>(base+kPushActorAway.rva);assaultAlarm=reinterpret_cast<AssaultAlarm>(base+kAssaultAlarm.rva);
        startCombat=reinterpret_cast<StartCombat>(base+kStartCombat.rva);say=reinterpret_cast<Say>(base+kSay.rva);
        directAcquire=reinterpret_cast<DirectCall>(base+kDirectAcquire.rva);directAngles=reinterpret_cast<DirectAngles>(base+kDirectAngles.rva);
        directSpeed=reinterpret_cast<DirectSpeed>(base+kDirectSpeed.rva);directRelease=reinterpret_cast<DirectCall>(base+kDirectRelease.rva);
        directFace=reinterpret_cast<DirectAngles>(base+kDirectFace.rva);
        bump=reinterpret_cast<Bump>(base+kBump.rva);bumpDirection=reinterpret_cast<BumpDirection>(base+kBumpDirection.rva);
        animationDriven=reinterpret_cast<ModeQuery>(base+kAnimationDrivenQuery);
        controllerVtable=base+kControllerVtable;plannerDirectVtable=base+kPlannerDirectVtable;movementModeVtable=base+kMovementModeVtable;
        plannerDirectName=reinterpret_cast<const RE::BSFixedString*>(base+kPlannerDirectName);
        animationDrivenOriginal=reinterpret_cast<HandlerCall>(base+kAnimationDrivenHandle);
        const auto handler=&animationDrivenHandler;
        REL::safe_write(base+kAnimationDrivenHandlerSlot,&handler,sizeof(handler));
        installed=true;spdlog::info("Held NPC behaviour ready: push, assault alarm, combat, dialogue, bump and planner direct-control functions verified");return true;
    }
    void bindNames() {
        // The interface name is created by static initialization; checked
        // once the game is running.
        if(installed&&std::string_view{plannerDirectName->c_str()}!=kPlannerDirectInterface) {
            spdlog::error("Held NPC planner direct-control name is '{}', not {}; held NPCs stay unaffected",plannerDirectName->c_str(),kPlannerDirectInterface);
            installed=false;
        }
    }

    void Runtime::publishLed() noexcept {
        for(std::size_t i=0;i<_held.size();++i)ledForms[i].store(_held[i].steering?_held[i].form:0,std::memory_order_release);
        for(std::size_t i=0;i<_stabbed.size();++i)ledForms[_held.size()+i].store(_stabbed[i].steering?_stabbed[i].form:0,std::memory_order_release);
    }
    void Runtime::stab(std::uint32_t slot,const Stab& stab) noexcept {
        if(slot>=_stabInputs.size())return;
        _stabInputs[slot]=stab;_stabAges[slot]=0;
    }
    bool Runtime::stabbing(std::uint32_t form) const noexcept {
        for(const auto& stabbed:_stabbed)if(form&&stabbed.form==form)return true;
        return false;
    }
    void Runtime::steerStab(Stabbed& stabbed,const Stab& input,RE::Actor* actor) noexcept {
        auto* direct=plannerDirect(actor);
        if(!direct){releaseStab(stabbed,actor);return;}
        const auto root=actor->GetPosition();const float heading=actor->data.angle.z;
        const RE::NiPoint3 offset{input.hand.x-root.x,input.hand.y-root.y,0.0f};
        if(!stabbed.steering) {
            // Where the blade went in, relative to his body, is where he keeps it.
            const auto forward=forwardOf(heading),right=rightOf(heading);
            stabbed.rest={offset.x*right.x+offset.y*right.y,offset.x*forward.x+offset.y*forward.y,0.0f};
            stabbed.facing=heading;stabbed.bladeHeading=input.heading;stabbed.bladeHeadingValid=input.headingValid;
            directAcquire(direct);stabbed.steering=true;publishLed();
            spdlog::info("Stabbed NPC {:08X} led by the blade: rest offset ({:.0f}, {:.0f})",stabbed.form,stabbed.rest.x,stabbed.rest.y);
        }
        // He turns as much as the blade turns; a near-vertical blade turns nobody.
        if(input.headingValid&&stabbed.bladeHeadingValid)stabbed.facing=wrapAngle(stabbed.facing+wrapAngle(input.heading-stabbed.bladeHeading));
        stabbed.bladeHeading=input.heading;stabbed.bladeHeadingValid=input.headingValid;
        // His root goes where it keeps the entry point at the hand, for the
        // way he faces now, so he turns about the blade.
        const auto forward=forwardOf(heading),right=rightOf(heading);
        const RE::NiPoint3 rest{right.x*stabbed.rest.x+forward.x*stabbed.rest.y,right.y*stabbed.rest.x+forward.y*stabbed.rest.y,0.0f};
        const RE::NiPoint3 error{offset.x-rest.x,offset.y-rest.y,0.0f};
        const float distance=length(error);
        const float speed=distance>kSteerDeadZoneGame?(std::min)((distance-kSteerDeadZoneGame)*kSteerGain,kStabMaxSpeed):0.0f;
        const float move[3]{0.0f,0.0f,speed>0.0f?std::atan2(error.x,error.y):stabbed.facing};
        const float face[3]{0.0f,0.0f,stabbed.facing};
        directAngles(direct,move);directSpeed(direct,speed);directFace(direct,face);
        // An idle keeps the controller animation-driven, as for a grab.
        stabbed.bumpWait=(std::max)(0.0f,stabbed.bumpWait-_delta);
        auto* mode=static_cast<std::byte*>(direct)+kMovementModeFromPlannerDirect;
        if(speed>0.0f&&stabbed.bumpWait<=0.0f&&*reinterpret_cast<std::uintptr_t*>(mode)==movementModeVtable&&animationDriven(mode)&&actor->currentProcess) {
            bumpDirection(actor->currentProcess,0.0f);bump(actor,RE::PlayerCharacter::GetSingleton(),false,true);
            stabbed.bumpWait=kIdleBumpSeconds;
            spdlog::info("Stabbed NPC {:08X} animation-driven while led: bumped out of his idle",stabbed.form);
        }
    }
    void Runtime::releaseStab(Stabbed& stabbed,RE::Actor* actor) noexcept {
        if(!stabbed.steering)return;
        stabbed.steering=false;publishLed();
        if(auto* direct=actor?plannerDirect(actor):nullptr){directSpeed(direct,0.0f);directRelease(direct);}
        spdlog::info("Stabbed NPC {:08X} back to his own movement",stabbed.form);
    }
    void Runtime::slow(RE::Actor* actor) noexcept {
        const auto form=actor->GetFormID();
        Slowed* slot=nullptr;
        for(auto& slowed:_slowed)if(slowed.form==form){slot=&slowed;break;}
        if(!slot)for(auto& slowed:_slowed)if(!slowed.form){slot=&slowed;break;}
        if(!slot)return;
        if(!slot->form) {
            const RE::ActorValueInfo* speed{};const RE::ActorValueInfo* carry{};
            if(!speedValues(speed,carry)){spdlog::warn("Stab slowdown unavailable: SpeedMult or CarryWeight is not the Fallout4.esm actor value");return;}
            *slot={actor->GetHandle(),form,kStabSlowSeconds,kStabSlowAmount};
            modifySpeed(actor,-kStabSlowAmount);
            spdlog::info("Stabbed NPC {:08X} slowed: SpeedMult {:.0f}",form,actor->GetActorValue(*speed));
        }
        slot->seconds=kStabSlowSeconds;
    }
    void Runtime::updateSlowed(float delta) noexcept {
        for(auto& slowed:_slowed) {
            if(!slowed.form)continue;
            auto* actor=loadedActor(slowed.form,slowed.handle);
            if(!actor){spdlog::warn("Stabbed NPC {:08X} gone while slowed; SpeedMult not restored",slowed.form);slowed={};continue;}
            if(!stabbing(slowed.form))slowed.seconds-=delta;
            // Restored before his 3D unloads, so the damage never stays on him.
            if(slowed.seconds>0.0f&&actor->Get3D()&&!actor->IsDead(false))continue;
            modifySpeed(actor,slowed.applied);
            spdlog::info("Stabbed NPC {:08X} speed restored",slowed.form);
            slowed={};
        }
    }
    void Runtime::restoreSlowed() noexcept {
        for(auto& slowed:_slowed) {
            if(!slowed.form)continue;
            if(auto* actor=loadedActor(slowed.form,slowed.handle))modifySpeed(actor,slowed.applied);
            slowed={};
        }
    }
    Runtime::Held* Runtime::find(std::uint32_t form) noexcept {
        for(auto& held:_held)if(held.form==form)return &held;
        return nullptr;
    }
    void Runtime::steer(Services& api,Held& held,RE::Actor* actor) noexcept {
        RE::NiPoint3 limb{};
        if(!actor||!held.hands||!bodyPosition(api,held.body,limb)){release(held,actor);return;}
        auto* direct=plannerDirect(actor);
        if(!direct){release(held,actor);return;}
        const auto root=actor->GetPosition();const float heading=actor->data.angle.z;
        const RE::NiPoint3 offset{limb.x-root.x,limb.y-root.y,0.0f};
        if(!held.steering) {
            // The limb's place relative to his body when grabbed is where he
            // keeps it; a save's release and retake keeps the same rest.
            if(!held.restValid) {
                const auto forward=forwardOf(heading),right=rightOf(heading);
                held.rest={offset.x*right.x+offset.y*right.y,offset.x*forward.x+offset.y*forward.y,0.0f};held.restValid=true;
            }
            directAcquire(direct);held.steering=true;publishLed();
            spdlog::info("Held NPC {:08X} steered by the hand: rest offset ({:.0f}, {:.0f})",held.form,held.rest.x,held.rest.y);
        }
        const auto forward=forwardOf(heading),right=rightOf(heading);
        const RE::NiPoint3 rest{right.x*held.rest.x+forward.x*held.rest.y,right.y*held.rest.x+forward.y*held.rest.y,0.0f};
        const RE::NiPoint3 error{offset.x-rest.x,offset.y-rest.y,0.0f};
        const float distance=length(error);
        const float speed=distance>kSteerDeadZoneGame?(std::min)((distance-kSteerDeadZoneGame)*kSteerGain,kSteerMaxSpeed):0.0f;
        // Pitch, roll, heading; he faces the way he walks.
        const float angles[3]{0.0f,0.0f,speed>0.0f?std::atan2(error.x,error.y):heading};
        directAngles(direct,angles);directSpeed(direct,speed);
        // PLANCK's keep-offset retry: an idle holds the controller
        // animation-driven, so pulling him bumps him out of it; the graph's
        // motion-driven event then re-selects direct control.
        held.bumpWait=(std::max)(0.0f,held.bumpWait-_delta);
        auto* mode=static_cast<std::byte*>(direct)+kMovementModeFromPlannerDirect;
        if(speed>0.0f&&held.bumpWait<=0.0f&&*reinterpret_cast<std::uintptr_t*>(mode)==movementModeVtable&&animationDriven(mode)&&actor->currentProcess) {
            bumpDirection(actor->currentProcess,0.0f);bump(actor,RE::PlayerCharacter::GetSingleton(),false,true);
            held.bumpWait=kIdleBumpSeconds;
            spdlog::info("Held NPC {:08X} animation-driven while led: bumped out of his idle",held.form);
        }
    }
    void Runtime::release(Held& held,RE::Actor* actor) noexcept {
        if(!held.steering)return;
        held.steering=false;publishLed();
        if(auto* direct=actor?plannerDirect(actor):nullptr){directSpeed(direct,0.0f);directRelease(direct);}
        spdlog::info("Held NPC {:08X} back to his own movement; animation-driven requests held off while led: {}",held.form,heldOffRequests.exchange(0,std::memory_order_relaxed));
    }
    void Runtime::knockDown(RE::Actor* actor,const RE::NiPoint3& direction,float force,const char* reason) noexcept {
        auto* process=actor?actor->currentProcess:nullptr;if(!process)return;
        if(auto* held=find(actor->GetFormID()))release(*held,actor);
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
        if(status!=Status::Ok&&status!=Status::RequestQueued)spdlog::warn("Held NPC release refused: hand={} status={}",static_cast<unsigned>(state.hand),static_cast<unsigned>(status));
    }
    void Runtime::releaseMovement() noexcept {
        for(auto& held:_held)if(held.steering)release(held,loadedActor(held.form,held.handle));
        for(auto& stabbed:_stabbed)releaseStab(stabbed,loadedActor(stabbed.form,stabbed.handle));
        // A save never keeps Redux's SpeedMult damage.
        restoreSlowed();
    }
    void Runtime::clearGrabs() noexcept {
        for(auto& held:_held)release(held,loadedActor(held.form,held.handle));
        _held={};_hands={};_footCooldown=0;
    }
    void Runtime::clear() noexcept {
        releaseMovement();clearGrabs();_stabbed={};_stabInputs={};_stabAges={};
    }
    void Runtime::updateStabs(float delta) noexcept {
        for(std::size_t slot=0;slot<_stabbed.size();++slot) {
            auto& stabbed=_stabbed[slot];
            const bool fresh=++_stabAges[slot]<=kStabMissingUpdates;
            const auto input=fresh?_stabInputs[slot]:Stab{};
            if(stabbed.form&&(!input.valid||input.actor!=stabbed.form)){releaseStab(stabbed,loadedActor(stabbed.form,stabbed.handle));stabbed={};}
            if(!input.valid)continue;
            auto* actor=liveActor(input.actor);
            if(!actor)continue;
            if(!stabbed.form){stabbed={};stabbed.form=input.actor;stabbed.handle=actor->GetHandle();}
            else if(actor->GetHandle()!=stabbed.handle){releaseStab(stabbed,actor);stabbed={};continue;}
            slow(actor);
            // Both blades in one actor: the first slot leads him.
            if(slot>0&&_stabbed[0].form==stabbed.form){releaseStab(stabbed,actor);continue;}
            // A hand's grab on him gives way to the blade.
            if(auto* held=find(stabbed.form))release(*held,actor);
            steerStab(stabbed,input,actor);
        }
        updateSlowed(delta);
    }

    void Runtime::update(Services& api,const ni::Frame& frame) {
        auto* player=RE::PlayerCharacter::GetSingleton();
        if(!installed||!frame.worldReady||!player){clear();return;}
        if(frame.menuBlocked)return;
        const float delta=std::isfinite(frame.deltaSeconds)?std::clamp(frame.deltaSeconds,0.0f,0.1f):0.0f;
        _delta=delta;
        // Blades lead with or without active ragdolls; grabs need its live limbs.
        updateStabs(delta);
        if(!api.grab||!api.hands||!api.settings.activeRagdoll){clearGrabs();return;}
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
                    // The first hand on him steers; a new limb sets a new rest.
                    if(!held->hands&&held->body!=state.primaryBodyId){release(*held,actor);held->body=state.primaryBodyId;held->restValid=false;}
                    held->hands|=1u<<i;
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
                motion.heldForm=0;
            }
        }

        const auto* values=RE::ActorValue::GetSingleton();
        float actionPoints=0;std::uint32_t costHands=0;
        for(auto& held:_held) {
            if(!held.form)continue;
            auto* actor=liveActor(held.form);
            if(!actor||actor->GetHandle()!=held.handle){release(held,loadedActor(held.form,held.handle));held={};continue;}
            // A pending knockdown pushes once ROCK's hold has ended, so the
            // native ragdoll never takes bodies ROCK still drives.
            if(held.pendingKnock>0) {
                held.pendingKnock-=delta;release(held,actor);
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
            // Hostile actors fight instead of being led.
            // A blade in him leads instead (updateStabs).
            if(touched&&!hostile&&!stabbing(held.form))steer(api,held,actor);else release(held,actor);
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
                        release(held,actor);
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
