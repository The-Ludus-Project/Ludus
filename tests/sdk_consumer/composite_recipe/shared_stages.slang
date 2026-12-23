// Independently compiled SDK compatibility caller of the same game helper.
#define GAME_LUSL 0
#include "game_product.luslh"
#include "raster_bindings.slang"

LUDUS_SHADER_BINDING(0) Texture2D<float4> image LUDUS_SHADER_TEXTURE_REGISTER(0);
LUDUS_SHADER_BINDING(1) SamplerState imageSampler : register(s1);
struct CompositeInput
{
    LUDUS_SHADER_LOCATION(0) float4 PositionUv : POSITION;
};
struct CompositeVarying
{
    float4 PositionClip : SV_Position;
    float2 Uv : TEXCOORD0;
    float VertexDelta : TEXCOORD1;
};
static const uint VERTEX_FACTOR = 3;
static const uint FRAGMENT_FACTOR = 7;
static const uint VERTEX_LOW = 0xfffffffd;
static const uint FRAGMENT_LOW = 0xfffffff9;
static const uint FRAGMENT_HIGH = 6;
static const float UNORM_SCALE = 255;

[shader("vertex")] CompositeVarying VertexMain(in CompositeInput input) {
    uint2 product = GetGameProduct(VERTEX_FACTOR);
    CompositeVarying output;
    output.PositionClip = float4(input.PositionUv.xy, 0, 1);
    output.Uv = input.PositionUv.zw;
    output.VertexDelta = product.x == VERTEX_LOW ? float(product.y) - 2 : -1;
    return output;
}[shader("fragment")] float4 FragmentMain(in CompositeVarying input)
    : SV_Target
{
    uint2 product = GetGameProduct(FRAGMENT_FACTOR);
    float fragmentDelta = product.x == FRAGMENT_LOW ? float(product.y) - FRAGMENT_HIGH : -1;
    return image.Sample(imageSampler, input.Uv) + float4(input.VertexDelta, fragmentDelta, 0, 0) / UNORM_SCALE;
}
