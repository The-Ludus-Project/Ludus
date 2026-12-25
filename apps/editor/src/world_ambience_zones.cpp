#include "internal/world_ambience_zones.h"

#include "internal/world_celestial_light.h"

#include <ludus/foundation/containers/array.hpp>

#include <QByteArray>
#include <QJsonDocument>
#include <QJsonValue>

namespace ludus::editor
{
using namespace Qt::StringLiterals;
namespace ambience = content::ambience;

QString DescribeAmbienceProblem(const ambience::AmbienceZones& zones, const ambience::AmbienceDiagnostic& diagnostic)
{
    const QString text = QStringLiteral("%1 %2").arg(QString::fromUtf8(diagnostic.Message.View()),
                                                     QString::fromUtf8(diagnostic.Repair.View()));
    if (diagnostic.HasZone == false)
    {
        return text;
    }
    // A document that cannot be read has no zones to name; its diagnostic has the ID.
    const QString name = diagnostic.ZoneIndex < zones.Zones.GetSize()
                             ? QString::fromUtf8(zones.Zones[diagnostic.ZoneIndex].Name.GetView())
                             : QString::fromUtf8(diagnostic.Zone.GetView());
    return QStringLiteral("Ambience zone “%1”: %2").arg(name, text);
}

bool TryReadWorldAmbienceZones(const QJsonObject& world, ambience::AmbienceZones& outZones, QString& outError)
{
    const QJsonValue member = world.value(WORLD_AMBIENCE_ZONES);
    if (member.isUndefined() == true)
    {
        outZones = {};
        return true;
    }
    const QByteArray bytes = QJsonDocument(member.toObject()).toJson(QJsonDocument::Compact);
    ambience::AmbienceDiagnostic diagnostic;
    const ambience::AmbienceStatus status =
        ambience::TryParseAmbienceZones({bytes.constData(), static_cast<foundation::usize>(bytes.size())},
                                        outZones,
                                        diagnostic);
    if (status == ambience::AmbienceStatus::AllocationFailed)
    {
        outError = QStringLiteral("Not enough memory for the ambience zones. Close other documents and try again.");
        return false;
    }
    if (status != ambience::AmbienceStatus::Success)
    {
        outError = DescribeAmbienceProblem({}, diagnostic);
        return false;
    }
    return true;
}

bool TryWriteWorldAmbienceZones(const ambience::AmbienceZones& zones,
                                ambience::AmbienceDocumentKind kind,
                                QJsonObject& outMember,
                                QString& outError)
{
    ambience::AmbienceDiagnostic diagnostic;
    if (ambience::ValidateAmbienceZones(zones, diagnostic) != ambience::AmbienceStatus::Success)
    {
        outError = DescribeAmbienceProblem(zones, diagnostic);
        return false;
    }
    foundation::Array<foundation::uint8> bytes;
    if (ambience::TryWriteAmbienceZones(zones, kind, bytes) != ambience::AmbienceStatus::Success)
    {
        outError = QStringLiteral("Not enough memory for the ambience zones. Close other documents and try again.");
        return false;
    }
    outMember = QJsonDocument::fromJson(
                    QByteArray(reinterpret_cast<const char*>(bytes.GetData()), static_cast<qsizetype>(bytes.GetSize())))
                    .object();
    return true;
}

bool ValidateWorldAmbienceZones(const QJsonObject& world, QString& outError)
{
    ambience::AmbienceZones zones;
    if (TryReadWorldAmbienceZones(world, zones, outError) == false)
    {
        return false;
    }
    const QString loop = world.value("ambience"_L1).toObject().value("cue"_L1).toString();
    for (const ambience::AmbienceZone& zone : zones.Zones)
    {
        if (loop.isEmpty() == false && QString::fromUtf8(zone.Cue.View()) == loop)
        {
            outError = QStringLiteral("Ambience zone “%1” and the World loop both play %2, which would sound twice. "
                                      "Bind the zone to another cue, or set World Ambience to None (silence).")
                           .arg(QString::fromUtf8(zone.Name.GetView()), loop);
            return false;
        }
    }
    return true;
}

foundation::float64 GetWorldAmbienceHour(const QJsonObject& world)
{
    const QJsonObject observer = GetWorldEarthObserver(world);
    return observer.isEmpty() == true
               ? ambience::DEFAULT_AMBIENCE_SOLAR_HOUR
               : ambience::ComputeAmbienceSolarHour(observer.value(WORLD_CELESTIAL_TIME).toDouble(),
                                                    observer.value(WORLD_CELESTIAL_LONGITUDE).toDouble());
}
} // namespace ludus::editor
