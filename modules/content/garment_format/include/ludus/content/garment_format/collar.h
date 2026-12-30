#pragma once

#include <ludus/foundation/base/core.h>

namespace ludus::content::garment_format
{
using foundation::uint32;
using foundation::usize;

/// Little-endian LCOL header, followed by panel depths and a generation digest over all preceding bytes.
inline constexpr uint32 MAGIC = 0x4C4F434C;
/// V1 binds two matching square grids along row zero. Row-major cells split from top right to bottom left.
inline constexpr uint32 VERSION = 1;
/// Simulation samples across and down each panel, including both ends.
inline constexpr usize SIDE = 5;
/// Samples in a panel, inner panel first.
inline constexpr usize POINTS = SIDE * SIDE;
/// Conversion for cooked integer dimensions.
inline constexpr uint32 MM_PER_METRE = 1000;
/// Minimum fitted width in millimetres, including ease.
inline constexpr uint32 MIN_WIDTH = 300;
/// Maximum fitted width in millimetres, including ease.
inline constexpr uint32 MAX_WIDTH = 560;
/// Shortest admitted collar drop in millimetres.
inline constexpr uint32 MIN_DROP = 160;
/// Longest admitted collar drop in millimetres.
inline constexpr uint32 MAX_DROP = 320;
/// Minimum axial body and layer separation in millimetres, tapering to zero between stitched edges.
inline constexpr uint32 THICKNESS = 3;
/// Maximum depth in front of the body proxy in millimetres.
inline constexpr uint32 MAX_DEPTH = 60;
/// Maximum normalized elastic restoring coefficient in inverse seconds squared.
inline constexpr uint32 MAX_STIFFNESS = 1600;
/// One record per paired sample, with depths above the fitted shoulder surface in millimetres.
struct Depth final
{
    /// Lining rest offset.
    uint32 Lining = 0;
    /// Outer fabric rest offset.
    uint32 Shell = 0;
};
static_assert(sizeof(Depth) == 2 * sizeof(uint32));
/// V1 header fields in wire order. Dimensions and material refer to both panels.
struct CollarHeader final
{
    /// File type.
    uint32 Magic = MAGIC;
    /// Topology and binding revision.
    uint32 Version = VERSION;
    /// Stable inner panel ID.
    uint32 Lining = 0;
    /// Stable outer panel ID.
    uint32 Shell = 0;
    /// Stable attachment seam ID.
    uint32 Seam = 0;
    /// Fitted span in millimetres.
    uint32 Width = 0;
    /// Panel length in millimetres.
    uint32 Drop = 0;
    /// Normal restoring coefficient divided by particle mass, in inverse seconds squared.
    uint32 Stiffness = 0;
    /// Tangential contact drag in inverse seconds.
    uint32 Drag = 0;
};
/// Number of serialized 32-bit fields before rest depths.
inline constexpr usize HEADER_WORDS = 9;
static_assert(sizeof(CollarHeader) == HEADER_WORDS * sizeof(uint32));
/// Largest surface drag in inverse seconds.
inline constexpr uint32 MAX_DRAG = 100;
/// Exact byte count before the trailing digest.
inline constexpr usize PAYLOAD_BYTES = (HEADER_WORDS + 2 * POINTS) * sizeof(uint32);
} // namespace ludus::content::garment_format
