#include "Profile.h"
#include <spdlog/spdlog.h>
#include <algorithm>
#include <string>

namespace scissors::profile {
    void report(bool on) {
        // Frame callback intervals: the worst one is a hitch the per-second fps hides.
        static std::uint64_t windowStart{},frames{},previous{},worstInterval{};
        static std::array<std::uint64_t,128> intervals{};
        if(!on) {
            if(enabled.exchange(false,std::memory_order_relaxed))for(auto& total:totals){total.ticks=0;total.calls=0;total.maxTicks=0;}
            windowStart=0;previous=0;return;
        }
        enabled.store(true,std::memory_order_relaxed);
        const auto current=now();
        if(previous&&frames<intervals.size())intervals[frames]=current-previous;
        if(previous)worstInterval=std::max(worstInterval,current-previous);
        previous=current;
        if(!windowStart){windowStart=current;frames=0;worstInterval=0;return;}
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
            const double perFrame=static_cast<double>(ticks)*toMs/static_cast<double>(frames);
            if(!kNested[i])sum+=perFrame;
            line+=fmt::format(" {}={:.3f}ms/f({}x,max {:.3f})",kNames[i],perFrame,calls/frames,static_cast<double>(peak)*toMs);
        }
        // Slow frames: intervals over 1.5x the window's mean frame time.
        const double meanTicks=static_cast<double>(current-windowStart)/static_cast<double>(frames);
        std::uint64_t slow{};
        for(std::uint64_t i=0;i<std::min<std::uint64_t>(frames,intervals.size());++i)slow+=static_cast<double>(intervals[i])>1.5*meanTicks?1:0;
        spdlog::info("PROFILE frames={} fps={:.1f} worstFrame={:.1f}ms slowFrames={} ragdolls={} supplements={} total={:.3f}ms/frame:{}",frames,static_cast<double>(frames)/seconds,
            static_cast<double>(worstInterval)*toMs,slow,ragdolls.load(std::memory_order_relaxed),supplements.load(std::memory_order_relaxed),sum,line);
        windowStart=current;frames=0;worstInterval=0;
    }
}
