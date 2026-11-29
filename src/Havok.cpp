#include "Havok.h"
#include <ROCK/TransformMath.h>
#include <RPS/Runtime/BodyAccess.h>
#include <RPS/Runtime/Memory.h>
#include <RPS/Runtime/NativeReference.h>
#include <RPS/Runtime/WorldAccess.h>
#include <RE/Bethesda/TESObjectREFRs.h>
#include <RE/NetImmerse/NiCollisionObject.h>
#include <REL/Relocation.h>
#include <spdlog/spdlog.h>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>

namespace scissors::havok {
    namespace {
        // FO4VR 1.2.72 entries called directly, verified at load. Disassembly
        // checked in ghidra_fo4vr: DriveToKeyFrame converts the transform,
        // runs the native hard-keyframe solve and sets (or, past the motion's
        // speed cap, teleports) the body; FindReferenceFor3D walks a node to
        // its owning reference (the entry ROCK used for the same lookup).
        constexpr std::uintptr_t kDriveToKeyFrame=0x1E086E0;
        constexpr std::array<std::uint8_t,19> kDriveToKeyFramePrologue{
            0x48,0x89,0x54,0x24,0x10,0x53,0x56,0x57,0x41,0x54,0x41,0x57,0x48,0x81,0xEC,0x90,0x00,0x00,0x00};
        constexpr std::uintptr_t kFindReferenceFor3D=0x3F0890;
        constexpr std::array<std::uint8_t,10> kFindReferencePrologue{0x48,0x89,0x5C,0x24,0x08,0x48,0x89,0x74,0x24,0x10};
        // NiCollisionObject::sceneObject (CommonLib asserts the 0x18 layout).
        constexpr std::ptrdiff_t kCollisionObjectSceneObject=0x10;
        // hknpShape user data, whose low half is the shape's collision sound
        // material: 141E14A60 (the material the engine's impact sounds ask a
        // shape for) returns it for a simple shape (MOV EAX,[RCX+0x18] at
        // 141E14A88) and for a compound's leaf that carries none (141E14C61).
        constexpr std::ptrdiff_t kShapeUserData=0x18;

        // hknpWorld::setBodyShape(world, body id, shape), and the engine-wide
        // flag it and body creation read before they count shape references.
        constexpr std::uintptr_t kSetBodyShape=0x153AC70,kShapesReferenceCounted=0x386601E;
        constexpr std::array<std::uint8_t,10> kSetBodyShapePrologue{0x48,0x89,0x5C,0x24,0x18,0x48,0x89,0x6C,0x24,0x20};

        using DriveToKeyFrame=std::uint64_t(*)(void*,const physics::Transform*,float);
        using FindReference=RE::TESObjectREFR*(*)(void*);
        using SetBodyShape=void(*)(void*,std::uint32_t,const void*);
        DriveToKeyFrame g_drive{};
        FindReference g_findReference{};
        SetBodyShape g_setBodyShape{};

        template<std::size_t N> bool prologue(std::uintptr_t rva,const std::array<std::uint8_t,N>& expected) {
            std::array<std::uint8_t,N> actual{};
            return RPS::Runtime::Memory::copyFrom(reinterpret_cast<const void*>(REL::Module::get().base()+rva),actual.data(),N)&&actual==expected;
        }
        void* sceneOwner(const void* collision) {
            void* owner{};
            return collision&&RPS::Runtime::Memory::read(static_cast<const std::byte*>(collision)+kCollisionObjectSceneObject,owner)?owner:nullptr;
        }
        bool finite(const physics::Transform& t){return t.finite();}
    }

    const char* toString(ReadFailure::Stage stage) {
        using Stage=ReadFailure::Stage;
        switch(stage) {
        case Stage::None:return "none";
        case Stage::Unbound:return "unbound";
        case Stage::Guard:return "read-guard";
        case Stage::Snapshot:return "snapshot";
        case Stage::SceneOwner:return "scene-owner";
        case Stage::Resolve:return "resolve";
        case Stage::Mismatch:return "body-mismatch";
        }
        return "unknown";
    }
    bool Runtime::initialize() {
        if(_initialized)return true;
        _module=RPS::Runtime::RuntimeModule::detect();
        if(!_module){spdlog::error("Havok runtime unavailable: executable status={}",static_cast<unsigned>(_module.status()));return false;}
        if(!prologue(kDriveToKeyFrame,kDriveToKeyFramePrologue)||!prologue(kFindReferenceFor3D,kFindReferencePrologue)) {
            spdlog::error("Havok native entry preflight failed; NPC bodies stay off");return false;
        }
        const auto base=REL::Module::get().base();
        g_drive=reinterpret_cast<DriveToKeyFrame>(base+kDriveToKeyFrame);
        g_findReference=reinterpret_cast<FindReference>(base+kFindReferenceFor3D);
        // Without it NPC limbs keep their native shapes; everything else runs.
        if(prologue(kSetBodyShape,kSetBodyShapePrologue))g_setBodyShape=reinterpret_cast<SetBodyShape>(base+kSetBodyShape);
        else spdlog::warn("hknpWorld::setBodyShape is not the known entry; ragdoll limbs keep their native shapes");
        _initialized=true;return true;
    }
    bool Runtime::bind(std::uintptr_t world,std::uintptr_t bhkWorld,float gameToHavok,float havokToGame) {
        if(!_initialized||!world||!bhkWorld||!std::isfinite(gameToHavok)||gameToHavok<=0||!std::isfinite(havokToGame)||havokToGame<=0) {
            _bound=false;return false;
        }
        if(!bodies.ready())bodies=physics::GeneratedBodyService(_module);
        auto* live=reinterpret_cast<void*>(world);
        if(live!=_world||!constraints.ready())constraints=physics::ConstraintService(_module,live);
        _world=live;_bhkWorld=reinterpret_cast<void*>(bhkWorld);_gameToHavok=gameToHavok;_havokToGame=havokToGame;
        (void)bodies.serviceOwnerThreadRetirements();
        if(constraints.retirementCount()) {
            physics::WorldWriteGuard guard(_module,_world);
            if(guard.active())(void)constraints.servicePendingRetirements(guard);
        }
        _bound=bodies.ready()&&constraints.ready();return _bound;
    }
    void Runtime::retireWorld() {
        if(_world&&constraints.ready()) {
            physics::WorldWriteGuard guard(_module,_world);
            if(guard.active())(void)constraints.servicePendingRetirements(guard);
            (void)constraints.shutdownAfterWorldLoss();
        }
        constraints={};
        // Bodies already left the world; their grace window keeps running on
        // the next world's completed steps.
        (void)bodies.serviceOwnerThreadRetirements();
        _world=nullptr;_bhkWorld=nullptr;_bound=false;
    }
    void Runtime::completedStep(){(void)bodies.serviceCompletedPhysicsSteps(1);}

    bool Runtime::read(std::uint32_t body,BodySample& out,ReadFailure* failure) const {
        out={};
        using Stage=ReadFailure::Stage;
        const auto fail=[&](Stage stage,std::uint8_t status=0){if(failure)*failure={stage,status};return false;};
        if(!_bound||body==kInvalidBody)return fail(Stage::Unbound);
        physics::WorldReadGuard guard(_module,_world);
        if(!guard.active())return fail(Stage::Guard);
        const auto snapshot=physics::snapshotBodyDuringSafeEpoch(_world,physics::BodyId{body});
        if(!snapshot.valid||snapshot.body.bodyId.value!=body||!snapshot.body.shapeAddress||!finite(snapshot.body.transform))return fail(Stage::Snapshot);
        auto* collision=reinterpret_cast<void*>(snapshot.body.userDataAddress);
        auto* owner=sceneOwner(collision);
        if(!owner)return fail(Stage::SceneOwner);
        const auto resolved=physics::resolveCollisionObjectBody(collision,owner,_world);
        if(!resolved)return fail(Stage::Resolve,static_cast<std::uint8_t>(resolved.status));
        if(resolved.bodyId.value!=body)return fail(Stage::Mismatch);
        const auto& native=snapshot.body;
        out.identity={body,native.motionIndex,native.userDataAddress,reinterpret_cast<std::uintptr_t>(owner),native.shapeAddress,native.collisionFilterInfo>>16};
        out.raw=native.transform;out.world=toGame(native.transform,_havokToGame);
        out.filter=native.collisionFilterInfo;out.flags=native.flags;out.island=native.deactivationIslandId;
        out.material=native.materialId;out.motionProperties=native.motionPropertiesId;
        if(const auto& motion=snapshot.motion;motion.valid) {
            const auto& v=motion.linearVelocity;const auto& c=motion.position;
            out.linearVelocity={v.x*_havokToGame,v.y*_havokToGame,v.z*_havokToGame};
            // hknpMotion keeps angular velocity in its own frame (ROCK's
            // RigidTargetFeedForward turns it to world the same way).
            const float q[4]{motion.orientation.x,motion.orientation.y,motion.orientation.z,motion.orientation.w};
            const float lengthSquared=q[0]*q[0]+q[1]*q[1]+q[2]*q[2]+q[3]*q[3];
            if(std::isfinite(lengthSquared)&&std::abs(lengthSquared-1.0f)<=0.01f) {
                namespace tm=rock::transform_math;
                const auto rotation=tm::transposeRotation(tm::havokQuaternionToNiRows<RE::NiMatrix3>(q));
                out.angularVelocity=tm::rotateLocalVectorToWorld(rotation,RE::NiPoint3{motion.angularVelocity.x,motion.angularVelocity.y,motion.angularVelocity.z});
            } else out.angularVelocity={std::numeric_limits<float>::quiet_NaN(),0.0f,0.0f};
            out.centerOfMass={c.x*_havokToGame,c.y*_havokToGame,c.z*_havokToGame};
            out.motionValid=std::isfinite(out.linearVelocity.x+out.linearVelocity.y+out.linearVelocity.z+
                out.angularVelocity.x+out.angularVelocity.y+out.angularVelocity.z+out.centerOfMass.x+out.centerOfMass.y+out.centerOfMass.z);
        }
        out.valid=true;return true;
    }
    const void* Runtime::retainShape(const ni::BodyIdentity& identity) const {
        if(!_bound||identity.body==kInvalidBody||!identity.shape)return nullptr;
        physics::WorldReadGuard guard(_module,_world);
        if(!guard.active())return nullptr;
        const auto snapshot=physics::snapshotBodyDuringSafeEpoch(_world,physics::BodyId{identity.body});
        if(!snapshot.valid||snapshot.body.bodyId.value!=identity.body||snapshot.body.shapeAddress!=identity.shape||
            snapshot.body.userDataAddress!=identity.collisionObject||snapshot.body.motionIndex!=identity.motion)return nullptr;
        const auto* shape=reinterpret_cast<const void*>(identity.shape);
        return RPS::Runtime::addHavokReference(shape)?shape:nullptr;
    }
    void Runtime::releaseShape(const void* shape){if(shape)(void)RPS::Runtime::releaseHavokReference(const_cast<void*>(shape));}
    std::uint32_t soundMaterial(std::uintptr_t shape) noexcept {
        std::uint32_t material{};
        return shape&&RPS::Runtime::Memory::read(reinterpret_cast<const std::byte*>(shape)+kShapeUserData,material)?material:0u;
    }
    void setSoundMaterial(void* shape,std::uint32_t material) noexcept {
        if(shape)(void)RPS::Runtime::Memory::write(static_cast<std::byte*>(shape)+kShapeUserData,std::uintptr_t{material});
    }
    bool Runtime::setBodyShape(std::uint32_t body,const void* shape,Reshaped reshaped) const {
        std::uint8_t counted{};
        if(!_bound||!g_setBodyShape||body==kInvalidBody||!shape||
            !RPS::Runtime::Memory::read(reinterpret_cast<const std::byte*>(REL::Module::get().base()+kShapesReferenceCounted),counted)||!counted)return false;
        physics::WorldWriteGuard guard(_module,_world);
        if(!guard.active())return false;
        const auto snapshot=physics::snapshotBodyDuringSafeEpoch(_world,physics::BodyId{body});
        if(!snapshot.valid||snapshot.body.bodyId.value!=body||!snapshot.body.shapeAddress)return false;
        g_setBodyShape(_world,body,shape);
        if(reshaped)reshaped(body,snapshot.body.shapeAddress,reinterpret_cast<std::uintptr_t>(shape));
        return true;
    }
    std::uint32_t Runtime::resolve(const RE::NiCollisionObject* collision,ReadFailure* failure) const {
        using Stage=ReadFailure::Stage;
        const auto fail=[&](Stage stage,std::uint8_t status=0){if(failure)*failure={stage,status};return kInvalidBody;};
        if(!_bound||!collision)return fail(Stage::Unbound);
        auto* object=const_cast<RE::NiCollisionObject*>(collision);
        auto* owner=sceneOwner(object);if(!owner)return fail(Stage::SceneOwner);
        physics::WorldReadGuard guard(_module,_world);
        if(!guard.active())return fail(Stage::Guard);
        const auto resolved=physics::resolveCollisionObjectBody(object,owner,_world);
        return resolved?resolved.bodyId.value:fail(Stage::Resolve,static_cast<std::uint8_t>(resolved.status));
    }
    RE::TESObjectREFR* Runtime::reference(const BodySample& body) const {
        return body.valid&&g_findReference&&body.identity.ownerNode?g_findReference(reinterpret_cast<void*>(body.identity.ownerNode)):nullptr;
    }
    bool Runtime::driveToKeyFrame(void* collisionObject,const physics::Transform& target,float seconds) const {
        return _bound&&g_drive&&collisionObject&&finite(target)&&std::isfinite(seconds)&&seconds>0.000001f&&seconds<=0.25f&&
            g_drive(collisionObject,&target,seconds)!=0;
    }

    bool OwnedBody::create(Runtime& runtime,const void* shape,std::uint32_t filter,std::uint16_t material,const physics::Transform& pose,const char* name) {
        retire(runtime);
        if(!runtime.ready()||!shape||!finite(pose))return false;
        physics::GeneratedBodyCreateError error{};
        _body=runtime.bodies.create({.hknpWorld=runtime.world(),.bhkWorld=runtime.bhkWorld(),.shape=shape,
            .collisionFilterInfo=filter,.materialId=material,.motionType=physics::GeneratedMotionType::Keyframed,.name=name},error);
        if(!_body.valid()) {
            spdlog::warn("SCISSORS body creation failed: {} ({})",name,physics::toString(error));return false;
        }
        if(!place(runtime,pose)){retire(runtime);return false;}
        return true;
    }
    void OwnedBody::retire(Runtime& runtime) {
        // Off the owner thread the framework queues the body for its owner.
        if(_body.valid()&&!runtime.bodies.retire(_body))_body=physics::GeneratedBody{};
    }
    bool OwnedBody::place(Runtime& runtime,const physics::Transform& pose) {
        if(!_body.valid()||!runtime.ready()||_body.hknpWorld()!=runtime.world()||!finite(pose))return false;
        physics::WorldWriteGuard guard(runtime.module(),runtime.world());
        const physics::Api api{runtime.module(),runtime.world()};
        return guard.active()&&api.setTransformDeferred(guard,_body.bodyId(),pose)&&
            api.setVelocityDeferred(guard,_body.bodyId(),{},{});
    }
    bool OwnedBody::drive(Runtime& runtime,const physics::Transform& pose,float seconds) {
        return _body.valid()&&_body.hknpWorld()==runtime.world()&&runtime.driveToKeyFrame(_body.collisionObject(),pose,seconds);
    }
    bool OwnedBody::filter(Runtime& runtime,std::uint32_t value) {
        if(!_body.valid()||!runtime.ready()||_body.hknpWorld()!=runtime.world())return false;
        physics::WorldWriteGuard guard(runtime.module(),runtime.world());
        return guard.active()&&physics::Api{runtime.module(),runtime.world()}.setCollisionFilterInfo(guard,_body.bodyId(),value);
    }
}
