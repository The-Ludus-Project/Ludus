#include "internal/world_static_groom.h"

#include "internal/render_scene.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/math/queries.hpp>
#include <ludus/foundation/memory/allocation_domain.hpp>
#include <ludus/foundation/memory/shared_ptr.hpp>
#include <ludus/foundation/parsing/json.hpp>
#include <ludus/gameplay/camera/evaluation.hpp>

#include <QJsonDocument>

namespace ludus::editor
{
using namespace foundation;
namespace cook = content::scene_cook;
namespace camera = gameplay::camera;

bool ParseWorldGroom(const QJsonObject& member, cook::StaticGroomSettings& outSettings, QString& outError)
{
    const QByteArray bytes = QJsonDocument(member).toJson(QJsonDocument::Compact);
    parsing::JsonDocument document;
    parsing::ParseError error;
    if (document.Read({bytes.constData(), static_cast<usize>(bytes.size())}, error) != parsing::ParseStatus::Ok ||
        cook::ReadStaticGroomSettings(document.Root(), outSettings) == false)
    {
        outError = QStringLiteral("Invalid staticGroom. Set source to a project-relative PBRT file, absorption and "
                                  "backlight to nonnegative RGB triples with a nonzero backlight, and camera to "
                                  "an eye triple, positive span and 0 < near < far in metres.");
        return false;
    }
    return true;
}

bool AttachWorldGroom(const cook::StaticGroomSettings& settings,
                      const QByteArray& source,
                      RenderScene& inoutScene,
                      QString& outError)
{
    SharedPtr<PreviewGroom> groom;
    if (TryMakeShared<PreviewGroom>(GetSystemAllocationDomain(), groom) != OwnershipStatus::Ok)
    {
        outError = QStringLiteral("Could not allocate the static groom. Free memory and reload the World.");
        return false;
    }
    const cook::GroomStatus result =
        cook::CookStaticGroom({reinterpret_cast<const uint8*>(source.constData()), static_cast<usize>(source.size())},
                              groom->Spans);
    if (result != cook::GroomStatus::Ready)
    {
        if (result == cook::GroomStatus::CapacityExceeded)
        {
            outError = QStringLiteral("Static groom exceeds the 1 GiB geometry profile. Reduce the include to at most "
                                      "%1 strands, %2 controls per strand and %3 total spans, then reload the World.")
                           .arg(cook::MAX_GROOM_STRANDS)
                           .arg(cook::MAX_GROOM_CONTROLS)
                           .arg(cook::MAX_GROOM_SPANS);
        }
        else if (result == cook::GroomStatus::OutOfMemory)
        {
            outError = QStringLiteral("Could not reserve the groom spans. Free memory or reduce the strand count.");
        }
        else
        {
            outError = QStringLiteral("Invalid groom %1. Supply only cylindrical cubic B-spline shapes with at least "
                                      "four finite points and one positive width per strand.")
                           .arg(QString::fromUtf8(settings.Source.Data));
        }
        return false;
    }
    groom->Settings = settings;
    groom->BoundsWorld = math::EmptyAabb3();
    for (const geometry::StrandSpan& span : groom->Spans)
    {
        const float32 radius = span.StartRadiusWorld;
        const math::Vector3 extent{radius, radius, radius};
        for (const math::Vector3 pointWorld : span.CurveWorld.Control)
        {
            groom->BoundsWorld = math::Merge(groom->BoundsWorld, {pointWorld - extent, pointWorld + extent});
        }
    }
    camera::CameraRigDefinition definition;
    definition.Pose.Position = {static_cast<float64>(settings.EyeWorld.X),
                                static_cast<float64>(settings.EyeWorld.Y),
                                static_cast<float64>(settings.EyeWorld.Z)};
    definition.Lens.Projection = camera::CameraProjection::OrthographicFinite;
    definition.Lens.VerticalSpan = settings.VerticalSpan;
    definition.Lens.NearPlane = settings.NearPlane;
    definition.Lens.FarPlane = settings.FarPlane;
    PreviewCamera rig;
    rig.Id = QStringLiteral("staticGroom.camera");
    rig.Name = QStringLiteral("Static groom");
    if (camera::TryEvaluateCamera(definition, {}, nullptr, rig.Sample, &rig.Trace) != camera::CameraStatus::Success)
    {
        outError = QStringLiteral("Invalid static groom camera. Set a finite orthographic span and clipping range.");
        return false;
    }
    inoutScene.DefaultCamera = static_cast<int32>(inoutScene.Cameras.size());
    inoutScene.Cameras.append(rig);
    inoutScene.GroomOrNull = Move(groom);
    return true;
}
} // namespace ludus::editor
