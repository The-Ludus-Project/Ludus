// What a body and a face let a person change, and the values two recipes resolve to. No surface is published here.
// Contract: docs/architecture/human-character-generation.md#shape-a-human-in-world.

#include <ludus/content/procedural/character/human_shape_choice.h>

#include "internal/human_face_model.h"

namespace ludus::content::procedural
{
using foundation::Array;
using foundation::Move;

namespace
{
[[nodiscard]] bool TryList(const Array<human::BodyControl>& controls,
                           usize count,
                           const foundation::float64* values,
                           Array<HumanShapeControl>& outControls) noexcept
{
    for (usize i = 0; i < count; ++i)
    {
        const human::BodyControl& control = controls[i];
        if (outControls.TryAdd({control.Id, control.Minimum, control.Maximum, values[i], {}}) == false)
        {
            return false;
        }
    }
    return true;
}
} // namespace

GenerationStatus TryReadHumanShapeControls(const HumanFaceInputs& inputs,
                                           HumanShapeControls& outControls,
                                           HumanFaceReport& outReport) noexcept
{
    HumanFaceReport report;
    human::FaceInputs parsed;
    GenerationStatus status = human::TryReadFacePlan(inputs, parsed, report);
    if (status == GenerationStatus::Success)
    {
        HumanShapeControls controls;
        const human::BodyRequest& body = parsed.Body;
        const usize bodyCount = parsed.HasBody == true ? body.Model.Controls.GetSize() : 0;
        if (TryList(body.Model.Controls, bodyCount, body.Values.GetData(), controls.Body) == true &&
            TryList(parsed.Model.Controls, parsed.Model.IdentityCount, parsed.Identity.GetData(), controls.Face) ==
                true)
        {
            for (usize i = 0; i < body.Recipe.RequestCount; ++i)
            {
                const usize measurement = body.Recipe.Requests[i].Measurement;
                human::SetReportId(human::GetMeasurementName(measurement),
                                   controls.Body[body.Model.Calibration[measurement]].Measurement);
            }
            outControls = Move(controls);
        }
        else
        {
            status = GenerationStatus::OutOfMemory;
        }
    }
    outReport = report;
    return status;
}
} // namespace ludus::content::procedural
