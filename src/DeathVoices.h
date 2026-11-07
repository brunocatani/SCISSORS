#pragma once
#include <cstdint>

namespace RE { class Actor; class HitData; }

// Death lines that match the killing blow, for voice mods that sort their
// death lines (AnotherOne Brutal Death through SCISSORS_Redux_BrutalDeath.esp,
// built by tools/build_brutal_death_patch.py). The patch gates each line on
// the speaker's SCISSORS_DeathVoice value: 0 leaves the mod's random choice,
// 1 silent, 2 quiet, 3 loud. Redux writes the value as a hit lands and clears
// it when the NPC survives, so only the blow that killed decides.
//
// Thread model: before and after run on the thread that processes the hit,
// around the engine's damage handler (actor_hits), the same context in which
// the engine writes Health. The topic-info sink only reads and logs, on the
// thread that announces the line. Without the patch plugin nothing is bound
// and every call returns at once.
namespace redux::death_voices {
    // Game data ready: binds the patch's actor value and the line log.
    void bind() noexcept;
    // Hit thread, before the engine applies damage: what this blow would say if it kills.
    void before(RE::Actor* target,float damage,const RE::HitData& data) noexcept;
    // Hit thread, after: a survivor's value is cleared; a death is logged.
    void after(RE::Actor* target) noexcept;
}
