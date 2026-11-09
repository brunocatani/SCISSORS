#include "PowerArmor.h"
#include <RE/Bethesda/Actor.h>
#include <RE/Bethesda/TESBoundObjects.h>
#include <RE/Bethesda/TESObjectREFRs.h>
#include <spdlog/spdlog.h>
#include <cstring>

namespace scissors::power_armor {
    namespace {
        constexpr std::uint32_t kArmorTypePower=0x0004D8A1; // Fallout4.esm ArmorTypePower
        // Biped entries are game slot numbers minus 30, in shells::Region order.
        constexpr std::array<std::size_t,6> kRegionSlots{0,11,12,13,14,15};
        bool powerArmorPiece(const RE::BipedAnim& biped,std::size_t slot) {
            const auto* armor=biped.object[slot].parent.object?biped.object[slot].parent.object->As<RE::TESObjectARMO>():nullptr;
            return armor&&armor->HasKeywordID(kArmorTypePower);
        }
    }
    bool inArmor(const Services& api,RE::Actor* actor) {
        if(!api.grab||!actor)return false;
        rock::api::grab::ReferenceQuery query{};
        query.referenceFormId=actor->GetFormID();query.referenceNativeHandle=actor->GetHandle().native_handle();
        rock::api::grab::PowerArmorTarget target{};
        if(api.grab->queryPowerArmorTarget(api.owner,&query,&target)!=Status::Ok)return false;
        return (target.flags&static_cast<std::uint32_t>(rock::api::grab::TargetDetailFlag::PowerArmorActor))!=0;
    }
    Wearing worn(const Services& api,RE::Actor* actor) {
        Wearing result{};
        if(!inArmor(api,actor))return result;
        result.inArmor=true;
        const auto biped=actor->GetBiped();if(!biped)return result;
        for(std::size_t region=0;region<kRegionSlots.size();++region)
            if(powerArmorPiece(*biped,kRegionSlots[region]))result.pieces|=static_cast<std::uint8_t>(1u<<region);
        return result;
    }
    const void* Shells::shape(const Services& api,const char* body,const Wearing& wearing) {
        if(!body||!wearing.inArmor)return nullptr;
        for(std::size_t i=0;i<shells::kShells.size();++i) {
            const auto& shell=shells::kShells[i];
            if(std::strcmp(shell.body,body)!=0)continue;
            const bool armored=wearing.covers(shell.region);
            const auto& points=armored?shell.armored:shell.frame;
            if(points.empty())return nullptr;
            const auto index=i*2+(armored?1:0);
            if(!_shapes[index]&&!_failed[index]) {
                std::array<RPS::Runtime::Physics::Vector4,252> havok{};
                for(std::size_t p=0;p<points.size();++p)havok[p]={points[p].x,points[p].y,points[p].z,0};
                _shapes[index]=RPS::Runtime::Physics::ShapeFactory{api.havok.module()}.buildConvex({havok.data(),points.size()},0.0f);
                if(!_shapes[index]){_failed[index]=true;spdlog::warn("Power armor hull build failed: body={} armored={}; the native shape stays",body,armored);}
            }
            return _shapes[index].get();
        }
        return nullptr;
    }
    void Shells::clear() noexcept {
        for(auto& shape:_shapes)shape.reset();
        _failed={};
    }
}
