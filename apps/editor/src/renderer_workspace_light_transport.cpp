#include "internal/renderer_workspace.h"

#include "internal/disclosure_button.h"
#include "internal/graph_properties_layout.h"

#include "internal/render_graph_light_transport.h"
#include "internal/render_graph_light_transport_editor.h"

#include <ludus/foundation/base/core.h>

#include <QAction>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QJsonObject>
#include <QLabel>
#include <QMenu>
#include <QToolButton>

// RGB/Wave render-mode authoring: the root graph's `light_transport` declaration, which the World
// viewport's Render mode menu reads (world_graph_view.cpp). Properties, the canvas Render Modes
// dialog and the configuration menu all request the one document edit below.
namespace ludus::editor
{
namespace
{
/// The declaration without names that are not configurations, so a stale half can be replaced.
RenderGraphLightTransport KeepExistingModes(const RenderGraphLightTransport& transport,
                                            const QStringList& configurations)
{
    return
    {
        .Rgb = configurations.contains(transport.Rgb) == true ? transport.Rgb : QString(),
        .Wave = configurations.contains(transport.Wave) == true ? transport.Wave : QString(),
    };
}
} // namespace

bool RendererWorkspace::canEditLightTransport(QString& outReason) const
{
    QJsonObject graph;
    if (mDocument.IsLoaded() == false || mDocument.GetGraph(mDocument.GetRootGraph(), graph) == false)
    {
        outReason = QStringLiteral("Open a project render graph to choose its render modes.");
        return false;
    }
    if (mSelectedFile != mDocument.GetRootGraph())
    {
        outReason = QStringLiteral("Render modes belong to the project's root graph, %1. Open one of its "
                                   "configurations first.")
                        .arg(mDocument.GetRootGraph());
        return false;
    }
    if (ListRenderGraphConfigurations(graph).size() < 2)
    {
        outReason = QStringLiteral("RGB and Wave need two configurations. Add or duplicate a configuration first.");
        return false;
    }
    if (CanCreateSubgraph() == false)
    {
        outReason = QStringLiteral("Resolve the external source conflict before choosing render modes.");
        return false;
    }
    outReason.clear();
    return true;
}

bool RendererWorkspace::SetLightTransport(const RenderGraphLightTransport& transport)
{
    return setLightTransport(transport, nullptr);
}

bool RendererWorkspace::setLightTransport(const RenderGraphLightTransport& transport,
                                          RenderGraphLightTransportEditor* editOriginOrNull)
{
    QString error;
    if (canEditLightTransport(error) == false)
    {
        mStatus->setText(error);
        if (editOriginOrNull != nullptr)
        {
            editOriginOrNull->ShowProblem(error);
        }
        return false;
    }
    const RenderGraphDocumentStatus status = mDocument.SetLightTransport(mDocument.GetRootGraph(), transport, error);
    if (status != RenderGraphDocumentStatus::Ok)
    {
        mStatus->setText(error);
        if (editOriginOrNull != nullptr)
        {
            editOriginOrNull->ShowProblem(error);
        }
        return false;
    }
    // Properties keeps its own controls; a dialog's edit refreshes the Properties copy.
    documentEdited(status,
                   editOriginOrNull == nullptr || mInspector->isAncestorOf(editOriginOrNull) == false,
                   editOriginOrNull);
    mStatus->setText(transport.IsEmpty() == true
                         ? QStringLiteral("Cleared the render modes. The World viewport lists this graph's "
                                          "configurations by name. Undo restores them; Save publishes.")
                         : QStringLiteral("RGB builds %1 and Wave builds %2 in the World viewport's Render mode "
                                          "menu. Undo restores the previous modes; Save publishes.")
                               .arg(transport.Rgb, transport.Wave));
    return true;
}

bool RendererWorkspace::UseSelectedConfigurationAs(RenderGraphLightTransportMode mode)
{
    QString reason;
    QJsonObject graph;
    if (canEditLightTransport(reason) == false || mDocument.GetGraph(mDocument.GetRootGraph(), graph) == false)
    {
        mStatus->setText(reason);
        return false;
    }
    const RenderGraphLightTransport current =
        KeepExistingModes(ReadRenderGraphLightTransport(graph), ListRenderGraphConfigurations(graph));
    const RenderGraphLightTransport next = AssignRenderGraphLightTransport(current, mode, mSelectedConfiguration);
    if (next.IsComplete() == true)
    {
        return setLightTransport(next, nullptr);
    }
    // The other mode has no configuration yet: ask for it with this choice already made.
    editLightTransportOnCanvas(mode, mSelectedConfiguration);
    return false;
}

void RendererWorkspace::populateLightTransport(QFormLayout& outFields, QWidget& inoutParent)
{
    QString reason;
    QJsonObject graph;
    if (canEditLightTransport(reason) == false || mDocument.GetGraph(mDocument.GetRootGraph(), graph) == false)
    {
        return;
    }
    RenderGraphLightTransportEditor* editor = new RenderGraphLightTransportEditor(ListRenderGraphConfigurations(graph),
                                                                                  ReadRenderGraphLightTransport(graph),
                                                                                  &inoutParent);
    connect(editor,
            &RenderGraphLightTransportEditor::LightTransportEdited,
            this,
            [this, editor](const RenderGraphLightTransport& transport) {
                static_cast<void>(setLightTransport(transport, editor));
            });
    DisclosureButton& section = AddGraphDisclosureSection(outFields,
                                                          inoutParent,
                                                          QStringLiteral("Render modes"),
                                                          QStringLiteral("renderGraphToggleRenderModes"),
                                                          *editor,
                                                          mIsRenderModesSectionExpanded);
    section.setToolTip(QStringLiteral("Choose the configurations the World viewport's Render mode menu builds "
                                      "for RGB and Wave."));
    connect(&section, &QToolButton::toggled, this, [this](bool isExpanded) {
        mIsRenderModesSectionExpanded = isExpanded;
    });
    QFormLayout* modesFormOrNull = qobject_cast<QFormLayout*>(editor->layout());
    LUDUS_REQUIRE(modesFormOrNull != nullptr);
    AddGraphPropertiesGrid(*modesFormOrNull, inoutParent);
}

void RendererWorkspace::addLightTransportActions(QMenu& inoutMenu)
{
    QString reason;
    const bool canEdit = canEditLightTransport(reason);
    QJsonObject graph;
    static_cast<void>(mDocument.GetGraph(mDocument.GetRootGraph(), graph));
    const RenderGraphLightTransport current = ReadRenderGraphLightTransport(graph);
    inoutMenu.addSeparator();
    const auto addUse = [&](RenderGraphLightTransportMode mode) {
        const bool isRgb = mode == RenderGraphLightTransportMode::Rgb;
        QAction* action =
            inoutMenu.addAction(isRgb == true ? QStringLiteral("Use as RGB Mode") : QStringLiteral("Use as Wave Mode"));
        action->setObjectName(isRgb == true ? QStringLiteral("renderGraphUseAsRgbMode")
                                            : QStringLiteral("renderGraphUseAsWaveMode"));
        action->setCheckable(true);
        action->setChecked(canEdit == true && (isRgb == true ? current.Rgb : current.Wave) == mSelectedConfiguration);
        action->setEnabled(canEdit);
        action->setToolTip(canEdit == true ? QStringLiteral("Build this configuration when the World viewport's "
                                                            "Render mode is %1.")
                                                 .arg(isRgb == true ? QStringLiteral("RGB") : QStringLiteral("Wave"))
                                           : reason);
        connect(action, &QAction::triggered, this, [this, mode]() {
            static_cast<void>(UseSelectedConfigurationAs(mode));
        });
    };
    addUse(RenderGraphLightTransportMode::Rgb);
    addUse(RenderGraphLightTransportMode::Wave);
    QAction* edit = inoutMenu.addAction(QStringLiteral("Render Modes..."));
    edit->setObjectName(QStringLiteral("renderGraphEditRenderModes"));
    edit->setEnabled(canEdit);
    edit->setToolTip(canEdit == true ? QStringLiteral("Choose the RGB and Wave configurations together.") : reason);
    connect(edit, &QAction::triggered, this, [this]() { editLightTransportOnCanvas(); });
    QAction* clear = inoutMenu.addAction(QStringLiteral("Clear Render Modes"));
    clear->setObjectName(QStringLiteral("renderGraphClearRenderModes"));
    clear->setEnabled(canEdit == true && current.IsEmpty() == false);
    connect(clear, &QAction::triggered, this, [this]() { static_cast<void>(SetLightTransport({})); });
}

void RendererWorkspace::editLightTransportOnCanvas(RenderGraphLightTransportMode mode, const QString& configuration)
{
    QString reason;
    QJsonObject graph;
    if (canEditLightTransport(reason) == false || mDocument.GetGraph(mDocument.GetRootGraph(), graph) == false)
    {
        mStatus->setText(reason);
        return;
    }
    QDialog dialog(this);
    dialog.setObjectName(QStringLiteral("renderGraphRenderModesDialog"));
    dialog.setWindowTitle(QStringLiteral("Render Modes"));
    QFormLayout* fields = new QFormLayout(&dialog);
    QLabel* help = new QLabel(QStringLiteral("The World viewport's Render mode menu renders the current World with "
                                             "the configuration chosen for RGB or Wave."),
                              &dialog);
    help->setWordWrap(true);
    fields->addRow(help);
    RenderGraphLightTransportEditor* editor = new RenderGraphLightTransportEditor(ListRenderGraphConfigurations(graph),
                                                                                  ReadRenderGraphLightTransport(graph),
                                                                                  &dialog);
    connect(editor,
            &RenderGraphLightTransportEditor::LightTransportEdited,
            this,
            [this, editor](const RenderGraphLightTransport& transport) {
                static_cast<void>(setLightTransport(transport, editor));
            });
    fields->setFormAlignment(Qt::AlignLeft | Qt::AlignTop);
    fields->addRow(editor);
    QFormLayout* dialogEditorFormOrNull = qobject_cast<QFormLayout*>(editor->layout());
    LUDUS_REQUIRE(dialogEditorFormOrNull != nullptr);
    AddGraphPropertiesGrid(*dialogEditorFormOrNull, dialog);
    QDialogButtonBox* buttons = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
    fields->addRow(buttons);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (configuration.isEmpty() == false)
    {
        editor->Choose(mode, configuration);
    }
    static_cast<void>(dialog.exec());
}
} // namespace ludus::editor
