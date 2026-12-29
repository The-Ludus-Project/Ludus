#include "internal/document_well.h"
#include "internal/main_window.h"
#include "internal/render_preview.h"
#include "internal/renderer_workspace.h"
#include "internal/world_data_document.h"
#include "internal/world_data_graph_host.h"
#include "internal/world_document_data.h"
#include "internal/world_document_screens.h"
#include "internal/world_workspace.h"

#include <ludus/foundation/base/core.h>

#include <QFileInfo>
#include <QMenu>
#include <QMessageBox>

// World Data of the open project (WD6): one declaration document that the graph canvas, the World Data window and the
// project's save share. ludus.world-data.json sits beside ludus.project.json.
namespace ludus::editor
{
void MainWindow::setupWorldData()
{
    mWorldDataOrNull = new WorldDataDocument(this);
    Renderer_->SetWorldData(*mWorldDataOrNull);
    connect(mWorldDataOrNull, &WorldDataDocument::Changed, this, &MainWindow::RenderDocumentActions);
    connect(mWorldDataOrNull, &WorldDataDocument::Changed, this, &MainWindow::renderDocumentTitles);
    connect(mWorldDataOrNull, &WorldDataDocument::Changed, this, &MainWindow::RenderCapabilities);
    mWorldDocumentData.Reset(new WorldDocumentData(World_->Document(), World_));
    mWorldScreens.Reset(new WorldDocumentScreens(*mWorldDocumentData));
    const bool hasProvider = Renderer_->GetWorldDataHostOrNull()->AddProvider(
    {
        .Id = QStringLiteral("evaluatedGeometry"),
        .Label = QStringLiteral("Evaluated Geometry"),
        .ProviderOrNull = &mWorldScreens->GetProvider(),
    });
    LUDUS_REQUIRE(hasProvider == true);
    const auto followWorld = [this]() {
        if (mWorldDataPath != World_->Path())
        {
            mWorldDataPath = World_->Path();
            mWorldScreens->Reset();
        }
        Renderer_->SetWorldDataWorld(World_->Document().Loaded() == true ? mWorldDocumentData.Get() : nullptr,
                                     World_->Path(),
                                     World_->GetSelectedEntities(),
                                     mWorldDocumentData->IsShownBy(World_->GetRenderPreview().Scene().SourceWorld));
    };
    // DocumentChanged also follows a selection change.
    connect(World_, &WorldWorkspace::DocumentChanged, this, [this, followWorld]() {
        mWorldDocumentData->FollowDocument();
        followWorld();
    });
    // A scene can show an uncommitted draft, so the records follow the World state that the viewport draws.
    connect(Renderer_, &RendererWorkspace::PreviewWorldChanged, this, [this, followWorld]() {
        mWorldDocumentData->FollowScene(World_->GetRenderPreview().Scene().SourceWorld);
        followWorld();
    });
    connect(Renderer_, &RendererWorkspace::WorldEntitiesRequested, this, [this](const QStringList& entities) {
        static_cast<void>(mDocuments->OpenDocument(World_));
        static_cast<void>(World_->SelectEntities(entities));
    });
    followWorld();
}

void MainWindow::addWorldDataMenu(QMenu& inoutToolsMenu)
{
    QMenu* menu = inoutToolsMenu.addMenu(QStringLiteral("World &Data"));
    menu->setObjectName(QStringLiteral("toolsWorldDataMenu"));
    menu->menuAction()->setStatusTip(
        QStringLiteral("Map fields of World entities to records that the open render graph reads."));
    connect(menu, &QMenu::aboutToShow, this, [this, menu]() {
        menu->clear();
        Renderer_->PopulateWorldDataMenu(*menu);
    });
}

bool MainWindow::saveWorldData()
{
    if (mWorldDataOrNull->IsDirty() == false || mWorldDataOrNull->Save() == true)
    {
        return true;
    }
    QMessageBox::warning(this, QStringLiteral("World Data not saved"), mWorldDataOrNull->GetMessage());
    return false;
}
} // namespace ludus::editor
