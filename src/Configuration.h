#pragma once
#include <SCISSORS/Configuration.h>
#include <atomic>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>

namespace scissors {
    namespace config = scissors::configuration;
    struct Settings {
        bool collision{true}, penetration{}, master{}, nativeShapes{}, copies{}, labels{}, physicalMelee{}, telemetry{}, blood{}, invincibleNpcs{}, activeRagdoll{}, profile{}, heldNpcActionPoints{}, passiveNpcs{}, shotImpacts{}, shotStumbles{}, deathFalls{}, heldNpcFacesPlayer{}, armsPassStatics{}, footIk{}, caliberForce{};
        static Settings fromBits(std::uint32_t bits) noexcept;
    };
    // All file access belongs to startup, explicit configuration calls and the
    // directory-notification worker. Engine callbacks read only atomic snapshots.
    class Configuration {
    public:
        Configuration();
        ~Configuration();
        // The plugin's one configuration owner.
        static Configuration& instance();
        bool initialize(const std::filesystem::path& directory, bool watch = true);
        bool reload();
        config::Status snapshot(config::Snapshot* result) const noexcept;
        config::Status setValue(config::Setting id, std::uint32_t value, std::string& error);
        config::Status numbers(config::NumberSnapshot* result) const noexcept;
        config::Status setNumber(config::Number id, float value, std::string& error);
        // A number's loaded value, on any thread without locking.
        float tuning(config::Number id) const noexcept {return _numbers[static_cast<std::size_t>(id)].load(std::memory_order_relaxed);}
    private:
        class Watcher;
        bool loadLocked();
        std::filesystem::path path(config::Group group) const;
        std::mutex _mutex;
        std::filesystem::path _directory;
        std::string _loadError; // Guarded by _mutex; suppress repeated failed reads.
        std::atomic<std::uint64_t> _published{}; // revision in high 32 bits
        std::array<std::atomic<float>, config::kNumbers.size()> _numbers{};
        std::unique_ptr<Watcher> _watcher; // destroyed/joined before other state
    };
    std::filesystem::path gameDocuments();
}
