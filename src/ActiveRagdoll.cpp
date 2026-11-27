#include "ActiveRagdoll.h"
#include "HookSites.h"
#include "Decals.h"
#include "PoseMath.h"
#include "ActorKinds.h"
#include "Profile.h"
#include <F4SE/F4SE.h>
#include <REL/Relocation.h>
#include <RPS/Runtime/BodyGravity.h>
#include <RE/Bethesda/Actor.h>
#include <RE/Bethesda/BSAnimationGraph.h>
#include <RE/Bethesda/ProcessLists.h>
#include <RE/Bethesda/TESRace.h>
#include <Windows.h>
#include <intrin.h>
#include <spdlog/spdlog.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <intrin.h>

namespace scissors::active_ragdoll {
    namespace {
        // FO4VR 1.2.72, ghidra_fo4vr raw disassembly.
        // 1416A3EE0 (GraphPhysicsStepListener, before the whole physics update)
        // loads the driver from graph+0x208 and calls driveToPose once per step.
        constexpr std::uintptr_t kDriveToPose=0x177E7C0,kDriveCall=0x16A400F;
        // 1416A40B0 (graph update) maps the simulated ragdoll pose back onto the
        // animation pose through postPhysics; the driver is graph+0x208 again.
        constexpr std::uintptr_t kPostPhysics=0x177FCE0,kPostPhysicsCall=0x16A429A;
        // Actor's ModifyAnimationUpdateData (140E15470, the Actor vtable's +0x4E0;
        // the player's override calls it directly) fills the graph update's data:
        // +0x18 the fewest bones to generate (0 leaves it to the animation bone LOD,
        // bUseAnimationBoneLOD, which gave NPCs out of view or far away 0, 1 or 93
        // of 144 bones while the drive kept running on an empty pose; 0xFFFF is
        // all, the player's value) and +0x1A forces the update (Actor+0x43C bits
        // 17 and 29, set by the kill function for a dying actor).
        constexpr std::uintptr_t kActorVtable=0x2D7C680,kActorUpdateDataSlot=0x4E0,kActorUpdateData=0xE15470;
        constexpr std::size_t kUpdateMinBones=0x18,kUpdateForce=0x1A;
        // hkaSkeletonMapper::mapPose (1418F7350: mapper, pose A model, original
        // pose B local, pose B model in and out, constraint source). The driver
        // always passes source 2, which pulls the mapped bones back to the lengths
        // of the original pose: the ragdoll's reference pose going from animation
        // to ragdoll (mapHighResPoseLocalToLowResPoseLocal, 1417801B0), the
        // animation pose coming back (141928D10, two sites). Owned drivers map with
        // no constraint (0), PLANCK's dontRestrictBoneLengths settings, so the
        // bodies aim at the animation's own bones and the pose reports where they are.
        constexpr std::uintptr_t kMapPose=0x18F7350;
        constexpr std::uintptr_t kMapPoseCalls[]{0x17802B2,0x1928DC1,0x1928E54};
        constexpr std::uint32_t kMapNoConstraints=0;
        // bhkNPCollisionObject's world update (141E09890) writes a dynamic
        // body's transform onto its scene node (141E06B00: node world +0x70,
        // rows are the local axes, translation +0xA0). Ragdoll bone nodes take
        // their bodies' transforms here, after the graph wrote the pose.
        constexpr std::uintptr_t kNodeFromBody=0x1E06B00,kNodeFromBodyCall=0x1E09B56,kCollisionNode=0x10;
        // NiAVObject world transform: rotation +0x70, translation +0xA0 (both written by
        // kNodeFromBody from its array), scale +0xAC.
        constexpr std::uintptr_t kNodeWorldScale=0xAC;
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
        // 140E0E8F0). The early route's step is the movement controller's
        // speed (+0x318 vfunc +0x38, plus 140E13500's path correction), which
        // is zero for an animation-driven walk; only the late route carries
        // the graph's root motion and reports its speed back (140E17B60).
        // Once the ragdoll is in the world, the graph update runs inside the
        // physics step (graph step listener), so the late route's own move,
        // CALL [RAX+0x568] at 140E0EF20, misses that step and the character
        // controller keeps its old velocity. Owned actors keep the engine's
        // route; their late move is kept and made at the start of their next
        // movement update, at the early route's call.
        constexpr std::uintptr_t kMovementRoute=0xDCE360,kRouteEarlyCall=0xDCD9D3,kLateMoveCall=0xE0EF20;
        // The early route ends in the actor's move, CALL [RAX+0x568] at
        // 140DCDF94 (Actor vfunc 0x140E0D9D0: actor, dt, displacement,
        // rotation; every branch of the route reaches it). The displacement
        // is in the actor's own frame (+y forward): the move rotates it by his
        // heading and moves his character controller; rotation element 2 adds
        // to his heading. Replacing the displacement moved a hostile NPC in
        // combat at exactly the asked speed, through the controller's
        // collision.
        constexpr std::uintptr_t kMoveCall=0xDCDF94;
        constexpr std::size_t kActorMoveSlot=0x568/sizeof(std::uintptr_t);
        // What an actor's animation walks at. The early route stores its
        // movement controller's answer in his process before it moves him
        // (140DCD970): the speed through 140EC7CF0 (middle-high +0x430) and
        // the direction, an angle from his facing (0 forward, pi/2 to his
        // right: 142573C20 turns it into the unit vector (sin, cos) the move
        // is made along), through 140EC7D90 (middle-high +0xC0). Raw
        // disassembly of both setters and of their getters (140EC7CD0,
        // 140E09640). His animation graph reads them through channels his
        // CreateAnimationChannels (140E0C8xx) makes, every graph update:
        // BSTAnimationGraphDataChannel<Actor,float,ActorDirectionChannel>
        // (vtable 142D7DE10) and ...ActorSpeedChannel (142D7DE30), slot 1 the
        // poll (140E3FDF0, 140E3FFD0: channel +0x28 the actor, +0x18 the
        // value). Direction is the angle over 2 pi; Speed is the speed over
        // his scale, and its poll queues the move start and stop (process
        // events 0x5E, 0x5F) as the speed crosses 5 units/s. A steered actor
        // stood still to his animation because the controller's answer, not
        // the replaced move, was what the channels read.
        constexpr std::uintptr_t kDirectionChannelPollSlot=0x2D7DE18,kSpeedChannelPollSlot=0x2D7DE38,kDirectionChannelPoll=0xE3FDF0,kSpeedChannelPoll=0xE3FFD0;
        constexpr std::uintptr_t kSetMovementSpeed=0xEC7CF0,kSetMovementDirection=0xEC7D90,kChannelActor=0x28;
        // A steered actor does not attack (a stagger is no time to aim).
        // Actor actions reach the action processor 140E75200 through
        // 140F9BEF0 (98 callers, the stagger start among them: MOV RDX,RCX;
        // MOV RCX,[processor]; JMP 140E75200) and ActorMediator's re-dispatch
        // (CALL at 140E75316). Its other direct callers are flight and hover
        // actions (rows 77-80 and the flight state's own row), which no human
        // takes. The processor returns false without cleanup when the actor's
        // graph is not ready (140E75224); an attack action of a steered actor
        // is refused the same way, before it starts. Action data (constructor
        // 1401715E0): +0x08 source reference, +0x18 BGSAction. Attack actions
        // are default objects: DEFAULT_OBJECT_DATA (143712E80, 0x20-byte rows)
        // names each row, and the manager (accessor 14006BED0) holds row r's
        // form at +0x20 + 8r (row 63, Action Stagger Start, is the +0x218 the
        // hit stagger reads). The engine's own staggered flag (Actor+0x134 bit
        // 10) is no substitute: no attack decision reads it (its readers are
        // stagger refusal, hit processing, disarm, combat magic, interrupt
        // cast and player code).
        constexpr std::uintptr_t kPerformActionJump=0xF9BEFA,kRedispatchCall=0xE75316,kActionProcessor=0xE75200,kDefaultObjects=0x6BED0,kDefaultObjectTable=0x3712E80;
        constexpr std::uintptr_t kActionSource=0x08,kActionForm=0x18,kDefaultObjectForms=0x20,kDefaultObjectRowBytes=0x20;
        struct AttackRow {std::uint32_t row;const char* name;};
        // Starts of attacks only: releases and interrupts still end one already under way.
        constexpr AttackRow kAttackRows[]{{33,"Action LeftAttack"},{37,"Action RightAttack"},{41,"Action DualAttack"},{58,"Action Left Power Attack"},
            {59,"Action Right Power Attack"},{60,"Action Dual Power Attack"},{61,"Action Left Sync Attack"},{62,"Action Right Sync Attack"},{112,"Action Melee"},
            {113,"Action Fire Single"},{114,"Action Fire Charge"},{115,"Action Fire Charge Hold"},{116,"Action Fire Auto"},{118,"Action Throw"},{148,"Action Flip-Throw"}};
        // Every native caller of the graph manager's add (knock and push
        // 140ED7E20, death, get-up and the other ragdoll entries) wants the
        // ragdoll for the engine. On an owned manager SCISSORS hands it back
        // there: it stops driving, removes its ragdoll and lets the native add
        // run with the engine's own flags.
        constexpr std::uintptr_t kNativeAddCalls[]{0xED817B,0xEC8143,0xDB4DC9,0xDF1874,0xDC0A89,0xDC757E,0xE04B56,0x1486645};
        // Every native caller of the graph manager's set-world. The graph's
        // set-world (vfunc +0x28, 1416AEB40) only stores graph+0x3B8, and its
        // remove (vfunc +0x20, 1416AEA40) does nothing while that is null: a
        // world taken from a graph whose ragdoll is in the physics world leaves
        // the ragdoll there, undriven and impossible to remove, and the limbs
        // collapse onto the root. Actor vfunc 172 (140DC7710, at 140DC7B03)
        // passes null whenever the sit/sleep state is set, which takes the
        // world SCISSORS assigned to a seated actor. SCISSORS hands the actor back
        // first, as for a native add.
        constexpr std::uintptr_t kNativeSetWorldCalls[]{0xEC9486,0xECEEDE,0xED80ED,0xEC807F,0xDB4EF9,0xDC7B03,0xE04A48,0xE1502D,0xFF215D,0x1486606};
        // The graph manager's driver reset (140EDECE0: per graph, vfunc +0x30
        // 1416AEB50 -> hkbRagdollDriver reset 14177FEE0) rebinds the driver's
        // ragdoll and frees its pose buffers and frame state while the ragdoll
        // stays in the world: an owned ragdoll then falls in a heap although
        // SCISSORS still forces its controls. Callers: the sit/sleep state change
        // to normal (140EC8D80 at 140EC943D, after it re-adds the character
        // controller), AddRagdollHandler (140FF1BB8) and 140EDEDC0 (140EDEDE9).
        constexpr std::uintptr_t kResetDrivers=0xEDECE0,kResetDriversFunctor=0x8119C0; // functor call at +0x8F as for the others
        constexpr std::uintptr_t kNativeResetCalls[]{0xEC943D,0xEDEDE9,0xFF1BB8};
        constexpr std::uintptr_t kGraphDriver=0x208,kGraphWorld=0x3B8,kDriverInterface=0x70,kDriverRemoveWhenIdle=0x1C;
        // The driver's ragdoll interface is an hkbnpRagdollInterface (vtable
        // 0x142E04498 by RTTI). Its slot +0x50 (0x1417B76D0: MOV RAX,[RCX+0x18];
        // MOV RAX,[RAX+0x40]; RET) returns the ragdoll skeleton (hkaSkeleton):
        // driveToPose (call at 0x14177E94A) and the pose extraction 0x141781370
        // (0x1417813AA) size their per-bone arrays by its bone count (+0x30),
        // and driveToPose passes its parents (+0x18) to the local-to-model pose
        // routine 0x141909890 (int16, -1 = root). driveToPose copies one palette
        // index per ragdoll bone from the rigid and powered tracks (0x14177EC30,
        // 0x14177EB90), so palette entry i controls ragdoll bone i.
        // The ragdoll skeleton has no bone names (name 0 is null), so bones map
        // to bodies through the ragdoll (hknpRagdoll, an
        // hknpPhysicsSystem, built by 0x14195E1A0): hknpBodyId array at +0x20
        // (count +0x28) and, copied from its data, the bone-to-body index map at
        // +0x48 (int32, count +0x50). The interface's body-to-bone lookup
        // (0x1417B78B0) finds a body id in +0x20 and that index in +0x48.
        constexpr std::uintptr_t kRagdollInterfaceVtable=0x2E04498,kSkeletonGetterSlot=0x50,kSkeletonGetter=0x17B76D0;
        constexpr std::uintptr_t kInterfaceRagdoll=0x18,kRagdollSkeleton=0x40,kRagdollBodyIds=0x20,kRagdollBoneToBody=0x48,kArraySize=0x8;
        // Manager graph array (engine iterators above): flags +0x40 (bit 31 =
        // inline storage at +0x48, else a pointer there), count +0x50.
        constexpr std::uintptr_t kManagerGraphFlags=0x40,kManagerGraphStorage=0x48,kManagerGraphCount=0x50;
        // The knock state is the 4-bit field at Actor+0x130, bits 22-25 (0 =
        // normal): the console's GetKnockedState (1404B50C0) and the engine's
        // knocked-or-ragdolled test (140DDA900) read it so. The ActorState
        // virtual 140E13A10 is the sit/sleep state (Actor+0x134 bits 19-20 and
        // furniture), not this.
        constexpr std::uintptr_t kKnockFlags=0x130;
        constexpr std::uint32_t kKnockShift=22,kKnockMask=0xF;
        // Life state in the same word, bits 18-21 (Actor::IsDead, vtable slot
        // 0xC0 at 0x140DDA8B0): 3 unconscious, 8 bleedout.
        constexpr std::uint32_t kLifeShift=18,kLifeMask=0xF,kLifeUnconscious=3,kLifeBleedout=8;
        // Sit/sleep state (sitting, sleeping, furniture): non-zero exactly when
        // bits 19-20 of Actor+0x134 are set (ActorState slot 0x25 at
        // 0x140E13A10; Kill and RagdollStartHandler test the same 0x180000).
        constexpr std::uintptr_t kSitSleepFlags=0x134;
        constexpr std::uint32_t kSitSleepMask=0x180000;
        // PLANCK's activeRagdollStartDistance / EndDistance (50 and 60 Havok
        // units, ~50 m), measured here from the HMD; the kActorCapacity
        // nearest take it.
        constexpr float kReachGame=3500.0f,kRetainGame=4200.0f,kDiscoverySeconds=0.25f,kBlockSeconds=2.0f;
        constexpr float kLostCheckSeconds=0.25f,kLostSeconds=1.0f,kLostBelowGame=-5.0f,kLostAwayGame=80.0f,kReseatSeconds=0.5f;
        // Seated and special-idle actors (graphs the engine keeps out of the
        // physics world) only this close: posed actors fill a 50 m reach.
        // A far one is passed over quietly and looked at again after
        // kFarIdleSeconds.
        constexpr float kNearReachGame=240.0f,kNearRetainGame=320.0f,kFarIdleSeconds=3.0f;
        // Ranking keeps an owned actor until a newcomer is this much closer
        // (distance ratio), so two actors near the last place do not trade
        // the ragdoll every scan.
        constexpr float kOwnedRankShare=0.6f;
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
        constexpr std::uint32_t kPoseTrack=2,kRigidTrack=13,kPoweredTrack=15,kModeTrack=16;
        constexpr std::uint8_t kTrackDisabled=0x10,kComputeWorldFromModel=2;
        constexpr std::size_t kMaxPoseBones=256,kPoseBoneBytes=0x30,kPoseRotation=0x10; // pose track: hkQsTransform per bone
        // hkaKeyFrameHierarchyUtility::ControlData (Havok defaults) and
        // hkbPoweredRagdollControlData. Gains and motor values are PLANCK's.
        struct RigidControl {
            float hierarchyGain{0.17f},velocityDamping{0.0f},accelerationGain{1.0f},velocityGain{0.6f},positionGain{0.05f},
                positionMaxLinearVelocity{1.4f},positionMaxAngularVelocity{1.8f},snapGain{0.1f},snapMaxLinearVelocity{0.3f},
                snapMaxAngularVelocity{0.3f},snapMaxLinearDistance{0.03f},snapMaxAngularDistance{0.1f};
        };
        struct PoweredControl {float maxForce{500.0f},tau{0.8f},damping{1.0f},proportionalRecoveryVelocity{5.0f},constantRecoveryVelocity{0.2f};};
        static_assert(sizeof(RigidControl)==0x30&&sizeof(PoweredControl)==0x14);
        // The gains are shares of the error removed per step, so they are tuned at
// one step rate and converted to the same correction per second at any
// other (a low frame rate would otherwise loosen every body).
constexpr float kHierarchyGain=0.6f,kVelocityGain=0.6f,kPositionGain=0.05f,kGainStepsPerSecond=90.0f;
        // How fast position error may be caught up (m/s). Havok's 1.4 is below
        // running speed: an attacking NPC's hands lagged 14 cm on average, 76 cm
        // at the peak of a swing.
        constexpr float kCatchUpLinear=7.0f;
        // Rigid on fraction above 1 makes the driver blend the two controllers
        // (rigid weight = 1 - powered on fraction) instead of rigid-only.
        constexpr float kPoweredOnFraction=0.05f,kBlendOnFraction=1.1f;
        // No snap gains after an add (PLANCK's 0.1 s at 100 m/s): placeBodies starts the bodies on their
        // pose, so that snap had nothing to catch up and threw whole bodies 9 m up when one touched something.

        constexpr std::size_t kDriverSlots=Runtime::kActorCapacity*Runtime::kGraphCapacity;
        // One owner per slot: actor, graph manager and its drivers at
        // slot*kGraphCapacity. Published on the frame thread; read by the
        // driveToPose, movement and native-add hooks on physics and actor
        // threads, which compare pointers only and never dereference an entry.
        // The manager entry is the claim: whoever exchanges it to 0 (Update's
        // release or a native add) retires the owner, exactly once.
        std::array<std::atomic<std::uintptr_t>,kDriverSlots> ownedDrivers{};
        std::array<std::atomic<std::uintptr_t>,kDriverSlots> ownedGraphs{}; // the drivers' graphs
        std::array<std::atomic<std::uintptr_t>,Runtime::kActorCapacity> ownedActors{},ownedManagers{};
        // Per owner: a seated or special-idle actor that dies or passes out
        // goes limp (set by Update, read by the drive hook).
        std::array<std::atomic<bool>,Runtime::kActorCapacity> limp{};
        // Per owner: the world its graphs hold while owned; whether the engine
        // has since set that world itself (it then stays when SCISSORS lets go);
        // and the native call site that handed the actor back (RVA, 0 = none).
        std::array<std::atomic<std::uintptr_t>,Runtime::kActorCapacity> ownedWorlds{};
        std::array<std::atomic<bool>,Runtime::kActorCapacity> engineWorld{};
        std::array<std::atomic<std::uint32_t>,Runtime::kActorCapacity> handBackSite{};
        std::atomic<std::uint64_t> driveCalls{},forcedCalls{},nativeCalls{},rejectedCalls{};
        std::atomic<std::uint32_t> driveThread{};
        // Trace evidence for where an owner's drive runs: per caller (the return address's
        // RVA, first kDriveSites seen), the calls made inside and outside the physics step,
        // since the last report. Written by the drive hook, read and reset by Update.
        constexpr std::size_t kDriveSites=4;
        // lockOwned: the world's write lock (hknpWorld +0x6D8, owner thread id first) was this
        // thread's at the call.
        struct DriveSite {std::atomic<std::uint32_t> rva{};std::atomic<std::uint32_t> inside{},outside{},unknown{},lockOwned{};};
        std::array<DriveSite,kDriveSites> driveSites{};
        void recordDriveSite(std::uintptr_t returnAddress) noexcept;
        bool installed{},skeletonReady{};

        using DriveToPose=void(*)(void*,float,void*,void*);
        using PostPhysics=void(*)(void*,void*,float,void*);
        PostPhysics postPhysics{};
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
        // A gain tuned at kGainStepsPerSecond, for this step's length.
        float gainPerStep(float gain,float deltaSeconds) noexcept {
            return 1.0f-std::pow(1.0f-gain,std::clamp(deltaSeconds,1.0f/240.0f,0.05f)*kGainStepsPerSecond);
        }
        // PLANCK's driveToPose policy on FO4VR's tracks. Native full ragdoll
        // (powered only, zero force) and native get-up (computed world from
        // model) are left untouched.
        Applied apply(void* output,float deltaSeconds) noexcept {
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
            const float hierarchy=gainPerStep(kHierarchyGain,deltaSeconds),velocity=gainPerStep(kVelocityGain,deltaSeconds),position=gainPerStep(kPositionGain,deltaSeconds);
            for(std::int16_t i=0;i<rigid.numData;++i) {
                auto& control=*reinterpret_cast<RigidControl*>(data(master,rigid)+i*rigid.elementSize);
                control.hierarchyGain=hierarchy;control.velocityGain=velocity;control.positionGain=position;
                control.positionMaxLinearVelocity=kCatchUpLinear;
            }
            const PoweredControl motor{};
            for(std::int16_t i=0;i<powered.numData;++i)std::memcpy(data(master,powered)+i*powered.elementSize,&motor,sizeof(motor));
            return Applied::Forced;
        }
        // The engine's own dead ragdoll on the same tracks: powered controls
        // at zero force, rigid controls off (what apply() leaves as Native).
        Applied applyLimp(void* output) noexcept {
            auto* master=output?*static_cast<TrackMaster**>(output):nullptr;
            if(!master||master->numTracks<=static_cast<std::int32_t>(kPoweredTrack)||master->numTracks>=128||
                master->numBytes<static_cast<std::int32_t>(sizeof(TrackMaster)+sizeof(TrackHeader)*master->numTracks)||master->numBytes>(1<<20))return Applied::Rejected;
            auto* headers=reinterpret_cast<TrackHeader*>(master+1);
            auto& rigid=headers[kRigidTrack];auto& powered=headers[kPoweredTrack];
            if(!usable(*master,powered,sizeof(PoweredControl)))return Applied::Rejected;
            rigid.onFraction=0.0f;
            force<PoweredControl>(master,powered,1.0f);
            reinterpret_cast<PoweredControl*>(data(master,powered))->maxForce=0.0f;
            return Applied::Forced;
        }
        // Impacts: a struck ragdoll bone of an owner's first graph gives way and
        // recovers (RagdollImpacts publishes, the drive applies). Per owner and
        // bone: the strength (float bits, low half) and the millisecond tick it
        // was set (high half). looseCount is the bone count of the skeleton the
        // entries index (0: none set); the drive loosens only a rigid track
        // whose palette holds exactly that many bones.
        std::array<std::atomic<std::uint64_t>,Runtime::kActorCapacity*kMaxRagdollBones> loose{};
        std::array<std::atomic<std::uint32_t>,Runtime::kActorCapacity> looseCount{};
        std::atomic<std::uint64_t> loosenedSteps{},looseMismatches{};
        // Per owner, published by Update from his root's speed: the share of
        // a loosened bone's velocity gain that stays (0 standing, 1 from a
        // brisk walk). The velocity gain is what carries a body along with
        // its animation's own motion; at the full loosening a running NPC
        // left the loosened limbs 40-100 cm behind.
        constexpr float kFollowFromGame=20.0f,kFollowFullGame=150.0f,kFollowSmoothing=0.25f;
        std::array<std::atomic<float>,Runtime::kActorCapacity> follow{};
        void publishFollow(std::size_t owner,float speedGame) noexcept {
            const float t=std::clamp((speedGame-kFollowFromGame)/(kFollowFullGame-kFollowFromGame),0.0f,1.0f);
            const float previous=follow[owner].load(std::memory_order_relaxed);
            follow[owner].store(previous+(t*t*(3.0f-2.0f*t)-previous)*kFollowSmoothing,std::memory_order_relaxed);
        }
        // At full strength a bone keeps this share of its keyframe hierarchy,
        // velocity and position gains, so an impulse carries the limb instead
        // of being matched back to the animation within a few steps.
        constexpr float kLooseGainScale=0.05f;
        // Reactions, per owner (published by Update, read by the move and
        // drive hooks). Root authority: whether he is steered, his world
        // velocity (x, y float bits), his turn rate (float bits) and whether
        // he may start attacks. Pose authority: the plan's floats under
        // a sequence counter (odd while Update writes), whether a plan is
        // active, and the animation skeleton the drive found the leg bones of.
        std::array<std::atomic<bool>,Runtime::kActorCapacity> steered{};
        std::array<std::atomic<std::uint64_t>,Runtime::kActorCapacity> steerVelocity{};
        std::array<std::atomic<std::uint32_t>,Runtime::kActorCapacity> steerTurn{};
        std::array<std::atomic<bool>,Runtime::kActorCapacity> steerAttacks{};
        // Per owner: his animation is told he moves at this world velocity
        // (x, y float bits) while steered (Steering::walks, walk).
        std::array<std::atomic<bool>,Runtime::kActorCapacity> steerWalks{};
        std::array<std::atomic<std::uint64_t>,Runtime::kActorCapacity> steerWalk{};
        // Per owner, from his first graph's drive: how his animation moves him
        // (stride()). x, y float bits and the tick (ms) it was measured at.
        std::array<std::atomic<std::uint64_t>,Runtime::kActorCapacity> strideVelocity{},strideTick{};
        // Per owner, from Update: his root's horizontal world velocity, smoothed
        // over a few updates (x, y float bits), so a stagger starts from it.
        constexpr float kRootVelocitySmoothing=0.25f;
        std::array<std::atomic<std::uint64_t>,Runtime::kActorCapacity> rootVelocities{};
        constexpr std::size_t kPlanFloats=22; // weight, drop, lean x/y, ankles 2x3, foot pitch 2, hunch, arm weights 2, hands 2x3, legs
        std::array<std::array<std::atomic<std::uint32_t>,kPlanFloats>,Runtime::kActorCapacity> planValues{};
        std::array<std::atomic<std::uint32_t>,Runtime::kActorCapacity> planSequence{};
        std::array<std::atomic<bool>,Runtime::kActorCapacity> planActive{};
        std::array<std::atomic<std::uintptr_t>,Runtime::kActorCapacity> poseSkeleton{};
        std::atomic<std::uint64_t> steeredMoves{},poseSteps{},poseRejected{},refusedAttacks{},passedAttacks{};
        // Bone tracking evidence (trace()). Per owner, relaxed: how often his
        // graph ran, the longest pause between drives, and his attack starts
        // passed and refused.
        std::atomic<bool> tracing{};
        std::array<std::atomic<std::uint32_t>,Runtime::kActorCapacity> traceDrives{},traceMaps{},traceAttacks{},traceRefused{};
        // Locomotion trace: how often an owner's route was animation driven
        // (late) or early, and what his moves carried (count and summed step
        // length, thousandths of a unit), deferred late moves among them.
        std::array<std::atomic<std::uint32_t>,Runtime::kActorCapacity> traceRouteLate{},traceRouteEarly{},traceMoves{},traceMoveMilli{},traceDeferred{};
        // An owner's late move (the animation-driven route's move, made from
        // his graph update inside the physics step), kept for his next movement
        // update. One writer per owner (his graph's step), one reader (his
        // movement update): a seqlock over the actor, dt, displacement and
        // rotation; `applied` is the sequence the reader last used.
        struct DeferredMove {
            std::atomic<std::uint32_t> sequence{},applied{};
            std::atomic<std::uintptr_t> actor{};
            std::array<std::atomic<float>,7> values{}; // dt, displacement xyz, rotation xyz
        };
        std::array<DeferredMove,Runtime::kActorCapacity> deferredMoves{};
        std::array<std::atomic<std::uint64_t>,Runtime::kActorCapacity> traceLastDrive{},traceMaxGap{};
        // Why a postPhysics of his first graph found no full pose (no output,
        // pose track refused, or a bone count unlike the skeleton's), the last
        // pose and skeleton bone counts seen, how often the drive forced his
        // controls, and the time from his drive to his postPhysics in one step
        // (solver and collide), summed and at its peak.
        std::array<std::atomic<std::uint32_t>,Runtime::kActorCapacity> traceNoOutput{},traceNoTrack{},traceNoMap{},tracePartial{},tracePoseBones{},traceRigBones{},traceForced{};
        std::array<std::atomic<std::uint64_t>,Runtime::kActorCapacity> traceSpanSum{},traceSpanPeak{};
        bool steeringReady{},attackRowsReady{},walkingReady{};
        // The attack action forms, bound once game data is ready (0: none).
        std::array<std::atomic<std::uintptr_t>,std::size(kAttackRows)> attackActions{};
        std::uint32_t tick() noexcept {return static_cast<std::uint32_t>(GetTickCount64());}
        // One atomic per bone: strength 16 bits, recovery in ms 16 bits, tick 32 bits.
        std::uint64_t packLoose(float strength,std::uint32_t recoverMs,std::uint32_t at) {
            const auto amount=static_cast<std::uint32_t>(std::clamp(strength,0.0f,1.0f)*65535.0f);
            return std::uint64_t{amount}|(std::uint64_t{(std::min)(recoverMs,0xFFFFu)}<<16)|(std::uint64_t{at}<<32);
        }
        // Strength left now: held at first, then eased back to none (smoothstep).
        float looseWeight(std::uint64_t packed,std::uint32_t now) noexcept {
            const auto amount=static_cast<std::uint32_t>(packed&0xFFFFu),recover=static_cast<std::uint32_t>((packed>>16)&0xFFFFu);
            if(!amount||!recover)return 0.0f;
            const auto elapsed=now-static_cast<std::uint32_t>(packed>>32);
            if(elapsed>=recover)return 0.0f;
            const float t=static_cast<float>(elapsed)/static_cast<float>(recover);
            return static_cast<float>(amount)/65535.0f*(1.0f-t*t*(3.0f-2.0f*t));
        }
        // Update thread only: filled by Runtime::update as owners die.
        std::array<Death,kMaxDeaths> deaths{};std::size_t deathCount{};
        void noteDeath(RE::ObjectRefHandle handle,std::uint32_t form,const RE::NiPoint3& rootVelocity) noexcept {if(deathCount<deaths.size())deaths[deathCount++]={handle,form,rootVelocity};}
        void clearInputs(std::size_t owner) noexcept;
        // What the drive changed in one palette track to loosen bones: the
        // entries in use before (base), after (count), and each loose bone with
        // the entry it used.
        struct TrackEdit {
            std::int16_t base{},count{};std::uint32_t changed{};
            std::array<std::uint8_t,kMaxRagdollBones> bones{};std::array<std::int8_t,kMaxRagdollBones> original{};
        };
        // Per driver slot: the rigid (keyframe hierarchy gains) and powered
        // (constraint motor force) edits. Only that driver's driveToPose
        // touches it; the engine itself writes the driver unsynchronized there,
        // so it runs one at a time per driver. A track the graph has not
        // regenerated since still holds these entries and is put back before
        // every drive, so loosening never compounds and leaves nothing behind.
        struct Loosened {
            std::uintptr_t driver{};TrackMaster* master{};
            TrackEdit rigid{},powered{};
        };
        std::array<Loosened,kDriverSlots> loosened{};
        // The output's track buffer when it plausibly holds the tracks the drive edits.
        TrackMaster* tracks(void* output) noexcept {
            auto* master=output?*static_cast<TrackMaster**>(output):nullptr;
            if(!master||master->numTracks<=static_cast<std::int32_t>(kModeTrack)||master->numTracks>=128||
                master->numBytes<static_cast<std::int32_t>(sizeof(TrackMaster)+sizeof(TrackHeader)*master->numTracks)||master->numBytes>(1<<20))return nullptr;
            return master;
        }
        // A foot holds its place far harder than the other bones (the reference mod's
        // feet palette): at the common position gain a foot lagged 7 cm standing and
        // 10-15 cm in a stagger, dragged over the ground instead of planted.
        // A creature's paws dragged the same way: a running mongrel's front toes trailed 12-20 cm
        // and flipped over. The feet are found by shape, not name (footBones).
        constexpr float kFootPositionGain=0.4f;
        struct FootBones {std::uintptr_t skeleton{},mapper{};std::uint32_t count{};std::array<bool,kMaxRagdollBones> feet{};};
        const FootBones* footBones(std::uintptr_t driver) noexcept;
        template<class Control> void restoreTrack(TrackMaster* master,std::uint32_t track,const TrackEdit& done) noexcept {
            if(!done.changed)return;
            auto& header=reinterpret_cast<TrackHeader*>(master+1)[track];
            if(header.numData!=done.count||!usable(*master,header,sizeof(Control)))return;
            auto* index=indices(master,header);
            for(std::uint32_t i=0;i<done.changed;++i)
                if(done.bones[i]>=header.capacity||index[done.bones[i]]!=static_cast<std::int8_t>(done.base+static_cast<std::int16_t>(i)))return;
            for(std::uint32_t i=0;i<done.changed;++i)index[done.bones[i]]=done.original[i];
            header.numData=done.base;
        }
        void restore(std::size_t slot,std::uintptr_t driver,TrackMaster* master) noexcept {
            auto& state=loosened[slot];
            if(!state.master)return;
            const Loosened done=state;state={};
            if(done.driver!=driver||done.master!=master||!master)return;
            restoreTrack<RigidControl>(master,kRigidTrack,done.rigid);
            restoreTrack<PoweredControl>(master,kPoweredTrack,done.powered);
        }
        // Each loose bone gets its own copy of the control it used, weakened by
        // soften, and each firm bone that is not loose one changed by firm, both
        // appended after the entries in use. A track whose palette is not exactly
        // the skeleton's bones is left alone (and counted).
        template<class Control,class Soften,class Firm>
        TrackEdit loosenTrack(TrackMaster* master,std::uint32_t track,const std::array<float,kMaxRagdollBones>& weights,const std::array<bool,kMaxRagdollBones>& firmBones,std::uint32_t count,Soften soften,Firm firm) noexcept {
            auto& header=reinterpret_cast<TrackHeader*>(master+1)[track];
            if(header.onFraction<=0.0f||header.numData<1)return {};
            if(header.capacity!=static_cast<std::int16_t>(count)||!usable(*master,header,sizeof(Control))){looseMismatches.fetch_add(1,std::memory_order_relaxed);return {};}
            auto* index=indices(master,header);auto* elements=data(master,header);
            TrackEdit edit{header.numData,header.numData};
            for(std::uint32_t bone=0;bone<count&&header.numData<header.capacity;++bone) {
                const auto source=index[bone];
                const bool isLoose=weights[bone]>0.0f;
                if((!isLoose&&!firmBones[bone])||source<0||source>=edit.base)continue;
                auto* entry=elements+header.numData*header.elementSize;
                std::memcpy(entry,elements+source*header.elementSize,static_cast<std::size_t>(header.elementSize));
                if(isLoose)soften(*reinterpret_cast<Control*>(entry),1.0f-weights[bone]*(1.0f-kLooseGainScale));
                else firm(*reinterpret_cast<Control*>(entry));
                edit.bones[edit.changed]=static_cast<std::uint8_t>(bone);edit.original[edit.changed]=source;++edit.changed;
                index[bone]=static_cast<std::int8_t>(header.numData++);
            }
            edit.count=header.numData;
            return edit;
        }
        // After apply(): loose bones keep kLooseGainScale of their keyframe
        // hierarchy and snap gains and of their constraint motors' force at
        // full strength. Both matter: with the motors at full force (500) an
        // impulse on a 3 kg forearm stops within one step.
        void loosenBones(std::size_t slot,std::uintptr_t driver,TrackMaster* master,float deltaSeconds) noexcept {
            if(!master||slot%Runtime::kGraphCapacity)return;
            const auto owner=slot/Runtime::kGraphCapacity;
            const auto* feet=footBones(driver);
            const auto looseBones=looseCount[owner].load(std::memory_order_acquire);
            const auto count=feet?feet->count:looseBones;
            if(!count||count>kMaxRagdollBones||(looseBones&&looseBones!=count))return;
            const auto now=tick();std::array<float,kMaxRagdollBones> weights{};bool any=false;
            for(std::uint32_t bone=0;looseBones&&bone<count;++bone)any|=(weights[bone]=looseWeight(loose[owner*kMaxRagdollBones+bone].load(std::memory_order_relaxed),now))>0.0f;
            std::array<bool,kMaxRagdollBones> firmBones{};
            if(feet)firmBones=feet->feet;
            if(!any&&!feet)return;
            Loosened state{driver,master};
            // The snap controller pulls a bone back hard once its error passes
            // snapMaxAngularDistance (0.1 rad): it is loosened with the rest.
            // A moving actor keeps his velocity gain (follow), so his limbs
            // move on with him while their pose gives way.
            const float keep=follow[owner].load(std::memory_order_relaxed);
            const float footPosition=gainPerStep(kFootPositionGain,deltaSeconds);
            state.rigid=loosenTrack<RigidControl>(master,kRigidTrack,weights,firmBones,count,
                [keep](RigidControl& c,float s){c.hierarchyGain*=s;c.velocityGain*=s+(1.0f-s)*keep;c.positionGain*=s;c.snapGain*=s;},
                [footPosition](RigidControl& c){c.positionGain=footPosition;});
            state.powered=any?loosenTrack<PoweredControl>(master,kPoweredTrack,weights,{},count,[](PoweredControl& c,float s){c.maxForce*=s;},[](PoweredControl&){}):TrackEdit{};
            if(!state.rigid.changed&&!state.powered.changed)return;
            loosened[slot]=state;if(any)loosenedSteps.fetch_add(1,std::memory_order_relaxed);
        }
        // Pose authority (defined with the skeleton readers below).
        void restorePose(std::size_t slot,std::uintptr_t driver,TrackMaster* master) noexcept;
        void applyPose(std::size_t slot,std::uintptr_t driver,TrackMaster* master) noexcept;
        void restoreFootIk(std::size_t slot,std::uintptr_t driver,TrackMaster* master) noexcept;
        void applyFootIk(std::size_t slot,std::uintptr_t driver,void* context,void* output,TrackMaster* master) noexcept;
        // True on this thread while an owned driver's native driveToPose or
        // postPhysics runs: both call mapPose synchronously.
        thread_local bool freeBoneLengths{};
        using MapPose=void(*)(void*,const void*,const void*,void*,std::uint32_t);
        MapPose mapPose{};
        // Per hooked call site, what it reached: the native function or another
        // plugin's detour. A hook several sites share finds its own site by its
        // return address (the call is the 5 bytes before it).
        template<std::size_t N> struct SiteCallees {
            std::array<std::uintptr_t,N> sites{},callees{};
            template<class F> F at(const void* returnAddress,F native) const noexcept {
                const auto site=reinterpret_cast<std::uintptr_t>(returnAddress)-5;
                for(std::size_t i=0;i<N;++i)if(sites[i]==site&&callees[i])return reinterpret_cast<F>(callees[i]);
                return native;
            }
        };
        SiteCallees<std::size(kMapPoseCalls)> mapPoseSites{};
        // The owner whose first graph this thread is driving or mapping back
        // (kActorCapacity: none, a limp ragdoll included: nothing aims it).
        thread_local std::size_t driveOwner{Runtime::kActorCapacity},mapBackOwner{Runtime::kActorCapacity};
        // Defined with the joints below.
        void followPose(std::size_t owner,const std::byte* pose) noexcept;
        void openForPose(std::size_t owner,const std::byte* pose) noexcept;
        void scaleAim(std::size_t owner,const void* mapper,std::byte* pose) noexcept;
        const void* unscaledReach(std::size_t owner,const void* mapper,const void* pose) noexcept;
        void publishChestTurn(std::size_t owner,std::uintptr_t driver,const std::byte* ragdollPose,const std::byte* animationPose) noexcept;
        thread_local std::uintptr_t mapBackDriver{};
        // The ragdoll-to-animation calls of postPhysics: pose A is the ragdoll in model space.
        void mapPoseHook(void* mapper,const void* poseA,const void* originalB,void* poseB,std::uint32_t source) noexcept {
            const auto* reached=mapBackOwner<Runtime::kActorCapacity?unscaledReach(mapBackOwner,mapper,poseA):poseA;
            mapPoseSites.at(_ReturnAddress(),mapPose)(mapper,reached,originalB,poseB,freeBoneLengths?kMapNoConstraints:source);
            if(mapBackOwner<Runtime::kActorCapacity)publishChestTurn(mapBackOwner,mapBackDriver,static_cast<const std::byte*>(poseA),static_cast<const std::byte*>(poseB));
        }
        // The animation-to-ragdoll call of driveToPose: pose B is the ragdoll's aim in model space.
        void mapPoseDriveHook(void* mapper,const void* poseA,const void* originalB,void* poseB,std::uint32_t source) noexcept {
            mapPoseSites.at(_ReturnAddress(),mapPose)(mapper,poseA,originalB,poseB,freeBoneLengths?kMapNoConstraints:source);
            if(driveOwner>=Runtime::kActorCapacity)return;
            scaleAim(driveOwner,mapper,static_cast<std::byte*>(poseB));
            followPose(driveOwner,static_cast<const std::byte*>(poseB));
            openForPose(driveOwner,static_cast<const std::byte*>(poseB));
        }
        // Force-limited drive (RagdollMuscleForce; defined with the limb
        // bodies below). The keyframe controller sets each body the velocity
        // that removes its share of the pose error, whatever force that takes,
        // so a limb answers a pressing weapon or a blow like a statue. The
        // drive of an owner's first graph reads his limbs' velocities before
        // the native call and afterwards cuts each body's change to what its
        // muscles could give in that step (Blade & Sorcery's force-capped
        // joint drives): the limb gives way in proportion to what moved it
        // and comes back at its muscles' pace.
        bool captureDrive(std::size_t owner) noexcept;
        void limitDrive(float deltaSeconds) noexcept;
        // The two-handed grip's hold on the support hand (gripHolds, below).
        void holdGrip(std::size_t owner,float deltaSeconds) noexcept;
        void drive(void* driver,float deltaSeconds,void* context,void* output) noexcept {
            const profile::Scope scope{profile::Section::DriveToPose};
            const auto key=reinterpret_cast<std::uintptr_t>(driver);
            bool owned=false;
            std::size_t limited=Runtime::kActorCapacity;
            for(std::size_t slot=0;key&&slot<kDriverSlots;++slot) {
                if(ownedDrivers[slot].load(std::memory_order_acquire)!=key)continue;
                owned=true;
                driveThread.store(GetCurrentThreadId(),std::memory_order_relaxed);driveCalls.fetch_add(1,std::memory_order_relaxed);
                if(slot%Runtime::kGraphCapacity==0&&tracing.load(std::memory_order_relaxed))recordDriveSite(reinterpret_cast<std::uintptr_t>(_ReturnAddress()));
                if(slot%Runtime::kGraphCapacity==0&&tracing.load(std::memory_order_relaxed)) {
                    const auto index=slot/Runtime::kGraphCapacity;const auto current=profile::now();
                    const auto last=traceLastDrive[index].exchange(current,std::memory_order_relaxed);
                    if(last&&current-last>traceMaxGap[index].load(std::memory_order_relaxed))traceMaxGap[index].store(current-last,std::memory_order_relaxed);
                    traceDrives[index].fetch_add(1,std::memory_order_relaxed);
                }
                const bool limping=limp[slot/Runtime::kGraphCapacity].load(std::memory_order_acquire);
                auto* master=tracks(output);
                restore(slot,key,master);restorePose(slot,key,master);restoreFootIk(slot,key,master);
                const auto applied=limping?applyLimp(output):apply(output,deltaSeconds);
                switch(applied) {
                case Applied::Forced:forcedCalls.fetch_add(1,std::memory_order_relaxed);
                    if(slot%Runtime::kGraphCapacity==0)traceForced[slot/Runtime::kGraphCapacity].fetch_add(1,std::memory_order_relaxed);break;
                case Applied::Native:nativeCalls.fetch_add(1,std::memory_order_relaxed);break;
                case Applied::Rejected:rejectedCalls.fetch_add(1,std::memory_order_relaxed);break;
                }
                if(applied==Applied::Forced&&!limping)loosenBones(slot,key,master,deltaSeconds);
                if(applied==Applied::Forced&&!limping)applyFootIk(slot,key,context,output,master);
                if(applied==Applied::Forced&&!limping)applyPose(slot,key,master);
                if(!limping&&slot%Runtime::kGraphCapacity==0)driveOwner=slot/Runtime::kGraphCapacity;
                if(applied==Applied::Forced&&!limping&&slot%Runtime::kGraphCapacity==0)limited=slot/Runtime::kGraphCapacity;
                break;
            }
            freeBoneLengths=owned;
            const bool capped=limited<Runtime::kActorCapacity&&captureDrive(limited);
            driveToPose(driver,deltaSeconds,context,output);
            if(capped)limitDrive(deltaSeconds);
            if(limited<Runtime::kActorCapacity)holdGrip(limited,deltaSeconds);
            freeBoneLengths=false;driveOwner=Runtime::kActorCapacity;
        }

        // The human ragdoll holds each hand on a limited hinge off the forearm,
        // which cannot twist about the forearm, so the simulated hand loses the
        // animation's forearm twist (61 degrees on a two-handed bat grip, error
        // axis the hand's long axis; widening the joint limits changes
        // nothing). The hand node is written from its body, so the twist goes
        // back there: postPhysics measures it per hand (animation against the
        // mapped-back simulation, twist about local x) and the body-to-node
        // write applies it, keeping the simulated swing. The bones below the
        // hands (fingers, weapon) have no bodies and keep their animation pose.
        using pose_math::Quat;using pose_math::multiply;
        static_assert(sizeof(Quat)==16);
        constexpr std::uintptr_t kDriverCharacter=0x68,kCharacterSetup=0x78,kSetupSkeleton=0x20; // hkbCharacter -> setup -> hkaSkeleton
        constexpr std::uintptr_t kSkeletonParents=0x18,kSkeletonBones=0x28,kSkeletonBoneCount=0x30,kBoneStride=0x10;
        constexpr const char* kHandBones[]{"RArm_Hand","LArm_Hand"};
        // Per postPhysics thread: the hand indices and the bones below them for
        // the last skeleton seen (skeletons are shared per rig). A skeleton
        // without human hands (a creature's) maps with none: map-back, tracking
        // and the turned bones it has still run.
        struct HandMap {std::uintptr_t skeleton{},parents{},bones{};std::int32_t count{};std::array<std::int16_t,2> hands{-1,-1};std::array<bool,kMaxPoseBones> below{};};
        const char* boneName(std::uintptr_t bones,std::int32_t index) {
            const auto name=read<std::uintptr_t>(bones+static_cast<std::uintptr_t>(index)*kBoneStride)&~std::uintptr_t{1}; // hkStringPtr owner bit
            return reinterpret_cast<const char*>(name);
        }
        const HandMap* handMap(std::uintptr_t driver,std::int32_t poseBones) {
            thread_local HandMap map{};
            const auto character=read<std::uintptr_t>(driver+kDriverCharacter);const auto setup=character?read<std::uintptr_t>(character+kCharacterSetup):0;
            const auto skeleton=setup?read<std::uintptr_t>(setup+kSetupSkeleton):0;
            const auto count=skeleton?read<std::int32_t>(skeleton+kSkeletonBoneCount):0;
            const auto bones=skeleton?read<std::uintptr_t>(skeleton+kSkeletonBones):0,parents=skeleton?read<std::uintptr_t>(skeleton+kSkeletonParents):0;
            if(!bones||!parents||poseBones<=0||poseBones>count||count>static_cast<std::int32_t>(kMaxPoseBones))return nullptr;
            const auto present=[&]()->const HandMap*{return map.hands[0]<poseBones&&map.hands[1]<poseBones?&map:nullptr;};
            // A hand that is no longer the named bone means the skeleton was freed and its address reused.
            const auto still=[&](std::int16_t hand,const char* name){const auto* found=hand>=0?boneName(bones,hand):nullptr;return hand<0||(found&&std::strcmp(found,name)==0);};
            if(map.skeleton==skeleton&&map.count==count&&map.bones==bones&&map.parents==parents&&still(map.hands[0],kHandBones[0])&&still(map.hands[1],kHandBones[1]))return present();
            map={};
            for(std::int32_t i=0;i<count;++i)for(std::size_t h=0;h<2;++h){const auto* name=boneName(bones,i);if(name&&std::strcmp(name,kHandBones[h])==0)map.hands[h]=static_cast<std::int16_t>(i);}
            for(std::int32_t i=0;i<count;++i) {
                // Parents precede children in Havok skeletons; the depth bound guards a malformed array.
                auto parent=read<std::int16_t>(parents+static_cast<std::uintptr_t>(i)*2);
                for(std::int32_t depth=0;parent>=0&&parent<count&&depth<count;++depth) {
                    if(parent==map.hands[0]||parent==map.hands[1]){map.below[i]=true;break;}
                    parent=read<std::int16_t>(parents+static_cast<std::uintptr_t>(parent)*2);
                }
                // A collarbone has no body and only links the chest to the upper arm, whose node
                // is written from its body: the animation's stands, where the mapper turned the
                // left one 3-8 degrees off it.
                if(const auto* name=boneName(bones,i);name&&(std::strcmp(name,"RArm_Collarbone")==0||std::strcmp(name,"LArm_Collarbone")==0))map.below[i]=true;
            }
            map.skeleton=skeleton;map.parents=parents;map.bones=bones;map.count=count;return present();
        }
        // Bone tracking evidence, on with the bench's telemetry key (trace()).
        // Every kTraceEvery-th postPhysics of an owner's first graph compares
        // the pose the drive aimed at (track 2 before postPhysics) with the
        // pose mapped back from the bodies, in model space, per bone that
        // postPhysics rewrote; Update reports and resets the totals. Writer:
        // that driver's postPhysics (any thread, one at a time). Reader: the
        // Update thread. Each takes the owner's busy flag without waiting and
        // skips its turn when the other holds it.
        constexpr std::uint32_t kTraceEvery=3;
        constexpr float kTraceReportSeconds=2.0f,kCentimetresPerGame=100.0f/69.99f;
        struct BoneTrace {float sumMove{},peakMove{},sumTurn{},peakTurn{},sumHeight{};std::uint32_t samples{};float x{},y{},z{},aimX{},aimY{},aimZ{};pose_math::Quat turn{};};
        struct OwnerTrace {
            std::atomic_flag busy=ATOMIC_FLAG_INIT;
            std::uint32_t samples{};std::uintptr_t names{};std::int32_t count{};
            std::array<BoneTrace,kMaxPoseBones> bones{};
            std::array<float,12> worldFromModel{}; // track 0, hkQsTransform
        };
        std::array<OwnerTrace,Runtime::kActorCapacity> ownerTraces{};
        void recordTracking(std::size_t owner,const HandMap& map,std::int32_t present,const std::byte* target,const std::byte* simulated) noexcept;
        // Ragdoll nodes take their bodies' transforms, and on these bones the body's rotation
        // is not the one the pose wants. The hinges of hands and feet cannot turn the way the
        // animation does: the node gets the animation's rotation from its parent, or only the
        // hand's twist while the bone gives way, so a struck or held limb still shows its body.
        // The mapper re-aims the chest in the pose (the idle's chest node sat 5-7 degrees off a
        // body tracking within half a degree) and the collarbones hang from the pose's chest,
        // so the chest node turned the shoulder line. Per owner and bone: the scene node, and
        // the turn from the body's rotation that the body-to-node write applies.
        // The left arm's upper arm and forearm (5, 6) are listed for the support-hand IK below.
        constexpr std::size_t kTurnFeet=2,kTurnChest=4,kTurnLeftHand=1,kTurnLeftUpper=5,kTurnLeftFore=6,kTurnBones=7;
        constexpr const char* kTurnBoneNames[kTurnBones]{"RArm_Hand","LArm_Hand","RLeg_Foot","LLeg_Foot","Chest","LArm_UpperArm","LArm_ForeArm1"};
        // A turn and, for the IK, a move of the node (its body's local frame, model units).
        struct NodeTurn {std::atomic<std::uintptr_t> node{};std::atomic<std::uint64_t> xy{},zw{},moveXy{};std::atomic<std::uint32_t> moveZ{};};
        std::array<NodeTurn,Runtime::kActorCapacity*kTurnBones> nodeTurns{};
        // The body-to-node hook sees every dynamic body's node each frame and nearly none is a
        // turned one: one bit per listed node, by address, answers "not listed" with a single
        // load. Only Update lists nodes (publishDrivers), setting the bits before the nodes;
        // an owner retired on another thread leaves its bits until the next listing, which
        // only costs the scan.
        constexpr std::size_t kTurnFilterWords=8;
        std::array<std::atomic<std::uint64_t>,kTurnFilterWords> turnFilter{};
        std::size_t turnFilterBit(std::uintptr_t node) noexcept {return static_cast<std::size_t>((node>>4)^(node>>13))&(kTurnFilterWords*64-1);}
        bool maybeTurned(std::uintptr_t node) noexcept {
            const auto bit=turnFilterBit(node);
            return (turnFilter[bit>>6].load(std::memory_order_acquire)>>(bit&63))&1;
        }
        // A foot stuck on a prop must not spin its node around.
        constexpr float kMaxFootTurnRadians=1.05f;
        struct TurnBones {std::uintptr_t skeleton{},mapper{};std::array<std::int16_t,kTurnBones> animation{},ragdoll{};};
        const TurnBones* turnBones(std::uintptr_t driver) noexcept;
        // Impacts evidence: per owner, the watched animation bone (index + 1,
        // 0 = none) and its turn away from the animation now and at its peak
        // (float bits, degrees), written by postPhysics.
        std::array<std::atomic<std::int32_t>,Runtime::kActorCapacity> watchBone{};
        std::array<std::atomic<std::uint32_t>,Runtime::kActorCapacity> watchNow{},watchPeak{};
        // Trace evidence for a neck that opens while the head is held: per owner, the most
        // the mapped-back pose bent the neck (against the chest) and the head (against the
        // neck) away from the animation, in degrees, and the most the head bone's length
        // differed from the animation's, in centimetres, since the last report (float bits).
        // The tracking report samples the pose once in a while; these see every step.
        std::array<std::atomic<std::uint32_t>,Runtime::kActorCapacity> traceNeckBend{},traceHeadBend{},traceNeckStretch{};
        float angleDegrees(const Quat& a,const Quat& b) {
            const float d=std::fabs(a.x*b.x+a.y*b.y+a.z*b.z+a.w*b.w);
            return 2.0f*std::acos((std::min)(d,1.0f))*57.29578f;
        }
        std::uint32_t floatBits(float value){std::uint32_t bits{};std::memcpy(&bits,&value,4);return bits;}
        float bitsFloat(std::uint32_t bits){float value{};std::memcpy(&value,&bits,4);return value;}
        void raisePeak(std::atomic<std::uint32_t>& peak,float value) noexcept {
            if(!std::isfinite(value))return;
            for(auto seen=peak.load(std::memory_order_relaxed);value>bitsFloat(seen)&&!peak.compare_exchange_weak(seen,floatBits(value),std::memory_order_relaxed););
        }
        std::uint64_t packFloats(float x,float w){std::uint32_t a{},b{};std::memcpy(&a,&x,4);std::memcpy(&b,&w,4);return std::uint64_t{a}|(std::uint64_t{b}<<32);}
        // Trace evidence for hands and feet that wiggle while their bodies hold still. Per
        // owner and turned hand or foot, since the last report (float bits, degrees): the
        // largest turn applied to the node, and the largest change from one physics step to
        // the next of that turn, of the animation's joint rotation and of the simulated
        // one, of the body's rotation in the model and of the node's (the body's with the
        // turn); and the most the bone was loosened (0..1). A node that steps more than
        // its body is moved by the turn, not by physics. turnSteps is the last step's
        // values, touched only by that owner's postPhysics.
        struct TurnPeaks {std::atomic<std::uint32_t> turn{},step{},animation{},simulated{},body{},node{},loose{};};
        struct TurnStep {Quat before{},after{},turn{},body{},node{};bool valid{},modelled{};};
        bool modelAt(const std::byte* pose,std::uintptr_t parents,std::int32_t count,std::int32_t bone,pose_math::Transform& out);
        std::array<TurnPeaks,Runtime::kActorCapacity*kTurnChest> turnPeaks{};
        // Trace evidence for a two-handed grip that comes apart. Per owner, since the last
        // report: how far the drawn left hand sits from where the animation's grip puts it
        // relative to the drawn right hand (cm, and degrees of its rotation), how far each
        // hand's body is from the animation's (cm, model space), the most either arm was
        // loosened (0..1), and samples taken and those with the grip over kGripApartCm.
        // Taken only while the animation holds the hands within kGripSpanCm of each other.
        // Rifles hold the hands 55-60 cm apart (Diamond City guards and Gunners).
        constexpr float kGripApartCm=3.0f,kGripSpanCm=85.0f;
        // drawn: the gap the support-hand IK leaves in what is drawn; moved: how far it draws
        // the hand from its body.
        // nodes: the same gap read back from the scene's hand nodes (Update).
        // partial: samples with the IK below full strength; short: samples the arm could not reach.
        struct GripPeaks {std::atomic<std::uint32_t> gap{},turn{},right{},left{},loose{},samples{},apart{},held{},broken{},drawn{},moved{},nodes{},partial{},shortReach{},span{},unarmed{},drawnApart{},drawnFar{};};
        // drawnApart and drawnFar: samples whose drawn hand is over kGripApartCm or kGripFarCm off.
        constexpr float kGripFarCm=10.0f;
        // Per owner: where the animation holds the left hand in the right hand's frame (model
        // units; valid while a grip is published), for the node readback.
        struct GripRelation {std::atomic<std::uint64_t> xy{};std::atomic<std::uint32_t> z{};std::atomic<bool> valid{};};
        std::array<GripRelation,Runtime::kActorCapacity> gripRelations{};
        std::array<GripPeaks,Runtime::kActorCapacity> gripPeaks{};
        // Two-handed grip. Each arm follows its own chain of joint drives, so a running,
        // turning NPC's hands trail the animation by different amounts and the support hand
        // leaves the weapon, which hangs from the right hand (7-20 cm in combat, measured).
        // Where the animation holds the hands within kGripSpanCm of each other, postPhysics
        // works out where its grip puts the left hand relative to the drawn right hand and
        // publishes the left hand body's error from there (world, Havok units); the next
        // drive, on the thread that holds the world's write lock, turns kGripShare of that
        // error into velocity on the left hand body, at most kGripMaxSpeed. A grip pulled
        // apart past kGripHoldCm, or an arm loosened by a hit, lets go until the animation
        // brings the hand back, so blows still knock the hand off the weapon.
        constexpr float kGripHoldCm=25.0f,kGripShare=0.5f,kGripMaxSpeed=4.0f;
        struct GripHold {std::atomic<std::uint64_t> xy{};std::atomic<std::uint32_t> z{},sequence{},consumed{};std::atomic<std::int16_t> ragdollBone{-1};};
        std::array<GripHold,Runtime::kActorCapacity> gripHolds{};
        std::atomic<float> gripHavokToGame{}; // game units per Havok unit, set by Update
        // Per owner: his root node's world rotation (rows) and scale, set by Update each
        // frame. The pose track's model space is the root's frame (the tracking trace's
        // node and reached positions agree in it); track 0 is not a world transform.
        struct RootFrame {std::array<std::atomic<float>,9> rotate{};std::atomic<float> scale{};};
        std::array<RootFrame,Runtime::kActorCapacity> rootFrames{};
        // Per owner: his weapon is drawn (Update). Only then do close hands hold a grip:
        // an unarmed pose with the hands together (arms folded) is not one.
        std::array<std::atomic<bool>,Runtime::kActorCapacity> gripArmed{};
        std::array<TurnStep,Runtime::kActorCapacity*kTurnChest> turnSteps{};
        void publishPlace(std::size_t owner,std::size_t bone,const Quat& turn,pose_math::Vec move) noexcept {
            auto& slot=nodeTurns[owner*kTurnBones+bone];
            slot.xy.store(packFloats(turn.x,turn.y),std::memory_order_relaxed);slot.zw.store(packFloats(turn.z,turn.w),std::memory_order_relaxed);
            slot.moveXy.store(packFloats(move.x,move.y),std::memory_order_relaxed);slot.moveZ.store(floatBits(move.z),std::memory_order_relaxed);
        }
        void publishTurn(std::size_t owner,std::size_t bone,const Quat& turn) noexcept {publishPlace(owner,bone,turn,{});}
        void publishChestTurn(std::size_t owner,std::uintptr_t driver,const std::byte* ragdollPose,const std::byte* animationPose) noexcept {
            const auto* bones=driver?turnBones(driver):nullptr;
            if(!bones||bones->ragdoll[kTurnChest]<0||bones->animation[kTurnChest]<0)return;
            Quat body{},posed{};
            std::memcpy(&body,ragdollPose+bones->ragdoll[kTurnChest]*kPoseBoneBytes+kPoseRotation,sizeof(body));
            std::memcpy(&posed,animationPose+bones->animation[kTurnChest]*kPoseBoneBytes+kPoseRotation,sizeof(posed));
            publishTurn(owner,kTurnChest,pose_math::normalized(multiply(pose_math::conjugate(body),posed)));
        }
        void mapBack(void* driver,void* context,float weight,void* output) noexcept {
            const profile::Scope scope{profile::Section::PostPhysics};
            const auto key=reinterpret_cast<std::uintptr_t>(driver);std::size_t owner=Runtime::kActorCapacity;bool firstGraph=false;
            for(std::size_t slot=0;key&&slot<kDriverSlots;++slot)if(ownedDrivers[slot].load(std::memory_order_acquire)==key){owner=slot/Runtime::kGraphCapacity;firstGraph=slot%Runtime::kGraphCapacity==0;break;}
            const bool owned=owner<Runtime::kActorCapacity;
            auto* master=owned&&output?*static_cast<TrackMaster**>(output):nullptr;
            const HandMap* map=nullptr;std::byte* pose=nullptr;std::int32_t present=0;
            const bool traced=firstGraph&&tracing.load(std::memory_order_relaxed);
            if(master&&master->numTracks>static_cast<std::int32_t>(kPoseTrack)&&master->numTracks<128) {
                const auto& header=reinterpret_cast<TrackHeader*>(master+1)[kPoseTrack];
                const bool track=usable(*master,header,kPoseBoneBytes)&&header.elementSize==kPoseBoneBytes;
                if(track&&(map=handMap(key,header.numData))){pose=data(master,header);present=header.numData;}
                if(traced) {
                    tracePoseBones[owner].store(static_cast<std::uint32_t>((std::max)(header.numData,std::int16_t{0})),std::memory_order_relaxed);
                    if(!track)traceNoTrack[owner].fetch_add(1,std::memory_order_relaxed);
                    else if(!pose)traceNoMap[owner].fetch_add(1,std::memory_order_relaxed);
                    else if(present<map->count)tracePartial[owner].fetch_add(1,std::memory_order_relaxed);
                    if(map)traceRigBones[owner].store(static_cast<std::uint32_t>(map->count),std::memory_order_relaxed);
                }
            }
            else if(traced)traceNoOutput[owner].fetch_add(1,std::memory_order_relaxed);
            if(traced) {
                const auto last=traceLastDrive[owner].load(std::memory_order_relaxed);
                if(last) {
                    const auto span=profile::now()-last;traceSpanSum[owner].fetch_add(span,std::memory_order_relaxed);
                    if(span>traceSpanPeak[owner].load(std::memory_order_relaxed))traceSpanPeak[owner].store(span,std::memory_order_relaxed);
                }
            }
            freeBoneLengths=owned;
            const bool limping=owned&&limp[owner].load(std::memory_order_acquire);
            mapBackOwner=firstGraph&&!limping?owner:Runtime::kActorCapacity;mapBackDriver=key;
            if(!pose){postPhysics(driver,context,weight,output);freeBoneLengths=false;mapBackOwner=Runtime::kActorCapacity;return;}
            thread_local std::array<std::byte,kMaxPoseBones*kPoseBoneBytes> animation{};
            for(std::int32_t i=0;i<present;++i)if(map->below[i])std::memcpy(&animation[i*kPoseBoneBytes],pose+i*kPoseBoneBytes,kPoseBoneBytes);
            // Hands and feet: the animation's rotation from the parent, before the bodies' replaces it.
            const auto* turns=firstGraph?turnBones(key):nullptr;
            std::array<Quat,kTurnChest> before{};
            if(turns)for(std::size_t b=0;b<before.size();++b)if(const auto bone=turns->animation[b];bone>=0&&bone<present)std::memcpy(&before[b],pose+bone*kPoseBoneBytes+kPoseRotation,sizeof(Quat));
            const auto watchedBone=watchBone[owner].load(std::memory_order_acquire)-1;
            const bool watching=watchedBone>=0&&watchedBone<present;
            Quat animated{};if(watching)std::memcpy(&animated,pose+watchedBone*kPoseBoneBytes+kPoseRotation,sizeof(Quat));
            // The neck and head as the animation has them, for the trace's peaks.
            struct NeckBones {std::uintptr_t skeleton{};std::int16_t neck{-1},head{-1};};
            thread_local NeckBones neckBones;
            if(traced&&neckBones.skeleton!=map->skeleton) {
                neckBones={map->skeleton};
                for(std::int32_t i=0;i<map->count;++i)if(const auto* name=boneName(map->bones,i)) {
                    if(std::strcmp(name,"Neck")==0)neckBones.neck=static_cast<std::int16_t>(i);else if(std::strcmp(name,"Head")==0)neckBones.head=static_cast<std::int16_t>(i);
                }
            }
            const bool necked=traced&&neckBones.neck>=0&&neckBones.head>=0&&neckBones.neck<present&&neckBones.head<present;
            Quat neckBefore{},headBefore{};float headLength=0.0f;
            const auto boneLength=[&](std::int32_t bone){float t[3]{};std::memcpy(t,pose+bone*kPoseBoneBytes,sizeof(t));return std::sqrt(t[0]*t[0]+t[1]*t[1]+t[2]*t[2]);};
            if(necked) {
                std::memcpy(&neckBefore,pose+neckBones.neck*kPoseBoneBytes+kPoseRotation,sizeof(Quat));
                std::memcpy(&headBefore,pose+neckBones.head*kPoseBoneBytes+kPoseRotation,sizeof(Quat));
                headLength=boneLength(neckBones.head);
            }
            // The hands as the animation holds them, for the two-handed grip.
            pose_math::Transform aimR{},aimL{};
            const bool handsAimed=!limping&&turns&&map->hands[0]>=0&&map->hands[1]>=0&&map->hands[0]<present&&map->hands[1]<present&&
                modelAt(pose,map->parents,present,map->hands[0],aimR)&&modelAt(pose,map->parents,present,map->hands[1],aimL);
            const bool tracked=traced&&traceMaps[owner].fetch_add(1,std::memory_order_relaxed)%kTraceEvery==0;
            thread_local std::array<std::byte,kMaxPoseBones*kPoseBoneBytes> target{};
            if(tracked)std::memcpy(target.data(),pose,static_cast<std::size_t>(present)*kPoseBoneBytes);
            postPhysics(driver,context,weight,output);
            freeBoneLengths=false;mapBackOwner=Runtime::kActorCapacity;
            if(tracked)recordTracking(owner,*map,present,target.data(),pose);
            if(necked) {
                Quat neckAfter{},headAfter{};
                std::memcpy(&neckAfter,pose+neckBones.neck*kPoseBoneBytes+kPoseRotation,sizeof(Quat));
                std::memcpy(&headAfter,pose+neckBones.head*kPoseBoneBytes+kPoseRotation,sizeof(Quat));
                raisePeak(traceNeckBend[owner],angleDegrees(neckBefore,neckAfter));raisePeak(traceHeadBend[owner],angleDegrees(headBefore,headAfter));
                raisePeak(traceNeckStretch[owner],std::fabs(boneLength(neckBones.head)-headLength)*kCentimetresPerGame);
            }
            if(tracked&&master->numTracks>0) {
                const auto& header=reinterpret_cast<TrackHeader*>(master+1)[0];
                if(usable(*master,header,kPoseBoneBytes)&&header.numData>0&&!ownerTraces[owner].busy.test_and_set(std::memory_order_acquire)) {
                    std::memcpy(ownerTraces[owner].worldFromModel.data(),data(master,header),kPoseBoneBytes);
                    ownerTraces[owner].busy.clear(std::memory_order_release);
                }
            }
            if(watching) {
                Quat simulated{};std::memcpy(&simulated,pose+watchedBone*kPoseBoneBytes+kPoseRotation,sizeof(Quat));
                const float turn=angleDegrees(animated,simulated);
                if(std::isfinite(turn)) {
                    watchNow[owner].store(floatBits(turn),std::memory_order_relaxed);
                    for(auto peak=watchPeak[owner].load(std::memory_order_relaxed);turn>bitsFloat(peak)&&!watchPeak[owner].compare_exchange_weak(peak,floatBits(turn),std::memory_order_relaxed););
                }
            }
            const auto now=tick();
            std::array<Quat,2> handTurns{};std::array<float,2> handFirm{1.0f,1.0f};
            if(turns)for(std::size_t b=0;b<before.size();++b) {
                const auto bone=turns->animation[b];
                if(bone<0||bone>=present)continue;
                Quat after{};std::memcpy(&after,pose+bone*kPoseBoneBytes+kPoseRotation,sizeof(after));
                const auto delta=pose_math::normalized(multiply(pose_math::conjugate(after),before[b]));
                // A limp ragdoll or a bone giving way shows its body.
                const auto ragdollBone=turns->ragdoll[b];
                const float firm=limping?0.0f:ragdollBone>=0?1.0f-looseWeight(loose[owner*kMaxRagdollBones+static_cast<std::size_t>(ragdollBone)].load(std::memory_order_relaxed),now):1.0f;
                Quat turn{};
                if(b<kTurnFeet) {
                    // The hand's twist stays: a hinge has no way to show it. A half turn of pure
                    // swing has none to restore.
                    const float length=std::sqrt(delta.x*delta.x+delta.w*delta.w);
                    const Quat twist=length<1e-6f?Quat{}:Quat{delta.x/length,0.0f,0.0f,delta.w/length};
                    turn=pose_math::slerp(twist,delta,firm);
                } else {
                    const float angle=2.0f*std::acos(std::clamp(std::fabs(delta.w),0.0f,1.0f));
                    const float share=angle>kMaxFootTurnRadians?firm*kMaxFootTurnRadians/angle:firm;
                    turn=pose_math::slerp(Quat{},delta,share);
                }
                publishTurn(owner,b,turn);
                if(b<kTurnFeet){handTurns[b]=turn;handFirm[b]=firm;}
                if(traced) {
                    // Which input moves a hand or foot node from one step to the next: the
                    // animation's joint rotation, the simulated one, or the turn made of both.
                    auto& last=turnSteps[owner*kTurnChest+b];auto& peaks=turnPeaks[owner*kTurnChest+b];
                    // The body's rotation in the model, and the node's: the body's with the turn.
                    pose_math::Transform model{};
                    const bool modelled=modelAt(pose,map->parents,present,bone,model);
                    const auto node=pose_math::normalized(multiply(model.q,turn));
                    if(last.valid) {
                        raisePeak(peaks.animation,angleDegrees(last.before,before[b]));raisePeak(peaks.simulated,angleDegrees(last.after,after));
                        raisePeak(peaks.step,angleDegrees(last.turn,turn));
                        if(modelled&&last.modelled){raisePeak(peaks.body,angleDegrees(last.body,model.q));raisePeak(peaks.node,angleDegrees(last.node,node));}
                    }
                    raisePeak(peaks.turn,angleDegrees(Quat{},turn));raisePeak(peaks.loose,1.0f-firm);
                    last={before[b],after,turn,model.q,node,true,modelled};
                }
            }
            pose_math::Transform bodyR{},bodyL{};
            const auto length=[](pose_math::Vec v){return std::sqrt(v.x*v.x+v.y*v.y+v.z*v.z)*kCentimetresPerGame;};
            if(handsAimed&&modelAt(pose,map->parents,present,map->hands[0],bodyR)&&modelAt(pose,map->parents,present,map->hands[1],bodyL)) {
                // The span decides only what the trace and the physics hold count as a grip.
                const bool gripping=length(aimL.t-aimR.t)<kGripSpanCm;
                // The grip as the animation holds it, carried by the drawn right hand.
                const auto drawnR=pose_math::normalized(multiply(bodyR.q,handTurns[0])),drawnL=pose_math::normalized(multiply(bodyL.q,handTurns[1]));
                const auto toGrip=multiply(drawnR,pose_math::conjugate(aimR.q));
                const auto wanted=bodyR.t+pose_math::rotate(toGrip,aimL.t-aimR.t);
                const auto error=wanted-bodyL.t;
                const float gap=length(error);
                auto& grip=gripPeaks[owner];
                const bool held=gripping&&gripArmed[owner].load(std::memory_order_relaxed)&&gap<kGripHoldCm&&(std::min)(handFirm[0],handFirm[1])>=1.0f;
                // The error in the world, through the root's frame, and in Havok units, for the next drive.
                const float toHavok=gripHavokToGame.load(std::memory_order_relaxed);
                auto& frame=rootFrames[owner];
                RE::NiTransform root{};
                for(std::size_t r=0;r<3;++r)for(std::size_t c=0;c<3;++c)root.rotate.entry[r][c]=frame.rotate[r*3+c].load(std::memory_order_relaxed);
                root.scale=frame.scale.load(std::memory_order_relaxed);
                if(held&&toHavok>0.0f&&root.scale>0.0f) {
                    const auto world=math::localVectorToWorld(root,RE::NiPoint3{error.x,error.y,error.z});
                    const pose_math::Vec turned{world.x/toHavok,world.y/toHavok,world.z/toHavok};
                    auto& hold=gripHolds[owner];
                    hold.ragdollBone.store(turns->ragdoll[1],std::memory_order_relaxed);
                    hold.xy.store(packFloats(turned.x,turned.y),std::memory_order_relaxed);hold.z.store(floatBits(turned.z),std::memory_order_relaxed);
                    hold.sequence.fetch_add(1,std::memory_order_release);
                }
                if(traced)(held?grip.held:grip.broken).fetch_add(1,std::memory_order_relaxed);
                // Support-hand IK in what is drawn: the left upper arm, forearm and hand nodes
                // take a two-bone solution that puts the hand where the grip wants it, so the
                // drawn hand stays on the weapon however the two arms' bodies lag. The bodies
                // are not moved. It fades with the arms' loosening, so a blow still knocks the
                // hand off. Its target is the animation's own left hand relative to the right,
                // so a free left hand keeps its animation too, held to the drawn right hand.
                pose_math::Transform upperL{},foreL{};
                const auto upperBone=turns->animation[kTurnLeftUpper],foreBone=turns->animation[kTurnLeftFore];
                const float span=length(aimL.t-aimR.t);
                const bool armed=gripArmed[owner].load(std::memory_order_relaxed);
                const float ikWeight=armed?(std::min)(handFirm[0],handFirm[1]):0.0f;
                float drawnGap=gap;
                if(ikWeight>0.0f&&upperBone>=0&&foreBone>=0&&upperBone<present&&foreBone<present&&
                    modelAt(pose,map->parents,present,upperBone,upperL)&&modelAt(pose,map->parents,present,foreBone,foreL)) {
                    const auto gripTurn=pose_math::normalized(multiply(toGrip,aimL.q));
                    const auto goal=pose_math::lerp(bodyL.t,wanted,ikWeight);
                    const auto arm=pose_math::solveLeg(upperL,foreL,bodyL,goal,{},0.0f);
                    const auto hand=pose_math::slerp(drawnL,gripTurn,ikWeight);
                    publishPlace(owner,kTurnLeftUpper,pose_math::localRotation(upperL.q,arm.thigh),{});
                    publishPlace(owner,kTurnLeftFore,pose_math::localRotation(foreL.q,arm.calf),pose_math::rotate(pose_math::conjugate(foreL.q),arm.knee-foreL.t));
                    publishPlace(owner,kTurnLeftHand,pose_math::localRotation(bodyL.q,hand),pose_math::rotate(pose_math::conjugate(bodyL.q),arm.ankle-bodyL.t));
                    drawnGap=length(wanted-arm.ankle);
                    if(traced) {
                        const auto relation=pose_math::rotate(pose_math::conjugate(aimR.q),aimL.t-aimR.t);
                        auto& r=gripRelations[owner];r.xy.store(packFloats(relation.x,relation.y),std::memory_order_relaxed);r.z.store(floatBits(relation.z),std::memory_order_relaxed);
                        r.valid.store(ikWeight>=1.0f,std::memory_order_release);
                    }
                    if(tracked&&gripping&&arm.clamped)grip.shortReach.fetch_add(1,std::memory_order_relaxed);
                    if(tracked&&gripping)raisePeak(grip.moved,length(arm.ankle-bodyL.t));
                }
                else{publishTurn(owner,kTurnLeftUpper,Quat{});publishTurn(owner,kTurnLeftFore,Quat{});gripRelations[owner].valid.store(false,std::memory_order_relaxed);}
                if(tracked&&gripping&&!armed)grip.unarmed.fetch_add(1,std::memory_order_relaxed);
                // The rest counts only a drawn weapon's samples: without one there is no grip.
                if(tracked&&gripping&&armed) {
                    raisePeak(grip.span,span);raisePeak(grip.drawn,drawnGap);
                    if(ikWeight<1.0f)grip.partial.fetch_add(1,std::memory_order_relaxed);
                    if(drawnGap>kGripApartCm)grip.drawnApart.fetch_add(1,std::memory_order_relaxed);
                    if(drawnGap>kGripFarCm)grip.drawnFar.fetch_add(1,std::memory_order_relaxed);
                    raisePeak(grip.gap,gap);raisePeak(grip.turn,angleDegrees(drawnL,pose_math::normalized(multiply(toGrip,aimL.q))));
                    raisePeak(grip.right,length(bodyR.t-aimR.t));raisePeak(grip.left,length(bodyL.t-aimL.t));
                    raisePeak(grip.loose,1.0f-(std::min)(handFirm[0],handFirm[1]));
                    grip.samples.fetch_add(1,std::memory_order_relaxed);
                    if(gap>kGripApartCm)grip.apart.fetch_add(1,std::memory_order_relaxed);
                }
            }
            else if(turns){publishTurn(owner,kTurnLeftUpper,Quat{});publishTurn(owner,kTurnLeftFore,Quat{});gripRelations[owner].valid.store(false,std::memory_order_relaxed);}
            for(std::int32_t i=0;i<present;++i)if(map->below[i])std::memcpy(pose+i*kPoseBoneBytes,&animation[i*kPoseBoneBytes],kPoseBoneBytes);
        }
        // Pose authority. The drive targets the animation pose in track 2
        // (local hkQsTransforms of the animation skeleton); the reaction's
        // procedural legs, pelvis and torso are written there before the
        // native driveToPose, so the ragdoll is driven to them and postPhysics
        // maps the simulated result back. The bones are found by name per
        // skeleton (per drive thread, as handMap does). hkaSkeleton's
        // reference pose (+0x38, count +0x40) is the bind pose the skin was
        // made in, feet flat: a planted foot keeps that orientation (count
        // equals the bone count, COM 68.9 over Root).
        constexpr std::uintptr_t kSkeletonReferencePose=0x38,kSkeletonReferenceCount=0x40;
        constexpr std::size_t kPoseTranslation=0x00,kPoseScale=0x20;
        constexpr const char* kLegBoneNames[3][2]{{"RLeg_Thigh","LLeg_Thigh"},{"RLeg_Calf","LLeg_Calf"},{"RLeg_Foot","LLeg_Foot"}};
        constexpr const char* kArmBoneNames[3][2]{{"RArm_UpperArm","LArm_UpperArm"},{"RArm_ForeArm1","LArm_ForeArm1"},{"RArm_Hand","LArm_Hand"}};
        struct LegMap {
            std::uintptr_t skeleton{},parents{};std::int32_t count{},last{};
            std::int16_t com{-1},spine{-1},spine2{-1},chest{-1};
            std::array<std::int16_t,2> thigh{-1,-1},calf{-1,-1},foot{-1,-1},upper{-1,-1},fore{-1,-1},hand{-1,-1};
            std::array<pose_math::Quat,2> restFoot{};
            bool upperBody{}; // a rig without these bones still takes the legs
        };
        std::int16_t parentOf(std::uintptr_t parents,std::int32_t bone){return read<std::int16_t>(parents+static_cast<std::uintptr_t>(bone)*2);}
        pose_math::Transform localAt(const std::byte* pose,std::int32_t bone) {
            float v[8]{};std::memcpy(v,pose+static_cast<std::size_t>(bone)*kPoseBoneBytes,sizeof(v));
            return {{v[0],v[1],v[2]},{v[4],v[5],v[6],v[7]}};
        }
        // The bone's model transform from local transforms (parents precede
        // their children, so the walk ends; scale is 1 on these bones).
        bool modelAt(const std::byte* pose,std::uintptr_t parents,std::int32_t count,std::int32_t bone,pose_math::Transform& out) {
            std::array<std::int32_t,24> chain{};std::size_t depth=0;
            for(std::int32_t b=bone;b>=0;) {
                if(b>=count||depth==chain.size())return false;
                chain[depth++]=b;
                const auto parent=parentOf(parents,b);
                if(parent>=b)return false;
                b=parent;
            }
            out={};
            for(auto i=depth;i-->0;)out=pose_math::compose(out,localAt(pose,chain[i]));
            return true;
        }
        void recordTracking(std::size_t owner,const HandMap& map,std::int32_t present,const std::byte* target,const std::byte* simulated) noexcept {
            auto& trace=ownerTraces[owner];
            if(trace.busy.test_and_set(std::memory_order_acquire))return;
            thread_local std::array<pose_math::Transform,kMaxPoseBones> aimed{},reached{};
            bool sane=true;
            for(std::int32_t i=0;sane&&i<present;++i) {
                const auto parent=parentOf(map.parents,i);
                if(parent>=i){sane=false;break;}
                aimed[i]=parent<0?localAt(target,i):pose_math::compose(aimed[parent],localAt(target,i));
                reached[i]=parent<0?localAt(simulated,i):pose_math::compose(reached[parent],localAt(simulated,i));
                if(map.below[i]||std::memcmp(target+static_cast<std::size_t>(i)*kPoseBoneBytes,simulated+static_cast<std::size_t>(i)*kPoseBoneBytes,kPoseScale)==0)continue;
                const float move=pose_math::length(reached[i].t-aimed[i].t)*kCentimetresPerGame,turn=angleDegrees(aimed[i].q,reached[i].q);
                if(!std::isfinite(move)||!std::isfinite(turn))continue;
                auto& bone=trace.bones[static_cast<std::size_t>(i)];
                bone.sumMove+=move;bone.sumTurn+=turn;bone.sumHeight+=(reached[i].t.z-aimed[i].t.z)*kCentimetresPerGame;bone.peakMove=(std::max)(bone.peakMove,move);bone.peakTurn=(std::max)(bone.peakTurn,turn);++bone.samples;
                bone.x=reached[i].t.x;bone.y=reached[i].t.y;bone.z=reached[i].t.z;
                bone.aimX=aimed[i].t.x;bone.aimY=aimed[i].t.y;bone.aimZ=aimed[i].t.z;bone.turn=reached[i].q;
            }
            ++trace.samples;trace.names=map.bones;trace.count=present;
            trace.busy.clear(std::memory_order_release);
        }
        bool descends(std::uintptr_t parents,std::int32_t bone,std::int32_t ancestor) {
            for(std::int32_t b=bone,depth=0;b>=0&&depth<64;++depth){if(b==ancestor)return true;const auto parent=parentOf(parents,b);if(parent>=b)return false;b=parent;}
            return false;
        }
        const LegMap* legMap(std::uintptr_t driver,std::int32_t poseBones) {
            thread_local LegMap map{};thread_local std::uintptr_t failed{};
            const auto character=read<std::uintptr_t>(driver+kDriverCharacter);const auto setup=character?read<std::uintptr_t>(character+kCharacterSetup):0;
            const auto skeleton=setup?read<std::uintptr_t>(setup+kSetupSkeleton):0;
            if(!skeleton||skeleton==failed)return nullptr;
            const auto count=read<std::int32_t>(skeleton+kSkeletonBoneCount);
            if(poseBones<=0||poseBones>count||count>static_cast<std::int32_t>(kMaxPoseBones))return nullptr;
            if(map.skeleton==skeleton&&map.count==count)return map.last<poseBones?&map:nullptr;
            const auto bones=read<std::uintptr_t>(skeleton+kSkeletonBones),parents=read<std::uintptr_t>(skeleton+kSkeletonParents);
            const auto reference=read<std::uintptr_t>(skeleton+kSkeletonReferencePose);
            LegMap found{skeleton,parents,count};
            const auto fail=[&]{failed=skeleton;return nullptr;};
            if(!bones||!parents||!reference||read<std::int32_t>(skeleton+kSkeletonReferenceCount)!=count)return fail();
            for(std::int32_t i=0;i<count;++i) {
                const auto* name=boneName(bones,i);if(!name)continue;
                if(std::strcmp(name,"COM")==0)found.com=static_cast<std::int16_t>(i);
                else if(std::strcmp(name,"Spine1")==0)found.spine=static_cast<std::int16_t>(i);
                else if(std::strcmp(name,"Spine2")==0)found.spine2=static_cast<std::int16_t>(i);
                else if(std::strcmp(name,"Chest")==0)found.chest=static_cast<std::int16_t>(i);
                for(std::size_t s=0;s<2;++s) {
                    if(std::strcmp(name,kLegBoneNames[0][s])==0)found.thigh[s]=static_cast<std::int16_t>(i);
                    if(std::strcmp(name,kLegBoneNames[1][s])==0)found.calf[s]=static_cast<std::int16_t>(i);
                    if(std::strcmp(name,kLegBoneNames[2][s])==0)found.foot[s]=static_cast<std::int16_t>(i);
                    if(std::strcmp(name,kArmBoneNames[0][s])==0)found.upper[s]=static_cast<std::int16_t>(i);
                    if(std::strcmp(name,kArmBoneNames[1][s])==0)found.fore[s]=static_cast<std::int16_t>(i);
                    if(std::strcmp(name,kArmBoneNames[2][s])==0)found.hand[s]=static_cast<std::int16_t>(i);
                }
            }
            // Each leg a chain under the COM, the spine under it too.
            if(found.com<0||found.spine<0||!descends(parents,found.spine,found.com))return fail();
            const auto* rest=reinterpret_cast<const std::byte*>(reference);
            for(std::size_t s=0;s<2;++s) {
                if(found.thigh[s]<0||found.calf[s]<0||found.foot[s]<0||parentOf(parents,found.calf[s])!=found.thigh[s]||
                    parentOf(parents,found.foot[s])!=found.calf[s]||!descends(parents,found.thigh[s],found.com))return fail();
                pose_math::Transform foot{};
                if(!modelAt(rest,parents,count,found.foot[s],foot))return fail();
                found.restFoot[s]=pose_math::normalized(foot.q);
            }
            found.last=(std::max)({found.com,found.spine,found.thigh[0],found.thigh[1],found.calf[0],found.calf[1],found.foot[0],found.foot[1]});
            found.upperBody=found.spine2>=0&&found.chest>=0&&descends(parents,found.spine2,found.spine)&&descends(parents,found.chest,found.spine2);
            for(std::size_t s=0;s<2;++s)
                found.upperBody=found.upperBody&&found.upper[s]>=0&&found.fore[s]>=0&&found.hand[s]>=0&&descends(parents,found.upper[s],found.chest)&&
                    descends(parents,found.fore[s],found.upper[s])&&descends(parents,found.hand[s],found.fore[s]);
            map=found;return map.last<poseBones?&map:nullptr;
        }
        // hkbCharacterSetup +0x28 ragdoll to animation and +0x30 animation to
        // ragdoll (141780F90, 1417801B0); hkaSkeletonMapper +0x10 skeleton A, +0x18
        // skeleton B, +0x50 simple mappings (count +0x58, 0x40 each: bone A, bone B,
        // +0x10 a-from-b hkQsTransform), +0x68 chain count, +0x78 unmapped count.
        constexpr std::uintptr_t kSetupRagdollToAnim=0x28,kSetupAnimToRagdoll=0x30,kMapperA=0x10,kMapperB=0x18,kMapperSimple=0x50,kMapperSimpleCount=0x58,kMapperChainCount=0x68,kMapperUnmappedCount=0x78;
        constexpr std::size_t kMappingBytes=0x40,kMappingTransform=0x10;
        // Ragdoll bone indices belong to the setup's mapper, never to the animation skeleton
        // alone: rigs that share one animation skeleton order their ragdoll bones differently
        // (the pre-war intro's people put Chest at ragdoll bone 7, other humans at 8), so a
        // lookup kept by the animation skeleton gave the next rig another bone's body.
        // A ragdoll's feet are its end bodies (no body hangs from them) that stand lowest
        // in its rest pose, within kFootHeightShare of its height above the lowest: a human's
        // two feet, a dog's four paws, never a hand, a head or a tail.
        constexpr float kFootHeightShare=0.15f;
        const FootBones* footBones(std::uintptr_t driver) noexcept {
            thread_local FootBones found{};thread_local std::uintptr_t failed{};
            const auto character=read<std::uintptr_t>(driver+kDriverCharacter);const auto setup=character?read<std::uintptr_t>(character+kCharacterSetup):0;
            const auto animation=setup?read<std::uintptr_t>(setup+kSetupSkeleton):0;
            const auto mapper=setup?read<std::uintptr_t>(setup+kSetupRagdollToAnim):0;
            if(!animation||!mapper||mapper==failed)return nullptr;
            if(found.skeleton==animation&&found.mapper==mapper)return &found;
            failed=mapper;
            if(read<std::uintptr_t>(mapper+kMapperB)!=animation)return nullptr;
            const auto ragdoll=read<std::uintptr_t>(mapper+kMapperA);
            const auto count=ragdoll?read<std::int32_t>(ragdoll+kSkeletonBoneCount):0;
            const auto parents=ragdoll?read<std::uintptr_t>(ragdoll+kSkeletonParents):0,reference=ragdoll?read<std::uintptr_t>(ragdoll+kSkeletonReferencePose):0;
            if(count<=0||count>static_cast<std::int32_t>(kMaxRagdollBones)||!parents||!reference||read<std::int32_t>(ragdoll+kSkeletonReferenceCount)!=count)return nullptr;
            const auto* rest=reinterpret_cast<const std::byte*>(reference);
            std::array<float,kMaxRagdollBones> height{};std::array<bool,kMaxRagdollBones> end{};
            float lowest=std::numeric_limits<float>::max(),highest=std::numeric_limits<float>::lowest();
            for(std::int32_t bone=0;bone<count;++bone) {
                pose_math::Transform at{};
                if(!modelAt(rest,parents,count,bone,at))return nullptr;
                height[static_cast<std::size_t>(bone)]=at.t.z;end[static_cast<std::size_t>(bone)]=true;
                lowest=(std::min)(lowest,at.t.z);highest=(std::max)(highest,at.t.z);
            }
            for(std::int32_t bone=0;bone<count;++bone)if(const auto parent=parentOf(parents,bone);parent>=0&&parent<count)end[static_cast<std::size_t>(parent)]=false;
            FootBones bones{animation,mapper,static_cast<std::uint32_t>(count)};
            const float reach=lowest+(highest-lowest)*kFootHeightShare;
            bool any=false;
            for(std::size_t bone=0;bone<static_cast<std::size_t>(count);++bone)any|=bones.feet[bone]=end[bone]&&height[bone]<=reach;
            if(!any||!(highest>lowest))return nullptr;
            failed=0;found=bones;return &found;
        }
        // The bones with a turned node, in both skeletons. Per thread, per skeleton and mapper,
        // as above; null for a rig without the mappings, whose nodes keep their bodies' rotations.
        const TurnBones* turnBones(std::uintptr_t driver) noexcept {
            thread_local TurnBones found{};thread_local std::uintptr_t failed{};
            const auto character=read<std::uintptr_t>(driver+kDriverCharacter);const auto setup=character?read<std::uintptr_t>(character+kCharacterSetup):0;
            const auto animation=setup?read<std::uintptr_t>(setup+kSetupSkeleton):0;
            const auto mapper=setup?read<std::uintptr_t>(setup+kSetupRagdollToAnim):0;
            if(!animation||!mapper||mapper==failed)return nullptr;
            if(found.skeleton==animation&&found.mapper==mapper)return &found;
            failed=mapper;
            if(read<std::uintptr_t>(mapper+kMapperB)!=animation)return nullptr;
            const auto ragdoll=read<std::uintptr_t>(mapper+kMapperA);
            const auto count=ragdoll?read<std::int32_t>(ragdoll+kSkeletonBoneCount):0;
            const auto animationCount=read<std::int32_t>(animation+kSkeletonBoneCount),mappings=read<std::int32_t>(mapper+kMapperSimpleCount);
            const auto table=read<std::uintptr_t>(mapper+kMapperSimple),names=read<std::uintptr_t>(animation+kSkeletonBones);
            if(count<=0||count>static_cast<std::int32_t>(kMaxRagdollBones)||!table||!names||mappings<=0||mappings>animationCount)return nullptr;
            TurnBones bones{animation,mapper};bones.animation.fill(-1);bones.ragdoll.fill(-1);
            for(std::int32_t i=0;i<mappings;++i) {
                const auto entry=table+static_cast<std::uintptr_t>(i)*kMappingBytes;
                const auto body=read<std::int16_t>(entry),bone=read<std::int16_t>(entry+2);
                if(body<0||body>=count||bone<0||bone>=animationCount)return nullptr;
                const auto* name=boneName(names,bone);if(!name)continue;
                for(std::size_t b=0;b<kTurnBones;++b)if(std::strcmp(name,kTurnBoneNames[b])==0){bones.animation[b]=bone;bones.ragdoll[b]=body;}
            }
            failed=0;found=bones;return &found;
        }
        bool readPlan(std::size_t owner,PosePlan& out) noexcept {
            if(!planActive[owner].load(std::memory_order_acquire))return false;
            for(int attempt=0;attempt<3;++attempt) {
                const auto sequence=planSequence[owner].load(std::memory_order_acquire);
                if(sequence&1u)continue;
                std::array<float,kPlanFloats> v{};
                for(std::size_t i=0;i<kPlanFloats;++i)v[i]=bitsFloat(planValues[owner][i].load(std::memory_order_relaxed));
                std::atomic_thread_fence(std::memory_order_acquire);
                if(planSequence[owner].load(std::memory_order_relaxed)!=sequence)continue;
                out.weight=v[0];out.pelvisDrop=v[1];out.leanX=v[2];out.leanY=v[3];
                out.ankles[0]={v[4],v[5],v[6]};out.ankles[1]={v[7],v[8],v[9]};out.footPitch={v[10],v[11]};
                out.hunch=v[12];out.armWeight={v[13],v[14]};out.hands[0]={v[15],v[16],v[17]};out.hands[1]={v[18],v[19],v[20]};out.legs=v[21];
                return true;
            }
            return false;
        }
        // The bones the pose wrote, with what they held before and what was
        // written: a track the graph has not regenerated since still holds
        // the edit and is put back before every drive, so substeps never
        // compound it (as for loosening).
        constexpr std::size_t kPoseEditBones=14; // COM, Spine1, thighs, calves, feet; Spine2, Chest, upper arms, forearms
        struct PoseEdit {
            std::uintptr_t driver{};TrackMaster* master{};std::uint32_t count{};
            std::array<std::int16_t,kPoseEditBones> bones{};
            std::array<std::array<std::byte,kPoseBoneBytes>,kPoseEditBones> original{},written{};
        };
        std::array<PoseEdit,kDriverSlots> poseEdits{};
        std::byte* poseTrack(TrackMaster* master,std::int32_t& bones) noexcept {
            if(!master||master->numTracks<=static_cast<std::int32_t>(kPoseTrack))return nullptr;
            const auto& header=reinterpret_cast<TrackHeader*>(master+1)[kPoseTrack];
            if(!usable(*master,header,kPoseBoneBytes)||header.elementSize!=static_cast<std::int16_t>(kPoseBoneBytes))return nullptr;
            bones=header.numData;return data(master,header);
        }
        void restorePose(std::size_t slot,std::uintptr_t driver,TrackMaster* master) noexcept {
            auto& edit=poseEdits[slot];
            if(!edit.master)return;
            const auto done=edit;edit={};
            std::int32_t bones=0;auto* pose=done.driver==driver&&done.master==master?poseTrack(master,bones):nullptr;
            for(std::uint32_t i=0;pose&&i<done.count;++i) {
                auto* at=pose+static_cast<std::size_t>(done.bones[i])*kPoseBoneBytes;
                if(done.bones[i]<bones&&std::memcmp(at,done.written[i].data(),kPoseBoneBytes)==0)std::memcpy(at,done.original[i].data(),kPoseBoneBytes);
            }
        }
        // Foot placement. Only the graph's no-ragdoll update
        // (1416A5360, both sites of 1416B0060) runs the engine's foot IK; the update of
        // a graph with a world and an owned ragdoll (1416A40B0) never does, so an owner's
        // feet would aim at the animation's flat ground. So it runs here, on the pose the
        // drive reads, as 1416A5360 runs it: under the world's read lock unless this
        // thread already holds the step (thread-local byte +0x1529), on the same
        // conditions. Its world-from-model correction is not kept, because the ragdoll
        // aims from the actor's own root. The legs are put back before each drive, so
        // substeps never compound it, as for the pose below.
        constexpr std::uintptr_t kFootIk=0x16B0060,kFootIkCallA=0x16A56E5,kFootIkCallB=0x16A595E,kWorldReadLock=0x1DF5FF0,kWorldReadUnlock=0x1DF6010,kFootIkEnable=0x38673D0,kTlsIndex=0x689CACC;
        constexpr std::uintptr_t kGraphFootIkDriver=0x220,kGraphData=0x240,kGraphFootIkArgs=0x2A0,kGraphFootIkLast=0x388,kGraphDoFootIk=0x3C9,kDataSetup=0x40,kSetupFootIkInfo=0x98,kBhkHknpWorld=0x60;
        constexpr std::size_t kTlsInStep=0x1529,kFootEditBones=6;
        using FootIkCall=void(*)(void*,void*,void*,void*,void*);
        using WorldLockCall=void(*)(void*);
        bool footIkReady{};
        std::atomic<std::uint64_t> footIkRuns{},footIkMoved{};
        struct FootEdit {
            std::uintptr_t driver{};TrackMaster* master{};
            std::array<std::int16_t,kFootEditBones> bones{};
            std::array<std::array<std::byte,kPoseBoneBytes>,kFootEditBones> original{},written{};
        };
        std::array<FootEdit,kDriverSlots> footEdits{};
        void restoreFootIk(std::size_t slot,std::uintptr_t driver,TrackMaster* master) noexcept {
            auto& edit=footEdits[slot];
            if(!edit.master)return;
            const auto done=edit;edit={};
            std::int32_t bones=0;auto* pose=done.driver==driver&&done.master==master?poseTrack(master,bones):nullptr;
            for(std::size_t i=0;pose&&i<kFootEditBones;++i) {
                auto* at=pose+static_cast<std::size_t>(done.bones[i])*kPoseBoneBytes;
                if(done.bones[i]<bones&&std::memcmp(at,done.written[i].data(),kPoseBoneBytes)==0)std::memcpy(at,done.original[i].data(),kPoseBoneBytes);
            }
        }
        // What the game's own update asks before it runs foot IK on this graph.
        // Whether the graph's rig has foot IK at all (its setup's foot IK info).
        bool footIkRig(std::uintptr_t graph) noexcept {
            const auto data=graph?read<std::uintptr_t>(graph+kGraphData):0;const auto setup=data?read<std::uintptr_t>(data+kDataSetup):0;
            return setup&&read<std::uintptr_t>(setup+kSetupFootIkInfo);
        }
        bool footIkWanted(std::uintptr_t graph) noexcept {
            if(!graph||!read<std::uint8_t>(REL::Module::get().base()+kFootIkEnable)||!read<std::uint8_t>(graph+kGraphDoFootIk))return false;
            if(!read<std::uintptr_t>(graph+kGraphFootIkDriver)||!read<std::uintptr_t>(graph+kGraphFootIkLast))return false;
            return footIkRig(graph);
        }
        void applyFootIk(std::size_t slot,std::uintptr_t driver,void* context,void* output,TrackMaster* master) noexcept {
            if(!footIkReady||slot%Runtime::kGraphCapacity||!master)return;
            const auto graph=ownedGraphs[slot].load(std::memory_order_acquire);
            if(!footIkWanted(graph))return;
            std::int32_t bones=0;auto* pose=poseTrack(master,bones);
            const auto* map=pose?legMap(driver,bones):nullptr;
            if(!map||master->numTracks<=0)return;
            const std::array<std::int16_t,kFootEditBones> legs{map->thigh[0],map->thigh[1],map->calf[0],map->calf[1],map->foot[0],map->foot[1]};
            for(const auto bone:legs)if(bone<0||bone>=bones)return;
            auto& rootHeader=reinterpret_cast<TrackHeader*>(master+1)[0];
            std::array<std::byte,kPoseBoneBytes> root{};std::memcpy(root.data(),data(master,rootHeader),root.size());
            FootEdit edit{driver,master,legs};
            for(std::size_t i=0;i<legs.size();++i)std::memcpy(edit.original[i].data(),pose+static_cast<std::size_t>(legs[i])*kPoseBoneBytes,kPoseBoneBytes);
            const auto base=REL::Module::get().base();
            const auto bhk=read<std::uintptr_t>(graph+kGraphWorld);
            const auto* inStep=*reinterpret_cast<std::byte**>(__readgsqword(0x58)+static_cast<std::uintptr_t>(read<std::uint32_t>(base+kTlsIndex))*8)+kTlsInStep;
            const auto lock=bhk&&*inStep==std::byte{0}?read<std::uintptr_t>(bhk+kBhkHknpWorld):0;
            if(lock)reinterpret_cast<WorldLockCall>(base+kWorldReadLock)(reinterpret_cast<void*>(lock));
            reinterpret_cast<FootIkCall>(base+kFootIk)(reinterpret_cast<void*>(read<std::uintptr_t>(graph+kGraphFootIkDriver)),context,output,reinterpret_cast<void*>(graph+kGraphFootIkArgs),reinterpret_cast<void*>(read<std::uintptr_t>(graph+kGraphFootIkLast)));
            if(lock)reinterpret_cast<WorldLockCall>(base+kWorldReadUnlock)(reinterpret_cast<void*>(lock));
            std::memcpy(data(master,rootHeader),root.data(),root.size());
            bool moved=false;
            for(std::size_t i=0;i<legs.size();++i) {
                std::memcpy(edit.written[i].data(),pose+static_cast<std::size_t>(legs[i])*kPoseBoneBytes,kPoseBoneBytes);
                moved|=std::memcmp(edit.written[i].data(),edit.original[i].data(),kPoseBoneBytes)!=0;
            }
            footIkRuns.fetch_add(1,std::memory_order_relaxed);
            if(moved)footIkMoved.fetch_add(1,std::memory_order_relaxed);
            footEdits[slot]=edit;
        }
        void writeRotation(std::byte* pose,std::int32_t bone,const pose_math::Quat& q) {
            const float v[4]{q.x,q.y,q.z,q.w};std::memcpy(pose+static_cast<std::size_t>(bone)*kPoseBoneBytes+kPoseRotation,v,sizeof(v));
        }
        void writeTranslation(std::byte* pose,std::int32_t bone,const pose_math::Vec& t) {
            const float v[3]{t.x,t.y,t.z};std::memcpy(pose+static_cast<std::size_t>(bone)*kPoseBoneBytes+kPoseTranslation,v,sizeof(v));
        }
        bool finite(const pose_math::Quat& q){return std::isfinite(q.x)&&std::isfinite(q.y)&&std::isfinite(q.z)&&std::isfinite(q.w);}
        bool unitScale(const std::byte* pose,std::int32_t bone) {
            float s[3]{};std::memcpy(s,pose+static_cast<std::size_t>(bone)*kPoseBoneBytes+kPoseScale,sizeof(s));
            return std::fabs(s[0]-1.0f)<0.02f&&std::fabs(s[1]-1.0f)<0.02f&&std::fabs(s[2]-1.0f)<0.02f;
        }
        // stride(): how the animation's own pose moves the owner, from his
        // ankles in model space between two poses. The foot he stands on is
        // the lower one (both, within kStrideHeightGame of each other), and
        // the root travels over it as fast as it slides back. The drive runs
        // several times an update on one pose, so a sample needs
        // kStrideSampleMicros since the last; a longer pause than
        // kStrideStaleMicros starts over. Drive thread of the owner's first
        // graph only.
        constexpr std::uint64_t kStrideSampleMicros=5000,kStrideStaleMicros=250000;
        constexpr float kStrideHeightGame=4.0f,kStrideSmoothSeconds=0.12f;
        struct StrideState {std::array<pose_math::Vec,2> ankles{};std::uint64_t micros{};float x{},y{};bool valid{};};
        std::array<StrideState,Runtime::kActorCapacity> strideStates{};
        std::uint64_t micros() noexcept {
            return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
        }
        void measureStride(std::size_t owner,const std::array<pose_math::Vec,2>& ankles) noexcept {
            auto& state=strideStates[owner];
            const auto now=micros();const auto since=now-state.micros;
            if(state.valid&&since<kStrideSampleMicros)return;
            if(state.valid&&since<kStrideStaleMicros) {
                const float seconds=static_cast<float>(since)*1.0e-6f;
                const float right=std::clamp(0.5f+(ankles[1].z-ankles[0].z)/kStrideHeightGame,0.0f,1.0f),left=1.0f-right;
                const float x=-((ankles[0].x-state.ankles[0].x)*right+(ankles[1].x-state.ankles[1].x)*left)/seconds;
                const float y=-((ankles[0].y-state.ankles[0].y)*right+(ankles[1].y-state.ankles[1].y)*left)/seconds;
                const float blend=1.0f-std::exp(-seconds/kStrideSmoothSeconds);
                if(std::isfinite(x)&&std::isfinite(y)){state.x+=(x-state.x)*blend;state.y+=(y-state.y)*blend;}
            }
            else state.x=state.y=0.0f;
            state.ankles=ankles;state.micros=now;state.valid=true;
            strideVelocity[owner].store(std::uint64_t{floatBits(state.x)}|(std::uint64_t{floatBits(state.y)}<<32),std::memory_order_relaxed);
            strideTick[owner].store(now,std::memory_order_release);
        }
        // The plan's pose on the owner's first graph, blended by its weight.
        // The pelvis sinks further whenever a foot target is out of the legs'
        // reach, so a long step plants instead of hovering.
        void applyPose(std::size_t slot,std::uintptr_t driver,TrackMaster* master) noexcept {
            if(!master||slot%Runtime::kGraphCapacity)return;
            using namespace pose_math;
            const auto owner=slot/Runtime::kGraphCapacity;
            std::int32_t bones=0;auto* pose=poseTrack(master,bones);
            const auto* map=pose?legMap(driver,bones):nullptr;
            poseSkeleton[owner].store(map?map->skeleton:0,std::memory_order_relaxed);
            PosePlan plan{};
            if(!map||!readPlan(owner,plan))return;
            const float w=std::clamp(plan.weight,0.0f,1.0f);
            if(!(w>0.0f))return;
            const float legs=w*std::clamp(plan.legs,0.0f,1.0f);
            const bool upperBody=map->upperBody&&(plan.hunch!=0.0f||plan.armWeight[0]>0.0f||plan.armWeight[1]>0.0f);
            std::array<std::int16_t,kPoseEditBones> edited{map->com,map->spine,map->thigh[0],map->thigh[1],map->calf[0],map->calf[1],map->foot[0],map->foot[1]};
            std::size_t editCount=8;
            if(upperBody)for(const auto bone:{map->spine2,map->chest,map->upper[0],map->upper[1],map->fore[0],map->fore[1]})edited[editCount++]=bone;
            for(std::size_t i=0;i<editCount;++i)if(edited[i]>=bones||!unitScale(pose,edited[i])){poseRejected.fetch_add(1,std::memory_order_relaxed);return;}
            PoseEdit edit{driver,master,static_cast<std::uint32_t>(editCount),edited};
            for(std::size_t i=0;i<editCount;++i)std::memcpy(edit.original[i].data(),pose+static_cast<std::size_t>(edited[i])*kPoseBoneBytes,kPoseBoneBytes);
            const auto undo=[&]{for(std::size_t i=0;i<editCount;++i)std::memcpy(pose+static_cast<std::size_t>(edited[i])*kPoseBoneBytes,edit.original[i].data(),kPoseBoneBytes);
                poseRejected.fetch_add(1,std::memory_order_relaxed);};
            const auto parents=map->parents;const auto count=map->count;
            Transform comParent{},com{};
            if(!modelAt(pose,parents,count,parentOf(parents,map->com),comParent)||!modelAt(pose,parents,count,map->com,com)){undo();return;}
            const std::array<Vec,2> ankles{Vec{plan.ankles[0].x,plan.ankles[0].y,plan.ankles[0].z},Vec{plan.ankles[1].x,plan.ankles[1].y,plan.ankles[1].z}};
            // Reach: how far the hips must come down for both targets. The
            // animation's own legs (no share of the plan's) need none.
            float reachDrop=0.0f;
            std::array<Vec,2> animated{};
            for(std::size_t s=0;s<2;++s) {
                Transform hip{},knee{},ankle{};
                if(!modelAt(pose,parents,count,map->thigh[s],hip)||!modelAt(pose,parents,count,map->calf[s],knee)||!modelAt(pose,parents,count,map->foot[s],ankle)){undo();return;}
                animated[s]=ankle.t;
                if(!(legs>0.0f))continue;
                const Vec target=lerp(ankle.t,ankles[s],legs);
                const float legLength=(length(knee.t-hip.t)+length(ankle.t-knee.t))*kMaxExtension*0.98f;
                const float across=std::hypot(target.x-hip.t.x,target.y-hip.t.y);
                if(across<legLength)reachDrop=(std::max)(reachDrop,(hip.t.z-target.z)-std::sqrt(legLength*legLength-across*across));
            }
            measureStride(owner,animated);
            const float drop=(std::max)(plan.pelvisDrop*legs,reachDrop);
            writeTranslation(pose,map->com,rotate(conjugate(comParent.q),(com.t-Vec{0.0f,0.0f,drop})-comParent.t));
            // The torso leans about the spine's root.
            const Vec lean{plan.leanX,plan.leanY,0.0f};
            if(length(lean)>1.0e-4f) {
                Transform spineParent{},spine{};
                if(!modelAt(pose,parents,count,parentOf(parents,map->spine),spineParent)||!modelAt(pose,parents,count,map->spine,spine)){undo();return;}
                const Quat tilt=axisAngle(normalized(cross({0.0f,0.0f,1.0f},lean),{1.0f,0.0f,0.0f}),length(lean)*w);
                writeRotation(pose,map->spine,localRotation(spineParent.q,multiply(tilt,spine.q)));
            }
            for(std::size_t s=0;legs>0.0f&&s<2;++s) {
                Transform pelvis{},hip{},knee{},ankle{};
                if(!modelAt(pose,parents,count,parentOf(parents,map->thigh[s]),pelvis)||!modelAt(pose,parents,count,map->thigh[s],hip)||
                    !modelAt(pose,parents,count,map->calf[s],knee)||!modelAt(pose,parents,count,map->foot[s],ankle)){undo();return;}
                // Knees forward, a little outward (right is +x).
                const Vec pole=normalized(Vec{s==0?0.2f:-0.2f,1.0f,0.0f},{0.0f,1.0f,0.0f});
                const auto leg=solveLeg(hip,knee,ankle,lerp(ankle.t,ankles[s],legs),pole,legs);
                const Quat foot=slerp(ankle.q,multiply(axisAngle({1.0f,0.0f,0.0f},plan.footPitch[s]),map->restFoot[s]),legs);
                const Quat thighLocal=localRotation(pelvis.q,leg.thigh),calfLocal=localRotation(leg.thigh,leg.calf),footLocal=localRotation(leg.calf,foot);
                if(!finite(thighLocal)||!finite(calfLocal)||!finite(footLocal)){undo();return;}
                writeRotation(pose,map->thigh[s],thighLocal);writeRotation(pose,map->calf[s],calfLocal);writeRotation(pose,map->foot[s],footLocal);
            }
            // The upper body after the legs: each model rotation reads the spine as it now stands.
            if(upperBody) {
                const auto bend=[&](std::int16_t bone,float angle) {
                    Transform parent{},self{};
                    if(!modelAt(pose,parents,count,parentOf(parents,bone),parent)||!modelAt(pose,parents,count,bone,self))return false;
                    const Quat local=localRotation(parent.q,multiply(axisAngle({-1.0f,0.0f,0.0f},angle),self.q));
                    if(!finite(local))return false;
                    writeRotation(pose,bone,local);return true;
                };
                const float hunch=plan.hunch*w*0.5f;
                if(hunch!=0.0f&&(!bend(map->spine2,hunch)||!bend(map->chest,hunch))){undo();return;}
                for(std::size_t s=0;s<2;++s) {
                    const float reach=std::clamp(plan.armWeight[s],0.0f,1.0f)*w;
                    if(!(reach>0.0f))continue;
                    Transform upper{},fore{},hand{},parent{};
                    if(!modelAt(pose,parents,count,map->upper[s],upper)||!modelAt(pose,parents,count,map->fore[s],fore)||!modelAt(pose,parents,count,map->hand[s],hand)||
                        !modelAt(pose,parents,count,parentOf(parents,map->upper[s]),parent)){undo();return;}
                    // Elbows down and a little out and back (right is +x).
                    const Vec pole=normalized(Vec{s==0?0.4f:-0.4f,-0.2f,-1.0f},{0.0f,0.0f,-1.0f});
                    const auto arm=solveLeg(upper,fore,hand,lerp(hand.t,Vec{plan.hands[s].x,plan.hands[s].y,plan.hands[s].z},reach),pole,reach);
                    const Quat upperLocal=localRotation(parent.q,arm.thigh);
                    if(!finite(upperLocal)){undo();return;}
                    writeRotation(pose,map->upper[s],upperLocal);
                    if(!modelAt(pose,parents,count,parentOf(parents,map->fore[s]),parent)){undo();return;}
                    const Quat foreLocal=localRotation(parent.q,arm.calf);
                    if(!finite(foreLocal)){undo();return;}
                    writeRotation(pose,map->fore[s],foreLocal);
                }
            }
            for(std::size_t i=0;i<editCount;++i)std::memcpy(edit.written[i].data(),pose+static_cast<std::size_t>(edited[i])*kPoseBoneBytes,kPoseBoneBytes);
            poseEdits[slot]=edit;poseSteps.fetch_add(1,std::memory_order_relaxed);
        }
        // Root authority: the actor's own move, for every actor. A steered
        // owner's step is replaced by his steering velocity in his own frame,
        // and his turn by the steering's (zero keeps his heading); then the
        // move runs as the engine called it (through his vtable, as the
        // hooked call did).
        void steeredMove(RE::Actor* actor,float delta,float* displacement,float* rotation) noexcept {
            const auto key=reinterpret_cast<std::uintptr_t>(actor);
            for(std::size_t i=0;key&&displacement&&i<ownedActors.size();++i) {
                if(ownedActors[i].load(std::memory_order_acquire)!=key)continue;
                if(steered[i].load(std::memory_order_acquire)) {
                    const auto packed=steerVelocity[i].load(std::memory_order_relaxed);
                    const float x=bitsFloat(static_cast<std::uint32_t>(packed)),y=bitsFloat(static_cast<std::uint32_t>(packed>>32));
                    const float heading=actor->data.angle.z,c=std::cos(heading),s=std::sin(heading);
                    displacement[0]=(x*c-y*s)*delta;displacement[1]=(x*s+y*c)*delta;
                    if(rotation)rotation[2]=bitsFloat(steerTurn[i].load(std::memory_order_relaxed))*delta;
                    steeredMoves.fetch_add(1,std::memory_order_relaxed);
                }
                const float step=std::sqrt(displacement[0]*displacement[0]+displacement[1]*displacement[1]);
                traceMoves[i].fetch_add(1,std::memory_order_relaxed);
                if(std::isfinite(step))traceMoveMilli[i].fetch_add(static_cast<std::uint32_t>(std::min(step,1000.0f)*1000.0f),std::memory_order_relaxed);
                break;
            }
            using Move=void(*)(RE::Actor*,float,float*,float*);
            const auto* vtable=*reinterpret_cast<const std::uintptr_t* const*>(actor);
            reinterpret_cast<Move>(vtable[kActorMoveSlot])(actor,delta,displacement,rotation);
        }
        // Every actor's Direction and Speed channel poll (the thread updating
        // his graph): before the channel reads them, a steered owner who
        // `walks` gets the speed and direction of his steering's walk in his
        // process, through the engine's own setters, over what his movement
        // controller stored there this update. Everyone else only costs the
        // pointer compares. Both polls write both, whichever runs first.
        using ChannelPoll=void(*)(void*,char);
        using SetMovement=void(*)(void*,float);
        ChannelPoll directionPoll{},speedPoll{};
        SetMovement setMovementSpeed{},setMovementDirection{};
        std::atomic<std::uint64_t> walkWrites{};
        void tellWalk(void* channel) noexcept {
            const auto key=channel?read<std::uintptr_t>(reinterpret_cast<std::uintptr_t>(channel)+kChannelActor):0;
            for(std::size_t i=0;key&&i<ownedActors.size();++i) {
                if(ownedActors[i].load(std::memory_order_acquire)!=key)continue;
                if(!steered[i].load(std::memory_order_acquire)||!steerWalks[i].load(std::memory_order_relaxed))break;
                auto* actor=reinterpret_cast<RE::Actor*>(key);
                auto* process=actor->currentProcess;
                if(!process)break;
                const auto packed=steerWalk[i].load(std::memory_order_relaxed);
                const float x=bitsFloat(static_cast<std::uint32_t>(packed)),y=bitsFloat(static_cast<std::uint32_t>(packed>>32));
                const float speed=std::sqrt(x*x+y*y);
                setMovementSpeed(process,speed);
                if(speed>0.0f) {
                    // His own frame (+y forward), as steeredMove: the angle from his facing, clockwise, 0..2 pi.
                    const float heading=actor->data.angle.z,c=std::cos(heading),s=std::sin(heading);
                    float direction=std::atan2(x*c-y*s,x*s+y*c);
                    if(direction<0.0f)direction+=6.2831853f;
                    setMovementDirection(process,direction);
                }
                walkWrites.fetch_add(1,std::memory_order_relaxed);
                break;
            }
        }
        void walkedDirectionPoll(void* channel,char update) noexcept {tellWalk(channel);directionPoll(channel,update);}
        void walkedSpeedPoll(void* channel,char update) noexcept {tellWalk(channel);speedPoll(channel,update);}
        // Every actor action, any thread: a steered owner's attack starts are
        // refused (compares pointers only, then reads the action data the
        // engine passed); everything else goes to the engine's processor.
        // Owners' attack starts that pass are counted too, so the log shows
        // whether an owner's attacks reach the processor at all.
        using ProcessAction=bool(*)(void*,void*);
        ProcessAction processAction{};
        bool performAction(void* processor,void* data) noexcept {
            const auto address=reinterpret_cast<std::uintptr_t>(data);
            const auto source=address?read<std::uintptr_t>(address+kActionSource):0;
            for(std::size_t i=0;source&&i<ownedActors.size();++i) {
                if(ownedActors[i].load(std::memory_order_acquire)!=source)continue;
                const auto action=read<std::uintptr_t>(address+kActionForm);
                bool attack=false;
                for(const auto& start:attackActions)attack|=action&&start.load(std::memory_order_relaxed)==action;
                if(!attack)break;
                if(steered[i].load(std::memory_order_acquire)&&!steerAttacks[i].load(std::memory_order_relaxed)){refusedAttacks.fetch_add(1,std::memory_order_relaxed);traceRefused[i].fetch_add(1,std::memory_order_relaxed);return false;}
                passedAttacks.fetch_add(1,std::memory_order_relaxed);traceAttacks[i].fetch_add(1,std::memory_order_relaxed);
                break;
            }
            return processAction(processor,data);
        }
        std::size_t ownerIndex(const void* actor) noexcept {
            const auto key=reinterpret_cast<std::uintptr_t>(actor);
            for(std::size_t i=0;key&&i<ownedActors.size();++i)if(ownedActors[i].load(std::memory_order_acquire)==key)return i;
            return Runtime::kActorCapacity;
        }
        using ActorUpdateData=void(*)(void*,std::byte*);
        ActorUpdateData actorUpdateData{};
        // Any thread that updates an actor's graphs; compares the address only.
        void ownedUpdateData(void* actor,std::byte* update) noexcept {
            actorUpdateData(actor,update);
            if(ownerIndex(actor)>=Runtime::kActorCapacity)return;
            constexpr std::uint16_t kAllBones=0xFFFF;
            std::memcpy(update+kUpdateMinBones,&kAllBones,sizeof(kAllBones));
            update[kUpdateForce]=std::byte{1};
        }
        // Driven bodies carry no weight (PLANCK's disableGravityForActiveRagdolls):
        // at the controllers' gains gravity alone holds a limb some 4 cm under its
        // target, g dt^2 / (velocity gain * position gain). The factor lives in the
        // body's motion and survives removal, and the engine's own ragdoll reuses
        // those motions, so whoever retires an owner puts it back before anything
        // else: a corpse left at zero would float. Per owner and ragdoll bone: the
        // body Update made weightless (0: none, body 0 is the world's) and the
        // library entry to restore.
        //
        // A factor lives in an entry of the world's motion properties library, which the
        // native's setter adds to and never trims, without searching when the entry is
        // exclusive. Sessions went wrong after about 114 acquires, what a new entry on each
        // of 36 calls per acquire gives: past id 4096 a body could be made weightless but
        // neither read back nor restored, and the death fall's support then lifted it like
        // reverse gravity. So the native makes each entry's weightless twin once, and from
        // then on a body only switches between the two ids, which also puts back exactly
        // what it had. The scan report's motionEntries shows the library staying level.
        constexpr std::uint32_t kLiftTries=90;
        std::array<std::atomic<std::uint32_t>,Runtime::kActorCapacity*kMaxRagdollBones> weightlessBodies{},weightlessEntries{};
        // The shape each listed body had when it was lifted. A body id outlives its body: the
        // engine can take a ragdoll apart (a load tears its world down before any hand-back) and
        // give the id to another body, which a restore by id alone would then re-weigh.
        std::array<std::atomic<std::uintptr_t>,Runtime::kActorCapacity*kMaxRagdollBones> weightlessShapes{};
        // Per owner: restores refused because the body was no longer his, reported as he is released.
        std::array<std::atomic<std::uint32_t>,Runtime::kActorCapacity> goneBodies{};
        // The shape the body with this id has now, 0 when none can be read.
        std::uintptr_t bodyShape(const RPS::Runtime::RuntimeModule& module,void* world,std::uint32_t id) noexcept {
            const havok::physics::WorldReadGuard guard{module,world};
            if(!guard.active())return 0;
            const auto state=havok::physics::snapshotBodyDuringSafeEpoch(world,havok::physics::BodyId{id});
            return state.valid?state.body.shapeAddress:0;
        }
        // The body listed in this slot still has the shape it was lifted
        // with. One read guard holds both reads, because a reshape
        // (bodyReshaped) changes both under the world's write lock.
        bool liftedBodyStill(const RPS::Runtime::RuntimeModule& module,void* world,std::uint32_t id,std::size_t slot) noexcept {
            const havok::physics::WorldReadGuard guard{module,world};
            if(!guard.active())return false;
            const auto state=havok::physics::snapshotBodyDuringSafeEpoch(world,havok::physics::BodyId{id});
            return state.valid&&state.body.shapeAddress&&state.body.shapeAddress==weightlessShapes[slot].load(std::memory_order_relaxed);
        }
        // Library ids are 16 bits and per world. weightlessTwin: 0 is none (a twin is always
        // added after the engine's first entry). normalTwin holds id + 1, 0 is none, because
        // a body can start on entry 0. Update thread only.
        std::array<std::uint16_t,0x10000> weightlessTwin{};
        std::array<std::uint32_t,0x10000> normalTwin{};
        void* twinsWorld{};
        havok::physics::BodyGravityWriteStatus lastLiftRefusal{};
        // The world and module those bodies live in; null world once it is gone.
        std::atomic<const RPS::Runtime::RuntimeModule*> gravityModule{};
        std::atomic<void*> gravityWorld{};
        void recordDriveSite(std::uintptr_t returnAddress) noexcept {
            const auto rva=static_cast<std::uint32_t>(returnAddress-REL::Module::get().base());
            const auto* module=gravityModule.load(std::memory_order_acquire);
            const auto state=module?havok::physics::currentThreadPhysicsStepState(*module):havok::physics::PhysicsStepState::Unknown;
            for(auto& site:driveSites) {
                auto seen=site.rva.load(std::memory_order_relaxed);
                if(!seen&&site.rva.compare_exchange_strong(seen,rva,std::memory_order_relaxed))seen=rva;
                if(seen!=rva)continue;
                (state==havok::physics::PhysicsStepState::Inside?site.inside:state==havok::physics::PhysicsStepState::Outside?site.outside:site.unknown).fetch_add(1,std::memory_order_relaxed);
                if(const auto world=reinterpret_cast<std::uintptr_t>(gravityWorld.load(std::memory_order_acquire));world&&read<std::uint32_t>(world+0x6D8)==GetCurrentThreadId())
                    site.lockOwned.fetch_add(1,std::memory_order_relaxed);
                return;
            }
        }
        // Update thread. The native refuses a body that is not dynamic and
        // active, so the bodies are caught after their first drive: false until
        // every body of the ragdoll is done.
        bool liftWeight(const havok::Runtime& physicsWorld,const void* actor,std::size_t owner) noexcept {
            RagdollSkeleton skeleton{};
            if(!physicsWorld.ready()||!ragdollSkeleton(actor,skeleton))return false;
            const havok::physics::BodyGravityApi gravity{physicsWorld.module(),physicsWorld.world()};
            if(twinsWorld!=physicsWorld.world()){weightlessTwin.fill(0);normalTwin.fill(0);twinsWorld=physicsWorld.world();}
            bool all=true;
            for(std::uint32_t bone=0;bone<skeleton.count;++bone) {
                const auto id=skeleton.bodies[bone];auto& listed=weightlessBodies[owner*kMaxRagdollBones+bone];
                if(id==kNoRagdollBody||!id||listed.load(std::memory_order_relaxed)==id)continue;
                const havok::physics::BodyId body{id};
                havok::physics::BodyGravitySnapshot now{};
                {
                    const havok::physics::WorldReadGuard guard{physicsWorld.module(),physicsWorld.world()};
                    if(guard.active())now=gravity.read(guard,body);
                }
                const auto shape=now.valid?bodyShape(physicsWorld.module(),physicsWorld.world(),id):0;
                if(!now.valid||!shape){lastLiftRefusal=havok::physics::BodyGravityWriteStatus::BodyUnavailable;all=false;continue;}
                const auto entry=now.motionPropertiesId;
                std::uint16_t restore=entry;
                if(const auto normal=normalTwin[entry])restore=static_cast<std::uint16_t>(normal-1); // Still on a twin: a restore never got through.
                else if(const auto twin=weightlessTwin[entry]) {
                    const auto result=gravity.setBodyProperties(body,twin);
                    if(!result.applied()){lastLiftRefusal=result.status;all=false;continue;}
                }
                else if(now.gravityFactor!=0.0f) {
                    const auto result=gravity.setBodyFactor(body,0.0f);
                    if(!result.applied()){lastLiftRefusal=result.status;all=false;continue;}
                    weightlessTwin[entry]=result.after.motionPropertiesId;normalTwin[result.after.motionPropertiesId]=std::uint32_t{entry}+1;
                }
                weightlessEntries[owner*kMaxRagdollBones+bone].store(restore,std::memory_order_relaxed);
                weightlessShapes[owner*kMaxRagdollBones+bone].store(shape,std::memory_order_relaxed);
                listed.store(id,std::memory_order_release);
            }
            return all;
        }
        // A retired owner's bodies whose restore was refused, retried by Update.
        // Update thread only.
        struct LateWeight {RE::ActorHandle actor{};std::uintptr_t root{},shape{};std::uint32_t form{},body{},entry{};};
        std::array<LateWeight,kMaxRagdollBones*2> lateWeights{};
        void retryLateWeights(const RPS::Runtime::RuntimeModule& module,void* world) noexcept {
            const havok::physics::BodyGravityApi gravity{module,world};
            for(auto& late:lateWeights) {
                if(!late.form)continue;
                auto actor=late.actor.get();
                if(!actor||actor->GetFormID()!=late.form||reinterpret_cast<std::uintptr_t>(actor->Get3D())!=late.root){late={};continue;}
                if(bodyShape(module,world,late.body)!=late.shape){late={};continue;}
                if(gravity.setBodyProperties(havok::physics::BodyId{late.body},static_cast<std::uint16_t>(late.entry)).applied())late={};
            }
        }
        // Owning him again takes these bodies back.
        void dropLateWeights(std::uint32_t form) noexcept {
            for(auto& late:lateWeights)if(late.form==form)late={};
        }
        // Whoever holds the owner's claim. A body out of reach right now (this
        // thread is inside a physics step) stays listed for release(), which on
        // the Update thread passes what is still refused to lateWeights (actor set).
        void restoreWeight(std::size_t owner,const RE::Actor* actor,RE::ActorHandle handle) noexcept {
            const auto* module=gravityModule.load(std::memory_order_acquire);auto* world=gravityWorld.load(std::memory_order_acquire);
            for(std::uint32_t bone=0;bone<kMaxRagdollBones;++bone) {
                auto& listed=weightlessBodies[owner*kMaxRagdollBones+bone];
                auto id=listed.load(std::memory_order_acquire);
                if(!id)continue;
                const auto entry=weightlessEntries[owner*kMaxRagdollBones+bone].load(std::memory_order_relaxed);
                if(module&&world&&!liftedBodyStill(*module,world,id,owner*kMaxRagdollBones+bone))goneBodies[owner].fetch_add(1,std::memory_order_relaxed);
                else if(module&&world) {
                    const havok::physics::BodyGravityApi gravity{*module,world};
                    if(!gravity.setBodyProperties(havok::physics::BodyId{id},static_cast<std::uint16_t>(entry)).applied()) {
                        if(!actor)continue;
                        const auto shape=weightlessShapes[owner*kMaxRagdollBones+bone].load(std::memory_order_relaxed);
                        bool kept=false;
                        for(auto& late:lateWeights)if(!late.form){late={handle,reinterpret_cast<std::uintptr_t>(actor->Get3D()),shape,actor->GetFormID(),id,entry};kept=true;break;}
                        if(!kept)spdlog::warn("Active ragdoll: body {} keeps gravity factor 0: no room to retry",id);
                    }
                }
                (void)listed.compare_exchange_strong(id,0,std::memory_order_acq_rel);
            }
        }
        void restoreWeight(std::size_t owner) noexcept {restoreWeight(owner,nullptr,{});}
        // Room for the animation's poses. A ragdoll's joint limits are a corpse's: the
        // spine and neck keep within a 5-10 degree cone and the upper arms within 36
        // degrees above the chest's plane, so a T pose or a raised rifle holds the arms
        // off their pose by 6 to 30 cm and a held head hardly turns. Every ragdoll owns
        // its joint data (one reference, a block per actor), so an owner gets wider limits
        // in place, and whoever retires him puts them back first, as with gravity: a
        // corpse keeps the engine's limits. Offsets are what the engine's own ease action
        // backs up (1419088C0) and the constructor sets (1419B1D50). Type 7 ragdoll joint:
        // cone maximum +0x15C, plane range +0x178, twist range +0x138; type 2 hinge: range
        // +0xFC. All radians.
        constexpr std::uintptr_t kJointCone=0x15C,kJointPlanes=0x178,kJointTwist=0x138,kHingeRange=0xFC;
        constexpr std::uintptr_t kJointPivotChild=0x60,kJointPivotParent=0xA0;
        // follows: pivot moves with the pose (see followPose); child and parent are ragdoll bones.
        // id and bodies: the world's constraint entry the block was read from, see jointAlive.
        // opens: no room table names the bone, so its limits open to the pose (openForPose).
        struct SavedJoint {std::atomic<std::uintptr_t> data{};std::uint32_t id{},bodyA{},bodyB{};bool hinge{},follows{},opens{};std::int16_t child{-1},parent{-1};std::array<float,5> limits{};pose_math::Vec pivot{};};
        std::array<SavedJoint,Runtime::kActorCapacity*kMaxRagdollBones> savedJoints{};
        constexpr std::uintptr_t kWorldConstraintEntries=0x128,kWorldConstraintCapacity=0x130,kConstraintEntryBytes=0x38;
        constexpr std::uintptr_t kRagdollJointVtable=0x2E18298,kHingeJointVtable=0x2E16DF8;
        // The world the saved entries were read from; 0 once it is gone (Runtime::clear).
        std::atomic<std::uintptr_t> jointWorld{};
        // Per owner: writes refused by jointAlive, reported as the owner is released.
        std::array<std::atomic<std::uint32_t>,Runtime::kActorCapacity> goneJoints{};
        // A saved block is written only while the world's entry still names it for the same
        // two bodies and it still has its joint's vtable. The engine can free a ragdoll's
        // joint data while SCISSORS still lists it, and the allocator hands the block to whatever
        // asks next: restored limits once landed on a live hkbBehaviorGraph, on its variable
        // map at +0x178, and the next graph update crashed. The pointer alone proves nothing.
        bool jointAlive(const SavedJoint& saved,std::uintptr_t data,std::uintptr_t world,std::uintptr_t base) noexcept {
            if(!world)return false;
            const auto entries=read<std::uintptr_t>(world+kWorldConstraintEntries);const auto capacity=read<std::uint32_t>(world+kWorldConstraintCapacity)&0x3FFFFFFF;
            if(!entries||saved.id>=capacity)return false;
            const auto entry=entries+static_cast<std::uintptr_t>(saved.id)*kConstraintEntryBytes;
            if(read<std::uintptr_t>(entry+8)!=data||read<std::uint32_t>(entry)!=saved.bodyA||read<std::uint32_t>(entry+4)!=saved.bodyB)return false;
            return read<std::uintptr_t>(data)-base==(saved.hinge?kHingeJointVtable:kRagdollJointVtable);
        }
        // Game units per Havok unit, for the drive thread.
        std::atomic<float> jointHavokToGame{};
        // Most a pivot may wander from where the engine put it, in Havok units (metres).
        constexpr float kMaxPivotMove=0.15f;
        void writeFloat(std::uintptr_t at,float value) noexcept {std::memcpy(reinterpret_cast<void*>(at),&value,sizeof(value));}
        // How many saved joints a restore met, and how many of them the world no longer held.
        struct JointRestore {std::uint32_t saved{},gone{};};
        JointRestore restoreJoints(std::size_t owner) noexcept {
            const auto world=jointWorld.load(std::memory_order_acquire);const auto base=REL::Module::get().base();
            JointRestore result{};
            for(std::uint32_t joint=0;joint<kMaxRagdollBones;++joint) {
                auto& saved=savedJoints[owner*kMaxRagdollBones+joint];
                const auto data=saved.data.exchange(0,std::memory_order_acq_rel);
                if(!data)continue;
                ++result.saved;
                if(!jointAlive(saved,data,world,base)){goneJoints[owner].fetch_add(1,std::memory_order_relaxed);++result.gone;continue;}
                if(saved.follows)std::memcpy(reinterpret_cast<void*>(data+kJointPivotParent),&saved.pivot,sizeof(saved.pivot));
                if(saved.hinge){writeFloat(data+kHingeRange,saved.limits[0]);writeFloat(data+kHingeRange+4,saved.limits[1]);continue;}
                writeFloat(data+kJointCone,saved.limits[0]);writeFloat(data+kJointPlanes,saved.limits[1]);writeFloat(data+kJointPlanes+4,saved.limits[2]);
                writeFloat(data+kJointTwist,saved.limits[3]);writeFloat(data+kJointTwist+4,saved.limits[4]);
            }
            return result;
        }
        // A shoulder moves with its collarbone in the animation, and the ragdoll has no
        // collarbone: the joint's pivot is fixed to the chest, so wherever the animation
        // raises or drops the shoulder the upper arm can reach only one of its aim's two
        // ends (a T pose held the shoulder end 5 cm low, turned 7-11 degrees, with the
        // limits wide open and the pivots together). Each drive the parent's pivot goes
        // where the child's sits in the aim, in the parent's space, so the aim is one the
        // joint allows: PLANCK's loosenRagdollConstraintPivots. The native writes motor
        // targets into these same blocks at this point of the drive. Hinges too: the same
        // local transforms atom opens both joint types, and a scaled NPC's bones change length.
        //
        // NPCs have heights (root scale 0.99, 1.06) and the ragdoll has none: its bodies and
        // pivots are built for scale 1 (they meet at the unscaled rest pose) and the drive aims
        // them at the unscaled pose, and ragdoll nodes take their bodies' transforms, so an
        // owned 1.06 NPC stood 6% short (head 5 cm low) and a short one grew. The aim takes
        // the height as it leaves the mapper, with the moved pivots making it reachable, and the
        // reached pose gives it back on the way home, so the animation pose stays in the unscaled
        // units the skeleton's other bones and the root's own scale expect. Per owner: the
        // root's scale, 0 for none.
        std::array<std::atomic<float>,Runtime::kActorCapacity> ownerScales{};
        // The mapper's skeleton on the given side: bones in the ragdoll's pose, or 0.
        std::int32_t mappedBones(const void* mapper,std::uintptr_t side) noexcept {
            const auto skeleton=read<std::uintptr_t>(reinterpret_cast<std::uintptr_t>(mapper)+side);
            const auto count=skeleton?read<std::int32_t>(skeleton+kSkeletonBoneCount):0;
            return count>0&&count<=static_cast<std::int32_t>(kMaxRagdollBones)?count:0;
        }
        void scaleAim(std::size_t owner,const void* mapper,std::byte* pose) noexcept {
            const float scale=ownerScales[owner].load(std::memory_order_relaxed);
            if(!(scale>0.0f)||scale==1.0f)return;
            const auto count=mappedBones(mapper,kMapperB);
            for(std::int32_t bone=0;bone<count;++bone) {
                pose_math::Vec at{};std::memcpy(&at,pose+bone*kPoseBoneBytes,sizeof(at));
                at=at*scale;std::memcpy(pose+bone*kPoseBoneBytes,&at,sizeof(at));
            }
        }
        const void* unscaledReach(std::size_t owner,const void* mapper,const void* pose) noexcept {
            const float scale=ownerScales[owner].load(std::memory_order_relaxed);
            if(!(scale>0.0f)||scale==1.0f)return pose;
            const auto count=mappedBones(mapper,kMapperA);
            if(!count)return pose;
            alignas(16) thread_local std::array<std::byte,kMaxRagdollBones*kPoseBoneBytes> unscaled{};
            std::memcpy(unscaled.data(),pose,static_cast<std::size_t>(count)*kPoseBoneBytes);
            const float inverse=1.0f/scale;
            for(std::int32_t bone=0;bone<count;++bone) {
                pose_math::Vec at{};std::memcpy(&at,unscaled.data()+bone*kPoseBoneBytes,sizeof(at));
                at=at*inverse;std::memcpy(unscaled.data()+bone*kPoseBoneBytes,&at,sizeof(at));
            }
            return unscaled.data();
        }
        void followPose(std::size_t owner,const std::byte* pose) noexcept {
            const float toGame=jointHavokToGame.load(std::memory_order_relaxed);
            if(!(toGame>0.0f))return;
            const auto world=jointWorld.load(std::memory_order_acquire);const auto base=REL::Module::get().base();
            for(std::uint32_t joint=0;joint<kMaxRagdollBones;++joint) {
                const auto& saved=savedJoints[owner*kMaxRagdollBones+joint];
                const auto data=saved.data.load(std::memory_order_acquire);
                if(!data||!saved.follows)continue;
                if(!jointAlive(saved,data,world,base)){goneJoints[owner].fetch_add(1,std::memory_order_relaxed);continue;}
                pose_math::Vec childAt{},parentAt{};pose_math::Quat childTurn{},parentTurn{};
                std::memcpy(&childAt,pose+saved.child*kPoseBoneBytes,sizeof(childAt));std::memcpy(&childTurn,pose+saved.child*kPoseBoneBytes+kPoseRotation,sizeof(childTurn));
                std::memcpy(&parentAt,pose+saved.parent*kPoseBoneBytes,sizeof(parentAt));std::memcpy(&parentTurn,pose+saved.parent*kPoseBoneBytes+kPoseRotation,sizeof(parentTurn));
                pose_math::Vec pivot{};std::memcpy(&pivot,reinterpret_cast<const void*>(data+kJointPivotChild),sizeof(pivot));
                const auto model=childAt+pose_math::rotate(childTurn,pivot*toGame);
                auto local=pose_math::rotate(pose_math::conjugate(parentTurn),model-parentAt)*(1.0f/toGame);
                const auto moved=local-saved.pivot;const float size=pose_math::length(moved);
                if(!std::isfinite(size))continue;
                if(size>kMaxPivotMove)local=saved.pivot+moved*(kMaxPivotMove/size);
                std::memcpy(reinterpret_cast<void*>(data+kJointPivotParent),&local,sizeof(local));
            }
        }
        // Joint angles as the limits measure them, from the two bodies' rotations. A
        // ragdoll body's frame is its bone's (the pivots meet at the rest pose), and each
        // limit compares constraint axes (columns of the transforms at +0x30 in the child
        // body, +0x70 in the parent): the cone the angle between its two axes (+0x153,
        // +0x154), the planes the asin of their dot (+0x173, +0x174), the twist the turn
        // of the reference axis (+0x134) about the twist axis (+0x133), and a hinge the turn
        // of the parent's axis 1 about axis 0, signed so that reached angles sit inside the
        // native limits (a mongrel's rear ankle held at 75 of its [-30,75]).
        constexpr std::uintptr_t kJointTwistOn=0x132,kJointConeOn=0x152,kJointPlanesOn=0x172,kHingeOn=0xFA;
        constexpr std::uintptr_t kJointTwistAxes=0x133,kJointConeAxes=0x153,kJointPlanesAxes=0x173;
        constexpr std::uintptr_t kJointChildAxes=0x30,kJointParentAxes=0x70;
        struct JointAngles {float cone{},planes{},twist{},hinge{};};
        template<class Axis> JointAngles jointAngles(std::uintptr_t data,bool hinge,Axis axis) noexcept {
            using pose_math::dot;
            const auto at=[data](std::uintptr_t offset){return static_cast<std::uintptr_t>(read<std::uint8_t>(data+offset)%3);};
            JointAngles angles{};
            if(hinge) {
                const auto parent=axis(kJointParentAxes,1);
                angles.hinge=-std::atan2(dot(axis(kJointChildAxes,2),parent),dot(axis(kJointChildAxes,1),parent));
                return angles;
            }
            angles.cone=std::acos(std::clamp(dot(axis(kJointChildAxes,at(kJointConeAxes)),axis(kJointParentAxes,at(kJointConeAxes+1))),-1.0f,1.0f));
            angles.planes=std::asin(std::clamp(dot(axis(kJointChildAxes,at(kJointPlanesAxes)),axis(kJointParentAxes,at(kJointPlanesAxes+1))),-1.0f,1.0f));
            const auto twist=axis(kJointChildAxes,at(kJointTwistAxes));
            const auto reference=axis(kJointChildAxes,at(kJointTwistAxes+1)),turned=axis(kJointParentAxes,at(kJointTwistAxes+1));
            const auto flat=pose_math::normalized(turned-twist*dot(turned,twist),reference);
            angles.twist=std::atan2(dot(pose_math::cross(reference,flat),twist),dot(reference,flat));
            return angles;
        }
        // Room for a skeleton the room tables do not name (a dog's, a radstag's). The native
        // limits are a corpse's and close well inside what a creature's own walk does: a
        // running mongrel's front ankles ([-50,4]) and toes ([-80,50]) were held at their
        // limits and the feet trailed 20 cm, up to 180 degrees, off the pose. Each drive, a
        // limit the aim passes opens to the aim and kJointRoomMargin beyond, and never closes
        // while he is owned: the joint ends with the room his animations use, and a hit or
        // a pull still stops where they never go. Twist opens to both sides, cone and planes
        // within kMaxJointRoom and kMaxPlaneRoom. The retirement restores the native limits.
        constexpr float kJointRoomMargin=0.17f,kMaxJointRoom=2.97f,kMaxPlaneRoom=1.48f;
        void openForPose(std::size_t owner,const std::byte* pose) noexcept {
            const auto world=jointWorld.load(std::memory_order_acquire);const auto base=REL::Module::get().base();
            const auto widen=[](std::uintptr_t at,float wanted,bool lower) {
                const float limit=read<float>(at);
                if(std::isfinite(wanted)&&(lower?wanted<limit:wanted>limit))writeFloat(at,wanted);
            };
            for(std::uint32_t joint=0;joint<kMaxRagdollBones;++joint) {
                const auto& saved=savedJoints[owner*kMaxRagdollBones+joint];
                const auto data=saved.data.load(std::memory_order_acquire);
                if(!data||!saved.opens||saved.child<0||saved.parent<0)continue;
                if(!jointAlive(saved,data,world,base)){goneJoints[owner].fetch_add(1,std::memory_order_relaxed);continue;}
                pose_math::Quat childTurn{},parentTurn{};
                std::memcpy(&childTurn,pose+saved.child*kPoseBoneBytes+kPoseRotation,sizeof(childTurn));
                std::memcpy(&parentTurn,pose+saved.parent*kPoseBoneBytes+kPoseRotation,sizeof(parentTurn));
                const auto angles=jointAngles(data,saved.hinge,[&](std::uintptr_t side,std::uintptr_t index) {
                    pose_math::Vec column{};std::memcpy(&column,reinterpret_cast<const void*>(data+side+index*0x10),sizeof(column));
                    return pose_math::rotate(side==kJointChildAxes?childTurn:parentTurn,column);
                });
                if(saved.hinge) {
                    if(!read<std::uint8_t>(data+kHingeOn))continue;
                    widen(data+kHingeRange,(std::max)(angles.hinge-kJointRoomMargin,-kMaxJointRoom),true);
                    widen(data+kHingeRange+4,(std::min)(angles.hinge+kJointRoomMargin,kMaxJointRoom),false);
                    continue;
                }
                if(read<std::uint8_t>(data+kJointConeOn))widen(data+kJointCone,(std::min)(angles.cone+kJointRoomMargin,kMaxJointRoom),false);
                if(read<std::uint8_t>(data+kJointPlanesOn)) {
                    widen(data+kJointPlanes,(std::max)(angles.planes-kJointRoomMargin,-kMaxPlaneRoom),true);
                    widen(data+kJointPlanes+4,(std::min)(angles.planes+kJointRoomMargin,kMaxPlaneRoom),false);
                }
                if(read<std::uint8_t>(data+kJointTwistOn)) {
                    const float twist=(std::min)(std::abs(angles.twist)+kJointRoomMargin,kMaxJointRoom);
                    widen(data+kJointTwist,-twist,true);widen(data+kJointTwist+4,twist,false);
                }
            }
        }
        // The bodies went with the old 3D, and the joint data with them.
        void forgetJoints(std::size_t owner) noexcept {
            for(std::uint32_t joint=0;joint<kMaxRagdollBones;++joint)savedJoints[owner*kMaxRagdollBones+joint].data.store(0,std::memory_order_release);
        }
        void forgetWeight(std::size_t owner) noexcept {
            for(std::uint32_t bone=0;bone<kMaxRagdollBones;++bone)weightlessBodies[owner*kMaxRagdollBones+bone].store(0,std::memory_order_release);
        }
        // Clears everything impacts and reactions published for an owner
        // (loosening, the watched bone, root and pose authority).
        void clearInputs(std::size_t owner) noexcept {
            steered[owner].store(false,std::memory_order_release);planActive[owner].store(false,std::memory_order_release);
            steerWalks[owner].store(false,std::memory_order_relaxed);strideTick[owner].store(0,std::memory_order_relaxed);
            poseSkeleton[owner].store(0,std::memory_order_relaxed);
            looseCount[owner].store(0,std::memory_order_release);follow[owner].store(0.0f,std::memory_order_relaxed);
            for(std::uint32_t b=0;b<kMaxRagdollBones;++b)loose[owner*kMaxRagdollBones+b].store(0,std::memory_order_relaxed);
            watchBone[owner].store(0,std::memory_order_release);
            watchNow[owner].store(0,std::memory_order_relaxed);watchPeak[owner].store(0,std::memory_order_relaxed);
            ownerScales[owner].store(0.0f,std::memory_order_relaxed);
        }
        using NodeFromBody=void(*)(void*,float*);
        NodeFromBody nodeFromBody{};
        // Every dynamic body's node passes here each frame; only an owned turned
        // bone's write changes (new row j = sum_i R[i][j] row i, R the turn's matrix).
        void turnedNodeFromBody(void* collision,float* world) noexcept {
            const profile::Scope scope{profile::Section::NodeFromBody};
            const auto node=collision?read<std::uintptr_t>(reinterpret_cast<std::uintptr_t>(collision)+kCollisionNode):0;
            for(std::size_t i=0;node&&maybeTurned(node)&&i<nodeTurns.size();++i) {
                if(nodeTurns[i].node.load(std::memory_order_acquire)!=node)continue;
                const auto xy=nodeTurns[i].xy.load(std::memory_order_relaxed),zw=nodeTurns[i].zw.load(std::memory_order_relaxed);
                // The two halves can come from different updates of a slowly changing turn.
                const auto q=pose_math::normalized(Quat{bitsFloat(static_cast<std::uint32_t>(xy)),bitsFloat(static_cast<std::uint32_t>(xy>>32)),bitsFloat(static_cast<std::uint32_t>(zw)),bitsFloat(static_cast<std::uint32_t>(zw>>32))});
                const float r[3][3]{{1.0f-2.0f*(q.y*q.y+q.z*q.z),2.0f*(q.x*q.y-q.w*q.z),2.0f*(q.x*q.z+q.w*q.y)},
                    {2.0f*(q.x*q.y+q.w*q.z),1.0f-2.0f*(q.x*q.x+q.z*q.z),2.0f*(q.y*q.z-q.w*q.x)},
                    {2.0f*(q.x*q.z-q.w*q.y),2.0f*(q.y*q.z+q.w*q.x),1.0f-2.0f*(q.x*q.x+q.y*q.y)}};
                float rows[3][3];
                for(int j=0;j<3;++j)for(int k=0;k<3;++k)rows[j][k]=r[0][j]*world[k]+r[1][j]*world[4+k]+r[2][j]*world[8+k];
                // The move, along the body's axes (the rows as passed) and in the node's world
                // scale (+0xAC); the write copies +0x30 of this array to the node's translation.
                const auto moveXy=nodeTurns[i].moveXy.load(std::memory_order_relaxed);
                const float mx=bitsFloat(static_cast<std::uint32_t>(moveXy)),my=bitsFloat(static_cast<std::uint32_t>(moveXy>>32)),mz=bitsFloat(nodeTurns[i].moveZ.load(std::memory_order_relaxed));
                if(mx!=0.0f||my!=0.0f||mz!=0.0f) {
                    const float scale=read<float>(node+kNodeWorldScale);
                    if(std::isfinite(scale)&&scale>0.1f&&scale<10.0f&&std::isfinite(mx)&&std::isfinite(my)&&std::isfinite(mz))
                        for(int k=0;k<3;++k)world[12+k]+=scale*(mx*world[k]+my*world[4+k]+mz*world[8+k]);
                }
                for(int j=0;j<3;++j)for(int k=0;k<3;++k)world[j*4+k]=rows[j][k];
                break;
            }
            nodeFromBody(collision,world);
        }
        // The engine gives an actor's graphs the physics world only while this
        // is clear (0x140DC7760 asks slot 0x25 and passes null otherwise): a
        // seated actor is posed outside the physics step, and its graph world
        // is the one SCISSORS assigned. When such an actor dies or passes out,
        // removing SCISSORS' ragdoll and clearing that world leaves the engine's
        // own ragdoll on a graph without a world: the limbs collapse onto the
        // root. SCISSORS keeps the ragdoll and world and makes it limp instead.
        // (seated() is public, defined after this namespace.)
        bool knocked(RE::Actor* actor) {
            std::uint32_t flags{};std::memcpy(&flags,reinterpret_cast<const std::byte*>(actor)+kKnockFlags,sizeof(flags));
            return ((flags>>kKnockShift)&kKnockMask)!=0;
        }
        // Dead, dying, unconscious, bleedout or knocked down.
        bool downed(RE::Actor* actor) {
            std::uint32_t flags{};std::memcpy(&flags,reinterpret_cast<const std::byte*>(actor)+kKnockFlags,sizeof(flags));
            const auto life=(flags>>kLifeShift)&kLifeMask;
            return actor->IsDead(false)||life==kLifeUnconscious||life==kLifeBleedout||knocked(actor);
        }
        // Movement thread (actor update or the graph physics step): compares
        // pointers only, like drive.
        char* movementRagdollQuery(void* manager,char** inWorld) noexcept {
            auto* result=ragdollInWorld(manager,inWorld);
            const auto key=reinterpret_cast<std::uintptr_t>(manager);
            for(const auto& slot:ownedManagers)if(key&&slot.load(std::memory_order_acquire)==key){if(inWorld&&*inWorld)**inWorld=0;break;}
            return result;
        }
        // The late route's move, from an owner's graph update inside the physics
        // step (any thread): kept for his next movement update instead of made
        // now, where it would miss the step. A knocked owner moves as the
        // engine calls it until Update releases him; everyone else is untouched.
        using ActorMove=void(*)(RE::Actor*,float,float*,float*);
        void deferLateMove(RE::Actor* actor,float delta,float* displacement,float* rotation) noexcept {
            const auto key=reinterpret_cast<std::uintptr_t>(actor);
            for(std::size_t i=0;key&&displacement&&rotation&&i<ownedActors.size();++i) {
                if(ownedActors[i].load(std::memory_order_acquire)!=key)continue;
                if(knocked(actor))break;
                auto& move=deferredMoves[i];
                const auto sequence=move.sequence.load(std::memory_order_relaxed);
                move.sequence.store(sequence+1,std::memory_order_relaxed);
                std::atomic_thread_fence(std::memory_order_release);
                move.actor.store(key,std::memory_order_relaxed);
                const float values[7]{delta,displacement[0],displacement[1],displacement[2],rotation[0],rotation[1],rotation[2]};
                for(std::size_t v=0;v<move.values.size();++v)move.values[v].store(values[v],std::memory_order_relaxed);
                move.sequence.store(sequence+2,std::memory_order_release);
                return;
            }
            const auto* vtable=*reinterpret_cast<const std::uintptr_t* const*>(actor);
            reinterpret_cast<ActorMove>(vtable[kActorMoveSlot])(actor,delta,displacement,rotation);
        }
        // The early route's choice, on the actor's own movement thread at the
        // start of his movement update (before the physics step). Owners keep
        // the engine's answer: an animation-driven walk only moves through the
        // late route, which carries the animation's root motion and reports
        // its speed to the movement controller; the early route's speed comes
        // from the movement controller alone and is zero for such a walk. The
        // owner's latest deferred late move is made here, through the same
        // steering as an early move.
        SiteCallees<1> routeSites{};
        bool earlyMovementRoute(RE::Actor* actor) noexcept {
            const bool late=routeSites.at(_ReturnAddress(),movementRoute)(actor);
            const auto key=reinterpret_cast<std::uintptr_t>(actor);
            for(std::size_t i=0;key&&i<ownedActors.size();++i) {
                if(ownedActors[i].load(std::memory_order_acquire)!=key)continue;
                (late?traceRouteLate:traceRouteEarly)[i].fetch_add(1,std::memory_order_relaxed);
                auto& move=deferredMoves[i];
                const auto sequence=move.sequence.load(std::memory_order_acquire);
                if((sequence&1u)||sequence==move.applied.load(std::memory_order_relaxed))break;
                float values[7]{};
                for(std::size_t v=0;v<move.values.size();++v)values[v]=move.values[v].load(std::memory_order_relaxed);
                const auto mover=move.actor.load(std::memory_order_relaxed);
                std::atomic_thread_fence(std::memory_order_acquire);
                if(move.sequence.load(std::memory_order_relaxed)!=sequence||mover!=key)break;
                move.applied.store(sequence,std::memory_order_relaxed);
                traceDeferred[i].fetch_add(1,std::memory_order_relaxed);
                steeredMove(actor,values[0],values+1,values+4);
                break;
            }
            return late;
        }
        // Owner index i is Runtime's _owned[i]: Update reads the per-owner
        // state of a slot by its own index. Drivers are published by acquire
        // after a successful add.
        bool publishOwner(std::size_t i,std::uintptr_t actor,std::uintptr_t manager,std::uintptr_t world) {
            std::uintptr_t empty=0;
            if(i>=ownedManagers.size())return false;
            clearInputs(i);
            limp[i].store(false,std::memory_order_relaxed);engineWorld[i].store(false,std::memory_order_relaxed);
            rootVelocities[i].store(0,std::memory_order_relaxed);
            handBackSite[i].store(0,std::memory_order_relaxed);ownedWorlds[i].store(world,std::memory_order_relaxed);
            traceDrives[i].store(0,std::memory_order_relaxed);traceMaps[i].store(0,std::memory_order_relaxed);traceAttacks[i].store(0,std::memory_order_relaxed);
            traceRefused[i].store(0,std::memory_order_relaxed);traceLastDrive[i].store(0,std::memory_order_relaxed);traceMaxGap[i].store(0,std::memory_order_relaxed);
            traceRouteLate[i].store(0,std::memory_order_relaxed);traceRouteEarly[i].store(0,std::memory_order_relaxed);traceMoves[i].store(0,std::memory_order_relaxed);traceMoveMilli[i].store(0,std::memory_order_relaxed);
            traceDeferred[i].store(0,std::memory_order_relaxed);
            // A move kept for the slot's previous owner is never made for this one.
            deferredMoves[i].applied.store(deferredMoves[i].sequence.load(std::memory_order_acquire)&~1u,std::memory_order_relaxed);
            traceNoOutput[i].store(0,std::memory_order_relaxed);traceNoTrack[i].store(0,std::memory_order_relaxed);tracePartial[i].store(0,std::memory_order_relaxed);traceNoMap[i].store(0,std::memory_order_relaxed);
            traceForced[i].store(0,std::memory_order_relaxed);traceSpanSum[i].store(0,std::memory_order_relaxed);traceSpanPeak[i].store(0,std::memory_order_relaxed);
            if(!ownerTraces[i].busy.test_and_set(std::memory_order_acquire)) {
                ownerTraces[i].samples=0;ownerTraces[i].bones.fill({});
                ownerTraces[i].busy.clear(std::memory_order_release);
            }
            if(!ownedManagers[i].compare_exchange_strong(empty,manager,std::memory_order_acq_rel))return false;
            ownedActors[i].store(actor,std::memory_order_release);return true;
        }
        float usableScale(const RE::NiAVObject* root) noexcept {
            const float scale=root?root->world.scale:1.0f;
            return std::isfinite(scale)&&scale>0.1f?scale:1.0f;
        }
        void publishDrivers(std::uintptr_t manager,const std::uintptr_t* graphs,const std::uintptr_t* drivers,std::uint32_t count,const std::array<std::uintptr_t,kTurnBones>& turned,float scale) {
            for(std::size_t i=0;i<ownedManagers.size();++i)if(ownedManagers[i].load(std::memory_order_relaxed)==manager) {
                ownerScales[i].store(scale,std::memory_order_relaxed);
                // The filter over every other owner's nodes and this one's new ones.
                std::array<std::uint64_t,kTurnFilterWords> filter{};
                const auto list=[&](std::uintptr_t node){if(node){const auto bit=turnFilterBit(node);filter[bit>>6]|=std::uint64_t{1}<<(bit&63);}};
                for(std::size_t t=0;t<nodeTurns.size();++t)if(t/kTurnBones!=i)list(nodeTurns[t].node.load(std::memory_order_acquire));
                for(const auto node:turned)list(node);
                for(std::size_t w=0;w<kTurnFilterWords;++w)turnFilter[w].store(filter[w],std::memory_order_release);
                for(std::size_t b=0;b<kTurnChest;++b)turnSteps[i*kTurnChest+b]={};
                for(std::size_t b=0;b<kTurnBones;++b){publishTurn(i,b,Quat{});nodeTurns[i*kTurnBones+b].node.store(turned[b],std::memory_order_release);}
                for(std::uint32_t g=0;g<count;++g){ownedGraphs[i*Runtime::kGraphCapacity+g].store(graphs[g],std::memory_order_release);ownedDrivers[i*Runtime::kGraphCapacity+g].store(drivers[g],std::memory_order_release);}
                return;
            }
        }
        // Per owner: his ragdoll's limb bodies (0: none), published by Update from
        // the validated bone map, so a question about a body touches no engine memory.
        std::array<std::atomic<std::uint32_t>,Runtime::kActorCapacity*kMaxRagdollBones> limbBodies{};
        // Force-limited drive. A body's muscle force is RagdollMuscleForce for
        // a limb of kMuscleReferenceMass, growing with the square root of its
        // mass (a chest is stronger than a hand, less than in proportion), and
        // its torque that force on a lever of kMuscleLever. A body's linear
        // change per step is at most force / mass * dt and its angular change
        // torque * inverse inertia * dt, about its stiffest axis.
        constexpr float kMuscleReferenceMass=4.0f,kMuscleLever=0.05f;
        // The limbs of the owner this thread is driving, as the native call
        // found them. hknp keeps a motion's angular velocity in its own frame.
        struct DrivenBody {std::uint32_t id{},motion{};havok::physics::Vector4 linear{},angular{};float mass{},inverseInertia{};std::uint32_t bone{};};
        thread_local std::array<DrivenBody,kMaxRagdollBones> drivenBodies{};
        thread_local std::uint32_t drivenCount{};
        // Evidence, per report: drives limited, bodies whose velocity the
        // native call changed, bodies cut in linear and angular change, the
        // largest change asked as a multiple of the limit, drives without
        // world access and velocity writes refused.
        std::atomic<std::uint64_t> limitDrives{},limitChanged{},limitLinear{},limitAngular{},limitNoAccess{},limitRefused{};
        std::atomic<float> limitPeak{};
        // Trace (DebugTestbenchTelemetry): what the cut changes are. Each cut by how far it
        // asked past the limit (1-2, 2-5, 5-20, over 20 times), whether it turned the body's
        // motion back (the change against the velocity it had: a drive swinging a body to
        // and fro) or added to it (a muscle too weak for the motion asked), and the worst
        // cut with its ragdoll bone, mass and speeds before and asked (Havok units).
        std::array<std::atomic<std::uint32_t>,4> cutBands{};
        std::atomic<std::uint32_t> cutsAgainst{},cutsAlong{};
        struct WorstCut {std::atomic<float> ratio{},mass{},before{},asked{};std::atomic<std::uint32_t> bone{};std::atomic<bool> angular{};};
        WorstCut worstCut{};
        void traceCut(const DrivenBody& body,const RE::NiPoint3& linear,const RE::NiPoint3& angular,float linearRatio,float angularRatio) noexcept {
            const bool turning=angularRatio>linearRatio;const float ratio=(std::max)(linearRatio,angularRatio);
            cutBands[ratio<2.0f?0:ratio<5.0f?1:ratio<20.0f?2:3].fetch_add(1,std::memory_order_relaxed);
            const auto& v=turning?body.angular:body.linear;const auto& d=turning?angular:linear;
            const float speed=std::sqrt(v.x*v.x+v.y*v.y+v.z*v.z),asked=std::sqrt(d.x*d.x+d.y*d.y+d.z*d.z);
            (v.x*d.x+v.y*d.y+v.z*d.z<-0.5f*speed*asked?cutsAgainst:cutsAlong).fetch_add(1,std::memory_order_relaxed);
            if(ratio<=worstCut.ratio.load(std::memory_order_relaxed))return;
            worstCut.ratio.store(ratio,std::memory_order_relaxed);worstCut.mass.store(body.mass,std::memory_order_relaxed);
            worstCut.before.store(speed,std::memory_order_relaxed);worstCut.asked.store(asked,std::memory_order_relaxed);
            worstCut.bone.store(body.bone,std::memory_order_relaxed);worstCut.angular.store(turning,std::memory_order_relaxed);
        }
        // Outside the Quick Test Cell the drive runs in the graph physics step listener
        // (1416A3EE0, before the step itself, so the thread's in-step flag is clear), whose
        // thread holds the world's write lock (hknpWorld +0x6D8, the owner's thread id first;
        // measured on every drive in Diamond City). That lock is re-entrant for its owner
        // (141B93330), so the grip hold takes it again and never waits. The force limit still
        // runs only inside the step: run everywhere, it left hands 65-83 cm (90th
        // percentile) behind their animation in a fight and could not stop bodies the solver
        // or a shot set spinning at up to 221 rad/s.
        constexpr std::uintptr_t kWorldWriteLockOwner=0x6D8;
        bool driveOwnsWorld(const RPS::Runtime::RuntimeModule& module,void* world) noexcept {
            return havok::physics::currentThreadInsidePhysicsStep(module)||read<std::uint32_t>(reinterpret_cast<std::uintptr_t>(world)+kWorldWriteLockOwner)==GetCurrentThreadId();
        }
        bool captureDrive(std::size_t owner) noexcept {
            drivenCount=0;
            const auto* module=gravityModule.load(std::memory_order_acquire);auto* world=gravityWorld.load(std::memory_order_acquire);
            if(!module||!world||!havok::physics::currentThreadInsidePhysicsStep(*module)){limitNoAccess.fetch_add(1,std::memory_order_relaxed);return false;}
            for(std::uint32_t bone=0;bone<kMaxRagdollBones;++bone) {
                const auto id=limbBodies[owner*kMaxRagdollBones+bone].load(std::memory_order_relaxed);
                if(!id)continue;
                const auto state=havok::physics::snapshotBodyDuringSafeEpoch(world,havok::physics::BodyId{id});
                // hknp body flags: 2 dynamic, 4 keyframed.
                if(!state.valid||!state.motion.valid||(state.body.flags&6)!=2)continue;
                const float inverseMass=havok::unpackHalf(state.motion.packedInverseInertia[3]);
                const float inverseInertia=(std::min)({havok::unpackHalf(state.motion.packedInverseInertia[0]),havok::unpackHalf(state.motion.packedInverseInertia[1]),
                    havok::unpackHalf(state.motion.packedInverseInertia[2])});
                if(!std::isfinite(inverseMass)||inverseMass<=0.0f||!std::isfinite(inverseInertia)||inverseInertia<=0.0f||
                    !state.motion.linearVelocity.finite()||!state.motion.angularVelocity.finite())continue;
                drivenBodies[drivenCount++]={id,state.body.motionIndex,state.motion.linearVelocity,state.motion.angularVelocity,1.0f/inverseMass,inverseInertia,bone};
            }
            return drivenCount>0;
        }
        void limitDrive(float deltaSeconds) noexcept {
            const auto* module=gravityModule.load(std::memory_order_acquire);auto* world=gravityWorld.load(std::memory_order_acquire);
            const float force=Configuration::instance().tuning(config::Number::MuscleForce);
            const float step=std::clamp(deltaSeconds,1.0f/240.0f,0.05f);
            if(!module||!world||!std::isfinite(force)||force<=0.0f)return;
            if(!havok::physics::currentThreadInsidePhysicsStep(*module)){limitNoAccess.fetch_add(1,std::memory_order_relaxed);return;}
            const havok::physics::WorldWriteGuard guard(*module,world);
            if(!guard.active()){limitNoAccess.fetch_add(1,std::memory_order_relaxed);return;}
            const havok::physics::Api bodies{*module,world};
            limitDrives.fetch_add(1,std::memory_order_relaxed);
            float peak=0.0f;
            for(std::uint32_t i=0;i<drivenCount;++i) {
                const auto& before=drivenBodies[i];
                const auto state=havok::physics::snapshotBodyDuringSafeEpoch(world,havok::physics::BodyId{before.id});
                if(!state.valid||!state.motion.valid||state.body.motionIndex!=before.motion)continue;
                const auto& now=state.motion;
                if(!now.linearVelocity.finite()||!now.angularVelocity.finite())continue;
                const RE::NiPoint3 linear{now.linearVelocity.x-before.linear.x,now.linearVelocity.y-before.linear.y,now.linearVelocity.z-before.linear.z};
                const RE::NiPoint3 angular{now.angularVelocity.x-before.angular.x,now.angularVelocity.y-before.angular.y,now.angularVelocity.z-before.angular.z};
                const float linearChange=std::sqrt(linear.x*linear.x+linear.y*linear.y+linear.z*linear.z);
                const float angularChange=std::sqrt(angular.x*angular.x+angular.y*angular.y+angular.z*angular.z);
                if(linearChange<1.0e-5f&&angularChange<1.0e-5f)continue;
                limitChanged.fetch_add(1,std::memory_order_relaxed);
                const float muscle=force*std::sqrt(before.mass/kMuscleReferenceMass);
                const float mostLinear=muscle/before.mass*step,mostAngular=muscle*kMuscleLever*before.inverseInertia*step;
                peak=(std::max)({peak,linearChange/mostLinear,angularChange/mostAngular});
                const float keepLinear=linearChange>mostLinear?mostLinear/linearChange:1.0f,keepAngular=angularChange>mostAngular?mostAngular/angularChange:1.0f;
                if(keepLinear>=1.0f&&keepAngular>=1.0f)continue;
                if(tracing.load(std::memory_order_relaxed))traceCut(before,linear,angular,linearChange/mostLinear,angularChange/mostAngular);
                // The setter takes the angular velocity in the world's frame.
                const float qx=now.orientation.x,qy=now.orientation.y,qz=now.orientation.z,qw=now.orientation.w;
                if(const float norm=qx*qx+qy*qy+qz*qz+qw*qw;!std::isfinite(norm)||std::abs(norm-1.0f)>0.01f)continue;
                const RE::NiPoint3 local{before.angular.x+angular.x*keepAngular,before.angular.y+angular.y*keepAngular,before.angular.z+angular.z*keepAngular};
                // v + 2 q x (q x v + w v): the vector turned by the unit quaternion.
                const RE::NiPoint3 inner{qy*local.z-qz*local.y+qw*local.x,qz*local.x-qx*local.z+qw*local.y,qx*local.y-qy*local.x+qw*local.z};
                const havok::physics::Vector4 turned{local.x+2.0f*(qy*inner.z-qz*inner.y),local.y+2.0f*(qz*inner.x-qx*inner.z),local.z+2.0f*(qx*inner.y-qy*inner.x),0.0f};
                const havok::physics::Vector4 moved{before.linear.x+linear.x*keepLinear,before.linear.y+linear.y*keepLinear,before.linear.z+linear.z*keepLinear,0.0f};
                if(!bodies.setVelocityDeferred(guard,havok::physics::BodyId{before.id},moved,turned)){limitRefused.fetch_add(1,std::memory_order_relaxed);continue;}
                if(keepLinear<1.0f)limitLinear.fetch_add(1,std::memory_order_relaxed);
                if(keepAngular<1.0f)limitAngular.fetch_add(1,std::memory_order_relaxed);
            }
            if(peak>limitPeak.load(std::memory_order_relaxed))limitPeak.store(peak,std::memory_order_relaxed);
        }
        void holdGrip(std::size_t owner,float deltaSeconds) noexcept {
            auto& hold=gripHolds[owner];
            const auto sequence=hold.sequence.load(std::memory_order_acquire);
            if(sequence==hold.consumed.load(std::memory_order_relaxed))return;
            hold.consumed.store(sequence,std::memory_order_relaxed);
            const auto bone=hold.ragdollBone.load(std::memory_order_relaxed);
            const auto* module=gravityModule.load(std::memory_order_acquire);auto* world=gravityWorld.load(std::memory_order_acquire);
            if(bone<0||bone>=static_cast<std::int16_t>(kMaxRagdollBones)||!module||!world||!driveOwnsWorld(*module,world))return;
            const auto id=limbBodies[owner*kMaxRagdollBones+static_cast<std::size_t>(bone)].load(std::memory_order_relaxed);
            if(!id)return;
            const auto xy=hold.xy.load(std::memory_order_relaxed);
            const float step=std::clamp(deltaSeconds,1.0f/240.0f,0.05f);
            RE::NiPoint3 change{bitsFloat(static_cast<std::uint32_t>(xy)),bitsFloat(static_cast<std::uint32_t>(xy>>32)),bitsFloat(hold.z.load(std::memory_order_relaxed))};
            change*=kGripShare/step;
            if(const float speed=change.Length();!std::isfinite(speed))return;else if(speed>kGripMaxSpeed)change*=kGripMaxSpeed/speed;
            const havok::physics::WorldWriteGuard guard(*module,world);
            if(!guard.active())return;
            const auto state=havok::physics::snapshotBodyDuringSafeEpoch(world,havok::physics::BodyId{id});
            if(!state.valid||!state.motion.valid||(state.body.flags&6)!=2)return;
            const auto& now=state.motion;
            const float qx=now.orientation.x,qy=now.orientation.y,qz=now.orientation.z,qw=now.orientation.w;
            if(const float norm=qx*qx+qy*qy+qz*qz+qw*qw;!now.linearVelocity.finite()||!now.angularVelocity.finite()||!std::isfinite(norm)||std::abs(norm-1.0f)>0.01f)return;
            // The setter takes the angular velocity in the world's frame; hknp keeps it in the motion's.
            const RE::NiPoint3 local{now.angularVelocity.x,now.angularVelocity.y,now.angularVelocity.z};
            const RE::NiPoint3 inner{qy*local.z-qz*local.y+qw*local.x,qz*local.x-qx*local.z+qw*local.y,qx*local.y-qy*local.x+qw*local.z};
            const havok::physics::Vector4 turned{local.x+2.0f*(qy*inner.z-qz*inner.y),local.y+2.0f*(qz*inner.x-qx*inner.z),local.z+2.0f*(qx*inner.y-qy*inner.x),0.0f};
            const havok::physics::Vector4 moved{now.linearVelocity.x+change.x,now.linearVelocity.y+change.y,now.linearVelocity.z+change.z,0.0f};
            (void)havok::physics::Api{*module,world}.setVelocityDeferred(guard,havok::physics::BodyId{id},moved,turned);
        }
        // True for the one caller that retired the owner; a native caller
        // records its call site for Update's release report.
        bool claimOwner(std::uintptr_t manager,std::uint32_t site=0,std::size_t* claimed=nullptr) {
            for(std::size_t i=0;manager&&i<ownedManagers.size();++i) {
                auto expected=manager;
                if(!ownedManagers[i].compare_exchange_strong(expected,0,std::memory_order_acq_rel))continue;
                if(claimed)*claimed=i;
                handBackSite[i].store(site,std::memory_order_relaxed);
                ownedActors[i].store(0,std::memory_order_release);
                limp[i].store(false,std::memory_order_relaxed);clearInputs(i);
                for(std::uint32_t b=0;b<kMaxRagdollBones;++b)limbBodies[i*kMaxRagdollBones+b].store(0,std::memory_order_relaxed);
                for(std::size_t b=0;b<kTurnBones;++b)nodeTurns[i*kTurnBones+b].node.store(0,std::memory_order_release);
                for(std::size_t g=0;g<Runtime::kGraphCapacity;++g){ownedDrivers[i*Runtime::kGraphCapacity+g].store(0,std::memory_order_release);ownedGraphs[i*Runtime::kGraphCapacity+g].store(0,std::memory_order_release);}
                return true;
            }
            return false;
        }
        bool published(std::uintptr_t manager) {
            for(const auto& slot:ownedManagers)if(manager&&slot.load(std::memory_order_acquire)==manager)return true;
            return false;
        }
        std::atomic<std::uint32_t> handedBack{};
        // Per owner: the hand-back left removal to the engine, which had already taken the ragdoll out.
        std::array<std::atomic<bool>,Runtime::kActorCapacity> skippedRemovals{};
        // The hooked call that called us: its call instruction is the 5 bytes
        // before the return address.
        std::uint32_t callSite(const void* returnAddress) {
            return static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(returnAddress)-5-REL::Module::get().base());
        }
        // Retire the owner and remove SCISSORS' ragdoll while the graph still
        // has its world (the native call has not changed anything yet).
        void handBack(void* manager,std::uint32_t site) {
            std::size_t owner=0;
            if(claimOwner(reinterpret_cast<std::uintptr_t>(manager),site,&owner)) {
                restoreWeight(owner);
                // Every joint already gone from the world: the engine took the ragdoll out
                // first (a load tears the world down before it clears the graphs' world), and
                // removing it again would hand the world bodies and constraints it no longer has.
                const auto joints=restoreJoints(owner);
                bool removed=false;
                if(joints.saved&&joints.gone==joints.saved)skippedRemovals[owner].store(true,std::memory_order_relaxed);
                else (void)removeRagdoll(manager,&removed);
                handedBack.fetch_add(1,std::memory_order_relaxed);
            }
        }
        // The engine's own add on an owned manager (its thread, before it
        // touches the ragdoll): the native add starts from the state it expects.
        SiteCallees<std::size(kNativeAddCalls)> addSites{};
        SiteCallees<std::size(kNativeSetWorldCalls)> setWorldSites{};
        SiteCallees<std::size(kNativeResetCalls)> resetSites{};
        std::uint64_t nativeAddRagdoll(void* manager,void* args) noexcept {
            handBack(manager,callSite(_ReturnAddress()));
            return addSites.at(_ReturnAddress(),addRagdoll)(manager,args);
        }
        GraphManagerCall resetDrivers{};
        // The engine's own driver reset on an owned manager: SCISSORS' ragdoll
        // goes first, so the reset only ever meets a ragdoll out of the world.
        std::uint64_t nativeResetDrivers(void* manager,void* args) noexcept {
            handBack(manager,callSite(_ReturnAddress()));
            return resetSites.at(_ReturnAddress(),resetDrivers)(manager,args);
        }
        // The engine's own set-world on an owned manager: setting the world
        // the graphs already hold only makes it the engine's; any other world,
        // null included, hands the actor back before the graphs lose theirs.
        std::uint64_t nativeSetWorld(void* manager,void* args) noexcept {
            const auto key=reinterpret_cast<std::uintptr_t>(manager);
            const auto world=args?reinterpret_cast<std::uintptr_t>(static_cast<const SetWorldArgs*>(args)->world):0;
            for(std::size_t i=0;key&&i<ownedManagers.size();++i) {
                if(ownedManagers[i].load(std::memory_order_acquire)!=key)continue;
                if(world&&world==ownedWorlds[i].load(std::memory_order_relaxed))engineWorld[i].store(true,std::memory_order_relaxed);
                else handBack(manager,callSite(_ReturnAddress()));
                break;
            }
            return setWorldSites.at(_ReturnAddress(),setWorld)(manager,args);
        }
        // Where the actor's skeleton stands relative to him: the first node with a
        // collision object breadth-first from his 3D (the ragdoll's root bone, above any
        // weapon), minus his position. Zero when there is none to measure.
        RE::NiPoint3 skeletonOffset(const RE::Actor* actor) {
            auto* root=actor?actor->Get3D():nullptr;if(!root)return {};
            std::array<RE::NiAVObject*,512> nodes{};nodes[0]=root;std::size_t count=1;
            for(std::size_t cursor=0;cursor<count;++cursor) {
                auto* node=nodes[cursor];
                if(node->collisionObject.get())return node->world.translate-actor->GetPosition();
                if(auto* branch=node->IsNode()) {
                    const auto& children=branch->GetRuntimeData().children;
                    for(std::size_t c=0;c<children.size()&&count<nodes.size();++c)
                        if(auto* child=children[static_cast<std::uint16_t>(c)].get();child&&!decals::isDecalNode(child))nodes[count++]=child;
                }
            }
            return {};
        }
        // The turned bones' nodes of the actor's 3D, found by name with a bounded
        // breadth-first walk (decal nodes skipped).
        std::array<std::uintptr_t,kTurnBones> turnNodesOf(RE::NiAVObject* root) {
            std::array<std::uintptr_t,kTurnBones> turned{};if(!root)return turned;
            std::array<RE::NiAVObject*,512> nodes{};nodes[0]=root;std::size_t count=1;
            for(std::size_t cursor=0;cursor<count;++cursor) {
                auto* node=nodes[cursor];
                if(const auto* name=node->name.c_str())for(std::size_t b=0;b<kTurnBones;++b)if(!turned[b]&&_stricmp(name,kTurnBoneNames[b])==0)turned[b]=reinterpret_cast<std::uintptr_t>(node);
                if(auto* branch=node->IsNode()) {
                    const auto& children=branch->GetRuntimeData().children;
                    for(std::size_t i=0;i<children.size()&&count<nodes.size();++i)
                        if(auto* child=children[static_cast<std::uint16_t>(i)].get();child&&!decals::isDecalNode(child))nodes[count++]=child;
                }
            }
            return turned;
        }
        float distanceSquared(const RE::NiPoint3& a,const rock::api::Point3& b) {const float x=a.x-b.x,y=a.y-b.y,z=a.z-b.z;return x*x+y*y+z*z;}
        // A call to `target`, or one another plugin redirected (its detour then
        // stands where the native call was; hooks call through it).
        bool callTargets(std::uintptr_t base,std::uintptr_t site,std::uintptr_t target) {
            return static_cast<bool>(RPS::Runtime::HookChain::resolveCall(base+site,base+target));
        }
        template<std::size_t N> void fillSites(SiteCallees<N>& table,std::uintptr_t base,const std::uintptr_t (&sites)[N],std::uintptr_t target) {
            for(std::size_t i=0;i<N;++i){table.sites[i]=base+sites[i];table.callees[i]=hook_sites::callee(base+sites[i],base+target,"Active ragdoll");}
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

    namespace {
        // Evidence, once per skeleton while tracing: which bones the two skeleton
        // mappers carry each way (a body driven by a bone that does not come back,
        // or the reverse, shows here) and how far each mapping is from carrying one
        // skeleton's reference pose onto the other's (a mapping that misses its own
        // reference pose moves the bone even when the bodies are exactly on target).
        void reportMappers(std::uintptr_t driver) {
            // Every rig's mapper reported this session (Update thread). One remembered value
            // re-reported on each alternation between two rigs, several KB a time,
            // and rotated whole minutes of the log away; a full table stops reporting.
            static std::array<std::uintptr_t,32> reported{};
            const auto character=driver?read<std::uintptr_t>(driver+kDriverCharacter):0;const auto setup=character?read<std::uintptr_t>(character+kCharacterSetup):0;
            const auto animation=setup?read<std::uintptr_t>(setup+kSetupSkeleton):0;
            const auto toAnimation=setup?read<std::uintptr_t>(setup+kSetupRagdollToAnim):0;
            if(!animation||!toAnimation)return;
            // By mapper: rigs sharing one animation skeleton differ in their ragdoll bones.
            auto* freeEntry=static_cast<std::uintptr_t*>(nullptr);
            for(auto& entry:reported) {
                if(entry==toAnimation)return;
                if(!entry&&!freeEntry)freeEntry=&entry;
            }
            if(!freeEntry)return;
            *freeEntry=toAnimation;
            const auto toRagdoll=read<std::uintptr_t>(setup+kSetupAnimToRagdoll);
            const auto ragdoll=toRagdoll?read<std::uintptr_t>(toRagdoll+kMapperB):0;
            if(!toAnimation||!ragdoll||read<std::uintptr_t>(toRagdoll+kMapperA)!=animation||read<std::uintptr_t>(toAnimation+kMapperA)!=ragdoll||read<std::uintptr_t>(toAnimation+kMapperB)!=animation) {
                spdlog::warn("Ragdoll mappers: the setup's mappers do not join its skeletons");return;
            }
            const auto animationCount=read<std::int32_t>(animation+kSkeletonBoneCount),ragdollCount=read<std::int32_t>(ragdoll+kSkeletonBoneCount);
            const auto names=read<std::uintptr_t>(animation+kSkeletonBones);
            const auto animationRest=read<std::uintptr_t>(animation+kSkeletonReferencePose),ragdollRest=read<std::uintptr_t>(ragdoll+kSkeletonReferencePose);
            const auto animationParents=read<std::uintptr_t>(animation+kSkeletonParents),ragdollParents=read<std::uintptr_t>(ragdoll+kSkeletonParents);
            const auto simpleBack=read<std::int32_t>(toAnimation+kMapperSimpleCount),simpleOut=read<std::int32_t>(toRagdoll+kMapperSimpleCount);
            spdlog::info("Ragdoll mappers: animation bones={} ragdoll bones={}; ragdoll to animation simple={} chains={} unmapped={}; animation to ragdoll simple={} chains={} unmapped={}",animationCount,ragdollCount,
                simpleBack,read<std::int32_t>(toAnimation+kMapperChainCount),read<std::int32_t>(toAnimation+kMapperUnmappedCount),simpleOut,read<std::int32_t>(toRagdoll+kMapperChainCount),read<std::int32_t>(toRagdoll+kMapperUnmappedCount));
            if(!names||!animationRest||!ragdollRest||!animationParents||!ragdollParents||animationCount<=0||ragdollCount<=0||animationCount>static_cast<std::int32_t>(kMaxPoseBones)||ragdollCount>static_cast<std::int32_t>(kMaxPoseBones)||
                simpleBack<0||simpleBack>animationCount||simpleOut<0||simpleOut>animationCount){spdlog::warn("Ragdoll mappers: implausible counts");return;}
            const auto* animationPose=reinterpret_cast<const std::byte*>(animationRest);const auto* ragdollPose=reinterpret_cast<const std::byte*>(ragdollRest);
            // One line per direction: bone <- body (or body <- bone), reference error.
            const auto line=[&](std::uintptr_t mapper,std::int32_t count,bool back,std::array<std::int16_t,kMaxPoseBones>& partner) {
                std::string text;
                const auto table=read<std::uintptr_t>(mapper+kMapperSimple);
                for(std::int32_t i=0;i<count&&table;++i) {
                    const auto entry=table+static_cast<std::uintptr_t>(i)*kMappingBytes;
                    const auto a=read<std::int16_t>(entry),b=read<std::int16_t>(entry+2);
                    const auto bone=back?b:a,body=back?a:b;
                    if(bone<0||bone>=animationCount||body<0||body>=ragdollCount){spdlog::warn("Ragdoll mappers: implausible mapping {} ({} {})",i,a,b);return;}
                    partner[static_cast<std::size_t>(bone)]=body;
                    pose_math::Transform fromA{},toB{};
                    const bool have=back?modelAt(ragdollPose,ragdollParents,ragdollCount,a,fromA)&&modelAt(animationPose,animationParents,animationCount,b,toB):
                        modelAt(animationPose,animationParents,animationCount,a,fromA)&&modelAt(ragdollPose,ragdollParents,ragdollCount,b,toB);
                    const auto reached=pose_math::compose(fromA,localAt(reinterpret_cast<const std::byte*>(entry+kMappingTransform),0));
                    const auto* name=boneName(names,bone);
                    text+=fmt::format(" {}:{}",name?name:"?",body);
                    if(have)text+=fmt::format("({:.1f}cm/{:.0f}deg)",pose_math::length(reached.t-toB.t)*kCentimetresPerGame,angleDegrees(reached.q,toB.q));
                }
                spdlog::info("Ragdoll mapper {}:{}",back?"ragdoll to animation":"animation to ragdoll",text);
            };
            std::array<std::int16_t,kMaxPoseBones> backBody{},outBody{};backBody.fill(-1);outBody.fill(-1);
            line(toAnimation,simpleBack,true,backBody);line(toRagdoll,simpleOut,false,outBody);
            std::string oneWay;
            for(std::int32_t bone=0;bone<animationCount;++bone) {
                const auto back=backBody[static_cast<std::size_t>(bone)],out=outBody[static_cast<std::size_t>(bone)];
                if(back==out)continue;
                const auto* name=boneName(names,bone);
                oneWay+=fmt::format(" {}(back {},out {})",name?name:"?",back,out);
            }
            spdlog::info("Ragdoll mappers: bones that differ between the directions:{}",oneWay.empty()?" none":oneWay);
        }
    }

    bool ragdollSkeleton(const void* actor,RagdollSkeleton& out) noexcept;
    namespace {
        // Evidence while tracing: the joints between an owner's bodies, from the
        // world's constraint table (hknpEaseConstraintsAction's constructor 1419083C0
        // walks it the same way). hkpRagdollConstraintData (constructor 1419B1D50):
        // pivots +0x60 and +0xA0 in each body's space, joint axes as columns from
        // +0x30 and +0x70, twist limit +0x130 (axes +0x133, range +0x138), cone limit
        // +0x150 (axes +0x153, maximum +0x15C), plane limit +0x170 (range +0x178).
        constexpr std::uintptr_t kRagdollConstraintIds=0x30;
        RE::NiPoint3 onBody(const RE::NiTransform& world,const RE::NiPoint3& v) {
            const auto& e=world.rotate.entry;
            return {v.x*e[0][0]+v.y*e[1][0]+v.z*e[2][0],v.x*e[0][1]+v.y*e[1][1]+v.z*e[2][1],v.x*e[0][2]+v.y*e[1][2]+v.z*e[2][2]};
        }
        RE::NiPoint3 readVector(std::uintptr_t at){return {read<float>(at),read<float>(at+4),read<float>(at+8)};}
        float dot(const RE::NiPoint3& a,const RE::NiPoint3& b){return a.x*b.x+a.y*b.y+a.z*b.z;}
        // Limits an owner's joints may open to, in degrees, per animation bone on the
        // joint's child side; a limit already wider stays. Enough for what animations
        // ask of a body, and still short of folding the wrong way under a hit.
        struct JointRoom {const char* bone;float cone,planesMin,planesMax,twist;};
        constexpr JointRoom kJointRooms[]{
            {"LLeg_Thigh",110.0f,-70.0f,70.0f,60.0f},{"RLeg_Thigh",110.0f,-70.0f,70.0f,60.0f},
            {"Spine1",35.0f,-40.0f,40.0f,35.0f},{"Spine2",35.0f,-40.0f,40.0f,35.0f},{"Chest",35.0f,-40.0f,40.0f,35.0f},
            {"Neck",40.0f,-60.0f,60.0f,40.0f},{"Head",45.0f,-60.0f,60.0f,60.0f},
            {"LArm_UpperArm",150.0f,-85.0f,85.0f,120.0f},{"RArm_UpperArm",150.0f,-85.0f,85.0f,120.0f}};
        struct HingeRoom {const char* bone;float minimum,maximum;};
        constexpr HingeRoom kHingeRooms[]{
            {"LLeg_Calf",-150.0f,15.0f},{"RLeg_Calf",-150.0f,15.0f},{"LLeg_Foot",-60.0f,60.0f},{"RLeg_Foot",-60.0f,60.0f},
            {"LArm_ForeArm1",-90.0f,160.0f},{"RArm_ForeArm1",-90.0f,160.0f},{"LArm_Hand",-90.0f,90.0f},{"RArm_Hand",-90.0f,90.0f}};
        constexpr float kRadiansPerDegree=0.017453293f;
        constexpr float kPivotRestGapCm=1.5f;
        std::int16_t boneOfBody(const RagdollSkeleton& skeleton,std::uint32_t body) noexcept {
            for(std::uint32_t bone=0;bone<skeleton.count;++bone)if(skeleton.bodies[bone]==body)return static_cast<std::int16_t>(bone);
            return -1;
        }
        // The animation bone name of a ragdoll body, through the ragdoll-to-animation mappings.
        const char* jointBoneName(const RagdollSkeleton& skeleton,std::uintptr_t mapper,std::uintptr_t animation,std::uint32_t body) noexcept {
            const auto names=read<std::uintptr_t>(animation+kSkeletonBones),table=read<std::uintptr_t>(mapper+kMapperSimple);const auto mappings=read<std::int32_t>(mapper+kMapperSimpleCount);
            for(std::uint32_t bone=0;bone<skeleton.count;++bone) {
                if(skeleton.bodies[bone]!=body)continue;
                for(std::int32_t i=0;table&&i<mappings;++i) {
                    const auto entry=table+static_cast<std::uintptr_t>(i)*kMappingBytes;
                    if(read<std::int16_t>(entry)==static_cast<std::int16_t>(bone))if(const auto* name=boneName(names,read<std::int16_t>(entry+2)))return name;
                }
            }
            return nullptr;
        }
        // Update thread, once per owner: false until the ragdoll's joints can be read.
        bool widenJoints(const void* actor,std::uintptr_t driver,std::uintptr_t world,float toGame,std::size_t owner) noexcept {
            RagdollSkeleton skeleton{};
            if(!ragdollSkeleton(actor,skeleton)||!world)return false;
            const auto face=read<std::uintptr_t>(driver+kDriverInterface);const auto ragdoll=face?read<std::uintptr_t>(face+kInterfaceRagdoll):0;
            const auto character=read<std::uintptr_t>(driver+kDriverCharacter);const auto setup=character?read<std::uintptr_t>(character+kCharacterSetup):0;
            const auto mapper=setup?read<std::uintptr_t>(setup+kSetupRagdollToAnim):0;const auto animation=setup?read<std::uintptr_t>(setup+kSetupSkeleton):0;
            if(!ragdoll||!mapper||!animation)return false;
            const auto ids=read<std::uintptr_t>(ragdoll+kRagdollConstraintIds);const auto count=read<std::int32_t>(ragdoll+kRagdollConstraintIds+kArraySize);
            const auto entries=read<std::uintptr_t>(world+kWorldConstraintEntries);const auto capacity=read<std::uint32_t>(world+kWorldConstraintCapacity)&0x3FFFFFFF;
            if(!ids||!entries||count<=0||count>static_cast<std::int32_t>(kMaxRagdollBones))return false;
            const auto base=REL::Module::get().base();
            jointWorld.store(world,std::memory_order_release);
            std::uint32_t saved=0,follows=0;float worstRestGap=0.0f;
            const auto restSkeleton=read<std::uintptr_t>(ragdoll+kRagdollSkeleton);
            const auto restAddress=restSkeleton?read<std::uintptr_t>(restSkeleton+kSkeletonReferencePose):0;
            const auto* rest=reinterpret_cast<const std::byte*>(restAddress);
            const auto restParents=restSkeleton?read<std::uintptr_t>(restSkeleton+kSkeletonParents):0;
            const auto restCount=restSkeleton?read<std::int32_t>(restSkeleton+kSkeletonBoneCount):0;
            // The pivot follows the pose only if bodies sit on their bones: the two pivots
            // must meet at the skeleton's rest pose. One that does not keeps the engine's pivot.
            const auto prepareFollow=[&](SavedJoint& slot,std::uintptr_t entry,std::uintptr_t data) {
                slot.bodyA=read<std::uint32_t>(entry);slot.bodyB=read<std::uint32_t>(entry+4);
                const auto childBone=boneOfBody(skeleton,slot.bodyA),parentBone=boneOfBody(skeleton,slot.bodyB);
                slot.child=childBone;slot.parent=parentBone;slot.follows=false;
                std::memcpy(&slot.pivot,reinterpret_cast<const void*>(data+kJointPivotParent),sizeof(slot.pivot));
                pose_math::Transform childRest{},parentRest{};
                if(childBone<0||parentBone<0||!(toGame>0.0f)||!rest||!restParents||!modelAt(rest,restParents,restCount,childBone,childRest)||!modelAt(rest,restParents,restCount,parentBone,parentRest))return;
                pose_math::Vec childPivot{};std::memcpy(&childPivot,reinterpret_cast<const void*>(data+kJointPivotChild),sizeof(childPivot));
                const auto atChild=childRest.t+pose_math::rotate(childRest.q,childPivot*toGame),atParent=parentRest.t+pose_math::rotate(parentRest.q,slot.pivot*toGame);
                const float gap=pose_math::length(atChild-atParent)*kCentimetresPerGame;
                worstRestGap=(std::max)(worstRestGap,gap);
                slot.follows=gap<kPivotRestGapCm;follows+=slot.follows?1:0;
            };
            for(std::int32_t c=0;c<count;++c) {
                const auto id=read<std::uint32_t>(ids+static_cast<std::uintptr_t>(c)*4);
                if(id>=capacity)continue;
                const auto entry=entries+static_cast<std::uintptr_t>(id)*kConstraintEntryBytes;
                const auto data=read<std::uintptr_t>(entry+8);
                const auto* bone=data?jointBoneName(skeleton,mapper,animation,read<std::uint32_t>(entry)):nullptr;
                if(!bone)continue;
                const auto vtable=read<std::uintptr_t>(data)-base;
                auto& slot=savedJoints[owner*kMaxRagdollBones+saved];
                // Every joint is saved and its pivot follows the pose, whatever the skeleton:
                // a creature's root scale differs too (a mongrel's 0.83), and with fixed pivots
                // the scaled aim was out of reach and his legs and head hung 15-20 cm off it.
                // Only the human bones in the room tables get wider limits.
                if(vtable==kRagdollJointVtable) {
                    const auto room=std::find_if(std::begin(kJointRooms),std::end(kJointRooms),[bone](const JointRoom& r){return std::strcmp(r.bone,bone)==0;});
                    slot.hinge=false;slot.id=id;slot.opens=room==std::end(kJointRooms);
                    slot.limits={read<float>(data+kJointCone),read<float>(data+kJointPlanes),read<float>(data+kJointPlanes+4),read<float>(data+kJointTwist),read<float>(data+kJointTwist+4)};
                    prepareFollow(slot,entry,data);
                    slot.data.store(data,std::memory_order_release);++saved;
                    if(room!=std::end(kJointRooms)) {
                        writeFloat(data+kJointCone,(std::max)(slot.limits[0],room->cone*kRadiansPerDegree));
                        writeFloat(data+kJointPlanes,(std::min)(slot.limits[1],room->planesMin*kRadiansPerDegree));writeFloat(data+kJointPlanes+4,(std::max)(slot.limits[2],room->planesMax*kRadiansPerDegree));
                        writeFloat(data+kJointTwist,(std::min)(slot.limits[3],-room->twist*kRadiansPerDegree));writeFloat(data+kJointTwist+4,(std::max)(slot.limits[4],room->twist*kRadiansPerDegree));
                    }
                } else if(vtable==kHingeJointVtable) {
                    const auto room=std::find_if(std::begin(kHingeRooms),std::end(kHingeRooms),[bone](const HingeRoom& r){return std::strcmp(r.bone,bone)==0;});
                    slot.hinge=true;slot.id=id;slot.opens=room==std::end(kHingeRooms);
                    slot.limits={read<float>(data+kHingeRange),read<float>(data+kHingeRange+4)};
                    prepareFollow(slot,entry,data);
                    slot.data.store(data,std::memory_order_release);++saved;
                    if(room!=std::end(kHingeRooms)){writeFloat(data+kHingeRange,(std::min)(slot.limits[0],room->minimum*kRadiansPerDegree));writeFloat(data+kHingeRange+4,(std::max)(slot.limits[1],room->maximum*kRadiansPerDegree));}
                }
                if(saved>=kMaxRagdollBones)break;
            }
            // A native add that took him meanwhile restored what it saw.
            if(!owns(actor))restoreJoints(owner);
            spdlog::info("Active ragdoll joints widened: owner={} joints={} pivots following the pose={} worst pivot gap at rest={:.2f}cm",owner,saved,follows,worstRestGap);
            return true;
        }
        void reportJoints(Services& api,const ni::Frame& frame,const void* actor,std::uintptr_t driver,std::uint32_t form) {
            static std::array<std::uintptr_t,Runtime::kActorCapacity*4> described{}; // Update thread
            RagdollSkeleton skeleton{};
            if(!ragdollSkeleton(actor,skeleton)||!frame.world)return;
            const auto face=read<std::uintptr_t>(driver+kDriverInterface);const auto ragdoll=face?read<std::uintptr_t>(face+kInterfaceRagdoll):0;
            const auto character=read<std::uintptr_t>(driver+kDriverCharacter);const auto setup=character?read<std::uintptr_t>(character+kCharacterSetup):0;
            const auto mapper=setup?read<std::uintptr_t>(setup+kSetupRagdollToAnim):0;const auto animation=setup?read<std::uintptr_t>(setup+kSetupSkeleton):0;
            if(!ragdoll||!mapper||!animation)return;
            const auto ids=read<std::uintptr_t>(ragdoll+kRagdollConstraintIds);const auto count=read<std::int32_t>(ragdoll+kRagdollConstraintIds+kArraySize);
            const auto entries=read<std::uintptr_t>(frame.world+kWorldConstraintEntries);const auto capacity=read<std::uint32_t>(frame.world+kWorldConstraintCapacity)&0x3FFFFFFF;
            if(!ids||!entries||count<=0||count>64)return;
            const auto names=read<std::uintptr_t>(animation+kSkeletonBones),table=read<std::uintptr_t>(mapper+kMapperSimple);const auto mappings=read<std::int32_t>(mapper+kMapperSimpleCount);
            const auto nameOf=[&](std::uint32_t body)->const char* {
                for(std::uint32_t bone=0;bone<skeleton.count;++bone) {
                    if(skeleton.bodies[bone]!=body)continue;
                    for(std::int32_t i=0;table&&i<mappings;++i) {
                        const auto entry=table+static_cast<std::uintptr_t>(i)*kMappingBytes;
                        if(read<std::int16_t>(entry)==static_cast<std::int16_t>(bone))if(const auto* name=boneName(names,read<std::int16_t>(entry+2)))return name;
                    }
                }
                return "?";
            };
            // Round robin: a filled table (drivers change on every re-acquire) once described
            // every driver on every report, each joint-limit line a few KB.
            static std::size_t nextDescribed{};
            bool describe=true;
            for(auto& seen:described)if(seen==driver)describe=false;
            if(describe)described[nextDescribed++%described.size()]=driver;
            const auto base=REL::Module::get().base();
            std::string text,limits;
            for(std::int32_t c=0;c<count;++c) {
                const auto id=read<std::uint32_t>(ids+static_cast<std::uintptr_t>(c)*4);
                if(id>=capacity)continue;
                const auto entry=entries+static_cast<std::uintptr_t>(id)*kConstraintEntryBytes;
                const auto bodyA=read<std::uint32_t>(entry),bodyB=read<std::uint32_t>(entry+4);const auto data=read<std::uintptr_t>(entry+8);
                havok::BodySample a{},b{};
                if(!data||!api.read(bodyA,a)||!api.read(bodyB,b))continue;
                const auto vtable=read<std::uintptr_t>(data)-base;
                const bool cone=vtable==kRagdollJointVtable,hinge=vtable==kHingeJointVtable;
                const auto pivotA=onBody(a.world,readVector(data+0x60)),pivotB=onBody(b.world,readVector(data+0xA0));
                const RE::NiPoint3 worldA{a.world.translate.x+pivotA.x*frame.havokToGame,a.world.translate.y+pivotA.y*frame.havokToGame,a.world.translate.z+pivotA.z*frame.havokToGame};
                const RE::NiPoint3 worldB{b.world.translate.x+pivotB.x*frame.havokToGame,b.world.translate.y+pivotB.y*frame.havokToGame,b.world.translate.z+pivotB.z*frame.havokToGame};
                const RE::NiPoint3 apart{worldA.x-worldB.x,worldA.y-worldB.y,worldA.z-worldB.z};
                const float gap=std::sqrt(dot(apart,apart))*kCentimetresPerGame;
                const auto angles=(cone||hinge)?jointAngles(data,hinge,[&](std::uintptr_t side,std::uintptr_t index) {
                    const auto v=onBody(side==kJointChildAxes?a.world:b.world,readVector(data+side+index*0x10));
                    return pose_math::Vec{v.x,v.y,v.z};
                }):JointAngles{};
                const auto* nameA=nameOf(bodyA);const auto* nameB=nameOf(bodyB);
                // Reached angles with the limits they are under now, in degrees.
                if(hinge)text+=fmt::format(" {}/{}:{:.1f}cm/{:.0f}[{:.0f},{:.0f}]deg",nameA,nameB,gap,angles.hinge*57.29578f,read<float>(data+kHingeRange)*57.29578f,read<float>(data+kHingeRange+4)*57.29578f);
                else if(cone)text+=fmt::format(" {}/{}:{:.1f}cm/cone {:.0f}[{:.0f}] planes {:.0f}[{:.0f},{:.0f}] twist {:.0f}[{:.0f},{:.0f}]deg",nameA,nameB,gap,
                    angles.cone*57.29578f,read<float>(data+kJointCone)*57.29578f,angles.planes*57.29578f,read<float>(data+kJointPlanes)*57.29578f,read<float>(data+kJointPlanes+4)*57.29578f,
                    angles.twist*57.29578f,read<float>(data+kJointTwist)*57.29578f,read<float>(data+kJointTwist+4)*57.29578f);
                else text+=fmt::format(" {}/{}:{:.1f}cm",nameA,nameB,gap);
                if(describe) {
                    limits+=fmt::format(" {}/{}:",nameA,nameB);
                    if(cone)limits+=fmt::format("ragdoll data={:X} ref={} twist={}[{:.0f},{:.0f}] cone={}[{:.0f}] planes={}[{:.0f},{:.0f}]",data,read<std::uint16_t>(data+8),read<std::uint8_t>(data+0x132),read<float>(data+0x138)*57.29578f,read<float>(data+0x13C)*57.29578f,
                        read<std::uint8_t>(data+0x152),read<float>(data+0x15C)*57.29578f,read<std::uint8_t>(data+0x172),read<float>(data+0x178)*57.29578f,read<float>(data+0x17C)*57.29578f);
                    else if(hinge)limits+=fmt::format("hinge data={:X} ref={} on={}[{:.0f},{:.0f}]",data,read<std::uint16_t>(data+8),read<std::uint8_t>(data+0xFA),read<float>(data+0xFC)*57.29578f,read<float>(data+0x100)*57.29578f);
                    else limits+=fmt::format("other data={:X} vtable={:X}",data,vtable);
                }
            }
            if(describe)spdlog::info("Ragdoll joint limits: actor={:08X}{}",form,limits);
            spdlog::info("Ragdoll joints: actor={:08X}{}",form,text);
        }
    }

    bool owns(const void* actor) noexcept {
        const auto key=reinterpret_cast<std::uintptr_t>(actor);
        for(const auto& slot:ownedActors)if(key&&slot.load(std::memory_order_acquire)==key)return true;
        return false;
    }
    bool seated(const RE::Actor* actor) noexcept {
        std::uint32_t flags{};std::memcpy(&flags,reinterpret_cast<const std::byte*>(actor)+kSitSleepFlags,sizeof(flags));
        return (flags&kSitSleepMask)!=0;
    }
    const char* toString(SkeletonStage stage) noexcept {
        constexpr const char* kNames[]{"not owned","getter unverified","no driver","no interface","interface class","no ragdoll","no skeleton","bone count","no parents","bone map","bone","ready"};
        const auto index=static_cast<std::size_t>(stage);
        return index<std::size(kNames)?kNames[index]:"unknown";
    }
    bool ragdollSkeleton(const void* actor,RagdollSkeleton& out) noexcept {
        out={};
        const auto key=reinterpret_cast<std::uintptr_t>(actor);
        for(std::size_t i=0;key&&i<ownedActors.size();++i) {
            if(ownedActors[i].load(std::memory_order_acquire)!=key)continue;
            const auto fail=[&](SkeletonStage stage){out.stage=stage;return false;};
            if(!skeletonReady)return fail(SkeletonStage::Unverified);
            // Update validated this owner's graphs and drivers earlier in this
            // callback; only the verified live interface class is read.
            const auto driver=ownedDrivers[i*Runtime::kGraphCapacity].load(std::memory_order_acquire);
            if(!driver)return fail(SkeletonStage::NoDriver);
            const auto face=read<std::uintptr_t>(driver+kDriverInterface);
            if(!face)return fail(SkeletonStage::NoInterface);
            const auto base=REL::Module::get().base();const auto vtable=read<std::uintptr_t>(face);
            out.vtable=vtable>base?vtable-base:vtable;
            if(vtable!=base+kRagdollInterfaceVtable)return fail(SkeletonStage::InterfaceClass);
            const auto ragdoll=read<std::uintptr_t>(face+kInterfaceRagdoll);
            if(!ragdoll)return fail(SkeletonStage::NoRagdoll);
            const auto skeleton=read<std::uintptr_t>(ragdoll+kRagdollSkeleton);
            if(!skeleton)return fail(SkeletonStage::NoSkeleton);
            const auto count=read<std::int32_t>(skeleton+kSkeletonBoneCount);out.rawCount=count;
            if(count<=0||count>static_cast<std::int32_t>(kMaxRagdollBones))return fail(SkeletonStage::BoneCount);
            const auto parents=read<std::uintptr_t>(skeleton+kSkeletonParents);
            if(!parents)return fail(SkeletonStage::NoParents);
            const auto map=read<std::uintptr_t>(ragdoll+kRagdollBoneToBody),ids=read<std::uintptr_t>(ragdoll+kRagdollBodyIds);
            const auto mapCount=read<std::int32_t>(ragdoll+kRagdollBoneToBody+kArraySize),idCount=read<std::int32_t>(ragdoll+kRagdollBodyIds+kArraySize);
            if(!map||mapCount!=count||!ids||idCount<=0||idCount>static_cast<std::int32_t>(kMaxRagdollBones))return fail(SkeletonStage::BoneMap);
            for(std::int32_t b=0;b<count;++b) {
                const auto parent=read<std::int16_t>(parents+static_cast<std::uintptr_t>(b)*2);
                const auto index=read<std::int32_t>(map+static_cast<std::uintptr_t>(b)*4);
                // Havok skeletons list parents before their children.
                if(parent<-1||parent>=b||index<-1||index>=idCount){out.badBone=b;out.badParent=parent;return fail(SkeletonStage::Bone);}
                out.parents[b]=parent;
                out.bodies[b]=index<0?kNoRagdollBody:read<std::uint32_t>(ids+static_cast<std::uintptr_t>(index)*4);
            }
            out.owner=i;out.count=static_cast<std::uint32_t>(count);out.stage=SkeletonStage::Ready;return true;
        }
        return false;
    }
    void bodyReshaped(std::uint32_t body,std::uintptr_t was,std::uintptr_t now) noexcept {
        for(std::size_t slot=0;slot<weightlessBodies.size();++slot)
            if(weightlessBodies[slot].load(std::memory_order_acquire)==body) {
                auto expected=was;
                (void)weightlessShapes[slot].compare_exchange_strong(expected,now,std::memory_order_relaxed);
            }
        for(auto& late:lateWeights)if(late.form&&late.body==body&&late.shape==was)late.shape=now;
    }
    bool isLimb(const void* actor,std::uint32_t body) noexcept {
        const auto key=reinterpret_cast<std::uintptr_t>(actor);
        if(!key||!body||body==kNoRagdollBody)return false;
        for(std::size_t owner=0;owner<ownedActors.size();++owner) {
            if(ownedActors[owner].load(std::memory_order_acquire)!=key)continue;
            for(std::uint32_t bone=0;bone<kMaxRagdollBones;++bone)if(limbBodies[owner*kMaxRagdollBones+bone].load(std::memory_order_relaxed)==body)return true;
            return false;
        }
        return false;
    }
    void loosen(std::size_t owner,std::uint32_t count,std::uint32_t bone,float strength,std::uint32_t recoverMs) noexcept {
        if(owner>=Runtime::kActorCapacity||!count||count>kMaxRagdollBones||bone>=count||!(strength>0.0f))return;
        strength=(std::min)(strength,1.0f);
        const auto now=tick();auto& entry=loose[owner*kMaxRagdollBones+bone];
        if(looseWeight(entry.load(std::memory_order_relaxed),now)>=strength)return;
        entry.store(packLoose(strength,recoverMs,now),std::memory_order_relaxed);
        looseCount[owner].store(count,std::memory_order_release);
    }
    std::size_t takeDeaths(std::array<Death,kMaxDeaths>& out) noexcept {
        const auto count=deathCount;out=deaths;deathCount=0;
        return count;
    }
    void giveWay(const void* actor,std::uint32_t body,float pull) noexcept {
        // Held bone first, then each ring around it along the skeleton. A hand resting on him
        // leaves the rest of his body to its animation; a hard pull reaches the pelvis and legs,
        // whose gains otherwise anchor the chain like springs against the hold.
        constexpr std::array<float,8> kResting{1.0f,1.0f,0.6f,0.3f,0.15f,0.0f,0.0f,0.0f},kPulled{1.0f,1.0f,1.0f,1.0f,1.0f,0.8f,0.6f,0.4f};
        RagdollSkeleton skeleton{};
        if(!ragdollSkeleton(actor,skeleton))return;
        // The pull of the moment swings between none and full with every shake of the hand,
        // and what it loosens slackened and tightened with it: each limb the hold reached
        // twitched in the rhythm of a shaken head, with nothing touching it. The hold's pull
        // rises at once and eases off slowly, so the body gives to how hard it is being
        // pulled, not to each swing. Update thread only; a hold per hand.
        constexpr float kPullFallPerSecond=0.5f;constexpr std::uint32_t kHoldLapseMs=250;
        struct Hold {std::uint32_t body{},at{};float pull{};};
        static std::array<std::array<Hold,2>,Runtime::kActorCapacity> holds{};
        {
            const auto now=tick();auto& slots=holds[skeleton.owner];
            Hold* hold=nullptr;
            for(auto& slot:slots)if(slot.body==body&&now-slot.at<=kHoldLapseMs)hold=&slot;
            if(!hold){hold=now-slots[0].at>=now-slots[1].at?&slots[0]:&slots[1];*hold={body,now,0.0f};}
            const float eased=hold->pull-static_cast<float>(now-hold->at)*0.001f*kPullFallPerSecond;
            hold->pull=(std::max)(std::clamp(pull,0.0f,1.0f),eased);hold->at=now;
            pull=hold->pull;
        }
        std::array<float,8> kGive{};
        for(std::size_t ring=0;ring<kGive.size();++ring)kGive[ring]=kResting[ring]+(kPulled[ring]-kResting[ring])*std::clamp(pull,0.0f,1.0f);
        std::array<std::int8_t,kMaxRagdollBones> hops{};hops.fill(-1);
        for(std::uint32_t bone=0;bone<skeleton.count;++bone)if(skeleton.bodies[bone]==body)hops[bone]=0;
        for(std::int8_t ring=0;ring+1<static_cast<std::int8_t>(kGive.size());++ring)
            for(std::uint32_t bone=0;bone<skeleton.count;++bone) {
                const auto parent=skeleton.parents[bone];
                if(parent<0)continue;
                auto& up=hops[static_cast<std::size_t>(parent)];auto& down=hops[bone];
                if(down==ring&&up<0)up=ring+1;
                else if(up==ring&&down<0)down=ring+1;
            }
        // What gives way is the chain the hand pulls on: the held bone, the bones from it up
        // to the root, and whatever stands on the root (the legs, which hold him up). A limb
        // that only hangs off that chain (the arms and head of a pulled torso, the arms of a
        // pulled head, the forearm of a held upper arm) resists nothing, so it keeps its
        // drive whole: loosened, the arms hung limp and swung whenever the head was moved.
        std::array<bool,kMaxRagdollBones> chain{};
        for(std::uint32_t bone=0;bone<skeleton.count;++bone)
            if(hops[bone]==0)for(std::int32_t up=static_cast<std::int32_t>(bone);up>=0;up=skeleton.parents[static_cast<std::size_t>(up)])chain[static_cast<std::size_t>(up)]=true;
        for(std::uint32_t bone=0;bone<skeleton.count;++bone) {
            if(hops[bone]<0)continue;
            // The first bone of the chain above this one. Joining at the root is standing
            // on it (a leg, or everything when the root itself is held): that gives way.
            std::int32_t joins=static_cast<std::int32_t>(bone);
            while(joins>=0&&!chain[static_cast<std::size_t>(joins)])joins=skeleton.parents[static_cast<std::size_t>(joins)];
            const bool hangs=!chain[bone]&&joins>=0&&skeleton.parents[static_cast<std::size_t>(joins)]>=0;
            if(!hangs)loosen(skeleton.owner,skeleton.count,bone,kGive[static_cast<std::size_t>(hops[bone])]);
        }
    }
    bool watch(std::size_t owner,const char* bone) noexcept {
        if(owner>=Runtime::kActorCapacity||!bone||!ownedActors[owner].load(std::memory_order_acquire))return false;
        // The animation skeleton, read as handMap reads it (driver -> hkbCharacter -> setup -> skeleton).
        const auto driver=ownedDrivers[owner*Runtime::kGraphCapacity].load(std::memory_order_acquire);
        const auto character=driver?read<std::uintptr_t>(driver+kDriverCharacter):0;const auto setup=character?read<std::uintptr_t>(character+kCharacterSetup):0;
        const auto skeleton=setup?read<std::uintptr_t>(setup+kSetupSkeleton):0;
        const auto count=skeleton?read<std::int32_t>(skeleton+kSkeletonBoneCount):0;const auto bones=skeleton?read<std::uintptr_t>(skeleton+kSkeletonBones):0;
        if(!bones||count<=0||count>static_cast<std::int32_t>(kMaxPoseBones))return false;
        for(std::int32_t i=0;i<count;++i) {
            const auto* name=boneName(bones,i);
            if(!name||_stricmp(name,bone)!=0)continue;
            watchNow[owner].store(0,std::memory_order_relaxed);watchPeak[owner].store(0,std::memory_order_relaxed);
            watchBone[owner].store(i+1,std::memory_order_release);
            return true;
        }
        return false;
    }
    Turn watched(std::size_t owner) noexcept {
        if(owner>=Runtime::kActorCapacity)return {};
        return {bitsFloat(watchNow[owner].load(std::memory_order_relaxed)),bitsFloat(watchPeak[owner].load(std::memory_order_relaxed))};
    }
    bool steer(const void* actor,const Steering* steering) noexcept {
        const auto owner=ownerIndex(actor);
        if(owner>=Runtime::kActorCapacity||!steeringReady)return false;
        if(!steering){steered[owner].store(false,std::memory_order_release);return true;}
        if(!std::isfinite(steering->velocity.x)||!std::isfinite(steering->velocity.y)||!std::isfinite(steering->turn))return false;
        const bool walks=steering->walks&&walkingReady&&std::isfinite(steering->walk.x)&&std::isfinite(steering->walk.y);
        steerVelocity[owner].store(std::uint64_t{floatBits(steering->velocity.x)}|(std::uint64_t{floatBits(steering->velocity.y)}<<32),std::memory_order_relaxed);
        steerTurn[owner].store(floatBits(steering->turn),std::memory_order_relaxed);
        steerAttacks[owner].store(steering->attacks,std::memory_order_relaxed);
        if(walks)steerWalk[owner].store(std::uint64_t{floatBits(steering->walk.x)}|(std::uint64_t{floatBits(steering->walk.y)}<<32),std::memory_order_relaxed);
        steerWalks[owner].store(walks,std::memory_order_relaxed);
        steered[owner].store(true,std::memory_order_release);
        return true;
    }
    bool walking() noexcept {return walkingReady;}
    bool stride(const void* actor,RE::NiPoint3& velocity) noexcept {
        const auto owner=ownerIndex(actor);
        if(owner>=Runtime::kActorCapacity)return false;
        const auto at=strideTick[owner].load(std::memory_order_acquire);
        if(!at||micros()-at>kStrideStaleMicros)return false;
        const auto packed=strideVelocity[owner].load(std::memory_order_relaxed);
        velocity={bitsFloat(static_cast<std::uint32_t>(packed)),bitsFloat(static_cast<std::uint32_t>(packed>>32)),0.0f};
        return true;
    }
    bool pose(const void* actor,const PosePlan* plan) noexcept {
        const auto owner=ownerIndex(actor);
        if(owner>=Runtime::kActorCapacity)return false;
        if(!plan){planActive[owner].store(false,std::memory_order_release);return true;}
        const std::array<float,kPlanFloats> v{plan->weight,plan->pelvisDrop,plan->leanX,plan->leanY,plan->ankles[0].x,plan->ankles[0].y,plan->ankles[0].z,
            plan->ankles[1].x,plan->ankles[1].y,plan->ankles[1].z,plan->footPitch[0],plan->footPitch[1],
            plan->hunch,plan->armWeight[0],plan->armWeight[1],plan->hands[0].x,plan->hands[0].y,plan->hands[0].z,plan->hands[1].x,plan->hands[1].y,plan->hands[1].z,plan->legs};
        for(const float value:v)if(!std::isfinite(value))return false;
        // Sequence lock: odd while writing; the drive retries or skips a torn read.
        const auto sequence=planSequence[owner].load(std::memory_order_relaxed);
        planSequence[owner].store(sequence+1,std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_release);
        for(std::size_t i=0;i<kPlanFloats;++i)planValues[owner][i].store(floatBits(v[i]),std::memory_order_relaxed);
        planSequence[owner].store(sequence+2,std::memory_order_release);
        planActive[owner].store(true,std::memory_order_release);
        return true;
    }
    bool poseReady(const void* actor) noexcept {
        const auto owner=ownerIndex(actor);
        return owner<Runtime::kActorCapacity&&poseSkeleton[owner].load(std::memory_order_relaxed)!=0;
    }
    RE::NiPoint3 rootVelocity(const void* actor) noexcept {
        const auto owner=ownerIndex(actor);
        if(owner>=Runtime::kActorCapacity)return {};
        const auto packed=rootVelocities[owner].load(std::memory_order_relaxed);
        return {bitsFloat(static_cast<std::uint32_t>(packed)),bitsFloat(static_cast<std::uint32_t>(packed>>32)),0.0f};
    }
    bool steering() noexcept {return steeringReady;}
    void trace(bool on) noexcept {tracing.store(on,std::memory_order_relaxed);}
    void bindActions() noexcept {
        if(!attackRowsReady)return;
        using DefaultObjects=std::uintptr_t(*)();
        const auto base=REL::Module::get().base();
        const auto manager=reinterpret_cast<DefaultObjects>(base+kDefaultObjects)();
        std::size_t bound=0;
        for(std::size_t i=0;manager&&i<std::size(kAttackRows);++i) {
            auto* form=reinterpret_cast<RE::TESForm*>(read<std::uintptr_t>(manager+kDefaultObjectForms+kAttackRows[i].row*sizeof(std::uintptr_t)));
            const bool action=form&&form->GetFormType()==RE::ENUM_FORM_ID::kAACT;
            attackActions[i].store(action?reinterpret_cast<std::uintptr_t>(form):0,std::memory_order_relaxed);
            bound+=action;
        }
        if(bound==std::size(kAttackRows))spdlog::info("Active ragdoll attack hold ready: {} attack actions bound",bound);
        else spdlog::warn("Active ragdoll attack hold: {} of {} attack actions bound; staggered NPCs may attack with the rest",bound,std::size(kAttackRows));
    }
    bool install() {
        if(installed)return true;
        const auto base=REL::Module::get().base();
        // The driver load right before the call (MOV RCX,[RDI+0x208]) pins the
        // per-step site; the manager functions are pinned by their functors.
        const bool site=callTargets(base,kDriveCall,kDriveToPose)&&std::memcmp(reinterpret_cast<void*>(base+kDriveCall-0x17),"\x48\x8b\x8f\x08\x02\x00\x00",7)==0&&
            callTargets(base,kPostPhysicsCall,kPostPhysics)&&std::memcmp(reinterpret_cast<void*>(base+kPostPhysicsCall-4),"\x48\x8d\x55\xd7",4)==0&&
            callTargets(base,kNodeFromBodyCall,kNodeFromBody)&&std::memcmp(reinterpret_cast<void*>(base+kNodeFromBodyCall-4),"\x0f\x29\x55\xb7",4)==0;
        const bool movement=callTargets(base,kMovementRagdollQuery,kRagdollInWorld)&&std::memcmp(reinterpret_cast<void*>(base+kMovementRagdollQuery-4),"\x48\x8d\x55\x00",4)==0;
        // The late route's move: MOV RAX,[RDI]; LEA R9,[RSP+0x28]; LEA R8,[RSP+0x40];
        // MOVAPS XMM1,XMM7; MOV RCX,RDI; CALL [RAX+0x568].
        const bool route=callTargets(base,kRouteEarlyCall,kMovementRoute)&&
            std::memcmp(reinterpret_cast<void*>(base+kLateMoveCall-19),"\x48\x8b\x07\x4c\x8d\x4c\x24\x28\x4c\x8d\x44\x24\x40\x0f\x28\xcf\x48\x8b\xcf\xff\x90\x68\x05\x00\x00",25)==0;
        bool nativeSites=true;for(const auto call:kNativeAddCalls)nativeSites&=callTargets(base,call,kAddRagdoll);
        for(const auto call:kNativeSetWorldCalls)nativeSites&=callTargets(base,call,kSetWorld);
        for(const auto call:kNativeResetCalls)nativeSites&=callTargets(base,call,kResetDrivers);
        const bool manager=nativeSites&&callTargets(base,kAddRagdoll+kFunctorCall,kAddFunctor)&&callTargets(base,kRemoveRagdoll+kFunctorCall,kRemoveFunctor)&&
            callTargets(base,kSetWorld+kFunctorCall,kSetWorldFunctor)&&callTargets(base,kResetDrivers+kFunctorCall,kResetDriversFunctor);
        if(!site||!movement||!route||!manager) {
            spdlog::error("Active ragdoll binary preflight failed (driveToPose, postPhysics and node-from-body sites={}, movement query={}, movement route={}, graph manager={}); ActiveRagdoll unavailable",
                site,movement,route,manager);return false;
        }
        // Optional: impacts loosen bones only through the verified skeleton getter.
        skeletonReady=static_cast<bool>(RPS::Runtime::HookChain::resolveSlot(base+kRagdollInterfaceVtable+kSkeletonGetterSlot,base+kSkeletonGetter))&&
            std::memcmp(reinterpret_cast<void*>(base+kSkeletonGetter),"\x48\x8b\x41\x18\x48\x8b\x40\x40\xc3",9)==0;
        if(!skeletonReady)spdlog::warn("Active ragdoll skeleton getter preflight failed; shots push limbs without loosening them");
        // Optional: foot placement on the drive's pose, through the game's two call
        // sites of its foot IK and its world read lock (ADD RCX,0x6D8; JMP).
        footIkReady=callTargets(base,kFootIkCallA,kFootIk)&&callTargets(base,kFootIkCallB,kFootIk)&&
            std::memcmp(reinterpret_cast<void*>(base+kWorldReadLock),"\x48\x81\xc1\xd8\x06\x00\x00\xe9",8)==0&&
            std::memcmp(reinterpret_cast<void*>(base+kWorldReadUnlock),"\x48\x81\xc1\xd8\x06\x00\x00\xe9",8)==0;
        if(!footIkReady)spdlog::warn("Active ragdoll foot IK preflight failed; feet follow the animation's flat ground");
        // Optional: shot stumbles steer the root only through the verified
        // move call (MOVAPS XMM1,XMM6; MOVSS [RBP-0x48],XMM0; CALL [RAX+0x568]).
        steeringReady=std::memcmp(reinterpret_cast<void*>(base+kMoveCall-8),"\x0f\x28\xce\xf3\x0f\x11\x45\xb8\xff\x90\x68\x05\x00\x00",14)==0;
        if(!steeringReady)spdlog::warn("Active ragdoll move-call preflight failed; shot stumbles unavailable");
        // Optional: a steered actor's own walk, through his Direction and
        // Speed channels' polls (PUSH RBX; SUB RSP,0x30; ... MOV R9,[RBX+0x28];
        // LEA RDX,[RCX+0x10]; ADD RCX,0x20; ...; CALL) and the process setters
        // (MOV RAX,[RCX+8]; TEST RAX,RAX; JZ; MOVSS [RAX+0x430 / 0xC0],XMM1; RET).
        constexpr char kPollBytes[]="\x40\x53\x48\x83\xec\x30\x48\x8b\xd9\x44\x0f\xb6\xc2\x48\x8d\x44\x24\x40\x4c\x8b\x4b\x28\x48\x8d\x51\x10\x48\x83\xc1\x20\x48\x89\x44\x24\x20\xe8";
        constexpr std::size_t kPollSize=sizeof(kPollBytes)-1;
        const auto directionCallee=hook_sites::slotCallee(base+kDirectionChannelPollSlot,base+kDirectionChannelPoll,"Active ragdoll"),
            speedCallee=hook_sites::slotCallee(base+kSpeedChannelPollSlot,base+kSpeedChannelPoll,"Active ragdoll");
        walkingReady=steeringReady&&directionCallee&&speedCallee&&
            std::memcmp(reinterpret_cast<void*>(base+kDirectionChannelPoll),kPollBytes,kPollSize)==0&&
            std::memcmp(reinterpret_cast<void*>(base+kSpeedChannelPoll),kPollBytes,kPollSize)==0&&
            std::memcmp(reinterpret_cast<void*>(base+kSetMovementSpeed),"\x48\x8b\x41\x08\x48\x85\xc0\x74\x08\xf3\x0f\x11\x88\x30\x04\x00\x00",17)==0&&
            std::memcmp(reinterpret_cast<void*>(base+kSetMovementDirection),"\x48\x8b\x41\x08\x48\x85\xc0\x74\x08\xf3\x0f\x11\x88\xc0\x00\x00\x00",17)==0;
        if(walkingReady) {
            directionPoll=reinterpret_cast<ChannelPoll>(directionCallee);speedPoll=reinterpret_cast<ChannelPoll>(speedCallee);
            setMovementSpeed=reinterpret_cast<SetMovement>(base+kSetMovementSpeed);setMovementDirection=reinterpret_cast<SetMovement>(base+kSetMovementDirection);
            const auto direction=reinterpret_cast<std::uintptr_t>(&walkedDirectionPoll),speed=reinterpret_cast<std::uintptr_t>(&walkedSpeedPoll);
            REL::safe_write(base+kDirectionChannelPollSlot,&direction,sizeof(direction));
            REL::safe_write(base+kSpeedChannelPollSlot,&speed,sizeof(speed));
        }
        else if(steeringReady)spdlog::warn("Active ragdoll movement-channel preflight failed; a held NPC's own walk animation is unavailable");
        // Optional: without them NPCs keep the engine's bone LOD and its bone
        // length constraint, and the drive follows less of their animation.
        const auto updateCallee=hook_sites::slotCallee(base+kActorVtable+kActorUpdateDataSlot,base+kActorUpdateData,"Active ragdoll");
        constexpr std::array<std::uint8_t,8> kUpdateDataPrologue{0x40,0x57,0x48,0x83,0xec,0x40,0x8b,0x05};
        const bool updateData=updateCallee&&hook_sites::callable(base+kActorUpdateData,kUpdateDataPrologue)&&
            std::memcmp(reinterpret_cast<void*>(base+0xE155A2),"\x8b\x8b\x3c\x04\x00\x00",6)==0&&
            std::memcmp(reinterpret_cast<void*>(base+0xE155C3),"\x66\x44\x89\x7f\x18",5)==0&&
            std::memcmp(reinterpret_cast<void*>(base+0xE15628),"\xb8\xff\xff\x00\x00\x66\x89\x47\x18",9)==0;
        if(updateData) {
            actorUpdateData=reinterpret_cast<ActorUpdateData>(updateCallee);
            const auto hook=reinterpret_cast<std::uintptr_t>(&ownedUpdateData);
            REL::safe_write(base+kActorVtable+kActorUpdateDataSlot,&hook,sizeof(hook));
        }
        else spdlog::warn("Active ragdoll animation update preflight failed; the bone LOD can empty an owned NPC's pose");
        bool mapSites=true;
        for(const auto call:kMapPoseCalls)mapSites=mapSites&&callTargets(base,call,kMapPose)&&std::memcmp(reinterpret_cast<void*>(base+call-8),"\xc7\x44\x24\x20\x02\x00\x00\x00",8)==0;
        if(mapSites) {
            mapPose=reinterpret_cast<MapPose>(base+kMapPose);fillSites(mapPoseSites,base,kMapPoseCalls,kMapPose);
            for(const auto call:kMapPoseCalls)(void)F4SE::GetTrampoline().write_call<5>(base+call,reinterpret_cast<std::uintptr_t>(call==kMapPoseCalls[0]?&mapPoseDriveHook:&mapPoseHook));
        }
        else spdlog::warn("Active ragdoll mapper preflight failed; owned NPCs keep the engine's bone length constraint");
        // Optional: steered actors attack on unless both routes into the
        // action processor, the default-object accessor and every attack
        // row's name check out.
        const bool thunk=std::memcmp(reinterpret_cast<void*>(base+kPerformActionJump-10),"\x48\x8b\xd1\x48\x8b\x0d",6)==0&&read<std::uint8_t>(base+kPerformActionJump)==0xE9&&
            base+kPerformActionJump+5+read<std::int32_t>(base+kPerformActionJump+1)==base+kActionProcessor&&
            std::memcmp(reinterpret_cast<void*>(base+kRedispatchCall-6),"\x48\x8b\xd0\x48\x8b\xcf",6)==0&&read<std::uint8_t>(base+kRedispatchCall)==0xE8&&
            base+kRedispatchCall+5+read<std::int32_t>(base+kRedispatchCall+1)==base+kActionProcessor;
        const bool accessor=std::memcmp(reinterpret_cast<void*>(base+kDefaultObjects),"\x40\x53\x48\x83\xec\x20\x48\x89\x7c\x24\x38\x8b\x3d",13)==0;
        bool rows=true;
        for(const auto& attack:kAttackRows) {
            const auto* name=reinterpret_cast<const char*>(read<std::uintptr_t>(base+kDefaultObjectTable+attack.row*kDefaultObjectRowBytes));
            rows&=name&&std::strcmp(name,attack.name)==0;
        }
        attackRowsReady=steeringReady&&thunk&&accessor&&rows;
        if(steeringReady&&!attackRowsReady)spdlog::warn("Active ragdoll attack-hold preflight failed (action thunk={} default objects={} attack rows={}); staggered NPCs may attack",thunk,accessor,rows);
        addRagdoll=reinterpret_cast<GraphManagerCall>(base+kAddRagdoll);removeRagdoll=reinterpret_cast<GraphManagerCall>(base+kRemoveRagdoll);
        setWorld=reinterpret_cast<GraphManagerCall>(base+kSetWorld);
        ragdollInWorld=reinterpret_cast<RagdollInWorld>(F4SE::GetTrampoline().write_call<5>(base+kMovementRagdollQuery,reinterpret_cast<std::uintptr_t>(&movementRagdollQuery)));
        movementRoute=reinterpret_cast<MovementRoute>(base+kMovementRoute);
        {const std::uintptr_t routeCalls[1]{kRouteEarlyCall};fillSites(routeSites,base,routeCalls,kMovementRoute);}
        fillSites(addSites,base,kNativeAddCalls,kAddRagdoll);fillSites(setWorldSites,base,kNativeSetWorldCalls,kSetWorld);
        fillSites(resetSites,base,kNativeResetCalls,kResetDrivers);
        (void)F4SE::GetTrampoline().write_call<5>(base+kRouteEarlyCall,reinterpret_cast<std::uintptr_t>(&earlyMovementRoute));
        (void)F4SE::GetTrampoline().write_call<6>(base+kLateMoveCall,reinterpret_cast<std::uintptr_t>(&deferLateMove));
        for(const auto call:kNativeAddCalls)(void)F4SE::GetTrampoline().write_call<5>(base+call,reinterpret_cast<std::uintptr_t>(&nativeAddRagdoll));
        for(const auto call:kNativeSetWorldCalls)(void)F4SE::GetTrampoline().write_call<5>(base+call,reinterpret_cast<std::uintptr_t>(&nativeSetWorld));
        resetDrivers=reinterpret_cast<GraphManagerCall>(base+kResetDrivers);
        for(const auto call:kNativeResetCalls)(void)F4SE::GetTrampoline().write_call<5>(base+call,reinterpret_cast<std::uintptr_t>(&nativeResetDrivers));
        driveToPose=reinterpret_cast<DriveToPose>(F4SE::GetTrampoline().write_call<5>(base+kDriveCall,reinterpret_cast<std::uintptr_t>(&drive)));
        postPhysics=reinterpret_cast<PostPhysics>(F4SE::GetTrampoline().write_call<5>(base+kPostPhysicsCall,reinterpret_cast<std::uintptr_t>(&mapBack)));
        nodeFromBody=reinterpret_cast<NodeFromBody>(F4SE::GetTrampoline().write_call<5>(base+kNodeFromBodyCall,reinterpret_cast<std::uintptr_t>(&turnedNodeFromBody)));
        // An indirect call: the replacement calls the actor's own vfunc itself.
        if(steeringReady)(void)F4SE::GetTrampoline().write_call<6>(base+kMoveCall,reinterpret_cast<std::uintptr_t>(&steeredMove));
        if(attackRowsReady) {
            processAction=reinterpret_cast<ProcessAction>(base+kActionProcessor);
            (void)F4SE::GetTrampoline().write_branch<5>(base+kPerformActionJump,reinterpret_cast<std::uintptr_t>(&performAction));
            (void)F4SE::GetTrampoline().write_call<5>(base+kRedispatchCall,reinterpret_cast<std::uintptr_t>(&performAction));
        }
        installed=true;spdlog::info("Active ragdoll ready: driveToPose, postPhysics and node-from-body sites, movement ragdoll query, movement route and graph-manager ragdoll calls with their native add, set-world and driver-reset sites verified");return true;
    }

    // Update, while the owner's graphs are validated: his limb bodies from his
    // ragdoll's bone map, and which of them are arms, by their nodes' names.
    void Runtime::publishLimbs(Services& api,Owned& owned,const RE::Actor* actor) {
        RagdollSkeleton skeleton{};
        if(owned.limbsKnown||!api.havok.ready()||!ragdollSkeleton(actor,skeleton))return;
        std::uint32_t biped=0,noCc=0,other=0;
        const auto index=static_cast<std::size_t>(&owned-_owned.data());
        // A rig without foot IK (a creature's) has nothing that puts its feet on the ground:
        // the animation's paws dip into it, and a running mongrel's front toes caught there and
        // flipped over, 50 degrees off on average and up to 180. Its feet pass statics, as the
        // engine's own keyframed limbs of a living creature do; the legs above them do not.
        const auto* feet=footIkRig(owned.graphs[0])?nullptr:footBones(owned.drivers[0]);
        for(std::uint32_t bone=0;bone<skeleton.count;++bone) {
            const auto id=skeleton.bodies[bone];
            if(id==kNoRagdollBody||!id)continue;
            havok::BodySample sample{};
            if(!api.read(id,sample))return; // Retried next update.
            const auto layer=sample.filter&0x7F;
            (layer==8?biped:layer==33?noCc:other)++;
            const auto* node=reinterpret_cast<RE::NiAVObject*>(sample.identity.ownerNode);
            const auto* name=node?node->name.c_str():nullptr;
            if(name&&(std::strncmp(name,"RArm_",5)==0||std::strncmp(name,"LArm_",5)==0)&&owned.armCount<owned.arms.size())owned.arms[owned.armCount++]=id;
            if(feet&&bone<feet->count&&feet->feet[bone]&&owned.footCount<owned.feet.size())owned.feet[owned.footCount++]=id;
            limbBodies[index*kMaxRagdollBones+bone].store(id,std::memory_order_relaxed);
        }
        owned.limbsKnown=true;
        spdlog::info("Active ragdoll limbs: actor={:08X} bones={} arms={} feetPassingStatics={} onBiped={} onBipedNoCC={} onOtherLayers={} footIk={}",owned.form,skeleton.count,owned.armCount,owned.footCount,biped,noCc,other,footIkWanted(owned.graphs[0]));
    }
    void Runtime::publishStaticPass(Services& api,bool armsAllowed) {
        std::array<std::uint32_t,ni::kMaxStaticContactPassBodies> bodies{};std::uint32_t count=0;
        const auto add=[&](std::uint32_t body){if(count<bodies.size())bodies[count++]=body;};
        for(std::size_t i=0;i<_owned.size();++i) {
            const auto& slot=_owned[i];
            // A limp ragdoll (he died or passed out) gets the world back.
            if(!slot.form||!slot.limbsKnown||limp[i].load(std::memory_order_relaxed))continue;
            for(std::uint32_t foot=0;foot<slot.footCount;++foot)add(slot.feet[foot]);
            if(armsAllowed)for(std::uint32_t arm=0;arm<slot.armCount;++arm)add(slot.arms[arm]);
        }
        if(count==_staticPassCount&&std::equal(bodies.begin(),bodies.begin()+count,_staticPass.begin()))return;
        const auto status=api.native->setStaticContactPass(api.owner,bodies.data(),count);
        if(status!=Status::Ok){spdlog::warn("Active ragdoll: ROCK refused {} arm and foot bodies passing static bodies: status {}",count,static_cast<std::uint32_t>(status));return;}
        _staticPass=bodies;_staticPassCount=count;
    }
    void Runtime::block(std::uint32_t form,float seconds) {
        for(auto& entry:_cooldowns)if(entry.form==form||!entry.form){entry={form,seconds};return;}
    }
    namespace {void forgetScene(std::size_t index) noexcept;}
    void Runtime::release(Owned& owned,bool removeNative,const char* reason) {
        if(!owned.form)return;
        const auto index=static_cast<std::size_t>(&owned-_owned.data());
        forgetScene(index);
        gripHolds[index].ragdollBone.store(-1,std::memory_order_relaxed);gripArmed[index].store(false,std::memory_order_relaxed);
        gripHolds[index].consumed.store(gripHolds[index].sequence.load(std::memory_order_relaxed),std::memory_order_relaxed);
        // A native call that already claimed the owner also removed the ragdoll.
        bool removed=false;
        const bool claimed=claimOwner(owned.manager);
        // Weight first, while the bodies are still dynamic in the world. Another
        // 3D means the bodies went with the old one.
        JointRestore joints{};
        {
            auto actor=owned.handle.get();
            if(actor&&actor->GetFormID()==owned.form&&reinterpret_cast<std::uintptr_t>(actor->Get3D())==owned.root){restoreWeight(index,actor.get(),owned.handle);joints=restoreJoints(index);}
            else {forgetWeight(index);forgetJoints(index);}
        }
        // As in handBack: a ragdoll whose every joint the world no longer holds is out already.
        if(claimed&&removeNative&&joints.saved&&joints.gone==joints.saved)skippedRemovals[index].store(true,std::memory_order_relaxed);
        else if(claimed&&removeNative) {
            // Only the same live 3D and graph manager; anything else was torn
            // down by the engine together with its ragdoll.
            auto actor=owned.handle.get();RE::BSTSmartPointer<RE::BSAnimationGraphManager> holder;
            if(actor&&actor->GetFormID()==owned.form&&reinterpret_cast<std::uintptr_t>(actor->Get3D())==owned.root&&
                actor->GetAnimationGraphManagerImpl(holder)&&reinterpret_cast<std::uintptr_t>(holder.get())==owned.manager) {
                (void)removeRagdoll(holder.get(),&removed);
                // A world the engine has since set itself is its own.
                if(owned.assignedWorld&&!engineWorld[index].load(std::memory_order_relaxed)){SetWorldArgs args{};(void)setWorld(holder.get(),&args);}
            }
        }
        if(const auto site=claimed?0u:handBackSite[index].load(std::memory_order_relaxed))
            spdlog::info("Active ragdoll released: actor={:08X} reason={} handedBackAt={:X}",owned.form,reason,0x140000000ull+site);
        else spdlog::info("Active ragdoll released: actor={:08X} reason={} nativeRemove={} removed={}",owned.form,reason,removeNative,removed);
        if(const auto gone=goneJoints[index].exchange(0,std::memory_order_relaxed))
            spdlog::warn("Active ragdoll: actor={:08X} reason={}: refused {} writes to joint blocks the engine had freed or replaced",owned.form,reason,gone);
        if(const auto gone=goneBodies[index].exchange(0,std::memory_order_relaxed))
            spdlog::warn("Active ragdoll: actor={:08X} reason={}: left the weight of {} bodies alone, their ids no longer his",owned.form,reason,gone);
        if(skippedRemovals[index].exchange(false,std::memory_order_relaxed))
            spdlog::info("Active ragdoll: actor={:08X} reason={}: the engine had taken his ragdoll out already, so it was not removed again",owned.form,reason);
        owned={};
    }
    void Runtime::retire(const ni::Frame& frame) {
        // ROCK drops an owner's static pass list as it retires him.
        _staticPassCount=0;
        clear(frame.world&&frame.bhkWorld&&frame.world==_world,"cleared: ROCK retired the frame");
    }
    void Runtime::clear(bool worldLive,const char* why) {
        profile::ragdolls.store(0,std::memory_order_relaxed);
        if(!worldLive){gravityWorld.store(nullptr,std::memory_order_release);jointWorld.store(0,std::memory_order_release);}
        for(auto& owned:_owned)release(owned,worldLive,why);
        _world=0;_discovery=0;
    }
    // A ragdoll comes back into the world with its bodies where they were when
    // it was last removed, however far the actor has walked since, and the
    // drive would then drag them across the gap at up to 100 m/s (legs read 10 m
    // from their target for a second or more, through whatever lay between).
    // Each body starts on its own bone node, at rest. The bodies are found by
    // the ragdoll's bone-to-body map, not by motion type: they stay keyframed
    // until the first drive. Returns the largest gap closed, in game units,
    // and how many bodies were placed.
    Runtime::Placed Runtime::placeBodies(Services& api,const RE::Actor* actor,RE::NiAVObject* root) {
        namespace physics=havok::physics;
        RagdollSkeleton skeleton{};
        if(!ragdollSkeleton(actor,skeleton))return {};
        const auto ragdollBody=[&](std::uint32_t id){for(std::uint32_t b=0;b<skeleton.count;++b)if(skeleton.bodies[b]==id)return true;return false;};
        struct Target {std::uint32_t body{};physics::Transform pose{};float gap{};};
        std::array<Target,active_ragdoll::kMaxRagdollBones> targets{};std::size_t count=0;
        const float toHavok=api.havok.gameToHavok();
        std::array<RE::NiAVObject*,512> nodes{};nodes[0]=root;std::size_t pending=1;float largest=0.0f;
        for(std::size_t cursor=0;cursor<pending&&count<targets.size();++cursor) {
            auto* node=nodes[cursor];
            if(auto* collision=node->collisionObject.get()) {
                havok::BodySample sample{};
                const auto id=api.havok.resolve(collision);
                if(id!=havok::kInvalidBody&&ragdollBody(id)&&api.havok.read(id,sample)) {
                    const float x=sample.world.translate.x-node->world.translate.x,y=sample.world.translate.y-node->world.translate.y,z=sample.world.translate.z-node->world.translate.z;
                    const float gap=std::sqrt(x*x+y*y+z*z);
                    targets[count++]={id,havok::toHavok(node->world,toHavok),gap};largest=(std::max)(largest,gap);
                }
            }
            if(auto* branch=node->IsNode()) {
                const auto& children=branch->GetRuntimeData().children;
                for(std::size_t i=0;i<children.size()&&pending<nodes.size();++i)
                    if(auto* child=children[static_cast<std::uint16_t>(i)].get();child&&!decals::isDecalNode(child))nodes[pending++]=child;
            }
        }
        if(!count)return {};
        physics::WorldWriteGuard guard(api.havok.module(),api.havok.world());
        if(!guard.active())return {};
        const physics::Api bodies{api.havok.module(),api.havok.world()};
        for(std::size_t i=0;i<count;++i) {
            (void)bodies.setTransformDeferred(guard,physics::BodyId{targets[i].body},targets[i].pose);
            (void)bodies.setVelocityDeferred(guard,physics::BodyId{targets[i].body},{},{});
        }
        return {largest,static_cast<std::uint32_t>(count)};
    }
    Runtime::Acquired Runtime::acquire(Services& api,const ni::Frame& frame,RE::Actor* actor,RE::ActorHandle handle,float distance2) {
        Owned* slot=nullptr;for(auto& owned:_owned)if(!owned.form){slot=&owned;break;}
        if(!slot)return Acquired::Refused;
        RE::BSTSmartPointer<RE::BSAnimationGraphManager> holder;
        // Each refusal blocks the actor for kBlockSeconds, so these log at most that often.
        if(!actor->GetAnimationGraphManagerImpl(holder)||!holder){spdlog::info("Active ragdoll skipped: actor={:08X} reason=no graph manager",actor->GetFormID());block(actor->GetFormID(),kBlockSeconds);return Acquired::Refused;}
        // A ragdoll already in the world is the engine's own (hit, knockdown,
        // death): a hit ragdoll sets no knock state, so this, not knocked(),
        // tells that he is not back to normal yet.
        char nativeInWorld=0;char* inWorld=&nativeInWorld;(void)ragdollInWorld(holder.get(),&inWorld);
        if(nativeInWorld){spdlog::info("Active ragdoll skipped: actor={:08X} reason=native ragdoll in world",actor->GetFormID());block(actor->GetFormID(),kBlockSeconds);return Acquired::Refused;}
        const auto graphs=graphsOf(holder.get());
        if(graphs.unsupported) {
            spdlog::warn("Active ragdoll skipped: actor={:08X} has no usable ragdoll driver",actor->GetFormID());block(actor->GetFormID(),kBlockSeconds);return Acquired::Refused;
        }
        bool needsWorld=false,removeWhenIdle=false;
        for(std::uint32_t i=0;i<graphs.count;++i) {
            needsWorld|=!read<std::uintptr_t>(graphs.graphs[i]+kGraphWorld);removeWhenIdle|=read<std::uint8_t>(graphs.drivers[i]+kDriverRemoveWhenIdle)!=0;
        }
        if((needsWorld||seated(actor))&&distance2>kNearReachGame*kNearReachGame){block(actor->GetFormID(),kFarIdleSeconds);return Acquired::FarIdle;}
        // A warp (moveto, setpos, a spawn's placement) moves the actor at once and his
        // skeleton only with his next update: bodies placed now land on the old pose,
        // hundreds of units off, and the lost-body check has to reseat him a second later.
        if(const auto off=skeletonOffset(actor);off.x*off.x+off.y*off.y>kLostAwayGame*kLostAwayGame||off.z<kLostBelowGame) {
            spdlog::info("Active ragdoll waits: actor={:08X} his skeleton stands {:.0f} units from him, {:.0f} over his root (just placed)",actor->GetFormID(),
                std::sqrt(off.x*off.x+off.y*off.y),off.z);
            block(actor->GetFormID(),kDiscoverySeconds);return Acquired::Refused;
        }
        // The graph's world must be set for its physics step listener and for
        // add-to-world; SCISSORS clears it again only if it set it (PLANCK's rule).
        // The engine withholds it from seated actors and special idles, whose
        // ragdolls go limp when they die or pass out (see seated()).
        if(needsWorld){SetWorldArgs args{reinterpret_cast<void*>(frame.bhkWorld),false};(void)setWorld(holder.get(),&args);}
        const bool limpWhenDown=needsWorld||seated(actor);
        // Published before the add: the next movement update must not see a
        // ragdolled actor and deactivate its character controller.
        const auto manager=reinterpret_cast<std::uintptr_t>(holder.get());
        const auto world=read<std::uintptr_t>(graphs.graphs[0]+kGraphWorld);
        if(!publishOwner(static_cast<std::size_t>(slot-_owned.data()),reinterpret_cast<std::uintptr_t>(actor),manager,world)){
            if(needsWorld){SetWorldArgs args{};(void)setWorld(holder.get(),&args);}
            return Acquired::Refused;
        }
        bool added=false;(void)addRagdoll(holder.get(),&added);
        if(!added) {
            (void)claimOwner(manager);
            if(needsWorld){SetWorldArgs args{};(void)setWorld(holder.get(),&args);}
            spdlog::warn("Active ragdoll add refused: actor={:08X} graphs={} worldAssigned={}",actor->GetFormID(),graphs.count,needsWorld);
            block(actor->GetFormID(),kBlockSeconds);return Acquired::Refused;
        }
        *slot={handle,actor->GetFormID(),reinterpret_cast<std::uintptr_t>(actor->Get3D()),reinterpret_cast<std::uintptr_t>(holder.get()),
            graphs.graphs,graphs.drivers,graphs.count,needsWorld,limpWhenDown,actor->GetPosition()};
        slot->heading=actor->data.angle.z;
        dropLateWeights(actor->GetFormID());
        const auto turned=turnNodesOf(actor->Get3D());
        publishDrivers(manager,graphs.graphs.data(),graphs.drivers.data(),graphs.count,turned,usableScale(actor->Get3D()));
        // Before the first physics step: the engine's narrow limits fling whatever pose the
        // animation holds, and a flung limb can end under the floor.
        slot->jointsWide=widenJoints(actor,graphs.drivers[0],frame.world,frame.havokToGame,static_cast<std::size_t>(slot-_owned.data()));
        const auto placed=api.havok.ready()&&reinterpret_cast<std::uintptr_t>(api.havok.world())==frame.world?placeBodies(api,actor,actor->Get3D()):Placed{};
        spdlog::info("Active ragdoll acquired: actor={:08X} graphs={} worldAssigned={} limpWhenDown={} driverRemovesWhenIdle={} turnedNodes={} bodiesPlaced={} gap={:.0f}cm",
            slot->form,graphs.count,needsWorld,limpWhenDown,removeWhenIdle,std::count_if(turned.begin(),turned.end(),[](std::uintptr_t node){return node!=0;}),placed.count,placed.gap*kCentimetresPerGame);
        return Acquired::Added;
    }
    void Runtime::discover(Services& api,const ni::Frame& frame) {
        struct Candidate {RE::ActorHandle handle{};RE::Actor* actor{};float distance{};};
        std::array<Candidate,kActorCapacity> candidates{};std::size_t count=0;
        constexpr std::size_t limit=kActorCapacity;
        auto* processes=RE::ProcessLists::GetSingleton();auto* player=RE::PlayerCharacter::GetSingleton();
        if(!processes||!player)return;
        const auto& handles=processes->highActorHandles;const auto total=(std::min)(handles.size(),256u);
        for(decltype(handles.size()) i=0;i<total;++i) {
            auto actor=handles[i].get();
            if(!actor||actor.get()==player||actor->IsDeleted()||actor->IsDisabled()||actor->IsDead(false)||!actor->Get3D())continue;
            ++_scan.seen;
            const auto form=actor->GetFormID();bool owned=false,blocked=false;
            for(const auto& slot:_owned)owned|=slot.form==form&&slot.handle==handles[i];
            for(const auto& entry:_cooldowns)blocked|=entry.form==form;
            if(blocked){++_scan.blocked;continue;}
            if(knocked(actor.get())){++_scan.knocked;continue;}
            bool nearOnly=seated(actor.get());
            for(const auto& slot:_owned)nearOnly|=slot.form==form&&slot.handle==handles[i]&&slot.limpWhenDown;
            const float distance=distanceSquared(actor->GetPosition(),frame.hmdPosition);
            const float reach=nearOnly?(owned?kNearRetainGame:kNearReachGame):(owned?kRetainGame:kReachGame);
            if(nearOnly&&!owned&&std::isfinite(distance)&&distance>reach*reach){++_scan.farIdle;continue;}
            if(std::isfinite(distance)&&(_scan.nearest<0||distance<_scan.nearest)){_scan.nearest=distance;_scan.nearestForm=form;}
            if(!std::isfinite(distance)||distance>reach*reach){++_scan.outOfReach;continue;}
            // Machines, large creatures and power armor wearers are heavy: their
            // limbs stay keyframed SCISSORS bodies (NpcCollision), and an owner
            // who steps into a suit is released as not selected. Asked last,
            // of the actors in reach only: the answer costs a ROCK query, and
            // nearly every high actor is out of reach.
            const auto kind=actor_kinds::classify(api,actor.get());
            if(kind==actor_kinds::Kind::Heavy){++_scan.heavy;continue;}
            if(kind!=actor_kinds::Kind::Ragdoll){++_scan.unknown;continue;}
            // Squared distances: the owned share squared.
            const float rank=owned?distance*kOwnedRankShare*kOwnedRankShare:distance;
            std::size_t insert=0;while(insert<count&&candidates[insert].distance<=rank)++insert;
            if(insert>=limit)continue;
            if(count<limit)++count;
            for(std::size_t j=count-1;j>insert;--j)candidates[j]=candidates[j-1];
            candidates[insert]={handles[i],actor.get(),rank};
        }
        for(auto& slot:_owned) {
            if(!slot.form)continue;
            bool wanted=false;for(std::size_t i=0;i<count;++i)wanted|=candidates[i].handle==slot.handle&&candidates[i].actor->GetFormID()==slot.form;
            if(!wanted)release(slot,true,"not selected");
        }
        // One new actor per scan, nearest first (PLANCK spaces its adds by
        // frames): a cell full of NPCs fills over a couple of seconds
        // instead of adding eight ragdolls in one frame.
        for(std::size_t i=0;i<count;++i) {
            bool owned=false;for(const auto& slot:_owned)owned|=slot.form==candidates[i].actor->GetFormID()&&slot.handle==candidates[i].handle;
            if(owned)continue;
            const auto result=acquire(api,frame,candidates[i].actor,candidates[i].handle,distanceSquared(candidates[i].actor->GetPosition(),frame.hmdPosition));
            if(result==Acquired::FarIdle){++_scan.farIdle;continue;}
            break;
        }
    }
    void Runtime::update(Services& api,const ni::Frame& frame) {
        if(tracing.load(std::memory_order_relaxed))probeSkeletons(frame);
        const float delta=std::isfinite(frame.deltaSeconds)?(std::max)(0.0f,frame.deltaSeconds):0.0f;
        for(auto& entry:_cooldowns)if(entry.form&&(entry.seconds-=delta)<=0)entry={};
        if(!installed||!api.settings.activeRagdoll||!frame.worldReady||!frame.bhkWorld) {
            clear(frame.worldReady&&frame.world==_world,!installed||!api.settings.activeRagdoll?"cleared: active ragdoll off":
                !frame.worldReady?"cleared: world not ready":"cleared: no physics world");
            publishStaticPass(api,false);
            return;
        }
        // Menus freeze graph updates; owned actors are held, not released.
        if(frame.menuBlocked||!frame.hmdValid)return;
        if(_world&&_world!=frame.world)clear(false,"cleared: physics world changed");
        _world=frame.world;
        const bool havokHere=api.havok.ready()&&reinterpret_cast<std::uintptr_t>(api.havok.world())==frame.world;
        gravityModule.store(&api.havok.module(),std::memory_order_release);
        gravityWorld.store(havokHere?api.havok.world():nullptr,std::memory_order_release);
        if(havokHere)retryLateWeights(api.havok.module(),api.havok.world());
        jointHavokToGame.store(frame.havokToGame,std::memory_order_relaxed);gripHavokToGame.store(frame.havokToGame,std::memory_order_relaxed);
        for(auto& slot:_owned) {
            if(!slot.form)continue;
            auto actor=slot.handle.get();
            if(!actor||actor->GetFormID()!=slot.form||actor->IsDeleted()||actor->IsDisabled()||reinterpret_cast<std::uintptr_t>(actor->Get3D())!=slot.root){release(slot,false,"unloaded");continue;}
            // A seated or special-idle actor that dies or passes out keeps
            // SCISSORS' ragdoll and world, limp like a dead one (see seated()).
            // A native add claims it as for any owner; it is let go without
            // removal out of range, and removed if the actor recovers.
            if(slot.limpWhenDown) {
                const auto index=static_cast<std::size_t>(&slot-_owned.data());
                const bool down=downed(actor.get());
                if(down&&!limp[index].load(std::memory_order_relaxed)){limp[index].store(true,std::memory_order_release);restoreWeight(index);restoreJoints(index);spdlog::info("Active ragdoll limp: actor={:08X} died or passed out while seated or in a special idle",slot.form);}
                if(limp[index].load(std::memory_order_relaxed)) {
                    if(!published(slot.manager)){release(slot,false,"native ragdoll");continue;}
                    if(!down){release(slot,true,"recovered");continue;}
                    if(distanceSquared(actor->GetPosition(),frame.hmdPosition)>kNearRetainGame*kNearRetainGame)release(slot,false,"out of range (limp)");
                    continue;
                }
            }
            // Native death and knockdown ragdolls belong to the engine, which
            // also removes the ragdoll after get-up. Death is seen here before
            // the engine's death ragdoll is added: SCISSORS' own is removed now
            // (release removes only while SCISSORS still holds the owner), never
            // left in the world undriven for the native add to find.
            if(actor->IsDead(false)) {
                const auto moving=rootVelocities[static_cast<std::size_t>(&slot-_owned.data())].load(std::memory_order_relaxed);
                noteDeath(actor->GetHandle(),slot.form,{bitsFloat(static_cast<std::uint32_t>(moving)),bitsFloat(static_cast<std::uint32_t>(moving>>32)),0.0f});
                release(slot,true,"dead");continue;
            }
            // release() empties the slot: the form is kept for the block.
            const auto form=slot.form;
            if(knocked(actor.get())||!published(slot.manager)) {
                // A driver reset (the actor waking up, leaving a sit) leaves no native ragdoll
                // in the world: the next scan can take him again, or his limbs stay keyframed
                // and ungrabbable for the whole block, right after the blow that woke him.
                const auto site=handBackSite[static_cast<std::size_t>(&slot-_owned.data())].load(std::memory_order_relaxed);
                const bool reset=!knocked(actor.get())&&std::find(std::begin(kNativeResetCalls),std::end(kNativeResetCalls),static_cast<std::uintptr_t>(site))!=std::end(kNativeResetCalls);
                release(slot,false,"native ragdoll");block(form,reset?kDiscoverySeconds:kBlockSeconds);continue;
            }
            RE::BSTSmartPointer<RE::BSAnimationGraphManager> holder;
            const auto graphs=actor->GetAnimationGraphManagerImpl(holder)&&holder&&reinterpret_cast<std::uintptr_t>(holder.get())==slot.manager?graphsOf(holder.get()):Graphs{};
            bool same=!graphs.unsupported&&graphs.count==slot.graphCount;
            for(std::uint32_t i=0;same&&i<slot.graphCount;++i)same=graphs.graphs[i]==slot.graphs[i]&&graphs.drivers[i]==slot.drivers[i];
            if(!same){release(slot,false,"graph changed");block(form,kBlockSeconds);continue;}
            // Every manager set-world hands the actor back first; a graph that
            // lost its world here was changed some other way, and its ragdoll
            // can no longer be removed.
            const auto world=ownedWorlds[static_cast<std::size_t>(&slot-_owned.data())].load(std::memory_order_relaxed);
            bool kept=true;for(std::uint32_t i=0;kept&&i<slot.graphCount;++i)kept=read<std::uintptr_t>(graphs.graphs[i]+kGraphWorld)==world;
            if(!kept){spdlog::warn("Active ragdoll: actor={:08X} graph world changed outside the graph manager",form);release(slot,false,"graph world changed");block(form,kBlockSeconds);continue;}
            const auto position=actor->GetPosition();
            const float jumpX=position.x-slot.position.x,jumpY=position.y-slot.position.y,jumpZ=position.z-slot.position.z;
            slot.position=position;
            if(jumpX*jumpX+jumpY*jumpY+jumpZ*jumpZ>kWarpGame*kWarpGame){release(slot,true,"placed");continue;}
            const auto ownerSlot=static_cast<std::size_t>(&slot-_owned.data());
            ownerScales[ownerSlot].store(usableScale(actor->Get3D()),std::memory_order_relaxed);
            gripArmed[ownerSlot].store(actor->GetWeaponMagicDrawn(),std::memory_order_relaxed);
            if(const auto* root3D=actor->Get3D()) {
                auto& rootFrame=rootFrames[ownerSlot];
                for(std::size_t r=0;r<3;++r)for(std::size_t c=0;c<3;++c)rootFrame.rotate[r*3+c].store(root3D->world.rotate.entry[r][c],std::memory_order_relaxed);
                rootFrame.scale.store(root3D->world.scale,std::memory_order_relaxed);
            }
            // Trace: the drawn grip read back from the hand nodes the scene shows.
            if(auto& relation=gripRelations[ownerSlot];tracing.load(std::memory_order_relaxed)&&relation.valid.load(std::memory_order_acquire)) {
                const auto* right=reinterpret_cast<const RE::NiAVObject*>(nodeTurns[ownerSlot*kTurnBones+0].node.load(std::memory_order_acquire));
                const auto* left=reinterpret_cast<const RE::NiAVObject*>(nodeTurns[ownerSlot*kTurnBones+kTurnLeftHand].node.load(std::memory_order_acquire));
                if(right&&left&&right->world.scale>0.0f) {
                    const auto local=math::worldVectorToLocal(right->world,left->world.translate-right->world.translate);
                    const auto xy=relation.xy.load(std::memory_order_relaxed);
                    const float dx=local.x-bitsFloat(static_cast<std::uint32_t>(xy)),dy=local.y-bitsFloat(static_cast<std::uint32_t>(xy>>32)),dz=local.z-bitsFloat(relation.z.load(std::memory_order_relaxed));
                    raisePeak(gripPeaks[ownerSlot].nodes,std::sqrt(dx*dx+dy*dy+dz*dz)*kCentimetresPerGame);
                }
            }
            publishFollow(ownerSlot,delta>0.0f?std::sqrt(jumpX*jumpX+jumpY*jumpY)/delta:0.0f);
            if(delta>0.0f) {
                const auto last=rootVelocities[ownerSlot].load(std::memory_order_relaxed);
                const float lastX=bitsFloat(static_cast<std::uint32_t>(last)),lastY=bitsFloat(static_cast<std::uint32_t>(last>>32));
                rootVelocities[ownerSlot].store(packFloats(lastX+(jumpX/delta-lastX)*kRootVelocitySmoothing,lastY+(jumpY/delta-lastY)*kRootVelocitySmoothing),std::memory_order_relaxed);
            }
            slot.travelled+=std::sqrt(jumpX*jumpX+jumpY*jumpY);
            slot.turned+=std::fabs(std::remainder(actor->data.angle.z-slot.heading,6.2831853f));slot.heading=actor->data.angle.z;
            const float retain=slot.limpWhenDown?kNearRetainGame:kRetainGame;
            if(distanceSquared(position,frame.hmdPosition)>retain*retain){release(slot,true,"out of range");continue;}
            if(!slot.weightless&&slot.liftTries<kLiftTries&&havokHere) {
                slot.weightless=liftWeight(api.havok,actor.get(),ownerSlot);
                if(!slot.weightless&&++slot.liftTries==kLiftTries)spdlog::warn("Active ragdoll: actor={:08X} still has bodies that would not go weightless after {} updates: {}",form,kLiftTries,havok::physics::toString(lastLiftRefusal));
            }
            if(!slot.jointsWide&&!limp[ownerSlot].load(std::memory_order_relaxed))slot.jointsWide=widenJoints(actor.get(),slot.drivers[0],frame.world,frame.havokToGame,ownerSlot);
            publishLimbs(api,slot,actor.get());
            if(tracing.load(std::memory_order_relaxed))reportMappers(slot.drivers[0]);
            // A body that got under the floor cannot climb back through it, and the drive
            // only knots its joints trying (a market NPC stayed 76 cm off for 80 seconds), so
            // he is taken out and seated again on his animation. Logged: each one is a fault
            // to find the cause of, never the plan.
            if(havokHere&&(slot.lostCheck-=delta)<=0.0f) {
                slot.lostCheck=kLostCheckSeconds;
                RagdollSkeleton skeleton{};havok::BodySample pelvis{};
                if(ragdollSkeleton(actor.get(),skeleton)&&skeleton.count&&api.havok.read(skeleton.bodies[0],pelvis)) {
                    const auto apart=pelvis.world.translate-position;
                    const float away=std::sqrt(apart.x*apart.x+apart.y*apart.y);
                    slot.lostSeconds=apart.z<kLostBelowGame||away>kLostAwayGame?slot.lostSeconds+kLostCheckSeconds:0.0f;
                    if(slot.lostSeconds>=kLostSeconds) {
                        spdlog::warn("Active ragdoll: actor={:08X} lost his body, pelvis {:.0f} units over his root and {:.0f} from it: seating it again",form,apart.z,away);
                        release(slot,true,"body lost");block(form,kReseatSeconds);continue;
                    }
                }
            }
        }
        _discovery-=delta;
        if(_discovery<=0){discover(api,frame);_discovery=kDiscoverySeconds;}
        for(auto& slot:_owned)if(slot.form&&!slot.limbsKnown)if(auto actor=slot.handle.get())publishLimbs(api,slot,actor.get());
        publishStaticPass(api,true);
        if((_scanReport-=delta)<=0) {
            std::int32_t motionEntries=-1;
            if(havokHere) {
                const havok::physics::WorldReadGuard guard{api.havok.module(),api.havok.world()};
                motionEntries=havok::physics::BodyGravityApi{api.havok.module(),api.havok.world()}.motionPropertiesCount(guard);
            }
            if(_scan.seen)spdlog::info("Active ragdoll scan: seen={} heavy={} unknown={} knocked={} blocked={} outOfReach={} farIdle={} nearest={:08X} at {:.0f} units motionEntries={}",
                _scan.seen,_scan.heavy,_scan.unknown,_scan.knocked,_scan.blocked,_scan.outOfReach,_scan.farIdle,_scan.nearestForm,_scan.nearest>=0?std::sqrt(_scan.nearest):-1.0f,motionEntries);
            _scan={};_scanReport=5.0f;
        }
        _logInterval-=delta;
        if(_logInterval<=0) {
            std::size_t owned=0;for(const auto& slot:_owned)owned+=slot.form!=0;
            profile::ragdolls.store(static_cast<std::uint32_t>(owned),std::memory_order_relaxed);
            const auto calls=driveCalls.exchange(0,std::memory_order_relaxed);
            if(owned||calls)spdlog::debug("Active ragdoll: owned={} handedBack={} driveCalls={} forced={} native={} rejected={} driveThread={} updateThread={}",owned,
                handedBack.exchange(0,std::memory_order_relaxed),calls,
                forcedCalls.exchange(0,std::memory_order_relaxed),nativeCalls.exchange(0,std::memory_order_relaxed),rejectedCalls.exchange(0,std::memory_order_relaxed),
                driveThread.load(std::memory_order_relaxed),GetCurrentThreadId());
            const auto steps=loosenedSteps.exchange(0,std::memory_order_relaxed),mismatches=looseMismatches.exchange(0,std::memory_order_relaxed);
            if(steps||mismatches)spdlog::info("Active ragdoll loosening: steps={} paletteMismatches={}",steps,mismatches);
            const auto limitedDrives=limitDrives.exchange(0,std::memory_order_relaxed),noAccess=limitNoAccess.exchange(0,std::memory_order_relaxed);
            if(limitedDrives||noAccess)spdlog::info("Active ragdoll force limit: drives={} bodiesChanged={} cutLinear={} cutAngular={} peak={:.1f}x muscle={:.0f}N noAccess={} refused={}",
                limitedDrives,limitChanged.exchange(0,std::memory_order_relaxed),limitLinear.exchange(0,std::memory_order_relaxed),limitAngular.exchange(0,std::memory_order_relaxed),
                limitPeak.exchange(0.0f,std::memory_order_relaxed),Configuration::instance().tuning(config::Number::MuscleForce),noAccess,limitRefused.exchange(0,std::memory_order_relaxed));
            if(tracing.load(std::memory_order_relaxed)&&worstCut.ratio.load(std::memory_order_relaxed)>0.0f)
                spdlog::info("Ragdoll force cuts: over 1-2x={} 2-5x={} 5-20x={} 20x+={} against={} along={} worst: {:.1f}x bone={} mass={:.1f}kg {} before={:.2f} asked={:.2f}",
                    cutBands[0].exchange(0,std::memory_order_relaxed),cutBands[1].exchange(0,std::memory_order_relaxed),cutBands[2].exchange(0,std::memory_order_relaxed),
                    cutBands[3].exchange(0,std::memory_order_relaxed),cutsAgainst.exchange(0,std::memory_order_relaxed),cutsAlong.exchange(0,std::memory_order_relaxed),
                    worstCut.ratio.exchange(0.0f,std::memory_order_relaxed),worstCut.bone.load(std::memory_order_relaxed),worstCut.mass.load(std::memory_order_relaxed),
                    worstCut.angular.load(std::memory_order_relaxed)?"angular":"linear",worstCut.before.load(std::memory_order_relaxed),worstCut.asked.load(std::memory_order_relaxed));
            if(tracing.load(std::memory_order_relaxed)) {
                std::string sites;
                for(auto& site:driveSites)if(const auto rva=site.rva.load(std::memory_order_relaxed))
                    sites+=fmt::format(" {:X}: inside={} outside={} unknown={} writeLockHeld={}",0x140000000u+rva,site.inside.exchange(0,std::memory_order_relaxed),
                        site.outside.exchange(0,std::memory_order_relaxed),site.unknown.exchange(0,std::memory_order_relaxed),site.lockOwned.exchange(0,std::memory_order_relaxed));
                if(!sites.empty())spdlog::info("Active ragdoll drive sites (first graphs, per second):{}",sites);
            }
            const auto footRuns=footIkRuns.exchange(0,std::memory_order_relaxed),footMoved=footIkMoved.exchange(0,std::memory_order_relaxed);
            if(footRuns&&tracing.load(std::memory_order_relaxed))spdlog::info("Active ragdoll foot IK: runs={} moved={}",footRuns,footMoved);
            const auto moves=steeredMoves.exchange(0,std::memory_order_relaxed),posed=poseSteps.exchange(0,std::memory_order_relaxed),
                rejected=poseRejected.exchange(0,std::memory_order_relaxed),attacks=refusedAttacks.exchange(0,std::memory_order_relaxed),
                passed=passedAttacks.exchange(0,std::memory_order_relaxed),walked=walkWrites.exchange(0,std::memory_order_relaxed);
            if(moves||posed||rejected||attacks||passed||walked)spdlog::info("Active ragdoll reactions: steeredMoves={} posedSteps={} poseRejected={} attacksRefused={} attacksPassed={} walkTold={}",
                moves,posed,rejected,attacks,passed,walked);
            _logInterval=1.0f;
        }
        if(tracing.load(std::memory_order_relaxed)&&(_jointReport-=delta)<=0) {
            _jointReport=2.0f;
            for(const auto& slot:_owned)if(slot.form)if(auto actor=slot.handle.get())reportJoints(api,frame,actor.get(),slot.drivers[0],slot.form);
        }
        if(tracing.load(std::memory_order_relaxed))reportTracking(frame,delta);
    }
    // Under telemetry, the main bones' nodes of the nearest NPCs in the root's frame,
    // with the ragdoll off or on alike: what an A/B of one NPC is compared by.
    void Runtime::probeSkeletons(const ni::Frame& frame) {
        static constexpr const char* kProbeBones[]{"COM","Pelvis","SPINE1","SPINE2","Chest","Neck","Head",
            "LArm_Collarbone","LArm_UpperArm","LArm_ForeArm1","LArm_ForeArm3","LArm_Hand","LArm_Finger11",
            "RArm_Collarbone","RArm_UpperArm","RArm_ForeArm1","RArm_ForeArm3","RArm_Hand","RArm_Finger11",
            "LLeg_Thigh","LLeg_Calf","LLeg_Foot","LLeg_Toe1","RLeg_Thigh","RLeg_Calf","RLeg_Foot","RLeg_Toe1"};
        constexpr float kProbeReachGame=450.0f,kProbeSeconds=0.5f;
        if((_probeReport-=frame.deltaSeconds)>0)return;
        _probeReport=kProbeSeconds;
        auto* processes=RE::ProcessLists::GetSingleton();auto* player=RE::PlayerCharacter::GetSingleton();
        if(!processes||!player||!frame.hmdValid)return;
        const auto& handles=processes->highActorHandles;const auto total=(std::min)(handles.size(),256u);
        std::array<float,2> nearest{kProbeReachGame*kProbeReachGame,kProbeReachGame*kProbeReachGame};
        std::array<RE::NiPointer<RE::Actor>,2> probed{};
        for(decltype(handles.size()) i=0;i<total;++i) {
            auto actor=handles[i].get();
            if(!actor||actor.get()==player||actor->IsDeleted()||actor->IsDisabled()||actor->IsDead(false)||!actor->Get3D())continue;
            const float distance=distanceSquared(actor->GetPosition(),frame.hmdPosition);
            if(distance<nearest[0]){nearest[1]=nearest[0];probed[1]=probed[0];nearest[0]=distance;probed[0]=actor;}
            else if(distance<nearest[1]){nearest[1]=distance;probed[1]=actor;}
        }
        for(const auto& actor:probed) {
            if(!actor)continue;
            auto* root=actor->Get3D();
            std::array<RE::NiAVObject*,512> nodes{};nodes[0]=root;std::size_t pending=1;
            std::array<RE::NiAVObject*,std::size(kProbeBones)> found{};
            for(std::size_t cursor=0;cursor<pending;++cursor) {
                auto* node=nodes[cursor];
                if(const auto* name=node->name.c_str())for(std::size_t b=0;b<found.size();++b)if(!found[b]&&std::strcmp(name,kProbeBones[b])==0){found[b]=node;break;}
                if(auto* branch=node->IsNode()) {
                    const auto& children=branch->GetRuntimeData().children;
                    for(std::size_t c=0;c<children.size()&&pending<nodes.size();++c)
                        if(auto* child=children[static_cast<std::uint16_t>(c)].get();child&&!decals::isDecalNode(child))nodes[pending++]=child;
                }
            }
            std::string row;
            for(std::size_t b=0;b<found.size();++b) {
                if(!found[b])continue;
                const auto local=math::worldPointToLocal(root->world,found[b]->world.translate);
                // The node's own x and y axes, in the root's frame (world rotation rows).
                const auto axis=[&](std::size_t r){const auto& m=found[b]->world.rotate;const auto& q=root->world.rotate;
                    return RE::NiPoint3{m.entry[r][0]*q.entry[0][0]+m.entry[r][1]*q.entry[0][1]+m.entry[r][2]*q.entry[0][2],
                        m.entry[r][0]*q.entry[1][0]+m.entry[r][1]*q.entry[1][1]+m.entry[r][2]*q.entry[1][2],
                        m.entry[r][0]*q.entry[2][0]+m.entry[r][1]*q.entry[2][1]+m.entry[r][2]*q.entry[2][2]};};
                const auto ax=axis(0),ay=axis(1);
                row+=fmt::format(" {}:{:.1f},{:.1f},{:.1f}:{:.3f},{:.3f},{:.3f}:{:.3f},{:.3f},{:.3f}",kProbeBones[b],local.x,local.y,local.z,ax.x,ax.y,ax.z,ay.x,ay.y,ay.z);
            }
            const auto position=actor->GetPosition();
            spdlog::info("Skeleton probe: actor={:08X} owned={} dist={:.0f} root={:.1f},{:.1f},{:.1f},{:.3f}{}",actor->GetFormID(),owns(actor.get()),std::sqrt(distanceSquared(position,frame.hmdPosition)),position.x,position.y,position.z,actor->data.angle.z,row);
        }
    }
    namespace {
        // Trace evidence for limbs seen to wiggle while their bodies and their mapped pose
        // hold still: the scene nodes themselves, which are what is drawn. Per owner and
        // node, every Update: how far the node turned and moved in the root's frame since
        // the Update before. Update thread only.
        constexpr const char* kSceneBones[]{"Head","Chest","RArm_ForeArm1","RArm_Hand","LArm_Hand","RArm_Finger21","RLeg_Calf","RLeg_Foot","LLeg_Foot","RLeg_Toe1"};
        constexpr std::size_t kSceneBoneCount=std::size(kSceneBones);
        struct SceneProbe {
            std::uintptr_t root{};std::array<RE::NiAVObject*,kSceneBoneCount> nodes{};
            std::array<RE::NiMatrix3,kSceneBoneCount> turn{};std::array<RE::NiPoint3,kSceneBoneCount> at{};bool valid{};
            std::array<float,kSceneBoneCount> peakTurn{},sumTurn{},peakMove{};std::uint32_t frames{};
        };
        std::array<SceneProbe,Runtime::kActorCapacity> sceneProbes{};
        // The nodes go with the 3D they were found in: a released owner's are never read again.
        void forgetScene(std::size_t index) noexcept {sceneProbes[index]={};}
        void probeScene(std::size_t index,RE::NiAVObject* root) {
            auto& probe=sceneProbes[index];
            if(probe.root!=reinterpret_cast<std::uintptr_t>(root)) {
                probe={};probe.root=reinterpret_cast<std::uintptr_t>(root);
                std::array<RE::NiAVObject*,512> nodes{};nodes[0]=root;std::size_t pending=1;
                for(std::size_t cursor=0;cursor<pending;++cursor) {
                    auto* node=nodes[cursor];
                    if(const auto* name=node->name.c_str())
                        for(std::size_t b=0;b<kSceneBoneCount;++b)if(!probe.nodes[b]&&std::strcmp(name,kSceneBones[b])==0)probe.nodes[b]=node;
                    if(auto* branch=node->IsNode()) {
                        const auto& children=branch->GetRuntimeData().children;
                        for(std::size_t i=0;i<children.size()&&pending<nodes.size();++i)
                            if(auto* child=children[static_cast<std::uint16_t>(i)].get();child&&!decals::isDecalNode(child))nodes[pending++]=child;
                    }
                }
            }
            const auto& q=root->world.rotate;
            for(std::size_t b=0;b<kSceneBoneCount;++b) {
                const auto* node=probe.nodes[b];
                if(!node)continue;
                const auto& m=node->world.rotate;
                RE::NiMatrix3 relative{};
                for(int r=0;r<3;++r)for(int c=0;c<3;++c)relative.entry[r][c]=m.entry[r][0]*q.entry[c][0]+m.entry[r][1]*q.entry[c][1]+m.entry[r][2]*q.entry[c][2];
                const auto local=math::worldPointToLocal(root->world,node->world.translate);
                if(probe.valid) {
                    float trace=0.0f;
                    for(int r=0;r<3;++r)for(int c=0;c<3;++c)trace+=relative.entry[r][c]*probe.turn[b].entry[r][c];
                    const float angle=std::acos(std::clamp((trace-1.0f)*0.5f,-1.0f,1.0f))*57.29578f;
                    const float dx=local.x-probe.at[b].x,dy=local.y-probe.at[b].y,dz=local.z-probe.at[b].z;
                    const float move=std::sqrt(dx*dx+dy*dy+dz*dz)*kCentimetresPerGame;
                    if(std::isfinite(angle)){probe.peakTurn[b]=(std::max)(probe.peakTurn[b],angle);probe.sumTurn[b]+=angle;}
                    if(std::isfinite(move))probe.peakMove[b]=(std::max)(probe.peakMove[b],move);
                }
                probe.turn[b]=relative;probe.at[b]=local;
            }
            if(probe.valid)++probe.frames;
            probe.valid=true;
        }
    }
    void Runtime::reportTracking(const ni::Frame& frame,float delta) {
        for(auto& slot:_owned) {
            if(!slot.form)continue;
            auto actor=slot.handle.get();
            if(auto* root=actor&&actor->GetFormID()==slot.form?actor->Get3D():nullptr)probeScene(static_cast<std::size_t>(&slot-_owned.data()),root);
        }
        if((_trackingReport-=delta)>0)return;
        const float seconds=kTraceReportSeconds-_trackingReport;_trackingReport=kTraceReportSeconds;
        LARGE_INTEGER frequency{};QueryPerformanceFrequency(&frequency);
        for(auto& slot:_owned) {
            if(!slot.form)continue;
            const auto index=static_cast<std::size_t>(&slot-_owned.data());
            auto actor=slot.handle.get();auto* root=actor&&actor->GetFormID()==slot.form?actor->Get3D():nullptr;
            auto& trace=ownerTraces[index];
            if(!root||trace.busy.test_and_set(std::memory_order_acquire))continue;
            struct Row {std::int32_t bone{};float meanMove{},peakMove{},meanTurn{},peakTurn{},meanHeight{};};
            std::array<Row,kMaxPoseBones> rows{};std::size_t rowCount=0;float allMove=0.0f,allTurn=0.0f;
            for(std::int32_t i=0;i<trace.count&&i<static_cast<std::int32_t>(kMaxPoseBones);++i) {
                const auto& bone=trace.bones[static_cast<std::size_t>(i)];
                if(!bone.samples)continue;
                rows[rowCount++]={i,bone.sumMove/static_cast<float>(bone.samples),bone.peakMove,bone.sumTurn/static_cast<float>(bone.samples),bone.peakTurn,bone.sumHeight/static_cast<float>(bone.samples)};
                allMove+=rows[rowCount-1].meanMove;allTurn+=rows[rowCount-1].meanTurn;
            }
            // How far each traced bone's scene node sits from the pose the
            // bodies last reached, in the root's frame.
            std::array<RE::NiAVObject*,512> nodes{};nodes[0]=root;std::size_t pending=1;
            float nodeWorst=0.0f,nodeSum=0.0f;std::size_t nodeCount=0;const char* nodeName="";
            RE::NiAVObject* headNode{},*neckNode{};
            for(std::size_t cursor=0;cursor<pending;++cursor) {
                auto* node=nodes[cursor];
                if(const auto* name=node->name.c_str()){if(!headNode&&std::strcmp(name,"Head")==0)headNode=node;else if(!neckNode&&std::strcmp(name,"Neck")==0)neckNode=node;}
                if(const auto* name=node->name.c_str())for(std::size_t r=0;r<rowCount;++r) {
                    const auto* bone=boneName(trace.names,rows[r].bone);
                    if(!bone||_stricmp(name,bone)!=0)continue;
                    const auto& reached=trace.bones[static_cast<std::size_t>(rows[r].bone)];
                    const auto local=math::worldPointToLocal(root->world,node->world.translate);
                    const float dx=local.x-reached.x,dy=local.y-reached.y,dz=local.z-reached.z;
                    const float off=std::sqrt(dx*dx+dy*dy+dz*dz)*kCentimetresPerGame;
                    nodeSum+=off;++nodeCount;
                    if(off>nodeWorst){nodeWorst=off;nodeName=bone;}
                    break;
                }
                if(auto* branch=node->IsNode()) {
                    const auto& children=branch->GetRuntimeData().children;
                    for(std::size_t i=0;i<children.size()&&pending<nodes.size();++i)
                        if(auto* child=children[static_cast<std::uint16_t>(i)].get();child&&!decals::isDecalNode(child))nodes[pending++]=child;
                }
            }
            // Aim, reached pose and node of a few bones in the root's frame, with what
            // relates the model to the world: the frame a mismatch would hide in.
            {
                static constexpr const char* kFrameBones[]{"COM","SPINE2","Chest","Neck","Head","LArm_UpperArm","LLeg_Foot"};
                std::string frames;
                for(const auto* wanted:kFrameBones) {
                    const RE::NiAVObject* node=nullptr;
                    for(std::size_t cursor=0;cursor<pending&&!node;++cursor)if(const auto* name=nodes[cursor]->name.c_str();name&&std::strcmp(name,wanted)==0)node=nodes[cursor];
                    for(std::int32_t i=0;i<trace.count&&i<static_cast<std::int32_t>(kMaxPoseBones);++i) {
                        const auto* bone=boneName(trace.names,i);
                        if(!bone||std::strcmp(bone,wanted)!=0)continue;
                        const auto& row=trace.bones[static_cast<std::size_t>(i)];
                        const auto local=node?math::worldPointToLocal(root->world,node->world.translate):RE::NiPoint3{};
                        // The turn between the reached pose and the node, by how far each of the
                        // node's x and y axes (rows, in the root's frame) leaves the pose's.
                        const auto nodeOff=[&](std::size_t r,pose_math::Vec poseAxis) {
                            if(!node)return 0.0f;
                            const auto& m=node->world.rotate;const auto& q=root->world.rotate;
                            const pose_math::Vec axis{m.entry[r][0]*q.entry[0][0]+m.entry[r][1]*q.entry[0][1]+m.entry[r][2]*q.entry[0][2],
                                m.entry[r][0]*q.entry[1][0]+m.entry[r][1]*q.entry[1][1]+m.entry[r][2]*q.entry[1][2],
                                m.entry[r][0]*q.entry[2][0]+m.entry[r][1]*q.entry[2][1]+m.entry[r][2]*q.entry[2][2]};
                            return std::acos(std::clamp(pose_math::dot(axis,pose_math::rotate(row.turn,poseAxis)),-1.0f,1.0f))*57.29578f;
                        };
                        frames+=fmt::format(" {} aim={:.1f},{:.1f},{:.1f} reached={:.1f},{:.1f},{:.1f} node={:.1f},{:.1f},{:.1f} turn={:.1f} nodeOff={:.1f},{:.1f}",wanted,row.aimX,row.aimY,row.aimZ,row.x,row.y,row.z,local.x,local.y,local.z,
                            row.samples?row.sumTurn/static_cast<float>(row.samples):0.0f,nodeOff(0,{1.0f,0.0f,0.0f}),nodeOff(1,{0.0f,1.0f,0.0f}));
                        break;
                    }
                }
                const auto& model=trace.worldFromModel;
                spdlog::info("Ragdoll frames: actor={:08X} rootScale={:.3f} root={:.1f},{:.1f},{:.1f} worldFromModel={:.1f},{:.1f},{:.1f} scale={:.3f},{:.3f},{:.3f}{}",slot.form,root->world.scale,
                    root->world.translate.x,root->world.translate.y,root->world.translate.z,model[0],model[1],model[2],model[8],model[9],model[10],frames);
            }
            // The neck's length now, in scene nodes: the head node is written from
            // its body, the neck node from the pose.
            float neckLength=0.0f;
            if(headNode&&neckNode) {
                const float x=headNode->world.translate.x-neckNode->world.translate.x,y=headNode->world.translate.y-neckNode->world.translate.y,z=headNode->world.translate.z-neckNode->world.translate.z;
                neckLength=std::sqrt(x*x+y*y+z*z)*kCentimetresPerGame;
            }
            std::sort(rows.begin(),rows.begin()+static_cast<std::ptrdiff_t>(rowCount),[](const Row& a,const Row& b){return a.meanMove>b.meanMove;});
            std::string worst;
            for(std::size_t r=0;r<rowCount&&r<4;++r) {
                const auto* name=boneName(trace.names,rows[r].bone);
                worst+=fmt::format(" {} {:.1f}/{:.1f}cm {:.0f}/{:.0f}deg z{:+.1f}",name?name:"?",rows[r].meanMove,rows[r].peakMove,rows[r].meanTurn,rows[r].peakTurn,rows[r].meanHeight);
            }
            const auto samples=trace.samples;
            trace.samples=0;trace.bones.fill({});
            trace.busy.clear(std::memory_order_release);
            const auto toMs=1000.0/static_cast<double>(frequency.QuadPart);
            const auto gap=static_cast<double>(traceMaxGap[index].exchange(0,std::memory_order_relaxed))*toMs;
            const auto position=actor->GetPosition();
            const auto drives=traceDrives[index].exchange(0,std::memory_order_relaxed),maps=traceMaps[index].exchange(0,std::memory_order_relaxed);
            const auto partial=tracePartial[index].exchange(0,std::memory_order_relaxed),noMap=traceNoMap[index].exchange(0,std::memory_order_relaxed),noTrack=traceNoTrack[index].exchange(0,std::memory_order_relaxed),noOutput=traceNoOutput[index].exchange(0,std::memory_order_relaxed);
            const auto spanCalls=maps+noMap+noTrack+noOutput;
            const auto spanSum=static_cast<double>(traceSpanSum[index].exchange(0,std::memory_order_relaxed))*toMs,spanPeak=static_cast<double>(traceSpanPeak[index].exchange(0,std::memory_order_relaxed))*toMs;
            // A window with few samples holds an old pose: no node comparison.
            const bool nodeFresh=static_cast<float>(samples)>=seconds*20.0f;
            // Off the player's heading: left of the view is negative.
            auto* player=RE::PlayerCharacter::GetSingleton();
            const float bearing=player?std::remainder(std::atan2(position.x-frame.hmdPosition.x,position.y-frame.hmdPosition.y)-player->data.angle.z,6.2831853f)*57.29578f:0.0f;
            spdlog::info("Ragdoll tracking: actor={:08X} dist={:.0f} bearing={:.0f} speed={:.0f} turn={:.0f}deg/s drives={:.0f}/s maps={:.0f}/s partial={:.0f}/s noMap={:.0f}/s noTrack={} noOutput={} poseBones={}/{} forced={:.0f}/s poseReady={} span={:.2f}/{:.2f}ms gap={:.0f}ms attacks={} refused={} steered={} samples={} bones={} mean={:.1f}cm/{:.1f}deg node={:.1f}cm(worst {} {:.1f}) worst:{} neck={:.1f}cm neckPeaks: bend={:.0f}deg headBend={:.0f}deg stretch={:.1f}cm",
                slot.form,std::sqrt(distanceSquared(position,frame.hmdPosition)),bearing,slot.travelled/seconds,slot.turned/seconds*57.29578f,
                static_cast<float>(drives)/seconds,static_cast<float>(maps)/seconds,static_cast<float>(partial)/seconds,static_cast<float>(noMap)/seconds,noTrack,noOutput,
                tracePoseBones[index].load(std::memory_order_relaxed),traceRigBones[index].load(std::memory_order_relaxed),static_cast<float>(traceForced[index].exchange(0,std::memory_order_relaxed))/seconds,
                poseSkeleton[index].load(std::memory_order_relaxed)!=0,spanCalls?spanSum/spanCalls:0.0,spanPeak,gap,
                traceAttacks[index].exchange(0,std::memory_order_relaxed),traceRefused[index].exchange(0,std::memory_order_relaxed),steered[index].load(std::memory_order_relaxed),
                samples,rowCount,rowCount?allMove/static_cast<float>(rowCount):0.0f,rowCount?allTurn/static_cast<float>(rowCount):0.0f,
                nodeFresh&&nodeCount?nodeSum/static_cast<float>(nodeCount):0.0f,nodeFresh?nodeName:"",nodeFresh?nodeWorst:0.0f,worst,neckLength,
                bitsFloat(traceNeckBend[index].exchange(0,std::memory_order_relaxed)),bitsFloat(traceHeadBend[index].exchange(0,std::memory_order_relaxed)),
                bitsFloat(traceNeckStretch[index].exchange(0,std::memory_order_relaxed)));
            {
                std::string turns;
                for(std::size_t b=0;b<kTurnChest;++b) {
                    auto& peaks=turnPeaks[index*kTurnChest+b];
                    const auto take=[](std::atomic<std::uint32_t>& value){return bitsFloat(value.exchange(0,std::memory_order_relaxed));};
                    turns+=fmt::format(" {} turn={:.0f} step={:.1f} animationStep={:.1f} simulatedStep={:.1f} bodyStep={:.1f} nodeStep={:.1f} loose={:.2f}",kTurnBoneNames[b],take(peaks.turn),take(peaks.step),
                        take(peaks.animation),take(peaks.simulated),take(peaks.body),take(peaks.node),take(peaks.loose));
                }
                spdlog::info("Ragdoll node turns: actor={:08X} peaks in degrees{}",slot.form,turns);
            }
            {
                auto& grip=gripPeaks[index];
                const auto take=[](std::atomic<std::uint32_t>& value){return bitsFloat(value.exchange(0,std::memory_order_relaxed));};
                const auto gripSamples=grip.samples.exchange(0,std::memory_order_relaxed),apart=grip.apart.exchange(0,std::memory_order_relaxed);
                const float gripGap=take(grip.gap),gripTurn=take(grip.turn),rightLag=take(grip.right),leftLag=take(grip.left),armLoose=take(grip.loose);
                const auto held=grip.held.exchange(0,std::memory_order_relaxed),broken=grip.broken.exchange(0,std::memory_order_relaxed);
                const float drawnGap=take(grip.drawn),ikMoved=take(grip.moved),nodeGap=take(grip.nodes),handSpan=take(grip.span);
                const auto ikPartial=grip.partial.exchange(0,std::memory_order_relaxed),shortReach=grip.shortReach.exchange(0,std::memory_order_relaxed),unarmed=grip.unarmed.exchange(0,std::memory_order_relaxed),drawnApart=grip.drawnApart.exchange(0,std::memory_order_relaxed),drawnFar=grip.drawnFar.exchange(0,std::memory_order_relaxed);
                if(gripSamples)spdlog::info("Ragdoll grip: actor={:08X} combat={} drawn={} samples={} apart={} held={} letGo={} partial={} unarmed={} short={} drawnApart={} drawnFar={} peaks: gap={:.1f}cm turn={:.0f}deg rightLag={:.1f}cm leftLag={:.1f}cm loose={:.2f} drawnGap={:.1f}cm ikMoved={:.1f}cm nodeGap={:.1f}cm span={:.1f}cm",
                    slot.form,actor->IsInCombat(),actor->GetWeaponMagicDrawn(),gripSamples,apart,held,broken,ikPartial,unarmed,shortReach,drawnApart,drawnFar,gripGap,gripTurn,rightLag,leftLag,armLoose,drawnGap,ikMoved,nodeGap,handSpan);
            }
            {
                auto& probe=sceneProbes[index];std::string scene;
                for(std::size_t b=0;b<kSceneBoneCount;++b)if(probe.nodes[b])
                    scene+=fmt::format(" {} turn={:.1f}/{:.2f} move={:.1f}",kSceneBones[b],probe.peakTurn[b],probe.frames?probe.sumTurn[b]/static_cast<float>(probe.frames):0.0f,probe.peakMove[b]);
                spdlog::info("Ragdoll scene nodes: actor={:08X} frames={} per frame in the root's frame, turn peak/mean degrees, move peak cm:{}",slot.form,probe.frames,scene);
                probe.peakTurn={};probe.sumTurn={};probe.peakMove={};probe.frames=0;
            }
            {
                const auto late=traceRouteLate[index].exchange(0,std::memory_order_relaxed),early=traceRouteEarly[index].exchange(0,std::memory_order_relaxed);
                const auto moves=traceMoves[index].exchange(0,std::memory_order_relaxed),milli=traceMoveMilli[index].exchange(0,std::memory_order_relaxed);
                const auto deferred=traceDeferred[index].exchange(0,std::memory_order_relaxed);
                spdlog::info("Ragdoll locomotion: actor={:08X} routeAnimationDriven={:.0f}/s routeEarly={:.0f}/s moves={:.0f}/s (late, deferred {:.0f}/s) meanStep={:.3f} units speed={:.0f}",
                    slot.form,static_cast<float>(late)/seconds,static_cast<float>(early)/seconds,static_cast<float>(moves)/seconds,static_cast<float>(deferred)/seconds,
                    moves?static_cast<double>(milli)/1000.0/moves:0.0,slot.travelled/seconds);
            }
            slot.travelled=0.0f;slot.turned=0.0f;
        }
    }
}
