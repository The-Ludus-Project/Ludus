#pragma once

// The open render graph and World as the World Data window sees them (WD6). It lists the graph's external Buffer
// inputs, edits their nodes through the graph document, and reflects record layouts with the project tools.
// RendererWorkspace feeds its context and carries out what it requests.

#include "internal/render_graph_document.h"
#include "internal/render_graph_job.h"
#include "internal/world_data_host.h"

#include <ludus/foundation/base/types.h>

#include <QByteArray>
#include <QHash>
#include <QList>
#include <QPair>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>

namespace ludus::editor
{
struct ToolingPaths;

/// What the workspace shows.
struct WorldDataGraphContext final
{
    /// Project-relative root graph, or empty when the open graph cannot hold World Data.
    QString Graph;
    /// Root configuration that the viewport builds.
    QString Configuration;
    /// Graph file and configuration on the canvas.
    QString CanvasFile;
    QString CanvasConfiguration;
    /// Build manifest and shader tool arguments of a reflection job.
    QString Manifest;
    QStringList ToolArguments;

    [[nodiscard]] bool operator==(const WorldDataGraphContext&) const = default;
};

/// Where the node of one input is declared.
struct WorldDataInputLocation final
{
    QString File;
    QString Configuration;
    QString Node;
};

/// GUI thread only. Borrows the document and tooling paths, which outlive it.
class WorldDataGraphHost final : public WorldDataHost
{
    Q_OBJECT
public:
    WorldDataGraphHost(RenderGraphDocument& inoutDocument,
                       const ToolingPaths& tooling,
                       QObject* parentOrNull = nullptr);
    ~WorldDataGraphHost() override;

    /// Follow the workspace and the document's current revision.
    void SetContext(const WorldDataGraphContext& context);
    /// Follow the World draft and its selection. A null World closes it.
    void SetWorld(const WorldDataWorld* worldOrNull, const QString& key, const QStringList& selection);
    void SetPoses(const WorldDataPoses& poses);
    /// Connect an element provider, which must outlive the connection. False for an empty or used ID.
    [[nodiscard]] bool AddProvider(const WorldDataProvider& provider);
    void RemoveProvider(const QString& id);
    /// What the preview draws, by input name.
    void SetRenderStates(const QHash<QString, WorldDataRenderState>& states);
    /// Find the node of an input of the open graph.
    [[nodiscard]] bool FindInput(const QString& input, WorldDataInputLocation& outLocation) const;
    /// Qualified names of the inputs that a node of the canvas declares. A Subgraph that several nodes open has one
    /// input for each of them.
    [[nodiscard]] QStringList
    FindNodeInputs(const QString& file, const QString& configuration, const QString& node) const;

    [[nodiscard]] const WorldDataWorld* GetWorldOrNull() const override
    {
        return mWorldOrNull;
    }
    [[nodiscard]] QString GetWorldKey() const override
    {
        return mWorldKey;
    }
    [[nodiscard]] WorldDataPoses GetPoses() const override
    {
        return mPoses;
    }
    [[nodiscard]] QStringList GetSelectedEntities() const override
    {
        return mSelection;
    }
    [[nodiscard]] bool SelectEntities(const QStringList& entities) override;
    [[nodiscard]] QList<WorldDataProvider> GetProviders() const override
    {
        return mProviders;
    }
    [[nodiscard]] QString GetGraph() const override
    {
        return mContext.Graph;
    }
    [[nodiscard]] QList<WorldDataInput> ListInputs() const override;
    [[nodiscard]] QList<WorldDataRecordType> ListRecordTypes() const override;
    [[nodiscard]] QString MakeInputName(const QString& label) const override;
    [[nodiscard]] bool ApplyInput(const WorldDataInput& input, QString& outError) override;
    void OpenRecordType(const WorldDataRecordType& type) override;
    void RebuildGraph() override;
    [[nodiscard]] QString GetShaderTarget() const override;
    [[nodiscard]] WorldDataLayout GetLayout(const WorldDataInput& input) override;
    [[nodiscard]] WorldDataRenderState GetRenderState(const QString& input) const override;

Q_SIGNALS:
    /// ApplyInput edited the document.
    void DocumentEdited();
    void EntitiesRequested(const QStringList& entities);
    void RecordTypeRequested(const QString& source, const QString& type);
    void BuildRequested();

private:
    /// One declared input. Configurations of one graph share the name of a repeated input.
    struct Declared final
    {
        WorldDataInput Input;
        WorldDataInputLocation Location;
    };
    /// Reflection of one struct for one state of the package's shader files.
    struct Reflected final
    {
        QByteArray Sources;
        WorldDataLayout Layout;
    };
    using RecordKey = QPair<QString, QString>;

    void collect(QList<Declared>& inoutInputs,
                 const QString& file,
                 const QString& configuration,
                 const QString& prefix,
                 foundation::int32 depth) const;
    /// File and configuration that receive a new node.
    void findNewNodePlace(QString& outFile, QString& outConfiguration) const;
    [[nodiscard]] QByteArray hashSources() const;
    void startReflection();
    void finishReflection(const RenderGraphJobResult& result);
    void failReflection(const QString& problem);

    RenderGraphDocument& mDocument;
    const ToolingPaths& mTooling;
    WorldDataGraphContext mContext;
    const WorldDataWorld* mWorldOrNull = nullptr;
    QString mWorldKey;
    QStringList mSelection;
    WorldDataPoses mPoses;
    QList<WorldDataProvider> mProviders;
    QHash<QString, WorldDataRenderState> mRenderStates;
    QList<Declared> mInputs;
    /// Hash of every file that a layout can depend on.
    QByteArray mSources;
    foundation::uint64 mRevision = 0;
    bool mHasContext = false;
    QHash<RecordKey, Reflected> mLayouts;
    QList<RecordKey> mQueue;
    RecordKey mActive;
    QByteArray mActiveSources;
    foundation::uint64 mRequest = 0;
    QTemporaryDir mTemporary;
    RenderGraphJob mJob;
};
} // namespace ludus::editor
