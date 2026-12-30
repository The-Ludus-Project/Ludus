#pragma once

// What the World Data window asks of the rest of the Editor (WD6): the active World, the open graph's inputs, layout
// reflection, element providers and the render that admitted a publication. RendererWorkspace implements it; tests
// supply a fixture host.

#include "internal/world_data_mapping.h"
#include "internal/world_data_preview.h"
#include "internal/world_data_render_state.h"

#include <ludus/foundation/base/types.h>

#include <QList>
#include <QObject>
#include <QString>
#include <QStringList>

namespace ludus::editor
{
class WorldDataWorld;

/// External Buffer input of the open render graph.
struct WorldDataInput final
{
    /// Qualified name, such as `Main/edges`. A new input has the name it will get.
    QString Name;
    /// Package-relative .luslh file and struct of one record.
    QString Source;
    QString Type;
    foundation::int32 Capacity = DEFAULT_WORLD_DATA_CAPACITY;

    [[nodiscard]] bool operator==(const WorldDataInput&) const = default;
};

/// Struct that a graph input can use.
struct WorldDataRecordType final
{
    QString Source;
    QString Type;

    [[nodiscard]] bool operator==(const WorldDataRecordType&) const = default;
};

/// Connected element provider. The Editor borrows it until it is disconnected.
struct WorldDataProvider final
{
    /// Stable ID saved with a declaration.
    QString Id;
    QString Label;
    /// Required. The host refuses to connect a provider without it.
    runtime::world_data::WorldElementProvider* ProviderOrNull = nullptr;
    /// For geometry projections, Complete includes every extracted feature, even those excluded by a predicate.
    bool ShouldCountFilteredElements = false;
};

/// Editor services behind the World Data window. GUI thread only.
class WorldDataHost : public QObject
{
    Q_OBJECT
public:
    using QObject::QObject;

    /// Open World, or null.
    [[nodiscard]] virtual const WorldDataWorld* GetWorldOrNull() const = 0;
    /// Identity of the open World, such as its path. It changes when another World opens.
    [[nodiscard]] virtual QString GetWorldKey() const = 0;
    /// Presented poses that differ from the World draft, such as a sequence scrub.
    [[nodiscard]] virtual WorldDataPoses GetPoses() const = 0;
    [[nodiscard]] virtual QStringList GetSelectedEntities() const = 0;
    /// Select entities in the World. False when none of them exists.
    [[nodiscard]] virtual bool SelectEntities(const QStringList& entities) = 0;

    [[nodiscard]] virtual QList<WorldDataProvider> GetProviders() const = 0;

    /// Project-relative root of the open graph, or empty.
    [[nodiscard]] virtual QString GetGraph() const = 0;
    [[nodiscard]] virtual QList<WorldDataInput> ListInputs() const = 0;
    [[nodiscard]] virtual QList<WorldDataRecordType> ListRecordTypes() const = 0;
    /// Unused qualified input name in the shown configuration.
    [[nodiscard]] virtual QString MakeInputName(const QString& label) const = 0;
    /// Create the input's node, or change its struct and capacity, as one undoable graph edit. An unchanged input
    /// succeeds without one. Failure changes nothing.
    [[nodiscard]] virtual bool ApplyInput(const WorldDataInput& input, QString& outError) = 0;
    /// Show the declaration of a struct in the code editor.
    virtual void OpenRecordType(const WorldDataRecordType& type) = 0;
    virtual void RebuildGraph() = 0;

    /// Shader target that the preview renders with, such as `metal`.
    [[nodiscard]] virtual QString GetShaderTarget() const = 0;
    /// Reflected layout of a struct. Neither fields nor a problem means reflection is running; LayoutChanged follows.
    [[nodiscard]] virtual WorldDataLayout GetLayout(const WorldDataInput& input) = 0;
    [[nodiscard]] virtual WorldDataRenderState GetRenderState(const QString& input) const = 0;

Q_SIGNALS:
    /// The World draft, its selection, or a presented pose changed.
    void WorldChanged();
    /// The open graph, its inputs or its shared shader files changed.
    void GraphChanged();
    void LayoutChanged();
    void ProvidersChanged();
    /// The preview admitted or rejected a publication.
    void RenderStateChanged();
};
} // namespace ludus::editor
