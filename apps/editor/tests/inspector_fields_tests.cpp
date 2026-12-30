#include "internal/editor_style.h"
#include "internal/inspector_fields.h"
#include "internal/world_workspace.h"

#include <ludus/foundation/base/types.h>

#include <cmath>
#include <limits>

#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QColorDialog>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFormLayout>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPoint>
#include <QPointer>
#include <QPushButton>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QToolButton>
#include <QTreeWidget>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

using namespace ludus::editor;
using ludus::foundation::float32;
using ludus::foundation::float64;
using ludus::foundation::int32;

namespace
{
/// Latitude and longitude as a World file stores them after a float32 round trip.
constexpr float64 STORED_LATITUDE = 43.46527099609375;
constexpr float64 STORED_LONGITUDE = -80.52229309082031;
constexpr float64 DEGREE_SCRUB_STEP = 1.0;
constexpr float64 COLOUR_SCRUB_STEP = 0.005;
constexpr float64 METRE_SCRUB_STEP = 0.01;
constexpr float64 WIDE_RANGE_MINIMUM = 0.0;
constexpr float64 WIDE_RANGE_MAXIMUM = 500.0;
constexpr float64 WIDE_RANGE_STEP = 0.5;
constexpr int32 SCRUB_DISTANCE = 10;
constexpr int32 SCRUB_PAST_LIMIT = 100000;
constexpr float64 SCRUBBED_TEN_PIXELS = 0.1;
constexpr float64 SCRUBBED_START = 1.0;
constexpr int GRAB_X = 4;
constexpr int GRAB_Y = 4;
constexpr int WORKSPACE_WIDTH = 1100;
constexpr int WORKSPACE_HEIGHT = 800;
constexpr int DISPLAY_GREY = 128;
constexpr float64 GREY_LINEAR = 0.2158605;
constexpr int SWATCH_TOLERANCE = 1;
constexpr int SETTLE_MILLISECONDS = 50;
/// Room beside a whole identifier for the row's copy button and spacing.
constexpr int32 WIDE_ROW_MARGIN = 80;
const QString LONG_IDENTIFIER = QStringLiteral("0b2d8a4c-77f1-4a0e-9c35-6e1f2a3b4c5d");

QByteArray Read(const QString& path)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::ReadOnly));
    return file.readAll();
}
void Write(const QString& path, const QByteArray& bytes)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly));
    REQUIRE(file.write(bytes) == bytes.size());
}
QString MakeStarterProject(const QTemporaryDir& directory)
{
    REQUIRE(directory.isValid());
    const QDir root(QFileInfo(directory.path()).canonicalFilePath());
    REQUIRE(root.mkdir(QStringLiteral("authoring")));
    Write(root.filePath(QStringLiteral("authoring/world.schema.json")),
          Read(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/examples/live-edit-game/authoring/world.schema.json")));
    const QString path = root.filePath(QStringLiteral("authoring/starter.world.json"));
    Write(path,
          Read(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/examples/live-edit-game/authoring/starter.world.json")));
    return path;
}
QRect GetRectangleIn(const QWidget& ancestor, const QWidget& widget)
{
    return {widget.mapTo(&ancestor, QPoint(0, 0)), widget.size()};
}
void MoveScrubPointer(ScrubLabel& inoutLabel, const QPoint& pointerGlobal, Qt::KeyboardModifiers modifiers)
{
    QMouseEvent event(QEvent::MouseMove,
                      QPointF(inoutLabel.mapFromGlobal(pointerGlobal)),
                      QPointF(pointerGlobal),
                      Qt::NoButton,
                      Qt::LeftButton,
                      modifiers);
    QApplication::sendEvent(&inoutLabel, &event);
}
} // namespace

TEST_CASE("Scrubbing a label changes the number by a step per pixel", "[editor][inspector]")
{
    const ScrubSettings settings{ .Minimum = -10.0, .Maximum = 10.0, .Step = 0.01 };
    CHECK(ComputeScrubbedValue(SCRUBBED_START, SCRUB_DISTANCE, settings, Qt::NoModifier) ==
          Catch::Approx(SCRUBBED_START + SCRUBBED_TEN_PIXELS));
    CHECK(ComputeScrubbedValue(SCRUBBED_START, -SCRUB_DISTANCE, settings, Qt::NoModifier) ==
          Catch::Approx(SCRUBBED_START - SCRUBBED_TEN_PIXELS));
    // Shift is fine and Control is coarse, in the same direction as the plain drag.
    const float64 plain = ComputeScrubbedValue(0.0, SCRUB_DISTANCE, settings, Qt::NoModifier);
    const float64 fine = ComputeScrubbedValue(0.0, SCRUB_DISTANCE, settings, Qt::ShiftModifier);
    const float64 coarse = ComputeScrubbedValue(0.0, SCRUB_DISTANCE, settings, Qt::ControlModifier);
    CHECK(fine > 0.0);
    CHECK(fine < plain);
    CHECK(coarse > plain);
    // The range holds in either direction.
    CHECK(ComputeScrubbedValue(0.0, SCRUB_PAST_LIMIT, settings, Qt::NoModifier) == Catch::Approx(settings.Maximum));
    CHECK(ComputeScrubbedValue(0.0, -SCRUB_PAST_LIMIT, settings, Qt::NoModifier) == Catch::Approx(settings.Minimum));
    CHECK(ComputeScrubbedValue(0.1, 20, settings, Qt::NoModifier) == Catch::Approx(0.3));
}

TEST_CASE("Scrub steps follow the unit and the range of a field", "[editor][inspector]")
{
    CHECK(GetScrubStep(QStringLiteral("°"), -360.0, 360.0) == Catch::Approx(DEGREE_SCRUB_STEP));
    CHECK(GetScrubStep(QString(), 0.0, 1.0) == Catch::Approx(COLOUR_SCRUB_STEP));
    CHECK(GetScrubStep(QStringLiteral("m"), -1e6, 1e6) == Catch::Approx(METRE_SCRUB_STEP));
    CHECK(GetScrubStep(QStringLiteral("×"), 1e-6, 1e3) == Catch::Approx(METRE_SCRUB_STEP));
    CHECK(GetScrubStep(QString(), WIDE_RANGE_MINIMUM, WIDE_RANGE_MAXIMUM) == Catch::Approx(WIDE_RANGE_STEP));
    // Never so small a drag does nothing, nor so large a pixel jumps the whole range.
    CHECK(GetScrubStep(QString(), 0.0, 1e9) <= 1.0);
    CHECK(GetScrubStep(QString(), 0.0, 5.0) >= 0.001);
}

TEST_CASE("An identifier row holds the whole identifier and elides its middle only when the row is narrow",
          "[editor][inspector]")
{
    IdentifierRow row(LONG_IDENTIFIER, nullptr);
    row.show();
    const ElidedLabel* textOrNull = row.findChild<ElidedLabel*>(QStringLiteral("inspectorIdentifierText"));
    REQUIRE(textOrNull != nullptr);
    // The label's text is the identifier itself, never a fixed head and tail with the middle already gone.
    CHECK(textOrNull->text() == LONG_IDENTIFIER);
    CHECK(textOrNull->toolTip().contains(LONG_IDENTIFIER) == true);

    // Wide enough: every character shows.
    const int32 wholeWidth = textOrNull->fontMetrics().horizontalAdvance(LONG_IDENTIFIER);
    row.resize(wholeWidth + WIDE_ROW_MARGIN, row.sizeHint().height());
    QApplication::processEvents();
    CHECK(textOrNull->IsElided() == false);
    CHECK(textOrNull->GetShownText() == LONG_IDENTIFIER);

    // Narrow: it shows as much as fits, with the start and the end of the identifier on either side of the gap.
    row.resize(wholeWidth / 2, row.sizeHint().height());
    QApplication::processEvents();
    CHECK(textOrNull->IsElided() == true);
    CHECK(textOrNull->GetShownText().startsWith(LONG_IDENTIFIER.left(1)) == true);
    CHECK(textOrNull->GetShownText().endsWith(LONG_IDENTIFIER.right(1)) == true);
    CHECK(textOrNull->GetShownText().size() > LONG_IDENTIFIER.size() / 4);
    // A long identifier does not widen the row: it asks for no more than its minimum.
    CHECK(textOrNull->sizeHint().width() == textOrNull->minimumSizeHint().width());

    QToolButton* copyOrNull = row.findChild<QToolButton*>(QStringLiteral("inspectorIdentifierCopy"));
    REQUIRE(copyOrNull != nullptr);
    QApplication::clipboard()->setText(QStringLiteral("before"));
    copyOrNull->click();
    CHECK(QApplication::clipboard()->text() == LONG_IDENTIFIER);
    CHECK(row.GetIdentifier() == LONG_IDENTIFIER);
}

TEST_CASE("A breadcrumb label gives up its folders first and keeps the name and the unsaved mark",
          "[editor][inspector][breadcrumb]")
{
    const QString separator = QStringLiteral(" › ");
    const QString mark = QStringLiteral("● ");
    const QString name = QStringLiteral("level-02");
    ElidedLabel label(mark + QStringLiteral("authoring") + separator + QStringLiteral("campaign") + separator + name,
                      nullptr);
    label.SetBreadcrumb(separator, mark);
    label.SetIsFlexibleWidth(true);
    label.show();
    const auto widthOf = [&label](const QString& text) { return label.fontMetrics().horizontalAdvance(text); };
    const int32 wholeWidth = widthOf(label.text());
    // Wide enough: the whole breadcrumb shows and is not elided.
    label.resize(wholeWidth + WIDE_ROW_MARGIN, label.sizeHint().height());
    QApplication::processEvents();
    CHECK(label.IsElided() == false);
    CHECK(label.GetShownText() == label.text());
    // A little short: the outermost folder goes, not letters from the name.
    label.resize(wholeWidth - widthOf(QStringLiteral("authoring")) / 2, label.sizeHint().height());
    QApplication::processEvents();
    CHECK(label.IsElided() == true);
    CHECK(label.GetShownText() ==
          mark + QStringLiteral("…") + separator + QStringLiteral("campaign") + separator + name);
    // Shorter again: only the name stays, after the folders' marker.
    label.resize(widthOf(mark + QStringLiteral("…") + separator + name) + 1, label.sizeHint().height());
    QApplication::processEvents();
    CHECK(label.GetShownText() == mark + QStringLiteral("…") + separator + name);
    // At its minimum the name still reads whole beside the mark and the folders' marker, and a layout cannot
    // squeeze the label below that.
    CHECK(label.minimumSizeHint().width() >= widthOf(mark + QStringLiteral("…") + separator + name));
    CHECK(label.sizeHint().width() == label.minimumSizeHint().width());
    // Narrower than any layout allows: the folders' marker goes, then the name's middle gives way; its end and the
    // unsaved mark stay.
    label.resize(widthOf(mark + QStringLiteral("lev…02")), label.sizeHint().height());
    QApplication::processEvents();
    CHECK(label.GetShownText().startsWith(mark) == true);
    CHECK(label.GetShownText().endsWith(QStringLiteral("02")) == true);
    CHECK(label.GetShownText().contains(QStringLiteral("…")) == true);
    // The text itself is never changed, so a tooltip and accessible name read the whole path.
    CHECK(label.text() ==
          mark + QStringLiteral("authoring") + separator + QStringLiteral("campaign") + separator + name);
}

TEST_CASE("Dragging an axis letter scrubs its field and reports the edit", "[editor][inspector]")
{
    QWidget host;
    QLineEdit field(QStringLiteral("1"), &host);
    QLineEdit other(QStringLiteral("5"), &host);
    int scrubbedCount = 0;
    const QVector<VectorComponent> components{
    {
        .Name = QStringLiteral("X"),
        .FieldOrNull = &field,
        .Settings = { .Minimum = -100.0, .Maximum = 100.0, .Step = 0.5 },
    },
                                              {
                                                  .Name = QStringLiteral("Y"),
                                                  .FieldOrNull = &other,
                                                  .Settings = { .Minimum = -100.0, .Maximum = 100.0, .Step = 0.5 },
                                              }};
    QWidget* row = MakeVectorRow(components, QStringLiteral("m"), &host, [&scrubbedCount]() { ++scrubbedCount; });
    host.resize(320, 40);
    row->resize(320, 40);
    host.show();
    QSignalSpy edited(&field, &QLineEdit::textEdited);
    ScrubLabel* labelOrNull = row->findChild<ScrubLabel*>(QStringLiteral("inspectorScrub:X"));
    REQUIRE(labelOrNull != nullptr);
    QTest::mousePress(labelOrNull, Qt::LeftButton, Qt::NoModifier, QPoint(GRAB_X, GRAB_Y));
    CHECK(labelOrNull->IsScrubbing() == true);
    QTest::mouseMove(labelOrNull, QPoint(GRAB_X + SCRUB_DISTANCE, GRAB_Y));
    QTest::mouseRelease(labelOrNull, Qt::LeftButton, Qt::NoModifier, QPoint(GRAB_X + SCRUB_DISTANCE, GRAB_Y));
    CHECK(labelOrNull->IsScrubbing() == false);
    CHECK(field.text().toDouble() == Catch::Approx(1.0 + SCRUB_DISTANCE * 0.5));
    CHECK(other.text() == QStringLiteral("5"));
    CHECK(scrubbedCount >= 1);
    CHECK(edited.count() >= 1);
    // The letters and fields sit on one line, with the unit after them.
    QLabel* unitOrNull = row->findChild<QLabel*>(QStringLiteral("inspectorUnit"));
    REQUIRE(unitOrNull != nullptr);
    CHECK(unitOrNull->text() == QStringLiteral("m"));
    CHECK(GetRectangleIn(host, field).top() < GetRectangleIn(host, other).bottom());
    CHECK(GetRectangleIn(host, other).top() < GetRectangleIn(host, field).bottom());
    CHECK(GetRectangleIn(host, field).right() < GetRectangleIn(host, other).left());
}

TEST_CASE("A held axis label applies sensitivity only to new movement", "[editor][inspector][scrub]")
{
    QWidget host;
    QLineEdit field(QStringLiteral("1"), &host);
    constexpr int32 NORMAL_PIXELS = 4;
    constexpr int32 COARSE_PIXELS = 3;
    constexpr float64 STEP = 0.125;
    constexpr float64 MAXIMUM = 2;
    ScrubLabel label(QStringLiteral("X"), field, { .Minimum = 0, .Maximum = MAXIMUM, .Step = STEP }, &host);
    host.show();

    const QPoint grab(GRAB_X, GRAB_Y);
    const QPoint startGlobal = label.mapToGlobal(grab);
    const auto move = [&label, startGlobal](int32 pixels, Qt::KeyboardModifiers modifiers) {
        MoveScrubPointer(label, startGlobal + QPoint(pixels, 0), modifiers);
    };
    QSignalSpy scrubbed(&label, &ScrubLabel::Scrubbed);

    QTest::mousePress(&label, Qt::LeftButton, Qt::NoModifier, grab);
    move(NORMAL_PIXELS, Qt::NoModifier);
    REQUIRE(field.text().toDouble() == Catch::Approx(1.5));

    move(NORMAL_PIXELS, Qt::ShiftModifier);
    CHECK(field.text().toDouble() == Catch::Approx(1.5));
    CHECK(scrubbed.count() == 1);
    move(NORMAL_PIXELS + 2, Qt::ShiftModifier);
    CHECK(field.text().toDouble() == Catch::Approx(1.525));
    move(NORMAL_PIXELS + 1, Qt::ShiftModifier);
    CHECK(field.text().toDouble() == Catch::Approx(1.5125));

    move(NORMAL_PIXELS + 1, Qt::ControlModifier);
    CHECK(field.text().toDouble() == Catch::Approx(1.5125));
    CHECK(scrubbed.count() == 3);
    move(NORMAL_PIXELS, Qt::ControlModifier);
    CHECK(field.text().toDouble() == Catch::Approx(0.2625));
    move(NORMAL_PIXELS + COARSE_PIXELS, Qt::ControlModifier);
    CHECK(field.text().toDouble() == MAXIMUM);

    move(NORMAL_PIXELS + COARSE_PIXELS, Qt::NoModifier);
    CHECK(field.text().toDouble() == MAXIMUM);
    CHECK(scrubbed.count() == 5);
    move(NORMAL_PIXELS + COARSE_PIXELS - 1, Qt::NoModifier);
    QTest::mouseRelease(&label, Qt::LeftButton, Qt::NoModifier, grab + QPoint(NORMAL_PIXELS + COARSE_PIXELS - 1, 0));
    CHECK(field.text().toDouble() == Catch::Approx(MAXIMUM - STEP));
    CHECK(label.IsScrubbing() == false);
}

TEST_CASE("A click on an axis letter focuses the field without changing it", "[editor][inspector]")
{
    QWidget host;
    QLineEdit field(QStringLiteral("2.5"), &host);
    const QVector<VectorComponent> components{
    {
        .Name = QStringLiteral("Z"),
        .FieldOrNull = &field,
        .Settings = { .Minimum = 0.0, .Maximum = 10.0, .Step = 0.1 },
    }};
    QWidget* row = MakeVectorRow(components, QString(), &host, []() {});
    host.resize(200, 40);
    row->resize(200, 40);
    host.show();
    ScrubLabel* labelOrNull = row->findChild<ScrubLabel*>(QStringLiteral("inspectorScrub:Z"));
    REQUIRE(labelOrNull != nullptr);
    QTest::mouseClick(labelOrNull, Qt::LeftButton, Qt::NoModifier, QPoint(GRAB_X, GRAB_Y));
    CHECK(field.text() == QStringLiteral("2.5"));
    CHECK(host.focusWidget() == &field);
}

TEST_CASE("A colour swatch follows its fields and writes the picked colour back", "[editor][inspector]")
{
    QWidget host;
    QLineEdit red(QStringLiteral("1"), &host);
    QLineEdit green(QStringLiteral("0"), &host);
    QLineEdit blue(QStringLiteral("0"), &host);
    ColourSwatch swatch(red, green, blue, &host);
    CHECK(swatch.GetDisplayColour() == QColor(255, 0, 0));
    green.setText(QStringLiteral("1"));
    CHECK(swatch.GetDisplayColour() == QColor(255, 255, 0));
    // Half linear is brighter than half displayed: the swatch shows what the renderer outputs.
    red.setText(QStringLiteral("0.5"));
    CHECK(swatch.GetDisplayColour().red() > DISPLAY_GREY);
    // Text that is not a number gives no colour rather than a wrong one.
    blue.setText(QStringLiteral("-"));
    CHECK(swatch.GetDisplayColour().isValid() == false);

    QSignalSpy picked(&swatch, &ColourSwatch::Picked);
    swatch.SetDisplayColour(QColor(DISPLAY_GREY, DISPLAY_GREY, DISPLAY_GREY));
    CHECK(picked.count() == 1);
    CHECK(red.text().toDouble() == Catch::Approx(GREY_LINEAR).margin(0.001));
    CHECK(green.text().toDouble() == Catch::Approx(GREY_LINEAR).margin(0.001));
    CHECK(blue.text().toDouble() == Catch::Approx(GREY_LINEAR).margin(0.001));
    CHECK(std::abs(swatch.GetDisplayColour().red() - DISPLAY_GREY) <= SWATCH_TOLERANCE);
}

TEST_CASE("The colour picker writes the fields while it is open and Cancel restores their exact text",
          "[editor][inspector]")
{
    // More digits than a picker colour holds, so a rounded copy would not pass for the original.
    const QString originalRed = QStringLiteral("0.123456");
    QWidget host;
    QLineEdit red(originalRed, &host);
    QLineEdit green(QStringLiteral("0.5"), &host);
    QLineEdit blue(QStringLiteral("0.25"), &host);
    ColourSwatch swatch(red, green, blue, &host);
    host.show();
    QSignalSpy started(&swatch, &ColourSwatch::PickStarted);
    QSignalSpy picked(&swatch, &ColourSwatch::Picked);
    QSignalSpy reverted(&swatch, &ColourSwatch::PickReverted);
    const auto open = [&swatch]() {
        swatch.click();
        return swatch.findChild<QColorDialog*>(QStringLiteral("inspectorColourPicker"));
    };

    SECTION("Cancel after a drag")
    {
        QPointer<QColorDialog> picker = open();
        REQUIRE(picker != nullptr);
        CHECK(started.count() == 1);
        CHECK(picked.count() == 0);
        picker->setCurrentColor(QColor(DISPLAY_GREY, DISPLAY_GREY, DISPLAY_GREY));
        CHECK(red.text().toDouble() == Catch::Approx(GREY_LINEAR).margin(0.001));
        CHECK(picked.count() == 1);
        picker->setCurrentColor(QColor(255, 0, 0));
        CHECK(red.text() == QStringLiteral("1"));
        CHECK(picked.count() == 2);
        CHECK(reverted.count() == 0);
        picker->reject();
        CHECK(red.text() == originalRed);
        CHECK(green.text() == QStringLiteral("0.5"));
        CHECK(blue.text() == QStringLiteral("0.25"));
        CHECK(reverted.count() == 1);
    }
    SECTION("Accept a new colour")
    {
        QPointer<QColorDialog> picker = open();
        REQUIRE(picker != nullptr);
        picker->setCurrentColor(QColor(255, 0, 0));
        picker->accept();
        CHECK(red.text() == QStringLiteral("1"));
        CHECK(green.text() == QStringLiteral("0"));
        // The preview already wrote this colour.
        CHECK(picked.count() == 1);
        CHECK(reverted.count() == 0);
    }
    SECTION("Accept the opening colour")
    {
        QPointer<QColorDialog> picker = open();
        REQUIRE(picker != nullptr);
        picker->accept();
        CHECK(red.text() == originalRed);
        CHECK(picked.count() == 0);
        CHECK(reverted.count() == 0);
    }
    SECTION("Cancel restores text that is not a number")
    {
        blue.setText(QStringLiteral("-"));
        QPointer<QColorDialog> picker = open();
        REQUIRE(picker != nullptr);
        picker->setCurrentColor(QColor(255, 0, 0));
        CHECK(blue.text() == QStringLiteral("0"));
        picker->reject();
        CHECK(blue.text() == QStringLiteral("-"));
        CHECK(reverted.count() == 1);
    }
}

TEST_CASE("Linear and display colours convert both ways", "[editor][inspector]")
{
    CHECK(ConvertLinearToDisplayColour(0.0, 0.0, 0.0) == QColor(0, 0, 0));
    CHECK(ConvertLinearToDisplayColour(1.0, 1.0, 1.0) == QColor(255, 255, 255));
    float64 red = 0;
    float64 green = 0;
    float64 blue = 0;
    ConvertDisplayToLinearColour(QColor(255, 0, 128), red, green, blue);
    CHECK(red == Catch::Approx(1.0));
    CHECK(green == Catch::Approx(0.0));
    const QColor roundTrip = ConvertLinearToDisplayColour(red, green, blue);
    CHECK(roundTrip == QColor(255, 0, 128));
}

TEST_CASE("The world inspector shows compact transform rows and short identifiers", "[editor][inspector][world]")
{
    // The main window installs the Editor style before it builds World. Without it, the native fields can be too wide
    // for one line in the narrower window of a small screen.
    InstallEditorStyle();
    QTemporaryDir dir;
    const QString path = MakeStarterProject(dir);
    WorldWorkspace view;
    view.SetProject(dir.path(), 1);
    REQUIRE(view.Open(path));
    view.resize(WORKSPACE_WIDTH, WORKSPACE_HEIGHT);
    view.show();
    QTreeWidget* listOrNull = view.findChild<QTreeWidget*>(QStringLiteral("worldEntities"));
    REQUIRE(listOrNull != nullptr);
    listOrNull->setCurrentItem(listOrNull->topLevelItem(0), 0, QItemSelectionModel::ClearAndSelect);
    QTest::qWait(SETTLE_MILLISECONDS);
    QWidget* window = view.window();

    // Position, rotation and scale each take one line of three fields instead of nine stacked rows.
    const auto find = [window](const char* key) {
        QLineEdit* fieldOrNull =
            window->findChild<QLineEdit*>(QStringLiteral("worldField:") + QString::fromLatin1(key));
        REQUIRE(fieldOrNull != nullptr);
        return fieldOrNull;
    };
    const QRect x = GetRectangleIn(*window, *find("transform/x"));
    const QRect y = GetRectangleIn(*window, *find("transform/y"));
    const QRect z = GetRectangleIn(*window, *find("transform/z"));
    CAPTURE(view.width(), x.width(), find("transform/x")->minimumWidth());
    CHECK(x.top() < y.bottom());
    CHECK(y.top() < x.bottom());
    CHECK(y.top() < z.bottom());
    CHECK(x.right() < y.left());
    CHECK(y.right() < z.left());
    const QRect rotationX = GetRectangleIn(*window, *find("transform/rx"));
    CHECK(rotationX.top() >= x.bottom());
    CHECK(window->findChild<ScrubLabel*>(QStringLiteral("inspectorScrub:X")) != nullptr);

    // Dragging the X letter edits the draft through the same path as typing.
    ScrubLabel* scrubOrNull = window->findChild<ScrubLabel*>(QStringLiteral("inspectorScrub:X"));
    REQUIRE(scrubOrNull != nullptr);
    const QString before = find("transform/x")->text();
    QTest::mousePress(scrubOrNull, Qt::LeftButton, Qt::NoModifier, QPoint(GRAB_X, GRAB_Y));
    QTest::mouseMove(scrubOrNull, QPoint(GRAB_X + SCRUB_DISTANCE, GRAB_Y));
    QTest::mouseRelease(scrubOrNull, Qt::LeftButton, Qt::NoModifier, QPoint(GRAB_X + SCRUB_DISTANCE, GRAB_Y));
    CHECK(find("transform/x")->text() != before);
    CHECK(view.Dirty() == true);

    // The stable identifier is short with a copy button, and the full text is what is copied.
    IdentifierRow* identifierOrNull = window->findChild<IdentifierRow*>(QStringLiteral("worldEntityIdentifier"));
    REQUIRE(identifierOrNull != nullptr);
    CHECK(identifierOrNull->GetIdentifier().isEmpty() == false);
    identifierOrNull->Copy();
    CHECK(QApplication::clipboard()->text() == identifierOrNull->GetIdentifier());
}

TEST_CASE("World transform scrubs reset or apply as one undoable edit", "[editor][inspector][world][scrub]")
{
    QTemporaryDir directory;
    const QString path = MakeStarterProject(directory);
    WorldWorkspace workspace;
    workspace.SetProject(directory.path(), 1);
    REQUIRE(workspace.Open(path) == true);
    workspace.resize(WORKSPACE_WIDTH, WORKSPACE_HEIGHT);
    workspace.show();

    QTreeWidget* entitiesOrNull = workspace.findChild<QTreeWidget*>(QStringLiteral("worldEntities"));
    REQUIRE(entitiesOrNull != nullptr);
    entitiesOrNull->setCurrentItem(entitiesOrNull->topLevelItem(0), 0, QItemSelectionModel::ClearAndSelect);
    QWidget* window = workspace.window();
    const auto getField = [window](const QString& axis) -> QLineEdit& {
        QLineEdit* fieldOrNull = window->findChild<QLineEdit*>(QStringLiteral("worldField:transform/") + axis);
        REQUIRE(fieldOrNull != nullptr);
        return *fieldOrNull;
    };
    const auto getAcceptedTransform = [&workspace]() {
        return workspace.Document()
            .Entity(QStringLiteral("starter.cube"))
            .value(QStringLiteral("components"))
            .toObject()
            .value(QStringLiteral("transform"))
            .toObject();
    };
    constexpr float64 SCRUBBED_POSITION = 0.11;
    const QString x = QStringLiteral("x");
    const QString y = QStringLiteral("y");
    const QString z = QStringLiteral("z");
    const QString originalX = getField(x).text();
    const QString originalY = getField(y).text();
    const QString originalZ = getField(z).text();
    const QJsonObject originalTransform = getAcceptedTransform();
    REQUIRE(originalTransform.contains(x) == true);
    REQUIRE(workspace.CanUndo() == false);

    const auto scrubPosition =
        [&getField, &x, &y, &z, &originalY, &originalZ, &originalTransform, &getAcceptedTransform]() {
            QLineEdit& field = getField(x);
            ScrubLabel* labelOrNull = field.parentWidget()->findChild<ScrubLabel*>(QStringLiteral("inspectorScrub:X"));
            REQUIRE(labelOrNull != nullptr);
            const QPoint grab(GRAB_X, GRAB_Y);
            const QPoint startGlobal = labelOrNull->mapToGlobal(grab);
            const QPoint normalEnd(SCRUB_DISTANCE, 0);
            const QPoint fineEnd(SCRUB_DISTANCE * 2, 0);
            QTest::mousePress(labelOrNull, Qt::LeftButton, Qt::NoModifier, grab);
            MoveScrubPointer(*labelOrNull, startGlobal + normalEnd, Qt::NoModifier);
            CHECK(field.text().toDouble() == Catch::Approx(SCRUBBED_TEN_PIXELS));
            MoveScrubPointer(*labelOrNull, startGlobal + normalEnd, Qt::ShiftModifier);
            CHECK(field.text().toDouble() == Catch::Approx(SCRUBBED_TEN_PIXELS));
            MoveScrubPointer(*labelOrNull, startGlobal + fineEnd, Qt::ShiftModifier);
            QTest::mouseRelease(labelOrNull, Qt::LeftButton, Qt::ShiftModifier, grab + fineEnd);
            CHECK(field.text().toDouble() == Catch::Approx(SCRUBBED_POSITION));
            CHECK(getField(y).text() == originalY);
            CHECK(getField(z).text() == originalZ);
            CHECK(getAcceptedTransform() == originalTransform);
        };

    scrubPosition();
    QPushButton* resetOrNull = window->findChild<QPushButton*>(QStringLiteral("worldReset"));
    REQUIRE(resetOrNull != nullptr);
    REQUIRE(resetOrNull->isEnabled() == true);
    resetOrNull->click();
    CHECK(getField(x).text() == originalX);
    CHECK(getAcceptedTransform() == originalTransform);
    CHECK(workspace.Dirty() == false);
    CHECK(workspace.CanUndo() == false);

    scrubPosition();
    QPushButton* applyOrNull = window->findChild<QPushButton*>(QStringLiteral("worldApply"));
    REQUIRE(applyOrNull != nullptr);
    REQUIRE(applyOrNull->isEnabled() == true);
    applyOrNull->click();
    QJsonObject expectedTransform = originalTransform;
    const QJsonObject appliedTransform = getAcceptedTransform();
    CHECK(appliedTransform.value(x).toDouble() == Catch::Approx(SCRUBBED_POSITION));
    expectedTransform.insert(x, appliedTransform.value(x));
    CHECK(appliedTransform == expectedTransform);
    REQUIRE(workspace.CanUndo() == true);
    workspace.Undo();
    CHECK(getAcceptedTransform() == originalTransform);
    CHECK(getField(x).text() == originalX);
    CHECK(workspace.CanUndo() == false);
}

TEST_CASE("The world inspector shows a swatch beside colour channels", "[editor][inspector][world]")
{
    QTemporaryDir dir;
    const QString path = MakeStarterProject(dir);
    WorldWorkspace view;
    view.SetProject(dir.path(), 1);
    REQUIRE(view.Open(path));
    view.resize(WORKSPACE_WIDTH, WORKSPACE_HEIGHT);
    view.show();
    QTreeWidget* listOrNull = view.findChild<QTreeWidget*>(QStringLiteral("worldEntities"));
    REQUIRE(listOrNull != nullptr);
    listOrNull->setCurrentItem(listOrNull->topLevelItem(0), 0, QItemSelectionModel::ClearAndSelect);
    QAction* lightOrNull = view.window()->findChild<QAction*>(QStringLiteral("worldAttach:light"));
    REQUIRE(lightOrNull != nullptr);
    lightOrNull->trigger();
    QTest::qWait(SETTLE_MILLISECONDS);
    ColourSwatch* swatchOrNull = view.window()->findChild<ColourSwatch*>(QStringLiteral("inspectorColourSwatch"));
    REQUIRE(swatchOrNull != nullptr);
    QLineEdit* redOrNull = view.window()->findChild<QLineEdit*>(QStringLiteral("worldField:light/r"));
    REQUIRE(redOrNull != nullptr);
    const QString before = redOrNull->text();
    swatchOrNull->SetDisplayColour(QColor(0, 0, 0));
    CHECK(redOrNull->text() != before);
    CHECK(view.Dirty() == true);
}

TEST_CASE("World previews a colour while its picker is open and Cancel leaves nothing to apply",
          "[editor][inspector][world]")
{
    QTemporaryDir dir;
    const QString path = MakeStarterProject(dir);
    WorldWorkspace view;
    view.SetProject(dir.path(), 1);
    REQUIRE(view.Open(path));
    view.resize(WORKSPACE_WIDTH, WORKSPACE_HEIGHT);
    view.show();
    QTreeWidget* listOrNull = view.findChild<QTreeWidget*>(QStringLiteral("worldEntities"));
    REQUIRE(listOrNull != nullptr);
    listOrNull->setCurrentItem(listOrNull->topLevelItem(0), 0, QItemSelectionModel::ClearAndSelect);
    QAction* lightOrNull = view.window()->findChild<QAction*>(QStringLiteral("worldAttach:light"));
    REQUIRE(lightOrNull != nullptr);
    lightOrNull->trigger();
    QTest::qWait(SETTLE_MILLISECONDS);
    ColourSwatch* swatchOrNull = view.window()->findChild<ColourSwatch*>(QStringLiteral("inspectorColourSwatch"));
    REQUIRE(swatchOrNull != nullptr);
    QLineEdit* redOrNull = view.window()->findChild<QLineEdit*>(QStringLiteral("worldField:light/r"));
    QLineEdit* intensityOrNull = view.window()->findChild<QLineEdit*>(QStringLiteral("worldField:light/intensity"));
    QWidget* footerOrNull = view.window()->findChild<QWidget*>(QStringLiteral("worldCommitFooter"));
    REQUIRE(redOrNull != nullptr);
    REQUIRE(intensityOrNull != nullptr);
    REQUIRE(footerOrNull != nullptr);
    REQUIRE(footerOrNull->isHidden() == true);
    REQUIRE(listOrNull->isEnabled() == true);
    const QString before = redOrNull->text();
    const QJsonObject applied = view.Document().Draft();
    const bool hasPendingEdit = GENERATE(false, true);
    CAPTURE(hasPendingEdit);
    if (hasPendingEdit == true)
    {
        intensityOrNull->setText(QStringLiteral("7"));
        Q_EMIT intensityOrNull->textEdited(intensityOrNull->text());
        REQUIRE(footerOrNull->isHidden() == false);
    }

    QSignalSpy drawn(&view, &WorldWorkspace::DrawnDraftChanged);
    swatchOrNull->click();
    QPointer<QColorDialog> picker = swatchOrNull->findChild<QColorDialog*>(QStringLiteral("inspectorColourPicker"));
    REQUIRE(picker != nullptr);
    if (hasPendingEdit == true)
    {
        REQUIRE(drawn.wait() == true);
        drawn.clear();
    }
    picker->setCurrentColor(QColor(0, 0, 0));
    CHECK(redOrNull->text() == QStringLiteral("0"));
    // The viewport draws the draft with the dialog still open, and the document keeps its colour.
    REQUIRE(drawn.wait() == true);
    CHECK(picker->isVisible() == true);
    CHECK(view.Document().Draft() == applied);

    drawn.clear();
    picker->reject();
    CHECK(redOrNull->text() == before);
    CHECK(footerOrNull->isHidden() == (hasPendingEdit == false));
    CHECK(listOrNull->isEnabled() == (hasPendingEdit == false));
    REQUIRE(drawn.wait() == true);
    CHECK(view.Document().Draft() == applied);
    if (hasPendingEdit == true)
    {
        CHECK(intensityOrNull->text() == QStringLiteral("7"));
    }
}

namespace
{
constexpr float64 WIDE_METRES_MAXIMUM = 10000.0;
constexpr float64 OPENING_METRES = 0.003;
constexpr int32 MIDDLE_POSITION = SLIDER_POSITION_COUNT / 2;
constexpr int32 TWENTIETH_POSITION = SLIDER_POSITION_COUNT / 20;
constexpr float64 COLOUR_THIRD = 0.333;
constexpr int32 THIRD_POSITION = 333;
constexpr float64 AXIS_COUNT_MINIMUM = 2.0;
constexpr float64 AXIS_COUNT_MAXIMUM = 64.0;
constexpr float64 AXIS_COUNT_MIDDLE = 33.0;
constexpr float64 SYMMETRIC_LIMIT = 1e6;
/// Longest text a slider writes, such as "-0.000139": rounded values, never a 17-digit expansion.
constexpr qsizetype MAXIMUM_SLIDER_TEXT = 9;
} // namespace

TEST_CASE("Inspector numbers show their shortest exact text", "[editor][inspector]")
{
    CHECK(FormatInspectorNumber(OPENING_METRES) == QStringLiteral("0.003"));
    CHECK(FormatInspectorNumber(1.0) == QStringLiteral("1"));
    CHECK(FormatInspectorNumber(-2.5) == QStringLiteral("-2.5"));
    // The text reads back as exactly the same number.
    const float64 sum = 0.1 + 0.2;
    CHECK(FormatInspectorNumber(sum).toDouble() == sum);
    // A stored float32 round trip shows its float32 text, not every binary digit of the double, and that text reads
    // back as the same float32. The stored text keeps every digit for the tooltip.
    CHECK(FormatInspectorNumber(STORED_LATITUDE) == QStringLiteral("43.46527"));
    CHECK(FormatInspectorNumber(STORED_LONGITUDE) == QStringLiteral("-80.52229"));
    CHECK(static_cast<float32>(FormatInspectorNumber(STORED_LATITUDE).toDouble()) ==
          static_cast<float32>(STORED_LATITUDE));
    CHECK(FormatStoredNumber(STORED_LATITUDE) == QStringLiteral("43.46527099609375"));
}

TEST_CASE("Transform axes show four significant digits so a vector row stays on one line", "[editor][inspector]")
{
    // The Mac capture's Sun: 1.8778648 m and -100.82808 degrees.
    CHECK(FormatCompactInspectorNumber(1.8778648) == QStringLiteral("1.878"));
    CHECK(FormatCompactInspectorNumber(18.757229) == QStringLiteral("18.76"));
    CHECK(FormatCompactInspectorNumber(-100.82808) == QStringLiteral("-100.8"));
    CHECK(FormatCompactInspectorNumber(-55.906113) == QStringLiteral("-55.91"));
    CHECK(FormatCompactInspectorNumber(1234.56) == QStringLiteral("1235"));
    CHECK(FormatCompactInspectorNumber(0.25) == QStringLiteral("0.25"));
    CHECK(FormatCompactInspectorNumber(1.0) == QStringLiteral("1"));
    CHECK(FormatCompactInspectorNumber(0.0) == QStringLiteral("0"));
    CHECK(FormatCompactInspectorNumber(-0.0001) == QStringLiteral("-0.0001"));
    CHECK(FormatCompactInspectorNumber(-0.0004) != QStringLiteral("-0"));
}

TEST_CASE("A slider is linear over narrow ranges and logarithmic over wide ones", "[editor][inspector]")
{
    CHECK(HasSliderRange(0.0, 1.0) == true);
    CHECK(HasSliderRange(1.0, 1.0) == false);
    CHECK(HasSliderRange(0.0, std::numeric_limits<float64>::infinity()) == false);

    const SliderMapping colour = MakeSliderMapping(0.0, 1.0, GetScrubStep(QString(), 0.0, 1.0), false);
    CHECK(colour.Scale == SliderScale::Linear);
    CHECK(ConvertSliderPositionToValue(MIDDLE_POSITION, colour) == 0.5);
    CHECK(ConvertSliderPositionToValue(THIRD_POSITION, colour) == COLOUR_THIRD);
    CHECK(ConvertValueToSliderPosition(0.5, colour) == MIDDLE_POSITION);

    const SliderMapping degrees = MakeSliderMapping(-360.0, 360.0, GetScrubStep(QStringLiteral("°"), -360, 360), false);
    CHECK(degrees.Scale == SliderScale::Linear);
    CHECK(ConvertSliderPositionToValue(MIDDLE_POSITION, degrees) == 0.0);

    // 0 to 10000 m: half the travel lands near 10 m and a short drag still reaches millimetres.
    const SliderMapping metres =
        MakeSliderMapping(0.0, WIDE_METRES_MAXIMUM, GetScrubStep(QStringLiteral("m"), 0.0, WIDE_METRES_MAXIMUM), false);
    CHECK(metres.Scale == SliderScale::Logarithmic);
    CHECK(ConvertSliderPositionToValue(0, metres) == 0.0);
    CHECK(ConvertSliderPositionToValue(SLIDER_POSITION_COUNT, metres) == WIDE_METRES_MAXIMUM);
    const float64 middle = ConvertSliderPositionToValue(MIDDLE_POSITION, metres);
    CHECK(middle > 1.0);
    CHECK(middle < 100.0);
    CHECK(ConvertSliderPositionToValue(TWENTIETH_POSITION, metres) < 0.01);
    CHECK(ConvertValueToSliderPosition(OPENING_METRES, metres) > 0);
    CHECK(ConvertValueToSliderPosition(OPENING_METRES, metres) < TWENTIETH_POSITION);
    // Values outside the range give the nearer end.
    CHECK(ConvertValueToSliderPosition(2 * WIDE_METRES_MAXIMUM, metres) == SLIDER_POSITION_COUNT);
    CHECK(ConvertValueToSliderPosition(-1.0, metres) == 0);

    // A range around zero puts zero in the middle on both scales.
    const SliderMapping symmetric = MakeSliderMapping(-SYMMETRIC_LIMIT, SYMMETRIC_LIMIT, METRE_SCRUB_STEP, false);
    CHECK(symmetric.Scale == SliderScale::Logarithmic);
    CHECK(ConvertSliderPositionToValue(MIDDLE_POSITION, symmetric) == 0.0);
    CHECK(ConvertSliderPositionToValue(MIDDLE_POSITION - 1, symmetric) < 0.0);

    // Integer fields move in whole numbers.
    const SliderMapping axisCount = MakeSliderMapping(AXIS_COUNT_MINIMUM, AXIS_COUNT_MAXIMUM, 0.062, true);
    CHECK(axisCount.Scale == SliderScale::Linear);
    CHECK(ConvertSliderPositionToValue(MIDDLE_POSITION, axisCount) == AXIS_COUNT_MIDDLE);

    // Every mapping is monotonic, stays in range, writes short text and finds its own values again.
    for (const SliderMapping& mapping : {colour, degrees, metres, symmetric, axisCount})
    {
        float64 previous = mapping.Minimum;
        for (int32 position = 0; position <= SLIDER_POSITION_COUNT; ++position)
        {
            const float64 value = ConvertSliderPositionToValue(position, mapping);
            CHECK(value >= previous);
            CHECK(value <= mapping.Maximum);
            CHECK(FormatInspectorNumber(value).size() <= MAXIMUM_SLIDER_TEXT);
            if (mapping.IsInteger == false)
            {
                CHECK(std::abs(ConvertValueToSliderPosition(value, mapping) - position) <= 1);
            }
            previous = value;
        }
    }
}

TEST_CASE("A bounded slider and its field follow each other", "[editor][inspector]")
{
    QWidget host;
    QLineEdit field(QStringLiteral("0.003"), &host);
    const SliderMapping mapping = MakeSliderMapping(0.0, WIDE_METRES_MAXIMUM, METRE_SCRUB_STEP, false);
    QWidget* row = MakeSliderRow(field, mapping, &host);
    host.resize(320, 40);
    row->resize(320, 40);
    host.show();
    BoundedSlider* sliderOrNull = row->findChild<BoundedSlider*>(QStringLiteral("inspectorSlider"));
    REQUIRE(sliderOrNull != nullptr);
    CHECK(field.parentWidget() == row);
    CHECK(sliderOrNull->value() == ConvertValueToSliderPosition(OPENING_METRES, mapping));

    // Moving the slider writes the field through textEdited, like typing.
    QSignalSpy edited(&field, &QLineEdit::textEdited);
    sliderOrNull->setValue(MIDDLE_POSITION);
    CHECK(field.text() == FormatInspectorNumber(ConvertSliderPositionToValue(MIDDLE_POSITION, mapping)));
    CHECK(edited.count() == 1);

    // Text set or typed in the field moves the handle without editing the field again.
    field.setText(QStringLiteral("10000"));
    CHECK(sliderOrNull->value() == SLIDER_POSITION_COUNT);
    field.setText(QStringLiteral("not a number"));
    CHECK(sliderOrNull->value() == SLIDER_POSITION_COUNT);
    CHECK(edited.count() == 1);

    // The slider is unavailable whenever its field is.
    field.setEnabled(false);
    CHECK(sliderOrNull->isEnabled() == false);
    field.setEnabled(true);
    CHECK(sliderOrNull->isEnabled() == true);
    CHECK(GetRectangleIn(host, *sliderOrNull).right() < GetRectangleIn(host, field).left());
}

TEST_CASE("The world inspector gives bounded number fields a slider", "[editor][inspector][world]")
{
    QTemporaryDir dir;
    const QString path = MakeStarterProject(dir);
    WorldWorkspace view;
    view.SetProject(dir.path(), 1);
    REQUIRE(view.Open(path));
    view.resize(WORKSPACE_WIDTH, WORKSPACE_HEIGHT);
    view.show();
    QTreeWidget* listOrNull = view.findChild<QTreeWidget*>(QStringLiteral("worldEntities"));
    REQUIRE(listOrNull != nullptr);
    listOrNull->setCurrentItem(listOrNull->topLevelItem(0), 0, QItemSelectionModel::ClearAndSelect);
    QAction* lightOrNull = view.window()->findChild<QAction*>(QStringLiteral("worldAttach:light"));
    REQUIRE(lightOrNull != nullptr);
    lightOrNull->trigger();
    QTest::qWait(SETTLE_MILLISECONDS);

    QLineEdit* intensityOrNull = view.window()->findChild<QLineEdit*>(QStringLiteral("worldField:light/intensity"));
    REQUIRE(intensityOrNull != nullptr);
    REQUIRE(intensityOrNull->parentWidget() != nullptr);
    BoundedSlider* sliderOrNull =
        intensityOrNull->parentWidget()->findChild<BoundedSlider*>(QStringLiteral("inspectorSlider"));
    REQUIRE(sliderOrNull != nullptr);
    CHECK(sliderOrNull->GetMapping().Scale == SliderScale::Logarithmic);
    CHECK(sliderOrNull->GetMapping().Maximum > sliderOrNull->GetMapping().Minimum);
    CHECK(sliderOrNull->toolTip().contains(QStringLiteral("logarithmic")) == true);
    // The slider fills the field column beside a number field sized to its value, not a stub beside a wide field.
    CHECK(intensityOrNull->minimumWidth() == intensityOrNull->maximumWidth());
    CHECK(sliderOrNull->width() > intensityOrNull->width());

    // The slider edits the draft through the same path as typing.
    const QString before = intensityOrNull->text();
    sliderOrNull->setValue(sliderOrNull->value() == MIDDLE_POSITION ? MIDDLE_POSITION + 1 : MIDDLE_POSITION);
    CHECK(intensityOrNull->text() != before);
    CHECK(view.Dirty() == true);

    // Colour channels keep their compact row and swatch instead of three sliders.
    QLineEdit* redOrNull = view.window()->findChild<QLineEdit*>(QStringLiteral("worldField:light/r"));
    REQUIRE(redOrNull != nullptr);
    CHECK(redOrNull->parentWidget()->findChild<BoundedSlider*>() == nullptr);

    // Angles and distances are typed or scrubbed: a slider over their whole range moves in jumps.
    qsizetype checkedCount = 0;
    for (const QJsonValue component : view.Document().Schema().value(QStringLiteral("components")).toArray())
    {
        if (component.toObject().value(QStringLiteral("id")).toString() != QStringLiteral("light"))
        {
            continue;
        }
        for (const QJsonValue property : component.toObject().value(QStringLiteral("properties")).toArray())
        {
            const QString unit = property.toObject().value(QStringLiteral("unit")).toString();
            const QLineEdit* fieldOrNull = view.window()->findChild<QLineEdit*>(
                QStringLiteral("worldField:light/") + property.toObject().value(QStringLiteral("id")).toString());
            if ((unit == QStringLiteral("°") || unit == QStringLiteral("m")) && fieldOrNull != nullptr)
            {
                INFO(fieldOrNull->objectName().toStdString());
                CHECK(fieldOrNull->parentWidget()->findChild<BoundedSlider*>(QString(), Qt::FindDirectChildrenOnly) ==
                      nullptr);
                ++checkedCount;
            }
        }
    }
    CHECK(checkedCount > 0);
    CHECK(ShouldUseSlider(0.0, 1.0, QString()) == true);
    CHECK(ShouldUseSlider(0.0, 89.0, QStringLiteral("°")) == false);
    CHECK(ShouldUseSlider(0.0, 1000.0, QStringLiteral("m")) == false);
}
