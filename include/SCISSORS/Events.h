#pragma once
#include "Abi.h"

#pragma pack(push, 8)
namespace scissors::api::events {
    inline constexpr InterfaceId kInterfaceId = InterfaceId::Events;
    inline constexpr std::uint32_t kMajor = 1;
    inline constexpr std::uint32_t kMinor = 0;
    inline constexpr std::uint32_t kMaxSubscribers = 16;

    /*
     * What SCISSORS did to an NPC, or saw happen to one. An event says that
     * something happened, never how SCISSORS brought it about.
     *
     * Fields every kind fills: kind, actorFormId, sequence. The fields a kind
     * does not name below keep their defaults.
     *
     * Held, Released: a player's hand took hold of a living NPC, or no longer
     *   holds him. hand; Held also bodyPart (the limb in the hand).
     * BladeEntered, BladeLeft: the tip of the player's blade broke his skin,
     *   or the blade is no longer driven into him. weaponSlot, sourceFormId
     *   (the weapon's form). BladeEntered: bodyPart, point (the wound), and
     *   EventFlag::Resumed for a lodged blade the hand took again. BladeLeft:
     *   value (the deepest the tip stood past the skin, game units), and
     *   EventFlag::Lodged when the hand let go and the blade stayed in him.
     * Struck: a physical blow of the player's weapon or free hand landed.
     *   bodyPart, point, value (the hit's damage before his resistances),
     *   sourceFormId (the weapon's form, 0 for a free hand), weaponSlot (a
     *   weapon) or hand (EventFlag::Unarmed).
     * ThrownHit: an object the player threw hit him. bodyPart, point, value
     *   (health damage), sourceFormId (the thrown object's base form).
     * Severed: a body part came off, by any cause (a blade, a gunshot, an
     *   explosion, a script). bodyPart; EventFlag::Alive when he survived it.
     * BleedingStarted, BleedingEnded: a living NPC who lost an arm or a leg
     *   began to bleed out (once for each limb lost), or his bleed ended.
     *   BleedingStarted: bodyPart, value (seconds until it kills him at his
     *   health then). BleedingEnded: EventFlag::Died when he is dead as it
     *   ends, by the bleed or anything else.
     * KnockedDown: a held NPC was thrown off his feet. value (the push's force).
     */
    enum class Kind : std::uint32_t
    {
        Held = 1,
        Released = 2,
        BladeEntered = 3,
        BladeLeft = 4,
        Struck = 5,
        ThrownHit = 6,
        Severed = 7,
        BleedingStarted = 8,
        BleedingEnded = 9,
        KnockedDown = 10,
    };

    enum class EventFlag : std::uint32_t
    {
        None = 0,
        Unarmed = 1u << 0,
        Resumed = 1u << 1,
        Lodged = 1u << 2,
        Alive = 1u << 3,
        Died = 1u << 4,
    };

    struct Event
    {
        std::uint32_t size{ sizeof(Event) };
        std::uint32_t version{ 1 };
        Kind kind{};
        std::uint32_t actorFormId{ 0 };
        std::int32_t bodyPart{ kNoBodyPart };
        Hand hand{ Hand::None };
        std::uint32_t weaponSlot{ kNoWeaponSlot };
        std::uint32_t sourceFormId{ 0 };
        std::uint32_t flags{ 0 };
        float value{ 0.0f };
        Point3 point{};
        // Increases by one with every event SCISSORS raises this session.
        std::uint64_t sequence{ 0 };
    };

    // The bit of a kind in Subscription::kindMask.
    constexpr std::uint32_t maskOf(Kind kind) noexcept { return 1u << static_cast<std::uint32_t>(kind); }
    inline constexpr std::uint32_t kAllKinds = 0xFFFF'FFFFu;

    // Game thread, in the order the events were raised, at most once a frame
    // and never inside a physics step or an engine hit. The event is borrowed
    // for the call. Events of a game that a load replaced are dropped.
    using Callback = void(SCISSORS_CALL*)(const Event* event, void* userData) noexcept;

    // modName: nonempty UTF-8, NUL-terminated within the array; it names the
    // subscriber in SCISSORS.log.
    struct Subscription
    {
        std::uint32_t size{ sizeof(Subscription) };
        std::uint32_t version{ 1 };
        char modName[64]{};
        std::uint32_t kindMask{ kAllKinds };
        std::uint32_t reserved{ 0 };
        Callback callback{};
        void* userData{};
    };

    struct Api
    {
        static constexpr InterfaceId interfaceId = kInterfaceId;
        static constexpr std::uint32_t majorVersion = kMajor;
        static constexpr std::uint32_t minorVersion = kMinor;
        // Any thread. The token names the subscription for unsubscribe.
        Status(SCISSORS_CALL* subscribe)(const Subscription* subscription, std::uint64_t* outToken) noexcept;
        // Any thread. Stops future calls but does not wait for one already
        // started: callback and userData must stay valid through it.
        Status(SCISSORS_CALL* unsubscribe)(std::uint64_t token) noexcept;
    };

    static_assert(sizeof(Event) == 64 && sizeof(Subscription) == 96 && sizeof(Api) == 16);
}
#pragma pack(pop)
