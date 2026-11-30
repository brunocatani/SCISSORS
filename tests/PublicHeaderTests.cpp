// The published ABI of include/SCISSORS: record sizes and field offsets that
// binaries built against these headers rely on, and the consumer helper
// against a provider that answers as SCISSORS does. Each header is also
// compiled alone (tests/public_headers).
#include <SCISSORS/Actors.h>
#include <SCISSORS/Discovery.h>
#include <SCISSORS/Events.h>
#include <SCISSORS/Hits.h>
#include <cstdio>
#include <type_traits>

namespace api = scissors::api;

static_assert(std::is_standard_layout_v<api::events::Event> && std::is_trivially_copyable_v<api::events::Event>);
static_assert(sizeof(api::events::Event) == 64);
static_assert(offsetof(api::events::Event, kind) == 8 && offsetof(api::events::Event, actorFormId) == 12);
static_assert(offsetof(api::events::Event, bodyPart) == 16 && offsetof(api::events::Event, hand) == 20);
static_assert(offsetof(api::events::Event, weaponSlot) == 24 && offsetof(api::events::Event, sourceFormId) == 28);
static_assert(offsetof(api::events::Event, flags) == 32 && offsetof(api::events::Event, value) == 36);
static_assert(offsetof(api::events::Event, point) == 40 && offsetof(api::events::Event, sequence) == 56);
static_assert(sizeof(api::events::Subscription) == 96);
static_assert(offsetof(api::events::Subscription, modName) == 8 && offsetof(api::events::Subscription, kindMask) == 72);
static_assert(offsetof(api::events::Subscription, callback) == 80 && offsetof(api::events::Subscription, userData) == 88);
static_assert(sizeof(api::events::Api) == 16);

static_assert(std::is_standard_layout_v<api::actors::ActorState> && sizeof(api::actors::ActorState) == 40);
static_assert(offsetof(api::actors::ActorState, actorFormId) == 8 && offsetof(api::actors::ActorState, heldHands) == 12);
static_assert(offsetof(api::actors::ActorState, bladeSlots) == 16 && offsetof(api::actors::ActorState, bleeding) == 20);
static_assert(offsetof(api::actors::ActorState, severedParts) == 24 && offsetof(api::actors::ActorState, sequence) == 32);
static_assert(sizeof(api::actors::Api) == 16);

static_assert(std::is_standard_layout_v<api::hits::HitNote> && sizeof(api::hits::HitNote) == 32);
static_assert(offsetof(api::hits::HitNote, targetFormId) == 8 && offsetof(api::hits::HitNote, flags) == 12);
static_assert(offsetof(api::hits::HitNote, location) == 16 && offsetof(api::hits::HitNote, effectDamage) == 28);
static_assert(sizeof(api::hits::Api) == 8);

static_assert(sizeof(api::InterfaceDescriptorV1) == 32 && offsetof(api::InterfaceDescriptorV1, table) == 24);
static_assert(static_cast<std::uint32_t>(api::InterfaceId::Events) == 1 && static_cast<std::uint32_t>(api::InterfaceId::Actors) == 2 &&
    static_cast<std::uint32_t>(api::InterfaceId::Hits) == 3);
static_assert(api::events::maskOf(api::events::Kind::Held) == 2u && api::events::maskOf(api::events::Kind::KnockedDown) == 1024u);

namespace {
    api::Status SCISSORS_CALL noteHit(const api::hits::HitNote*) noexcept { return api::Status::Ok; }
    constexpr api::hits::Api kHits{ &noteHit };
    // A provider one minor ahead with a larger table, as a later SCISSORS will be.
    api::InterfaceDescriptorV1 descriptor{ sizeof(api::InterfaceDescriptorV1), api::InterfaceId::Hits, api::hits::kMajor, api::hits::kMinor + 1,
        sizeof(kHits) + 8, 0, &kHits };
    api::Status SCISSORS_CALL query(api::InterfaceId id, std::uint32_t major, std::uint32_t minor, std::uint32_t bytes,
        const api::InterfaceDescriptorV1** out) noexcept
    {
        *out = nullptr;
        if (id != descriptor.interfaceId) return api::Status::UnknownInterface;
        if (major != descriptor.major) return api::Status::UnsupportedMajor;
        if (minor > descriptor.minor) return api::Status::UnsupportedMinor;
        if (bytes > descriptor.tableByteSize) return api::Status::TableTooSmall;
        *out = &descriptor;
        return api::Status::Ok;
    }
    int failures = 0;
    void expect(bool condition, const char* what)
    {
        if (!condition) {
            std::printf("FAILED: %s\n", what);
            ++failures;
        }
    }
}

int main()
{
    const api::hits::Api* hits{};
    expect(api::acquire(&query, hits) == api::Status::Ok && hits == &kHits, "a newer minor with a larger table is accepted");
    const api::events::Api* events{};
    expect(api::acquire(&query, events) == api::Status::UnknownInterface && !events, "an interface the provider lacks is refused");
    descriptor.tableByteSize = static_cast<std::uint32_t>(sizeof(kHits)) - 1;
    descriptor.minor = api::hits::kMinor;
    expect(api::acquire(&query, hits) == api::Status::TableTooSmall && !hits, "a table smaller than the consumer's is refused");
    api::QueryInterfaceV1 none{};
    expect(api::acquire(none, hits) == api::Status::InvalidArgument, "a missing export is refused");
    if (!failures) std::printf("ScissorsPublicHeaderTests passed\n");
    return failures;
}
