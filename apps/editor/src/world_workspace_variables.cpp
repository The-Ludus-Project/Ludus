// Render variables created from World fields (RV3). The Rendering workspace owns the variables.
#include "internal/render_logic_sources.h"
#include "internal/renderer_workspace.h"
#include "internal/world_workspace.h"

#include <QAction>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>

namespace ludus::editor
{
void WorldWorkspace::addRenderVariableMenu(QWidget& inoutField, const QString& component, const QString& property)
{
    inoutField.setContextMenuPolicy(Qt::CustomContextMenu);
    QWidget* field = &inoutField;
    connect(field,
            &QWidget::customContextMenuRequested,
            this,
            [this, field, component, property](const QPoint& position) {
                QLineEdit* textOrNull = qobject_cast<QLineEdit*>(field);
                QMenu* menu = textOrNull != nullptr ? textOrNull->createStandardContextMenu() : new QMenu(field);
                menu->setObjectName(QStringLiteral("worldFieldMenu"));
                menu->setAttribute(Qt::WA_DeleteOnClose);
                menu->setToolTipsVisible(true);
                menu->addSeparator();
                QAction* create = menu->addAction(QStringLiteral("Create Render Variable..."));
                create->setObjectName(QStringLiteral("worldCreateRenderVariable"));
                create->setEnabled(mCanCreateRenderVariables);
                create->setToolTip(QStringLiteral("Let the project's render graph follow this value."));
                connect(create, &QAction::triggered, this, [this, component, property]() {
                    requestRenderVariable(component, property);
                });
                menu->popup(field->mapToGlobal(position));
            });
}

void WorldWorkspace::requestRenderVariable(const QString& component, const QString& property)
{
    const QVector<QJsonObject> entities = GetRenderLogicEntities(Document_.Draft());
    for (const QJsonObject& entity : entities)
    {
        if (entity.value(QStringLiteral("id")).toString() == Selected_ || GetRenderLogicEntityKey(entity) == Selected_)
        {
            Q_EMIT RenderVariableRequested(GetRenderLogicEntityKey(entity), component, property);
            return;
        }
    }
}

void WorldWorkspace::connectRenderVariables(RendererWorkspace& inoutWorkspace)
{
    RendererWorkspace* workspace = &inoutWorkspace;
    mCanCreateRenderVariables = true;
    const auto follow = [this, workspace]() {
        if (Pending_ == false)
        {
            mDrawnDraft = QJsonObject();
        }
        workspace->SetScriptWorld(Document_.Loaded() == false     ? QJsonObject()
                                  : mDrawnDraft.isEmpty() == true ? Document_.Draft()
                                                                  : mDrawnDraft);
    };
    connect(this, &WorldWorkspace::DocumentChanged, workspace, follow);
    connect(this, &WorldWorkspace::DrawnDraftChanged, workspace, follow);
    connect(this, &WorldWorkspace::RenderTargetChanged, workspace, follow);
    connect(this,
            &WorldWorkspace::RenderVariableRequested,
            workspace,
            [this, workspace](const QString& entity, const QString& component, const QString& field) {
                const QString problem = workspace->CreateVariableFromField(*this, entity, component, field);
                if (problem.isEmpty() == false)
                {
                    QMessageBox box(QMessageBox::Information,
                                    QStringLiteral("Create Render Variable"),
                                    problem,
                                    QMessageBox::Ok,
                                    this);
                    box.setObjectName(QStringLiteral("worldRenderVariableProblem"));
                    static_cast<void>(box.exec());
                }
            });
    follow();
}
} // namespace ludus::editor
