#include "internal/texture_comparison.h"

#include <ludus/foundation/math/scalar.hpp>

#include <QStringList>

namespace ludus::editor
{
using namespace foundation;
namespace
{
// Reserve for simultaneous ownership even while cancellation is in flight. The reader owns
// a GPU snapshot, a readback image and a packed copy. The worker owns input and output,
// plus one queued input. The viewer keeps the accepted pair. Qt copies share their bytes.
constexpr uint64 MEBIBYTE = 1024 * 1024;
constexpr uint64 INSPECTION_BYTES = 512 * MEBIBYTE;
constexpr uint64 REFERENCE_BYTES = 80 * MEBIBYTE;
constexpr uint64 READER_PLANES = 3;
constexpr uint64 CONVERSION_PLANES = 3;
constexpr uint64 DISPLAY_PLANES = 2;
constexpr uint64 LIVE_PLANE_BYTES =
    (INSPECTION_BYTES - REFERENCE_BYTES) / (READER_PLANES + CONVERSION_PLANES + DISPLAY_PLANES);

} // namespace

QString DescribeTextureTransfer(TextureTransfer transfer)
{
    switch (transfer)
    {
        case TextureTransfer::Linear:
            return QStringLiteral("linear");
        case TextureTransfer::Display:
            return QStringLiteral("display encoded");
        case TextureTransfer::Depth:
            return QStringLiteral("depth");
        case TextureTransfer::Unknown:
            return QStringLiteral("unknown transfer");
    }
    return {};
}

QString GetTextureChannelName(TextureChannel channel)
{
    switch (channel)
    {
        case TextureChannel::Rgba:
            return QStringLiteral("RGBA");
        case TextureChannel::Red:
            return QStringLiteral("R");
        case TextureChannel::Green:
            return QStringLiteral("G");
        case TextureChannel::Blue:
            return QStringLiteral("B");
        case TextureChannel::Alpha:
            return QStringLiteral("A");
        case TextureChannel::Luminance:
            return QStringLiteral("Luminance");
    }
    return {};
}

bool CanInspectTexture(uint32 width, uint32 height) noexcept
{
    // Both supported readback paths (including packed depth) use one RGBA8 plane.
    return width != 0 && height != 0 &&
           static_cast<uint64>(width) * height <= LIVE_PLANE_BYTES / GetTexelBytes(TexelEncoding::Rgba8Unorm);
}

bool FreezeTexture(const TextureSnapshot& live, TextureSnapshot& outFrozen)
{
    if (live.Texture.IsValid() == false || live.Image.isNull() == true ||
        live.Texture.Width != static_cast<uint32>(live.Image.width()) ||
        live.Texture.Height != static_cast<uint32>(live.Image.height()) ||
        static_cast<uint64>(live.Texture.Bytes.size()) + static_cast<uint64>(live.Image.sizeInBytes()) >
            REFERENCE_BYTES)
    {
        return false;
    }
    outFrozen = live;
    return true;
}

QString DescribeTextureMismatch(const TextureSnapshot& live, const TextureSnapshot& frozen)
{
    const TextureFrame& current = live.Origin;
    const TextureFrame& reference = frozen.Origin;
    if (live.Texture.Width != frozen.Texture.Width || live.Texture.Height != frozen.Texture.Height)
    {
        return QStringLiteral("Different extents. Choose matching sizes to link zoom and probes.");
    }
    if (current.HasExactNames == false || reference.HasExactNames == false || current.Session != reference.Session ||
        current.Graph != reference.Graph || current.Configuration != reference.Configuration ||
        current.TargetChoice != reference.TargetChoice)
    {
        return QStringLiteral("Different or unverified sources. Freeze again after Build & Preview.");
    }
    if (current.Transfer != TextureTransfer::Linear || reference.Transfer != TextureTransfer::Linear ||
        live.Texture.Encoding != frozen.Texture.Encoding)
    {
        return QStringLiteral("Choose matching linear colour formats before display encoding.");
    }
    if (current.HasCamera == false || reference.HasCamera == false || current.WorldToClip != reference.WorldToClip ||
        current.CameraPositionWorld != reference.CameraPositionWorld ||
        current.CameraForwardWorld != reference.CameraForwardWorld ||
        current.IsOrthographic != reference.IsOrthographic)
    {
        return QStringLiteral("Different or unknown cameras. Restore the reference view.");
    }
    if (current.IsAccumulationComplete != reference.IsAccumulationComplete || current.Samples != reference.Samples ||
        (current.Samples != 0 &&
         (current.Generation != reference.Generation || current.Revision != reference.Revision)))
    {
        return QStringLiteral("Different sample histories. Freeze at the same accumulation step.");
    }
    return {};
}

QString DescribeTextureDifference(const TextureSnapshot& live, const TextureSnapshot& frozen, uint32 x, uint32 y)
{
    const QString mismatch = DescribeTextureMismatch(live, frozen);
    if (mismatch.isEmpty() == false)
    {
        return mismatch;
    }
    TexelValue current;
    TexelValue reference;
    if (ReadTexel(live.Texture, x, y, current) == false || ReadTexel(frozen.Texture, x, y, reference) == false)
    {
        return QStringLiteral("Probe a pixel inside both images.");
    }
    QStringList differences;
    for (uint32 channel = 0; channel < current.ChannelCount; ++channel)
    {
        const float32 difference = current.Channels[channel] - reference.Channels[channel];
        differences.append(math::IsFinite(difference) == true ? QString::number(static_cast<float64>(difference))
                                                              : QStringLiteral("non-finite"));
    }
    return QStringLiteral("Linear RGBA (live − frozen)  %1").arg(differences.join(QStringLiteral("  ")));
}

QString DescribeTextureSnapshot(const TextureSnapshot& snapshot)
{
    const TextureFrame& origin = snapshot.Origin;
    const TextureDisplaySettings& settings = snapshot.Settings;
    const QString history = origin.Samples == 0
                                ? QStringLiteral("raster")
                                : QStringLiteral("%1 samples · %2")
                                      .arg(origin.Samples)
                                      .arg(origin.IsAccumulationComplete == true ? QStringLiteral("complete")
                                                                                 : QStringLiteral("accumulating"));
    return QStringLiteral("%1 · generation %2 · World %3 · frame %4 · %5\n"
                          "%6 × %7 · %8 · %9 · %10 · [%11, %12] · %13 stops")
        .arg(origin.Name)
        .arg(origin.Generation)
        .arg(origin.Revision)
        .arg(origin.Frame)
        .arg(history)
        .arg(snapshot.Texture.Width)
        .arg(snapshot.Texture.Height)
        .arg(GetEncodingName(snapshot.Texture.Encoding),
             DescribeTextureTransfer(origin.Transfer),
             GetTextureChannelName(settings.Channel))
        .arg(static_cast<float64>(snapshot.Range.Minimum))
        .arg(static_cast<float64>(snapshot.Range.Maximum))
        .arg(IsHighDynamicRange(snapshot.Texture.Encoding) == true ? static_cast<float64>(settings.ExposureStops) : 0);
}
} // namespace ludus::editor
