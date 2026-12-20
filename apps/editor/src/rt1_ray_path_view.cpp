#include "internal/rt1_ray_path_view.h"

#include "internal/reference_capture_window.h"
#include "internal/render_preview.h"
#include "internal/rt1_ray_path_overlay.h"

#include <QCheckBox>
#include <QComboBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QSplitter>
#include <QVBoxLayout>

namespace ludus::editor
{
namespace
{
using namespace foundation;
namespace renderer = graphics::renderer;

constexpr int32 ANY_FILTER_INDEX = -1;
constexpr int32 INITIAL_LIST_HEIGHT = 200;
constexpr int32 INITIAL_DETAILS_HEIGHT = 200;
} // namespace

Rt1RayPathView::Rt1RayPathView(RenderPreview* previewOrNull,
                               ReferenceCaptureWindow& inoutCaptureWindow,
                               QWidget* parentOrNull)
    : QWidget(parentOrNull), mPreview(previewOrNull), mCaptureWindow(inoutCaptureWindow), mPixelX(new QSpinBox(this)),
      mPixelY(new QSpinBox(this)), mSample(new QSpinBox(this)), mRecordCap(new QSpinBox(this)),
      mEmitterFilter(new QLineEdit(this)), mSurfaceFilter(new QLineEdit(this)), mKindFilter(new QComboBox(this)),
      mInteractionFilter(new QComboBox(this)),
      mXRay(new QCheckBox(QStringLiteral("Draw through geometry (X-ray)"), this)),
      mGuided(new QCheckBox(QStringLiteral("Guided explanation"), this)),
      mTraceButton(new QPushButton(QStringLiteral("Trace RT1 path"), this)),
      mClearButton(new QPushButton(QStringLiteral("Clear"), this)), mStatus(new QLabel(this)),
      mSegmentList(new QListWidget(this)), mDetails(new QPlainTextEdit(this))
{
    setObjectName(QStringLiteral("rt1RayPathView"));

    mPixelX->setRange(0, static_cast<int32>(MAXIMUM_REFERENCE_LONG_SIDE) - 1);
    mPixelY->setRange(0, static_cast<int32>(MAXIMUM_REFERENCE_LONG_SIDE) - 1);
    mSample->setRange(0, static_cast<int32>(MAXIMUM_REFERENCE_SAMPLES) - 1);
    mRecordCap->setRange(0, static_cast<int32>(MAXIMUM_RECORD_CAP));
    mRecordCap->setValue(static_cast<int32>(DEFAULT_RECORD_CAP));

    mEmitterFilter->setPlaceholderText(QStringLiteral("Any emitter SourceId"));
    mSurfaceFilter->setPlaceholderText(QStringLiteral("Any surface SourceId"));

    mKindFilter->addItem(QStringLiteral("Any segment kind"), ANY_FILTER_INDEX);
    mKindFilter->addItem(
        QString::fromUtf8(renderer::GetReferencePathSegmentKindName(renderer::ReferencePathSegmentKind::Primary)),
        static_cast<int32>(renderer::ReferencePathSegmentKind::Primary));
    mKindFilter->addItem(
        QString::fromUtf8(renderer::GetReferencePathSegmentKindName(renderer::ReferencePathSegmentKind::Shadow)),
        static_cast<int32>(renderer::ReferencePathSegmentKind::Shadow));
    mKindFilter->addItem(
        QString::fromUtf8(renderer::GetReferencePathSegmentKindName(renderer::ReferencePathSegmentKind::Continuation)),
        static_cast<int32>(renderer::ReferencePathSegmentKind::Continuation));

    mInteractionFilter->addItem(QStringLiteral("Any interaction"), ANY_FILTER_INDEX);
    mInteractionFilter->addItem(QString::fromUtf8(renderer::GetReferencePathInteractionKindName(
                                    renderer::ReferencePathInteractionKind::Diffuse)),
                                static_cast<int32>(renderer::ReferencePathInteractionKind::Diffuse));
    mInteractionFilter->addItem(QString::fromUtf8(renderer::GetReferencePathInteractionKindName(
                                    renderer::ReferencePathInteractionKind::Glossy)),
                                static_cast<int32>(renderer::ReferencePathInteractionKind::Glossy));
    mInteractionFilter->addItem(QString::fromUtf8(renderer::GetReferencePathInteractionKindName(
                                    renderer::ReferencePathInteractionKind::SpecularReflection)),
                                static_cast<int32>(renderer::ReferencePathInteractionKind::SpecularReflection));
    mInteractionFilter->addItem(QString::fromUtf8(renderer::GetReferencePathInteractionKindName(
                                    renderer::ReferencePathInteractionKind::SpecularTransmission)),
                                static_cast<int32>(renderer::ReferencePathInteractionKind::SpecularTransmission));
    mInteractionFilter->addItem(QString::fromUtf8(renderer::GetReferencePathInteractionKindName(
                                    renderer::ReferencePathInteractionKind::Emission)),
                                static_cast<int32>(renderer::ReferencePathInteractionKind::Emission));

    mGuided->setChecked(true);
    mStatus->setWordWrap(true);
    mStatus->setText(QStringLiteral("Start an RT1 CPU-oracle capture in Capture images, then trace one pixel "
                                    "and sample. Single-sample records never describe the full pixel mean."));
    mDetails->setReadOnly(true);

    QFormLayout* form = new QFormLayout();
    QHBoxLayout* pixelRow = new QHBoxLayout();
    pixelRow->addWidget(mPixelX);
    pixelRow->addWidget(mPixelY);
    form->addRow(QStringLiteral("Pixel (X, Y)"), pixelRow);
    form->addRow(QStringLiteral("Sample"), mSample);
    form->addRow(QStringLiteral("Record cap"), mRecordCap);
    form->addRow(QStringLiteral("Emitter SourceId"), mEmitterFilter);
    form->addRow(QStringLiteral("Surface SourceId"), mSurfaceFilter);
    form->addRow(QStringLiteral("Segment kind"), mKindFilter);
    form->addRow(QStringLiteral("Interaction"), mInteractionFilter);

    QHBoxLayout* buttonRow = new QHBoxLayout();
    buttonRow->addWidget(mTraceButton);
    buttonRow->addWidget(mClearButton);
    buttonRow->addStretch();

    QSplitter* splitter = new QSplitter(Qt::Vertical, this);
    splitter->addWidget(mSegmentList);
    splitter->addWidget(mDetails);
    splitter->setSizes({INITIAL_LIST_HEIGHT, INITIAL_DETAILS_HEIGHT});

    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->addLayout(form);
    layout->addWidget(mXRay);
    layout->addWidget(mGuided);
    layout->addLayout(buttonRow);
    layout->addWidget(mStatus);
    layout->addWidget(splitter, 1);

    connect(mTraceButton, &QPushButton::clicked, this, [this]() { static_cast<void>(TraceSelectedPath()); });
    connect(mClearButton, &QPushButton::clicked, this, &Rt1RayPathView::Clear);
    connect(mXRay, &QCheckBox::toggled, this, &Rt1RayPathView::updateOverlayAndDetails);
    connect(mGuided, &QCheckBox::toggled, this, &Rt1RayPathView::updateOverlayAndDetails);
    connect(mEmitterFilter, &QLineEdit::textChanged, this, &Rt1RayPathView::applyFilterAndRebuildList);
    connect(mSurfaceFilter, &QLineEdit::textChanged, this, &Rt1RayPathView::applyFilterAndRebuildList);
    connect(mKindFilter, &QComboBox::currentIndexChanged, this, &Rt1RayPathView::applyFilterAndRebuildList);
    connect(mInteractionFilter, &QComboBox::currentIndexChanged, this, &Rt1RayPathView::applyFilterAndRebuildList);
    connect(mSegmentList, &QListWidget::currentRowChanged, this, [this](int32 row) {
        if (row >= 0 && row < mSegmentList->count())
        {
            mSelectedSegment = mSegmentList->item(row)->data(Qt::UserRole).toInt();
        }
        else
        {
            mSelectedSegment = -1;
        }
        updateOverlayAndDetails();
    });
    if (mPreview != nullptr)
    {
        connect(mPreview, &RenderPreview::Changed, this, &Rt1RayPathView::onPreviewChanged);
    }
}

Rt1RayPathView::~Rt1RayPathView()
{
    pushOverlay(true);
}

bool Rt1RayPathView::TraceSelectedPath()
{
    const ViewportReferenceCapture& capture = mCaptureWindow.GetCapture();
    renderer::ReferenceCaptureInfo info{};
    if (capture.GetInfo(info) == false)
    {
        mStatus->setText(QStringLiteral("No active RT1 capture. Start a CPU-oracle capture first."));
        return false;
    }
    const int32 capacity = mRecordCap->value();
    QVector<renderer::ReferencePathSegment> buffer(capacity);
    renderer::ReferencePathTraceRequest request{};
    request.PixelX = static_cast<uint32>(mPixelX->value());
    request.PixelY = static_cast<uint32>(mPixelY->value());
    request.Sample = static_cast<uint32>(mSample->value());
    request.ExpectedRevision = info.Revision;
    request.ExpectedSeed = info.Seed;
    request.ShouldCheckSeed = true;
    request.Output = {capacity > 0 ? buffer.data() : nullptr, static_cast<usize>(capacity)};

    renderer::ReferencePathTraceResult result{};
    QString error;
    if (capture.TracePath(request, result, error) == false)
    {
        mStatus->setText(error);
        return false;
    }
    buffer.resize(static_cast<qsizetype>(result.RecordedSegments));
    mResult = result;
    mSegments = buffer;
    mHasTrace = true;
    mIsStale = false;
    mExpectedCaptureRevision = info.Revision;
    mBoundWorldRevision = mPreview != nullptr ? mPreview->GetWorldRevision() : 0;
    mSelectedSegment = mSegments.isEmpty() == false ? 0 : -1;
    applyFilterAndRebuildList();
    return true;
}

void Rt1RayPathView::Clear()
{
    mHasTrace = false;
    mIsStale = false;
    mBoundWorldRevision = 0;
    mExpectedCaptureRevision = 0;
    mResult = {};
    mSegments.clear();
    mFilteredIndices.clear();
    mFilterResult = {};
    mHasFilter = false;
    mSelectedSegment = -1;
    {
        const QSignalBlocker blocker(mSegmentList);
        mSegmentList->clear();
    }
    mDetails->clear();
    mStatus->setText(QStringLiteral("RT1 ray-path overlay cleared."));
    pushOverlay(true);
}

QString Rt1RayPathView::GetStatusText() const
{
    return mStatus->text();
}

QString Rt1RayPathView::GetDetailsText() const
{
    return mDetails->toPlainText();
}

bool Rt1RayPathView::IsStale() const noexcept
{
    return mIsStale;
}

void Rt1RayPathView::onPreviewChanged()
{
    if (mHasTrace == false || mPreview == nullptr)
    {
        return;
    }
    const uint64 currentWorldRevision = mPreview->GetWorldRevision();
    if (IsRt1RayPathBindingCurrent(mResult, mBoundWorldRevision, currentWorldRevision, mExpectedCaptureRevision) ==
        false)
    {
        mIsStale = true;
        mSelectedSegment = -1;
        {
            const QSignalBlocker blocker(mSegmentList);
            mSegmentList->setCurrentRow(-1);
        }
        mStatus->setText(QStringLiteral("STALE: World revision changed (%1 -> %2). Overlay cleared; re-trace to "
                                        "inspect the updated scene.")
                             .arg(mBoundWorldRevision)
                             .arg(currentWorldRevision));
        pushOverlay(true);
        updateOverlayAndDetails();
    }
}

void Rt1RayPathView::applyFilterAndRebuildList()
{
    if (mHasTrace == false)
    {
        return;
    }
    renderer::ReferencePathFilter filter{};
    bool hasFilter = false;
    const QString emitterText = mEmitterFilter->text().trimmed();
    if (emitterText.isEmpty() == false)
    {
        bool isParsed = false;
        const uint64 emitterId = emitterText.toULongLong(&isParsed);
        if (isParsed == true)
        {
            filter.HasEmitterSourceId = true;
            filter.EmitterSourceId = emitterId;
            hasFilter = true;
        }
    }
    const QString surfaceText = mSurfaceFilter->text().trimmed();
    if (surfaceText.isEmpty() == false)
    {
        bool isParsed = false;
        const uint64 surfaceId = surfaceText.toULongLong(&isParsed);
        if (isParsed == true)
        {
            filter.HasSurfaceSourceId = true;
            filter.SurfaceSourceId = surfaceId;
            hasFilter = true;
        }
    }
    const int32 kindValue = mKindFilter->currentData().toInt();
    if (kindValue != ANY_FILTER_INDEX)
    {
        filter.HasSegmentKind = true;
        filter.SegmentKind = static_cast<renderer::ReferencePathSegmentKind>(kindValue);
        hasFilter = true;
    }
    const int32 interactionValue = mInteractionFilter->currentData().toInt();
    if (interactionValue != ANY_FILTER_INDEX)
    {
        filter.HasInteractionKind = true;
        filter.InteractionKind = static_cast<renderer::ReferencePathInteractionKind>(interactionValue);
        hasFilter = true;
    }

    mHasFilter = hasFilter;
    mFilteredIndices.clear();
    if (hasFilter == true)
    {
        mFilteredIndices.resize(mSegments.size());
        renderer::FilterReferencePathSegments({mSegments.constData(), static_cast<usize>(mSegments.size())},
                                              mResult.IsTruncated == true || mResult.IsCancelled == true,
                                              filter,
                                              {mFilteredIndices.data(), static_cast<usize>(mFilteredIndices.size())},
                                              mFilterResult);
        mFilteredIndices.resize(static_cast<qsizetype>(mFilterResult.WrittenCount));
    }
    else
    {
        mFilterResult = {};
        for (int32 i = 0; i < mSegments.size(); ++i)
        {
            mFilteredIndices.append(static_cast<usize>(i));
        }
    }

    const QSignalBlocker blocker(mSegmentList);
    mSegmentList->clear();
    int32 rowToSelect = -1;
    for (int32 row = 0; row < mFilteredIndices.size(); ++row)
    {
        const usize segmentIndex = mFilteredIndices.at(row);
        QListWidgetItem* item = new QListWidgetItem(DescribeRt1RayPathSegment(mSegments.at(segmentIndex)));
        item->setData(Qt::UserRole, static_cast<int32>(segmentIndex));
        mSegmentList->addItem(item);
        if (static_cast<int32>(segmentIndex) == mSelectedSegment)
        {
            rowToSelect = row;
        }
    }
    if (rowToSelect >= 0)
    {
        mSegmentList->setCurrentRow(rowToSelect);
    }
    else if (mFilteredIndices.isEmpty() == false)
    {
        mSelectedSegment = static_cast<int32>(mFilteredIndices.first());
        mSegmentList->setCurrentRow(0);
    }
    else
    {
        mSelectedSegment = -1;
    }
    updateOverlayAndDetails();
}

void Rt1RayPathView::updateOverlayAndDetails()
{
    if (mHasTrace == false)
    {
        return;
    }
    const uint64 currentWorldRevision = mPreview != nullptr ? mPreview->GetWorldRevision() : mBoundWorldRevision;
    Rt1RayPathOverlayOptions options{};
    options.BoundWorldRevision = mBoundWorldRevision;
    options.CurrentWorldRevision = currentWorldRevision;
    options.ExpectedCaptureRevision = mExpectedCaptureRevision;
    options.SelectedSegment = mSelectedSegment;
    options.IsXRay = mXRay->isChecked();
    options.HasFilter = mHasFilter;
    options.VisibleIndices = {mFilteredIndices.constData(), static_cast<usize>(mFilteredIndices.size())};

    const Rt1RayPathOverlayResult overlayResult =
        BuildRt1RayPathOverlay(mResult, {mSegments.constData(), static_cast<usize>(mSegments.size())}, options);
    mIsStale = overlayResult.IsStale;

    if (mIsStale == true)
    {
        pushOverlay(true);
    }
    else if (mPreview != nullptr)
    {
        mPreview->SetRayPathOverlay(overlayResult.Overlay);
    }

    mDetails->setPlainText(FormatRt1RayPathText(mResult,
                                                {mSegments.constData(), static_cast<usize>(mSegments.size())},
                                                mBoundWorldRevision,
                                                mSelectedSegment,
                                                mGuided->isChecked(),
                                                mIsStale,
                                                mHasFilter == true ? &mFilterResult : nullptr));
    if (mIsStale == false)
    {
        const QString truncation = mResult.IsTruncated == true
                                       ? QStringLiteral(" · truncated (%1 dropped)").arg(mResult.DroppedSegments)
                                       : QString();
        mStatus->setText(QStringLiteral("Single sample %1 at (%2, %3), rev %4, World %5%6.")
                             .arg(mResult.Sample)
                             .arg(mResult.PixelX)
                             .arg(mResult.PixelY)
                             .arg(mResult.CaptureRevision)
                             .arg(mBoundWorldRevision)
                             .arg(truncation));
    }
}

void Rt1RayPathView::pushOverlay(bool shouldClear)
{
    if (mPreview == nullptr)
    {
        return;
    }
    if (shouldClear == true)
    {
        mPreview->SetRayPathOverlay({});
    }
}
} // namespace ludus::editor
