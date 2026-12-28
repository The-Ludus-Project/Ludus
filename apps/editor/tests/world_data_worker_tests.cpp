#include "internal/render_callback_worker.h"
#include "knife_world.hpp"

#include <ludus/foundation/base/core.h>
#include <ludus_world/Distance.hpp>

#include <QByteArray>
#include <QObject>
#include <QPointer>
#include <QProcess>
#include <QTest>

#include <catch2/catch_test_macros.hpp>

using namespace ludus::runtime::world_data;
using namespace ludus::runtime::world_data::tests;
namespace callbacks = ludus::runtime::render_callbacks;

TEST_CASE("World Data preview runs the project worker and matches a direct property during motion")
{
    KnifeWorld world;
    world.Add("a").Position.X = 1;
    world.Save();
    constexpr WorldRecordField FIELD{"Distance", ValueType::Float32, 1, 0};
    constexpr WorldRecordMapping MAPPING{ .Destination = "Distance", .Unit = "m" };
    constexpr WorldDataColumn REACH
    {
        .Input = {"Distance", HostType::Float32, 1, "m"},
        .Component = "knife",
        .Property = "reach",
    };
    WorldDataDeclaration direct = MakeKnifeDeclaration();
    direct.Layout = {"Main/distances", KNIFE_KEY, sizeof(float32), KNIFE_CAPACITY, {&FIELD, 1}};
    direct.Columns = {&REACH, 1};
    direct.Mappings = {&MAPPING, 1};

    ludus::editor::RenderCallbackWorker worker;
    WorldDataSession session;
    const WorldDataProducer& producer = ludus_world::Distance::PRODUCER;
    WorldDataDeclaration custom = direct;
    custom.Columns = {};
    custom.ProducerOrNull = &producer;
    custom.ExecutorOrNull = &worker;
    const StaticArray<WorldDataDeclaration, 2> declarations{{direct, custom}};
    WorldDataError error;
    REQUIRE(session.Activate(declarations, world, nullptr, error) == WorldDataStatus::Ready);
    Progress result = Progress::Pending;
    QObject::connect(&worker,
                     &ludus::editor::RenderCallbackWorker::Completed,
                     &worker,
                     [&](uint64 run, const callbacks::Status& status, const QByteArray& outputs, bool) {
                         result = session.CompleteProducer(
                             run,
                             status,
                             {reinterpret_cast<const uint8*>(outputs.constData()), static_cast<usize>(outputs.size())});
                     });
    worker.Launch(QString::fromUtf8(LUDUS_DISTANCE_WORKER),
                  QByteArray(producer.Digest.data(), static_cast<qsizetype>(producer.Digest.size())),
                  1);
    constexpr int WAIT_MILLISECONDS = 15000;
    REQUIRE(QTest::qWaitFor([&]() { return worker.IsReady(); }, WAIT_MILLISECONDS) == true);
    for (uint64 frame = 1; frame <= 2; ++frame)
    {
        if (frame == 2)
        {
            world.Get("light").Position.X = 0.5F;
            world.Get("a").Reach = 0.5;
            world.Save();
            const StaticArray<WorldChange, 2> changes{{
                { .Entity = "light" },
                { .Entity = "a", .Kind = WorldChangeKind::Component, .Component = "knife" },
            }};
            REQUIRE(session.Commit(changes) == Progress::Ready);
        }
        result = Progress::Pending;
        REQUIRE(session.Present(frame) == Progress::Pending);
        REQUIRE(QTest::qWaitFor([&]() { return result != Progress::Pending; }, WAIT_MILLISECONDS) == true);
        REQUIRE(result == Progress::Ready);
        const WorldDataRecords expected = session.GetRecords(0);
        const WorldDataRecords actual = session.GetRecords(1);
        REQUIRE(expected.Version == frame);
        REQUIRE(actual.Version == frame);
        REQUIRE(actual.Bytes.GetSize() == sizeof(float32));
        REQUIRE(actual.Bytes.GetSize() == expected.Bytes.GetSize());
        for (usize i = 0; i < actual.Bytes.GetSize(); ++i)
        {
            CHECK(actual.Bytes[i] == expected.Bytes[i]);
        }
    }
    const QPointer<QProcess> process = worker.findChild<QProcess*>();
    REQUIRE(process.isNull() == false);
    world.Get("light").Position.X = 1;
    const WorldChange changed{ .Entity = "light" };
    REQUIRE(session.Commit({&changed, 1}) == Progress::Ready);
    REQUIRE(session.Present(3) == Progress::Pending);
    REQUIRE(session.CancelProducer(1) == Progress::Ready);
    CHECK(session.GetRecords(1).Version == 2);
    REQUIRE(QTest::qWaitFor([&]() { return process.isNull() == true || process->state() == QProcess::NotRunning; },
                            WAIT_MILLISECONDS) == true);
}
