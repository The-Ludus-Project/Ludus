#include <ludus/runtime/render_variables/storage.hpp>

#include "variables.hpp"

#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::runtime::variables;
using namespace ludus::runtime::variables::generated;
using ludus::foundation::float32;

constexpr usize READER = 0;
constexpr usize WRITER = 1;
constexpr Context LIVE{ .Session = 1, .Target = 1, .Graph = 1, .View = 1, .Frame = 1, .Render = 1 };

template <typename Declaration>
typename Column<Declaration>::Instance OpenInstance(Column<Declaration>& inoutColumn, const Context& context)
{
    typename Column<Declaration>::Instance token;
    REQUIRE(inoutColumn.Open(context, token) == true);
    return token;
}

template <typename Declaration>
float32 ReadValue(const Column<Declaration>& column, typename Column<Declaration>::Instance token)
{
    float32 value = 0;
    uint64 version = 0;
    REQUIRE(column.Read(token, READER, value, version) == State::Ready);
    CHECK(version > 0);
    return value;
}

TEST_CASE("RV1 projects scope keys independently across sessions, Worlds and split views")
{
    Storage storage;
    Context other = LIVE;
    ++other.Session;
    const Column<Slot0>::Instance project = OpenInstance(storage.Values0, LIVE);
    CHECK(OpenInstance(storage.Values0, other) != project);
    other = LIVE;
    ++other.Target;
    CHECK(OpenInstance(storage.Values0, other) == project);
    const Column<Slot1>::Instance world = OpenInstance(storage.Values1, LIVE);
    REQUIRE(storage.Values1.Write(world, WRITER, 2) == true);
    CHECK(ReadValue(storage.Values1, OpenInstance(storage.Values1, other)) == 1);
    CHECK(OpenInstance(storage.Values2, LIVE) != OpenInstance(storage.Values2, other));
    CHECK(OpenInstance(storage.Values3, LIVE) != OpenInstance(storage.Values3, other));
    REQUIRE(storage.Values1.Retire(world) == true);
    ++other.Target;
    CHECK(ReadValue(storage.Values1, OpenInstance(storage.Values1, other)) == 1);
    CHECK(storage.Values1.Write(world, WRITER, 0) == false);

    other = LIVE;
    ++other.View;
    CHECK(OpenInstance(storage.Values4, LIVE) == OpenInstance(storage.Values4, other));
    CHECK(OpenInstance(storage.Values3, LIVE) != OpenInstance(storage.Values3, other));
    CHECK(OpenInstance(storage.Values5, LIVE) != OpenInstance(storage.Values5, other));
    other = LIVE;
    ++other.Graph;
    CHECK(OpenInstance(storage.Values2, LIVE) != OpenInstance(storage.Values2, other));
    CHECK(OpenInstance(storage.Values3, LIVE) == OpenInstance(storage.Values3, other));
    CHECK(OpenInstance(storage.Values5, LIVE) != OpenInstance(storage.Values5, other));
    other = LIVE;
    ++other.Frame;
    CHECK(OpenInstance(storage.Values4, LIVE) != OpenInstance(storage.Values4, other));
    CHECK(OpenInstance(storage.Values5, LIVE) == OpenInstance(storage.Values5, other));
    ++other.Render;
    CHECK(OpenInstance(storage.Values5, LIVE) != OpenInstance(storage.Values5, other));
    Column<Slot5>::Instance missing;
    other.View = 0;
    CHECK(storage.Values5.Open(other, missing) == false);
}

TEST_CASE("RV1 rejected writes and abandoned replacements preserve accepted values")
{
    Storage storage;
    const Column<Slot0>::Instance token = OpenInstance(storage.Values0, LIVE);
    REQUIRE(storage.Values0.Write(token, WRITER, 0) == true);
    CHECK(storage.Values0.Write(token, READER, 2) == false);
    CHECK(storage.Values0.Write(token, WRITER, -1) == false);
    CHECK(storage.Values0.Write(token, WRITER, 11) == false);
    float32 value = 1;
    uint64 version = 0;
    CHECK(storage.Values0.Read(token, WRITER, value, version) == State::Denied);
    CHECK(storage.Values0.Read(token, 64, value, version) == State::Denied);
    CHECK(value == 1);
    CHECK(version == 0);

    Storage candidate = storage;
    CHECK(candidate.Values0.Write(token, WRITER, 2) == true);
    CHECK(ReadValue(storage.Values0, token) == 0);
    CHECK(candidate.Values0.Retire(token) == true);
    const Column<Slot0>::Instance abandoned = OpenInstance(candidate.Values0, LIVE);
    candidate = storage;
    CHECK(candidate.Values0.Write(abandoned, WRITER, 2) == false);
    REQUIRE(candidate.Values0.Write(token, WRITER, 1) == true);
    storage = candidate;
    CHECK(ReadValue(storage.Values0, token) == 1);

    const Column<Slot8>::Instance collection = OpenInstance(storage.Values8, LIVE);
    Slot8::Value data;
    REQUIRE(storage.Values8.Read(collection, READER, data, version) == State::Ready);
    CHECK(data.Count == 1);
    CHECK(data.Elements[0].Field0[1] == -2.5);
    CHECK(data.Elements[0].Field1 == ~uint64{0});
    CHECK(data.Elements[0].Field2 == true);
    data.Count = 3;
    CHECK(storage.Values8.Write(collection, WRITER, data) == false);
}

TEST_CASE("RV1 freeze survives frame retirement and explicit carry crosses executions only once")
{
    Storage storage;
    Column<Slot5>& results = storage.Values5;
    const Column<Slot5>::Instance render = OpenInstance(results, LIVE);
    const Column<Slot7>::Instance history = OpenInstance(storage.Values7, LIVE);
    float32 value = 2;
    uint64 version = 0;
    CHECK(results.Read(render, READER, value, version) == State::Unset);
    CHECK(results.Mark(render, WRITER, State::Pending) == true);
    CHECK(results.Read(render, READER, value, version) == State::Pending);
    CHECK(results.Mark(render, WRITER, State::Failed) == true);
    CHECK(results.Read(render, READER, value, version) == State::Failed);
    CHECK(value == 2);
    CHECK(storage.Values7.Carry(history, results, render, 1) == true);
    CHECK(ReadValue(storage.Values7, history) == 1);
    REQUIRE(results.Write(render, WRITER, 2) == true);
    Column<Slot5>::Instance snapshot;
    REQUIRE(results.Freeze(render, snapshot) == true);
    REQUIRE(results.Write(render, WRITER, 0) == true);
    REQUIRE(results.Retire(render) == true);
    CHECK(results.Write(snapshot, WRITER, 0) == false);
    CHECK(ReadValue(results, snapshot) == 2);
    CHECK(ReadValue(storage.Values7, history) == 1);
    CHECK(storage.Values7.Carry(history, results, snapshot, 2) == true);
    CHECK(storage.Values7.Carry(history, results, snapshot, 1) == false);
    CHECK(ReadValue(storage.Values7, history) == 2);
    Context split = LIVE;
    ++split.View;
    CHECK(storage.Values7.Carry(OpenInstance(storage.Values7, split), results, snapshot, 3) == false);
    CHECK(results.Retire(snapshot) == true);
    CHECK(results.Read(snapshot, READER, value, version) == State::Denied);

    const Column<Slot4>::Instance frame = OpenInstance(storage.Values4, LIVE);
    Column<Slot4>::Instance retained;
    for (usize i = 1; i < INSTANCE_LIMIT; ++i)
    {
        REQUIRE(storage.Values4.Freeze(frame, retained) == true);
    }
    CHECK(storage.Values4.Freeze(frame, retained) == false);
    CHECK(storage.Values4.Retire(frame) == true);
    CHECK(ReadValue(storage.Values4, retained) == 1);
    CHECK(storage.Values4.Retire(retained) == true);
}

TEST_CASE("RV1 concurrent captures fork selected inputs without modifying the live branch")
{
    Storage storage;
    Column<Slot6>::Instance capture;
    CHECK(storage.Values6.Open(LIVE, capture) == false);
    Context first = LIVE;
    first.Capture = 1;
    Context second = LIVE;
    second.Capture = 2;
    const Column<Slot0>::Instance project = OpenInstance(storage.Values0, LIVE);
    Column<Slot0>::Instance fork;
    REQUIRE(storage.Values0.Fork(project, first.Capture, fork) == true);
    REQUIRE(storage.Values0.Write(project, WRITER, 2) == true);
    REQUIRE(storage.Values0.Fork(project, second.Capture, fork) == true);
    CHECK(ReadValue(storage.Values0, OpenInstance(storage.Values0, first)) == 1);
    CHECK(ReadValue(storage.Values0, OpenInstance(storage.Values0, second)) == 2);
    REQUIRE(storage.Values0.Write(fork, WRITER, 0) == true);
    CHECK(ReadValue(storage.Values0, project) == 2);
    capture = OpenInstance(storage.Values6, first);
    ++first.Render;
    ++first.Frame;
    CHECK(OpenInstance(storage.Values6, first) == capture);
    CHECK(OpenInstance(storage.Values6, second) != capture);
    CHECK(storage.Values6.Retire(capture) == true);
    CHECK(storage.Values6.Write(capture, WRITER, 1) == false);
}
} // namespace
