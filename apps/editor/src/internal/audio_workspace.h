#pragma once
#include <ludus/foundation/base/compiler.h>

#include "internal/audio_preview.h"
#include <ludus/content/content.h>

#include <QWidget>

QT_BEGIN_NAMESPACE
class QLineEdit;
class QCheckBox;
class QDoubleSpinBox;
class QSpinBox;
class QListWidget;
class QLabel;
class QResizeEvent;
class QSplitter;
class QStackedWidget;
QT_END_NAMESPACE
namespace ludus::editor
{
class StateView;
class ScoreEditor;
/// Narrower than this, in average characters of the font, the Audio tab puts its list above the form instead of beside
/// it.
inline constexpr foundation::int32 AUDIO_SIDE_BY_SIDE_MINIMUM_CHARACTERS = 90;
/// The Audio tab: the project's resources in a list, the sound or music resource being edited in a form beside it
/// (above it in a narrow window), and an empty state in place of the form while no resource is open.
class AudioWorkspace final : public QWidget
{
    Q_OBJECT
public:
    explicit AudioWorkspace(QWidget* parent = nullptr);
    void SetRoot(const QString& root);
    void StopPreview();
    void ShutdownPreview();
    void ResetPreview();
    [[nodiscard]] bool PreviewFinished() const noexcept;
    [[nodiscard]] bool ConfirmDiscard();
    void Save();
    [[nodiscard]] LUDUS_INLINE bool IsDirty() const noexcept
    {
        return Dirty_;
    }
    void RefreshCatalog();
    /// Prompt for an ID and create a definition using the selected imported audio source.
    void PromptCreateDefinition(bool isMusic);
    [[nodiscard]] bool OpenResource(const QString& id);
    [[nodiscard]] bool CanSave() const noexcept
    {
        return HasDocument_ && isEnabled();
    }

Q_SIGNALS:
    void DocumentChanged();
    void ImportRequested();

protected:
    void resizeEvent(QResizeEvent* event) override;

private:
    [[nodiscard]] bool ReadDraft(audio::content::Sound& sound, audio::content::Music& music);
    void Reload();
    void Open();
    void Import();
    void createDefinition(bool isMusic, bool isScore = false);
    void Render();
    void Edit();
    void Play();
    /// Show the form while a resource is open and the empty state otherwise, and mark the open resource in the list.
    void refreshDetail();
    /// Put the list beside the form when the window is wide enough, above it when it is not.
    void arrangeSplitter();
    QString Root_;
    QString Path_;
    bool Dirty_ = false;
    bool Rendering_ = false;
    bool mAreSplitterSizesSet = false;
    bool IsMusic_ = false;
    bool HasDocument_ = false;
    ludus::content::Catalog Catalog_;
    ludus::content::Digest Digest_;
    audio::content::Sound Sound_;
    audio::content::Music Music_;
    AudioPreview* Preview_ = nullptr;
    bool mIsScore = false;
    ScoreEditor* mScore;
    QSplitter* mSplitter;
    QStackedWidget* mDetail;
    StateView* mEmptyState;
    QListWidget* List_ = nullptr;
    QLabel* Message_ = nullptr;
    QWidget* Wave_ = nullptr;
    QLineEdit* mId;
    QLineEdit* mBus;
    QLineEdit* mGroup;
    QLineEdit* mSources;
    QLineEdit* mLoopBegin;
    QLineEdit* mLoopEnd;
    QSpinBox* mPriority;
    QSpinBox* mCooldown;
    QDoubleSpinBox* mGain;
    QDoubleSpinBox* mRate;
    QDoubleSpinBox* mMinimumDistance;
    QDoubleSpinBox* mMaximumDistance;
    QCheckBox* mLoop;
    QCheckBox* mSpatial;
    QCheckBox* mSuppress;
};
} // namespace ludus::editor
