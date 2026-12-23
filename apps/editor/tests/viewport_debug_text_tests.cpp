#include "internal/viewport_debug_text.h"
#include "internal/viewport_overlay_layout.h"

#include <ludus/foundation/logging/debug_text.hpp>

#include <QApplication>
#include <QClipboard>
#include <QEventLoop>
#include <QListWidget>
#include <QPushButton>
#include <QTimer>
#include <QWidget>

#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::editor;
using namespace ludus::foundation;
using namespace ludus::foundation::logging;

void Deliver(const DebugTextSink& sink, ViewportDebugText& inoutTarget)
{
    for (const DebugUpdate& update : sink.GetUpdates())
    {
        inoutTarget.Accept(update);
    }
}

void WaitForRefresh(ViewportDebugText& inoutTarget)
{
    QEventLoop loop;
    QObject::connect(&inoutTarget, &ViewportDebugText::Changed, &loop, &QEventLoop::quit);
    constexpr int TIMEOUT_MS = 5000;
    QTimer::singleShot(TIMEOUT_MS, &loop, &QEventLoop::quit);
    loop.exec();
}

TEST_CASE("Project debug text isolates sessions, views and owners through freeze, reload and stop",
          "[editor][viewport][debug-text]")
{
    QWidget parent;
    ViewportDebugText left(parent);
    ViewportDebugText right(parent);
    left.Begin({ .Session = 1, .View = 1 });
    right.Begin({ .Session = 1, .View = 2 });
    DebugTextSink first;
    REQUIRE(first.Watch("distance", "Door", { .Number = 1 }, "m"));
    REQUIRE(first.Watch("distance",
                        "Door",
                        { .Number = 2 },
                        "m",
                        { .Asset = 42, .Serial = 9, .Line = 5, .Freshness = DebugFreshness::Previous }));
    REQUIRE(first.GetUpdates().GetSize() == 1);
    Deliver(first, left);
    Deliver(first, right);
    DebugTextSink second({ .Owner = 2 });
    REQUIRE(second.Watch("distance", "Other", { .Kind = DebugValueKind::Boolean, .Number = 1 }));
    Deliver(second, left);
    DebugTextSink remote({ .View = 2 });
    REQUIRE(remote.Print("Right"));
    Deliver(remote, right);
    Deliver(remote, left);
    DebugTextSink foreign({ .Session = 2 });
    REQUIRE(foreign.Print("Wrong session"));
    Deliver(foreign, left);
    WaitForRefresh(left);
    CHECK(left.GetProject() == QStringLiteral("Project\nDoor: 2 m (previous)\nOther: true"));
    CHECK(left.GetEvents().isEmpty());
    CHECK(right.GetProject().isEmpty());
    CHECK(left.HasPendingRefresh() == false);
    left.SetFrozen(true);
    DebugTextSink clear;
    REQUIRE(clear.Clear("distance"));
    Deliver(clear, left);
    CHECK(left.GetProject().contains(QStringLiteral("Door")));
    CHECK(left.HasPendingRefresh() == false);
    left.SetFrozen(false);
    CHECK(left.GetProject() == QStringLiteral("Project\nOther: true"));
    left.SetShown(false);
    Deliver(first, left);
    CHECK(left.HasPendingRefresh() == false);
    CHECK(left.GetProject().isEmpty());
    left.SetShown(true);
    left.Inspect();
    QListWidget* rowsOrNull = parent.findChild<QListWidget*>(QStringLiteral("projectDebugRows"));
    REQUIRE(rowsOrNull != nullptr);
    REQUIRE(rowsOrNull->count() == 2);
    rowsOrNull->setCurrentRow(1);
    QString opened;
    int sourceLine = 0;
    QObject::connect(&left, &ViewportDebugText::SourceRequested, [&](const QString& asset, int line) {
        opened = asset;
        sourceLine = line;
    });
    for (QPushButton* button : parent.findChildren<QPushButton*>())
    {
        if (button->text() == QStringLiteral("Copy value") || button->text() == QStringLiteral("Open source"))
        {
            button->click();
        }
    }
    CHECK(opened == QStringLiteral("000000000000002a"));
    CHECK(sourceLine == 5);
    CHECK(QApplication::clipboard()->text() == QStringLiteral("2 m (previous)"));
    left.SetFrozen(true);
    DebugTextSink retired;
    retired.Retire();
    Deliver(retired, left);
    Deliver(first, left);
    WaitForRefresh(left);
    CHECK(left.GetProject() == QStringLiteral("Project\nOther: true"));
    DebugTextSink replacement({ .Generation = 2 });
    REQUIRE(replacement.Watch("distance", "New", { .Kind = DebugValueKind::Text, .Text = "ready" }));
    Deliver(replacement, left);
    WaitForRefresh(left);
    CHECK(left.GetProject().contains(QStringLiteral("New: ready")));
    left.End();
    Deliver(replacement, left);
    CHECK(left.GetProject().isEmpty());
    CHECK(rowsOrNull->count() == 0);
    CHECK(left.HasPendingRefresh() == false);
    CHECK(right.GetEvents() == QStringLiteral("Right"));
    right.End();
    CHECK(right.GetEvents().isEmpty());
    CHECK(right.HasPendingRefresh() == false);
}

TEST_CASE("Print expires on a paused host without an idle refresh", "[editor][viewport][debug-text]")
{
    QWidget parent;
    ViewportDebugText display(parent);
    display.Begin({ .Session = 1, .View = 1 });
    DebugTextSink gameplay;
    REQUIRE(gameplay.Print("Door opened"));
    REQUIRE(gameplay.Print("Door opened"));
    Deliver(gameplay, display);
    WaitForRefresh(display);
    CHECK(display.GetEvents() == QStringLiteral("Door opened ×2"));
    REQUIRE(display.HasPendingRefresh());
    WaitForRefresh(display);
    CHECK(display.GetEvents().isEmpty());
    CHECK(display.HasPendingRefresh() == false);
}

TEST_CASE("Project flood stays bounded and malformed keys cannot alias valid keys", "[editor][viewport][debug-text]")
{
    QWidget parent;
    ViewportDebugText display(parent);
    display.Begin({ .Session = 1, .View = 1 });
    DebugTextSink owner;
    CHECK_FALSE(owner.Watch("a\0b", "Invalid", {}));
    CHECK_FALSE(owner.Print("\xFF"));
    CHECK_FALSE(owner.Clear("0123456789abcdef0123456789abcdef0"));
    for (usize index = 0; index < MAX_DEBUG_UPDATES; ++index)
    {
        const char key = static_cast<char>('a' + index);
        REQUIRE(owner.Watch({&key, 1}, "Speed", { .Number = 1 }, "m/s"));
    }
    CHECK_FALSE(owner.Print("Full"));
    CHECK(owner.GetUpdates()[0].Dropped == 4);
    Deliver(owner, display);
    for (int index = 0; index < 1000; ++index)
    {
        DebugTextSink flood;
        REQUIRE(flood.Print("Burst", { .Line = static_cast<uint32>(index) }));
        Deliver(flood, display);
    }
    WaitForRefresh(display);
    CHECK(display.GetEvents() == QStringLiteral("Burst\nBurst"));
    CHECK(display.GetProject().contains(QStringLiteral("+4 more")));
    CHECK(display.GetProject().contains(QStringLiteral("996 dropped")));
    display.Clear();
    CHECK(display.GetEvents().isEmpty());
    CHECK(display.GetProject().isEmpty());
    CHECK(display.HasPendingRefresh() == false);
}

TEST_CASE("Project layout shares logical pixels with Stats, errors and popup obstacles",
          "[editor][viewport][debug-text]")
{
    ViewportOverlayInputs inputs;
    inputs.ProjectSize = QSizeF(240, 104);
    inputs.ProjectChipSize = QSizeF(72, 24);
    inputs.MessageSize = QSizeF(150, 36);
    inputs.OrientationSize = QSizeF(88, 88);
    for (const QSizeF size : {QSizeF(1280, 720), QSizeF(640, 360), QSizeF(320, 180)})
    {
        inputs.ViewportSize = size;
        const ViewportOverlayLayout layout = ComputeViewportOverlayLayout(inputs);
        CHECK(layout.Project.left() == VIEWPORT_OVERLAY_MARGIN);
        CHECK(layout.Project.intersects(layout.Message) == false);
        CHECK(layout.Project.intersects(layout.Orientation) == false);
    }
    CHECK(ComputeViewportOverlayLayout(inputs).ProjectForm == ViewportStatisticsForm::Chip);
    inputs.StatisticsSize = QSizeF(160, 80);
    inputs.ViewportSize = QSizeF(1280, 720);
    const ViewportOverlayLayout layout = ComputeViewportOverlayLayout(inputs);
    CHECK(layout.Project.top() == layout.Statistics.bottom() + VIEWPORT_OVERLAY_GAP);
    inputs.ViewportSize = QSizeF(160, 64);
    CHECK(ComputeViewportOverlayLayout(inputs).Project.isEmpty());
    CHECK(ComputeViewportOverlayLayout(inputs).Message.isEmpty() == false);
}
} // namespace
