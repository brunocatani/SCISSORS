#include "Telemetry.h"
#include <Windows.h>
#include <atomic>
#include <cstring>
#include <mutex>
#include <spdlog/spdlog.h>

namespace redux::telemetry {
    namespace {
        constexpr wchar_t kSectionName[] = L"Local\\RPS_Telemetry_SCISSORS_Redux";
        constexpr std::uint32_t kMagic = 0x54535052; // "RPST"
        constexpr std::uint32_t kRecordSize = 128;
        constexpr std::uint32_t kCapacity = 16384;
        constexpr std::uint16_t kEventRecord = 2;

        struct Header {
            std::uint32_t magic, schema, recordSize, capacity;
            std::uint64_t writeIndex, qpcFrequency, producerStartQpc;
            std::uint32_t producerPid, flags;
            std::uint8_t reserved[16];
        };
        static_assert(sizeof(Header) == 64);
        struct Prefix {
            std::uint16_t type, payloadSize;
            std::uint32_t frameIndex;
            std::uint64_t qpc;
            float gameTimeSeconds, dtSeconds;
        };
        static_assert(sizeof(Prefix) == 24 && sizeof(Prefix) + sizeof(Payload) <= kRecordSize);

        std::uint64_t now() {LARGE_INTEGER value{};QueryPerformanceCounter(&value);return static_cast<std::uint64_t>(value.QuadPart);}

        // The open section; the producer is the only writer of every field.
        class Ring {
            HANDLE _mapping{};
            std::byte* _view{};
            std::uint64_t _next{};
        public:
            Ring(const Ring&) = delete;
            Ring& operator=(const Ring&) = delete;
            Ring() = default;
            ~Ring() {close();}
            bool open() {
                constexpr std::uint64_t size = sizeof(Header) + std::uint64_t{kCapacity} * kRecordSize;
                _mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, static_cast<DWORD>(size), kSectionName);
                if (!_mapping) return false;
                _view = static_cast<std::byte*>(MapViewOfFile(_mapping, FILE_MAP_ALL_ACCESS, 0, 0, static_cast<SIZE_T>(size)));
                if (!_view) {CloseHandle(_mapping);_mapping = nullptr;return false;}
                LARGE_INTEGER frequency{};QueryPerformanceFrequency(&frequency);
                Header header{kMagic, kSchemaVersion, kRecordSize, kCapacity, 0, static_cast<std::uint64_t>(frequency.QuadPart), now(),
                    GetCurrentProcessId(), 1, {}};
                std::memcpy(_view, &header, sizeof(header));
                _next = 0;
                return true;
            }
            void close() {
                if (_view) {
                    std::atomic_ref flags(reinterpret_cast<Header*>(_view)->flags);
                    flags.store(0, std::memory_order_release);
                    UnmapViewOfFile(_view);_view = nullptr;
                }
                if (_mapping) {CloseHandle(_mapping);_mapping = nullptr;}
            }
            [[nodiscard]] bool isOpen() const {return _view != nullptr;}
            void write(std::uint64_t frameIndex, const Payload& payload) {
                auto* record = _view + sizeof(Header) + (_next % kCapacity) * kRecordSize;
                const Prefix prefix{kEventRecord, sizeof(Payload), static_cast<std::uint32_t>(frameIndex), now(), 0.0f, 0.0f};
                std::memcpy(record, &prefix, sizeof(prefix));
                std::memcpy(record + sizeof(prefix), &payload, sizeof(payload));
                ++_next;
                std::atomic_ref index(reinterpret_cast<Header*>(_view)->writeIndex);
                index.store(_next, std::memory_order_release);
            }
        };

        std::mutex g_mutex;
        Ring g_ring;
        std::atomic<bool> g_active{};
    }

    void sync(bool enabled) noexcept {
        std::scoped_lock lock(g_mutex);
        if (enabled == g_ring.isOpen()) return;
        if (enabled) {
            if (!g_ring.open()) {spdlog::warn("Testbench telemetry ring unavailable: error={}", GetLastError());return;}
            spdlog::info("Testbench telemetry ring open: schema={} records={}x{}", kSchemaVersion, kCapacity, kRecordSize);
        } else {
            g_ring.close();
            spdlog::info("Testbench telemetry ring closed");
        }
        g_active.store(g_ring.isOpen(), std::memory_order_relaxed);
    }
    bool active() noexcept {return g_active.load(std::memory_order_relaxed);}
    void write(std::uint64_t frameIndex, const Payload& payload) noexcept {
        if (!active()) return;
        std::scoped_lock lock(g_mutex);
        if (g_ring.isOpen()) g_ring.write(frameIndex, payload);
    }
}
