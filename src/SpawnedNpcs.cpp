#include "SpawnedNpcs.h"
#include "Configuration.h"
#include <RE/Bethesda/Actor.h>
#include <RE/Bethesda/ActorValueInfo.h>
#include <RE/Bethesda/TESDataHandler.h>
#include <cmath>
#include <spdlog/spdlog.h>

namespace scissors::spawned_npcs {
    namespace {
        constexpr const char* kAddon="SCISSORS_SpawnGrenades.esp";
        constexpr std::uint32_t kReactionLocal=0x800; // SCISSORS_SpawnedNpcReaction
        RE::ActorValueInfo* reaction{};
    }

    void bind() noexcept {
        reaction=nullptr;
        auto* data=RE::TESDataHandler::GetSingleton();
        if(!data||!data->LookupModByName(kAddon))return;
        reaction=data->LookupForm<RE::ActorValueInfo>(kReactionLocal,kAddon);
        if(!reaction){spdlog::error("Spawned NPCs: {} has no SCISSORS_SpawnedNpcReaction value; spawned NPCs keep fighting back",kAddon);return;}
        spdlog::info("Spawned NPCs: {} bound; SpawnedNpcReaction decides what its NPCs do when attacked",kAddon);
    }

    void update() noexcept {
        if(!reaction)return;
        auto* player=RE::PlayerCharacter::GetSingleton();
        if(!player)return;
        // The value is kept on the player, so a loaded save carries the last
        // one until this frame writes the current setting over it.
        const float mode=std::round(Configuration::instance().tuning(config::Number::SpawnedNpcReaction));
        if(player->GetActorValue(*reaction)==mode)return;
        player->SetBaseActorValue(*reaction,mode);
        spdlog::info("Spawned NPCs: reaction {}",mode==0.0f?"fight back":mode==1.0f?"flee":"passive");
    }
}
