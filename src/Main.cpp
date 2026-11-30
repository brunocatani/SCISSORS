#include "Services.h"
#include "BulletForce.h"
#include "DeathForce.h"
#include "Dismemberments.h"
#include "BodyCuts.h"
#include "GoreInsides.h"
#include "SavedBlood.h"
#include "NpcCollision.h"
#include "BladePenetration.h"
#include "CorpseInteraction.h"
#include "ActorEffects.h"
#include "PhysicalMelee.h"
#include "NativeMeleeBridge.h"
#include "TestTargets.h"
#include "PassiveNpcs.h"
#include "SpawnedNpcs.h"
#include "Telemetry.h"
#include "Decals.h"
#include "Blood.h"
#include "BloodPools.h"
#include "ActorHits.h"
#include "BleedOuts.h"
#include "DeathVoices.h"
#include "ActiveRagdoll.h"
#include "RagdollImpacts.h"
#include "ThrownHits.h"
#include "HeldActors.h"
#include "ActorMovement.h"
#include "Profile.h"
#include "SurfacePaint.h"
#include "WeaponBlood.h"
#include "WorldPaint.h"
#include "ModsConfigClient.h"
#include "Provider.h"
#include <F4SE/F4SE.h>
#include <REL/Relocation.h>
#include <Windows.h>
#include <spdlog/sinks/rotating_file_sink.h>
#include <atomic>

namespace scissors {
    namespace {
        // A loaded ROCK that does not serve the API SCISSORS was built for is logged
        // and leaves the NPC features off, as a missing ROCK does. SCISSORS requests
        // the exact versions its ROCK headers declare, so every version refusal is a
        // real mismatch.
        bool isVersionRefusal(Status status) {
            return status==Status::UnknownInterface||status==Status::UnsupportedMajor||status==Status::UnsupportedMinor||
                status==Status::TableTooSmall||status==Status::InvalidSize;
        }
        void reportRockMismatch(const char* reason) {
            spdlog::error("SCISSORS does not work with the loaded ROCK ({}): they were built for different ROCK versions; the NPC features stay off until they match",reason);
        }
    }
    class Runtime {
        rock::api::Client _client;
        const rock::api::core::Api* _core{};
        Services _services;
        NpcCollision _npcs;
        jiggle::Runtime _jiggle;
        active_ragdoll::Runtime _ragdoll;
        ragdoll_impacts::Runtime _impacts;
        held_actors::Runtime _held;
        std::array<BladePenetration,kWeaponSlots> _blades{BladePenetration{0},BladePenetration{1}};
        using Striker=PhysicalMelee::Striker;
        std::array<PhysicalMelee,kWeaponSlots> _melee{PhysicalMelee{Striker::Weapon,0},PhysicalMelee{Striker::Weapon,1}};
        std::array<PhysicalMelee,2> _fists{PhysicalMelee{Striker::Hand,0},PhysicalMelee{Striker::Hand,1}}; // right, left
        std::uint64_t _frameCallback{},_logFlushed{};
        bool _registered{},_registrationFailureLogged{},_grabEventsBound{};
        std::atomic<bool> _faulted{},_sessionChanged{};
        template<class F> bool run(F&& function,bool cleanup=false) noexcept {
            if(!cleanup&&_faulted.load(std::memory_order_acquire))return false;
            try {function();return true;}
            catch(...) {if(!_faulted.exchange(true,std::memory_order_acq_rel))try{spdlog::error("Interaction callback failed; requesting owner cleanup");}catch(...){}return false;}
        }
        static Runtime& self(void* context){return *static_cast<Runtime*>(context);}
        static bool slotValid(std::uint32_t slot){return slot<kWeaponSlots;}
        // ROCK's frame thread: a reference entered or left a player's hand.
        static void ROCK_CALL onGrabEvent(const rock::api::grab::Event* event,void*) {
            if(!event)return;
            using Kind=rock::api::grab::EventKind;
            const bool left=event->hand==rock::api::Hand::Left;
            if(event->kind==static_cast<std::uint32_t>(Kind::GrabCommitted))thrown_hits::grabbed(left,event->formId);
            else if(event->kind==static_cast<std::uint32_t>(Kind::Released))thrown_hits::released(left,event->formId);
        }
        static void ROCK_CALL onFrame(const rock::api::core::Snapshot* frame,void* context) {
            if(!frame)return;
            auto& app=self(context);
            app.run([&]{app.frame(*frame);},true);
        }
        void frame(const rock::api::core::Snapshot& frame) {
            if(_faulted.load(std::memory_order_acquire)){disconnect();return;}
            // ROCK takes this only on its frame thread.
            if(!_grabEventsBound&&_services.grab) {
                const auto status=_services.grab->setEventCallback(_services.owner,&onGrabEvent,nullptr);
                _grabEventsBound=true;
                if(status!=Status::Ok)spdlog::warn("ROCK Grab event callback refused (status={}); throws stay with the engine",static_cast<unsigned>(status));
            }
            // Only atomically published SCISSORS settings, never files. Native step
            // callbacks consume the state published by the next update.
            _services.refreshSettings();
            // The first frame of a loaded or new game: what remembers the old session's actors goes.
            if(_sessionChanged.exchange(false,std::memory_order_acq_rel)) {
                blood::clearSession();bleed_outs::clear();thrown_hits::clear();death_voices::clearSession();
                // Last: what the lines above raised belongs to the old game too.
                provider::clearSession();
                spdlog::info("Session changed: blood, pools, bleed-outs, throws and death verdicts of the old game cleared");
            }
            // The log is buffered once frames run: a flush for every info line
            // was a file write on whichever thread logged, the render thread
            // and the hit thread among them. Info lines reach the file within
            // a second, from here; warnings and errors at once. Until the
            // first frame every line is still flushed as it is written, so a
            // failed load leaves its whole log.
            if(const auto now=GetTickCount64();now-_logFlushed>=1000) {
                if(!_logFlushed)spdlog::default_logger_raw()->flush_on(spdlog::level::warn);
                _logFlushed=now;spdlog::default_logger_raw()->flush();
            }
            // The bench's telemetry key also samples the profiler and the ragdoll's bone tracking.
            profile::report(_services.settings.profile||_services.settings.telemetry);
            const profile::Scope scope{profile::Section::Frame};
            telemetry::sync(_services.settings.telemetry);
            active_ragdoll::trace(_services.settings.telemetry);
            death_falls::trace(_services.settings.telemetry);
            native_melee::enable(_services.settings.loaded);
            blood::enable(_services.settings.blood);
            // BloodEffects keeps the game's decals so its wounds stay; GameBloodFixes keeps them with blood off.
            decals::keepAll(_services.settings.blood||_services.settings.gameBloodFixes);
            blood::enableCraterCuts(_services.settings.craterMeshCuts);
            bullet_force::enable(_services.settings.shotImpacts);
            death_force::enable(_services.settings.loaded);
            ragdoll_impacts::enable(_services.settings.loaded&&actor_hits::installed(),_services.settings.shotImpacts);
            // The wound test mode promises hits never push NPCs.
            ragdoll_impacts::enableStumbles(_services.settings.shotStumbles&&!_services.settings.invincibleNpcs&&active_ragdoll::available());
            stumbles::authoredReactions(_services.settings.authoredReactions);
            test_targets::enable(_services.settings.invincibleNpcs);
            passive_npcs::update(_services.settings.passiveNpcs);
            spawned_npcs::update();
            {const profile::Scope blood{profile::Section::Blood};blood::update(_services,frame);}
            _services.draw.begin();
            for(auto& melee:_melee)melee.dispatch(_services,frame);
            for(auto& fist:_fists)fist.dispatch(_services,frame);
            native_melee::report();
            {const profile::Scope bleeding{profile::Section::BleedOuts};bleed_outs::update(_services,frame);}
            _npcs.draw(_services);
            _services.draw.flush();
            // Other mods hear this frame's events here, outside every SCISSORS lock and physics step.
            provider::dispatch();
            if(!_registered)registerExtension();
        }
        void registerExtension() {
            ni::Callbacks callbacks{};callbacks.context=this;
            _services.balance=&_impacts.balance();
            callbacks.update=[](const ni::Frame* frame,void* value) noexcept {
                auto& app=self(value);
                app.run([&] {
                    app._services.havok.bind(frame->world,frame->bhkWorld,frame->gameToHavok,frame->havokToGame);
                    // Before NPC collision: limbs added to the world gain native
                    // presence and their supplements retire in the same update.
                    // Impacts after the ragdoll update: it has just validated every owned actor.
                    {const profile::Scope scope{profile::Section::RagdollUpdate};app._ragdoll.update(app._services,*frame);app._impacts.update(app._services,*frame);
                        app._held.update(app._services,*frame);}
                    {const profile::Scope scope{profile::Section::NpcUpdate};app._npcs.update(app._services,*frame);app._npcs.press(app._jiggle);app._jiggle.update(*frame);}
                    const profile::Scope scope{profile::Section::FistUpdate};
                    for(auto& fist:app._fists)fist.update(app._services,*frame,app._npcs);
                });
            };
            callbacks.preCollide=[](const ni::Frame* frame,void* value) noexcept {
                auto& app=self(value);
                // A new substep means the previous physics step completed.
                const profile::Scope scope{profile::Section::NpcStep};
                app.run([&]{app._services.havok.completedStep();app._npcs.step(app._services,*frame);});
            };
            callbacks.retire=[](const ni::Frame* frame,void* value) noexcept {
                auto& app=self(value);
                app.run([&] {
                    for(auto& melee:app._melee)melee.retire();
                    for(auto& fist:app._fists)fist.retire();
                    for(auto& blade:app._blades)blade.retire(app._services);
                    app._npcs.clear(app._services,false);
                    app._jiggle.clear();
                    if(frame)app._ragdoll.retire(*frame);else app._ragdoll.clear(false,"cleared: ROCK retired without a frame");
                    app._impacts.clear();
                    app._held.clear();
                    app._services.havok.retireWorld();
                },true);
            };
            callbacks.weaponUpdate=[](const ni::WeaponFrame* frame,ni::WeaponCommand* command,void* value) noexcept {
                auto& app=self(value);if(!slotValid(frame->weaponSlot))return;
                const profile::Scope scope{profile::Section::WeaponUpdate};
                app.run([&] {
                    {const profile::Scope melee{profile::Section::MeleeUpdate};app._melee[frame->weaponSlot].update(app._services,*frame,app._npcs,app._blades[frame->weaponSlot].inserted());}
                    BladePenetration::Insertion insertion{};
                    {const profile::Scope blade{profile::Section::BladeUpdate};app._blades[frame->weaponSlot].update(app._services,*frame,*command,insertion);}
                    if(insertion.valid)app._melee[frame->weaponSlot].insert(app._services,insertion.target,insertion.point,insertion.axis,insertion.velocity,insertion.damageScale,
                        insertion.phase,insertion.depth);
                });
            };
            callbacks.weaponPreCollide=[](const ni::Frame* frame,std::uint32_t slot,void* value) noexcept ->std::uint32_t {
                auto& app=self(value);if(!slotValid(slot))return 1;
                const profile::Scope scope{profile::Section::WeaponStep};
                bool okay=false;return app.run([&]{okay=app._blades[slot].step(app._services,*frame);})&&okay;
            };
            callbacks.weaponContact=[](const ni::Contact* contact,void* value) noexcept {
                auto& app=self(value);if(!slotValid(contact->weaponSlot))return;
                const profile::Scope scope{profile::Section::WeaponContact};
                app.run([&] {
                    app._melee[contact->weaponSlot].contact(app._services,*contact);
                    app._blades[contact->weaponSlot].contact(app._services,*contact);
                });
            };
            callbacks.weaponRetire=[](const ni::Frame*,std::uint32_t slot,void* value) noexcept {
                auto& app=self(value);if(!slotValid(slot))return;
                app.run([&]{app._melee[slot].retire();app._blades[slot].retire(app._services);},true);
            };
            callbacks.handContact=[](const ni::HandContact* contact,void* value) noexcept {
                auto& app=self(value);if(contact->hand>=app._fists.size())return;
                const profile::Scope scope{profile::Section::HandContact};
                app.run([&]{app._fists[contact->hand].contact(app._services,*contact);app._jiggle.touched(app._services,*contact);});
            };
            callbacks.classifySelection=[](const ni::SelectionQuery* query,ni::SelectionReply* result,void* value) noexcept {
                auto& app=self(value);app.run([&]{corpse_interaction::classify(app._services,*query,*result);});
            };
            callbacks.validateSelection=[](const ni::SelectionQuery* query,const ni::SelectionReply* selection,void* value) noexcept ->std::uint32_t {
                auto& app=self(value);bool valid=false;return app.run([&]{valid=corpse_interaction::validate(app._services,*query,*selection);})&&valid;
            };
            callbacks.extractSelection=[](const ni::SelectionQuery* query,const ni::SelectionReply* selection,ni::ExtractedReference* result,void* value) noexcept ->Status {
                auto& app=self(value);Status status=Status::InternalError;
                return app.run([&]{status=corpse_interaction::extract(app._services,*query,*selection,*result);})?status:Status::InternalError;
            };
            callbacks.proximityTarget=[](const ni::ProximityQuery* query,ni::ProximityResult* result,void* value) noexcept {
                self(value).run([&]{actor_effects::proximity(*query,*result);});
            };
            callbacks.impactEffect=[](const ni::ImpactQuery* query,ni::ImpactResult* result,void* value) noexcept {
                self(value).run([&]{actor_effects::impact(*query,*result);});
            };
            const auto status=_services.native->registerExtension(_services.owner,&callbacks);
            if(status==Status::Ok){_registered=true;spdlog::info("ROCK NativeInteraction 2.0 bound: NPC collision, blade interaction and physical melee for both weapon slots and free hands, corpse selection ready");}
            else if(status!=Status::NotReady&&!_registrationFailureLogged){_registrationFailureLogged=true;spdlog::error("Native interaction registration rejected: status={}",static_cast<unsigned>(status));}
        }
    public:
        // Any thread (F4SE delivers loads off the game thread): the next frame clears the old session.
        void sessionChanged() noexcept {_sessionChanged.store(true,std::memory_order_release);}
        // Load time; without it NPC bodies stay off while other features run.
        void initialize() noexcept {run([&]{(void)_services.havok.initialize();},true);}
        void connect() noexcept {
            if(_client.owner()||_faulted.load(std::memory_order_acquire))return;
            run([&] {
                const auto module=GetModuleHandleW(L"ROCK.dll");
                if(!module){spdlog::warn("ROCK.dll is not loaded; NPC features stay off");return;}
                const auto query=reinterpret_cast<rock::api::QueryInterfaceV1>(GetProcAddress(module,rock::api::kQueryExportName));
                if(!query){reportRockMismatch("no ROCKAPI_QueryInterfaceV1 export");return;}
                if(const auto status=_client.connect(query,"SCISSORS");status!=Status::Ok){
                    spdlog::warn("ROCK provider unavailable (status={}); waiting for the next load event",static_cast<unsigned>(status));
                    if(isVersionRefusal(status))reportRockMismatch("Core");
                    return;
                }
                constexpr auto corePermissions=static_cast<std::uint32_t>(rock::api::core::Permission::Read)|static_cast<std::uint32_t>(rock::api::core::Permission::Callbacks);
                const auto coreStatus=_client.acquire(corePermissions,_core);
                const auto nativeStatus=coreStatus==Status::Ok?_client.acquire(ni::kSupportedPermissions,_services.native):Status::NotReady;
                const auto handsStatus=nativeStatus==Status::Ok?_client.acquire(rock::api::hands::kSupportedPermissions,_services.hands):Status::NotReady;
                if(coreStatus!=Status::Ok||nativeStatus!=Status::Ok||handsStatus!=Status::Ok) {
                    spdlog::error("ROCK Core / NativeInteraction / Hands 2.0 unavailable: core={} native={} hands={}",static_cast<unsigned>(coreStatus),
                        static_cast<unsigned>(nativeStatus),static_cast<unsigned>(handsStatus));
                    if(isVersionRefusal(coreStatus)||isVersionRefusal(nativeStatus)||isVersionRefusal(handsStatus))reportRockMismatch("Core, NativeInteraction or Hands");
                    _client.close();_services.native=nullptr;_services.hands=nullptr;return;
                }
                // Held-NPC behaviour and thrown hits; grabbing itself is ROCK's.
                constexpr auto grabPermissions=static_cast<std::uint32_t>(rock::api::grab::Permission::Read)|static_cast<std::uint32_t>(rock::api::grab::Permission::Write);
                if(const auto status=_client.acquire(grabPermissions,_services.grab);status!=Status::Ok){
                    _services.grab=nullptr;spdlog::warn("ROCK Grab 2.0 unavailable (status={}); held NPCs stay unaffected and throws stay with the engine",static_cast<unsigned>(status));
                    if(isVersionRefusal(status))reportRockMismatch("Grab");
                }
                // Latching onto power armor wearers only; their collision runs without it.
                if(const auto status=_client.acquire(rock::api::touch::kSupportedPermissions,_services.touch);status!=Status::Ok){
                    _services.touch=nullptr;spdlog::warn("ROCK Touch 2.0 unavailable (status={}); power armor wearers cannot be held",static_cast<unsigned>(status));
                    if(isVersionRefusal(status))reportRockMismatch("Touch");
                }
                // Blood spatter only; wounds and every other feature run without it.
                if(const auto status=_client.acquire(static_cast<std::uint32_t>(rock::api::collision::Permission::Read),_services.collision);status!=Status::Ok){
                    _services.collision=nullptr;spdlog::warn("ROCK Collision 2.0 unavailable (status={}); blood spatter disabled",static_cast<unsigned>(status));
                    if(isVersionRefusal(status))reportRockMismatch("Collision");
                }
                _services.owner=_client.owner();_services.configurationRevision=0;
                if(_core->registerFrameCallback(_services.owner,&onFrame,this,&_frameCallback)!=Status::Ok){_client.close();_services.owner=0;spdlog::error("ROCK frame callback registration failed");return;}
                spdlog::info("Connected to ROCK; waiting for its native interaction owner thread");
            });
        }
        void disconnect() noexcept {
            if(!_client.owner())return;
            run([&] {
                native_melee::enable(false);blood::enable(false);decals::keepAll(false);ragdoll_impacts::enable(false,false);test_targets::enable(false);passive_npcs::update(false);_held.clear();_impacts.clear();bleed_outs::clear();
                thrown_hits::clear();
                const auto status=_client.close();
                if(status!=Status::Ok&&status!=Status::OwnerNotRegistered){spdlog::warn("Owner cleanup deferred: status={}",static_cast<unsigned>(status));return;}
                _registered=false;_registrationFailureLogged=false;_grabEventsBound=false;_frameCallback=0;_services.owner=0;_services.collision=nullptr;_services.grab=nullptr;_services.touch=nullptr;
            },true);
        }
    };
    Runtime& runtime(){static Runtime value;return value;}
    void message(F4SE::MessagingInterface::Message* value) noexcept {
        if(!value)return;
        switch(value->type) {
        // Every plugin's DLL is loaded: Mods Config FO4 VR, when installed, takes SCISSORS' client.
        case F4SE::MessagingInterface::kPostLoad:mods_config_client::connect();break;
        case F4SE::MessagingInterface::kGameDataReady:
            blood::bindArt();blood_pools::prepare();bullet_force::bindAmmunition();surface_paint::loadFlesh();weapon_blood::install();gore_insides::prepare();active_ragdoll::bindActions();stumbles::bindActions();death_voices::bind();spawned_npcs::bind();runtime().connect();break;
        case F4SE::MessagingInterface::kPreLoadGame:runtime().sessionChanged();break;
        case F4SE::MessagingInterface::kNewGame:runtime().sessionChanged();runtime().connect();break;
        case F4SE::MessagingInterface::kGameLoaded:
        case F4SE::MessagingInterface::kPostLoadGame:runtime().connect();break;
        // ROCK retires extension resources before world teardown and keeps the
        // registration across loading; the next ready update repopulates it.
        default:break;
        }
    }
}
extern "C" __declspec(dllexport) bool F4SEAPI F4SEPlugin_Query(const F4SE::QueryInterface* f4se,F4SE::PluginInfo* info) noexcept {
    try {
        if(!f4se||!info)return false;
        info->infoVersion=F4SE::PluginInfo::kVersion;info->name="SCISSORS";info->version=0x00000100;
        auto directory=scissors::gameDocuments();if(directory.empty())return false;directory/="F4SE";
        std::filesystem::create_directories(directory);directory/="SCISSORS.log";
        auto sink=std::make_shared<spdlog::sinks::rotating_file_sink_mt>(directory.string(),5*1024*1024,3,true);
        auto logger=std::make_shared<spdlog::logger>("SCISSORS",std::move(sink));
        logger->set_pattern("%Y-%m-%d %H:%M:%S.%e [%l] %v");logger->set_level(spdlog::level::info);logger->flush_on(spdlog::level::info);spdlog::set_default_logger(logger);
        if(f4se->IsEditor()||!REL::Module::IsVR()||REL::Module::get().version()!=F4SE::RUNTIME_VR_1_2_72){spdlog::error("Fallout4VR.exe 1.2.72 is required");return false;}
        spdlog::info("SCISSORS {} query passed: F4SE={} loader={} executable={}",SCISSORS_VERSION,f4se->F4SEVersion().string(),f4se->RuntimeVersion().string(),REL::Module::get().version().string());return true;
    }catch(...){return false;}
}
extern "C" __declspec(dllexport) bool F4SEAPI F4SEPlugin_Load(const F4SE::LoadInterface* f4se) noexcept {
    try {if(!f4se)return false;F4SE::Init(f4se,false);const auto* messages=F4SE::GetMessagingInterface();
        const auto documents=scissors::gameDocuments();
        if(documents.empty()||!scissors::Configuration::instance().initialize(documents/"Mods_Config/SCISSORS"))return false;
        // One trampoline for every call-site hook: a second allocation would
        // release the first while its hooks still jump through it.
        F4SE::AllocTrampoline(1024);
        if(!scissors::native_melee::install())return false;
        // Optional: a failed preflight leaves throws with the engine.
        (void)scissors::thrown_hits::install();
        // Optional: a failed preflight leaves every round its record's force.
        (void)scissors::bullet_force::install();
        // Optional: a failed preflight leaves a killed body the engine's whole throw.
        (void)scissors::death_force::install();
        (void)scissors::body_cuts::install();
        (void)scissors::gore_insides::install();
        (void)scissors::saved_blood::install();
        // Optional: blood and ragdoll shot impacts take hits through this one
        // call; a failed preflight leaves vanilla blood and no shot impacts.
        const bool hits=scissors::actor_hits::install();
        // The decal fixes need only the decal manager; blood needs the hit hook too.
        const bool decalsReady=scissors::decals::install();
        if(hits&&decalsReady)(void)scissors::blood::install();
        // Optional developer test mode; a failed preflight leaves hits native.
        (void)scissors::test_targets::install();
        (void)scissors::stumbles::install();
        // Optional: a failed preflight leaves death lines as the voice mod picks them.
        (void)scissors::death_voices::install();
        // Optional: a failed preflight leaves a severed limb without a bleed.
        (void)scissors::bleed_outs::install();
        // Optional: a failed preflight leaves every dismemberment without a stump, a bleed or a loud death.
        (void)scissors::dismemberments::install();
        // Optional developer test mode; a failed preflight leaves AI untouched.
        (void)scissors::passive_npcs::install();
        // Optional: a failed preflight leaves ActiveRagdoll without effect.
        (void)scissors::active_ragdoll::install();
        // Optional: a failed preflight leaves held NPCs without knockdowns.
        (void)scissors::movement::install();
        // Optional: a failed preflight leaves held NPCs unaffected.
        (void)scissors::held_actors::install();
        // Optional: a failed preflight leaves surface paint off.
        if(scissors::surface_paint::install())(void)scissors::world_paint::install();
        scissors::runtime().initialize();
        if(!messages||!messages->RegisterListener(&scissors::message))return false;
        spdlog::info("Loaded; NPC features require ROCK NativeInteraction 2.0");return true;
    }catch(...){return false;}
}
