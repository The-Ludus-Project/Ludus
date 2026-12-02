#include "internal/project_save_conflict_dialog.h"

#include "internal/project_store.h"

#include <QAccessible>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFontDatabase>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QLabel>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QStringList>
#include <QTimer>
#include <QVBoxLayout>

namespace ludus::editor
{
namespace
{
QString FormatValue(const QJsonValue& value)
{
    if (value.isUndefined() == true)
    {
        return QStringLiteral("(absent)");
    }
    // Qt 6.4 serializes scalar values through a document container. Keep JSON
    // escaping so an empty value or embedded newline is visible in the comparison.
    const QByteArray array = QJsonDocument(QJsonArray{value}).toJson(QJsonDocument::Compact);
    return QString::fromUtf8(array.mid(1, array.size() - 2));
}

void AppendChangedFields(QListWidget& inoutFields,
                         const QString& prefix,
                         const QJsonObject& baseline,
                         const QJsonObject& disk,
                         const QJsonObject& draft,
                         bool isDiskValid)
{
    QStringList keys = baseline.keys() + disk.keys() + draft.keys();
    keys.removeDuplicates();
    keys.sort();
    for (const QString& key : keys)
    {
        const QJsonValue savedValue = baseline.value(key);
        const QJsonValue diskValue = disk.value(key);
        const QJsonValue draftValue = draft.value(key);
        const bool hasDiskChange = isDiskValid == true && diskValue != savedValue;
        const bool hasDraftChange = draftValue != savedValue;
        if (hasDiskChange == false && hasDraftChange == false)
        {
            continue;
        }
        const QString field = prefix + key;
        if (savedValue.isObject() == true || diskValue.isObject() == true || draftValue.isObject() == true)
        {
            AppendChangedFields(inoutFields,
                                field + QLatin1Char('.'),
                                savedValue.toObject(),
                                diskValue.toObject(),
                                draftValue.toObject(),
                                isDiskValid);
            continue;
        }

        QString heading = field;
        if (hasDiskChange == true && hasDraftChange == true)
        {
            heading += QStringLiteral(" (changed on disk and in draft)");
        }
        else
        {
            heading +=
                hasDiskChange == true ? QStringLiteral(" (changed on disk)") : QStringLiteral(" (changed in draft)");
        }
        QListWidgetItem* item = new QListWidgetItem(heading, &inoutFields);
        const QString details = QStringLiteral("%1 — Saved baseline  %2\n%1 — On disk  %3\n%1 — Pending draft  %4")
                                    .arg(field,
                                         FormatValue(savedValue),
                                         isDiskValid == true ? FormatValue(diskValue) : QStringLiteral("(unavailable)"),
                                         FormatValue(draftValue));
        item->setData(Qt::UserRole, details);
    }
}

QJsonObject GetDescriptorFields(const ProjectDescriptor& descriptor)
{
    return QJsonDocument::fromJson(SerializeDescriptor(descriptor)).object();
}
} // namespace

bool ConfirmProjectConflictReload(QWidget& inoutParent,
                                  const QString& descriptorPath,
                                  const ProjectDescriptor& baseline,
                                  const LoadOutcome& disk,
                                  const ProjectDescriptor& draft)
{
    QDialog dialog(&inoutParent);
    dialog.setObjectName(QStringLiteral("projectSaveConflict"));
    dialog.setWindowTitle(QStringLiteral("Project Settings save conflict"));
    constexpr int DIALOG_WIDTH = 620;
    constexpr int DIALOG_HEIGHT = 420;
    dialog.resize(DIALOG_WIDTH, DIALOG_HEIGHT);
    QVBoxLayout* layout = new QVBoxLayout(&dialog);
    QString explanation = QStringLiteral(
        "The project descriptor on disk no longer matches the saved baseline. "
        "Cancel keeps your draft and undo history. Reload validates the latest disk values before replacing your "
        "draft and clearing its undo history.");
    if (disk.Ok() == false)
    {
        explanation += QStringLiteral("\n\nDisk values are unavailable. %1\n"
                                      "Repair or restore the descriptor before reloading.")
                           .arg(disk.Parse.Message);
    }
    QLabel* summary = new QLabel(explanation, &dialog);
    summary->setTextFormat(Qt::PlainText);
    summary->setWordWrap(true);
    summary->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    layout->addWidget(summary);

    QListWidget* fields = new QListWidget(&dialog);
    fields->setAccessibleName(QStringLiteral("Changed descriptor fields"));
    fields->setObjectName(QStringLiteral("projectSaveChangedFields"));
    AppendChangedFields(*fields,
                        QString(),
                        GetDescriptorFields(baseline),
                        disk.Ok() == true ? GetDescriptorFields(disk.Parse.Descriptor) : QJsonObject(),
                        GetDescriptorFields(draft),
                        disk.Ok());
    layout->addWidget(fields);
    QPlainTextEdit* comparison = new QPlainTextEdit(&dialog);
    comparison->setObjectName(QStringLiteral("projectSaveConflictFields"));
    comparison->setAccessibleName(QStringLiteral("Selected field revision values"));
    comparison->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    comparison->setReadOnly(true);
    comparison->setTabChangesFocus(true);
    layout->addWidget(comparison);
    bool isInspectionStale = false;
    QObject::connect(fields, &QListWidget::currentItemChanged, &dialog, [&](const QListWidgetItem* selectedOrNull) {
        if (isInspectionStale == false && selectedOrNull != nullptr)
        {
            comparison->setPlainText(selectedOrNull->data(Qt::UserRole).toString());
        }
    });
    comparison->setPlainText(QStringLiteral("No descriptor field values changed."));
    fields->setCurrentRow(0);

    // Check only while this decision is open. A bounded read also sees atomic
    // replacements on hosts without filesystem notifications.
    const QString path = descriptorPath;
    QTimer revisionTimer;
    const auto checkRevision = [&]() {
        if (isInspectionStale == true)
        {
            return;
        }
        const LoadOutcome current = ProjectStore().Load(path);
        if (current.Digest == disk.Digest && current.Parse.Code == disk.Parse.Code &&
            current.Parse.Message == disk.Parse.Message)
        {
            return;
        }
        isInspectionStale = true;
        revisionTimer.stop();
        const QString message =
            QStringLiteral("The descriptor changed again. These comparison values have expired. "
                           "Cancel and Save again to inspect the new revision, or Reload to validate it now.");
        comparison->setPlainText(message);
        summary->setText(message);
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
        QAccessibleAnnouncementEvent announcement(summary, message);
        QAccessible::updateAccessibility(&announcement);
#endif
    };
    constexpr int REVISION_CHECK_MILLISECONDS = 1000;
    QObject::connect(&revisionTimer, &QTimer::timeout, &dialog, checkRevision);
    revisionTimer.start(REVISION_CHECK_MILLISECONDS);
    checkRevision();

    QDialogButtonBox* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, &dialog);
    QPushButton* reload = buttons->addButton(QStringLiteral("Reload from Disk"), QDialogButtonBox::AcceptRole);
    reload->setObjectName(QStringLiteral("projectSaveConflictReload"));
    QPushButton* cancel = buttons->button(QDialogButtonBox::Cancel);
    cancel->setText(QStringLiteral("Cancel (Keep Draft)"));
    layout->addWidget(buttons);
    cancel->setDefault(true);
    if (fields->count() > 0)
    {
        fields->setFocus();
    }
    else
    {
        cancel->setFocus();
    }
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    return dialog.exec() == QDialog::Accepted;
}
} // namespace ludus::editor
