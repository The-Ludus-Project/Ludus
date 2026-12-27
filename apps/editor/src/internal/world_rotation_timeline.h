#pragma once

#include <ludus/content/sequence_content/sequence_content.h>

#include <QByteArray>
#include <QJsonArray>
#include <QJsonObject>
#include <QSet>
#include <QString>
#include <QUndoStack>
#include <QWidget>

class QComboBox;
class QLabel;
class QPushButton;
class QLineEdit;
class QSlider;

namespace ludus::editor
{
class PreviewViewport;
class RenderPreview;
class WorldDocument;

/// A validated editor sequence source and its authored bindings.
struct EditorSequenceSource final
{
    QByteArray Bytes;
    content::sequence_content::SequenceDocument Document;
};

class WorldRotationTimeline final : public QWidget
{
    Q_OBJECT

public:
    explicit WorldRotationTimeline(QWidget* parent);

    void SetWorld(const WorldDocument& world,
                  const QString& path,
                  const QString& root,
                  PreviewViewport& inoutViewport,
                  RenderPreview& inoutPreview,
                  const QString& selected,
                  bool canEdit);
    void StopPreview();
    [[nodiscard]] bool IsPreviewing() const noexcept;
    [[nodiscard]] bool ConfirmDiscard();
    /// Read and validate an editable project sequence before changing the active World or timeline.
    [[nodiscard]] static bool
    ReadProjectSequence(const QString& root, const QString& path, EditorSequenceSource& outSource, QString& outError);
    [[nodiscard]] bool IsForCurrentWorld(const EditorSequenceSource& source) const;
    [[nodiscard]] bool OpenSequence(const QString& path, const EditorSequenceSource& source);
    void CreateSequence();
    [[nodiscard]] bool SaveSequence(const QString& path);
    void StageRotation(const QString& entity, const QJsonObject& placement);
    void UpdateGesture(const QString& entity, const QJsonArray& degrees);

Q_SIGNALS:
    void BrowseSequencesRequested();
    void SequenceSaved(const QString& path);

private:
    [[nodiscard]] bool rebindSequence(const QString& path, const EditorSequenceSource& source, QByteArray& outSource);
    void keyRotation();
    [[nodiscard]] bool canEditRotation(const QString& entity) const;
    [[nodiscard]] bool saveSequence();
    void showStatus(const QString& message);
    void refreshControls();
    void refreshKeys();
    void restoreSource(const QByteArray& source);
    void preparePreview();
    void refreshBinding();
    void seek(foundation::uint64 tick);
    void samplePreview();
    void applyRotation(foundation::math::Quaternion rotationMesh);
    [[nodiscard]] bool tryReadWorldReference(bool shouldPin,
                                             gameplay::sequencer::SequenceWorldReference& outWorld) const;
    [[nodiscard]] bool matchesWorld(const gameplay::sequencer::SequenceWorldReference& expected,
                                    gameplay::sequencer::SequenceWorldReference& outWorld) const;
    [[nodiscard]] bool canBindSelection() const;
    void startPreview();

    const WorldDocument* mWorldOrNull = nullptr;
    PreviewViewport* mViewportOrNull = nullptr;
    RenderPreview* mPreviewOrNull = nullptr;
    QString mWorldPath;
    QString mProjectRoot;
    QString mSelected;
    QString mSequencePath;
    QString mBoundEntity;
    QJsonObject mBoundPlacement;
    QJsonArray mStagedRotation;
    QSet<QString> mAffectedEntities;
    gameplay::sequencer::SequenceWorldReference mPreviewWorld;
    QUndoStack mHistory;
    content::sequence_content::SequenceDocument mSequence;
    gameplay::sequencer::PreparedSequencePlan mPlan;
    QByteArray mSource;
    foundation::uint64 mPlayheadTick = 0;
    foundation::uint64 mSliderStepTicks = 1;
    bool mHasSequence = false;
    bool mIsPreviewing = false;
    bool mCanEdit = false;
    bool mHasGesture = false;

    QPushButton* mNew;
    QPushButton* mOpen;
    QPushButton* mSave;
    QPushButton* mPreview;
    QPushButton* mKey;
    QComboBox* mKeys;
    QSlider* mScrubber;
    QLineEdit* mTick;
    QLabel* mStatus;
};
} // namespace ludus::editor
