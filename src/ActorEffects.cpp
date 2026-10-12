#include "ActorEffects.h"
#include <RE/Fallout.h>
#include <spdlog/spdlog.h>
#include <cmath>

namespace redux::actor_effects {
    namespace {
        constexpr std::uint32_t kMaximumProximityActorHandlesScanned=2048;
    [[nodiscard]] inline bool within(
        float radius,
        float deltaX,
        float deltaY,
        float deltaZ) noexcept
    {
        if (!std::isfinite(radius) || radius <= 0.0f ||
            !std::isfinite(deltaX) || !std::isfinite(deltaY) || !std::isfinite(deltaZ)) {
            return false;
        }
        const double distanceSquared =
            static_cast<double>(deltaX) * deltaX +
            static_cast<double>(deltaY) * deltaY +
            static_cast<double>(deltaZ) * deltaZ;
        const double radiusSquared = static_cast<double>(radius) * radius;
        return std::isfinite(distanceSquared) && std::isfinite(radiusSquared) &&
               distanceSquared <= radiusSquared;
    }

    ni::ProximityResult scan(
        RE::TESObjectREFR* ref,
        float radiusGameUnits) noexcept
    {
        ni::ProximityResult result{};result.handled=1;
        auto* player = RE::PlayerCharacter::GetSingleton();
        auto* processLists = RE::ProcessLists::GetSingleton();
        auto* refCell = ref ? ref->GetParentCell() : nullptr;
        if (!ref || ref->IsDeleted() || ref->IsDisabled() ||
            !player || !processLists || !refCell ||
            !std::isfinite(radiusGameUnits) || radiusGameUnits <= 0.0f) {
            return result;
        }

        const RE::NiPoint3 source = ref->GetPosition();
        auto scanHandles = [&](const RE::BSTArray<RE::ActorHandle>& handles) {
            for (const auto& handle : handles) {
                if (result.scanned >= kMaximumProximityActorHandlesScanned) {
                    result.truncated = true;
                    return true;
                }
                ++result.scanned;

                const auto actorPtr = handle.get();
                auto* actor = actorPtr.get();
                if (!actor || actor == player || actor->IsDeleted() || actor->IsDisabled() || actor->IsDead(false)) {
                    continue;
                }

                auto* actorCell = actor->GetParentCell();
                if (!actorCell) {
                    continue;
                }
                if (refCell->IsInterior() || actorCell->IsInterior()) {
                    if (actorCell != refCell) {
                        continue;
                    }
                } else if (actorCell->worldSpace != refCell->worldSpace) {
                    continue;
                }

                const RE::NiPoint3 target = actor->GetPosition();
                if (!within(
                        radiusGameUnits,
                        target.x - source.x,
                        target.y - source.y,
                        target.z - source.z)) {
                    continue;
                }
                if (!player->GetHostileToActor(actor) && !actor->GetHostileToActor(player)) {
                    continue;
                }


                result.targetForm = actor->GetFormID();
                return true;
            }
            return false;
        };

        if (scanHandles(processLists->highActorHandles) ||
            scanHandles(processLists->middleHighActorHandles) ||
            scanHandles(processLists->middleLowActorHandles) ||
            scanHandles(processLists->lowActorHandles)) {
            return result;
        }
        return result;
    }

    }
    void proximity(const ni::ProximityQuery& query,ni::ProximityResult& result) {
        result=scan(reinterpret_cast<RE::TESObjectREFR*>(query.reference),query.radiusGame);
    }
    void impact(const ni::ImpactQuery& query,ni::ImpactResult& result) {
        auto* target=reinterpret_cast<RE::TESObjectREFR*>(query.target);
        auto* player=RE::PlayerCharacter::GetSingleton();
        result.handled=1;
        if(!target||!player||target==player||target->formType!=RE::ENUM_FORM_ID::kACHR||
            !std::isfinite(query.authoredDamage)||query.authoredDamage<=0)return;
        auto* actor=static_cast<RE::Actor*>(target);
        if(actor->IsDead(false))return;
        actor->HandleHealthDamage(player,query.authoredDamage);result.targetForm=actor->GetFormID();
        spdlog::info("Loose impact throwable applied direct authored weapon damage: target={:08X} damage={:.1f}",result.targetForm,query.authoredDamage);
    }
    ni::PushKind classifyPush(Services& api,const ni::SelectionQuery& query) {
        auto* reference=reinterpret_cast<RE::TESObjectREFR*>(query.reference);
        auto* base=reference?reference->GetObjectReference():nullptr;
        ni::BodySnapshot body{};
        if(!api.read(query.body,body))return ni::PushKind::Blocked;
        if((base&&base->Is(RE::ENUM_FORM_ID::kNPC_))||(body.filter&0x7F)==32)return ni::PushKind::PointOnly;
        return ni::PushKind::Unhandled;
    }
}