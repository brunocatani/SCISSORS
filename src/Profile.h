#pragma once
#include <Windows.h>
#include <array>
#include <atomic>
#include <cstdint>

// Developer profiler (DebugProfile): wall time of every SCISSORS entry point,
// summed per second and logged by the frame callback. Sections run on any
// thread (ROCK callbacks, graph and physics jobs), so the totals are atomics.
// Off, each Scope costs one relaxed load.
namespace scissors::profile {
    enum class Section : std::uint32_t {
        Frame, RagdollUpdate, NpcUpdate, NpcDiscover, NpcScan, FistUpdate, NpcStep, WeaponUpdate, MeleeUpdate, BladeUpdate,
        WeaponStep, WeaponContact, HandContact, DriveToPose, PostPhysics, NodeFromBody,
        NpcFit, Blood, BloodStains, BleedOuts, HitVanilla, HitWound, SkinPose, SkinSearch, PaintPass, WorldPaint, PaintAfterDraw, Count
    };
    inline constexpr std::array<const char*,static_cast<std::size_t>(Section::Count)> kNames{
        "frame","ragdollUpdate","npcUpdate","npcDiscover","npcScan","fistUpdate","npcStep","weaponUpdate","meleeUpdate","bladeUpdate",
        "weaponStep","weaponContact","handContact","driveToPose","postPhysics","nodeFromBody",
        "npcFit","blood","bloodStains","bleedOuts","hitVanilla","hitWound","skinPose","skinSearch","paintPass","worldPaint","paintAfterDraw"};
    // Sections timed inside another one: listed, but left out of the report's
    // total. npcDiscover, npcScan and npcFit in npcUpdate; meleeUpdate and
    // bladeUpdate in weaponUpdate; blood and bleedOuts in frame, bloodStains
    // in blood; skinPose and skinSearch (a mesh posed on the CPU, and a search
    // of posed skin with the poses it asked for) in whichever section asked,
    // on the game or the hit thread;
    // worldPaint in paintPass. hitVanilla and hitWound are the native blood
    // handler and SCISSORS' wound on the hit thread; paintPass and
    // paintAfterDraw (hair and the held weapon, painted after their own
    // draws) are the render thread's.
    inline constexpr std::array<bool,static_cast<std::size_t>(Section::Count)> kNested{
        false,false,false,true,true,false,false,false,true,true,
        false,false,false,false,false,false,
        true,true,true,true,false,false,true,true,false,true,false};
    // One cache line each: sections run on different threads at once.
    struct alignas(64) Totals {std::atomic<std::uint64_t> ticks{},calls{},maxTicks{};};
    inline std::atomic<bool> enabled{};
    inline std::array<Totals,static_cast<std::size_t>(Section::Count)> totals{};
    inline std::uint64_t now() noexcept {LARGE_INTEGER value{};QueryPerformanceCounter(&value);return static_cast<std::uint64_t>(value.QuadPart);}

    class Scope {
        Section _section;std::uint64_t _start{};
    public:
        explicit Scope(Section section) noexcept:_section(section) {if(enabled.load(std::memory_order_relaxed))_start=now();}
        ~Scope() {
            if(!_start)return;
            const auto elapsed=now()-_start;auto& total=totals[static_cast<std::size_t>(_section)];
            total.ticks.fetch_add(elapsed,std::memory_order_relaxed);total.calls.fetch_add(1,std::memory_order_relaxed);
            for(auto seen=total.maxTicks.load(std::memory_order_relaxed);elapsed>seen&&!total.maxTicks.compare_exchange_weak(seen,elapsed,std::memory_order_relaxed););
        }
        Scope(const Scope&)=delete;Scope& operator=(const Scope&)=delete;
    };
    // Owned active ragdolls and enabled supplemental limbs, set by their updates.
    inline std::atomic<std::uint32_t> ragdolls{},supplements{};
    // Frame callback: turns sampling on or off and logs the last second.
    void report(bool on);
}
