#include "design_tokens.h"
#include "internal/world_document.h"
#include "internal/world_project_tags.h"
#include "internal/world_tag_changes.h"
#include "internal/world_workspace.h"

#include <ludus/foundation/base/core.h>

#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QHBoxLayout>
#include <QHash>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLayout>
#include <QLineEdit>
#include <QMessageBox>
#include <QPointer>
#include <QPushButton>
#include <QTreeWidget>
#include <QVBoxLayout>

// Thanks to Pencil & Paper, "Technical Knowledge and Concepts for Designers", "Create, read, update, delete (CRUD)",
// 7 December 2022: this list offers all four operations on project tags where creation alone existed.
// https://www.pencilandpaper.io/articles/technical-concepts-for-ux-designers

namespace ludus::editor
{
namespace
{
constexpr foundation::int32 TAG_COLUMN = 0;
constexpr foundation::int32 WORLD_COLUMN = 1;
constexpr foundation::int32 ENTITY_COLUMN = 2;
/// Lines of Worlds or source places a message lists before it counts the rest.
constexpr qsizetype MAX_LISTED_LINES = 8;

[[nodiscard]] QString Pluralize(foundation::int32 count, const QString& one, const QString& many)
{
    return QStringLiteral("%1 %2").arg(count).arg(count == 1 ? one : many);
}

[[nodiscard]] QString CountEntities(foundation::int32 count)
{
    return Pluralize(count, QStringLiteral("entity"), QStringLiteral("entities"));
}

[[nodiscard]] QString ListLines(const QStringList& lines)
{
    QStringList listed = lines.first(qMin(lines.size(), MAX_LISTED_LINES));
    if (lines.size() > listed.size())
    {
        listed.append(QStringLiteral("and %1 more").arg(lines.size() - listed.size()));
    }
    return listed.join(QLatin1Char('\n'));
}

/// The Worlds a change rewrites, one per line with its entity count.
[[nodiscard]] QString ListWorlds(const WorldTagChange& change)
{
    QStringList lines;
    for (const WorldTagFile& file : change.Files)
    {
        if (file.EntityCount > 0)
        {
            lines.append(QStringLiteral("%1 (%2)").arg(file.Path, CountEntities(file.EntityCount)));
        }
    }
    return ListLines(lines);
}

/// Sources that name the changed tag, for the author to update; empty when there are none.
[[nodiscard]] QString DescribeReferences(const QString& root, const WorldTagChange& change)
{
    const QString& tag = change.Tag;
    QStringList changedFiles;
    for (const WorldTagFile& file : change.Files)
    {
        changedFiles.append(file.Path);
    }
    const WorldTagReferences references = FindWorldTagReferences(root, tag, changedFiles);
    QString text;
    if (references.Places.isEmpty() == false)
    {
        text = QStringLiteral("These files also name “%1” and are not changed. Update them yourself:\n%2")
                   .arg(tag, ListLines(references.Places));
    }
    if (references.IsComplete == false)
    {
        text += QStringLiteral("%1Some project files were not searched, so check for other uses.")
                    .arg(text.isEmpty() == true ? QString() : QStringLiteral("\n"));
    }
    return text;
}

[[nodiscard]] QString JoinParagraphs(const QStringList& paragraphs)
{
    QStringList filled = paragraphs;
    filled.removeAll(QString());
    return filled.join(QStringLiteral("\n\n"));
}

[[nodiscard]] QLabel* MakeMessage(const QString& text, const QString& name, QWidget* parent)
{
    QLabel* message = new QLabel(text, parent);
    message->setObjectName(name);
    message->setTextFormat(Qt::PlainText);
    message->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    message->setWordWrap(true);
    return message;
}

/// Grow `inoutDialog` until its wrapped text is shown in full; a window's minimum size does not follow wrapping.
void FitWrappedText(QDialog& inoutDialog, foundation::int32 width)
{
    inoutDialog.layout()->activate();
    inoutDialog.resize(width, qMax(inoutDialog.height(), inoutDialog.layout()->totalHeightForWidth(width)));
}

class ProjectTagsDialog final : public QDialog
{
public:
    ProjectTagsDialog(WorldWorkspace& inoutWorkspace, const QString& root, QWidget* parent)
        : QDialog(parent), mWorkspace(inoutWorkspace), mRoot(root)
    {
        setObjectName(QStringLiteral("projectTags"));
        setWindowTitle(QStringLiteral("Project Tags"));
        setAttribute(Qt::WA_DeleteOnClose);
        setWindowModality(Qt::WindowModal);
        QVBoxLayout* layout = new QVBoxLayout(this);
        layout->setSpacing(design::SPACING_SMALL);
        mTags = new QTreeWidget(this);
        mTags->setObjectName(QStringLiteral("projectTagList"));
        mTags->setAccessibleName(QStringLiteral("Project tags"));
        mTags->setRootIsDecorated(false);
        mTags->setAlternatingRowColors(true);
        mTags->setHeaderLabels({QStringLiteral("Tag"), QStringLiteral("Saved Worlds"), QStringLiteral("Entities")});
        mTags->header()->setStretchLastSection(false);
        mTags->header()->setSectionResizeMode(TAG_COLUMN, QHeaderView::Stretch);
        mTags->header()->setSectionResizeMode(WORLD_COLUMN, QHeaderView::ResizeToContents);
        mTags->header()->setSectionResizeMode(ENTITY_COLUMN, QHeaderView::ResizeToContents);
        layout->addWidget(mTags, 1);
        mMessage = MakeMessage(QString(), QStringLiteral("projectTagMessage"), this);
        layout->addWidget(mMessage);
        QHBoxLayout* actions = new QHBoxLayout;
        QPushButton* create = addAction(*actions, QStringLiteral("New Tag…"), QStringLiteral("projectTagNew"));
        mRename = addAction(*actions, QStringLiteral("Rename…"), QStringLiteral("projectTagRename"));
        mDelete = addAction(*actions, QStringLiteral("Delete…"), QStringLiteral("projectTagDelete"));
        mRestore = addAction(*actions, QStringLiteral("Restore Previous Tags…"), QStringLiteral("projectTagRestore"));
        actions->addStretch();
        layout->addLayout(actions);
        QDialogButtonBox* buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
        layout->addWidget(buttons);
        connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
        connect(create, &QPushButton::clicked, this, [this]() { mWorkspace.ShowNewProjectTag(this); });
        connect(mRename, &QPushButton::clicked, this, [this]() { showRename(); });
        connect(mDelete, &QPushButton::clicked, this, [this]() { showDelete(); });
        connect(mRestore, &QPushButton::clicked, this, [this]() { showRestore(); });
        connect(mTags, &QTreeWidget::itemSelectionChanged, this, [this]() { updateActions(); });
        // Creating a tag reports through the workspace, as does every other change to the definitions.
        connect(&mWorkspace, &WorldWorkspace::DocumentChanged, this, [this]() {
            if (readTags() != mListedTags)
            {
                refresh();
            }
        });
        constexpr int WIDTH = 560;
        constexpr int HEIGHT = 380;
        resize(WIDTH, HEIGHT);
        refresh();
    }

private:
    [[nodiscard]] QPushButton* addAction(QHBoxLayout& inoutLayout, const QString& label, const QString& name)
    {
        QPushButton* button = new QPushButton(label, this);
        button->setObjectName(name);
        button->setAutoDefault(false);
        inoutLayout.addWidget(button);
        return button;
    }

    [[nodiscard]] QByteArray readTags()
    {
        QByteArray bytes;
        mReadProblem.clear();
        if (ReadProjectTags(mRoot, bytes, mReadProblem) == false)
        {
            return {};
        }
        return bytes;
    }

    [[nodiscard]] QString getSelectedTag() const
    {
        const QList<QTreeWidgetItem*> selected = mTags->selectedItems();
        return selected.isEmpty() == true ? QString() : selected.first()->text(TAG_COLUMN);
    }

    void refresh(const QString& selectedTag = {})
    {
        const QString previous = selectedTag.isEmpty() == true ? getSelectedTag() : selectedTag;
        mListedTags = readTags();
        QStringList tags;
        for (const QJsonValue tag :
             QJsonDocument::fromJson(mListedTags).object().value(QStringLiteral("tags")).toArray())
        {
            tags.append(tag.toString());
        }
        const WorldTagScan scan = ScanWorldTags(mRoot, tags);
        mTags->clear();
        for (const QString& tag : tags)
        {
            foundation::int32 entityCount = 0;
            QStringList worlds;
            for (const WorldTagMembership& membership : scan.Worlds)
            {
                const foundation::int32 count = membership.EntityCounts.value(tag);
                if (count > 0)
                {
                    entityCount += count;
                    worlds.append(QStringLiteral("%1 (%2)").arg(membership.World, CountEntities(count)));
                }
            }
            QTreeWidgetItem* row =
                new QTreeWidgetItem(mTags, {tag, QString::number(worlds.size()), QString::number(entityCount)});
            row->setTextAlignment(WORLD_COLUMN, Qt::AlignRight | Qt::AlignVCenter);
            row->setTextAlignment(ENTITY_COLUMN, Qt::AlignRight | Qt::AlignVCenter);
            row->setToolTip(TAG_COLUMN,
                            worlds.isEmpty() == true ? QStringLiteral("No saved World uses this tag.")
                                                     : ListLines(worlds));
            if (tag == previous)
            {
                mTags->setCurrentItem(row);
            }
        }
        if (mReadProblem.isEmpty() == false)
        {
            mMessage->setText(mReadProblem);
        }
        else if (scan.Problem.isEmpty() == false)
        {
            mMessage->setText(scan.Problem);
        }
        else
        {
            mMessage->setText(tags.isEmpty() == true
                                  ? QStringLiteral("This project has no tags yet. Choose New Tag to add one.")
                                  : QStringLiteral("Counts come from saved Worlds. Renaming or deleting a tag updates "
                                                   "every World that uses it."));
        }
        updateActions();
    }

    void updateActions()
    {
        const bool hasSelection = mTags->selectedItems().isEmpty() == false;
        mRename->setEnabled(hasSelection);
        mDelete->setEnabled(hasSelection);
        WorldTagChange previous;
        const bool canRestore = ReadPreviousWorldTags(mRoot, previous);
        mRestore->setEnabled(canRestore);
        mRestore->setToolTip(canRestore == true
                                 ? QStringLiteral("Reverse the last rename or deletion, of “%1”.").arg(previous.Tag)
                                 : QStringLiteral("No tag has been renamed or deleted."));
    }

    void showRename()
    {
        const QString tag = getSelectedTag();
        WorldTagChange preview;
        QString error;
        // Report a blocked World before the author types a new ID.
        if (mWorkspace.PlanProjectTagChange(tag, {}, preview, error) == false)
        {
            mMessage->setText(error);
            return;
        }
        QDialog* dialog = new QDialog(this);
        dialog->setObjectName(QStringLiteral("projectTagRenameDialog"));
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        dialog->setWindowModality(Qt::WindowModal);
        dialog->setWindowTitle(QStringLiteral("Rename Tag"));
        QVBoxLayout* layout = new QVBoxLayout(dialog);
        QLabel* label = new QLabel(QStringLiteral("New ID for “%1”").arg(tag), dialog);
        label->setTextFormat(Qt::PlainText);
        layout->addWidget(label);
        QLineEdit* name = new QLineEdit(tag, dialog);
        name->setObjectName(QStringLiteral("projectTagNewId"));
        name->selectAll();
        label->setBuddy(name);
        layout->addWidget(name);
        QLabel* problem = MakeMessage(QString(), QStringLiteral("projectTagRenameProblem"), dialog);
        problem->hide();
        layout->addWidget(problem);
        const QString effect =
            preview.CountEntities() == 0
                ? QStringLiteral("No saved World uses this tag. Only authoring/world.tags.json changes.")
                : QStringLiteral("Updates the tag on %1 in:\n%2")
                      .arg(CountEntities(preview.CountEntities()), ListWorlds(preview));
        layout->addWidget(MakeMessage(JoinParagraphs({effect, DescribeReferences(mRoot, preview)}),
                                      QStringLiteral("projectTagRenameEffect"),
                                      dialog));
        QDialogButtonBox* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, dialog);
        QPushButton* rename = buttons->addButton(QStringLiteral("Rename"), QDialogButtonBox::AcceptRole);
        rename->setObjectName(QStringLiteral("projectTagRenameConfirm"));
        rename->setDefault(true);
        layout->addWidget(buttons);
        connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
        constexpr int WIDTH = 460;
        connect(buttons, &QDialogButtonBox::accepted, dialog, [this, dialog, name, problem, tag]() {
            const QString replacement = name->text().trimmed();
            WorldTagChange change;
            QString failure;
            if (replacement.isEmpty() == true)
            {
                failure = QStringLiteral("Enter the new tag ID.");
            }
            else if (mWorkspace.PlanProjectTagChange(tag, replacement, change, failure) == true &&
                     mWorkspace.ApplyProjectTagChange(change, failure) == true)
            {
                dialog->accept();
                finish(change);
                return;
            }
            problem->setText(failure);
            problem->show();
            FitWrappedText(*dialog, dialog->width());
            name->setFocus();
        });
        dialog->resize(WIDTH, 0);
        FitWrappedText(*dialog, WIDTH);
        dialog->open();
    }

    void showDelete()
    {
        const QString tag = getSelectedTag();
        WorldTagChange change;
        QString error;
        if (mWorkspace.PlanProjectTagChange(tag, {}, change, error) == false)
        {
            mMessage->setText(error);
            return;
        }
        const foundation::int32 entityCount = change.CountEntities();
        const QString effect =
            entityCount == 0 ? QStringLiteral("No saved World uses it.")
                             : QStringLiteral("It is removed from these saved Worlds:\n%1").arg(ListWorlds(change));
        QMessageBox& confirmation =
            makeConfirmation(QStringLiteral("Delete Tag"),
                             QStringLiteral("Delete the tag “%1” from this project?").arg(tag),
                             JoinParagraphs({effect,
                                             DescribeReferences(mRoot, change),
                                             QStringLiteral("Restore Previous Tags can reverse this.")}));
        QPushButton* accept = confirmation.addButton(
            entityCount == 0 ? QStringLiteral("Delete")
                             : QStringLiteral("Delete and remove from %1").arg(CountEntities(entityCount)),
            QMessageBox::DestructiveRole);
        accept->setObjectName(QStringLiteral("projectTagDeleteConfirm"));
        connect(accept, &QPushButton::clicked, this, [this, change]() {
            QString failure;
            if (mWorkspace.ApplyProjectTagChange(change, failure) == false)
            {
                refresh();
                mMessage->setText(failure);
                return;
            }
            finish(change);
        });
        confirmation.open();
    }

    void showRestore()
    {
        WorldTagChange change;
        if (ReadPreviousWorldTags(mRoot, change) == false)
        {
            refresh();
            return;
        }
        const QString effect = change.Replacement.isEmpty() == true
                                   ? QStringLiteral("“%1” was deleted. It is defined again").arg(change.Tag)
                                   : QStringLiteral("“%1” was renamed to “%2”. It gets its earlier ID back")
                                         .arg(change.Tag, change.Replacement);
        QMessageBox& confirmation = makeConfirmation(
            QStringLiteral("Restore Previous Tags"),
            QStringLiteral("Reverse the last tag change?"),
            change.CountEntities() == 0
                ? effect + QLatin1Char('.')
                : QStringLiteral("%1 and returns to these saved Worlds:\n%2").arg(effect, ListWorlds(change)));
        QPushButton* accept = confirmation.addButton(QStringLiteral("Restore Previous Tags"), QMessageBox::AcceptRole);
        accept->setObjectName(QStringLiteral("projectTagRestoreConfirm"));
        connect(accept, &QPushButton::clicked, this, [this, tag = change.Tag]() {
            QString failure;
            const bool isRestored = mWorkspace.RestorePreviousProjectTags(failure);
            refresh(tag);
            mMessage->setText(isRestored == true ? QStringLiteral("Restored “%1” and the Worlds that used it.").arg(tag)
                                                 : failure);
        });
        confirmation.open();
    }

    /// A question whose default is Cancel. It deletes itself when it closes.
    [[nodiscard]] QMessageBox&
    makeConfirmation(const QString& title, const QString& question, const QString& explanation)
    {
        QMessageBox* confirmation = new QMessageBox(QMessageBox::Question, title, question, QMessageBox::Cancel, this);
        confirmation->setObjectName(QStringLiteral("projectTagConfirmation"));
        confirmation->setAttribute(Qt::WA_DeleteOnClose);
        confirmation->setTextFormat(Qt::PlainText);
        confirmation->setInformativeText(explanation);
        confirmation->setDefaultButton(QMessageBox::Cancel);
        return *confirmation;
    }

    void finish(const WorldTagChange& change)
    {
        refresh(change.Replacement);
        const QString result = change.Replacement.isEmpty() == true
                                   ? QStringLiteral("Deleted “%1”.").arg(change.Tag)
                                   : QStringLiteral("Renamed “%1” to “%2”.").arg(change.Tag, change.Replacement);
        mMessage->setText(JoinParagraphs({result, DescribeReferences(mRoot, change)}));
    }

    WorldWorkspace& mWorkspace;
    QString mRoot;
    QByteArray mListedTags;
    QString mReadProblem;
    QTreeWidget* mTags;
    QLabel* mMessage;
    QPushButton* mRename;
    QPushButton* mDelete;
    QPushButton* mRestore;
};
} // namespace

void WorldWorkspace::ShowProjectTags()
{
    if (Root_.isEmpty() == true)
    {
        Changed(QStringLiteral("Open a project to see its tags."));
        return;
    }
    ProjectTagsDialog* dialog = new ProjectTagsDialog(*this, Root_, window());
    dialog->open();
}
} // namespace ludus::editor
