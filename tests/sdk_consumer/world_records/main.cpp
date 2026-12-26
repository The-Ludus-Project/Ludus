#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/runtime/render_script_staging/world_record.hpp>

#include "World.h"

#include <cstdio>

namespace
{
using namespace ludus::foundation;
using namespace ludus::runtime::render_script_staging;
using ludus::render_graph_packages::World::WORLD_RECORDS;

constexpr usize VECTOR_WIDTH = 3;
constexpr usize FIELDS = 3;
constexpr usize EDGE_STRIDE = 48;
constexpr usize SAMPLE_STRIDE = 16;
constexpr usize SAMPLE_LANES = 4;
constexpr usize EDGE_LANES = VECTOR_WIDTH * FIELDS;
constexpr usize ROWS = 2;
constexpr usize BYTE_COUNT = ROWS * EDGE_STRIDE + SAMPLE_STRIDE;
using Packed = StaticArray<uint8, BYTE_COUNT>;

bool PackSentinels(Packed& outBytes) noexcept
{
    constexpr StaticArray<WorldRecordInput, FIELDS> EDGES{{
        {"OriginWorld", HostType::Float32, VECTOR_WIDTH},
        {"DirectionWorld", HostType::Float32, VECTOR_WIDTH},
        {"CoveredDirectionWorld", HostType::Float32, VECTOR_WIDTH},
    }};
    constexpr StaticArray<WorldRecordInput, FIELDS> SAMPLES{{
        {"SampleUv", HostType::Float32, 2},
        {"Index", HostType::UInt32},
        {"Sign", HostType::Int32},
    }};
    StaticArray<HostValue, ROWS * EDGE_LANES> edges{};
    for (usize i = 0; i < edges.GetSize(); ++i)
    {
        edges[i] = {HostType::Float32, static_cast<float64>(i + 1)};
    }
    constexpr StaticArray<HostValue, SAMPLE_LANES> VALUES{{
        {HostType::Float32, 0.5},
        {HostType::Float32, -2},
        {HostType::UInt32, 0xfedcba98U},
        {HostType::Int32, -7},
    }};
    WorldRecordPlan plan;
    bool hasEdges = false;
    bool hasSamples = false;
    for (const WorldRecordLayout& layout : WORLD_RECORDS)
    {
        if (layout.Capacity != ROWS)
        {
            return false;
        }
        if (layout.Stride == EDGE_STRIDE)
        {
            if (plan.Compile(layout, EDGES).Code != Status::Ready ||
                plan.Pack(layout.Key, ROWS, edges, outBytes).Code != Status::Ready)
            {
                return false;
            }
            hasEdges = true;
        }
        else if (layout.Stride == SAMPLE_STRIDE)
        {
            if (plan.Compile(layout, SAMPLES).Code != Status::Ready ||
                plan.Pack(layout.Key, 1, VALUES, {outBytes.GetData() + ROWS * EDGE_STRIDE, SAMPLE_STRIDE}).Code !=
                    Status::Ready)
            {
                return false;
            }
            hasSamples = true;
        }
    }
    return hasEdges == true && hasSamples == true;
}
} // namespace

int main(int argumentCount, char**)
{
    Packed bytes{};
    bytes.Fill(0xff);
    if (PackSentinels(bytes) == false)
    {
        return 1;
    }
    constexpr StaticArray<uint32, BYTE_COUNT / WORD_BYTES> EXPECTED{{
        0x3f800000, 0x40000000, 0x40400000, 0,          0x40800000, 0x40a00000, 0x40c00000,
        0,          0x40e00000, 0x41000000, 0x41100000, 0,          0x41200000, 0x41300000,
        0x41400000, 0,          0x41500000, 0x41600000, 0x41700000, 0,          0x41800000,
        0x41880000, 0x41900000, 0,          0x3f000000, 0xc0000000, 0xfedcba98, 0xfffffff9,
    }};
    for (usize i = 0; i < EXPECTED.GetSize(); ++i)
    {
        uint32 word = 0;
        if (TryReadLittleEndian({bytes.GetData() + i * WORD_BYTES, WORD_BYTES}, word) == false || word != EXPECTED[i])
        {
            return 1;
        }
    }
    if (argumentCount == 1)
    {
        return 0;
    }
    return std::fwrite(bytes.GetData(), 1, BYTE_COUNT, stdout) == BYTE_COUNT ? 0 : 1;
}
