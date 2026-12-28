#include "internal/animation_preview.h"
#include "internal/animation_workflow.h"

#include <ludus/foundation/containers/sort.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <catch2/catch_test_macros.hpp>

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QLabel>
#include <QMouseEvent>
#include <QPushButton>
#include <QSlider>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

namespace
{
using namespace ludus::character_demo;
using ludus::editor::AnimationPreview;
using ludus::editor::OpenAnimationWorkflow;
namespace math = ludus::foundation::math;
struct Project final
{
    QTemporaryDir Directory;
    QWidget Parent;
    QString Descriptor;
    Project()
    {
        REQUIRE(Directory.isValid() == true);
        Descriptor = Directory.filePath(QStringLiteral("ludus.project.json"));
        REQUIRE(QFile::copy(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/examples/live-edit-game/ludus.project.json"),
                            Descriptor) == true);
    }
    QDialog& Open()
    {
        OpenAnimationWorkflow(Parent, Descriptor, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT));
        QApplication::processEvents();
        QDialog* dialogOrNull = Parent.findChild<QDialog*>(QStringLiteral("animationDialog"));
        REQUIRE(dialogOrNull != nullptr);
        return *dialogOrNull;
    }
};
template <typename Control>
Control& Find(QWidget& inoutParent, const char* name)
{
    Control* controlOrNull = inoutParent.findChild<Control*>(QString::fromUtf8(name));
    REQUIRE(controlOrNull != nullptr);
    return *controlOrNull;
}
AnimationPreview& GetPreview(QWidget& inoutParent)
{
    AnimationPreview& preview = static_cast<AnimationPreview&>(Find<QWidget>(inoutParent, "animationPreview"));
    REQUIRE(preview.GetFrame().Revision != 0);
    return preview;
}

TEST_CASE("Project animation rejects invalid edits, reopens exact skin and protects external changes",
          "[editor][animation]")
{
    Project project;
    QDialog& dialog = project.Open();
    AnimationPreview& preview = GetPreview(dialog);
    const math::Vector3 original = preview.GetFrame().Sample.WristWorld;
    QDoubleSpinBox& z = Find<QDoubleSpinBox>(dialog, "worldZ");
    z.setValue(-0.04);
    const math::Vector3 accepted = preview.GetFrame().Sample.WristWorld;
    REQUIRE(math::Length(original - accepted) > 0.039F);
    REQUIRE(preview.GetFrame().HasTrail == true);
    REQUIRE(preview.GetFrame().Trail[ludus::editor::TRAIL_INTERVALS / 2] == accepted);
    const uint64 revision = preview.GetFrame().Revision;
    z.setValue(1.5);
    REQUIRE(preview.GetFrame().Revision == revision);
    REQUIRE(preview.GetFrame().Sample.WristWorld == accepted);
    REQUIRE(Find<QLabel>(dialog, "animationStatus").text().contains(QStringLiteral("unreachable")) == true);
    Find<QPushButton>(dialog, "undoAnimation").click();
    REQUIRE(preview.GetFrame().Sample.WristWorld == original);
    Find<QPushButton>(dialog, "redoAnimation").click();
    REQUIRE(preview.GetFrame().Sample.WristWorld == accepted);
    Find<QPushButton>(dialog, "saveAnimation").click();
    REQUIRE(dialog.isWindowModified() == false);
    const math::Vector3 vertex = preview.GetFrame().Positions[100];
    dialog.close();
    QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QDialog& reopened = project.Open();
    AnimationPreview& restored = GetPreview(reopened);
    REQUIRE(restored.GetFrame().Sample.WristWorld == accepted);
    REQUIRE(restored.GetFrame().Positions[100] == vertex);
    QFile file(project.Directory.filePath(QStringLiteral("character-animation.json")));
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    REQUIRE(file.write("external") == 8);
    file.close();
    Find<QDoubleSpinBox>(reopened, "worldZ").setValue(-0.02);
    Find<QPushButton>(reopened, "saveAnimation").click();
    REQUIRE(reopened.isWindowModified() == true);
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    REQUIRE(file.readAll() == QByteArray("external"));
    REQUIRE(Find<QLabel>(reopened, "animationStatus").text().contains(QStringLiteral("external")) == true);
}

TEST_CASE("Drag, cancel and release protect the visible revision and one Undo restores the reach",
          "[editor][animation]")
{
    Project project;
    QDialog& dialog = project.Open();
    AnimationPreview& preview = GetPreview(dialog);
    const math::Vector3 original = preview.GetFrame().Sample.WristWorld;
    const QPoint marker = preview.Project(original).toPoint();
    const QPoint target = marker + QPoint(7, -3);
    for (const bool shouldCancel : {true, false})
    {
        QTest::mousePress(&preview, Qt::LeftButton, Qt::NoModifier, marker);
        QTest::mouseMove(&preview, target);
        const uint64 previous = preview.GetFrame().Revision;
        uint64 stale = 0;
        REQUIRE(preview.Stage({}, 0.8, true, stale).ErrorOrNull == nullptr);
        REQUIRE(preview.GetFrame().Revision == previous);
        if (shouldCancel == true)
        {
            QTest::keyClick(&dialog, Qt::Key_Escape);
        }
        QTest::mouseRelease(&preview, Qt::LeftButton, Qt::NoModifier, target);
        REQUIRE(preview.Present(stale) == false);
        REQUIRE((preview.GetFrame().Sample.WristWorld == original) == shouldCancel);
        REQUIRE(preview.GetFrame().Trail[ludus::editor::TRAIL_INTERVALS / 2] == preview.GetFrame().Sample.WristWorld);
    }
    const math::Vector3 result = preview.GetFrame().Sample.WristWorld;
    const uint64 revision = preview.GetFrame().Revision;
    Find<QSlider>(dialog, "orbit").setValue(-79);
    REQUIRE(preview.GetFrame().Revision == revision);
    REQUIRE(preview.GetFrame().Sample.WristWorld == result);
    REQUIRE(preview.Project(result).toPoint() != target);
    Find<QPushButton>(dialog, "undoAnimation").click();
    REQUIRE(preview.GetFrame().Sample.WristWorld == original);
    REQUIRE(Find<QPushButton>(dialog, "undoAnimation").isEnabled() == false);
    Find<QSlider>(dialog, "timeline").setValue(500);
    REQUIRE(preview.GetFrame().HasTrail == false);
    Find<QComboBox>(dialog, "clip").setCurrentIndex(1);
    const math::Vector3 sole = preview.GetFrame().Sample.SoleWorld;
    Find<QDoubleSpinBox>(dialog, "carry").setValue(1);
    REQUIRE(preview.GetFrame().Sample.SoleWorld == sole);
    REQUIRE(preview.GetFrame().Edit.CarryWeight == 1);
    Find<QPushButton>(dialog, "playAnimation").click();
    REQUIRE(QTest::qWaitFor([&]() { return preview.GetFrame().Seconds != 0.5; }) == true);
    Find<QPushButton>(dialog, "playAnimation").click();
}

TEST_CASE("Trail, framing and numeric editing stay on one project and one pose", "[editor][animation]")
{
    Project project;
    QDialog& dialog = project.Open();
    AnimationPreview& preview = GetPreview(dialog);
    QCheckBox& trail = Find<QCheckBox>(dialog, "trace");
    QSlider& timeline = Find<QSlider>(dialog, "timeline");
    QSlider& orbit = Find<QSlider>(dialog, "orbit");
    const math::Vector3 source = preview.GetFrame().Sample.WristWorld;
    for (const bool shouldTrace : {false, true})
    {
        if (trail.isChecked() != shouldTrace)
        {
            trail.click();
        }
        timeline.setValue(720);
        Find<QPushButton>(dialog, "goToPose").click();
        REQUIRE(timeline.value() == 1000);
        REQUIRE(preview.GetFrame().HasTrail == shouldTrace);
        REQUIRE(preview.GetFrame().Sample.WristWorld == source);
        Find<QDoubleSpinBox>(dialog, "bend").setValue(0.08);
        REQUIRE(preview.GetFrame().Sample.WristWorld != source);
        const math::Vector3 axis = preview.GetFrame().Sample.AxisWorld;
        const math::Vector3 wrist = preview.GetFrame().Sample.WristWorld;
        const uint64 revision = preview.GetFrame().Revision;
        for (const int degrees : {0, 90})
        {
            orbit.setValue(degrees);
            REQUIRE(preview.rect().contains(preview.Project(wrist).toPoint()) == true);
            REQUIRE(preview.rect().contains(preview.Project(preview.GetFrame().Sample.SoleWorld).toPoint()) == true);
            REQUIRE(preview.GetFrame().Revision == revision);
            REQUIRE(preview.GetFrame().Sample.AxisWorld == axis);
        }
        QCheckBox& frame = Find<QCheckBox>(dialog, "frameElbow");
        frame.click();
        REQUIRE(preview.GetFrame().Revision == revision);
        REQUIRE(preview.GetFrame().Sample.WristWorld == wrist);
        frame.click();
        Find<QPushButton>(dialog, "undoAnimation").click();
        REQUIRE(preview.GetFrame().Sample.WristWorld == source);
        REQUIRE(Find<QPushButton>(dialog, "undoAnimation").isEnabled() == false);
    }
    Find<QDoubleSpinBox>(dialog, "peak").setValue(0.1);
    REQUIRE(preview.GetFrame().Edit.PeakSeconds == 1);
    REQUIRE(Find<QLabel>(dialog, "animationStatus").text().contains(QStringLiteral("window")) == true);
    Find<QDoubleSpinBox>(dialog, "peak").setValue(0.9);
    REQUIRE(preview.GetFrame().Edit.PeakSeconds == 0.9);
    REQUIRE(timeline.value() == 900);
    Find<QPushButton>(dialog, "saveAnimation").click();
    REQUIRE(dialog.isWindowModified() == false);
    Project separate;
    QDialog& other = separate.Open();
    REQUIRE(GetPreview(other).GetFrame().Edit.PeakSeconds == 1);
    REQUIRE(QFile::exists(separate.Directory.filePath(QStringLiteral("character-animation.json"))) == false);
}

TEST_CASE("Saved bend and aligned carry reopen on the authored timeline sample", "[editor][animation]")
{
    Project project;
    QDialog& dialog = project.Open();
    AnimationPreview& preview = GetPreview(dialog);
    Find<QDoubleSpinBox>(dialog, "peak").setValue(0.9234);
    Find<QDoubleSpinBox>(dialog, "bend").setValue(0.08);
    REQUIRE(preview.GetFrame().Seconds == preview.GetFrame().Edit.PeakSeconds);
    REQUIRE(preview.GetFrame().Seconds == 0.923);
    const EditSample bent = preview.GetFrame().Sample;
    Find<QPushButton>(dialog, "saveAnimation").click();
    REQUIRE(dialog.isWindowModified() == false);
    dialog.close();
    QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QDialog& walk = project.Open();
    AnimationPreview& layer = GetPreview(walk);
    REQUIRE(layer.GetFrame().Sample.WristWorld == bent.WristWorld);
    REQUIRE(layer.GetFrame().Sample.AxisWorld == bent.AxisWorld);
    Find<QComboBox>(walk, "clip").setCurrentIndex(1);
    Find<QCheckBox>(walk, "turn").click();
    const EditSample base = layer.GetFrame().Sample;
    Find<QDoubleSpinBox>(walk, "carry").setValue(1);
    const EditSample aligned = layer.GetFrame().Sample;
    REQUIRE(aligned.WristWorld != base.WristWorld);
    REQUIRE(aligned.SoleWorld == base.SoleWorld);
    Find<QCheckBox>(walk, "align").click();
    REQUIRE(layer.GetFrame().Sample.ActionSeconds != aligned.ActionSeconds);
    Find<QPushButton>(walk, "undoAnimation").click();
    REQUIRE(layer.GetFrame().Sample.WristWorld == aligned.WristWorld);
    Find<QPushButton>(walk, "saveAnimation").click();
    REQUIRE(walk.isWindowModified() == false);
    walk.close();
    QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    const AnimationPreview& reopened = GetPreview(project.Open());
    REQUIRE(reopened.GetFrame().Edit.ShouldTurn == true);
    REQUIRE(reopened.GetFrame().Edit.ShouldAlign == true);
    REQUIRE(reopened.GetFrame().Sample.WristWorld == aligned.WristWorld);
    REQUIRE(reopened.GetFrame().Sample.SoleWorld == base.SoleWorld);
    REQUIRE(reopened.GetFrame().Sample.ToolToWorld == aligned.ToolToWorld);
}

TEST_CASE("Malformed project motion is never replaced with a default take", "[editor][animation]")
{
    Project project;
    QFile file(project.Directory.filePath(QStringLiteral("character-animation.json")));
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    REQUIRE(file.write("bad") == 3);
    file.close();
    QDialog& dialog = project.Open();
    REQUIRE(Find<QPushButton>(dialog, "saveAnimation").isEnabled() == false);
    REQUIRE(Find<QPushButton>(dialog, "playAnimation").isEnabled() == false);
    REQUIRE(Find<QLabel>(dialog, "animationStatus").text().contains(QStringLiteral("Cannot open")) == true);
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    REQUIRE(file.readAll() == QByteArray("bad"));
}

// Thanks to DiLorenzo, Premo: DreamWorks Animation’s New Approach to Animation (IEEE CG&A 35(4),
// Inspiration and Design), and Hutchins, Hollan & Norman, Direct Manipulation Interfaces (1985).
// Measure the first swap containing the input separately from the synchronous edit cost.
// https://ieeecs-media.computer.org/assets/pdf/ce-dec15-final.pdf#page=18
// https://hci.ucsd.edu/hollan/direct-manip.pdf
class PresentationWatch final : public QObject
{
public:
    explicit PresentationWatch(AnimationPreview& inoutView) : mView(inoutView)
    {
        mView.installEventFilter(this);
    }
    void Wait()
    {
        mExpected = mView.GetFrame().Revision;
        if (mView.property("presentedRevision").toULongLong() < mExpected)
        {
            QTimer deadline;
            connect(&deadline, &QTimer::timeout, &mLoop, &QEventLoop::quit);
            deadline.start(5000);
            mLoop.exec();
        }
        REQUIRE(mView.property("presentedRevision").toULongLong() >= mExpected);
    }

protected:
    bool eventFilter(QObject*, QEvent* event) override
    {
        if (event->type() == QEvent::DynamicPropertyChange &&
            mView.property("presentedRevision").toULongLong() >= mExpected)
        {
            mLoop.quit();
        }
        return false;
    }

private:
    AnimationPreview& mView;
    uint64 mExpected = 0;
    QEventLoop mLoop;
};

TEST_CASE("Capture the native A5 reach and time a tagged drag", "[.animation-capture]")
{
    Project project;
    QDialog& dialog = project.Open();
    AnimationPreview& preview = GetPreview(dialog);
    PresentationWatch watch(preview);
    watch.Wait();
    constexpr usize COUNT = 60;
    using Times = ludus::foundation::StaticArray<qint64, COUNT>;
    const auto report = [](const char* name, Times times) {
        ludus::foundation::Sort(times.GetData(), COUNT, [](qint64 a, qint64 b) { return a < b; });
        WARN(name << " ns p50 " << times[29] << " p95 " << times[56]);
    };
    CharacterAssets assets;
    REQUIRE(TryLoadCharacter(LUDUS_EDITOR_PROJECT_ROOT "/tests/scenes/characters/neutral-human",
                             "builds/neutral.json",
                             assets) == true);
    EditSampler sampler;
    REQUIRE(sampler.TryPrepare(assets) == true);
    Times solves{};
    QElapsedTimer timer;
    timer.start();
    for (usize i = 0; i < COUNT; ++i)
    {
        const AnimationEdit edit{ .OffsetWorld = {0, 0.025F, -0.04F} };
        timer.restart();
        const EditResult result = sampler.Configure(assets, edit);
        solves[i] = timer.nsecsElapsed();
        REQUIRE(result.ErrorOrNull == nullptr);
        if (i == 0)
        {
            WARN("Wrist error (m) " << result.HandError << " sole error (m) " << result.SoleError);
        }
    }
    report("Solve", solves);
    for (const bool isPlaying : {true, false})
    {
        Times latencies{};
        Times synchronous{};
        Times cadence{};
        QElapsedTimer interval;
        for (usize i = 0; i < COUNT; i += 10)
        {
            Find<QPushButton>(dialog, "goToPose").click();
            watch.Wait();
            const QPoint marker = preview.Project(preview.GetFrame().Sample.WristWorld).toPoint();
            const QPoint target = marker + QPoint(10, -4);
            if (isPlaying == true)
            {
                Find<QPushButton>(dialog, "playAnimation").click();
            }
            QTest::mousePress(&preview, Qt::LeftButton, Qt::NoModifier, marker);
            interval.start();
            for (usize j = 0; j < 10; ++j)
            {
                const QPoint point = j % 2 == 0 ? marker + QPoint(2, -1) : target;
                QMouseEvent move(QEvent::MouseMove,
                                 point,
                                 preview.mapToGlobal(point),
                                 Qt::NoButton,
                                 Qt::LeftButton,
                                 Qt::NoModifier);
                const uint64 before = preview.GetFrame().Revision;
                timer.restart();
                QApplication::sendEvent(&preview, &move);
                synchronous[i + j] = timer.nsecsElapsed();
                REQUIRE(preview.GetFrame().Revision > before);
                watch.Wait();
                latencies[i + j] = timer.nsecsElapsed();
                cadence[i + j] = interval.nsecsElapsed();
                interval.restart();
            }
            timer.restart();
            QTest::mouseRelease(&preview, Qt::LeftButton, Qt::NoModifier, target);
            watch.Wait();
            WARN("Release ns " << timer.nsecsElapsed());
            if (i + 10 < COUNT || isPlaying == true)
            {
                Find<QPushButton>(dialog, "undoAnimation").click();
                REQUIRE(preview.GetFrame().Edit.OffsetWorld == math::Vector3{});
            }
        }
        WARN("Playing " << isPlaying);
        report("Through input handler", synchronous);
        report("Through swap", latencies);
        report("Frame interval", cadence);
    }
    REQUIRE(dialog.grab().save(QStringLiteral("reach.png")) == true);
    Find<QPushButton>(dialog, "saveAnimation").click();
    REQUIRE(QFile::copy(project.Directory.filePath(QStringLiteral("character-animation.json")),
                        QStringLiteral("character-animation.json")) == true);
    for (const float64 time : {0.593, 0.6, 1.0, 1.4, 1.407})
    {
        Find<QSlider>(dialog, "timeline").setValue(qRound(time * 1000));
        const EditSample& sample = preview.GetFrame().Sample;
        WARN(time << " wrist " << sample.WristWorld.X << " " << sample.WristWorld.Y << " " << sample.WristWorld.Z
                  << " sole " << sample.SoleWorld.X << " " << sample.SoleWorld.Y << " " << sample.SoleWorld.Z);
    }
}
} // namespace
