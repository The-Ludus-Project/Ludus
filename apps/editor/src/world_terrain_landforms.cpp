#include "internal/world_terrain_landforms.h"

#include "internal/world_terrain.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/math/scalar.hpp>

#include <QJsonArray>
#include <QJsonValue>

namespace ludus::editor
{
namespace
{
namespace math = foundation::math;
namespace terrain = content::terrain;
using foundation::BorrowedView;
using foundation::float32;
using foundation::float64;
using foundation::int32;
using foundation::Move;
using foundation::uint32;
using foundation::usize;

constexpr QLatin1StringView GUIDES_FIELD("guides");
constexpr QLatin1StringView NEXT_ID_FIELD("nextId");
constexpr QLatin1StringView ID_FIELD("id");
constexpr QLatin1StringView KIND_FIELD("kind");
constexpr QLatin1StringView POINTS_FIELD("points");
constexpr QLatin1StringView WIDTH_FIELD("width");
constexpr QLatin1StringView RELIEF_FIELD("relief");
constexpr QLatin1StringView FALLOFF_FIELD("falloff");
constexpr QLatin1StringView VARIATION_FIELD("variation");
constexpr QLatin1StringView SEED_FIELD("seed");
constexpr QLatin1StringView LOCKS_FIELD("locks");
constexpr QLatin1StringView POSITION_FIELD("position");
constexpr QLatin1StringView RADIUS_FIELD("radius");
constexpr qsizetype PAYLOAD_FIELDS = 2;
constexpr qsizetype GUIDE_FIELDS = 9;
constexpr qsizetype LOCK_FIELDS = 3;
/// Decimals of heights and positions in messages.
constexpr int32 METRE_DECIMALS = 2;
/// Smallest radius of a pass that a repair proposes.
constexpr float32 SMALLEST_PASS_RADIUS_METRES = 0.25F;
/// Straight pieces of a lock's circle.
constexpr int32 LOCK_CIRCLE_PIECES = 24;
/// A section reaches this many times past the guide's footprint on each side.
constexpr float32 SECTION_REACH = 1.25F;
/// Fewest cells on each side of the point in a section.
constexpr float32 SMALLEST_SECTION_CELLS = 4;
constexpr int32 PERCENT = 100;

struct KindName final
{
    terrain::TerrainLandformKind Kind;
    /// Stored spelling and list label.
    QLatin1StringView Name;
};

constexpr KindName KIND_NAMES[] = {
    {terrain::TerrainLandformKind::Ridge, QLatin1StringView("Ridge")},
    {terrain::TerrainLandformKind::Valley, QLatin1StringView("Valley")},
    {terrain::TerrainLandformKind::Basin, QLatin1StringView("Basin")},
    {terrain::TerrainLandformKind::Plateau, QLatin1StringView("Plateau")},
};

[[nodiscard]] QString GetKindName(terrain::TerrainLandformKind kind)
{
    for (const KindName& entry : KIND_NAMES)
    {
        if (entry.Kind == kind)
        {
            return entry.Name;
        }
    }
    return {};
}

[[nodiscard]] bool ReadKind(const QJsonValue& value, terrain::TerrainLandformKind& outKind)
{
    for (const KindName& entry : KIND_NAMES)
    {
        if (value.toString() == entry.Name)
        {
            outKind = entry.Kind;
            return true;
        }
    }
    return false;
}

[[nodiscard]] QString FormatMetres(float32 metres)
{
    return QString::number(static_cast<float64>(metres), 'f', METRE_DECIMALS);
}

[[nodiscard]] QString FormatPosition(math::Vector2 positionMesh)
{
    return QStringLiteral("(%1, %2)").arg(FormatMetres(positionMesh.X), FormatMetres(positionMesh.Y));
}

[[nodiscard]] bool ReadNumber(const QJsonValue& value, float32& outNumber)
{
    if (value.isDouble() == false)
    {
        return false;
    }
    outNumber = static_cast<float32>(value.toDouble());
    return math::IsFinite(outNumber);
}

[[nodiscard]] math::Vector2 GetHalfExtent(const QJsonObject& recipe)
{
    return {static_cast<float32>(recipe.value(QStringLiteral("width")).toDouble() * 0.5),
            static_cast<float32>(recipe.value(QStringLiteral("depth")).toDouble() * 0.5)};
}

[[nodiscard]] bool IsInside(math::Vector2 positionMesh, math::Vector2 halfExtentMesh)
{
    return math::Abs(positionMesh.X) <= halfExtentMesh.X && math::Abs(positionMesh.Y) <= halfExtentMesh.Y;
}

[[nodiscard]] bool ReadPosition(const QJsonValue& value, math::Vector2& outPositionMesh)
{
    const QJsonArray pair = value.toArray();
    return pair.size() == 2 && ReadNumber(pair[0], outPositionMesh.X) == true &&
           ReadNumber(pair[1], outPositionMesh.Y) == true;
}

[[nodiscard]] QJsonArray WritePosition(math::Vector2 positionMesh)
{
    return {static_cast<float64>(positionMesh.X), static_cast<float64>(positionMesh.Y)};
}

/// Read the shape of one guide; ranges are checked afterwards.
[[nodiscard]] bool ReadGuide(const QJsonValue& value, TerrainLandform& outGuide)
{
    const QJsonObject saved = value.toObject();
    outGuide.Id = saved.value(ID_FIELD).toInt(0);
    outGuide.Seed = saved.value(SEED_FIELD).toInt(-1);
    if (saved.size() != GUIDE_FIELDS || outGuide.Id <= 0 || outGuide.Seed < 0 ||
        ReadKind(saved.value(KIND_FIELD), outGuide.Kind) == false || saved.value(POINTS_FIELD).isArray() == false ||
        saved.value(LOCKS_FIELD).isArray() == false ||
        ReadNumber(saved.value(WIDTH_FIELD), outGuide.WidthMetres) == false ||
        ReadNumber(saved.value(RELIEF_FIELD), outGuide.ReliefMetres) == false ||
        ReadNumber(saved.value(FALLOFF_FIELD), outGuide.FalloffMetres) == false ||
        ReadNumber(saved.value(VARIATION_FIELD), outGuide.Variation) == false)
    {
        return false;
    }
    for (const QJsonValue point : saved.value(POINTS_FIELD).toArray())
    {
        math::Vector2 positionMesh;
        if (ReadPosition(point, positionMesh) == false)
        {
            return false;
        }
        outGuide.PointsMesh.append(positionMesh);
    }
    for (const QJsonValue entry : saved.value(LOCKS_FIELD).toArray())
    {
        const QJsonObject savedLock = entry.toObject();
        terrain::TerrainLandformLock lock;
        if (savedLock.size() != LOCK_FIELDS ||
            ReadPosition(savedLock.value(POSITION_FIELD), lock.PositionMetres) == false ||
            ReadNumber(savedLock.value(RADIUS_FIELD), lock.RadiusMetres) == false ||
            ReadNumber(savedLock.value(RELIEF_FIELD), lock.ReliefMetres) == false)
        {
            return false;
        }
        outGuide.LocksMesh.append(lock);
    }
    return true;
}

/// The field of a readable guide that is out of range and how to change it; empty when every field is valid.
[[nodiscard]] QString DescribeInvalidGuide(const TerrainLandform& guide, math::Vector2 halfExtentMesh)
{
    const QString name = GetTerrainLandformName(guide);
    const bool isOutline = terrain::IsTerrainLandformOutline(guide.Kind);
    const usize fewest =
        isOutline == true ? terrain::MIN_TERRAIN_LANDFORM_OUTLINE_POINTS : terrain::MIN_TERRAIN_LANDFORM_PATH_POINTS;
    const usize points = static_cast<usize>(guide.PointsMesh.size());
    if (points < fewest || points > terrain::MAX_TERRAIN_LANDFORM_POINTS)
    {
        return QStringLiteral("Give %1 from %2 to %3 controls.")
            .arg(name)
            .arg(fewest)
            .arg(terrain::MAX_TERRAIN_LANDFORM_POINTS);
    }
    for (qsizetype index = 0; index < guide.PointsMesh.size(); ++index)
    {
        if (IsInside(guide.PointsMesh[index], halfExtentMesh) == false)
        {
            return QStringLiteral("Keep control %1 of %2 inside the terrain.").arg(index + 1).arg(name);
        }
        const qsizetype next = (index + 1) % guide.PointsMesh.size();
        if ((next != 0 || isOutline == true) && guide.PointsMesh[index] == guide.PointsMesh[next])
        {
            return QStringLiteral("Controls %1 and %2 of %3 are at one place. Move or remove one of them.")
                .arg(index + 1)
                .arg(next + 1)
                .arg(name);
        }
    }
    if (static_cast<usize>(guide.LocksMesh.size()) > terrain::MAX_TERRAIN_LANDFORM_LOCKS)
    {
        return QStringLiteral("Keep at most %1 locks on %2.").arg(terrain::MAX_TERRAIN_LANDFORM_LOCKS).arg(name);
    }
    for (qsizetype index = 0; index < guide.LocksMesh.size(); ++index)
    {
        if (IsInside(guide.LocksMesh[index].PositionMetres, halfExtentMesh) == false)
        {
            return QStringLiteral("Keep lock %1 of %2 inside the terrain.").arg(index + 1).arg(name);
        }
    }
    // The views borrow from this copy.
    TerrainLandformSettings settings;
    settings.Guides.append(guide);
    const TerrainLandformViews views(settings);
    if (terrain::AreTerrainLandformGuidesValid(views.Get()) == false)
    {
        return QStringLiteral("Give %1 a relief above 0 to %2 m, a width and falloff from 0 to %3 m, a variation from "
                              "0 to 1, and locks with a radius above 0 to %3 m and a relief from −%2 to %2 m.")
            .arg(name)
            .arg(static_cast<float64>(terrain::MAX_TERRAIN_LANDFORM_RELIEF_METRES))
            .arg(static_cast<float64>(terrain::MAX_TERRAIN_LANDFORM_REACH_METRES));
    }
    return {};
}

/// The problem and the next step for one conflict. Controls and locks are numbered from one, as the panel lists them.
[[nodiscard]] QString DescribeConflict(const TerrainLandformSettings& settings,
                                       const terrain::TerrainLandformConflict& conflict)
{
    const auto getName = [&](uint32 guide) -> QString {
        return guide < static_cast<usize>(settings.Guides.size())
                   ? GetTerrainLandformName(settings.Guides[static_cast<qsizetype>(guide)])
                   : QString{};
    };
    const QString name = getName(conflict.Guide);
    const QString other = getName(conflict.OtherGuide);
    const QString position = FormatPosition(conflict.PositionMetres);
    switch (conflict.Kind)
    {
        case terrain::TerrainLandformConflictKind::None:
            break;
        case terrain::TerrainLandformConflictKind::OutlineCrossesItself:
            return QStringLiteral("%1 crosses itself at %2, between controls %3 and %4. Move those controls so that "
                                  "the outline goes around one area.")
                .arg(name, position)
                .arg(conflict.Item + 1)
                .arg(conflict.OtherItem + 1);
        case terrain::TerrainLandformConflictKind::RidgeCrossesValley:
            return QStringLiteral("%1 and %2 cross at %3: one asks for %4 m and the other for %5 m. Lock a pass there, "
                                  "or move one of them.")
                .arg(name, other, position, FormatMetres(conflict.ValueMetres), FormatMetres(conflict.LimitMetres));
        case terrain::TerrainLandformConflictKind::LockOffGuide:
            return QStringLiteral(
                       "%1 passes %2 m from its lock %3, outside the lock's %4 m radius. Lead the guide back "
                       "through the lock, or remove the lock.")
                .arg(name, FormatMetres(conflict.ValueMetres))
                .arg(conflict.Item + 1)
                .arg(FormatMetres(conflict.LimitMetres));
        case terrain::TerrainLandformConflictKind::LocksDisagree:
            return QStringLiteral("Lock %1 of %2 holds %3 m where lock %4 of %5 holds %6 m. Give both one relief, or "
                                  "move them apart.")
                .arg(conflict.Item + 1)
                .arg(name, FormatMetres(conflict.LimitMetres))
                .arg(conflict.OtherItem + 1)
                .arg(other, FormatMetres(conflict.ValueMetres));
    }
    return QStringLiteral("The landform guides could not be applied. Undo the last guide edit and try again.");
}

[[nodiscard]] bool HasConflict(const TerrainLandformSettings& settings, terrain::TerrainLandformConflict& outConflict)
{
    const TerrainLandformViews views(settings);
    return terrain::FindTerrainLandformConflict(views.Get(), outConflict);
}

/// Whether a candidate still fails in the way a repair was meant to resolve.
[[nodiscard]] bool HasSameConflict(const TerrainLandformSettings& settings,
                                   const terrain::TerrainLandformConflict& conflict)
{
    terrain::TerrainLandformConflict next;
    return HasConflict(settings, next) == true && next.Kind == conflict.Kind && next.Guide == conflict.Guide &&
           next.OtherGuide == conflict.OtherGuide && next.Item == conflict.Item && next.OtherItem == conflict.OtherItem;
}

[[nodiscard]] bool UntangleOutline(TerrainLandformSettings& inoutSettings,
                                   const terrain::TerrainLandformConflict& conflict,
                                   TerrainRepair& outRepair)
{
    TerrainLandform& guide = inoutSettings.Guides[static_cast<qsizetype>(conflict.Guide)];
    qsizetype first = static_cast<qsizetype>(conflict.Item) + 1;
    qsizetype last = static_cast<qsizetype>(conflict.OtherItem);
    outRepair.Action = QStringLiteral("Untangle %1").arg(GetTerrainLandformName(guide));
    outRepair.Consequence = QStringLiteral("Controls %1 to %2 of %3 are visited in the opposite order. No control "
                                           "moves.")
                                .arg(first + 1)
                                .arg(last + 1)
                                .arg(GetTerrainLandformName(guide));
    while (first < last)
    {
        guide.PointsMesh.swapItemsAt(first, last);
        ++first;
        --last;
    }
    return true;
}

[[nodiscard]] bool LockPass(TerrainLandformSettings& inoutSettings,
                            const terrain::TerrainLandformConflict& conflict,
                            TerrainRepair& outRepair)
{
    TerrainLandform& ridge = inoutSettings.Guides[static_cast<qsizetype>(conflict.Guide)];
    const TerrainLandform& valley = inoutSettings.Guides[static_cast<qsizetype>(conflict.OtherGuide)];
    if (static_cast<usize>(ridge.LocksMesh.size()) >= terrain::MAX_TERRAIN_LANDFORM_LOCKS)
    {
        return false;
    }
    // Cover the whole ridge along the valley, so its floor passes without a sill.
    float32 radius = math::Clamp(math::Max((ridge.WidthMetres * 0.5F) + ridge.FalloffMetres, valley.WidthMetres * 0.5F),
                                 SMALLEST_PASS_RADIUS_METRES,
                                 terrain::MAX_TERRAIN_LANDFORM_REACH_METRES);
    ridge.LocksMesh.append(
    {
        .PositionMetres = conflict.PositionMetres,
        .RadiusMetres = radius,
        .ReliefMetres = conflict.LimitMetres,
    });
    // A nearby lock at another relief limits how wide the pass can be.
    terrain::TerrainLandformConflict next;
    while (HasConflict(inoutSettings, next) == true && next.Kind == terrain::TerrainLandformConflictKind::LocksDisagree)
    {
        radius *= 0.5F;
        if (radius < SMALLEST_PASS_RADIUS_METRES)
        {
            return false;
        }
        ridge.LocksMesh.last().RadiusMetres = radius;
    }
    outRepair.Action = QStringLiteral("Lock a pass in %1").arg(GetTerrainLandformName(ridge));
    outRepair.Consequence =
        QStringLiteral("%1 gets a lock at %2 that holds the floor of %3, %4 m, within %5 m. Neither guide moves.")
            .arg(GetTerrainLandformName(ridge),
                 FormatPosition(conflict.PositionMetres),
                 GetTerrainLandformName(valley),
                 FormatMetres(conflict.LimitMetres),
                 FormatMetres(radius));
    return true;
}

[[nodiscard]] bool RejoinLock(TerrainLandformSettings& inoutSettings,
                              const terrain::TerrainLandformConflict& conflict,
                              TerrainRepair& outRepair)
{
    TerrainLandform& guide = inoutSettings.Guides[static_cast<qsizetype>(conflict.Guide)];
    const TerrainLandform original = guide;
    const QString name = GetTerrainLandformName(guide);
    if (static_cast<usize>(guide.PointsMesh.size()) < terrain::MAX_TERRAIN_LANDFORM_POINTS)
    {
        const qsizetype control = InsertTerrainLandformControl(guide, conflict.PositionMetres);
        terrain::TerrainLandformConflict next;
        if (HasConflict(inoutSettings, next) == false || next.Guide != conflict.Guide ||
            next.Kind == terrain::TerrainLandformConflictKind::LockOffGuide)
        {
            outRepair.Action = QStringLiteral("Lead %1 through lock %2").arg(name).arg(conflict.Item + 1);
            outRepair.Consequence = QStringLiteral("%1 gets control %2 at the lock, %3. The lock and the other "
                                                   "controls stay where they are.")
                                        .arg(name)
                                        .arg(control + 1)
                                        .arg(FormatPosition(conflict.PositionMetres));
            return true;
        }
        guide = original;
    }
    guide.LocksMesh.removeAt(static_cast<qsizetype>(conflict.Item));
    outRepair.Action = QStringLiteral("Remove lock %1 of %2").arg(conflict.Item + 1).arg(name);
    outRepair.Consequence = QStringLiteral("Lock %1 of %2 is deleted, so its ground follows the guides again.")
                                .arg(conflict.Item + 1)
                                .arg(name);
    return true;
}

[[nodiscard]] bool AlignLocks(TerrainLandformSettings& inoutSettings,
                              const terrain::TerrainLandformConflict& conflict,
                              TerrainRepair& outRepair)
{
    TerrainLandform& guide = inoutSettings.Guides[static_cast<qsizetype>(conflict.Guide)];
    guide.LocksMesh[static_cast<qsizetype>(conflict.Item)].ReliefMetres = conflict.ValueMetres;
    outRepair.Action = QStringLiteral("Hold lock %1 of %2 at %3 m")
                           .arg(conflict.Item + 1)
                           .arg(GetTerrainLandformName(guide), FormatMetres(conflict.ValueMetres));
    outRepair.Consequence =
        QStringLiteral("The relief of lock %1 of %2 changes from %3 m to %4 m.")
            .arg(conflict.Item + 1)
            .arg(GetTerrainLandformName(guide), FormatMetres(conflict.LimitMetres), FormatMetres(conflict.ValueMetres));
    return true;
}

/// Columns of a row-major mesh whose rows share one Z.
[[nodiscard]] qsizetype CountColumns(const QList<math::Vector3>& positionsMesh)
{
    qsizetype columns = 0;
    while (columns < positionsMesh.size() && positionsMesh[columns].Z == positionsMesh.first().Z)
    {
        ++columns;
    }
    return columns;
}

/// Row-major heights with the ground positions they belong to.
class HeightSampler final
{
public:
    explicit HeightSampler(const QList<math::Vector3>& positionsMesh)
        : mPositions(positionsMesh), mColumns(CountColumns(positionsMesh)),
          mRows(mColumns == 0 ? 0 : positionsMesh.size() / mColumns)
    {
    }

    [[nodiscard]] bool IsValid() const
    {
        return mColumns >= 2 && mRows >= 2 && mPositions.size() == mColumns * mRows;
    }

    [[nodiscard]] math::Vector2 GetMinimum() const
    {
        return {mPositions.first().X, mPositions.first().Z};
    }

    [[nodiscard]] math::Vector2 GetMaximum() const
    {
        return {mPositions.last().X, mPositions.last().Z};
    }

    [[nodiscard]] float32 GetSpacing() const
    {
        return math::Max(mPositions[1].X - mPositions.first().X, mPositions[mColumns].Z - mPositions.first().Z);
    }

    /// Height on the drawn triangles, whose diagonals join column + 1 to row + 1; clamped to the border.
    /// @param getHeight Height of a sample index.
    template <typename HeightFunction>
    [[nodiscard]] float32 Sample(math::Vector2 positionMesh, const HeightFunction& getHeight) const
    {
        const math::Vector2 minimumMesh = GetMinimum();
        const math::Vector2 maximumMesh = GetMaximum();
        const float32 column =
            math::Clamp((positionMesh.X - minimumMesh.X) / (maximumMesh.X - minimumMesh.X), 0.0F, 1.0F) *
            static_cast<float32>(mColumns - 1);
        const float32 row =
            math::Clamp((positionMesh.Y - minimumMesh.Y) / (maximumMesh.Y - minimumMesh.Y), 0.0F, 1.0F) *
            static_cast<float32>(mRows - 1);
        const qsizetype cellColumn = math::Min(static_cast<qsizetype>(column), mColumns - 2);
        const qsizetype cellRow = math::Min(static_cast<qsizetype>(row), mRows - 2);
        const float32 u = column - static_cast<float32>(cellColumn);
        const float32 v = row - static_cast<float32>(cellRow);
        const qsizetype corner = (cellRow * mColumns) + cellColumn;
        const float32 right = getHeight(corner + 1);
        const float32 below = getHeight(corner + mColumns);
        if (u + v <= 1)
        {
            const float32 origin = getHeight(corner);
            return origin + (u * (right - origin)) + (v * (below - origin));
        }
        const float32 far = getHeight(corner + mColumns + 1);
        return far + ((1 - u) * (below - far)) + ((1 - v) * (right - far));
    }

    [[nodiscard]] math::Vector3 Drape(math::Vector2 positionMesh) const
    {
        const float32 height =
            Sample(positionMesh, [this](qsizetype sample) -> float32 { return mPositions[sample].Y; });
        return {positionMesh.X, height, positionMesh.Y};
    }

private:
    const QList<math::Vector3>& mPositions;
    qsizetype mColumns;
    qsizetype mRows;
};

/// Append a segment draped at the terrain's own resolution, without its first point.
void AppendDrapedSegment(const HeightSampler& sampler,
                         math::Vector2 startMesh,
                         math::Vector2 endMesh,
                         QList<math::Vector3>& outLineMesh)
{
    const int32 pieces =
        math::Max(1,
                  static_cast<int32>(
                      math::Ceil(static_cast<float64>(math::Distance(startMesh, endMesh) / sampler.GetSpacing()))));
    for (int32 piece = 1; piece <= pieces; ++piece)
    {
        const float32 along = static_cast<float32>(piece) / static_cast<float32>(pieces);
        outLineMesh.append(sampler.Drape(math::Lerp(startMesh, endMesh, along)));
    }
}

[[nodiscard]] QString DescribeSample(const TerrainLandformSettings& settings,
                                     const terrain::TerrainLandformSample& sample)
{
    const auto getName = [&](uint32 guide) -> QString {
        return GetTerrainLandformName(settings.Guides[static_cast<qsizetype>(guide)]);
    };
    QStringList parts;
    if (sample.RaisingGuide != terrain::TERRAIN_LANDFORM_NONE)
    {
        parts.append(QStringLiteral("%1 raises the ground %2 m.")
                         .arg(getName(sample.RaisingGuide), FormatMetres(sample.RaisedMetres)));
    }
    if (sample.LoweringGuide != terrain::TERRAIN_LANDFORM_NONE)
    {
        parts.append(QStringLiteral("%1 lowers the ground %2 m.")
                         .arg(getName(sample.LoweringGuide), FormatMetres(sample.LoweredMetres)));
    }
    if (sample.LockGuide != terrain::TERRAIN_LANDFORM_NONE)
    {
        const terrain::TerrainLandformLock& lock =
            settings.Guides[static_cast<qsizetype>(sample.LockGuide)].LocksMesh[static_cast<qsizetype>(sample.Lock)];
        parts.append(QStringLiteral("Lock %1 of %2 holds %3 m here at %4% strength.")
                         .arg(sample.Lock + 1)
                         .arg(getName(sample.LockGuide), FormatMetres(lock.ReliefMetres))
                         .arg(qRound(sample.LockWeight * PERCENT)));
    }
    return parts.isEmpty() == true ? QStringLiteral("No guide reaches this point.") : parts.join(QLatin1Char(' '));
}
} // namespace

TerrainLandformViews::TerrainLandformViews(const TerrainLandformSettings& settings)
{
    mGuides.reserve(settings.Guides.size());
    for (const TerrainLandform& guide : settings.Guides)
    {
        terrain::TerrainLandformGuide view;
        view.Kind = guide.Kind;
        view.PointsMetres = {guide.PointsMesh.constData(), static_cast<usize>(guide.PointsMesh.size())};
        view.WidthMetres = guide.WidthMetres;
        view.ReliefMetres = guide.ReliefMetres;
        view.FalloffMetres = guide.FalloffMetres;
        view.Variation = guide.Variation;
        view.Seed = static_cast<uint32>(guide.Seed);
        view.Locks = {guide.LocksMesh.constData(), static_cast<usize>(guide.LocksMesh.size())};
        mGuides.append(view);
    }
}

BorrowedView<const terrain::TerrainLandformGuide> TerrainLandformViews::Get() const noexcept
{
    return {mGuides.constData(), static_cast<usize>(mGuides.size())};
}

bool ReadTerrainLandforms(const QJsonObject& recipe, TerrainLandformSettings& outSettings, QString& outError)
{
    TerrainLandformSettings settings;
    if (recipe.contains(TERRAIN_LANDFORMS_FIELD) == false)
    {
        outSettings = Move(settings);
        return true;
    }
    const QJsonObject saved = recipe.value(TERRAIN_LANDFORMS_FIELD).toObject();
    const QJsonArray guides = saved.value(GUIDES_FIELD).toArray();
    settings.NextId = saved.value(NEXT_ID_FIELD).toInt(0);
    if (saved.size() != PAYLOAD_FIELDS || guides.isEmpty() == true || settings.NextId <= 0)
    {
        outError = QStringLiteral("These landform guides cannot be read. Open the World in a compatible editor.");
        return false;
    }
    if (static_cast<usize>(guides.size()) > terrain::MAX_TERRAIN_LANDFORM_GUIDES)
    {
        outError = QStringLiteral("Keep at most %1 landform guides. Remove one to add another.")
                       .arg(terrain::MAX_TERRAIN_LANDFORM_GUIDES);
        return false;
    }
    const math::Vector2 halfExtentMesh = GetHalfExtent(recipe);
    for (const QJsonValue value : guides)
    {
        TerrainLandform guide;
        if (ReadGuide(value, guide) == false)
        {
            outError = QStringLiteral("Landform guide %1 of %2 cannot be read. Open the World in a compatible editor.")
                           .arg(settings.Guides.size() + 1)
                           .arg(guides.size());
            return false;
        }
        bool isKnownId = guide.Id >= settings.NextId;
        for (const TerrainLandform& earlier : settings.Guides)
        {
            isKnownId = isKnownId == true || earlier.Id == guide.Id;
        }
        if (isKnownId == true)
        {
            outError = QStringLiteral("Landform guide number %1 is used twice. Open the World in a compatible editor.")
                           .arg(guide.Id);
            return false;
        }
        const QString problem = DescribeInvalidGuide(guide, halfExtentMesh);
        if (problem.isEmpty() == false)
        {
            outError = problem;
            return false;
        }
        settings.Guides.append(Move(guide));
    }
    outSettings = Move(settings);
    return true;
}

void WriteTerrainLandforms(const TerrainLandformSettings& settings, QJsonObject& inoutRecipe)
{
    if (settings.Guides.isEmpty() == true)
    {
        inoutRecipe.remove(TERRAIN_LANDFORMS_FIELD);
        SetTerrainRecipeVersion(inoutRecipe);
        return;
    }
    QJsonArray guides;
    for (const TerrainLandform& guide : settings.Guides)
    {
        QJsonArray points;
        for (const math::Vector2 positionMesh : guide.PointsMesh)
        {
            points.append(WritePosition(positionMesh));
        }
        QJsonArray locks;
        for (const terrain::TerrainLandformLock& lock : guide.LocksMesh)
        {
            locks.append(QJsonObject{{POSITION_FIELD, WritePosition(lock.PositionMetres)},
                                     {RADIUS_FIELD, static_cast<float64>(lock.RadiusMetres)},
                                     {RELIEF_FIELD, static_cast<float64>(lock.ReliefMetres)}});
        }
        guides.append(QJsonObject{{ID_FIELD, guide.Id},
                                  {KIND_FIELD, GetKindName(guide.Kind)},
                                  {POINTS_FIELD, points},
                                  {WIDTH_FIELD, static_cast<float64>(guide.WidthMetres)},
                                  {RELIEF_FIELD, static_cast<float64>(guide.ReliefMetres)},
                                  {FALLOFF_FIELD, static_cast<float64>(guide.FalloffMetres)},
                                  {VARIATION_FIELD, static_cast<float64>(guide.Variation)},
                                  {SEED_FIELD, guide.Seed},
                                  {LOCKS_FIELD, locks}});
    }
    inoutRecipe.insert(TERRAIN_LANDFORMS_FIELD, QJsonObject{{GUIDES_FIELD, guides}, {NEXT_ID_FIELD, settings.NextId}});
    SetTerrainRecipeVersion(inoutRecipe);
}

qsizetype RemoveClippedTerrainLandforms(const QJsonObject& previous, QJsonObject& inoutRecipe)
{
    const math::Vector2 previousHalfExtentMesh = GetHalfExtent(previous);
    const math::Vector2 halfExtentMesh = GetHalfExtent(inoutRecipe);
    if (inoutRecipe.contains(TERRAIN_LANDFORMS_FIELD) == false ||
        (halfExtentMesh.X >= previousHalfExtentMesh.X && halfExtentMesh.Y >= previousHalfExtentMesh.Y))
    {
        return 0;
    }
    QJsonObject saved = inoutRecipe.value(TERRAIN_LANDFORMS_FIELD).toObject();
    const QJsonArray guides = saved.value(GUIDES_FIELD).toArray();
    QJsonArray retained;
    for (const QJsonValue value : guides)
    {
        TerrainLandform guide;
        bool isInside = ReadGuide(value, guide);
        for (const math::Vector2 positionMesh : guide.PointsMesh)
        {
            isInside = isInside == true && IsInside(positionMesh, halfExtentMesh) == true;
        }
        for (const terrain::TerrainLandformLock& lock : guide.LocksMesh)
        {
            isInside = isInside == true && IsInside(lock.PositionMetres, halfExtentMesh) == true;
        }
        if (isInside == true)
        {
            retained.append(value);
        }
    }
    const qsizetype removed = guides.size() - retained.size();
    if (removed != 0)
    {
        if (retained.isEmpty() == true)
        {
            inoutRecipe.remove(TERRAIN_LANDFORMS_FIELD);
        }
        else
        {
            saved.insert(GUIDES_FIELD, retained);
            inoutRecipe.insert(TERRAIN_LANDFORMS_FIELD, saved);
        }
        SetTerrainRecipeVersion(inoutRecipe);
    }
    return removed;
}

QString GetTerrainLandformName(const TerrainLandform& guide)
{
    return QStringLiteral("%1 %2").arg(GetKindName(guide.Kind)).arg(guide.Id);
}

bool ApplyTerrainLandforms(const terrain::TerrainFieldGrid& grid,
                           const TerrainLandformSettings& settings,
                           QList<math::Vector3>& inoutPositionsMesh,
                           QString& outError)
{
    LUDUS_REQUIRE(static_cast<usize>(inoutPositionsMesh.size()) == terrain::GetTerrainSampleCount(grid));
    if (settings.Guides.isEmpty() == true)
    {
        return true;
    }
    QList<float32> elevation;
    elevation.reserve(inoutPositionsMesh.size());
    for (const math::Vector3& positionMesh : inoutPositionsMesh)
    {
        elevation.append(positionMesh.Y);
    }
    const TerrainLandformViews views(settings);
    terrain::TerrainLandforms landforms;
    terrain::TerrainLandformConflict conflict;
    const terrain::TerrainLandformStatus status =
        terrain::TryApplyTerrainLandforms(grid,
                                          {inoutPositionsMesh.first().X, inoutPositionsMesh.first().Z},
                                          {elevation.constData(), static_cast<usize>(elevation.size())},
                                          views.Get(),
                                          landforms,
                                          conflict);
    if (status != terrain::TerrainLandformStatus::Success)
    {
        outError = DescribeConflict(settings, conflict);
        return false;
    }
    for (qsizetype sample = 0; sample < inoutPositionsMesh.size(); ++sample)
    {
        inoutPositionsMesh[sample].Y = landforms.ElevationMetres[static_cast<usize>(sample)];
    }
    return true;
}

bool FindTerrainLandformConflict(const QJsonObject& recipe, terrain::TerrainLandformConflict& outConflict)
{
    TerrainLandformSettings settings;
    QString error;
    return ReadTerrainLandforms(recipe, settings, error) == true && HasConflict(settings, outConflict) == true;
}

bool ProposeTerrainLandformRepair(const QJsonObject& recipe,
                                  const terrain::TerrainLandformConflict& conflict,
                                  TerrainRepair& outRepair)
{
    TerrainLandformSettings settings;
    QString error;
    if (ReadTerrainLandforms(recipe, settings, error) == false)
    {
        return false;
    }
    TerrainRepair repair;
    bool isRepaired = false;
    switch (conflict.Kind)
    {
        case terrain::TerrainLandformConflictKind::None:
            break;
        case terrain::TerrainLandformConflictKind::OutlineCrossesItself:
            isRepaired = UntangleOutline(settings, conflict, repair);
            break;
        case terrain::TerrainLandformConflictKind::RidgeCrossesValley:
            isRepaired = LockPass(settings, conflict, repair);
            break;
        case terrain::TerrainLandformConflictKind::LockOffGuide:
            isRepaired = RejoinLock(settings, conflict, repair);
            break;
        case terrain::TerrainLandformConflictKind::LocksDisagree:
            isRepaired = AlignLocks(settings, conflict, repair);
            break;
    }
    if (isRepaired == false || HasSameConflict(settings, conflict) == true)
    {
        return false;
    }
    repair.Recipe = recipe;
    WriteTerrainLandforms(settings, repair.Recipe);
    outRepair = Move(repair);
    return true;
}

TerrainLandformControl FindTerrainLandformControl(const TerrainLandformSettings& settings,
                                                  float32 reachMetres,
                                                  math::Vector2 positionMesh,
                                                  qsizetype preferredGuide)
{
    TerrainLandformControl nearest;
    float32 nearestDistance = reachMetres;
    for (qsizetype guide = 0; guide < settings.Guides.size(); ++guide)
    {
        const QList<math::Vector2>& pointsMesh = settings.Guides[guide].PointsMesh;
        for (qsizetype point = 0; point < pointsMesh.size(); ++point)
        {
            const float32 distance = math::Distance(pointsMesh[point], positionMesh);
            const bool isTie = distance == nearestDistance && guide == preferredGuide && nearest.Guide != guide;
            if (distance < nearestDistance || (distance <= nearestDistance && nearest.IsValid() == false) ||
                isTie == true)
            {
                nearestDistance = distance;
                nearest = {guide, point};
            }
        }
    }
    return nearest;
}

void MoveTerrainLandformControl(TerrainLandformSettings& inoutSettings,
                                TerrainLandformControl control,
                                math::Vector2 positionMesh)
{
    const math::Vector2 previousMesh = inoutSettings.Guides[control.Guide].PointsMesh[control.Point];
    for (qsizetype guide = 0; guide < inoutSettings.Guides.size(); ++guide)
    {
        if (guide == control.Guide)
        {
            continue;
        }
        for (math::Vector2& pointMesh : inoutSettings.Guides[guide].PointsMesh)
        {
            pointMesh = pointMesh == previousMesh ? positionMesh : pointMesh;
        }
    }
    inoutSettings.Guides[control.Guide].PointsMesh[control.Point] = positionMesh;
}

qsizetype InsertTerrainLandformControl(TerrainLandform& inoutGuide, math::Vector2 positionMesh)
{
    TerrainLandformSettings settings;
    settings.Guides.append(inoutGuide);
    const TerrainLandformViews views(settings);
    const terrain::TerrainLandformNearest nearest =
        terrain::FindNearestTerrainLandformPoint(views.Get()[0], positionMesh);
    qsizetype index = static_cast<qsizetype>(nearest.Segment) + 1;
    if (terrain::IsTerrainLandformOutline(inoutGuide.Kind) == false)
    {
        if (nearest.PointMetres == inoutGuide.PointsMesh.first())
        {
            index = 0;
        }
        else if (nearest.PointMetres == inoutGuide.PointsMesh.last())
        {
            index = inoutGuide.PointsMesh.size();
        }
    }
    inoutGuide.PointsMesh.insert(index, positionMesh);
    return index;
}

QList<QList<math::Vector3>> BuildTerrainLandformLines(const QList<math::Vector3>& positionsMesh,
                                                      const QList<TerrainLandform>& guides,
                                                      float32 controlRadiusMetres)
{
    QList<QList<math::Vector3>> linesMesh;
    const HeightSampler sampler(positionsMesh);
    if (sampler.IsValid() == false)
    {
        return linesMesh;
    }
    for (const TerrainLandform& guide : guides)
    {
        if (guide.PointsMesh.isEmpty() == true)
        {
            continue;
        }
        QList<math::Vector3> pathMesh{sampler.Drape(guide.PointsMesh.first())};
        for (qsizetype point = 1; point < guide.PointsMesh.size(); ++point)
        {
            AppendDrapedSegment(sampler, guide.PointsMesh[point - 1], guide.PointsMesh[point], pathMesh);
        }
        // An outline still being drawn closes only when it has an inside.
        if (terrain::IsTerrainLandformOutline(guide.Kind) == true &&
            static_cast<usize>(guide.PointsMesh.size()) >= terrain::MIN_TERRAIN_LANDFORM_OUTLINE_POINTS)
        {
            AppendDrapedSegment(sampler, guide.PointsMesh.last(), guide.PointsMesh.first(), pathMesh);
        }
        linesMesh.append(Move(pathMesh));
        for (const math::Vector2 centreMesh : guide.PointsMesh)
        {
            const float32 height = sampler.Drape(centreMesh).Y;
            linesMesh.append({{centreMesh.X - controlRadiusMetres, height, centreMesh.Y},
                              {centreMesh.X, height, centreMesh.Y - controlRadiusMetres},
                              {centreMesh.X + controlRadiusMetres, height, centreMesh.Y},
                              {centreMesh.X, height, centreMesh.Y + controlRadiusMetres},
                              {centreMesh.X - controlRadiusMetres, height, centreMesh.Y}});
        }
        for (const terrain::TerrainLandformLock& lock : guide.LocksMesh)
        {
            QList<math::Vector3> circleMesh;
            for (int32 piece = 0; piece <= LOCK_CIRCLE_PIECES; ++piece)
            {
                const float32 angle = math::kTauF * static_cast<float32>(piece) / LOCK_CIRCLE_PIECES;
                circleMesh.append(sampler.Drape(lock.PositionMetres +
                                                math::Vector2{math::Cos(angle), math::Sin(angle)} * lock.RadiusMetres));
            }
            linesMesh.append(Move(circleMesh));
        }
    }
    return linesMesh;
}

bool InspectTerrainLandforms(const QJsonObject& recipe,
                             math::Vector3 positionMesh,
                             TerrainLandformSection& outSection,
                             QString& outError)
{
    TerrainLandformSettings settings;
    TerrainStages stages;
    if (ReadTerrainLandforms(recipe, settings, outError) == false ||
        BuildTerrainStages(recipe, stages, outError) == false)
    {
        return false;
    }
    const HeightSampler sampler(stages.PositionsMesh);
    if (sampler.IsValid() == false)
    {
        outError = QStringLiteral("This terrain has no surface to inspect. Refresh the draft and try again.");
        return false;
    }
    const math::Vector2 pickedMesh{positionMesh.X, positionMesh.Z};
    const TerrainLandformViews views(settings);
    const terrain::TerrainLandformSample sample = terrain::EvaluateTerrainLandforms(views.Get(), pickedMesh);

    TerrainLandformSection section;
    math::Vector2 directionMesh{1, 0};
    float32 reach = SMALLEST_SECTION_CELLS * sampler.GetSpacing();
    if (sample.ProducingGuide != terrain::TERRAIN_LANDFORM_NONE)
    {
        section.ProducingGuide = static_cast<qsizetype>(sample.ProducingGuide);
        const TerrainLandform& guide = settings.Guides[section.ProducingGuide];
        const terrain::TerrainLandformNearest nearest =
            terrain::FindNearestTerrainLandformPoint(views.Get()[sample.ProducingGuide], pickedMesh);
        const qsizetype start = static_cast<qsizetype>(nearest.Segment);
        const math::Vector2 segmentMesh =
            guide.PointsMesh[(start + 1) % guide.PointsMesh.size()] - guide.PointsMesh[start];
        math::Vector2 alongMesh{0, 1};
        static_cast<void>(math::TryNormalize(segmentMesh, alongMesh));
        directionMesh = {alongMesh.Y, -alongMesh.X};
        reach = math::Max(reach,
                          (nearest.DistanceMetres + (guide.WidthMetres * 0.5F) + guide.FalloffMetres) * SECTION_REACH);
    }
    // Shorten each side to the terrain, so no sample repeats the border.
    const math::Vector2 minimumMesh = sampler.GetMinimum();
    const math::Vector2 maximumMesh = sampler.GetMaximum();
    const auto clipReach = [&](math::Vector2 sideMesh) -> float32 {
        float32 length = reach;
        const auto clipAxis = [&length](float32 position, float32 side, float32 minimum, float32 maximum) -> void {
            if (side != 0)
            {
                length = math::Min(length, math::Max(((side > 0 ? maximum : minimum) - position) / side, 0.0F));
            }
        };
        clipAxis(pickedMesh.X, sideMesh.X, minimumMesh.X, maximumMesh.X);
        clipAxis(pickedMesh.Y, sideMesh.Y, minimumMesh.Y, maximumMesh.Y);
        return length;
    };
    section.PickedMetres = clipReach(-directionMesh);
    section.StartMesh = pickedMesh - (directionMesh * section.PickedMetres);
    section.EndMesh = pickedMesh + (directionMesh * clipReach(directionMesh));
    const float32 length = math::Distance(section.StartMesh, section.EndMesh);
    const auto getSource = [&stages](qsizetype index) -> float32 { return stages.SourceMetres[index]; };
    const auto getGuided = [&stages](qsizetype index) -> float32 { return stages.GuidedMetres[index]; };
    const auto getFinal = [&stages](qsizetype index) -> float32 { return stages.PositionsMesh[index].Y; };
    for (qsizetype index = 0; index < TERRAIN_SECTION_SAMPLES; ++index)
    {
        const float32 along = static_cast<float32>(index) / static_cast<float32>(TERRAIN_SECTION_SAMPLES - 1);
        const math::Vector2 pointMesh = math::Lerp(section.StartMesh, section.EndMesh, along);
        section.DistancesMetres.append(length * along);
        section.SourceMetres.append(sampler.Sample(pointMesh, getSource));
        section.GuidedMetres.append(sampler.Sample(pointMesh, getGuided));
        section.FinalMetres.append(sampler.Sample(pointMesh, getFinal));
    }
    const float32 source = sampler.Sample(pickedMesh, getSource);
    const float32 guided = sampler.Sample(pickedMesh, getGuided);
    const float32 final = sampler.Sample(pickedMesh, getFinal);
    section.Description = QStringLiteral("%1 %2 Ground %3 m: source %4 m, guides %5 m, rivers and sculpting %6 m.")
                              .arg(FormatPosition(pickedMesh) + QLatin1Char(':'),
                                   DescribeSample(settings, sample),
                                   FormatMetres(final),
                                   FormatMetres(source),
                                   FormatMetres(guided - source),
                                   FormatMetres(final - guided));
    outSection = Move(section);
    return true;
}

bool MeasureTerrainChange(const QList<math::Vector3>& previousMesh,
                          const QList<math::Vector3>& nextMesh,
                          TerrainChange& outChange)
{
    if (previousMesh.size() != nextMesh.size())
    {
        return false;
    }
    TerrainChange change;
    for (qsizetype sample = 0; sample < nextMesh.size(); ++sample)
    {
        const math::Vector3& previous = previousMesh[sample];
        const math::Vector3& next = nextMesh[sample];
        if (previous.X != next.X || previous.Z != next.Z)
        {
            return false;
        }
        if (previous.Y == next.Y)
        {
            continue;
        }
        const math::Vector2 positionMesh{next.X, next.Z};
        change.MinimumMesh = change.Samples == 0 ? positionMesh
                                                 : math::Vector2{math::Min(change.MinimumMesh.X, positionMesh.X),
                                                                 math::Min(change.MinimumMesh.Y, positionMesh.Y)};
        change.MaximumMesh = change.Samples == 0 ? positionMesh
                                                 : math::Vector2{math::Max(change.MaximumMesh.X, positionMesh.X),
                                                                 math::Max(change.MaximumMesh.Y, positionMesh.Y)};
        ++change.Samples;
    }
    outChange = change;
    return true;
}
} // namespace ludus::editor
