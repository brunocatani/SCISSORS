#include "Configuration.h"
#include <Windows.h>
#include <cassert>
#include <chrono>
#include <fstream>
#include <string_view>
#include <thread>

namespace {
    namespace fs=std::filesystem;
    namespace config=scissors::configuration;
    void write(const fs::path& path,const std::string& text) {std::ofstream file(path,std::ios::binary);file<<text;file.close();assert(file);}
    std::string read(const fs::path& path) {std::ifstream file(path,std::ios::binary);return {std::istreambuf_iterator<char>(file),{}};}
    bool contains(const fs::path& path,std::string_view text) {return read(path).find(text)!=std::string::npos;}
    config::Snapshot snapshot(scissors::Configuration& owner) {config::Snapshot value;assert(owner.snapshot(value));return value;}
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
        const RPS::Settings::Store store({directory,"SCISSORS","SCISSORS.toml","SCISSORS_Developer.toml","",""},scissors::Configuration::definitions());
        return {body(store.organizedDefaults(RPS::Settings::Group::Player)),body(store.organizedDefaults(RPS::Settings::Group::Developer))};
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
    for(std::size_t i=0;i<config::kSettings.size();++i)assert(static_cast<std::size_t>(config::kSettings[i].id)==i);
    for(std::size_t i=0;i<config::kNumbers.size();++i)assert(static_cast<std::size_t>(config::kNumbers[i].id)==i);

    const auto consumer=directory/"SCISSORS.toml",developer=directory/"SCISSORS_Developer.toml";
    // Every default comes from the catalog, so the snapshots below follow it.
    constexpr std::uint32_t kDefaultsOn=[] {
        std::uint32_t bits{};
        for(const auto& setting:config::kSettings)if(setting.defaultValue)bits|=config::bit(setting.id);
        return bits;
    }();
    const auto withBit=[](std::uint32_t bits,config::Setting id,bool on){return on?bits|config::bit(id):bits&~config::bit(id);};

    {
        scissors::Configuration owner;assert(owner.initialize(directory,false));
        assert(snapshot(owner).values==kDefaultsOn);assert(fs::exists(consumer));assert(!fs::exists(developer));
        assert(body(read(consumer))==examples[0]);
        // Another editor's developer overrides apply on reload, and removing the file restores the defaults.
        write(developer,"[Visualization]\nDebugDrawNpcColliderLabels = true\n");
        assert(owner.reload()&&snapshot(owner).values==withBit(kDefaultsOn,config::Setting::Labels,true));
        fs::remove(developer);assert(owner.reload()&&snapshot(owner).values==kDefaultsOn);
        // A player's note stays with its option; a hand edit applies on reload.
        auto edited=read(consumer);
        const auto at=edited.find("NpcDynamicCollisions = true");assert(at!=std::string::npos);
        edited.replace(at,std::string_view("NpcDynamicCollisions = true").size(),"# my note\nNpcDynamicCollisions = false");
        write(consumer,edited);
        assert(owner.reload()&&snapshot(owner).values==withBit(kDefaultsOn,config::Setting::Collision,false));
        assert(contains(consumer,"# my note\nNpcDynamicCollisions = false\n"));
        // A wrong-type value keeps the last values and reports the failure.
        const auto old=snapshot(owner);
        write(developer,"[Visualization]\nDebugShowColliders = \"broken\"\n");assert(!owner.reload());
        assert(snapshot(owner).values==old.values&&snapshot(owner).revision==old.revision);
        write(developer,"[Visualization\n");assert(!owner.reload());
        assert(snapshot(owner).values==old.values);
        fs::remove(developer);assert(owner.reload());
        const auto before=snapshot(owner).revision;assert(owner.reload()&&snapshot(owner).revision==before);
        edited.replace(edited.find("NpcDynamicCollisions = false"),std::string_view("NpcDynamicCollisions = false").size(),"NpcDynamicCollisions = true");
        write(consumer,edited);assert(owner.reload()&&snapshot(owner).values==kDefaultsOn);
    }
    {
        // A number is read from its table and clamped to its range.
        scissors::Configuration owner;assert(owner.initialize(directory,false));
        write(developer,"[RagdollReactions]\nRagdollHunch = 2.0\n");
        assert(owner.reload()&&owner.tuning(config::Number::Hunch)==2.0f);
        write(developer,"[RagdollReactions]\n# kept\nRagdollHunch = 99\n");
        assert(owner.reload()&&owner.tuning(config::Number::Hunch)==3.0f);
        write(developer,"[RagdollReactions]\nRagdollHunch = \"broken\"\n");assert(!owner.reload()&&owner.tuning(config::Number::Hunch)==3.0f);
        fs::remove(developer);assert(owner.reload()&&owner.tuning(config::Number::Hunch)==1.0f);
    }
    {
        // Live preview: published at once over the files' values, never written,
        // kept across an unrelated read, and ended by its Discard, clearing, or
        // the read a Save asks for.
        scissors::Configuration owner;assert(owner.initialize(directory,false));
        const auto files=read(consumer);
        assert(owner.setPreview("Visualization","DebugShowColliders","true"));
        assert(owner.setPreview("RagdollReactions","RagdollHunch","9"));
        assert(snapshot(owner).values==withBit(kDefaultsOn,config::Setting::Visualizer,true)&&owner.tuning(config::Number::Hunch)==3.0f);
        assert(!owner.setPreview("Visualization","NoSuchOption","true"));
        assert(!owner.setPreview("NpcInteractions","NpcDynamicCollisions","maybe"));
        assert(!owner.setPreview("Testing","BladeStabMode","1.0"));
        assert(owner.reload()&&snapshot(owner).values==withBit(kDefaultsOn,config::Setting::Visualizer,true));
        assert(read(consumer)==files&&!fs::exists(developer));
        owner.discardPreview("Visualization","DebugShowColliders");
        assert(snapshot(owner).values==kDefaultsOn&&owner.tuning(config::Number::Hunch)==3.0f);
        owner.clearPreviews();assert(owner.tuning(config::Number::Hunch)==1.0f);
        // A Save wrote the previewed value: the read it asks for ends the preview,
        // so a later edit of the file applies again.
        assert(owner.setPreview("NpcInteractions","NpcDynamicCollisions","false"));
        auto saved=files;
        saved.replace(saved.find("NpcDynamicCollisions = true"),std::string_view("NpcDynamicCollisions = true").size(),"NpcDynamicCollisions = false");
        write(consumer,saved);owner.endPreviewsOnReload();
        assert(snapshot(owner).values==withBit(kDefaultsOn,config::Setting::Collision,false));
        write(consumer,files);assert(owner.reload()&&snapshot(owner).values==kDefaultsOn);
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
        // A Save's read runs on the worker and ends the previews: removing the
        // saved file afterwards restores the defaults.
        assert(owner.setPreview("Visualization","DebugShowColliders","true"));
        write(developer,"[Visualization]\nDebugShowColliders = true\n");owner.endPreviewsOnReload();
        waitFor(owner,kDefaultsOn|config::bit(config::Setting::Visualizer));
        fs::remove(developer);waitFor(owner,kDefaultsOn);
    } // Joins watcher before fixtures are removed.
    assert(fs::equivalent(directory.parent_path(),root)&&directory.filename().string().starts_with("SCISSORS-config-"));
    fs::remove_all(directory);
}
