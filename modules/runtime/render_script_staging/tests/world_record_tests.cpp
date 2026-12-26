#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/runtime/render_script_staging/world_record.hpp>

#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::foundation;
using namespace ludus::runtime::render_script_staging;
using ludus::content::render_graph_format::ShaderTarget;

constexpr usize VECTOR_WIDTH = 3;
constexpr usize FIELD_COUNT = 3;
constexpr usize STRIDE = 48;
constexpr usize CAPACITY = 2;
constexpr usize SCALAR_COUNT = 6;
constexpr WorldRecordKey KEY{ShaderTarget::Metal, {{1}}};
constexpr StaticArray<WorldRecordField, FIELD_COUNT> FIELDS{{
    {"OriginWorld", ValueType::Float32, VECTOR_WIDTH, 0},
    {"DirectionWorld", ValueType::Float32, VECTOR_WIDTH, 16},
    {"CoveredDirectionWorld", ValueType::Float32, VECTOR_WIDTH, 32},
}};
constexpr WorldRecordLayout LAYOUT{"Main/edges", KEY, STRIDE, CAPACITY, FIELDS};
constexpr StaticArray<WorldRecordInput, 2> INPUTS{{
    {"Edge.DirectionWorld", HostType::Float32, VECTOR_WIDTH, {}, "World"},
    {"Edge.Position", HostType::Float64, VECTOR_WIDTH, "m", "World"},
}};
constexpr StaticArray<HostValue, VECTOR_WIDTH> COVERED{
    {{HostType::Float32, 1}, {HostType::Float32, 0}, {HostType::Float32, 0}}};
constexpr StaticArray<WorldRecordMapping, FIELD_COUNT> MAPPINGS{{
    { .Destination = "CoveredDirectionWorld", .Constant = COVERED, .Space = "World" },
    { .Destination = "OriginWorld", .Source = "Edge.Position", .Unit = "m", .Space = "World" },
    { .Destination = "DirectionWorld", .Space = "World" },
}};
constexpr StaticArray<HostValue, SCALAR_COUNT> ROW{{
    {HostType::Float32, 0},
    {HostType::Float32, 1},
    {HostType::Float32, 0},
    {HostType::Float64, -2},
    {HostType::Float64, 0.5},
    {HostType::Float64, 2},
}};

TEST_CASE("World records project by name and encode explicit fields and constants with deterministic padding")
{
    WorldRecordPlan plan;
    StaticArray<uint8, STRIDE + 1> bytes{};
    bytes.Fill(0xff);
    REQUIRE(plan.Pack(KEY, 1, ROW, bytes).Code == Status::Stale);
    REQUIRE(plan.Compile(LAYOUT, INPUTS, MAPPINGS).Code == Status::Ready);
    REQUIRE(plan.Pack(KEY, 0, {}, {}).Code == Status::Ready);
    REQUIRE(plan.Pack(KEY, 1, ROW, bytes).Code == Status::Ready);
    constexpr StaticArray<uint8, STRIDE + 1> EXPECTED{{
        0, 0, 0, 0xc0, 0, 0, 0, 0x3f, 0, 0,    0,    0x40, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x80, 0x3f, 0,
        0, 0, 0, 0,    0, 0, 0, 0,    0, 0x80, 0x3f, 0,    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,    0xff,
    }};
    REQUIRE(bytes == EXPECTED);
}

TEST_CASE("World record recompilation preserves the accepted mapping on ambiguous, missing or incompatible input")
{
    WorldRecordPlan plan;
    REQUIRE(plan.Compile(LAYOUT, INPUTS, MAPPINGS).Code == Status::Ready);
    StaticArray<WorldRecordInput, FIELD_COUNT> ambiguous{{INPUTS[0], INPUTS[1], INPUTS[0]}};
    ambiguous[2].Name = "Other.DirectionWorld";
    const WorldRecordResult rejected = plan.Compile(LAYOUT, ambiguous, MAPPINGS);
    REQUIRE(rejected.Code == Status::InvalidPlan);
    REQUIRE(rejected.Field == 1);
    REQUIRE(rejected.Repair[0] != '\0');
    StaticArray<WorldRecordMapping, FIELD_COUNT> mappings = MAPPINGS;
    mappings[2].Source = "Other.DirectionWorld";
    WorldRecordPlan explicitPlan;
    REQUIRE(explicitPlan.Compile(LAYOUT, ambiguous, mappings).Code == Status::Ready);
    REQUIRE(plan.Compile(LAYOUT, INPUTS, mappings).Code == Status::InvalidPlan);
    mappings[2] = mappings[1];
    REQUIRE(plan.Compile(LAYOUT, INPUTS, mappings).Code == Status::InvalidPlan);
    mappings[2].Destination = "Missing";
    REQUIRE(plan.Compile(LAYOUT, INPUTS, mappings).Code == Status::InvalidPlan);
    mappings = MAPPINGS;
    mappings[0].Source = "Edge.DirectionWorld";
    REQUIRE(plan.Compile(LAYOUT, INPUTS, mappings).Code == Status::InvalidPlan);
    mappings = MAPPINGS;
    StaticArray<HostValue, VECTOR_WIDTH> constants = COVERED;
    mappings[0].Constant = constants;
    constants[1].Type = HostType::Int32;
    REQUIRE(plan.Compile(LAYOUT, INPUTS, mappings).Code == Status::InvalidValue);
    constants = COVERED;
    constants[2].Number = 1e100;
    REQUIRE(plan.Compile(LAYOUT, INPUTS, mappings).Code == Status::InvalidValue);
    mappings[0].Constant = {constants.GetData(), 1};
    REQUIRE(plan.Compile(LAYOUT, INPUTS, mappings).Code == Status::InvalidPlan);
    StaticArray<WorldRecordInput, 2> inputs = INPUTS;
    inputs[1].Unit = "mm";
    REQUIRE(plan.Compile(LAYOUT, inputs, MAPPINGS).Code == Status::InvalidPlan);
    inputs = INPUTS;
    inputs[0].Space = "Mesh";
    REQUIRE(plan.Compile(LAYOUT, inputs, MAPPINGS).Code == Status::InvalidPlan);
    inputs = INPUTS;
    inputs[0].Lanes = 2;
    REQUIRE(plan.Compile(LAYOUT, inputs, MAPPINGS).Code == Status::InvalidPlan);
    inputs[0].Lanes = VECTOR_WIDTH;
    inputs[0].Type = HostType::Int32;
    REQUIRE(plan.Compile(LAYOUT, inputs, MAPPINGS).Code == Status::InvalidPlan);
    StaticArray<uint8, STRIDE> bytes{};
    REQUIRE(plan.Pack(KEY, 1, ROW, bytes).Code == Status::Ready);
}

TEST_CASE("World records reject stale layouts, overlap, overflow and short views before writing")
{
    WorldRecordPlan plan;
    REQUIRE(plan.Compile(LAYOUT, INPUTS, MAPPINGS).Code == Status::Ready);
    WorldRecordLayout layout = LAYOUT;
    StaticArray<WorldRecordField, FIELD_COUNT> fields = FIELDS;
    layout.Fields = fields;
    constexpr usize INVALID_OFFSET_COUNT = 4;
    for (const usize offset : StaticArray<usize, INVALID_OFFSET_COUNT>{{0, 12, STRIDE, ~usize{0} - 15}})
    {
        fields[1].Offset = offset;
        REQUIRE(plan.Compile(layout, INPUTS, MAPPINGS).Code == Status::InvalidPlan);
    }
    fields = FIELDS;
    fields[1].Name = fields[0].Name;
    REQUIRE(plan.Compile(layout, INPUTS, MAPPINGS).Code == Status::InvalidPlan);
    layout = LAYOUT;
    layout.Stride = STRIDE - WORD_BYTES;
    REQUIRE(plan.Compile(layout, INPUTS, MAPPINGS).Code == Status::InvalidPlan);
    layout = LAYOUT;
    layout.Capacity = ~usize{0};
    REQUIRE(plan.Compile(layout, INPUTS, MAPPINGS).Code == Status::Capacity);
    layout = LAYOUT;
    layout.Key = {};
    REQUIRE(plan.Compile(layout, INPUTS, MAPPINGS).Code == Status::InvalidPlan);
    StaticArray<uint8, STRIDE> bytes{};
    bytes.Fill(0xab);
    const StaticArray<uint8, STRIDE> original = bytes;
    WorldRecordKey stale = KEY;
    stale.Target = ShaderTarget::Wgsl;
    REQUIRE(plan.Pack(stale, 1, ROW, bytes).Code == Status::Stale);
    stale = KEY;
    stale.Digest[1] = 1;
    REQUIRE(plan.Pack(stale, 1, ROW, bytes).Code == Status::Stale);
    REQUIRE(plan.Pack(KEY, ~usize{0}, {}, bytes).Code == Status::Capacity);
    REQUIRE(plan.Pack(KEY, 1, ROW, {bytes.GetData(), STRIDE - 1}).Code == Status::Capacity);
    REQUIRE(plan.Pack(KEY, 1, {nullptr, SCALAR_COUNT}, bytes).Code == Status::InvalidValue);
    REQUIRE(bytes == original);
}

TEST_CASE("World records check narrowing, signed and unsigned words and preserve bytes on late row failure")
{
    constexpr usize MIXED_STRIDE = 16;
    constexpr StaticArray<WorldRecordField, FIELD_COUNT> MIXED{{
        {"Pair", ValueType::Float32, 2, 0},
        {"Index", ValueType::UInt32, 1, 8},
        {"Sign", ValueType::Int32, 1, 12},
    }};
    constexpr usize ROW_WIDTH = 4;
    const WorldRecordLayout layout{"Main/mixed", KEY, MIXED_STRIDE, CAPACITY, MIXED};
    constexpr StaticArray<WorldRecordInput, FIELD_COUNT> SCHEMA{{
        {"Sign", HostType::Int32},
        {"Pair", HostType::Float64, 2},
        {"Index", HostType::UInt32},
    }};
    StaticArray<HostValue, ROW_WIDTH * CAPACITY> rows{{
        {HostType::Int32, -2},
        {HostType::Float64, 1},
        {HostType::Float64, 2},
        {HostType::UInt32, 0xffffffffU},
        {HostType::Int32, -1},
        {HostType::Float64, 0.1},
        {HostType::Float64, 0},
        {HostType::UInt32, 1},
    }};
    StaticArray<uint8, MIXED_STRIDE * CAPACITY> bytes{};
    bytes.Fill(0xab);
    const StaticArray<uint8, MIXED_STRIDE * CAPACITY> original = bytes;
    WorldRecordPlan plan;
    REQUIRE(plan.Compile(layout, SCHEMA).Code == Status::Ready);
    const WorldRecordResult failed = plan.Pack(KEY, CAPACITY, rows, bytes);
    REQUIRE(failed.Code == Status::InvalidValue);
    REQUIRE(failed.Row == 1);
    REQUIRE(bytes == original);
    constexpr StaticArray<WorldRecordMapping, 1> ROUND{
        {{ .Destination = "Pair", .Convert = Conversion::RoundToNearest }}};
    REQUIRE(plan.Compile(layout, SCHEMA, ROUND).Code == Status::Ready);
    rows[ROW_WIDTH + 1].Number = 1e100;
    REQUIRE(plan.Pack(KEY, CAPACITY, rows, bytes).Code == Status::InvalidValue);
    rows[ROW_WIDTH + 1].Number = 0.1;
    rows.GetLast().Number = -1;
    REQUIRE(plan.Pack(KEY, CAPACITY, rows, bytes).Code == Status::InvalidValue);
    REQUIRE(bytes == original);
    rows.GetLast().Number = 1;
    REQUIRE(plan.Pack(KEY, CAPACITY, rows, bytes).Code == Status::Ready);
    constexpr StaticArray<uint32, ROW_WIDTH * CAPACITY> WORDS{{
        0x3f800000U,
        0x40000000U,
        0xffffffffU,
        0xfffffffeU,
        0x3dcccccdU,
        0,
        1,
        0xffffffffU,
    }};
    for (usize i = 0; i < WORDS.GetSize(); ++i)
    {
        uint32 word = 0;
        REQUIRE(TryReadLittleEndian({bytes.GetData() + i * WORD_BYTES, WORD_BYTES}, word) == true);
        REQUIRE(word == WORDS[i]);
    }
}
} // namespace
