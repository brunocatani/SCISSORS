#include "SpawnedNpcs.h"
#include "Configuration.h"
#include <RE/Bethesda/Actor.h>
#include <RE/Bethesda/ActorValueInfo.h>
#include <RE/Bethesda/TESDataHandler.h>
#include <array>
#include <cmath>
#include <spdlog/spdlog.h>

namespace scissors::spawned_npcs {
    namespace {
        constexpr const char* kPlugin="SCISSORS.esp";
        struct Value {
            config::Number setting;
            std::uint32_t local; // tools/build_spawners.py
            const char* editorId;
            RE::ActorValueInfo* info{};
        };
        std::array values{
            Value{config::Number::SpawnedNpcReaction,0xC00,"SCISSORS_SpawnedNpcReaction"},
            Value{config::Number::SpawnerPistolNpc,0xC01,"SCISSORS_SpawnerPistolNpc"},
        };
    }

    void bind() noexcept {
        auto* data=RE::TESDataHandler::GetSingleton();
        const bool loaded=data&&data->LookupModByName(kPlugin);
        for(auto& value:values) {
            value.info=loaded?data->LookupForm<RE::ActorValueInfo>(value.local,kPlugin):nullptr;
            if(!value.info)spdlog::error("Spawned NPCs: {} has no {}; spawners use its default",kPlugin,value.editorId);
        }
    }

    void update() noexcept {
        auto* player=RE::PlayerCharacter::GetSingleton();
        if(!player)return;
        // Kept on the player, so a loaded save carries the last values until
        // this frame writes the current settings over them.
        for(const auto& value:values) {
            if(!value.info)continue;
            const float setting=std::round(Configuration::instance().tuning(value.setting));
            if(player->GetActorValue(*value.info)==setting)continue;
            player->SetBaseActorValue(*value.info,setting);
            spdlog::info("Spawned NPCs: {} = {}",value.editorId,setting);
        }
    }
}
