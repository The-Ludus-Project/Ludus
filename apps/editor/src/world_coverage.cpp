#include "internal/world_coverage.h"
#include "internal/world_renderable.h"

#include "internal/world_document.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/math/scalar.hpp>

#include <QJsonArray>
#include <QStringList>

#include <limits>

namespace ludus::editor
{
namespace math = foundation::math;
using foundation::float32;
using foundation::float64;

namespace
{
const QString MODE_KEY = QStringLiteral("mode");
const QString VALUES_KEY = QStringLiteral("values");
const QString OPAQUE_MODE = QStringLiteral("opaque");
const QString MASKED_MODE = QStringLiteral("masked");
const QString RENDERABLE_COMPONENT = QStringLiteral("renderable");
/// Last ASCII code point; field IDs are ASCII identifiers in every shading language the cooker emits.
constexpr char16_t LAST_ASCII = 0x7F;

/// Read one JSON number that a float32 uniform can hold exactly in range.
bool ReadComponent(const QJsonValue& value, float32& outComponent)
{
    if (value.isDouble() == false)
    {
        return false;
    }
    const float64 number = value.toDouble();
    if (math::IsFinite(number) == false ||
        math::Abs(number) > static_cast<float64>(std::numeric_limits<float32>::max()))
    {
        return false;
    }
    outComponent = static_cast<float32>(number);
    return true;
}

/// A value name is a field ID or "Schema.Field": nonempty identifier parts of letters, digits and underscores.
bool IsValueName(const QString& name)
{
    if (name.isEmpty() == true || name.size() > MAX_WORLD_COVERAGE_NAME_CHARACTERS)
    {
        return false;
    }
    const QStringList parts = name.split(QLatin1Char('.'));
    if (parts.size() > 2)
    {
        return false;
    }
    for (const QString& part : parts)
    {
        if (part.isEmpty() == true || part.front().isDigit() == true)
        {
            return false;
        }
        for (const QChar character : part)
        {
            if ((character.isLetterOrNumber() == false || character.unicode() > LAST_ASCII) &&
                character != QLatin1Char('_'))
            {
                return false;
            }
        }
    }
    return true;
}
} // namespace

QString GetWorldCoverageKey()
{
    return QStringLiteral("coverage");
}

QString GetWorldCoveragePropertyType()
{
    return QStringLiteral("coverage");
}

bool ParseWorldCoverage(const QJsonValue& value, WorldCoverage& outCoverage, QString& outError)
{
    if (value.isObject() == false)
    {
        outError = QStringLiteral("Coverage must be an object such as {\"mode\": \"masked\", \"values\": {}}.");
        return false;
    }
    const QJsonObject object = value.toObject();
    for (QJsonObject::const_iterator member = object.constBegin(); member != object.constEnd(); ++member)
    {
        if (member.key() != MODE_KEY && member.key() != VALUES_KEY)
        {
            outError =
                QStringLiteral("Coverage has an unknown member “%1”; keep only “mode” and “values”.").arg(member.key());
            return false;
        }
    }
    WorldCoverage coverage;
    const QString mode = object.value(MODE_KEY).toString();
    if (mode == MASKED_MODE)
    {
        coverage.Mode = WorldCoverageMode::Masked;
    }
    else if (mode != OPAQUE_MODE)
    {
        outError = QStringLiteral("Coverage mode must be “opaque” or “masked”.");
        return false;
    }
    const QJsonValue values = object.value(VALUES_KEY);
    if (values.isUndefined() == false && values.isObject() == false)
    {
        outError = QStringLiteral("Coverage values must be an object that maps uniform field names to numbers.");
        return false;
    }
    const QJsonObject named = values.toObject();
    if (named.size() > MAX_WORLD_COVERAGE_VALUES)
    {
        outError = QStringLiteral("Coverage names %1 values; at most %2 are supported.")
                       .arg(named.size())
                       .arg(MAX_WORLD_COVERAGE_VALUES);
        return false;
    }
    for (QJsonObject::const_iterator member = named.constBegin(); member != named.constEnd(); ++member)
    {
        if (IsValueName(member.key()) == false)
        {
            outError = QStringLiteral("Coverage value “%1” is not a uniform field name. Use a field ID such as "
                                      "“Threshold”, or “Schema.Field”.")
                           .arg(member.key());
            return false;
        }
        WorldCoverageValue entry;
        entry.Name = member.key();
        const QJsonValue authored = member.value();
        if (authored.isArray() == true)
        {
            const QJsonArray components = authored.toArray();
            if (components.isEmpty() == true || components.size() > MAX_WORLD_COVERAGE_COMPONENTS)
            {
                outError = QStringLiteral("Coverage value “%1” has %2 components; give one to %3 numbers.")
                               .arg(entry.Name)
                               .arg(components.size())
                               .arg(MAX_WORLD_COVERAGE_COMPONENTS);
                return false;
            }
            for (const QJsonValue component : components)
            {
                float32 number = 0;
                if (ReadComponent(component, number) == false)
                {
                    outError = QStringLiteral("Coverage value “%1” must contain only finite numbers.").arg(entry.Name);
                    return false;
                }
                entry.Components.append(number);
            }
        }
        else
        {
            float32 number = 0;
            if (ReadComponent(authored, number) == false)
            {
                outError = QStringLiteral("Coverage value “%1” must be a finite number or an array of numbers.")
                               .arg(entry.Name);
                return false;
            }
            entry.Components.append(number);
        }
        coverage.Values.append(entry);
    }
    outCoverage = foundation::Move(coverage);
    return true;
}

QJsonObject EncodeWorldCoverage(const WorldCoverage& coverage)
{
    QJsonObject values;
    for (const WorldCoverageValue& value : coverage.Values)
    {
        if (value.Components.size() == 1)
        {
            values.insert(value.Name, static_cast<float64>(value.Components.front()));
            continue;
        }
        QJsonArray components;
        for (const float32 component : value.Components)
        {
            components.append(static_cast<float64>(component));
        }
        values.insert(value.Name, components);
    }
    QJsonObject object;
    object.insert(MODE_KEY, coverage.Mode == WorldCoverageMode::Masked ? MASKED_MODE : OPAQUE_MODE);
    if (values.isEmpty() == false)
    {
        object.insert(VALUES_KEY, values);
    }
    return object;
}

QString GetRenderGraphUniformName(const RenderGraphUniformField& field)
{
    return field.Schema + QLatin1Char('.') + field.Id;
}

qsizetype FindWorldCoverageValue(const QVector<RenderGraphUniformField>& fields,
                                 const RenderGraphUniformField& field,
                                 const WorldCoverage& coverage)
{
    qsizetype sameIds = 0;
    for (const RenderGraphUniformField& other : fields)
    {
        sameIds += other.Id == field.Id ? 1 : 0;
    }
    const QString qualified = GetRenderGraphUniformName(field);
    for (qsizetype i = 0; i < coverage.Values.size(); ++i)
    {
        if (coverage.Values[i].Name == qualified || (sameIds == 1 && coverage.Values[i].Name == field.Id))
        {
            return i;
        }
    }
    return -1;
}

RenderGraphUniformCompletion CompleteRenderGraphUniforms(const QVector<RenderGraphUniformField>& fields,
                                                         WorldCoverage& inoutCoverage)
{
    RenderGraphUniformCompletion completion;
    for (const RenderGraphUniformField& field : fields)
    {
        const qsizetype index = FindWorldCoverageValue(fields, field, inoutCoverage);
        if (index >= 0 && inoutCoverage.Values[index].Components.size() == static_cast<qsizetype>(field.Components))
        {
            continue;
        }
        if (index >= 0)
        {
            inoutCoverage.Values.removeAt(index);
            ++completion.Replaced;
        }
        inoutCoverage.Values.append(
        {
            .Name = GetRenderGraphUniformName(field),
            .Components = QVector<float32>(static_cast<qsizetype>(field.Components), 0),
        });
        ++completion.Added;
    }
    return completion;
}

namespace
{
/// The World draft with every listed entity's renderable coverage completed, and what was written.
QJsonObject CompleteWorldDraft(const WorldDocument& world,
                               const RenderGraphUniformRepair& repair,
                               RenderGraphUniformCompletion& outTotals,
                               QString& outError)
{
    outTotals = {};
    QJsonObject draft = world.Draft();
    QJsonArray entities = draft.value(QStringLiteral("entities")).toArray();
    for (qsizetype index = 0; index < entities.size(); ++index)
    {
        QJsonObject entity = entities[index].toObject();
        if (repair.EntityIds.contains(world.GetEntityKey(entity)) == false)
        {
            continue;
        }
        QJsonObject components = entity.value(QStringLiteral("components")).toObject();
        if (components.contains(RENDERABLE_COMPONENT) == false)
        {
            continue;
        }
        QJsonObject renderable = components.value(RENDERABLE_COMPONENT).toObject();
        if (IsWorldImportedRenderable(renderable) == true)
        {
            continue; // An imported slot draws its cooked material, not a renderable's per-draw values.
        }
        WorldCoverage coverage;
        const QJsonValue authored = renderable.value(GetWorldCoverageKey());
        if (authored.isUndefined() == false && ParseWorldCoverage(authored, coverage, outError) == false)
        {
            outError = entity.value(QStringLiteral("name")).toString() + QStringLiteral(": ") + outError;
            return {};
        }
        const RenderGraphUniformCompletion completion = CompleteRenderGraphUniforms(repair.Fields, coverage);
        if (completion.Added == 0)
        {
            continue;
        }
        outTotals.Added += completion.Added;
        outTotals.Replaced += completion.Replaced;
        renderable.insert(GetWorldCoverageKey(), EncodeWorldCoverage(coverage));
        components.insert(RENDERABLE_COMPONENT, renderable);
        entity.insert(QStringLiteral("components"), components);
        entities[index] = entity;
    }
    draft.insert(QStringLiteral("entities"), entities);
    return draft;
}
} // namespace

bool ApplyWorldUniformRepair(WorldDocument& inoutWorld,
                             const RenderGraphUniformRepair& repair,
                             RenderGraphUniformCompletion& outTotals,
                             QString& outError)
{
    RenderGraphUniformCompletion totals;
    const QJsonObject candidate = CompleteWorldDraft(inoutWorld, repair, totals, outError);
    if (candidate.isEmpty() == true)
    {
        return false;
    }
    if (totals.Added == 0)
    {
        outError = QStringLiteral("The listed World objects already have every per-draw value the renderer reads.");
        return false;
    }
    if (inoutWorld.Restore(candidate, outError, "Add Per-Draw Values") == false)
    {
        return false;
    }
    outTotals = totals;
    return true;
}

RenderGraphUniformCompletion PlanWorldUniformRepair(const WorldDocument& world, const RenderGraphUniformRepair& repair)
{
    RenderGraphUniformCompletion totals;
    QString error;
    static_cast<void>(CompleteWorldDraft(world, repair, totals, error));
    return totals;
}
} // namespace ludus::editor
