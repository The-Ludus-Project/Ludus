#pragma once

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/parsing/json.hpp>

#include <ludus/content/procedural/character/human_family.h>

namespace ludus::content::procedural::human
{
using foundation::BorrowedView;
using foundation::float64;
using foundation::StaticArray;
using foundation::math::Vector3d;
using foundation::parsing::JsonDocument;
using foundation::parsing::JsonValue;
using Input = BorrowedView<const uint8>;

inline constexpr usize CORNERS = 3;
inline constexpr usize LANDMARK_COUNT = 6;
inline constexpr usize MAX_NECK_VERTICES = 64;
inline constexpr float64 MAX_COORDINATE_METRES = 10;

GenerationStatus ReadDocument(Input input, usize byteLimit, JsonDocument& outDocument) noexcept;
bool TryReadVector(JsonValue value, Vector3d& outVector) noexcept;
void WriteVector(Vector3d value, GenerationByteWriter& inoutWriter) noexcept;
bool TryReadInspection(const GenerationStage& stage, Input product, HumanInspection& outInspection) noexcept;

// Private one-stage plan. Parameters start with four digests (source, positions, triangles, UV),
// six (triangle, weights) bindings and the neck loop. The remaining metadata participates in
// family identity without changing the surface evaluation.
class InspectionKernel final : public GenerationStageKernel
{
public:
    GenerationStatus TryExecute(const GenerationStage& stage,
                                GenerationInputProducts inputs,
                                GenerationByteWriter& outProduct) noexcept override;
    bool IsValidProduct(const GenerationStage& stage, GenerationInputProducts inputs, Input product) noexcept override;
};
} // namespace ludus::content::procedural::human
