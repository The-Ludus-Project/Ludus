#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/graphics/renderer/reference_path_trace.hpp>

#include <QPointer>
#include <QString>
#include <QVector>
#include <QWidget>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPlainTextEdit;
class QPushButton;
class QSpinBox;

namespace ludus::editor
{
class ReferenceCaptureWindow;
class RenderPreview;

/// Tab inside ReferenceCaptureWindow that replays one addressed RT1 pixel and sample through
/// the CPU oracle, filters recorded segments by surface/emitter identity and interaction kind,
/// shows the bounded text record and draws the selected path over the live World viewport without
/// requiring diagnostic recapture during ordinary camera navigation. GUI thread only.
class Rt1RayPathView final : public QWidget
{
    Q_OBJECT
public:
    /// Default record cap for one interactive single-sample RT1 replay.
    static constexpr foundation::uint32 DEFAULT_RECORD_CAP = 64;
    /// Maximum interactive record cap allowed in the inspector spin box.
    static constexpr foundation::uint32 MAXIMUM_RECORD_CAP = 512;

    explicit Rt1RayPathView(RenderPreview* previewOrNull,
                            ReferenceCaptureWindow& inoutCaptureWindow,
                            QWidget* parentOrNull = nullptr);
    ~Rt1RayPathView() override;

    /// Replay the currently configured pixel, sample and record cap against the active RT1 capture.
    /// @return True when the replay succeeded; false reports the reason in the status label.
    [[nodiscard]] bool TraceSelectedPath();
    /// Clear the recorded path, row selection and World viewport overlay.
    void Clear();
    /// Status banner text as shown in the panel.
    [[nodiscard]] QString GetStatusText() const;
    /// Full canonical text record as shown in the details box.
    [[nodiscard]] QString GetDetailsText() const;
    /// True when the last recorded trace has been invalidated by a World or capture revision change.
    [[nodiscard]] bool IsStale() const noexcept;

private:
    void onPreviewChanged();
    void applyFilterAndRebuildList();
    void updateOverlayAndDetails();
    void pushOverlay(bool shouldClear);

    QPointer<RenderPreview> mPreview;
    ReferenceCaptureWindow& mCaptureWindow;
    QSpinBox* mPixelX;
    QSpinBox* mPixelY;
    QSpinBox* mSample;
    QSpinBox* mRecordCap;
    QLineEdit* mEmitterFilter;
    QLineEdit* mSurfaceFilter;
    QComboBox* mKindFilter;
    QComboBox* mInteractionFilter;
    QCheckBox* mXRay;
    QCheckBox* mGuided;
    QPushButton* mTraceButton;
    QPushButton* mClearButton;
    QLabel* mStatus;
    QListWidget* mSegmentList;
    QPlainTextEdit* mDetails;

    bool mHasTrace = false;
    bool mIsStale = false;
    foundation::uint64 mBoundWorldRevision = 0;
    foundation::uint64 mExpectedCaptureRevision = 0;
    graphics::renderer::ReferencePathTraceResult mResult{};
    QVector<graphics::renderer::ReferencePathSegment> mSegments;
    QVector<foundation::usize> mFilteredIndices;
    graphics::renderer::ReferencePathFilterResult mFilterResult{};
    bool mHasFilter = false;
    foundation::int32 mSelectedSegment = -1;
};
} // namespace ludus::editor
