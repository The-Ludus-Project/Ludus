#include "asset_store.h"

#include "uuid.h"

#include <ludus/content/scene_cook/limits.h>
#include <ludus/content/scene_format/luscn.h>

#include <cstring>

namespace ludus::content::scene_cook::detail
{
namespace
{
namespace format = scene_format;

constexpr usize MAX_DEPENDENCY_DEPTH = 8;
// A scene manifest depends on every texture, material and mesh part of its version 5
// bundle and on its lighting part.
constexpr usize MAX_ARTIFACT_DEPENDENCIES =
    usize{format::IMPORT_LIMITS.Meshes} + format::IMPORT_LIMITS.Materials + format::IMPORT_LIMITS.Textures + 1;

thread_local LockContext gLockContext;
} // namespace

bool IsCancelled(const AssetOptions& options) noexcept
{
    const Cancellation* cancelOrNull = options.CancelOrNull;
    return cancelOrNull != nullptr && cancelOrNull->Requested != nullptr &&
           cancelOrNull->Requested(cancelOrNull->ContextOrNull) == true;
}

// ---------------------------------------------------------------------------
// Strings, digests and documents.

bool Concatenate(String& outText, std::initializer_list<std::string_view> parts) noexcept
{
    outText.Clear();
    for (const std::string_view part : parts)
    {
        if (outText.TryAppend(part) != foundation::StringStatus::Ok)
        {
            return false;
        }
    }
    return true;
}

std::string_view GetView(const Array<uint8>& bytes) noexcept
{
    return std::string_view(reinterpret_cast<const char*>(bytes.GetData()), bytes.GetSize());
}

std::span<const uint8> GetSpan(const Array<uint8>& bytes) noexcept
{
    return std::span<const uint8>(bytes.GetData(), bytes.GetSize());
}

bool AreBytesEqual(std::span<const uint8> left, std::span<const uint8> right) noexcept
{
    return left.size() == right.size() &&
           (left.empty() == true || std::memcmp(left.data(), right.data(), left.size()) == 0);
}

void FormatHexDigest(const Digest& digest, HexDigest& outHex) noexcept
{
    static constexpr char HEX[] = "0123456789abcdef";
    static constexpr uint32 NIBBLE_BITS = 4;
    static constexpr uint32 NIBBLE_MASK = (1U << NIBBLE_BITS) - 1U;
    for (usize i = 0; i < sizeof(digest.Data); ++i)
    {
        outHex.Text[i * 2] = HEX[digest.Data[i] >> NIBBLE_BITS];
        outHex.Text[i * 2 + 1] = HEX[digest.Data[i] & NIBBLE_MASK];
    }
}

void ComputeHexDigest(std::span<const uint8> data, HexDigest& outHex) noexcept
{
    FormatHexDigest(Hash(data), outHex);
}

bool ParseDocument(std::span<const uint8> data,
                   AssetErrorCode code,
                   Document& outDocument,
                   Failure& inoutFailure) noexcept
{
    MessageText message;
    if (ParsePythonJson(data, outDocument.Tree, outDocument.Root, message) == false)
    {
        if (outDocument.Tree.IsOk() == false)
        {
            return inoutFailure.FailOutOfMemory();
        }
        return inoutFailure.Fail(code, message.View());
    }
    return true;
}

/// canonical(value); allow_nan=False rejects nonfinite floats.
bool WriteCanonical(const JsonTree& tree, JsonIndex node, Array<uint8>& outBytes, Failure& inoutFailure) noexcept
{
    if (tree.IsOk() == false)
    {
        return inoutFailure.FailOutOfMemory();
    }
    if (WriteCanonicalJson(tree, node, outBytes) == false)
    {
        return inoutFailure.FailInvalid("Out of range float values are not JSON compliant");
    }
    return true;
}

/// re.fullmatch(kind + "/<uuid>", value).
bool IsResourceIdText(std::string_view value, std::string_view kind) noexcept
{
    if (value.size() != kind.size() + 1 + UUID_TEXT_BYTES || value.substr(0, kind.size()) != kind ||
        value[kind.size()] != '/')
    {
        return false;
    }
    const std::string_view identity = value.substr(kind.size() + 1);
    for (usize i = 0; i < identity.size(); ++i)
    {
        const char item = identity[i];
        const bool isDashPosition = i == 8 || i == 13 || i == 18 || i == 23;
        const bool isLowerHex = (item >= '0' && item <= '9') || (item >= 'a' && item <= 'f');
        if ((isDashPosition == true && item != '-') || (isDashPosition == false && isLowerHex == false))
        {
            return false;
        }
    }
    return true;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the node, then the number it must hold.
bool IsNumberEqual(const JsonTree& tree, JsonIndex node, int64 expected) noexcept
{
    PythonNumber value;
    PythonNumber expectedNumber;
    expectedNumber.Integer = foundation::Int128(expected);
    return node != NO_JSON_NODE && GetPythonNumber(tree, node, value) == true &&
           IsEqualPython(value, expectedNumber) == true;
}

// ---------------------------------------------------------------------------
// Paths, reads and atomic publication.

bool ResolveNative(std::string_view path, String& outPath, Failure& inoutFailure) noexcept
{
    const Status status = ResolvePath(path, outPath);
    return status == Status::Ok ? true : inoutFailure.FailStatus(status, "Path resolution", path);
}

/// Path(relative).is_absolute() or ".." in Path(relative).parts.
bool IsEscapingPath(std::string_view relative) noexcept
{
    if (IsRootedName(relative) == true)
    {
        return true;
    }
    for (std::string_view rest = relative; rest.empty() == false;)
    {
        const usize slash = rest.find('/');
        if (rest.substr(0, slash) == "..")
        {
            return true;
        }
        rest = slash == std::string_view::npos ? std::string_view() : rest.substr(slash + 1);
    }
    return false;
}

/// Path.is_relative_to(base) for resolved paths.
bool IsBelow(std::string_view path, std::string_view base) noexcept
{
    // A root ("/", "C:/") is the only resolved path that ends with '/'.
    if (base.empty() == false && base.back() == '/')
    {
        return path.starts_with(base) == true;
    }
    return path == base ||
           (path.size() > base.size() && path.substr(0, base.size()) == base && path[base.size()] == '/');
}

/// inside(root, relative): a resolved path that must stay below the resolved root.
bool
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
ResolveInside(std::string_view root, std::string_view relative, String& outPath, Failure& inoutFailure) noexcept
{
    String resolvedRoot;
    if (ResolveNative(root, resolvedRoot, inoutFailure) == false)
    {
        return false;
    }
    if (IsEscapingPath(relative) == true)
    {
        return inoutFailure.FailInvalid("Project asset path must be relative and contained");
    }
    String joined;
    const std::string_view rootView = resolvedRoot.GetView();
    if (Concatenate(joined, {rootView, "/", relative}) == false)
    {
        return inoutFailure.FailOutOfMemory();
    }
    if (ResolveNative(joined.GetView(), outPath, inoutFailure) == false)
    {
        return false;
    }
    if (IsBelow(outPath.GetView(), rootView) == false)
    {
        return inoutFailure.FailInvalid("Project asset symlink escapes the project");
    }
    return true;
}

std::string_view GetParent(std::string_view path) noexcept
{
    return GetParentDirectory(path);
}

/// read(path, maximum): failures are AssetCorrupt.
bool ReadBytes(std::string_view path, usize maximum, Array<uint8>& outData, Failure& inoutFailure) noexcept
{
    const Status status = ReadFileBounded(path, maximum, outData);
    switch (status)
    {
        case Status::Ok:
            return true;
        case Status::Limit:
            return inoutFailure.Fail(AssetErrorCode::AssetCorrupt, "source file byte limit");
        case Status::NotFound:
            return inoutFailure.Fail(AssetErrorCode::AssetCorrupt, {"No such file or directory: '", path, "'"});
        case Status::OutOfMemory:
            return inoutFailure.FailOutOfMemory();
        case Status::Unsupported:
            return inoutFailure.FailStatus(status, "Read", path);
        default:
            return inoutFailure.Fail(AssetErrorCode::AssetCorrupt, {"Cannot read '", path, "'"});
    }
}

/// document(path): read at most maximumBytes and json.loads it with duplicate keys rejected.
bool LoadDocument(std::string_view path, usize maximumBytes, Document& outDocument, Failure& inoutFailure) noexcept
{
    Array<uint8> data;
    return ReadBytes(path, maximumBytes, data, inoutFailure) == true &&
           ParseDocument(GetSpan(data), AssetErrorCode::AssetCorrupt, outDocument, inoutFailure) == true;
}

/// atomic(path, data, immutable, cancelled).
bool PublishBytes(std::string_view path,
                  std::span<const uint8> data,
                  PublishMode mode,
                  const Cancellation* cancelOrNull,
                  Failure& inoutFailure,
                  EditorSceneReceipt* outReceiptOrNull) noexcept
{
    const PublishResult result = PublishFile(path, data, mode, cancelOrNull);
    if (outReceiptOrNull != nullptr && (result == PublishResult::Ok || result == PublishResult::DirectorySyncFailed))
    {
        outReceiptOrNull->Revision = Hash(data);
        outReceiptOrNull->Publication =
            result == PublishResult::Ok ? EditorScenePublication::Unverified : EditorScenePublication::SyncPending;
    }
    switch (result)
    {
        case PublishResult::Ok:
            return true;
        case PublishResult::DirectorySyncFailed:
            if (outReceiptOrNull != nullptr)
            {
                return inoutFailure.Fail(
                    AssetErrorCode::RecoveryRequired,
                    {"Replaced ",
                     path,
                     " but directory sync failed. Check storage and verify the published revision."});
            }
            return inoutFailure.FailStatus(Status::IoError, "Atomic write", path);
        case PublishResult::Cancelled:
            return inoutFailure.Fail(AssetErrorCode::InstallCancelled, "Publication cancelled before commit");
        case PublishResult::Conflict:
            return inoutFailure.Fail(AssetErrorCode::Conflict, "Immutable artifact changed during publication");
        case PublishResult::ReadFailure:
            return inoutFailure.Fail(AssetErrorCode::AssetCorrupt, {"Cannot read '", path, "'"});
        default:
            return inoutFailure.FailStatus(Status::IoError, "Atomic write", path);
    }
}

// ---------------------------------------------------------------------------
// Project locks.

// ---------------------------------------------------------------------------
// Catalog and level validation.

/// catalog(root).
bool ReadCatalogDocument(std::string_view root, Document& outCatalog, Failure& inoutFailure) noexcept
{
    LockScope lock;
    String path;
    if (lock.Enter(root, LockMode::Shared, inoutFailure) == false ||
        ResolveInside(root, CATALOG_PATH, path, inoutFailure) == false)
    {
        return false;
    }
    JsonTree& tree = outCatalog.Tree;
    if (DoesPathExist(path.GetView()) == true)
    {
        if (LoadDocument(path.GetView(), MAX_CATALOG_BYTES, outCatalog, inoutFailure) == false)
        {
            return false;
        }
    }
    else
    {
        outCatalog.Root = tree.AddObject();
        tree.SetMember(outCatalog.Root, "version", tree.AddInteger(1));
        tree.SetMember(outCatalog.Root, "resources", tree.AddObject());
        if (tree.IsOk() == false)
        {
            return inoutFailure.FailOutOfMemory();
        }
    }
    static constexpr std::string_view KEYS[] = {"version", "resources"};
    if (tree.HasExactKeys(outCatalog.Root, KEYS) == false ||
        IsNumberEqual(tree, tree.GetMember(outCatalog.Root, "version"), 1) == false)
    {
        return inoutFailure.FailInvalid("Unsupported scene catalog");
    }
    const JsonIndex resources = tree.GetMember(outCatalog.Root, "resources");
    if (tree.GetKind(resources) != JsonKind::Object || tree.GetCount(resources) > MAX_CATALOG_RESOURCES)
    {
        return inoutFailure.FailInvalid("Scene catalog resource limit");
    }
    return true;
}

// ---------------------------------------------------------------------------
// Artifact keys and the resident closure.

/// _artifact_key(kind, content, dependencies, dependency_keys, build).
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
bool ComputeArtifactKey(std::string_view kind,
                        std::string_view contentHash,
                        const JsonTree& source,
                        JsonIndex dependencies,
                        JsonIndex dependencyKeys,
                        JsonIndex build,
                        HexDigest& outKey,
                        Failure& inoutFailure) noexcept
{
    JsonTree tree;
    const JsonIndex root = tree.AddObject();
    tree.SetMember(root, "schema", tree.AddInteger(1));
    tree.SetMember(root, "kind", tree.AddString(kind));
    tree.SetMember(root, "content", tree.AddString(contentHash));
    tree.SetMember(root, "dependencies", tree.CopyFrom(source, dependencies));
    tree.SetMember(root, "dependency_keys", tree.CopyFrom(source, dependencyKeys));
    tree.SetMember(root, "build", tree.CopyFrom(source, build));
    Array<uint8> bytes;
    if (WriteCanonical(tree, root, bytes, inoutFailure) == false)
    {
        return false;
    }
    ComputeHexDigest(GetSpan(bytes), outKey);
    return true;
}

bool IsArtifactKind(const JsonTree& tree, JsonIndex node) noexcept
{
    for (const std::string_view kind : {"mesh", "material", "texture", "scene", "license", "lighting"})
    {
        if (tree.IsString(node, kind) == true)
        {
            return true;
        }
    }
    return false;
}

LockScope::~LockScope() noexcept
{
    if (mIsContextSet == true)
    {
        gLockContext = mPrevious;
    }
}

bool LockScope::Enter(std::string_view root, LockMode mode, Failure& inoutFailure) noexcept
{
    String identity;
    if (ResolveNative(root, identity, inoutFailure) == false)
    {
        return false;
    }
    const bool isExclusive = mode == LockMode::Exclusive;
    if (gLockContext.IsActive == true &&
        std::string_view(gLockContext.Identity, gLockContext.Size) == identity.GetView())
    {
        if (isExclusive == true && gLockContext.IsExclusive == false)
        {
            return inoutFailure.Fail(AssetErrorCode::Busy, "Cannot upgrade a scene reader to a writer");
        }
        return true;
    }
    if (identity.GetSize() > MAX_LOCK_IDENTITY_BYTES)
    {
        return inoutFailure.FailStatus(Status::Limit, "Locking", root);
    }
    String path;
    if (ResolveInside(root, LOCK_PATH, path, inoutFailure) == false)
    {
        return false;
    }
    // Older immutable releases may have no coordination file. Readers do not
    // create files; every editable save/import and new release creates this lock.
    if (isExclusive == false && DoesPathExist(path.GetView()) == false)
    {
        return true;
    }
    if (isExclusive == true)
    {
        const Status status = MakeDirectories(GetParent(path.GetView()));
        if (status != Status::Ok)
        {
            return inoutFailure.FailStatus(status, "Creating", GetParent(path.GetView()));
        }
    }
    const Status status = mLock.Acquire(path.GetView(), mode);
    if (status == Status::Conflict)
    {
        return inoutFailure.Fail(AssetErrorCode::Busy, "Another scene publication is active; retry after it completes");
    }
    if (status != Status::Ok)
    {
        return inoutFailure.FailStatus(status, "Locking", path.GetView());
    }
    mPrevious = gLockContext;
    std::memcpy(gLockContext.Identity, identity.GetData(), identity.GetSize());
    gLockContext.Size = identity.GetSize();
    gLockContext.IsActive = true;
    gLockContext.IsExclusive = isExclusive;
    mIsContextSet = true;
    return true;
}

bool ClosureBuilder::Visit(std::string_view identity, usize depth) noexcept
{
    if (findSelected(identity) != NO_JSON_NODE)
    {
        return true;
    }
    bool isVisiting = false;
    for (const std::string_view item : mVisiting)
    {
        isVisiting = isVisiting || item == identity;
    }
    if (isVisiting == true || depth > MAX_DEPENDENCY_DEPTH)
    {
        return mFailure.FailInvalid("Cooked dependency cycle or depth limit");
    }
    const JsonIndex record = mCatalog.GetMember(mResources, identity);
    if (record == NO_JSON_NODE)
    {
        return mFailure.Fail(AssetErrorCode::AssetCorrupt, {"Missing cooked resource ", identity});
    }
    static constexpr std::string_view RECORD_KEYS[] =
        {"kind", "key", "sha256", "bytes", "path", "dependencies", "dependency_keys", "build"};
    if (mCatalog.HasExactKeys(record, RECORD_KEYS) == false)
    {
        return mFailure.FailInvalid("Invalid artifact record");
    }
    const JsonIndex kind = mCatalog.GetMember(record, "kind");
    const JsonIndex dependencies = mCatalog.GetMember(record, "dependencies");
    if (IsArtifactKind(mCatalog, kind) == false || IsResourceIdText(identity, mCatalog.GetText(kind)) == false ||
        mCatalog.GetKind(dependencies) != JsonKind::Array ||
        mCatalog.GetCount(dependencies) > MAX_ARTIFACT_DEPENDENCIES)
    {
        return mFailure.FailInvalid("Invalid artifact identity/dependencies");
    }
    const JsonIndex path = mCatalog.GetMember(record, "path");
    if (mCatalog.GetKind(path) != JsonKind::String)
    {
        return mFailure.FailInvalid("Invalid artifact path");
    }
    String native;
    Array<uint8> data;
    if (ResolveInside(mRoot, mCatalog.GetText(path), native, mFailure) == false ||
        ReadBytes(native.GetView(), MAX_ASSET_BYTES, data, mFailure) == false)
    {
        return false;
    }
    HexDigest digest;
    ComputeHexDigest(GetSpan(data), digest);
    if (IsNumberEqual(mCatalog, mCatalog.GetMember(record, "bytes"), static_cast<int64>(data.GetSize())) == false ||
        mCatalog.IsString(mCatalog.GetMember(record, "sha256"), digest.View()) == false)
    {
        return mFailure.Fail(AssetErrorCode::AssetCorrupt, {"Cooked artifact digest mismatch: ", identity});
    }
    const JsonIndex dependencyKeys = mCatalog.GetMember(record, "dependency_keys");
    HexDigest key;
    if (ComputeArtifactKey(mCatalog.GetText(kind),
                           digest.View(),
                           mCatalog,
                           dependencies,
                           dependencyKeys,
                           mCatalog.GetMember(record, "build"),
                           key,
                           mFailure) == false)
    {
        return false;
    }
    if (mCatalog.IsString(mCatalog.GetMember(record, "key"), key.View()) == false)
    {
        return mFailure.Fail(AssetErrorCode::AssetCorrupt, "Cooked artifact key mismatch");
    }
    if (mVisiting.TryAdd(identity) == false)
    {
        return mFailure.FailOutOfMemory();
    }
    if (areBindingsExact(dependencies, dependencyKeys) == false)
    {
        return mFailure.FailInvalid("Invalid exact dependency bindings");
    }
    for (usize i = 0; i < mCatalog.GetCount(dependencies); ++i)
    {
        const std::string_view child = mCatalog.GetText(mCatalog.GetItem(dependencies, i));
        if (Visit(child, depth + 1) == false)
        {
            return false;
        }
        const JsonIndex selected = findSelected(child);
        if (AreJsonEqual(mSelected,
                         mSelected.GetMember(selected, "key"),
                         mCatalog,
                         mCatalog.GetMember(dependencyKeys, child)) == false)
        {
            return mFailure.Fail(AssetErrorCode::Conflict, "Dependency artifact revision mismatch");
        }
    }
    mVisiting.RemoveLast();
    const JsonIndex copy = mSelected.CopyFrom(mCatalog, record);
    if (mSelected.IsOk() == false || mSelectedIds.TryAdd(identity) == false || mSelectedRecords.TryAdd(copy) == false)
    {
        return mFailure.FailOutOfMemory();
    }
    if (mSelectedIds.GetSize() > format::MAX_CLOSURE_RESOURCES)
    {
        return mFailure.FailInvalid("Scene closure exceeds its resource limit");
    }
    mEncodedBytes += data.GetSize();
    return true;
}

bool ClosureBuilder::Finish(Document& outClosure) noexcept
{
    if (mEncodedBytes > MAX_RESIDENT_CLOSURE_BYTES)
    {
        return mFailure.FailWorldByteLimit("World dependencies", mEncodedBytes, MAX_RESIDENT_CLOSURE_BYTES);
    }
    Array<usize> order;
    if (order.TryResize(mSelectedIds.GetSize()) == false)
    {
        return mFailure.FailOutOfMemory();
    }
    for (usize i = 0; i < order.GetSize(); ++i)
    {
        usize at = i;
        while (at > 0 && mSelectedIds[i] < mSelectedIds[order[at - 1]])
        {
            order[at] = order[at - 1];
            --at;
        }
        order[at] = i;
    }
    JsonTree& tree = outClosure.Tree;
    outClosure.Root = tree.AddObject();
    for (const usize index : order)
    {
        const JsonIndex record = tree.CopyFrom(mSelected, mSelectedRecords[index]);
        tree.SetMember(outClosure.Root, mSelectedIds[index], record);
    }
    return tree.IsOk() == true ? true : mFailure.FailOutOfMemory();
}

JsonIndex ClosureBuilder::findSelected(std::string_view identity) const noexcept
{
    for (usize i = 0; i < mSelectedIds.GetSize(); ++i)
    {
        if (mSelectedIds[i] == identity)
        {
            return mSelectedRecords[i];
        }
    }
    return NO_JSON_NODE;
}

bool ClosureBuilder::areBindingsExact(JsonIndex dependencies, JsonIndex dependencyKeys) const noexcept
{
    if (mCatalog.GetKind(dependencyKeys) != JsonKind::Object)
    {
        return false;
    }
    const usize count = mCatalog.GetCount(dependencies);
    for (usize i = 0; i < count; ++i)
    {
        const JsonIndex child = mCatalog.GetItem(dependencies, i);
        if (mCatalog.GetKind(child) != JsonKind::String ||
            mCatalog.GetMember(dependencyKeys, mCatalog.GetText(child)) == NO_JSON_NODE)
        {
            return false;
        }
    }
    for (usize i = 0; i < mCatalog.GetCount(dependencyKeys); ++i)
    {
        bool isListed = false;
        for (usize j = 0; j < count && isListed == false; ++j)
        {
            isListed = mCatalog.GetText(mCatalog.GetItem(dependencies, j)) == mCatalog.GetKey(dependencyKeys, i);
        }
        if (isListed == false)
        {
            return false;
        }
    }
    return true;
}
} // namespace ludus::content::scene_cook::detail
