#pragma once

#include <QLabel>
#include <QString>

QT_BEGIN_NAMESPACE
class QWidget;
QT_END_NAMESPACE

namespace ludus::editor
{
/// The line beside a searchable list that says a search hid every row, quotes the search and names the way back, so an
/// unmatched search does not read as missing data. It starts hidden. GUI thread only.
/// Thanks to Zendesk Garden, "Filters: Surfacing filters and results", https://garden.zendesk.com/patterns/filters,
/// for keeping the effect of a filter visible.
class EmptySearchNotice final : public QLabel
{
public:
    /// rows and row name what the list holds in the plural and the singular, as in "symbols" and "symbol".
    EmptySearchNotice(const QString& rows, const QString& row, QWidget* parentOrNull);
    /// Show the notice when search is not empty and hasMatch is false, otherwise hide it. The search is shown as
    /// plain text. Pass true for hasMatch when the list has no rows to search: its own message explains that.
    void SetResult(const QString& search, bool hasMatch);

private:
    QString mRows;
    QString mRow;
};
} // namespace ludus::editor
