#include "Services.h"
#include <spdlog/spdlog.h>

namespace scissors {
    void Services::refreshSettings() {
        config::Snapshot snapshot;
        if(!Configuration::instance().snapshot(snapshot)) {
            settings={};return;
        }
        if(snapshot.revision==configurationRevision)return;
        settings=Settings::fromBits(snapshot.values);configurationRevision=snapshot.revision;
        spdlog::info("SCISSORS settings applied: penetration={} visualizer={} native={} supplemental={} labels={} telemetry={} blood={} invincibleNpcs={} passiveNpcs={} shotImpacts={} shotStumbles={} caliberForce={}",
            settings.penetration,settings.master,settings.nativeShapes,settings.copies,settings.labels,settings.telemetry,settings.blood,settings.invincibleNpcs,settings.passiveNpcs,
            settings.shotImpacts,settings.shotStumbles,settings.caliberForce);
    }
}
