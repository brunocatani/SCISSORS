#include "Configuration.h"
#include <Windows.h>
#include <cassert>
#include <chrono>
#include <cmath>
#include <format>
#include <fstream>
#include <future>
#include <string_view>
#include <thread>

extern "C" const scissors::configuration::Api* SCISSORS_GetConfiguration(
    std::uint32_t,std::uint32_t,std::uint32_t) noexcept;
namespace {
    namespace fs=std::filesystem;
    namespace config=scissors::configuration;
    void write(const fs::path& path,const std::string& text) {std::ofstream file(path,std::ios::binary);file<<text;file.close();assert(file);}
    std::string read(const fs::path& path) {std::ifstream file(path,std::ios::binary);return {std::istreambuf_iterator<char>(file),{}};}
    bool contains(const fs::path& path,std::string_view text) {return read(path).find(text)!=std::string::npos;}
    config::Snapshot snapshot(scissors::Configuration& owner) {config::Snapshot value;assert(owner.snapshot(&value)==config::Status::Ok);return value;}
    void waitFor(scissors::Configuration& owner,std::uint32_t expected) {
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
        while(snapshot(owner).values!=expected&&std::chrono::steady_clock::now()<deadline)std::this_thread::sleep_for(std::chrono::milliseconds(5));
        assert(snapshot(owner).values==expected);
    }
    // The examples are what SCISSORS writes for files holding every option at
    // its default, under a reference-only header.
    constexpr std::string_view kExampleHeaders[]{
        "## SCISSORS_example.toml - every player option with its default and help\n"
        "## Reference only: SCISSORS never reads this file. The first time SCISSORS starts it writes this same text as\n"
        "## SCISSORS.toml in Documents\\My Games\\Fallout4VR\\Mods_Config\\SCISSORS.\n",
        "## SCISSORS_Developer_example.toml - every developer option with its default and help\n"
        "## Reference only: SCISSORS never reads this file. SCISSORS_Developer.toml in the same folder\n"
        "## holds only the developer options changed from these defaults.\n",
    };
    std::string body(const std::string& text) {
        const auto start=text.find("\n## === ");assert(start!=std::string::npos);
        std::string result=text.substr(start);std::erase(result,'\r');return result;
    }
    // Both files with every option at its default, organized as SCISSORS writes them.
    std::array<std::string,2> defaultBodies(const fs::path& directory) {
        fs::create_directories(directory);
        RPS::Settings::Store store({directory,"SCISSORS","SCISSORS.toml","SCISSORS_Developer.toml","",""},scissors::Configuration::definitions());
        std::string developer;std::string_view table;
        for(const auto& setting:store.settings()) {
            if(setting.group!=RPS::Settings::Group::Developer)continue;
            if(setting.table!=table)developer+=std::format("[{}]\n",setting.table);
            table=setting.table;developer+=std::format("{} = {}\n",setting.key,setting.defaultValue);
        }
        write(store.path(RPS::Settings::Group::Developer),developer);
        store.load(true);assert(store.messages().empty());
        return {body(read(store.path(RPS::Settings::Group::Player))),body(read(store.path(RPS::Settings::Group::Developer)))};
    }
}
int main(int argc,char** argv) {
    assert(argc==2||argc==3);
    // Fixtures stay with the test build, never in the system temporary directory.
    const auto root=fs::current_path();
    const auto directory=root/("SCISSORS-config-"+std::to_string(GetCurrentProcessId()));
    assert(!fs::exists(directory));fs::create_directories(directory);
    const auto examples=defaultBodies(directory/"examples");
    const auto exampleDirectory=fs::path(argv[argc-1]);
    if(argc==3&&std::string_view(argv[1])=="--write-examples") {
        write(exampleDirectory/"SCISSORS_example.toml",std::string(kExampleHeaders[0])+examples[0]);
        write(exampleDirectory/"SCISSORS_Developer_example.toml",std::string(kExampleHeaders[1])+examples[1]);
        fs::remove_all(directory);return 0;
    }
    assert(body(read(exampleDirectory/"SCISSORS_example.toml"))==examples[0]);
    assert(body(read(exampleDirectory/"SCISSORS_Developer_example.toml"))==examples[1]);

    // Major 1 (1.0 and 1.1) is retired and refused; major 2 needs its full table.
    assert(!SCISSORS_GetConfiguration(1,0,32));
    assert(!SCISSORS_GetConfiguration(1,1,32));
    assert(!SCISSORS_GetConfiguration(config::kMajor,config::kMinor+1,sizeof(config::Api)));
    assert(!SCISSORS_GetConfiguration(config::kMajor,0,sizeof(config::Api)-1));
    const auto* api=SCISSORS_GetConfiguration(config::kMajor,0,sizeof(config::Api));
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

    const auto consumer=directory/"SCISSORS.toml",developer=directory/"SCISSORS_Developer.toml";
    assert(scissors::Configuration::instance().initialize(directory/"provider",false));
    // Every default comes from the catalog, so the snapshots below follow it.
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
        scissors::Configuration owner;assert(owner.initialize(directory,false));
        assert(snapshot(owner).values==kDefaultsOn);assert(fs::exists(consumer));assert(!fs::exists(developer));
        assert(body(read(consumer))==examples[0]);
        std::string error;
        // A developer option at its default writes nothing; a change creates the file.
        assert(owner.setValue(config::Setting::Labels,0,error)==config::Status::Ok&&!fs::exists(developer));
        assert(owner.setValue(config::Setting::Labels,1,error)==config::Status::Ok);
        assert(contains(developer,"[Visualization]\n")&&contains(developer,"DebugDrawNpcColliderLabels = true\n"));
        assert(snapshot(owner).values==(kDefaultsOn|config::bit(config::Setting::Labels)));
        assert(owner.setValue(config::Setting::Labels,0,error)==config::Status::Ok&&!fs::exists(developer));
        // A player's note stays with its option; a hand edit applies on reload.
        auto edited=read(consumer);
        const auto at=edited.find("NpcDynamicCollisions = true");assert(at!=std::string::npos);
        edited.replace(at,std::string_view("NpcDynamicCollisions = true").size(),"# my note\nNpcDynamicCollisions = false");
        write(consumer,edited);
        assert(owner.reload()&&snapshot(owner).values==(kDefaultsOn&~config::bit(config::Setting::Collision)));
        assert(owner.setValue(config::Setting::Collision,1,error)==config::Status::Ok);
        assert(contains(consumer,"# my note\nNpcDynamicCollisions = true\n"));
        // A wrong-type value keeps the last values and reports the failure.
        const auto old=snapshot(owner);
        write(developer,"[Visualization]\nDebugShowColliders = \"broken\"\n");assert(!owner.reload());
        assert(snapshot(owner).values==old.values&&snapshot(owner).revision==old.revision);
        write(developer,"[Visualization\n");assert(!owner.reload());
        assert(snapshot(owner).values==old.values);
        fs::remove(developer);assert(owner.reload());
        // Explicit simultaneous UI writes serialize their read/modify/write.
        auto a=std::async(std::launch::async,[&]{std::string e;return owner.setValue(config::Setting::NativeShapes,1,e);});
        auto b=std::async(std::launch::async,[&]{std::string e;return owner.setValue(config::Setting::Supplements,1,e);});
        assert(a.get()==config::Status::Ok&&b.get()==config::Status::Ok);
        const auto both=kDefaultsOn|config::bit(config::Setting::NativeShapes)|config::bit(config::Setting::Supplements);
        assert(snapshot(owner).values==both);
        const auto before=snapshot(owner).revision;assert(owner.reload()&&snapshot(owner).revision==before);
        assert(owner.setValue(static_cast<config::Setting>(99),1,error)==config::Status::InvalidArgument);
        // A failed save leaves both the current file and published snapshot intact.
        fs::create_directory(developer.wstring()+L".creating");
        assert(owner.setValue(config::Setting::Labels,1,error)==config::Status::IoError&&!error.empty());
        assert(snapshot(owner).values==both);
        fs::remove(developer.wstring()+L".creating");
        fs::remove(developer);assert(owner.reload());
    }
    {
        // A number is written in its table, clamped when read, and its default removes the override.
        scissors::Configuration owner;assert(owner.initialize(directory,false));std::string error;
        const auto revision=snapshot(owner).revision;
        assert(owner.setNumber(config::Number::Hunch,2.0f,error)==config::Status::Ok);
        assert(owner.tuning(config::Number::Hunch)==2.0f&&snapshot(owner).revision==revision+1);
        assert(contains(developer,"[RagdollReactions]\n")&&contains(developer,"RagdollHunch = 2.0\n"));
        write(developer,"[RagdollReactions]\n# kept\nRagdollHunch = 99\n");
        assert(owner.reload()&&owner.tuning(config::Number::Hunch)==3.0f);
        write(developer,"[RagdollReactions]\nRagdollHunch = \"broken\"\n");assert(!owner.reload()&&owner.tuning(config::Number::Hunch)==3.0f);
        write(developer,"[RagdollReactions]\nRagdollHunch = 2.5\n");assert(owner.reload());
        assert(owner.setNumber(config::Number::Hunch,1.0f,error)==config::Status::Ok&&!fs::exists(developer));
        assert(owner.setNumber(config::Number::Hunch,-1.0f,error)==config::Status::InvalidArgument);
        assert(owner.tuning(config::Number::Hunch)==1.0f);
    }
    {
        // A player upgrading from the INI versions keeps what they changed; the INIs go.
        const auto upgrade=directory/"upgrade";fs::create_directories(upgrade);
        write(upgrade/"SCISSORS.ini","; SCISSORS NPC interactions.\r\n[PhysicsInteraction]\r\nnpcDynamicCollisions = false\r\n"
            "bBladePenetrationEnabled = false\r\nbHeldNpcCostsActionPoints = true\r\nbBloodEffects = true\r\n");
        write(upgrade/"SCISSORS_Developer.ini","bDebugShowColliders = true\r\nfRagdollHunch = 2.000\r\nbActiveRagdoll = false\r\n");
        scissors::Configuration owner;assert(owner.initialize(upgrade,false));
        assert(!fs::exists(upgrade/"SCISSORS.ini")&&!fs::exists(upgrade/"SCISSORS_Developer.ini"));
        // Collision and the visualizer were changed; penetration, action points and the
        // active ragdoll hold an earlier default, so the current defaults apply.
        assert(snapshot(owner).values==((kDefaultsOn&~config::bit(config::Setting::Collision))|config::bit(config::Setting::Visualizer)));
        assert(owner.tuning(config::Number::Hunch)==2.0f);
        assert(contains(upgrade/"SCISSORS_Developer.toml","DebugShowColliders = true\n"));
    }
    {
        scissors::Configuration owner;assert(owner.initialize(directory,true));
        // Real directory notifications, including replacement/removal. No frame
        // polling or explicit reload is used to make these observations pass.
        write(developer,"[Visualization]\nDebugShowColliders = true\nDebugDrawNpcNativeColliders = true\n");
        waitFor(owner,kDefaultsOn|config::bit(config::Setting::Visualizer)|config::bit(config::Setting::NativeShapes));
        const auto replacement=directory/"edit.toml";write(replacement,"[Visualization]\nDebugDrawNpcColliderLabels = true\n");
        assert(MoveFileExW(replacement.c_str(),developer.c_str(),MOVEFILE_REPLACE_EXISTING));
        waitFor(owner,kDefaultsOn|config::bit(config::Setting::Labels));
        fs::remove(developer);waitFor(owner,kDefaultsOn);
    } // Joins watcher before fixtures are removed.
    assert(fs::equivalent(directory.parent_path(),root)&&directory.filename().string().starts_with("SCISSORS-config-"));
    fs::remove_all(directory);
}
