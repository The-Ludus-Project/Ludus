#include "internal/world_planar_mask.h"

#include <ludus/foundation/containers/static_array.hpp>

namespace ludus::editor
{
using namespace foundation;
namespace renderer = graphics::renderer;
namespace format = content::scene_format;
namespace
{
const QString MASK_OPENINGS = QStringLiteral("maskOpenings");
const QString MASK_OPEN_BELOW = QStringLiteral("maskOpenBelow");
const QString MASK_OPEN_ABOVE = QStringLiteral("maskOpenAbove");

/// The fields of one opening and their schema defaults (resources/world/analytic_surface.component.json).
struct OpeningFields final
{
    QString Begin;
    QString End;
    float64 DefaultBegin = 0;
    float64 DefaultEnd = 0;
};
const StaticArray<OpeningFields, renderer::MAX_PLANAR_MASK_OPENINGS>& GetOpeningFields()
{
    // Metres: a 50 mm slit, and a 40 mm opening 100 mm beside its centre.
    static const StaticArray<OpeningFields, renderer::MAX_PLANAR_MASK_OPENINGS> FIELDS{{
        {QStringLiteral("opening1Begin"), QStringLiteral("opening1End"), -0.025, 0.025},
        {QStringLiteral("opening2Begin"), QStringLiteral("opening2End"), 0.08, 0.12},
    }};
    return FIELDS;
}
QString FormatEnd(float32 value)
{
    return QString::number(static_cast<float64>(value));
}
/// Explain a refused mask with its own numbers and the field that repairs it.
QString DescribeProblem(const renderer::PlanarMask& mask, const format::PlanarMaskProblem& problem)
{
    if (mask.SegmentCount != 0)
    {
        return QStringLiteral("Contour side %1: %2. Check the rectangle dimensions and separate touching corners.")
            .arg(problem.Opening + 1)
            .arg(QString::fromUtf8(renderer::DescribePlanarMaskError(problem.Error)));
    }
    const renderer::PlanarMaskOpening& opening = mask.Openings[problem.Opening];
    const uint32 number = problem.Opening + 1;
    switch (problem.Error)
    {
        case renderer::PlanarMaskError::Inverted:
            return QStringLiteral("Opening %1 begins at %2 and ends at %3. Set Opening %1 end above %2, or Opening %1 "
                                  "begin below %3.")
                .arg(QString::number(number), FormatEnd(opening.BeginLocal), FormatEnd(opening.EndLocal));
        case renderer::PlanarMaskError::Overlapping:
            return QStringLiteral("Opening 2 begins at %1, inside or before opening 1, which ends at %2. Set Opening 2 "
                                  "begin above %2, or swap the two openings.")
                .arg(FormatEnd(opening.BeginLocal), FormatEnd(mask.Openings[0].EndLocal));
        case renderer::PlanarMaskError::Touching:
            return QStringLiteral("Openings 1 and 2 touch at %1, so no opaque strip separates them. Set Opening 2 "
                                  "begin above %1, or set Mask openings to 1 and Opening 1 end to %2.")
                .arg(FormatEnd(opening.BeginLocal), FormatEnd(opening.EndLocal));
        case renderer::PlanarMaskError::NoBoundary:
            return QStringLiteral("Open toward −X and Open toward +X leave no screen around one opening. Turn one of "
                                  "them off, or set Mask openings to 2.");
        case renderer::PlanarMaskError::None:
        case renderer::PlanarMaskError::InvalidContour:
        case renderer::PlanarMaskError::OpeningCount:
        case renderer::PlanarMaskError::Coordinate:
            break;
    }
    return QString::fromUtf8(renderer::DescribePlanarMaskError(problem.Error));
}
} // namespace

const QStringList& GetWorldPlanarMaskProperties()
{
    static const QStringList PROPERTIES{MASK_OPENINGS,
                                        GetOpeningFields()[0].Begin,
                                        GetOpeningFields()[0].End,
                                        GetOpeningFields()[1].Begin,
                                        GetOpeningFields()[1].End,
                                        MASK_OPEN_BELOW,
                                        MASK_OPEN_ABOVE};
    return PROPERTIES;
}
bool IsWorldPlanarMaskProperty(const QString& property)
{
    return GetWorldPlanarMaskProperties().contains(property);
}
bool IsWorldPlanarMask(const QJsonObject& values)
{
    return values.value(QStringLiteral("shape")).toString() == QStringLiteral("planarMask");
}
bool ReadWorldPlanarMask(const QJsonObject& values, renderer::PlanarMask& outMask, QString& outError)
{
    renderer::PlanarMask mask;
    const float64 count = values.value(MASK_OPENINGS).toDouble(1);
    mask.OpeningCount = count >= 1 && count <= static_cast<float64>(renderer::MAX_PLANAR_MASK_OPENINGS)
                            ? static_cast<uint32>(count)
                            : 0;
    mask.Flags = (values.value(MASK_OPEN_BELOW).toBool() == true ? format::PLANAR_MASK_OPEN_BELOW : 0U) |
                 (values.value(MASK_OPEN_ABOVE).toBool() == true ? format::PLANAR_MASK_OPEN_ABOVE : 0U);
    for (uint32 index = 0; index < mask.OpeningCount; ++index)
    {
        const OpeningFields& fields = GetOpeningFields()[index];
        mask.Openings[index].BeginLocal =
            static_cast<float32>(values.value(fields.Begin).toDouble(fields.DefaultBegin));
        mask.Openings[index].EndLocal = static_cast<float32>(values.value(fields.End).toDouble(fields.DefaultEnd));
    }
    const format::PlanarMaskProblem problem = format::FindPlanarMaskProblem(mask);
    if (problem.Error != renderer::PlanarMaskError::None)
    {
        outError = DescribeProblem(mask, problem);
        return false;
    }
    outMask = mask;
    return true;
}
} // namespace ludus::editor
