#include "ActorKinds.h"
#include "PowerArmor.h"
#include <RE/Bethesda/Actor.h>
#include <RE/Bethesda/TESRace.h>

namespace scissors::actor_kinds {
    namespace {
        // Fallout4.esm keywords (KYWD); DLC races use these same forms.
        constexpr std::uint32_t kMachineTypes[]{0x0002CB73,0x000B2BF3,0x0010D529}; // ActorTypeRobot, ActorTypeTurret, ActorTypeLibertyPrime
    }
    Kind ofRace(const RE::Actor* actor) {
        const auto* race=actor?actor->GetVisualsRace():nullptr;
        if(!race)return Kind::Unknown;
        for(const auto keyword:kMachineTypes)if(race->HasKeywordID(keyword))return Kind::Heavy;
        // RACE DATA size: 0 small, 1 medium, 2 large, 3 extra large.
        return race->data.raceSize.get()>=RE::RACE_SIZE::kLarge?Kind::Heavy:Kind::Ragdoll;
    }
    Kind classify(const Services& api,RE::Actor* actor) {
        const auto kind=ofRace(actor);
        return kind==Kind::Ragdoll&&power_armor::inArmor(api,actor)?Kind::Heavy:kind;
    }
    const char* name(Kind kind) noexcept {
        switch(kind){case Kind::Ragdoll:return "ragdoll";case Kind::Heavy:return "heavy";case Kind::Unknown:return "unknown";}
        return "?";
    }
}
