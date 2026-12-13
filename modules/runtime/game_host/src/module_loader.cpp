#include "internal/module_loader.h"
#include "internal/static_game_api.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>

#include <cstring>
#include <utility>

#if LUDUS_TARGET_OS == LUDUS_OS_WINDOWS
#    include <windows.h>
#else
#    include <dlfcn.h>
#endif

namespace ludus::runtime::game_host
{
namespace
{
using game_api::GameApiTable;
using game_api::GameMetadata;
using game_api::GetGameApiFn;
using game_api::Status;
using ludus::foundation::uint8;
using ludus::foundation::usize;

/// Longest module path accepted, in UTF-8 bytes.
constexpr usize MAX_MODULE_PATH_BYTES = 4096;

#if LUDUS_TARGET_OS == LUDUS_OS_WINDOWS
// Thanks to Microsoft, "LoadLibraryExW" and "Dynamic-Link Library Search Order" (Win32
// documentation, https://learn.microsoft.com/windows/win32/api/libloaderapi/nf-libloaderapi-loadlibraryexw,
// https://learn.microsoft.com/windows/win32/dlls/dynamic-link-library-search-order):
// a generation's dependencies resolve beside it and in system directories, never from the
// current directory or PATH. A DLL exports only what it names, as hidden visibility does on
// ELF/Mach-O, and the loader keeps each generation's image and exports under its own handle.
// Windows locks a loaded DLL, so every generation is a distinct file in its leased directory.

// Drive-absolute paths only ("C:\..." or "C:/..."); relative and UNC names are refused.
[[nodiscard]] bool IsAbsoluteModulePath(std::string_view path) noexcept
{
    constexpr usize DRIVE_PREFIX_BYTES = 3;
    if (path.size() < DRIVE_PREFIX_BYTES)
    {
        return false;
    }
    const char drive = path[0];
    const bool isLetter = (drive >= 'A' && drive <= 'Z') || (drive >= 'a' && drive <= 'z');
    return isLetter == true && path[1] == ':' && (path[2] == '\\' || path[2] == '/');
}
[[nodiscard]] void* OpenLibrary(const std::string& path) noexcept
{
    constexpr usize MAX_WIDE_PATH = MAX_MODULE_PATH_BYTES + 1;
    ludus::foundation::StaticArray<wchar_t, MAX_WIDE_PATH> widePath{};
    const int count = ::MultiByteToWideChar(CP_UTF8,
                                            MB_ERR_INVALID_CHARS,
                                            path.data(),
                                            static_cast<int>(path.size()),
                                            widePath.GetData(),
                                            static_cast<int>(MAX_MODULE_PATH_BYTES));
    if (count <= 0)
    {
        return nullptr;
    }
    widePath[static_cast<usize>(count)] = L'\0';
    // LoadLibraryExW requires backslashes in a fully qualified path; CMake spells forward ones.
    for (int i = 0; i < count; ++i)
    {
        if (widePath[static_cast<usize>(i)] == L'/')
        {
            widePath[static_cast<usize>(i)] = L'\\';
        }
    }
    // A missing dependency must fail the load, never open a system error dialog.
    DWORD previousMode = 0;
    const bool hasMode = ::SetThreadErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX, &previousMode) != FALSE;
    HMODULE module = ::LoadLibraryExW(widePath.GetData(),
                                      nullptr,
                                      LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (hasMode == true)
    {
        (void)::SetThreadErrorMode(previousMode, nullptr);
    }
    return static_cast<void*>(module);
}
[[nodiscard]] void* FindEntry(void* handle) noexcept
{
    // GetProcAddress returns a generic FARPROC; the entry's signature is fixed by the ABI.
    return reinterpret_cast<void*>(::GetProcAddress(static_cast<HMODULE>(handle), LUDUS_GAME_ENTRY_SYMBOL));
}
[[nodiscard]] bool CloseLibrary(void* handle) noexcept
{
    return ::FreeLibrary(static_cast<HMODULE>(handle)) != FALSE;
}
#else
[[nodiscard]] bool IsAbsoluteModulePath(std::string_view path) noexcept
{
    return path.empty() == false && path.front() == '/';
}
[[nodiscard]] void* OpenLibrary(const std::string& path) noexcept
{
    // Immediate resolution + local scope: no lazy binding surprises, and the
    // module does not export its symbols into the global namespace. We also
    // ask for a fresh mapping (NODELETE is intentionally NOT set so a close can
    // retire the generation when the OS chooses to unmap).
    return ::dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
}
[[nodiscard]] void* FindEntry(void* handle) noexcept
{
    return ::dlsym(handle, LUDUS_GAME_ENTRY_SYMBOL);
}
[[nodiscard]] bool CloseLibrary(void* handle) noexcept
{
    return ::dlclose(handle) == 0;
}
#endif

// Minimum usable table size: everything through the mandatory Update entry.
// A module reporting a smaller table cannot provide the mandatory operations.
constexpr usize kMinTableSize = offsetof(GameApiTable, Quiesce);

// A field is present in a negotiated table only if the reported StructSize
// covers all of its bytes. A capability callback beyond StructSize is treated
// as absent even if the host struct would place a pointer there.
template <typename FieldPtr>
[[nodiscard]] bool FieldWithin(uint32 structSize, FieldPtr GameApiTable::* member) noexcept
{
    const GameApiTable probe{};
    const auto* base = reinterpret_cast<const uint8*>(&probe);
    const auto* field = reinterpret_cast<const uint8*>(&(probe.*member));
    const usize offset = static_cast<usize>(field - base);
    return offset + sizeof(FieldPtr) <= structSize;
}

// Validate that every callback a capability needs is both within the negotiated
// table size and non-null. A module advertising a capability with a null or
// truncated callback is rejected before any use (review finding 2).
[[nodiscard]] bool CapabilityComplete(const GameApiTable& t, game_api::Capability cap) noexcept
{
    switch (cap)
    {
        case game_api::Capability::Reload:
            return FieldWithin(t.StructSize, &GameApiTable::DiscardCandidate) && t.Quiesce != nullptr &&
                   t.Resume != nullptr && t.CheckpointSize != nullptr && t.WriteCheckpoint != nullptr &&
                   t.CreateCandidate != nullptr && t.ValidateCandidate != nullptr && t.CommitCandidate != nullptr &&
                   t.DiscardCandidate != nullptr;
        case game_api::Capability::Properties:
            return FieldWithin(t.StructSize, &GameApiTable::DiscardEdits) && t.DescribePropertiesSize != nullptr &&
                   t.DescribeProperties != nullptr && t.ReadProperties != nullptr && t.PrepareEdits != nullptr &&
                   t.CommitEdits != nullptr && t.DiscardEdits != nullptr;
        case game_api::Capability::AssetReload:
            return FieldWithin(t.StructSize, &GameApiTable::ReloadAsset) && t.ReloadAsset != nullptr;
        case game_api::Capability::ScriptDebug:
            return t.AbiMinor >= 1 && FieldWithin(t.StructSize, &GameApiTable::ProcessScriptDebug) &&
                   t.ProcessScriptDebug != nullptr;
        case game_api::Capability::WorldFrame:
            return t.AbiMinor >= 2 && FieldWithin(t.StructSize, &GameApiTable::ExtractRenderFrame) &&
                   t.ExtractRenderFrame != nullptr;
        case game_api::Capability::None:
            return true;
    }
    return false;
}

// Compare two bounded identity strings exactly. The module's Identity is a
// null-padded fixed buffer of IdentityLength used bytes.
[[nodiscard]] bool IdentityMatches(const GameMetadata& metadata, std::string_view hostIdentity) noexcept
{
    if (metadata.IdentityLength != hostIdentity.size())
    {
        return false;
    }
    if (metadata.IdentityLength > game_api::kIdentityMax)
    {
        return false;
    }
    return std::memcmp(metadata.Identity, hostIdentity.data(), hostIdentity.size()) == 0;
}
} // namespace

std::string_view LoadStatusName(LoadStatus status) noexcept
{
    switch (status)
    {
        case LoadStatus::Ok:
            return "Ok";
        case LoadStatus::PathInvalid:
            return "PathInvalid";
        case LoadStatus::DlopenFailed:
            return "DlopenFailed";
        case LoadStatus::EntryMissing:
            return "EntryMissing";
        case LoadStatus::AbiRejected:
            return "AbiRejected";
        case LoadStatus::QueryFailed:
            return "QueryFailed";
        case LoadStatus::IdentityRejected:
            return "IdentityRejected";
        case LoadStatus::MetadataInconsistent:
            return "MetadataInconsistent";
    }
    return "Unknown";
}

LoadedModule::~LoadedModule() noexcept
{
    Close();
}

LoadedModule::LoadedModule(LoadedModule&& other) noexcept
    : Handle_(other.Handle_), Table_(other.Table_), Metadata_(other.Metadata_), Path_(std::move(other.Path_)),
      Generation_(other.Generation_), Pinned_(other.Pinned_)
{
    other.Handle_ = nullptr;
    other.Table_ = {};
    other.Metadata_ = {};
    other.Generation_ = 0;
}

LoadedModule& LoadedModule::operator=(LoadedModule&& other) noexcept
{
    if (this != &other)
    {
        Close();
        Handle_ = other.Handle_;
        Table_ = other.Table_;
        Metadata_ = other.Metadata_;
        Path_ = std::move(other.Path_);
        Generation_ = other.Generation_;
        Pinned_ = other.Pinned_;
        other.Handle_ = nullptr;
        other.Table_ = {};
        other.Metadata_ = {};
        other.Generation_ = 0;
    }
    return *this;
}

bool LoadedModule::LoadStatic(game_api::GetGameApiFn entry, uint64 generation) noexcept
{
    game_api::StaticGameApi api;
    if (IsLoaded() == true || game_api::BindStaticGameApi(entry, api) == false)
    {
        return false;
    }
    Table_ = api.Table;
    Metadata_.Capabilities = 0;
    if (api.HasScriptDebug == true)
    {
        Metadata_.Capabilities |= static_cast<uint32>(game_api::Capability::ScriptDebug);
    }
    if (api.HasWorldFrame == true)
    {
        Metadata_.Capabilities |= static_cast<uint32>(game_api::Capability::WorldFrame);
    }
    Generation_ = generation;
    return true;
}

bool LoadedModule::Close() noexcept
{
    if (Pinned_)
    {
        return false;
    }
    bool ok = true;
    if (Handle_ != nullptr)
    {
        // Releasing the loader reference. This is logical retirement; it does
        // not prove the OS unmapped every page (design 8). The owner must have
        // destroyed all module instances/candidates first. A dlclose error is
        // surfaced so the caller can require a restart rather than assume the
        // image was retired.
        ok = CloseLibrary(Handle_);
        if (ok == false)
        {
            Pinned_ = true;
            return false;
        }
        Handle_ = nullptr;
    }
    Table_ = {};
    Metadata_ = {};
    Generation_ = 0;
    return ok;
}

LoadStatus LoadModule(std::string_view path,
                      uint64 generation,
                      std::string_view hostIdentity,
                      uint32 hostAbiMajor,
                      uint32 hostAbiMinor,
                      LoadedModule& outModule) noexcept
{
    if (outModule.Close() == false)
    {
        return LoadStatus::MetadataInconsistent;
    }

    if (path.size() > MAX_MODULE_PATH_BYTES || path.find('\0') != std::string_view::npos ||
        IsAbsoluteModulePath(path) == false)
    {
        // Load only from an absolute canonical path inside a leased generation.
        return LoadStatus::PathInvalid;
    }

    // Null-terminate the path for the native loader without heap churn beyond the string.
    const std::string pathZ(path);

    void* handle = OpenLibrary(pathZ);
    if (handle == nullptr)
    {
        return LoadStatus::DlopenFailed;
    }

    // Resolve exactly the one public entry symbol.
    void* symbol = FindEntry(handle);
    if (symbol == nullptr)
    {
        (void)CloseLibrary(handle);
        return LoadStatus::EntryMissing;
    }

    // Fill a host-owned table. The host declares its own StructSize so the
    // module writes only the common prefix (size negotiation, design 6).
    GameApiTable table = {};
    table.StructSize = static_cast<uint32>(sizeof(GameApiTable));
    table.AbiMajor = hostAbiMajor;
    table.AbiMinor = hostAbiMinor;

    auto entry = reinterpret_cast<GetGameApiFn>(symbol);
    const Status fillStatus = entry(hostAbiMajor, hostAbiMinor, &table);
    if (fillStatus != Status::Ok)
    {
        (void)CloseLibrary(handle);
        return LoadStatus::AbiRejected;
    }

    // The module must report a compatible ABI major, a minor it does not exceed
    // the host's, and a usable, in-range table size (size negotiation, design 6).
    if (table.AbiMajor != hostAbiMajor || table.AbiMinor > hostAbiMinor || table.StructSize < kMinTableSize ||
        table.StructSize > sizeof(GameApiTable))
    {
        (void)CloseLibrary(handle);
        return LoadStatus::AbiRejected;
    }
    // The mandatory callbacks must be present and within the negotiated size.
    if (FieldWithin(table.StructSize, &GameApiTable::Update) == false || table.Query == nullptr ||
        table.Create == nullptr || table.Destroy == nullptr || table.Update == nullptr)
    {
        (void)CloseLibrary(handle);
        return LoadStatus::AbiRejected;
    }

    // Read embedded metadata via Query (may run before Create; not sandboxing).
    GameMetadata metadata = {};
    metadata.StructSize = static_cast<uint32>(sizeof(GameMetadata));
    const Status queryStatus = table.Query(&metadata);
    if (queryStatus != Status::Ok)
    {
        (void)CloseLibrary(handle);
        return LoadStatus::QueryFailed;
    }
    // Query must agree with the table on ABI, report a consistent metadata size,
    // and a bounded identity. Published and query metadata must agree (L04).
    if (metadata.StructSize != sizeof(GameMetadata) || metadata.AbiMajor != hostAbiMajor ||
        metadata.AbiMinor != table.AbiMinor || metadata.IdentityLength > game_api::kIdentityMax ||
        metadata.Reserved != 0 || table.Reserved != 0 ||
        (metadata.Capabilities & ~game_api::KNOWN_CAPABILITY_BITS) != 0)
    {
        (void)CloseLibrary(handle);
        return LoadStatus::MetadataInconsistent;
    }
    // Every advertised capability must have all its callbacks present and
    // non-null within the negotiated table (review finding 2): a module that
    // advertises Reload/Properties/AssetReload with a null or truncated callback
    // is rejected before any use.
    for (const auto cap : {game_api::Capability::Reload,
                           game_api::Capability::Properties,
                           game_api::Capability::AssetReload,
                           game_api::Capability::ScriptDebug,
                           game_api::Capability::WorldFrame})
    {
        if (game_api::HasCapability(metadata.Capabilities, cap) && CapabilityComplete(table, cap) == false)
        {
            (void)CloseLibrary(handle);
            return LoadStatus::MetadataInconsistent;
        }
    }

    // Reject a module whose embedded identity differs from the host identity
    // (SDK variant / compiler / target / ABI). No Create is attempted.
    if (IdentityMatches(metadata, hostIdentity) == false)
    {
        (void)CloseLibrary(handle);
        return LoadStatus::IdentityRejected;
    }

    outModule.Handle_ = handle;
    outModule.Table_ = table;
    outModule.Metadata_ = metadata;
    outModule.Path_ = pathZ;
    outModule.Generation_ = generation;
    return LoadStatus::Ok;
}
} // namespace ludus::runtime::game_host
