#include "internal/world_cells_dialog.h"

#include "design_tokens.h"
#include "internal/world_document.h"

#include <ludus/foundation/base/core.h>

#include <QDialogButtonBox>
#include <QDir>
#include <QLabel>
#include <QListWidget>
#include <QProgressBar>
#include <QPushButton>
#include <QVBoxLayout>
#include <QtConcurrent/QtConcurrentRun>

namespace ludus::editor
{
namespace
{
using namespace Qt::StringLiterals;

/// Smallest dialog width in page spacings.
constexpr int MINIMUM_WIDTH_PAGES = 18;

bool IsRequested(void* contextOrNull) noexcept
{
    return contextOrNull != nullptr && static_cast<const QAtomicInt*>(contextOrNull)->loadAcquire() != 0;
}
} // namespace

WorldCellsDialog::WorldCellsDialog(QWidget* parentOrNull) : QDialog(parentOrNull)
{
    setObjectName(QStringLiteral("worldCellsDialog"));
    setWindowTitle(QStringLiteral("Cook World Cells"));
    setMinimumWidth(design::SPACING_PAGE * MINIMUM_WIDTH_PAGES);

    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(design::SPACING_LARGE,
                               design::SPACING_LARGE,
                               design::SPACING_LARGE,
                               design::SPACING_LARGE);
    layout->setSpacing(design::SPACING_MEDIUM);

    mStatusOrNull = new QLabel(this);
    mStatusOrNull->setObjectName(QStringLiteral("worldCellsStatus"));
    mStatusOrNull->setWordWrap(true);
    mStatusOrNull->setTextFormat(Qt::PlainText);
    mStatusOrNull->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    layout->addWidget(mStatusOrNull);

    mProgressOrNull = new QProgressBar(this);
    mProgressOrNull->setObjectName(QStringLiteral("worldCellsProgress"));
    mProgressOrNull->setAccessibleName(QStringLiteral("Cooking World cells"));
    mProgressOrNull->setRange(0, 0);
    mProgressOrNull->setTextVisible(false);
    layout->addWidget(mProgressOrNull);

    mPinsLabelOrNull = new QLabel(QStringLiteral("The cook can keep these entities loaded everywhere instead. Each one "
                                                 "gets the Always Loaded component. Undo removes it."),
                                  this);
    mPinsLabelOrNull->setObjectName(QStringLiteral("worldCellsPinsLabel"));
    mPinsLabelOrNull->setWordWrap(true);
    layout->addWidget(mPinsLabelOrNull);
    mPinsOrNull = new QListWidget(this);
    mPinsOrNull->setObjectName(QStringLiteral("worldCellsPins"));
    mPinsOrNull->setAccessibleName(QStringLiteral("Entities to keep always loaded"));
    mPinsOrNull->setSelectionMode(QAbstractItemView::NoSelection);
    mPinsLabelOrNull->setBuddy(mPinsOrNull);
    layout->addWidget(mPinsOrNull);

    mButtonsOrNull = new QDialogButtonBox(QDialogButtonBox::Cancel, this);
    mButtonsOrNull->setObjectName(QStringLiteral("worldCellsButtons"));
    mKeepLoadedOrNull = mButtonsOrNull->addButton(QStringLiteral("Keep Loaded and Cook"), QDialogButtonBox::ActionRole);
    mKeepLoadedOrNull->setObjectName(QStringLiteral("worldCellsKeepLoaded"));
    mKeepLoadedOrNull->setAutoDefault(false);
    layout->addWidget(mButtonsOrNull);

    connect(mButtonsOrNull, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(mKeepLoadedOrNull, &QPushButton::clicked, this, [this]() { Q_EMIT AlwaysLoadedRequested(mPinKeys); });
    connect(&mWatcher, &QFutureWatcher<Outcome>::finished, this, [this]() { showOutcome(mWatcher.result()); });
    showState(QString(), false);
}

WorldCellsDialog::~WorldCellsDialog()
{
    if (mCancellation != nullptr)
    {
        mCancellation->storeRelease(1);
    }
    mWatcher.disconnect(this);
    mWatcher.waitForFinished();
}

bool WorldCellsDialog::IsCooking() const
{
    return mIsCooking;
}

void WorldCellsDialog::Cook(const Request& request)
{
    if (IsCooking() == true || request.World == nullptr)
    {
        return;
    }
    mRequest = request;
    mCancellation = QSharedPointer<QAtomicInt>::create(0);
    showState(QStringLiteral("Cooking the cells of %1…").arg(request.RelativeWorld), true);
    mWatcher.setFuture(QtConcurrent::run([request, cancellation = mCancellation]() {
        const content::scene_cook::Cancellation cancel
        {
            .Requested = &IsRequested,
            .ContextOrNull = cancellation.get(),
        };
        Outcome outcome;
        outcome.Result = CookWorldCells(request.Root, request.RelativeWorld, *request.World, &cancel);
        if (outcome.Result.Status == WorldCellsStatus::Cooked && cancellation->loadAcquire() == 0)
        {
            outcome.IsPublished = PublishWorldCells(outcome.Result.Manifest,
                                                    GetWorldCellsPath(request.Root, request.RelativeWorld),
                                                    QString(),
                                                    outcome.Change,
                                                    outcome.Result.Problem);
        }
        return outcome;
    }));
}

void WorldCellsDialog::ShowProblem(const QString& text)
{
    showState(text, false);
}

void WorldCellsDialog::showState(const QString& text, bool isCooking)
{
    mIsCooking = isCooking;
    mStatusOrNull->setText(text);
    mProgressOrNull->setVisible(isCooking);
    mPinsLabelOrNull->hide();
    mPinsOrNull->hide();
    mKeepLoadedOrNull->hide();
    QPushButton* close = mButtonsOrNull->button(QDialogButtonBox::Cancel);
    close->setText(isCooking == true ? QStringLiteral("Cancel") : QStringLiteral("Close"));
    close->setDefault(true);
}

void WorldCellsDialog::showOutcome(const Outcome& outcome)
{
    mPinKeys = outcome.Result.SuggestedPinKeys;
    if (outcome.IsPublished == false)
    {
        showState(outcome.Result.Problem, false);
        if (outcome.Result.Status != WorldCellsStatus::OversizedGroups || mPinKeys.isEmpty() == true)
        {
            return;
        }
        mPinsOrNull->clear();
        for (const QString& key : mPinKeys)
        {
            const QJsonObject entity = mRequest.World->Entity(key);
            mPinsOrNull->addItem(QStringLiteral("%1 (%2)").arg(entity.value("name"_L1).toString(),
                                                               mRequest.World->GetEntityLabel(entity)));
        }
        mPinsLabelOrNull->show();
        mPinsOrNull->show();
        mKeepLoadedOrNull->setText(mPinKeys.size() == 1
                                       ? QStringLiteral("Keep 1 Entity Loaded and Cook")
                                       : QStringLiteral("Keep %1 Entities Loaded and Cook").arg(mPinKeys.size()));
        mKeepLoadedOrNull->show();
        return;
    }
    QString text =
        DescribeWorldCellsSummary(outcome.Result.Summary, outcome.Change) + u'\n' +
        QStringLiteral("Saved to %1.")
            .arg(QDir(mRequest.Root).relativeFilePath(GetWorldCellsPath(mRequest.Root, mRequest.RelativeWorld)));
    if (mRequest.HasUnsavedEdits == true)
    {
        text += u'\n' + QStringLiteral("These cells include edits that are not saved. Save the World to keep them.");
    }
    showState(text, false);
}
} // namespace ludus::editor
