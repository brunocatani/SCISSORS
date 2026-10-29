#pragma once
#include "Services.h"
#include "NpcCollision.h"
#include "PhysicalMeleePolicy.h"
#include <atomic>

namespace redux {
    // Contact-only blade damage for one weapon slot (0 right equip, 1 left equip).
    class PhysicalMelee {
        struct Contact {
            ni::BodyIdentity body{};
            std::uintptr_t world{};
            std::uint64_t generation{},frame{},time{};
            RE::NiPoint3 point{},normal{},velocity{};
            float speed{};
        };
        struct Pending {
            RE::ActorHandle actor{};
            std::uintptr_t root{},node{},collision{};
            std::uint64_t time{},generation{};
            std::uint32_t weapon{};
            RE::NiPoint3 localPoint{},localNormal{},velocity{};
        };
        struct HitMarker {
            Pending contact{}; // Actor handle and identities only; no retained scene pointers.
            std::uint64_t submittedAt{};
            std::uint32_t worldGeneration{},skeletonGeneration{},providerGeneration{};
        };
        std::uint32_t _slot{};
        std::atomic_flag _queueBusy=ATOMIC_FLAG_INIT;
        std::array<Contact,64> _contacts{};
        std::size_t _contactCount{};
        std::array<Pending,16> _pending{};
        std::size_t _pendingCount{};
        std::array<HitMarker,16> _hitMarkers{};
        std::size_t _nextHitMarker{};
        physical_melee::ContactEpisodes _episodes;
        bool _armed{},_previousValid{};
        std::uintptr_t _world{};
        std::uint64_t _generation{};
        std::uint32_t _weapon{},_source{ni::kInvalidBody};
        RE::NiTransform _sourceInWeapon{},_previousRequest{},_request{};
        RE::NiPoint3 _minimum{},_maximum{},_center{},_hmd{},_hmdDelta{};
        float _scale{1},_delta{},_gamePerMeter{};
        std::atomic<std::uint64_t> _dropped{},_stationary{},_outside{},_weaponClashes{};
        std::uint64_t _lastReport{};
        bool resolveBlade(Services&,const ni::WeaponFrame&);
        void drawHits(Services&,const rock::api::core::Snapshot&,std::uint64_t currentTime);
    public:
        explicit PhysicalMelee(std::uint32_t slot):_slot(slot){}
        void contact(Services&,const ni::Contact&);
        void update(Services&,const ni::WeaponFrame&,const NpcCollision&);
        void retire(); // Only inside ROCK's drained lifecycle callbacks.
        void dispatch(Services&,const rock::api::core::Snapshot&); // Core game callback, outside the native mutation gate.
    };
}
