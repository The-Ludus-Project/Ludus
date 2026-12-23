#pragma once

#include <ludus/foundation/base/types.h>

#include "design_tokens.h"
#include "internal/code_change_markers.h"

#include <QColor>
#include <QList>
#include <QPalette>
#include <QWidget>

QT_BEGIN_NAMESPACE
class QHelpEvent;
class QMouseEvent;
class QPaintEvent;
QT_END_NAMESPACE

namespace ludus::editor
{
class CodeEditor;

/// Marker category drawn in the overview ruler (CE07, CE18, CE19, CE26).
struct CodeOverviewDiagnostic final
{
    foundation::int32 Line = 0;
    bool IsError = false;
    bool IsCurrent = true;
    bool IsAnalysis = false;
};

/// Viewport line span and caret rendered in the overview ruler (0-based line indices).
struct CodeOverviewViewportState final
{
    foundation::int32 CaretLine = 0;
    foundation::int32 FirstVisibleLine = 0;
    foundation::int32 LastVisibleLine = 0;
    foundation::int32 TotalLines = 1;
};

/// Slim vertical overview ruler mounted beside the right edge of CodeEditor.
/// Displays change markers, find matches, breakpoints, diagnostics, the caret
/// line, and the visible viewport band at each marker's true document line
/// (even when collapsed inside a fold, CE26). Clicking jumps to that line.
/// GUI thread only; repaints on demand with zero timers or polling.
class CodeOverviewRuler final : public QWidget
{
    Q_OBJECT
public:
    /// Fixed logical width of the overview ruler in pixels.
    static constexpr foundation::int32 RULER_WIDTH = 12;

    explicit CodeOverviewRuler(CodeEditor* editor);

    /// Update the diagnostic markers shown in the ruler.
    void SetDiagnostics(const QList<CodeOverviewDiagnostic>& diagnostics);
    /// Update the 0-based find-match line numbers shown in the ruler.
    void SetFindMatchLines(const QList<foundation::int32>& lines);
    /// Update the Git change hunks shown in the ruler.
    void SetChangeHunks(const QList<CodeChangeHunk>& hunks);
    /// Update the 0-based breakpoint line numbers shown in the ruler.
    void SetBreakpointLines(const QList<foundation::int32>& lines);
    /// Update the 0-based caret line, visible viewport range and total line count.
    void SetViewportState(const CodeOverviewViewportState& state);

    [[nodiscard]] foundation::int32 GetChangeHunkCount() const noexcept
    {
        return static_cast<foundation::int32>(mChanges.size());
    }
    [[nodiscard]] foundation::int32 GetFindMatchLineCount() const noexcept
    {
        return static_cast<foundation::int32>(mFindMatchLines.size());
    }
    [[nodiscard]] foundation::int32 GetDiagnosticCount() const noexcept
    {
        return static_cast<foundation::int32>(mDiagnostics.size());
    }

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    bool event(QEvent* event) override;

private:
    [[nodiscard]] foundation::int32 lineToY(foundation::int32 line) const noexcept;
    [[nodiscard]] foundation::int32 yToLine(foundation::int32 y) const noexcept;
    void updateAccessibleSummary();

    CodeEditor* mEditor;
    QList<CodeOverviewDiagnostic> mDiagnostics;
    QList<foundation::int32> mFindMatchLines;
    QList<CodeChangeHunk> mChanges;
    QList<foundation::int32> mBreakpointLines;
    foundation::int32 mCaretLine = 0;
    foundation::int32 mFirstVisibleLine = 0;
    foundation::int32 mLastVisibleLine = 0;
    foundation::int32 mTotalLines = 1;
};
/// Resolve a design-token color for `palette` without linking editor preference storage.
[[nodiscard]] QColor ResolveCodeThemeColour(const QPalette& palette, design::ThemeColour role);
} // namespace ludus::editor
