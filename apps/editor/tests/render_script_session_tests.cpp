// Scheduling of render scripts against a provider (RS5, issue 3894): staleness across World A, B and A, local faults,
// coalescing, bypass and reads. The provider's answers are played by hand; render_script_worker_tests.cpp runs the real
// one.
#include "internal/render_script_session.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QVector>
#include <catch2/catch_test_macros.hpp>

namespace ludus::editor
{
namespace
{
using foundation::float64;
using foundation::uint32;

struct Provider final
{
    RenderScriptSession Session;
    QVector<QJsonObject> Requests;
    int ValueChanges = 0;
    QStringList Reads;

    Provider()
    {
        QObject::connect(&Session, &RenderScriptSession::SendRequested, [this](const QJsonObject& request) {
            if (request.value(QStringLiteral("type")).toString() != QStringLiteral("retire"))
            {
                Requests.append(request);
            }
        });
        QObject::connect(&Session, &RenderScriptSession::ValuesChanged, [this]() { ++ValueChanges; });
        QObject::connect(&Session, &RenderScriptSession::ReadRequested, [this](const QString& id) {
            Reads.append(id);
        });
    }

    void Answer(const QJsonObject& request, const QString& status, const QVector<float64>& writes = {})
    {
        QJsonArray commands;
        for (qsizetype index = 0; index < writes.size(); ++index)
        {
            commands.append(QJsonObject{{QStringLiteral("port"), static_cast<qint64>(index + 1)},
                                        {QStringLiteral("value"), writes.at(index)}});
        }
        Session.Receive({{QStringLiteral("id"), request.value(QStringLiteral("id"))},
                         {QStringLiteral("status"), status},
                         {QStringLiteral("commands"), commands}});
    }

    void AnswerNext(const QString& status, const QVector<float64>& writes = {})
    {
        REQUIRE(Requests.isEmpty() == false);
        Answer(Requests.takeFirst(), status, writes);
    }
};

RenderScriptProgram MakeWriter(const QString& id, const QByteArray& code)
{
    return
    {
        .Id = id,
        .Trigger = QStringLiteral("BeforeRender"),
        .Ports = {
        {
            .Id = QStringLiteral("gain"),
            .Producer = QStringLiteral("Main/map"),
            .Port = QStringLiteral("exposure"),
            .Pass = QStringLiteral("Main/map"),
            .Type = QStringLiteral("Float32"),
        }},
        .Bytecode = code,
    };
}

RenderScriptProgram MakeReader(const QString& trigger)
{
    RenderScriptProgram reader;
    reader.Id = QStringLiteral("meter");
    reader.Trigger = trigger;
    reader.IsReader = true;
    reader.Bytecode = "meter";
    return reader;
}

RenderScriptRender MakeRender(uint32 revision, uint32 generation = 1)
{
    RenderScriptRender render;
    render.Revision = revision;
    render.Generation = generation;
    return render;
}

const QString COMMITTED = QStringLiteral("Committed");
const QString FADE = QStringLiteral("fade");
} // namespace

TEST_CASE("A result of World A never reaches World B or a returning World A", "[editor][render-scripts]")
{
    Provider provider;
    RenderScriptSession& session = provider.Session;
    session.BeginTarget(QStringLiteral("world:a"));
    session.SetScripts({MakeWriter(FADE, "a")}, {});
    static_cast<void>(session.PrepareRender(MakeRender(1)));
    provider.AnswerNext(COMMITTED);
    const QJsonObject late = provider.Requests.takeFirst();

    session.BeginTarget(QStringLiteral("world:b"));
    CHECK(session.GetValues().isEmpty() == true);
    session.BeginTarget(QStringLiteral("world:a"));
    session.SetScripts({MakeWriter(FADE, "a")}, {});
    provider.Answer(late, COMMITTED, {3});
    CHECK(session.GetValues().isEmpty() == true);
    CHECK(session.GetDiscardedAnswers() == 1);
    CHECK(provider.ValueChanges == 0);

    provider.AnswerNext(COMMITTED);
    static_cast<void>(session.PrepareRender(MakeRender(2)));
    provider.AnswerNext(COMMITTED, {5});
    REQUIRE(session.GetValues().size() == 1);
    CHECK(session.GetValues().first().Value == 5);
    CHECK(session.GetReport(FADE).State == RenderScriptState::Live);
}

TEST_CASE("Renders during a run coalesce to the newest one", "[editor][render-scripts]")
{
    Provider provider;
    RenderScriptSession& session = provider.Session;
    session.BeginTarget(QStringLiteral("world:a"));
    session.SetScripts({MakeWriter(FADE, "a")}, {});
    provider.AnswerNext(COMMITTED);
    static_cast<void>(session.PrepareRender(MakeRender(1)));
    static_cast<void>(session.PrepareRender(MakeRender(2)));
    const RenderScriptRender newest = session.PrepareRender(MakeRender(3));
    REQUIRE(provider.Requests.size() == 1);
    provider.AnswerNext(COMMITTED, {1});
    // The first answer belongs to render 1, so it is in use but labelled Previous.
    CHECK(session.GetReport(FADE).State == RenderScriptState::Previous);
    CHECK(session.GetReport(FADE).Producer.Revision == 1);
    CHECK(session.GetReport(FADE).Requested == newest);
    REQUIRE(provider.Requests.size() == 1);
    provider.AnswerNext(COMMITTED, {1});
    CHECK(session.GetReport(FADE).State == RenderScriptState::Live);
    CHECK(session.GetReport(FADE).Producer == newest);
    // An unchanged value asks for no extra render.
    CHECK(provider.ValueChanges == 1);
    CHECK(session.GetReport(FADE).Runs == 2);
}

TEST_CASE("A failed edit keeps the accepted version and leaves other scripts running", "[editor][render-scripts]")
{
    Provider provider;
    RenderScriptSession& session = provider.Session;
    session.BeginTarget(QStringLiteral("world:a"));
    RenderScriptProgram other = MakeWriter(QStringLiteral("other"), "o");
    other.Ports.first().Producer = QStringLiteral("Main/second");
    session.SetScripts({MakeWriter(FADE, "a"), other}, {});
    provider.AnswerNext(COMMITTED);
    provider.AnswerNext(COMMITTED);
    static_cast<void>(session.PrepareRender(MakeRender(1)));
    provider.AnswerNext(COMMITTED, {2});
    provider.AnswerNext(COMMITTED, {7});

    SECTION("compile problem")
    {
        session.SetScripts({other}, {{FADE, QStringLiteral("fade.luau:3: expected number")}});
        CHECK(session.GetReport(FADE).State == RenderScriptState::Problem);
        CHECK(session.GetReport(FADE).Message.contains(QStringLiteral("fade.luau:3")) == true);
    }
    SECTION("the new version fails to load")
    {
        session.SetScripts({MakeWriter(FADE, "b"), other}, {});
        REQUIRE(provider.Requests.size() == 1);
        provider.AnswerNext(QStringLiteral("Memory"));
        CHECK(session.GetReport(FADE).State == RenderScriptState::Suspended);
        CHECK(session.GetReport(FADE).Message.contains(QStringLiteral("stays in use")) == true);
    }
    SECTION("the callback faults")
    {
        static_cast<void>(session.PrepareRender(MakeRender(2)));
        provider.AnswerNext(QStringLiteral("Instructions"));
        provider.AnswerNext(COMMITTED, {8});
        CHECK(session.GetReport(FADE).State == RenderScriptState::Suspended);
        // It is not asked again until it is edited or run.
        static_cast<void>(session.PrepareRender(MakeRender(3)));
        CHECK(provider.Requests.size() == 1);
        provider.AnswerNext(COMMITTED, {8});
        REQUIRE(session.Run(FADE) == true);
        provider.AnswerNext(COMMITTED);
        provider.AnswerNext(COMMITTED, {4});
        CHECK(session.GetReport(FADE).State == RenderScriptState::Live);
        CHECK(session.GetValues().first().Value == 4);
        return;
    }
    REQUIRE(session.GetValues().size() == 2);
    CHECK(session.GetReport(QStringLiteral("other")).State == RenderScriptState::Live);
}

TEST_CASE("An accepted edit reruns at once and an unchanged script is not applied again", "[editor][render-scripts]")
{
    Provider provider;
    RenderScriptSession& session = provider.Session;
    session.BeginTarget(QStringLiteral("world:a"));
    session.SetScripts({MakeWriter(FADE, "a")}, {});
    provider.AnswerNext(COMMITTED);
    static_cast<void>(session.PrepareRender(MakeRender(1)));
    provider.AnswerNext(COMMITTED, {2});
    session.SetScripts({MakeWriter(FADE, "a")}, {});
    CHECK(provider.Requests.isEmpty() == true);
    session.SetScripts({MakeWriter(FADE, "b")}, {});
    // The last accepted value stays until the edit answers.
    CHECK(session.GetValues().first().Value == 2);
    CHECK(session.GetReport(FADE).State == RenderScriptState::Previous);
    provider.AnswerNext(COMMITTED);
    provider.AnswerNext(COMMITTED, {9});
    CHECK(session.GetValues().first().Value == 9);
    CHECK(session.GetReport(FADE).State == RenderScriptState::Live);
}

TEST_CASE("Bypass and a stopped provider keep the graph drawing", "[editor][render-scripts]")
{
    Provider provider;
    RenderScriptSession& session = provider.Session;
    session.BeginTarget(QStringLiteral("world:a"));
    session.SetScripts({MakeWriter(FADE, "a")}, {});
    provider.AnswerNext(COMMITTED);
    static_cast<void>(session.PrepareRender(MakeRender(1)));
    provider.AnswerNext(COMMITTED, {2});
    session.SetBypassed(FADE, true);
    CHECK(session.GetValues().isEmpty() == true);
    CHECK(session.Run(FADE) == false);
    static_cast<void>(session.PrepareRender(MakeRender(2)));
    CHECK(provider.Requests.isEmpty() == true);
    session.SetBypassed(FADE, false);
    provider.AnswerNext(COMMITTED, {3});
    CHECK(session.GetValues().first().Value == 3);

    session.StopProvider(QStringLiteral("The script provider stopped."));
    CHECK(session.GetReport(FADE).State == RenderScriptState::Previous);
    CHECK(session.GetValues().first().Value == 3);
    session.RestartProvider();
    provider.AnswerNext(COMMITTED);
    provider.AnswerNext(COMMITTED, {3});
    CHECK(session.GetReport(FADE).State == RenderScriptState::Live);
}

TEST_CASE("Run reads once, Cancel discards the late copy, and an older producer is labelled Previous",
          "[editor][render-scripts]")
{
    Provider provider;
    RenderScriptSession& session = provider.Session;
    const QString meter = QStringLiteral("meter");
    session.BeginTarget(QStringLiteral("world:a"));
    session.SetScripts({MakeReader(QStringLiteral("OnDemand"))}, {});
    provider.AnswerNext(COMMITTED);
    const RenderScriptRender first = session.PrepareRender(MakeRender(1));
    CHECK(provider.Reads.isEmpty() == true);
    REQUIRE(session.Run(meter) == true);
    CHECK(session.Run(meter) == false);
    CHECK(provider.Reads == QStringList{meter});
    REQUIRE(session.Cancel(meter) == true);
    session.DeliverResult(meter, first, first, {0.5});
    CHECK(session.GetDiscardedAnswers() == 1);
    CHECK(provider.Requests.isEmpty() == true);

    REQUIRE(session.Run(meter) == true);
    const RenderScriptRender second = session.PrepareRender(MakeRender(2));
    session.DeliverResult(meter, first, second, {0.5, 0.25});
    REQUIRE(provider.Requests.size() == 1);
    const QJsonArray events = provider.Requests.first().value(QStringLiteral("events")).toArray();
    CHECK(events.last().toObject().value(QStringLiteral("trigger")) == QStringLiteral("ResultsReady"));
    CHECK(events.last().toObject().value(QStringLiteral("results")).toArray().size() == 2);
    provider.AnswerNext(QStringLiteral("Previous"));
    const RenderScriptReport report = session.GetReport(meter);
    CHECK(report.State == RenderScriptState::Previous);
    CHECK(report.Producer == first);
    CHECK(report.Values == QVector<float64>{0.5, 0.25});
    session.FailResult(meter, QStringLiteral("ignored while idle"));
    CHECK(session.GetReport(meter).State == RenderScriptState::Previous);
}
} // namespace ludus::editor
