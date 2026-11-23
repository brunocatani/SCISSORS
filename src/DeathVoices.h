#pragma once
#include <cstdint>

namespace RE { class Actor; }

// How a death sounds and how hard the body fights it, judged from the blow
// that killed: head or overkill is silent, neck and chest quiet, belly, pelvis
// and limbs loud, and a lost arm or leg makes any other death loud. Death
// falls read the verdict for the dying struggle; voice mods that sort their
// death lines (AnotherOne Brutal Death through SCISSORS_BrutalDeath.esp,
// built by tools/build_brutal_death_patch.py) get it through the patch's
// SCISSORS_DeathVoice value: 0 leaves the mod's random choice, 1 silent,
// 2 quiet, 3 loud.
//
// SCISSORS wraps the engine's hit handling (140E526D0) at its one call: before
// it, a living NPC gets the verdict of the blow about to land; after it, a
// survivor is set back to 0. The engine kills inside that handling and picks
// the death line there or about a frame later, so the verdict is always in
// place, and only a killing blow is ever left on an actor.
//
// Thread model: the wrap runs on the thread that processes the hit, the same
// context in which the engine writes Health. Verdicts and maimed marks cross
// threads through a locked table. The topic-info sink only reads and logs,
// on the thread that announces the line. Without the patch plugin the value
// is never written, but verdicts are still judged for death falls.
namespace scissors::death_voices {
    enum class Voice : std::uint8_t {Undecided=0,Silent=1,Quiet=2,Loud=3};
    // Load time, after the trampoline: hooks the hit handling's call site.
    bool install();
    // Game data ready: binds Health, the patch's actor value and the line log.
    void bind() noexcept;
    // The verdict of an NPC who died in the last few seconds; Undecided if SCISSORS did not see the blow.
    Voice verdict(std::uint32_t form) noexcept;
    // A living NPC lost an arm or a leg (dismemberments). Any thread.
    void maimed(std::uint32_t form) noexcept;
    // The bleed of a lost limb is about to take his last health (bleed_outs): a loud death.
    // The thread that applies the bleed, before the damage call.
    void bledOut(RE::Actor* target) noexcept;
    // A save load or new game: verdicts and lost limbs were the old session's actors.
    void clearSession() noexcept;
}
