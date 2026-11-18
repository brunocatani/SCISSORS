#pragma once
#include <SCISSORS/Configuration.h>
#include <RPS/Settings/Store.h>
#include <atomic>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace scissors {
    namespace config = scissors::configuration;
    struct Settings {
        bool collision{true}, penetration{}, master{}, nativeShapes{}, copies{}, labels{}, physicalMelee{}, telemetry{}, blood{}, invincibleNpcs{}, activeRagdoll{}, profile{}, heldNpcActionPoints{}, passiveNpcs{}, shotImpacts{}, shotStumbles{}, deathFalls{}, heldNpcFacesPlayer{}, armsPassStatics{}, footIk{}, caliberForce{}, forceLimit{}, hideVanillaSpray{}, craterMeshCuts{};
        static Settings fromBits(std::uint32_t bits) noexcept;
    };
    // SCISSORS.toml and SCISSORS_Developer.toml through RPS Framework's settings
    // store, which migrates the INI files of earlier versions once at startup.
    // All file access belongs to startup, explicit configuration calls and the
    // directory-notification worker, serialized by _mutex. Engine callbacks
    // read only atomic snapshots.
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
        config::Status snapshot(config::Snapshot* result) const noexcept;
        config::Status setValue(config::Setting id, std::uint32_t value, std::string& error);
        config::Status numbers(config::NumberSnapshot* result) const noexcept;
        config::Status setNumber(config::Number id, float value, std::string& error);
        // A number's loaded value, on any thread without locking.
        float tuning(config::Number id) const noexcept {return _numbers[static_cast<std::size_t>(id)].load(std::memory_order_relaxed);}
        // The definitions of both files, in file order (also used to write the examples).
        static std::vector<RPS::Settings::Definition> definitions();
    private:
        class Watcher;
        bool loadLocked(bool startup);
        std::mutex _mutex;
        std::filesystem::path _directory;
        std::unique_ptr<RPS::Settings::Store> _store; // Guarded by _mutex.
        std::vector<std::string> _lastProblems; // Guarded by _mutex; suppress repeated reports.
        std::atomic<std::uint64_t> _published{}; // revision in high 32 bits
        std::array<std::atomic<float>, config::kNumbers.size()> _numbers{};
        std::unique_ptr<Watcher> _watcher; // destroyed/joined before other state
    };
    std::filesystem::path gameDocuments();
}
