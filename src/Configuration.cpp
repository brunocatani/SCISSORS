#include "Configuration.h"
#include <Windows.h>
#include <ShlObj.h>
#include <spdlog/spdlog.h>
#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <format>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <thread>

namespace scissors {
    namespace {
        namespace settings=RPS::Settings;
        struct Handle {
            HANDLE value{};
            ~Handle() { if(value && value != INVALID_HANDLE_VALUE) CloseHandle(value); }
            Handle(const Handle&) = delete;
            Handle& operator=(const Handle&) = delete;
            explicit Handle(HANDLE handle) : value(handle) {}
        };

        // Where each catalog entry lives in the TOML files, in file order, and
        // the INI key earlier versions wrote. previousDefault is the default an
        // INI written before the owner's chosen defaults holds.
        struct Placement {
            bool number;
            std::uint32_t id;
            const char* table;
            const char* category;
            const char* oldKey;
            const char* previousDefault=nullptr;
        };
        using S=config::Setting;using N=config::Number;
        constexpr auto setting(S id,const char* table,const char* category,const char* oldKey,const char* previous=nullptr) {
            return Placement{false,static_cast<std::uint32_t>(id),table,category,oldKey,previous};
        }
        constexpr auto number(N id,const char* table,const char* category,const char* oldKey) {
            return Placement{true,static_cast<std::uint32_t>(id),table,category,oldKey};
        }
        constexpr const char* kNpc="01. NPC Interactions";
        constexpr const char* kVisualization="01. Visualization";
        constexpr const char* kMelee="02. Physical Melee";
        constexpr const char* kRagdoll="03. Active Ragdoll";
        constexpr const char* kReactions="04. Ragdoll Reactions";
        constexpr const char* kWounds="05. Wounds";
        constexpr const char* kBullets="06. Bullets";
        constexpr const char* kTesting="07. Testing";
        constexpr std::array kPlacements{
            setting(S::Collision,"NpcInteractions",kNpc,"npcDynamicCollisions"),
            setting(S::Penetration,"NpcInteractions",kNpc,"bBladePenetrationEnabled","false"),
            setting(S::Blood,"NpcInteractions",kNpc,"bBloodEffects"),
            setting(S::HeldNpcActionPoints,"NpcInteractions",kNpc,"bHeldNpcCostsActionPoints","true"),
            setting(S::Visualizer,"Visualization",kVisualization,"bDebugShowColliders"),
            setting(S::NativeShapes,"Visualization",kVisualization,"bDebugDrawNpcNativeColliders"),
            setting(S::Supplements,"Visualization",kVisualization,"bDebugDrawNpcSupplementColliders"),
            setting(S::Labels,"Visualization",kVisualization,"bDebugDrawNpcColliderLabels"),
            setting(S::PhysicalMelee,"PhysicalMelee",kMelee,"bPhysicalMelee","false"),
            number(N::BladeStabMode,"PhysicalMelee",kMelee,"fBladeStabMode"),
            setting(S::ActiveRagdoll,"ActiveRagdoll",kRagdoll,"bActiveRagdoll","false"),
            setting(S::ArmsPassStatics,"ActiveRagdoll",kRagdoll,"bActiveRagdollArmsPassStatics"),
            setting(S::FootIk,"ActiveRagdoll",kRagdoll,"bActiveRagdollFootIk"),
            setting(S::ForceLimit,"ActiveRagdoll",kRagdoll,"bActiveRagdollForceLimit"),
            setting(S::ShotImpacts,"ActiveRagdoll",kRagdoll,"bActiveRagdollShotImpacts"),
            setting(S::ShotStumbles,"ActiveRagdoll",kRagdoll,"bActiveRagdollShotStumbles"),
            setting(S::DeathFalls,"ActiveRagdoll",kRagdoll,"bActiveRagdollDeathFalls"),
            setting(S::HeldNpcFacesPlayer,"ActiveRagdoll",kRagdoll,"bHeldNpcFacesPlayer"),
            number(N::MuscleForce,"ActiveRagdoll",kRagdoll,"fRagdollMuscleForce"),
            number(N::ReactionStrength,"RagdollReactions",kReactions,"fRagdollReactionStrength"),
            number(N::StumbleForce,"RagdollReactions",kReactions,"fRagdollStumbleForce"),
            number(N::Flinch,"RagdollReactions",kReactions,"fRagdollFlinch"),
            number(N::Hunch,"RagdollReactions",kReactions,"fRagdollHunch"),
            number(N::ClutchChance,"RagdollReactions",kReactions,"fRagdollClutchChance"),
            number(N::DeathSupport,"RagdollReactions",kReactions,"fRagdollDeathSupport"),
            number(N::DeathClutchChance,"RagdollReactions",kReactions,"fRagdollDeathClutchChance"),
            number(N::DeathSpasmChance,"RagdollReactions",kReactions,"fRagdollDeathSpasmChance"),
            number(N::DeathThrow,"RagdollReactions",kReactions,"fRagdollDeathThrow"),
            number(N::FaceWoundLift,"Wounds",kWounds,"fFaceWoundLift"),
            number(N::FaceWoundSeam,"Wounds",kWounds,"fFaceWoundSeam"),
            setting(S::HideVanillaBloodSpray,"Wounds",kWounds,"bHideVanillaBloodSpray"),
            setting(S::CraterMeshCuts,"Wounds",kWounds,"bCraterMeshCuts"),
            setting(S::CaliberForce,"Bullets",kBullets,"bCaliberBulletForce"),
            setting(S::TestbenchTelemetry,"Testing",kTesting,"bDebugTestbenchTelemetry"),
            setting(S::InvincibleNpcs,"Testing",kTesting,"bDebugInvincibleNpcs"),
            setting(S::PassiveNpcs,"Testing",kTesting,"bDebugPassiveNpcs"),
            setting(S::Profile,"Testing",kTesting,"bDebugProfile"),
        };
        static_assert(kPlacements.size()==config::kSettings.size()+config::kNumbers.size(),"every catalog entry has a place in the files");

        settings::Group groupOf(config::Group group) {
            return group==config::Group::Developer?settings::Group::Developer:settings::Group::Player;
        }
        const config::Metadata& metadataOf(S id) {return config::kSettings[static_cast<std::size_t>(id)];}
        const config::NumberMetadata& metadataOf(N id) {return config::kNumbers[static_cast<std::size_t>(id)];}
        const Placement& placementOf(bool isNumber,std::uint32_t id) {
            for(const auto& placement:kPlacements)if(placement.number==isNumber&&placement.id==id)return placement;
            throw std::logic_error("SCISSORS catalog entry without a place in the files");
        }
        std::string numberText(float value) {
            std::array<char,32> text{};
            const auto written=std::to_chars(text.data(),text.data()+text.size(),value);
            return settings::normalizeValue(settings::ValueType::Float,std::string_view(text.data(),static_cast<std::size_t>(written.ptr-text.data()))).value_or("0.0");
        }
        std::string rangeText(float value) {
            std::array<char,32> text{};
            const auto written=std::to_chars(text.data(),text.data()+text.size(),value);
            return std::string(text.data(),static_cast<std::size_t>(written.ptr-text.data()));
        }
        // The old INI keys, each with the default it had; built once, for the store's lifetime.
        std::span<const settings::LegacyKey> legacyKeys() {
            static const auto keys=[] {
                std::vector<settings::LegacyKey> result;
                static std::vector<std::string> defaults; // Owns the number defaults' text.
                defaults.reserve(config::kNumbers.size());
                for(const auto& placement:kPlacements) {
                    settings::LegacyKey key{};
                    key.oldKey=placement.oldKey;key.table=placement.table;
                    if(placement.number) {
                        const auto& metadata=metadataOf(static_cast<N>(placement.id));
                        key.key=metadata.key;key.oldDefault=defaults.emplace_back(numberText(metadata.defaultValue));
                    }else {
                        const auto& metadata=metadataOf(static_cast<S>(placement.id));
                        key.key=metadata.key;key.oldDefault=metadata.defaultValue?"true":"false";
                        if(placement.previousDefault)key.otherOldDefault=placement.previousDefault;
                    }
                    result.push_back(key);
                }
                return result;
            }();
            return keys;
        }
        float clamped(const config::NumberMetadata& metadata,std::string_view value) {
            float parsed=metadata.defaultValue;
            std::from_chars(value.data(),value.data()+value.size(),parsed);
            return std::isfinite(parsed)?std::clamp(parsed,metadata.minimum,metadata.maximum):metadata.defaultValue;
        }
    }

    std::vector<RPS::Settings::Definition> Configuration::definitions() {
        std::vector<settings::Definition> result;
        for(const auto& placement:kPlacements) {
            if(placement.number) {
                const auto& metadata=metadataOf(static_cast<N>(placement.id));
                result.push_back({placement.table,metadata.key,placement.category,
                    std::format("{}\nRange: {} to {}.",metadata.description,rangeText(metadata.minimum),rangeText(metadata.maximum)),
                    groupOf(metadata.group),settings::ValueType::Float,numberText(metadata.defaultValue)});
            }else {
                const auto& metadata=metadataOf(static_cast<S>(placement.id));
                result.push_back({placement.table,metadata.key,placement.category,metadata.description,
                    groupOf(metadata.group),settings::ValueType::Boolean,metadata.defaultValue?"true":"false"});
            }
        }
        return result;
    }

    // One event-driven worker, no polling/timer and no engine access. Watches
    // file names and writes (not last-access), including optional-file removal.
    class Configuration::Watcher {
        static constexpr int kReloadAttempts=20;
        static constexpr DWORD kReloadRetryMs=50;
        Configuration& _owner;
        Handle _directory,_stop,_changed;
        OVERLAPPED _overlapped{};
        alignas(DWORD) std::array<std::byte,16384> _buffer{};
        std::thread _thread;
        void arm() {
            ResetEvent(_changed.value);_overlapped={};_overlapped.hEvent=_changed.value;
            if(!ReadDirectoryChangesW(_directory.value,_buffer.data(),static_cast<DWORD>(_buffer.size()),FALSE,
                FILE_NOTIFY_CHANGE_FILE_NAME|FILE_NOTIFY_CHANGE_LAST_WRITE|FILE_NOTIFY_CHANGE_SIZE,nullptr,&_overlapped,nullptr))
                throw std::runtime_error("Directory notification failed: "+std::to_string(GetLastError()));
        }
        void run() noexcept {
            try {
                const HANDLE events[]{_stop.value,_changed.value};
                for(;;) {
                    const auto signal=WaitForMultipleObjects(2,events,FALSE,INFINITE);
                    if(signal==WAIT_OBJECT_0)return;
                    if(signal!=WAIT_OBJECT_0+1)throw std::runtime_error("Configuration watcher wait failed");
                    DWORD size{};
                    if(!GetOverlappedResult(_directory.value,&_overlapped,&size,FALSE))throw std::runtime_error("Configuration notification read failed");
                    bool relevant=size==0; // Overflow: reread both owned files.
                    for(std::size_t offset=0;offset+offsetof(FILE_NOTIFY_INFORMATION,FileName)<=size;) {
                        const auto* event=reinterpret_cast<const FILE_NOTIFY_INFORMATION*>(_buffer.data()+offset);
                        if(offset+offsetof(FILE_NOTIFY_INFORMATION,FileName)+event->FileNameLength>size) {relevant=true;break;}
                        const std::wstring_view name(event->FileName,event->FileNameLength/sizeof(wchar_t));
                        for(const auto file:{L"SCISSORS.toml",L"SCISSORS_Developer.toml"})
                            relevant|=name.size()==wcslen(file)&&_wcsnicmp(name.data(),file,name.size())==0;
                        if(!event->NextEntryOffset)break;
                        offset+=event->NextEntryOffset;
                    }
                    arm(); // Capture edits that happen while the files are read.
                    // An editor or a replace can hold a file for a moment. This edit's
                    // notification is already consumed, so a failed read retries here
                    // or the edit would be lost until the next change.
                    if(relevant)for(int attempt=1;!_owner.reload()&&attempt<kReloadAttempts;++attempt)
                        if(WaitForSingleObject(_stop.value,kReloadRetryMs)==WAIT_OBJECT_0)return;
                }
            }catch(const std::exception& error){try{spdlog::error("SCISSORS live configuration stopped: {}",error.what());}catch(...) {}}
            catch(...){try{spdlog::error("SCISSORS live configuration stopped after an unexpected failure");}catch(...) {}}
        }
    public:
        Watcher(Configuration& owner,const std::filesystem::path& path):_owner(owner),
            _directory(CreateFileW(path.c_str(),FILE_LIST_DIRECTORY,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
                nullptr,OPEN_EXISTING,FILE_FLAG_BACKUP_SEMANTICS|FILE_FLAG_OVERLAPPED,nullptr)),
            _stop(CreateEventW(nullptr,TRUE,FALSE,nullptr)),_changed(CreateEventW(nullptr,TRUE,FALSE,nullptr)) {
            if(_directory.value==INVALID_HANDLE_VALUE||!_stop.value||!_changed.value)throw std::runtime_error("Cannot create configuration watcher");
            arm();
            try{_thread=std::thread([this]{run();});}
            catch(...){CancelIoEx(_directory.value,&_overlapped);DWORD ignored{};GetOverlappedResult(_directory.value,&_overlapped,&ignored,TRUE);throw;}
        }
        ~Watcher() {
            SetEvent(_stop.value);if(_thread.joinable())_thread.join();
            CancelIoEx(_directory.value,&_overlapped);DWORD ignored{};GetOverlappedResult(_directory.value,&_overlapped,&ignored,TRUE);
        }
    };
    Settings Settings::fromBits(std::uint32_t bits) noexcept {
        // Each member by its own catalog bit: neither the member order nor the bit order carries meaning.
        using S=config::Setting;
        const auto on=[bits](S id){return (bits&config::bit(id))!=0;};
        Settings s{};
        s.collision=on(S::Collision);s.penetration=on(S::Penetration);s.master=on(S::Visualizer);s.nativeShapes=on(S::NativeShapes);
        s.copies=on(S::Supplements);s.labels=on(S::Labels);s.physicalMelee=on(S::PhysicalMelee);s.telemetry=on(S::TestbenchTelemetry);
        s.blood=on(S::Blood);s.invincibleNpcs=on(S::InvincibleNpcs);s.activeRagdoll=on(S::ActiveRagdoll);s.profile=on(S::Profile);
        s.heldNpcActionPoints=on(S::HeldNpcActionPoints);s.passiveNpcs=on(S::PassiveNpcs);s.shotImpacts=on(S::ShotImpacts);
        s.shotStumbles=on(S::ShotStumbles);s.deathFalls=on(S::DeathFalls);s.heldNpcFacesPlayer=on(S::HeldNpcFacesPlayer);
        s.armsPassStatics=on(S::ArmsPassStatics);s.footIk=on(S::FootIk);s.caliberForce=on(S::CaliberForce);s.forceLimit=on(S::ForceLimit);
        s.hideVanillaSpray=on(S::HideVanillaBloodSpray);s.craterMeshCuts=on(S::CraterMeshCuts);
        return s;
    }
    Configuration::Configuration() {
        for(const auto& setting:config::kNumbers)_numbers[static_cast<std::size_t>(setting.id)].store(setting.defaultValue,std::memory_order_relaxed);
    }
    Configuration::~Configuration()=default;
    bool Configuration::initialize(const std::filesystem::path& directory,bool watch) {
        if(directory.empty()||!_directory.empty())return false;
        try {
            std::filesystem::create_directories(directory);
            {
                std::scoped_lock lock(_mutex);
                _directory=directory;
                _store=std::make_unique<settings::Store>(
                    settings::Files{directory,"SCISSORS",std::string(kPlayerFileName),std::string(kDeveloperFileName),
                        "## SCISSORS.toml - player options for NPC interactions\n"
                        "## Change these in game in the RobCo PALM wheel menu, or edit this file. Changes apply while the game runs.\n"
                        "## Each option has its help above it. Values are true or false, or numbers.\n"
                        "## When SCISSORS starts it adds new options with their defaults and rewrites its help lines (##).\n"
                        "## Your own notes are kept when they start with a single # on the lines above an option.\n"
                        "## Developer options live in SCISSORS_Developer.toml, which exists only while one is changed.\n",
                        "## SCISSORS_Developer.toml - developer options for NPC interactions\n"
                        "## PALM saves only developer options that differ from their defaults; this file is removed when none remain.\n"
                        "## Changes apply while the game runs. Your own notes start with a single # above an option.\n"},
                    definitions(),settings::LegacyIni{{directory/"SCISSORS.ini",directory/"SCISSORS_Developer.ini"},legacyKeys()});
                // Problems are logged; options a file cannot give keep their defaults.
                (void)loadLocked(true);
            }
            if(watch)_watcher=std::make_unique<Watcher>(*this,_directory);
            (void)reload(); // Close initial watch-registration gap.
            spdlog::info("SCISSORS configuration owner: {}",_directory.string());return true;
        }catch(const std::exception& error){spdlog::error("SCISSORS configuration initialization failed: {}",error.what());return false;}
    }
    bool Configuration::loadLocked(bool startup) {
        _store->load(startup);
        for(const auto& notice:_store->notices())spdlog::info("SCISSORS configuration: {}",notice);
        // A file that cannot be read keeps its options' last values; report
        // each distinct set of problems once, not on every retry.
        const auto& problems=_store->messages();
        if(problems!=_lastProblems) {
            for(const auto& problem:problems)spdlog::warn("SCISSORS configuration: {}",problem);
            _lastProblems=problems;
        }
        std::uint32_t bits{};
        for(const auto& metadata:config::kSettings) {
            const auto& placement=placementOf(false,static_cast<std::uint32_t>(metadata.id));
            if(const auto* value=_store->find(placement.table,metadata.key);value&&value->value=="true")bits|=config::bit(metadata.id);
        }
        bool numbersChanged=false;
        for(const auto& metadata:config::kNumbers) {
            const auto& placement=placementOf(true,static_cast<std::uint32_t>(metadata.id));
            const auto* value=_store->find(placement.table,metadata.key);
            const auto loaded=value?clamped(metadata,value->value):metadata.defaultValue;
            numbersChanged|=_numbers[static_cast<std::size_t>(metadata.id)].exchange(loaded,std::memory_order_relaxed)!=loaded;
        }
        const auto old=_published.load(std::memory_order_relaxed);
        if(!old||static_cast<std::uint32_t>(old)!=bits||numbersChanged) {
            if(old&&numbersChanged)for(const auto& metadata:config::kNumbers)
                spdlog::info("SCISSORS tuning: {} = {:.2f}",metadata.key,_numbers[static_cast<std::size_t>(metadata.id)].load(std::memory_order_relaxed));
            auto revision=static_cast<std::uint32_t>(old>>32)+1;if(!revision)revision=1;
            _published.store((std::uint64_t{revision}<<32)|bits,std::memory_order_release);
        }
        return problems.empty();
    }
    bool Configuration::reload() {
        std::scoped_lock lock(_mutex);
        try {
            return _store&&loadLocked(false);
        }catch(const std::exception& error) {
            spdlog::warn("SCISSORS configuration read failed at '{}': {}; retaining last valid settings",_directory.string(),error.what());
            return false;
        }
    }
    config::Status Configuration::snapshot(config::Snapshot* result) const noexcept {
        if(!result||result->size<sizeof(*result))return config::Status::InvalidArgument;
        const auto state=_published.load(std::memory_order_acquire);
        if(!state)return config::Status::NotReady;
        result->values=static_cast<std::uint32_t>(state);result->revision=state>>32;return config::Status::Ok;
    }
    config::Status Configuration::setValue(config::Setting id,std::uint32_t value,std::string& error) {
        if(static_cast<std::uint32_t>(id)>=config::kSettings.size()||value>1)return config::Status::InvalidArgument;
        std::scoped_lock lock(_mutex);
        if(!_published.load(std::memory_order_acquire)||!_store)return config::Status::NotReady;
        try {
            const auto& metadata=metadataOf(id);
            // The store removes a developer override set back to its default.
            if(!_store->setValue(groupOf(metadata.group),placementOf(false,static_cast<std::uint32_t>(id)).table,metadata.key,value?"true":"false")) {
                error=_store->error();return config::Status::IoError;
            }
            loadLocked(false);return config::Status::Ok;
        }catch(const std::exception& exception){error=exception.what();return config::Status::IoError;}
    }
    config::Status Configuration::numbers(config::NumberSnapshot* result) const noexcept {
        if(!result||result->size<sizeof(*result))return config::Status::InvalidArgument;
        const auto state=_published.load(std::memory_order_acquire);
        if(!state)return config::Status::NotReady;
        result->count=static_cast<std::uint32_t>(_numbers.size());result->revision=state>>32;
        for(std::size_t i=0;i<_numbers.size();++i)result->values[i]=_numbers[i].load(std::memory_order_relaxed);
        return config::Status::Ok;
    }
    config::Status Configuration::setNumber(config::Number id,float value,std::string& error) {
        if(static_cast<std::uint32_t>(id)>=config::kNumbers.size()||!std::isfinite(value))return config::Status::InvalidArgument;
        const auto& metadata=metadataOf(id);
        if(value<metadata.minimum||value>metadata.maximum)return config::Status::InvalidArgument;
        std::scoped_lock lock(_mutex);
        if(!_published.load(std::memory_order_acquire)||!_store)return config::Status::NotReady;
        try {
            // A value within a rounding step of the default is the default, so the override goes.
            const auto text=std::fabs(value-metadata.defaultValue)<1.0e-4f?numberText(metadata.defaultValue):numberText(value);
            if(!_store->setValue(groupOf(metadata.group),placementOf(true,static_cast<std::uint32_t>(id)).table,metadata.key,text)) {
                error=_store->error();return config::Status::IoError;
            }
            loadLocked(false);return config::Status::Ok;
        }catch(const std::exception& exception){error=exception.what();return config::Status::IoError;}
    }
    Configuration& Configuration::instance(){static Configuration value;return value;}
    std::filesystem::path gameDocuments() {
        PWSTR documents{};
        if(FAILED(SHGetKnownFolderPath(FOLDERID_Documents,KF_FLAG_DEFAULT,nullptr,&documents)))return {};
        const std::unique_ptr<wchar_t,decltype(&CoTaskMemFree)> owned(documents,&CoTaskMemFree);
        return std::filesystem::path(documents)/L"My Games/Fallout4VR";
    }
}
namespace {
    using ConfigStatus=scissors::configuration::Status;
    template<class Set> ConfigStatus withMessage(char* error,std::uint32_t capacity,Set&& set) noexcept {
        if(error&&capacity)error[0]='\0';
        try {
            std::string message;const auto status=set(message);
            if(error&&capacity) {
                const auto count=(std::min)(message.size(),std::size_t{capacity-1});
                std::copy_n(message.data(),count,error);error[count]='\0';
            }
            return status;
        }catch(...){return ConfigStatus::InternalError;}
    }
    ConfigStatus setConfiguration(scissors::configuration::Setting id,std::uint32_t value,char* error,std::uint32_t capacity) noexcept {
        return withMessage(error,capacity,[&](std::string& message){return scissors::Configuration::instance().setValue(id,value,message);});
    }
    ConfigStatus setConfigurationNumber(scissors::configuration::Number id,float value,char* error,std::uint32_t capacity) noexcept {
        return withMessage(error,capacity,[&](std::string& message){return scissors::Configuration::instance().setNumber(id,value,message);});
    }
}
extern "C" __declspec(dllexport) const scissors::configuration::Api* SCISSORS_GetConfiguration(
    std::uint32_t major,std::uint32_t minor,std::uint32_t size) noexcept {
    namespace config=scissors::configuration;
    if(major!=config::kMajor||minor>config::kMinor||size<sizeof(config::Api)) {
        // Major 1 (1.0 and 1.1) is retired; an outdated consumer is refused, never served.
        try{spdlog::warn("Configuration request refused: unsupported version {}.{} (table {} bytes); this build serves {}.{}",
            major,minor,size,config::kMajor,config::kMinor);}catch(...){}
        return nullptr;
    }
    static const config::Api table{sizeof(config::Api),config::kMajor,config::kMinor,0,
        [](config::Snapshot* result) noexcept {return scissors::Configuration::instance().snapshot(result);},&setConfiguration,
        [](config::NumberSnapshot* result) noexcept {return scissors::Configuration::instance().numbers(result);},&setConfigurationNumber};
    return &table;
}
