#include "internal/cooked_world_lighting.h"

#include "internal/preview_lighting.h"
#include "internal/qt_numeric_stream.h"
#include "internal/render_scene.h"
#include "internal/world_surface_bake.h"

#include <ludus/content/scene_format/cooked_world_lighting.h>
#include <ludus/foundation/base/types.h>

#include <QCryptographicHash>
#include <QDataStream>
#include <QIODevice>

namespace ludus::editor
{
using namespace foundation;
namespace format = content::scene_format;
namespace renderer = graphics::renderer;
namespace
{
constexpr qsizetype CHART_HEADER_BYTES =
    sizeof(uint64) + 2 * sizeof(uint32) + renderer::GI_PROBE_DIMENSIONS * sizeof(float32);
constexpr qsizetype SECTION_DIGEST_BYTES = format::COOKED_WORLD_LIGHTING_DIGEST_BYTES;
constexpr qsizetype MAX_RECORD_BYTES = format::MAX_COOKED_WORLD_LIGHTING_BYTES - SECTION_DIGEST_BYTES;
constexpr qsizetype PROBE_HEADER_BYTES = (2 + renderer::GI_PROBE_DIMENSIONS) * sizeof(uint32) +
                                         renderer::GI_PROBE_DIMENSIONS * sizeof(float32) + 2 * sizeof(float32);

bool WriteCharts(const RenderScene& scene, const WorldSurfaceBake& bake, QDataStream& inoutStream)
{
    for (qsizetype index = 0; index < bake.Charts.size(); ++index)
    {
        const resources::SceneObject& object = scene.Definition->Objects[static_cast<usize>(index)];
        const WorldSurfaceChart& chart = bake.Charts[index];
        const bool isProbeReceiver = scene.GiProbeReceiverIds.contains(object.SourceId);
        const qsizetype byteCount = isProbeReceiver == true ? 0 : chart.Pixels.size();
        if (byteCount > MAX_RECORD_BYTES - inoutStream.device()->pos() - CHART_HEADER_BYTES)
        {
            return false;
        }
        WriteLittleEndianUint64(inoutStream, object.SourceId);
        if (isProbeReceiver == true)
        {
            inoutStream << uint32{0} << uint32{0} << float32{0} << float32{0} << float32{0};
        }
        else
        {
            inoutStream << chart.Width << chart.Height << chart.Scale.X << chart.Scale.Y << chart.Scale.Z;
            if (inoutStream.writeRawData(chart.Pixels.constData(), byteCount) != byteCount)
            {
                return false;
            }
        }
    }
    return inoutStream.status() == QDataStream::Ok;
}

bool WriteProbeVolume(const RenderScene& scene, const WorldProbeAtlas& atlas, QDataStream& inoutStream)
{
    if (scene.ProbeGrid.Counts[0] == 0)
    {
        inoutStream << uint32{0} << uint32{0};
        return atlas.Pixels.isEmpty();
    }
    if (renderer::HasGiProbeAtlasExtent(scene.ProbeGrid, atlas.Width, atlas.Height) == false ||
        atlas.Pixels.size() > MAX_RECORD_BYTES - inoutStream.device()->pos() - PROBE_HEADER_BYTES)
    {
        return false;
    }
    const renderer::GiProbeGrid& grid = scene.ProbeGrid;
    inoutStream << atlas.Width << atlas.Height << grid.OriginWorld.X << grid.OriginWorld.Y << grid.OriginWorld.Z
                << grid.Spacing;
    for (const uint32 count : grid.Counts)
    {
        inoutStream << count;
    }
    inoutStream << atlas.IrradianceScale;
    return inoutStream.writeRawData(atlas.Pixels.constData(), atlas.Pixels.size()) == atlas.Pixels.size();
}
} // namespace

QByteArray EncodeCookedWorldLighting(const QString& worldPath, const RenderScene& scene)
{
    if (scene.Definition == nullptr || scene.AlwaysOnLightIds.isEmpty() == true ||
        scene.Definition->Objects.IsEmpty() == true)
    {
        return {};
    }
    const QSharedPointer<const WorldSurfaceBake> bake = ReadSavedCentroidBake(worldPath);
    if (bake.isNull() == true || bake->LightingKey != preview_lighting::MakeKey(scene) ||
        bake->Charts.size() != static_cast<qsizetype>(scene.Definition->Objects.GetSize()))
    {
        return {};
    }

    QByteArray lighting;
    QDataStream stream(&lighting, QIODevice::WriteOnly);
    stream.setByteOrder(QDataStream::LittleEndian);
    stream.setFloatingPointPrecision(QDataStream::SinglePrecision);
    stream << format::COOKED_WORLD_LIGHTING_MAGIC << format::COOKED_WORLD_LIGHTING_VERSION
           << uint32{renderer::LIGHTING_PROFILE_VERSION};
    const QByteArray placeholder(SECTION_DIGEST_BYTES, '\0');
    if (stream.writeRawData(placeholder.constData(), placeholder.size()) != placeholder.size())
    {
        return {};
    }
    stream << static_cast<uint32>(bake->Charts.size()) << static_cast<uint32>(scene.AlwaysOnLightIds.size());
    for (const uint64 sourceId : scene.AlwaysOnLightIds)
    {
        WriteLittleEndianUint64(stream, sourceId);
    }
    if (WriteCharts(scene, *bake, stream) == false || WriteProbeVolume(scene, bake->ProbeAtlas, stream) == false ||
        stream.status() != QDataStream::Ok ||
        lighting.size() > static_cast<qsizetype>(format::MAX_COOKED_WORLD_LIGHTING_BYTES) - SECTION_DIGEST_BYTES)
    {
        return {};
    }
    return lighting;
}

void SealCookedWorldLighting(const QByteArray& manifest, QByteArray& inoutLighting)
{
    if (inoutLighting.isEmpty() == false)
    {
        constexpr qsizetype MANIFEST_DIGEST_OFFSET = sizeof(format::COOKED_WORLD_LIGHTING_MAGIC) +
                                                     sizeof(format::COOKED_WORLD_LIGHTING_VERSION) + sizeof(uint32);
        inoutLighting.replace(MANIFEST_DIGEST_OFFSET,
                              SECTION_DIGEST_BYTES,
                              QCryptographicHash::hash(manifest, QCryptographicHash::Sha256));
        inoutLighting.append(QCryptographicHash::hash(inoutLighting, QCryptographicHash::Sha256));
    }
}
} // namespace ludus::editor
