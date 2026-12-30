#include "assembly/collar_world.h"

#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <ludus/content/garment_format/collar.h>

#include <catch2/catch_test_macros.hpp>

#include <initializer_list>
#include <limits>

namespace
{
using namespace ludus;
using namespace world_demo::collar;
using namespace content::garment_format;
using namespace foundation::math;

TEST_CASE("Storm collar fits both boundaries and preserves its accepted cook on rejection", "[collar][procedural]")
{
    GenerationByteWriter bytes;
    CollarPlayback player;
    CHECK(player.TryStep(EvaluateReach(1)) == false);
    for (const uint32 width : {MIN_WIDTH, MAX_WIDTH})
    {
        for (const uint32 drop : {MIN_DROP, MAX_DROP})
        {
            CollarPattern pattern = MakeStormCollar();
            pattern.Ease = 0;
            pattern.Shoulder = width;
            pattern.Lining.Span = width;
            pattern.Shell.Span = width;
            pattern.Lining.Drop = drop;
            pattern.Shell.Drop = drop;
            REQUIRE(TryCookCollar(pattern, bytes) == CollarIssue::None);
            REQUIRE(player.TryLoad(bytes.GetBytes()) == true);
            CHECK(player.GetFit().Width == width);
            CHECK(player.GetFit().Drop == drop);
            CHECK(player.GetFit().Seam == pattern.Lining.Seam);
            CHECK(player.GetFrame().Shell.GetFirst() == player.GetFrame().Lining.GetFirst());
            CHECK(Abs(player.GetFrame().Shell[SIDE - 1].X - player.GetFrame().Shell[0].X -
                      static_cast<float64>(width) / MM_PER_METRE) < 1e-12);
            CollarMesh mesh;
            CHECK(TryPreviewReach(BENT_TICK, CollarLevel::Dynamic, player, mesh) == true);
        }
    }
    const GenerationDigest accepted = bytes.ComputeDigest();
    CollarPattern pattern = MakeStormCollar();
    pattern.Shell.IsReversed = false;
    CHECK(TryCookCollar(pattern, bytes) == CollarIssue::Pairing);
    pattern = MakeStormCollar();
    ++pattern.Shell.Seam;
    CHECK(TryCookCollar(pattern, bytes) == CollarIssue::Pairing);
    pattern = MakeStormCollar();
    ++pattern.Shell.Span;
    CHECK(TryCookCollar(pattern, bytes) == CollarIssue::Fit);
    pattern = MakeStormCollar();
    pattern.Shoulder = std::numeric_limits<uint32>::max();
    CHECK(TryCookCollar(pattern, bytes) == CollarIssue::Fit);
    pattern = MakeStormCollar();
    pattern.Stiffness = 0;
    CHECK(TryCookCollar(pattern, bytes) == CollarIssue::Material);
    pattern = MakeStormCollar();
    pattern.Offset = -2;
    pattern.PlacementBudget = 4;
    CHECK(TryCookCollar(pattern, bytes) == CollarIssue::Placement);
    CHECK(bytes.ComputeDigest() == accepted);
    pattern.PlacementBudget = 5;
    REQUIRE(TryCookCollar(pattern, bytes) == CollarIssue::None);
    const GenerationDigest repaired = bytes.ComputeDigest();
    pattern.Offset = THICKNESS;
    pattern.PlacementBudget = 0;
    REQUIRE(TryCookCollar(pattern, bytes) == CollarIssue::None);
    CHECK(bytes.ComputeDigest() == repaired);
    REQUIRE(player.TryLoad(bytes.GetBytes()) == true);
    CHECK(player.GetFrame().Lining[SIDE / 2].Z == 0.003);
}

TEST_CASE("A failed collar reload or interval leaves the accepted state and bindings intact", "[collar][procedural]")
{
    CollarPlayback player;
    GenerationByteWriter bytes;
    REQUIRE(TryCookCollar(MakeStormCollar(), bytes) == CollarIssue::None);
    REQUIRE(player.TryLoad(bytes.GetBytes()) == true);
    CollarMesh mesh;
    REQUIRE(TryPreviewReach(BENT_TICK, CollarLevel::Dynamic, player, mesh) == true);
    const CollarPlayback accepted = player;
    const CollarBinding button{player.GetAsset(), player.GetFit().Shell, 0.5, 0.125};
    for (usize size = 0; size < bytes.GetBytes().GetSize(); ++size)
    {
        REQUIRE(player.TryLoad({bytes.GetBytes().GetDataOrNull(), size}) == false);
    }
    foundation::StaticArray<uint8, PAYLOAD_BYTES + GENERATION_DIGEST_BYTES> corrupt{};
    for (usize i = 0; i < corrupt.GetSize(); ++i)
    {
        corrupt[i] = bytes.GetBytes()[i];
    }
    // A legal header edit with a stale digest must fail, as must a correctly
    // digested asset with a closed intersection inside the free panel.
    corrupt[2 * sizeof(uint32)] ^= 1;
    CHECK(player.TryLoad(corrupt) == false);
    corrupt[2 * sizeof(uint32)] ^= 1;
    const usize centre = POINTS / 2;
    const usize shellDepth = (HEADER_WORDS + 2 * centre + 1) * sizeof(uint32);
    corrupt[shellDepth] = 1;
    const GenerationDigest digest = ComputeGenerationDigest({corrupt.GetData(), PAYLOAD_BYTES});
    for (usize i = 0; i < GENERATION_DIGEST_BYTES; ++i)
    {
        corrupt[PAYLOAD_BYTES + i] = digest.Data[i];
    }
    CHECK(player.TryLoad(corrupt) == false);
    const float64 invalid = std::numeric_limits<float64>::quiet_NaN();
    CHECK(player.TryReset({0, invalid}, CollarLevel::Bound) == false);
    CollarStep step = EvaluateReach(1);
    step.Sweeps = 0;
    CHECK(player.TryStep(step) == false);
    step = EvaluateReach(1);
    step.Pressure = invalid;
    CHECK(player.TryStep(step) == false);
    step = EvaluateReach(1);
    step.Pose.Forward = -0.24;
    CHECK(player.TryStep(step) == false);
    CHECK(player.GetFrame().Shell == accepted.GetFrame().Shell);
    CollarSample sample;
    REQUIRE(player.TrySample(button, sample) == true);
    CHECK(sample.Position == mesh.Shell[BUTTON].Position);
    CHECK(player.TrySample({button.Asset, 0, 0, 0}, sample) == false);
    CHECK(player.TrySample({button.Asset, button.Panel, invalid, 0}, sample) == false);
    CollarPattern changed = MakeStormCollar();
    ++changed.Offset;
    REQUIRE(TryCookCollar(changed, bytes) == CollarIssue::None);
    REQUIRE(player.TryLoad(bytes.GetBytes()) == true);
    CHECK(player.TrySample(button, sample) == false);
    CHECK(sample.Position == mesh.Shell[BUTTON].Position);
}

TEST_CASE("Both pattern triangles, button and trim follow the simulated shell", "[collar][procedural]")
{
    GenerationByteWriter bytes;
    REQUIRE(TryCookCollar(MakeStormCollar(), bytes) == CollarIssue::None);
    CollarPlayback player;
    REQUIRE(player.TryLoad(bytes.GetBytes()) == true);
    CollarMesh mesh;
    for (uint32 tick = 1; tick <= REACH_TICKS; ++tick)
    {
        REQUIRE(player.TryStep(EvaluateReach(tick)) == true);
        REQUIRE(TryPublishMesh(player, mesh) == true);
        const CollarGrid& grid = player.GetFrame().Shell;
        for (usize i = 0; i < POINTS; ++i)
        {
            const usize index = 2 * (i / SIDE * RENDER_SIDE + i % SIDE);
            CHECK(Distance(mesh.Shell[index].Position, grid[i]) < 1e-12);
        }
        for (usize i = 0; i < SIDE; ++i)
        {
            const usize bottom = POINTS - SIDE + i;
            const Vector3d midpoint = (grid[bottom] + grid[bottom - SIDE]) * 0.5;
            CHECK(Distance(mesh.Shell[TRIM + 2 * i].Position, midpoint) < 1e-12);
        }
        for (const float64 t : {0.25, 0.75})
        {
            CollarSample sample;
            REQUIRE(player.TrySample({player.GetAsset(), player.GetFit().Shell, t / (SIDE - 1), t / (SIDE - 1)},
                                     sample) == true);
            const Vector3d midpoint = (grid[1] + grid[SIDE]) * 0.5;
            const Vector3d corner = grid[t < 0.5 ? 0 : SIDE + 1];
            CHECK(Distance(sample.Position, (midpoint + corner) * 0.5) < 1e-12);
            CHECK(Abs(Length(sample.Normal) - 1) < 1e-12);
            CHECK(Abs(Dot(sample.Normal, grid[1] - grid[SIDE])) < 1e-12);
            CHECK(sample.Normal.Z > 0);
        }
    }
}

TEST_CASE("One coarse sweep catches layer crossing and preserves the near miss", "[collar][procedural]")
{
    GenerationByteWriter bytes;
    CollarPlayback player;
    REQUIRE(TryCookCollar(MakeStormCollar(), bytes) == CollarIssue::None);
    REQUIRE(player.TryLoad(bytes.GetBytes()) == true);
    CollarStep sweep;
    sweep.Seconds = 1.0 / 30;
    REQUIRE(player.TryStep(sweep) == true);
    CHECK(player.GetFrame().FoldContacts == 0);
    sweep.Pressure = -60;
    for (uint32 repeat = 0; repeat < 2; ++repeat)
    {
        REQUIRE(player.TryReset({}, CollarLevel::Dynamic) == true);
        REQUIRE(player.TryStep(sweep) == true);
        CHECK(player.GetFrame().FoldContacts == POINTS - SIDE);
        // Solve the first moving row independently in acceleration units. Only the previous
        // column moves before its neighbour in this single sweep. The last corner moves furthest.
        float64 trial = 0;
        for (usize column = 0; column < SIDE; ++column)
        {
            const float64 neighbours = column == 0 || column == SIDE - 1 ? 3.0 : 4.0;
            trial = (60 + 180 * trial) / (30 * 30 + 18 * 30 + 720 + neighbours * 180);
        }
        CHECK(trial > 0.020);
        CHECK(Abs(player.GetFrame().FirstTouch - (0.005 - 0.003) / trial) < 1e-10);
        for (usize i = SIDE; i < POINTS; ++i)
        {
            CHECK(Abs(player.GetFrame().Shell[i].Z - player.GetFrame().Lining[i].Z - 0.003) < 1e-12);
        }
    }
}

TEST_CASE("Body projection does not advance the unconstrained layer touch", "[collar][procedural]")
{
    GenerationByteWriter bytes;
    CollarPlayback player;
    REQUIRE(TryCookCollar(MakeStormCollar(), bytes) == CollarIssue::None);
    REQUIRE(player.TryLoad(bytes.GetBytes()) == true);
    CollarStep step;
    step.Seconds = 1.0 / 30;
    step.Pose.Forward = 0.020;
    // Both unconstrained panels translate equally, preserving their 5–20 mm gap.
    REQUIRE(player.TryStep(step) == true);
    CHECK(player.GetFrame().BodyContacts > 0);
    CHECK(player.GetFrame().FoldContacts > 0);
    CHECK(player.GetFrame().FirstTouch == 1);
    // The projected pose now starts in contact even when the shell moves away.
    step.Pressure = 60;
    REQUIRE(player.TryStep(step) == true);
    CHECK(player.GetFrame().FirstTouch == 0);
}
} // namespace
