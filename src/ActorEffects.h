#pragma once
#include "Services.h"
namespace scissors::actor_effects {
    void proximity(const ni::ProximityQuery&,ni::ProximityResult&);
    void impact(const ni::ImpactQuery&,ni::ImpactResult&);
}
