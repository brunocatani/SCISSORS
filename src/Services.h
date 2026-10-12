#pragma once
#include <ROCK/Client.h>
#include <ROCK/NativeInteraction.h>
#include <ROCK/Configuration.h>
#include <ROCK/TransformMath.h>
#include <RE/NetImmerse/NiTransform.h>
#include <cstring>

namespace redux {
    namespace ni=rock::api::native_interaction;
    namespace math=rock::transform_math;
    using Status=rock::api::Status;
    struct Settings {
        bool collision{true}, penetration{false}, master{false}, nativeShapes{false}, copies{false}, labels{false};
    };
    struct Services {
        rock::api::OwnerToken owner{};
        const ni::ApiV1* native{};
        const rock::api::configuration::ApiV1* configuration{};
        Settings settings;
        std::uint64_t configurationRevision{};
        void refreshSettings();
        bool read(std::uint32_t id,ni::BodySnapshot& value) const {value={};return native->readBody(owner,id,&value)==Status::Ok&&value.valid;}
    };
    inline RE::NiTransform fromApi(const rock::api::Transform& value) {
        return ni::unpackTransform<RE::NiTransform>(value);
    }
    inline rock::api::Transform toApi(const RE::NiTransform& value) {
        return ni::packTransform(value);
    }
    inline RE::NiPoint3 fromApi(const rock::api::Point3& p){return {p.x,p.y,p.z};}
    inline rock::api::Point3 toApi(const RE::NiPoint3& p){return {p.x,p.y,p.z};}

    // Value-owned provider handle. Native allocation and quarantine remain ROCK's
    // sole service; retirement is explicit in the callback that owns world life.
    struct Body {
        ni::Resource resource{};
        std::uint32_t id{ni::kInvalidBody};
        bool valid() const {return resource!=0;}
        void retire(Services& services) {if(resource)services.native->retireBody(services.owner,resource);resource=0;id=ni::kInvalidBody;}
        bool create(Services& services,const ni::BodyCreate& request) {
            return services.native->createBody(services.owner,&request,&resource,&id)==Status::Ok;
        }
        bool place(Services& services,const RE::NiTransform& pose) {
            const auto value=toApi(pose);return services.native->placeBody(services.owner,resource,&value)==Status::Ok;
        }
        bool drive(Services& services,const rock::api::Transform& pose,float delta) {
            return services.native->driveBody(services.owner,resource,&pose,delta)==Status::Ok;
        }
        bool filter(Services& services,std::uint32_t value) {
            return services.native->setBodyFilter(services.owner,resource,value)==Status::Ok;
        }
    };
}
