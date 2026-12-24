#pragma once

// Modal editors of the Logic window (RV4). Each one describes a single edit for `render-graph edit-callbacks`, which
// validates it and changes the project. A rejected edit stays in its dialog with the reason and the repair.

#include <ludus/foundation/base/types.h>

#include <QDialog>
#include <QJsonArray>
#include <QJsonObject>
#include <QString>

QT_BEGIN_NAMESPACE
class QCheckBox;
class QComboBox;
class QFormLayout;
class QLabel;
class QLineEdit;
class QPushButton;
class QTableWidget;
class QVBoxLayout;
QT_END_NAMESPACE

namespace ludus::editor
{
/// Readable name of a cadence that ludus.render-scripts.json stores, such as InputsChanged.
[[nodiscard]] QString DescribeRenderCallbackCadence(const QString& cadence);

/// Shared behavior: the owner validates Submitted, then calls ShowError or accept().
class RenderCallbackEditDialog : public QDialog
{
    Q_OBJECT
public:
    /// Show why the edit was rejected and let the author change it.
    void ShowError(const QString& message);
    [[nodiscard]] QString GetError() const;
    /// Emit Submitted with the current fields, as the accept button does.
    void Submit();

Q_SIGNALS:
    void Submitted(const QJsonObject& edit);

protected:
    RenderCallbackEditDialog(const QString& acceptText, QWidget* parentOrNull);
    /// The edit the fields describe. False with an error shown when a field cannot form one.
    [[nodiscard]] virtual bool makeEdit(QJsonObject& outEdit) = 0;
    /// Fields go above the error and the buttons.
    [[nodiscard]] QFormLayout& getForm() noexcept
    {
        return *mForm;
    }
    void addWide(QWidget* widget);

private:
    QVBoxLayout* mLayout;
    QFormLayout* mForm;
    QLabel* mError;
    QPushButton* mAccept;
};

/// New C++ callback, or the inputs, outputs and cadence of an existing one.
class RenderCallbackDialog final : public RenderCallbackEditDialog
{
    Q_OBJECT
public:
    /// @param description The callbacks object of `render-graph describe-callbacks`.
    /// @param target Kind, path, graph and configuration for a new callback.
    /// @param callback Existing callback ID, or empty for a new one.
    RenderCallbackDialog(const QJsonObject& description,
                         const QJsonObject& target,
                         const QString& callback,
                         QWidget* parentOrNull);

protected:
    [[nodiscard]] bool makeEdit(QJsonObject& outEdit) override;

private:
    void addVariable(const QString& id, const QString& type, const QString& access);
    void addOutput();

    QJsonObject mTarget;
    QString mCallback;
    QLineEdit* mId;
    QLineEdit* mSource;
    QComboBox* mCadence;
    QComboBox* mBuilds;
    QCheckBox* mExampleOrNull = nullptr;
    QTableWidget* mAccess;
    QTableWidget* mOutputs;
};

/// One Editor-owned variable declaration.
class RenderVariableDialog final : public RenderCallbackEditDialog
{
    Q_OBJECT
public:
    /// @param variable A Project-owned row of describe-callbacks to change, or an empty object for a new variable.
    RenderVariableDialog(const QJsonObject& description, const QJsonObject& variable, QWidget* parentOrNull);

protected:
    [[nodiscard]] bool makeEdit(QJsonObject& outEdit) override;

private:
    QJsonObject mVariable;
    QLineEdit* mId;
    QLineEdit* mName;
    QLineEdit* mNamespace;
    QComboBox* mType;
    QComboBox* mScope;
    QLineEdit* mUnit;
    QLineEdit* mDefault;
    QLineEdit* mMinimum;
    QLineEdit* mMaximum;
};
} // namespace ludus::editor
