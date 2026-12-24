// Generated from material_program.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// Closure-program interpreter shared by the GPU preview, the GPU reference and the render-graph scene interface,
// paired with the CPU oracle in reference_bsdf.cpp (EvaluateMaterialProgram/SampleMaterialProgram); keep the
// arithmetic in the same order. The includer defines SceneValue(uint), which reads the packed scene words that
// PackGpuScene writes (LUDUS_GPU_PREVIEW_PROGRAM_HEADER_WORDS). Thanks to Pharr, Jakob and Humphreys, Physically
// Based Rendering, 4th ed., section 2.2.3, https://pbr-book.org/4ed/Monte_Carlo_Integration/Improving_Efficiency:
// the weighted mixture f = sum(w_i f_i) samples one lobe in proportion to its selection weight and returns the full
// mixture density sum(s_i p_i) / sum(s_i). See docs/architecture/renderer-systems.md#material-closure-programs.
#include "math.slang"
#include "complex.slang"
#include "double_float.slang"
#include "material_program.h"
#include "material_scattering.slang"
#include "renderer_gpu_preview_layout.h"
#line 2 "material_program.lusl"
static const uint PROGRAM_REGISTER_CAPACITY = 8u;
#line 63 "material_program.lusl"
static const float MATERIAL_PROGRAM_MIN_ROUGHNESS = 0.045f;
#line 65 "material_program.lusl"
static const float MATERIAL_PROGRAM_SMITH_FLOOR = 1e-6f;
#line 67 "material_program.lusl"
static const float MATERIAL_PROGRAM_BASIS_POLE_COSINE = 0.999f;
#line 69 "material_program.lusl"
static const float MATERIAL_PROGRAM_CHANNELS = 3.0f;
#line 72 "material_program.lusl"
struct MaterialProgramInputs
{
    float3 BaseColor;
    float Roughness;
    float Metallic;
};
#line 80 "material_program.lusl"
struct MaterialProgramLobe
{
    MaterialLobeOperation Operation;
    float3 Weight;
    float Selection;
    float Roughness;
    float Power;
    float3 Eta;
    float3 K;
};
#line 91 "material_program.lusl"
uint GetMaterialProgramInstructionCount(uint offset)
{
    return asuint(SceneValue(offset).x);
}
uint GetMaterialProgramLobeCount(uint offset)
{
    return asuint(SceneValue(offset).y);
}
uint GetMaterialProgramLobeWord(uint offset, uint lobe)
{
    return (((offset + 1u) + asuint(SceneValue(offset).z)) + GetMaterialProgramInstructionCount(offset)) + (lobe * 3u);
}
#line 108 "material_program.lusl"
struct MaterialProgramRegisters
{
    float3 Values[8];
};
#line 114 "material_program.lusl"
MaterialProgramRegisters RunMaterialProgram(uint offset, MaterialProgramInputs inputs)
{
    MaterialProgramRegisters registers;
    [unroll]
    for (uint index = 0u; index < 8u; index++)
    {
#line 117 "material_program.lusl"
        registers.Values[index] = float3(0.0f);
    }
    uint instructionCount = GetMaterialProgramInstructionCount(offset);
    uint constants = offset + 1u;
    uint instructions = constants + asuint(SceneValue(offset).z);
    [loop]
    for (uint index = 0u; index < instructionCount; index++)
    {
#line 124 "material_program.lusl"
        uint4 word = asuint(SceneValue(instructions + index));
        MaterialProgramOpcode opcode = MaterialProgramOpcode(word.x);
        uint operandB = word.w & 255u;
        uint operandC = word.w >> 8u;
        float3 first = registers.Values[word.z % 8u];
        float3 second = registers.Values[operandB % 8u];
        float3 third = registers.Values[operandC % 8u];
        float3 result = float3(0.0f);
        if (opcode == MaterialProgramOpcode::Constant)
        {
#line 133 "material_program.lusl"
            result = SceneValue(constants + word.z).xyz;
        }
        else
        {
#line 134 "material_program.lusl"
            if (opcode == MaterialProgramOpcode::SurfaceInput)
            {
#line 135 "material_program.lusl"
                result = (MaterialProgramInput(word.z) == MaterialProgramInput::BaseColor) ? inputs.BaseColor : ((MaterialProgramInput(word.z) == MaterialProgramInput::Roughness) ? float3(inputs.Roughness) : float3(inputs.Metallic));
            }
            else
            {
#line 138 "material_program.lusl"
                if (opcode == MaterialProgramOpcode::Add)
                {
#line 139 "material_program.lusl"
                    result = first + second;
                }
                else
                {
#line 140 "material_program.lusl"
                    if (opcode == MaterialProgramOpcode::Multiply)
                    {
#line 141 "material_program.lusl"
                        result = first * second;
                    }
                    else
                    {
#line 142 "material_program.lusl"
                        if (opcode == MaterialProgramOpcode::Lerp)
                        {
#line 143 "material_program.lusl"
                            result = first + ((second - first) * third);
                        }
                        else
                        {
#line 144 "material_program.lusl"
                            if (opcode == MaterialProgramOpcode::OneMinus)
                            {
#line 145 "material_program.lusl"
                                result = float3(1.0f) - first;
                            }
                            else
                            {
#line 146 "material_program.lusl"
                                if (opcode == MaterialProgramOpcode::Clamp)
                                {
#line 147 "material_program.lusl"
                                    result = clamp(first, float3(0.0f), float3(1.0f));
                                }
                            }
                        }
                    }
                }
            }
        }
#line 148 "material_program.lusl"
        registers.Values[word.y % 8u] = clamp(result, float3(-LUDUS_MATERIAL_PROGRAM_MAX_CONSTANT), float3(LUDUS_MATERIAL_PROGRAM_MAX_CONSTANT));
    }
#line 151 "material_program.lusl"
    return registers;
}
#line 155 "material_program.lusl"
MaterialProgramLobe ReadMaterialProgramLobe(uint offset, uint lobe, MaterialProgramRegisters registers)
{
    uint first = GetMaterialProgramLobeWord(offset, lobe);
    float4 operation = SceneValue(first);
    MaterialProgramLobe result;
    result.Operation = MaterialLobeOperation(asuint(operation.x));
    float3 weight = max(registers.Values[asuint(operation.y) % 8u], float3(0.0f));
    result.Weight = weight;
    result.Selection = ((weight.x + weight.y) + weight.z) / MATERIAL_PROGRAM_CHANNELS;
    uint roughnessRegister = asuint(operation.z);
    float roughness = registers.Values[roughnessRegister % 8u].x;
#line 167 "material_program.lusl"
    result.Roughness = (roughnessRegister == 255u) ? 1.0f : ((result.Operation == MaterialLobeOperation::OrenNayar) ? clamp(roughness, 0.0f, LUDUS_MATERIAL_PROGRAM_MAX_OREN_NAYAR_SIGMA) : clamp(roughness, MATERIAL_PROGRAM_MIN_ROUGHNESS, 1.0f));
#line 171 "material_program.lusl"
    result.Power = operation.w;
    result.Eta = SceneValue(first + 1u).xyz;
    result.K = SceneValue(first + 2u).xyz;
    return result;
}
#line 178 "material_program.lusl"
float GetMaterialProgramSelectionTotal(uint offset, MaterialProgramRegisters registers)
{
    float total = 0.0f;
    uint lobeCount = GetMaterialProgramLobeCount(offset);
    [loop]
    for (uint lobe = 0u; lobe < lobeCount; lobe++)
    {
#line 182 "material_program.lusl"
        total += ReadMaterialProgramLobe(offset, lobe, registers).Selection;
    }
    return total;
}
#line 190 "material_program.lusl"
float EvaluateOrenNayar(float sigma, float viewLightCosine, float nv, float nl)
{
    float sigmaSquared = sigma * sigma;
    float a = 1.0f - ((LUDUS_MATERIAL_PROGRAM_OREN_NAYAR_A_SCALE * sigmaSquared) / (sigmaSquared + LUDUS_MATERIAL_PROGRAM_OREN_NAYAR_A_OFFSET));
#line 195 "material_program.lusl"
    float b = (LUDUS_MATERIAL_PROGRAM_OREN_NAYAR_B_SCALE * sigmaSquared) / (sigmaSquared + LUDUS_MATERIAL_PROGRAM_OREN_NAYAR_B_OFFSET);
#line 197 "material_program.lusl"
    float tangentCosine = max(0.0f, viewLightCosine - (nl * nv));
    return (a + ((b * tangentCosine) / max(nl, nv))) / PI;
}
#line 202 "material_program.lusl"
float4 EvaluateMaterialProgramLobe(MaterialProgramLobe lobe, float3 normalWorld, float3 viewWorld, float3 lightWorld, float nv, float nl)
{
#line 209 "material_program.lusl"
    if (lobe.Operation == MaterialLobeOperation::Diffuse)
    {
#line 210 "material_program.lusl"
        return float4(float3(1.0f / PI), nl / PI);
    }
#line 211 "material_program.lusl"
    if (lobe.Operation == MaterialLobeOperation::OrenNayar)
    {
#line 212 "material_program.lusl"
        return float4(float3(EvaluateOrenNayar(lobe.Roughness, dot(viewWorld, lightWorld), nv, nl)), nl / PI);
    }
#line 213 "material_program.lusl"
    if (lobe.Operation == MaterialLobeOperation::Conductor)
    {
        float3 halfWorld = NormalizeOrZero(viewWorld + lightWorld);
        float vh = clamp(dot(viewWorld, halfWorld), 0.0f, 1.0f);
        float alpha = lobe.Roughness * lobe.Roughness;
        float alphaSquared = alpha * alpha;
        float distribution = ComputeGgxNormalDistribution(normalWorld, halfWorld, alphaSquared);
        float lambdaView = sqrt(((nv * nv) * (1.0f - alphaSquared)) + alphaSquared);
        float lambdaLight = sqrt(((nl * nl) * (1.0f - alphaSquared)) + alphaSquared);
        float visibility = 0.5f / max((nl * lambdaView) + (nv * lambdaLight), MATERIAL_PROGRAM_SMITH_FLOOR);
        float3 fresnel = ComputeConductorFresnelRgb(vh, lobe.Eta, lobe.K);
        return float4(fresnel * (distribution * visibility), distribution / (2.0f * (nv + lambdaView)));
    }
    float exponent = (1.0f - lobe.Roughness) * lobe.Power;
    float viewLightCosine = min(1.0f, nv * nl);
    float lightCosine = min(1.0f, nl);
    float scale = (exponent + 2.0f) / (2.0f * PI);
    float value = (exponent == 0.0f) ? scale : (scale * pow(viewLightCosine, exponent));
    return float4(float3(value), scale * pow(lightCosine, exponent + 1.0f));
}
#line 236 "material_program.lusl"
float4 EvaluateMaterialProgram(uint offset, MaterialProgramInputs inputs, float3 normalWorld, float3 viewWorld, float3 lightWorld)
{
#line 242 "material_program.lusl"
    float nv = dot(normalWorld, viewWorld);
    float nl = dot(normalWorld, lightWorld);
    if ((nv <= 0.0f) || (nl <= 0.0f))
    {
#line 245 "material_program.lusl"
        return float4(0.0f);
    }
#line 246 "material_program.lusl"
    MaterialProgramRegisters registers = RunMaterialProgram(offset, inputs);
    float total = GetMaterialProgramSelectionTotal(offset, registers);
    if (total <= 0.0f)
    {
#line 249 "material_program.lusl"
        return float4(0.0f);
    }
#line 250 "material_program.lusl"
    uint lobeCount = GetMaterialProgramLobeCount(offset);
    float3 value = float3(0.0f);
    float pdf = 0.0f;
    [loop]
    for (uint lobe = 0u; lobe < lobeCount; lobe++)
    {
#line 255 "material_program.lusl"
        MaterialProgramLobe parameters = ReadMaterialProgramLobe(offset, lobe, registers);
        float4 evaluated = EvaluateMaterialProgramLobe(parameters, normalWorld, viewWorld, lightWorld, nv, nl);
        value = value + (parameters.Weight * evaluated.xyz);
        pdf += parameters.Selection * evaluated.w;
    }
    return float4(value, pdf / total);
}
#line 265 "material_program.lusl"
float3 SampleMaterialProgramDirection(uint offset, MaterialProgramInputs inputs, float3 normalWorld, float3 viewWorld, float3 samples)
{
#line 271 "material_program.lusl"
    if (dot(normalWorld, viewWorld) <= 0.0f)
    {
#line 272 "material_program.lusl"
        return float3(0.0f);
    }
#line 273 "material_program.lusl"
    MaterialProgramRegisters registers = RunMaterialProgram(offset, inputs);
    float total = GetMaterialProgramSelectionTotal(offset, registers);
    if (total <= 0.0f)
    {
#line 276 "material_program.lusl"
        return float3(0.0f);
    }
#line 277 "material_program.lusl"
    uint lobeCount = GetMaterialProgramLobeCount(offset);
    float selector = samples.x * total;
    float cumulative = 0.0f;
    uint selected = 0u;
#line 282 "material_program.lusl"
    [loop]
    for (uint lobe = 0u; lobe < lobeCount; lobe++)
    {
#line 284 "material_program.lusl"
        float selection = ReadMaterialProgramLobe(offset, lobe, registers).Selection;
        if (selection > 0.0f)
        {
            selected = lobe;
            cumulative += selection;
            if (selector < cumulative)
            {
#line 290 "material_program.lusl"
                break;
            }
        }
    }
#line 293 "material_program.lusl"
    MaterialProgramLobe chosen = ReadMaterialProgramLobe(offset, selected, registers);
    float3 axisXWorld = NormalizeOrZero(cross((abs(normalWorld.z) < MATERIAL_PROGRAM_BASIS_POLE_COSINE) ? float3(0.0f, 0.0f, 1.0f) : float3(0.0f, 1.0f, 0.0f), normalWorld));
#line 297 "material_program.lusl"
    float3 axisYWorld = cross(normalWorld, axisXWorld);
    float radius = sqrt(samples.y);
    float angle = (2.0f * PI) * samples.z;
    float diskX = radius * cos(angle);
    float diskY = radius * sin(angle);
    float3 directionWorld;
#line 304 "material_program.lusl"
    if ((chosen.Operation == MaterialLobeOperation::Diffuse) || (chosen.Operation == MaterialLobeOperation::OrenNayar))
    {
#line 305 "material_program.lusl"
        directionWorld = ((axisXWorld * diskX) + (axisYWorld * diskY)) + (normalWorld * sqrt(max(0.0f, 1.0f - samples.y)));
    }
    else
    {
#line 306 "material_program.lusl"
        if (chosen.Operation == MaterialLobeOperation::Conductor)
        {
            float alpha = chosen.Roughness * chosen.Roughness;
            float3 viewTangent = float3(dot(viewWorld, axisXWorld), dot(viewWorld, axisYWorld), dot(viewWorld, normalWorld));
#line 311 "material_program.lusl"
            float3 stretchedTangent = NormalizeOrZero(float3(alpha * viewTangent.x, alpha * viewTangent.y, viewTangent.z));
            float tangentLength = (stretchedTangent.x * stretchedTangent.x) + (stretchedTangent.y * stretchedTangent.y);
            float3 firstTangent = (tangentLength > 0.0f) ? (float3(-stretchedTangent.y, stretchedTangent.x, 0.0f) / sqrt(tangentLength)) : float3(1.0f, 0.0f, 0.0f);
#line 316 "material_program.lusl"
            float3 secondTangent = cross(stretchedTangent, firstTangent);
            float blend = 0.5f * (1.0f + stretchedTangent.z);
            float warpedY = ((1.0f - blend) * sqrt(max(0.0f, 1.0f - (diskX * diskX)))) + (blend * diskY);
            float3 hemisphereTangent = ((firstTangent * diskX) + (secondTangent * warpedY)) + (stretchedTangent * sqrt(max(0.0f, (1.0f - (diskX * diskX)) - (warpedY * warpedY))));
#line 321 "material_program.lusl"
            float3 halfTangent = NormalizeOrZero(float3(alpha * hemisphereTangent.x, alpha * hemisphereTangent.y, max(0.0f, hemisphereTangent.z)));
#line 323 "material_program.lusl"
            float3 halfWorld = ((axisXWorld * halfTangent.x) + (axisYWorld * halfTangent.y)) + (normalWorld * halfTangent.z);
            directionWorld = (halfWorld * (2.0f * dot(viewWorld, halfWorld))) - viewWorld;
        }
        else
        {
            float exponent = (1.0f - chosen.Roughness) * chosen.Power;
            float cosine = pow(1.0f - samples.y, 1.0f / (exponent + 2.0f));
            float ringRadius = sqrt(max(0.0f, 1.0f - (cosine * cosine)));
            directionWorld = (ringRadius * ((cos(angle) * axisXWorld) + (sin(angle) * axisYWorld))) + (cosine * normalWorld);
        }
    }
#line 333 "material_program.lusl"
    directionWorld = NormalizeOrZero(directionWorld);
    return (dot(normalWorld, directionWorld) > 0.0f) ? directionWorld : float3(0.0f);
}
// clang-format on
