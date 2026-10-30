#include "CorpseInteraction.h"
#include "CorpseEquipment.h"
#include "ActiveRagdoll.h"
#include <RE/Bethesda/Actor.h>
#include <Windows.h>
#include <cstdio>

namespace redux::corpse_interaction {
    namespace {
        bool dynamic(const havok::BodySample& body) {
            if(body.flags&1)return false;
            if((body.flags&6)==6)return false;
            if((body.flags&6)==2)return true;
            return (body.motionProperties&0xFF)==1;
        }
        void reply(ni::SelectionReply& output,ni::SelectionKind kind,const char* reason) {
            output.kind=kind;std::snprintf(output.reason,sizeof(output.reason),"%s",reason);
        }
        std::uintptr_t instance(const ni::SelectionReply& selection) {
            return std::uintptr_t(selection.ticket[4])|(std::uintptr_t(selection.ticket[5])<<32);
        }
    }
    void classify(Services& api,const ni::SelectionQuery& query,ni::SelectionReply& output) {
        auto* reference=reinterpret_cast<RE::TESObjectREFR*>(query.reference);
        if(!reference||reference==RE::PlayerCharacter::GetSingleton()||reference->IsDeleted()||reference->IsDisabled())return;
        auto* base=reference->GetObjectReference();auto* root=reference->Get3D();if(!base||!root)return;
        const bool actor=base->Is(RE::ENUM_FORM_ID::kNPC_);
        if(!actor&&query.stage!=ni::SelectionStage::AfterCoreTypes)return;
        auto* hitNode=reinterpret_cast<RE::NiAVObject*>(query.hitNode);
        if(actor) {
            if(!reference->IsDead(false)) {
                // A limb of an active ragdoll is a physical body driven toward
                // the animation: the hand holds it against the actor's motors.
                havok::BodySample limb{};
                const bool owned=active_ragdoll::owns(reference),readable=owned&&api.read(query.body,limb);
                const bool inside=readable&&limb.identity.ownerNode&&
                    corpse_equipment::nodeContainsNode(api,root,reinterpret_cast<RE::NiAVObject*>(limb.identity.ownerNode),64);
                const bool live=!query.farSelection&&readable&&dynamic(limb)&&(limb.filter&0x7F)==8&&inside;
                static std::uint64_t lastTrace[2]{};
                if(const auto now=GetTickCount64();now-lastTrace[query.farSelection?1:0]>=(query.farSelection?2000u:250u)) {
                    lastTrace[query.farSelection?1:0]=now;
                    const auto* bone=inside?reinterpret_cast<RE::NiAVObject*>(limb.identity.ownerNode)->name.c_str():nullptr;
                    spdlog::info("LIVE_GRAB classify: actor={:08X} body={} bone={} far={} owned={} readable={} layer={} flags={:08X} motionProps={:X} inside={} -> {}",
                        reference->GetFormID(),query.body,bone?bone:"?",query.farSelection,owned,readable,limb.filter&0x7F,limb.flags,limb.motionProperties,inside,live?"live-limb":"blocked");
                }
                if(live){reply(output,ni::SelectionKind::DirectLiveLimb,"live-active-ragdoll-limb");return;}
                reply(output,ni::SelectionKind::Blocked,"live-actor-not-supported");return;
            }
            if(query.farSelection) {
                const auto equipment=corpse_equipment::resolveFarActorEquipmentSelection(api,reference,hitNode,fromApi(query.hitPoint),query.hasHitPoint!=0);
                if(equipment.isUsable()) {
                    reply(output,ni::SelectionKind::ExtractableItem,"far-dead-actor-equipment");
                    output.visualNode=reinterpret_cast<std::uintptr_t>(equipment.visualNode);
                    output.ticket[0]=equipment.actorFormId;output.ticket[1]=equipment.itemFormId;
                    output.ticket[2]=static_cast<std::uint32_t>(equipment.slot);output.ticket[3]=equipment.stackIndex;
                    const auto identity=reinterpret_cast<std::uintptr_t>(equipment.instanceData);
                    output.ticket[4]=static_cast<std::uint32_t>(identity);output.ticket[5]=static_cast<std::uint32_t>(identity>>32);
                    return;
                }
            }
        }
        havok::BodySample body{};const bool readable=api.read(query.body,body);
        const auto layer=body.filter&0x7F;
        if(readable&&dynamic(body)) {
            if(!actor) {
                if(layer==32)reply(output,ni::SelectionKind::DirectDetachedBody,"dynamic-deadbip-body");
                return;
            }
            const bool outside=layer==32&&hitNode&&!corpse_equipment::nodeContainsNode(api,root,hitNode,64);
            if(layer==4||layer==19||layer==20||outside){reply(output,ni::SelectionKind::DirectDetachedBody,"detached-actor-part-dynamic");return;}
            if(layer==8||layer==32||layer==33){reply(output,ni::SelectionKind::DirectConnectedBody,"dead-actor-body-dynamic");return;}
        }
        if(actor)reply(output,ni::SelectionKind::Blocked,query.farSelection?"far-dead-actor-no-equipment":"close-dead-actor-body");
    }
    bool validate(Services& api,const ni::SelectionQuery& query,const ni::SelectionReply& selection) {
        if(selection.kind==ni::SelectionKind::DirectConnectedBody||selection.kind==ni::SelectionKind::DirectDetachedBody||
            selection.kind==ni::SelectionKind::DirectLiveLimb) {
            auto currentQuery=query;currentQuery.stage=ni::SelectionStage::AfterCoreTypes;
            ni::SelectionReply live{};classify(api,currentQuery,live);return live.kind==selection.kind;
        }
        if(selection.kind!=ni::SelectionKind::ExtractableItem)return false;
        auto* reference=reinterpret_cast<RE::TESObjectREFR*>(query.reference);
        if(!reference||reference->GetFormID()!=selection.ticket[0]||!reference->IsDead(false))return false;
        auto* actor=reference->As<RE::Actor>();auto* biped=actor?actor->GetBiped().get():nullptr;
        const auto slot=selection.ticket[2];
        if(!biped||slot>=static_cast<std::uint32_t>(RE::BIPED_OBJECT::kEditorCount))return false;
        const auto& part=biped->object[slot];
        return reinterpret_cast<std::uintptr_t>(part.partClone.get())==selection.visualNode&&
            part.parent.object&&part.parent.object->GetFormID()==selection.ticket[1];
    }
    Status extract(Services& api,const ni::SelectionQuery& query,const ni::SelectionReply& selection,ni::ExtractedReference& output) {
        if(selection.kind!=ni::SelectionKind::ExtractableItem||!query.farSelection)return Status::InvalidArgument;
        auto* actor=reinterpret_cast<RE::TESObjectREFR*>(query.reference);
        if(!actor||actor->GetFormID()!=selection.ticket[0])return Status::TargetInvalid;
        const auto live=corpse_equipment::resolveFarActorEquipmentSelection(api,actor,reinterpret_cast<RE::NiAVObject*>(query.hitNode),fromApi(query.hitPoint),query.hasHitPoint!=0);
        if(!live.isUsable()||live.itemFormId!=selection.ticket[1]||static_cast<std::uint32_t>(live.slot)!=selection.ticket[2]||
            reinterpret_cast<std::uintptr_t>(live.instanceData)!=instance(selection))return Status::GenerationMismatch;
        auto dropped=corpse_equipment::dropFarActorEquipmentSelection(actor,live);
        if(dropped.status!=corpse_equipment::DropStatus::Success||!dropped.droppedRef)return Status::TargetUnavailable;
        output.nativeHandle=dropped.handle.native_handle();output.referenceForm=dropped.droppedFormId;output.itemForm=dropped.itemFormId;
        return Status::Ok;
    }
}
