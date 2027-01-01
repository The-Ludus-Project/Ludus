#include "internal/new_render_graph_dialog.h"

#include <ludus/foundation/base/types.h>

#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QFont>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMargins>
#include <QPushButton>
#include <QStringList>
#include <QVBoxLayout>

namespace ludus::editor
{
NewRenderGraphDialog::NewRenderGraphDialog(const QString& projectRoot, QWidget* parentOrNull)
    : QDialog(parentOrNull),
      mTemplates(RenderGraphTemplateRegistry::GetBuiltIn().GetTemplates(RenderGraphTemplateKind::Graph)),
      mName(new QLineEdit(QStringLiteral("Main"), this)), mTemplate(new QComboBox(this)),
      mDescription(new QLabel(this)), mRequirements(new QLabel(this)), mWarning(new QLabel(this))
{
    setObjectName(QStringLiteral("newRenderGraphDialog"));
    setWindowTitle(QStringLiteral("New Render Graph"));
    QVBoxLayout* content = new QVBoxLayout(this);
    QLabel* destination = new QLabel(QStringLiteral("Creates editable graph and shader sources in:\n%1/<name>/")
                                         .arg(QDir(projectRoot).filePath(QStringLiteral("graphs"))),
                                     this);
    destination->setObjectName(QStringLiteral("newRenderGraphDestination"));
    destination->setTextFormat(Qt::PlainText);
    content->addWidget(destination);
    QFormLayout* fields = new QFormLayout;
    content->addLayout(fields);
    mName->setObjectName(QStringLiteral("newRenderGraphName"));
    fields->addRow(QStringLiteral("Name"), mName);
    mTemplate->setObjectName(QStringLiteral("newRenderGraphTemplate"));
    for (const RenderGraphTemplate& entry : mTemplates)
    {
        mTemplate->addItem(entry.Label, entry.Identity);
        mTemplate->setItemData(mTemplate->count() - 1, entry.Description, Qt::ToolTipRole);
    }
    fields->addRow(QStringLiteral("Template"), mTemplate);
    mDescription->setObjectName(QStringLiteral("newRenderGraphDescription"));
    mRequirements->setObjectName(QStringLiteral("newRenderGraphRequirements"));
    mWarning->setObjectName(QStringLiteral("newRenderGraphWarning"));
    QFont emphasis = mRequirements->font();
    emphasis.setBold(true);
    mRequirements->setFont(emphasis);
    for (QLabel* label : {mDescription, mRequirements, mWarning})
    {
        label->setTextFormat(Qt::PlainText);
        label->setWordWrap(true);
        content->addWidget(label);
    }
    QDialogButtonBox* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    buttons->button(QDialogButtonBox::Ok)->setText(QStringLiteral("Create"));
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    content->addWidget(buttons);
    connect(mTemplate, &QComboBox::currentIndexChanged, this, &NewRenderGraphDialog::describeTemplate);
    describeTemplate();
}

void NewRenderGraphDialog::SelectTemplate(const QString& identity)
{
    const foundation::int32 index = mTemplate->findData(identity);
    if (index >= 0)
    {
        mTemplate->setCurrentIndex(index);
    }
}

void NewRenderGraphDialog::SetUnavailableRequirements(const QHash<QString, QString>& messages)
{
    mUnavailableRequirements = messages;
    describeTemplate();
}

QString NewRenderGraphDialog::GetGraphName() const
{
    return mName->text().trimmed();
}

QString NewRenderGraphDialog::GetTemplateIdentity() const
{
    return mTemplate->currentData().toString();
}

void NewRenderGraphDialog::describeTemplate()
{
    QStringList requirements;
    QString warning;
    if (mTemplate->currentIndex() >= 0)
    {
        const RenderGraphTemplate& entry = mTemplates.at(mTemplate->currentIndex());
        for (const QString& requirement : entry.Requirements)
        {
            requirements.append(GetRenderGraphTemplateRequirementLabel(requirement));
        }
        warning = GetTemplateRequirementWarning(entry, mUnavailableRequirements);
    }
    mDescription->setText(mTemplate->currentData(Qt::ToolTipRole).toString());
    mRequirements->setText(requirements.isEmpty() == true
                               ? QString{}
                               : QStringLiteral("Needs %1").arg(requirements.join(QStringLiteral(" · "))));
    mRequirements->setVisible(requirements.isEmpty() == false);
    mWarning->setText(warning);
    mWarning->setVisible(warning.isEmpty() == false);
    // Qt's minimum size hint alone allows wrapped labels to shrink to one line.
    const QMargins margins = layout()->contentsMargins();
    const foundation::int32 contentWidth = minimumSizeHint().width() - margins.left() - margins.right();
    for (QLabel* label : {mDescription, mRequirements, mWarning})
    {
        // A previous, longer template must not set the lower bound for this measurement.
        label->setMinimumHeight(0);
        label->setMinimumHeight(label->heightForWidth(contentWidth));
    }
    adjustSize();
}
} // namespace ludus::editor
