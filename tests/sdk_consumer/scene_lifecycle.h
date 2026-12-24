#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/content/render_graph_format/scene_domains.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/renderer/scene_participation.hpp>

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
    renderer::ScenePassActivity Pane = renderer::ScenePassActivity::SkippedEmpty; ///< The opaque pass always clears.
    bool HasTriangle = false;                                                     ///< Otherwise only the background.
    Color Center{};                                                               ///< With HasTriangle.
};
inline constexpr foundation::usize STEP_COUNT = 7;
inline constexpr foundation::StaticArray<Step, STEP_COUNT> STEPS{{
    {"empty", 0, false, renderer::ScenePassActivity::SkippedEmpty, false, {}},
    {"add", 1, false, renderer::ScenePassActivity::SkippedEmpty, true, PLATE_COLOR},
    {"add pane", 2, false, renderer::ScenePassActivity::Encoded, true, BLENDED_COLOR},
    {"off camera", 2, true, renderer::ScenePassActivity::SkippedEmpty, false, {}},
    {"remove pane", 1, false, renderer::ScenePassActivity::SkippedEmpty, true, PLATE_COLOR},
    {"reinsert pane", 2, false, renderer::ScenePassActivity::Encoded, true, BLENDED_COLOR},
    {"remove all", 0, false, renderer::ScenePassActivity::SkippedEmpty, false, {}},
}};

/// Identity camera, or one shifted far enough in clip space that no member stays in view.
[[nodiscard]] inline renderer::ViewDescription MakeCamera(const Step& step) noexcept
{
    constexpr foundation::float32 AWAY_CLIP_OFFSET = 4;
    renderer::ViewDescription view;
    view.WorldToClip.Columns[3].X = step.IsAway == true ? AWAY_CLIP_OFFSET : 0;
    return view;
}
/// Whether a drawing extraction has the step's members and pass work.
[[nodiscard]] inline bool MatchesReport(const Step& step, const renderer::SceneParticipationReport& report) noexcept
{
    return report.Members == step.Members && report.PendingMembers == 0 && report.PassCount == PASS_COUNT &&
           report.MembersOutsideView == (step.IsAway == true ? step.Members : 0) &&
           report.Passes[OPAQUE_PASS].Activity == renderer::ScenePassActivity::Encoded &&
           report.Passes[PANE_PASS].Activity == step.Pane;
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
