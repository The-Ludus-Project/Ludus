// Asset dependency revalidation on the two-scope fixture (slice P1): the shared
// module catalog is connected to one of two module library assets, A or B. A
// switch, an edit to the asset that is not connected, an edit to the connected
// one and a reconnection each reuse exactly the products whose declared
// dependency closure they leave unchanged, and every accepted manifest equals a
// clean full cook. The scatter layers, which read no asset, are the reuse
// control. See
// docs/architecture/procedural-content-generation.md#incremental-cooking-and-cache-keys.

// Thanks to Roger Hoover, "Alphonse: Incremental Computation as a Programming
// Abstraction", PLDI '92, pp. 261-272,
// https://research.ibm.com/publications/alphonse-incremental-computation-as-a-programming-abstraction.
// Its test of incremental maintenance after a dependency changes, with an
// exhaustive recomputation as the control, is applied here to explicit stage
// asset connections.

#include "generation_fixture.h"

#include <catch2/catch_test_macros.hpp>

using namespace ludus::content::procedural;
using namespace ludus::content::procedural::generation_fixture;
using ludus::foundation::Array;
using ludus::foundation::BorrowedView;

namespace
{
/// An author's edit of one module's width in a library asset.
struct ModuleWidthEdit final
{
    /// The edited module's ID.
    uint16 Module = 0;
    /// Its new width in lattice units.
    uint16 Width = 1;
};
/// The edit of library A: module 2 becomes 20 units wide.
constexpr ModuleWidthEdit EDIT_OF_A{ .Module = 2, .Width = 20 };
/// The edit of library B: module 3 becomes 35 units wide.
constexpr ModuleWidthEdit EDIT_OF_B{ .Module = 3, .Width = 35 };

/// Stage every scope of the fixture's current plan and publish it.
void PublishAll(GenerationCoordinator& inoutCoordinator, DemandFixture& inoutFixture, GenerationTrace& outTrace)
{
    inoutFixture.Rebuild();
    outTrace.Clear();
    GenerationCandidate candidate;
    REQUIRE(inoutCoordinator.TryBeginCandidate(inoutFixture.GetPlan(), candidate) == GenerationStatus::Success);
    REQUIRE(inoutCoordinator.TryRequestAll(inoutFixture.GetPlan(), outTrace, candidate) == GenerationStatus::Success);
    REQUIRE(inoutCoordinator.TryPublish(candidate) == GenerationStatus::Success);
}

/// The accepted manifest equals a clean full cook of the same plan, product by product.
void RequireCleanCook(const GenerationCoordinator& coordinator, const DemandFixture& fixture)
{
    const GenerationManifest clean = CookClean(fixture.GetPlan());
    const GenerationManifest& accepted = coordinator.GetAccepted();
    REQUIRE(accepted.Digest == clean.Digest);
    RequireSameProducts({clean.Products.GetData(), clean.Products.GetSize()},
                        {accepted.Products.GetData(), accepted.Products.GetSize()});
    RequireSameContents(ReadContents(clean), ReadContents(accepted));
}

/// Every scatter layer, which reads no asset, came from the cache with an empty dependency closure.
void RequireScatterReused(const GenerationTrace& trace)
{
    usize layers = 0;
    for (const GenerationStageRecord& record : trace.GetRecords())
    {
        if (record.Scope == SHARED_SCOPE || record.Stage == ASSEMBLY_STAGE)
        {
            continue;
        }
        REQUIRE(record.Outcome == GenerationStageOutcome::CacheHit);
        REQUIRE(record.DependencyCount == 0);
        ++layers;
    }
    REQUIRE(layers == 3);
}

/// The catalog's record validated exactly the connected library's current revision.
void RequireCatalogClosure(const GenerationStageRecord& record, uint32 asset, const Array<uint8>& library)
{
    REQUIRE(record.DependencyCount == 1);
    REQUIRE(record.Dependencies[0].Asset == asset);
    REQUIRE(record.Dependencies[0].Revision == ComputeGenerationDigest({library.GetData(), library.GetSize()}));
}

/// The same scatter placements, identity and values, in the same order.
void RequireSamePlacements(const ManifestContents& expected, const ManifestContents& actual)
{
    REQUIRE(actual.Placements.GetSize() == expected.Placements.GetSize());
    for (usize i = 0; i < expected.Placements.GetSize(); ++i)
    {
        REQUIRE(AreEqual(actual.Placements[i], expected.Placements[i]) == true);
    }
}

[[nodiscard]] GenerationStageOutcome GetAssemblyOutcome(const GenerationTrace& trace, uint32 room)
{
    return FindRecord(trace, room, ASSEMBLY_STAGE).Outcome;
}

/// Rewrite a library asset with one module's width changed, as an author's edit of that asset does.
void EditLibrary(Array<uint8>& inoutLibrary, ModuleWidthEdit edit)
{
    Array<AssemblyModule> modules;
    REQUIRE(TryReadModuleLibraryAsset({inoutLibrary.GetData(), inoutLibrary.GetSize()}, modules) == true);
    bool isFound = false;
    for (AssemblyModule& candidate : modules)
    {
        if (candidate.Id == edit.Module)
        {
            candidate.Width = edit.Width;
            isFound = true;
        }
    }
    REQUIRE(isFound == true);
    REQUIRE(TryWriteModuleLibraryAsset({modules.GetData(), modules.GetSize()}, inoutLibrary) == true);
}
} // namespace

TEST_CASE("Switching, editing and reconnecting a stage's asset reuses only work its closure excludes",
          "[procedural][generation][cache][dependency]")
{
    DemandFixture fixture;
    MemoryGenerationCacheStore store(CACHE_LIMITS);
    GenerationCoordinator coordinator(store);
    GenerationTrace trace(TRACE_CAPACITY);

    // Warm the cache with library A connected.
    fixture.ConnectedLibrary = LIBRARY_A;
    PublishAll(coordinator, fixture, trace);
    REQUIRE(CountOutcome(trace, GenerationStageOutcome::Executed) == fixture.Plan.GetSize());
    const GenerationStageRecord warmCatalog = FindRecord(trace, SHARED_SCOPE, CATALOG_STAGE);
    RequireCatalogClosure(warmCatalog, LIBRARY_A, fixture.LibraryA);
    RequireCleanCook(coordinator, fixture);
    const GenerationManifest warm = coordinator.GetAccepted();
    const Array<uint8> firstRevisionOfA = fixture.LibraryA;
    const ManifestContents warmContents = ReadContents(warm);

    // Switching the connection to B changes the catalog's closure, so it and both assemblies run.
    fixture.ConnectedLibrary = LIBRARY_B;
    PublishAll(coordinator, fixture, trace);
    const GenerationStageRecord switched = FindRecord(trace, SHARED_SCOPE, CATALOG_STAGE);
    REQUIRE(switched.Outcome == GenerationStageOutcome::Executed);
    REQUIRE(switched.Cache == GenerationCacheOutcome::Absent);
    REQUIRE(switched.Output != warmCatalog.Output);
    RequireCatalogClosure(switched, LIBRARY_B, fixture.LibraryB);
    REQUIRE(GetAssemblyOutcome(trace, ROOM_A) == GenerationStageOutcome::Executed);
    REQUIRE(GetAssemblyOutcome(trace, ROOM_B) == GenerationStageOutcome::Executed);
    RequireScatterReused(trace);
    RequireCleanCook(coordinator, fixture);
    // The scatter layers keep their placement identities and values across every step.
    RequireSamePlacements(warmContents, ReadContents(coordinator.GetAccepted()));

    // Editing A while B is connected is outside every closure: everything is reused.
    EditLibrary(fixture.LibraryA, EDIT_OF_A);
    const GenerationDigest beforeDormantEdit = coordinator.GetAccepted().Digest;
    PublishAll(coordinator, fixture, trace);
    REQUIRE(CountOutcome(trace, GenerationStageOutcome::CacheHit) == fixture.Plan.GetSize());
    RequireCatalogClosure(FindRecord(trace, SHARED_SCOPE, CATALOG_STAGE), LIBRARY_B, fixture.LibraryB);
    REQUIRE(coordinator.GetAccepted().Digest == beforeDormantEdit);
    RequireCleanCook(coordinator, fixture);

    // Editing the connected B invalidates the catalog and the assemblies that read it, and nothing else.
    EditLibrary(fixture.LibraryB, EDIT_OF_B);
    PublishAll(coordinator, fixture, trace);
    const GenerationStageRecord edited = FindRecord(trace, SHARED_SCOPE, CATALOG_STAGE);
    REQUIRE(edited.Outcome == GenerationStageOutcome::Executed);
    REQUIRE(edited.Cache == GenerationCacheOutcome::Absent);
    RequireCatalogClosure(edited, LIBRARY_B, fixture.LibraryB);
    REQUIRE(GetAssemblyOutcome(trace, ROOM_A) == GenerationStageOutcome::Executed);
    REQUIRE(GetAssemblyOutcome(trace, ROOM_B) == GenerationStageOutcome::Executed);
    RequireScatterReused(trace);
    RequireCleanCook(coordinator, fixture);
    RequireSamePlacements(warmContents, ReadContents(coordinator.GetAccepted()));

    // Reconnecting A connects its edited revision: the warm product of A's first revision is never reused.
    fixture.ConnectedLibrary = LIBRARY_A;
    PublishAll(coordinator, fixture, trace);
    const GenerationStageRecord reconnected = FindRecord(trace, SHARED_SCOPE, CATALOG_STAGE);
    REQUIRE(reconnected.Outcome == GenerationStageOutcome::Executed);
    REQUIRE(reconnected.Cache == GenerationCacheOutcome::Absent);
    REQUIRE(reconnected.Key != warmCatalog.Key);
    REQUIRE(reconnected.Output != warmCatalog.Output);
    RequireCatalogClosure(reconnected, LIBRARY_A, fixture.LibraryA);
    REQUIRE(GetAssemblyOutcome(trace, ROOM_A) == GenerationStageOutcome::Executed);
    REQUIRE(GetAssemblyOutcome(trace, ROOM_B) == GenerationStageOutcome::Executed);
    RequireScatterReused(trace);
    RequireCleanCook(coordinator, fixture);
    RequireSamePlacements(warmContents, ReadContents(coordinator.GetAccepted()));

    // Restoring A's first revision restores the warm closure, whose products are reused exactly.
    fixture.LibraryA = firstRevisionOfA;
    PublishAll(coordinator, fixture, trace);
    REQUIRE(CountOutcome(trace, GenerationStageOutcome::CacheHit) == fixture.Plan.GetSize());
    REQUIRE(FindRecord(trace, SHARED_SCOPE, CATALOG_STAGE).Key == warmCatalog.Key);
    REQUIRE(coordinator.GetAccepted().Digest == warm.Digest);
    RequireSameContents(warmContents, ReadContents(coordinator.GetAccepted()));
}

TEST_CASE("Reordering a connected asset runs its stage but reuses every downstream product",
          "[procedural][generation][cache][dependency]")
{
    DemandFixture fixture;
    MemoryGenerationCacheStore store(CACHE_LIMITS);
    GenerationCoordinator coordinator(store);
    GenerationTrace trace(TRACE_CAPACITY);
    fixture.ConnectedLibrary = LIBRARY_B;
    PublishAll(coordinator, fixture, trace);
    const GenerationStageRecord first = FindRecord(trace, SHARED_SCOPE, CATALOG_STAGE);

    Array<AssemblyModule> modules;
    REQUIRE(TryReadModuleLibraryAsset({fixture.LibraryB.GetData(), fixture.LibraryB.GetSize()}, modules) == true);
    Array<AssemblyModule> reversed;
    for (usize i = modules.GetSize(); i > 0; --i)
    {
        reversed.Add(modules[i - 1]);
    }
    REQUIRE(TryWriteModuleLibraryAsset({reversed.GetData(), reversed.GetSize()}, fixture.LibraryB) == true);
    PublishAll(coordinator, fixture, trace);
    const GenerationStageRecord reordered = FindRecord(trace, SHARED_SCOPE, CATALOG_STAGE);
    // A new revision of the bytes, but the same canonical catalog: the assemblies' keys are unchanged.
    REQUIRE(reordered.Outcome == GenerationStageOutcome::Executed);
    REQUIRE(reordered.Dependencies[0].Revision != first.Dependencies[0].Revision);
    REQUIRE(reordered.Output == first.Output);
    REQUIRE(GetAssemblyOutcome(trace, ROOM_A) == GenerationStageOutcome::CacheHit);
    REQUIRE(GetAssemblyOutcome(trace, ROOM_B) == GenerationStageOutcome::CacheHit);
    RequireScatterReused(trace);
    RequireCleanCook(coordinator, fixture);
}

TEST_CASE("A cached product recorded for another asset revision is discarded and rebuilt",
          "[procedural][generation][cache][dependency]")
{
    DemandFixture fixture;
    MemoryGenerationCacheStore store(CACHE_LIMITS);
    GenerationCoordinator coordinator(store);
    GenerationTrace trace(TRACE_CAPACITY);
    fixture.ConnectedLibrary = LIBRARY_A;
    PublishAll(coordinator, fixture, trace);
    const GenerationStageRecord warm = FindRecord(trace, SHARED_SCOPE, CATALOG_STAGE);
    const GenerationProduct& warmProduct = *coordinator.GetAccepted().FindProduct(SHARED_SCOPE, CATALOG_STAGE);
    const Array<uint8> warmBytes = warmProduct.Bytes;

    // Under the catalog's key, store a well-framed product whose recorded closure names library B, or none.
    const GenerationAssetDependency foreign[] = {
        {
            .Asset = LIBRARY_B,
            .Revision = ComputeGenerationDigest({fixture.LibraryB.GetData(), fixture.LibraryB.GetSize()}),
        },
    };
    SECTION("another asset's revision")
    {
        REQUIRE(TryStoreGenerationProduct(store,
                                          warm.Key,
                                          MODULE_CATALOG_PRODUCT_SCHEMA,
                                          BorrowedView<const GenerationAssetDependency>(foreign),
                                          {warmBytes.GetData(), warmBytes.GetSize()}) == true);
    }
    SECTION("no recorded dependencies")
    {
        REQUIRE(TryStoreGenerationProduct(store,
                                          warm.Key,
                                          MODULE_CATALOG_PRODUCT_SCHEMA,
                                          {warmBytes.GetData(), warmBytes.GetSize()}) == true);
    }
    PublishAll(coordinator, fixture, trace);
    const GenerationStageRecord rebuilt = FindRecord(trace, SHARED_SCOPE, CATALOG_STAGE);
    REQUIRE(rebuilt.Cache == GenerationCacheOutcome::DependencyMismatch);
    REQUIRE(rebuilt.Outcome == GenerationStageOutcome::Executed);
    REQUIRE(rebuilt.IsStored == true);
    REQUIRE(rebuilt.Output == warm.Output);
    RequireCatalogClosure(rebuilt, LIBRARY_A, fixture.LibraryA);
    // The output is unchanged, so the assemblies' keys are too.
    REQUIRE(GetAssemblyOutcome(trace, ROOM_A) == GenerationStageOutcome::CacheHit);
    REQUIRE(GetAssemblyOutcome(trace, ROOM_B) == GenerationStageOutcome::CacheHit);
    RequireCleanCook(coordinator, fixture);
    // The rebuilt entry records the connected revision and is reused from now on.
    PublishAll(coordinator, fixture, trace);
    REQUIRE(FindRecord(trace, SHARED_SCOPE, CATALOG_STAGE).Cache == GenerationCacheOutcome::Hit);
}

TEST_CASE("A connected asset edited while a candidate is pending cannot reach the accepted manifest",
          "[procedural][generation][dependency]")
{
    DemandFixture fixture;
    MemoryGenerationCacheStore store(CACHE_LIMITS);
    GenerationCoordinator coordinator(store);
    GenerationTrace trace(TRACE_CAPACITY);
    fixture.ConnectedLibrary = LIBRARY_B;
    PublishAll(coordinator, fixture, trace);
    const GenerationManifest accepted = coordinator.GetAccepted();

    GenerationCandidate candidate;
    REQUIRE(coordinator.TryBeginCandidate(fixture.GetPlan(), candidate) == GenerationStatus::Success);
    REQUIRE(coordinator.TryRequestScope(fixture.GetPlan(), ROOM_A, trace, candidate) == GenerationStatus::Success);
    // The plan borrows B's bytes; an in-place edit of the same size changes its digest under the pending candidate.
    Array<uint8> editedBytes = fixture.LibraryB;
    EditLibrary(editedBytes, EDIT_OF_B);
    REQUIRE(editedBytes.GetSize() == fixture.LibraryB.GetSize());
    for (usize i = 0; i < editedBytes.GetSize(); ++i)
    {
        fixture.LibraryB[i] = editedBytes[i];
    }
    REQUIRE(coordinator.TryRequestScope(fixture.GetPlan(), ROOM_B, trace, candidate) == GenerationStatus::InvalidInput);
    REQUIRE(candidate.IsScopeReady(ROOM_B) == false);
    REQUIRE(coordinator.TryPublish(candidate) == GenerationStatus::NotReady);
    REQUIRE(coordinator.GetAcceptedRevision() == 1);
    REQUIRE(coordinator.GetAccepted().Digest == accepted.Digest);
}
