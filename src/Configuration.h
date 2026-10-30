#pragma once
#include <SCISSORS_Redux/Configuration.h>
#include <atomic>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>

namespace redux {
    namespace config = scissors::configuration;
    struct Settings {
        bool collision{true}, penetration{}, master{}, nativeShapes{}, copies{}, labels{}, physicalMelee{}, telemetry{}, blood{}, invincibleNpcs{}, activeRagdoll{}, profile{}, heldNpcActionPoints{}, passiveNpcs{};
        static Settings fromBits(std::uint32_t bits) noexcept;
    };
    // All file access belongs to startup, explicit configuration calls and the
    // directory-notification worker. Engine callbacks read only atomic snapshots.
    class Configuration {
    public:
        Configuration();
        ~Configuration();
        bool initialize(const std::filesystem::path& directory, bool watch = true);
        bool reload();
        config::Status snapshot(config::Snapshot* result) const noexcept;
        config::Status setValue(config::Setting id, std::uint32_t value, std::string& error);
        // Developer INI face-wound tuning, set by hand; read without locking on
        // any thread. fFaceWoundLift: how far face-wound copies stand off the
        // skin (game units). fFaceWoundDepth and fFaceWoundAngle: how far in
        // front of or behind the wound's skin (game units) and how steeply away
        // from it (degrees) the face still takes the wound (decals::place).
        float faceWoundLift() const noexcept {return _faceWoundLift.load(std::memory_order_relaxed);}
        float faceWoundDepth() const noexcept {return _faceWoundDepth.load(std::memory_order_relaxed);}
        float faceWoundAngle() const noexcept {return _faceWoundAngle.load(std::memory_order_relaxed);}
        static constexpr float kDefaultFaceWoundLift = 0.75f, kDefaultFaceWoundDepth = 2.0f, kDefaultFaceWoundAngle = 60.0f;
    private:
        class Watcher;
        bool loadLocked();
        std::filesystem::path path(config::Group group) const;
        std::mutex _mutex;
        std::filesystem::path _directory;
        std::string _loadError; // Guarded by _mutex; suppress repeated failed reads.
        std::atomic<std::uint64_t> _published{}; // revision in high 32 bits
        std::atomic<float> _faceWoundLift{kDefaultFaceWoundLift}, _faceWoundDepth{kDefaultFaceWoundDepth}, _faceWoundAngle{kDefaultFaceWoundAngle};
        std::unique_ptr<Watcher> _watcher; // destroyed/joined before other state
    };
    Configuration& configuration();
    std::filesystem::path gameDocuments();
}
