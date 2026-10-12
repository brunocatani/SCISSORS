#pragma once
#include <ROCK/NativeInteraction.h>

namespace redux::npc {
    namespace ni=rock::api::native_interaction;
    inline constexpr std::size_t kActorCapacity=8,kBodyCapacity=64;
    using SourceIdentity=ni::BodyIdentity;
    inline bool valid(const SourceIdentity& value) {
        return value.body!=ni::kInvalidBody&&value.motion&&value.motion!=ni::kInvalidBody&&
            value.collisionObject&&value.ownerNode&&value.shape;
    }
    inline ni::BodyCreate makeSupplementBodyRequest(const ni::BodySnapshot& source,std::uint32_t filter) {
        // readBody supplies native BODY axes already. NiRows would transpose
        // them again, preserving the origin but rotating the physical shape
        // incorrectly. The provider retains this basis for placement and drive.
        return {.filter=filter,.source=source.identity,.poseBasis=ni::PoseBasis::BodyStoredAxes,
            .pose=source.world,.name="SCISSORS_Redux_Limb"};
    }
    struct SourceState {
        SourceIdentity identity{};
        std::uint32_t filter{},flags{};
        std::int32_t presence{-1};
        bool animatedLimb() const {
            const auto layer=filter&0x7F;
            return valid(identity)&&(layer==8||layer==33)&&(flags&7)==6&&!(flags&0x80000)&&!(filter&0x4000);
        }
        bool hasNativePresence() const {return presence!=-1||(flags&0x40000)!=0;}
        bool needsSupplement() const {return animatedLimb()&&!hasNativePresence();}
        bool canDrive(const SourceIdentity& expected) const {return needsSupplement()&&identity==expected;}
        static SourceState from(const ni::BodySnapshot& body){return {body.identity,body.filter,body.flags,body.membership};}
    };
}
