#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/math/matrix.hpp>
#include <ludus/foundation/math/vector.hpp>

#include "internal/texture_inspection.h"

#include <QImage>
#include <QString>

namespace ludus::editor
{
/// Interpretation of stored values, before the viewer's range or exposure mapping.
enum class TextureTransfer : foundation::uint8
{
    Unknown,
    Linear,
    Display,
    Depth,
};

/// Transfer applied by the final writer, independent of storage encoding.
[[nodiscard]] QString DescribeTextureTransfer(TextureTransfer transfer);

/// Captured when the GPU copy starts. No borrowed graph or device state.
struct TextureFrame final
{
    QString Name;
    QString Graph;
    QString Configuration;
    QString TargetChoice;
    foundation::uint64 Generation = 0;
    foundation::uint64 Revision = 0;
    foundation::uint64 Frame = 0;
    foundation::uint64 Session = 0;
    foundation::uint32 Samples = 0;
    TextureTransfer Transfer = TextureTransfer::Unknown;
    foundation::math::Matrix4 WorldToClip{};
    foundation::math::Vector3 CameraPositionWorld{};
    foundation::math::Vector3 CameraForwardWorld{};
    bool IsOrthographic = false;
    bool HasCamera = false;
    bool IsAccumulationComplete = false;
    bool HasExactNames = false;
};

/// An accepted publication. Qt implicitly shares these immutable CPU buffers until released.
struct TextureSnapshot final
{
    TextureFrame Origin;
    InspectedTexture Texture;
    QImage Image;
    TextureDisplaySettings Settings;
    TextureValueRange Range;
};

[[nodiscard]] QString GetTextureChannelName(TextureChannel channel);
/// Admission before allocating GPU snapshot/readback and conversion scratch.
[[nodiscard]] bool CanInspectTexture(foundation::uint32 width, foundation::uint32 height) noexcept;
/// Preserve the previous reference on failure.
[[nodiscard]] bool FreezeTexture(const TextureSnapshot& live, TextureSnapshot& outFrozen);
/// Empty only when the raw linear channels can be compared.
[[nodiscard]] QString DescribeTextureMismatch(const TextureSnapshot& live, const TextureSnapshot& frozen);
/// Signed raw RGBA differences for one compatible texel, or the reason they are unavailable.
[[nodiscard]] QString DescribeTextureDifference(const TextureSnapshot& live,
                                                const TextureSnapshot& frozen,
                                                foundation::uint32 x,
                                                foundation::uint32 y);
[[nodiscard]] QString DescribeTextureSnapshot(const TextureSnapshot& snapshot);
} // namespace ludus::editor
