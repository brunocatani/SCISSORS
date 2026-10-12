#pragma once
#include <spdlog/spdlog.h>
#include <chrono>
#include <atomic>

namespace redux {
    inline bool logInterval(std::atomic<std::uint64_t>& last,std::uint64_t interval) {
        const auto now=static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
        auto prior=last.load(std::memory_order_relaxed);
        return now>=prior&&now-prior>=interval&&last.compare_exchange_strong(prior,now,std::memory_order_relaxed);
    }
}
#define REDUX_LOG_SAMPLE_DEBUG(category,interval,...) do { static std::atomic<std::uint64_t> last{}; if(::redux::logInterval(last,interval))spdlog::debug(__VA_ARGS__); } while(false)
#define REDUX_LOG_INFO(category,...) spdlog::info(__VA_ARGS__)
#define REDUX_LOG_WARN(category,...) spdlog::warn(__VA_ARGS__)
#define REDUX_LOG_ERROR(category,...) spdlog::error(__VA_ARGS__)
