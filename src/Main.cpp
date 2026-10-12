#include "Services.h"
#include "NpcCollision.h"
#include "BladePenetration.h"
#include "CorpseInteraction.h"
#include "ActorEffects.h"
#include "PhysicalMelee.h"
#include "NativeMeleeBridge.h"
#include <F4SE/F4SE.h>
#include <REL/Relocation.h>
#include <Windows.h>
#include <spdlog/sinks/rotating_file_sink.h>
#include <atomic>

namespace redux {
    class Runtime {
        rock::api::Client _client;
        const rock::api::core::ApiV1* _core{};
        Services _services;
        NpcCollision _npcs;
        BladePenetration _blade;
        PhysicalMelee _melee;
        std::uint64_t _frameCallback{};
        bool _registered{},_registrationFailureLogged{};
        std::atomic<bool> _faulted{};
        template<class F> bool run(F&& function,bool cleanup=false) noexcept {
            if(!cleanup&&_faulted.load(std::memory_order_acquire))return false;
            try {function();return true;}
            catch(...) {if(!_faulted.exchange(true,std::memory_order_acq_rel))try{spdlog::error("Interaction callback failed; requesting owner cleanup");}catch(...){}return false;}
        }
        static Runtime& self(void* context){return *static_cast<Runtime*>(context);}
        static void ROCK_CALL onFrame(const rock::api::core::SnapshotV1* frame,void* context) noexcept {
            if(!frame)return;
            auto& app=self(context);
            app.run([&]{registerFromFrame(context,*frame);},true);
        }
        static void registerFromFrame(void* context,const rock::api::core::SnapshotV1& frame) {
            auto& app=self(context);
            if(app._faulted.load(std::memory_order_acquire)) {
                app.disconnect();
                return;
            }
            // Read only the atomically published Redux settings, never files.
            // Only game-thread policy callbacks read these values; native step
            // callbacks consume the state published by the next update.
            app._services.refreshSettings();
            app._melee.dispatch(app._services,frame);
            if(app._registered)return;
            ni::Callbacks callbacks{};callbacks.context=&app;
            callbacks.update=[](const ni::Frame* frame,void* value) noexcept {auto& app=self(value);app.run([&]{app._npcs.update(app._services,*frame);});};
            callbacks.preCollide=[](const ni::Frame* frame,void* value) noexcept {auto& app=self(value);app.run([&]{app._npcs.step(app._services,*frame);});};
            callbacks.render=[](const ni::Frame* frame,void* value) noexcept {auto& app=self(value);app.run([&]{app._npcs.draw(app._services,*frame);});};
            callbacks.retire=[](const ni::Frame*,void* value) noexcept {auto& app=self(value);app.run([&]{app._melee.retire();app._blade.retire(app._services);app._npcs.clear(app._services);},true);};
            callbacks.weaponUpdate=[](const ni::WeaponFrame* frame,ni::WeaponCommand* command,void* value) noexcept {
                auto& app=self(value);if(!app.run([&]{app._melee.update(app._services,*frame,app._npcs);app._blade.update(app._services,*frame,*command);}))command->result=ni::DriveResult::RetireWeapon;
            };
            callbacks.weaponPreCollide=[](const ni::Frame* frame,void* value) noexcept ->std::uint32_t {auto& app=self(value);bool okay=false;return app.run([&]{okay=app._blade.step(app._services,*frame);})&&okay;};
            callbacks.weaponContact=[](const ni::Contact* contact,void* value) noexcept {auto& app=self(value);app.run([&]{app._melee.contact(app._services,*contact);app._blade.contact(app._services,*contact);});};
            callbacks.weaponRetire=[](const ni::Frame*,void* value) noexcept {auto& app=self(value);app.run([&]{app._melee.retire();app._blade.retire(app._services);},true);};
            callbacks.classifySelection=[](const ni::SelectionQuery* query,ni::SelectionReply* result,void* value) noexcept {auto& app=self(value);app.run([&]{corpse_interaction::classify(app._services,*query,*result);});};
            callbacks.validateSelection=[](const ni::SelectionQuery* query,const ni::SelectionReply* selection,void* value) noexcept ->std::uint32_t {
                auto& app=self(value);bool valid=false;return app.run([&]{valid=corpse_interaction::validate(app._services,*query,*selection);})&&valid;
            };
            callbacks.proximityTarget=[](const ni::ProximityQuery* query,ni::ProximityResult* result,void* value) noexcept {
                self(value).run([&]{actor_effects::proximity(*query,*result);});
            };
            callbacks.impactEffect=[](const ni::ImpactQuery* query,ni::ImpactResult* result,void* value) noexcept {
                self(value).run([&]{actor_effects::impact(*query,*result);});
            };
            callbacks.classifyPush=[](const ni::SelectionQuery* query,void* value) noexcept ->ni::PushKind {
                auto& app=self(value);auto result=ni::PushKind::Blocked;
                app.run([&]{result=actor_effects::classifyPush(app._services,*query);});return result;
            };
            callbacks.extractSelection=[](const ni::SelectionQuery* query,const ni::SelectionReply* selection,ni::ExtractedReference* result,void* value) noexcept ->Status {
                auto& app=self(value);Status status=Status::InternalError;
                return app.run([&]{status=corpse_interaction::extract(app._services,*query,*selection,*result);})?status:Status::InternalError;
            };
            const auto status=app._services.native->registerExtension(app._services.owner,&callbacks);
            if(status==Status::Ok){app._registered=true;spdlog::info("ROCK NativeInteraction 1.1 bound: NPC collision, blade interaction, corpse selection and visualization ready");}
            else if(status!=Status::NotReady&&!app._registrationFailureLogged){app._registrationFailureLogged=true;spdlog::error("Native interaction registration rejected: status={}",static_cast<unsigned>(status));}
        }
    public:
        void connect() noexcept {
            if(_client.owner()||_faulted.load(std::memory_order_acquire))return;
            run([&] {
                const auto module=GetModuleHandleW(L"ROCK.dll");
                const auto query=module?reinterpret_cast<rock::api::QueryInterfaceV1>(GetProcAddress(module,rock::api::kQueryExportName)):nullptr;
                if(_client.connect(query,"SCISSORS_Redux")!=Status::Ok){spdlog::warn("ROCK provider unavailable; waiting for the next load event");return;}
                if(_client.acquire(5,_core)!=Status::Ok||_client.acquire(3,_services.native11)!=Status::Ok) {
                    spdlog::error("Required ROCK NativeInteraction 1.1/Core 1.0 interface is unavailable");_client.close();return;
                }
                _services.native=&_services.native11->v1;_services.owner=_client.owner();_services.configurationRevision=0;
                const auto diagnosticsStatus=_client.acquire(static_cast<std::uint32_t>(rock::api::diagnostics::PermissionV1::Write),_services.diagnostics);
                if(diagnosticsStatus!=Status::Ok)spdlog::warn("Melee hit visualization unavailable: Diagnostics binding status={}",static_cast<unsigned>(diagnosticsStatus));
                if(_core->registerFrameCallbackForOwnerV1(_services.owner,&onFrame,this,&_frameCallback)!=Status::Ok){_client.close();_services.owner=0;spdlog::error("ROCK frame callback registration failed");return;}
                spdlog::info("Connected to ROCK; waiting for its native interaction owner thread");
            });
        }
        void disconnect() noexcept {
            if(!_client.owner())return;
            run([&] {
                native_melee::enable(false);
                const auto status=_client.close();
                if(status!=Status::Ok&&status!=Status::OwnerNotRegistered){spdlog::warn("Owner cleanup deferred: status={}",static_cast<unsigned>(status));return;}
                _registered=false;_registrationFailureLogged=false;_frameCallback=0;_services.owner=0;
            },true);
        }
    };
    Runtime& runtime(){static Runtime value;return value;}
    void message(F4SE::MessagingInterface::Message* value) noexcept {
        if(!value)return;
        switch(value->type) {
        case F4SE::MessagingInterface::kGameLoaded:
        case F4SE::MessagingInterface::kGameDataReady:
        case F4SE::MessagingInterface::kPostLoadGame:
        case F4SE::MessagingInterface::kNewGame:runtime().connect();break;
        // ROCK retires extension resources before world teardown and retains
        // the registration across loading; the next ready update repopulates it.
        default:break;
        }
    }
}
extern "C" __declspec(dllexport) bool F4SEAPI F4SEPlugin_Query(const F4SE::QueryInterface* f4se,F4SE::PluginInfo* info) noexcept {
    try {
        if(!f4se||!info)return false;
        info->infoVersion=F4SE::PluginInfo::kVersion;info->name="SCISSORS_Redux";info->version=0x00000100;
        auto directory=redux::gameDocuments();if(directory.empty())return false;directory/="F4SE";
        std::filesystem::create_directories(directory);directory/="SCISSORS_Redux.log";
        auto sink=std::make_shared<spdlog::sinks::rotating_file_sink_mt>(directory.string(),5*1024*1024,3,true);
        auto logger=std::make_shared<spdlog::logger>("SCISSORS_Redux",std::move(sink));
        logger->set_pattern("%Y-%m-%d %H:%M:%S.%e [%l] %v");logger->set_level(spdlog::level::info);logger->flush_on(spdlog::level::info);spdlog::set_default_logger(logger);
        if(f4se->IsEditor()||!REL::Module::IsVR()||REL::Module::get().version()!=F4SE::RUNTIME_VR_1_2_72){spdlog::error("Fallout4VR.exe 1.2.72 is required");return false;}
        spdlog::info("SCISSORS Redux 0.1.0 query passed: F4SE={} loader={} executable={}",f4se->F4SEVersion().string(),f4se->RuntimeVersion().string(),REL::Module::get().version().string());return true;
    }catch(...){return false;}
}
extern "C" __declspec(dllexport) bool F4SEAPI F4SEPlugin_Load(const F4SE::LoadInterface* f4se) noexcept {
    try {if(!f4se)return false;F4SE::Init(f4se,false);const auto* messages=F4SE::GetMessagingInterface();
        const auto documents=redux::gameDocuments();
        if(documents.empty()||!redux::configuration().initialize(documents/"Mods_Config/SCISSORS_Redux"))return false;
        if(!redux::native_melee::install())return false;
        if(!messages||!messages->RegisterListener(&redux::message))return false;
        spdlog::info("Loaded; NPC features require the independently negotiated ROCK NativeInteraction provider");return true;
    }catch(...){return false;}
}
