#include "internal/world_virtual_detector.h"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <limits>

namespace ludus::editor
{
using namespace foundation;
namespace renderer = graphics::renderer;
namespace
{
constexpr usize WINDOW_CORNERS = 4;

/// Read an integer field, or zero, which the detector's admission refuses.
uint32 ReadCount(const QJsonObject& values, const QString& key)
{
    const float64 value = values.value(key).toDouble();
    return value >= 1 && value <= static_cast<float64>(std::numeric_limits<uint32>::max()) ? static_cast<uint32>(value)
                                                                                           : 0;
}
float32 ReadLength(const QJsonObject& values, const QString& key)
{
    return static_cast<float32>(values.value(key).toDouble());
}
} // namespace

QString GetVirtualDetectorComponentId()
{
    return QStringLiteral("virtualDetector");
}

QString GetDetectorResponseName(renderer::VirtualDetectorResponse response)
{
    return response == renderer::VirtualDetectorResponse::LinearXV1 ? QStringLiteral("linearXV1")
                                                                    : QStringLiteral("uniformV1");
}

bool ReadDetectorResponse(const QString& name, renderer::VirtualDetectorResponse& outResponse)
{
    for (const renderer::VirtualDetectorResponse response :
         {renderer::VirtualDetectorResponse::UniformV1, renderer::VirtualDetectorResponse::LinearXV1})
    {
        if (name == GetDetectorResponseName(response))
        {
            outResponse = response;
            return true;
        }
    }
    return false;
}

bool ReadWorldVirtualDetector(const QJsonObject& values,
                              const math::TransformTRS& placement,
                              uint64 sourceId,
                              renderer::VirtualDetector& outDetector,
                              QString& outError)
{
    renderer::VirtualDetector detector;
    detector.SourceId = sourceId;
    detector.CenterWorld = placement.Translation;
    if (math::TryNormalize(math::Rotate(placement.Rotation, {1, 0, 0}), detector.AxisXWorld) !=
            math::MathStatus::Success ||
        math::TryNormalize(math::Rotate(placement.Rotation, {0, 1, 0}), detector.AxisYWorld) !=
            math::MathStatus::Success)
    {
        outError = QStringLiteral("Use finite rotations for the Virtual Detector's Transform.");
        return false;
    }
    detector.WidthWorld = ReadLength(values, QStringLiteral("width")) * placement.Scale.X;
    detector.HeightWorld = ReadLength(values, QStringLiteral("height")) * placement.Scale.Y;
    detector.Columns = ReadCount(values, QStringLiteral("columns"));
    detector.Rows = ReadCount(values, QStringLiteral("rows"));
    detector.FootprintSamples = ReadCount(values, QStringLiteral("footprint"));
    if (values.contains(QStringLiteral("response")) == true &&
        ReadDetectorResponse(values.value(QStringLiteral("response")).toString(), detector.Response) == false)
    {
        outError = QString::fromUtf8(renderer::DescribeVirtualDetectorError(renderer::VirtualDetectorError::Response));
        return false;
    }
    detector.WavelengthWorld = ReadLength(values, QStringLiteral("wavelength"));
    detector.Geometry = values.value(QStringLiteral("geometry")).toString() == QStringLiteral("blockOnly")
                            ? renderer::VirtualDetectorGeometry::BlockOnly
                            : renderer::VirtualDetectorGeometry::Reject;
    const renderer::VirtualDetectorError problem = renderer::ValidateVirtualDetector(detector);
    if (problem != renderer::VirtualDetectorError::None)
    {
        outError = QString::fromUtf8(renderer::DescribeVirtualDetectorError(problem));
        return false;
    }
    outDetector = detector;
    return true;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): width, then height, as in VirtualDetector.
bool AppendVirtualDetectorOutline(float32 windowWidth,
                                  float32 windowHeight,
                                  const math::Affine3& windowToWorld,
                                  const math::Matrix4& worldToClip,
                                  Array<SilhouetteSegment>& inoutSegments)
{
    const math::Matrix4 localToClip = worldToClip * math::ToMatrix4(windowToWorld);
    const float32 halfWidth = 0.5F * windowWidth;
    const float32 halfHeight = 0.5F * windowHeight;
    const StaticArray<math::Vector4, WINDOW_CORNERS> corners{{
        localToClip * math::Vector4{-halfWidth, -halfHeight, 0, 1},
        localToClip * math::Vector4{halfWidth, -halfHeight, 0, 1},
        localToClip * math::Vector4{halfWidth, halfHeight, 0, 1},
        localToClip * math::Vector4{-halfWidth, halfHeight, 0, 1},
    }};
    for (usize corner = 0; corner < WINDOW_CORNERS; ++corner)
    {
        if (inoutSegments.TryAdd({corners[corner], corners[(corner + 1) % WINDOW_CORNERS]}) == false)
        {
            return false;
        }
    }
    const math::Vector4 centerClip = localToClip * math::Vector4{0, 0, 0, 1};
    return inoutSegments.TryAdd({centerClip, localToClip * math::Vector4{halfWidth, 0, 0, 1}}) == true &&
           inoutSegments.TryAdd({centerClip, localToClip * math::Vector4{0, 0, halfWidth, 1}}) == true &&
           inoutSegments.TryAdd({localToClip * math::Vector4{0, -halfHeight, 0, 1},
                                 localToClip * math::Vector4{0, halfHeight, 0, 1}}) == true;
}
} // namespace ludus::editor
