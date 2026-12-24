#pragma once

// Copy verified resource closures between project asset stores, and publish them together with authored documents and a
// generated directory as one recoverable change. Environment packs install through this API
// (docs/architecture/open-world.md#environment-packs-la4-implemented); it knows nothing about packs.

#include <ludus/foundation/base/core.h>

#include <ludus/content/content.h>
#include <ludus/content/scene_cook/scene_assets.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>

#include <string_view>

namespace ludus::content::scene_cook
{
/// Most files one publication writes into its generated directory.
inline constexpr usize MAX_PUBLICATION_FILES = 4096;

/// @brief One verified resource of an asset store's catalog.
struct AssetClosureRecord final
{
    ResourceId Resource{};  ///< Catalog resource ID, for example "mesh/<uuid>".
    Digest Key{};           ///< Artifact key: covers the kind, content, exact dependencies and build record.
    Digest ContentDigest{}; ///< SHA-256 of the artifact bytes.
    uint64 ByteCount = 0;   ///< Artifact bytes.
};

/// @brief Resources to copy from one asset store. Views are borrowed for the call.
struct AssetStoreSource final
{
    std::string_view Root; ///< Project or pack root that holds assets/catalog.json.
    foundation::BorrowedView<const AssetClosureRecord> Records; ///< A dependency-closed set from ReadAssetClosure.
};

/// @brief One file of the generated directory. Views are borrowed for the call.
struct PublicationFile final
{
    std::string_view Path;                       ///< Path relative to the generated directory.
    foundation::BorrowedView<const uint8> Bytes; ///< Whole contents.
};

/// @brief One project document that the publication creates, replaces or removes. Views are borrowed for the call.
struct PublicationDocument final
{
    std::string_view Path;                       ///< Path relative to the project root.
    foundation::BorrowedView<const uint8> Bytes; ///< Whole contents.
    bool HasExpected = false;  ///< Whether the document must already exist with ExpectedDigest; otherwise be absent.
    Digest ExpectedDigest{};   ///< SHA-256 of the contents the caller read.
    bool ShouldRemove = false; ///< Remove the existing document instead of replacing it; Bytes is then ignored.
};

/// @brief One recoverable change of a project. Views are borrowed for the call.
struct AssetPublication final
{
    foundation::BorrowedView<const AssetStoreSource> Sources; ///< Resources to add to the project catalog.
    /// Records an earlier publication by the same caller installed. A project resource whose key matches one may be
    /// replaced by a source record with the same ID; any other difference is a Conflict.
    foundation::BorrowedView<const AssetClosureRecord> Replaceable;
    foundation::BorrowedView<const PublicationDocument> Documents; ///< Documents outside the generated directory.
    std::string_view Directory; ///< Generated directory, one path component below the project root.
    foundation::BorrowedView<const PublicationFile> Files; ///< The directory's complete contents.
    usize ExpectedFileCount = 0; ///< Files the directory holds now; zero when it must not exist or be empty.
};

/// @brief Verify the dependency closure of resources in an asset store.
///
/// Reads every artifact and checks its record, byte count, digest, artifact key and exact dependency keys. A store
/// without a lock file, such as an installed read-only pack, is read without creating one.
/// @param root Project or pack root.
/// @param resources Resource IDs to resolve; duplicates are allowed.
/// @param outRecords Replaced on success with the closure in resource ID order; unchanged on failure.
/// @param outError Written on failure; AssetCorrupt names a missing or damaged resource.
/// @return Whether the closure is complete and intact.
[[nodiscard]] bool ReadAssetClosure(std::string_view root,
                                    foundation::BorrowedView<const ResourceId> resources,
                                    foundation::Array<AssetClosureRecord>& outRecords,
                                    AssetError& outError) noexcept;

/// @brief Check a publication against the project without writing anything.
/// @param root Existing project root.
/// @param publication The change PublishAssets would make.
/// @param outError Written on failure: Conflict names the project resource, document or directory that differs.
/// @return Whether PublishAssets would be admitted for the project's current contents.
[[nodiscard]] bool
CheckAssetPublication(std::string_view root, const AssetPublication& publication, AssetError& outError) noexcept;

/// @brief Publish a change under the project's exclusive asset lock.
///
/// Admission matches CheckAssetPublication, so a rejected change writes only the lock file. Immutable artifacts are
/// written first, then the documents and the catalog, and the generated directory is swapped in last. A failure before
/// the swap restores every document and the catalog; artifacts that no catalog names may remain and are harmless.
/// @param root Existing project root.
/// @param publication The change to make.
/// @param options Only CancelOrNull is used; cancellation is honoured until the first document is replaced.
/// @param outError Written on failure; RecoveryRequired means a document could not be restored.
/// @return Whether the whole change was published.
[[nodiscard]] bool PublishAssets(std::string_view root,
                                 const AssetPublication& publication,
                                 const AssetOptions& options,
                                 AssetError& outError) noexcept;
} // namespace ludus::content::scene_cook
