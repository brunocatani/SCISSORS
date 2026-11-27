#include "ModsConfigClient.h"
#include "Configuration.h"
#include "ModsConfigFO4Api.h"
#include "SpawnedNpcs.h"
#include <F4SE/F4SE.h>
#include <spdlog/spdlog.h>
#include <format>
#include <optional>
#include <string>
#include <type_traits>
#include <variant>

namespace scissors::mods_config_client {
    namespace {
        namespace api=::mods_config::api;
        // The modName of SCISSORS' config spec.
        constexpr const char* kModName="SCISSORS";

        // A value of the menu as the text the settings store reads.
        std::string valueText(const api::Value& value) {
            return std::visit([](const auto& held)->std::string {
                using Held=std::decay_t<decltype(held)>;
                if constexpr(std::is_same_v<Held,bool>)return held?"true":"false";
                else if constexpr(std::is_same_v<Held,std::string>)return held;
                else return std::format("{}",held);
            },value);
        }
        // A live setting's preview, or its Discard back to the file's value.
        // Every SCISSORS option is a key of one table: a path of two.
        void onChange(const api::Change& change) {
            if(change.filePath.empty()||change.path.size()!=2)return;
            auto& configuration=Configuration::instance();
            if(change.discard)configuration.discardPreview(change.path[0],change.path[1]);
            else (void)configuration.setPreview(change.path[0],change.path[1],valueText(change.value));
        }
        // A Save wrote the files: the worker reads them now and that read ends the previews.
        void onSaved(const api::Saved&) {Configuration::instance().endPreviewsOnReload();}
        // The menu closing ends every preview, should a Discard not have come for one.
        void onMenuEvent(api::MenuEventType event,std::string_view) {
            if(event==api::MenuEventType::MenuClosed)Configuration::instance().clearPreviews();
        }
        // Mods Config's F4SE message after a Save, sent to SCISSORS as the spec's
        // f4sePluginRequirements names it. onSaved already tells of each Save;
        // without a listener F4SE logs a failed dispatch.
        void onModsConfigMessage(F4SE::MessagingInterface::Message*) {}
    }
    void connect() noexcept {
        try {
            auto& client=api::ModsConfigFO4Client::get();
            client.addState("modVersion",[]{return std::optional<api::Value>(std::string(SCISSORS_VERSION));});
            client.addFunction("giveSpawnerPistol",[](const api::Params&) {
                std::string message;
                const bool done=spawned_npcs::giveSpawnerPistol(message);
                return api::FunctionResult{.done=done,.message=message};
            });
            client.subscribeToChanges(&onChange);
            client.subscribeToSaves(&onSaved);
            client.subscribeToMenuEvents(&onMenuEvent);
            if(const auto* messaging=F4SE::GetMessagingInterface())
                (void)messaging->RegisterListener(&onModsConfigMessage,api::MODS_CONFIG_FO4_F4SE_NAME);
            if(const int error=client.connect(kModName);error!=0)
                spdlog::info("Mods Config FO4 VR not connected ({}): SCISSORS reads only its files",error);
            else spdlog::info("Connected to Mods Config FO4 VR (API {})",client.apiVersion());
        }catch(...){try{spdlog::warn("Connecting to Mods Config FO4 VR failed");}catch(...){}}
    }
}
