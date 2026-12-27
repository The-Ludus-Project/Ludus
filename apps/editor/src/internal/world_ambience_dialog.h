#pragma once

#include <QDialog>
#include <QJsonObject>
#include <QString>
#include <QStringList>

#include <QtGlobal>

QT_BEGIN_NAMESPACE
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QSpinBox;
QT_END_NAMESPACE

namespace ludus::editor
{
/// World Ambience dialog: choose a looping music ID saved in Audio content (or None for silence), its gain, fade and
/// scope. An empty Music ID removes the "ambience" object.
class WorldAmbienceDialog final : public QDialog
{
    Q_OBJECT
public:
    /// @param binding The World's current "ambience" object, or empty for silence.
    /// @param musicIds Music resource IDs offered by the picker, in display order.
    WorldAmbienceDialog(const QJsonObject& binding, const QStringList& musicIds, QWidget* parentOrNull);

    /// Music ID currently chosen or typed; empty for None (silence).
    [[nodiscard]] QString GetMusicId() const;
    /// Show the Music ID as if the user chose or typed it; empty selects None (silence).
    void SetMusicId(const QString& id);
    /// Candidate World draft after OK: inserts the chosen binding, or removes "ambience" for silence.
    [[nodiscard]] QJsonObject ApplyTo(const QJsonObject& original) const;
    /// Show a refusal (for example a validation error) inside the dialog.
    void ShowProblem(const QString& text);

private:
    [[nodiscard]] QString GetMusicIdAt(int index) const;

    QJsonObject mBinding;
    QComboBox* mMusicOrNull = nullptr;
    QDoubleSpinBox* mGainOrNull = nullptr;
    QSpinBox* mFadeOrNull = nullptr;
    QComboBox* mScopeOrNull = nullptr;
    QLabel* mProblemOrNull = nullptr;
    double mInitialGain = 1.0;
};
} // namespace ludus::editor
