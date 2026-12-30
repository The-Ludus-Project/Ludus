#pragma once

// Packed preview of one World Data declaration (WD6). It runs the same WorldDataSession as a game host over the World
// draft, so matches, elements, rows and errors are the runtime's own answers rather than an Editor approximation.

#include "internal/world_data_declaration.h"
#include "internal/world_data_mapping.h"

#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/runtime/world_data/session.hpp>

#include <QByteArray>
#include <QHash>
#include <QList>
#include <QString>

namespace ludus::editor
{
class WorldDataWorld;

/// Presented World transforms by entity key, such as a sequence scrub. Entities without one use the authored pose.
using WorldDataPoses = QHash<QString, foundation::math::Affine3>;

/// Everything one refresh reads. All members are borrowed for the call.
struct WorldDataPreviewInput final
{
    const WorldDataWorld& World;
    /// Identity of the open World. Another World never keeps the records of the previous one.
    const QString& WorldKey;
    const WorldDataEntry& Entry;
    const WorldDataLayout& Layout;
    /// Shader target name, such as `metal`.
    const QString& Target;
    /// Provider of the selected operation, or null.
    runtime::world_data::WorldElementProvider* ProviderOrNull = nullptr;
    /// For geometry projections, Complete includes every extracted feature, even those excluded by a predicate.
    bool ShouldCountFilteredElements = false;
    const WorldDataPoses& Poses;
};

/// One packed record with its owner.
struct WorldDataRow final
{
    /// Stable World key.
    QString Entity;
    /// Hexadecimal element key, empty for Read Component.
    QString Element;
    /// Decoded text of each field in shader order.
    QStringList Values;
};

/// Where a failure is repaired.
enum class WorldDataProblemPlace : foundation::uint8
{
    None,
    Selection,
    Extraction,
    Layout,
    Mapping,
};

/// Last complete version, plus the failure of a newer attempt.
struct WorldDataSnapshot final
{
    /// Whether any version was packed. A failure keeps the last one.
    bool HasRecords = false;
    /// Rises with every changed version of this preview, across declaration edits and Worlds.
    foundation::uint64 Version = 0;
    foundation::int64 MatchedCount = 0;
    foundation::int64 ExtractedCount = 0;
    foundation::int64 OmittedCount = 0;
    foundation::int64 ActiveCount = 0;
    foundation::int64 Capacity = 0;
    foundation::int64 Stride = 0;
    /// Active records only.
    QByteArray Bytes;
    /// Layout digest that packed Bytes.
    QByteArray Key;
    QList<WorldDataField> Fields;
    /// Matched entities of the packed version in ascending key order.
    QStringList Members;
    /// What the current selection matches, before its limit, layout and mapping apply. Empty while it cannot resolve.
    QStringList Matches;
    /// Why the last changed version was packed.
    QString Reason;

    /// Failure of the newest attempt, or empty.
    QString Problem;
    WorldDataProblemPlace Place = WorldDataProblemPlace::None;
    /// Entity and element that need the repair, or empty.
    QString ProblemEntity;
    QString ProblemElement;
};

/// Compiles, extracts and packs one declaration. GUI thread only.
class WorldDataPreview final
{
public:
    WorldDataPreview();
    ~WorldDataPreview();
    WorldDataPreview(const WorldDataPreview&) = delete;
    WorldDataPreview& operator=(const WorldDataPreview&) = delete;

    /// Bring the snapshot up to date with its inputs. Unchanged records keep their version.
    /// @return Whether the snapshot now represents the inputs. A failure keeps the last complete version.
    [[nodiscard]] bool Refresh(const WorldDataPreviewInput& input);
    /// Report a problem that stops packing before extraction, such as an unreadable layout.
    void Fail(WorldDataProblemPlace place, const QString& problem);
    /// Drop every version, for another project or declaration.
    void Reset();
    [[nodiscard]] const WorldDataSnapshot& GetSnapshot() const noexcept
    {
        return mSnapshot;
    }
    /// Decode one active record and name its owner. An index past the active count returns an empty row.
    [[nodiscard]] WorldDataRow GetRow(foundation::int64 index) const;

private:
    struct State;
    [[nodiscard]] bool bindWorld(const WorldDataPreviewInput& input);
    /// List the matches of the selection. A selection that cannot resolve lists none; declare() reports its problem.
    void findMatches(const WorldDataEntry& entry);
    [[nodiscard]] bool declare(const WorldDataPreviewInput& input);
    void acceptRecords(const WorldDataPreviewInput& input);
    void acceptError(const runtime::world_data::WorldDataError& error);

    foundation::UniquePtr<State> mState;
    WorldDataSnapshot mSnapshot;
};
} // namespace ludus::editor
