#pragma once

// Private project asset store: the catalog document, contained paths, bounded reads, atomic publication, the project
// lock and the verified dependency closure. The scene pipeline and asset publication share these operations, so both
// apply the same admission and integrity rules to a store.

#include "importers/front_end_support.h"
#include "native_files.h"
#include "python_json.h"

#include <ludus/foundation/base/types.h>

#include <ludus/content/content.h>
#include <ludus/content/scene_cook/scene_assets.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/strings/string.hpp>

#include <initializer_list>
#include <span>
#include <string_view>

namespace ludus::content::scene_cook::detail
{
using foundation::Array;
using foundation::String;

/// Project asset catalog, relative to the project root.
inline constexpr std::string_view CATALOG_PATH = "assets/catalog.json";
/// Coordination file of the project's asset readers and writers.
inline constexpr std::string_view LOCK_PATH = "assets/.scene-writer.lock";
/// Directory of immutable artifacts named by artifact key.
inline constexpr std::string_view OBJECTS_PATH = "assets/objects/";
/// Most resources in one project catalog.
inline constexpr usize MAX_CATALOG_RESOURCES = 4096;
/// Longest resolved project root a lock identifies.
inline constexpr usize MAX_LOCK_IDENTITY_BYTES = 4096;
/// Characters of a hexadecimal SHA-256.
inline constexpr usize HEX_DIGEST_BYTES = 64;

/// Records the first failure of an operation in the caller's AssetError.
class Failure final
{
public:
    explicit Failure(AssetError& outError) noexcept : mError(outError) {}

    bool Fail(AssetErrorCode code, std::initializer_list<std::string_view> parts) noexcept
    {
        if (mHasFailed == false)
        {
            Replace(code, parts);
        }
        return false;
    }

    bool Fail(AssetErrorCode code, std::string_view message) noexcept
    {
        return Fail(code, {message});
    }

    /// Overwrite an earlier failure (a failed rollback supersedes its cause).
    bool Replace(AssetErrorCode code, std::initializer_list<std::string_view> parts) noexcept
    {
        mHasFailed = true;
        mError.Code = code;
        char text[MAX_MESSAGE_BYTES + 1]{};
        usize at = 0;
        for (const std::string_view part : parts)
        {
            for (usize i = 0; i < part.size() && at < MAX_MESSAGE_BYTES; ++i)
            {
                text[at++] = part[i];
            }
        }
        (void)mError.Message.Set(std::string_view(text, at));
        return false;
    }

    bool FailInvalid(std::string_view message) noexcept
    {
        return Fail(AssetErrorCode::InvalidScene, message);
    }

    bool FailWorldByteLimit(std::string_view subject, uint64 bytes, uint64 limit) noexcept
    {
        importers::MessageBuilder message;
        message.Append(subject)
            .Append(" needs ")
            .AppendUnsigned(bytes)
            .Append(" bytes (limit ")
            .AppendUnsigned(limit)
            .Append("). Import a smaller source or split the content across Worlds.");
        return FailInvalid(message.GetView());
    }

    bool FailOutOfMemory() noexcept
    {
        return Fail(AssetErrorCode::OutOfMemory, "out of memory");
    }

    /// Map a native helper status onto the reference failure vocabulary.
    bool FailStatus(Status status, std::string_view action, std::string_view path) noexcept
    {
        switch (status)
        {
            case Status::OutOfMemory:
                return FailOutOfMemory();
            case Status::Unsupported:
                return Fail(AssetErrorCode::MissingTools, "This initial scene host requires macOS or Linux");
            default:
                return Fail(AssetErrorCode::StorageFailure, {action, " failed: ", path});
        }
    }

private:
    AssetError& mError;
    bool mHasFailed = false;
};

/// Lowercase hexadecimal SHA-256 (hashlib.sha256(data).hexdigest()).
struct HexDigest final
{
    char Text[HEX_DIGEST_BYTES]{};
    [[nodiscard]] std::string_view View() const noexcept
    {
        return std::string_view(Text, HEX_DIGEST_BYTES);
    }
};

/// A parsed JSON document and its root node.
struct Document final
{
    JsonTree Tree;
    JsonIndex Root = NO_JSON_NODE;
};

[[nodiscard]] bool IsCancelled(const AssetOptions& options) noexcept;
[[nodiscard]] bool Concatenate(String& outText, std::initializer_list<std::string_view> parts) noexcept;
[[nodiscard]] std::string_view GetView(const Array<uint8>& bytes) noexcept;
[[nodiscard]] std::span<const uint8> GetSpan(const Array<uint8>& bytes) noexcept;
[[nodiscard]] bool AreBytesEqual(std::span<const uint8> left, std::span<const uint8> right) noexcept;
void FormatHexDigest(const Digest& digest, HexDigest& outHex) noexcept;
void ComputeHexDigest(std::span<const uint8> data, HexDigest& outHex) noexcept;
[[nodiscard]] bool
ParseDocument(std::span<const uint8> data, AssetErrorCode code, Document& outDocument, Failure& inoutFailure) noexcept;
/// canonical(value); allow_nan=False rejects nonfinite floats.
[[nodiscard]] bool
WriteCanonical(const JsonTree& tree, JsonIndex node, Array<uint8>& outBytes, Failure& inoutFailure) noexcept;
/// re.fullmatch(kind + "/<uuid>", value).
[[nodiscard]] bool IsResourceIdText(std::string_view value, std::string_view kind) noexcept;
[[nodiscard]] bool IsNumberEqual(const JsonTree& tree, JsonIndex node, int64 expected) noexcept;
[[nodiscard]] bool ResolveNative(std::string_view path, String& outPath, Failure& inoutFailure) noexcept;
/// Path(relative).is_absolute() or ".." in Path(relative).parts.
[[nodiscard]] bool IsEscapingPath(std::string_view relative) noexcept;
/// Path.is_relative_to(base) for resolved paths.
[[nodiscard]] bool IsBelow(std::string_view path, std::string_view base) noexcept;
/// inside(root, relative): a resolved path that must stay below the resolved root.
[[nodiscard]] bool
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
ResolveInside(std::string_view root, std::string_view relative, String& outPath, Failure& inoutFailure) noexcept;
[[nodiscard]] std::string_view GetParent(std::string_view path) noexcept;
/// read(path, maximum): failures are AssetCorrupt.
[[nodiscard]] bool
ReadBytes(std::string_view path, usize maximum, Array<uint8>& outData, Failure& inoutFailure) noexcept;
/// document(path): read at most maximumBytes and json.loads it with duplicate keys rejected.
[[nodiscard]] bool
LoadDocument(std::string_view path, usize maximumBytes, Document& outDocument, Failure& inoutFailure) noexcept;
/// atomic(path, data, immutable, cancelled).
[[nodiscard]] bool PublishBytes(std::string_view path,
                                std::span<const uint8> data,
                                PublishMode mode,
                                const Cancellation* cancelOrNull,
                                Failure& inoutFailure,
                                EditorSceneReceipt* outReceiptOrNull = nullptr) noexcept;
/// catalog(root).
[[nodiscard]] bool ReadCatalogDocument(std::string_view root, Document& outCatalog, Failure& inoutFailure) noexcept;
/// _artifact_key(kind, content, dependencies, dependency_keys, build).
[[nodiscard]] bool ComputeArtifactKey(std::string_view kind,
                                      std::string_view contentHash,
                                      const JsonTree& source,
                                      JsonIndex dependencies,
                                      JsonIndex dependencyKeys,
                                      JsonIndex build,
                                      HexDigest& outKey,
                                      Failure& inoutFailure) noexcept;
/// Whether a node names an artifact kind the catalog stores.
[[nodiscard]] bool IsArtifactKind(const JsonTree& tree, JsonIndex node) noexcept;

/// The innermost project lock this thread holds (the reference's ContextVar).
struct LockContext final
{
    char Identity[MAX_LOCK_IDENTITY_BYTES]{};
    usize Size = 0;
    bool IsActive = false;
    bool IsExclusive = false;
};

/// _lock(root, exclusive) as a scope: enters a non-blocking project lock, or joins the one this thread already holds.
class LockScope final
{
public:
    LockScope() noexcept = default;
    ~LockScope() noexcept;
    LockScope(const LockScope&) = delete;
    LockScope& operator=(const LockScope&) = delete;

    [[nodiscard]] bool Enter(std::string_view root, LockMode mode, Failure& inoutFailure) noexcept;

private:
    FileLock mLock;
    LockContext mPrevious;
    bool mIsContextSet = false;
};

/// The visit() recursion of closure(root, level, current): verifies each record's identity, bytes, digest, artifact key
/// and exact dependency bindings, then collects the closure in resource ID order. Borrows every constructor argument.
class ClosureBuilder final
{
public:
    ClosureBuilder(std::string_view root, const JsonTree& catalog, JsonIndex resources, Failure& inoutFailure) noexcept
        : mRoot(root), mCatalog(catalog), mResources(resources), mFailure(inoutFailure)
    {
    }

    [[nodiscard]] bool Visit(std::string_view identity, usize depth) noexcept;

    /// dict(sorted(selected.items())) after the encoded dependency closure byte check.
    [[nodiscard]] bool Finish(Document& outClosure) noexcept;

private:
    [[nodiscard]] JsonIndex findSelected(std::string_view identity) const noexcept;

    /// isinstance(dependency_keys, dict) and set(dependency_keys) == set(dependencies).
    [[nodiscard]] bool areBindingsExact(JsonIndex dependencies, JsonIndex dependencyKeys) const noexcept;

    std::string_view mRoot;
    const JsonTree& mCatalog;
    JsonIndex mResources;
    Failure& mFailure;
    Array<std::string_view> mVisiting;
    Array<std::string_view> mSelectedIds;
    Array<JsonIndex> mSelectedRecords;
    JsonTree mSelected;
    uint64 mEncodedBytes = 0;
};
} // namespace ludus::content::scene_cook::detail
