#include "ActiveRagdoll.h"
#include <F4SE/F4SE.h>
#include <REL/Relocation.h>
#include <RE/Bethesda/Actor.h>
#include <RE/Bethesda/BSAnimationGraph.h>
#include <RE/Bethesda/ProcessLists.h>
#include <RE/Bethesda/TESRace.h>
#include <Windows.h>
#include <spdlog/spdlog.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <string>
#include <cstdio>
#include <utility>

namespace redux::active_ragdoll {
    namespace {
        // FO4VR 1.2.72, ghidra_fo4vr raw disassembly (29 Oct 2026); evidence in ActiveRagdoll.md.
        // 1416A3EE0 (GraphPhysicsStepListener, before the whole physics update)
        // loads the driver from graph+0x208 and calls driveToPose once per step.
        constexpr std::uintptr_t kDriveToPose=0x177E7C0,kDriveCall=0x16A400F;
        // BSAnimationGraphManager functions: each locks the manager (+0xC8) and
        // runs a functor per graph; the functor call at +0x8F identifies each one.
        constexpr std::uintptr_t kAddRagdoll=0xDB4CC0,kRemoveRagdoll=0xE26240,kSetWorld=0xDB4DF0,kFunctorCall=0x8F;
        constexpr std::uintptr_t kAddFunctor=0x811940,kRemoveFunctor=0x8118F0,kSetWorldFunctor=0x811990;
        // Actor movement (140DDD900) asks the graph manager whether any graph's
        // ragdoll is in the world (140E25CA0: graph vfunc +0x98, world set and
        // ragdoll interface isInWorld) and, if so, treats the actor as
        // ragdolling: no movement integration and its character controller's
        // step is deactivated (140E19430). That is FO4's coupling of "in world"
        // with "ragdolled"; owned actors answer "not in world" at this one call.
        constexpr std::uintptr_t kMovementRagdollQuery=0xDDDCB8,kRagdollInWorld=0xE25CA0;
        // 140DCE360 chooses the actor's movement dispatch: true (animation
        // driven) sends the move request late, from the graph update; false
        // sends it early, from the actor's movement update (140DCD970 at
        // 140DCD9D3), and makes the late dispatch skip it (140E0E5F0 at
        // 140E0E8F0). Once the ragdoll is in the world, the graph update runs
        // inside the physics step (graph step listener), so a late request
        // misses that step and the character controller keeps its old velocity:
        // owned actors take the early dispatch at both sites.
        constexpr std::uintptr_t kMovementRoute=0xDCE360,kRouteEarlyCall=0xDCD9D3,kRouteLateCall=0xE0E8F0;
        // Every native caller of the graph manager's add (knock and push
        // 140ED7E20, death, get-up and the other ragdoll entries) wants the
        // ragdoll for the engine. On an owned manager Redux hands it back
        // there: it stops driving, removes its ragdoll and lets the native add
        // run with the engine's own flags.
        constexpr std::uintptr_t kNativeAddCalls[]{0xED817B,0xEC8143,0xDB4DC9,0xDF1874,0xDC0A89,0xDC757E,0xE04B56,0x1486645};
        constexpr std::uintptr_t kGraphDriver=0x208,kGraphWorld=0x3B8,kDriverInterface=0x70,kDriverRemoveWhenIdle=0x1C;
        // Manager graph array (engine iterators above): flags +0x40 (bit 31 =
        // inline storage at +0x48, else a pointer there), count +0x50.
        constexpr std::uintptr_t kManagerGraphFlags=0x40,kManagerGraphStorage=0x48,kManagerGraphCount=0x50;
        // Actor+0x128 is the ActorState subobject; its vtable slot +0x128 is
        // GetKnockState (140E13A10, called exactly so by 140E62C80). 0 = normal.
        constexpr std::uintptr_t kActorState=0x128,kGetKnockState=0x128;
        constexpr std::uint32_t kHumanRace=0x00013746; // Fallout4.esm HumanRace; children excluded.
        constexpr float kReachGame=240.0f,kRetainGame=3000.0f,kDiscoverySeconds=0.25f,kBlockSeconds=2.0f; // DIAG retain 320
        // An owned actor that moves farther than this between two updates was
        // placed (console move, door, script), not walked: its ragdoll would be
        // dragged across the gap, so it is removed and re-added on the new pose
        // (PLANCK warps the same way). Sprinting covers ~10 units per update.
        constexpr float kWarpGame=128.0f;

        // hkbGeneratorOutput track headers (0x10-byte master header, then one
        // 0x10-byte header per track). Track meanings come from driveToPose
        // and postPhysics (1417FCE0): 13 keyframe hierarchy controls, 15 powered
        // controls, 16 world-from-model mode (byte 6: 2 = compute, native get-up).
        struct TrackHeader {std::int16_t capacity,numData,dataOffset,elementSize;float onFraction;std::uint8_t flags,type;std::uint16_t pad;};
        struct TrackMaster {std::int32_t numBytes,numTracks;std::uint8_t unused[8];};
        static_assert(sizeof(TrackHeader)==0x10&&sizeof(TrackMaster)==0x10);
        constexpr std::uint32_t kRigidTrack=13,kPoweredTrack=15,kModeTrack=16;
        constexpr std::uint8_t kTrackDisabled=0x10,kComputeWorldFromModel=2;
        // hkaKeyFrameHierarchyUtility::ControlData (Havok defaults) and
        // hkbPoweredRagdollControlData. Gains and motor values are PLANCK's.
        struct RigidControl {
            float hierarchyGain{0.17f},velocityDamping{0.0f},accelerationGain{1.0f},velocityGain{0.6f},positionGain{0.05f},
                positionMaxLinearVelocity{1.4f},positionMaxAngularVelocity{1.8f},snapGain{0.1f},snapMaxLinearVelocity{0.3f},
                snapMaxAngularVelocity{0.3f},snapMaxLinearDistance{0.03f},snapMaxAngularDistance{0.1f};
        };
        struct PoweredControl {float maxForce{500.0f},tau{0.8f},damping{1.0f},proportionalRecoveryVelocity{5.0f},constantRecoveryVelocity{0.2f};};
        static_assert(sizeof(RigidControl)==0x30&&sizeof(PoweredControl)==0x14);
        constexpr float kHierarchyGain=0.6f,kVelocityGain=0.6f,kPositionGain=0.05f;
        // Rigid on fraction above 1 makes the driver blend the two controllers
        // (rigid weight = 1 - powered on fraction) instead of rigid-only.
        constexpr float kPoweredOnFraction=0.05f,kBlendOnFraction=1.1f;
        // Steps with full snap gains after activation (PLANCK: 0.1 s).
        constexpr std::uint32_t kSnapSteps=10;

        constexpr std::size_t kDriverSlots=Runtime::kActorCapacity*Runtime::kGraphCapacity;
        // One owner per slot: actor, graph manager and its drivers at
        // slot*kGraphCapacity. Published on the frame thread; read by the
        // driveToPose, movement and native-add hooks on physics and actor
        // threads, which compare pointers only and never dereference an entry.
        // The manager entry is the claim: whoever exchanges it to 0 (Update's
        // release or a native add) retires the owner, exactly once.
        std::array<std::atomic<std::uintptr_t>,kDriverSlots> ownedDrivers{};
        std::array<std::atomic<std::uint32_t>,kDriverSlots> snapSteps{};
        std::array<std::atomic<std::uintptr_t>,Runtime::kActorCapacity> ownedActors{},ownedManagers{};
        std::atomic<std::uint64_t> driveCalls{},forcedCalls{},nativeCalls{},rejectedCalls{};
        std::atomic<std::uint32_t> driveThread{};
        bool installed{};
        constexpr bool kDiagNoForce=false; // DIAG

        using DriveToPose=void(*)(void*,float,void*,void*);
        using RagdollInWorld=char*(*)(void*,char**);
        RagdollInWorld ragdollInWorld{};
        using MovementRoute=bool(*)(RE::Actor*);
        MovementRoute movementRoute{};
        using GraphManagerCall=std::uint64_t(*)(void*,void*);
        DriveToPose driveToPose{};
        GraphManagerCall addRagdoll{},removeRagdoll{},setWorld{};
        struct SetWorldArgs {void* world{};bool done{};};

        template<class T> T read(std::uintptr_t address){T value{};std::memcpy(&value,reinterpret_cast<const void*>(address),sizeof(T));return value;}
        std::uint32_t align16(std::uint32_t value){return (value+15u)&~15u;}
        bool usable(const TrackMaster& master,const TrackHeader& header,std::size_t minimum) {
            if(header.capacity<=0||header.elementSize<static_cast<std::int16_t>(minimum)||(header.flags&kTrackDisabled)||
                header.numData<0||header.numData>header.capacity)return false;
            const auto table=static_cast<std::uint32_t>(sizeof(TrackMaster)+sizeof(TrackHeader)*master.numTracks);
            if(header.dataOffset<0||static_cast<std::uint32_t>(header.dataOffset)<table)return false;
            // Palette tracks keep one index byte per capacity entry after the aligned data.
            const auto end=header.dataOffset+align16(static_cast<std::uint32_t>(header.elementSize*header.capacity))+header.capacity;
            return end<=static_cast<std::uint32_t>(master.numBytes);
        }
        std::byte* data(TrackMaster* master,const TrackHeader& header){return reinterpret_cast<std::byte*>(master)+header.dataOffset;}
        std::int8_t* indices(TrackMaster* master,const TrackHeader& header) {
            return reinterpret_cast<std::int8_t*>(data(master,header)+align16(static_cast<std::uint32_t>(header.elementSize*header.capacity)));
        }
        template<class Control> void force(TrackMaster* master,TrackHeader& header,float onFraction) {
            const Control defaults{};auto* bytes=data(master,header);
            std::memset(bytes,0,static_cast<std::size_t>(header.elementSize));std::memcpy(bytes,&defaults,sizeof(defaults));
            std::fill_n(indices(master,header),header.capacity,std::int8_t{0});
            header.numData=1;header.onFraction=onFraction;
        }
        enum class Applied {Forced,Native,Rejected};
        // PLANCK's driveToPose policy on FO4VR's tracks. Native full ragdoll
        // (powered only, zero force) and native get-up (computed world from
        // model) are left untouched.
        Applied apply(void* output,bool snap) noexcept {
            auto* master=output?*static_cast<TrackMaster**>(output):nullptr;
            if(!master||master->numTracks<=static_cast<std::int32_t>(kModeTrack)||master->numTracks>=128||
                master->numBytes<static_cast<std::int32_t>(sizeof(TrackMaster)+sizeof(TrackHeader)*master->numTracks)||master->numBytes>(1<<20))return Applied::Rejected;
            auto* headers=reinterpret_cast<TrackHeader*>(master+1);
            auto& rigid=headers[kRigidTrack];auto& powered=headers[kPoweredTrack];const auto& mode=headers[kModeTrack];
            if(usable(*master,mode,8)&&mode.numData>0&&mode.onFraction>0.0f&&
                static_cast<std::uint8_t>(data(master,mode)[6])==kComputeWorldFromModel)return Applied::Native;
            if(!usable(*master,rigid,sizeof(RigidControl))||!usable(*master,powered,sizeof(PoweredControl)))return Applied::Rejected;
            bool rigidOn=rigid.onFraction>0.0f&&rigid.numData>0;const bool poweredOn=powered.onFraction>0.0f&&powered.numData>0;
            if(!rigidOn&&poweredOn) {
                bool force=false;
                for(std::int16_t i=0;i<powered.numData;++i)force|=reinterpret_cast<const PoweredControl*>(data(master,powered)+i*powered.elementSize)->maxForce>0.0f;
                if(!force)return Applied::Native;
            }
            if(!rigidOn){force<RigidControl>(master,rigid,1.0f);rigidOn=true;}
            if(!poweredOn){force<PoweredControl>(master,powered,kPoweredOnFraction);rigid.onFraction=kBlendOnFraction;}
            for(std::int16_t i=0;i<rigid.numData;++i) {
                auto& control=*reinterpret_cast<RigidControl*>(data(master,rigid)+i*rigid.elementSize);
                control.hierarchyGain=kHierarchyGain;control.velocityGain=kVelocityGain;control.positionGain=kPositionGain;
                if(snap){control.snapGain=1.0f;control.snapMaxLinearVelocity=control.snapMaxAngularVelocity=100.0f;
                    control.snapMaxLinearDistance=control.snapMaxAngularDistance=100.0f;}
            }
            const PoweredControl motor{};
            for(std::int16_t i=0;i<powered.numData;++i)std::memcpy(data(master,powered)+i*powered.elementSize,&motor,sizeof(motor));
            return Applied::Forced;
        }
        std::atomic<std::uint32_t> diagMode{}; // DIAG
        void drive(void* driver,float deltaSeconds,void* context,void* output) noexcept {
            const auto key=reinterpret_cast<std::uintptr_t>(driver);
            for(std::size_t slot=0;key&&slot<kDriverSlots;++slot) {
                if(ownedDrivers[slot].load(std::memory_order_acquire)!=key)continue;
                driveThread.store(GetCurrentThreadId(),std::memory_order_relaxed);driveCalls.fetch_add(1,std::memory_order_relaxed);
                auto steps=snapSteps[slot].load(std::memory_order_relaxed);
                const bool snap=steps&&snapSteps[slot].compare_exchange_strong(steps,steps-1,std::memory_order_relaxed);
                if(kDiagNoForce){nativeCalls.fetch_add(1,std::memory_order_relaxed);break;} // DIAG
                switch(apply(output,snap)) {
                case Applied::Forced:forcedCalls.fetch_add(1,std::memory_order_relaxed);break;
                case Applied::Native:nativeCalls.fetch_add(1,std::memory_order_relaxed);break;
                case Applied::Rejected:rejectedCalls.fetch_add(1,std::memory_order_relaxed);break;
                }
                break;
            }
            driveToPose(driver,deltaSeconds,context,output);
            for(std::size_t slot=0;key&&slot<kDriverSlots;++slot)if(ownedDrivers[slot].load(std::memory_order_acquire)==key) { // DIAG
                auto* master=output?*static_cast<TrackMaster**>(output):nullptr;std::uint32_t m=0xFFFF;
                if(master&&master->numTracks>static_cast<std::int32_t>(kModeTrack)){const auto& h=reinterpret_cast<TrackHeader*>(master+1)[kModeTrack];
                    m=(h.numData>0&&h.onFraction>0.0f)?static_cast<std::uint8_t>(data(master,h)[6]):0xFE;}
                diagMode.store(m|(static_cast<std::uint32_t>(read<std::uint8_t>(key+0x56))<<16)|(static_cast<std::uint32_t>(read<std::uint8_t>(key+0xB8))<<24)|(static_cast<std::uint32_t>(read<std::uint8_t>(key+0xB9))<<28));
                break;
            }
        }
        bool knocked(RE::Actor* actor) {
            auto* state=reinterpret_cast<std::byte*>(actor)+kActorState;
            const auto getter=(*reinterpret_cast<std::uint32_t(***)(void*)>(state))[kGetKnockState/sizeof(void*)];
            return getter(state)!=0;
        }
        // Movement thread (actor update or the graph physics step): compares
        // pointers only, like drive.
        char* movementRagdollQuery(void* manager,char** inWorld) noexcept {
            auto* result=ragdollInWorld(manager,inWorld);
            const auto key=reinterpret_cast<std::uintptr_t>(manager);
            for(const auto& slot:ownedManagers)if(key&&slot.load(std::memory_order_acquire)==key){if(inWorld&&*inWorld)**inWorld=0;break;}
            return result;
        }
        // Runs on the actor's own movement thread, where the native gate reads
        // the same actor; a knocked actor keeps the native route until Update
        // releases it.
        bool earlyMovementRoute(RE::Actor* actor) noexcept {
            const bool late=movementRoute(actor);
            const auto key=reinterpret_cast<std::uintptr_t>(actor);
            if(!late||!key)return late;
            for(const auto& slot:ownedActors)if(slot.load(std::memory_order_acquire)==key)return knocked(actor);
            return late;
        }
        // Drivers are published by acquire after a successful add.
        bool publishOwner(std::uintptr_t actor,std::uintptr_t manager) {
            for(std::size_t i=0;i<ownedManagers.size();++i) {
                std::uintptr_t empty=0;
                if(ownedManagers[i].compare_exchange_strong(empty,manager,std::memory_order_acq_rel)){ownedActors[i].store(actor,std::memory_order_release);return true;}
            }
            return false;
        }
        void publishDrivers(std::uintptr_t manager,const std::uintptr_t* drivers,std::uint32_t count) {
            for(std::size_t i=0;i<ownedManagers.size();++i)if(ownedManagers[i].load(std::memory_order_relaxed)==manager) {
                for(std::uint32_t g=0;g<count;++g){snapSteps[i*Runtime::kGraphCapacity+g].store(kSnapSteps,std::memory_order_relaxed);
                    ownedDrivers[i*Runtime::kGraphCapacity+g].store(drivers[g],std::memory_order_release);}
                return;
            }
        }
        // True for the one caller that retired the owner.
        bool claimOwner(std::uintptr_t manager) {
            for(std::size_t i=0;manager&&i<ownedManagers.size();++i) {
                auto expected=manager;
                if(!ownedManagers[i].compare_exchange_strong(expected,0,std::memory_order_acq_rel))continue;
                ownedActors[i].store(0,std::memory_order_release);
                for(std::size_t g=0;g<Runtime::kGraphCapacity;++g)ownedDrivers[i*Runtime::kGraphCapacity+g].store(0,std::memory_order_release);
                return true;
            }
            return false;
        }
        bool published(std::uintptr_t manager) {
            for(const auto& slot:ownedManagers)if(manager&&slot.load(std::memory_order_acquire)==manager)return true;
            return false;
        }
        std::atomic<std::uint32_t> handedBack{};
        // The engine's own add on an owned manager (its thread, before it
        // touches the ragdoll): retire the owner and remove Redux's ragdoll so
        // the native add starts from the state it expects.
        std::uint64_t nativeAddRagdoll(void* manager,void* args) noexcept {
            if(claimOwner(reinterpret_cast<std::uintptr_t>(manager))) {
                bool removed=false;(void)removeRagdoll(manager,&removed);
                handedBack.fetch_add(1,std::memory_order_relaxed);
            }
            return addRagdoll(manager,args);
        }
        // DIAG move-request trace
        using MoveRequest=void*(*)(RE::Actor*,float,float*,bool);MoveRequest moveRequest{};
        std::atomic<std::uint32_t> diagMoves{},diagMovesNonZero{};std::atomic<float> diagMoveSum{},diagPosDelta{};
        thread_local bool diagTraced{};
        constexpr std::uintptr_t kDiagSites[]{0xDDDB30,0xDDDF98,0xDDDFC2,0xDDE31D,0xDDE349,0xDDE41E,0xDDE4AA,0xDDDCEE};
        constexpr const char* kDiagSiteNames[]{"navMove","setVelKnock","setVel","setVel1800","zeroVel","setVelKnock2","deactivate","ddacd0"};
        using Pass=std::uint64_t(*)(void*,void*,void*,void*);std::array<Pass,8> diagOriginal{};
        std::array<std::atomic<std::uint32_t>,8> diagSiteCount{};std::array<std::atomic<std::uint64_t>,8> diagSiteLast{};
        template<int I> std::uint64_t diagSite(void* a,void* b,void* c,void* d) noexcept {
            const auto r=diagOriginal[I](a,b,c,d);
            if(diagTraced){diagSiteCount[I].fetch_add(1);diagSiteLast[I].store(r);}
            return r;
        }
        void* diagMove(RE::Actor* actor,float dt,float* t,bool mode) noexcept {
            if(!actor||actor->GetFormID()!=0x0009C8FB)return moveRequest(actor,dt,t,mode);
            struct Scope{Scope(){diagTraced=true;}~Scope(){diagTraced=false;}} scope;
            const auto before=actor->GetPosition();
            const float len=t?std::sqrt(t[0]*t[0]+t[1]*t[1]+t[2]*t[2]):-1.0f;
            auto* r=moveRequest(actor,dt,t,mode);
            const auto after=actor->GetPosition();
            diagMoves.fetch_add(1);if(len>0.001f)diagMovesNonZero.fetch_add(1);
            diagMoveSum.store(diagMoveSum.load()+len);diagPosDelta.store(diagPosDelta.load()+std::sqrt((after.x-before.x)*(after.x-before.x)+(after.y-before.y)*(after.y-before.y)));
            return r;
        }
        bool human(RE::Actor* actor) {const auto* race=actor->GetVisualsRace();return race&&race->GetFormID()==kHumanRace;}
        float distanceSquared(const RE::NiPoint3& a,const rock::api::Point3& b) {const float x=a.x-b.x,y=a.y-b.y,z=a.z-b.z;return x*x+y*y+z*z;}
        bool callTargets(std::uintptr_t base,std::uintptr_t site,std::uintptr_t target) {
            if(read<std::uint8_t>(base+site)!=0xE8)return false;
            return base+site+5+read<std::int32_t>(base+site+1)==base+target;
        }
        // The graph manager's graphs and their ragdoll drivers, read under the
        // manager's update lock. False when any graph lacks a ragdoll.
        struct Graphs {std::array<std::uintptr_t,Runtime::kGraphCapacity> graphs{},drivers{};std::uint32_t count{};bool unsupported{};};
        Graphs graphsOf(RE::BSAnimationGraphManager* manager) {
            Graphs result{};const auto address=reinterpret_cast<std::uintptr_t>(manager);
            RE::BSAutoLock lock(manager->updateLock);
            const auto count=read<std::uint32_t>(address+kManagerGraphCount);
            if(!count||count>Runtime::kGraphCapacity){result.unsupported=true;return result;}
            const auto storage=(read<std::uint32_t>(address+kManagerGraphFlags)&0x80000000u)?address+kManagerGraphStorage:read<std::uintptr_t>(address+kManagerGraphStorage);
            for(std::uint32_t i=0;i<count;++i) {
                const auto graph=read<std::uintptr_t>(storage+i*sizeof(void*));
                const auto driver=graph?read<std::uintptr_t>(graph+kGraphDriver):0;
                if(!driver||!read<std::uintptr_t>(driver+kDriverInterface)){result.unsupported=true;return result;}
                result.graphs[i]=graph;result.drivers[i]=driver;
            }
            result.count=count;return result;
        }
    }

    bool install() {
        if(installed)return true;
        const auto base=REL::Module::get().base();
        // The driver load right before the call (MOV RCX,[RDI+0x208]) pins the
        // per-step site; the manager functions are pinned by their functors.
        const bool site=callTargets(base,kDriveCall,kDriveToPose)&&std::memcmp(reinterpret_cast<void*>(base+kDriveCall-0x17),"\x48\x8b\x8f\x08\x02\x00\x00",7)==0;
        const bool movement=callTargets(base,kMovementRagdollQuery,kRagdollInWorld)&&std::memcmp(reinterpret_cast<void*>(base+kMovementRagdollQuery-4),"\x48\x8d\x55\x00",4)==0;
        const bool route=callTargets(base,kRouteEarlyCall,kMovementRoute)&&callTargets(base,kRouteLateCall,kMovementRoute);
        bool nativeAdds=true;for(const auto call:kNativeAddCalls)nativeAdds&=callTargets(base,call,kAddRagdoll);
        const bool manager=nativeAdds&&callTargets(base,kAddRagdoll+kFunctorCall,kAddFunctor)&&callTargets(base,kRemoveRagdoll+kFunctorCall,kRemoveFunctor)&&
            callTargets(base,kSetWorld+kFunctorCall,kSetWorldFunctor);
        if(!site||!movement||!route||!manager) {
            spdlog::error("Active ragdoll binary preflight failed (driveToPose site={}, movement query={}, movement route={}, graph manager={}); bActiveRagdoll unavailable",
                site,movement,route,manager);return false;
        }
        addRagdoll=reinterpret_cast<GraphManagerCall>(base+kAddRagdoll);removeRagdoll=reinterpret_cast<GraphManagerCall>(base+kRemoveRagdoll);
        setWorld=reinterpret_cast<GraphManagerCall>(base+kSetWorld);
        [&]<int... I>(std::integer_sequence<int,I...>){((diagOriginal[I]=reinterpret_cast<Pass>(F4SE::GetTrampoline().write_call<5>(base+kDiagSites[I],reinterpret_cast<std::uintptr_t>(&diagSite<I>)))),...);}(std::make_integer_sequence<int,8>{}); // DIAG
        moveRequest=reinterpret_cast<MoveRequest>(F4SE::GetTrampoline().write_call<5>(base+0xE0DB9A,reinterpret_cast<std::uintptr_t>(&diagMove))); // DIAG
        ragdollInWorld=reinterpret_cast<RagdollInWorld>(F4SE::GetTrampoline().write_call<5>(base+kMovementRagdollQuery,reinterpret_cast<std::uintptr_t>(&movementRagdollQuery)));
        movementRoute=reinterpret_cast<MovementRoute>(F4SE::GetTrampoline().write_call<5>(base+kRouteEarlyCall,reinterpret_cast<std::uintptr_t>(&earlyMovementRoute)));
        (void)F4SE::GetTrampoline().write_call<5>(base+kRouteLateCall,reinterpret_cast<std::uintptr_t>(&earlyMovementRoute));
        for(const auto call:kNativeAddCalls)(void)F4SE::GetTrampoline().write_call<5>(base+call,reinterpret_cast<std::uintptr_t>(&nativeAddRagdoll));
        driveToPose=reinterpret_cast<DriveToPose>(F4SE::GetTrampoline().write_call<5>(base+kDriveCall,reinterpret_cast<std::uintptr_t>(&drive)));
        installed=true;spdlog::info("Active ragdoll ready: driveToPose step site, movement ragdoll query, movement route and graph-manager ragdoll calls with their native add sites verified");return true;
    }

    void Runtime::block(std::uint32_t form) {
        for(auto& entry:_cooldowns)if(entry.form==form||!entry.form){entry={form,kBlockSeconds};return;}
    }
    void Runtime::release(Owned& owned,bool removeNative,const char* reason) {
        if(!owned.form)return;
        // A native add that already claimed the owner also removed the ragdoll.
        bool removed=false;
        if(claimOwner(owned.manager)&&removeNative) {
            // Only the same live 3D and graph manager; anything else was torn
            // down by the engine together with its ragdoll.
            auto actor=owned.handle.get();RE::BSTSmartPointer<RE::BSAnimationGraphManager> holder;
            if(actor&&actor->GetFormID()==owned.form&&reinterpret_cast<std::uintptr_t>(actor->Get3D())==owned.root&&
                actor->GetAnimationGraphManagerImpl(holder)&&reinterpret_cast<std::uintptr_t>(holder.get())==owned.manager) {
                (void)removeRagdoll(holder.get(),&removed);
                if(owned.assignedWorld){SetWorldArgs args{};(void)setWorld(holder.get(),&args);}
            }
        }
        spdlog::info("Active ragdoll released: actor={:08X} reason={} nativeRemove={} removed={}",owned.form,reason,removeNative,removed);
        owned={};
    }
    void Runtime::clear(bool worldLive) {
        for(auto& owned:_owned)release(owned,worldLive,"cleared");
        _world=0;_discovery=0;
    }
    void Runtime::acquire(const ni::Frame& frame,RE::Actor* actor,RE::ActorHandle handle) {
        Owned* slot=nullptr;for(auto& owned:_owned)if(!owned.form){slot=&owned;break;}
        if(!slot)return;
        RE::BSTSmartPointer<RE::BSAnimationGraphManager> holder;
        if(!actor->GetAnimationGraphManagerImpl(holder)||!holder){block(actor->GetFormID());return;}
        const auto graphs=graphsOf(holder.get());
        if(graphs.unsupported) {
            spdlog::warn("Active ragdoll skipped: actor={:08X} has no usable ragdoll driver",actor->GetFormID());block(actor->GetFormID());return;
        }
        bool needsWorld=false,removeWhenIdle=false;
        for(std::uint32_t i=0;i<graphs.count;++i) {
            needsWorld|=!read<std::uintptr_t>(graphs.graphs[i]+kGraphWorld);removeWhenIdle|=read<std::uint8_t>(graphs.drivers[i]+kDriverRemoveWhenIdle)!=0;
        }
        // The graph's world must be set for its physics step listener and for
        // add-to-world; Redux clears it again only if it set it (PLANCK's rule).
        if(needsWorld){SetWorldArgs args{reinterpret_cast<void*>(frame.bhkWorld),false};(void)setWorld(holder.get(),&args);}
        // Published before the add: the next movement update must not see a
        // ragdolled actor and deactivate its character controller.
        const auto manager=reinterpret_cast<std::uintptr_t>(holder.get());
        if(!publishOwner(reinterpret_cast<std::uintptr_t>(actor),manager)){if(needsWorld){SetWorldArgs args{};(void)setWorld(holder.get(),&args);}return;}
        bool added=false;(void)addRagdoll(holder.get(),&added);
        if(!added) {
            (void)claimOwner(manager);
            if(needsWorld){SetWorldArgs args{};(void)setWorld(holder.get(),&args);}
            spdlog::warn("Active ragdoll add refused: actor={:08X} graphs={} worldAssigned={}",actor->GetFormID(),graphs.count,needsWorld);
            block(actor->GetFormID());return;
        }
        *slot={handle,actor->GetFormID(),reinterpret_cast<std::uintptr_t>(actor->Get3D()),reinterpret_cast<std::uintptr_t>(holder.get()),
            graphs.graphs,graphs.drivers,graphs.count,needsWorld,actor->GetPosition()};
        publishDrivers(manager,graphs.drivers.data(),graphs.count);
        spdlog::info("Active ragdoll acquired: actor={:08X} graphs={} worldAssigned={} driverRemovesWhenIdle={}",
            slot->form,graphs.count,needsWorld,removeWhenIdle);
    }
    void Runtime::discover(Services& api,const ni::Frame& frame) {
        struct Candidate {RE::ActorHandle handle{};RE::Actor* actor{};float distance{};};
        std::array<Candidate,kActorCapacity> candidates{};std::size_t count=0;
        const std::size_t limit=api.settings.activeRagdollClosestOnly?1:kActorCapacity;
        auto* processes=RE::ProcessLists::GetSingleton();auto* player=RE::PlayerCharacter::GetSingleton();
        if(!processes||!player)return;
        const auto& handles=processes->highActorHandles;const auto total=(std::min)(handles.size(),256u);
        for(decltype(handles.size()) i=0;i<total;++i) {
            auto actor=handles[i].get();
            if(!actor||actor.get()==player||actor->IsDeleted()||actor->IsDisabled()||actor->IsDead(false)||!actor->Get3D()||!human(actor.get()))continue;
            const auto form=actor->GetFormID();bool owned=false,blocked=false;
            for(const auto& slot:_owned)owned|=slot.form==form&&slot.handle==handles[i];
            for(const auto& entry:_cooldowns)blocked|=entry.form==form;
            if(blocked||knocked(actor.get()))continue;
            const float distance=distanceSquared(actor->GetPosition(),frame.hmdPosition),reach=owned?kRetainGame:kReachGame;
            if(!std::isfinite(distance)||distance>reach*reach)continue;
            std::size_t insert=0;while(insert<count&&candidates[insert].distance<=distance)++insert;
            if(insert>=limit)continue;
            if(count<limit)++count;
            for(std::size_t j=count-1;j>insert;--j)candidates[j]=candidates[j-1];
            candidates[insert]={handles[i],actor.get(),distance};
        }
        for(auto& slot:_owned) {
            if(!slot.form)continue;
            bool wanted=false;for(std::size_t i=0;i<count;++i)wanted|=candidates[i].handle==slot.handle&&candidates[i].actor->GetFormID()==slot.form;
            if(!wanted)release(slot,true,"not selected");
        }
        for(std::size_t i=0;i<count;++i) {
            bool owned=false;for(const auto& slot:_owned)owned|=slot.form==candidates[i].actor->GetFormID()&&slot.handle==candidates[i].handle;
            if(!owned)acquire(frame,candidates[i].actor,candidates[i].handle);
        }
    }
    void Runtime::update(Services& api,const ni::Frame& frame) {
        const float delta=std::isfinite(frame.deltaSeconds)?(std::max)(0.0f,frame.deltaSeconds):0.0f;
        for(auto& entry:_cooldowns)if(entry.form&&(entry.seconds-=delta)<=0)entry={};
        static float diagTimer=0;diagTimer-=delta;
        if(diagTimer<=0){diagTimer=0.5f;
        // DIAG movement trace
        using Gate=bool(*)(RE::Actor*);using Controller=std::uintptr_t(*)(RE::Actor*);
        const auto base=REL::Module::get().base();
        RE::NiPointer<RE::TESObjectREFR> ref;
        if(auto* form=RE::TESForm::GetFormByID(0x0009C8FB))if(auto* actor=form->As<RE::Actor>();actor&&actor->Get3D()) {
            const auto a=reinterpret_cast<std::uintptr_t>(actor);
            const auto process=read<std::uintptr_t>(a+0x300);const auto high=process?read<std::uintptr_t>(process+0x10):0;
            const auto cc=reinterpret_cast<Controller>(base+0xDC42E0)(actor);
            const auto body=cc?read<std::uintptr_t>(cc+0x470):0;
            bool owned=false;for(const auto& slot:_owned)owned|=slot.form==0x0009C8FB;
            const auto pos=actor->GetPosition();
            if(cc)spdlog::info("AR diag support: layer={} count={} body={:X} dynamic={} state={} surfVel=({:.2f},{:.2f},{:.2f}) wantState={}",read<std::int32_t>(cc+0x420),read<std::int32_t>(cc+0x388),read<std::uintptr_t>(cc+0x390),
                read<std::uint8_t>(cc+0x270),read<std::uint8_t>(cc+0x271),read<float>(cc+0x290),read<float>(cc+0x294),read<float>(cc+0x298),read<std::int32_t>(cc+0x304));
            if(cc)spdlog::info("AR diag cc: flags={:08X} numCollisions={} pushCount={} bumped={:X} bumpedChar={:X} bumpedForce={:.2f} speedPct={:.2f} vel=({:.2f},{:.2f},{:.2f}) state54={}",read<std::uint32_t>(cc+0x300),read<std::uint32_t>(cc+0x434),
                read<std::uint32_t>(cc+0x350),read<std::uintptr_t>(cc+0x3A0),read<std::uintptr_t>(cc+0x3A8),read<float>(cc+0x398),read<float>(cc+0x34C),read<float>(cc+0x250),read<float>(cc+0x254),read<float>(cc+0x258),
                reinterpret_cast<int(*)(std::uintptr_t)>(base+0x1726960)(cc+0x2A0));
            if(cc){const auto world=reinterpret_cast<std::uintptr_t(*)(std::uintptr_t)>(read<std::uintptr_t>(read<std::uintptr_t>(cc)+0x210))(cc);
                int index=-1;std::uint32_t count=0;
                if(world){const auto list=read<std::uintptr_t>(world+0xE8);count=read<std::uint32_t>(world+0xF8);
                    for(std::uint32_t i=0;list&&i<count&&i<512;++i)if(read<std::uintptr_t>(list+8*i)==cc){index=static_cast<int>(i);break;}}
                spdlog::info("AR diag rigid list: world={:X} count={} ccIndex={}",world,count,index);}
            spdlog::info("AR diag mode: {:08X} (low16 track16 mode, 0x56 driver mode, B8 powered, B9 rigid)",diagMode.load());
            {std::string t;for(int i=0;i<8;++i){char b[64];std::snprintf(b,sizeof(b)," %s=%u/%llX",kDiagSiteNames[i],diagSiteCount[i].exchange(0),static_cast<unsigned long long>(diagSiteLast[i].load()&0xFFFFFFFF));t+=b;}
             spdlog::info("AR diag sites:{}",t);}
            spdlog::info("AR diag moves: calls={} nonZero={} requested={:.1f} applied={:.1f}",diagMoves.exchange(0),diagMovesNonZero.exchange(0),diagMoveSum.exchange(0.0f),diagPosDelta.exchange(0.0f));
            spdlog::info("AR diag: owned={} f43C={:08X} gate={} high58E={} high58F={} cc={:X} ccBody={:X} stepGate={} pos=({:.0f},{:.0f},{:.0f})",owned,
                read<std::uint32_t>(a+0x43C),reinterpret_cast<Gate>(base+0xDCE360)(actor),high?read<std::uint8_t>(high+0x58E):255,
                high?read<std::uint8_t>(high+0x58F):255,cc,body,body?read<std::uint8_t>(body+0xA8):255,pos.x,pos.y,pos.z);
            havok::BodySample sample{};
            const auto ccId=body?read<std::uint32_t>(body+0x10):0x7FFFFFFFu;
            std::string filters;
            for(const auto& slot:_owned)if(slot.form==0x0009C8FB)for(std::uint32_t g=0;g<slot.graphCount;++g) {
                const auto iface=read<std::uintptr_t>(slot.drivers[g]+kDriverInterface);const auto ragdoll=iface?read<std::uintptr_t>(iface+0x18):0;
                const auto ids=ragdoll?read<std::uintptr_t>(ragdoll+0x20):0;const auto n=ragdoll?read<std::uint32_t>(ragdoll+0x28):0;
                for(std::uint32_t i=0;ids&&i<n&&i<20;++i){const auto id=read<std::uint32_t>(ids+4*i);char t[48];
                    if(api.read(id,sample))std::snprintf(t,sizeof(t)," %u:%08X/%08X/%d",id,sample.filter,sample.flags,sample.island);else std::snprintf(t,sizeof(t)," %u:?",id);filters+=t;}
            }
            const bool ccRead=ccId!=0x7FFFFFFFu&&api.read(ccId,sample);
            spdlog::info("AR diag filters: ccBody={} ccFilter={:08X} ccFlags={:08X} ragdoll={}",ccId,ccRead?sample.filter:0,ccRead?sample.flags:0,filters);
        }
        }
        if(!installed||!api.settings.activeRagdoll||!frame.worldReady||!frame.bhkWorld){clear(frame.worldReady&&frame.world==_world);return;}
        // Menus freeze graph updates; owned actors are held, not released.
        if(frame.menuBlocked||!frame.hmdValid)return;
        if(_world&&_world!=frame.world)clear(false);
        _world=frame.world;
        for(auto& slot:_owned) {
            if(!slot.form)continue;
            auto actor=slot.handle.get();
            if(!actor||actor->GetFormID()!=slot.form||actor->IsDeleted()||actor->IsDisabled()||reinterpret_cast<std::uintptr_t>(actor->Get3D())!=slot.root){release(slot,false,"unloaded");continue;}
            // Native death and knockdown ragdolls belong to the engine, which
            // also removes the ragdoll after get-up.
            if(actor->IsDead(false)){release(slot,false,"dead");continue;}
            if(knocked(actor.get())||!published(slot.manager)){release(slot,false,"native ragdoll");block(slot.form);continue;}
            RE::BSTSmartPointer<RE::BSAnimationGraphManager> holder;
            const auto graphs=actor->GetAnimationGraphManagerImpl(holder)&&holder&&reinterpret_cast<std::uintptr_t>(holder.get())==slot.manager?graphsOf(holder.get()):Graphs{};
            bool same=!graphs.unsupported&&graphs.count==slot.graphCount;
            for(std::uint32_t i=0;same&&i<slot.graphCount;++i)same=graphs.graphs[i]==slot.graphs[i]&&graphs.drivers[i]==slot.drivers[i]&&read<std::uintptr_t>(graphs.graphs[i]+kGraphWorld);
            if(!same){release(slot,false,"graph changed");block(slot.form);continue;}
            const auto position=actor->GetPosition();
            const float jumpX=position.x-slot.position.x,jumpY=position.y-slot.position.y,jumpZ=position.z-slot.position.z;
            slot.position=position;
            if(jumpX*jumpX+jumpY*jumpY+jumpZ*jumpZ>kWarpGame*kWarpGame){release(slot,true,"placed");continue;}
            if(distanceSquared(position,frame.hmdPosition)>kRetainGame*kRetainGame)release(slot,true,"out of range");
        }
        _discovery-=delta;
        if(_discovery<=0){discover(api,frame);_discovery=kDiscoverySeconds;}
        _logInterval-=delta;
        if(_logInterval<=0) {
            std::size_t owned=0;for(const auto& slot:_owned)owned+=slot.form!=0;
            const auto calls=driveCalls.exchange(0,std::memory_order_relaxed);
            if(owned||calls)spdlog::info("Active ragdoll: owned={} handedBack={} driveCalls={} forced={} native={} rejected={} driveThread={} updateThread={}",owned,
                handedBack.exchange(0,std::memory_order_relaxed),calls,
                forcedCalls.exchange(0,std::memory_order_relaxed),nativeCalls.exchange(0,std::memory_order_relaxed),rejectedCalls.exchange(0,std::memory_order_relaxed),
                driveThread.load(std::memory_order_relaxed),GetCurrentThreadId());
            _logInterval=1.0f;
        }
    }
}
