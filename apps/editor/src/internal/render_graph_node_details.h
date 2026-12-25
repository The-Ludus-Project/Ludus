#pragma once

#include <QDialog>
#include <QString>

QT_BEGIN_NAMESPACE
class QFormLayout;
class QLabel;
class QScrollArea;
QT_END_NAMESPACE

namespace ludus::editor
{
/// Owns the modal detail surface and its control lifetime, part selection and diagnostic focus.
/// Borrows no document or workspace state. PopulateRequested is synchronous; the caller supplies
/// shared field controls and handles their document edits. GUI thread only.
class RenderGraphNodeDetails final : public QDialog
{
    Q_OBJECT
public:
    explicit RenderGraphNodeDetails(QWidget* parentOrNull = nullptr);
    /// Replace fields while preserving the selected pipeline part; retired controls stop emitting.
    void Refresh(const QString& title, const QString& path);
    /// Show a selectable failure and repair instruction above the fields; empty text clears it.
    void ShowError(const QString& message);
    /// True when an originating control belongs to the current detail fields.
    [[nodiscard]] bool ContainsControl(const QWidget* controlOrNull) const;
    /// Reveal and mark a field from a validator diagnostic; unknown fields leave focus unchanged.
    void RevealDiagnostic(const QString& field, const QString& description);
    /// Focus a field that the user asked to edit, without marking it as a problem.
    /// @return Its control, or null when these fields have none by that name.
    QWidget* RevealField(const QString& field);
Q_SIGNALS:
    /// Fill the supplied nonnull form and parent with document-driven field controls.
    void PopulateRequested(QFormLayout* outFields, QWidget* parent);

private:
    void fitHeightToFields(const QWidget& fields);
    // Retired controls stay owned but outside live field lookups until deferred deletion.
    QWidget mRetiredFields;
    QScrollArea* mScroll;
    QLabel* mPath;
    QLabel* mError;
};
} // namespace ludus::editor
