#include "Configuration.h"
#include <Windows.h>
#include <cassert>
#include <chrono>
#include <cmath>
#include <fstream>
#include <future>
#include <thread>

extern "C" const scissors::configuration::Api* SCISSORS_Redux_GetConfiguration(
    std::uint32_t,std::uint32_t,std::uint32_t) noexcept;
namespace {
    namespace fs=std::filesystem;
    namespace config=scissors::configuration;
    void write(const fs::path& path,const std::string& text) {std::ofstream file(path,std::ios::binary);file<<text;file.close();assert(file);}
    std::string read(const fs::path& path) {std::ifstream file(path,std::ios::binary);return {std::istreambuf_iterator<char>(file),{}};}
    config::Snapshot snapshot(redux::Configuration& owner) {config::Snapshot value;assert(owner.snapshot(&value)==config::Status::Ok);return value;}
    void waitFor(redux::Configuration& owner,std::uint32_t expected) {
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
        while(snapshot(owner).values!=expected&&std::chrono::steady_clock::now()<deadline)std::this_thread::sleep_for(std::chrono::milliseconds(5));
        assert(snapshot(owner).values==expected);
    }
}
int main(int argc,char** argv) {
    assert(argc==2);
    // Major 1 (1.0 and 1.1) is retired and refused; major 2 needs its full table.
    assert(!SCISSORS_Redux_GetConfiguration(1,0,32));
    assert(!SCISSORS_Redux_GetConfiguration(1,1,32));
    assert(!SCISSORS_Redux_GetConfiguration(config::kMajor,config::kMinor+1,sizeof(config::Api)));
    assert(!SCISSORS_Redux_GetConfiguration(config::kMajor,0,sizeof(config::Api)-1));
    const auto* api=SCISSORS_Redux_GetConfiguration(config::kMajor,0,sizeof(config::Api));
    assert(api&&api->major==config::kMajor&&api->minor==config::kMinor&&api->size==sizeof(config::Api));
    config::Snapshot missing;assert(api->snapshot(&missing)==config::Status::NotReady);
    assert(api->snapshot(nullptr)==config::Status::InvalidArgument);
    missing.size=0;assert(api->snapshot(&missing)==config::Status::InvalidArgument);
    assert(api->setValue(config::Setting::Collision,2,nullptr,0)==config::Status::InvalidArgument);
    assert(api->setValue(static_cast<config::Setting>(config::kSettings.size()),1,nullptr,0)==config::Status::InvalidArgument);
    config::NumberSnapshot noNumbers;assert(api->numbers(&noNumbers)==config::Status::NotReady);
    assert(api->numbers(nullptr)==config::Status::InvalidArgument);
    assert(api->setNumber(static_cast<config::Number>(config::kNumbers.size()),1.0f,nullptr,0)==config::Status::InvalidArgument);
    assert(api->setNumber(config::Number::Hunch,config::kNumbers[static_cast<std::size_t>(config::Number::Hunch)].maximum+1.0f,nullptr,0)==config::Status::InvalidArgument);
    for(std::size_t i=0;i<config::kNumbers.size();++i)assert(static_cast<std::size_t>(config::kNumbers[i].id)==i);

    // Fixtures stay with the test build, never in the system temporary directory.
    const auto root=fs::current_path();
    const auto directory=root/("Redux-config-"+std::to_string(GetCurrentProcessId()));
    assert(!fs::exists(directory));fs::create_directories(directory);
    const auto consumer=directory/"SCISSORS_Redux.ini",developer=directory/"SCISSORS_Redux_Developer.ini";
    assert(redux::configuration().initialize(directory/"provider",false));
    assert(api->setValue(config::Setting::PhysicalMelee,1,nullptr,0)==config::Status::Ok);
    // Every default comes from the catalog, so the snapshots below follow it:
    // these settings are set unless a file turns them off.
    constexpr std::uint32_t kDefaultsOn=[] {
        std::uint32_t bits{};
        for(const auto& setting:config::kSettings)if(setting.defaultValue)bits|=config::bit(setting.id);
        return bits;
    }();
    constexpr std::uint32_t kMeleeOff=kDefaultsOn&~config::bit(config::Setting::PhysicalMelee);
    config::Snapshot view;
    assert(api->snapshot(&view)==config::Status::Ok&&view.values==kDefaultsOn);
    assert(api->setValue(config::Setting::PhysicalMelee,0,nullptr,0)==config::Status::Ok);
    assert(api->snapshot(&view)==config::Status::Ok&&view.values==kMeleeOff);

    {
        redux::Configuration owner;assert(owner.initialize(directory,false));
        assert(snapshot(owner).values==(1|kDefaultsOn));assert(fs::exists(consumer));assert(!fs::exists(developer));
        const auto initial=read(consumer);std::string error;
        assert(owner.setValue(config::Setting::Labels,0,error)==config::Status::Ok&&!fs::exists(developer));
        assert(read(consumer)==initial);
        // File ownership, labels and case cannot import another mod's settings.
        const std::string authored="\xef\xbb\xbf; user comment\r\n[Custom label]\r\nNPCDynamicCollisions = off ; keep\r\nunknown = retain\r\nbDebugShowColliders=true\r\n";
        write(consumer,authored);write(developer,"npcDynamicCollisions=true\nbBladePenetrationEnabled=false\n");
        assert(owner.reload()&&snapshot(owner).values==(kDefaultsOn&~config::bit(config::Setting::Collision))&&read(consumer)==authored);
        assert(owner.setValue(config::Setting::Collision,1,error)==config::Status::Ok);
        assert(read(consumer)=="\xef\xbb\xbf; user comment\r\n[Custom label]\r\nNPCDynamicCollisions = true ; keep\r\nunknown = retain\r\nbDebugShowColliders=true\r\n");
        write(developer,"; preserved\n[One]\nbDebugDrawNpcColliderLabels=false\n[Two]\nBDEBUGDRAWNPCCOLLIDERLABELS=true\nunknown=keep\n");
        assert(owner.reload()&&snapshot(owner).values==(33|kDefaultsOn));
        assert(owner.setValue(config::Setting::Labels,0,error)==config::Status::Ok);
        assert(read(developer)=="; preserved\n[One]\n[Two]\nunknown=keep\n");
        write(developer,"bDebugDrawNpcColliderLabels=true\n");assert(owner.reload());
        assert(owner.setValue(config::Setting::Labels,0,error)==config::Status::Ok&&!fs::exists(developer));
        assert(owner.setValue(config::Setting::PhysicalMelee,0,error)==config::Status::Ok);
        assert(snapshot(owner).values==kMeleeOff);
        assert(owner.setValue(config::Setting::PhysicalMelee,1,error)==config::Status::Ok&&!fs::exists(developer));
        const auto old=snapshot(owner);
        write(developer,"bDebugShowColliders=broken\n");assert(!owner.reload());
        assert(snapshot(owner).values==old.values&&snapshot(owner).revision==old.revision);
        write(developer,"bDebugShowColliders=\n");assert(!owner.reload()); // Empty value is invalid, not a pointer-arithmetic error.
        fs::remove(developer);assert(owner.reload());
        // Explicit simultaneous UI writes serialize their read/modify/write.
        auto a=std::async(std::launch::async,[&]{std::string e;return owner.setValue(config::Setting::NativeShapes,1,e);});
        auto b=std::async(std::launch::async,[&]{std::string e;return owner.setValue(config::Setting::Supplements,1,e);});
        assert(a.get()==config::Status::Ok&&b.get()==config::Status::Ok);
        assert(snapshot(owner).values==(25|kDefaultsOn));
        const auto before=snapshot(owner).revision;assert(owner.reload()&&snapshot(owner).revision==before);
        assert(owner.setValue(static_cast<config::Setting>(99),1,error)==config::Status::InvalidArgument);
        // A failed save leaves both the current INI and published snapshot intact.
        fs::create_directory(developer.wstring()+L".tmp");
        assert(owner.setValue(config::Setting::Labels,1,error)==config::Status::IoError);
        assert(snapshot(owner).values==(25|kDefaultsOn));
        // Human references cover the whole disjoint compiled catalog; runtime
        // startup above created defaults without reading these files.
        const auto examples=fs::path(argv[1]);
        const auto c=read(examples/"SCISSORS_Redux_example.ini"),d=read(examples/"SCISSORS_Redux_Developer_example.ini");
        for(const auto& setting:config::kSettings) {
            const std::string key=std::string(setting.key)+" = ";
            const auto& own=setting.group==config::Group::Consumer?c:d;
            const auto& other=setting.group==config::Group::Consumer?d:c;
            assert(own.find(key+(setting.defaultValue?"true":"false"))!=std::string::npos);
            assert(other.find(key)==std::string::npos);
        }
        for(const auto& setting:config::kNumbers) {
            const std::string key=std::string(setting.key)+" = ";
            assert((setting.group==config::Group::Consumer?c:d).find(key)!=std::string::npos);
            assert((setting.group==config::Group::Consumer?d:c).find(key)==std::string::npos);
        }
        write(consumer,c);write(developer,d);assert(owner.reload()&&snapshot(owner).values==(1|kDefaultsOn));
        // The example files state each number's default.
        config::NumberSnapshot numbers;
        assert(owner.numbers(&numbers)==config::Status::Ok&&numbers.count==config::kNumbers.size());
        for(const auto& setting:config::kNumbers)assert(std::fabs(numbers.values[static_cast<std::size_t>(setting.id)]-setting.defaultValue)<1.0e-4f);
    }
    {
        // A number lives in its file like a switch: written in place, clamped when read,
        // a malformed one keeps the last valid values, and its default removes the override.
        fs::remove(developer);
        redux::Configuration owner;assert(owner.initialize(directory,false));std::string error;
        const auto revision=snapshot(owner).revision;
        assert(owner.setNumber(config::Number::Hunch,2.0f,error)==config::Status::Ok);
        assert(owner.tuning(config::Number::Hunch)==2.0f&&snapshot(owner).revision==revision+1);
        assert(read(developer)=="fRagdollHunch = 2.000\n");
        write(developer,"; kept\nfRagdollHunch = 99\nunknown=keep\n");
        assert(owner.reload()&&owner.tuning(config::Number::Hunch)==3.0f);
        write(developer,"fRagdollHunch = broken\n");assert(!owner.reload()&&owner.tuning(config::Number::Hunch)==3.0f);
        write(developer,"; kept\nfRagdollHunch = 2.5\nunknown=keep\n");assert(owner.reload());
        assert(owner.setNumber(config::Number::Hunch,1.0f,error)==config::Status::Ok);
        assert(read(developer)=="; kept\nunknown=keep\n");
        assert(owner.setNumber(config::Number::Hunch,-1.0f,error)==config::Status::InvalidArgument);
        fs::remove(developer);assert(owner.reload()&&owner.tuning(config::Number::Hunch)==1.0f);
    }
    {
        redux::Configuration owner;assert(owner.initialize(directory,true));
        // Real directory notifications, including replacement/removal. No frame
        // polling or explicit reload is used to make these observations pass.
        write(developer,"bDebugShowColliders=true\nbDebugDrawNpcNativeColliders=true\n");waitFor(owner,13|kDefaultsOn);
        const auto replacement=directory/"edit.ini";write(replacement,"bDebugDrawNpcColliderLabels=true\n");
        assert(MoveFileExW(replacement.c_str(),developer.c_str(),MOVEFILE_REPLACE_EXISTING));waitFor(owner,33|kDefaultsOn);
        fs::remove(developer);waitFor(owner,1|kDefaultsOn);
        write(developer,"bDebugDrawNpcSupplementColliders=true\n");waitFor(owner,17|kDefaultsOn);
        fs::remove(developer);waitFor(owner,1|kDefaultsOn);
        assert(!fs::exists(developer));
    } // Joins watcher before fixtures are removed.
    assert(fs::equivalent(directory.parent_path(),root)&&directory.filename().string().starts_with("Redux-config-"));
    fs::remove_all(directory);
}
