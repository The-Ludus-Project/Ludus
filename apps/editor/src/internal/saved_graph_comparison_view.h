#pragma once

#include <QString>
#include <QWidget>

namespace ludus::editor
{
/// Modeless overview of a saved Compare graphs or rendering experiment result manifest (`comparison.json`).
/// Reads both legacy v1 comparison manifests and v2 experiment manifests without rebuilding or requiring a GPU.
class SavedGraphComparisonView final : public QWidget
{
    Q_OBJECT
public:
    explicit SavedGraphComparisonView(QWidget* parentOrNull = nullptr);

Q_SIGNALS:
    /// Emitted when the user asks to repeat one row from a saved experiment manifest into a new result directory.
    void RepeatRowRequested(const QString& manifestPath, const QString& rowId);
};

/// Read a Compare graphs or rendering experiment manifest and create a modeless overview of its saved images,
/// provenance, timings, verdicts and metrics. The caller owns the returned window through parentOrNull or by
/// closing it. Failure reports outError.
[[nodiscard]] SavedGraphComparisonView* CreateSavedGraphComparisonView(const QString& manifestPath,
                                                                       QWidget* parentOrNull,
                                                                       QString& outError,
                                                                       bool canRepeatRows = false);

/// Choose a saved Compare graphs or experiment manifest and show its overview. The optional directory starts the
/// picker. Returns the opened viewer when accepted, or nullptr if cancelled or unreadable.
SavedGraphComparisonView*
OpenSavedGraphComparison(QWidget& inoutParent, const QString& directory, bool canRepeatRows = false);
} // namespace ludus::editor
