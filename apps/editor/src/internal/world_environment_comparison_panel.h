#pragma once

#include "internal/world_environment_comparison.h"
#include "internal/world_environment_session.h"

#include <ludus/foundation/base/types.h>

#include <QElapsedTimer>
#include <QJsonObject>
#include <QPointer>
#include <QString>
#include <QTimer>
#include <QWidget>

QT_BEGIN_NAMESPACE
class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QSlider;
class QSpinBox;
class QTableWidget;
class QVBoxLayout;
QT_END_NAMESPACE

// Compare tab of the World sidebar: saves two environments and previews them at a held camera or along a route. See
// docs/modules/gameplay/weather.md#compare-seasons-and-weather.
namespace ludus::editor
{
class RenderPreview;
class WorldEarthTimeField;

/// Edits and previews a World's environment comparison. The preview changes only the bound viewport, never the
/// document; every document edit is requested through a signal and is one undoable step.
class WorldEnvironmentComparisonPanel final : public QWidget
{
    Q_OBJECT

public:
    explicit WorldEnvironmentComparisonPanel(QWidget* parentOrNull = nullptr);
    ~WorldEnvironmentComparisonPanel() override;

    /// Show a World's saved comparison. An open preview continues at its tick with the World's current climate, or
    /// stops with the reason when its state no longer fits.
    /// @param world Complete World document.
    /// @param canAuthor Whether the World is an editable built-in World.
    void SetWorld(const QJsonObject& world, bool canAuthor);
    /// Viewport the preview uses. Changing it ends a preview in the previous one.
    void SetPreview(RenderPreview* previewOrNull);
    /// End the preview and return the viewport to its earlier view, date and weather.
    void StopPreview();
    /// Show a message, such as a refused edit with its repair, in this panel.
    void ShowStatus(const QString& message);

    [[nodiscard]] LUDUS_INLINE const WorldEnvironmentSession& GetSession() const noexcept
    {
        return mSession;
    }

Q_SIGNALS:
    /// Save the comparison in one undoable step with the static undo name commandName.
    void ComparisonChanged(const ludus::editor::WorldEnvironmentComparison& comparison, const char* commandName);
    /// Make the state the World's starting environment in one undoable step.
    void StartRequested(const ludus::editor::WorldEnvironmentState& state);
    /// Return the World's starting weather to the climate's baseline.
    void StartCleared();

private:
    void buildStateSection(QVBoxLayout& inoutLayout);
    void buildPreviewSection(QVBoxLayout& inoutLayout);
    void buildRouteSection(QVBoxLayout& inoutLayout);
    void buildStartSection(QVBoxLayout& inoutLayout);
    /// Edit a state slot, discarding unsaved fields of the other.
    void selectSlot(foundation::usize slot);
    void rebuildFields();
    void refresh();
    void refreshReadout();
    void refreshChannels();
    /// Give the channel table the height of all its wrapped rows.
    void fitChannelTable();
    /// The state the fields describe.
    [[nodiscard]] WorldEnvironmentState readFields() const;
    [[nodiscard]] QString makeCurrentFingerprint() const;
    void saveState();
    void removeState();
    void captureView();
    void openSlot(foundation::usize slot);
    void presentSession();
    void setPlaying(bool isPlaying);
    void advanceClock();
    void jumpTo(foundation::uint64 tick);
    void addRoutePoint();

    QJsonObject mWorld;
    WorldEnvironmentComparison mComparison;
    WorldEnvironmentSession mSession;
    QPointer<RenderPreview> mPreview;
    foundation::usize mSlot = 0;
    /// Slot the open preview shows.
    foundation::usize mPreviewSlot = 0;
    PreviewStartView mFieldCamera;
    bool mHasFieldCamera = false;
    bool mCanAuthor = false;
    bool mWasProjectGraphShown = false;
    QTimer mClock;
    QElapsedTimer mElapsed;
    /// Milliseconds of preview time not yet turned into ticks, in units of 1 / TICKS_PER_SECOND milliseconds.
    foundation::int64 mTickRemainder = 0;
    foundation::float64 mRouteDistance = 0;

    QLabel* mStatus;
    foundation::StaticArray<QPushButton*, ENVIRONMENT_COMPARISON_STATE_COUNT> mSlotButtons{};
    foundation::StaticArray<QPushButton*, ENVIRONMENT_COMPARISON_STATE_COUNT> mShowButtons{};
    QLineEdit* mName;
    QVBoxLayout* mTimeHolder;
    WorldEarthTimeField* mTimeOrNull = nullptr;
    QSpinBox* mTick;
    QComboBox* mPreset;
    QComboBox* mRegion;
    QLabel* mCameraText;
    QPushButton* mUseView;
    QPushButton* mUseOtherCamera;
    QPushButton* mSave;
    QPushButton* mRemove;
    QPushButton* mPlay;
    QPushButton* mStep;
    QSpinBox* mStepTicks;
    QSpinBox* mJumpTick;
    QPushButton* mJump;
    QPushButton* mReset;
    QPushButton* mLeave;
    QLabel* mReadout;
    QTableWidget* mChannels;
    QCheckBox* mFollowRoute;
    QSlider* mRoutePosition;
    QCheckBox* mWalk;
    QPushButton* mAddPoint;
    QPushButton* mClearRoute;
    QLabel* mRouteText;
    QLabel* mStartText;
    QPushButton* mUseAsStart;
    QPushButton* mClearStart;
};
} // namespace ludus::editor
