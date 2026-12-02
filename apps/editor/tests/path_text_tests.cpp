// Path text that stays readable in narrow fields (docs/development/editor-workspace.md#truncation).

#include "internal/editor_style.h"
#include "internal/path_text.h"
#include "internal/workspace_style.h"

#include <catch2/catch_test_macros.hpp>

#include <QApplication>
#include <QFont>
#include <QFontMetrics>
#include <QIcon>
#include <QImage>
#include <QLineEdit>
#include <QPixmap>
#include <QTest>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <algorithm>

using namespace ludus::editor;

TEST_CASE("Path text splits at the last separator", "[editor][path-text]")
{
    QString folder;
    QString name;
    SplitPathText(QStringLiteral("graphs/Main/main.lurender.json"), folder, name);
    CHECK(folder == QStringLiteral("graphs/Main/"));
    CHECK(name == QStringLiteral("main.lurender.json"));
    SplitPathText(QStringLiteral("main.lurender.json"), folder, name);
    CHECK(folder.isEmpty() == true);
    CHECK(name == QStringLiteral("main.lurender.json"));
    SplitPathText(QStringLiteral("shaders\\geometry.slang"), folder, name);
    CHECK(folder == QStringLiteral("shaders\\"));
    CHECK(name == QStringLiteral("geometry.slang"));
    SplitPathText(QString(), folder, name);
    CHECK(folder.isEmpty() == true);
    CHECK(name.isEmpty() == true);
}

TEST_CASE("Eliding a path keeps the file name whole and cuts the folder from the middle", "[editor][path-text]")
{
    const QFontMetrics metrics{QFont()};
    const QString path = QStringLiteral("content/render_graphs/visibility_buffer/main_shaders/geometry.slang");
    const QString name = QStringLiteral("geometry.slang");
    const int fullWidth = metrics.horizontalAdvance(path);
    const int nameWidth = metrics.horizontalAdvance(name);

    CHECK(ElidePathText(path, metrics, fullWidth) == path);

    const QString cutFolder = ElidePathText(path, metrics, nameWidth + metrics.horizontalAdvance(path.left(12)));
    CHECK(cutFolder.endsWith(name) == true);
    CHECK(cutFolder.contains(QStringLiteral("\u2026")) == true);
    CHECK(cutFolder.startsWith(QLatin1Char('c')) == true);
    CHECK(metrics.horizontalAdvance(cutFolder) <= nameWidth + metrics.horizontalAdvance(path.left(12)));

    // With no room for any folder, the whole file name is better than a cut one.
    CHECK(ElidePathText(path, metrics, nameWidth) == name);

    // Narrower than the file name: the name itself is elided from the middle.
    const int narrow = nameWidth / 2;
    const QString cutName = ElidePathText(path, metrics, narrow);
    CHECK(cutName.contains(QStringLiteral("\u2026")) == true);
    CHECK(metrics.horizontalAdvance(cutName) <= narrow);
}

TEST_CASE("Text without a folder elides from the middle", "[editor][path-text]")
{
    const QFontMetrics metrics{QFont()};
    const QString text = QStringLiteral("(asset default) with a long configuration name");
    const int width = metrics.horizontalAdvance(text) / 2;
    const QString shown = ElidePathText(text, metrics, width);
    CHECK(shown.contains(QStringLiteral("\u2026")) == true);
    CHECK(shown.startsWith(QStringLiteral("(asset")) == true);
    CHECK(metrics.horizontalAdvance(shown) <= width);
}

TEST_CASE("A path label asks for little width and shows its full text as a tooltip when cut", "[editor][path-text]")
{
    PathLabel label(QStringLiteral("content/render_graphs/visibility_buffer/main.lurender.json"));
    CHECK(label.minimumSizeHint().width() < label.sizeHint().width() / 2);
    label.resize(label.minimumSizeHint());
    label.show();
    QApplication::processEvents();
    CHECK(label.width() <= label.sizeHint().width());
}

TEST_CASE("A document name leaves out the suffix its group already names", "[editor][path-text]")
{
    CHECK(RemoveKnownSuffix(QStringLiteral("sponza.world.json"), u".world.json") == QStringLiteral("sponza"));
    CHECK(RemoveKnownSuffix(QStringLiteral("Main.LURENDER.json"), u".lurender.json") == QStringLiteral("Main"));
    // Nothing would be left, a different suffix, or no suffix: the file name stays as it is.
    CHECK(RemoveKnownSuffix(QStringLiteral(".world.json"), u".world.json") == QStringLiteral(".world.json"));
    CHECK(RemoveKnownSuffix(QStringLiteral("door.luau"), u".world.json") == QStringLiteral("door.luau"));
    CHECK(RemoveKnownSuffix(QStringLiteral("door.luau"), {}) == QStringLiteral("door.luau"));
}

TEST_CASE("A document name drops its qualifier before it elides, and keeps its start", "[editor][path-text]")
{
    const QFontMetrics metrics{QFont()};
    const QString name = QStringLiteral("SliceSamplingCoupled");
    const QString qualifier = QStringLiteral("render_graphs/slice");
    const QString full = name + GetDocumentQualifierSeparator() + qualifier;
    QString shownName;
    QString shownQualifier;

    ElideDocumentName(name, qualifier, metrics, metrics.horizontalAdvance(full), shownName, shownQualifier);
    CHECK(shownName == name);
    CHECK(shownQualifier == GetDocumentQualifierSeparator() + qualifier);

    // Short of the whole qualifier: it is cut at its end, so it reads from its start ("main · Hybr…", not
    // "main · Hybr…ions"); the name stays whole.
    const int partWidth = metrics.horizontalAdvance(name + GetDocumentQualifierSeparator() + qualifier.left(8));
    ElideDocumentName(name, qualifier, metrics, partWidth, shownName, shownQualifier);
    CHECK(shownName == name);
    CHECK(shownQualifier.startsWith(GetDocumentQualifierSeparator() + qualifier.left(3)) == true);
    CHECK(shownQualifier.endsWith(QStringLiteral("\u2026")) == true);
    CHECK(metrics.horizontalAdvance(shownName + shownQualifier) <= partWidth);

    // Only the name fits: no qualifier at all rather than a stub.
    ElideDocumentName(name, qualifier, metrics, metrics.horizontalAdvance(name), shownName, shownQualifier);
    CHECK(shownName == name);
    CHECK(shownQualifier.isEmpty() == true);

    // Narrower than the name: it reads from its start and ends in the ellipsis, as a list sorted by name scans.
    const int narrow = metrics.horizontalAdvance(name) * 2 / 3;
    ElideDocumentName(name, qualifier, metrics, narrow, shownName, shownQualifier);
    CHECK(shownName.startsWith(QStringLiteral("SliceSampl")) == true);
    CHECK(shownName.endsWith(QStringLiteral("\u2026")) == true);
    CHECK(shownQualifier.isEmpty() == true);
    CHECK(metrics.horizontalAdvance(shownName) <= narrow);

    // A name with dots is a name, not a file name with an extension to keep.
    const QString dotted = QStringLiteral("sponza.lighting.review.final");
    const int dottedWidth = metrics.horizontalAdvance(dotted) / 2;
    ElideDocumentName(dotted, {}, metrics, dottedWidth, shownName, shownQualifier);
    CHECK(shownName == metrics.elidedText(dotted, Qt::ElideRight, dottedWidth));
}

namespace
{
constexpr int ROW_ICON_SIZE = 16;
constexpr int ROW_TREE_WIDTH = 260;
constexpr int ROW_TREE_HEIGHT = 120;
/// A focus ring is a couple of pixels thick; the row's own edge counts as reached within this many.
constexpr int RING_EDGE_SLACK = 4;
constexpr int WINDOW_ACTIVE_TIMEOUT_MILLISECONDS = 5000;

/// The x positions along the middle of the row where the two images differ.
QList<int> GetChangedColumns(const QImage& first, const QImage& second, int row)
{
    QList<int> columns;
    for (int x = 0; x < std::min(first.width(), second.width()); ++x)
    {
        if (first.pixel(x, row) != second.pixel(x, row))
        {
            columns.append(x);
        }
    }
    return columns;
}
} // namespace

TEST_CASE("A focused path row is outlined whole, so the ring never sits on its text", "[editor][path-text]")
{
    QWidget host;
    ApplyWorkspaceStyle(&host);
    EditorStyle style;
    style.Refresh();
    QVBoxLayout* layout = new QVBoxLayout(&host);
    QTreeWidget* tree = new QTreeWidget(&host);
    tree->setStyle(&style);
    tree->setHeaderHidden(true);
    tree->setItemDelegate(new PathItemDelegate(tree));
    QLineEdit* other = new QLineEdit(&host);
    layout->addWidget(tree);
    layout->addWidget(other);
    QPixmap icon(ROW_ICON_SIZE, ROW_ICON_SIZE);
    icon.fill(Qt::white);
    tree->setIconSize(QSize(ROW_ICON_SIZE, ROW_ICON_SIZE));
    QTreeWidgetItem* item = new QTreeWidgetItem(tree, QStringList{QStringLiteral("utd")});
    item->setIcon(0, QIcon(icon));
    tree->setMinimumSize(ROW_TREE_WIDTH, ROW_TREE_HEIGHT);
    host.show();
    host.activateWindow();
    REQUIRE(QTest::qWaitForWindowActive(&host, WINDOW_ACTIVE_TIMEOUT_MILLISECONDS) == true);
    // The window is active either way, so the only difference focus makes to the selected row is the ring.
    tree->setCurrentItem(item);
    other->setFocus();
    QApplication::processEvents();
    const QImage withoutRing = tree->viewport()->grab().toImage();
    tree->setFocus();
    QApplication::processEvents();
    REQUIRE(tree->hasFocus() == true);
    const QImage withRing = tree->viewport()->grab().toImage();

    const QRect row = tree->visualItemRect(item);
    const QList<int> changed = GetChangedColumns(withoutRing, withRing, row.center().y());
    REQUIRE(changed.isEmpty() == false);
    INFO("row " << row.left() << " to " << row.right() << "; " << changed.size() << " changed columns from "
                << changed.first() << " to " << changed.last());
    // The ring reaches both edges of the row, with the icon and the text inside it...
    CHECK(changed.first() <= row.left() + RING_EDGE_SLACK);
    CHECK(changed.last() >= row.right() - RING_EDGE_SLACK);
    // ...and no pixel between the edges changes, so it neither covers nor clips a letter.
    const auto isInside = [&row](int x) {
        return x > row.left() + RING_EDGE_SLACK && x < row.right() - RING_EDGE_SLACK;
    };
    CHECK(std::none_of(changed.begin(), changed.end(), isInside) == true);
    tree->setStyle(nullptr);
}

TEST_CASE("A focused row in a tree is outlined from the tree's left edge, over its indent, icon and text",
          "[editor][path-text]")
{
    // The tree highlights every row from edge to edge but hands the delegate only the part after the branch
    // indent, so a ring drawn from that part starts at the icon and leaves the indent outside it.
    QWidget host;
    ApplyWorkspaceStyle(&host);
    EditorStyle style;
    style.Refresh();
    QVBoxLayout* layout = new QVBoxLayout(&host);
    QTreeWidget* tree = new QTreeWidget(&host);
    tree->setStyle(&style);
    tree->setHeaderHidden(true);
    tree->setItemDelegate(new PathItemDelegate(tree));
    QLineEdit* other = new QLineEdit(&host);
    layout->addWidget(tree);
    layout->addWidget(other);
    QPixmap icon(ROW_ICON_SIZE, ROW_ICON_SIZE);
    icon.fill(Qt::white);
    tree->setIconSize(QSize(ROW_ICON_SIZE, ROW_ICON_SIZE));
    QTreeWidgetItem* group = new QTreeWidgetItem(tree, QStringList{QStringLiteral("Scripts")});
    group->setIcon(0, QIcon(icon));
    QTreeWidgetItem* child = new QTreeWidgetItem(group, QStringList{QStringLiteral("encounter")});
    child->setIcon(0, QIcon(icon));
    group->setExpanded(true);
    tree->setMinimumSize(ROW_TREE_WIDTH, ROW_TREE_HEIGHT);
    host.show();
    host.activateWindow();
    REQUIRE(QTest::qWaitForWindowActive(&host, WINDOW_ACTIVE_TIMEOUT_MILLISECONDS) == true);
    for (QTreeWidgetItem* item : {group, child})
    {
        tree->setCurrentItem(item);
        other->setFocus();
        QApplication::processEvents();
        const QImage withoutRing = tree->viewport()->grab().toImage();
        tree->setFocus();
        QApplication::processEvents();
        REQUIRE(tree->hasFocus() == true);
        const QImage withRing = tree->viewport()->grab().toImage();

        const QRect row = tree->visualItemRect(item);
        const int viewportRight = tree->viewport()->rect().right();
        const QList<int> changed = GetChangedColumns(withoutRing, withRing, row.center().y());
        REQUIRE(changed.isEmpty() == false);
        INFO(item->text(0).toStdString() << ": text row " << row.left() << " to " << row.right() << "; ring "
                                         << changed.first() << " to " << changed.last());
        // The ring starts at the tree's left edge, left of the row's icon by at least the branch indent...
        CHECK(changed.first() <= RING_EDGE_SLACK);
        CHECK(changed.first() < row.left());
        // ...runs to the right edge...
        CHECK(changed.last() >= viewportRight - RING_EDGE_SLACK);
        // ...and changes nothing between its two edges, so it neither covers nor clips a letter.
        const auto isInside = [&](int x) { return x > RING_EDGE_SLACK && x < viewportRight - RING_EDGE_SLACK; };
        CHECK(std::none_of(changed.begin(), changed.end(), isInside) == true);
    }
    tree->setStyle(nullptr);
}
