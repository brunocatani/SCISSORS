#pragma once
#include "Services.h"
namespace redux::actor_effects {
    void proximity(const ni::ProximityQuery&,ni::ProximityResult&);
    void impact(const ni::ImpactQuery&,ni::ImpactResult&);
    ni::PushKind classifyPush(Services&,const ni::SelectionQuery&);
}
