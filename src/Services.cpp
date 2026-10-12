#include "Services.h"
#include <spdlog/spdlog.h>
#include <cstring>

namespace redux {
    void Services::refreshSettings() {
        std::uint64_t revision=0;
        if(!configuration||configuration->revision(owner,&revision)!=Status::Ok) {
            settings={};settings.collision=false;return;
        }
        if(revision&&revision==configurationRevision)return;
        Settings next{};
        const auto visitor=[](const rock::api::configuration::SettingV1* setting,void* context) {
            if(!setting||!setting->key||!setting->value)return;
            auto& values=*static_cast<Settings*>(context);
            const bool enabled=_stricmp(setting->value,"true")==0||std::strcmp(setting->value,"1")==0;
            const auto key=std::string_view(setting->key);
            if(key=="npcDynamicCollisions")values.collision=enabled;
            else if(key=="bBladePenetrationEnabled")values.penetration=enabled;
            else if(key=="bDebugShowColliders")values.master=enabled;
            else if(key=="bDebugDrawNpcNativeColliders")values.nativeShapes=enabled;
            else if(key=="bDebugDrawNpcSupplementColliders")values.copies=enabled;
            else if(key=="bDebugDrawNpcColliderLabels")values.labels=enabled;
        };
        using Group=rock::api::configuration::Group;
        if(configuration->visit(owner,Group::Consumer,visitor,&next)!=Status::Ok||
            configuration->visit(owner,Group::Developer,visitor,&next)!=Status::Ok) {
            settings={};settings.collision=false;return;
        }
        settings=next;configurationRevision=revision;
        spdlog::info("Compatibility controls: collisions={} penetration={} visualizer={} native={} supplemental={} labels={}",
            settings.collision,settings.penetration,settings.master,settings.nativeShapes,settings.copies,settings.labels);
    }
}
