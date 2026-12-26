#pragma once

#include "level.h"

#include <ludus/content/content.h>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/runtime/resources/manager.h>

namespace ludus::world_demo
{
/// One logical level root with a private snapshot for each load, including same-room restarts.
/// The session owns this at a stable address so leases and adapter contexts survive session moves.
class LevelResources final
{
public:
    ~LevelResources() noexcept;
    [[nodiscard]] bool Initialize() noexcept;
    [[nodiscard]] resources::Status Begin(const Level& definition) noexcept;
    void Service(bool isInteractive) noexcept;
    /// Borrow only while the candidate lease is held. Pending leaves the output untouched.
    [[nodiscard]] resources::Status Poll(const Level*& outDefinitionOrNull) noexcept;
    void Cancel() noexcept;
    [[nodiscard]] bool Commit() noexcept;
    [[nodiscard]] LUDUS_INLINE resources::Snapshot Inspect() const noexcept
    {
        return mManager.Inspect();
    }

private:
    // Active, preparing, and a previous definition awaiting retirement.
    static constexpr uint32 VERSION_COUNT = 3;
    struct Version final
    {
        Level Definition;
        bool IsHeld = false;
    };
    struct Binding final
    {
        resources::ScopeHandle Scope;
        resources::Lease Lease;
    };
    [[nodiscard]] static resources::Adapter makeAdapter(Version& inoutVersion) noexcept;
    [[nodiscard]] static resources::Status validate(void* context, const void* payload) noexcept;
    void close(Binding& inoutBinding) noexcept;

    foundation::StaticArray<Version, VERSION_COUNT> mVersions{};
    content::Catalog mCatalog;
    content::ResourceId mId;
    resources::Manager mManager;
    resources::AssetHandle mRoot;
    resources::TransactionHandle mTransaction;
    resources::RequestHandle mRequest;
    Binding mActive;
    Binding mCandidate;
    uint64 mRevision = 1;
};
} // namespace ludus::world_demo
