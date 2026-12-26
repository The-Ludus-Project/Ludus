#include "internal/render_graph_scene_domains.h"

#include "internal/render_graph_document.h"

#include <ludus/foundation/containers/static_array.hpp>

#include <QJsonArray>
#include <QJsonValue>
#include <QStringList>

namespace ludus::editor
{
using namespace foundation;
namespace format = content::render_graph_format;
namespace
{
struct RoleText final
{
    const char* Field;
    const char* Name;
    const char* Meaning;
};
constexpr StaticArray<RoleText, format::SCENE_ROLE_COUNT> ROLE_TEXTS{
    {{"receiver", "Receiver", "The camera sees the object directly."},
     {"blocker", "Blocker", "The object blocks light in shadow and visibility tests, on or off camera."},
     {"surface", "Surface", "Reflected and continued paths hit the object, on or off camera."},
     {"boundary", "Boundary", "The object's edges diffract light."}}};
constexpr StaticArray<const char*, format::SCENE_CLASS_COUNT> CLASS_NAMES{
    {"Opaque", "Masked", "Transparent", "Analytic", "Voxel", "Field"}};

const RoleText& GetRoleText(format::SceneRole role)
{
    return ROLE_TEXTS[static_cast<usize>(role)];
}

QJsonObject FindConfiguration(const QJsonObject& graph, const QString& identity)
{
    for (const QJsonValueConstRef value : graph.value(QStringLiteral("configurations")).toArray())
    {
        const QJsonObject configuration = value.toObject();
        if (configuration.value(QStringLiteral("id")).toString() == identity)
        {
            return configuration;
        }
    }
    return {};
}

QJsonObject FindNodeRecord(const QJsonObject& configuration, const QString& identity)
{
    for (const QJsonValueConstRef value : configuration.value(QStringLiteral("nodes")).toArray())
    {
        const QJsonObject node = value.toObject();
        if (node.value(QStringLiteral("id")).toString() == identity)
        {
            return node;
        }
    }
    return {};
}
} // namespace

QString GetSceneRoleField(format::SceneRole role)
{
    return QString::fromLatin1(GetRoleText(role).Field);
}

QString GetSceneRoleName(format::SceneRole role)
{
    return QString::fromLatin1(GetRoleText(role).Name);
}

QString DescribeSceneRole(format::SceneRole role)
{
    return QString::fromLatin1(GetRoleText(role).Meaning);
}

QString GetSceneClassName(format::SceneClass sceneClass)
{
    return QString::fromLatin1(CLASS_NAMES[static_cast<usize>(sceneClass)]);
}

bool ReadRenderGraphSceneIntent(const QJsonObject& node, uint32& outIntent, QString& outProblem)
{
    const QJsonValue authored = node.value(QLatin1String(RENDER_GRAPH_SCENE_DOMAINS_FIELD));
    outProblem.clear();
    if (authored.isUndefined() == true)
    {
        outIntent = 0;
        return true;
    }
    const QJsonObject domains = authored.toObject();
    uint32 intent = 0;
    qsizetype knownRoles = 0;
    for (usize roleIndex = 0; roleIndex < format::SCENE_ROLE_COUNT; ++roleIndex)
    {
        const format::SceneRole role = static_cast<format::SceneRole>(roleIndex);
        const QJsonValue classes = domains.value(GetSceneRoleField(role));
        if (classes.isUndefined() == true)
        {
            continue;
        }
        ++knownRoles;
        intent = DeclareSceneRole(intent, role, true);
        qsizetype knownClasses = 0;
        for (usize classIndex = 0; classIndex < format::SCENE_CLASS_COUNT; ++classIndex)
        {
            const format::SceneClass sceneClass = static_cast<format::SceneClass>(classIndex);
            if (classes.toArray().contains(QJsonValue(GetSceneClassName(sceneClass))) == true)
            {
                ++knownClasses;
                intent = IncludeSceneClass(intent, role, sceneClass, true);
            }
        }
        if (role == format::SceneRole::Boundary &&
            format::IsSceneClassIntended(intent, role, format::SceneClass::Field) == true)
        {
            outProblem = QStringLiteral("The Scene's Boundary role lists Field, but distance fields have no edge "
                                        "feature model. Remove Field from Boundary; it can stay in Blocker, Receiver "
                                        "and Surface.");
            return false;
        }
        if (classes.isArray() == false || classes.toArray().size() != knownClasses)
        {
            outProblem = QStringLiteral("The Scene's %1 role does not list each of Opaque, Masked, Transparent, "
                                        "Analytic, Voxel and Field at most once. Choose its classes again.")
                             .arg(GetSceneRoleName(role));
            return false;
        }
    }
    if (knownRoles == 0 || knownRoles != domains.size())
    {
        outProblem = QStringLiteral("The Scene's domains name no known role, or an unknown one. Choose the classes of "
                                    "Receiver, Blocker, Surface or Boundary again, or clear the domains.");
        return false;
    }
    outIntent = intent;
    return true;
}

QJsonObject WithRenderGraphSceneIntent(const QJsonObject& node, uint32 intent)
{
    QJsonObject domains;
    for (usize roleIndex = 0; roleIndex < format::SCENE_ROLE_COUNT; ++roleIndex)
    {
        const format::SceneRole role = static_cast<format::SceneRole>(roleIndex);
        if (format::IsSceneRoleDeclared(intent, role) == false)
        {
            continue;
        }
        QJsonArray classes;
        for (usize classIndex = 0; classIndex < format::SCENE_CLASS_COUNT; ++classIndex)
        {
            const format::SceneClass sceneClass = static_cast<format::SceneClass>(classIndex);
            if (format::IsSceneClassIntended(intent, role, sceneClass) == true)
            {
                classes.append(GetSceneClassName(sceneClass));
            }
        }
        domains.insert(GetSceneRoleField(role), classes);
    }
    QJsonObject result = node;
    const QString field = QString::fromLatin1(RENDER_GRAPH_SCENE_DOMAINS_FIELD);
    if (domains.isEmpty() == true)
    {
        result.remove(field);
    }
    else
    {
        result.insert(field, domains);
    }
    return result;
}

uint32 DeclareSceneRole(uint32 intent, format::SceneRole role, bool isDeclared) noexcept
{
    const uint32 declared = uint32{1} << (format::SCENE_ROLE_FLAG_SHIFT + static_cast<uint32>(role));
    return isDeclared == true ? intent | declared : intent & ~(declared | format::GetSceneRoleMask(role));
}

uint32 IncludeSceneClass(uint32 intent, format::SceneRole role, format::SceneClass sceneClass, bool isIncluded) noexcept
{
    const uint32 bit = format::GetSceneClassBit(role, sceneClass);
    const uint32 declared = DeclareSceneRole(intent, role, true);
    return isIncluded == true ? declared | bit : declared & ~bit;
}

uint32 ReadRenderGraphSceneService(const QJsonObject& roles)
{
    uint32 service = 0;
    for (usize roleIndex = 0; roleIndex < format::SCENE_ROLE_COUNT; ++roleIndex)
    {
        const format::SceneRole role = static_cast<format::SceneRole>(roleIndex);
        const QJsonObject record = roles.value(GetSceneRoleField(role)).toObject();
        for (usize classIndex = 0; classIndex < format::SCENE_CLASS_COUNT; ++classIndex)
        {
            const format::SceneClass sceneClass = static_cast<format::SceneClass>(classIndex);
            if (record.value(QStringLiteral("classes")).toArray().contains(QJsonValue(GetSceneClassName(sceneClass))) ==
                true)
            {
                service |= format::GetSceneClassBit(role, sceneClass);
            }
        }
        const QString quality = record.value(QStringLiteral("quality")).toString();
        service |= quality == QStringLiteral("Approximate") ? format::GetSceneApproximateBit(role)
                   : quality == QStringLiteral("Unproved")  ? format::GetSceneUnprovedBit(role)
                                                            : 0;
    }
    return format::IsSceneServiceAdmitted(service) == true ? service : 0;
}

uint32 MakeSceneIntentFromServices(const QVector<uint32>& services) noexcept
{
    uint32 intent = 0;
    for (usize roleIndex = 0; roleIndex < format::SCENE_ROLE_COUNT; ++roleIndex)
    {
        const format::SceneRole role = static_cast<format::SceneRole>(roleIndex);
        uint32 served = 0;
        bool isUnproved = false;
        for (const uint32 service : services)
        {
            served |= service & format::GetSceneRoleMask(role);
            isUnproved = isUnproved == true || format::IsSceneServiceUnproved(service, role) == true;
        }
        if (served != 0 && isUnproved == false)
        {
            intent = DeclareSceneRole(intent, role, true) | served;
        }
    }
    return intent;
}

bool FindRenderGraphOperationSource(
    const RenderGraphDocument& document,
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the drawing configuration, then an operation in it.
    const QString& configuration,
    const QString& operation,
    RenderGraphOperationSource& outSource)
{
    const QStringList parts = operation.split(QLatin1Char('/'));
    QJsonObject graph;
    // The first part is the root graph's ID, the last is the node, and those between name Subgraph nodes.
    if (parts.size() < 2 || parts.size() > RenderGraphHistory::MAX_PATH_DEPTH + 1 ||
        document.GetGraph(document.GetRootGraph(), graph) == false ||
        graph.value(QStringLiteral("id")).toString() != parts.first())
    {
        return false;
    }
    RenderGraphOperationSource source;
    RenderGraphHistoryLocation location;
    location.File = document.GetRootGraph();
    location.Configuration = configuration;
    source.Path.append(location);
    for (qsizetype i = 1; i + 1 < parts.size(); ++i)
    {
        const QJsonObject caller = FindNodeRecord(FindConfiguration(graph, source.Path.last().Configuration), parts[i]);
        const QString file = caller.value(QStringLiteral("asset")).toString();
        if (caller.value(QStringLiteral("kind")).toString() != QStringLiteral("Subgraph") ||
            document.GetGraph(file, graph) == false)
        {
            return false;
        }
        location.File = file;
        location.Configuration = caller.value(QStringLiteral("configuration")).toString();
        location.Instance = parts[i];
        source.Path.append(location);
    }
    if (FindNodeRecord(FindConfiguration(graph, source.Path.last().Configuration), parts.last()).isEmpty() == true)
    {
        return false;
    }
    source.Node = parts.last();
    outSource = foundation::Move(source);
    return true;
}
} // namespace ludus::editor
