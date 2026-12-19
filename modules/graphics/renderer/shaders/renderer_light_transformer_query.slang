#ifndef LUDUS_LIGHT_TRANSFORMER_QUERY_INCLUDED
#    define LUDUS_LIGHT_TRANSFORMER_QUERY_INCLUDED 1
#    include "light_transformer_encoder_layout.h"
#    include "light_transformer_layout.h"
#    include "point_search_layout.h"

// Thanks to Bing Xu et al., "A Generalizable Light Transport 3D Embedding for
// Global Illumination", SIGGRAPH 2026, section 3.4, https://arxiv.org/abs/2510.18189.
// Independently evaluate the released decoder against graph-resident trained
// anchors. This per-query path fits the ordinary scene-compute callback ABI;
// the SDK's cooperative decoder recipe is available for batched query workloads.
//
// One invocation evaluates the whole six-block query, and a scene callback may run
// in divergent control flow, so the query cannot be split across a workgroup with
// barriers. GPUs that preempt compute only between dispatches (Gen9 Intel, #2773)
// reset the context when that invocation outlives the kernel's preemption timeout.
// Bound its memory latency rather than its arithmetic: read the weight base once,
// keep activations in four-channel words, and issue the weight loads of four input
// words for four output channels before accumulating them. Every output channel
// keeps the trained model's bias-first, input-ordered sum.
static const uint LIGHT_QUERY_DIMENSION = LUDUS_LIGHT_TRANSFORMER_DIMENSION;
static const uint LIGHT_QUERY_NEIGHBORS = LUDUS_LIGHT_TRANSFORMER_NEIGHBORS;
static const uint LIGHT_QUERY_HIDDEN = LUDUS_LIGHT_TRANSFORMER_ATTENTION_CHANNELS;
static const uint LIGHT_QUERY_WIDE = LUDUS_LIGHT_TRANSFORMER_FEED_FORWARD_CHANNELS;
static const uint LIGHT_QUERY_WORD_CHANNELS = LUDUS_LIGHT_TRANSFORMER_WORD_CHANNELS;
static const uint LIGHT_QUERY_POSITION_CHANNELS = LUDUS_LIGHT_TRANSFORMER_POSITION_CHANNELS;
static const uint LIGHT_QUERY_INPUT_CHANNELS = LUDUS_LIGHT_TRANSFORMER_QUERY_CHANNELS;
static const uint LIGHT_QUERY_OUTPUT_CHANNELS = LUDUS_LIGHT_TRANSFORMER_OUTPUT_CHANNELS;
static const int LIGHT_QUERY_DIMENSION_WORDS = LIGHT_QUERY_DIMENSION / LIGHT_QUERY_WORD_CHANNELS;
static const int LIGHT_QUERY_HIDDEN_WORDS = LIGHT_QUERY_HIDDEN / LIGHT_QUERY_WORD_CHANNELS;
static const int LIGHT_QUERY_WIDE_WORDS = LIGHT_QUERY_WIDE / LIGHT_QUERY_WORD_CHANNELS;
// Input words per accumulation step; every layer input width is a multiple of it.
static const int LIGHT_QUERY_INPUT_STEP = 4;
static const float LIGHT_QUERY_LOWEST = -3.402823466e38;
uint4 ReadPointSearchNodeWord(uint index)
{
    return LudusPrivateGraphBuffer0[index + LUDUS_LIGHT_ENCODER_PACKET_HEADER_WORDS];
}
#    include "point_search.slang"

float4 ReadLightQueryWord(uint word)
{
    return asfloat(LudusPrivateGraphBuffer0[word]);
}
// weightsWord is the packet word of decoder weight zero; index counts binary32 weights.
float ReadLightQueryWeight(uint weightsWord, uint index)
{
    return ReadLightQueryWord(weightsWord + index / LIGHT_QUERY_WORD_CHANNELS)[index % LIGHT_QUERY_WORD_CHANNELS];
}
// Four consecutive channels; index is a weight index that is a multiple of four.
float4 ReadLightQueryWeights(uint weightsWord, uint index)
{
    return ReadLightQueryWord(weightsWord + index / LIGHT_QUERY_WORD_CHANNELS);
}
float AccumulateLightQuery(float value, in float4 weights, in float4 values)
{
    value += weights.x * values.x;
    value += weights.y * values.y;
    value += weights.z * values.z;
    value += weights.w * values.w;
    return value;
}
// One output channel of a row-major layer whose row starts at rowWord and spans InputWords words.
float ComputeLightQueryRow<let InputWords : int>(uint rowWord, in float4 values[InputWords], float value)
{
    [loop] for (int input = 0; input < InputWords; ++input) value =
        AccumulateLightQuery(value, ReadLightQueryWord(rowWord + uint(input)), values[input]);
    return value;
}
// One input word of four consecutive rows, one row per output channel, of a row-major layer.
struct LightQueryRowWords
{
    float4 X;
    float4 Y;
    float4 Z;
    float4 W;
};
LightQueryRowWords ReadLightQueryRowWords(uint word, uint rowWords)
{
    LightQueryRowWords rows;
    uint secondRow = word + rowWords;
    uint thirdRow = secondRow + rowWords;
    rows.X = ReadLightQueryWord(word);
    rows.Y = ReadLightQueryWord(secondRow);
    rows.Z = ReadLightQueryWord(thirdRow);
    rows.W = ReadLightQueryWord(thirdRow + rowWords);
    return rows;
}
float4 AccumulateLightQueryRows(float4 value, in LightQueryRowWords rows, in float4 values)
{
    value.x = AccumulateLightQuery(value.x, rows.X, values);
    value.y = AccumulateLightQuery(value.y, rows.Y, values);
    value.z = AccumulateLightQuery(value.z, rows.Z, values);
    value.w = AccumulateLightQuery(value.w, rows.W, values);
    return value;
}
// Four consecutive output channels of a row-major layer; rowWord addresses the first row and InputWords is a
// multiple of LIGHT_QUERY_INPUT_STEP. Each step issues the sixteen weight loads of four input words before it
// accumulates them in input order, so one invocation keeps that many loads in flight.
float4 ComputeLightQueryRows<let InputWords : int>(uint rowWord, in float4 values[InputWords], float4 value)
{
    uint rowWords = uint(InputWords);
    [loop] for (int input = 0; input < InputWords; input += LIGHT_QUERY_INPUT_STEP)
    {
        int second = input + 1;
        int third = second + 1;
        int fourth = third + 1;
        LightQueryRowWords firstRows = ReadLightQueryRowWords(rowWord + uint(input), rowWords);
        LightQueryRowWords secondRows = ReadLightQueryRowWords(rowWord + uint(second), rowWords);
        LightQueryRowWords thirdRows = ReadLightQueryRowWords(rowWord + uint(third), rowWords);
        LightQueryRowWords fourthRows = ReadLightQueryRowWords(rowWord + uint(fourth), rowWords);
        value = AccumulateLightQueryRows(value, firstRows, values[input]);
        value = AccumulateLightQueryRows(value, secondRows, values[second]);
        value = AccumulateLightQueryRows(value, thirdRows, values[third]);
        value = AccumulateLightQueryRows(value, fourthRows, values[fourth]);
    }
    return value;
}
// The first word of the four rows that produce output word outputWord of a layer at weight index layer.
uint GetLightQueryRowWord(uint weightsWord, uint layer, uint outputWord, uint inputWords)
{
    return weightsWord + layer / LIGHT_QUERY_WORD_CHANNELS + outputWord * LIGHT_QUERY_WORD_CHANNELS * inputWords;
}
void NormalizeLightQuery(in float4 values[LIGHT_QUERY_DIMENSION_WORDS],
                         uint weightsWord,
                         uint offset,
                         out float4 outValues[LIGHT_QUERY_DIMENSION_WORDS])
{
    float mean = 0;
    for (int word = 0; word < LIGHT_QUERY_DIMENSION_WORDS; ++word)
    {
        mean += values[word].x;
        mean += values[word].y;
        mean += values[word].z;
        mean += values[word].w;
    }
    mean /= LIGHT_QUERY_DIMENSION;
    float variance = 0;
    for (int word = 0; word < LIGHT_QUERY_DIMENSION_WORDS; ++word)
    {
        float4 difference = values[word] - mean;
        variance += difference.x * difference.x;
        variance += difference.y * difference.y;
        variance += difference.z * difference.z;
        variance += difference.w * difference.w;
    }
    float inverseDeviation = rsqrt(variance / LIGHT_QUERY_DIMENSION + LUDUS_LIGHT_TRANSFORMER_QUERY_NORM_EPSILON);
    for (int word = 0; word < LIGHT_QUERY_DIMENSION_WORDS; ++word)
    {
        uint channel = uint(word) * LIGHT_QUERY_WORD_CHANNELS;
        outValues[word] =
            (values[word] - mean) * inverseDeviation * ReadLightQueryWeights(weightsWord, offset + channel) +
            ReadLightQueryWeights(weightsWord, offset + LIGHT_QUERY_DIMENSION + channel);
    }
}
bool TryEvaluateLightQuery(float3 positionModel, float3 normalModel, float3 albedo, out float3 outPrediction)
{
    outPrediction = 0;
    uint words;
    uint stride;
    LudusPrivateGraphBuffer0.GetDimensions(words, stride);
    uint4 metadata = LudusPrivateGraphBuffer0[0];
    uint weightsWord = metadata.w + metadata.y * LUDUS_LIGHT_ENCODER_ANCHOR_WORDS;
    uint weightWords =
        (LUDUS_LIGHT_TRANSFORMER_WEIGHT_COUNT + LIGHT_QUERY_WORD_CHANNELS - 1) / LIGHT_QUERY_WORD_CHANNELS;
    if (metadata.x != LUDUS_LIGHT_ENCODER_PACKET_MAGIC || metadata.y < LIGHT_QUERY_NEIGHBORS ||
        metadata.y > LUDUS_LIGHT_ENCODER_MAX_POINTS / LUDUS_LIGHT_ENCODER_ANCHOR_DIVISOR || weightsWord > words ||
        weightWords > words - weightsWord)
        return false;
    PointNeighbor neighbors[LUDUS_MAX_POINT_NEIGHBORS];
    if (FindPointNeighbors(metadata.y, metadata.z, positionModel, LIGHT_QUERY_NEIGHBORS, neighbors) == false)
        return false;
    float4 query[LIGHT_QUERY_DIMENSION_WORDS];
    float4 temporary[LIGHT_QUERY_DIMENSION_WORDS];
    float4 projectedQuery[LIGHT_QUERY_DIMENSION_WORDS];
    float4 key[LIGHT_QUERY_DIMENSION_WORDS];
    float4 position[LIGHT_QUERY_DIMENSION_WORDS];
    float4 aggregate[LIGHT_QUERY_DIMENSION_WORDS];
    float4 maximum[LIGHT_QUERY_DIMENSION_WORDS];
    float4 denominator[LIGHT_QUERY_DIMENSION_WORDS];
    float4 hidden[LIGHT_QUERY_HIDDEN_WORDS];
    float4 work[LIGHT_QUERY_WIDE_WORDS];
    float inputs[LIGHT_QUERY_INPUT_CHANNELS];
    for (uint channel = 0; channel < LIGHT_QUERY_POSITION_CHANNELS; ++channel)
    {
        inputs[channel] = positionModel[channel];
        inputs[LIGHT_QUERY_POSITION_CHANNELS + channel] = normalModel[channel];
        inputs[2 * LIGHT_QUERY_POSITION_CHANNELS + channel] = albedo[channel];
    }
    // The nine query features do not fill whole words; this layer reads its rows channel by channel.
    uint offset = 0;
    [loop] for (int word = 0; word < LIGHT_QUERY_DIMENSION_WORDS; ++word)
    {
        float4 value = ReadLightQueryWeights(weightsWord,
                                             offset + LIGHT_QUERY_INPUT_CHANNELS * LIGHT_QUERY_DIMENSION +
                                                 uint(word) * LIGHT_QUERY_WORD_CHANNELS);
        for (uint lane = 0; lane < LIGHT_QUERY_WORD_CHANNELS; ++lane)
        {
            uint channel = uint(word) * LIGHT_QUERY_WORD_CHANNELS + lane;
            for (uint input = 0; input < LIGHT_QUERY_INPUT_CHANNELS; ++input)
                value[lane] +=
                    ReadLightQueryWeight(weightsWord, offset + channel * LIGHT_QUERY_INPUT_CHANNELS + input) *
                    inputs[input];
        }
        query[word] = max(value, 0);
    }
    offset += LUDUS_LIGHT_TRANSFORMER_AFFINE_SIZE(LIGHT_QUERY_INPUT_CHANNELS, LIGHT_QUERY_DIMENSION);
    [loop] for (int word = 0; word < LIGHT_QUERY_DIMENSION_WORDS; ++word) temporary[word] =
        max(ComputeLightQueryRows(GetLightQueryRowWord(weightsWord, offset, uint(word), LIGHT_QUERY_DIMENSION_WORDS),
                                  query,
                                  ReadLightQueryWeights(weightsWord,
                                                        offset + LIGHT_QUERY_DIMENSION * LIGHT_QUERY_DIMENSION +
                                                            uint(word) * LIGHT_QUERY_WORD_CHANNELS)),
            0);
    [loop] for (int word = 0; word < LIGHT_QUERY_DIMENSION_WORDS; ++word) query[word] = temporary[word];
    [loop] for (uint block = 0; block < LUDUS_LIGHT_TRANSFORMER_DEPTH; ++block)
    {
        uint attentionNorm = LUDUS_LIGHT_TRANSFORMER_PRE_QUERY_SIZE + block * LUDUS_LIGHT_TRANSFORMER_BLOCK_SIZE;
        uint feedForwardNorm = attentionNorm + 2 * LIGHT_QUERY_DIMENSION;
        uint queryWeights = feedForwardNorm + 2 * LIGHT_QUERY_DIMENSION;
        uint keyWeights = queryWeights + LIGHT_QUERY_DIMENSION * LIGHT_QUERY_DIMENSION;
        uint valueWeights = keyWeights + LIGHT_QUERY_DIMENSION * LIGHT_QUERY_DIMENSION;
        uint positionFirst = valueWeights + LIGHT_QUERY_DIMENSION * LIGHT_QUERY_DIMENSION;
        uint positionSecond =
            positionFirst + LUDUS_LIGHT_TRANSFORMER_AFFINE_SIZE(LIGHT_QUERY_POSITION_CHANNELS, LIGHT_QUERY_HIDDEN);
        uint attentionFirst =
            positionSecond + LUDUS_LIGHT_TRANSFORMER_AFFINE_SIZE(LIGHT_QUERY_HIDDEN, LIGHT_QUERY_DIMENSION);
        uint attentionSecond =
            attentionFirst + LUDUS_LIGHT_TRANSFORMER_AFFINE_SIZE(LIGHT_QUERY_DIMENSION, LIGHT_QUERY_HIDDEN);
        uint attentionOutput =
            attentionSecond + LUDUS_LIGHT_TRANSFORMER_AFFINE_SIZE(LIGHT_QUERY_HIDDEN, LIGHT_QUERY_DIMENSION);
        uint feedForwardFirst =
            attentionOutput + LUDUS_LIGHT_TRANSFORMER_AFFINE_SIZE(LIGHT_QUERY_DIMENSION, LIGHT_QUERY_DIMENSION);
        uint feedForwardSecond =
            feedForwardFirst + LUDUS_LIGHT_TRANSFORMER_AFFINE_SIZE(LIGHT_QUERY_DIMENSION, LIGHT_QUERY_WIDE);
        NormalizeLightQuery(query, weightsWord, attentionNorm, temporary);
        [loop] for (int word = 0; word < LIGHT_QUERY_DIMENSION_WORDS; ++word)
        {
            projectedQuery[word] = ComputeLightQueryRows(
                GetLightQueryRowWord(weightsWord, queryWeights, uint(word), LIGHT_QUERY_DIMENSION_WORDS),
                temporary,
                0);
            aggregate[word] = 0;
            maximum[word] = LIGHT_QUERY_LOWEST;
            denominator[word] = 0;
        }
        [loop] for (uint neighbor = 0; neighbor < LIGHT_QUERY_NEIGHBORS; ++neighbor)
        {
            uint anchor = neighbors[neighbor].PointIndex;
            if (anchor >= metadata.y)
                return false;
            uint anchorWord = metadata.w + anchor * LUDUS_LIGHT_ENCODER_ANCHOR_WORDS;
            [loop] for (int word = 0; word < LIGHT_QUERY_DIMENSION_WORDS; ++word) temporary[word] =
                ReadLightQueryWord(anchorWord + 1 + uint(word));
            [loop] for (int word = 0; word < LIGHT_QUERY_DIMENSION_WORDS; ++word) key[word] = ComputeLightQueryRows(
                GetLightQueryRowWord(weightsWord, keyWeights, uint(word), LIGHT_QUERY_DIMENSION_WORDS),
                temporary,
                0);
            float3 relativePositionModel = ReadLightQueryWord(anchorWord).xyz - positionModel;
            // Three relative-position channels do not fill a word; read these rows channel by channel.
            [loop] for (int word = 0; word < LIGHT_QUERY_HIDDEN_WORDS; ++word)
            {
                float4 value =
                    ReadLightQueryWeights(weightsWord,
                                          positionFirst + LIGHT_QUERY_POSITION_CHANNELS * LIGHT_QUERY_HIDDEN +
                                              uint(word) * LIGHT_QUERY_WORD_CHANNELS);
                for (uint lane = 0; lane < LIGHT_QUERY_WORD_CHANNELS; ++lane)
                {
                    uint channel = uint(word) * LIGHT_QUERY_WORD_CHANNELS + lane;
                    for (uint input = 0; input < LIGHT_QUERY_POSITION_CHANNELS; ++input)
                        value[lane] +=
                            ReadLightQueryWeight(weightsWord,
                                                 positionFirst + channel * LIGHT_QUERY_POSITION_CHANNELS + input) *
                            relativePositionModel[input];
                }
                hidden[word] = max(value, 0);
            }
            [loop] for (int word = 0; word < LIGHT_QUERY_DIMENSION_WORDS; ++word)
            {
                position[word] = ComputeLightQueryRows(
                    GetLightQueryRowWord(weightsWord, positionSecond, uint(word), LIGHT_QUERY_HIDDEN_WORDS),
                    hidden,
                    ReadLightQueryWeights(weightsWord,
                                          positionSecond + LIGHT_QUERY_HIDDEN * LIGHT_QUERY_DIMENSION +
                                              uint(word) * LIGHT_QUERY_WORD_CHANNELS));
                temporary[word] = key[word] - projectedQuery[word] + position[word];
            }
            [loop] for (int word = 0; word < LIGHT_QUERY_HIDDEN_WORDS; ++word) hidden[word] =
                max(ComputeLightQueryRows(
                        GetLightQueryRowWord(weightsWord, attentionFirst, uint(word), LIGHT_QUERY_DIMENSION_WORDS),
                        temporary,
                        ReadLightQueryWeights(weightsWord,
                                              attentionFirst + LIGHT_QUERY_DIMENSION * LIGHT_QUERY_HIDDEN +
                                                  uint(word) * LIGHT_QUERY_WORD_CHANNELS)),
                    0);
            [loop] for (int word = 0; word < LIGHT_QUERY_DIMENSION_WORDS; ++word)
            {
                float4 score = ComputeLightQueryRows(
                    GetLightQueryRowWord(weightsWord, attentionSecond, uint(word), LIGHT_QUERY_HIDDEN_WORDS),
                    hidden,
                    ReadLightQueryWeights(weightsWord,
                                          attentionSecond + LIGHT_QUERY_HIDDEN * LIGHT_QUERY_DIMENSION +
                                              uint(word) * LIGHT_QUERY_WORD_CHANNELS));
                float4 value =
                    ComputeLightQueryRows(
                        GetLightQueryRowWord(weightsWord, valueWeights, uint(word), LIGHT_QUERY_DIMENSION_WORDS),
                        key,
                        0) +
                    position[word];
                float4 nextMaximum = max(maximum[word], score);
                float4 previousWeight = exp(maximum[word] - nextMaximum);
                float4 weight = exp(score - nextMaximum);
                aggregate[word] = aggregate[word] * previousWeight + value * weight;
                denominator[word] = denominator[word] * previousWeight + weight;
                maximum[word] = nextMaximum;
            }
        }
        [loop] for (int word = 0; word < LIGHT_QUERY_DIMENSION_WORDS; ++word) temporary[word] =
            aggregate[word] / denominator[word];
        [loop] for (int word = 0; word < LIGHT_QUERY_DIMENSION_WORDS; ++word) query[word] += ComputeLightQueryRows(
            GetLightQueryRowWord(weightsWord, attentionOutput, uint(word), LIGHT_QUERY_DIMENSION_WORDS),
            temporary,
            ReadLightQueryWeights(weightsWord,
                                  attentionOutput + LIGHT_QUERY_DIMENSION * LIGHT_QUERY_DIMENSION +
                                      uint(word) * LIGHT_QUERY_WORD_CHANNELS));
        NormalizeLightQuery(query, weightsWord, feedForwardNorm, temporary);
        [loop] for (int word = 0; word < LIGHT_QUERY_WIDE_WORDS; ++word) work[word] =
            max(ComputeLightQueryRows(
                    GetLightQueryRowWord(weightsWord, feedForwardFirst, uint(word), LIGHT_QUERY_DIMENSION_WORDS),
                    temporary,
                    ReadLightQueryWeights(weightsWord,
                                          feedForwardFirst + LIGHT_QUERY_DIMENSION * LIGHT_QUERY_WIDE +
                                              uint(word) * LIGHT_QUERY_WORD_CHANNELS)),
                0);
        [loop] for (int word = 0; word < LIGHT_QUERY_DIMENSION_WORDS; ++word) query[word] += ComputeLightQueryRows(
            GetLightQueryRowWord(weightsWord, feedForwardSecond, uint(word), LIGHT_QUERY_WIDE_WORDS),
            work,
            ReadLightQueryWeights(weightsWord,
                                  feedForwardSecond + LIGHT_QUERY_WIDE * LIGHT_QUERY_DIMENSION +
                                      uint(word) * LIGHT_QUERY_WORD_CHANNELS));
    }
    offset =
        LUDUS_LIGHT_TRANSFORMER_PRE_QUERY_SIZE + LUDUS_LIGHT_TRANSFORMER_DEPTH * LUDUS_LIGHT_TRANSFORMER_BLOCK_SIZE;
    for (uint channel = 0; channel < LIGHT_QUERY_OUTPUT_CHANNELS; ++channel)
    {
        float value = ComputeLightQueryRow(
            weightsWord + offset / LIGHT_QUERY_WORD_CHANNELS + channel * uint(LIGHT_QUERY_DIMENSION_WORDS),
            query,
            ReadLightQueryWeight(weightsWord, offset + LIGHT_QUERY_DIMENSION * LIGHT_QUERY_OUTPUT_CHANNELS + channel));
        outPrediction[channel] = value > LUDUS_LIGHT_TRANSFORMER_SOFTPLUS_THRESHOLD ? value : log(1 + exp(value));
    }
    return all(isfinite(outPrediction));
}
#endif
