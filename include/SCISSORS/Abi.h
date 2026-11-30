#pragma once
#include <cstddef>
#include <cstdint>
#define SCISSORS_CALL __cdecl

// Common value vocabulary of SCISSORS' public interfaces. Feature records
// belong to their own headers.
#pragma pack(push, 8)
namespace scissors::api {
    enum class Status : std::uint32_t
    {
        Ok = 0,
        InvalidArgument = 1,
        // A record's size or version field is not one this build reads.
        InvalidSize = 2,
        CapacityFull = 3,
        NotFound = 4,
        UnknownInterface = 100,
        UnsupportedMajor = 101,
        UnsupportedMinor = 102,
        TableTooSmall = 103,
    };

    enum class InterfaceId : std::uint32_t
    {
        Events = 1,
        Actors = 2,
        Hits = 3,
    };

    enum class Hand : std::uint32_t
    {
        None = 0,
        Right = 1,
        Left = 2,
    };

    // World space, game units.
    struct Point3
    {
        float x{ 0.0f };
        float y{ 0.0f };
        float z{ 0.0f };
    };

    // A body part is the engine's own type number of the struck or held part
    // (BGSBodyPartDefs: on a human 0 torso, head parts 1, 2, 5 and 16, arms 6
    // to 9 and legs 10 to 15; other races number their parts their own way).
    inline constexpr std::int32_t kNoBodyPart = -1;
    // ROCK's weapon slot: 0 the first equipped weapon, 1 the second.
    inline constexpr std::uint32_t kNoWeaponSlot = 0xFFFF'FFFFu;

    static_assert(sizeof(void*) == 8, "SCISSORS requires a 64-bit consumer");
    static_assert(sizeof(Status) == 4 && sizeof(Hand) == 4 && sizeof(Point3) == 12);
}
#pragma pack(pop)
