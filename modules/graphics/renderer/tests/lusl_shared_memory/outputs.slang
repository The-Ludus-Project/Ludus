// Slang equivalent of outputs.lusl: the entry values are explicit assignments.
#include "raster_bindings.slang"

static const uint OUTCOME_COUNT = 3;
static const uint EARLY_FAILURE = 0;
static const uint SUCCESS = 1;
static const uint NO_TRIANGLE = 0xffffffff;
static const uint STALE = 77;
static const uint SLOT_COUNT = 4;
static const uint RESULT_WORDS = 8;

struct Ray
{
    float3 Origin;
    float Range;
};

LUDUS_SHADER_BINDING(0) RWStructuredBuffer<uint> results LUDUS_SHADER_STORAGE_REGISTER(0);

bool TrySelect(uint id, out Ray outRay, out float outDensity, out uint outTriangle, out uint outVisits)
{
    outRay.Origin = float3(0.0, 0.0, 0.0);
    outRay.Range = 0.0;
    outDensity = 0.25;
    outTriangle = NO_TRIANGLE;
    outVisits = outTriangle == NO_TRIANGLE && outRay.Range == 0.0 ? 1 : 0;
    if (id % OUTCOME_COUNT == EARLY_FAILURE)
    {
        return false;
    }
    outTriangle = id;
    outRay.Origin.y = float(id);
    if (id % OUTCOME_COUNT == SUCCESS)
    {
        outRay.Range = 2.0;
        outDensity = outDensity * float(id);
        return true;
    }
    return false;
}

[shader("compute")][numthreads(64, 1, 1)] void Main(uint3 id : SV_DispatchThreadID) {
    Ray ray;
    ray.Origin = float3(float(STALE), float(STALE), float(STALE));
    ray.Range = float(STALE);
    float density = float(STALE);
    uint triangles[SLOT_COUNT] = {0, 0, 0, 0};
    uint cursor = id.x + 1;
    uint triangle = 0;
    uint visits = STALE;
    bool isSelected = TrySelect(id.x, ray, density, triangle, visits);
    triangles[cursor % SLOT_COUNT] = triangle;
    uint base = id.x * RESULT_WORDS;
    results[base] = isSelected == true ? 1 : 0;
    results[base + 1] = asuint(ray.Origin.x);
    results[base + 2] = asuint(ray.Origin.y);
    results[base + 3] = asuint(ray.Range);
    results[base + 4] = asuint(density);
    results[base + 5] = triangles[(id.x + 1) % SLOT_COUNT];
    results[base + 6] = visits;
    results[base + 7] = cursor;
}
