#include "internal/code_overview_ruler.h"

#include <ludus/foundation/base/core.h>

#include "design_tokens.h"
#include "internal/code_editor.h"
#include "internal/code_syntax_highlighter.h"

#include <QColor>
#include <QHelpEvent>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QPolygonF>
#include <QStringList>
#include <QToolTip>

namespace ludus::editor
{
namespace
{
using namespace foundation;

constexpr int32 CHANGE_LANE_X = 1;
constexpr int32 CHANGE_LANE_WIDTH = 3;
constexpr int32 FIND_LANE_X = 5;
constexpr int32 FIND_LANE_WIDTH = 3;
constexpr int32 DIAGNOSTIC_LANE_X = 8;
constexpr int32 DIAGNOSTIC_LANE_WIDTH = 4;
constexpr int32 MIN_MARK_HEIGHT = 2;
constexpr int32 DELETED_HALF_HEIGHT = 3;
constexpr int32 VIEWPORT_BAND_ALPHA = 28;
constexpr int32 CARET_LINE_ALPHA = 170;
constexpr int32 TOOLTIP_LINE_TOLERANCE = 4;
} // namespace

QColor ResolveCodeThemeColour(const QPalette& palette, design::ThemeColour role)
{
    const bool isDark = IsLightCodePalette(palette) == false;
    const QColor normalPanel = QColor::fromRgb(design::GetThemeArgb(design::ThemeColour::SurfacePanel, isDark, false));
    const QColor contrastPanel = QColor::fromRgb(design::GetThemeArgb(design::ThemeColour::SurfacePanel, isDark, true));
    const QColor contrastText = QColor::fromRgb(design::GetThemeArgb(design::ThemeColour::TextPrimary, isDark, true));
    const bool isHighContrast = palette.color(QPalette::Base) == contrastPanel &&
                                (contrastPanel != normalPanel || palette.color(QPalette::Text) == contrastText);
    return QColor::fromRgb(design::GetThemeArgb(role, isDark, isHighContrast));
}

CodeOverviewRuler::CodeOverviewRuler(CodeEditor* editor) : QWidget(editor), mEditor(editor)
{
    LUDUS_ASSERT(editor != nullptr);
    setObjectName(QStringLiteral("codeEditorOverviewRuler"));
    setAccessibleName(QStringLiteral("Overview ruler"));
    setCursor(Qt::PointingHandCursor);
    setFixedWidth(RULER_WIDTH);
    updateAccessibleSummary();
}

void CodeOverviewRuler::SetDiagnostics(const QList<CodeOverviewDiagnostic>& diagnostics)
{
    mDiagnostics = diagnostics;
    updateAccessibleSummary();
    update();
}

void CodeOverviewRuler::SetFindMatchLines(const QList<foundation::int32>& lines)
{
    if (mFindMatchLines != lines)
    {
        mFindMatchLines = lines;
        updateAccessibleSummary();
        update();
    }
}

void CodeOverviewRuler::SetChangeHunks(const QList<CodeChangeHunk>& hunks)
{
    if (mChanges != hunks)
    {
        mChanges = hunks;
        updateAccessibleSummary();
        update();
    }
}

void CodeOverviewRuler::SetBreakpointLines(const QList<foundation::int32>& lines)
{
    if (mBreakpointLines != lines)
    {
        mBreakpointLines = lines;
        updateAccessibleSummary();
        update();
    }
}

void CodeOverviewRuler::SetViewportState(int32 caretLine,
                                         int32 firstVisibleLine,
                                         int32 lastVisibleLine,
                                         int32 totalLines)
{
    const int32 safeTotal = qMax(1, totalLines);
    if (mCaretLine == caretLine && mFirstVisibleLine == firstVisibleLine && mLastVisibleLine == lastVisibleLine &&
        mTotalLines == safeTotal)
    {
        return;
    }
    mCaretLine = caretLine;
    mFirstVisibleLine = firstVisibleLine;
    mLastVisibleLine = lastVisibleLine;
    mTotalLines = safeTotal;
    update();
}

int32 CodeOverviewRuler::lineToY(int32 line) const noexcept
{
    const int32 h = height();
    if (h <= 0 || mTotalLines <= 1)
    {
        return 0;
    }
    const int32 clamped = qBound(0, line, mTotalLines - 1);
    return static_cast<int32>(static_cast<int64>(clamped) * qMax(0, h - MIN_MARK_HEIGHT) / (mTotalLines - 1));
}

int32 CodeOverviewRuler::yToLine(int32 y) const noexcept
{
    const int32 h = qMax(1, height());
    const int32 clamped = qBound(0, y, h - 1);
    return static_cast<int32>(static_cast<int64>(clamped) * (mTotalLines - 1) / h);
}

void CodeOverviewRuler::updateAccessibleSummary()
{
    int32 errors = 0;
    int32 warnings = 0;
    for (const CodeOverviewDiagnostic& diagnostic : mDiagnostics)
    {
        if (diagnostic.IsError == true)
        {
            ++errors;
        }
        else
        {
            ++warnings;
        }
    }
    QStringList parts;
    if (errors > 0)
    {
        parts.append(errors == 1 ? QStringLiteral("1 error") : QStringLiteral("%1 errors").arg(errors));
    }
    if (warnings > 0)
    {
        parts.append(warnings == 1 ? QStringLiteral("1 warning") : QStringLiteral("%1 warnings").arg(warnings));
    }
    if (mChanges.isEmpty() == false)
    {
        parts.append(mChanges.size() == 1 ? QStringLiteral("1 change")
                                          : QStringLiteral("%1 changes").arg(mChanges.size()));
    }
    if (mFindMatchLines.isEmpty() == false)
    {
        parts.append(mFindMatchLines.size() == 1 ? QStringLiteral("1 find match")
                                                 : QStringLiteral("%1 find matches").arg(mFindMatchLines.size()));
    }
    if (mBreakpointLines.isEmpty() == false)
    {
        parts.append(mBreakpointLines.size() == 1 ? QStringLiteral("1 breakpoint")
                                                  : QStringLiteral("%1 breakpoints").arg(mBreakpointLines.size()));
    }
    setAccessibleDescription(parts.isEmpty() == true ? QStringLiteral("No markers") : parts.join(QStringLiteral(", ")));
}

void CodeOverviewRuler::paintEvent(QPaintEvent* event)
{
    QPainter painter(this);
    const QPalette currentPalette = mEditor->palette();
    painter.fillRect(event->rect(), ResolveCodeThemeColour(currentPalette, design::ThemeColour::SurfacePanel));
    // Visible viewport band.
    const int32 bandTop = lineToY(mFirstVisibleLine);
    const int32 bandBottom = lineToY(mLastVisibleLine) + MIN_MARK_HEIGHT;
    QColor bandColor = ResolveCodeThemeColour(currentPalette, design::ThemeColour::TextPrimary);
    bandColor.setAlpha(VIEWPORT_BAND_ALPHA);
    painter.fillRect(QRect(0, bandTop, width(), qMax(MIN_MARK_HEIGHT, bandBottom - bandTop)), bandColor);

    // Git change markers (left lane): distinct shapes + colors (CE18, CE19).
    for (const CodeChangeHunk& hunk : mChanges)
    {
        if (hunk.Kind == CodeChangeKind::Deleted)
        {
            const int32 anchorY = lineToY(hunk.IsAfterLastLine == true ? hunk.Line + 1 : hunk.Line);
            const QColor deletedColor = ResolveCodeThemeColour(currentPalette, design::ThemeColour::DiffDeleted);
            QPolygonF triangle;
            triangle << QPointF(CHANGE_LANE_X, anchorY - DELETED_HALF_HEIGHT)
                     << QPointF(CHANGE_LANE_X + CHANGE_LANE_WIDTH + 1, anchorY)
                     << QPointF(CHANGE_LANE_X, anchorY + DELETED_HALF_HEIGHT);
            painter.setPen(Qt::NoPen);
            painter.setBrush(deletedColor);
            painter.drawPolygon(triangle);
            continue;
        }
        const int32 topY = lineToY(hunk.Line);
        const int32 endLine = hunk.Line + qMax(1, hunk.LineCount) - 1;
        const int32 markHeight = qMax(MIN_MARK_HEIGHT, lineToY(endLine) - topY + MIN_MARK_HEIGHT);
        const QRect rect(CHANGE_LANE_X, topY, CHANGE_LANE_WIDTH, markHeight);
        if (hunk.Kind == CodeChangeKind::Added)
        {
            painter.fillRect(rect, ResolveCodeThemeColour(currentPalette, design::ThemeColour::DiffAdded));
        }
        else
        {
            // Modified: outlined bar so it stays distinguishable from solid Added bars.
            const QColor modifiedColor = ResolveCodeThemeColour(currentPalette, design::ThemeColour::DiffModified);
            painter.setBrush(Qt::NoBrush);
            painter.setPen(modifiedColor);
            painter.drawRect(rect.adjusted(0, 0, -1, -1));
        }
    }

    // Find matches (center lane).
    const QColor findColor = ResolveCodeThemeColour(currentPalette, design::ThemeColour::AccentPrimary);
    for (const int32 line : mFindMatchLines)
    {
        painter.fillRect(QRect(FIND_LANE_X, lineToY(line), FIND_LANE_WIDTH, MIN_MARK_HEIGHT), findColor);
    }

    // Breakpoints (center circular dot).
    const QColor breakpointColor = ResolveCodeThemeColour(currentPalette, design::ThemeColour::StatusDanger);
    painter.setPen(Qt::NoPen);
    painter.setBrush(breakpointColor);
    for (const int32 line : mBreakpointLines)
    {
        const int32 y = lineToY(line);
        painter.drawEllipse(QPointF(FIND_LANE_X + FIND_LANE_WIDTH * 0.5, y + 1), 2.0, 2.0);
    }

    // Diagnostics (right lane): Error = filled bar; Warning = upward triangle (CE19).
    for (const CodeOverviewDiagnostic& diagnostic : mDiagnostics)
    {
        const int32 y = lineToY(diagnostic.Line);
        const QColor color = ResolveCodeThemeColour(currentPalette,
                                                    diagnostic.IsError == true ? design::ThemeColour::StatusDanger
                                                                               : design::ThemeColour::StatusWarning);
        const bool isSolid = diagnostic.IsCurrent == true && diagnostic.IsAnalysis == false;
        painter.setPen(isSolid == true ? QPen(Qt::NoPen) : QPen(color, 1));
        painter.setBrush(isSolid == true ? QBrush(color) : QBrush(Qt::NoBrush));
        if (diagnostic.IsError == true)
        {
            painter.drawRect(QRect(DIAGNOSTIC_LANE_X, y, DIAGNOSTIC_LANE_WIDTH, MIN_MARK_HEIGHT + 1));
        }
        else
        {
            QPolygonF warning;
            warning << QPointF(DIAGNOSTIC_LANE_X + DIAGNOSTIC_LANE_WIDTH * 0.5, y)
                    << QPointF(DIAGNOSTIC_LANE_X + DIAGNOSTIC_LANE_WIDTH, y + MIN_MARK_HEIGHT + 1)
                    << QPointF(DIAGNOSTIC_LANE_X, y + MIN_MARK_HEIGHT + 1);
            painter.drawPolygon(warning);
        }
    }

    // Caret line hairline across the full ruler width.
    QColor caretColor = ResolveCodeThemeColour(currentPalette, design::ThemeColour::TextPrimary);
    caretColor.setAlpha(CARET_LINE_ALPHA);
    painter.fillRect(QRect(0, lineToY(mCaretLine), width(), 1), caretColor);
}

void CodeOverviewRuler::mousePressEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton)
    {
        const int32 line = yToLine(event->position().toPoint().y());
        mEditor->GoToLine(line + 1);
        event->accept();
        return;
    }
    QWidget::mousePressEvent(event);
}

bool CodeOverviewRuler::event(QEvent* event)
{
    if (event->type() == QEvent::ToolTip)
    {
        const QHelpEvent* help = static_cast<QHelpEvent*>(event);
        const int32 y = help->pos().y();
        const int32 line = yToLine(y);
        QStringList labels;
        for (const CodeOverviewDiagnostic& diagnostic : mDiagnostics)
        {
            if (qAbs(lineToY(diagnostic.Line) - y) <= TOOLTIP_LINE_TOLERANCE)
            {
                labels.append(diagnostic.IsError == true ? QStringLiteral("Error") : QStringLiteral("Warning"));
                break;
            }
        }
        for (const CodeChangeHunk& hunk : mChanges)
        {
            const int32 topY = lineToY(hunk.Line);
            const int32 bottomY = lineToY(hunk.Line + qMax(1, hunk.LineCount) - 1);
            if (y >= topY - TOOLTIP_LINE_TOLERANCE && y <= bottomY + TOOLTIP_LINE_TOLERANCE)
            {
                labels.append(DescribeCodeChangeKind(hunk.Kind));
                break;
            }
        }
        for (const int32 matchLine : mFindMatchLines)
        {
            if (qAbs(lineToY(matchLine) - y) <= TOOLTIP_LINE_TOLERANCE)
            {
                labels.append(QStringLiteral("Find match"));
                break;
            }
        }
        for (const int32 breakpointLine : mBreakpointLines)
        {
            if (qAbs(lineToY(breakpointLine) - y) <= TOOLTIP_LINE_TOLERANCE)
            {
                labels.append(QStringLiteral("Breakpoint"));
                break;
            }
        }
        if (labels.isEmpty() == true)
        {
            QToolTip::hideText();
            event->ignore();
        }
        else
        {
            QToolTip::showText(help->globalPos(),
                               QStringLiteral("Line %1: %2").arg(line + 1).arg(labels.join(QStringLiteral(", "))),
                               this);
        }
        return true;
    }
    return QWidget::event(event);
}
} // namespace ludus::editor
