#pragma once

// Layered terrain scenes and their double-precision oracle, shared by the native GPU suite
// (terrain_layers_render_tests.cpp) and the installed-SDK browser consumer (tests/sdk_consumer/terrain_layers.cpp).
// Free of Catch2 and of device calls, so each runner drives the device its own way, and both compare the same images
// with the same oracle. The oracle filters each repeating tile from its own box chain, without atlas slots or gutters,
// so a slot, gutter or repeat-edge mistake in the renderer shows as a difference.

#include <ludus/foundation/base/core.h>

#include <ludus/content/scene_format/terrain_layers.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/renderer.hpp>
#include <ludus/graphics/renderer/views.hpp>

namespace ludus::graphics::renderer::testing::terrain_layers
{
using namespace ludus::foundation;
namespace format = ludus::content::scene_format;

inline constexpr uint32 WIDTH = 96;
inline constexpr uint32 HEIGHT = 64;
inline constexpr usize CHANNELS = 4;
inline constexpr usize IMAGE_BYTES = usize{WIDTH} * HEIGHT * CHANNELS;
inline constexpr usize RGB = 3;
inline constexpr uint32 TILE = LUDUS_TERRAIN_LAYER_TILE_TEXELS;
inline constexpr usize TILE_BYTES = usize{TILE} * TILE * CHANNELS;
inline constexpr usize LEVELS = LUDUS_TERRAIN_LAYER_MAX_LEVEL + 1;
inline constexpr float64 BYTE = 255.0;
/// Display codes: 8-bit sources and weights, fixed-point filter fractions and the 8-bit output.
inline constexpr int32 CODE_TOLERANCE = 3;
/// The normal view inverts PBR Neutral's steep highlights, which amplifies the same errors: the UHD 620 stays within
/// CODE_TOLERANCE, and llvmpipe's coarser filter fractions reach six codes.
inline constexpr int32 NORMAL_CODE_TOLERANCE = 6;
inline constexpr uint32 LAYERS = 4;
inline constexpr format::TerrainLayerDimensions DIMENSIONS
{
    .CellsX = 8,
    .CellsZ = 4,
    .CellsPerPatch = 4,
    .LayerCount = LAYERS,
    .MacroWidth = 8,
    .MacroHeight = 4,
};
inline constexpr uint32 PATCHES_X = DIMENSIONS.CellsX / DIMENSIONS.CellsPerPatch;

/// Values of one decoded texel.
inline constexpr usize TEXEL_VALUES = 7;
/// Layer atlases: colour, then surface.
inline constexpr usize ATLASES = 2;
/// Vertices of one face.
inline constexpr usize FACE_VERTICES = 4;
/// Indices of one face.
inline constexpr usize FACE_INDICES = 6;

/// Decoded texel: linear colour, encoded normal XY, roughness and metallic.
struct Texel final
{
    float64 Values[TEXEL_VALUES]{};
};

struct Tile final
{
    Array<uint8> Color;
    Array<uint8> Surface;
    /// Level zero through LUDUS_TERRAIN_LAYER_MAX_LEVEL, and the one-texel mean last.
    Array<Texel> Levels[LEVELS];
    Texel Mean;
    float64 RepeatMetres = 1;
    float64 NormalScale = 1;
    bool IsCliff = false;
};

/// A viewed rectangle: Right and Up span the image and their cross product faces the camera.
struct Face final
{
    math::Vector3d Right{1, 0, 0};
    math::Vector3d Up{0, 0, -1};
    /// Shading normal; may lean away from the face to blend projections. A debug view cannot show every normal within
    /// about 15 degrees of an axis (see ShowDebugColor), so the default leans further.
    math::Vector3d Normal{0.36, 0.8, -0.48};
    math::Vector3d Center{};
    float64 HalfWidth = 2;
    /// Metres that a pixel covers along Up, relative to Right. A grazing view stretches the footprint this way.
    float64 Stretch = 1;
    bool IsUvMirrored = false;
};

/// Everything one capture and its oracle share.
struct Terrain final
{
    Tile Tiles[LAYERS];
    Array<uint8> Control;
    math::Vector3d OriginWorld{};
    /// Fixed level, or -1 to select it from the footprint.
    float32 Lod = 0;
};

inline constexpr uint8 PALETTES[PATCHES_X][LUDUS_TERRAIN_LAYER_CHANNELS]{{1, 2, 3, 4}, {3, 1, 4, 2}};

/// Vertex data of one face. Keep it alive while a mesh is created from it.
struct FaceMesh final
{
    StaticArray<math::Vector3, FACE_VERTICES> Positions{};
    StaticArray<math::Vector3, FACE_VERTICES> Normals{};
    StaticArray<math::Vector2, FACE_VERTICES> Uvs{};
    StaticArray<uint32, FACE_INDICES> Indices{};
};

/// One captured image against the oracle, in display codes.
struct FaceComparison final
{
    /// Largest difference of any channel.
    int32 Largest = 0;
    /// Whether the captured image varies, so agreement is not vacuous.
    bool HasVariation = false;
};

/// Scales a vector to unit length.
[[nodiscard]] math::Vector3d Normalized(math::Vector3d value);
/// Narrows a double-precision vector.
[[nodiscard]] math::Vector3 ToFloat(const math::Vector3d& value) noexcept;
/// Decodes one sRGB value in 0 through 1.
[[nodiscard]] float64 DecodeSrgb(float64 value);
/// Rounds a value in 0 through 1 to an 8-bit code.
[[nodiscard]] uint8 Quantize(float64 value);
/// Byte offset of a control image texel.
[[nodiscard]] usize GetControlOffset(uint32 column, uint32 row);

/// Builds a smooth periodic tile, asymmetric in U, V and between channels, so a swapped, mirrored or shifted read
/// differs. Returns false when storage cannot be allocated.
[[nodiscard]] bool
TryMakeTile(uint32 seed, float64 repeatMetres, float64 normalScale, bool isCliff, bool isNeutral, Tile& outTile);
/// Rebuilds the control image from the tiles. A patch may store its layers in its own channel order.
[[nodiscard]] bool TryBuildControl(Terrain& inoutTerrain,
                                   const uint8 (&palettes)[PATCHES_X][LUDUS_TERRAIN_LAYER_CHANNELS]);
/// Builds the four-layer terrain of most cases: two planar and two cliff layers.
[[nodiscard]] bool TryMakeTerrain(bool isNeutral, Terrain& outTerrain);
/// Packs one atlas of the terrain's tiles: 0 for colour, 1 for surface.
[[nodiscard]] bool TryBuildAtlas(const Terrain& terrain, usize atlas, Array<uint8>& outAtlas);

/// Vertices of a face with its shading normal and UVs.
[[nodiscard]] FaceMesh MakeFaceMesh(const Face& face);
/// Orthographic view that fits a face to the image.
[[nodiscard]] ViewDescription MakeFaceView(const Face& face);
/// Material of a terrain. The maps are the colour atlas, the surface atlas and the control image.
[[nodiscard]] LitMaterialDescription MakeMaterial(const Terrain& terrain,
                                                  const rhi::TextureHandle (&maps)[ATLASES + 1],
                                                  const LightClusterDescription& cluster,
                                                  MaterialDebugView view);
/// Compares every pixel of a capture with the oracle. The image holds IMAGE_BYTES top-oriented RGBA8 bytes.
[[nodiscard]] FaceComparison
CompareFace(const Terrain& terrain, const Face& face, MaterialDebugView view, const Array<uint8>& image);
/// Largest accepted difference of a debug view.
[[nodiscard]] int32 GetTolerance(MaterialDebugView view) noexcept;
} // namespace ludus::graphics::renderer::testing::terrain_layers
