// A standalone installed-SDK application for saved, translation-only Worlds.
// With no arguments it captures the cube World's Main/output export as capture.png. Otherwise:
//   raster_capture <world.json> <package.lurgrt> <export id> <png> [<export id> <png>]...
// --keep-antialiasing instead captures the cube World with the graph's Antialias filter, which every other run skips.
// Every input is read from the working directory, and each PNG holds the export's raw RGBA8 bytes,
// so a label export keeps the identity it stores in alpha. A renderable's optional "coverage" makes it a
// masked item and supplies the per-draw uniform values the package reads, matched by field name against
// the cooker's names file as the Editor does
// (docs/development/editor-workspace.md#masked-coverage-and-per-draw-values).
#include "capture.h"
#include "renderer_composite.h"

#include <ludus/foundation/math/projection.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/graphics/renderer/render_graph_activation.hpp>
#include <ludus/graphics/renderer/scene_shader.hpp>
#include <ludus/graphics/rhi/lifetime.h>

#include <QCryptographicHash>
#include <QDebug>
#include <QFile>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QVector>

namespace
{
using namespace ludus::foundation;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace format = ludus::content::render_graph_format;
using namespace raster_capture;

constexpr uint32 DEVICE_WIDTH = 96;
constexpr uint32 DEVICE_HEIGHT = 64;
constexpr int32 ARGUMENTS_BEFORE_EXPORTS = 3;

struct ExportRequest final
{
    QString Id;
    QString Image;
    int32 Resource = -1;
};

QByteArray ReadFile(const QString& path)
{
    QFile file(path);
    if (file.open(QIODevice::ReadOnly) == false)
    {
        qCritical() << path << file.errorString();
        return {};
    }
    return file.readAll();
}

// Resolve an authored Export against the names the cooker wrote for these exact package bytes.
int32 FindExport(const QByteArray& bytes, const QString& namesPath, const ExportRequest& request)
{
    const QJsonObject names = QJsonDocument::fromJson(ReadFile(namesPath)).object();
    if (names["runtime_sha256"].toString().toLatin1() !=
        QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex())
    {
        return -1;
    }
    const QJsonArray resources = names["resources"].toArray();
    for (const QJsonValue operation : names["operations"].toArray())
    {
        if (operation["kind"].toString() == "Export" && operation["id"].toString() == request.Id)
        {
            const QString target = operation["attachments"]["texture"]["resource"].toString();
            for (qsizetype i = 0; i < resources.size(); ++i)
            {
                if (resources[i]["name"].toString() == target && resources[i]["format"].toString() == "RGBA8Unorm")
                {
                    return static_cast<int32>(i);
                }
            }
        }
    }
    return -1;
}

struct World final
{
    QVector<math::Vector3> Positions;
    /// Area-weighted vertex normals, derived as the Editor derives them. Lit graphs require them.
    QVector<math::Vector3> Normals;
    QVector<uint32> Indices;
    QVector<renderer::RenderGraphItem> Items;
    /// Each item's authored coverage "values" object; empty without coverage.
    QVector<QJsonObject> CoverageValues;
    /// Every item's packed per-draw values, which Items[i].Uniforms borrows.
    QVector<float32> Uniforms;
    renderer::ViewDescription Camera;
};

/// One per-draw uniform field the names file lists, in logical value order.
struct UniformField final
{
    QString Schema;
    QString Id;
    int32 Offset = 0;
    int32 Components = 0;
};

// Fill every item's per-draw values by field name: "Field" when one schema declares the ID, otherwise
// "Schema.Field". A missing value or a wrong component count names the item and field.
bool PackUniforms(const QString& namesPath, uint32 valueCount, World& inoutWorld)
{
    QVector<UniformField> fields;
    int32 nextOffset = 0;
    for (const QJsonValue schema : QJsonDocument::fromJson(ReadFile(namesPath)).object()["uniforms"].toArray())
    {
        for (const QJsonValue field : schema["fields"].toArray())
        {
            fields.append({schema["schema"].toString(),
                           field["id"].toString(),
                           field["value_offset"].toInt(-1),
                           field["components"].toInt()});
            if (fields.last().Offset != nextOffset)
            {
                qCritical() << namesPath << "lists uniform fields out of value order";
                return false;
            }
            nextOffset += fields.last().Components;
        }
    }
    if (static_cast<uint32>(nextOffset) != valueCount)
    {
        qCritical() << namesPath << "names" << nextOffset << "per-draw values, but the package reads" << valueCount;
        return false;
    }
    inoutWorld.Uniforms.fill(0, inoutWorld.Items.size() * static_cast<qsizetype>(valueCount));
    for (qsizetype item = 0; item < inoutWorld.Items.size() && valueCount != 0; ++item)
    {
        for (const UniformField& field : fields)
        {
            qsizetype sameIds = 0;
            for (const UniformField& other : fields)
            {
                sameIds += other.Id == field.Id ? 1 : 0;
            }
            const QJsonObject& values = inoutWorld.CoverageValues[item];
            const QString qualified = field.Schema + '.' + field.Id;
            QJsonValue value = values[qualified];
            if (value.isUndefined() == true && sameIds == 1)
            {
                value = values[field.Id];
            }
            const QJsonArray components = value.isArray() == true ? value.toArray() : QJsonArray{value};
            if (components.size() != field.Components)
            {
                qCritical() << "Renderable" << item << "has no" << field.Components << "component value for"
                            << qualified << "which the package reads";
                return false;
            }
            for (int32 component = 0; component < field.Components; ++component)
            {
                if (components[component].isDouble() == false)
                {
                    qCritical() << "Renderable" << item << "value" << qualified << "is not a number";
                    return false;
                }
                inoutWorld.Uniforms[item * static_cast<qsizetype>(valueCount) + field.Offset + component] =
                    static_cast<float32>(components[component].toDouble());
            }
        }
    }
    // Publish the views after every write, so none points into reallocated storage.
    for (qsizetype item = 0; item < inoutWorld.Items.size() && valueCount != 0; ++item)
    {
        inoutWorld.Items[item].Uniforms = {inoutWorld.Uniforms.constData() + item * static_cast<qsizetype>(valueCount),
                                           valueCount};
    }
    return true;
}

bool ReadTranslation(const QJsonObject& transform, math::Vector3& outPosition)
{
    if (transform["rx"] != 0 || transform["ry"] != 0 || transform["rz"] != 0 || transform["sx"] != 1 ||
        transform["sy"] != 1 || transform["sz"] != 1 || transform["x"].isDouble() == false ||
        transform["y"].isDouble() == false || transform["z"].isDouble() == false)
    {
        return false;
    }
    outPosition = {static_cast<float32>(transform["x"].toDouble()),
                   static_cast<float32>(transform["y"].toDouble()),
                   static_cast<float32>(transform["z"].toDouble())};
    return true;
}

bool LoadMesh(World& inoutWorld)
{
    const QJsonObject mesh = QJsonDocument::fromJson(ReadFile("authoring/cube.mesh.json")).object();
    if (mesh["version"] != 1)
    {
        return false;
    }
    for (const QJsonValue position : mesh["positions"].toArray())
    {
        const QJsonArray xyz = position.toArray();
        if (xyz.size() != 3 || xyz[0].isDouble() == false || xyz[1].isDouble() == false || xyz[2].isDouble() == false)
        {
            return false;
        }
        inoutWorld.Positions.append(math::Vector3{static_cast<float32>(xyz[0].toDouble()),
                                                  static_cast<float32>(xyz[1].toDouble()),
                                                  static_cast<float32>(xyz[2].toDouble())});
    }
    for (const QJsonValue index : mesh["indices"].toArray())
    {
        const int32 vertex = index.toInt(-1);
        if (vertex < 0 || vertex >= inoutWorld.Positions.size())
        {
            return false;
        }
        inoutWorld.Indices.append(static_cast<uint32>(vertex));
    }
    constexpr qsizetype TRIANGLE_INDEX_COUNT = 3;
    const QVector<math::Vector3>& positions = inoutWorld.Positions;
    inoutWorld.Normals.fill({}, positions.size());
    for (qsizetype i = 0; i + 2 < inoutWorld.Indices.size(); i += TRIANGLE_INDEX_COUNT)
    {
        const uint32 first = inoutWorld.Indices[i];
        const uint32 second = inoutWorld.Indices[i + 1];
        const uint32 third = inoutWorld.Indices[i + 2];
        const math::Vector3 faceMesh =
            math::Cross(positions[second] - positions[first], positions[third] - positions[first]);
        for (const uint32 vertex : {first, second, third})
        {
            inoutWorld.Normals[vertex] = inoutWorld.Normals[vertex] + faceMesh;
        }
    }
    for (math::Vector3& normal : inoutWorld.Normals)
    {
        if (math::TryNormalize(normal, 0, normal) != math::MathStatus::Success)
        {
            normal = {0, 1, 0};
        }
    }
    return inoutWorld.Indices.isEmpty() == false;
}

bool ReadCamera(const QJsonObject& lens,
                const math::Vector3& positionWorld,
                uint32 width,
                uint32 height,
                renderer::ViewDescription& outCamera)
{
    const float32 halfHeight = static_cast<float32>(lens["span"].toDouble()) * 0.5F;
    const float32 halfWidth = halfHeight * static_cast<float32>(width) / static_cast<float32>(height);
    math::Matrix4 viewToClip;
    if (lens["projection"].toString() != "orthographic" || lens["follow"].toString().isEmpty() == false ||
        math::TryOrthographicReverseZ(-halfWidth,
                                      halfWidth,
                                      -halfHeight,
                                      halfHeight,
                                      static_cast<float32>(lens["near"].toDouble()),
                                      static_cast<float32>(lens["far"].toDouble()),
                                      viewToClip) != math::MathStatus::Success)
    {
        return false;
    }
    math::Affine3 worldToView;
    worldToView.Translation = -positionWorld;
    outCamera.WorldToClip = viewToClip * math::ToMatrix4(worldToView);
    for (math::Vector4& column : outCamera.WorldToClip.Columns)
    {
        column.Z = column.W - column.Z;
    }
    outCamera.Depth = renderer::DepthConvention::Conventional;
    outCamera.OrthographicCamera = true;
    outCamera.CameraPosition = positionWorld;
    return true;
}

// Submit each visible renderable in World order, as the Editor's extraction does: the item index
// is the instance a visibility label export stores.
bool LoadWorld(const QString& path, uint32 width, uint32 height, World& outWorld)
{
    const QJsonArray entities = QJsonDocument::fromJson(ReadFile(path)).object()["entities"].toArray();
    if (LoadMesh(outWorld) == false)
    {
        return false;
    }
    bool hasCamera = false;
    for (const QJsonValue entity : entities)
    {
        const QJsonObject components = entity["components"].toObject();
        math::Vector3 positionWorld;
        if (ReadTranslation(components["transform"].toObject(), positionWorld) == false)
        {
            return false;
        }
        if (components.contains("renderable") == true)
        {
            const QJsonObject surface = components["renderable"].toObject();
            if (surface["mesh"].toString() != "mesh.cube" || surface["visible"].toBool() == false ||
                surface["texture"].toString().isEmpty() == false || surface["r"].isDouble() == false ||
                surface["g"].isDouble() == false || surface["b"].isDouble() == false)
            {
                return false;
            }
            renderer::RenderGraphItem item;
            item.SourceId = static_cast<uint64>(outWorld.Items.size()) + 1;
            item.MeshToWorld.Translation = positionWorld;
            item.Material.Color = {static_cast<float32>(surface["r"].toDouble()),
                                   static_cast<float32>(surface["g"].toDouble()),
                                   static_cast<float32>(surface["b"].toDouble()),
                                   1};
            const QJsonObject coverage = surface["coverage"].toObject();
            const QString mode = coverage["mode"].toString();
            if (surface.contains("coverage") == true && mode != "opaque" && mode != "masked")
            {
                return false;
            }
            item.Coverage =
                mode == "masked" ? renderer::RenderGraphMaterial::Masked : renderer::RenderGraphMaterial::Opaque;
            outWorld.Items.append(item);
            outWorld.CoverageValues.append(coverage["values"].toObject());
        }
        else if (components.contains("camera") == true && hasCamera == false)
        {
            hasCamera = ReadCamera(components["camera"].toObject(), positionWorld, width, height, outWorld.Camera);
            if (hasCamera == false)
            {
                return false;
            }
        }
        else
        {
            return false;
        }
    }
    return hasCamera == true && outWorld.Items.isEmpty() == false;
}

// Every pass must be an opaque or masked static raster colour draw, or a resolve of the visibility buffer one
// leaves; each request must name a pass's colour.
bool ResolveExports(const QByteArray& bytes,
                    const QString& packagePath,
                    const renderer::RenderGraphPlan& plan,
                    QVector<ExportRequest>& inoutRequests)
{
    for (usize pass = 0; pass < plan.Passes.GetSize(); ++pass)
    {
        const format::Technique family = format::GetTechniqueFamily(plan.Passes[pass].Program);
        if (family != format::Technique::ColorAndDepth && family != format::Technique::MaskedColorAndDepth &&
            plan.Passes[pass].Visibility == format::ABSENT)
        {
            qCritical() << "Pass" << pass << "is neither a static raster colour pass nor a visibility resolve";
            return false;
        }
    }
    for (ExportRequest& request : inoutRequests)
    {
        request.Resource = FindExport(bytes, packagePath + ".resources.json", request);
        bool hasProducer = false;
        for (usize pass = 0; request.Resource >= 0 && pass < plan.Passes.GetSize(); ++pass)
        {
            hasProducer = hasProducer == true || plan.Passes[pass].Color == static_cast<uint32>(request.Resource);
        }
        if (hasProducer == false || static_cast<usize>(request.Resource) >= plan.Resources.GetSize())
        {
            qCritical() << request.Id << "does not select an authored raster colour pass of" << packagePath;
            return false;
        }
    }
    return true;
}

bool SaveExport(rhi::DeviceHandle device,
                renderer::RenderGraph& inoutGraph,
                const ExportRequest& request,
                const format::Resource& target)
{
    rhi::TextureHandle texture;
    rhi::TextureAspect aspect{};
    if (WaitFor(device,
                "export",
                [&]() { return inoutGraph.GetExport(static_cast<uint32>(request.Resource), texture, aspect); }) ==
            false ||
        aspect != rhi::TextureAspect::Color)
    {
        return false;
    }
    if (SaveTexture(device, texture, target.Width, target.Height, request.Image) == false)
    {
        return false;
    }
#if defined(RASTER_CAPTURE_PIXEL_GRID)
    return PresentPixelGrid(device, texture, target.Width, target.Height);
#else
    qInfo() << "Raster" << request.Id << "resource" << request.Resource << target.Width << target.Height << "saved as"
            << request.Image;
    return true;
#endif
}

bool Capture(rhi::DeviceHandle device,
             rhi::SurfaceHandle surface,
             const QString& worldPath,
             const QString& packagePath,
             bool shouldKeepAntialiasing,
             QVector<ExportRequest> requests)
{
    const QByteArray bytes = ReadFile(packagePath);
    renderer::RenderGraphPackage package;
    if (package.Decode({reinterpret_cast<const uint8*>(bytes.constData()), static_cast<usize>(bytes.size())}) !=
        renderer::RenderGraphPackageStatus::Ready)
    {
        qCritical() << "Could not decode" << packagePath;
        return false;
    }
    const renderer::RenderGraphPlan plan = package.GetPlan();
    if (ResolveExports(bytes, packagePath, plan, requests) == false)
    {
        return false;
    }
    const format::Resource target = plan.Resources[static_cast<usize>(requests[0].Resource)];
    for (const ExportRequest& request : requests)
    {
        const format::Resource& other = plan.Resources[static_cast<usize>(request.Resource)];
        if (other.Width != target.Width || other.Height != target.Height)
        {
            qCritical() << request.Id << "has a different extent from" << requests[0].Id;
            return false;
        }
    }
    World world;
    if (LoadWorld(worldPath, target.Width, target.Height, world) == false)
    {
        qCritical() << "Could not load the saved translation-only cubes and orthographic camera of" << worldPath;
        return false;
    }
    // The exact-pixel baselines measure rasterization, so only an explicit request keeps the graph's Antialias filter.
    world.Camera.ShouldSkipAntialiasing = shouldKeepAntialiasing == false;
    if (PackUniforms(packagePath + ".resources.json", plan.Description.UniformValueCount, world) == false)
    {
        return false;
    }
    renderer::RenderGraph graph;
    const Status initialized = graph.Initialize(device,
                                                plan,
                                                package.GetPrograms(ludus::shaders::renderer_composite::Vertex(),
                                                                    ludus::shaders::renderer_composite::Fragment()));
    if ((initialized != Status::Ready && initialized != Status::Pending) ||
        WaitFor(device, "graph preparation", [&graph]() { return graph.Poll(); }) == false)
    {
        qCritical() << "Graph initialization" << static_cast<uint32>(initialized) << "failed at stage"
                    << static_cast<uint32>(graph.GetLastFailureStage());
        return false;
    }
    renderer::RenderGraphMesh mesh;
    mesh.Geometry = {world.Positions.constData(),
                     static_cast<usize>(world.Positions.size()),
                     world.Indices.constData(),
                     static_cast<usize>(world.Indices.size())};
    mesh.Geometry.Normals = world.Normals.constData();
    // The World has no lights. With the filter, a lit graph shows its colours as the Editor does: emission over a black
    // base. The exact-pixel runs supply no materials, so their items name none: a graph that reads the scene's
    // materials rejects an override outside the supplied table.
    QVector<renderer::SceneShaderMaterial> materials;
    QVector<uint32> materialIndices;
    if (shouldKeepAntialiasing == true)
    {
        for (renderer::RenderGraphItem& item : world.Items)
        {
            renderer::SceneShaderMaterial material;
            material.BaseColor = {0, 0, 0};
            material.Emission = {item.Material.Color.X, item.Material.Color.Y, item.Material.Color.Z};
            material.ShouldRegisterRasterMeshLight = false;
            item.SurfaceTint = item.Material.Color;
            materialIndices.append(static_cast<uint32>(materials.size()));
            materials.append(material);
        }
        for (qsizetype i = 0; i < world.Items.size(); ++i)
        {
            world.Items[i].MaterialOverrides = {materialIndices.constData() + i, 1};
        }
    }
    renderer::SceneShaderInputs lighting;
    lighting.Materials = {materials.constData(), static_cast<usize>(materials.size())};
    renderer::RenderGraphReport report;
    const Status updated = graph.Update({&mesh, 1},
                                        {world.Items.constData(), static_cast<usize>(world.Items.size())},
                                        {&world.Camera, 1},
                                        1,
                                        renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                        report,
                                        shouldKeepAntialiasing == true ? &lighting : nullptr);
    if ((updated != Status::Ready && updated != Status::Pending) ||
        WaitFor(device, "scene upload", [&graph]() { return graph.Poll(); }) == false)
    {
        if (graph.GetLastRejection() == renderer::RenderGraphSceneRejection::VisibilityCapacity)
        {
            qCritical() << report.VisibilityItemCount << "renderables exceed the RGBA8 visibility limit of"
                        << renderer::VISIBILITY_MAX_INSTANCE_COUNT
                        << "renderables. Reduce the renderables in the view or select a non-visibility configuration.";
            return false;
        }
        qCritical() << "Scene update" << static_cast<uint32>(updated) << "failed at stage"
                    << static_cast<uint32>(graph.GetLastFailureStage()) << "rejection"
                    << static_cast<uint32>(graph.GetLastRejection()) << "coverage: covered" << report.Covered
                    << "unsupported" << report.Unsupported << "conflicting" << report.Conflicting;
        return false;
    }
    const rhi::DeviceStatus framed =
        rhi::SetFrameTarget(device, surface, { .Width = target.Width, .Height = target.Height });
    if (framed != rhi::DeviceStatus::Ready)
    {
        qCritical() << "Frame target" << target.Width << target.Height << "failed" << static_cast<uint32>(framed);
        return false;
    }
    rhi::SubmissionToken completion;
    const Status rendered = graph.Render(surface, target.Width, target.Height, completion);
    if (rendered != Status::Ready && rendered != Status::Pending)
    {
        qCritical() << "Raster submission failed" << static_cast<uint32>(rendered);
        return false;
    }
    for (const ExportRequest& request : requests)
    {
        if (SaveExport(device, graph, request, target) == false)
        {
            return false;
        }
    }
    return true;
}
} // namespace

bool raster_capture::SaveTexture(rhi::DeviceHandle device,
                                 rhi::TextureHandle texture,
                                 uint32 width,
                                 uint32 height,
                                 const QString& path)
{
    QImage image(static_cast<int32>(width), static_cast<int32>(height), QImage::Format_RGBA8888);
    rhi::LifetimeCapabilities limits;
    if (image.isNull() == true || rhi::GetLifetimeCapabilities(device, limits) != Status::Ready)
    {
        qCritical() << "Cannot allocate or query the readback for" << path << "Check available memory.";
        return false;
    }
    // RequestTextureReadback pads each staging row, even for a tightly packed destination.
    constexpr usize ALIGNMENT = 256;
    const usize pitch = static_cast<usize>(image.bytesPerLine());
    const usize stagingPitch = (pitch + ALIGNMENT - 1) / ALIGNMENT * ALIGNMENT;
    const usize capacity = limits.TransferBytes / stagingPitch;
    if (capacity == 0)
    {
        qCritical() << "Increase device TransferBytes to at least" << stagingPitch << "for" << path;
        return false;
    }
    for (uint32 y = 0; y < height;)
    {
        const uint32 rows = static_cast<uint32>(math::Min(capacity, static_cast<usize>(height - y)));
        rhi::ReadbackTicket ticket;
        const Status requested =
            rhi::RequestTextureReadback(device, texture, { .Y = y, .Width = width, .Height = rows }, pitch, ticket);
        if (requested != Status::Ready && requested != Status::Pending)
        {
            qCritical() << path << "readback failed at row" << y << "with status" << static_cast<uint32>(requested);
            return false;
        }
        const bool hasPixels = WaitFor(device, "readback", [&]() {
            return rhi::CopyReadback(device, ticket, image.scanLine(static_cast<int32>(y)), pitch * rows);
        });
        if (rhi::Release(device, ticket) != Status::Ready || hasPixels == false)
        {
            return false;
        }
        y += rows;
    }
    if (image.save(path) == false)
    {
        qCritical() << "Check write access to" << path;
        return false;
    }
    return true;
}

int main(int argc, char** argv)
{
    QString worldPath = QStringLiteral("cube.world.json");
    QString packagePath = QStringLiteral("graph.lurgrt");
    QVector<ExportRequest> requests{{QStringLiteral("Main/output"), QStringLiteral("capture.png")}};
    const bool shouldKeepAntialiasing = argc == 2 && qstrcmp(argv[1], "--keep-antialiasing") == 0;
    if (argc > 1 && shouldKeepAntialiasing == false)
    {
        if (argc < ARGUMENTS_BEFORE_EXPORTS + 2 || (argc - ARGUMENTS_BEFORE_EXPORTS) % 2 != 0)
        {
            qCritical()
                << "Usage: raster_capture [--keep-antialiasing | <world.json> <package.lurgrt> <export id> <png> "
                   "[<export id> <png>]...]";
            return 1;
        }
        worldPath = QString::fromLocal8Bit(argv[1]);
        packagePath = QString::fromLocal8Bit(argv[2]);
        requests.clear();
        for (int32 i = ARGUMENTS_BEFORE_EXPORTS; i < argc; i += 2)
        {
            requests.append({QString::fromLocal8Bit(argv[i]), QString::fromLocal8Bit(argv[i + 1])});
        }
    }
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    rhi::StartupInfo failure;
    if (rhi::CreateDevice({},
                          { .Width = DEVICE_WIDTH, .Height = DEVICE_HEIGHT },
                          description,
                          device,
                          surface,
                          &failure) != rhi::DeviceStatus::Ready)
    {
        qCritical() << "Portable raster unavailable, startup error" << static_cast<uint32>(failure.Error);
        return 1;
    }
    rhi::DeviceInfo information;
#if defined(LUDUS_PLATFORM_MACOS)
    constexpr rhi::Backend EXPECTED_BACKEND = rhi::Backend::Metal;
#else
    constexpr rhi::Backend EXPECTED_BACKEND = rhi::Backend::Vulkan;
#endif
    const bool hasBackend = rhi::GetDeviceInfo(device, information) == rhi::DeviceStatus::Ready &&
                            information.Startup.SelectedBackend == EXPECTED_BACKEND;
    qInfo() << "SDK raster adapter" << information.Adapter.Name.GetData();
    const bool hasCaptured =
        hasBackend == true &&
        Capture(device, surface, worldPath, packagePath, shouldKeepAntialiasing, Move(requests)) == true;
    rhi::Shutdown();
    return hasCaptured == true ? 0 : 1;
}
