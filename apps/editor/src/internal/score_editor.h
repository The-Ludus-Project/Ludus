#pragma once
#include <QJsonObject>
#include <QList>
#include <QWidget>
#include <ludus/foundation/base/core.h>

QT_BEGIN_NAMESPACE
class QComboBox;
class QLabel;
class QListWidget;
class QListWidgetItem;
class QPushButton;
class QSlider;
class QVBoxLayout;
QT_END_NAMESPACE

namespace ludus::editor
{
class AudioPreview;
/// GUI-owned score history. Audition runs are immutable snapshots outside the edit stack.
class ScoreEditor final : public QWidget
{
    Q_OBJECT
public:
    explicit ScoreEditor(AudioPreview* preview, QWidget* parent);
    [[nodiscard]] static QByteArray MakeScore(const QByteArray& id, const QString& source, foundation::int32 end);
    void Open(const QString& root, const QByteArray& json);
    void Discard();
    void MarkSaved();
    [[nodiscard]] QByteArray Document() const;
    void Stop();
Q_SIGNALS:
    void Changed(bool isDirty);

private:
    struct Revision final
    {
        QJsonObject Score;
        foundation::uint64 Number = 0;
    };
    void refresh();
    void editProperties();
    void editDocument();
    void apply(const QJsonObject& candidate);
    void audition(bool shouldFollowCue);
    [[nodiscard]] QListWidgetItem* playingItem() const;
    void showRun(foundation::uint64 run, const QString& message, bool isPreparing = false);
    void followResult();
    void findResult();
    void resetChoice();
    [[nodiscard]] QJsonObject alternative() const;
    [[nodiscard]] bool validate(const QByteArray& json, QString& outReason) const;
    [[nodiscard]] const Revision& current() const;
    AudioPreview* mPreview;
    QString mRoot;
    Revision mSaved;
    QList<Revision> mHistory;
    qsizetype mIndex = 0;
    foundation::uint64 mRevision = 0;
    foundation::uint64 mRun = 0;
    foundation::uint64 mPlaying = 0;
    bool mIsPreparing = false;
    QLabel* mSummary;
    QLabel* mMessage;
    QComboBox* mProperty;
    QComboBox* mCue;
    QComboBox* mChoice;
    QComboBox* mTiming;
    QSlider* mIntensity;
    QPushButton* mUndo;
    QPushButton* mRedo;
    QPushButton* mApply;
    QPushButton* mAudition;
    QListWidget* mEvidence;
    QVBoxLayout* mControls;
};
} // namespace ludus::editor
