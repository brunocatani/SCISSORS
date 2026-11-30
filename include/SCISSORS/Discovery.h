#pragma once
#include "Abi.h"

#pragma pack(push, 8)
namespace scissors::api {
    struct InterfaceDescriptorV1
    {
        std::uint32_t size{ sizeof(InterfaceDescriptorV1) };
        InterfaceId interfaceId{};
        std::uint32_t major{};
        std::uint32_t minor{};
        std::uint32_t tableByteSize{};
        std::uint32_t reserved{};
        const void* table{};
    };

    // Any thread, from F4SE's kPostLoad message on (every plugin's DLL is
    // loaded by then). The descriptor and its table stay valid for the process
    // lifetime. A refused request is logged in SCISSORS.log with the calling
    // DLL; request exactly the versions your headers declare and never probe.
    using QueryInterfaceV1 = Status(SCISSORS_CALL*)(InterfaceId interfaceId, std::uint32_t exactMajor,
        std::uint32_t minimumMinor, std::uint32_t minimumTableBytes,
        const InterfaceDescriptorV1** outDescriptor) noexcept;

    inline constexpr wchar_t kModuleName[] = L"SCISSORS.dll";
    inline constexpr char kQueryExportName[] = "SCISSORSAPI_QueryInterfaceV1";
    static_assert(sizeof(InterfaceDescriptorV1) == 32);

    // Consumer-side helper, not part of the DLL ABI. Pass the query export
    // resolved from SCISSORS.dll; Table is an interface's Api struct.
    template <class Table>
    Status acquire(QueryInterfaceV1 query, const Table*& output) noexcept
    {
        output = nullptr;
        if (!query) {
            return Status::InvalidArgument;
        }
        const InterfaceDescriptorV1* descriptor{};
        const auto status = query(Table::interfaceId, Table::majorVersion, Table::minorVersion, sizeof(Table), &descriptor);
        if (status != Status::Ok) {
            return status;
        }
        if (!descriptor || descriptor->size != sizeof(InterfaceDescriptorV1) || descriptor->interfaceId != Table::interfaceId ||
            descriptor->major != Table::majorVersion || descriptor->minor < Table::minorVersion ||
            descriptor->tableByteSize < sizeof(Table) || !descriptor->table) {
            return Status::InvalidSize;
        }
        output = static_cast<const Table*>(descriptor->table);
        return Status::Ok;
    }
}
#pragma pack(pop)
