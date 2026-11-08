#include "Profile.h"
#include <spdlog/spdlog.h>
#include <string>

namespace scissors::profile {
    void report(bool on) {
        static std::uint64_t windowStart{},frames{};
        if(!on) {
            if(enabled.exchange(false,std::memory_order_relaxed))for(auto& total:totals){total.ticks=0;total.calls=0;total.maxTicks=0;}
            windowStart=0;return;
        }
        enabled.store(true,std::memory_order_relaxed);
        const auto current=now();
        if(!windowStart){windowStart=current;frames=0;return;}
        ++frames;
        LARGE_INTEGER frequency{};QueryPerformanceFrequency(&frequency);
        const double seconds=static_cast<double>(current-windowStart)/static_cast<double>(frequency.QuadPart);
        if(seconds<1.0)return;
        const double toMs=1000.0/static_cast<double>(frequency.QuadPart);
        std::string line;double sum=0;
        for(std::size_t i=0;i<totals.size();++i) {
            const auto ticks=totals[i].ticks.exchange(0,std::memory_order_relaxed),calls=totals[i].calls.exchange(0,std::memory_order_relaxed);
            const auto peak=totals[i].maxTicks.exchange(0,std::memory_order_relaxed);
            if(!calls)continue;
            const double perFrame=static_cast<double>(ticks)*toMs/static_cast<double>(frames);sum+=perFrame;
            line+=fmt::format(" {}={:.3f}ms/f({}x,max {:.3f})",kNames[i],perFrame,calls/frames,static_cast<double>(peak)*toMs);
        }
        spdlog::info("PROFILE frames={} fps={:.1f} ragdolls={} supplements={} total={:.3f}ms/frame:{}",frames,static_cast<double>(frames)/seconds,ragdolls.load(std::memory_order_relaxed),
            supplements.load(std::memory_order_relaxed),sum,line);
        windowStart=current;frames=0;
    }
}
