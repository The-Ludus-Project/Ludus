#include "internal/world_data_live_set.h"

#include "internal/world_data_document.h"

#include <ludus/foundation/base/core.h>

namespace ludus::editor
{
WorldDataLiveSet::WorldDataLiveSet(WorldDataDocument& inoutDocument, WorldDataHost& inoutHost, QObject* parentOrNull)
    : QObject(parentOrNull), mDocument(inoutDocument), mHost(inoutHost)
{
    // A zero delay joins the changes of one event-loop pass, such as an edit and the selection that follows it.
    mTimer.setSingleShot(true);
    mTimer.setInterval(0);
    connect(&mTimer, &QTimer::timeout, this, &WorldDataLiveSet::refresh);
    connect(&mDocument, &WorldDataDocument::Changed, this, &WorldDataLiveSet::schedule);
    connect(&mHost, &WorldDataHost::WorldChanged, this, &WorldDataLiveSet::schedule);
    connect(&mHost, &WorldDataHost::GraphChanged, this, &WorldDataLiveSet::schedule);
    connect(&mHost, &WorldDataHost::LayoutChanged, this, &WorldDataLiveSet::schedule);
    connect(&mHost, &WorldDataHost::ProvidersChanged, this, &WorldDataLiveSet::schedule);
    schedule();
}

WorldDataLiveSet::~WorldDataLiveSet() = default;

const WorldDataSnapshot* WorldDataLiveSet::FindSnapshotOrNull(const QString& entry) const
{
    for (const WorldDataPublication& publication : mPublications)
    {
        if (publication.Entry == entry)
        {
            return &publication.Preview->GetSnapshot();
        }
    }
    return nullptr;
}

void WorldDataLiveSet::Flush()
{
    if (mTimer.isActive() == true)
    {
        mTimer.stop();
        refresh();
    }
}

void WorldDataLiveSet::schedule()
{
    if (mTimer.isActive() == false)
    {
        mTimer.start();
    }
}

void WorldDataLiveSet::refresh()
{
    const QString graph = mHost.GetGraph();
    const WorldDataWorld* worldOrNull = mHost.GetWorldOrNull();
    const QList<WorldDataInput> inputs = mHost.ListInputs();
    const QString target = mHost.GetShaderTarget();
    const QString worldKey = mHost.GetWorldKey();
    const WorldDataPoses poses = mHost.GetPoses();
    QList<WorldDataPublication> next;
    bool isChanged = false;
    for (const WorldDataEntry& entry : mDocument.GetDraft().Entries)
    {
        if (graph.isEmpty() == true || entry.Graph != graph)
        {
            continue;
        }
        WorldDataPublication publication{ .Entry = entry.Id, .Input = entry.Input, .Preview = {} };
        for (const WorldDataPublication& previous : mPublications)
        {
            if (graph == mGraph && previous.Entry == entry.Id && previous.Input == entry.Input)
            {
                publication.Preview = previous.Preview;
            }
        }
        if (publication.Preview.isNull() == true)
        {
            publication.Preview = QSharedPointer<WorldDataPreview>::create();
            isChanged = true;
        }
        WorldDataPreview& preview = *publication.Preview;
        const foundation::uint64 version = preview.GetSnapshot().Version;
        const QString problem = preview.GetSnapshot().Problem;
        const bool hasPreviousRecords = preview.GetSnapshot().HasRecords;
        const WorldDataInput* inputOrNull = nullptr;
        for (const WorldDataInput& input : inputs)
        {
            inputOrNull = input.Name == entry.Input ? &input : inputOrNull;
        }
        WorldDataProvider selected;
        for (const WorldDataProvider& provider : mHost.GetProviders())
        {
            if (provider.Id == entry.Extraction.Provider)
            {
                selected = provider;
                break;
            }
        }
        if (inputOrNull == nullptr)
        {
            preview.Fail(WorldDataProblemPlace::Layout,
                         QStringLiteral("%1 has no World Data input named %2. Choose another input, or create it.")
                             .arg(graph, entry.Input));
        }
        else if (worldOrNull == nullptr)
        {
            preview.Fail(WorldDataProblemPlace::Selection, QStringLiteral("Open a World to publish its records."));
        }
        else
        {
            const WorldDataLayout layout = mHost.GetLayout(*inputOrNull);
            static_cast<void>(preview.Refresh(
            {
                .World = *worldOrNull,
                .WorldKey = worldKey,
                .Entry = entry,
                .Layout = layout,
                .Target = target,
                .ProviderOrNull = selected.ProviderOrNull,
                .ShouldCountFilteredElements = selected.ShouldCountFilteredElements,
                .Poses = poses,
            }));
        }
        // Another World drops the records of the previous one, even when both fail alike.
        const WorldDataSnapshot& snapshot = preview.GetSnapshot();
        isChanged = isChanged == true || snapshot.Version != version || snapshot.Problem != problem ||
                    snapshot.HasRecords != hasPreviousRecords;
        next.append(publication);
    }
    isChanged = isChanged == true || next.size() != mPublications.size();
    mPublications = foundation::Move(next);
    mGraph = graph;
    if (isChanged == true)
    {
        Q_EMIT Changed();
    }
}
} // namespace ludus::editor
