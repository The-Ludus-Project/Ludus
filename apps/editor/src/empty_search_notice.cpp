#include "internal/empty_search_notice.h"

#include <QSizePolicy>

namespace ludus::editor
{
EmptySearchNotice::EmptySearchNotice(const QString& rows, const QString& row, QWidget* parentOrNull)
    : QLabel(parentOrNull), mRows(rows), mRow(row)
{
    setTextFormat(Qt::PlainText);
    setWordWrap(true);
    // A long search without spaces cannot wrap, and must not widen the panel that holds the notice.
    QSizePolicy policy = sizePolicy();
    policy.setHorizontalPolicy(QSizePolicy::Ignored);
    setSizePolicy(policy);
    setProperty("visualRole", QStringLiteral("secondary"));
    hide();
}

void EmptySearchNotice::SetResult(const QString& search, bool hasMatch)
{
    const bool isUnmatched = search.isEmpty() == false && hasMatch == false;
    setText(isUnmatched == true
                ? QStringLiteral("No %1 match “%2”. Clear the search to show every %3.").arg(mRows, search, mRow)
                : QString());
    setVisible(isUnmatched);
}
} // namespace ludus::editor
