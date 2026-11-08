#include "Services.h"
#include <spdlog/spdlog.h>

namespace scissors {
    void Services::refreshSettings() {
        config::Snapshot snapshot;
        if(Configuration::instance().snapshot(&snapshot)!=config::Status::Ok) {
            settings={};settings.collision=false;return;
        }
        if(snapshot.revision==configurationRevision)return;
        settings=Settings::fromBits(snapshot.values);configurationRevision=snapshot.revision;
        spdlog::info("SCISSORS settings applied: collisions={} penetration={} visualizer={} native={} supplemental={} labels={} physicalMelee={} telemetry={} blood={} invincibleNpcs={} passiveNpcs={} activeRagdoll={} shotImpacts={} shotStumbles={}",
            settings.collision,settings.penetration,settings.master,settings.nativeShapes,settings.copies,settings.labels,settings.physicalMelee,settings.telemetry,settings.blood,settings.invincibleNpcs,settings.passiveNpcs,
            settings.activeRagdoll,settings.shotImpacts,settings.shotStumbles);
    }
}
