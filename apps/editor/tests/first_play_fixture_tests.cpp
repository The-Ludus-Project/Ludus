// The redistributable first-Play fixture (tests/fixtures/first_play): a floor, two walls with an opening and a
// movable gate with Static Collider. The case prepares each saved revision the way Play does and runs the real
// first-person player with its fixed verification inputs, so it shows what the player draws and where it collides
// before and after the gate is moved with the World inspector.
//
// It applies the design loop of Frederick P. Brooks Jr., "Walkthrough — A Dynamic Graphics System for Simulating
// Virtual Buildings", I3D '86, pp. 10 and 12–13
// (https://www.cs.princeton.edu/courses/archive/spr01/cs598b/papers/brooks86.pdf): walk the model, change it, and
// walk it again with prompt feedback.

#include "internal/play_spawn_footing.h"
#include "internal/playable_world.h"
#include "internal/render_scene.h"
#include "internal/world_workspace.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/math/vector.hpp>

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonObject>
#include <QLineEdit>
#include <QMap>
#include <QProcess>
#include <QPushButton>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QTest>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

namespace ludus::editor::tests
{
namespace
{
using namespace foundation;
using math::Vector3d;

#if defined(LUDUS_FIRST_PERSON_PLAYER)
constexpr QLatin1StringView FIXTURE_WORLD{"first-play.world.json"};
constexpr QLatin1StringView ENTRANCE_SPAWN{"entrance"};
constexpr QLatin1StringView DOORWAY_SPAWN{"doorway"};
constexpr QLatin1StringView GATE_ENTITY{"gate"};
/// The bound only decides when a hung save, preview or player run fails.
constexpr int WAIT_MILLISECONDS = 180'000;

// The fixture's layout in metres; tests/fixtures/first_play/first-play.world.json holds the same values.
/// The gate's +Z face before the move: it stands in front of the opening.
constexpr float64 OLD_GATE_FRONT_Z = -3.2;
/// The back face of the walls around the opening.
constexpr float64 WALL_BACK_Z = -4.2;
/// Where the inspector moves the gate: right of the opening and behind it.
constexpr float64 MOVED_GATE_X = 3;
constexpr float64 MOVED_GATE_Z = -5.6;
/// The moved gate's +Z face: half its 0.4 m depth in front of its centre.
constexpr float64 MOVED_GATE_FRONT_Z = MOVED_GATE_Z + 0.2;
/// Half the walking box's depth, as WalkingController uses it.
constexpr float64 PLAYER_HALF_DEPTH_METRES = 0.24;
/// How far short of an unobstructed contact the walk may stop: its contact skin and ground snap.
constexpr float64 CONTACT_TOLERANCE_METRES = 0.08;
/// The player's fixed inputs walk forward until this frame, then strafe right until LOOK_FRAME.
constexpr int WALK_END_FRAME = 59;
constexpr int LOOK_FRAME = 120;
/// The strafe distance an unobstructed walk covers at the spawn's 6 m/s, less a margin for the first tick.
constexpr float64 OPEN_STRAFE_METRES = 5.5;
/// A pixel whose strongest channel exceeds its weakest by this much (of 255) is the red gate, not grey.
constexpr int SATURATED_CHANNEL_SPREAD = 80;

/// What the player reported for one saved World revision.
struct PlayedRevision
{
    QByteArray WorldSha256;
    QMap<int, Vector3d> EyeWorldByFrame;
    QMap<int, uint32> RgbByFrame;
    bool IsReady = false;
    QByteArray Output;
};

int GetChannelSpread(uint32 rgb)
{
    constexpr int CHANNEL_BITS = 8;
    constexpr uint32 CHANNEL_MASK = 0xFF;
    const int first = static_cast<int>((rgb >> (2 * CHANNEL_BITS)) & CHANNEL_MASK);
    const int second = static_cast<int>((rgb >> CHANNEL_BITS) & CHANNEL_MASK);
    const int third = static_cast<int>(rgb & CHANNEL_MASK);
    return qMax(first, qMax(second, third)) - qMin(first, qMin(second, third));
}

/// Prepare the saved World as Play does, then run the player with its fixed verification inputs.
PlayedRevision PlaySavedRevision(const QString& root, const QString& snapshot)
{
    PlayedRevision revision;
    QFile saved(QDir(root).filePath(FIXTURE_WORLD));
    REQUIRE(saved.open(QIODevice::ReadOnly) == true);
    revision.WorldSha256 = QCryptographicHash::hash(saved.readAll(), QCryptographicHash::Sha256).toHex();
    QString error;
    QStringList warnings;
    REQUIRE(PrepareSavedPlayableWorld(root, FIXTURE_WORLD, QStringLiteral("raster"), snapshot, error, &warnings) ==
            true);
    INFO(error.toStdString());
    QProcess player;
    player.start(QStringLiteral(LUDUS_FIRST_PERSON_PLAYER),
                 {snapshot, ENTRANCE_SPAWN, QStringLiteral("--verify-fixture")});
    REQUIRE(player.waitForFinished(WAIT_MILLISECONDS) == true);
    const QByteArray standardOutput = player.readAllStandardOutput();
    revision.Output = standardOutput + player.readAllStandardError();
    INFO(revision.Output.toStdString());
    REQUIRE(player.exitStatus() == QProcess::NormalExit);
    REQUIRE(player.exitCode() == 0);
    // The Editor's Play job reads this stdout line as the first controllable frame.
    revision.IsReady = standardOutput.contains("World ready.");
    const QString text = QString::fromUtf8(revision.Output);
    const QRegularExpression frame(QStringLiteral(R"(Fixture frame (\d+) eye (\S+) (\S+) (\S+) yaw)"));
    for (const QRegularExpressionMatch& match : frame.globalMatch(text))
    {
        revision.EyeWorldByFrame.insert(
            match.captured(1).toInt(),
            {match.captured(2).toDouble(), match.captured(3).toDouble(), match.captured(4).toDouble()});
    }
    const QRegularExpression sample(QStringLiteral(R"(Fixture sample (\d+) rgb (\d+))"));
    for (const QRegularExpressionMatch& match : sample.globalMatch(text))
    {
        revision.RgbByFrame.insert(match.captured(1).toInt(), match.captured(2).toUInt());
    }
    REQUIRE(revision.EyeWorldByFrame.contains(WALK_END_FRAME) == true);
    REQUIRE(revision.EyeWorldByFrame.contains(LOOK_FRAME) == true);
    REQUIRE(revision.RgbByFrame.contains(0) == true);
    REQUIRE(revision.RgbByFrame.contains(LOOK_FRAME) == true);
    return revision;
}

QLineEdit* FindField(WorldWorkspace& inoutView, const QString& key)
{
    QLineEdit* fieldOrNull = inoutView.window()->findChild<QLineEdit*>(QStringLiteral("worldField:") + key);
    REQUIRE(fieldOrNull != nullptr);
    return fieldOrNull;
}

void TypeField(QLineEdit& inoutField, const QString& text)
{
    inoutField.setFocus();
    inoutField.selectAll();
    QTest::keyClicks(&inoutField, text);
}

void ReportRevision(const char* name, const PlayedRevision& revision)
{
    const Vector3d stop = revision.EyeWorldByFrame.value(WALK_END_FRAME);
    const Vector3d strafe = revision.EyeWorldByFrame.value(LOOK_FRAME);
    WARN("First-Play fixture " << name << ": World sha256 " << revision.WorldSha256.toStdString() << ", walk stop z "
                               << stop.Z << ", strafe end x " << strafe.X << ", centre rgb frame 0 "
                               << revision.RgbByFrame.value(0) << ", frame " << LOOK_FRAME << " "
                               << revision.RgbByFrame.value(LOOK_FRAME));
}

SpawnFootingProblem CheckFixtureSpawn(WorldWorkspace& inoutView, const QString& spawn)
{
    RenderScene scene;
    Vector3d eyeWorld;
    REQUIRE(QTest::qWaitFor([&] { return inoutView.GetPlaySpawnCheck(spawn, scene, eyeWorld); }, WAIT_MILLISECONDS) ==
            true);
    return CheckSpawnFooting(scene, eyeWorld).Problem;
}
#endif
} // namespace

TEST_CASE("The first-Play fixture blocks the opening, then plays the moved gate where the inspector put it",
          "[editor][play][first-play-fixture][.play-native]")
{
#if !defined(LUDUS_FIRST_PERSON_PLAYER)
    SKIP("Needs the macOS Metal first-person player.");
#else
    QTemporaryDir dir;
    REQUIRE(dir.isValid() == true);
    // The workspace opens Worlds by canonical path; macOS temporary folders sit behind the /var link.
    const QString root = QFileInfo(dir.path()).canonicalFilePath();
    const QString worldPath = QDir(root).filePath(FIXTURE_WORLD);
    REQUIRE(QFile::copy(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/tests/fixtures/first_play/first-play.world.json"),
                        worldPath) == true);
    REQUIRE(QFile::setPermissions(worldPath, QFileDevice::ReadOwner | QFileDevice::WriteOwner) == true);
    WorldWorkspace view;
    view.resize(1200, 850);
    view.show();
    view.SetProject(root, 1);
    REQUIRE(view.Open(worldPath) == true);

    // The fixture offers one spawn that stands clear and one that looks plausible but starts inside the wall.
    CHECK(CheckFixtureSpawn(view, ENTRANCE_SPAWN) == SpawnFootingProblem::None);
    CHECK(CheckFixtureSpawn(view, DOORWAY_SPAWN) == SpawnFootingProblem::Obstructed);

    // Revision 1: the gate stands in front of the opening. The walk stops at it, and the strafe ends facing the
    // grey wall to the right of the opening.
    const PlayedRevision blocked = PlaySavedRevision(root, QDir(root).filePath(QStringLiteral("blocked.luplay")));
    CHECK(blocked.IsReady == true);
    const Vector3d blockedStop = blocked.EyeWorldByFrame.value(WALK_END_FRAME);
    CHECK(blockedStop.Z > OLD_GATE_FRONT_Z);
    CHECK(blockedStop.Z < OLD_GATE_FRONT_Z + PLAYER_HALF_DEPTH_METRES + CONTACT_TOLERANCE_METRES);
    CHECK(blocked.EyeWorldByFrame.value(LOOK_FRAME).X > OPEN_STRAFE_METRES);
    CHECK(GetChannelSpread(blocked.RgbByFrame.value(0)) > SATURATED_CHANNEL_SPREAD);
    CHECK(GetChannelSpread(blocked.RgbByFrame.value(LOOK_FRAME)) < SATURATED_CHANNEL_SPREAD);

    // Move the gate behind the opening with the inspector, as an author would, and save.
    REQUIRE(view.SelectEntity(GATE_ENTITY) == true);
    TypeField(*FindField(view, QStringLiteral("transform/x")), QString::number(MOVED_GATE_X));
    TypeField(*FindField(view, QStringLiteral("transform/z")), QString::number(MOVED_GATE_Z));
    QPushButton* applyOrNull = view.window()->findChild<QPushButton*>(QStringLiteral("worldApply"));
    REQUIRE(applyOrNull != nullptr);
    REQUIRE(QTest::qWaitFor([applyOrNull] { return applyOrNull->isEnabled(); }, WAIT_MILLISECONDS) == true);
    applyOrNull->click();
    REQUIRE(QTest::qWaitFor([&view] { return view.Dirty(); }, WAIT_MILLISECONDS) == true);
    REQUIRE(QTest::qWaitFor([&view] { return view.CanSave(); }, WAIT_MILLISECONDS) == true);
    REQUIRE(view.Save() == true);
    REQUIRE(QTest::qWaitFor([&view] { return view.Dirty() == false; }, WAIT_MILLISECONDS) == true);

    // Revision 2: the old place is open and the new one collides. The walk passes the old gate and the wall line and
    // stops at the moved gate; the strafe ends facing it, so the player draws it at its new place.
    const PlayedRevision moved = PlaySavedRevision(root, QDir(root).filePath(QStringLiteral("moved.luplay")));
    CHECK(moved.IsReady == true);
    CHECK(moved.WorldSha256 != blocked.WorldSha256);
    const Vector3d movedStop = moved.EyeWorldByFrame.value(WALK_END_FRAME);
    CHECK(movedStop.Z < WALL_BACK_Z);
    CHECK(movedStop.Z > MOVED_GATE_FRONT_Z);
    CHECK(movedStop.Z < MOVED_GATE_FRONT_Z + PLAYER_HALF_DEPTH_METRES + CONTACT_TOLERANCE_METRES);
    CHECK(moved.EyeWorldByFrame.value(LOOK_FRAME).X > OPEN_STRAFE_METRES);
    CHECK(GetChannelSpread(moved.RgbByFrame.value(LOOK_FRAME)) > SATURATED_CHANNEL_SPREAD);

    // The evidence for both accepted revisions, in the test log.
    ReportRevision("blocked", blocked);
    ReportRevision("moved", moved);
    view.StopPreview();
#endif
}
} // namespace ludus::editor::tests
