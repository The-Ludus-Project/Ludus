#include "math.slang"
#include "raster_bindings.slang"
#include "transparency_layout.h"

LUDUS_SHADER_BINDING(TRIAL_SCENE_SLOT) StructuredBuffer<float4> Scene LUDUS_SHADER_TEXTURE_REGISTER(TRIAL_SCENE_SLOT);
LUDUS_SHADER_BINDING(TRIAL_SCRATCH_SLOT)
RWStructuredBuffer<uint> Scratch LUDUS_SHADER_STORAGE_REGISTER(TRIAL_SCRATCH_SLOT);
LUDUS_SHADER_BINDING(TRIAL_IMAGE_SLOT) Texture2D<float4> LinearImage LUDUS_SHADER_TEXTURE_REGISTER(TRIAL_IMAGE_SLOT);
LUDUS_SHADER_BINDING(TRIAL_RAW_SLOT) RWStructuredBuffer<float4> Raw LUDUS_SHADER_STORAGE_REGISTER(TRIAL_RAW_SLOT);

enum Method : uint
{
    Object = TRIAL_OBJECT,
    Fixed = TRIAL_FIXED,
    Pool = TRIAL_POOL,
    Variable = TRIAL_VARIABLE,
    Tail = TRIAL_TAIL,
    Weighted = TRIAL_WEIGHTED,
    Moments = TRIAL_MOMENTS,
    Coverage = TRIAL_COVERAGE,
    Independent = TRIAL_INDEPENDENT,
    Shared = TRIAL_SHARED,
    Stratified = TRIAL_STRATIFIED,
    Layered = TRIAL_LAYERED,
};

static const uint VERTICES_PER_SHEET = TRIAL_VERTICES;
static const uint BLOCKER_RECTANGLE = 2;
static const uint BLOCKER_COLOR = 3;
static const uint WEIGHT_OR_DEPTH = 4;
static const float FAR_METRES = 16;
struct Varying
{
    float4 PositionClip : SV_Position;
    float Submission : TEXCOORD0;
};

[shader("vertex")] Varying VertexMain(uint vertexIndex : LUDUS_SHADER_VERTEX_ID) {
    Varying result;
    const uint corner = vertexIndex % VERTICES_PER_SHEET;
    result.PositionClip = float4(float2((corner << 1) & 2, corner & 2) * 2 - 1, 0, 1);
    result.Submission = float(vertexIndex / VERTICES_PER_SHEET);
    return result;
}

uint GetSheet(uint id)
{
    return TRIAL_HEADER_VECTORS + id * TRIAL_SHEET_VECTORS;
}
uint GetSubmitted(uint index)
{
    return uint(Scene[GetSheet(index) + 1].w);
}
uint GetPixel(float2 positionPixel)
{
    return uint(positionPixel.y) * uint(Scene[0].x) + uint(positionPixel.x);
}
bool IsInside(float2 positionPixel, float4 rectanglePixel)
{
    return all(positionPixel >= rectanglePixel.xy) && all(positionPixel < rectanglePixel.zw);
}
bool IsBlocked(float2 positionPixel)
{
    return IsInside(positionPixel, Scene[BLOCKER_RECTANGLE]);
}
float GetDepth(uint id, float2 positionPixel)
{
    const float4 plane = Scene[GetSheet(id) + 1];
    return plane.x + plane.y * positionPixel.x + plane.z * positionPixel.y;
}
bool IsVisible(uint id, float2 positionPixel)
{
    return IsInside(positionPixel, Scene[GetSheet(id)]) &&
           (IsBlocked(positionPixel) == false || GetDepth(id, positionPixel) < Scene[1].y);
}
bool IsEarlier(uint a, uint b, float2 positionPixel)
{
    const float first = GetDepth(a, positionPixel);
    const float second = GetDepth(b, positionPixel);
    return first < second || (first == second && a < b);
}
float4 GetColor(uint id)
{
    return Scene[GetSheet(id) + 2];
}
float3 GetBackground(float2 positionPixel)
{
    return IsBlocked(positionPixel) == true ? Scene[BLOCKER_COLOR].rgb : float3(0);
}

[shader("fragment")] float4 ObjectMain(in Varying input) : SV_Target0
{
    const float2 positionPixel = input.PositionClip.xy;
    const uint index = uint(round(input.Submission));
    if (index == 0)
    {
        return float4(GetBackground(positionPixel), 1);
    }
    const uint id = GetSubmitted(index - 1);
    return IsVisible(id, positionPixel) == true ? GetColor(id) : float4(0);
}

// Each fullscreen invocation owns one pixel. A separate ordered count pass publishes
// immutable counts to the tile. No spin locks, interlock or cross-lane memory polling.
[shader("fragment")] float4 CountMain(in Varying input) : SV_Target0
{
    const float2 positionPixel = input.PositionClip.xy;
    uint count = 0;
    for (uint i = 0; i < uint(Scene[0].z); ++i)
    {
        count += IsVisible(i, positionPixel) == true ? 1 : 0;
    }
    Scratch[GetPixel(positionPixel) * TRIAL_CONTROL_WORDS] = count;
    return float4(0);
}

// Thanks to Vasilakis et al., Variable k-buffer using Importance Maps, EG '17 short, §3,
// https://doi.org/10.2312/egsh.20171005. Use current depth complexity and a one-record
// floor for nonempty pixels, distributing spare slots uniformly in raster order.
uint2 AllocateRange(uint pixel, uint cap, Method method)
{
    const uint arena = uint(Scene[0].x * Scene[0].y) * TRIAL_CONTROL_WORDS;
    if (method != Method::Pool && method != Method::Variable)
    {
        return uint2(arena + pixel * cap, cap);
    }
    const uint tile = pixel - pixel % TRIAL_TILE_WIDTH;
    const uint budget = cap * TRIAL_TILE_WIDTH;
    uint start = 0;
    uint retained = 0;
    uint available = budget;
    const uint rounds = method == Method::Pool ? 1 : TRIAL_MAX_SHEETS;
    for (uint rank = 0; rank < rounds && available > 0; ++rank)
    {
        uint taken = 0;
        for (uint lane = tile; lane < tile + TRIAL_TILE_WIDTH; ++lane)
        {
            const uint count = Scratch[lane * TRIAL_CONTROL_WORDS];
            const uint request = method == Method::Pool ? count : (count > rank ? 1 : 0);
            const uint granted = min(request, available);
            available -= granted;
            taken += granted;
            start += lane < pixel ? granted : 0;
            retained += lane == pixel ? granted : 0;
        }
        if (taken == 0)
        {
            break;
        }
    }
    return uint2(arena + tile * cap + start, retained);
}

// Thanks to Bavoil et al., Multi-Fragment Effects on the GPU Using the k-Buffer,
// I3D '07, https://sci.utah.edu/~csilva/papers/i3d2007.pdf. Retain stable sheet
// IDs alone, replaying plane depth and premultiplied radiance from immutable inputs.
void InsertNearest(uint start, uint count, uint cap, uint id, float2 positionPixel)
{
    uint index = min(count, cap);
    while (index > 0)
    {
        const uint previous = Scratch[start + index - 1];
        if (IsEarlier(previous, id, positionPixel) == true)
        {
            break;
        }
        if (index < cap)
        {
            Scratch[start + index] = previous;
        }
        --index;
    }
    if (index < cap)
    {
        Scratch[start + index] = id;
    }
}

[shader("fragment")] float4 BuildMain(in Varying input) : SV_Target0
{
    const float2 positionPixel = input.PositionClip.xy;
    const uint pixel = GetPixel(positionPixel);
    const Method method = Method(uint(Scene[1].x));
    const uint cap = uint(Scene[0].w);
    const uint2 allocation = AllocateRange(pixel, cap, method);
    const uint start = allocation.x;
    const bool hasAggregate = method == Method::Weighted || method == Method::Tail || method == Method::Moments;
    const uint samples = method == Method::Layered ? uint(Scene[1].w) : 0;
    const uint limit = allocation.y - (hasAggregate == true ? TRIAL_AGGREGATE_WORDS : samples);
    uint count = 0;
    for (uint i = 0; i < uint(Scene[0].z); ++i)
    {
        const uint id = GetSubmitted(i);
        if (IsVisible(id, positionPixel) == true)
        {
            if (method == Method::Pool && count < limit)
            {
                Scratch[start + count] = id;
            }
            else if (method != Method::Pool && limit > 0)
            {
                InsertNearest(start, count, limit, id, positionPixel);
            }
            ++count;
        }
    }
    const uint retained = min(count, limit);
    const uint base = pixel * TRIAL_CONTROL_WORDS;
    if (method != Method::Pool && method != Method::Variable)
    {
        Scratch[base] = count;
    }
    Scratch[base + 1] = start;
    Scratch[base + 2] = retained;
    // Thanks to Wyman, Exploring and Expanding the Continuum of OIT Algorithms,
    // HPG '16 §§3–5, https://cwyman.org/papers/hpg16_oitContinuum.pdf.
    // One winner ID per stochastic sample displaces one exact ID. The sheet
    // count is an impossible ID and represents transmitted background.
    for (uint sampleIndex = 0; sampleIndex < samples; ++sampleIndex)
    {
        Scratch[start + limit + sampleIndex] = uint(Scene[0].z);
    }
    if (hasAggregate == true || samples > 0)
    {
        float4 sum = float4(0);
        float scalar = method == Method::Moments ? 0 : 1;
        for (uint i = 0; i < uint(Scene[0].z); ++i)
        {
            const uint id = GetSubmitted(i);
            if (IsVisible(id, positionPixel) == false)
            {
                continue;
            }
            if (retained > 0)
            {
                if (IsEarlier(Scratch[start + retained - 1], id, positionPixel) == false)
                {
                    continue;
                }
            }
            const float4 color = GetColor(id);
            if (samples > 0)
            {
                const uint4 bits = Philox4x32(uint4(pixel, 0, 0, 0), uint2(uint(Scene[1].z), id));
                for (uint sampleIndex = 0; sampleIndex < samples; ++sampleIndex)
                {
                    const uint slot = start + limit + sampleIndex;
                    const uint previous = Scratch[slot];
                    if (RandomFloat01(bits[sampleIndex]) < color.a)
                    {
                        if (previous < uint(Scene[0].z))
                        {
                            if (IsEarlier(previous, id, positionPixel) == true)
                            {
                                continue;
                            }
                        }
                        Scratch[slot] = id;
                    }
                }
                continue;
            }
            const float depth = GetDepth(id, positionPixel) / FAR_METRES;
            if (method == Method::Moments)
            {
                const float opticalDepth = -log(1 - color.a);
                const float z = 2 * depth - 1;
                sum += opticalDepth * float4(z, z * z, z * z * z, z * z * z * z);
                scalar += opticalDepth;
            }
            else
            {
                // McGuire and Bavoil, Weighted Blended Order-Independent Transparency,
                // JCGT 2(2), §§3.3–4, https://jcgt.org/published/0002/02/09/.
                // Freeze a linear depth weight, multiplying revealage independently.
                sum += color * (2 - depth);
                scalar *= 1 - color.a;
            }
        }
        if (samples > 0)
        {
            return float4(0);
        }
        const uint aggregate = start + limit;
        for (uint channel = 0; channel < WEIGHT_OR_DEPTH; ++channel)
        {
            Scratch[aggregate + channel] = asuint(sum[channel]);
        }
        Scratch[aggregate + WEIGHT_OR_DEPTH] = asuint(scalar);
    }
    return float4(0);
}

[shader("fragment")] float4 SortMain(in Varying input) : SV_Target0
{
    const float2 positionPixel = input.PositionClip.xy;
    const uint base = GetPixel(positionPixel) * TRIAL_CONTROL_WORDS;
    const uint start = Scratch[base + 1];
    const uint count = Scratch[base + 2];
    for (uint i = 1; i < count; ++i)
    {
        InsertNearest(start, i, count, Scratch[start + i], positionPixel);
    }
    return float4(0);
}

// Thanks to Münstermann et al., Moment-Based Order-Independent Transparency,
// I3D '18, §§3–5, https://momentsingraphics.de/I3D2018.html. Fit a three-node
// quadrature with a prescribed query node. Integrate only nodes before the query.
float EstimateFront(float4 moments, float z)
{
    static const float UNIFORM_SECOND = 1.0 / 3.0;
    static const float UNIFORM_FOURTH = 0.2;
    static const float REGULARIZATION = 0.0005;
    static const float SINGULAR = 1e-7;
    const float4 m = lerp(moments, float4(0, UNIFORM_SECOND, 0, UNIFORM_FOURTH), REGULARIZATION);
    const float4 d = m - z * float4(1, m.xyz);
    const float determinant = d.y * d.y - d.x * d.z;
    if (abs(determinant) < SINGULAR)
    {
        return m.x < z ? 1 : 0;
    }
    const float b = (d.x * d.w - d.y * d.z) / determinant;
    const float c = (d.z * d.z - d.y * d.w) / determinant;
    const float radius = sqrt(max(0, (0.5 * b) * (0.5 * b) - c));
    const float first = -0.5 * b - radius;
    const float second = -0.5 * b + radius;
    if (first >= z || radius < SINGULAR)
    {
        return 0;
    }
    const float left = (d.y - second * d.x) / ((first - z) * (first - second));
    const float right = second < z ? (d.y - first * d.x) / ((second - z) * (second - first)) : 0;
    return saturate(left + right);
}

[shader("fragment")] float4 ResolveMain(in Varying input) : SV_Target0
{
    const float2 positionPixel = input.PositionClip.xy;
    const uint base = GetPixel(positionPixel) * TRIAL_CONTROL_WORDS;
    const uint start = Scratch[base + 1];
    const uint count = Scratch[base + 2];
    const Method method = Method(uint(Scene[1].x));
    float3 result = GetBackground(positionPixel);
    if (method == Method::Tail || method == Method::Weighted || method == Method::Moments)
    {
        const uint aggregate = start + uint(Scene[0].w) - TRIAL_AGGREGATE_WORDS;
        float4 sum;
        for (uint channel = 0; channel < WEIGHT_OR_DEPTH; ++channel)
        {
            sum[channel] = asfloat(Scratch[aggregate + channel]);
        }
        const float scalar = asfloat(Scratch[aggregate + WEIGHT_OR_DEPTH]);
        if (method == Method::Moments && scalar > 0)
        {
            result *= exp(-scalar);
            for (uint i = 0; i < uint(Scene[0].z); ++i)
            {
                const uint id = GetSubmitted(i);
                if (IsVisible(id, positionPixel) == true)
                {
                    const float z = 2 * GetDepth(id, positionPixel) / FAR_METRES - 1;
                    result += GetColor(id).rgb * exp(-scalar * EstimateFront(sum / scalar, z));
                }
            }
        }
        else if (sum.a > 0)
        {
            result = result * scalar + (1 - scalar) * sum.rgb / sum.a;
        }
    }
    if (method == Method::Layered)
    {
        const uint samples = uint(Scene[1].w);
        const uint first = start + uint(Scene[0].w) - samples;
        float3 sum = float3(0);
        for (uint i = 0; i < samples; ++i)
        {
            const uint id = Scratch[first + i];
            if (id < uint(Scene[0].z))
            {
                const float4 color = GetColor(id);
                sum += color.rgb / color.a;
            }
            else
            {
                sum += result;
            }
        }
        result = sum / float(samples);
    }
    for (uint i = count; i > 0; --i)
    {
        const float4 color = GetColor(Scratch[start + i - 1]);
        result = color.rgb + (1 - color.a) * result;
    }
    return float4(result, 1);
}

[shader("fragment")] float4 DisplayMain(in Varying input) : SV_Target0
{
    const float3 linear = LinearImage.Load(int3(int2(input.PositionClip.xy), 0)).rgb;
    uint width;
    uint height;
    LinearImage.GetDimensions(width, height);
    Raw[uint(input.PositionClip.y) * width + uint(input.PositionClip.x)] = float4(linear, 1);
    return float4(linear / (1 + linear), 1);
}

struct CoverageResult
{
    float4 Color : SV_Target0;
    float Depth : SV_Depth;
};

// R10 chooses the mask for hardware alpha-to-coverage. Use a separate shader
// for controlled stochastic masks because this path must leave SV_Coverage unused.
[shader("fragment")] CoverageResult CoverageMain(in Varying input) {
    CoverageResult result;
    const float2 positionPixel = input.PositionClip.xy;
    const uint index = uint(round(input.Submission));
    if (index == 0)
    {
        result.Depth = IsBlocked(positionPixel) == true ? Scene[1].y / FAR_METRES : 1;
        result.Color = float4(GetBackground(positionPixel), 1);
        return result;
    }
    const uint id = GetSubmitted(index - 1);
    const float4 color = GetColor(id);
    result.Depth = GetDepth(id, positionPixel) / FAR_METRES;
    result.Color =
        IsInside(positionPixel, Scene[GetSheet(id)]) == true ? float4(color.rgb / color.a, color.a) : float4(0);
    return result;
}

struct MaskResult
{
    float4 Color : SV_Target0;
    float Depth : SV_Depth;
    uint Mask : SV_Coverage;
};

// Thanks to Enderton et al., Stochastic Transparency, I3D '10, coverage and noise,
// and Laine and Karras, Stratified Sampling for Stochastic Transparency, EGSR '11,
// §§3–4. Randomize the alpha stratum rotation per pixel and sheet.
[shader("fragment")] MaskResult MaskMain(in Varying input) {
    MaskResult result;
    const float2 positionPixel = input.PositionClip.xy;
    const uint index = uint(round(input.Submission));
    if (index == 0)
    {
        result.Depth = IsBlocked(positionPixel) == true ? Scene[1].y / FAR_METRES : 1;
        result.Color = float4(GetBackground(positionPixel), 1);
        result.Mask = (1u << TRIAL_SAMPLES) - 1;
        return result;
    }
    const uint id = GetSubmitted(index - 1);
    const float4 color = GetColor(id);
    result.Depth = GetDepth(id, positionPixel) / FAR_METRES;
    result.Color = float4(color.rgb / color.a, 1);
    result.Mask = 0;
    if (IsInside(positionPixel, Scene[GetSheet(id)]) == true)
    {
        const Method method = Method(uint(Scene[1].x));
        const uint layer = method == Method::Shared ? 0 : id;
        const uint2 key = uint2(uint(Scene[1].z), layer);
        const uint4 bits = Philox4x32(uint4(GetPixel(positionPixel), 0, 0, 0), key);
        for (uint i = 0; i < TRIAL_SAMPLES; ++i)
        {
            const float threshold = method == Method::Stratified
                                        ? frac(RandomFloat01(bits.x) + float(i) / TRIAL_SAMPLES)
                                        : RandomFloat01(bits[i]);
            if (threshold < color.a)
            {
                result.Mask |= 1u << i;
            }
        }
    }
    return result;
}
