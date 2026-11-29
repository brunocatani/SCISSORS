#include "PCH.h"
#include "SavedBlood.h"
#include "Configuration.h"
#include "SurfacePaint.h"
#include "WorldPaint.h"
#include <F4SE/API.h>
#include <F4SE/Interfaces.h>

namespace scissors::saved_blood {
    namespace {
        constexpr std::uint32_t kUniqueId='SCIS',kBodyPaint='BPNT',kWorldStains='WPNT',kWeaponPaint='WBLD';

        // SaveBlood (consumer, default off), read as each callback runs. Off:
        // nothing is written and a save's records are passed over, so a load
        // starts without blood. Blood still lasts the session either way.
        bool saving() noexcept {
            config::Snapshot snapshot;
            return Configuration::instance().snapshot(snapshot)&&Settings::fromBits(snapshot.values).saveBlood;
        }
        void onSave(const F4SE::SerializationInterface* io) {
            if(!io||!saving())return;
            surface_paint::save(*io);
            surface_paint::saveItems(*io);
            world_paint::save(*io);
        }
        void onRevert(const F4SE::SerializationInterface*) {
            surface_paint::revert();
            world_paint::revert();
        }
        void onLoad(const F4SE::SerializationInterface* io) {
            if(!io)return;
            const bool kept=saving();
            std::uint32_t type{},version{},length{};
            while(io->GetNextRecordInfo(type,version,length)) {
                if(!kept)continue;
                if(type==kBodyPaint)surface_paint::load(*io,version,length);
                else if(type==kWorldStains)world_paint::load(*io,version,length);
                else if(type==kWeaponPaint)surface_paint::loadItems(*io,version,length);
                else spdlog::warn("Saved blood: unknown co-save record {:08X} skipped",type);
            }
        }
    }

    bool install() noexcept {
        try {
            const auto* io=F4SE::GetSerializationInterface();
            if(!io){spdlog::warn("Saved blood: F4SE offers no serialization; blood lasts only the session");return false;}
            io->SetUniqueID(kUniqueId);
            io->SetSaveCallback(&onSave);
            io->SetRevertCallback(&onRevert);
            io->SetLoadCallback(&onLoad);
            spdlog::info("Saved blood: body paint, weapon paint and world stains go into the co-save while SaveBlood is on");
            return true;
        }catch(...){spdlog::error("Saved blood: registering the co-save failed; blood lasts only the session");return false;}
    }
}
