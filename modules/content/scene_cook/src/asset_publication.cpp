#include <ludus/content/scene_cook/asset_publication.h>

#include "asset_store.h"

#include <ludus/foundation/containers/borrowed_view.hpp>

#include <utility>

namespace ludus::content::scene_cook
{
namespace
{
using namespace detail;
using foundation::BorrowedView;

constexpr std::string_view RESOURCES_KEY = "resources";
constexpr std::string_view STAGE_PREFIX = ".ludus-publication-";
constexpr std::string_view STAGED_DIRECTORY = "/next";
constexpr std::string_view PREVIOUS_DIRECTORY = "/previous";
constexpr uint32 HEX_DIGIT_BITS = 4;
constexpr uint8 HEX_LETTER_VALUE = 10;

[[nodiscard]] bool TryParseHexDigest(std::string_view text, Digest& outDigest) noexcept
{
    if (text.size() != HEX_DIGEST_BYTES)
    {
        return false;
    }
    Digest digest;
    for (usize i = 0; i < text.size(); ++i)
    {
        const char character = text[i];
        uint8 value = 0;
        if (character >= '0' && character <= '9')
        {
            value = static_cast<uint8>(character - '0');
        }
        else if (character >= 'a' && character <= 'f')
        {
            value = static_cast<uint8>(character - 'a' + HEX_LETTER_VALUE);
        }
        else
        {
            return false;
        }
        uint8& byte = digest.Data[i / 2];
        byte = static_cast<uint8>((byte << HEX_DIGIT_BITS) | value);
    }
    outDigest = digest;
    return true;
}

[[nodiscard]] bool ReadRecord(const JsonTree& tree,
                              std::string_view identity,
                              JsonIndex record,
                              AssetClosureRecord& outRecord,
                              Failure& inoutFailure) noexcept
{
    AssetClosureRecord result;
    PythonNumber bytes;
    if (result.Resource.Set(identity) == false ||
        TryParseHexDigest(tree.GetText(tree.GetMember(record, "key")), result.Key) == false ||
        TryParseHexDigest(tree.GetText(tree.GetMember(record, "sha256")), result.ContentDigest) == false ||
        GetPythonNumber(tree, tree.GetMember(record, "bytes"), bytes) == false)
    {
        return inoutFailure.Fail(AssetErrorCode::AssetCorrupt, {"Invalid catalog record of ", identity});
    }
    result.ByteCount = static_cast<uint64>(bytes.ToFloat());
    outRecord = result;
    return true;
}

/// The verified closure of a set of resources as a JSON document of catalog records.
[[nodiscard]] bool ReadClosureDocument(std::string_view root,
                                       BorrowedView<const ResourceId> resources,
                                       Document& outClosure,
                                       Failure& inoutFailure) noexcept
{
    LockScope lock;
    Document catalog;
    if (lock.Enter(root, LockMode::Shared, inoutFailure) == false ||
        ReadCatalogDocument(root, catalog, inoutFailure) == false)
    {
        return false;
    }
    ClosureBuilder builder(root, catalog.Tree, catalog.Tree.GetMember(catalog.Root, RESOURCES_KEY), inoutFailure);
    for (const ResourceId& resource : resources)
    {
        if (builder.Visit(resource.View(), 0) == false)
        {
            return false;
        }
    }
    return builder.Finish(outClosure);
}

/// A change checked against the project: the merged catalog and the previous contents a rollback restores.
struct PreparedPublication final
{
    /// Verified records of every source, in source order.
    Array<Document> Closures;
    Document Catalog;
    bool HasCatalogChanged = false;
    bool HasPreviousCatalog = false;
    Array<uint8> PreviousCatalog;
    Array<uint8> NextCatalog;
    /// Previous contents by document; empty for a document that was absent.
    Array<Array<uint8>> PreviousDocuments;
};

class Publisher final
{
public:
    Publisher(std::string_view root, const AssetPublication& publication, Failure& inoutFailure) noexcept
        : mRoot(root), mPublication(publication), mFailure(inoutFailure)
    {
    }

    /// Check the whole change against the project under the caller's lock. Writes nothing.
    [[nodiscard]] bool Prepare() noexcept
    {
        return isArgumentValid() == true && checkDirectory() == true && prepareDocuments() == true &&
               prepareCatalog() == true;
    }

    /// Write a prepared change, restoring the project when a step fails.
    [[nodiscard]] bool Commit(const Cancellation* cancelOrNull) noexcept
    {
        String stage;
        if (storeArtifacts(cancelOrNull) == false || stageDirectory(cancelOrNull, stage) == false)
        {
            removeStage(stage);
            return false;
        }
        usize replacedCount = 0;
        bool isCatalogReplaced = false;
        bool isOk = replaceDocuments(replacedCount) == true && replaceCatalog(isCatalogReplaced) == true &&
                    swapDirectory(stage) == true;
        if (isOk == false && restore(replacedCount, isCatalogReplaced) == false)
        {
            (void)mFailure.Replace(AssetErrorCode::RecoveryRequired,
                                   {"The change failed and a project document could not be restored. ",
                                    "Restore assets/catalog.json and content/ from version control."});
        }
        removeStage(stage);
        return isOk;
    }

private:
    [[nodiscard]] bool isArgumentValid() noexcept
    {
        const std::string_view directory = mPublication.Directory;
        const bool isValid = mPublication.Sources.IsValid() == true && mPublication.Replaceable.IsValid() == true &&
                             mPublication.Documents.IsValid() == true && mPublication.Files.IsValid() == true &&
                             ValidPath(directory) == true && directory.find('/') == std::string_view::npos &&
                             mPublication.Files.GetSize() <= MAX_PUBLICATION_FILES;
        if (isValid == false)
        {
            return mFailure.FailInvalid("Invalid asset publication arguments");
        }
        for (const PublicationFile& file : mPublication.Files)
        {
            if (ValidPath(file.Path) == false || file.Bytes.IsValid() == false)
            {
                return mFailure.Fail(AssetErrorCode::InvalidScene, {"Invalid generated file path: ", file.Path});
            }
        }
        for (const PublicationDocument& document : mPublication.Documents)
        {
            if (ValidPath(document.Path) == false || document.Bytes.IsValid() == false ||
                (document.ShouldRemove == true && document.HasExpected == false))
            {
                return mFailure.Fail(AssetErrorCode::InvalidScene, {"Invalid document path: ", document.Path});
            }
        }
        return true;
    }

    [[nodiscard]] bool checkDirectory() noexcept
    {
        usize count = 0;
        if (ResolveInside(mRoot, mPublication.Directory, mDirectory, mFailure) == false)
        {
            return false;
        }
        const Status status = CountTreeFiles(mDirectory.GetView(), MAX_PUBLICATION_FILES, count);
        if (status != Status::Ok && status != Status::Limit)
        {
            return mFailure.FailStatus(status, "Reading", mPublication.Directory);
        }
        if (status == Status::Limit || count != mPublication.ExpectedFileCount)
        {
            return mFailure.Fail(
                AssetErrorCode::Conflict,
                {mPublication.Directory,
                 "/ holds files that Ludus did not generate, or lost some. Move your files out of it, ",
                 "then delete the directory and retry."});
        }
        return true;
    }

    [[nodiscard]] bool prepareDocuments() noexcept
    {
        for (const PublicationDocument& document : mPublication.Documents)
        {
            String path;
            Array<uint8> previous;
            if (ResolveInside(mRoot, document.Path, path, mFailure) == false)
            {
                return false;
            }
            const bool isPresent = DoesPathExist(path.GetView());
            if (isPresent == true && ReadBytes(path.GetView(), MAX_SOURCE_BYTES, previous, mFailure) == false)
            {
                return false;
            }
            const bool isExpected =
                isPresent == document.HasExpected &&
                (isPresent == false || (Hash(GetSpan(previous)) == document.ExpectedDigest) == true);
            if (isExpected == false)
            {
                return mFailure.Fail(AssetErrorCode::Conflict,
                                     {document.Path, " changed on disk. Save or revert it, then retry."});
            }
            if (mPrepared.PreviousDocuments.TryAdd(std::move(previous)) == false)
            {
                return mFailure.FailOutOfMemory();
            }
        }
        return true;
    }

    [[nodiscard]] bool prepareCatalog() noexcept
    {
        String path;
        if (ReadCatalogDocument(mRoot, mPrepared.Catalog, mFailure) == false ||
            ResolveInside(mRoot, CATALOG_PATH, path, mFailure) == false)
        {
            return false;
        }
        mPrepared.HasPreviousCatalog = DoesPathExist(path.GetView());
        if (mPrepared.HasPreviousCatalog == true &&
            ReadBytes(path.GetView(), MAX_CATALOG_BYTES, mPrepared.PreviousCatalog, mFailure) == false)
        {
            return false;
        }
        for (const AssetStoreSource& source : mPublication.Sources)
        {
            if (mergeSource(source) == false)
            {
                return false;
            }
        }
        if (mPrepared.HasCatalogChanged == false)
        {
            return true;
        }
        JsonTree& tree = mPrepared.Catalog.Tree;
        const JsonIndex resources = tree.GetMember(mPrepared.Catalog.Root, RESOURCES_KEY);
        if (tree.IsOk() == false)
        {
            return mFailure.FailOutOfMemory();
        }
        if (tree.GetCount(resources) > MAX_CATALOG_RESOURCES)
        {
            return mFailure.FailInvalid(
                "The project catalog would exceed 4096 resources. Remove unused imports or select fewer packs.");
        }
        if (areDependenciesCurrent(tree, resources) == false ||
            WriteCanonical(tree, mPrepared.Catalog.Root, mPrepared.NextCatalog, mFailure) == false)
        {
            return false;
        }
        return mPrepared.NextCatalog.GetSize() <= MAX_CATALOG_BYTES
                   ? true
                   : mFailure.FailInvalid("Project catalog exceeds 64 MiB (MAX_CATALOG_BYTES)");
    }

    [[nodiscard]] bool isReplaceable(std::string_view identity, const Digest& key) const noexcept
    {
        for (const AssetClosureRecord& record : mPublication.Replaceable)
        {
            if (record.Resource.View() == identity)
            {
                return record.Key == key;
            }
        }
        return false;
    }

    /// Verify a source's records and add them to the merged catalog.
    [[nodiscard]] bool mergeSource(const AssetStoreSource& source) noexcept
    {
        Array<ResourceId> identities;
        Document closure;
        if (source.Records.IsValid() == false)
        {
            return mFailure.FailInvalid("Invalid asset publication arguments");
        }
        for (const AssetClosureRecord& record : source.Records)
        {
            if (identities.TryAdd(record.Resource) == false)
            {
                return mFailure.FailOutOfMemory();
            }
        }
        if (ReadClosureDocument(source.Root, identities, closure, mFailure) == false)
        {
            return false;
        }
        if (closure.Tree.GetCount(closure.Root) != source.Records.GetSize())
        {
            return mFailure.Fail(AssetErrorCode::Conflict, {"The assets of ", source.Root, " changed. Retry."});
        }
        JsonTree& tree = mPrepared.Catalog.Tree;
        const JsonIndex resources = tree.GetMember(mPrepared.Catalog.Root, RESOURCES_KEY);
        for (const AssetClosureRecord& expected : source.Records)
        {
            const std::string_view identity = expected.Resource.View();
            const JsonIndex record = closure.Tree.GetMember(closure.Root, identity);
            AssetClosureRecord actual;
            if (ReadRecord(closure.Tree, identity, record, actual, mFailure) == false)
            {
                return false;
            }
            if ((actual.Key == expected.Key) == false)
            {
                return mFailure.Fail(AssetErrorCode::Conflict, {identity, " changed in ", source.Root, ". Retry."});
            }
            const JsonIndex existing = tree.GetMember(resources, identity);
            if (existing != NO_JSON_NODE)
            {
                AssetClosureRecord installed;
                if (ReadRecord(tree, identity, existing, installed, mFailure) == false)
                {
                    return false;
                }
                if (installed.Key == actual.Key)
                {
                    continue;
                }
                if (isReplaceable(identity, installed.Key) == false)
                {
                    return mFailure.Fail(AssetErrorCode::Conflict,
                                         {"The project already holds a different ",
                                          identity,
                                          ". Remove or re-import that project resource, or bind another asset."});
                }
            }
            tree.SetMember(resources, identity, tree.CopyFrom(closure.Tree, record));
            mPrepared.HasCatalogChanged = true;
        }
        return mPrepared.Closures.TryAdd(std::move(closure)) == true ? true : mFailure.FailOutOfMemory();
    }

    /// A replaced resource must not strand a project resource that was built against its previous revision.
    [[nodiscard]] bool areDependenciesCurrent(const JsonTree& tree, JsonIndex resources) noexcept
    {
        if (mPublication.Replaceable.IsEmpty() == true)
        {
            return true;
        }
        for (usize i = 0; i < tree.GetCount(resources); ++i)
        {
            const JsonIndex keys = tree.GetMember(tree.GetValue(resources, i), "dependency_keys");
            if (keys == NO_JSON_NODE || tree.GetKind(keys) != JsonKind::Object)
            {
                return mFailure.FailInvalid("Invalid artifact record");
            }
            for (usize j = 0; j < tree.GetCount(keys); ++j)
            {
                const JsonIndex child = tree.GetMember(resources, tree.GetKey(keys, j));
                if (child == NO_JSON_NODE ||
                    AreJsonEqual(tree, tree.GetMember(child, "key"), tree, tree.GetValue(keys, j)) == true)
                {
                    continue;
                }
                return mFailure.Fail(AssetErrorCode::Conflict,
                                     {"The project's ",
                                      tree.GetKey(resources, i),
                                      " uses the installed revision of ",
                                      tree.GetKey(keys, j),
                                      ". Re-import it with its own copy before updating."});
            }
        }
        return true;
    }

    [[nodiscard]] bool storeArtifacts(const Cancellation* cancelOrNull) noexcept
    {
        for (usize i = 0; i < mPrepared.Closures.GetSize(); ++i)
        {
            const Document& closure = mPrepared.Closures[i];
            for (usize j = 0; j < closure.Tree.GetCount(closure.Root); ++j)
            {
                if (storeArtifact(mPublication.Sources[i].Root, closure, j, cancelOrNull) == false)
                {
                    return false;
                }
            }
        }
        return true;
    }

    [[nodiscard]] bool storeArtifact(std::string_view sourceRoot,
                                     const Document& closure,
                                     usize index,
                                     const Cancellation* cancelOrNull) noexcept
    {
        const JsonIndex record = closure.Tree.GetValue(closure.Root, index);
        const std::string_view relative = closure.Tree.GetText(closure.Tree.GetMember(record, "path"));
        String canonical;
        if (Concatenate(canonical,
                        {OBJECTS_PATH, closure.Tree.GetText(closure.Tree.GetMember(record, "key")), ".bin"}) == false)
        {
            return mFailure.FailOutOfMemory();
        }
        if (relative != canonical.GetView())
        {
            return mFailure.Fail(AssetErrorCode::AssetCorrupt, {"Unexpected artifact path ", relative});
        }
        String from;
        String to;
        Array<uint8> data;
        if (ResolveInside(sourceRoot, relative, from, mFailure) == false ||
            ResolveInside(mRoot, relative, to, mFailure) == false ||
            ReadBytes(from.GetView(), MAX_ASSET_BYTES, data, mFailure) == false ||
            isDigestCurrent(closure.Tree, record, data) == false)
        {
            return false;
        }
        if (DoesPathExist(to.GetView()) == true)
        {
            Array<uint8> existing;
            return ReadBytes(to.GetView(), MAX_ASSET_BYTES, existing, mFailure) == true &&
                   isDigestCurrent(closure.Tree, record, existing) == true;
        }
        return PublishBytes(to.GetView(), GetSpan(data), PublishMode::Immutable, cancelOrNull, mFailure);
    }

    [[nodiscard]] bool isDigestCurrent(const JsonTree& tree, JsonIndex record, const Array<uint8>& data) noexcept
    {
        HexDigest digest;
        ComputeHexDigest(GetSpan(data), digest);
        return tree.IsString(tree.GetMember(record, "sha256"), digest.View()) == true
                   ? true
                   : mFailure.Fail(AssetErrorCode::AssetCorrupt,
                                   {"Damaged artifact ",
                                    tree.GetText(tree.GetMember(record, "path")),
                                    ". Restore it from version control or reinstall its source."});
    }

    [[nodiscard]] bool stageDirectory(const Cancellation* cancelOrNull, String& outStage) noexcept
    {
        String root;
        if (ResolveNative(mRoot, root, mFailure) == false)
        {
            return false;
        }
        const Status status = MakeTemporaryDirectory(root.GetView(), STAGE_PREFIX, outStage);
        if (status != Status::Ok)
        {
            return mFailure.FailStatus(status, "Staging", mPublication.Directory);
        }
        String path;
        for (const PublicationFile& file : mPublication.Files)
        {
            if (Concatenate(path, {outStage.GetView(), STAGED_DIRECTORY, "/", file.Path}) == false)
            {
                return mFailure.FailOutOfMemory();
            }
            if (PublishBytes(path.GetView(),
                             std::span<const uint8>(file.Bytes.GetDataOrNull(), file.Bytes.GetSize()),
                             PublishMode::Immutable,
                             cancelOrNull,
                             mFailure) == false)
            {
                return false;
            }
        }
        return true;
    }

    [[nodiscard]] bool replaceDocuments(usize& outReplacedCount) noexcept
    {
        for (const PublicationDocument& document : mPublication.Documents)
        {
            String path;
            if (ResolveInside(mRoot, document.Path, path, mFailure) == false)
            {
                return false;
            }
            if (document.ShouldRemove == true)
            {
                const Status status = RemoveFile(path.GetView());
                if (status != Status::Ok)
                {
                    return mFailure.FailStatus(status, "Removing", document.Path);
                }
            }
            else if (PublishBytes(path.GetView(),
                                  std::span<const uint8>(document.Bytes.GetDataOrNull(), document.Bytes.GetSize()),
                                  PublishMode::Replace,
                                  nullptr,
                                  mFailure) == false)
            {
                return false;
            }
            ++outReplacedCount;
        }
        return true;
    }

    [[nodiscard]] bool replaceCatalog(bool& outIsReplaced) noexcept
    {
        if (mPrepared.HasCatalogChanged == false)
        {
            return true;
        }
        String path;
        outIsReplaced =
            ResolveInside(mRoot, CATALOG_PATH, path, mFailure) == true &&
            PublishBytes(path.GetView(), GetSpan(mPrepared.NextCatalog), PublishMode::Replace, nullptr, mFailure) ==
                true;
        return outIsReplaced;
    }

    /// Move the previous generated directory aside and the staged one into place.
    [[nodiscard]] bool swapDirectory(const String& stage) noexcept
    {
        String next;
        String previous;
        if (Concatenate(next, {stage.GetView(), STAGED_DIRECTORY}) == false ||
            Concatenate(previous, {stage.GetView(), PREVIOUS_DIRECTORY}) == false)
        {
            return mFailure.FailOutOfMemory();
        }
        const bool hasPrevious = DoesPathExist(mDirectory.GetView());
        if (hasPrevious == true && RenamePath(mDirectory.GetView(), previous.GetView()) != Status::Ok)
        {
            return mFailure.FailStatus(Status::IoError, "Replacing", mPublication.Directory);
        }
        if (mPublication.Files.IsEmpty() == true || RenamePath(next.GetView(), mDirectory.GetView()) == Status::Ok)
        {
            return true;
        }
        if (hasPrevious == true && RenamePath(previous.GetView(), mDirectory.GetView()) != Status::Ok)
        {
            // The stage keeps the only copy of the previous directory.
            mShouldKeepStage = true;
            return mFailure.Fail(AssetErrorCode::RecoveryRequired,
                                 {"Move ", previous.GetView(), " back to ", mPublication.Directory, " and retry."});
        }
        return mFailure.FailStatus(Status::IoError, "Replacing", mPublication.Directory);
    }

    [[nodiscard]] bool restoreFile(std::string_view relative, bool wasPresent, const Array<uint8>& previous) noexcept
    {
        String path;
        if (ResolveInside(mRoot, relative, path, mFailure) == false)
        {
            return false;
        }
        return wasPresent == true
                   ? PublishFile(path.GetView(), GetSpan(previous), PublishMode::Replace, nullptr) == PublishResult::Ok
                   : RemoveFile(path.GetView()) == Status::Ok;
    }

    [[nodiscard]] bool restore(usize replacedCount, bool isCatalogReplaced) noexcept
    {
        bool isRestored = isCatalogReplaced == false ||
                          restoreFile(CATALOG_PATH, mPrepared.HasPreviousCatalog, mPrepared.PreviousCatalog) == true;
        for (usize i = 0; i < replacedCount; ++i)
        {
            const PublicationDocument& document = mPublication.Documents[i];
            isRestored = restoreFile(document.Path, document.HasExpected, mPrepared.PreviousDocuments[i]) == true &&
                         isRestored == true;
        }
        return isRestored;
    }

    void removeStage(const String& stage) const noexcept
    {
        if (stage.IsEmpty() == false && mShouldKeepStage == false)
        {
            (void)RemoveTree(stage.GetView());
        }
    }

    std::string_view mRoot;
    const AssetPublication& mPublication;
    Failure& mFailure;
    PreparedPublication mPrepared;
    String mDirectory;
    bool mShouldKeepStage = false;
};
} // namespace

bool ReadAssetClosure(std::string_view root,
                      BorrowedView<const ResourceId> resources,
                      Array<AssetClosureRecord>& outRecords,
                      AssetError& outError) noexcept
{
    Failure failure(outError);
    if (resources.IsValid() == false)
    {
        return failure.FailInvalid("Invalid resource list");
    }
    Document closure;
    if (ReadClosureDocument(root, resources, closure, failure) == false)
    {
        return false;
    }
    Array<AssetClosureRecord> records;
    for (usize i = 0; i < closure.Tree.GetCount(closure.Root); ++i)
    {
        AssetClosureRecord record;
        if (ReadRecord(closure.Tree,
                       closure.Tree.GetKey(closure.Root, i),
                       closure.Tree.GetValue(closure.Root, i),
                       record,
                       failure) == false)
        {
            return false;
        }
        if (records.TryAdd(record) == false)
        {
            return failure.FailOutOfMemory();
        }
    }
    outRecords.Swap(records);
    return true;
}

bool CheckAssetPublication(std::string_view root, const AssetPublication& publication, AssetError& outError) noexcept
{
    Failure failure(outError);
    LockScope reader;
    Publisher publisher(root, publication, failure);
    return reader.Enter(root, LockMode::Shared, failure) == true && publisher.Prepare() == true;
}

bool PublishAssets(std::string_view root,
                   const AssetPublication& publication,
                   const AssetOptions& options,
                   AssetError& outError) noexcept
{
    Failure failure(outError);
    LockScope writer;
    Publisher publisher(root, publication, failure);
    if (writer.Enter(root, LockMode::Exclusive, failure) == false || publisher.Prepare() == false)
    {
        return false;
    }
    if (IsCancelled(options) == true)
    {
        return failure.Fail(AssetErrorCode::InstallCancelled, "Publication cancelled before commit");
    }
    return publisher.Commit(options.CancelOrNull);
}
} // namespace ludus::content::scene_cook
