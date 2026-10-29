#include <Windows.h>
#include <algorithm>
#include "WorldDraw.h"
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
        const auto* framework=rpsui::sdk::RequestApiV1();
        const auto* draw=framework?rpsui::sdk::RequestWorldDrawApiV1():nullptr;
        if(!draw) {
            if(!_absentLogged){_absentLogged=true;spdlog::info("RPS UI world drawing unavailable; Redux debug drawing stays hidden");}
            return false;
        }
        if(!_owner) {
            rpsui::sdk::ConsumerRegistrationV1 registration{};
            std::snprintf(registration.consumerId,sizeof(registration.consumerId),"%s","scissors_redux.world-draw");
            std::snprintf(registration.displayName,sizeof(registration.displayName),"%s","SCISSORS Redux world drawing");
            rpsui::sdk::ConsumerHandleV1 handle{};
            const auto result=framework->registerConsumer(&registration,&handle);
            if(result!=rpsui::sdk::ResultV1::Ok||!handle.ownerToken) {
                if(!_refusalLogged){_refusalLogged=true;spdlog::warn("RPS UI consumer registration refused ({}); Redux debug drawing stays hidden",static_cast<unsigned>(result));}
                return false;
            }
            _owner=handle.ownerToken;
        }
        _api=draw;return true;
    }
    void WorldDraw::flush() {
        if(lines.empty()&&spheres.empty()&&texts.empty()) {
            if(_published&&_api&&_api->clear(_owner)==rpsui::sdk::ResultV1::Ok)_published=false;
            return;
        }
        if(!bind())return;
        // RPS UI rejects a publication above any capacity whole; keep the oldest entries.
        const auto count=[](const auto& values,std::uint32_t limit){return static_cast<std::uint32_t>((std::min<std::size_t>)(values.size(),limit));};
        rpsui::sdk::WorldDrawPublicationV1 publication{};
        publication.leaseFrames=2;
        publication.lineCount=count(lines,rpsui::sdk::RPSUI_WORLD_DRAW_MAX_LINES);publication.lines=lines.data();
        publication.sphereCount=count(spheres,rpsui::sdk::RPSUI_WORLD_DRAW_MAX_SPHERES);publication.spheres=spheres.data();
        publication.textCount=count(texts,rpsui::sdk::RPSUI_WORLD_DRAW_MAX_TEXTS);publication.texts=texts.data();
        const auto result=_api->submit(_owner,&publication);
        _published=result==rpsui::sdk::ResultV1::Ok;
        if(!_published&&!_refusalLogged){_refusalLogged=true;spdlog::warn("RPS UI world draw publication refused ({})",static_cast<unsigned>(result));}
    }
}
