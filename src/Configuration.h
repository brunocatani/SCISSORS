#pragma once
#include "ConfigurationCatalog.h"
#include <RPS/Settings/Store.h>
#include <array>
#include <atomic>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace scissors {
    namespace config = scissors::configuration;
    struct Settings {
        // loaded: the files were read. Until then every option is off and
        // nothing that has no option (NPC collision, physical melee, the active
        // ragdoll, death falls) runs either.
        bool loaded{}, penetration{}, master{}, nativeShapes{}, copies{}, labels{}, telemetry{}, blood{}, invincibleNpcs{}, profile{}, heldNpcActionPoints{}, passiveNpcs{}, shotImpacts{}, shotStumbles{}, authoredReactions{}, heldNpcFacesPlayer{}, craterMeshCuts{}, saveBlood{}, weaponBlood{}, gameBloodFixes{};
        static Settings fromBits(std::uint32_t bits) noexcept;
    };
    // SCISSORS.toml and SCISSORS_Developer.toml through RPS Framework's settings
    // store. SCISSORS writes the files only at startup; afterwards Mods Config FO4 VR
    // and the player edit them in place, and the directory worker reads every
    // edit back. Mods Config's live preview lays values over the files' until
    // its Discard, the menu closing, or the read that follows its Save.
    //
    // Threads: file access belongs to startup and the directory-notification
    // worker, serialized by _mutex. The preview calls come on the game's main
    // thread and take only _previewMutex, which no file access holds, so a menu
    // change never waits on a file read; a read takes _previewMutex after
    // _mutex only to publish. Engine callbacks on any thread read the
    // published atomics without locking.
    class Configuration {
    public:
        static constexpr std::string_view kPlayerFileName="SCISSORS.toml";
        static constexpr std::string_view kDeveloperFileName="SCISSORS_Developer.toml";
        Configuration();
        ~Configuration();
        // The plugin's one configuration owner.
        static Configuration& instance();
        bool initialize(const std::filesystem::path& directory, bool watch = true);
        // Rereads the files. False when a file cannot be read or holds a value
        // of the wrong type; the affected options keep their last values.
        bool reload();
        // The published on/off settings; false until the files were first read.
        bool snapshot(config::Snapshot& result) const noexcept;
        // A number's published value, on any thread without locking.
        float tuning(config::Number id) const noexcept {return _numbers[static_cast<std::size_t>(id)].load(std::memory_order_relaxed);}
        // Live preview of the option at table and key in the files, published
        // at once and never written. False, and logged, for an option the
        // catalog lacks or a value it cannot hold; a number is clamped to its
        // range as a file's is.
        bool setPreview(std::string_view table, std::string_view key, std::string_view value);
        void discardPreview(std::string_view table, std::string_view key);
        void clearPreviews();
        // After a Save wrote the files: the worker reads them now, and that
        // read ends every preview, so the saved values replace the previews
        // with no frame of the old ones.
        void endPreviewsOnReload();
        // The definitions of both files, in file order (also used to write the examples).
        static std::vector<RPS::Settings::Definition> definitions();
    private:
        class Watcher;
        bool loadLocked(bool startup);
        void publishLocked(); // Under _previewMutex.
        std::mutex _mutex;
        std::filesystem::path _directory;
        std::unique_ptr<RPS::Settings::Store> _store; // Guarded by _mutex.
        std::vector<std::string> _lastProblems; // Guarded by _mutex; suppress repeated reports.
        std::mutex _previewMutex;
        // Guarded by _previewMutex: the files' values from the last read, the
        // previews over them, and whether the next read ends the previews.
        std::uint32_t _fileBits{};
        std::array<float, config::kNumbers.size()> _fileNumbers{};
        std::array<std::optional<bool>, config::kSettings.size()> _previewSettings{};
        std::array<std::optional<float>, config::kNumbers.size()> _previewNumbers{};
        bool _endPreviews{};
        std::atomic<std::uint64_t> _published{}; // revision in high 32 bits
        std::array<std::atomic<float>, config::kNumbers.size()> _numbers{};
        std::unique_ptr<Watcher> _watcher; // destroyed/joined before other state
    };
    std::filesystem::path gameDocuments();
}
