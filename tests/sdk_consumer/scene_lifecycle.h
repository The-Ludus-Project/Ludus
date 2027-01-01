#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/content/render_graph_format/scene_domains.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/renderer/scene_participation.hpp>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/graphics/rhi/measurement.h>

#include <cinttypes>
#include <cstdio>

/// One World's edits over a prepared graph, with the members, pass work and pixels that every host must reproduce.
/// The installed runtime consumer and the Editor's preview test both run this table over rg2/scene_domains and the
/// shared triangle, so their plan, counts and pixels are compared through one owner.
namespace ludus::sdk_consumer::scene_lifecycle
{
namespace format = content::render_graph_format;
namespace renderer = graphics::renderer;
/// Plan passes of rg2/scene_domains: the first clears and draws opaque items, the second loads and blends panes.
inline constexpr foundation::uint32 OPAQUE_PASS = 0;
inline constexpr foundation::uint32 PANE_PASS = 1;
inline constexpr foundation::uint32 PASS_COUNT = 2;
/// Identities of the opaque plate and the half-transparent pane in front of it.
inline constexpr foundation::uint64 PLATE_ID = 1;
inline constexpr foundation::uint64 PANE_ID = 2;
inline constexpr foundation::usize MAX_MEMBERS = 2;
/// Mesh-to-world depth of the pair; conventional depth increases away from the camera.
inline constexpr foundation::float32 PLATE_DEPTH_OFFSET = .25F;
inline constexpr foundation::float32 PANE_DEPTH_OFFSET = -.125F;
inline constexpr foundation::usize CHANNEL_COUNT = 4;
/// Largest error of an RGBA8 UNORM code after one hardware blend.
inline constexpr foundation::int32 TOLERANCE_CODES = 1;
using Color = foundation::StaticArray<foundation::uint8, CHANNEL_COUNT>;
inline constexpr Color PLATE_COLOR{{0, 0, 255, 255}};
inline constexpr Color BLENDED_COLOR{{128, 0, 128, 255}};

/// State of the World after one edit, and what the graph must report and draw for it.
struct Step final
{
    const char* Name = "";
    foundation::uint32 Members = 0; ///< The plate when 1, the plate then the pane when 2.
    bool IsAway = false;            ///< The camera looks past every member.
    /// Skipped without a pane; one outside the view keeps its pass. The opaque pass always clears.
    renderer::ScenePassActivity Pane = renderer::ScenePassActivity::SkippedEmpty;
    bool HasTriangle = false; ///< Otherwise only the background.
    Color Center{};           ///< With HasTriangle.
    bool IsPaneOutside = false;
    bool IsMirrored = false;
    format::CameraTraversal Traversal = format::CameraTraversal::SharedGroups;
};
inline constexpr foundation::usize EDIT_COUNT = 9;
inline constexpr foundation::StaticArray<Step, EDIT_COUNT> EDITS{{
    {"empty", 0, false, renderer::ScenePassActivity::SkippedEmpty, false, {}},
    {"add", 1, false, renderer::ScenePassActivity::SkippedEmpty, true, PLATE_COLOR},
    {"add pane", 2, false, renderer::ScenePassActivity::Encoded, true, BLENDED_COLOR},
    {"move pane out", 2, false, renderer::ScenePassActivity::Encoded, true, PLATE_COLOR, true},
    {"mirror and return", 2, false, renderer::ScenePassActivity::Encoded, true, BLENDED_COLOR, false, true},
    {"off camera", 2, true, renderer::ScenePassActivity::Encoded, false, {}},
    {"remove pane", 1, false, renderer::ScenePassActivity::SkippedEmpty, true, PLATE_COLOR},
    {"reinsert pane", 2, false, renderer::ScenePassActivity::Encoded, true, BLENDED_COLOR},
    {"remove all", 0, false, renderer::ScenePassActivity::SkippedEmpty, false, {}},
}};

inline constexpr foundation::usize METHOD_COUNT = 3;
inline constexpr foundation::usize STEP_COUNT = METHOD_COUNT * EDIT_COUNT;
inline constexpr foundation::StaticArray<format::CameraTraversal, METHOD_COUNT> METHODS{
    format::CameraTraversal::FullScan,
    format::CameraTraversal::SharedGroups,
    format::CameraTraversal::Compact};
/// Every method sees identical edits in the same order.
inline constexpr foundation::StaticArray<Step, STEP_COUNT> STEPS = []() {
    foundation::StaticArray<Step, STEP_COUNT> steps{};
    foundation::usize index = 0;
    for (const format::CameraTraversal method : METHODS)
    {
        for (Step step : EDITS)
        {
            step.Traversal = method;
            steps[index++] = step;
        }
    }
    return steps;
}();

/// Pose the same moving pane in the Editor and the installed app.
[[nodiscard]] inline foundation::math::Affine3 MakePaneTransform(const Step& step) noexcept
{
    constexpr foundation::float32 OUTSIDE_X = 4;
    foundation::math::Affine3 transform;
    transform.Translation.Z = PANE_DEPTH_OFFSET;
    transform.Translation.X = step.IsPaneOutside == true ? OUTSIDE_X : 0;
    transform.Columns[0].X = step.IsMirrored == true ? -1 : 1;
    return transform;
}

/// Identity camera, or one shifted far enough in clip space that no member stays in view.
[[nodiscard]] inline renderer::ViewDescription MakeCamera(const Step& step) noexcept
{
    constexpr foundation::float32 AWAY_CLIP_OFFSET = 4;
    renderer::ViewDescription view;
    view.Preparation.Traversal = step.Traversal;
    view.ShouldMeasurePreparation = true;
    view.WorldToClip.Columns[3].X = step.IsAway == true ? AWAY_CLIP_OFFSET : 0;
    return view;
}
/// Whether a drawing extraction has the step's members and pass work.
[[nodiscard]] inline bool MatchesReport(const Step& step, const renderer::SceneParticipationReport& report) noexcept
{
    const foundation::uint32 outside = step.IsAway == true ? step.Members : (step.IsPaneOutside == true ? 1U : 0U);
    const renderer::CameraPreparationReport& plate = report.Passes[OPAQUE_PASS].Preparation;
    const renderer::CameraPreparationReport& pane = report.Passes[PANE_PASS].Preparation;
    return plate.Traversal == step.Traversal && pane.Traversal == step.Traversal &&
           plate.InputCount == (step.Members == 0 ? 0U : 1U) && pane.InputCount == (step.Members == 2 ? 1U : 0U) &&
           plate.Retained == (step.HasTriangle == true ? 1U : 0U) &&
           pane.Retained == (step.HasTriangle == true && step.Members == 2 && step.IsPaneOutside == false ? 1U : 0U) &&
           plate.HasOverflow == false && pane.HasOverflow == false && report.Members == step.Members &&
           report.PendingMembers == 0 && report.PassCount == PASS_COUNT && report.MembersOutsideView == outside &&
           report.Passes[OPAQUE_PASS].Activity == renderer::ScenePassActivity::Encoded &&
           report.Passes[PANE_PASS].Activity == step.Pane;
}
/// Print one completed frame outside the timed intervals. Negative GPU time means there was no device sample.
inline void ReportFrame(graphics::rhi::DeviceHandle device,
                        const Step& step,
                        const renderer::SceneParticipationReport& report,
                        bool isArmed) noexcept
{
    namespace rhi = graphics::rhi;
    rhi::GpuTiming timing;
    rhi::StorageUsage memory;
    const bool hasTiming = isArmed == true && rhi::GetGpuTiming(device, timing) == rhi::RasterStatus::Ready &&
                           timing.State == rhi::GpuTimingState::Available;
    const bool hasMemory = rhi::GetStorageUsage(device, memory) == rhi::RasterStatus::Ready;
    const renderer::CameraPreparationReport& plate = report.Passes[OPAQUE_PASS].Preparation;
    const renderer::CameraPreparationReport& pane = report.Passes[PANE_PASS].Preparation;
    std::fprintf(stderr,
                 "camera,%u,%s,%u,%u,%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%.0f,%" PRIu64 ",%zu,%u\n",
                 static_cast<foundation::uint32>(step.Traversal),
                 step.Name,
                 plate.InputCount + pane.InputCount,
                 plate.Retained + pane.Retained,
                 plate.SnapshotNanoseconds + pane.SnapshotNanoseconds,
                 plate.TraversalNanoseconds + pane.TraversalNanoseconds,
                 report.SubmissionNanoseconds,
                 hasTiming == true ? timing.DurationNanoseconds : -1,
                 hasMemory == true ? memory.PeakResourceBytes : 0,
                 hasMemory == true ? memory.PeakHostBytes : 0,
                 plate.BoundsTests + pane.BoundsTests);
}

/// Whether the plate's record of one role follows the Scene's declaration: opaque and transparent receivers, no
/// blockers and no reflected surfaces. Boundary is undeclared and stays unknown.
[[nodiscard]] inline bool MatchesPlate(const Step& step, const renderer::SceneParticipationRecord& record) noexcept
{
    if (record.Role == format::SceneRole::Receiver)
    {
        return record.IsDeclared == true && record.Status == renderer::SceneParticipation::Covered &&
               record.Pass == OPAQUE_PASS && record.IsOutsideView == step.IsAway;
    }
    if (record.Role == format::SceneRole::Boundary)
    {
        return record.IsDeclared == false && record.Status == renderer::SceneParticipation::Unknown;
    }
    return record.IsDeclared == true && record.Status == renderer::SceneParticipation::IntentionallyExcluded;
}
/// Whether a tightly packed RGBA8 image holds exactly the step's triangle over a uniform background.
[[nodiscard]] inline bool MatchesPixels(const Step& step,
                                        const foundation::uint8* pixels,
                                        foundation::usize width,
                                        foundation::usize height) noexcept
{
    // The shared triangle spans half the width and half the height. No edge crosses a pixel center.
    const foundation::usize expected = step.HasTriangle == true ? (width / 2) * (height / 2) / 2 : 0;
    foundation::usize covered = 0;
    for (foundation::usize pixel = 0; pixel < width * height; ++pixel)
    {
        bool isBackground = true;
        bool isTriangle = step.HasTriangle;
        for (foundation::usize channel = 0; channel < CHANNEL_COUNT; ++channel)
        {
            const foundation::uint8 code = pixels[pixel * CHANNEL_COUNT + channel];
            const foundation::int32 error =
                static_cast<foundation::int32>(code) - static_cast<foundation::int32>(step.Center[channel]);
            isBackground = isBackground == true && code == pixels[channel];
            isTriangle = isTriangle == true && error >= -TOLERANCE_CODES && error <= TOLERANCE_CODES;
        }
        covered += isTriangle == true ? 1 : 0;
        if (isTriangle == false && isBackground == false)
        {
            return false;
        }
    }
    return covered == expected;
}
} // namespace ludus::sdk_consumer::scene_lifecycle
