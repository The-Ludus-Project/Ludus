#pragma once
#include "world_strip.h"

#include <QWidget>
#include <ludus/foundation/base/compiler.h>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;

namespace ludus::editor
{
/// Inspector for an accepted construction. Only the workspace can commit its candidates.
class WorldStripPanel final : public QWidget
{
    Q_OBJECT
public:
    WorldStripPanel(QWidget& inoutParent,
                    const QJsonObject& screen,
                    const StripSelection& selection,
                    foundation::uint64 revision);
    [[nodiscard]] LUDUS_INLINE const StripSelection& GetSelection() const noexcept
    {
        return mSelection;
    }
    [[nodiscard]] LUDUS_INLINE const ScreenGuides& GetGuides() const noexcept
    {
        return mGuides;
    }
    [[nodiscard]] LUDUS_INLINE const QJsonObject& GetScreen() const noexcept
    {
        return mScreen;
    }
    void ShowError(const QString& message);
    void SelectBoundary(const QString& key);
Q_SIGNALS:
    void SelectionChanged();
    void ScreenRequested(const QJsonObject& screen, foundation::int32 selected);

private:
    void selectNode(foundation::int32 id);
    void submitFields();
    void editNodes(StripAction action);
    void confirmEdit(const QString& question, const QString& action, const QJsonObject& screen, foundation::int32 id);
    void request(const QJsonObject& screen, foundation::int32 id);
    QJsonObject mScreen;
    StripSelection mSelection;
    ScreenGuides mGuides;
    foundation::uint64 mRevision;
    QLabel* mMessage;
    QComboBox* mNodesOrNull = nullptr;
    QComboBox* mBoundariesOrNull = nullptr;
    QLineEdit* mCentreOrNull = nullptr;
    QLineEdit* mCentreVOrNull = nullptr;
    QLineEdit* mHeightOrNull = nullptr;
    QLineEdit* mRotationOrNull = nullptr;
    QLineEdit* mWidthOrNull = nullptr;
    QLineEdit* mPitchOrNull = nullptr;
    QLineEdit* mCountOrNull = nullptr;
    QLineEdit* mAngleOrNull = nullptr;
    QCheckBox* mOnlySelectedOrNull = nullptr;
    QCheckBox* mCentredOrNull = nullptr;
    QCheckBox* mStrictOrNull = nullptr;
    QPushButton* mArrayOrNull = nullptr;
    QPushButton* mToggleOrNull = nullptr;
    QPushButton* mDuplicateOrNull = nullptr;
    QPushButton* mRemoveOrNull = nullptr;
    QLabel* mGapOrNull = nullptr;
    QLabel* mOwnerOrNull = nullptr;
};
} // namespace ludus::editor
