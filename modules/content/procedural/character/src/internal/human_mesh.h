#pragma once

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/parsing/json.hpp>

#include <ludus/content/procedural/character/human_family.h>
#include <ludus/content/procedural/core/generation_bytes.h>
#include <ludus/foundation/containers/array.hpp>

#include <string_view>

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
using Triangle = StaticArray<uint32, CORNERS>;
inline constexpr usize LANDMARK_COUNT = 6;
inline constexpr usize MAX_NECK_VERTICES = 64;
/// Most joint guides in one family.
inline constexpr usize MAX_HUMAN_GUIDES = 64;
/// Landmark positions in the H0 product and FamilyModel::Landmarks.
inline constexpr usize CROWN_LANDMARK = 0;
inline constexpr usize SOLE_LANDMARK = 1;
inline constexpr usize LEFT_SHOULDER_LANDMARK = 2;
inline constexpr usize RIGHT_SHOULDER_LANDMARK = 3;
inline constexpr usize LEFT_EYE_LANDMARK = 4;
inline constexpr usize RIGHT_EYE_LANDMARK = 5;
inline constexpr float64 MAX_COORDINATE_METRES = 10;
/// Parent index of the root guide.
inline constexpr uint32 NO_PARENT = 0xFFFFFFFFU;

/// A family landmark: a triangle row and barycentric weights in stored corner order.
struct FamilyLandmark final
{
    uint32 Face = 0;
    Vector3d Weights;
};

/// A joint guide in family order with the index of its parent.
struct FamilyGuide final
{
    std::string_view Name;
    uint32 Parent = NO_PARENT;
    Vector3d Position;
};

/// @brief A validated version-one family and its neutral mesh.
///
/// Text views borrow Parameters, the H0 canonical manifest encoding; keep the model in place while they are used.
struct FamilyModel final
{
    foundation::Array<uint8> Parameters;
    GenerationDigest Positions;
    GenerationDigest Triangles;
    StaticArray<FamilyLandmark, LANDMARK_COUNT> Landmarks{};
    foundation::Array<uint32> Neck;
    uint64 Revision = 0;
    uint64 SourceRevision = 0;
    std::string_view Family;
    std::string_view Source;
    std::string_view Material;
    std::string_view Attribution;
    std::string_view License;
    foundation::Array<FamilyGuide> Guides;
    foundation::Array<Vector3d> Points;
    foundation::Array<Triangle> Faces;
};

GenerationStatus ReadDocument(Input input, usize byteLimit, JsonDocument& outDocument) noexcept;
bool TryReadVector(JsonValue value, Vector3d& outVector) noexcept;
void WriteVector(Vector3d value, GenerationByteWriter& inoutWriter) noexcept;
Vector3d ReadVector(GenerationByteReader& inoutReader) noexcept;
float64 ReadFloat(GenerationByteReader& inoutReader) noexcept;
void WriteFloat(float64 value, GenerationByteWriter& inoutWriter) noexcept;
/// Write a byte count and the UTF-8 bytes.
void WriteText(std::string_view value, GenerationByteWriter& inoutWriter) noexcept;
bool TryReadInspection(const GenerationStage& stage, Input product, HumanInspection& outInspection) noexcept;
/// Parse a lowercase hexadecimal SHA-256; outDigest is unchanged on failure.
bool TryReadDigest(JsonValue value, GenerationDigest& outDigest) noexcept;
/// Write the H0 canonical parameters of a family manifest; false for any schema violation.
bool TryWriteManifest(JsonValue root, GenerationByteWriter& outWriter) noexcept;
/// Whether consecutive loop vertices, including last to first, share a triangle edge.
bool IsConnectedLoop(const foundation::Array<Triangle>& triangles, BorrowedView<const uint32> loop) noexcept;
/// Evaluate a family landmark on positions in family vertex order.
Vector3d EvaluateLandmark(const FamilyLandmark& landmark,
                          const foundation::Array<Vector3d>& positions,
                          const foundation::Array<Triangle>& triangles) noexcept;
/// Evaluate the six landmarks and their H0 measurements on positions in family vertex order.
HumanInspection EvaluateInspection(const StaticArray<FamilyLandmark, LANDMARK_COUNT>& landmarks,
                                   const foundation::Array<Vector3d>& positions,
                                   const foundation::Array<Triangle>& triangles) noexcept;
/// Whether crown, shoulders and eyes keep the H0 orientation conventions.
bool AreLandmarksOrdered(const HumanInspection& inspection) noexcept;
/// Validate a family manifest and mesh exactly as TryCookHumanFamily does and decode them.
GenerationStatus TryReadFamily(Input manifest, Input mesh, FamilyModel& outFamily) noexcept;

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
