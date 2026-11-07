#pragma once

// Death lines that match the killing blow, for voice mods that sort their
// death lines (AnotherOne Brutal Death through SCISSORS_Redux_BrutalDeath.esp,
// built by tools/build_brutal_death_patch.py). The patch gates each line on
// the speaker's SCISSORS_DeathVoice value: 0 leaves the mod's random choice,
// 1 silent, 2 quiet, 3 loud.
//
// Redux wraps the engine's hit handling (140E526D0) at its one call: before
// it, a living NPC gets the verdict of the blow about to land; after it, a
// survivor is set back to 0. The engine kills inside that handling and picks
// the death line there or about a frame later, so the verdict is always in
// place, and only a killing blow is ever left on an actor.
//
// Thread model: the wrap runs on the thread that processes the hit, the same
// context in which the engine writes Health. The topic-info sink only reads
// and logs, on the thread that announces the line. Without the patch plugin
// nothing is bound and the wrap passes straight through.
namespace redux::death_voices {
    // Load time, after the trampoline: hooks the hit handling's call site.
    bool install();
    // Game data ready: binds the patch's actor value and the line log.
    void bind() noexcept;
}
