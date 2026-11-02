#include "ActorMovement.h"
#include <RE/Fallout.h>
#include <REL/Relocation.h>
#include <spdlog/spdlog.h>
#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <string_view>

namespace redux::movement {
    namespace {
        using namespace std::string_view_literals;
        // FO4VR 1.2.72 engine functions (ghidra_fo4vr, raw disassembly); the
        // prologues are checked at load.
        struct Function {std::uintptr_t rva;std::string_view prologue;const char* name;};
        // IMovementPlannerDirectControl on MovementControllerNPC: take control
        // (flag +0x1A3 switches the controller from movement state 2, path
        // follower and avoiders, to state 8, the Planner Direct Control
        // agent), movement angles, speed, face target, release. Angles and
        // face target take (pitch, roll, heading); the agent keeps the face
        // heading at +0x70 with its flag at +0x60 (0x140FB9740), and release
        // resets both (0x140FB97D0).
        constexpr Function kDirectAcquire{0xFA78F0,"\x48\x83\xec\x28\x80\x79\x63\x00"sv,"direct control acquire"};
        constexpr std::uintptr_t kDirectAngles=0xFA7970,kDirectSpeed=0xFA79F0,kDirectFace=0xFA7A70,kDirectRelease=0xFA7AF0;
        // The engine's reaction to being bumped (Actor_GetBumpedEx in
        // PLANCK): actor, bumper, large, no dialogue. It gives him a
        // BumpReaction package (type 32), which ends the idle he plays; it
        // refuses while that package is already current. The setter stores
        // the bump direction the reaction plays (middle-high process +0x174).
        constexpr Function kBump{0xDD1880,"\x48\x89\x5c\x24\x10\x48\x89\x74\x24\x18\x57\x41\x54"sv,"bump reaction"};
        constexpr Function kBumpDirection{0xE9BBE0,"\x48\x8b\x41\x10\x48\x85\xc0\x74\x08\xf3\x0f\x11\x88\x74\x01\x00\x00"sv,"bump direction"};
        // ObjectReference.PushActorAway -> AIProcess push: process, actor,
        // source point, force; queues the native knockdown task.
        constexpr Function kPush{0xEC82A0,"\x48\x83\xec\x38\x48\x83\x79\x08\x00"sv,"push actor away"};
        constexpr Function kFunctions[]{kDirectAcquire,kBump,kBumpDirection,kPush};

        // MovementControllerNPC vtable and its IMovementPlannerDirectControl
        // vtable (slots 1-5 above); the engine's own BSFixedString naming
        // that interface for the controller's query (vtable slot 3).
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
        // An actor whose idle keeps the controller animation-driven is bumped
        // out of it at most this often (PLANCK's keepOffsetRetryInterval).
        constexpr std::chrono::milliseconds kIdleBump{1000};

        using QueryInterface=void*(*)(void*,const RE::BSFixedString*);
        using DirectCall=void(*)(void*);
        using DirectAngles=void(*)(void*,const float*);
        using DirectSpeed=void(*)(void*,float);
        using Bump=void(*)(RE::Actor*,RE::Actor*,bool,bool);
        using BumpDirection=void(*)(RE::AIProcess*,float);
        using ModeQuery=bool(*)(void*);
        using Push=void(*)(RE::AIProcess*,RE::Actor*,const RE::NiPoint3*,float);
        DirectCall directAcquire{},directRelease{};DirectAngles directAngles{},directFace{};DirectSpeed directSpeed{};
        Bump bump{};BumpDirection bumpDirection{};ModeQuery animationDriven{};Push pushActor{};
        std::uintptr_t controllerVtable{},plannerDirectVtable{},movementModeVtable{};
        const RE::BSFixedString* plannerDirectName{};
        bool ready{};

        // Leads, Update thread. Two hands and every active ragdoll (eight).
        struct Lead {
            std::uint32_t form{};
            RE::ObjectRefHandle handle{};
            Owner owner{};
            std::chrono::steady_clock::time_point nextBump{};
        };
        constexpr std::size_t kLeads=10;
        std::array<Lead,kLeads> leadSlots{};

        // The graph's AnimationDrivenHandler (vtable 0x142D8D028, slot 1:
        // handler, actor, tag; runs on animation worker threads) forces the
        // controller animation-driven when an idle starts, ignoring direct
        // control. His own package restarts its idle a couple of seconds
        // after any bump, so while Redux leads an actor the request is not
        // applied and he stays under direct control. Led actors are
        // published as form IDs for those threads; an idle asks every frame,
        // so held-off requests are only counted, per lead.
        constexpr std::uintptr_t kAnimationDrivenHandlerSlot=0x2D8D028+8,kAnimationDrivenHandle=0xFF1DC0;
        std::array<std::atomic<std::uint32_t>,kLeads> ledForms{};
        std::array<std::atomic<std::uint32_t>,kLeads> heldOff{};
        using HandlerCall=bool(*)(void*,RE::Actor*,void*);
        HandlerCall animationDrivenOriginal{};
        bool animationDrivenHandler(void* self,RE::Actor* actor,void* tag) {
            const auto form=actor?actor->GetFormID():0;
            for(std::size_t i=0;form&&i<kLeads;++i)
                if(ledForms[i].load(std::memory_order_acquire)==form){heldOff[i].fetch_add(1,std::memory_order_relaxed);return true;}
            return animationDrivenOriginal(self,actor,tag);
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
        Lead* find(std::uint32_t form) {
            for(auto& lead:leadSlots)if(form&&lead.form==form)return &lead;
            return nullptr;
        }
        // Ends a lead: stands him and gives his movement back (the release
        // re-selects his movement state and resets the agent).
        std::uint32_t end(Lead& lead,RE::Actor* actor) {
            if(auto* direct=actor?plannerDirect(actor):nullptr){directSpeed(direct,0.0f);directRelease(direct);}
            const auto index=static_cast<std::size_t>(&lead-leadSlots.data());
            ledForms[index].store(0,std::memory_order_release);
            lead={};
            return heldOff[index].exchange(0,std::memory_order_relaxed);
        }
    }

    bool install() {
        if(ready)return true;
        const auto base=REL::Module::get().base();
        for(const auto& function:kFunctions)
            if(std::memcmp(reinterpret_cast<const void*>(base+function.rva),function.prologue.data(),function.prologue.size())!=0) {
                spdlog::error("NPC movement preflight failed at {} (0x{:X}); held NPCs and shot stumbles stay off",function.name,function.rva);return false;
            }
        // The interface vtables must hold exactly the verified functions.
        const auto* slots=reinterpret_cast<const std::uintptr_t*>(base+kPlannerDirectVtable);
        const auto* modeSlots=reinterpret_cast<const std::uintptr_t*>(base+kMovementModeVtable);
        if(*reinterpret_cast<const std::uintptr_t*>(base+kAnimationDrivenHandlerSlot)!=base+kAnimationDrivenHandle) {
            spdlog::error("NPC movement preflight failed at the animation-driven handler; held NPCs and shot stumbles stay off");return false;
        }
        if(slots[1]!=base+kDirectAcquire.rva||slots[2]!=base+kDirectAngles||slots[3]!=base+kDirectSpeed||slots[4]!=base+kDirectFace||
            slots[5]!=base+kDirectRelease||modeSlots[5]!=base+kAnimationDrivenQuery) {
            spdlog::error("NPC movement preflight failed at the movement controller vtables; held NPCs and shot stumbles stay off");return false;
        }
        directAcquire=reinterpret_cast<DirectCall>(base+kDirectAcquire.rva);directAngles=reinterpret_cast<DirectAngles>(base+kDirectAngles);
        directSpeed=reinterpret_cast<DirectSpeed>(base+kDirectSpeed);directFace=reinterpret_cast<DirectAngles>(base+kDirectFace);
        directRelease=reinterpret_cast<DirectCall>(base+kDirectRelease);
        bump=reinterpret_cast<Bump>(base+kBump.rva);bumpDirection=reinterpret_cast<BumpDirection>(base+kBumpDirection.rva);
        animationDriven=reinterpret_cast<ModeQuery>(base+kAnimationDrivenQuery);pushActor=reinterpret_cast<Push>(base+kPush.rva);
        controllerVtable=base+kControllerVtable;plannerDirectVtable=base+kPlannerDirectVtable;movementModeVtable=base+kMovementModeVtable;
        plannerDirectName=reinterpret_cast<const RE::BSFixedString*>(base+kPlannerDirectName);
        animationDrivenOriginal=reinterpret_cast<HandlerCall>(base+kAnimationDrivenHandle);
        const auto handler=&animationDrivenHandler;
        REL::safe_write(base+kAnimationDrivenHandlerSlot,&handler,sizeof(handler));
        ready=true;spdlog::info("NPC movement ready: planner direct control, bump and push functions verified");return true;
    }
    void bindNames() {
        if(ready&&std::string_view{plannerDirectName->c_str()}!=kPlannerDirectInterface) {
            spdlog::error("NPC planner direct-control name is '{}', not {}; held NPCs and shot stumbles stay off",plannerDirectName->c_str(),kPlannerDirectInterface);
            ready=false;
        }
    }
    bool installed() noexcept {return ready;}
    const char* toString(Owner owner) noexcept {return owner==Owner::Hand?"hand":"stumble";}

    bool lead(RE::Actor* actor,Owner owner,float moveHeading,float speed,const float* faceHeading) noexcept {
        if(!ready||!actor)return false;
        const auto form=actor->GetFormID();
        auto* lead=find(form);
        if(lead&&lead->owner!=owner) {
            if(owner==Owner::Stumble)return false;
            end(*lead,actor);lead=nullptr;
        }
        auto* direct=plannerDirect(actor);
        if(!direct){if(lead)end(*lead,nullptr);return false;}
        if(!lead) {
            for(auto& slot:leadSlots)if(!slot.form){lead=&slot;break;}
            if(!lead)return false;
            *lead={form,actor->GetHandle(),owner};
            ledForms[static_cast<std::size_t>(lead-leadSlots.data())].store(form,std::memory_order_release);
            directAcquire(direct);
        }
        const float angles[3]{0.0f,0.0f,moveHeading};
        directAngles(direct,angles);directSpeed(direct,speed);
        if(faceHeading){const float facing[3]{0.0f,0.0f,*faceHeading};directFace(direct,facing);}
        // PLANCK's keep-offset retry: an idle holds the controller
        // animation-driven, so walking him bumps him out of it; the graph's
        // motion-driven event then re-selects direct control.
        auto* mode=static_cast<std::byte*>(direct)+kMovementModeFromPlannerDirect;
        const auto now=std::chrono::steady_clock::now();
        if(speed>0.0f&&now>=lead->nextBump&&*reinterpret_cast<std::uintptr_t*>(mode)==movementModeVtable&&animationDriven(mode)&&actor->currentProcess) {
            bumpDirection(actor->currentProcess,0.0f);bump(actor,RE::PlayerCharacter::GetSingleton(),false,true);
            lead->nextBump=now+kIdleBump;
            spdlog::info("NPC {:08X} animation-driven while led ({}): bumped out of his idle",form,toString(owner));
        }
        return true;
    }
    std::uint32_t release(std::uint32_t form,RE::Actor* actor,Owner owner) noexcept {
        auto* lead=find(form);
        return lead&&lead->owner==owner?end(*lead,actor):0;
    }
    void releaseAll() noexcept {
        for(auto& lead:leadSlots) {
            if(!lead.form)continue;
            const auto object=lead.handle.get();
            auto* actor=object?object->As<RE::Actor>():nullptr;
            end(lead,actor&&actor->GetFormID()==lead.form&&!actor->IsDeleted()?actor:nullptr);
        }
    }
    bool leads(std::uint32_t form,Owner owner) noexcept {
        const auto* lead=find(form);
        return lead&&lead->owner==owner;
    }
    int movementState(RE::Actor* actor) noexcept {
        // The movement-mode interface's state index at +0x70 (controller
        // +0x198), read by both its motion-driven (0x140FA61C0) and its
        // animation-driven (0x140FA61E0) queries.
        auto* direct=ready&&actor?plannerDirect(actor):nullptr;
        auto* mode=direct?static_cast<std::byte*>(direct)+kMovementModeFromPlannerDirect:nullptr;
        if(!mode||*reinterpret_cast<std::uintptr_t*>(mode)!=movementModeVtable)return -1;
        return *reinterpret_cast<const std::int32_t*>(mode+0x70);
    }
    bool knockDown(RE::Actor* actor,const RE::NiPoint3& from,float force) noexcept {
        auto* process=ready&&actor?actor->currentProcess:nullptr;
        if(!process)return false;
        if(auto* lead=find(actor->GetFormID()))end(*lead,actor);
        pushActor(process,actor,&from,force);return true;
    }
}
