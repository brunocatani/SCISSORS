#include <Windows.h>
#include <algorithm>
#include "WorldDraw.h"
#include <RPS_UI_Framework/Client.h>
#include <spdlog/spdlog.h>
#include <cstdio>

namespace redux {
    namespace {
        // About one bind attempt per second at 90 Hz while RPS UI is absent.
        constexpr std::uint32_t kBindRetryCalls=90;
    }
    bool WorldDraw::bind() {
        if(_api)return true;
        if(_retry){--_retry;return false;}
        _retry=kBindRetryCalls;
        const auto module=GetModuleHandleW(rpsui::api::kModuleName);
        const auto query=module?reinterpret_cast<rpsui::api::QueryInterfaceV1>(GetProcAddress(module,rpsui::api::kQueryExportName)):nullptr;
        const rpsui::api::framework::Api* framework{};
        const rpsui::api::world_draw::Api* draw{};
        if(rpsui::api::acquire(query,framework)!=rpsui::api::Result::Ok||rpsui::api::acquire(query,draw)!=rpsui::api::Result::Ok) {
            if(!_absentLogged){_absentLogged=true;spdlog::info("RPS UI world drawing unavailable; Redux debug drawing stays hidden");}
            return false;
        }
        if(!_owner) {
            rpsui::api::framework::ConsumerRegistration registration{};
            std::snprintf(registration.consumerId,sizeof(registration.consumerId),"%s","scissors_redux.world-draw");
            std::snprintf(registration.displayName,sizeof(registration.displayName),"%s","SCISSORS Redux world drawing");
            rpsui::api::framework::ConsumerHandle handle{};
            const auto result=framework->registerConsumer(&registration,&handle);
            if(result!=rpsui::api::Result::Ok||!handle.ownerToken) {
                if(!_refusalLogged){_refusalLogged=true;spdlog::warn("RPS UI consumer registration refused ({}); Redux debug drawing stays hidden",static_cast<unsigned>(result));}
                return false;
            }
            _owner=handle.ownerToken;
        }
        _api=draw;return true;
    }
    void WorldDraw::flush() {
        if(lines.empty()&&spheres.empty()&&texts.empty()) {
            if(_published&&_api&&_api->clear(_owner)==rpsui::api::Result::Ok)_published=false;
            return;
        }
        if(!bind())return;
        // RPS UI rejects a publication above any capacity whole; keep the oldest entries.
        const auto count=[](const auto& values,std::uint32_t limit){return static_cast<std::uint32_t>((std::min<std::size_t>)(values.size(),limit));};
        rpsui::api::world_draw::Publication publication{};
        publication.leaseFrames=2;
        publication.lineCount=count(lines,rpsui::api::world_draw::kMaxLines);publication.lines=lines.data();
        publication.sphereCount=count(spheres,rpsui::api::world_draw::kMaxSpheres);publication.spheres=spheres.data();
        publication.textCount=count(texts,rpsui::api::world_draw::kMaxTexts);publication.texts=texts.data();
        const auto result=_api->submit(_owner,&publication);
        _published=result==rpsui::api::Result::Ok;
        if(!_published&&!_refusalLogged){_refusalLogged=true;spdlog::warn("RPS UI world draw publication refused ({})",static_cast<unsigned>(result));}
    }
}
