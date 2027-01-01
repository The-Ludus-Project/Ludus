#include "internal/error_list.h"
#include "design_tokens.h"
#include "internal/editor_icons.h"
#include "internal/item_selection.h"
#include "internal/log_buffer.h"
#include "internal/path_text.h"

#include <ludus/foundation/base/core.h>
#include <ludus/graphics/renderer/world_feature.hpp>

#include <QAbstractItemView>
#include <QAction>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QIcon>
#include <QItemSelectionModel>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QLatin1StringView>
#include <QMenu>
#include <QPlainTextEdit>
#include <QRegularExpression>
#include <QRegularExpressionMatch>
#include <QResizeEvent>
#include <QScrollBar>
#include <QStringList>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QToolButton>
#include <QVBoxLayout>

namespace ludus::editor
{
namespace
{
enum Column : foundation::uint8
{
    SEVERITY_COLUMN,
    CODE_COLUMN,
    DESCRIPTION_COLUMN,
    FILE_COLUMN,
    LOCATION_COLUMN,
    ORIGIN_COLUMN,
    COLUMN_COUNT,
};
constexpr foundation::int32 ENTRY_ROLE = Qt::UserRole;
// Output lines longer than this are not compiler diagnostics worth matching.
constexpr qsizetype MAX_DIAGNOSTIC_LINE_CHARACTERS = 4096;
constexpr foundation::int32 MAX_DETAILS_HEIGHT = 100;
// Starting column widths in pixels: the severity icon and its cell padding, room for an error code,
// a file name, `75:12` and `Shader · metal, spirv`.
constexpr foundation::int32 SEVERITY_COLUMN_WIDTH = EDITOR_ICON_SIZE + 2 * design::SPACING_SMALL;
constexpr foundation::int32 CODE_COLUMN_WIDTH = 150;
constexpr foundation::int32 FILE_COLUMN_WIDTH = 170;
constexpr foundation::int32 LOCATION_COLUMN_WIDTH = 64;
constexpr foundation::int32 ORIGIN_COLUMN_WIDTH = 150;
constexpr foundation::int32 MINIMUM_TABLE_ROWS = 2;

// CMake indents a diagnostic's message under its `CMake Error at` header, wraps it at
// about 80 columns and separates paragraphs with blank lines. Joins every indented
// line from start into one description, so the whole message (often the cause and
// the repair in its last sentence) reaches the Error List rather than its first line.
[[nodiscard]] QString ReadIndentedMessage(const QStringList& lines, qsizetype start)
{
    QString message;
    for (qsizetype index = start; index < lines.size(); ++index)
    {
        const QString& line = lines.at(index);
        const QString text = line.trimmed();
        if (text.isEmpty() == true)
        {
            // A blank line ends the message unless another indented paragraph follows.
            const bool hasParagraph = index + 1 < lines.size() && lines.at(index + 1).startsWith(QLatin1Char(' ')) &&
                                      lines.at(index + 1).trimmed().isEmpty() == false;
            if (hasParagraph == false)
            {
                break;
            }
            continue;
        }
        if (line.startsWith(QLatin1Char(' ')) == false ||
            message.size() + text.size() >= MAX_DIAGNOSTIC_LINE_CHARACTERS)
        {
            break;
        }
        if (message.isEmpty() == false)
        {
            message += QLatin1Char(' ');
        }
        message += text;
    }
    return message.simplified();
}

[[nodiscard]] bool AreEntriesEqual(const ErrorListEntry& left, const ErrorListEntry& right)
{
    return left.Severity == right.Severity && left.Producer == right.Producer && left.Code == right.Code &&
           left.Description == right.Description && left.File == right.File && left.Location == right.Location &&
           left.Origin == right.Origin && left.SourceIndex == right.SourceIndex && left.Details == right.Details &&
           left.Backends == right.Backends && left.Count == right.Count &&
           left.SourceProvenance.StructuralField == right.SourceProvenance.StructuralField &&
           left.SourceProvenance.Sites == right.SourceProvenance.Sites &&
           left.SourceProvenance.Occurrences == right.SourceProvenance.Occurrences;
}

[[nodiscard]] ErrorListSeverity ParseSeverity(const QString& text)
{
    if (text.compare(QLatin1StringView("error"), Qt::CaseInsensitive) == 0 ||
        text.compare(QLatin1StringView("fatal error"), Qt::CaseInsensitive) == 0)
    {
        return ErrorListSeverity::Error;
    }
    if (text.compare(QLatin1StringView("warning"), Qt::CaseInsensitive) == 0)
    {
        return ErrorListSeverity::Warning;
    }
    return ErrorListSeverity::Message;
}

/// Compact position text: `line:column`, or a bare line when the column is unknown.
[[nodiscard]] QString DescribePosition(foundation::int32 line, foundation::int32 column)
{
    return column > 0 ? QStringLiteral("%1:%2").arg(line).arg(column) : QString::number(line);
}

/// Location column text for a render-graph location object: `line:column`, or a
/// configuration/node path.
[[nodiscard]] QString DescribeRenderGraphLocation(const QJsonObject& location)
{
    QStringList parts;
    if (location.contains(QStringLiteral("line")) == true)
    {
        parts.append(DescribePosition(location.value(QStringLiteral("line")).toInt(),
                                      location.value(QStringLiteral("column")).toInt()));
    }
    if (location.contains(QStringLiteral("generated")) == true)
    {
        parts.append(
            QStringLiteral("generated wrapper of %1").arg(location.value(QStringLiteral("program")).toString()));
    }
    const QString configuration = location.value(QStringLiteral("configuration")).toString();
    const QString node = location.value(QStringLiteral("node")).toString();
    if (configuration.isEmpty() == false || node.isEmpty() == false)
    {
        parts.append(node.isEmpty() == true ? QStringLiteral("#%1").arg(configuration)
                                            : QStringLiteral("#%1/%2").arg(configuration, node));
    }
    for (const QString& key : {QStringLiteral("port"), QStringLiteral("field")})
    {
        const QString value = location.value(key).toString();
        if (value.isEmpty() == false)
        {
            parts.append(QStringLiteral("%1 %2").arg(key, value));
        }
    }
    return parts.join(QStringLiteral(", "));
}

/// The row text of a description: its lines on one line, so a repair hint stays readable in the row.
[[nodiscard]] QString DescribeRow(const QString& description)
{
    QStringList lines = description.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    for (QString& line : lines)
    {
        line = line.trimmed();
    }
    return lines.join(QStringLiteral(" \u2014 "));
}

/// Full text for the collapsed Details pane; empty when the row says everything it knows.
[[nodiscard]] QString DescribeDetails(const ErrorListEntry& entry)
{
    if (entry.SourceProvenance.Sites.isEmpty() == false)
    {
        return entry.Details;
    }
    if (entry.Details.isEmpty() == false)
    {
        return entry.Description + QStringLiteral("\n\n") + entry.Details;
    }
    return entry.Description.contains(QLatin1Char('\n')) == true ? entry.Description : QString();
}

[[nodiscard]] QString GetSeverityName(ErrorListSeverity severity)
{
    switch (severity)
    {
        case ErrorListSeverity::Error:
            return QStringLiteral("Error");
        case ErrorListSeverity::Warning:
            return QStringLiteral("Warning");
        case ErrorListSeverity::Message:
            break;
    }
    return QStringLiteral("Message");
}

/// A row's severity is its icon alone. Error and Message are the same circle around a small mark, which is hard to
/// tell apart at list size, so errors and warnings also take their status colour. Messages stay quiet.
[[nodiscard]] QIcon GetSeverityIcon(ErrorListSeverity severity)
{
    switch (severity)
    {
        case ErrorListSeverity::Error:
            return GetEditorTintedIcon(EditorIcon::Error, design::ThemeColour::StatusDanger);
        case ErrorListSeverity::Warning:
            return GetEditorTintedIcon(EditorIcon::Warning, design::ThemeColour::StatusWarning);
        case ErrorListSeverity::Message:
            break;
    }
    return GetEditorIcon(EditorIcon::Information);
}
} // namespace

QList<ErrorListEntry> MakeRenderPreviewErrorEntries(const QString& problem, const QString& file)
{
    if (problem.isEmpty() == true)
    {
        return {};
    }
    return {
    {
        .Severity = ErrorListSeverity::Error,
        .Producer = ErrorListProducer::RenderPreview,
        .Code = QStringLiteral("RenderGraphPreviewFailed"),
        .Description = problem,
        .File = file,
        .Location = {},
        .Origin = QStringLiteral("Renderer preview"),
        .SourceIndex = 0,
        .Details = {},
        .Backends = {},
        .Count = 1,
    }};
}

QList<ErrorListEntry> MakeRenderPreviewWarningEntries(const QString& warning, const QString& file)
{
    if (warning.isEmpty() == true)
    {
        return {};
    }
    return {
    {
        .Severity = ErrorListSeverity::Warning,
        .Producer = ErrorListProducer::RenderPreview,
        .Code = QStringLiteral("RenderGraphPreviewWarning"),
        .Description = warning,
        .File = file,
        .Location = {},
        .Origin = QStringLiteral("Renderer preview"),
        .SourceIndex = 0,
        .Details = {},
        .Backends = {},
        .Count = 1,
    }};
}

QList<ErrorListEntry> MakeRenderGraphFeatureWarningEntries(const QString& warning, const QString& file)
{
    QList<ErrorListEntry> entries = MakeRenderPreviewWarningEntries(warning, file);
    for (ErrorListEntry& entry : entries)
    {
        entry.Code = QString::fromLatin1(graphics::renderer::WORLD_FEATURE_WARNING_CODE);
    }
    return entries;
}

QList<ErrorListEntry> MakeRenderGraphErrorEntries(const RenderGraphJobResult& result)
{
    // SourceIndex stays the RendererWorkspace diagnostic row (the first one a merged row stands
    // for), so it can be passed to RendererWorkspace::ActivateDiagnostic, which owns the
    // authored-location mapping.
    QList<ErrorListEntry> entries;
    if (result.IsSuccessful == true)
    {
        entries.append(
        {
            .Severity = ErrorListSeverity::Message,
            .Producer = ErrorListProducer::RenderGraph,
            .Code = {},
            .Description = QStringLiteral("%1 succeeded for draft revision %2.")
                               .arg(result.Request.Action)
                               .arg(result.Request.Revision),
            .File = {},
            .Location = {},
            .Origin = QStringLiteral("Render graph"),
            .SourceIndex = 0,
            .Details = {},
            .Backends = {},
            .Count = 1,
        });
    }
    const foundation::int32 diagnosticCount = result.GetDiagnosticCount();
    // Row zero is the job's own summary unless the tool reported the whole batch itself.
    const bool hasSummaryRow = diagnosticCount > result.Diagnostics.size();
    // A shader failure's summary is the compiler's raw log, which the mapped diagnostics already
    // say in one line each. It is kept collapsed under the first of them rather than as a second row.
    const bool isSummaryFolded =
        hasSummaryRow == true && diagnosticCount > 1 && result.Code == QStringLiteral("RenderGraphBuildShader");
    QString foldedLog;
    // A success's row 0 is the informational row above; its warnings follow.
    for (foundation::int32 row = result.IsSuccessful == true ? 1 : 0; row < diagnosticCount; ++row)
    {
        const QJsonObject diagnostic = result.GetDiagnostic(row);
        const QJsonObject location = diagnostic.value(QStringLiteral("location")).toObject();
        const QString program = diagnostic.value(QStringLiteral("program")).toString();
        const QString target = diagnostic.value(QStringLiteral("target")).toString();
        QString description = DescribeRenderGraphDiagnostic(diagnostic);
        if (row == 0 && isSummaryFolded == true)
        {
            foldedLog = description;
            continue;
        }
        if (program.isEmpty() == false)
        {
            description = QStringLiteral("%1: %2").arg(program, description);
        }
        ErrorListEntry entry =
        {
            .Severity = ParseSeverity(diagnostic.value(QStringLiteral("severity")).toString()),
            .Producer = ErrorListProducer::RenderGraph,
            .Code = diagnostic.value(QStringLiteral("code")).toString(),
            .Description = description,
            .File = location.contains(QStringLiteral("generated")) == true
                        ? location.value(QStringLiteral("generated")).toString()
                        : location.value(QStringLiteral("source")).toString(),
            .Location = DescribeRenderGraphLocation(location),
            .Origin =
                program.isEmpty() == false || diagnostic.value(QStringLiteral("code"))
                                                      .toString()
                                                      .startsWith(QLatin1StringView("RenderGraphBuildShader")) == true
                    ? QStringLiteral("Shader")
                    : QStringLiteral("Render graph"),
            .SourceIndex = row,
            .Details = {},
            .Backends = target.isEmpty() == true ? QStringList{} : QStringList{target},
            .Count = 1,
        };
        const QJsonArray sites = diagnostic.value(QStringLiteral("sites")).toArray();
        if (sites.isEmpty() == false)
        {
            entry.SourceProvenance.Request = result.Request.Request;
            entry.SourceProvenance.StructuralField = diagnostic.value(QStringLiteral("group")).toString();
            entry.Details = description;
            entry.Description = diagnostic.value(QStringLiteral("message")).toString();
            const QString configuration = location.value(QStringLiteral("configuration")).toString();
            for (foundation::int32 index = 0; index < sites.size(); ++index)
            {
                const QJsonObject site = sites.at(index).toObject();
                const foundation::int32 line = site.value(QStringLiteral("line")).toInt();
                const QString position = line > 0 ? DescribePosition(line, site.value(QStringLiteral("column")).toInt())
                                                  : QStringLiteral("range unknown");
                const QString label = QStringLiteral("%1 · %2 · %3%4 (%5)")
                                          .arg(configuration,
                                               site.value(QStringLiteral("label")).toString(),
                                               site.value(QStringLiteral("source")).toString(),
                                               site.value(QStringLiteral("path")).toString(),
                                               position);
                entry.SourceProvenance.Sites.append({label, row, index, line > 0});
            }
        }
        // The same problem reported again, usually by another backend, is one row.
        bool isDuplicate = false;
        for (ErrorListEntry& existing : entries)
        {
            // Thanks to Xiong et al., "JsonCurer", TVCG 30(6), pp. 3008-3021,
            // doi:10.1109/TVCG.2024.3388556. Aggregate established schema errors by field,
            // retaining each occurrence's original validator row and source path.
            if (entry.SourceProvenance.StructuralField.isEmpty() == false &&
                existing.SourceProvenance.StructuralField == entry.SourceProvenance.StructuralField &&
                existing.Code == entry.Code && existing.File == entry.File && existing.Severity == entry.Severity)
            {
                ++existing.SourceProvenance.Occurrences;
                existing.Description = QStringLiteral("%1 occurrences of an invalid %2")
                                           .arg(existing.SourceProvenance.Occurrences)
                                           .arg(entry.SourceProvenance.StructuralField);
                existing.Details += QStringLiteral("\n\n") + entry.Details;
                existing.SourceProvenance.Sites.append(entry.SourceProvenance.Sites);
                isDuplicate = true;
                break;
            }
            // Independently authored occurrences can produce identical mismatch messages.
            if (entry.SourceProvenance.Sites.isEmpty() == false || existing.Severity != entry.Severity ||
                existing.Code != entry.Code || existing.Description != entry.Description ||
                existing.File != entry.File || existing.Location != entry.Location || existing.Origin != entry.Origin)
            {
                continue;
            }
            ++existing.Count;
            for (const QString& backend : entry.Backends)
            {
                if (existing.Backends.contains(backend) == false)
                {
                    existing.Backends.append(backend);
                }
            }
            isDuplicate = true;
            break;
        }
        if (isDuplicate == false)
        {
            entries.append(foundation::Move(entry));
        }
    }
    if (foldedLog.isEmpty() == false && entries.isEmpty() == false)
    {
        entries.first().Details = foldedLog;
    }
    return entries;
}

QList<ErrorListEntry> ParseBuildErrorEntries(const QString& output)
{
    // Clang/GCC: `path:line[:column]: error|warning|note: message`.
    static const QRegularExpression COMPILER_DIAGNOSTIC(QStringLiteral(
        R"(^(?<file>[^:\s][^:]*?):(?<line>\d+)(?::(?<column>\d+))?:\s*(?<severity>fatal error|error|warning|note):\s*(?<message>.*)$)"));
    // CMake: `CMake Error at path:line (command):`; the message follows on later lines.
    static const QRegularExpression CMAKE_DIAGNOSTIC(
        QStringLiteral(R"(^CMake (?<severity>Error|Warning)(?: \(dev\))? at (?<file>.+?):(?<line>\d+))"));
    QList<ErrorListEntry> entries;
    const QStringList lines = output.split(QLatin1Char('\n'));
    // A truncated log can keep only the end of a callback build.
    const qsizetype firstEnd = lines.indexOf(QLatin1StringView(CALLBACK_BUILD_END));
    const qsizetype firstBegin = lines.indexOf(QLatin1StringView(CALLBACK_BUILD_BEGIN));
    bool isCallbackBuild = firstEnd >= 0 && (firstBegin < 0 || firstEnd < firstBegin);
    for (qsizetype index = 0; index < lines.size() && entries.size() < MAX_BUILD_DIAGNOSTICS; ++index)
    {
        const QString& line = lines.at(index);
        if (line == QLatin1StringView(CALLBACK_BUILD_BEGIN) || line == QLatin1StringView(CALLBACK_BUILD_END))
        {
            isCallbackBuild = line == QLatin1StringView(CALLBACK_BUILD_BEGIN);
            continue;
        }
        if (isCallbackBuild == true)
        {
            continue;
        }
        if (line.size() > MAX_DIAGNOSTIC_LINE_CHARACTERS)
        {
            continue;
        }
        QRegularExpressionMatch match = COMPILER_DIAGNOSTIC.match(line);
        if (match.hasMatch() == false)
        {
            match = CMAKE_DIAGNOSTIC.match(line);
        }
        if (match.hasMatch() == false)
        {
            continue;
        }
        QString message = match.captured(QStringLiteral("message"));
        if (message.isEmpty() == true)
        {
            message = ReadIndentedMessage(lines, index + 1);
        }
        ErrorListEntry entry =
        {
            .Severity = ParseSeverity(match.captured(QStringLiteral("severity"))),
            .Producer = ErrorListProducer::Build,
            .Code = {},
            .Description = message,
            .File = match.captured(QStringLiteral("file")),
            .Location = DescribePosition(match.captured(QStringLiteral("line")).toInt(),
                                         match.captured(QStringLiteral("column")).toInt()),
            .Origin = QStringLiteral("Build"),
            .SourceIndex = static_cast<foundation::int32>(index),
            .Details = {},
            .Backends = {},
            .Count = 1,
        };
        // Output that holds several configure or build runs repeats a diagnostic: one row, counted.
        bool isDuplicate = false;
        for (ErrorListEntry& existing : entries)
        {
            if (existing.Severity == entry.Severity && existing.File == entry.File &&
                existing.Location == entry.Location && existing.Description == entry.Description)
            {
                ++existing.Count;
                isDuplicate = true;
                break;
            }
        }
        if (isDuplicate == false)
        {
            entries.append(foundation::Move(entry));
        }
    }
    return entries;
}

ErrorList::ErrorList(QWidget* parentOrNull)
    : QWidget(parentOrNull), mErrors(new QToolButton(this)), mWarnings(new QToolButton(this)),
      mMessages(new QToolButton(this)), mDetailsToggle(new QToolButton(this)), mTable(new QTableWidget(this))
{
    setObjectName(QStringLiteral("errorList"));
    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    // Compact filter row, so the table keeps several rows in a short bottom dock.
    QHBoxLayout* filters = new QHBoxLayout;
    filters->setContentsMargins(0, 0, 0, 0);
    filters->setSpacing(0);
    mErrors->setObjectName(QStringLiteral("errorListErrors"));
    mErrors->setIcon(GetEditorIcon(EditorIcon::Error));
    mWarnings->setObjectName(QStringLiteral("errorListWarnings"));
    mWarnings->setIcon(GetEditorIcon(EditorIcon::Warning));
    mMessages->setObjectName(QStringLiteral("errorListMessages"));
    mMessages->setIcon(GetEditorIcon(EditorIcon::Information));
    for (QToolButton* filter : {mErrors, mWarnings, mMessages})
    {
        filter->setCheckable(true);
        filter->setChecked(true);
        filter->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        filter->setAutoRaise(true);
        filters->addWidget(filter);
        connect(filter, &QToolButton::toggled, this, &ErrorList::render);
    }
    filters->addStretch();
    // The raw compiler log and any long text stay folded until asked for.
    mDetailsToggle->setObjectName(QStringLiteral("errorListDetailsToggle"));
    mDetailsToggle->setText(QStringLiteral("Details"));
    mDetailsToggle->setCheckable(true);
    mDetailsToggle->setAutoRaise(true);
    mDetailsToggle->setToolButtonStyle(Qt::ToolButtonTextOnly);
    mDetailsToggle->setToolTip(QStringLiteral("Show or hide the full text and raw tool output of the selected row."));
    mDetailsToggle->setEnabled(false);
    filters->addWidget(mDetailsToggle);
    layout->addLayout(filters);
    mTable->setObjectName(QStringLiteral("errorListTable"));
    mTable->setAccessibleName(QStringLiteral("Diagnostics"));
    mTable->setColumnCount(COLUMN_COUNT);
    mTable->setHorizontalHeaderLabels({QString(),
                                       QStringLiteral("Code"),
                                       QStringLiteral("Description"),
                                       QStringLiteral("File"),
                                       QStringLiteral("Location"),
                                       QStringLiteral("Origin")});
    QTableWidgetItem* severityHeader = mTable->horizontalHeaderItem(SEVERITY_COLUMN);
    if (severityHeader != nullptr)
    {
        severityHeader->setToolTip(QStringLiteral("Severity"));
        severityHeader->setWhatsThis(QStringLiteral("Severity"));
        severityHeader->setData(Qt::AccessibleTextRole, QStringLiteral("Severity"));
    }
    mTable->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
    mTable->horizontalHeader()->setSectionResizeMode(DESCRIPTION_COLUMN, QHeaderView::Stretch);
    mTable->setColumnWidth(SEVERITY_COLUMN, SEVERITY_COLUMN_WIDTH);
    mTable->setColumnWidth(CODE_COLUMN, CODE_COLUMN_WIDTH);
    mTable->setColumnWidth(FILE_COLUMN, FILE_COLUMN_WIDTH);
    mTable->setColumnWidth(LOCATION_COLUMN, LOCATION_COLUMN_WIDTH);
    mTable->setColumnWidth(ORIGIN_COLUMN, ORIGIN_COLUMN_WIDTH);
    mTable->verticalHeader()->hide();
    mTable->setItemDelegateForColumn(FILE_COLUMN, new PathItemDelegate(mTable));
    mTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    mTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    ConfigureItemSelection(*mTable);
    mTable->setWordWrap(false);
    mTable->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
    layout->addWidget(mTable, 1);
    mDetails = new QPlainTextEdit(this);
    mDetails->setObjectName(QStringLiteral("errorListDetails"));
    mDetails->setReadOnly(true);
    mDetails->hide();
    mDetails->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    mDetails->setPlaceholderText(QStringLiteral("Select a diagnostic to read its details and suggested repair."));
    layout->addWidget(mDetails);
    connect(mTable, &QTableWidget::currentCellChanged, this, [this](foundation::int32 row) {
        const QTableWidgetItem* itemOrNull = row >= 0 ? mTable->item(row, SEVERITY_COLUMN) : nullptr;
        const foundation::int32 index = itemOrNull == nullptr ? -1 : itemOrNull->data(ENTRY_ROLE).toInt();
        mDetails->setPlainText(index >= 0 && index < mEntries.size() ? DescribeDetails(mEntries.at(index)) : QString());
        updateDetailsToggle();
        updateDetailsHeight();
    });
    connect(mDetailsToggle, &QToolButton::toggled, this, &ErrorList::updateDetailsHeight);
    connect(mTable->horizontalHeader(), &QHeaderView::sectionResized, this, &ErrorList::updateDetailsHeight);
    connect(mTable, &QTableWidget::itemActivated, this, [this](QTableWidgetItem* item) {
        static_cast<void>(ActivateVisibleRow(item->row()));
    });
    render();
}

void ErrorList::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    updateDetailsHeight();
}

void ErrorList::updateDetailsToggle()
{
    mDetailsToggle->setEnabled(mDetails->toPlainText().isEmpty() == false);
}

void ErrorList::updateDetailsHeight()
{
    const foundation::int32 reservedHeight =
        mErrors->sizeHint().height() + mTable->horizontalHeader()->sizeHint().height() +
        MINIMUM_TABLE_ROWS * mTable->verticalHeader()->defaultSectionSize() + mTable->frameWidth() * 2 +
        (mTable->horizontalScrollBar()->isVisible() == true ? mTable->horizontalScrollBar()->sizeHint().height() : 0);
    const foundation::int32 availableHeight = height() - reservedHeight;
    const foundation::int32 detailsHeight =
        availableHeight < 0 ? 0 : (availableHeight > MAX_DETAILS_HEIGHT ? MAX_DETAILS_HEIGHT : availableHeight);
    mDetails->setMaximumHeight(detailsHeight);
    mDetails->setVisible(mTable->currentRow() >= 0 && detailsHeight > 0 && mDetailsToggle->isChecked() == true &&
                         mDetails->toPlainText().isEmpty() == false);
}

void ErrorList::ReplaceEntries(ErrorListProducer producer, const QList<ErrorListEntry>& entries)
{
    QList<ErrorListEntry> kept;
    QList<ErrorListEntry> previous;
    for (const ErrorListEntry& entry : mEntries)
    {
        if (entry.Producer != producer)
        {
            kept.append(entry);
        }
        else
        {
            previous.append(entry);
        }
    }
    bool isChanged = previous.size() != entries.size();
    bool hasProblem = false;
    for (qsizetype index = 0; index < entries.size(); ++index)
    {
        const ErrorListEntry& entry = entries.at(index);
        isChanged = isChanged == true || AreEntriesEqual(entry, previous.at(index)) == false;
        hasProblem = hasProblem == true || entry.Severity != ErrorListSeverity::Message;
    }
    kept.append(entries);
    mEntries = foundation::Move(kept);
    render();
    Q_EMIT CountsChanged();
    if (isChanged == true && hasProblem == true && producer != ErrorListProducer::Analysis)
    {
        Q_EMIT ProblemsReported();
    }
}

foundation::int32 ErrorList::GetCount(ErrorListSeverity severity) const
{
    foundation::int32 count = 0;
    for (const ErrorListEntry& entry : mEntries)
    {
        count += entry.Severity == severity ? entry.SourceProvenance.Occurrences : 0;
    }
    return count;
}

foundation::int32 ErrorList::GetVisibleCount() const
{
    return mTable->rowCount();
}

bool ErrorList::isShown(ErrorListSeverity severity) const
{
    switch (severity)
    {
        case ErrorListSeverity::Error:
            return mErrors->isChecked();
        case ErrorListSeverity::Warning:
            return mWarnings->isChecked();
        case ErrorListSeverity::Message:
            break;
    }
    return mMessages->isChecked();
}

bool ErrorList::ActivateVisibleRow(foundation::int32 row)
{
    const QTableWidgetItem* itemOrNull = mTable->item(row, SEVERITY_COLUMN);
    if (itemOrNull == nullptr)
    {
        return false;
    }
    const foundation::int32 index = itemOrNull->data(ENTRY_ROLE).toInt();
    mTable->selectRow(row);
    if (mEntries.at(index).SourceProvenance.Occurrences > 1)
    {
        QToolButton* buttonOrNull = qobject_cast<QToolButton*>(mTable->cellWidget(row, LOCATION_COLUMN));
        if (buttonOrNull == nullptr)
        {
            return false;
        }
        buttonOrNull->menu()->popup(buttonOrNull->mapToGlobal(buttonOrNull->rect().bottomLeft()));
        return true;
    }
    Q_EMIT EntryActivated(mEntries.at(index));
    return true;
}

bool ErrorList::SelectFirstProblem()
{
    foundation::int32 firstRow = -1;
    for (foundation::int32 row = 0; row < mTable->rowCount(); ++row)
    {
        const QTableWidgetItem* itemOrNull = mTable->item(row, SEVERITY_COLUMN);
        if (itemOrNull == nullptr)
        {
            continue;
        }
        firstRow = firstRow < 0 ? row : firstRow;
        if (mEntries.at(itemOrNull->data(ENTRY_ROLE).toInt()).Severity == ErrorListSeverity::Error)
        {
            mTable->setCurrentCell(row,
                                   SEVERITY_COLUMN,
                                   QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
            mTable->scrollToItem(itemOrNull);
            return true;
        }
    }
    if (firstRow < 0)
    {
        return false;
    }
    mTable->setCurrentCell(firstRow, SEVERITY_COLUMN, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    return true;
}

bool ErrorList::SelectEntry(const QString& code)
{
    foundation::int32 entry = -1;
    for (foundation::int32 index = 0; index < static_cast<foundation::int32>(mEntries.size()); ++index)
    {
        if (mEntries.at(index).Code == code)
        {
            entry = index;
            break;
        }
    }
    if (entry < 0)
    {
        return false;
    }
    if (isShown(mEntries.at(entry).Severity) == false)
    {
        QToolButton* filter = mEntries.at(entry).Severity == ErrorListSeverity::Error     ? mErrors
                              : mEntries.at(entry).Severity == ErrorListSeverity::Warning ? mWarnings
                                                                                          : mMessages;
        filter->setChecked(true);
    }
    for (foundation::int32 row = 0; row < mTable->rowCount(); ++row)
    {
        const QTableWidgetItem* itemOrNull = mTable->item(row, SEVERITY_COLUMN);
        if (itemOrNull != nullptr && itemOrNull->data(ENTRY_ROLE).toInt() == entry)
        {
            mTable->selectRow(row);
            mTable->scrollToItem(itemOrNull);
            return true;
        }
    }
    return false;
}

void ErrorList::render()
{
    mErrors->setText(QStringLiteral("%1 Errors").arg(GetCount(ErrorListSeverity::Error)));
    mWarnings->setText(QStringLiteral("%1 Warnings").arg(GetCount(ErrorListSeverity::Warning)));
    mMessages->setText(QStringLiteral("%1 Messages").arg(GetCount(ErrorListSeverity::Message)));
    mTable->setRowCount(0);
    for (qsizetype index = 0; index < mEntries.size(); ++index)
    {
        const ErrorListEntry& entry = mEntries.at(index);
        if (isShown(entry.Severity) == false)
        {
            continue;
        }
        const foundation::int32 row = mTable->rowCount();
        mTable->insertRow(row);
        const QString severityName = GetSeverityName(entry.Severity);
        QTableWidgetItem* severity = new QTableWidgetItem();
        severity->setIcon(GetSeverityIcon(entry.Severity));
        severity->setToolTip(severityName);
        severity->setData(Qt::AccessibleTextRole, severityName);
        severity->setData(ENTRY_ROLE, static_cast<foundation::int32>(index));
        mTable->setItem(row, SEVERITY_COLUMN, severity);
        mTable->setItem(row, CODE_COLUMN, new QTableWidgetItem(entry.Code));
        // Identical diagnostics are one row; a leading count says how many it stands for.
        QTableWidgetItem* description =
            new QTableWidgetItem((entry.Count > 1 ? QStringLiteral("\u00d7%1  ").arg(entry.Count) : QString()) +
                                 DescribeRow(entry.Description));
        description->setToolTip(entry.Description);
        mTable->setItem(row, DESCRIPTION_COLUMN, description);
        QTableWidgetItem* file = new QTableWidgetItem(entry.File);
        file->setToolTip(entry.File);
        mTable->setItem(row, FILE_COLUMN, file);
        QTableWidgetItem* location = new QTableWidgetItem(entry.Location);
        location->setToolTip(entry.Location.contains(QLatin1Char(':')) == true
                                 ? QStringLiteral("Line and column %1").arg(entry.Location)
                                 : entry.Location);
        mTable->setItem(row, LOCATION_COLUMN, location);
        if (entry.SourceProvenance.Sites.isEmpty() == false)
        {
            QToolButton* button = new QToolButton(mTable);
            button->setText(QStringLiteral("Sites (%1)").arg(entry.SourceProvenance.Sites.size()));
            button->setAccessibleName(QStringLiteral("Authored source locations"));
            button->setPopupMode(QToolButton::InstantPopup);
            QMenu* menu = new QMenu(button);
            for (const ErrorListSourceSite& site : entry.SourceProvenance.Sites)
            {
                QAction* action = menu->addAction(site.Label);
                action->setEnabled(site.HasRange);
                connect(action, &QAction::triggered, this, [this, entry, site]() {
                    ErrorListEntry selected = entry;
                    selected.SourceIndex = site.Row;
                    selected.SourceProvenance.SelectedSite = site.Site;
                    Q_EMIT EntryActivated(selected);
                });
            }
            button->setMenu(menu);
            mTable->setCellWidget(row, LOCATION_COLUMN, button);
        }
        const QString origin =
            entry.Backends.isEmpty() == true
                ? entry.Origin
                : QStringLiteral("%1 \u00b7 %2").arg(entry.Origin, entry.Backends.join(QStringLiteral(", ")));
        QTableWidgetItem* originItem = new QTableWidgetItem(origin);
        originItem->setToolTip(origin);
        mTable->setItem(row, ORIGIN_COLUMN, originItem);
    }
    bool hasCode = false;
    for (foundation::int32 row = 0; row < mTable->rowCount(); ++row)
    {
        const QTableWidgetItem* codeOrNull = mTable->item(row, CODE_COLUMN);
        if (codeOrNull != nullptr && codeOrNull->text().isEmpty() == false)
        {
            hasCode = true;
            break;
        }
    }
    mTable->setColumnHidden(CODE_COLUMN, hasCode == false);
    if (mTable->rowCount() > 0)
    {
        mTable->setCurrentCell(0, SEVERITY_COLUMN);
    }
}
} // namespace ludus::editor
