#pragma once

// Expansion of selected entities into typed elements (WD11). The design is in
// docs/architecture/render-graph-authoring.md#world-data-extraction-pipeline and the host guide in
// docs/development/render-graph-ray-passes.md#expand-entities-into-elements.

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/core.h>

#include <ludus/content/content.h>
#include <ludus/content/identity_records/world_query.h>
#include <ludus/runtime/render_script_staging/world_record.hpp>
#include <ludus/runtime/world_data/source.hpp>

#include <string_view>

namespace ludus::runtime::world_data
{
/// Fields in one element schema.
inline constexpr usize MAX_ELEMENT_FIELDS = 16;
/// Component IDs that one operation declares as revision sources.
inline constexpr usize MAX_ELEMENT_COMPONENTS = 8;
/// Predicates in one element filter.
inline constexpr usize MAX_ELEMENT_PREDICATES = 8;
/// Host bytes that one declaration may need for its elements before filtering.
inline constexpr usize MAX_ELEMENT_STORAGE_BYTES = usize{64} * 1024 * 1024;

/// Space in which columns and predicates read point and direction fields.
enum class WorldElementSpace : uint8
{
    Local, ///< The source entity's own space. Columns declare space `Local`.
    World, ///< Presented World space. Columns declare space `World`.
};

/// How an element field follows its source entity.
enum class WorldElementFieldKind : uint8
{
    Value, ///< Passed through unchanged, whatever its unit. A length does not follow the entity's scale.
    Point, ///< Three floating-point lanes in metres, unit `m`. Follows translation, rotation and scale.
    /// Three floating-point lanes of unit length without a unit. Follows rotation only. The entity's pose must
    /// not mirror, shear or scale unevenly.
    Direction,
};

/// One field of an element schema.
struct WorldElementField final
{
    /// Name, type, lanes, unit and space that the provider writes. A point or direction has space `Local`.
    render_script_staging::WorldRecordInput Input{};
    /// How the field follows the source entity.
    WorldElementFieldKind Kind = WorldElementFieldKind::Value;
};

/// One way in which a provider expands an entity, for example into the boundaries of a screen.
struct WorldElementOperation final
{
    /// Stable operation ID, unique within the provider.
    std::string_view Id = "";
    /// ID of the geometry that the operation accepts.
    std::string_view InputDomain = "";
    /// ID of the element schema.
    std::string_view ElementType = "";
    /// One to MAX_ELEMENT_FIELDS fields. Their lanes are written in this order.
    BorrowedView<const WorldElementField> Fields;
    /// Components whose edits, on the source or on a dependency, can change the elements.
    // Designated initializers may leave this out, which -Wmissing-designated-field-initializers otherwise reports.
    // NOLINTNEXTLINE(readability-redundant-member-init)
    BorrowedView<const std::string_view> Components{};
    /// Positive bound on the elements of one source.
    usize MaxElements = 0;
    /// Whether AddOmission reports every part of the domain that the operation leaves out.
    bool CanProveCoverage = false;
};

/// What a provider knows about one source before it expands it.
struct WorldElementInspection final
{
    /// Digest of everything that determines the source's local elements, dependencies and omissions. Exclude
    /// the source's own pose, because the session applies it. Different contents must never share a revision.
    content::Digest Revision{};
    /// Upper bound on the elements that Extract adds for this revision.
    usize MaxElements = 0;
};

/// Receives the elements of one source. A refused call fails the whole extraction.
class WorldElementWriter
{
public:
    /// Add one element. Elements keep the order of these calls.
    /// @param key Stable key, unique within the source. Derive it from what generated the element, such as a
    /// digest of an operand, copy and side, and never from its position in the order.
    /// @param lanes Finite values of all fields, in schema order.
    /// @return False when the element is invalid, exceeds the inspected bound, or memory is exhausted. Stop then.
    [[nodiscard]] virtual bool TryAdd(const content::Digest& key,
                                      BorrowedView<const render_script_staging::HostValue> lanes) noexcept = 0;
    /// Name another entity that the elements were derived from, such as a cutter. A later change to it inspects
    /// the source again. Also name every scene ancestor of it that can move it relative to the source.
    /// @param entity Stable key.
    /// @return False when memory is exhausted. Stop then.
    [[nodiscard]] virtual bool TryAddDependency(std::string_view entity) noexcept = 0;
    /// Report the key of a possible element that now coincides with another one, so that both share an element with a
    /// key of its own. A saved subset that names a merged key fails as ambiguous instead of missing.
    /// @param key Key that the element has while it is separate. Never add an element with the same key.
    /// @return False when memory is exhausted. Stop then.
    [[nodiscard]] virtual bool TryAddMerged(const content::Digest& key) noexcept = 0;
    /// Report one part of the source's domain that the operation cannot represent, such as a curved side.
    virtual void AddOmission() noexcept = 0;

protected:
    /// Owned by the session.
    ~WorldElementWriter() = default;
};

/// Expands entities into elements in their own space.
///
/// The session calls it on the owner thread, only inside Activate, Replace and Present. Answers must describe
/// the same World state as the WorldDataSource of the session, and must not call back into the session.
class WorldElementProvider
{
public:
    /// List the supported operations. Keep the list and its text unchanged while a session uses the provider.
    [[nodiscard]] virtual BorrowedView<const WorldElementOperation> GetOperations() const noexcept = 0;
    /// Describe one source without expanding it.
    /// @param operation Index in GetOperations.
    /// @param entity Stable key of the source.
    /// @param outInspection Revision and bound. Ignored on failure.
    /// @return Ready, also for a source without elements. Unsupported when this entity's geometry has no such
    /// operation, or Unresolved when the entity or one of its operands is missing.
    [[nodiscard]] virtual WorldDataStatus
    Inspect(usize operation, std::string_view entity, WorldElementInspection& outInspection) noexcept = 0;
    /// Write the elements of one source in a deterministic order that survives rigid motion.
    /// @param operation Index in GetOperations.
    /// @param entity Stable key of the source.
    /// @param inoutWriter Receives elements, dependencies and omissions.
    /// @return As Inspect, or InvalidValue when the source cannot be evaluated.
    [[nodiscard]] virtual WorldDataStatus
    Extract(usize operation, std::string_view entity, WorldElementWriter& inoutWriter) noexcept = 0;

protected:
    /// Owned and destroyed by the host.
    ~WorldElementProvider() = default;
};

/// Identity of one element. Text is borrowed.
struct WorldElementId final
{
    /// Stable key of the source entity.
    std::string_view Entity = "";
    /// Key that the provider gave the element.
    content::Digest Key{};
};

/// Comparison of one lane with a constant.
enum class WorldElementComparison : uint8
{
    Equal,        ///< Lane == Value.
    NotEqual,     ///< Lane != Value.
    Less,         ///< Lane < Value.
    LessEqual,    ///< Lane <= Value.
    Greater,      ///< Lane > Value.
    GreaterEqual, ///< Lane >= Value.
};

/// Keeps an element when one of its lanes compares true. It reads the transformed value.
struct WorldElementPredicate final
{
    /// Field name in the element schema.
    std::string_view Field = "";
    /// Zero-based lane.
    usize Lane = 0;
    /// Comparison to apply.
    WorldElementComparison Comparison = WorldElementComparison::Equal;
    /// Finite constant in the field's unit.
    foundation::float64 Value = 0;
};

/// Chooses which extracted elements become rows. It never changes the World or its visibility.
struct WorldElementFilter final
{
    /// Up to MAX_ELEMENT_PREDICATES predicates. An element must pass all of them.
    // Designated initializers may leave this out, which -Wmissing-designated-field-initializers otherwise reports.
    // NOLINTNEXTLINE(readability-redundant-member-init)
    BorrowedView<const WorldElementPredicate> Predicates{};
    /// Saved elements to keep when HasSubset is true. Extraction fails with Unresolved while one is missing.
    // Designated initializers may leave this out, which -Wmissing-designated-field-initializers otherwise reports.
    // NOLINTNEXTLINE(readability-redundant-member-init)
    BorrowedView<const WorldElementId> Subset{};
    /// Whether to keep only Subset. An empty subset keeps nothing.
    bool HasSubset = false;
};

/// Whether a declaration tolerates parts that the operation cannot represent.
enum class WorldElementCoverage : uint8
{
    Complete, ///< Fail with Incomplete when a source reports an omission. Needs CanProveCoverage.
    Partial,  ///< Publish the remaining elements and their OmittedCount.
};

/// Expansion between selection and packing. Without a provider each entity is one row.
///
/// Text and views are borrowed for the declaring call only.
struct WorldElementPlan final
{
    /// Provider to expand with, or null. Keep it alive until Replace, Activate or destruction.
    WorldElementProvider* ProviderOrNull = nullptr;
    /// Operation ID in GetOperations.
    std::string_view Operation = "";
    /// Input domain that the author chose. It must match the operation.
    std::string_view InputDomain = "";
    /// Element schema that the author chose. It must match the operation.
    std::string_view ElementType = "";
    /// Space of the point and direction fields that columns and predicates read.
    WorldElementSpace Space = WorldElementSpace::World;
    /// Treatment of reported omissions.
    WorldElementCoverage Coverage = WorldElementCoverage::Complete;
    /// Number of rows to accept after filtering. The query has its own cardinality for entities.
    content::identity_records::WorldQueryCardinality Cardinality =
        content::identity_records::WorldQueryCardinality::Array;
    /// Positive bound on the extracted elements of all sources, checked before any source is expanded. A filter
    /// that discards elements does not relax it. The layout's capacity bounds the rows that remain.
    usize MaxElements = 0;
    /// Elements to keep.
    WorldElementFilter Filter{};
};

/// Identity of one row in an expanded version.
struct WorldElementRow final
{
    /// Index of the source entity in WorldDataRecords::Members.
    usize Member = 0;
    /// Key that the provider gave the element.
    content::Digest Key{};
};

/// Element that a version no longer has.
struct WorldRemovedElement final
{
    /// Stable key of the source entity.
    content::ResourceId Entity{};
    /// Key that the provider gave the element.
    content::Digest Key{};
};
} // namespace ludus::runtime::world_data
