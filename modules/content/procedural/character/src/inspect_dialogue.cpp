#include "internal/human_face_model.h"
#include "internal/inspect_human.h"
#include <ludus/foundation/base/borrowed_view.hpp>

#include <ludus/content/content.h>
#include <ludus/content/procedural/character/human_dialogue.h>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/parsing/json.hpp>

#include <span>

namespace ludus::content::procedural::human
{
namespace
{
using foundation::parsing::JsonWriter;
constexpr foundation::logging::LogCategory DIALOGUE_LOG{"Dialogue"};
constexpr usize MAX_PREVIEW_BYTES = usize{16} * 1024 * 1024;

void WritePoint(const Vector3d& point, JsonWriter& inoutWriter) noexcept
{
    inoutWriter.Raw("[");
    inoutWriter.Number(point.X);
    inoutWriter.Raw(",");
    inoutWriter.Number(point.Y);
    inoutWriter.Raw(",");
    inoutWriter.Number(point.Z);
    inoutWriter.Raw("]");
}

void WriteFrame(const HumanDialoguePose& pose, JsonWriter& inoutWriter) noexcept
{
    inoutWriter.Raw("{\"points\":[");
    for (usize i = 0; i < pose.Points.GetSize(); ++i)
    {
        if (i != 0)
        {
            inoutWriter.Raw(",");
        }
        WritePoint(pose.Points[i], inoutWriter);
    }
    inoutWriter.Raw("],\"features\":{");
    for (usize i = 0; i < HUMAN_FACE_FEATURE_COUNT; ++i)
    {
        if (i != 0)
        {
            inoutWriter.Raw(",");
        }
        inoutWriter.String(GetFeatureName(i));
        inoutWriter.Raw(":");
        WritePoint(pose.Features[i], inoutWriter);
    }
    inoutWriter.Raw(",\"left-iris\":");
    WritePoint(pose.LeftIris, inoutWriter);
    inoutWriter.Raw(",\"right-iris\":");
    WritePoint(pose.RightIris, inoutWriter);
    inoutWriter.Raw(",\"left-brow\":");
    WritePoint(pose.LeftBrow, inoutWriter);
    inoutWriter.Raw(",\"right-brow\":");
    WritePoint(pose.RightBrow, inoutWriter);
    inoutWriter.Raw("},\"minimumTeethClearance\":");
    inoutWriter.Number(pose.Quality.MinimumTeethClearance);
    inoutWriter.Raw(",\"maximumTransitionStretch\":");
    inoutWriter.Number(pose.Quality.MaximumTransitionStretch);
    inoutWriter.Raw(",\"maximumSeamDisplacement\":");
    inoutWriter.Number(pose.Quality.MaximumSeamDisplacement);
    inoutWriter.Raw("}");
}
} // namespace

int InspectDialogue(const HumanFaceInputs& inputs,
                    const HumanFace& identity,
                    foundation::BorrowedView<const uint8> clip,
                    const char* outputPath) noexcept
{
    Bytes storage;
    if (storage.Resize(MAX_PREVIEW_BYTES) == false)
    {
        LUDUS_LOG_ERROR(DIALOGUE_LOG, "Free {} bytes for the preview and retry.", MAX_PREVIEW_BYTES);
        return 1;
    }
    JsonWriter writer(storage.Data());
    writer.Raw("{\"rate\":");
    writer.Integer(HUMAN_DIALOGUE_RATE);
    writer.Raw(",\"frames\":[");
    HumanDialoguePose pose;
    HumanFaceReport report;
    for (uint32 frame = 0; frame <= pose.LastFrame; ++frame)
    {
        if (TrySampleHumanDialogue(inputs, identity, clip, frame, pose, report) != GenerationStatus::Success)
        {
            if (report.Issue == HumanFaceIssue::UnknownExpression)
            {
                LUDUS_LOG_ERROR(DIALOGUE_LOG,
                                "Unsupported dialogue control '{}'. Use a track from poses/hesitation.json.",
                                report.FirstControl.View());
                return 1;
            }
            if (report.Issue == HumanFaceIssue::ExpressionOutOfRange)
            {
                LUDUS_LOG_ERROR(DIALOGUE_LOG,
                                "Set '{}' at frame {} to a value in [{}, {}] instead of {}.",
                                report.FirstControl.View(),
                                report.Element,
                                report.SupportedMinimum,
                                report.SupportedMaximum,
                                report.Value);
                return 1;
            }
            LUDUS_LOG_ERROR(
                DIALOGUE_LOG,
                "Cannot sample dialogue at frame {} (issue {}, control '{}', value {}, limit {}). "
                "Use mapping 1 on neutral-adult, check ordered keys and ranges against poses/hesitation.json, "
                "or reduce the pose toward neutral.",
                frame,
                static_cast<uint32>(report.Issue),
                report.FirstControl.View(),
                report.Value,
                report.Limit);
            return 1;
        }
        if (frame != 0)
        {
            writer.Raw(",");
        }
        WriteFrame(pose, writer);
    }
    writer.Raw("]}");
    std::span<const uint8> written;
    if (writer.Finish(written) != foundation::parsing::ParseStatus::Ok ||
        SaveFile(".", outputPath, written, nullptr) != Status::Ok)
    {
        LUDUS_LOG_ERROR(DIALOGUE_LOG,
                        "Cannot save {}. Choose an unused relative path in a writable directory "
                        "or shorten the clip to fit {} bytes.",
                        outputPath,
                        MAX_PREVIEW_BYTES);
        return 1;
    }
    return 0;
}
} // namespace ludus::content::procedural::human
