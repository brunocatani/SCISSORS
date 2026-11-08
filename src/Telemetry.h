#pragma once
#include <cstdint>

/*
 * Developer telemetry for the external FO4VR test bench (devbench `rps` tools).
 *
 * While the developer setting bDebugTestbenchTelemetry is on, SCISSORS publishes
 * its melee events into the shared-memory ring `Local\RPS_Telemetry_SCISSORS`:
 * every NPC contact of a weapon slot or free hand with its admission outcome,
 * every strike with the damage the native hit built, and blade penetration
 * entries and releases. The ring layout is the bench's common ring contract
 * (64-byte header, fixed records, 24-byte record prefix); the payload below is
 * a contract with the bench's reader (`rps\mcp\scissors_ring.py`). Bump
 * kSchemaVersion on any change and never reuse an enum value.
 *
 * Thread model: sync() and write() run on the game thread only (the
 * NativeInteraction update and weapon callbacks and the Core frame callback);
 * a mutex still serializes them. active() is one relaxed load and may run on
 * any thread, so physics callbacks can skip work while the ring is closed.
 */
namespace scissors::telemetry {
    // 2: the contact normal keeps ROCK's orientation (target toward striker),
    // so -velocity.normal is the closing speed admission uses; NoNormal added.
    inline constexpr std::uint32_t kSchemaVersion = 2;

    enum class Event : std::uint16_t { Contact = 1, Strike = 2, BladeEnter = 3, BladeRelease = 4 };
    enum class Striker : std::uint8_t { Weapon = 0, Hand = 1 };
    // What happened to one contact. Struck = it opened a strike (a Strike event follows).
    enum class Outcome : std::uint8_t {
        Struck = 0,
        Slow = 1,        // closing speed below the striker's minimum (sliding, withdrawing or too slow)
        Latched = 2,     // this actor was already struck in the current contact episode
        OffSurface = 3,  // a blade's guard or handle, not its edge
        Forearm = 4,     // a hand's forearm only blocks
        WeaponClash = 5, // the NPC's own weapon
        Unresolved = 6,  // no live actor, limb node or body identity
        Stale = 7,       // the contact outlived its world, weapon generation or age
        Overflow = 8,    // the strike queue was full
        NoNormal = 9,    // the manifold had no usable normal, so no closing speed
    };
    enum class Surface : std::uint8_t { None = 0, Blade = 1, Body = 2, Palm = 10, Finger = 11, Forearm = 12 };

    // 96 bytes. Points in game units (world), normal unit length (target toward
    // the striker), velocity in metres per second with HMD translation removed.
    struct Payload {
        Event event{};
        Striker striker{};
        std::uint8_t index{};   // weapon slot (0 primary, 1 second weapon) or hand (0 right, 1 left)
        Outcome outcome{};      // Contact
        Surface surface{};
        std::uint8_t submitted{}; // Strike: the native hit was applied
        std::uint8_t reserved{};
        std::uint32_t weaponForm{}; // 0 for a hand
        std::uint32_t actorForm{};
        std::uint32_t targetBody{};
        std::uint32_t targetLayer{};
        float point[3]{};
        float normal[3]{};
        float velocity[3]{};
        float speed{};
        // Strike: weapon and limb damage in the HitData when the native impact
        // builder ran, after the stroke's damage scale (before the target's
        // resistances). BladeEnter: maximum depth (game units).
        float value[2]{};
        char label[24]{}; // Contact/Strike: limb node name. BladeRelease: reason.
    };
    static_assert(sizeof(Payload) == 96);

    // Game thread. Opens the ring when enabled turns on, closes it when it turns off.
    void sync(bool enabled) noexcept;
    [[nodiscard]] bool active() noexcept;
    // Game thread. No-op while the ring is closed.
    void write(std::uint64_t frameIndex, const Payload& payload) noexcept;
}
