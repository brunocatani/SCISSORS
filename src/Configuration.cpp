#include "Configuration.h"
#include <Windows.h>
#include <ShlObj.h>
#include <spdlog/spdlog.h>
#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <fstream>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <thread>

namespace redux {
    namespace {
        struct Handle {
            HANDLE value{};
            ~Handle() { if(value && value != INVALID_HANDLE_VALUE) CloseHandle(value); }
            Handle(const Handle&) = delete;
            Handle& operator=(const Handle&) = delete;
            explicit Handle(HANDLE handle) : value(handle) {}
        };
        std::string_view trim(std::string_view text) {
            const auto first=text.find_first_not_of(" \t\r\n");
            return first==text.npos ? text.substr(text.size()) : text.substr(first,text.find_last_not_of(" \t\r\n")-first+1);
        }
        bool equal(std::string_view a,std::string_view b) {
            return a.size()==b.size() && _strnicmp(a.data(),b.data(),a.size())==0;
        }
        struct Entry { std::string_view key,value; std::size_t valueOffset{},valueLength{}; };
        std::optional<Entry> entry(std::string_view line) {
            const auto clean=trim(line);
            if(clean.empty() || clean.front()==';' || clean.front()=='#' || clean.front()=='[')return {};
            const auto separator=line.find('=');
            if(separator==line.npos)return {};
            auto value=line.substr(separator+1);
            value=trim(value.substr(0,value.find_first_of(";#")));
            return Entry{trim(line.substr(0,separator)),value,static_cast<std::size_t>(value.data()-line.data()),value.size()};
        }
        std::optional<bool> boolean(std::string_view value) {
            for(const auto token:{"true","1","yes","on"})if(equal(value,token))return true;
            for(const auto token:{"false","0","no","off"})if(equal(value,token))return false;
            return {};
        }
        struct Document {
            bool exists{};
            std::string text;
        };
        Document read(const std::filesystem::path& path) {
            if(!std::filesystem::exists(path))return {};
            if(std::filesystem::file_size(path)>1024*1024)throw std::runtime_error("Configuration file exceeds 1 MiB");
            std::ifstream input(path,std::ios::binary);
            if(!input)throw std::runtime_error("Cannot read configuration file");
            std::string text{std::istreambuf_iterator<char>(input),{}};
            if(input.bad())throw std::runtime_error("Configuration read failed");
            return {true,std::move(text)};
        }
        template<class F> void lines(std::string_view text,F&& visit) {
            std::size_t offset=text.starts_with("\xef\xbb\xbf")?3:0;
            while(offset<text.size()) {
                auto end=text.find('\n',offset);if(end==text.npos)end=text.size();else ++end;
                visit(offset,text.substr(offset,end-offset));offset=end;
            }
        }
        std::uint32_t parse(const Document& document,config::Group group) {
            std::uint32_t bits{};
            for(const auto& setting:config::kSettings)if(setting.group==group&&setting.defaultValue)bits|=config::bit(setting.id);
            lines(document.text,[&](std::size_t,std::string_view line) {
                const auto item=entry(line);if(!item)return;
                for(const auto& setting:config::kSettings) {
                    if(setting.group!=group||!equal(item->key,setting.key))continue;
                    const auto value=boolean(item->value);
                    if(!value)throw std::runtime_error(std::string("Invalid boolean: ")+setting.key);
                    bits= *value ? bits|config::bit(setting.id) : bits&~config::bit(setting.id);
                }
            });
            return bits;
        }
        // A number key outside the switch table (developer tuning), clamped to
        // its range; the default when absent.
        float number(const Document& document,std::string_view key,float fallback,float low,float high) {
            float result=fallback;
            lines(document.text,[&](std::size_t,std::string_view line) {
                const auto item=entry(line);if(!item||!equal(item->key,key))return;
                float value{};const auto end=item->value.data()+item->value.size();
                const auto parsed=std::from_chars(item->value.data(),end,value);
                if(parsed.ec!=std::errc{}||parsed.ptr!=end||!std::isfinite(value))throw std::runtime_error(std::string("Invalid number: ")+std::string(key));
                result=std::clamp(value,low,high);
            });
            return result;
        }
        void write(const std::filesystem::path& path,const std::string& text) {
            // Preserve all unrelated bytes from the latest file. Replace only
            // after a complete write, so failed writes cannot truncate the INI.
            const auto temporary=path.wstring()+L".tmp";
            try {
                std::ofstream output(temporary,std::ios::binary|std::ios::trunc);
                output.write(text.data(),static_cast<std::streamsize>(text.size()));output.close();
                if(!output)throw std::runtime_error("Configuration write failed");
                if(!MoveFileExW(temporary.c_str(),path.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH))
                    throw std::runtime_error("Configuration replace failed: "+std::to_string(GetLastError()));
            }catch(...) {std::error_code ignored;std::filesystem::remove(temporary,ignored);throw;}
        }
        bool hasKeys(const std::string& text) {
            bool result=false;lines(text,[&](std::size_t,std::string_view line){result|=entry(line).has_value();});return result;
        }
        std::string edit(const std::string& text,const config::Metadata& setting,bool value) {
            std::string result;bool found=false;
            if(text.starts_with("\xef\xbb\xbf"))result="\xef\xbb\xbf";
            const bool remove=setting.group==config::Group::Developer&&value==setting.defaultValue;
            lines(text,[&](std::size_t,std::string_view line) {
                const auto item=entry(line);
                if(!item||!equal(item->key,setting.key)){result+=line;return;}
                // Update every occurrence: moving section labels never revives
                // a stale duplicate. Remove only this key when resetting it.
                found=true;if(remove)return;
                result+=line.substr(0,item->valueOffset);result+=value?"true":"false";
                result+=line.substr(item->valueOffset+item->valueLength);
            });
            if(!found&&!remove) {
                const auto newline=text.find("\r\n")!=text.npos?"\r\n":"\n";
                if(!result.empty()&&result.back()!='\n')result+=newline;
                result+=setting.key;result+=" = ";result+=value?"true":"false";result+=newline;
            }
            return result;
        }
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
                        for(const auto file:{L"SCISSORS_Redux.ini",L"SCISSORS_Redux_Developer.ini"})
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
            }catch(const std::exception& error){try{spdlog::error("Redux live configuration stopped: {}",error.what());}catch(...) {}}
            catch(...){try{spdlog::error("Redux live configuration stopped after an unexpected failure");}catch(...) {}}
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
        return {bool(bits&1),bool(bits&2),bool(bits&4),bool(bits&8),bool(bits&16),bool(bits&32),bool(bits&64),bool(bits&128),bool(bits&256),bool(bits&512),bool(bits&1024),bool(bits&2048),bool(bits&4096),bool(bits&8192),bool(bits&16384),bool(bits&32768)};
    }
    Configuration::Configuration()=default;
    Configuration::~Configuration()=default;
    std::filesystem::path Configuration::path(config::Group group) const {
        return _directory/(group==config::Group::Consumer?L"SCISSORS_Redux.ini":L"SCISSORS_Redux_Developer.ini");
    }
    bool Configuration::initialize(const std::filesystem::path& directory,bool watch) {
        if(directory.empty()||!_directory.empty())return false;
        try {
            _directory=directory;std::filesystem::create_directories(_directory);
            if(!std::filesystem::exists(path(config::Group::Consumer))) {
                std::string defaults="; SCISSORS Redux NPC interactions. Changes apply live.\n[PhysicsInteraction]\n";
                for(const auto& setting:config::kSettings)if(setting.group==config::Group::Consumer) {
                    defaults+="; ";defaults+=setting.description;defaults+='\n';defaults+=setting.key;defaults+=" = ";
                    defaults+=setting.defaultValue?"true\n":"false\n";
                }
                write(path(config::Group::Consumer),defaults);
            }
            if(!reload())return false;
            if(watch)_watcher=std::make_unique<Watcher>(*this,_directory);
            if(!reload()){_watcher.reset();return false;} // Close initial watch-registration gap.
            spdlog::info("Redux configuration owner: {}",_directory.string());return true;
        }catch(const std::exception& error){spdlog::error("Redux configuration initialization failed: {}",error.what());return false;}
    }
    bool Configuration::loadLocked() {
        const auto developer=read(path(config::Group::Developer));
        const auto bits=parse(read(path(config::Group::Consumer)),config::Group::Consumer)|parse(developer,config::Group::Developer);
        _faceWoundLift.store(number(developer,"fFaceWoundLift",kDefaultFaceWoundLift,0.0f,4.0f),std::memory_order_relaxed);
        _faceWoundSeam.store(number(developer,"fFaceWoundSeam",kDefaultFaceWoundSeam,0.0f,20.0f),std::memory_order_relaxed);
        const auto old=_published.load(std::memory_order_relaxed);
        if(old&&static_cast<std::uint32_t>(old)==bits)return true;
        auto revision=static_cast<std::uint32_t>(old>>32)+1;if(!revision)revision=1;
        _published.store((std::uint64_t{revision}<<32)|bits,std::memory_order_release);return true;
    }
    bool Configuration::reload() {
        std::scoped_lock lock(_mutex);
        try {
            if(_directory.empty()||!loadLocked())return false;
            _loadError.clear();return true;
        }catch(const std::exception& error) {
            if(_loadError!=error.what()) {
                _loadError=error.what();
                spdlog::warn("Redux configuration read failed at '{}': {}; retaining last valid settings",_directory.string(),_loadError);
            }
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
        if(!_published.load(std::memory_order_acquire))return config::Status::NotReady;
        try {
            const auto& setting=config::kSettings[static_cast<std::uint32_t>(id)];
            const auto file=path(setting.group);const auto current=read(file);
            const auto updated=edit(current.text,setting,value!=0);
            // Validate before persistence; a malformed unrelated setting must
            // not turn a rejected UI edit into a partially successful write.
            (void)parse(Document{true,updated},setting.group);
            const auto other=setting.group==config::Group::Consumer?config::Group::Developer:config::Group::Consumer;
            (void)parse(read(path(other)),other);
            if(setting.group==config::Group::Developer&&!hasKeys(updated)) {
                if(current.exists)std::filesystem::remove(file);
            }else if(updated!=current.text||!current.exists)write(file,updated);
            loadLocked();return config::Status::Ok;
        }catch(const std::exception& exception){error=exception.what();return config::Status::IoError;}
    }
    Configuration& configuration(){static Configuration value;return value;}
    std::filesystem::path gameDocuments() {
        PWSTR documents{};
        if(FAILED(SHGetKnownFolderPath(FOLDERID_Documents,KF_FLAG_DEFAULT,nullptr,&documents)))return {};
        const std::unique_ptr<wchar_t,decltype(&CoTaskMemFree)> owned(documents,&CoTaskMemFree);
        return std::filesystem::path(documents)/L"My Games/Fallout4VR";
    }
}
namespace {
    using ConfigStatus=scissors::configuration::Status;
    ConfigStatus setConfiguration(scissors::configuration::Setting id,std::uint32_t value,char* error,std::uint32_t capacity) noexcept {
        if(error&&capacity)error[0]='\0';
        try {
            std::string message;const auto status=redux::configuration().setValue(id,value,message);
            if(error&&capacity) {
                const auto count=(std::min)(message.size(),std::size_t{capacity-1});
                std::copy_n(message.data(),count,error);error[count]='\0';
            }
            return status;
        }catch(...){return ConfigStatus::InternalError;}
    }
}
extern "C" __declspec(dllexport) const scissors::configuration::Api* SCISSORS_Redux_GetConfiguration(
    std::uint32_t major,std::uint32_t minor,std::uint32_t size) noexcept {
    namespace config=scissors::configuration;
    if(major!=config::kMajor||minor>config::kMinor||size<sizeof(config::Api)) {
        // Major 1 (1.0 and 1.1) is retired; an outdated consumer is refused, never served.
        try{spdlog::warn("Configuration request refused: unsupported version {}.{} (table {} bytes); this build serves {}.{}",
            major,minor,size,config::kMajor,config::kMinor);}catch(...){}
        return nullptr;
    }
    static const config::Api table{sizeof(config::Api),config::kMajor,config::kMinor,0,
        [](config::Snapshot* result) noexcept {return redux::configuration().snapshot(result);},&setConfiguration};
    return &table;
}
