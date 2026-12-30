#include "internal/code_diagnostic_callout.h"

#include <ludus/foundation/base/core.h>

#include <QFontMetrics>
#include <QList>
#include <QRegularExpression>
#include <QTextLayout>
#include <QTextLine>
#include <QTextOption>
#include <QtMath>

namespace ludus::editor
{
namespace
{
using namespace foundation;

constexpr int32 MAXIMUM_COMPLETE_LINES = 4;
constexpr int32 MAXIMUM_CONTENT_LINES = 3;
constexpr int32 LOCATION_LINE_CAPTURE = 1;
constexpr int32 LOCATION_COLUMN_CAPTURE = 2;
constexpr int32 LOCATION_SEVERITY_CAPTURE = 3;
constexpr int32 CONTEXT_SEPARATOR_LENGTH = 2;

struct DisplayEntry final
{
    QString File;
    QString Text;
    int32 Line = 0;
    int32 Column = 0;
};

struct WrappedText final
{
    QStringList Lines;
    bool IsComplete = true;
};

struct WrapLimits final
{
    int32 Width = 0;
    int32 MaximumLines = 0;
};

struct CaretPosition final
{
    int32 Line = 0;
    int32 Column = 0;
};

/// Wrap at words, or inside a word only when it is wider than the whole line. Stops after the maximum line count.
[[nodiscard]] WrappedText WrapText(const QString& text, const QFont& font, const WrapLimits& limits)
{
    const int32 width = limits.Width;
    const int32 maximumLines = limits.MaximumLines;
    WrappedText result;
    qsizetype paragraphStart = 0;
    while (paragraphStart <= text.size())
    {
        qsizetype paragraphEnd = text.indexOf(QChar::LineFeed, paragraphStart);
        if (paragraphEnd < 0)
        {
            paragraphEnd = text.size();
        }
        const QString paragraph = text.mid(paragraphStart, paragraphEnd - paragraphStart);
        if (paragraph.isEmpty() == true)
        {
            if (result.Lines.size() >= maximumLines)
            {
                result.IsComplete = false;
                return result;
            }
            result.Lines.append(QString());
        }
        else
        {
            QTextLayout layout(paragraph, font);
            QTextOption option;
            option.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
            layout.setTextOption(option);
            layout.beginLayout();
            int32 consumed = 0;
            while (consumed < paragraph.size())
            {
                if (result.Lines.size() >= maximumLines)
                {
                    result.IsComplete = false;
                    break;
                }
                QTextLine line = layout.createLine();
                if (line.isValid() == false)
                {
                    break;
                }
                line.setLineWidth(width);
                result.Lines.append(paragraph.mid(line.textStart(), line.textLength()).trimmed());
                consumed = static_cast<int32>(line.textStart() + qMax(1, static_cast<int>(line.textLength())));
            }
            layout.endLayout();
            if (result.IsComplete == false)
            {
                return result;
            }
        }
        paragraphStart = paragraphEnd + 1;
    }
    return result;
}

void AppendDisplayEntries(const QString& message,
                          const CaretPosition& position,
                          QList<DisplayEntry>& inoutEntries,
                          int32& inoutOmitted)
{
    const int32 line = position.Line;
    const int32 column = position.Column;
    // Clang/GCC: path:line[:column]: error|warning|note: message. The first line may have an outer context
    // before the path, such as "main_shaders/trace.lusl: main_shaders/slab.luslh:106:22: error: ...".
    static const QRegularExpression LOCATION(
        QStringLiteral(R"(:([0-9]+)(?::([0-9]+))?:[[:space:]]*(fatal error|error|warning|note):[[:space:]]*)"));

    const QStringList lines = message.split(QChar::LineFeed);
    QList<DisplayEntry> located;
    QString preamble;
    for (const QString& original : lines)
    {
        QString text = original;
        if (text.endsWith(QChar::CarriageReturn) == true)
        {
            text.chop(1);
        }
        const QRegularExpressionMatch match = LOCATION.match(text);
        if (match.hasMatch() == true && match.capturedStart() > 0)
        {
            QString file = text.left(match.capturedStart()).trimmed();
            const qsizetype contextEnd = file.lastIndexOf(QStringLiteral(": "));
            if (contextEnd >= 0)
            {
                file = file.mid(contextEnd + CONTEXT_SEPARATOR_LENGTH).trimmed();
            }
            file.replace(QLatin1Char('\\'), QLatin1Char('/'));
            const DisplayEntry entry =
            {
                .File = file,
                .Text = match.captured(LOCATION_SEVERITY_CAPTURE) + QStringLiteral(": ") +
                        text.mid(match.capturedEnd()).trimmed(),
                .Line = match.captured(LOCATION_LINE_CAPTURE).toInt(),
                .Column = match.captured(LOCATION_COLUMN_CAPTURE).toInt(),
            };
            located.append(entry);
        }
        else if (located.isEmpty() == false)
        {
            if (text.trimmed().isEmpty() == false)
            {
                DisplayEntry& previous = located.last();
                previous.Text += QChar::LineFeed;
                previous.Text += text.trimmed();
            }
        }
        else
        {
            if (preamble.isEmpty() == false)
            {
                preamble += QChar::LineFeed;
            }
            preamble += text;
        }
    }
    if (located.isEmpty() == true)
    {
        inoutEntries.append({ .File = {}, .Text = message, .Line = 0, .Column = 0 });
        return;
    }

    // The aggregated report can include other files. Choose the file reported at this caret line.
    qsizetype chosen = -1;
    for (qsizetype index = 0; index < located.size(); ++index)
    {
        if (located.at(index).Line == line)
        {
            if (chosen < 0)
            {
                chosen = index;
            }
            if (located.at(index).Column == column)
            {
                chosen = index;
                break;
            }
        }
    }
    if (preamble.trimmed().isEmpty() == false)
    {
        inoutEntries.append({ .File = {}, .Text = preamble.trimmed(), .Line = 0, .Column = 0 });
    }
    for (qsizetype index = 0; index < located.size(); ++index)
    {
        DisplayEntry entry = located.at(index);
        if (chosen < 0)
        {
            // Nothing names this line: keep the locations so the displayed messages remain understandable.
            entry.Text =
                entry.File + QLatin1Char(':') + QString::number(entry.Line) + QStringLiteral(": ") + entry.Text;
            inoutEntries.append(entry);
        }
        else if (entry.Line == line && entry.File == located.at(chosen).File)
        {
            inoutEntries.append(entry);
        }
        else
        {
            ++inoutOmitted;
        }
    }
}

[[nodiscard]] QString DescribeOmission(int32 omitted, bool isShortened)
{
    if (isShortened == true && omitted > 0)
    {
        return QStringLiteral("Message shortened; +%1 more, see Error List").arg(omitted);
    }
    if (isShortened == true)
    {
        return QStringLiteral("Message shortened, see Error List");
    }
    return QStringLiteral("+%1 more, see Error List").arg(omitted);
}
} // namespace

CodeDiagnosticCalloutText MakeCodeDiagnosticCalloutText(const QStringList& messages,
                                                        foundation::int32 line,
                                                        foundation::int32 column,
                                                        const QFont& font,
                                                        foundation::int32 width)
{
    using namespace foundation;
    QList<DisplayEntry> entries;
    int32 omitted = 0;
    for (const QString& message : messages)
    {
        AppendDisplayEntries(message, { .Line = line, .Column = column }, entries, omitted);
    }

    QStringList displayed;
    bool isShortened = false;
    int32 shownEntries = 0;
    const int32 completeLimit = omitted > 0 ? MAXIMUM_CONTENT_LINES : MAXIMUM_COMPLETE_LINES;
    for (const DisplayEntry& entry : entries)
    {
        const int32 remaining = completeLimit - static_cast<int32>(displayed.size());
        if (remaining <= 0)
        {
            break;
        }
        const WrappedText wrapped = WrapText(entry.Text, font, { .Width = width, .MaximumLines = remaining });
        if (wrapped.IsComplete == false)
        {
            break;
        }
        displayed.append(wrapped.Lines);
        ++shownEntries;
    }

    const QFontMetrics metrics(font);
    const bool isComplete = shownEntries == entries.size() && omitted == 0;
    if (isComplete == false)
    {
        // Make room for the footer, keeping only whole messages while possible.
        while (displayed.size() > MAXIMUM_CONTENT_LINES && shownEntries > 0)
        {
            --shownEntries;
            displayed.clear();
            if (shownEntries == 0)
            {
                break;
            }
            for (int32 index = 0; index < shownEntries; ++index)
            {
                displayed.append(
                    WrapText(entries.at(index).Text, font, { .Width = width, .MaximumLines = MAXIMUM_CONTENT_LINES })
                        .Lines);
            }
        }
        // If even the first message is too long, keep its first whole wrapped lines.
        if (shownEntries == 0 && entries.isEmpty() == false)
        {
            displayed =
                WrapText(entries.first().Text, font, { .Width = width, .MaximumLines = MAXIMUM_CONTENT_LINES }).Lines;
            if (displayed.isEmpty() == false)
            {
                const QString shortened = displayed.last() + QChar(0x2026);
                displayed.last() = metrics.elidedText(shortened, Qt::ElideRight, width);
            }
            isShortened = true;
            shownEntries = 1;
        }
        const int32 hidden = omitted + static_cast<int32>(entries.size()) - shownEntries;
        const QString footer = DescribeOmission(hidden, isShortened);
        displayed.append(
            WrapText(footer, font, { .Width = width, .MaximumLines = static_cast<int32>(footer.size()) + 1 }).Lines);
    }

    int32 textWidth = 0;
    for (const QString& text : displayed)
    {
        textWidth = qMax(textWidth, metrics.horizontalAdvance(text));
    }
    const int32 lineCount = static_cast<int32>(displayed.size());
    const int32 textHeight = lineCount == 0 ? 0 : metrics.height() + (lineCount - 1) * metrics.lineSpacing();
    return { .Text = displayed.join(QChar::LineFeed), .Size = QSize(qMin(width, textWidth), textHeight) };
}
} // namespace ludus::editor
