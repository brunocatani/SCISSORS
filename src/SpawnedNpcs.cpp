#include "SpawnedNpcs.h"
#include "Configuration.h"
#include <RE/Bethesda/Actor.h>
#include <RE/Bethesda/ActorValueInfo.h>
#include <RE/Bethesda/TESBoundObjects.h>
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
        constexpr std::uint32_t kSpawnerPistol=0xCD5; // SCISSORS_SpawnerPistol_Weapon
    }

    bool giveSpawnerPistol(std::string& message) noexcept {
        try {
            auto* player=RE::PlayerCharacter::GetSingleton();
            auto* data=RE::TESDataHandler::GetSingleton();
            auto* pistol=data&&data->LookupModByName(kPlugin)?data->LookupForm<RE::TESObjectWEAP>(kSpawnerPistol,kPlugin):nullptr;
            if(!player||!pistol) {
                message=pistol?"No player to give it to: load a game first.":"SCISSORS.esp is not loaded.";
                spdlog::warn("Spawned NPCs: NPC Spawner 10mm not given ({})",message);
                return false;
            }
            const auto before=player->GetInventoryObjectCount(pistol);
            player->AddObjectToContainer(pistol,{},1,nullptr,RE::ITEM_REMOVE_REASON::kNone);
            const auto after=player->GetInventoryObjectCount(pistol);
            if(after!=before+1) {
                message="The game did not add it.";
                spdlog::error("Spawned NPCs: NPC Spawner 10mm add unconfirmed (before={}, after={})",before,after);
                return false;
            }
            message="NPC Spawner 10mm is in your inventory.";
            spdlog::info("Spawned NPCs: NPC Spawner 10mm given (now {})",after);
            return true;
        }catch(...) {
            message="Giving it failed.";
            return false;
        }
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
