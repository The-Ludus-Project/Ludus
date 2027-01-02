#include "scene_import_cache.h"

#include "native_files.h"
#include "scene_import_digests.h"

#include <ludus/content/scene_cook/limits.h>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/strings/static_string.hpp>

#include <cstring>
#include <ludus/foundation/containers/sort.hpp>

namespace ludus::content::scene_cook
{
std::string_view GetSceneImportCacheOutcomeName(SceneImportCacheOutcome outcome) noexcept
{
    switch (outcome)
    {
        case SceneImportCacheOutcome::Disabled:
            return "disabled";
        case SceneImportCacheOutcome::Hit:
            return "hit";
        case SceneImportCacheOutcome::Miss:
            return "miss";
        case SceneImportCacheOutcome::CorruptReplaced:
            return "corrupt_replaced";
        case SceneImportCacheOutcome::SkippedOverBudget:
            return "skipped_over_budget";
        case SceneImportCacheOutcome::SkippedStorageFailure:
            return "skipped_storage_failure";
    }
    return "disabled";
}
} // namespace ludus::content::scene_cook

namespace ludus::content::scene_cook::detail
{
namespace
{
constexpr std::string_view CACHE_LOCK_FILE = ".cache.lock";
constexpr std::string_view CACHE_CLOCK_FILE = "lru_clock.json";
constexpr std::string_view ORIGINS_DIRECTORY = "origins";
constexpr std::string_view ENTRIES_DIRECTORY = "entries";
constexpr std::string_view META_FILE_NAME = "meta.json";
constexpr std::string_view BUNDLE_FILE_NAME = "bundle.bin";
constexpr std::string_view MANIFEST_FILE_NAME = "manifest.json";
constexpr std::string_view LICENSE_FILE_NAME = "license.bin";
constexpr std::string_view REPORT_FILE_NAME = "report.json";
constexpr std::string_view OBJECTS_FILE_NAME = "objects.json";
constexpr std::string_view PRIMARY_LICENSE_FILE = "LICENSE.txt";
constexpr std::string_view SECONDARY_LICENSE_FILE = "LICENSE.md";
constexpr usize LISTED_ITEM_SLACK_FACTOR = 4;
constexpr usize MAX_LISTED_CACHE_ITEMS = DEFAULT_IMPORT_CACHE_MAX_ENTRIES * LISTED_ITEM_SLACK_FACTOR;
constexpr usize MAX_LISTED_ORIGIN_ITEMS = DEFAULT_IMPORT_CACHE_MAX_ORIGINS * LISTED_ITEM_SLACK_FACTOR;

struct CacheEntrySummary final
{
    HexDigest Key;
    uint64 TotalBytes = 0;
    uint64 LastUsed = 0;
};

[[nodiscard]] bool IsLowerHexDigest(std::string_view text) noexcept
{
    if (text.size() != HEX_DIGEST_BYTES)
    {
        return false;
    }
    for (const char item : text)
    {
        const bool isDigit = item >= '0' && item <= '9';
        const bool isLowerLetter = item >= 'a' && item <= 'f';
        if (isDigit == false && isLowerLetter == false)
        {
            return false;
        }
    }
    return true;
}

[[nodiscard]] uint64 GetEffectiveBudget(const AssetOptions& options) noexcept
{
    return options.DerivedDataCacheMaxBytes > 0 ? options.DerivedDataCacheMaxBytes : DEFAULT_IMPORT_CACHE_MAX_BYTES;
}

[[nodiscard]] std::string_view GetImporterCodeDigest(const AssetOptions& options) noexcept
{
    return options.ImporterCodeDigestOverride.empty() == false ? options.ImporterCodeDigestOverride
                                                               : IMPORTER_CODE_SHA256;
}

[[nodiscard]] std::string_view GetPublisherCodeDigest(const AssetOptions& options) noexcept
{
    return options.PublisherCodeDigestOverride.empty() == false ? options.PublisherCodeDigestOverride
                                                                : PUBLISHER_CODE_SHA256;
}

[[nodiscard]] bool
ResolveCacheRoot(const SceneImportCacheRequest& request, String& outRoot, Failure& inoutFailure) noexcept
{
    if (request.OptionsOrNull == nullptr)
    {
        return false;
    }
    if (request.OptionsOrNull->DerivedDataCacheDirectory.empty() == false)
    {
        return ResolveNative(request.OptionsOrNull->DerivedDataCacheDirectory, outRoot, inoutFailure);
    }
    String joined;
    if (Concatenate(joined, {request.ProjectRoot, "/", DEFAULT_IMPORT_CACHE_RELATIVE_PATH}) == false)
    {
        return inoutFailure.FailOutOfMemory();
    }
    return ResolveNative(joined.GetView(), outRoot, inoutFailure);
}

template <typename ElementType>
[[nodiscard]] foundation::BorrowedView<const ElementType> MakeBorrowedView(const Array<ElementType>& values) noexcept
{
    return {values.GetData(), values.GetSize()};
}

[[nodiscard]] bool CopySortedUniqueStrings(foundation::BorrowedView<const std::string_view> input,
                                           Array<std::string_view>& outSorted,
                                           Failure& inoutFailure) noexcept
{
    outSorted.Clear();
    if (input.IsValid() == false)
    {
        return inoutFailure.FailInvalid("Invalid string view extent");
    }
    if (input.IsEmpty() == true)
    {
        return true;
    }
    if (outSorted.TryEnsureCapacity(input.GetSize()) == false)
    {
        return inoutFailure.FailOutOfMemory();
    }
    for (const std::string_view value : input)
    {
        if (outSorted.TryAdd(value) == false)
        {
            return inoutFailure.FailOutOfMemory();
        }
    }
    foundation::Sort(outSorted.GetData(),
                     outSorted.GetSize(),
                     [](std::string_view left, std::string_view right) noexcept { return left < right; });
    usize writeIndex = 0;
    for (usize readIndex = 0; readIndex < outSorted.GetSize(); ++readIndex)
    {
        if (writeIndex == 0 || outSorted[readIndex] != outSorted[writeIndex - 1])
        {
            outSorted[writeIndex++] = outSorted[readIndex];
        }
    }
    return outSorted.TryResize(writeIndex) == true ? true : inoutFailure.FailOutOfMemory();
}

[[nodiscard]] bool AddCanonicalOptions(JsonTree& inoutTree,
                                       const SceneImportCacheRequest& request,
                                       JsonIndex& outNode,
                                       Failure& inoutFailure) noexcept
{
    const AssetOptions& options = *request.OptionsOrNull;
    Array<std::string_view> sortedKeys;
    if (CopySortedUniqueStrings(request.SeparateNodeKeys, sortedKeys, inoutFailure) == false)
    {
        return false;
    }
    const JsonIndex node = inoutTree.AddObject();
    inoutTree.SetMember(node, "environment_file", inoutTree.AddString(options.EnvironmentFile));
    inoutTree.SetMember(node, "has_custom_cooker", inoutTree.AddBoolean(options.CookOrNull != nullptr));
    const JsonIndex keysNode = inoutTree.AddArray();
    for (const std::string_view key : sortedKeys)
    {
        inoutTree.Append(keysNode, inoutTree.AddString(key));
    }
    inoutTree.SetMember(node, "separate_node_keys", keysNode);
    inoutTree.SetMember(node, "should_defer_apertures", inoutTree.AddBoolean(options.ShouldDeferApertures));
    inoutTree.SetMember(node, "should_separate_sun", inoutTree.AddBoolean(options.ShouldSeparateSun));
    inoutTree.SetMember(node,
                        "should_preserve_reference_materials",
                        inoutTree.AddBoolean(options.ShouldPreserveReferenceMaterials));
    if (inoutTree.IsOk() == false)
    {
        return inoutFailure.FailOutOfMemory();
    }
    outNode = node;
    return true;
}

[[nodiscard]] bool ComputeOriginKey(const SceneImportCacheRequest& request,
                                    HexDigest& outKey,
                                    Array<uint8>& outCanonicalOptions,
                                    Failure& inoutFailure) noexcept
{
    const AssetOptions& options = *request.OptionsOrNull;
    JsonTree tree;
    JsonIndex optionsNode = NO_JSON_NODE;
    if (AddCanonicalOptions(tree, request, optionsNode, inoutFailure) == false)
    {
        return false;
    }
    if (WriteCanonical(tree, optionsNode, outCanonicalOptions, inoutFailure) == false)
    {
        return false;
    }
    const JsonIndex root = tree.AddObject();
    tree.SetMember(root, "options", optionsNode);
    tree.SetMember(root, "origin", tree.AddString(request.SourceOrigin));
    tree.SetMember(root, "schema", tree.AddInteger(IMPORT_CACHE_SCHEMA_VERSION));
    tree.SetMember(root, "source_entry", tree.AddString(options.SourceEntry));
    Array<uint8> canonicalBytes;
    if (WriteCanonical(tree, root, canonicalBytes, inoutFailure) == false)
    {
        return false;
    }
    ComputeHexDigest(GetSpan(canonicalBytes), outKey);
    return true;
}

struct EntryKeyContext final
{
    std::string_view SourceEntry;
    std::string_view TargetProfile;
    std::string_view ImporterDigest;
    std::string_view PublisherDigest;
};

[[nodiscard]] bool ComputeEntryKeyFromNodes(const EntryKeyContext& context,
                                            const JsonTree& sourceTree,
                                            JsonIndex optionsNode,
                                            JsonIndex inputsNode,
                                            JsonIndex absentOptionalNode,
                                            HexDigest& outKey,
                                            Failure& inoutFailure) noexcept
{
    JsonTree tree;
    const JsonIndex root = tree.AddObject();
    tree.SetMember(root, "absent_optional_inputs", tree.CopyFrom(sourceTree, absentOptionalNode));
    tree.SetMember(root, "importer_code_sha256", tree.AddString(context.ImporterDigest));
    tree.SetMember(root, "inputs", tree.CopyFrom(sourceTree, inputsNode));
    tree.SetMember(root, "options", tree.CopyFrom(sourceTree, optionsNode));
    tree.SetMember(root, "output_schema", tree.AddInteger(IMPORT_CACHE_OUTPUT_SCHEMA));
    tree.SetMember(root, "publisher_code_sha256", tree.AddString(context.PublisherDigest));
    tree.SetMember(root, "schema", tree.AddInteger(IMPORT_CACHE_SCHEMA_VERSION));
    tree.SetMember(root, "source_entry", tree.AddString(context.SourceEntry));
    tree.SetMember(root, "target_profile", tree.AddString(context.TargetProfile));
    Array<uint8> canonicalBytes;
    if (WriteCanonical(tree, root, canonicalBytes, inoutFailure) == false)
    {
        return false;
    }
    ComputeHexDigest(GetSpan(canonicalBytes), outKey);
    return true;
}

[[nodiscard]] bool IsAbsentOnDisk(std::string_view sourceDirectory, std::string_view relativePath) noexcept
{
    if (IsEscapingPath(relativePath) == true)
    {
        return false;
    }
    String joined;
    return Concatenate(joined, {sourceDirectory, "/", relativePath}) == true &&
           DoesPathExist(joined.GetView()) == false;
}

[[nodiscard]] bool CollectAbsentOptionalInputs(std::string_view sourceDirectory,
                                               const JsonTree& manifestTree,
                                               JsonIndex inputsNode,
                                               foundation::BorrowedView<const String> missingInputs,
                                               JsonTree& inoutTargetTree,
                                               JsonIndex& outArrayNode,
                                               Failure& inoutFailure) noexcept
{
    if (missingInputs.IsValid() == false)
    {
        return inoutFailure.FailInvalid("Invalid missing-input extent");
    }
    Array<std::string_view> candidates;
    const bool hasPrimaryLicense = manifestTree.GetMember(inputsNode, PRIMARY_LICENSE_FILE) != NO_JSON_NODE;
    const bool hasSecondaryLicense = manifestTree.GetMember(inputsNode, SECONDARY_LICENSE_FILE) != NO_JSON_NODE;
    // Both routes prefer LICENSE.txt over LICENSE.md: when LICENSE.txt is selected, an unselected LICENSE.md
    // must not invalidate cache hits. When LICENSE.md is selected, adding LICENSE.txt overrides it and must miss.
    if (hasPrimaryLicense == false && IsAbsentOnDisk(sourceDirectory, PRIMARY_LICENSE_FILE) == true)
    {
        if (candidates.TryAdd(PRIMARY_LICENSE_FILE) == false)
        {
            return inoutFailure.FailOutOfMemory();
        }
    }
    if (hasPrimaryLicense == false && hasSecondaryLicense == false &&
        IsAbsentOnDisk(sourceDirectory, SECONDARY_LICENSE_FILE) == true)
    {
        if (candidates.TryAdd(SECONDARY_LICENSE_FILE) == false)
        {
            return inoutFailure.FailOutOfMemory();
        }
    }
    for (const String& missing : missingInputs)
    {
        const std::string_view relative = missing.GetView();
        if (relative.empty() == true || IsEscapingPath(relative) == true ||
            manifestTree.GetMember(inputsNode, relative) != NO_JSON_NODE)
        {
            continue;
        }
        if (candidates.TryAdd(relative) == false)
        {
            return inoutFailure.FailOutOfMemory();
        }
    }
    Array<std::string_view> sorted;
    if (CopySortedUniqueStrings(MakeBorrowedView(candidates), sorted, inoutFailure) == false)
    {
        return false;
    }
    const JsonIndex absent = inoutTargetTree.AddArray();
    for (const std::string_view item : sorted)
    {
        inoutTargetTree.Append(absent, inoutTargetTree.AddString(item));
    }
    if (inoutTargetTree.IsOk() == false)
    {
        return inoutFailure.FailOutOfMemory();
    }
    outArrayNode = absent;
    return true;
}

[[nodiscard]] bool
AreAbsentOptionalInputsMissing(std::string_view sourceDirectory, const JsonTree& tree, JsonIndex absentNode) noexcept
{
    if (absentNode == NO_JSON_NODE || tree.GetKind(absentNode) != JsonKind::Array)
    {
        return false;
    }
    for (usize i = 0; i < tree.GetCount(absentNode); ++i)
    {
        const JsonIndex item = tree.GetItem(absentNode, i);
        if (tree.GetKind(item) != JsonKind::String)
        {
            return false;
        }
        const std::string_view name = tree.GetText(item);
        if (IsEscapingPath(name) == true)
        {
            return false;
        }
        String joined;
        if (Concatenate(joined, {sourceDirectory, "/", name}) == false)
        {
            return false;
        }
        if (DoesPathExist(joined.GetView()) == true)
        {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool AreCanonicalJsonEqual(const JsonTree& tree,
                                         JsonIndex node,
                                         foundation::BorrowedView<const uint8> expectedCanonical,
                                         Failure& inoutFailure) noexcept
{
    if (expectedCanonical.IsValid() == false)
    {
        return false;
    }
    Array<uint8> actual;
    if (WriteCanonical(tree, node, actual, inoutFailure) == false)
    {
        return false;
    }
    return AreBytesEqual(GetSpan(actual), {expectedCanonical.GetDataOrNull(), expectedCanonical.GetSize()});
}

[[nodiscard]] bool
GetUnsignedMember(const JsonTree& tree, JsonIndex object, std::string_view name, uint64& outValue) noexcept
{
    const JsonIndex node = tree.GetMember(object, name);
    PythonNumber value;
    if (node == NO_JSON_NODE || tree.GetKind(node) != JsonKind::Integer || GetPythonNumber(tree, node, value) == false)
    {
        return false;
    }
    if (value.IsFloat == true || value.Integer.IsNegative() == true || value.Integer.GetHighWord() != 0)
    {
        return false;
    }
    outValue = value.Integer.GetLowWord();
    return true;
}

[[nodiscard]] bool
SerializeObjects(const Array<ImportedObject>& objects, Array<uint8>& outBytes, Failure& inoutFailure) noexcept
{
    JsonTree tree;
    const JsonIndex array = tree.AddArray();
    for (const ImportedObject& object : objects)
    {
        const JsonIndex item = tree.AddObject();
        tree.SetMember(item, "components", tree.AddInteger(static_cast<int64>(object.Components)));
        tree.SetMember(item, "emitter_identity", tree.AddInteger(static_cast<int64>(object.EmitterIdentity)));
        tree.SetMember(item, "key", tree.AddString(object.Key.GetView()));
        tree.SetMember(item, "material_identity", tree.AddInteger(static_cast<int64>(object.MaterialIdentity)));
        tree.SetMember(item, "material_key", tree.AddString(object.MaterialKey.GetView()));
        tree.SetMember(item, "material_name", tree.AddString(object.MaterialName.GetView()));
        tree.SetMember(item, "name", tree.AddString(object.Name.GetView()));
        tree.SetMember(item, "path_key", tree.AddString(object.PathKey.GetView()));
        tree.SetMember(item, "unread_components", tree.AddInteger(static_cast<int64>(object.UnreadComponents)));
        tree.Append(array, item);
    }
    return WriteCanonical(tree, array, outBytes, inoutFailure);
}

[[nodiscard]] bool ParseObjects(foundation::BorrowedView<const uint8> bytes,
                                Array<ImportedObject>& outObjects,
                                Failure& inoutFailure) noexcept
{
    if (bytes.IsValid() == false)
    {
        return false;
    }
    Document document;
    if (ParseDocument({bytes.GetDataOrNull(), bytes.GetSize()}, AssetErrorCode::AssetCorrupt, document, inoutFailure) ==
        false)
    {
        return false;
    }
    const JsonTree& tree = document.Tree;
    if (tree.GetKind(document.Root) != JsonKind::Array)
    {
        return false;
    }
    static constexpr std::string_view OBJECT_KEYS[] = {
        "components",
        "emitter_identity",
        "key",
        "material_identity",
        "material_key",
        "material_name",
        "name",
        "path_key",
        "unread_components",
    };
    Array<ImportedObject> parsed;
    const usize count = tree.GetCount(document.Root);
    if (parsed.TryEnsureCapacity(count) == false)
    {
        return inoutFailure.FailOutOfMemory();
    }
    for (usize i = 0; i < count; ++i)
    {
        const JsonIndex item = tree.GetItem(document.Root, i);
        if (tree.HasExactKeys(item, OBJECT_KEYS) == false)
        {
            return false;
        }
        uint64 components = 0;
        uint64 emitterIdentity = 0;
        uint64 materialIdentity = 0;
        uint64 unreadComponents = 0;
        const JsonIndex keyNode = tree.GetMember(item, "key");
        const JsonIndex materialKeyNode = tree.GetMember(item, "material_key");
        const JsonIndex materialNameNode = tree.GetMember(item, "material_name");
        const JsonIndex nameNode = tree.GetMember(item, "name");
        const JsonIndex pathKeyNode = tree.GetMember(item, "path_key");
        if (GetUnsignedMember(tree, item, "components", components) == false ||
            GetUnsignedMember(tree, item, "emitter_identity", emitterIdentity) == false ||
            GetUnsignedMember(tree, item, "material_identity", materialIdentity) == false ||
            GetUnsignedMember(tree, item, "unread_components", unreadComponents) == false ||
            tree.GetKind(keyNode) != JsonKind::String || tree.GetKind(materialKeyNode) != JsonKind::String ||
            tree.GetKind(materialNameNode) != JsonKind::String || tree.GetKind(nameNode) != JsonKind::String ||
            tree.GetKind(pathKeyNode) != JsonKind::String)
        {
            return false;
        }
        const uint64 maxUint32 = ~uint32{0};
        if (components > maxUint32 || materialIdentity > maxUint32 || unreadComponents > maxUint32)
        {
            return false;
        }
        ImportedObject* objectOrNull = parsed.TryAddInPlace();
        if (objectOrNull == nullptr ||
            objectOrNull->Key.TryAssign(tree.GetText(keyNode)) != foundation::StringStatus::Ok ||
            objectOrNull->PathKey.TryAssign(tree.GetText(pathKeyNode)) != foundation::StringStatus::Ok ||
            objectOrNull->Name.TryAssign(tree.GetText(nameNode)) != foundation::StringStatus::Ok ||
            objectOrNull->MaterialKey.TryAssign(tree.GetText(materialKeyNode)) != foundation::StringStatus::Ok ||
            objectOrNull->MaterialName.TryAssign(tree.GetText(materialNameNode)) != foundation::StringStatus::Ok)
        {
            return inoutFailure.FailOutOfMemory();
        }
        objectOrNull->MaterialIdentity = static_cast<uint32>(materialIdentity);
        objectOrNull->EmitterIdentity = emitterIdentity;
        objectOrNull->Components = static_cast<uint32>(components);
        objectOrNull->UnreadComponents = static_cast<uint32>(unreadComponents);
    }
    outObjects = std::move(parsed);
    return true;
}

[[nodiscard]] bool ReadVerifiedPayload(std::string_view entryDirectory,
                                       const JsonTree& metaTree,
                                       JsonIndex filesNode,
                                       std::string_view fileName,
                                       usize maxAllowedBytes,
                                       Array<uint8>& outBytes,
                                       Failure& inoutFailure) noexcept
{
    const JsonIndex descriptor = metaTree.GetMember(filesNode, fileName);
    static constexpr std::string_view FILE_KEYS[] = {"bytes", "sha256"};
    if (descriptor == NO_JSON_NODE || metaTree.HasExactKeys(descriptor, FILE_KEYS) == false)
    {
        return false;
    }
    uint64 expectedBytes = 0;
    const JsonIndex hashNode = metaTree.GetMember(descriptor, "sha256");
    if (GetUnsignedMember(metaTree, descriptor, "bytes", expectedBytes) == false || expectedBytes > maxAllowedBytes ||
        hashNode == NO_JSON_NODE || metaTree.GetKind(hashNode) != JsonKind::String)
    {
        return false;
    }
    const std::string_view expectedHash = metaTree.GetText(hashNode);
    if (IsLowerHexDigest(expectedHash) == false)
    {
        return false;
    }
    String filePath;
    if (Concatenate(filePath, {entryDirectory, "/", fileName}) == false)
    {
        return inoutFailure.FailOutOfMemory();
    }
    if (ReadBytes(filePath.GetView(), static_cast<usize>(expectedBytes), outBytes, inoutFailure) == false)
    {
        return false;
    }
    if (outBytes.GetSize() != expectedBytes)
    {
        return false;
    }
    HexDigest actualHash;
    ComputeHexDigest(GetSpan(outBytes), actualHash);
    return actualHash.View() == expectedHash;
}

void AddFileDescriptor(JsonTree& inoutTree,
                       JsonIndex filesNode,
                       std::string_view fileName,
                       foundation::BorrowedView<const uint8> bytes,
                       uint64& inoutTotalBytes) noexcept
{
    LUDUS_ASSERT(bytes.IsValid() == true);
    HexDigest digest;
    ComputeHexDigest({bytes.GetDataOrNull(), bytes.GetSize()}, digest);
    const JsonIndex descriptor = inoutTree.AddObject();
    inoutTree.SetMember(descriptor, "bytes", inoutTree.AddInteger(static_cast<int64>(bytes.GetSize())));
    inoutTree.SetMember(descriptor, "sha256", inoutTree.AddString(digest.View()));
    inoutTree.SetMember(filesNode, fileName, descriptor);
    inoutTotalBytes += bytes.GetSize();
}

[[nodiscard]] bool ReadLruClock(std::string_view cacheRoot, uint64& outClock) noexcept
{
    outClock = 0;
    String clockPath;
    if (Concatenate(clockPath, {cacheRoot, "/", CACHE_CLOCK_FILE}) == false)
    {
        return false;
    }
    if (DoesPathExist(clockPath.GetView()) == false)
    {
        return true;
    }
    AssetError ignored;
    Failure failure(ignored);
    Document document;
    if (LoadDocument(clockPath.GetView(), MAX_METADATA_BYTES, document, failure) == false)
    {
        return true;
    }
    static constexpr std::string_view CLOCK_KEYS[] = {"sequence"};
    if (document.Tree.HasExactKeys(document.Root, CLOCK_KEYS) == true)
    {
        uint64 sequence = 0;
        if (GetUnsignedMember(document.Tree, document.Root, "sequence", sequence) == true)
        {
            outClock = sequence;
        }
    }
    return true;
}

[[nodiscard]] bool WriteLruClock(std::string_view cacheRoot, uint64 sequence, Failure& inoutFailure) noexcept
{
    String clockPath;
    if (Concatenate(clockPath, {cacheRoot, "/", CACHE_CLOCK_FILE}) == false)
    {
        return inoutFailure.FailOutOfMemory();
    }
    JsonTree tree;
    const JsonIndex root = tree.AddObject();
    tree.SetMember(root, "sequence", tree.AddInteger(static_cast<int64>(sequence)));
    Array<uint8> bytes;
    if (WriteCanonical(tree, root, bytes, inoutFailure) == false)
    {
        return false;
    }
    return PublishBytes(clockPath.GetView(), GetSpan(bytes), PublishMode::Replace, nullptr, inoutFailure);
}

struct EntrySummaryTarget final
{
    std::string_view Directory;
    std::string_view ExpectedKey;
};

[[nodiscard]] bool
ReadEntrySummary(const EntrySummaryTarget& target, uint64& outTotalBytes, uint64& outLastUsed) noexcept
{
    String metaPath;
    if (Concatenate(metaPath, {target.Directory, "/", META_FILE_NAME}) == false)
    {
        return false;
    }
    AssetError ignored;
    Failure failure(ignored);
    Document meta;
    if (LoadDocument(metaPath.GetView(), MAX_METADATA_BYTES, meta, failure) == false)
    {
        return false;
    }
    const JsonIndex keyNode = meta.Tree.GetMember(meta.Root, "key");
    return IsLowerHexDigest(target.ExpectedKey) == true && keyNode != NO_JSON_NODE &&
           meta.Tree.IsString(keyNode, target.ExpectedKey) == true &&
           IsNumberEqual(meta.Tree, meta.Tree.GetMember(meta.Root, "schema"), IMPORT_CACHE_SCHEMA_VERSION) == true &&
           GetUnsignedMember(meta.Tree, meta.Root, "total_bytes", outTotalBytes) == true &&
           GetUnsignedMember(meta.Tree, meta.Root, "last_used", outLastUsed) == true;
}

[[nodiscard]] bool
TouchEntryLastUsed(std::string_view cacheRoot, const HexDigest& key, std::string_view entryDirectory) noexcept
{
    String lockPath;
    if (Concatenate(lockPath, {cacheRoot, "/", CACHE_LOCK_FILE}) == false)
    {
        return false;
    }
    FileLock lock;
    if (lock.Acquire(lockPath.GetView(), LockMode::Exclusive) != Status::Ok)
    {
        return false;
    }
    uint64 clock = 0;
    (void)ReadLruClock(cacheRoot, clock);
    const uint64 nextSequence = clock + 1;
    String metaPath;
    if (Concatenate(metaPath, {entryDirectory, "/", META_FILE_NAME}) == false)
    {
        return false;
    }
    AssetError ignored;
    Failure failure(ignored);
    Document meta;
    if (LoadDocument(metaPath.GetView(), MAX_METADATA_BYTES, meta, failure) == false)
    {
        return false;
    }
    const JsonIndex keyNode = meta.Tree.GetMember(meta.Root, "key");
    if (keyNode == NO_JSON_NODE || meta.Tree.IsString(keyNode, key.View()) == false)
    {
        return false;
    }
    meta.Tree.SetMember(meta.Root, "last_used", meta.Tree.AddInteger(static_cast<int64>(nextSequence)));
    Array<uint8> metaBytes;
    if (WriteCanonical(meta.Tree, meta.Root, metaBytes, failure) == false)
    {
        return false;
    }
    if (PublishBytes(metaPath.GetView(), GetSpan(metaBytes), PublishMode::Replace, nullptr, failure) == false)
    {
        return false;
    }
    return WriteLruClock(cacheRoot, nextSequence, failure);
}

void EnforceCacheBudget(std::string_view cacheRoot,
                        uint64 budgetBytes,
                        std::string_view protectedKey,
                        SceneImportCacheReport& inoutReport) noexcept
{
    String entriesRoot;
    if (Concatenate(entriesRoot, {cacheRoot, "/", ENTRIES_DIRECTORY}) == false)
    {
        return;
    }
    Array<DirectoryEntry> listed;
    if (ListDirectoryEntries(entriesRoot.GetView(), MAX_LISTED_CACHE_ITEMS, listed) != Status::Ok)
    {
        return;
    }
    Array<CacheEntrySummary> entries;
    uint64 totalBytes = 0;
    for (const DirectoryEntry& item : listed)
    {
        const std::string_view name = item.Name.GetView();
        String entryPath;
        if (Concatenate(entryPath, {entriesRoot.GetView(), "/", name}) == false)
        {
            return;
        }
        uint64 entryBytes = 0;
        uint64 lastUsed = 0;
        const EntrySummaryTarget target
        {
            .Directory = entryPath.GetView(),
            .ExpectedKey = name,
        };
        if (item.IsDirectory == false || ReadEntrySummary(target, entryBytes, lastUsed) == false)
        {
            if (name != protectedKey)
            {
                (void)RemoveTree(entryPath.GetView());
            }
            continue;
        }
        CacheEntrySummary* summaryOrNull = entries.TryAddInPlace();
        if (summaryOrNull == nullptr)
        {
            return;
        }
        std::memcpy(summaryOrNull->Key.Text, name.data(), HEX_DIGEST_BYTES);
        summaryOrNull->TotalBytes = entryBytes;
        summaryOrNull->LastUsed = lastUsed;
        totalBytes += entryBytes;
    }
    foundation::Sort(entries.GetData(),
                     entries.GetSize(),
                     [](const CacheEntrySummary& left, const CacheEntrySummary& right) noexcept {
                         if (left.LastUsed != right.LastUsed)
                         {
                             return left.LastUsed < right.LastUsed;
                         }
                         return left.Key.View() < right.Key.View();
                     });
    usize remainingEntries = entries.GetSize();
    uint32 evicted = 0;
    for (const CacheEntrySummary& entry : entries)
    {
        if (totalBytes <= budgetBytes && remainingEntries <= DEFAULT_IMPORT_CACHE_MAX_ENTRIES)
        {
            break;
        }
        if (entry.Key.View() == protectedKey)
        {
            continue;
        }
        String entryPath;
        if (Concatenate(entryPath, {entriesRoot.GetView(), "/", entry.Key.View()}) == false)
        {
            break;
        }
        if (RemoveTree(entryPath.GetView()) == Status::Ok)
        {
            totalBytes = totalBytes >= entry.TotalBytes ? totalBytes - entry.TotalBytes : 0;
            --remainingEntries;
            ++evicted;
        }
    }
    inoutReport.EvictedEntries = evicted;
    inoutReport.StoredBytes = totalBytes;

    String originsRoot;
    if (Concatenate(originsRoot, {cacheRoot, "/", ORIGINS_DIRECTORY}) == false)
    {
        return;
    }
    Array<DirectoryEntry> originFiles;
    if (ListDirectoryEntries(originsRoot.GetView(), MAX_LISTED_ORIGIN_ITEMS, originFiles) != Status::Ok)
    {
        return;
    }
    if (originFiles.GetSize() <= DEFAULT_IMPORT_CACHE_MAX_ORIGINS)
    {
        return;
    }
    usize originCount = originFiles.GetSize();
    for (const DirectoryEntry& originEntry : originFiles)
    {
        if (originCount <= DEFAULT_IMPORT_CACHE_MAX_ORIGINS)
        {
            break;
        }
        String originPath;
        if (Concatenate(originPath, {originsRoot.GetView(), "/", originEntry.Name.GetView()}) == false)
        {
            break;
        }
        AssetError ignored;
        Failure failure(ignored);
        Document originDocument;
        bool shouldRemove = originEntry.IsDirectory == true;
        if (shouldRemove == false &&
            LoadDocument(originPath.GetView(), MAX_METADATA_BYTES, originDocument, failure) == false)
        {
            shouldRemove = true;
        }
        if (shouldRemove == false)
        {
            const JsonIndex keyNode = originDocument.Tree.GetMember(originDocument.Root, "key");
            if (keyNode == NO_JSON_NODE || originDocument.Tree.GetKind(keyNode) != JsonKind::String)
            {
                shouldRemove = true;
            }
            else
            {
                String targetEntry;
                if (Concatenate(
                        targetEntry,
                        {entriesRoot.GetView(), "/", originDocument.Tree.GetText(keyNode), "/", META_FILE_NAME}) ==
                        false ||
                    DoesPathExist(targetEntry.GetView()) == false)
                {
                    shouldRemove = true;
                }
            }
        }
        if (shouldRemove == true && RemoveTree(originPath.GetView()) == Status::Ok)
        {
            --originCount;
        }
    }
}

[[nodiscard]] bool IsSupportedProfileString(std::string_view profile, std::string_view& outStaticProfile) noexcept
{
    static constexpr std::string_view KNOWN_PROFILES[] = {
        "",
        "pbrt-reference-v1",
        PROFILE,
        MATERIAL_PROFILE,
        BEST_EFFORT_PROFILE,
        GLTF_BEST_EFFORT_PROFILE,
        OBJ_BEST_EFFORT_PROFILE,
        LUDUS_SCENE_PROFILE,
        VOXEL_CHUNK_MESH_PROFILE,
    };
    for (const std::string_view known : KNOWN_PROFILES)
    {
        if (profile == known)
        {
            outStaticProfile = known;
            return true;
        }
    }
    return false;
}

[[nodiscard]] uint64 ComputeStoredBytesReadOnly(std::string_view cacheRoot) noexcept
{
    String entriesRoot;
    if (Concatenate(entriesRoot, {cacheRoot, "/", ENTRIES_DIRECTORY}) == false)
    {
        return 0;
    }
    Array<DirectoryEntry> listed;
    if (ListDirectoryEntries(entriesRoot.GetView(), MAX_LISTED_CACHE_ITEMS, listed) != Status::Ok)
    {
        return 0;
    }
    uint64 totalBytes = 0;
    for (const DirectoryEntry& item : listed)
    {
        if (item.IsDirectory == false)
        {
            continue;
        }
        String entryPath;
        if (Concatenate(entryPath, {entriesRoot.GetView(), "/", item.Name.GetView()}) == false)
        {
            return totalBytes;
        }
        uint64 entryBytes = 0;
        uint64 lastUsed = 0;
        const EntrySummaryTarget target
        {
            .Directory = entryPath.GetView(),
            .ExpectedKey = item.Name.GetView(),
        };
        if (ReadEntrySummary(target, entryBytes, lastUsed) == true)
        {
            totalBytes += entryBytes;
        }
    }
    return totalBytes;
}
} // namespace

bool IsSceneImportCacheEnabled(const AssetOptions& options) noexcept
{
    if (options.ShouldUseDerivedDataCache == false)
    {
        return false;
    }
    if (options.CookOrNull != nullptr && options.ImporterCodeDigestOverride.empty() == true)
    {
        return false;
    }
    return true;
}

bool LookupSceneImportCache(const SceneImportCacheRequest& request,
                            SourceInputsCheckFn verifyInputs,
                            CachedSceneCook& outCook,
                            SceneImportCacheReport& outReport) noexcept
{
    outReport = {};
    if (request.OptionsOrNull == nullptr || verifyInputs == nullptr ||
        IsSceneImportCacheEnabled(*request.OptionsOrNull) == false)
    {
        return false;
    }
    const AssetOptions& options = *request.OptionsOrNull;
    outReport.BudgetBytes = GetEffectiveBudget(options);
    outReport.Outcome = SceneImportCacheOutcome::Miss;
    outReport.Misses = 1;

    const std::string_view importerDigest = GetImporterCodeDigest(options);
    const std::string_view publisherDigest = GetPublisherCodeDigest(options);
    if (IsLowerHexDigest(importerDigest) == false || IsLowerHexDigest(publisherDigest) == false)
    {
        outReport = {};
        return false;
    }
    AssetError ignored;
    Failure failure(ignored);
    String cacheRoot;
    HexDigest originKey;
    Array<uint8> canonicalOptions;
    String originPath;
    if (ResolveCacheRoot(request, cacheRoot, failure) == false ||
        ComputeOriginKey(request, originKey, canonicalOptions, failure) == false ||
        Concatenate(originPath, {cacheRoot.GetView(), "/", ORIGINS_DIRECTORY, "/", originKey.View(), ".json"}) == false)
    {
        return false;
    }
    if (DoesPathExist(originPath.GetView()) == false)
    {
        return false;
    }
    Document originDocument;
    if (LoadDocument(originPath.GetView(), MAX_METADATA_BYTES, originDocument, failure) == false)
    {
        (void)RemoveFile(originPath.GetView());
        outReport.Outcome = SceneImportCacheOutcome::CorruptReplaced;
        outReport.CorruptEntries = 1;
        return false;
    }
    static constexpr std::string_view ORIGIN_KEYS[] = {
        "absent_optional_inputs",
        "importer_code_sha256",
        "inputs",
        "key",
        "options",
        "origin",
        "output_schema",
        "publisher_code_sha256",
        "schema",
        "source_entry",
        "target_profile",
    };
    const JsonTree& originTree = originDocument.Tree;
    const JsonIndex originRoot = originDocument.Root;
    if (originTree.HasExactKeys(originRoot, ORIGIN_KEYS) == false ||
        IsNumberEqual(originTree, originTree.GetMember(originRoot, "schema"), IMPORT_CACHE_SCHEMA_VERSION) == false)
    {
        (void)RemoveFile(originPath.GetView());
        outReport.Outcome = SceneImportCacheOutcome::CorruptReplaced;
        outReport.CorruptEntries = 1;
        return false;
    }
    const JsonIndex originKeyNode = originTree.GetMember(originRoot, "key");
    const JsonIndex originInputs = originTree.GetMember(originRoot, "inputs");
    const JsonIndex originOptions = originTree.GetMember(originRoot, "options");
    const JsonIndex originAbsent = originTree.GetMember(originRoot, "absent_optional_inputs");
    if (originTree.GetKind(originKeyNode) != JsonKind::String || originTree.GetKind(originInputs) != JsonKind::Object ||
        originTree.GetKind(originOptions) != JsonKind::Object || originTree.GetKind(originAbsent) != JsonKind::Array)
    {
        (void)RemoveFile(originPath.GetView());
        outReport.Outcome = SceneImportCacheOutcome::CorruptReplaced;
        outReport.CorruptEntries = 1;
        return false;
    }
    // Any mismatch in origin metadata (options, code digest, schema, target) is a normal miss.
    if (originTree.IsString(originTree.GetMember(originRoot, "origin"), request.SourceOrigin) == false ||
        originTree.IsString(originTree.GetMember(originRoot, "source_entry"), options.SourceEntry) == false ||
        originTree.IsString(originTree.GetMember(originRoot, "target_profile"), request.TargetProfile) == false ||
        originTree.IsString(originTree.GetMember(originRoot, "importer_code_sha256"), importerDigest) == false ||
        originTree.IsString(originTree.GetMember(originRoot, "publisher_code_sha256"), publisherDigest) == false ||
        IsNumberEqual(originTree, originTree.GetMember(originRoot, "output_schema"), IMPORT_CACHE_OUTPUT_SCHEMA) ==
            false ||
        AreCanonicalJsonEqual(originTree, originOptions, MakeBorrowedView(canonicalOptions), failure) == false)
    {
        return false;
    }
    HexDigest expectedKey;
    const EntryKeyContext originKeyContext
    {
        .SourceEntry = options.SourceEntry,
        .TargetProfile = request.TargetProfile,
        .ImporterDigest = importerDigest,
        .PublisherDigest = publisherDigest,
    };
    if (ComputeEntryKeyFromNodes(originKeyContext,
                                 originTree,
                                 originOptions,
                                 originInputs,
                                 originAbsent,
                                 expectedKey,
                                 failure) == false)
    {
        return false;
    }
    if (originTree.IsString(originKeyNode, expectedKey.View()) == false)
    {
        (void)RemoveFile(originPath.GetView());
        outReport.Outcome = SceneImportCacheOutcome::CorruptReplaced;
        outReport.CorruptEntries = 1;
        return false;
    }
    if (AreAbsentOptionalInputsMissing(request.SourceDirectory, originTree, originAbsent) == false)
    {
        return false;
    }
    AssetError verifyError;
    Failure verifyFailure(verifyError);
    if (verifyInputs(request.SourceDirectory,
                     originTree,
                     originInputs,
                     "Source changed since cached import",
                     options.JobsOrNull,
                     verifyFailure) == false)
    {
        return false;
    }
    String entryDirectory;
    String metaPath;
    if (Concatenate(entryDirectory, {cacheRoot.GetView(), "/", ENTRIES_DIRECTORY, "/", expectedKey.View()}) == false ||
        Concatenate(metaPath, {entryDirectory.GetView(), "/", META_FILE_NAME}) == false)
    {
        return false;
    }
    if (DoesPathExist(metaPath.GetView()) == false)
    {
        return false;
    }
    const auto markCorrupt = [&entryDirectory, &originPath, &outReport]() noexcept {
        (void)RemoveTree(entryDirectory.GetView());
        (void)RemoveFile(originPath.GetView());
        outReport.Outcome = SceneImportCacheOutcome::CorruptReplaced;
        outReport.CorruptEntries = 1;
        return false;
    };
    Document metaDocument;
    if (LoadDocument(metaPath.GetView(), MAX_METADATA_BYTES, metaDocument, failure) == false)
    {
        return markCorrupt();
    }
    static constexpr std::string_view META_KEYS[] = {
        "absent_optional_inputs",
        "files",
        "importer_code_sha256",
        "inputs",
        "key",
        "last_used",
        "options",
        "output_schema",
        "profile",
        "publisher_code_sha256",
        "reference_rejection",
        "schema",
        "source_entry",
        "target_profile",
        "total_bytes",
    };
    const JsonTree& metaTree = metaDocument.Tree;
    const JsonIndex metaRoot = metaDocument.Root;
    if (metaTree.HasExactKeys(metaRoot, META_KEYS) == false ||
        IsNumberEqual(metaTree, metaTree.GetMember(metaRoot, "schema"), IMPORT_CACHE_SCHEMA_VERSION) == false ||
        IsNumberEqual(metaTree, metaTree.GetMember(metaRoot, "output_schema"), IMPORT_CACHE_OUTPUT_SCHEMA) == false ||
        metaTree.IsString(metaTree.GetMember(metaRoot, "key"), expectedKey.View()) == false ||
        metaTree.IsString(metaTree.GetMember(metaRoot, "source_entry"), options.SourceEntry) == false ||
        metaTree.IsString(metaTree.GetMember(metaRoot, "target_profile"), request.TargetProfile) == false ||
        metaTree.IsString(metaTree.GetMember(metaRoot, "importer_code_sha256"), importerDigest) == false ||
        metaTree.IsString(metaTree.GetMember(metaRoot, "publisher_code_sha256"), publisherDigest) == false)
    {
        return markCorrupt();
    }
    const JsonIndex metaInputs = metaTree.GetMember(metaRoot, "inputs");
    const JsonIndex metaOptions = metaTree.GetMember(metaRoot, "options");
    const JsonIndex metaAbsent = metaTree.GetMember(metaRoot, "absent_optional_inputs");
    const JsonIndex filesNode = metaTree.GetMember(metaRoot, "files");
    const JsonIndex profileNode = metaTree.GetMember(metaRoot, "profile");
    const JsonIndex rejectionNode = metaTree.GetMember(metaRoot, "reference_rejection");
    if (metaTree.GetKind(metaInputs) != JsonKind::Object || metaTree.GetKind(metaOptions) != JsonKind::Object ||
        metaTree.GetKind(metaAbsent) != JsonKind::Array || metaTree.GetKind(filesNode) != JsonKind::Object ||
        metaTree.GetKind(profileNode) != JsonKind::String || metaTree.GetKind(rejectionNode) != JsonKind::String)
    {
        return markCorrupt();
    }
    HexDigest metaExpectedKey;
    const EntryKeyContext metaKeyContext
    {
        .SourceEntry = options.SourceEntry,
        .TargetProfile = request.TargetProfile,
        .ImporterDigest = importerDigest,
        .PublisherDigest = publisherDigest,
    };
    if (ComputeEntryKeyFromNodes(metaKeyContext,
                                 metaTree,
                                 metaOptions,
                                 metaInputs,
                                 metaAbsent,
                                 metaExpectedKey,
                                 failure) == false ||
        metaExpectedKey.View() != expectedKey.View())
    {
        return markCorrupt();
    }
    std::string_view staticProfile;
    if (IsSupportedProfileString(metaTree.GetText(profileNode), staticProfile) == false)
    {
        return markCorrupt();
    }
    static constexpr std::string_view PAYLOAD_KEYS[] = {
        BUNDLE_FILE_NAME,
        LICENSE_FILE_NAME,
        MANIFEST_FILE_NAME,
        OBJECTS_FILE_NAME,
        REPORT_FILE_NAME,
    };
    if (metaTree.HasExactKeys(filesNode, PAYLOAD_KEYS) == false)
    {
        return markCorrupt();
    }
    CachedSceneCook loaded;
    Array<uint8> objectsBytes;
    if (ReadVerifiedPayload(entryDirectory.GetView(),
                            metaTree,
                            filesNode,
                            BUNDLE_FILE_NAME,
                            MAX_ASSET_BYTES,
                            loaded.Cooked.Bundle,
                            failure) == false ||
        ReadVerifiedPayload(entryDirectory.GetView(),
                            metaTree,
                            filesNode,
                            MANIFEST_FILE_NAME,
                            MAX_METADATA_BYTES,
                            loaded.Cooked.Manifest,
                            failure) == false ||
        ReadVerifiedPayload(entryDirectory.GetView(),
                            metaTree,
                            filesNode,
                            LICENSE_FILE_NAME,
                            MAX_METADATA_BYTES,
                            loaded.Cooked.License,
                            failure) == false ||
        ReadVerifiedPayload(entryDirectory.GetView(),
                            metaTree,
                            filesNode,
                            REPORT_FILE_NAME,
                            MAX_METADATA_BYTES,
                            loaded.Report,
                            failure) == false ||
        ReadVerifiedPayload(entryDirectory.GetView(),
                            metaTree,
                            filesNode,
                            OBJECTS_FILE_NAME,
                            MAX_METADATA_BYTES,
                            objectsBytes,
                            failure) == false)
    {
        return markCorrupt();
    }
    uint64 recordedTotal = 0;
    const uint64 actualTotal = static_cast<uint64>(loaded.Cooked.Bundle.GetSize()) + loaded.Cooked.Manifest.GetSize() +
                               loaded.Cooked.License.GetSize() + loaded.Report.GetSize() + objectsBytes.GetSize();
    if (GetUnsignedMember(metaTree, metaRoot, "total_bytes", recordedTotal) == false || recordedTotal != actualTotal)
    {
        return markCorrupt();
    }
    if (ParseObjects(MakeBorrowedView(objectsBytes), loaded.Objects, failure) == false)
    {
        return markCorrupt();
    }
    if (loaded.ReferenceRejection.TryAssign(metaTree.GetText(rejectionNode)) != foundation::StringStatus::Ok)
    {
        return false;
    }
    loaded.Profile = staticProfile;
    outCook = std::move(loaded);
    (void)TouchEntryLastUsed(cacheRoot.GetView(), expectedKey, entryDirectory.GetView());
    outReport.Outcome = SceneImportCacheOutcome::Hit;
    outReport.Hits = 1;
    outReport.Misses = 0;
    outReport.StoredBytes = ComputeStoredBytesReadOnly(cacheRoot.GetView());
    return true;
}

void StoreSceneImportCache(const SceneImportCacheRequest& request,
                           const CachedSceneCook& cooked,
                           SceneImportCacheReport& inoutReport) noexcept
{
    if (request.OptionsOrNull == nullptr || request.ManifestOrNull == nullptr ||
        IsSceneImportCacheEnabled(*request.OptionsOrNull) == false)
    {
        return;
    }
    const AssetOptions& options = *request.OptionsOrNull;
    const uint64 budgetBytes = GetEffectiveBudget(options);
    inoutReport.BudgetBytes = budgetBytes;

    const std::string_view importerDigest = GetImporterCodeDigest(options);
    const std::string_view publisherDigest = GetPublisherCodeDigest(options);
    if (IsLowerHexDigest(importerDigest) == false || IsLowerHexDigest(publisherDigest) == false)
    {
        return;
    }
    AssetError ignored;
    Failure failure(ignored);
    const JsonIndex inputsNode = request.ManifestOrNull->Tree.GetMember(request.ManifestOrNull->Root, "inputs");
    if (inputsNode == NO_JSON_NODE || request.ManifestOrNull->Tree.GetKind(inputsNode) != JsonKind::Object)
    {
        inoutReport.Outcome = SceneImportCacheOutcome::SkippedStorageFailure;
        return;
    }
    Array<uint8> objectsBytes;
    if (SerializeObjects(cooked.Objects, objectsBytes, failure) == false)
    {
        inoutReport.Outcome = SceneImportCacheOutcome::SkippedStorageFailure;
        return;
    }
    const uint64 entryTotalBytes = static_cast<uint64>(cooked.Cooked.Bundle.GetSize()) +
                                   cooked.Cooked.Manifest.GetSize() + cooked.Cooked.License.GetSize() +
                                   cooked.Report.GetSize() + objectsBytes.GetSize();
    if (entryTotalBytes > budgetBytes)
    {
        inoutReport.Outcome = SceneImportCacheOutcome::SkippedOverBudget;
        return;
    }
    String cacheRoot;
    String entriesRoot;
    String originsRoot;
    HexDigest originKey;
    Array<uint8> canonicalOptions;
    if (ResolveCacheRoot(request, cacheRoot, failure) == false ||
        Concatenate(entriesRoot, {cacheRoot.GetView(), "/", ENTRIES_DIRECTORY}) == false ||
        Concatenate(originsRoot, {cacheRoot.GetView(), "/", ORIGINS_DIRECTORY}) == false ||
        ComputeOriginKey(request, originKey, canonicalOptions, failure) == false)
    {
        inoutReport.Outcome = SceneImportCacheOutcome::SkippedStorageFailure;
        return;
    }
    JsonTree metaTree;
    JsonIndex metaOptions = NO_JSON_NODE;
    JsonIndex metaAbsent = NO_JSON_NODE;
    if (AddCanonicalOptions(metaTree, request, metaOptions, failure) == false ||
        CollectAbsentOptionalInputs(request.SourceDirectory,
                                    request.ManifestOrNull->Tree,
                                    inputsNode,
                                    MakeBorrowedView(cooked.MissingInputs),
                                    metaTree,
                                    metaAbsent,
                                    failure) == false)
    {
        inoutReport.Outcome = SceneImportCacheOutcome::SkippedStorageFailure;
        return;
    }
    const JsonIndex metaInputs = metaTree.CopyFrom(request.ManifestOrNull->Tree, inputsNode);
    if (metaTree.IsOk() == false)
    {
        inoutReport.Outcome = SceneImportCacheOutcome::SkippedStorageFailure;
        return;
    }
    HexDigest entryKey;
    const EntryKeyContext entryKeyContext
    {
        .SourceEntry = options.SourceEntry,
        .TargetProfile = request.TargetProfile,
        .ImporterDigest = importerDigest,
        .PublisherDigest = publisherDigest,
    };
    if (ComputeEntryKeyFromNodes(entryKeyContext, metaTree, metaOptions, metaInputs, metaAbsent, entryKey, failure) ==
        false)
    {
        inoutReport.Outcome = SceneImportCacheOutcome::SkippedStorageFailure;
        return;
    }
    String lockPath;
    String entryDirectory;
    if (Concatenate(lockPath, {cacheRoot.GetView(), "/", CACHE_LOCK_FILE}) == false ||
        Concatenate(entryDirectory, {entriesRoot.GetView(), "/", entryKey.View()}) == false ||
        MakeDirectories(entryDirectory.GetView()) != Status::Ok || MakeDirectories(originsRoot.GetView()) != Status::Ok)
    {
        inoutReport.Outcome = SceneImportCacheOutcome::SkippedStorageFailure;
        return;
    }
    FileLock lock;
    if (lock.Acquire(lockPath.GetView(), LockMode::Exclusive) != Status::Ok)
    {
        inoutReport.Outcome = SceneImportCacheOutcome::SkippedStorageFailure;
        return;
    }
    uint64 clock = 0;
    (void)ReadLruClock(cacheRoot.GetView(), clock);
    const uint64 nextSequence = clock + 1;

    String bundlePath;
    String manifestPath;
    String licensePath;
    String reportPath;
    String objectsPath;
    String metaPath;
    String originPath;
    if (Concatenate(bundlePath, {entryDirectory.GetView(), "/", BUNDLE_FILE_NAME}) == false ||
        Concatenate(manifestPath, {entryDirectory.GetView(), "/", MANIFEST_FILE_NAME}) == false ||
        Concatenate(licensePath, {entryDirectory.GetView(), "/", LICENSE_FILE_NAME}) == false ||
        Concatenate(reportPath, {entryDirectory.GetView(), "/", REPORT_FILE_NAME}) == false ||
        Concatenate(objectsPath, {entryDirectory.GetView(), "/", OBJECTS_FILE_NAME}) == false ||
        Concatenate(metaPath, {entryDirectory.GetView(), "/", META_FILE_NAME}) == false ||
        Concatenate(originPath, {originsRoot.GetView(), "/", originKey.View(), ".json"}) == false)
    {
        inoutReport.Outcome = SceneImportCacheOutcome::SkippedStorageFailure;
        return;
    }
    const JsonIndex metaRoot = metaTree.AddObject();
    const JsonIndex filesNode = metaTree.AddObject();
    uint64 computedTotal = 0;
    AddFileDescriptor(metaTree, filesNode, BUNDLE_FILE_NAME, MakeBorrowedView(cooked.Cooked.Bundle), computedTotal);
    AddFileDescriptor(metaTree, filesNode, MANIFEST_FILE_NAME, MakeBorrowedView(cooked.Cooked.Manifest), computedTotal);
    AddFileDescriptor(metaTree, filesNode, LICENSE_FILE_NAME, MakeBorrowedView(cooked.Cooked.License), computedTotal);
    AddFileDescriptor(metaTree, filesNode, REPORT_FILE_NAME, MakeBorrowedView(cooked.Report), computedTotal);
    AddFileDescriptor(metaTree, filesNode, OBJECTS_FILE_NAME, MakeBorrowedView(objectsBytes), computedTotal);
    metaTree.SetMember(metaRoot, "absent_optional_inputs", metaAbsent);
    metaTree.SetMember(metaRoot, "files", filesNode);
    metaTree.SetMember(metaRoot, "importer_code_sha256", metaTree.AddString(importerDigest));
    metaTree.SetMember(metaRoot, "inputs", metaInputs);
    metaTree.SetMember(metaRoot, "key", metaTree.AddString(entryKey.View()));
    metaTree.SetMember(metaRoot, "last_used", metaTree.AddInteger(static_cast<int64>(nextSequence)));
    metaTree.SetMember(metaRoot, "options", metaOptions);
    metaTree.SetMember(metaRoot, "output_schema", metaTree.AddInteger(IMPORT_CACHE_OUTPUT_SCHEMA));
    metaTree.SetMember(metaRoot, "profile", metaTree.AddString(cooked.Profile));
    metaTree.SetMember(metaRoot, "publisher_code_sha256", metaTree.AddString(publisherDigest));
    metaTree.SetMember(metaRoot, "reference_rejection", metaTree.AddString(cooked.ReferenceRejection.GetView()));
    metaTree.SetMember(metaRoot, "schema", metaTree.AddInteger(IMPORT_CACHE_SCHEMA_VERSION));
    metaTree.SetMember(metaRoot, "source_entry", metaTree.AddString(options.SourceEntry));
    metaTree.SetMember(metaRoot, "target_profile", metaTree.AddString(request.TargetProfile));
    metaTree.SetMember(metaRoot, "total_bytes", metaTree.AddInteger(static_cast<int64>(computedTotal)));

    JsonTree originTree;
    const JsonIndex originRoot = originTree.AddObject();
    originTree.SetMember(originRoot, "absent_optional_inputs", originTree.CopyFrom(metaTree, metaAbsent));
    originTree.SetMember(originRoot, "importer_code_sha256", originTree.AddString(importerDigest));
    originTree.SetMember(originRoot, "inputs", originTree.CopyFrom(metaTree, metaInputs));
    originTree.SetMember(originRoot, "key", originTree.AddString(entryKey.View()));
    originTree.SetMember(originRoot, "options", originTree.CopyFrom(metaTree, metaOptions));
    originTree.SetMember(originRoot, "origin", originTree.AddString(request.SourceOrigin));
    originTree.SetMember(originRoot, "output_schema", originTree.AddInteger(IMPORT_CACHE_OUTPUT_SCHEMA));
    originTree.SetMember(originRoot, "publisher_code_sha256", originTree.AddString(publisherDigest));
    originTree.SetMember(originRoot, "schema", originTree.AddInteger(IMPORT_CACHE_SCHEMA_VERSION));
    originTree.SetMember(originRoot, "source_entry", originTree.AddString(options.SourceEntry));
    originTree.SetMember(originRoot, "target_profile", originTree.AddString(request.TargetProfile));

    Array<uint8> metaBytes;
    Array<uint8> originBytes;
    if (WriteCanonical(metaTree, metaRoot, metaBytes, failure) == false ||
        WriteCanonical(originTree, originRoot, originBytes, failure) == false)
    {
        inoutReport.Outcome = SceneImportCacheOutcome::SkippedStorageFailure;
        return;
    }
    // Commit metadata and origin index only after every payload file is durable on disk.
    const bool isStored =
        PublishBytes(bundlePath.GetView(), GetSpan(cooked.Cooked.Bundle), PublishMode::Replace, nullptr, failure) ==
            true &&
        PublishBytes(manifestPath.GetView(), GetSpan(cooked.Cooked.Manifest), PublishMode::Replace, nullptr, failure) ==
            true &&
        PublishBytes(licensePath.GetView(), GetSpan(cooked.Cooked.License), PublishMode::Replace, nullptr, failure) ==
            true &&
        PublishBytes(reportPath.GetView(), GetSpan(cooked.Report), PublishMode::Replace, nullptr, failure) == true &&
        PublishBytes(objectsPath.GetView(), GetSpan(objectsBytes), PublishMode::Replace, nullptr, failure) == true &&
        PublishBytes(metaPath.GetView(), GetSpan(metaBytes), PublishMode::Replace, nullptr, failure) == true &&
        PublishBytes(originPath.GetView(), GetSpan(originBytes), PublishMode::Replace, nullptr, failure) == true &&
        WriteLruClock(cacheRoot.GetView(), nextSequence, failure) == true;
    if (isStored == false)
    {
        (void)RemoveTree(entryDirectory.GetView());
        inoutReport.Outcome = SceneImportCacheOutcome::SkippedStorageFailure;
        return;
    }
    EnforceCacheBudget(cacheRoot.GetView(), budgetBytes, entryKey.View(), inoutReport);
}

bool AddSceneImportCacheReportJson(JsonTree& inoutTree,
                                   JsonIndex parent,
                                   std::string_view memberName,
                                   const SceneImportCacheReport& report) noexcept
{
    const JsonIndex node = inoutTree.AddObject();
    inoutTree.SetMember(node, "budget_bytes", inoutTree.AddInteger(static_cast<int64>(report.BudgetBytes)));
    inoutTree.SetMember(node, "corrupt_entries", inoutTree.AddInteger(static_cast<int64>(report.CorruptEntries)));
    inoutTree.SetMember(node, "evicted_entries", inoutTree.AddInteger(static_cast<int64>(report.EvictedEntries)));
    inoutTree.SetMember(node, "hits", inoutTree.AddInteger(static_cast<int64>(report.Hits)));
    inoutTree.SetMember(node, "misses", inoutTree.AddInteger(static_cast<int64>(report.Misses)));
    inoutTree.SetMember(node, "outcome", inoutTree.AddString(GetSceneImportCacheOutcomeName(report.Outcome)));
    inoutTree.SetMember(node, "stored_bytes", inoutTree.AddInteger(static_cast<int64>(report.StoredBytes)));
    inoutTree.SetMember(parent, memberName, node);
    return inoutTree.IsOk();
}
} // namespace ludus::content::scene_cook::detail
