#pragma once
#include "Abi.h"

#pragma pack(push, 8)
namespace scissors::api::actors {
    inline constexpr InterfaceId kInterfaceId = InterfaceId::Actors;
    inline constexpr std::uint32_t kMajor = 1;
    inline constexpr std::uint32_t kMinor = 0;
    inline constexpr std::uint32_t kMaxActors = 64;

    enum class HandMask : std::uint32_t
    {
        None = 0,
        Right = 1u << 0,
        Left = 1u << 1,
    };

    /*
     * What SCISSORS currently does to one NPC, as its events left it: the
     * state after the latest event raised, which a subscriber of Events may
     * not have been told yet. It covers the game since the last load: a lost
     * limb or a bleed from before it is not known. SCISSORS follows at most
     * kMaxActors NPCs; when more have a state, the one with nothing but lost
     * parts that changed longest ago is forgotten.
     */
    struct ActorState
    {
        std::uint32_t size{ sizeof(ActorState) };
        std::uint32_t version{ 1 };
        std::uint32_t actorFormId{ 0 };
        // HandMask: the player's hands that hold him.
        std::uint32_t heldHands{ 0 };
        // Bit n: the blade of weapon slot n is past his skin.
        std::uint32_t bladeSlots{ 0 };
        // 1 while a lost arm or leg bleeds him out.
        std::uint32_t bleeding{ 0 };
        // Bit n: the body part of type n came off (types 0 to 31).
        std::uint32_t severedParts{ 0 };
        std::uint32_t reserved{ 0 };
        // Events::Event::sequence of the latest event about him.
        std::uint64_t sequence{ 0 };
    };

    struct Api
    {
        static constexpr InterfaceId interfaceId = kInterfaceId;
        static constexpr std::uint32_t majorVersion = kMajor;
        static constexpr std::uint32_t minorVersion = kMinor;
        // Any thread. Ok with every state field zero for an NPC SCISSORS has
        // nothing on.
        Status(SCISSORS_CALL* getActorState)(std::uint32_t actorFormId, ActorState* outState) noexcept;
        // Any thread. Every NPC with a state: writes up to maxStates of them
        // and the count written. Each outStates[i].size must be set.
        Status(SCISSORS_CALL* copyActorStates)(ActorState* outStates, std::uint32_t maxStates, std::uint32_t* outCount) noexcept;
    };

    static_assert(sizeof(ActorState) == 40 && sizeof(Api) == 16);
}
#pragma pack(pop)
