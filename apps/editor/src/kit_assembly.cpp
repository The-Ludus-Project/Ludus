#include "internal/kit_assembly.h"

#include <ludus/content/environment_pack/construction_kit.h>
#include <ludus/foundation/containers/array.hpp>

#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QStringList>

#include <string_view>

namespace ludus::editor
{
namespace
{
namespace environment_pack = content::environment_pack;
using environment_pack::PackStatus;
using foundation::Array;
using foundation::uint8;
using foundation::usize;

[[nodiscard]] QString ToQString(std::string_view text)
{
    return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size()));
}

/// UTF-8 bytes of a path or ID; keep the array alive while viewing it.
[[nodiscard]] std::string_view ToView(const QByteArray& bytes)
{
    return std::string_view(bytes.constData(), static_cast<usize>(bytes.size()));
}

/// The first finding and its repair, or the status when there is none.
[[nodiscard]] QString DescribeFailure(PackStatus status, const environment_pack::PackFindings& findings)
{
    if (status == PackStatus::AllocationFailed || findings.Items.IsEmpty() == true)
    {
        return QStringLiteral("Memory is unavailable; close other documents and try again.");
    }
    const environment_pack::PackFinding& finding = findings.Items[0];
    return QStringLiteral("%1: %2 %3")
        .arg(ToQString(finding.Binding.GetView()), ToQString(finding.Message.View()), ToQString(finding.Repair.View()));
}

[[nodiscard]] bool TryReadKit(const QString& projectRoot, environment_pack::InstalledKit& outKit, QString& outError)
{
    const QByteArray root = QDir(projectRoot).absolutePath().toUtf8();
    environment_pack::PackFindings findings{};
    const PackStatus status = environment_pack::ReadInstalledKit(ToView(root), outKit, findings);
    if (status != PackStatus::Success)
    {
        outError = DescribeFailure(status, findings);
        return false;
    }
    return true;
}
} // namespace

bool TryListKitAssemblies(const QString& projectRoot, QList<KitAssemblyChoice>& outChoices, QString& outError)
{
    environment_pack::InstalledKit installed{};
    if (TryReadKit(projectRoot, installed, outError) == false)
    {
        return false;
    }
    outChoices.clear();
    for (const environment_pack::KitAssembly& assembly : installed.Assemblies)
    {
        outChoices.append({ .Id = ToQString(assembly.Id.GetView()), .Name = ToQString(assembly.Name.View()) });
    }
    return true;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the project, its assembly, then the seed.
bool TryMakeKitAssemblyWorld(const QString& projectRoot,
                             const QString& assembly,
                             const QString& identitySeed,
                             QJsonObject& outWorld,
                             QString& outError)
{
    environment_pack::InstalledKit installed{};
    if (TryReadKit(projectRoot, installed, outError) == false)
    {
        return false;
    }
    const QByteArray id = assembly.toUtf8();
    const QByteArray seed = identitySeed.toUtf8();
    for (const environment_pack::KitAssembly& candidate : installed.Assemblies)
    {
        if (candidate.Id.GetView() != ToView(id))
        {
            continue;
        }
        environment_pack::KitLayout layout{};
        environment_pack::PackFindings findings{};
        Array<uint8> bytes;
        PackStatus status = environment_pack::PlaceKitAssembly(installed.Kit, candidate, layout, findings);
        if (status == PackStatus::Success)
        {
            status = environment_pack::TryWriteKitWorld(installed.Kit,
                                                        candidate,
                                                        layout,
                                                        { .IdentitySeed = ToView(seed) },
                                                        bytes);
        }
        if (status != PackStatus::Success)
        {
            outError = DescribeFailure(status, findings);
            return false;
        }
        outWorld = QJsonDocument::fromJson(QByteArray(reinterpret_cast<const char*>(bytes.GetData()),
                                                      static_cast<qsizetype>(bytes.GetSize())))
                       .object();
        return true;
    }
    outError = QStringLiteral("The project no longer has the kit assembly %1. Install its pack again with Tools > "
                              "Environment Packs.")
                   .arg(assembly);
    return false;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the open World's draft, then the kit World.
QJsonObject MergeKitAssemblyWorld(const QJsonObject& draft, const QJsonObject& kitWorld, QStringList& outPieces)
{
    const QString entitiesKey = QStringLiteral("entities");
    const QString sceneKey = QStringLiteral("scene");
    QJsonObject merged = draft;
    QJsonArray entities = draft.value(entitiesKey).toArray();
    outPieces.clear();
    const QJsonArray added = kitWorld.value(entitiesKey).toArray();
    for (const QJsonValue entry : added)
    {
        const QJsonObject entity = entry.toObject();
        const QJsonObject renderable =
            entity.value(QStringLiteral("components")).toObject().value(QStringLiteral("renderable")).toObject();
        if (renderable.value(QStringLiteral("parent")).toString().isEmpty() == true)
        {
            outPieces.append(entity.value(QStringLiteral("id")).toString());
        }
        entities.append(entity);
    }
    merged.insert(entitiesKey, entities);
    if (merged.contains(sceneKey) == false)
    {
        merged.insert(sceneKey, kitWorld.value(sceneKey));
    }
    return merged;
}
} // namespace ludus::editor
