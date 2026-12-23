#include "preprocessor_test_support.hpp"

#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/tooling/shader_language/limits.hpp>
#include <ludus/tooling/shader_language/pipeline.hpp>

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <string_view>

namespace
{
namespace foundation = ludus::foundation;
namespace language = ludus::tooling::shader_language;
using language::test::Snapshot;

/// The result of lowering a snapshot, with its text and diagnostics as strings.
struct Lowered final
{
    language::Status Outcome = language::Status::InvalidRequest;
    std::string Text;
    std::string Diagnostics;
    language::LoweringResult Result;
};

Lowered LowerSnapshot(Snapshot& inoutSnapshot,
                      std::string_view root = "main.lusl",
                      const language::LoweringOptions& options = language::LoweringOptions{})
{
    // Run builds the request's views; LowerToSlang preprocesses it again.
    (void)inoutSnapshot.Run(root);
    Lowered lowered;
    lowered.Outcome = language::LowerToSlang(inoutSnapshot.GetRequest(), options, lowered.Result);
    lowered.Text.assign(lowered.Result.Text.GetData(), lowered.Result.Text.GetSize());
    for (const language::Diagnostic& diagnostic : lowered.Result.Diagnostics)
    {
        lowered.Diagnostics += language::GetDiagnosticCodeName(diagnostic.Code);
        lowered.Diagnostics += ": ";
        lowered.Diagnostics += diagnostic.Message.GetView();
        lowered.Diagnostics += '\n';
    }
    return lowered;
}

Lowered Lower(std::string text, const language::LoweringOptions& options = language::LoweringOptions{})
{
    Snapshot snapshot;
    snapshot.AddFile("main.lusl", std::move(text));
    return LowerSnapshot(snapshot, "main.lusl", options);
}

bool Contains(const std::string& text, std::string_view part)
{
    return text.find(part) != std::string::npos;
}

bool HasCode(const Lowered& lowered, language::DiagnosticCode code)
{
    for (const language::Diagnostic& diagnostic : lowered.Result.Diagnostics)
    {
        if (diagnostic.Code == code)
        {
            return true;
        }
    }
    return false;
}

language::LoweringOptions WithBoundsChecks()
{
    language::LoweringOptions options;
    options.Emit.ShouldCheckBounds = true;
    return options;
}

constexpr std::string_view EDGES_DATA_NAME = "EdgesData";
constexpr std::string_view ABSENT_NAME = "Absent";

/// Lowering options that name `name` as a byte-address record.
language::LoweringOptions WithByteAddressRecord(std::string_view name = EDGES_DATA_NAME, bool shouldCheckBounds = false)
{
    static const foundation::StaticArray<foundation::BorrowedView<const char>, 2> NAMES = {{
        {EDGES_DATA_NAME.data(), EDGES_DATA_NAME.size()},
        {ABSENT_NAME.data(), ABSENT_NAME.size()},
    }};
    language::LoweringOptions options;
    options.Emit.ShouldCheckBounds = shouldCheckBounds;
    options.Emit.ByteAddressRecords = foundation::BorrowedView<const foundation::BorrowedView<const char>>(
        NAMES.GetData() + (name == EDGES_DATA_NAME ? 0 : 1),
        1);
    return options;
}

/// Records as a render-graph header declares them: `extern slang` structs and a struct of buffers.
constexpr std::string_view RECORD_DECLARATIONS = R"(static const uint32 EDGE_COUNT = 256;
static const uint32 WEIGHT_COUNT = 64;
static const uint32 ROW_COUNT = 4;
static const uint32 COLUMN_COUNT = 8;
extern slang
{
    struct Edge
    {
        float32x4 Begin;
        float32x4 End;
    };
    struct EdgesData
    {
        Edge Edges[EDGE_COUNT];
        float32 Weights[WEIGHT_COUNT];
        float32 Grid[ROW_COUNT][COLUMN_COUNT];
        float32x4x4 Transform;
        uint32 Count;
        int32 Balance;
    };
    struct Marker
    {
        float32x4 Color;
    };
    struct Resources
    {
        RWStructuredBuffer<EdgesData> Hits;
        StructuredBuffer<EdgesData> Source;
        RWStructuredBuffer<Marker> Markers;
    };
    RWStructuredBuffer<EdgesData> shared;
};
)";

/// RECORD_DECLARATIONS followed by `body`.
std::string WithRecords(std::string_view body)
{
    std::string text(RECORD_DECLARATIONS);
    text += body;
    return text;
}

/// The address of record `index` of an EdgesData buffer, as the generated Slang spells it.
std::string RecordAddress(std::string_view index)
{
    std::string text = "min(uint(";
    text += index;
    text += "), EdgesData._luslRecordLimit) * EdgesData._luslStride";
    return text;
}
} // namespace

TEST_CASE("LUSL lowering spells types, constants and literals", "[shader-language][emitter]")
{
    const Lowered lowered = Lower(R"(static const uint32 COUNT = 4;
static const int32 LOWEST = -2147483647 - 1;
static const int64 BIG = 9000000000;
static const float32 HALF = 0.5;
static const float64 PRECISE = 0.1;
static const float16 SMALL = 2;
static const uint32 MASK = COUNT * 2 + 1;
float3 Make(in float32 x, in uint32x2 pair, in float32x4x4 transform)
{
    int16 small = int16(pair.x);
    return float32x3(x, 1, float32(small)) * (transform * float32x4(x)).xyz;
}
)");
    INFO(lowered.Diagnostics);
    REQUIRE(lowered.Outcome == language::Status::Ready);
    CHECK(Contains(lowered.Text, "static const uint COUNT = 4u;"));
    CHECK(Contains(lowered.Text, "static const int LOWEST = (-2147483647 - 1);"));
    CHECK(Contains(lowered.Text, "static const int64_t BIG = 9000000000ll;"));
    CHECK(Contains(lowered.Text, "static const float HALF = 0.5f;"));
    CHECK(Contains(lowered.Text, "static const double PRECISE = 0.1l;"));
    CHECK(Contains(lowered.Text, "static const half SMALL = 2.0h;"));
    // Constant expressions are emitted as their exact folded value.
    CHECK(Contains(lowered.Text, "static const uint MASK = 9u;"));
    CHECK(Contains(lowered.Text, "float3 Make(float x, uint2 pair, float4x4 transform)"));
    CHECK(Contains(lowered.Text, "int16_t small = int16_t(pair.x);"));
    // Matrix-vector products become mul; component-wise vector products stay `*`.
    CHECK(Contains(lowered.Text, "return float3(x, 1.0f, float(small)) * mul(transform, float4(x)).xyz;"));
}

TEST_CASE("LUSL lowering writes explicit zero values", "[shader-language][emitter]")
{
    const Lowered lowered = Lower(R"(static const uint32 COUNT = 3;
enum class Kind : uint32
{
    None,
    Some,
};
struct Inner
{
    float32x2 Uv;
};
struct Hit
{
    Inner Part;
    float32 Weights[COUNT];
    float32x3x3 Basis;
    bool IsFront;
    Kind Choice;
};
float32 Read()
{
    Hit hit = 0;
    float32x3 v = 0;
    float32 w[COUNT] = 0;
    Kind kind = 0;
    hit = 0;
    return kind == Kind::None ? hit.Weights[0] + v.x + w[1] : 0.0;
}
)");
    INFO(lowered.Diagnostics);
    REQUIRE(lowered.Outcome == language::Status::Ready);
    CHECK(Contains(lowered.Text, "Inner _luslZero"));
    CHECK(Contains(lowered.Text, "    value.Uv = float2(0.0f);\n"));
    CHECK(Contains(lowered.Text, "    value.Basis = float3x3(0.0f);\n"));
    CHECK(Contains(lowered.Text, "    value.IsFront = false;\n"));
    // Slang converts an integer to an enum only explicitly.
    CHECK(Contains(lowered.Text, "    value.Choice = Kind(0u);\n"));
    CHECK(Contains(lowered.Text, "Kind kind = Kind(0u);"));
    CHECK(Contains(lowered.Text, "        value[i] = 0.0f;\n"));
    CHECK(Contains(lowered.Text, "float3 v = float3(0.0f);"));
    CHECK(Contains(lowered.Text, "float w[3] = _luslZero"));
    CHECK(Contains(lowered.Text, "typealias _luslArray"));
}

TEST_CASE("LUSL lowering evaluates a runtime const local at its declaration", "[shader-language][emitter]")
{
    const Lowered lowered = Lower(R"(struct LightSample
{
    float32x3 Radiance;
    float32 Pdf;
};
LightSample SampleIncidentLight(in float32x3 receiver)
{
    return { .Radiance = receiver, .Pdf = 1.0 };
}
float32 Gather(in float32x3 receiver, in uint32 count)
{
    float32 total = 0;
    for (uint32 i = 0; i < count; i++)
    {
        const LightSample sample = SampleIncidentLight(receiver * float32(i));
        total += sample.Radiance.x / sample.Pdf;
    }
    return total;
}
)");
    INFO(lowered.Diagnostics << lowered.Text);
    REQUIRE(lowered.Outcome == language::Status::Ready);
    // One local per pass through the loop body, initialized by a single call that later reads reuse.
    const std::string declaration = "LightSample sample = SampleIncidentLight(";
    const std::string::size_type at = lowered.Text.find(declaration);
    REQUIRE(at != std::string::npos);
    CHECK(lowered.Text.find(declaration, at + 1) == std::string::npos);
    CHECK(lowered.Text.find("SampleIncidentLight(", at + declaration.size()) == std::string::npos);
    CHECK(Contains(lowered.Text, "sample.Radiance.x / sample.Pdf"));
}

TEST_CASE("LUSL lowering builds designated initializers with defaults and zeros", "[shader-language][emitter]")
{
    const Lowered lowered = Lower(R"(struct Surface
{
    float32x3 Albedo = float32x3(0.5);
    float32 Roughness;
    uint32 Id = 7;
};
Surface Make(in float32 roughness)
{
    Surface first = { .Roughness = roughness };
    Surface second = { .Roughness = 1.0 };
    Surface third = { .Id = 2, .Roughness = 0.25 };
    first.Id = second.Id + third.Id;
    return first;
}
)");
    INFO(lowered.Diagnostics);
    REQUIRE(lowered.Outcome == language::Status::Ready);
    // One helper per distinct field list; omitted fields take their default, else zero.
    CHECK(Contains(lowered.Text,
                   "Surface _luslInit0(float _luslParameter0)\n{\n    Surface value;\n"
                   "    value.Albedo = float3(0.5f);\n    value.Roughness = _luslParameter0;\n"
                   "    value.Id = 7u;\n"));
    CHECK(Contains(lowered.Text, "Surface first = _luslInit0(roughness);"));
    CHECK(Contains(lowered.Text, "Surface second = _luslInit0(1.0f);"));
    // Written order is parameter order, so values are evaluated as written.
    CHECK(Contains(lowered.Text, "Surface _luslInit1(uint _luslParameter0, float _luslParameter1)"));
    CHECK(Contains(lowered.Text, "Surface third = _luslInit1(2u, 0.25f);"));
}

TEST_CASE("LUSL lowering binds named arguments and defaults positionally", "[shader-language][emitter]")
{
    const Lowered lowered = Lower(R"(float32 Scale(in float32 value, in float32 factor = 2.0, in float32 bias = 0.0)
{
    return value * factor + bias;
}
float32 Sample()
{
    return 1.0;
}
struct Lobe
{
    float32 Weight;
    float32 Evaluate(in float32 cosine, in float32 scale = 1.0)
    {
        return Weight * cosine * scale;
    }
    float32 Twice()
    {
        return Evaluate(scale = Sample(), cosine = 0.5);
    }
};
float32 Use(in float32 x)
{
    float32 a = Scale(x, bias = 1.0);
    float32 b = Scale(factor = 3.0, value = x);
    float32 c = Scale(factor = 3.0, value = Sample());
    Lobe lobe = { .Weight = x };
    return a + b + c + lobe.Evaluate(scale = Sample(), cosine = x) + lobe.Twice();
}
)");
    INFO(lowered.Diagnostics);
    REQUIRE(lowered.Outcome == language::Status::Ready);
    CHECK(Contains(lowered.Text, "float Scale(float value, float factor, float bias)"));
    CHECK(Contains(lowered.Text, "float a = Scale(x, 2.0f, 1.0f);"));
    // Reordered arguments without calls cannot observe the order: they are reordered directly.
    CHECK(Contains(lowered.Text, "float b = Scale(x, 3.0f, 0.0f);"));
    // With a call, an adapter takes them in written order.
    CHECK(Contains(lowered.Text, "float c = _luslCall"));
    CHECK(Contains(lowered.Text, "(3.0f, Sample());"));
    CHECK(Contains(lowered.Text, "return Scale(_luslParameter1, _luslParameter0, 0.0f);"));
    // Method adapters live in an extension of their struct and serve implicit `this` calls too.
    CHECK(Contains(lowered.Text, "extension Lobe\n{\n"));
    CHECK(Contains(lowered.Text, "return this.Evaluate(_luslParameter1, _luslParameter0);"));
    CHECK(Contains(lowered.Text, "lobe._luslCall"));
    CHECK(Contains(lowered.Text, "return this._luslCall"));
}

TEST_CASE("LUSL lowering wraps signed arithmetic and masks shifts", "[shader-language][emitter]")
{
    const Lowered lowered = Lower(R"(int32 Wrap(in int32 a, in int32 b, in uint32 u, in uint32 count)
{
    int32 c = a * b - a;
    c += b;
    c++;
    int32x2 v = int32x2(a, b) * 3;
    uint32 plain = u * 2 + u;
    plain <<= count;
    uint32 fixed = u << 3;
    return -c + v.x + int32(plain >> count) + int32(fixed);
}
)");
    INFO(lowered.Diagnostics);
    REQUIRE(lowered.Outcome == language::Status::Ready);
    CHECK(Contains(lowered.Text,
                   "    __target_switch\n    {\n    case metal:\n"
                   "        return asint(asuint(a) * asuint(b));\n    default:\n"
                   "        return a * b;\n"));
    CHECK(Contains(lowered.Text, "target = asint(asuint(target) + asuint(value));"));
    CHECK(Contains(lowered.Text, "target = asint(asuint(target) + 1u);"));
    CHECK(Contains(lowered.Text, "int2 _luslWrap"));
    CHECK(Contains(lowered.Text, "return asint(0u - asuint(a));"));
    // Unsigned arithmetic already wraps on every target.
    CHECK(Contains(lowered.Text, "uint plain = (u * 2u) + u;"));
    CHECK(Contains(lowered.Text, "plain <<= (count & 31u);"));
    CHECK(Contains(lowered.Text, "uint fixed = u << 3u;"));
    CHECK(Contains(lowered.Text, "int(plain >> (count & 31u))"));
}

TEST_CASE("LUSL lowering checks runtime indices only in development builds", "[shader-language][emitter]")
{
    const std::string source = R"(static const uint32 COUNT = 4;
float32 Read(in uint32 index, in int32 signedIndex)
{
    float32 w[COUNT] = 0;
    float32x3 v = 0;
    w[index] = 1.0;
    return w[2] + w[signedIndex] + v[index];
}
)";
    const Lowered release = Lower(source);
    INFO(release.Diagnostics);
    REQUIRE(release.Outcome == language::Status::Ready);
    CHECK(Contains(release.Text, "_luslCheckIndex") == false);
    CHECK(Contains(release.Text, language::FAILURE_CODE_VARIABLE) == false);
    CHECK(release.Result.BoundsChecks.IsEmpty() == true);

    const Lowered development = Lower(source, WithBoundsChecks());
    REQUIRE(development.Outcome == language::Status::Ready);
    CHECK(Contains(development.Text, "static uint _luslFailureCode = 0u;"));
    CHECK(Contains(development.Text, "w[_luslCheckIndex1(uint(index), 4u, 1u)] = 1.0f;"));
    // Constant indices are checked by the checker instead.
    CHECK(Contains(development.Text, "w[2u]"));
    CHECK(Contains(development.Text, "w[_luslCheckIndex1(uint(signedIndex), 4u, 2u)]"));
    CHECK(Contains(development.Text, "v[_luslCheckIndex1(uint(index), 3u, 3u)]"));
    REQUIRE(development.Result.BoundsChecks.GetSize() == 3);
    CHECK(development.Result.BoundsChecks[0].FailureCode == 1);
    CHECK(development.Result.BoundsChecks[0].Location.Line == 6);
    CHECK(development.Result.BoundsChecks[0].Location.Column == 7);
    CHECK(development.Result.BoundsChecks[2].Location.Line == 7);
}

TEST_CASE("LUSL lowering clears groupshared memory in the entry points that reach it", "[shader-language][emitter]")
{
    const Lowered lowered = Lower(R"(static const uint32 ROWS = 2;
static const uint32 COLUMNS = 4;
groupshared float32 tile[ROWS][COLUMNS] = 0;
groupshared uint32 counter = 0;
groupshared float32 scratch[COLUMNS] = void;
void Store(in uint32 x, in uint32 y)
{
    tile[y][x] = 1.0;
}
[stage(compute), threads(COLUMNS, ROWS, 1)]
void Fill(in uint32x3 groupThread : GroupThreadId)
{
    Store(groupThread.x, groupThread.y);
    scratch[groupThread.x] = 0.0;
}
[stage(compute), threads(COLUMNS, 1, 1)]
void Count(in uint32 groupIndex : GroupIndex)
{
    counter = groupIndex;
}
)");
    INFO(lowered.Diagnostics);
    REQUIRE(lowered.Outcome == language::Status::Ready);
    CHECK(Contains(lowered.Text, "groupshared float tile[2][4];"));
    CHECK(Contains(lowered.Text,
                   "void Fill(uint3 groupThread : SV_GroupThreadID, uint _luslGroupIndex : SV_GroupIndex)\n{\n"
                   "    for (uint _luslClear = _luslGroupIndex; _luslClear < 8u; _luslClear += 8u)\n"
                   "    {\n        tile[(_luslClear / 4u) % 2u][(_luslClear / 1u) % 4u] = 0.0f;\n    }\n"
                   "    GroupMemoryBarrierWithGroupSync();\n"));
    // An existing GroupIndex parameter is reused; `= void` storage is not cleared.
    CHECK(Contains(lowered.Text, "void Count(uint groupIndex : SV_GroupIndex)\n{\n    if (groupIndex == 0u)\n"));
    CHECK(Contains(lowered.Text, "scratch[(_luslClear") == false);
    CHECK(Contains(lowered.Text, "counter = 0u;"));
    CHECK(Contains(lowered.Text, "[numthreads(4, 2, 1)]"));
}

TEST_CASE("LUSL lowering copies fallthrough cases", "[shader-language][emitter]")
{
    const Lowered lowered = Lower(R"(enum class Mode : uint32
{
    Off,
    On = 3,
};
float32 Pick(in Mode mode)
{
    float32 total = 0;
    switch (mode)
    {
        case Mode::Off:
            total = 1;
            [[fallthrough]];
        case Mode::On:
            total += 2;
            break;
        default:
            break;
    }
    return total;
}
)");
    INFO(lowered.Diagnostics);
    REQUIRE(lowered.Outcome == language::Status::Ready);
    CHECK(Contains(lowered.Text, "enum class Mode : uint\n{\n    Off = 0u,\n    On = 3u,\n};"));
    CHECK(Contains(lowered.Text, "    case Mode::Off:\n        {\n"));
    CHECK(Contains(lowered.Text,
                   "            total = 1.0f;\n        }\n        {\n            total += 2.0f;\n"
                   "            break;\n        }\n"));
    CHECK(Contains(lowered.Text, "[[fallthrough]]") == false);
}

TEST_CASE("LUSL lowering includes extern slang files relative to the generated module", "[shader-language][emitter]")
{
    Snapshot snapshot;
    snapshot.AddFile(
        "shaders/main.lusl",
        "#include \"../include/foundation_math.luslh\"\n#include \"local.luslh\"\nfloat32 Use(in float32x3 c)\n{\n"
        "    return ComputeLuminance(c) + Twice(1.0);\n}\n");
    snapshot.AddFile(
        "include/foundation_math.luslh",
        "#pragma once\nextern slang \"math.slang\"\n{\n    float32 ComputeLuminance(in float32x3 linearRgb);\n};\n"
        "extern slang \"math.slang\"\n{\n    float32 Twice(in float32 x);\n};\n");
    snapshot.AddFile("include/math.slang", "float ComputeLuminance(float3 c) { return c.x; }\n");
    snapshot.AddFile("shaders/local.luslh", "extern slang \"helpers/local.slang\"\n{\n    struct Opaque;\n};\n");
    snapshot.AddFile("helpers/local.slang", "struct Opaque { float x; };\n");
    const Lowered lowered = LowerSnapshot(snapshot, "shaders/main.lusl");
    INFO(lowered.Diagnostics);
    REQUIRE(lowered.Outcome == language::Status::Ready);
    // Beside the declaring file first, then from the snapshot root; each file once.
    CHECK(Contains(lowered.Text, "#include \"../include/math.slang\"\n#include \"../helpers/local.slang\"\n"));
    CHECK(Contains(lowered.Text, "float ComputeLuminance") == false);

    Snapshot missing;
    missing.AddFile("main.lusl", "extern slang \"absent.slang\"\n{\n    float32 Gone(in float32 x);\n};\n");
    const Lowered failed = LowerSnapshot(missing);
    CHECK(failed.Outcome == language::Status::Failed);
    CHECK(HasCode(failed, language::DiagnosticCode::ExternSlangNotFound) == true);
    CHECK(failed.Text.empty() == true);
}

TEST_CASE("LUSL lowering defines the configuration values for its extern slang files", "[shader-language][emitter]")
{
    Snapshot snapshot;
    snapshot.AddFile("main.lusl",
                     "extern slang \"bindings.slang\"\n{\n    float32 Read();\n};\n#if MODE == 1\nfloat32 Use()\n{\n"
                     "    return Read();\n}\n#endif\n");
    snapshot.AddFile("bindings.slang", "#if MODE == 1\nfloat Read() { return 1.0; }\n#endif\n");
    snapshot.AddConfiguration("MODE", "1");
    snapshot.AddConfiguration("EMPTY", "");
    const Lowered lowered = LowerSnapshot(snapshot);
    INFO(lowered.Diagnostics);
    REQUIRE(lowered.Outcome == language::Status::Ready);
    // Before the include, and only where the including Slang code has not defined the macro.
    CHECK(Contains(lowered.Text,
                   "#ifndef MODE\n#define MODE 1\n#endif\n#ifndef EMPTY\n#define EMPTY \n#endif\n"
                   "#include \"bindings.slang\"\n"));

    // A module that includes no Slang file writes no macros.
    Snapshot plain;
    plain.AddFile("main.lusl", "#if MODE == 1\nfloat32 Use()\n{\n    return 1.0;\n}\n#endif\n");
    plain.AddConfiguration("MODE", "1");
    const Lowered alone = LowerSnapshot(plain);
    REQUIRE(alone.Outcome == language::Status::Ready);
    CHECK(Contains(alone.Text, "#define MODE") == false);
}

TEST_CASE("LUSL lowering maps generated lines back to LUSL", "[shader-language][emitter]")
{
    const Lowered lowered = Lower(R"(#define DECLARE(name) float32 name = x * 2.0;

float32 Use(in float32 x)
{
    DECLARE(y)

    return y;
}
)");
    INFO(lowered.Diagnostics);
    REQUIRE(lowered.Outcome == language::Status::Ready);
    CHECK(Contains(lowered.Text,
                   "#line 3 \"main.lusl\"\nfloat Use(float x)\n{\n    float y = x * 2.0f;\n"
                   "#line 7 \"main.lusl\"\n    return y;\n"));
    const foundation::Array<language::SourceMapEntry>& map = lowered.Result.SourceMap;
    REQUIRE(map.GetSize() == 3);
    CHECK(map[0].Location.Line == 3);
    // A statement from a macro maps to the macro's use.
    CHECK(map[1].Location.Line == 5);
    CHECK(map[1].Location.Column == 5);
    CHECK(map[2].Location.Line == 7);
    CHECK(map[2].GeneratedLine == map[1].GeneratedLine + 2);
}

TEST_CASE("LUSL lowering is deterministic", "[shader-language][emitter]")
{
    const std::string source = R"(static const uint32 COUNT = 2;
struct Hit
{
    float32x3 NormalWorld = float32x3(0.0, 0.0, 1.0);
    int32 Count;
};
int32 Use(in int32 a, in uint32 index)
{
    Hit hit = { .Count = a * 2 };
    float32 w[COUNT] = 0;
    return hit.Count + int32(w[index]);
}
)";
    const Lowered first = Lower(source, WithBoundsChecks());
    const Lowered second = Lower(source, WithBoundsChecks());
    INFO(first.Diagnostics);
    REQUIRE(first.Outcome == language::Status::Ready);
    CHECK(first.Text == second.Text);
}

TEST_CASE("LUSL checker reserves names the generated Slang cannot use", "[shader-language][emitter]")
{
    const Lowered keyword = Lower("void Use()\n{\n    int32 let = 0;\n}\n", language::LoweringOptions{});
    CHECK(keyword.Outcome == language::Status::Failed);
    CHECK(HasCode(keyword, language::DiagnosticCode::ReservedName) == true);
    const Lowered prefix = Lower("static const uint32 _luslCount = 1;\n");
    CHECK(HasCode(prefix, language::DiagnosticCode::ReservedName) == true);
    // extern slang declarations mirror Slang names, so they may use any valid Slang name.
    Snapshot snapshot;
    snapshot.AddFile("main.lusl", "extern slang \"lib.slang\"\n{\n    float32 __Exported(in float32 value);\n};\n");
    snapshot.AddFile("lib.slang", "float __Exported(float value) { return value; }\n");
    CHECK(HasCode(LowerSnapshot(snapshot), language::DiagnosticCode::ReservedName) == false);
}

TEST_CASE("LUSL checker keeps struct members contiguous across method parameters", "[shader-language][emitter]")
{
    // Regression: method parameters were appended among the struct's members, hiding later methods.
    const Lowered lowered = Lower(R"(struct Lobe
{
    float32 Weight;
    float32 Evaluate(in float32 cosine, in float32 scale)
    {
        return Weight * cosine * scale + Bias();
    }
    float32 Bias()
    {
        return 0.5;
    }
};
float32 Use(in Lobe lobe)
{
    return lobe.Bias() + lobe.Evaluate(1.0, 2.0);
}
)");
    INFO(lowered.Diagnostics);
    CHECK(lowered.Outcome == language::Status::Ready);
}

TEST_CASE("LUSL checker rejects overloads that differ only in directions", "[shader-language][emitter]")
{
    const Lowered lowered = Lower(R"(void Pick(in float32 a, out float32 outB)
{
    outB = a;
}
void Pick(out float32 outA, in float32 b)
{
    outA = b;
}
)");
    CHECK(lowered.Outcome == language::Status::Failed);
    CHECK(HasCode(lowered, language::DiagnosticCode::Redeclaration) == true);
}

TEST_CASE("LUSL EmitSlang rejects inputs that did not check", "[shader-language][emitter]")
{
    Snapshot snapshot;
    snapshot.AddFile("main.lusl", "void Use()\n{\n}\n");
    REQUIRE(snapshot.Run() == language::Status::Ready);
    language::SyntaxTree tree;
    REQUIRE(language::Parse(snapshot.GetRequest(), snapshot.GetResult(), tree) == language::Status::Ready);
    const language::SemanticModel unchecked;
    language::EmitResult result;
    CHECK(language::EmitSlang(snapshot.GetRequest(),
                              snapshot.GetResult(),
                              tree,
                              unchecked,
                              language::EmitOptions{},
                              result) == language::Status::InvalidRequest);
    CHECK(result.Text.IsEmpty() == true);
}

TEST_CASE("LUSL include directories serve #include and extern slang", "[shader-language][emitter]")
{
    Snapshot snapshot;
    snapshot.AddFile("main_shaders/miss.lusl",
                     "#include \"ray.luslh\"\nfloat32x3 ShadeMiss(in Ray ray)\n{\n    return ray.DirectionWorld;\n}\n");
    snapshot.AddFile(
        "_sdk/ray.luslh",
        "#pragma once\nextern slang \"ray.slang\"\n{\n    struct Ray\n    {\n        float32x3 DirectionWorld;\n"
        "    };\n};\n");
    snapshot.AddFile("_sdk/ray.slang", "struct Ray { float3 DirectionWorld; };\n");
    (void)snapshot.Run("main_shaders/miss.lusl");
    language::PreprocessRequest request = snapshot.GetRequest();
    const std::string_view directory = "_sdk";
    const foundation::StaticArray<foundation::BorrowedView<const char>, 1> directories = {{
        {directory.data(), directory.size()},
    }};
    language::LoweringResult result;
    // Without the directory the header is not found.
    CHECK(language::LowerToSlang(request, language::LoweringOptions{}, result) == language::Status::Failed);
    request.IncludeDirectories =
        foundation::BorrowedView<const foundation::BorrowedView<const char>>(directories.GetData(), 1);
    REQUIRE(language::LowerToSlang(request, language::LoweringOptions{}, result) == language::Status::Ready);
    const std::string text(result.Text.GetData(), result.Text.GetSize());
    // The extern file is found beside its header, and included relative to the generated module.
    CHECK(Contains(text, "#include \"../_sdk/ray.slang\"\n"));

    const std::string_view invalid = "../outside";
    const foundation::StaticArray<foundation::BorrowedView<const char>, 1> invalidDirectories = {{
        {invalid.data(), invalid.size()},
    }};
    request.IncludeDirectories =
        foundation::BorrowedView<const foundation::BorrowedView<const char>>(invalidDirectories.GetData(), 1);
    CHECK(language::LowerToSlang(request, language::LoweringOptions{}, result) == language::Status::InvalidRequest);
}

TEST_CASE("LUSL lowering spells byte-address record paths", "[shader-language][emitter][byte-address-records]")
{
    const Lowered lowered = Lower(WithRecords(R"(void Accumulate(inout float32 inoutWeight, in float32 amount)
{
    inoutWeight += amount;
}
void Write(in Resources resources, in uint32 record, in uint32 edge)
{
    resources.Hits[0].Edges[0].Begin = float32x4(0.0, 1.0, 0.0, 0.0);
    resources.Hits[0].Weights[42] = 1.0;
    EdgesData edges = resources.Source[0];
    resources.Hits[record].Edges[edge].End = edges.Edges[edge].Begin;
    resources.Hits[record].Grid[edge][record] *= 2.0;
    Accumulate(inout resources.Hits[record].Weights[edge], 0.5);
    resources.Hits[record].Edges[edge].Begin.xy = float32x2(1.0, 2.0);
    resources.Hits[record].Edges[edge].End[record] = resources.Source[record].Edges[edge].End.w;
    resources.Hits[record].Count++;
    resources.Hits[record].Balance -= 3;
    resources.Hits[record + 1] = edges;
    float32x4 row = resources.Source[record].Transform[1];
    resources.Markers[record].Color = row;
}
)"),
                                  WithByteAddressRecord());
    INFO(lowered.Diagnostics);
    INFO(lowered.Text);
    REQUIRE(lowered.Outcome == language::Status::Ready);
    // A writer's field store: one reference whose address adds each step's offset.
    CHECK(Contains(lowered.Text,
                   "    _luslRecordReference<float4>(resources.Hits, " + RecordAddress("0u") +
                       " + EdgesData._luslOffset_Edges + uint(0u) * Edge._luslStride + Edge._luslOffset_Begin).Value"
                       " = float4(0.0f, 1.0f, 0.0f, 0.0f);\n"));
    CHECK(Contains(lowered.Text,
                   "    _luslRecordReference<float>(resources.Hits, " + RecordAddress("0u") +
                       " + EdgesData._luslOffset_Weights + uint(42u) * float._luslStride).Value = 1.0f;\n"));
    // A reader's whole-record load from a read-only buffer.
    CHECK(Contains(lowered.Text,
                   "    EdgesData edges = _luslReadOnlyRecordReference<EdgesData>(resources.Source, " +
                       RecordAddress("0u") + ").Value;\n"));
    // Runtime indices; the local copy keeps ordinary member access.
    CHECK(Contains(lowered.Text,
                   "    _luslRecordReference<float4>(resources.Hits, " + RecordAddress("record") +
                       " + EdgesData._luslOffset_Edges + uint(edge) * Edge._luslStride + Edge._luslOffset_End).Value"
                       " = edges.Edges[edge].Begin;\n"));
    // A two-dimensional array: the row's stride is that of its element array.
    CHECK(Contains(lowered.Text,
                   "    _luslRecordReference<float>(resources.Hits, " + RecordAddress("record") +
                       " + EdgesData._luslOffset_Grid + uint(edge) * Array<float, 8>._luslStride"
                       " + uint(record) * float._luslStride).Value *= 2.0f;\n"));
    // An inout argument binds the same spelling.
    CHECK(Contains(lowered.Text,
                   "    Accumulate(_luslRecordReference<float>(resources.Hits, " + RecordAddress("record") +
                       " + EdgesData._luslOffset_Weights + uint(edge) * float._luslStride).Value, 0.5f);\n"));
    // A swizzle applies to the vector's value; a component index is a step of its own.
    CHECK(Contains(lowered.Text,
                   "    _luslRecordReference<float4>(resources.Hits, " + RecordAddress("record") +
                       " + EdgesData._luslOffset_Edges + uint(edge) * Edge._luslStride + Edge._luslOffset_Begin).Value"
                       ".xy = float2(1.0f, 2.0f);\n"));
    CHECK(Contains(lowered.Text,
                   "    _luslRecordReference<float>(resources.Hits, " + RecordAddress("record") +
                       " + EdgesData._luslOffset_Edges + uint(edge) * Edge._luslStride + Edge._luslOffset_End"
                       " + uint(record) * float._luslStride).Value = _luslReadOnlyRecordReference<float4>("
                       "resources.Source, " +
                       RecordAddress("record") +
                       " + EdgesData._luslOffset_Edges + uint(edge) * Edge._luslStride + Edge._luslOffset_End).Value"
                       ".w;\n"));
    CHECK(Contains(lowered.Text,
                   "    _luslRecordReference<uint>(resources.Hits, " + RecordAddress("record") +
                       " + EdgesData._luslOffset_Count).Value++;\n"));
    // Signed updates wrap through their helper, which takes the reference as its inout target.
    CHECK(Contains(lowered.Text,
                   "(_luslRecordReference<int>(resources.Hits, " + RecordAddress("record") +
                       " + EdgesData._luslOffset_Balance).Value, 3);\n"));
    CHECK(Contains(lowered.Text,
                   "    _luslRecordReference<EdgesData>(resources.Hits, " + RecordAddress("record + 1u") +
                       ").Value = edges;\n"));
    // A matrix row is read from the matrix's value.
    CHECK(Contains(lowered.Text,
                   "    float4 row = _luslReadOnlyRecordReference<float4x4>(resources.Source, " +
                       RecordAddress("record") + " + EdgesData._luslOffset_Transform).Value[1u];\n"));
    // A struct the option does not name stays a native structured buffer in the same module.
    CHECK(Contains(lowered.Text, "    resources.Markers[record].Color = row;\n"));
    CHECK(Contains(lowered.Text, "resources.Hits[") == false);
    CHECK(Contains(lowered.Text, "resources.Source[") == false);
}

TEST_CASE("LUSL lowering keeps bounds checks on byte-address record steps",
          "[shader-language][emitter][byte-address-records]")
{
    const std::string source = WithRecords(
        R"(float32 Read(in Resources resources, in float32 weights[WEIGHT_COUNT], in uint32 record, in uint32 edge)
{
    return resources.Source[record].Edges[edge].End[record] + resources.Source[record].Grid[edge][record] +
           weights[edge];
}
)");
    const Lowered lowered = Lower(source, WithByteAddressRecord(EDGES_DATA_NAME, true));
    INFO(lowered.Diagnostics);
    INFO(lowered.Text);
    REQUIRE(lowered.Outcome == language::Status::Ready);
    // The array and component steps keep their clamped index and failure code; the record index is
    // only clamped to the last addressable record, as buffer indices are not bounds-checked.
    CHECK(Contains(lowered.Text,
                   "_luslReadOnlyRecordReference<float>(resources.Source, " + RecordAddress("record") +
                       " + EdgesData._luslOffset_Edges + uint(_luslCheckIndex0(uint(edge), 256u, 2u)) * "
                       "Edge._luslStride + Edge._luslOffset_End + uint(_luslCheckIndex0(uint(record), 4u, 1u)) * "
                       "float._luslStride).Value"));
    CHECK(Contains(lowered.Text,
                   "_luslReadOnlyRecordReference<float>(resources.Source, " + RecordAddress("record") +
                       " + EdgesData._luslOffset_Grid + uint(_luslCheckIndex0(uint(edge), 4u, 4u)) * "
                       "Array<float, 8>._luslStride + uint(_luslCheckIndex0(uint(record), 8u, 3u)) * "
                       "float._luslStride).Value"));
    CHECK(Contains(lowered.Text, "weights[_luslCheckIndex0(uint(edge), 64u, 5u)]"));
    CHECK(lowered.Result.BoundsChecks.GetSize() == 5);

    const Lowered unchecked = Lower(source, WithByteAddressRecord());
    REQUIRE(unchecked.Outcome == language::Status::Ready);
    CHECK(Contains(unchecked.Text,
                   "_luslReadOnlyRecordReference<float>(resources.Source, " + RecordAddress("record") +
                       " + EdgesData._luslOffset_Grid + uint(edge) * Array<float, 8>._luslStride"
                       " + uint(record) * float._luslStride).Value"));
    CHECK(Contains(unchecked.Text, "_luslCheckIndex") == false);
}

TEST_CASE("LUSL lowering spells byte-address buffer types and element counts",
          "[shader-language][emitter][byte-address-records]")
{
    const std::string source = R"(struct EdgesData
{
    float32x4 Begin;
    uint32 Count;
};
struct Marker
{
    float32x4 Color;
};
RWStructuredBuffer<EdgesData> hits;
StructuredBuffer<EdgesData> source;
StructuredBuffer<Marker> markers;
float32x4 ReadBegin(in StructuredBuffer<EdgesData> records, in uint32 record)
{
    return records[record].Begin;
}
void StoreCount(in RWStructuredBuffer<EdgesData> records)
{
    records[0].Count = records.GetDimensions();
}
[stage(compute), threads(1, 1, 1)]
void Main(in uint32x3 dispatchThread : DispatchThreadId)
{
    StoreCount(hits);
    hits[1].Begin = ReadBegin(source, dispatchThread.x) + markers[0].Color;
    hits[2].Count = source.GetDimensions() + markers.GetDimensions();
}
)";
    const Lowered lowered = Lower(source, WithByteAddressRecord());
    INFO(lowered.Diagnostics);
    INFO(lowered.Text);
    REQUIRE(lowered.Outcome == language::Status::Ready);
    // Bindings keep their slots and registers; only the declared type changes.
    CHECK(Contains(lowered.Text, "[[vk::binding(0, 0)]] RWByteAddressBuffer hits : register(u0);\n"));
    CHECK(Contains(lowered.Text, "[[vk::binding(1, 0)]] ByteAddressBuffer source : register(t1);\n"));
    CHECK(Contains(lowered.Text, "[[vk::binding(2, 0)]] StructuredBuffer<Marker> markers : register(t2);\n"));
    // Parameters and whole-buffer arguments.
    CHECK(Contains(lowered.Text, "float4 ReadBegin(ByteAddressBuffer records, uint record)\n"));
    CHECK(Contains(lowered.Text,
                   "    return _luslReadOnlyRecordReference<float4>(records, " + RecordAddress("record") +
                       " + EdgesData._luslOffset_Begin).Value;\n"));
    CHECK(Contains(lowered.Text, "void StoreCount(RWByteAddressBuffer records)\n"));
    CHECK(Contains(lowered.Text, "    StoreCount(hits);\n"));
    CHECK(Contains(lowered.Text, "ReadBegin(source, dispatchThread.x) + markers[0u].Color;\n"));
    // The element count of a lowered buffer is its byte count over the record stride.
    CHECK(Contains(lowered.Text,
                   "(RWByteAddressBuffer resource)\n{\n    uint bytes;\n    resource.GetDimensions(bytes);\n"
                   "    return bytes / EdgesData._luslStride;\n}\n"));
    CHECK(Contains(lowered.Text,
                   "(ByteAddressBuffer resource)\n{\n    uint bytes;\n    resource.GetDimensions(bytes);\n"
                   "    return bytes / EdgesData._luslStride;\n}\n"));
    CHECK(Contains(lowered.Text,
                   "(StructuredBuffer<Marker> resource)\n{\n    uint count;\n    uint stride;\n"
                   "    resource.GetDimensions(count, stride);\n    return count;\n}\n"));
    // The slot table still reports the kinds LUSL declares.
    REQUIRE(lowered.Result.Bindings.GetSize() == 3);
    CHECK(lowered.Result.Bindings[0].Kind == language::ResourceKind::RWStructuredBuffer);
    CHECK(lowered.Result.Bindings[1].Kind == language::ResourceKind::StructuredBuffer);

    // Without a matching name the module is the one lowered without the option.
    const Lowered plain = Lower(source);
    const Lowered unmatched = Lower(source, WithByteAddressRecord(ABSENT_NAME));
    REQUIRE(plain.Outcome == language::Status::Ready);
    REQUIRE(unmatched.Outcome == language::Status::Ready);
    CHECK(plain.Text == unmatched.Text);
    CHECK(plain.Text != lowered.Text);
    CHECK(Contains(plain.Text, "ByteAddressBuffer") == false);
    CHECK(Contains(plain.Text, "_luslRecord") == false);
    CHECK(Contains(plain.Text, "RWStructuredBuffer<EdgesData> hits : register(u0);\n"));
}

TEST_CASE("LUSL byte-address records keep the checker's read-only rule",
          "[shader-language][emitter][byte-address-records]")
{
    const Lowered lowered = Lower(WithRecords(R"(void Write(in Resources resources)
{
    resources.Source[0].Weights[1] = 1.0;
}
)"),
                                  WithByteAddressRecord());
    CHECK(lowered.Outcome == language::Status::Failed);
    CHECK(Contains(lowered.Diagnostics, "is read-only; declare it as RWStructuredBuffer"));
    CHECK(lowered.Text.empty() == true);
}

TEST_CASE("LUSL lowering rejects byte-address record accesses it cannot spell",
          "[shader-language][emitter][byte-address-records]")
{
    const std::string atomic = WithRecords(R"(void Bump(in uint32 record)
{
    InterlockedAdd(shared[record].Count, 1);
}
)");
    const Lowered rejected = Lower(atomic, WithByteAddressRecord());
    INFO(rejected.Diagnostics);
    CHECK(rejected.Outcome == language::Status::Failed);
    CHECK(HasCode(rejected, language::DiagnosticCode::ByteAddressRecordAccess) == true);
    CHECK(Contains(rejected.Diagnostics, "byte-address-record-access: 'InterlockedAdd' cannot update a record"));
    CHECK(rejected.Text.empty() == true);
    // The same source lowers to Slang's InterlockedAdd while the buffer stays structured.
    const Lowered native = Lower(atomic);
    INFO(native.Diagnostics);
    REQUIRE(native.Outcome == language::Status::Ready);
    CHECK(Contains(native.Text, "InterlockedAdd(shared[record].Count, 1u)"));

    // Slang cannot assign through a subscript of the reference's value, so a matrix row is not writable.
    for (const std::string_view statement : {"resources.Hits[0].Transform[1] = float32x4(0.0);",
                                             "resources.Hits[0].Transform[1][2] += 1.0;",
                                             "Fill(out resources.Hits[0].Transform[1]);"})
    {
        std::string body = "void Fill(out float32x4 outRow)\n{\n    outRow = float32x4(1.0);\n}\n"
                           "void Write(in Resources resources)\n{\n    ";
        body += statement;
        body += "\n}\n";
        const Lowered row = Lower(WithRecords(body), WithByteAddressRecord());
        INFO(statement);
        INFO(row.Diagnostics);
        CHECK(row.Outcome == language::Status::Failed);
        CHECK(HasCode(row, language::DiagnosticCode::ByteAddressRecordAccess) == true);
        CHECK(Lower(WithRecords(body)).Outcome == language::Status::Ready);
    }
    // The whole matrix is.
    const Lowered whole = Lower(WithRecords(R"(void Write(in Resources resources, in float32x4x4 transform)
{
    resources.Hits[0].Transform = transform;
}
)"),
                                WithByteAddressRecord());
    INFO(whole.Diagnostics);
    REQUIRE(whole.Outcome == language::Status::Ready);
    CHECK(Contains(whole.Text,
                   "_luslRecordReference<float4x4>(resources.Hits, " + RecordAddress("0u") +
                       " + EdgesData._luslOffset_Transform).Value = transform;\n"));
}

TEST_CASE("LUSL EmitSlang bounds the byte-address record names", "[shader-language][emitter][byte-address-records]")
{
    Snapshot snapshot;
    snapshot.AddFile("main.lusl", "void Use()\n{\n}\n");
    REQUIRE(snapshot.Run() == language::Status::Ready);
    language::SyntaxTree tree;
    REQUIRE(language::Parse(snapshot.GetRequest(), snapshot.GetResult(), tree) == language::Status::Ready);
    language::SemanticModel model;
    REQUIRE(language::Check(snapshot.GetRequest(), snapshot.GetResult(), tree, model) == language::Status::Ready);
    foundation::StaticArray<foundation::BorrowedView<const char>, language::MAX_BYTE_ADDRESS_RECORDS + 1> names{};
    for (foundation::BorrowedView<const char>& name : names)
    {
        name = foundation::BorrowedView<const char>(EDGES_DATA_NAME.data(), EDGES_DATA_NAME.size());
    }
    language::EmitOptions options;
    options.ByteAddressRecords =
        foundation::BorrowedView<const foundation::BorrowedView<const char>>(names.GetData(),
                                                                             language::MAX_BYTE_ADDRESS_RECORDS);
    language::EmitResult result;
    CHECK(language::EmitSlang(snapshot.GetRequest(), snapshot.GetResult(), tree, model, options, result) ==
          language::Status::Ready);
    options.ByteAddressRecords =
        foundation::BorrowedView<const foundation::BorrowedView<const char>>(names.GetData(), names.GetSize());
    CHECK(language::EmitSlang(snapshot.GetRequest(), snapshot.GetResult(), tree, model, options, result) ==
          language::Status::InvalidRequest);
    CHECK(result.Text.IsEmpty() == true);
}
