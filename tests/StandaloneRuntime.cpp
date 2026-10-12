#include <F4SE/Impl/PCH.h>

// Only the module/relocation bootstrap is inert. The test links CommonLib's
// real NiPoint/NiMatrix3 arithmetic; any attempted engine call remains invalid.
namespace REL {
    Module::Module():_filename(L"Fallout4VR.exe"),_filePath(L"Fallout4VR.exe"),_runtime(Runtime::VR) {}
    IDDB::IDDB()=default;
    std::size_t IDDB::id2offset(std::uint64_t) const {return 0;}
    bool IDDB::IsVRAddressLibraryAtLeastVersion(const char*,bool) const {return true;}
}
