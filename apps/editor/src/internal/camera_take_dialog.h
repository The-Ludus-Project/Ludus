#pragma once

#include "internal/render_preview.h"
#include "internal/sequence_scene_adapter.h"

#include <ludus/content/sequence_content/camera_take.h>
#include <ludus/foundation/base/core.h>
#include <ludus/gameplay/sequencer/scene_extraction.hpp>

#include <QByteArray>
#include <QDialog>
#include <QString>

#include <functional>

class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QPushButton;
class QSlider;
class QSpinBox;
class QTableWidget;

namespace ludus::editor
{
/// What the import dialog needs from the open sequence and its viewport.
struct CameraTakeHost final
{
    QByteArray Source;                   ///< Saved form of the sequence to extend.
    const SequenceSceneAdapter& Adapter; ///< World revision the sequence plays in; outlives the dialog.
    foundation::uint64 StartTick = 0;    ///< Playhead, where the take starts.
    gameplay::camera::CameraSample View; ///< Current view, the default starting shot.
    foundation::float32 ViewportAspect = 1;
    std::function<bool()> IsCurrent; ///< Whether the sequence and World are still the ones above.
    std::function<bool(foundation::uint64, SequencePreviewSample&)> SampleOriginal;
    std::function<void(const SequencePreviewSample&)> Show;
    std::function<QString(foundation::uint64)> FormatTime;
};

/// Previews a recorded camera take against the open World and compares its raw and stabilized conversions before one
/// is added to the sequence. The sequence is never edited here: the caller applies GetCandidate as one undo step.
class CameraTakeDialog final : public QDialog
{
    Q_OBJECT

public:
    /// @param digest Hexadecimal SHA-256 of the take document, noted on the generated tracks.
    CameraTakeDialog(QWidget* parent,
                     content::sequence_content::CameraTake&& take,
                     const QString& digest,
                     const CameraTakeHost& host);

    /// Sequence source with the accepted camera added.
    [[nodiscard]] const QByteArray& GetCandidate() const;
    /// Identity of the added camera.
    [[nodiscard]] foundation::uint64 GetCameraId() const;

protected:
    bool event(QEvent* event) override;

private:
    /// One conversion of the take with the scene prepared from it.
    struct Variant final
    {
        QByteArray Source;
        gameplay::sequencer::PreparedSequenceScene Scene;
        content::sequence_content::CameraTakeReport Report;
        bool IsReady = false;
    };
    enum class View : int
    {
        Original,
        Raw,
        Stabilized,
    };

    [[nodiscard]] content::sequence_content::CameraTakeImport readSettings() const;
    [[nodiscard]] bool tryConvert(const content::sequence_content::CameraTakeImport& settings,
                                  Variant& outVariant,
                                  QString& outError) const;
    [[nodiscard]] const Variant& getShownVariant() const;
    void convert();
    void invalidate();
    void fillTable();
    void showSample();
    void describe();
    void accept() override;

    content::sequence_content::CameraTake mTake;
    QString mDigest;
    CameraTakeHost mHost;
    Variant mRaw;
    Variant mStabilized;
    QComboBox* mStart;
    QDoubleSpinBox* mTrackingScale;
    QPushButton* mFitScale;
    QDoubleSpinBox* mUnits;
    QSpinBox* mSmoothing;
    QDoubleSpinBox* mPositionError;
    QDoubleSpinBox* mRotationError;
    QSpinBox* mBudget;
    QLabel* mReport;
    QComboBox* mView;
    QSlider* mTime;
    QLabel* mTimeText;
    QTableWidget* mTable;
    QPushButton* mImport;
    bool mIsValid = false;
};
} // namespace ludus::editor
