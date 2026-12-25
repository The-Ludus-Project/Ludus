#pragma once

// Forms of the Variables view (RV3). Each stays open, with the reason, until its edit is accepted.

#include <ludus/foundation/base/types.h>

#include "internal/render_logic_actions.h"

#include <QDialog>
#include <QJsonArray>
#include <QString>
#include <QStringList>
#include <QVector>

QT_BEGIN_NAMESPACE
class QCheckBox;
class QComboBox;
class QFormLayout;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QSpinBox;
QT_END_NAMESPACE

namespace ludus::editor
{
/// Declares or changes one variable. The scope choice says how many values exist and when they reset.
class RenderLogicVariableDialog final : public QDialog
{
    Q_OBJECT
public:
    /// inoutActions must outlive the dialog.
    /// @param variable Preset of a new variable, or the edited one.
    RenderLogicVariableDialog(RenderLogicActions& inoutActions,
                              const RenderVariable& variable,
                              bool isEditing,
                              QWidget* parentOrNull);

    void FocusName();
    /// ID of the accepted variable.
    [[nodiscard]] const QString& GetVariable() const noexcept
    {
        return mVariable.Id;
    }
    void accept() override;

private:
    void refreshSource();
    void refreshSummary();
    [[nodiscard]] bool read(RenderVariable& outVariable, QString& outError) const;

    RenderLogicActions& mActions;
    RenderVariable mVariable;
    bool mIsEditing;
    QVector<RenderLogicField> mFields;
    QVector<RenderLogicEntityField> mFieldValues;
    QStringList mCarried;
    QFormLayout* mForm;
    QLineEdit* mName;
    QLineEdit* mNamespace;
    QComboBox* mSource;
    QComboBox* mField;
    QComboBox* mCarry;
    QCheckBox* mReset;
    QComboBox* mType;
    QComboBox* mScope;
    QLineEdit* mUnit;
    QLineEdit* mDefault;
    QLineEdit* mMinimum;
    QLineEdit* mMaximum;
    QLabel* mSummary;
    QLabel* mError;
};

/// Adds one event from the catalog, with a new variable for its result when wanted.
class RenderEventDialog final : public QDialog
{
    Q_OBJECT
public:
    /// inoutActions must outlive the dialog.
    RenderEventDialog(RenderLogicActions& inoutActions, const RenderEventPreset& preset, QWidget* parentOrNull);

    [[nodiscard]] const QString& GetEvent() const noexcept
    {
        return mId;
    }
    void accept() override;

private:
    void refreshCandidates();
    void refreshForm();
    void refreshSummary();
    void showError(const QString& message);
    [[nodiscard]] const RenderLogicOperation& getOperation() const;
    /// Graph value the event binds, or null.
    [[nodiscard]] const RenderScriptCandidate* selectedCandidateOrNull() const;
    [[nodiscard]] QStringList getReads() const;
    [[nodiscard]] QString getProposedId() const;
    [[nodiscard]] QString getTrigger() const;
    [[nodiscard]] bool commit(QString& outError);

    RenderLogicActions& mActions;
    RenderEventPreset mPreset;
    QString mId;
    QVector<RenderVariable> mVariables;
    QVector<RenderEvent> mEvents;
    QVector<RenderScriptCandidate> mCandidates;
    QFormLayout* mForm;
    QLabel* mStatus;
    QComboBox* mOperation;
    QComboBox* mResult;
    QListWidget* mReads;
    QComboBox* mFirst;
    QComboBox* mSecond;
    QComboBox* mSupplied;
    QComboBox* mInput;
    QComboBox* mFieldType;
    QSpinBox* mCount;
    QComboBox* mOutput;
    QLineEdit* mNewName;
    QComboBox* mNewScope;
    QLabel* mNewScopeText;
    QComboBox* mTrigger;
    QLineEdit* mName;
    QComboBox* mTargets;
    QCheckBox* mDevelopment;
    QLabel* mSummary;
    QLabel* mError;
    QPushButton* mAccept;
    bool mIsNameEdited = false;
    bool mIsTriggerEdited = false;
    bool mIsRefreshing = false;
};

/// Changes when an event without endpoints runs and which sources wake it.
class RenderTriggerDialog final : public QDialog
{
    Q_OBJECT
public:
    /// inoutActions must outlive the dialog.
    RenderTriggerDialog(RenderLogicActions& inoutActions, const RenderEvent& event, QWidget* parentOrNull);

    void accept() override;

private:
    void refreshWatches();
    void refreshDetails();
    void addWatch();

    RenderLogicActions& mActions;
    RenderEvent mEvent;
    QFormLayout* mForm;
    QComboBox* mTrigger;
    QListWidget* mWatches;
    QComboBox* mWatched;
    QComboBox* mDetail;
    QPushButton* mAdd;
    QPushButton* mRemove;
    QComboBox* mTargets;
    QCheckBox* mDevelopment;
    QLabel* mSummary;
    QLabel* mError;
};
} // namespace ludus::editor
