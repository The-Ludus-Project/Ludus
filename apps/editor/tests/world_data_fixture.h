#pragma once

// A World with half-planes under a hinge, a synthetic fence provider and a host without a render graph, for the World
// Data tests. The provider is the runtime's own fixture, so these tests do not depend on a production adapter.

#include "internal/world_data_host.h"
#include "internal/world_document.h"
#include "internal/world_document_data.h"

#include <ludus/foundation/base/core.h>

#include "fence_world.hpp"

#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

namespace ludus::editor
{
class WorldDataFieldTree;
} // namespace ludus::editor

namespace ludus::editor::tests
{
/// Two objects of one preset at X = 1 m and 2 m, and a hinge that can carry them.
class WorldDataTestWorld final
{
public:
    explicit WorldDataTestWorld(const QString& preset = QStringLiteral("Analytic Half-Plane"));

    [[nodiscard]] QString Create(const QString& preset, foundation::float64 x);
    void SetProperty(const QString& entity, const QString& component, const QString& property, const QJsonValue& value);
    /// Rotate the hinge about World Z.
    void RotateHinge(foundation::float64 degrees);

    WorldDocument Document;
    WorldDocumentData Data{Document};
    QString Left;
    QString Right;
    QString Hinge;
};

/// Record `{ float32x3 OriginWorld; float32x3 DirectionWorld; uint32 Side; }` in 32 bytes.
[[nodiscard]] WorldDataLayout MakeEdgeLayout(foundation::int32 capacity);
/// A declaration that maps each half-plane to OriginWorld, DirectionWorld and a constant Side.
[[nodiscard]] WorldDataEntry MakeSurfaceEntry();
/// A declaration that expands each half-plane into the fence provider's edges.
[[nodiscard]] WorldDataEntry MakeFenceEntry();

/// Host with one graph, `graphs/room/main.lurender.json`, and settable answers.
class WorldDataTestHost final : public WorldDataHost
{
public:
    explicit WorldDataTestHost(WorldDataTestWorld& inoutWorld);

    /// Report an edit of the World draft.
    void NotifyWorld();
    /// Open another World, which outlives this host. The graph stays open.
    void OpenWorld(WorldDataTestWorld& inoutWorld, const QString& key);
    /// Replace the reflected struct, as a shader edit does.
    void SetLayout(const WorldDataLayout& layout);
    void SetRenderState(const WorldDataRenderState& state);
    void SetProviders(const QList<WorldDataProvider>& providers);

    [[nodiscard]] const WorldDataWorld* GetWorldOrNull() const override;
    [[nodiscard]] QString GetWorldKey() const override;
    [[nodiscard]] WorldDataPoses GetPoses() const override;
    [[nodiscard]] QStringList GetSelectedEntities() const override;
    [[nodiscard]] bool SelectEntities(const QStringList& entities) override;
    [[nodiscard]] QList<WorldDataProvider> GetProviders() const override;
    [[nodiscard]] QString GetGraph() const override;
    [[nodiscard]] QList<WorldDataInput> ListInputs() const override;
    [[nodiscard]] QList<WorldDataRecordType> ListRecordTypes() const override;
    [[nodiscard]] QString MakeInputName(const QString& label) const override;
    [[nodiscard]] bool ApplyInput(const WorldDataInput& input, QString& outError) override;
    void OpenRecordType(const WorldDataRecordType& type) override;
    void RebuildGraph() override;
    [[nodiscard]] QString GetShaderTarget() const override;
    [[nodiscard]] WorldDataLayout GetLayout(const WorldDataInput& input) override;
    [[nodiscard]] WorldDataRenderState GetRenderState(const QString& input) const override;

    QStringList Selection;
    QList<WorldDataInput> Inputs;
    QList<WorldDataRecordType> OpenedTypes;
    /// Refusal of the next ApplyInput, or empty.
    QString Refusal;
    foundation::int32 RebuildCount = 0;

private:
    WorldDataTestWorld* mWorld;
    QString mWorldKey = QStringLiteral("room");
    WorldDataLayout mLayout;
    WorldDataRenderState mRender;
    QList<WorldDataProvider> mProviders;
};

/// Connect the runtime's fence fixture as `fence-fixture`.
[[nodiscard]] WorldDataProvider MakeFenceProvider(runtime::world_data::tests::FenceWorld& inoutFences);

/// Drag a source onto a shader field and drop it, as a pointer does.
void DropSource(WorldDataFieldTree& inoutFields, const QString& destination, const QString& source);
} // namespace ludus::editor::tests
