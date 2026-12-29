// Add World Preset > Kit Assembly: adds an installed kit assembly to the open World as ordinary entities.
#include "internal/builtin_world.h"
#include "internal/editor_identity.h"
#include "internal/kit_assembly.h"
#include "internal/world_workspace.h"

#include <QAction>
#include <QMenu>

namespace ludus::editor
{
void WorldWorkspace::populateKitAssemblies(QMenu& inoutMenu)
{
    inoutMenu.clear();
    QList<KitAssemblyChoice> choices;
    QString error;
    const bool isRead = TryListKitAssemblies(Root_, choices, error);
    if (isRead == false || choices.isEmpty() == true)
    {
        QAction* explanation =
            inoutMenu.addAction(isRead == false ? QStringLiteral("The installed kit cannot be read")
                                                : QStringLiteral("None installed: use Tools > Environment Packs"));
        explanation->setEnabled(false);
        if (isRead == false)
        {
            Changed(error);
        }
        return;
    }
    for (const KitAssemblyChoice& choice : choices)
    {
        QAction* action = inoutMenu.addAction(choice.Name);
        action->setObjectName(QStringLiteral("worldKitAssembly.") + choice.Id);
        action->setEnabled(mAddEntity->isEnabled() == true && IsBuiltInWorld(Document_) == true);
        connect(action, &QAction::triggered, this, [this, id = choice.Id]() { static_cast<void>(AddKitAssembly(id)); });
    }
}

bool WorldWorkspace::AddKitAssembly(const QString& assembly)
{
    if (Document_.Loaded() == false || Pending_ == true || SceneBusy() == true || mAddEntity->isEnabled() == false ||
        IsBuiltInWorld(Document_) == false)
    {
        Changed(QStringLiteral("Open a default World, apply pending edits and wait until it is ready, then add the kit "
                               "assembly."));
        return false;
    }
    if (Document_.HasUuidRecords() == true)
    {
        Changed(QStringLiteral("This World uses version-2 records, which cannot hold imported meshes yet. Create a "
                               "World with New World… and add the kit assembly there."));
        return false;
    }
    QString seed;
    if (TryGenerateUuidText(mEntropy, seed) == false)
    {
        Changed(QStringLiteral("The operating system supplied no random data for new entity IDs; try again."));
        return false;
    }
    QJsonObject kitWorld;
    QStringList pieces;
    QString error;
    if (TryMakeKitAssemblyWorld(Root_, assembly, seed, kitWorld, error) == false ||
        Document_.Restore(MergeKitAssemblyWorld(Document_.Draft(), kitWorld, pieces), error, "Add Kit Assembly") ==
            false)
    {
        Changed(error);
        return false;
    }
    Selected_ = pieces.value(0);
    mSelectedEntities = pieces;
    Render();
    Snapshot();
    Changed(QStringLiteral("Added %1 kit pieces and selected them, so the whole assembly can be moved. A piece's other "
                           "parts follow its first one. Undo is available.")
                .arg(pieces.size()));
    return true;
}
} // namespace ludus::editor
