#pragma once

#include "internal/render_graph_history.h"

#include <ludus/foundation/base/types.h>

#include <ludus/content/render_graph_format/scene_domains.h>

#include <QJsonObject>
#include <QString>
#include <QVector>

// Authoring model of a Scene node's `domains`: which World classes the Scene supplies to each role. The Editor edits
// the same intent word that the cooker writes (scene_domains.h), so a declaration has one representation everywhere.
// docs/development/render-graph-scene-shaders.md, "Declare scene domains per role", owns the rules.
namespace ludus::editor
{
class RenderGraphDocument;

/// JSON field of a Scene node that holds its domains, also the field name that a build diagnostic reports.
inline constexpr const char* RENDER_GRAPH_SCENE_DOMAINS_FIELD = "domains";

/// Authored role name, such as `receiver`.
[[nodiscard]] QString GetSceneRoleField(content::render_graph_format::SceneRole role);
/// Displayed role name, such as `Receiver`.
[[nodiscard]] QString GetSceneRoleName(content::render_graph_format::SceneRole role);
/// One sentence that says what the role means for an object.
[[nodiscard]] QString DescribeSceneRole(content::render_graph_format::SceneRole role);
/// Authored and displayed class name, such as `Opaque`.
[[nodiscard]] QString GetSceneClassName(content::render_graph_format::SceneClass sceneClass);

/// Read the domains of a Scene node as an intent word; zero when it declares none.
/// @param outIntent Unchanged on failure.
/// @param outProblem Names the malformed role or class and the repair on failure; empty on success.
[[nodiscard]] bool
ReadRenderGraphSceneIntent(const QJsonObject& node, foundation::uint32& outIntent, QString& outProblem);
/// Copy of node that declares intent, in canonical role and class order. A zero intent removes the field.
/// @pre intent satisfies IsSceneIntentAdmitted.
[[nodiscard]] QJsonObject WithRenderGraphSceneIntent(const QJsonObject& node, foundation::uint32 intent);
/// Declare a role, keeping its classes, or remove its declaration together with them.
[[nodiscard]] foundation::uint32
DeclareSceneRole(foundation::uint32 intent, content::render_graph_format::SceneRole role, bool isDeclared) noexcept;
/// Include a class in a role or exclude it. Either choice declares the role.
[[nodiscard]] foundation::uint32 IncludeSceneClass(foundation::uint32 intent,
                                                   content::render_graph_format::SceneRole role,
                                                   content::render_graph_format::SceneClass sceneClass,
                                                   bool isIncluded) noexcept;
/// Service word of one pass from the names sidecar's `scene.services[].roles`; zero when it is malformed.
[[nodiscard]] foundation::uint32 ReadRenderGraphSceneService(const QJsonObject& roles);
/// Intent that a graph whose passes have these service words satisfies: every role that a pass serves, with the classes
/// served. Roles that no pass serves, or that a pass leaves unproved, stay undeclared.
[[nodiscard]] foundation::uint32 MakeSceneIntentFromServices(const QVector<foundation::uint32>& services) noexcept;

/// Caller path and node that author one operation of a built graph.
struct RenderGraphOperationSource final
{
    QVector<RenderGraphHistoryLocation> Path; ///< From the root graph to the graph file that holds Node.
    QString Node;                             ///< Node ID in the last location.
};
/// Resolve an expanded operation ID, such as `Main/transport/trace`, through the current draft's Subgraph nodes.
/// @param configuration Root configuration the operation was built from.
/// @param outSource Unchanged on failure.
/// @return False when a Subgraph on the way, or the node itself, no longer exists in the draft.
[[nodiscard]] bool FindRenderGraphOperationSource(const RenderGraphDocument& document,
                                                  const QString& configuration,
                                                  const QString& operation,
                                                  RenderGraphOperationSource& outSource);
} // namespace ludus::editor
