#pragma once

// Call sites, vtable slots and function entries another plugin may have
// hooked first. A SCISSORS hook calls through whatever is there (the native
// function or the other plugin's detour) instead of turning its feature off;
// only an unrecognised change (a different game binary) still refuses. See
// RPS/Runtime/HookChain.h for what counts as another plugin's detour.
// Load time only.

#include <REL/Relocation.h>
#include <RPS/Runtime/HookChain.h>
#include <spdlog/spdlog.h>

#include <cstdint>
#include <span>

namespace scissors::hook_sites
{
    // What the direct call at `site` reaches: `native`, or another plugin's
    // detour, which the hook then calls instead. Zero when neither.
    [[nodiscard]] inline std::uintptr_t callee(const std::uintptr_t site, const std::uintptr_t native,
        const char* feature) noexcept
    {
        const auto resolved = RPS::Runtime::HookChain::resolveCall(site, native);
        if (resolved.foreign())
            spdlog::info("{}: the call at {:X} is already hooked by {}; SCISSORS calls through it", feature,
                site - REL::Module::get().base(), resolved.owner);
        return resolved ? resolved.callee : 0;
    }

    // What the vtable `slot` holds: `native`, or another plugin's function. Zero when neither.
    [[nodiscard]] inline std::uintptr_t slotCallee(const std::uintptr_t slot, const std::uintptr_t native,
        const char* feature) noexcept
    {
        const auto resolved = RPS::Runtime::HookChain::resolveSlot(slot, native);
        if (resolved.foreign())
            spdlog::info("{}: the vtable slot at {:X} is already replaced by {}; SCISSORS calls through it", feature,
                slot - REL::Module::get().base(), resolved.owner);
        return resolved ? resolved.callee : 0;
    }

    // A native function SCISSORS calls (never patches): its prologue, or another
    // plugin's jump at its entry. Calling the entry runs the function either way.
    [[nodiscard]] inline bool callable(const std::uintptr_t entry, const std::span<const std::uint8_t> prologue) noexcept
    {
        return static_cast<bool>(RPS::Runtime::HookChain::resolveEntry(entry, prologue));
    }
}
