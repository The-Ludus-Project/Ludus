#include "internal/level_resources.h"
#include "internal/room_catalog.h"

namespace ludus::world_demo
{
namespace
{
using ResourceStatus = resources::Status;
constexpr uint32 FRAME_WORK_ITEMS = 2;
constexpr uint32 OPERATION_COUNT = 2;
constexpr uint32 TRANSACTION_COUNT = 1;
} // namespace

resources::Adapter LevelResources::makeAdapter(Version& inoutVersion) noexcept
{
    // Input is already owned and parsed. Bind the scatter room identity on the control owner.
    // There are no workers, device epochs or external uses to wait for at retirement.
    return
    {
        .Type = content::Kind::Level,
        .Context = &inoutVersion,
        .Peak = { .ResidentBytes = sizeof(Level) },
        .Epoch = [](void*) noexcept { return uint64{1}; },
        .Begin =
            [](void* context, const content::Resource&, void*& outCandidate) noexcept {
                Version& version = *static_cast<Version*>(context);
                LUDUS_ASSERT(version.IsHeld == false);
                version.IsHeld = true;
                outCandidate = &version;
                return ResourceStatus::Pending;
            },
        .Poll =
            [](void*, void* candidate, const void*& outPayload) noexcept {
                const Level& level = static_cast<Version*>(candidate)->Definition;
                if (level.HasScatter == true && FindCatalogRoom(level.Document, level.Id.View()) == 0)
                {
                    return ResourceStatus::NotFound;
                }
                outPayload = &level;
                return ResourceStatus::Ok;
            },
        .Cancel = [](void*, void*) noexcept {},
        .Retire =
            [](void*, void* candidate) noexcept {
                static_cast<Version*>(candidate)->IsHeld = false;
                return ResourceStatus::Ok;
            },
        .Validate =
            [](void* context, const void* payload) noexcept {
                const Version& version = *static_cast<Version*>(context);
                return version.IsHeld == true && payload == &version.Definition ? ResourceStatus::Ok
                                                                                : ResourceStatus::Failed;
            },
        .MaxCandidates = 1,
    };
}

bool LevelResources::Initialize() noexcept
{
    content::Resource root;
    root.Type = content::Kind::Level;
    if (root.Id.Set("world/level") == false || root.Path.Set("level.world.json") == false ||
        mCatalog.Put(root) != content::Status::Ok)
    {
        return false;
    }
    mId = root.Id;
    const resources::Adapter adapter = makeAdapter(mVersions[0]);
    const resources::Config config
    {
        .Assets = 1,
        .Scopes = 2,
        .Requests = 1,
        .Operations = OPERATION_COUNT,
        .Versions = VERSION_COUNT,
        .Leases = 2,
        .Transactions = TRANSACTION_COUNT,
    };
    return mManager.Initialize(mCatalog, &adapter, 1, config) == ResourceStatus::Ok &&
           mManager.Resolve(mId, root.Type, mRoot) == ResourceStatus::Ok;
}

ResourceStatus LevelResources::Begin(const Level& definition) noexcept
{
    if (mTransaction.Owner != 0)
    {
        return ResourceStatus::Ok;
    }
    if (mRevision == ~uint64{0})
    {
        return ResourceStatus::Conflict;
    }
    for (Version& version : mVersions)
    {
        if (version.IsHeld == true)
        {
            continue;
        }
        // Only one transaction is admitted at a time. A queued operation cancelled before
        // Begin never touches its context. Once begun, only Retire makes it reusable.
        version.Definition = definition;
        const resources::Adapter adapter = makeAdapter(version);
        ResourceStatus result =
            mManager.BeginReplacement(mCatalog, &adapter, 1, { .Revision = ++mRevision }, &mRoot, 1, mTransaction);
        if (result == ResourceStatus::Ok)
        {
            result = mManager.OpenTransactionScope(mTransaction, mId, mCandidate.Scope);
        }
        if (result == ResourceStatus::Ok)
        {
            result = mManager.BeginAcquire(mCandidate.Scope, mRoot, mRequest);
        }
        if (result != ResourceStatus::Ok)
        {
            Cancel();
        }
        return result;
    }
    return ResourceStatus::QueueFull;
}

void LevelResources::Service(bool isInteractive) noexcept
{
    // Direct replay tools can visit the whole fixed table once per poll.
    constexpr uint32 FULL_PASS = OPERATION_COUNT + VERSION_COUNT + TRANSACTION_COUNT;
    mManager.Service(isInteractive == true ? FRAME_WORK_ITEMS : FULL_PASS);
}

ResourceStatus LevelResources::Poll(const Level*& outDefinitionOrNull) noexcept
{
    resources::TransactionInfo transaction;
    ResourceStatus result = mManager.GetTransaction(mTransaction, transaction);
    if (result != ResourceStatus::Ok)
    {
        return result;
    }
    if (transaction.State != resources::TransactionState::Ready)
    {
        return transaction.Result;
    }
    result = mManager.TakeLease(mRequest, mCandidate.Lease);
    if (result != ResourceStatus::Ok)
    {
        return result;
    }
    mRequest = {};
    const void* payloadOrNull = nullptr;
    result = mManager.Borrow(mCandidate.Lease.Token(), content::Kind::Level, payloadOrNull);
    if (result == ResourceStatus::Ok)
    {
        outDefinitionOrNull = static_cast<const Level*>(payloadOrNull);
    }
    return result;
}

void LevelResources::close(Binding& inoutBinding) noexcept
{
    if (inoutBinding.Scope.Owner != 0)
    {
        LUDUS_REQUIRE(inoutBinding.Lease.Release() == ResourceStatus::Ok);
        LUDUS_REQUIRE(mManager.CloseScope(inoutBinding.Scope) == ResourceStatus::Ok);
        inoutBinding.Scope = {};
    }
}

void LevelResources::Cancel() noexcept
{
    close(mCandidate);
    mRequest = {};
    if (mTransaction.Owner != 0)
    {
        LUDUS_REQUIRE(mManager.EndTransaction(mTransaction) == ResourceStatus::Ok);
        mTransaction = {};
    }
}

bool LevelResources::Commit() noexcept
{
    if (mManager.Commit(mTransaction) != ResourceStatus::Ok)
    {
        return false;
    }
    LUDUS_REQUIRE(mManager.EndTransaction(mTransaction) == ResourceStatus::Ok);
    mTransaction = {};
    close(mActive);
    mActive.Lease = Move(mCandidate.Lease);
    mActive.Scope = mCandidate.Scope;
    mCandidate.Scope = {};
    return true;
}

LevelResources::~LevelResources() noexcept
{
    Cancel();
    close(mActive);
    // Shutdown drops the current root. Pruning and synchronous retirement each
    // take at most one complete pass for this single root without dependencies.
    if (mManager.Shutdown() == ResourceStatus::Pending)
    {
        Service(false);
        LUDUS_REQUIRE(mManager.Shutdown() == ResourceStatus::Ok);
    }
}
} // namespace ludus::world_demo
