#include "PCH.h"
#include "SavedBlood.h"
#include "SurfacePaint.h"
#include "WorldPaint.h"
#include <F4SE/API.h>
#include <F4SE/Interfaces.h>

namespace scissors::saved_blood {
    namespace {
        constexpr std::uint32_t kUniqueId='SCIS',kBodyPaint='BPNT',kWorldStains='WPNT',kWeaponPaint='WBLD';

        void onSave(const F4SE::SerializationInterface* io) {
            if(!io)return;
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
            std::uint32_t type{},version{},length{};
            while(io->GetNextRecordInfo(type,version,length)) {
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
            spdlog::info("Saved blood: body paint, weapon paint and world stains go into the co-save");
            return true;
        }catch(...){spdlog::error("Saved blood: registering the co-save failed; blood lasts only the session");return false;}
    }
}
