#pragma once

#include "internal/render_graph_template_registry.h"

#include <QDialog>
#include <QHash>
#include <QString>
#include <QVector>

QT_BEGIN_NAMESPACE
class QComboBox;
class QLabel;
class QLineEdit;
QT_END_NAMESPACE

namespace ludus::editor
{
/// Choose a graph starter. Preview limitations are advisory and never prevent creation.
class NewRenderGraphDialog final : public QDialog
{
public:
    explicit NewRenderGraphDialog(const QString& projectRoot, QWidget* parentOrNull = nullptr);
    /// Preselect a complete graph from Quick Add, keeping the default for unknown identities.
    void SelectTemplate(const QString& identity);
    /// Refresh the selected starter when preview capabilities become known or change.
    void SetUnavailableRequirements(const QHash<QString, QString>& messages);
    [[nodiscard]] QString GetGraphName() const;
    [[nodiscard]] QString GetTemplateIdentity() const;

private:
    void describeTemplate();

    const QVector<RenderGraphTemplate> mTemplates;
    QHash<QString, QString> mUnavailableRequirements;
    QLineEdit* mName;
    QComboBox* mTemplate;
    QLabel* mDescription;
    QLabel* mRequirements;
    QLabel* mWarning;
};
} // namespace ludus::editor
