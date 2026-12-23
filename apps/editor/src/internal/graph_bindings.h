#pragma once

// Editor model of ludus.rendering.json, the project's World and scene graph bindings (WB2).
// docs/architecture/render-graph-authoring.md#world-and-scene-graph-bindings owns the design;
// docs/development/render-graph-authoring.md#bind-a-graph-to-worlds-and-scenes the workflow.
// The project tools own the schema, bounds and validation (scripts/python/ludus_tools/render_graph_bindings.py):
// these edits keep a draft structurally coherent and explain what changes, and Save asks the tools to validate it.

#include <ludus/foundation/base/types.h>

#include "internal/render_graph_job.h"

#include <QJsonObject>
#include <QPair>
#include <QString>
#include <QStringList>
#include <QVector>

namespace ludus::editor
{
/// Key of the built-in Engine Raster choice. It has no project file and one configuration.
[[nodiscard]] QString GetEngineRasterGraphKey();
/// The only configuration of the Engine Raster choice.
[[nodiscard]] QString GetEngineRasterConfiguration();
/// Saved file name beside ludus.project.json.
[[nodiscard]] QString GetGraphBindingsFileName();

/// The shared choices (empty Path) or one World or standalone scene target, by project-relative path.
struct GraphBindingScope final
{
    GraphBindingTarget Kind = GraphBindingTarget::World;
    QString Path;

    /// True for the shared choices that unlisted targets inherit.
    [[nodiscard]] bool IsShared() const noexcept
    {
        return Path.isEmpty();
    }
    [[nodiscard]] bool operator==(const GraphBindingScope& other) const = default;
};

/// Stable text identity of a scope ("shared", "world:assets/a.world.json" or "scene:…") for maps and widgets.
[[nodiscard]] QString GetGraphBindingScopeKey(const GraphBindingScope& scope);
/// Inverse of GetGraphBindingScopeKey; false for text it did not produce.
[[nodiscard]] bool ParseGraphBindingScopeKey(const QString& key, GraphBindingScope& outScope);
/// Readable name: "Shared choices", "World assets/title.world.json" or "Scene assets/study.luscene.json".
[[nodiscard]] QString DescribeGraphBindingScope(const GraphBindingScope& scope);

/// An allowed list and its starting graph and configuration.
struct GraphBindingChoice final
{
    QStringList Allowed;
    QString DefaultGraph;
    QString DefaultConfiguration;

    [[nodiscard]] bool operator==(const GraphBindingChoice& other) const = default;
};

/// A target row: its choices replace the shared ones.
struct GraphBindingRow final
{
    GraphBindingScope Target;
    GraphBindingChoice Choice;

    [[nodiscard]] bool operator==(const GraphBindingRow& other) const = default;
};

/// A declared project root: a stable key and its project-relative main.lurender.json.
struct GraphBindingRoot final
{
    QString Key;
    QString Path;

    [[nodiscard]] bool operator==(const GraphBindingRoot& other) const = default;
};

/// One revision of the bindings draft. IsPresent is false for a project without ludus.rendering.json, which
/// keeps legacy discovery. Values copy freely and compare by content, as DocumentHistory requires.
struct GraphBindings final
{
    bool IsPresent = false;
    QVector<GraphBindingRoot> Graphs;
    GraphBindingChoice Shared;
    QVector<GraphBindingRow> Targets;

    [[nodiscard]] bool operator==(const GraphBindings& other) const = default;

    /// Root path of a declared key; empty for Engine Raster or an undeclared key.
    [[nodiscard]] QString GetRootPath(const QString& key) const;
    /// Key declared for a root path; empty when the root is unassigned.
    [[nodiscard]] QString FindKey(const QString& rootPath) const;
    /// The scope's own row, or null when it inherits the shared choices (always null for shared).
    [[nodiscard]] const GraphBindingRow* FindRowOrNull(const GraphBindingScope& scope) const;
    /// The choices a scope uses: its row, or the shared choices.
    [[nodiscard]] const GraphBindingChoice& GetEffectiveChoice(const GraphBindingScope& scope) const;
    /// True when the key is Engine Raster or declared in Graphs.
    [[nodiscard]] bool IsKnownGraph(const QString& key) const;
};

/// What the project tools report about one root, declared or discovered.
struct GraphBindingRootInfo final
{
    QString Key;
    QString Path;
    QString DefaultConfiguration;
    QStringList Configurations;
    /// Why the root cannot be used (missing, not a containing graph...), with its repair; empty when usable.
    QString Error;
};

/// The project facts behind the draft: describe-bindings' answer.
struct GraphBindingProject final
{
    /// Engine Raster and every declared root of the saved (or unreadable) file.
    QVector<GraphBindingRootInfo> Roots;
    /// Packages that discovery finds today, with the keys first setup proposes.
    QVector<GraphBindingRootInfo> Candidates;
    QStringList Worlds;
    QStringList Scenes;
    /// True when the project lists more targets than the tools report.
    bool IsTruncated = false;
    /// First setup: today's discovery roots as shared choices with today's default.
    GraphBindings Proposal;
    /// The saved file's first validation failure: its field and the message with its repair.
    QString ErrorField;
    QString ErrorMessage;

    /// Root facts for a key: a declared root, then a candidate's proposed key; null when unknown.
    [[nodiscard]] const GraphBindingRootInfo* FindRootOrNull(const QString& key) const;
    /// Root facts by project-relative root path; null when the tools reported none.
    [[nodiscard]] const GraphBindingRootInfo* FindRootByPathOrNull(const QString& path) const;
    /// Every World, then every standalone scene, as scopes.
    [[nodiscard]] QVector<GraphBindingScope> GetTargets() const;
};

/// Read a version 1 document into a draft. False with an explanation for a shape this model cannot show; the
/// project tools remain the authority on validity.
[[nodiscard]] bool ParseGraphBindings(const QJsonObject& document, GraphBindings& outBindings, QString& outError);
/// The draft as a version 1 document. Only call for a present draft.
[[nodiscard]] QJsonObject WriteGraphBindings(const GraphBindings& bindings);
/// Read describe-bindings' payload. outSaved receives the saved document, or the proposal's empty legacy state
/// when the project has no file. False when the payload itself is malformed.
[[nodiscard]] bool ParseGraphBindingProject(const QJsonObject& payload,
                                            GraphBindingProject& outProject,
                                            GraphBindings& outSaved,
                                            QString& outError);

/// Give a target its own row, starting as a copy of the shared choices.
[[nodiscard]] bool
CustomizeGraphBindingTarget(GraphBindings& inoutBindings, const GraphBindingScope& target, QString& outError);
/// Remove a target's row so it inherits the shared choices again.
[[nodiscard]] bool
UseSharedGraphChoices(GraphBindings& inoutBindings, const GraphBindingScope& target, QString& outError);
/// Allow a graph in a scope. An undeclared key needs rootPath, which declares it.
[[nodiscard]] bool AddGraphChoice(GraphBindings& inoutBindings,
                                  const GraphBindingScope& scope,
                                  const QString& key,
                                  const QString& rootPath,
                                  QString& outError);
/// Remove a graph from a scope's list. Refuses its default and its last choice, naming the repair.
[[nodiscard]] bool
RemoveGraphChoice(GraphBindings& inoutBindings, const GraphBindingScope& scope, const QString& key, QString& outError);
/// Make an allowed graph and one of its configurations the scope's starting choice.
[[nodiscard]] bool SetDefaultGraphChoice(GraphBindings& inoutBindings,
                                         const GraphBindingScope& scope,
                                         const QString& key,
                                         const QString& configuration,
                                         QString& outError);
/// Move a target row to another World or scene, for example after its file moved.
[[nodiscard]] bool RetargetGraphBinding(GraphBindings& inoutBindings,
                                        const GraphBindingScope& from,
                                        const GraphBindingScope& to,
                                        QString& outError);
/// Point a declared key at another root, for example after its package moved.
[[nodiscard]] bool
RebindGraphRoot(GraphBindings& inoutBindings, const QString& key, const QString& rootPath, QString& outError);
/// Undeclare a root. Refuses while it is any default or any list's only choice, naming those scopes.
[[nodiscard]] bool RemoveGraphRoot(GraphBindings& inoutBindings, const QString& key, QString& outError);

/// Where one graph can be selected.
struct GraphBindingUse final
{
    GraphBindingScope Scope;
    /// The target has no row and receives the graph through the shared choices.
    bool IsInherited = false;
    /// The graph is the scope's starting graph.
    bool IsDefault = false;
    QString Configuration;
};

/// Shared choices, rows and every known inheriting target that can select key, in that order.
[[nodiscard]] QVector<GraphBindingUse>
FindGraphBindingUses(const GraphBindings& bindings, const QString& key, const QVector<GraphBindingScope>& knownTargets);
/// Scopes whose starting choice is this root configuration.
[[nodiscard]] QVector<GraphBindingScope>
FindGraphConfigurationUses(const GraphBindings& bindings, const QString& key, const QString& configuration);
/// Declared keys whose root is path or lies inside the folder path (both project-relative).
[[nodiscard]] QStringList FindGraphRootsAt(const GraphBindings& bindings, const QString& path);
/// proposedKey, or proposedKey with a numeric suffix, so no declared key matches it ignoring case.
[[nodiscard]] QString GetAvailableGraphKey(const GraphBindings& bindings, const QString& proposedKey);
/// The key a root path is or would be declared with: its declared key, the tools' first-setup key, or a key made
/// from its package folder name; unique among declared keys.
[[nodiscard]] QString
ProposeGraphKey(const GraphBindings& bindings, const GraphBindingProject& project, const QString& rootPath);
/// Text for a list of scopes, one per line.
[[nodiscard]] QString DescribeGraphBindingScopes(const QVector<GraphBindingScope>& scopes);

/// Canvas binding: make one root available to chosen targets.
struct GraphBindingRequest final
{
    QString Key;
    /// Declares Key when it is not yet declared.
    QString RootPath;
    /// May contain the shared scope.
    QVector<GraphBindingScope> Selected;
    /// Remove the graph from the shared choices and every list that is not selected.
    bool IsExclusive = false;
    /// Make the graph the starting choice of the selected scopes.
    bool ShouldMakeDefault = false;
    QString Configuration;
    /// Scope key → graph that becomes the starting choice where the request removes the old one.
    QVector<QPair<QString, QString>> Replacements;
};

/// How one scope's availability of the requested graph changes.
struct GraphBindingChange final
{
    GraphBindingScope Scope;
    bool IsInheritedBefore = false;
    bool IsInheritedAfter = false;
    bool WasAvailable = false;
    bool IsAvailable = false;
    /// "graph / configuration" before and after; equal when the starting choice is unchanged.
    QString DefaultBefore;
    QString DefaultAfter;
    /// The request removed this list's starting graph (or emptied it) and no replacement was supplied.
    bool IsReplacementNeeded = false;
};

/// The result of a request and every scope it changes, before anything is applied.
struct GraphBindingPlan final
{
    GraphBindings Result;
    QVector<GraphBindingChange> Changes;
    /// Lists that need a replacement starting graph before the plan can be applied.
    QVector<GraphBindingScope> MissingReplacements;
    /// Why the request cannot be planned at all; empty when it can.
    QString Error;

    /// True when the plan is complete and changes something.
    [[nodiscard]] bool CanApply() const noexcept
    {
        return Error.isEmpty() == true && MissingReplacements.isEmpty() == true && Changes.isEmpty() == false;
    }
};

/// Plan a canvas binding against the current draft (a missing file starts from project.Proposal). Lists every
/// shared, row and known inheriting target whose access or starting choice changes, so the author sees what
/// narrows and what widens before applying it.
[[nodiscard]] GraphBindingPlan
PlanGraphBinding(const GraphBindings& bindings, const GraphBindingProject& project, const GraphBindingRequest& request);
} // namespace ludus::editor
