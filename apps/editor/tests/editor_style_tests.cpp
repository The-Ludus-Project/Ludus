#include "widget_fixture.h"

#include "design_tokens.h"
#include "internal/editor_style.h"
#include "internal/theme_colour.h"
#include "internal/theme_preferences.h"
#include "internal/workspace_style.h"

#include <ludus/foundation/base/types.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QCommonStyle>
#include <QDialog>
#include <QDir>
#include <QDockWidget>
#include <QDoubleSpinBox>
#include <QFont>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QList>
#include <QListWidget>
#include <QMainWindow>
#include <QMenu>
#include <QPainter>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRadioButton>
#include <QScrollBar>
#include <QSlider>
#include <QStatusBar>
#include <QStyle>
#include <QStyleOption>
#include <QStyleOptionComboBox>
#include <QTabBar>
#include <QTabWidget>
#include <QTableWidget>
#include <QTest>
#include <QToolBar>
#include <QToolButton>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <initializer_list>

using namespace ludus::editor;

namespace
{
constexpr QSize GALLERY_SIZE(900, 640);
constexpr int GALLERY_ROW_COUNT = 6;

/// One window with each control the workspace stylesheet styled, in the states a still image can show.
QMainWindow* MakeStyleGallery()
{
    QMainWindow* window = new QMainWindow;
    window->resize(GALLERY_SIZE);
    QToolBar* toolBar = window->addToolBar(QStringLiteral("Tools"));
    QToolButton* plain = new QToolButton;
    plain->setText(QStringLiteral("Plain"));
    QToolButton* checked = new QToolButton;
    checked->setText(QStringLiteral("Checked"));
    checked->setCheckable(true);
    checked->setChecked(true);
    QToolButton* toggleOn = new QToolButton;
    toggleOn->setText(QStringLiteral("Toggle on"));
    toggleOn->setProperty("visualRole", QStringLiteral("toggle"));
    toggleOn->setCheckable(true);
    toggleOn->setChecked(true);
    QToolButton* disabled = new QToolButton;
    disabled->setText(QStringLiteral("Disabled"));
    disabled->setEnabled(false);
    toolBar->addWidget(plain);
    toolBar->addWidget(checked);
    toolBar->addWidget(toggleOn);
    toolBar->addWidget(disabled);
    QTabWidget* tabs = new QTabWidget;
    QWidget* page = new QWidget;
    QVBoxLayout* layout = new QVBoxLayout(page);
    QHBoxLayout* buttons = new QHBoxLayout;
    QPushButton* normal = new QPushButton(QStringLiteral("Normal"));
    QPushButton* defaultButton = new QPushButton(QStringLiteral("Default"));
    defaultButton->setDefault(true);
    QPushButton* primary = new QPushButton(QStringLiteral("Primary"));
    primary->setProperty("visualRole", QStringLiteral("primary"));
    QPushButton* compact = new QPushButton(QStringLiteral("Compact"));
    compact->setProperty("density", QStringLiteral("compact"));
    QPushButton* toggled = new QPushButton(QStringLiteral("Checked"));
    toggled->setCheckable(true);
    toggled->setChecked(true);
    QPushButton* off = new QPushButton(QStringLiteral("Disabled"));
    off->setEnabled(false);
    for (QPushButton* button : {normal, defaultButton, primary, compact, toggled, off})
    {
        buttons->addWidget(button);
    }
    layout->addLayout(buttons);
    QHBoxLayout* fields = new QHBoxLayout;
    QLineEdit* line = new QLineEdit(QStringLiteral("Line edit"));
    QLineEdit* focused = new QLineEdit(QStringLiteral("Focused"));
    QDoubleSpinBox* spin = new QDoubleSpinBox;
    spin->setValue(2.5);
    QComboBox* combo = new QComboBox;
    combo->addItems({QStringLiteral("Combo box"), QStringLiteral("Second")});
    fields->addWidget(line);
    fields->addWidget(focused);
    fields->addWidget(spin);
    fields->addWidget(combo);
    layout->addLayout(fields);
    QHBoxLayout* toggles = new QHBoxLayout;
    QCheckBox* check = new QCheckBox(QStringLiteral("Check box"));
    check->setChecked(true);
    QRadioButton* radio = new QRadioButton(QStringLiteral("Radio"));
    radio->setChecked(true);
    QCheckBox* disabledCheck = new QCheckBox(QStringLiteral("Disabled check"));
    disabledCheck->setEnabled(false);
    QLabel* secondary = new QLabel(QStringLiteral("Secondary label"));
    secondary->setProperty("visualRole", QStringLiteral("secondary"));
    toggles->addWidget(check);
    toggles->addWidget(radio);
    toggles->addWidget(disabledCheck);
    toggles->addWidget(secondary);
    layout->addLayout(toggles);
    QHBoxLayout* views = new QHBoxLayout;
    QListWidget* list = new QListWidget;
    for (int row = 0; row < GALLERY_ROW_COUNT; ++row)
    {
        list->addItem(QStringLiteral("List item %1").arg(row));
    }
    list->setCurrentRow(1);
    QTableWidget* table = new QTableWidget(GALLERY_ROW_COUNT, 3);
    table->setHorizontalHeaderLabels({QStringLiteral("Name"), QStringLiteral("Kind"), QStringLiteral("Size")});
    for (int row = 0; row < GALLERY_ROW_COUNT; ++row)
    {
        table->setItem(row, 0, new QTableWidgetItem(QStringLiteral("Row %1").arg(row)));
    }
    QPlainTextEdit* text = new QPlainTextEdit(QStringLiteral("Plain text edit\nsecond line"));
    views->addWidget(list);
    views->addWidget(table);
    views->addWidget(text);
    layout->addLayout(views, 1);
    QGroupBox* group = new QGroupBox(QStringLiteral("Group box"));
    QHBoxLayout* groupLayout = new QHBoxLayout(group);
    groupLayout->addWidget(new QLabel(QStringLiteral("Label inside a group")));
    layout->addWidget(group);
    tabs->addTab(page, QStringLiteral("First"));
    tabs->addTab(new QWidget, QStringLiteral("Second"));
    tabs->addTab(new QWidget, QStringLiteral("Third"));
    window->setCentralWidget(tabs);
    QDockWidget* dock = new QDockWidget(QStringLiteral("Dock title"));
    dock->setWidget(new QLabel(QStringLiteral("Dock content")));
    window->addDockWidget(Qt::RightDockWidgetArea, dock);
    window->statusBar()->showMessage(QStringLiteral("Status bar message"));
    focused->setFocus();
    return window;
}
} // namespace

TEST_CASE("Style gallery renders for visual comparison", "[editor][style][.gallery]")
{
    const QString directory = qEnvironmentVariable("LUDUS_STYLE_GALLERY_DIR");
    if (directory.isEmpty() == true)
    {
        SKIP("Set LUDUS_STYLE_GALLERY_DIR to write gallery images");
    }
    QDir().mkpath(directory);
    const QPalette original = QApplication::palette();
    for (const bool isHighContrast : {false, true})
    {
        qputenv(HIGH_CONTRAST_VARIABLE, isHighContrast == true ? QByteArrayLiteral("1") : QByteArrayLiteral("0"));
        for (const bool isDark : {true, false})
        {
            // A system theme's palette: the style takes its colours from the tokens, the rest from here.
            QPalette base = original;
            const QColor background = isDark == true ? QColor(40, 40, 40) : QColor(240, 240, 240);
            const QColor foreground = isDark == true ? QColor(230, 230, 230) : QColor(20, 20, 20);
            base.setColor(QPalette::Window, background);
            base.setColor(QPalette::Button, background.lighter(120));
            base.setColor(QPalette::Base, background.darker(110));
            base.setColor(QPalette::WindowText, foreground);
            base.setColor(QPalette::Text, foreground);
            base.setColor(QPalette::ButtonText, foreground);
            QApplication::setPalette(base);
            QMainWindow* window = MakeStyleGallery();
            ApplyWorkspaceStyle(window);
            window->show();
            QTest::qWait(150);
            window->activateWindow();
            QTest::qWait(150);
            window->grab().save(QStringLiteral("%1/gallery-%2-%3.png")
                                    .arg(directory,
                                         isDark == true ? QStringLiteral("dark") : QStringLiteral("light"),
                                         isHighContrast == true ? QStringLiteral("high") : QStringLiteral("normal")));
            delete window;
        }
    }
    qputenv(HIGH_CONTRAST_VARIABLE, QByteArrayLiteral("0"));
    qunsetenv(HIGH_CONTRAST_VARIABLE);
    QApplication::setPalette(original);
}

TEST_CASE("Combo boxes keep room for their whole text and draw a small chevron", "[editor][style]")
{
    const bool hasSpacedLetters = GENERATE(false, true);
    CAPTURE(hasSpacedLetters);
    constexpr ludus::foundation::float64 LETTER_SPACING_PIXELS = 4;
    QWidget root;
    ApplyWorkspaceStyle(&root);
    QVBoxLayout* layout = new QVBoxLayout(&root);
    QList<QComboBox*> combos;
    for (const QString& text : {QStringLiteral("Default"), QStringLiteral("(asset default)"), QStringLiteral("Edit")})
    {
        QComboBox* combo = new QComboBox(&root);
        combo->setFocusPolicy(Qt::NoFocus);
        if (hasSpacedLetters == true)
        {
            QFont font = combo->font();
            font.setLetterSpacing(QFont::AbsoluteSpacing, LETTER_SPACING_PIXELS);
            combo->setFont(font);
        }
        combo->addItem(text);
        combo->addItem(text + QStringLiteral(" option"));
        layout->addWidget(combo);
        combos.append(combo);
    }
    root.show();
    QApplication::processEvents();
    for (QComboBox* combo : combos)
    {
        INFO(combo->currentText().toStdString());
        QStyleOptionComboBox option;
        option.initFrom(combo);
        const QRect field =
            combo->style()->subControlRect(QStyle::CC_ComboBox, &option, QStyle::SC_ComboBoxEditField, combo);
        const QRect arrow =
            combo->style()->subControlRect(QStyle::CC_ComboBox, &option, QStyle::SC_ComboBoxArrow, combo);
        // The sized-to-content combo fits its text and leaves the arrow its own column.
        CHECK(field.width() >= combo->fontMetrics().horizontalAdvance(combo->currentText()));
        for (ludus::foundation::int32 item = 0; item < combo->count(); ++item)
        {
            CHECK(field.width() >= combo->fontMetrics().horizontalAdvance(combo->itemText(item)));
        }
        CHECK(field.right() < arrow.left());
        CHECK(combo->rect().contains(arrow) == true);
        // The chevron stays inside its column and is small: a few pixels either way, not a platform-sized arrow.
        const QImage image = RenderWidgetAtLogicalSize(*combo);
        // The field's own fill: the input surface token, which sets fields apart from the panel.
        REQUIRE(GetEditorStyleOrNull() != nullptr);
        const QColor background = GetEditorStyleOrNull()->GetFieldFill(combo->palette());
        QRect inked;
        // Scan inside the edge so only the chevron can leave a mark.
        const QRect scan = arrow.adjusted(1, 1, -1, -1);
        for (int y = scan.top(); y <= scan.bottom(); ++y)
        {
            for (int x = scan.left(); x <= scan.right(); ++x)
            {
                if (image.pixelColor(x, y) != background)
                {
                    inked = inked.united(QRect(x, y, 1, 1));
                }
            }
        }
        CHECK(inked.isNull() == false);
        CHECK(inked.width() <= arrow.width() / 2 + 2);
        CHECK(inked.height() <= arrow.height() / 3);
    }
}

TEST_CASE("A menu button keeps its label and its chevron apart", "[editor][style]")
{
    constexpr int MIN_GAP_PIXELS = 2;
    QWidget root;
    ApplyWorkspaceStyle(&root);
    QVBoxLayout* layout = new QVBoxLayout(&root);
    QList<QToolButton*> buttons;
    for (const QString& text : {QStringLiteral("Add World Preset"), QStringLiteral("Add")})
    {
        QToolButton* button = new QToolButton(&root);
        button->setText(text);
        button->setPopupMode(QToolButton::InstantPopup);
        button->setMenu(new QMenu(button));
        button->setFocusPolicy(Qt::NoFocus);
        layout->addWidget(button);
        buttons.append(button);
    }
    root.show();
    QApplication::processEvents();
    for (QToolButton* button : buttons)
    {
        INFO(button->text().toStdString());
        // The button is sized for its whole label and the chevron beside it.
        CHECK(button->sizeHint().width() >=
              button->fontMetrics().horizontalAdvance(button->text()) +
                  button->style()->pixelMetric(QStyle::PM_MenuButtonIndicator, nullptr, button));
        const QImage image = RenderWidgetAtLogicalSize(*button);
        const QColor background = image.pixelColor(image.width() / 2, 1);
        // The inked columns inside the edge form the label, then the chevron: two runs with blank columns between.
        QList<bool> columns;
        for (int x = 2; x < image.width() - 2; ++x)
        {
            bool hasInk = false;
            for (int y = 2; y < image.height() - 2; ++y)
            {
                hasInk = hasInk == true || image.pixelColor(x, y) != background;
            }
            columns.append(hasInk);
        }
        int lastInk = -1;
        int chevronStart = -1;
        for (int x = static_cast<int>(columns.size()) - 1; x >= 0; --x)
        {
            if (columns[x] == true && lastInk < 0)
            {
                lastInk = x;
            }
            if (lastInk >= 0 && columns[x] == false)
            {
                chevronStart = x + 1;
                break;
            }
        }
        REQUIRE(lastInk >= 0);
        REQUIRE(chevronStart >= 0);
        int gap = 0;
        for (int x = chevronStart - 1; x >= 0 && columns[x] == false; --x)
        {
            ++gap;
        }
        CHECK(gap >= MIN_GAP_PIXELS);
        CHECK(chevronStart > static_cast<int>(columns.size()) / 2);
    }
}

TEST_CASE("A mode toggle that is on fills with the accent, one that is off keeps an edge, and a disclosure button "
          "does neither",
          "[editor][style]")
{
    QWidget root;
    ApplyWorkspaceStyle(&root);
    QHBoxLayout* layout = new QHBoxLayout(&root);
    const auto addButton = [&root, layout](const QString& text, bool isToggle, bool isChecked) {
        QToolButton* button = new QToolButton(&root);
        button->setText(text);
        button->setCheckable(true);
        button->setChecked(isChecked);
        button->setFocusPolicy(Qt::NoFocus);
        // Like the viewport toolbar's buttons, which draw no panel at rest unless the style asks for one.
        button->setAutoRaise(true);
        if (isToggle == true)
        {
            button->setProperty("visualRole", QStringLiteral("toggle"));
        }
        layout->addWidget(button);
        return button;
    };
    QToolButton* on = addButton(QStringLiteral("Force raster"), true, true);
    QToolButton* off = addButton(QStringLiteral("Stats"), true, false);
    QToolButton* disclosure = addButton(QStringLiteral("Advanced"), false, true);
    QToolButton* plain = addButton(QStringLiteral("Details"), false, false);
    root.show();
    QApplication::processEvents();
    const QColor accent = root.palette().color(QPalette::Link);
    // Sample the padding left of the label: inside the one-pixel edge, clear of the rounded corners.
    constexpr ludus::foundation::int32 BODY_SAMPLE_X = 3;
    const auto sampleInside = [](QToolButton* button) {
        const QImage image = RenderWidgetAtLogicalSize(*button);
        return image.pixelColor(BODY_SAMPLE_X, image.height() / 2);
    };
    CHECK(sampleInside(on) == accent);
    CHECK(sampleInside(off) != accent);
    // Opening a disclosure changes no mode, so it keeps the quieter edge-only look.
    CHECK(sampleInside(disclosure) != accent);
    // A switch that is off still shows its edge in the control border token, so Work Light reads as a switch next
    // to a lit Stats rather than as a plain label; a plain tool button shows nothing until hovered.
    const auto sampleEdge = [](QToolButton* button) {
        const QImage image = RenderWidgetAtLogicalSize(*button);
        return image.pixelColor(0, image.height() / 2);
    };
    const QColor offEdge = sampleEdge(off);
    CHECK(offEdge != sampleEdge(plain));
    CHECK(offEdge != sampleInside(off));
    on->setEnabled(false);
    QApplication::processEvents();
    CHECK(sampleInside(on) != accent);
}

namespace
{
/// The grey a platform style paints when it draws a push button's bevel natively.
constexpr QRgb NATIVE_BEVEL_RGB = 0x313b43;

/// A platform style that draws push-button bevels itself instead of through PE_PanelButtonCommand, the way macOS
/// does, so a test on any platform can check the editor's primary fill survives it.
class NativeBevelStyle final : public QCommonStyle
{
public:
    void drawControl(ControlElement element,
                     const QStyleOption* option,
                     QPainter* painter,
                     const QWidget* widgetOrNull) const override
    {
        if (element == CE_PushButtonBevel)
        {
            painter->fillRect(option->rect, QColor::fromRgb(NATIVE_BEVEL_RGB));
            return;
        }
        QCommonStyle::drawControl(element, option, painter, widgetOrNull);
    }
};
} // namespace

TEST_CASE("A primary button fills with the accent even where the platform draws bevels natively", "[editor][style]")
{
    // On macOS the Repair project button kept its accent label colour on the grey native bevel: dark text on grey,
    // which read as a disabled button although it was enabled.
    QWidget root;
    ApplyWorkspaceStyle(&root);
    EditorStyle style(new NativeBevelStyle);
    style.Refresh();
    QHBoxLayout* layout = new QHBoxLayout(&root);
    QPushButton* primary = new QPushButton(QStringLiteral("Repair project"), &root);
    primary->setProperty("visualRole", QStringLiteral("primary"));
    QPushButton* plain = new QPushButton(QStringLiteral("Check again"), &root);
    for (QPushButton* button : {primary, plain})
    {
        button->setStyle(&style);
        button->setFocusPolicy(Qt::NoFocus);
        layout->addWidget(button);
    }
    root.show();
    QApplication::processEvents();
    const QColor accent = root.palette().color(QPalette::Link);
    const QColor nativeBevel = QColor::fromRgb(NATIVE_BEVEL_RGB);
    // Sample the padding left of the label: inside the one-pixel edge, clear of the rounded corners.
    constexpr qreal BODY_SAMPLE_X = 3.0;
    const auto sampleInside = [](QPushButton* button) {
        const QImage image = button->grab().toImage();
        const qreal scale = image.devicePixelRatio();
        return image.pixelColor(static_cast<int>(BODY_SAMPLE_X * scale), image.height() / 2);
    };
    CHECK(sampleInside(primary) == accent);
    CHECK(sampleInside(plain) != accent);
    CHECK(sampleInside(plain) != nativeBevel);
    // A disabled primary button drops the accent, so enabled and disabled stay distinguishable.
    primary->setEnabled(false);
    QApplication::processEvents();
    CHECK(sampleInside(primary) != accent);
    for (QPushButton* button : {primary, plain})
    {
        button->setStyle(nullptr);
    }
}

TEST_CASE("A dialog fills one button: its primary action, or its default when it declares none", "[editor][style]")
{
    // Qt moves the default to the button with keyboard focus, so tabbing to Browse... in New Project filled it beside
    // Create Project and two buttons competed for the same meaning.
    QDialog dialog;
    ApplyWorkspaceStyle(&dialog);
    QHBoxLayout* layout = new QHBoxLayout(&dialog);
    QPushButton* browse = new QPushButton(QStringLiteral("Browse..."), &dialog);
    QPushButton* cancel = new QPushButton(QStringLiteral("Cancel"), &dialog);
    QPushButton* create = new QPushButton(QStringLiteral("Create Project"), &dialog);
    create->setProperty("visualRole", QStringLiteral("primary"));
    for (QPushButton* button : {browse, cancel, create})
    {
        layout->addWidget(button);
    }
    browse->setDefault(true);
    dialog.show();
    QApplication::processEvents();
    const QColor accent = dialog.palette().color(QPalette::Link);
    // Between the widest focus ring and the label.
    constexpr qreal BODY_SAMPLE_X = 5.0;
    const auto isFilled = [&accent](QPushButton* button) { // ludus-style: inferred-type: closure
        const QImage image = button->grab().toImage();
        return image.pixelColor(static_cast<int>(BODY_SAMPLE_X * image.devicePixelRatio()), image.height() / 2) ==
               accent;
    };
    const auto getEdge = [](QPushButton* button) { // ludus-style: inferred-type: closure
        const QImage image = button->grab().toImage();
        return image.pixelColor(0, image.height() / 2);
    };
    browse->clearFocus();
    REQUIRE(browse->isDefault() == true);
    CHECK(isFilled(create) == true);
    CHECK(isFilled(browse) == false);
    CHECK(isFilled(cancel) == false);
    // Return still presses the default, so its edge says which button that is.
    CHECK(getEdge(browse) == accent);
    CHECK(getEdge(cancel) != accent);

    // A primary action that is not ready yet does not hand its emphasis to another button.
    create->setEnabled(false);
    CHECK(isFilled(create) == false);
    CHECK(isFilled(browse) == false);

    // One that the dialog does not show leaves the default as the only emphasis.
    create->hide();
    CHECK(isFilled(browse) == true);
    CHECK(isFilled(cancel) == false);
}

TEST_CASE("Tabs below their content draw the accent rule on the edge facing it", "[editor][style]")
{
    QWidget root;
    ApplyWorkspaceStyle(&root);
    QVBoxLayout* layout = new QVBoxLayout(&root);
    QTabBar* bar = new QTabBar(&root);
    bar->setShape(QTabBar::RoundedSouth);
    bar->setFocusPolicy(Qt::NoFocus);
    bar->addTab(QStringLiteral("Properties"));
    bar->addTab(QStringLiteral("Live Inspector"));
    bar->setCurrentIndex(0);
    layout->addWidget(bar);
    root.show();
    QApplication::processEvents();
    const QRect tab = bar->tabRect(0);
    const QImage image = RenderWidgetAtLogicalSize(*bar);
    const QColor accent = bar->palette().color(QPalette::Link);
    const int centre = tab.center().x();
    // The rule is on the top edge, toward the content above, and not on the outer edge.
    CHECK(image.pixelColor(centre, tab.top()) == accent);
    CHECK(image.pixelColor(centre, tab.bottom()) != accent);
    // The unselected tab carries no rule.
    CHECK(image.pixelColor(bar->tabRect(1).center().x(), bar->tabRect(1).top()) != accent);
}

namespace
{
/// Pixels of exactly colour inside rect of image (logical rect scaled to the image's pixels).
int CountColourPixels(const QImage& image, const QRect& logicalRect, const QColor& colour)
{
    const qreal scale = image.devicePixelRatio();
    const QRect rect(static_cast<int>(logicalRect.x() * scale),
                     static_cast<int>(logicalRect.y() * scale),
                     static_cast<int>(logicalRect.width() * scale),
                     static_cast<int>(logicalRect.height() * scale));
    int count = 0;
    for (int y = std::max(0, rect.top()); y <= std::min(image.height() - 1, rect.bottom()); ++y)
    {
        for (int x = std::max(0, rect.left()); x <= std::min(image.width() - 1, rect.right()); ++x)
        {
            count += image.pixelColor(x, y).rgb() == colour.rgb() ? 1 : 0;
        }
    }
    return count;
}
} // namespace

TEST_CASE("Keyboard focus draws the same accent ring on check boxes, radio buttons and sliders",
          "[editor][style][keyboard]")
{
    QWidget root;
    ApplyWorkspaceStyle(&root);
    QVBoxLayout* layout = new QVBoxLayout(&root);
    QCheckBox* check = new QCheckBox(QStringLiteral("Check box"), &root);
    QRadioButton* radio = new QRadioButton(QStringLiteral("Radio"), &root);
    QSlider* slider = new QSlider(Qt::Horizontal, &root);
    layout->addWidget(check);
    layout->addWidget(radio);
    layout->addWidget(slider);
    root.show();
    root.activateWindow();
    REQUIRE(QTest::qWaitForWindowActive(&root) == true);
    const QColor accent = root.palette().color(QPalette::Link);
    for (QWidget* control : std::initializer_list<QWidget*>{check, radio, slider})
    {
        INFO(control->metaObject()->className());
        control->clearFocus();
        QApplication::processEvents();
        CHECK(CountColourPixels(control->grab().toImage(), control->rect(), accent) == 0);
        control->setFocus(Qt::TabFocusReason);
        QApplication::processEvents();
        CHECK(CountColourPixels(control->grab().toImage(), control->rect(), accent) > 0);
    }
}

TEST_CASE("A focused list rings its current row, selected or not; an unfocused list does not",
          "[editor][style][keyboard]")
{
    constexpr int ROW_COUNT = 4;
    QWidget root;
    ApplyWorkspaceStyle(&root);
    QVBoxLayout* layout = new QVBoxLayout(&root);
    QListWidget* list = new QListWidget(&root);
    QLineEdit* elsewhere = new QLineEdit(&root);
    for (int row = 0; row < ROW_COUNT; ++row)
    {
        list->addItem(QStringLiteral("Row %1").arg(row));
    }
    layout->addWidget(list);
    layout->addWidget(elsewhere);
    root.show();
    root.activateWindow();
    REQUIRE(QTest::qWaitForWindowActive(&root) == true);
    const QColor accent = root.palette().color(QPalette::Link);
    const auto ringPixels = [list, &accent](int row) {
        const QRect rowRect = list->visualItemRect(list->item(row));
        return CountColourPixels(list->viewport()->grab().toImage(), rowRect, accent);
    };
    // Current but not selected: the ring is the only marker of where the arrow keys are.
    list->setCurrentRow(1, QItemSelectionModel::NoUpdate);
    list->setFocus(Qt::TabFocusReason);
    QApplication::processEvents();
    CHECK(ringPixels(1) > 0);
    CHECK(ringPixels(2) == 0);
    // Selected and current: the selection fill and the ring both show.
    list->setCurrentRow(2);
    QApplication::processEvents();
    CHECK(ringPixels(2) > 0);
    CHECK(ringPixels(1) == 0);
    elsewhere->setFocus(Qt::TabFocusReason);
    QApplication::processEvents();
    CHECK(ringPixels(2) == 0);
}

TEST_CASE("A ghost combo box draws no body at rest, and a toolbar separator is a short one-pixel rule",
          "[editor][style][toolbar]")
{
    QWidget root;
    ApplyWorkspaceStyle(&root);
    EditorStyle style;
    style.Refresh();
    QHBoxLayout* layout = new QHBoxLayout(&root);
    QComboBox* ghost = new QComboBox(&root);
    ghost->setProperty("visualRole", QStringLiteral("ghost"));
    QComboBox* plain = new QComboBox(&root);
    for (QComboBox* combo : {ghost, plain})
    {
        combo->addItem(QStringLiteral("Lit"));
        combo->setStyle(&style);
        combo->setFocusPolicy(Qt::NoFocus);
        layout->addWidget(combo);
    }
    root.show();
    QApplication::processEvents();
    // The first pixel inside the edge, left of the text: the window shows through a ghost combo at rest.
    constexpr int BODY_SAMPLE_X = 2;
    const QColor window = root.palette().color(QPalette::Window);
    const QImage ghostImage = RenderWidgetAtLogicalSize(*ghost);
    const QImage plainImage = RenderWidgetAtLogicalSize(*plain);
    CHECK(ghostImage.pixelColor(BODY_SAMPLE_X, ghostImage.height() / 2) == window);
    CHECK(plainImage.pixelColor(BODY_SAMPLE_X, plainImage.height() / 2) != window);
    for (QComboBox* combo : {ghost, plain})
    {
        combo->setStyle(nullptr);
    }

    // A separator in a horizontal toolbar is a vertical rule one pixel wide and 16 pixels tall, centred.
    constexpr QSize SEPARATOR_AREA(8, 28);
    constexpr int RULE_LENGTH = 16;
    QImage separator(SEPARATOR_AREA, QImage::Format_ARGB32_Premultiplied);
    separator.fill(Qt::black);
    {
        QPainter painter(&separator);
        QStyleOption option;
        option.rect = QRect(QPoint(0, 0), SEPARATOR_AREA);
        option.state = QStyle::State_Horizontal;
        style.drawPrimitive(QStyle::PE_IndicatorToolBarSeparator, &option, &painter, nullptr);
    }
    int ruleWidth = 0;
    int ruleHeight = 0;
    for (int x = 0; x < SEPARATOR_AREA.width(); ++x)
    {
        int columnPixels = 0;
        for (int y = 0; y < SEPARATOR_AREA.height(); ++y)
        {
            columnPixels += separator.pixelColor(x, y) != QColor(Qt::black) ? 1 : 0;
        }
        ruleWidth += columnPixels > 0 ? 1 : 0;
        ruleHeight = std::max(ruleHeight, columnPixels);
    }
    CHECK(ruleWidth == 1);
    CHECK(ruleHeight == RULE_LENGTH);
}

TEST_CASE("Tabs and their pane read as one surface: one edge, the open tab merged with the pane, no second line",
          "[editor][style][tabs]")
{
    constexpr ludus::foundation::int32 SURFACE_WIDTH = 420;
    constexpr ludus::foundation::int32 SURFACE_HEIGHT = 220;
    constexpr ludus::foundation::int32 RIGHT_OF_TABS_INSET = 6;
    constexpr ludus::foundation::int32 ACCENT_RULE_ROW = 1;
    for (const bool isDark : {true, false})
    {
        INFO((isDark == true ? "dark" : "light"));
        const QPalette original = QApplication::palette();
        QApplication::setPalette(MakeEditorPalette(original, isDark, false));
        QWidget root;
        ApplyWorkspaceStyle(&root);
        QVBoxLayout* layout = new QVBoxLayout(&root);
        layout->setContentsMargins(0, 0, 0, 0);
        QTabWidget* tabs = new QTabWidget(&root);
        tabs->addTab(new QLabel(QStringLiteral("Lights page"), tabs), QStringLiteral("Lights"));
        tabs->addTab(new QLabel(QStringLiteral("Materials page"), tabs), QStringLiteral("Materials"));
        tabs->addTab(new QLabel(QStringLiteral("Environment page"), tabs), QStringLiteral("Environment"));
        layout->addWidget(tabs);
        // A focused tab bar rings the open tab, which is a different mark from the one under test.
        tabs->tabBar()->setFocusPolicy(Qt::NoFocus);
        tabs->setCurrentIndex(1);
        root.resize(SURFACE_WIDTH, SURFACE_HEIGHT);
        root.show();
        QApplication::processEvents();
        const QImage image = RenderWidgetAtLogicalSize(*tabs);
        const QTabBar* bar = tabs->tabBar();
        const QPoint barOrigin = bar->geometry().topLeft();
        const auto tabCentreX = [&](ludus::foundation::int32 index) {
            return barOrigin.x() + bar->tabRect(index).center().x();
        };
        const ludus::foundation::int32 openX = tabCentreX(1);
        const ludus::foundation::int32 closedX = tabCentreX(2);
        const ludus::foundation::int32 rightX = image.width() - 1 - RIGHT_OF_TABS_INSET;
        const QColor accent = root.palette().color(QPalette::Link);
        const QColor edge = image.pixelColor(0, 0);
        REQUIRE(edge != accent);
        // One edge runs round the strip and the pane: the top row across, and both sides from the top to the bottom.
        for (ludus::foundation::int32 x = 0; x < image.width(); ++x)
        {
            CHECK(image.pixelColor(x, 0) == edge);
        }
        for (ludus::foundation::int32 y = 0; y < image.height(); ++y)
        {
            CHECK(image.pixelColor(0, y) == edge);
            CHECK(image.pixelColor(image.width() - 1, y) == edge);
        }
        // The rule between strip and pane: the first edge-coloured row below the top, right of the tabs.
        ludus::foundation::int32 ruleY = 1;
        while (ruleY < image.height() && image.pixelColor(rightX, ruleY) != edge)
        {
            ++ruleY;
        }
        REQUIRE(ruleY < image.height() - 1);
        const QColor pane = image.pixelColor(openX, ruleY + 1);
        // The open tab covers the rule, so its fill runs into the pane; a closed tab leaves it, as the strip does.
        CHECK(image.pixelColor(openX, ruleY) == pane);
        CHECK(image.pixelColor(closedX, ruleY) == edge);
        CHECK(image.pixelColor(rightX, ruleY) == edge);
        // The strip right of the tabs matches the closed tabs, not the pane: no step where the tabs end.
        const QColor strip = image.pixelColor(closedX, ruleY - 1);
        CHECK(image.pixelColor(rightX, ruleY - 1) == strip);
        CHECK(strip != pane);
        // No second line beside the rule.
        CHECK(image.pixelColor(closedX, ruleY - 1) != edge);
        CHECK(image.pixelColor(closedX, ruleY + 1) != edge);
        CHECK(image.pixelColor(openX, ruleY - 1) != edge);
        // The accent marks the open tab's top, inside the edge, and not its bottom, which is the pane's.
        CHECK(image.pixelColor(openX, ACCENT_RULE_ROW) == accent);
        CHECK(image.pixelColor(openX, ruleY - 1) != accent);
        CHECK(image.pixelColor(openX, ruleY) != accent);
        CHECK(image.pixelColor(closedX, ACCENT_RULE_ROW) != accent);
        QApplication::setPalette(original);
    }
}

TEST_CASE("Item views leave the macOS focus halo off, since the editor rings their frame and current row",
          "[editor][style]")
{
    // QTreeView asks the platform for its own halo around the whole view; the editor's ring would be a second
    // marker in another colour and corner radius.
    QWidget root;
    ApplyWorkspaceStyle(&root);
    QVBoxLayout* layout = new QVBoxLayout(&root);
    QTreeWidget* tree = new QTreeWidget(&root);
    QListWidget* list = new QListWidget(&root);
    layout->addWidget(tree);
    layout->addWidget(list);
    root.show();
    QApplication::processEvents();
    CHECK(tree->testAttribute(Qt::WA_MacShowFocusRect) == false);
    CHECK(list->testAttribute(Qt::WA_MacShowFocusRect) == false);
}

TEST_CASE("Fields take the input surface, and hover and pressed take their own surfaces rather than the accent",
          "[editor][style][design-tokens]")
{
    QWidget root;
    ApplyWorkspaceStyle(&root);
    EditorStyle style;
    style.Refresh();
    constexpr QSize BODY_SIZE(80, 26);
    const auto sampleButton = [&style, &root, BODY_SIZE](QStyle::State state) {
        QImage image(BODY_SIZE, QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::black);
        QPainter painter(&image);
        QStyleOptionButton option;
        option.rect = QRect(QPoint(0, 0), BODY_SIZE);
        option.state = QStyle::State_Enabled | state;
        option.palette = root.palette();
        style.drawPrimitive(QStyle::PE_PanelButtonCommand, &option, &painter, nullptr);
        painter.end();
        return image.pixelColor(BODY_SIZE.width() / 2, BODY_SIZE.height() / 2);
    };
    CHECK(sampleButton(QStyle::State_None) == GetThemeQColour(design::ThemeColour::SurfaceRaised));
    CHECK(sampleButton(QStyle::State_MouseOver) == GetThemeQColour(design::ThemeColour::SurfaceHover));
    CHECK(sampleButton(QStyle::State_Sunken) == GetThemeQColour(design::ThemeColour::SurfacePressed));
    // A checked button is selected, which keeps the selection surface.
    CHECK(sampleButton(QStyle::State_On) == GetThemeQColour(design::ThemeColour::AccentSurface));
    CHECK(sampleButton(QStyle::State_MouseOver) != sampleButton(QStyle::State_Sunken));

    QHBoxLayout* layout = new QHBoxLayout(&root);
    QLineEdit* field = new QLineEdit(QStringLiteral("Field"), &root);
    QLineEdit* tinted = new QLineEdit(QStringLiteral("Tinted"), &root);
    QPalette tint = tinted->palette();
    const QColor tintColour = GetThemeQColour(design::ThemeColour::StatusDangerSurface);
    tint.setColor(QPalette::Base, tintColour);
    tinted->setPalette(tint);
    for (QLineEdit* line : {field, tinted})
    {
        line->setStyle(&style);
        line->setFocusPolicy(Qt::NoFocus);
        layout->addWidget(line);
    }
    root.show();
    QApplication::processEvents();
    // Inside the edge, left of the text.
    constexpr int FIELD_SAMPLE_X = 2;
    const QImage fieldImage = RenderWidgetAtLogicalSize(*field);
    const QImage tintedImage = RenderWidgetAtLogicalSize(*tinted);
    CHECK(fieldImage.pixelColor(FIELD_SAMPLE_X, fieldImage.height() / 2) ==
          GetThemeQColour(design::ThemeColour::SurfaceInput));
    // A field whose owner chose its own fill (a validation tint) keeps it.
    CHECK(tintedImage.pixelColor(FIELD_SAMPLE_X, tintedImage.height() / 2) == tintColour);
    for (QLineEdit* line : {field, tinted})
    {
        line->setStyle(nullptr);
    }
}

TEST_CASE("Holding a button changes its fill before the release acts, whatever its role and state",
          "[editor][style][design-tokens]")
{
    const QByteArray previousContrast = qgetenv(HIGH_CONTRAST_VARIABLE);
    const bool hasPreviousContrast = qEnvironmentVariableIsSet(HIGH_CONTRAST_VARIABLE);
    const QPalette originalPalette = QApplication::palette();
    const bool isDark = GENERATE(true, false);
    const bool isHighContrast = GENERATE(false, true);
    CAPTURE(isDark, isHighContrast);
    qputenv(HIGH_CONTRAST_VARIABLE, isHighContrast == true ? QByteArrayLiteral("1") : QByteArrayLiteral("0"));
    QApplication::setPalette(MakeEditorPalette(originalPalette, isDark, isHighContrast));
    EditorStyle style;
    style.Refresh();
    // Left of the label, inside the edge.
    constexpr int SAMPLE_X = 5;
    constexpr QSize BUTTON_SIZE(120, 30);
    const auto sample = [&style, BUTTON_SIZE](QAbstractButton& inoutButton, bool isHovered, bool isHeld) {
        inoutButton.setDown(isHeld);
        QImage image(BUTTON_SIZE, QImage::Format_ARGB32_Premultiplied);
        image.fill(GetThemeQColour(design::ThemeColour::SurfaceWorkspace));
        QPainter painter(&image);
        const auto setPointer = [isHovered](QStyleOption& inoutOption) {
            inoutOption.state.setFlag(QStyle::State_MouseOver, isHovered);
            inoutOption.state.setFlag(QStyle::State_HasFocus, false);
        };
        if (QPushButton* pushButtonOrNull = qobject_cast<QPushButton*>(&inoutButton); pushButtonOrNull != nullptr)
        {
            QStyleOptionButton option;
            option.initFrom(pushButtonOrNull);
            option.state.setFlag(QStyle::State_On, pushButtonOrNull->isChecked());
            option.state.setFlag(QStyle::State_Sunken, pushButtonOrNull->isDown());
            setPointer(option);
            style.drawPrimitive(QStyle::PE_PanelButtonCommand, &option, &painter, pushButtonOrNull);
        }
        else
        {
            QStyleOption option;
            option.initFrom(&inoutButton);
            option.state.setFlag(QStyle::State_On, inoutButton.isChecked());
            option.state.setFlag(QStyle::State_Sunken, inoutButton.isDown());
            setPointer(option);
            style.drawPrimitive(QStyle::PE_PanelButtonTool, &option, &painter, &inoutButton);
        }
        painter.end();
        inoutButton.setDown(false);
        return image.pixelColor(SAMPLE_X, BUTTON_SIZE.height() / 2);
    };
    const auto checkHeld = [&sample, BUTTON_SIZE](QAbstractButton& inoutButton, const QString& role, bool isOn) {
        inoutButton.resize(BUTTON_SIZE);
        inoutButton.setProperty("visualRole", role);
        inoutButton.setCheckable(isOn);
        inoutButton.setChecked(isOn);
        INFO(inoutButton.metaObject()->className() << " role '" << role.toStdString() << "' on " << isOn);
        // A pointer is already over the button it presses; the keyboard holds one without hovering it.
        for (const bool isHovered : {false, true})
        {
            CAPTURE(isHovered);
            CHECK(sample(inoutButton, isHovered, true) != sample(inoutButton, isHovered, false));
        }
        inoutButton.setEnabled(false);
        CHECK(sample(inoutButton, false, true) == sample(inoutButton, false, false));
        inoutButton.setEnabled(true);
    };
    for (const bool isOn : {false, true})
    {
        for (const char* role : {"", "primary", "segment", "ghost"})
        {
            QPushButton button(QStringLiteral("Label"));
            checkHeld(button, QString::fromLatin1(role), isOn);
        }
        for (const char* role : {"", "toggle"})
        {
            QToolButton button;
            checkHeld(button, QString::fromLatin1(role), isOn);
        }
    }
    QPushButton primary(QStringLiteral("Save"));
    primary.resize(BUTTON_SIZE);
    primary.setProperty("visualRole", QStringLiteral("primary"));
    CHECK(sample(primary, true, true) == GetThemeQColour(design::ThemeColour::AccentPrimaryActive));
    QApplication::setPalette(originalPalette);
    if (hasPreviousContrast == true)
    {
        qputenv(HIGH_CONTRAST_VARIABLE, previousContrast);
    }
    else
    {
        qunsetenv(HIGH_CONTRAST_VARIABLE);
    }
}

TEST_CASE("Size tokens set icon sizes and the heights of fields, buttons, rows and tab strips",
          "[editor][style][design-tokens]")
{
    QWidget root;
    ApplyWorkspaceStyle(&root);
    EditorStyle style;
    style.Refresh();
    CHECK(style.pixelMetric(QStyle::PM_SmallIconSize, nullptr, nullptr) == design::SIZE_ICON);
    CHECK(style.pixelMetric(QStyle::PM_ButtonIconSize, nullptr, nullptr) == design::SIZE_ICON);
    CHECK(style.pixelMetric(QStyle::PM_TabBarIconSize, nullptr, nullptr) == design::SIZE_ICON);
    CHECK(style.pixelMetric(QStyle::PM_ToolBarIconSize, nullptr, nullptr) == design::SIZE_TOOL_BAR_ICON);
    QVBoxLayout* layout = new QVBoxLayout(&root);
    QLineEdit* field = new QLineEdit(QStringLiteral("Field"), &root);
    QPushButton* button = new QPushButton(QStringLiteral("Button"), &root);
    QComboBox* combo = new QComboBox(&root);
    combo->addItem(QStringLiteral("Choice"));
    QDoubleSpinBox* spin = new QDoubleSpinBox(&root);
    QTabBar* tabs = new QTabBar(&root);
    tabs->addTab(QStringLiteral("First"));
    QListWidget* list = new QListWidget(&root);
    list->addItem(QStringLiteral("Row"));
    const QList<QWidget*> widgets = {field, button, combo, spin, tabs, list};
    for (QWidget* widget : widgets)
    {
        widget->setStyle(&style);
        layout->addWidget(widget);
    }
    root.show();
    QApplication::processEvents();
    for (QWidget* control : {static_cast<QWidget*>(field),
                             static_cast<QWidget*>(button),
                             static_cast<QWidget*>(combo),
                             static_cast<QWidget*>(spin)})
    {
        INFO(control->metaObject()->className());
        CHECK(control->sizeHint().height() >= design::SIZE_CONTROL);
    }
    CHECK(tabs->tabRect(0).height() >= design::SIZE_HEADER);
    CHECK(list->sizeHintForRow(0) >= design::SIZE_ROW);
    for (QWidget* widget : widgets)
    {
        widget->setStyle(nullptr);
    }
}

TEST_CASE("Fields and buttons keep a quiet edge at rest and the control edge under the pointer, and the gap between "
          "docks is workspace",
          "[editor][style][design-tokens]")
{
    QWidget root;
    ApplyWorkspaceStyle(&root);
    EditorStyle style;
    style.Refresh();
    constexpr QSize BODY_SIZE(80, 26);
    const auto sampleTopEdge = [&style, &root, BODY_SIZE](QStyle::PrimitiveElement element, QStyle::State state) {
        QImage image(BODY_SIZE, QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::black);
        QPainter painter(&image);
        QStyleOptionFrame option;
        option.rect = QRect(QPoint(0, 0), BODY_SIZE);
        option.state = QStyle::State_Enabled | state;
        option.palette = root.palette();
        option.lineWidth = 1;
        style.drawPrimitive(element, &option, &painter, nullptr);
        painter.end();
        return image.pixelColor(BODY_SIZE.width() / 2, 0);
    };
    const QColor subtle = GetThemeQColour(design::ThemeColour::BorderSubtle);
    const QColor control = GetThemeQColour(design::ThemeColour::BorderControl);
    const QColor accent = GetThemeQColour(design::ThemeColour::AccentPrimary);
    if (GetThemePreferences().IsHighContrast == false)
    {
        CHECK(sampleTopEdge(QStyle::PE_PanelLineEdit, QStyle::State_None) == subtle);
        CHECK(sampleTopEdge(QStyle::PE_PanelButtonCommand, QStyle::State_None) == subtle);
    }
    CHECK(sampleTopEdge(QStyle::PE_PanelLineEdit, QStyle::State_MouseOver) == control);
    CHECK(sampleTopEdge(QStyle::PE_PanelButtonCommand, QStyle::State_MouseOver) == control);
    // Keyboard focus keeps the accent ring.
    CHECK(sampleTopEdge(QStyle::PE_PanelLineEdit, QStyle::State_HasFocus) == accent);

    QImage gap(QSize(4, 40), QImage::Format_ARGB32_Premultiplied);
    gap.fill(Qt::black);
    {
        QPainter painter(&gap);
        QStyleOption option;
        option.rect = gap.rect();
        style.drawPrimitive(QStyle::PE_IndicatorDockWidgetResizeHandle, &option, &painter, nullptr);
    }
    CHECK(gap.pixelColor(1, gap.height() / 2) == GetThemeQColour(design::ThemeColour::SurfaceWorkspace));
}

TEST_CASE("Scroll bars are thin, without arrow buttons, where the platform's do not float over the content",
          "[editor][style][design-tokens]")
{
    QWidget root;
    ApplyWorkspaceStyle(&root);
    EditorStyle style;
    style.Refresh();
    if (style.baseStyle()->styleHint(QStyle::SH_ScrollBar_Transient, nullptr, nullptr) != 0)
    {
        SKIP("This platform's scroll bars float over the content and keep their native look");
    }
    CHECK(style.pixelMetric(QStyle::PM_ScrollBarExtent, nullptr, nullptr) == design::SIZE_SCROLL_BAR);
    constexpr int BAR_LENGTH = 300;
    constexpr int PAGE_STEP = 100;
    constexpr int MAXIMUM = 900;
    for (const Qt::Orientation orientation : {Qt::Vertical, Qt::Horizontal})
    {
        INFO((orientation == Qt::Vertical ? "vertical" : "horizontal"));
        QScrollBar* bar = new QScrollBar(orientation, &root);
        bar->setStyle(&style);
        bar->setRange(0, MAXIMUM);
        bar->setPageStep(PAGE_STEP);
        bar->setValue(MAXIMUM);
        bar->resize(orientation == Qt::Vertical ? QSize(design::SIZE_SCROLL_BAR, BAR_LENGTH)
                                                : QSize(BAR_LENGTH, design::SIZE_SCROLL_BAR));
        QStyleOptionSlider option;
        option.initFrom(bar);
        option.orientation = orientation;
        option.minimum = bar->minimum();
        option.maximum = bar->maximum();
        option.sliderPosition = bar->sliderPosition();
        option.sliderValue = bar->value();
        option.pageStep = bar->pageStep();
        option.singleStep = bar->singleStep();
        option.upsideDown = false;
        option.state |= orientation == Qt::Horizontal ? QStyle::State_Horizontal : QStyle::State_None;
        const QRect groove = style.subControlRect(QStyle::CC_ScrollBar, &option, QStyle::SC_ScrollBarGroove, bar);
        const QRect handle = style.subControlRect(QStyle::CC_ScrollBar, &option, QStyle::SC_ScrollBarSlider, bar);
        CHECK(style.subControlRect(QStyle::CC_ScrollBar, &option, QStyle::SC_ScrollBarAddLine, bar).isEmpty() == true);
        CHECK(style.subControlRect(QStyle::CC_ScrollBar, &option, QStyle::SC_ScrollBarSubLine, bar).isEmpty() == true);
        CHECK(groove == bar->rect());
        CHECK(groove.contains(handle) == true);
        // A tenth of the content is visible, so the handle is a tenth of the bar, at its far end for the last value.
        const int handleLength = orientation == Qt::Vertical ? handle.height() : handle.width();
        CHECK(handleLength == BAR_LENGTH * PAGE_STEP / (MAXIMUM + PAGE_STEP));
        CHECK((orientation == Qt::Vertical ? handle.bottom() : handle.right()) ==
              (orientation == Qt::Vertical ? groove.bottom() : groove.right()));
        CHECK(style.hitTestComplexControl(QStyle::CC_ScrollBar, &option, handle.center(), bar) ==
              QStyle::SC_ScrollBarSlider);
        bar->setStyle(nullptr);
    }
}

TEST_CASE("High contrast keeps the control edge on fields and buttons at rest", "[editor][style][design-tokens]")
{
    const QByteArray previous = qgetenv(HIGH_CONTRAST_VARIABLE);
    const bool hasPreviousValue = qEnvironmentVariableIsSet(HIGH_CONTRAST_VARIABLE);
    qputenv(HIGH_CONTRAST_VARIABLE, QByteArrayLiteral("1"));
    {
        QWidget root;
        ApplyWorkspaceStyle(&root);
        EditorStyle style;
        style.Refresh();
        REQUIRE(GetThemePreferences().IsHighContrast == true);
        constexpr QSize BODY_SIZE(80, 26);
        const QColor control = GetThemeQColour(design::ThemeColour::BorderControl);
        for (const QStyle::PrimitiveElement element : {QStyle::PE_PanelLineEdit, QStyle::PE_PanelButtonCommand})
        {
            QImage image(BODY_SIZE, QImage::Format_ARGB32_Premultiplied);
            image.fill(Qt::black);
            QPainter painter(&image);
            QStyleOptionFrame option;
            option.rect = QRect(QPoint(0, 0), BODY_SIZE);
            option.state = QStyle::State_Enabled;
            option.palette = root.palette();
            option.lineWidth = 1;
            style.drawPrimitive(element, &option, &painter, nullptr);
            painter.end();
            CHECK(image.pixelColor(BODY_SIZE.width() / 2, 0) == control);
        }
    }
    if (hasPreviousValue == true)
    {
        qputenv(HIGH_CONTRAST_VARIABLE, previous);
    }
    else
    {
        qunsetenv(HIGH_CONTRAST_VARIABLE);
    }
}
