#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/content/render_graph_format/plan.h>
#include <ludus/content/render_graph_format/scene_domains.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/geometry.hpp>
#include <ludus/graphics/renderer/camera_candidates.hpp>

/// @file
/// Whether and how a World member takes part in each role of a graph's scene passes: seen by the camera, blocking
/// light, hit by reflected paths, or diffracting. The Scene node declares the intended classes per role, each pass
/// declares what it serves, and RenderGraph compares both with the members of one extraction.
/// docs/development/render-graph-scene-shaders.md, "Declare scene domains per role", owns the rules.
namespace ludus::graphics::renderer
{
/// Which extraction of a RenderGraph a participation query reads.
enum class SceneExtraction : foundation::uint8
{
    Drawing, ///< The extraction the graph draws now; pending and refused updates leave it unchanged.
    Latest,  ///< The extraction of the latest Update, whether it was accepted, is still pending or was refused.
};
/// How one member takes part in one role.
enum class SceneParticipation : foundation::uint8
{
    Covered,               ///< A pass declares that it serves the member's class in this role.
    IntentionallyExcluded, ///< The Scene leaves the class out of this role, or the World excludes the member.
    Unsupported,           ///< The role needs the member and no pass can serve it.
    Conflicting,           ///< The Scene excludes the class and a pass includes it, or the member's identity repeats.
    Unknown,               ///< No declaration establishes whether a pass serves the class.
    Pending,               ///< The member's content is still streaming, so no pass has it yet.
};
/// Number of SceneParticipation values.
inline constexpr foundation::usize SCENE_PARTICIPATION_COUNT = 6;
/// Pass index of a record that names no pass.
inline constexpr foundation::uint32 NO_SCENE_PASS = ~foundation::uint32{0};
/// Participation of one member in one role.
struct SceneParticipationRecord final
{
    foundation::uint64 SourceId = 0; ///< Item, surface, voxel, field or pending member id.
    content::render_graph_format::SceneRole Role = content::render_graph_format::SceneRole::Receiver; ///< Queried role.
    content::render_graph_format::SceneClass Class = content::render_graph_format::SceneClass::Opaque; ///< Its class.
    SceneParticipation Status = SceneParticipation::Unknown;                                           ///< Outcome.
    /// Plan index of the pass that serves, conflicts with or may use the member; NO_SCENE_PASS when none does.
    foundation::uint32 Pass = NO_SCENE_PASS;
    /// The Scene declares this role. An undeclared role has no intent to compare the passes with.
    bool IsDeclared = false;
    /// Covered by an approximation, such as a shadow map's texels, instead of exact per-ray or per-pixel tests.
    bool IsApproximate = false;
    /// The member's bounds lie outside every camera of the graph. Culling skips it as a receiver; blockers and hit
    /// surfaces stay in shadow maps and ray scenes. Always false without finite bounds.
    bool IsOutsideView = false;
    bool HasBounds = false;                ///< Whether BoundsWorld contains a finite extent for this extraction.
    foundation::math::Aabb3 BoundsWorld{}; ///< Extracted world-space bounds in metres, valid with HasBounds.
    CameraPreparationReport Preparation{}; ///< Drawing raster pass totals for a receiver, otherwise empty.
};
/// What the latest encoded frame did with one pass.
enum class ScenePassActivity : foundation::uint8
{
    NotEncoded, ///< No frame of this extraction reached the pass yet.
    Encoded,    ///< The pass was recorded, including passes that only clear.
    /// Skipped: no member draws in it and skipping keeps every attachment as the pass would have left it.
    SkippedEmpty,
};
/// Reason for keeping or skipping one operation in the latest encoded frame.
enum class ScenePassDecision : foundation::uint8
{
    NotEvaluated,     ///< No encoded frame for this extraction.
    Disabled,         ///< Unpruned comparison requested.
    ObservableEffect, ///< The operation clears, filters, transports light or has other possible effects.
    Unproved,         ///< The service or a member's participation cannot be established.
    Missing,          ///< A required member is unsupported or has conflicting ownership.
    Loading,          ///< A member of the served class is pending.
    Participating,    ///< A member participates before camera culling.
    Excluded,         ///< All members of the served class are explicitly excluded. The pass is skipped.
    Empty,            ///< No member of the served class exists. The pass is skipped.
};
/// Scene role service and latest work of one plan pass.
struct ScenePassReport final
{
    foundation::uint32 Service = 0; ///< Service word (scene_domains.h); zero in image operations.
    foundation::uint32 Members = 0; ///< Members the pass serves in at least one role, before culling.
    ScenePassDecision Decision = ScenePassDecision::NotEvaluated; ///< Reason for the recorded activity.
    ScenePassActivity Activity = ScenePassActivity::NotEncoded;   ///< Outcome in the latest encoded frame.
    CameraPreparationReport Preparation{}; ///< Published raster selection only. Empty on other passes.
};
/// Members of one extraction by role and outcome, with the work of each pass.
struct SceneParticipationReport final
{
    foundation::uint64 SceneRevision = 0; ///< Revision passed to Update; zero without an extraction.
    foundation::uint32 Intent = 0;        ///< Intent word (scene_domains.h); zero when the Scene declares nothing.
    foundation::uint32 Members = 0;       ///< Members with content: items and analytic surfaces.
    foundation::uint32 PendingMembers =
        0; ///< Members still streaming. Zero members and none pending is an empty World.
    foundation::uint32 MembersOutsideView = 0; ///< Members with content outside every camera.
    /// Number of members per SceneRole, then per SceneParticipation.
    foundation::StaticArray<foundation::StaticArray<foundation::uint32, SCENE_PARTICIPATION_COUNT>,
                            content::render_graph_format::SCENE_ROLE_COUNT>
        Counts{};
    /// One entry per plan pass; PassCount are valid. Activities stay NotEncoded for SceneExtraction::Latest until it
    /// draws.
    foundation::StaticArray<ScenePassReport, content::render_graph_format::MAX_PASSES> Passes{};
    foundation::uint32 SkippedPasses = 0; ///< Logical operations omitted before recording or merging.
    foundation::uint32 PassCount = 0;     ///< Number of valid Passes entries.
    /// CPU time from PrepareEncoding through the last single-call Render submission on camera zero's request.
    /// Zero before submission, on deferred close or when measurement is disabled. Excludes readback.
    foundation::uint64 SubmissionNanoseconds = 0;
};
} // namespace ludus::graphics::renderer
