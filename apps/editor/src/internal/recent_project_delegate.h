#pragma once

// The Start page's recent project rows: the project name leads in bold and its descriptor path follows on a quieter
// line, elided from the middle so the file name stays whole. A project whose file is gone is dimmed and carries a
// Missing badge. Missing projects sit under one quiet group row, "Missing (6)", that opens and closes them, so a
// stale entry never pushes a working project down the list and six old paths do not fill the page.
// Projects that share a name (worktrees of one game) follow it with a dimmed folder, " · milestone-2", that tells
// them apart; see GetRecentProjectQualifiers.

#include <QStringList>
#include <QStyledItemDelegate>

namespace ludus::editor
{
/// Item data role holding the project name drawn on a recent project row.
inline constexpr int RECENT_PROJECT_NAME_ROLE = Qt::UserRole + 80;
/// Item data role that is true for a recent project whose descriptor file is missing.
inline constexpr int RECENT_PROJECT_IS_MISSING_ROLE = Qt::UserRole + 81;
/// Item data role holding the dimmed folder drawn after a name that other recent projects share (empty for none).
inline constexpr int RECENT_PROJECT_QUALIFIER_ROLE = Qt::UserRole + 83;
/// Item data role that is true for the group row that opens and closes the missing projects below it.
inline constexpr int RECENT_PROJECT_IS_MISSING_GROUP_ROLE = Qt::UserRole + 84;
/// Item data role that is true while the missing group is open (its projects are listed).
inline constexpr int RECENT_PROJECT_IS_MISSING_GROUP_OPEN_ROLE = Qt::UserRole + 85;

/// Name-over-path rows for the recent projects list. GUI thread only.
class RecentProjectDelegate final : public QStyledItemDelegate
{
    Q_OBJECT
public:
    explicit RecentProjectDelegate(QObject* parentOrNull = nullptr);

    void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override;
    [[nodiscard]] QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override;
};

/// For each recent project (names and descriptorPaths in the same order), the folder that tells it apart from the
/// others with its name, compared without case: empty when the name is unique; else the one folder that differs
/// within its group, found by walking up from the project folder ("milestone-2" for .../milestone-2/Samples/
/// Dolomites); else, when no single folder does, the fewest trailing folders that differ ("repro/Sample").
[[nodiscard]] QStringList GetRecentProjectQualifiers(const QStringList& names, const QStringList& descriptorPaths);

/// The label of the missing group row: "Missing (6)".
[[nodiscard]] QString GetMissingRecentProjectsGroupLabel(qsizetype missingCount);

/// What the missing group row's tooltip says, which also explains what a missing project is.
[[nodiscard]] QString GetMissingRecentProjectsGroupToolTip(bool isOpen);
} // namespace ludus::editor
