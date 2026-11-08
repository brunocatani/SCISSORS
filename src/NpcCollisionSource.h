#pragma once
#include <ROCK/NativeInteraction.h>

namespace scissors::npc {
    namespace ni=rock::api::native_interaction;
    inline constexpr std::size_t kActorCapacity=8,kBodyCapacity=64;
    using SourceIdentity=ni::BodyIdentity;
    inline bool valid(const SourceIdentity& value) {
        return value.body!=ni::kInvalidBody&&value.motion&&value.motion!=ni::kInvalidBody&&
            value.collisionObject&&value.ownerNode&&value.shape;
    }
    // What a native limb body says about itself: identity, filter, body flags
    // and its deactivation island (-1 when it belongs to none).
    struct SourceState {
        SourceIdentity identity{};
        std::uint32_t filter{},flags{};
        std::int32_t presence{-1};
        // A moving limb body (hknp flags: 1 static, 2 dynamic, 4 keyframed).
        // Out of the world, bhkNPCollisionObject's update (0x141E09890) sets
        // the body from its bone every frame whether it is keyframed or not,
        // so a limb a removed ragdoll left dynamic still follows the pose.
        bool animatedLimb() const {
            const auto layer=filter&0x7F;
            return valid(identity)&&(layer==8||layer==33)&&(flags&3)==2&&!(flags&0x80000)&&!(filter&0x4000);
        }
        bool hasNativePresence() const {return presence!=-1||(flags&0x40000)!=0;}
        bool needsSupplement() const {return animatedLimb()&&!hasNativePresence();}
        bool canDrive(const SourceIdentity& expected) const {return needsSupplement()&&identity==expected;}
        template<class Sample> static SourceState from(const Sample& body){return {body.identity,body.filter,body.flags,body.island};}
    };
}
