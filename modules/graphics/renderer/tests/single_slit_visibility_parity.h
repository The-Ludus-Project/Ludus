#pragma once

// GPU-vs-CPU parity runner for the single-slit visibility fix and both UTD legs (issue 3943).
// Executes raw_named.lusl (LUSL0561), fixed_named.lusl (actual luslc quick fix), handwritten_named.lusl,
// UTD edge-leg visibility and occlusion isolation, numerical offset phase invariance, and explicit query
// failure semantics against the real shipped tests/scenes/diffraction/single-slit.luscene.json scene.

#include "../src/internal/scene_edge_hit.h"
#include "render_graph_record_run.h"
#include "single_slit_cases.luslh"
#include "single_slit_visibility_scene.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/renderer/render_graph_activation.hpp>
#include <ludus/graphics/renderer/scene_shader_layout.h>
#include <ludus/graphics/rhi/device.h>

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <iostream>
#include <new>
#include <string_view>

namespace ludus::graphics::renderer::testing
{
struct SingleSlitDirectRecord final
{
    foundation::StaticArray<foundation::uint32, 4> Identity{};
    foundation::StaticArray<foundation::float32, 4> HitPosition{};
};
struct SingleSlitUtdRecord final
{
    foundation::StaticArray<foundation::uint32, 4> Legs{};
    foundation::StaticArray<foundation::uint32, 4> Status{};
    foundation::StaticArray<foundation::uint32, 4> Failure{};
    foundation::StaticArray<foundation::uint32, 4> Flags{};
    foundation::StaticArray<foundation::float32, 4> LeftField{};
    foundation::StaticArray<foundation::float32, 4> RightField{};
    foundation::StaticArray<foundation::float32, 4> PowerAndReceiver{};
    foundation::StaticArray<foundation::float32, 4> LeftPoint{};
    foundation::StaticArray<foundation::float32, 4> RightPoint{};
};
struct SingleSlitOffsetRecord final
{
    foundation::StaticArray<foundation::uint32, 4> Result{};
    foundation::StaticArray<foundation::float32, 4> FieldAndPower{};
    foundation::StaticArray<foundation::float32, 4> PhaseAndPoint{};
};
struct SingleSlitFailureRecord final
{
    foundation::StaticArray<foundation::uint32, 4> Result{};
    foundation::StaticArray<foundation::uint32, 4> Meta{};
};

inline constexpr foundation::uint64 SINGLE_SLIT_SCENE_REVISION = (foundation::uint64{7} << 32) | 11;
inline constexpr foundation::uint32 SINGLE_SLIT_REVISION_HIGH_SHIFT = 32;
inline constexpr foundation::usize SINGLE_SLIT_FAILURE_CASE_COUNT = 8;

/// Minimal runner supporting a perspective camera matching single-slit.luscene.json.
class SingleSlitRun final
{
public:
    SingleSlitRun() = default;
    SingleSlitRun(const SingleSlitRun&) = delete;
    SingleSlitRun& operator=(const SingleSlitRun&) = delete;

    void Open(const RecordPackage& location)
    {
        rhi::WindowInfo window;
        window.Width = SINGLE_SLIT_WIDTH;
        window.Height = SINGLE_SLIT_HEIGHT;
        rhi::DeviceDescription description;
        description.Required.PortableRaster = true;
        description.Storage.ResourcesPerGraph = VISIBILITY_GRAPH_RESOURCE_CAPACITY;
        description.Preferred.RayQueries = location.IsNative;
        rhi::StartupInfo failure;
        rhi::DeviceStatus started = rhi::CreateDevice({}, window, description, mDevice, mSurface, &failure);
        const foundation::uint64 beginning = foundation::time::NowTicks();
        while (started == rhi::DeviceStatus::Pending &&
               foundation::time::NowTicks() - beginning < RECORD_RUN_TIMEOUT_NANOSECONDS)
        {
            WaitForRecordGpu();
            rhi::DeviceInfo information;
            started = rhi::GetDeviceInfo(mDevice, information);
            failure = information.Startup;
        }
        if (started != rhi::DeviceStatus::Ready && failure.Error == rhi::StartupError::AdapterUnavailable)
        {
            FAIL("Single-slit parity requires a GPU adapter");
        }
        REQUIRE(started == rhi::DeviceStatus::Ready);

        rhi::RayCapabilities capabilities;
        if (location.IsNative == true &&
            rhi::GetRayCapabilities(mDevice, capabilities) == rhi::RasterStatus::Unsupported)
        {
            SKIP("[capability-unavailable:inline-ray-queries] Hardware raytracing is unavailable; the NativeQuery "
                 "configuration cannot run");
        }
        mPackage = LoadRecordPackage(location);
        RenderGraphPrograms* programsOrNull = new (std::nothrow) RenderGraphPrograms(
            mPackage->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment()));
        const foundation::core::UniquePtr<RenderGraphPrograms> programs{programsOrNull};
        REQUIRE(programs.Get() != nullptr);
        finishGraph(mGraph.Initialize(mDevice, mPackage->GetPlan(), *programs));
    }

    struct BufferRef final
    {
        foundation::usize PassOrdinal = 0;
        foundation::usize Slot = 0;
    };

    [[nodiscard]] foundation::uint32 FindBufferResource(const BufferRef& reference) const
    {
        const RenderGraphPlan plan = mPackage->GetPlan();
        foundation::usize remaining = reference.PassOrdinal;
        for (foundation::usize pass = 0; pass < plan.Passes.GetSize(); ++pass)
        {
            if (plan.Passes[pass].Buffer0 == content::render_graph_format::ABSENT)
            {
                continue;
            }
            if (remaining == 0)
            {
                return reference.Slot == 0 ? plan.Passes[pass].Buffer0 : plan.Passes[pass].Buffer1;
            }
            --remaining;
        }
        return RECORD_RUN_NO_RESOURCE;
    }

    void Draw(const SingleSlitScene& scene, foundation::uint64 revision)
    {
        foundation::StaticArray<ViewDescription, 1> cameras{{scene.Camera}};
        RenderGraphReport report;
        finishGraph(mGraph.Update(scene.GetMeshes(),
                                  scene.GetItems(),
                                  {cameras.GetData(), cameras.GetSize()},
                                  revision,
                                  RenderGraphCoveragePolicy::RejectIncomplete,
                                  report,
                                  &scene.Inputs));
        rhi::SubmissionToken completion;
        REQUIRE(mGraph.Render(mSurface, SINGLE_SLIT_WIDTH, SINGLE_SLIT_HEIGHT, completion) == rhi::RasterStatus::Ready);
        const rhi::RasterStatus status = AwaitRecordStatus(rhi::GetStatus(mDevice, completion), [this, &completion] {
            return rhi::GetStatus(mDevice, completion);
        });
        REQUIRE(status == rhi::RasterStatus::Ready);
    }

    template <typename Record>
    void Read(foundation::uint32 resource, foundation::BorrowedView<Record> outRecords)
    {
        REQUIRE(resource != RECORD_RUN_NO_RESOURCE);
        rhi::BufferHandle buffer;
        foundation::usize bufferBytes = 0;
        REQUIRE(mGraph.GetPersistentBuffer(resource, buffer, bufferBytes) == rhi::RasterStatus::Ready);
        const foundation::usize readBytes = sizeof(Record) * outRecords.GetSize();
        REQUIRE(bufferBytes >= readBytes);
        rhi::ReadbackTicket ticket;
        const rhi::RasterStatus status =
            AwaitRecordStatus(rhi::RequestBufferReadback(mDevice, buffer, 0, readBytes, ticket), [this, &ticket] {
                static_cast<void>(rhi::PollLifetime(mDevice));
                return rhi::GetStatus(mDevice, ticket);
            });
        REQUIRE(status == rhi::RasterStatus::Ready);
        REQUIRE(rhi::CopyReadback(mDevice,
                                  ticket,
                                  reinterpret_cast<foundation::uint8*>(outRecords.GetDataOrNull()),
                                  readBytes) == rhi::RasterStatus::Ready);
        REQUIRE(rhi::Release(mDevice, ticket) == rhi::RasterStatus::Ready);
    }

private:
    void finishGraph(rhi::RasterStatus status)
    {
        status = AwaitRecordStatus(status, [this] {
            static_cast<void>(rhi::PollLifetime(mDevice));
            return mGraph.Poll();
        });
        CAPTURE(mGraph.GetLastFailureStage());
        REQUIRE(status == rhi::RasterStatus::Ready);
    }

    RecordRhiGuard mSession;
    rhi::DeviceHandle mDevice{};
    rhi::SurfaceHandle mSurface{};
    foundation::core::UniquePtr<RenderGraphPackage> mPackage;
    RenderGraph mGraph;
};

[[nodiscard]] inline foundation::float64 WrapAngleDifference(foundation::float64 first,
                                                             foundation::float64 second) noexcept
{
    constexpr foundation::float64 PI = 3.14159265358979323846;
    foundation::float64 difference = first - second;
    while (difference > PI)
    {
        difference -= 2.0 * PI;
    }
    while (difference < -PI)
    {
        difference += 2.0 * PI;
    }
    return foundation::math::Abs(difference);
}

inline void CheckSingleSlitVisibilityParity(const RecordPackage& location, std::string_view label)
{
    SingleSlitRun run;
    run.Open(location);

    // Buffer-writing compute passes execute in graph order: raw, fixed, handwritten, utd, checks.
    const foundation::uint32 rawResource = run.FindBufferResource({ .PassOrdinal = 0, .Slot = 0 });
    const foundation::uint32 fixedResource = run.FindBufferResource({ .PassOrdinal = 1, .Slot = 0 });
    const foundation::uint32 handwrittenResource = run.FindBufferResource({ .PassOrdinal = 2, .Slot = 0 });
    const foundation::uint32 utdResource = run.FindBufferResource({ .PassOrdinal = 3, .Slot = 0 });
    const foundation::uint32 offsetResource = run.FindBufferResource({ .PassOrdinal = 4, .Slot = 0 });
    const foundation::uint32 failureResource = run.FindBufferResource({ .PassOrdinal = 4, .Slot = 1 });

    // Run unoccluded first, then each independent single-leg occlusion.
    for (foundation::usize occlusionIndex = 0; occlusionIndex < SINGLE_SLIT_OCCLUSION_COUNT; ++occlusionIndex)
    {
        const SingleSlitOcclusion occlusion = static_cast<SingleSlitOcclusion>(occlusionIndex);
        const std::string_view occlusionName = GetSingleSlitOcclusionName(occlusion);
        CAPTURE(label, occlusionName);

        const SingleSlitScene scene{occlusion};
        const foundation::core::UniquePtr<internal::ReferenceJob> job = scene.BuildReferenceScene();
        const foundation::uint64 revision = SINGLE_SLIT_SCENE_REVISION + occlusionIndex;
        const internal::EdgeHitGeneration generation{{
            static_cast<foundation::uint32>(revision),
            static_cast<foundation::uint32>(revision >> SINGLE_SLIT_REVISION_HIGH_SHIFT),
        }};

        run.Draw(scene, revision);

        foundation::StaticArray<SingleSlitDirectRecord, SINGLE_SLIT_WIDTH> rawRecords{};
        foundation::StaticArray<SingleSlitDirectRecord, SINGLE_SLIT_WIDTH> fixedRecords{};
        foundation::StaticArray<SingleSlitDirectRecord, SINGLE_SLIT_WIDTH> handwrittenRecords{};
        foundation::StaticArray<SingleSlitUtdRecord, SINGLE_SLIT_WIDTH> utdRecords{};
        run.Read<SingleSlitDirectRecord>(rawResource, {rawRecords.GetData(), rawRecords.GetSize()});
        run.Read<SingleSlitDirectRecord>(fixedResource, {fixedRecords.GetData(), fixedRecords.GetSize()});
        run.Read<SingleSlitDirectRecord>(handwrittenResource,
                                         {handwrittenRecords.GetData(), handwrittenRecords.GetSize()});
        run.Read<SingleSlitUtdRecord>(utdResource, {utdRecords.GetData(), utdRecords.GetSize()});

        if (occlusion == SingleSlitOcclusion::None)
        {
            foundation::uint32 rawSelfHits = 0;
            foundation::uint32 checkedLit = 0;
            foundation::uint32 checkedShadow = 0;
            bool hasShadowDiffraction = false;
            for (foundation::usize column = 0; column < SINGLE_SLIT_WIDTH; ++column)
            {
                const SingleSlitDirectRecord& raw = rawRecords[column];
                const SingleSlitDirectRecord& fixed = fixedRecords[column];
                const SingleSlitDirectRecord& handwritten = handwrittenRecords[column];
                CAPTURE(column);

                REQUIRE(fixed.Identity[0] == SINGLE_SLIT_QUERY_SURFACE);
                REQUIRE(handwritten.Identity[0] == SINGLE_SLIT_QUERY_SURFACE);
                CHECK(fixed.Identity[1] == handwritten.Identity[1]);
                CHECK(fixed.Identity[2] == handwritten.Identity[2]);
                CHECK(fixed.Identity[3] == 1);
                CHECK(handwritten.Identity[3] == 1);

                const foundation::float32 hitX = fixed.HitPosition[0];
                const foundation::float64 absX = static_cast<foundation::float64>(foundation::math::Abs(hitX));
                const bool isFarLit = absX <= SINGLE_SLIT_SHADOW_BOUNDARY_X_WORLD - SINGLE_SLIT_BOUNDARY_MARGIN_WORLD;
                const bool isFarShadow =
                    absX >= SINGLE_SLIT_SHADOW_BOUNDARY_X_WORLD + SINGLE_SLIT_BOUNDARY_MARGIN_WORLD;
                if (isFarLit == true)
                {
                    ++checkedLit;
                    CHECK(fixed.Identity[1] == SINGLE_SLIT_QUERY_MISS);
                    CHECK(handwritten.Identity[1] == SINGLE_SLIT_QUERY_MISS);
                    if (raw.Identity[1] == SINGLE_SLIT_QUERY_SURFACE)
                    {
                        ++rawSelfHits;
                    }
                }
                else if (isFarShadow == true)
                {
                    ++checkedShadow;
                    CHECK(fixed.Identity[1] == SINGLE_SLIT_QUERY_SURFACE);
                    CHECK(handwritten.Identity[1] == SINGLE_SLIT_QUERY_SURFACE);
                }

                // Compare every leg, complex field, and linear power with the CPU oracle.
                const SingleSlitUtdRecord& utd = utdRecords[column];
                const foundation::math::Vector3 receiverWorld{utd.PowerAndReceiver[1],
                                                              utd.PowerAndReceiver[2],
                                                              utd.PowerAndReceiver[3]};
                const SingleSlitOracleResult expected =
                    EvaluateSingleSlitOracle(job->Scene, generation, scene.LightPositionWorld, receiverWorld);
                REQUIRE(utd.Status[1] == SINGLE_SLIT_QUERY_SURFACE);
                CHECK(utd.Failure[0] == (expected.HasFailed == true ? 1U : 0U));
                CHECK(utd.Failure[2] == 1);
                CHECK(utd.Legs[0] == expected.DirectQuery);
                CHECK(utd.Status[2] == static_cast<foundation::uint32>(expected.LeftMakeStatus));
                CHECK(utd.Status[3] == static_cast<foundation::uint32>(expected.RightMakeStatus));
                CHECK(utd.Legs[1] == expected.LeftIncidentQuery);
                CHECK(utd.Legs[2] == expected.LeftSensorQuery);
                CHECK(utd.Legs[3] == expected.RightIncidentQuery);
                CHECK(utd.Status[0] == expected.RightSensorQuery);
                CHECK(foundation::math::Abs(static_cast<foundation::float64>(utd.LeftField[0]) -
                                            expected.LeftField.Real) < SINGLE_SLIT_FIELD_TOLERANCE);
                CHECK(foundation::math::Abs(static_cast<foundation::float64>(utd.LeftField[1]) -
                                            expected.LeftField.Imaginary) < SINGLE_SLIT_FIELD_TOLERANCE);
                CHECK(foundation::math::Abs(static_cast<foundation::float64>(utd.RightField[0]) -
                                            expected.RightField.Real) < SINGLE_SLIT_FIELD_TOLERANCE);
                CHECK(foundation::math::Abs(static_cast<foundation::float64>(utd.RightField[1]) -
                                            expected.RightField.Imaginary) < SINGLE_SLIT_FIELD_TOLERANCE);
                CHECK(foundation::math::Abs(static_cast<foundation::float64>(utd.RightField[2]) -
                                            expected.TotalField.Real) < SINGLE_SLIT_FIELD_TOLERANCE);
                CHECK(foundation::math::Abs(static_cast<foundation::float64>(utd.RightField[3]) -
                                            expected.TotalField.Imaginary) < SINGLE_SLIT_FIELD_TOLERANCE);
                CHECK(foundation::math::Abs(static_cast<foundation::float64>(utd.PowerAndReceiver[0]) -
                                            expected.TotalPower) < SINGLE_SLIT_POWER_TOLERANCE);

                if (isFarShadow == true &&
                    static_cast<foundation::float64>(utd.PowerAndReceiver[0]) >= SINGLE_SLIT_SHADOW_MIN_POWER)
                {
                    hasShadowDiffraction = true;
                }
            }
            CHECK(checkedLit > 0);
            CHECK(checkedShadow > 0);
            CHECK(hasShadowDiffraction == true);
            std::cout << "[single-slit][" << label << "] raw lit-strip self-hits: " << rawSelfHits << " / "
                      << checkedLit << "\n";

            // Numerical offset invariance at fixed geometry on the unoccluded scene.
            foundation::StaticArray<SingleSlitOffsetRecord, SINGLE_SLIT_TOTAL_OFFSET_RECORDS> offsetRecords{};
            run.Read<SingleSlitOffsetRecord>(offsetResource, {offsetRecords.GetData(), offsetRecords.GetSize()});
            const foundation::usize centerColumn = SINGLE_SLIT_WIDTH / 2;
            const foundation::StaticArray<foundation::usize, 3> probeColumns{{
                centerColumn - 8,
                centerColumn,
                centerColumn + 8,
            }};
            for (const foundation::usize column : probeColumns)
            {
                const SingleSlitOffsetRecord& base = offsetRecords[column];
                REQUIRE(base.Result[3] == 0);
                for (foundation::usize variant = 1; variant < SINGLE_SLIT_OFFSET_VARIANT_COUNT; ++variant)
                {
                    const SingleSlitOffsetRecord& shifted = offsetRecords[variant * SINGLE_SLIT_WIDTH + column];
                    CAPTURE(column, variant, shifted.FieldAndPower[3], shifted.PhaseAndPoint[3]);
                    CHECK(shifted.Result[0] == base.Result[0]);
                    CHECK(shifted.Result[1] == base.Result[1]);
                    CHECK(shifted.Result[2] == base.Result[2]);
                    CHECK(shifted.Result[3] == 0);
                    CHECK(shifted.PhaseAndPoint[3] >= shifted.FieldAndPower[3] * 0.9F);
                    CHECK(foundation::math::Abs(static_cast<foundation::float64>(shifted.FieldAndPower[0]) -
                                                static_cast<foundation::float64>(base.FieldAndPower[0])) <
                          SINGLE_SLIT_OFFSET_PHASE_TOLERANCE_RADIANS);
                    CHECK(foundation::math::Abs(static_cast<foundation::float64>(shifted.FieldAndPower[1]) -
                                                static_cast<foundation::float64>(base.FieldAndPower[1])) <
                          SINGLE_SLIT_OFFSET_PHASE_TOLERANCE_RADIANS);
                    CHECK(foundation::math::Abs(static_cast<foundation::float64>(shifted.FieldAndPower[2]) -
                                                static_cast<foundation::float64>(base.FieldAndPower[2])) <
                          SINGLE_SLIT_OFFSET_PHASE_TOLERANCE_RADIANS);
                    CHECK(WrapAngleDifference(static_cast<foundation::float64>(shifted.PhaseAndPoint[0]),
                                              static_cast<foundation::float64>(base.PhaseAndPoint[0])) <
                          SINGLE_SLIT_OFFSET_PHASE_TOLERANCE_RADIANS);
                }
            }

            // Explicit query failure semantics (budget exhausted, stale, cleared, pre-failed).
            foundation::StaticArray<SingleSlitFailureRecord, SINGLE_SLIT_FAILURE_CASE_COUNT> failureRecords{};
            run.Read<SingleSlitFailureRecord>(failureResource, {failureRecords.GetData(), failureRecords.GetSize()});
            for (foundation::usize index = 0; index < SINGLE_SLIT_FAILURE_CASE_COUNT; ++index)
            {
                const SingleSlitFailureRecord& failure = failureRecords[index];
                CAPTURE(index);
                CHECK(failure.Meta[0] == index + 1);
                CHECK(failure.Meta[1] == SINGLE_SLIT_QUERY_SURFACE);
                CHECK(failure.Meta[2] == static_cast<foundation::uint32>(internal::EdgeHitStatus::Ready));
                CHECK(failure.Result[0] == SINGLE_SLIT_QUERY_FAILURE);
                CHECK(failure.Result[2] == 1);
                CHECK(failure.Result[3] == SINGLE_SLIT_BUDGET_FAILURE_QUERY_COUNT);
            }
            CHECK(failureRecords[3].Result[1] == LUDUS_SCENE_FAILURE_HIT_RECORD);
            CHECK(failureRecords[4].Result[1] == LUDUS_SCENE_FAILURE_HIT_RECORD);
            CHECK(failureRecords[5].Result[1] == LUDUS_SCENE_FAILURE_INVALID_ARGUMENT);
            CHECK(failureRecords[6].Result[1] == LUDUS_SCENE_FAILURE_INVALID_ARGUMENT);
            CHECK(failureRecords[7].Result[1] == 32);
        }
        else
        {
            // Center wall columns: prove the targeted leg (and ONLY that leg) flips to Surface and
            // only the surviving admitted terms contribute to the total complex field and power.
            const foundation::usize centerColumn = SINGLE_SLIT_WIDTH / 2;
            const SingleSlitUtdRecord& utd = utdRecords[centerColumn];
            const foundation::math::Vector3 receiverWorld{utd.PowerAndReceiver[1],
                                                          utd.PowerAndReceiver[2],
                                                          utd.PowerAndReceiver[3]};
            const SingleSlitOracleResult expected =
                EvaluateSingleSlitOracle(job->Scene, generation, scene.LightPositionWorld, receiverWorld);
            REQUIRE(utd.Failure[0] == 0);
            CHECK(foundation::math::Abs(static_cast<foundation::float64>(receiverWorld.Z) - SINGLE_SLIT_WALL_Z_WORLD) <
                  SINGLE_SLIT_FIELD_TOLERANCE);
            CHECK(utd.Legs[0] == expected.DirectQuery);
            CHECK(utd.Legs[1] == expected.LeftIncidentQuery);
            CHECK(utd.Legs[2] == expected.LeftSensorQuery);
            CHECK(utd.Legs[3] == expected.RightIncidentQuery);
            CHECK(utd.Status[0] == expected.RightSensorQuery);

            const bool isDirectExpected = occlusion == SingleSlitOcclusion::DirectOnly ? false : true;
            const bool isLeftIncidentExpected = occlusion == SingleSlitOcclusion::LeftIncident ? false : true;
            const bool isLeftSensorExpected = occlusion == SingleSlitOcclusion::LeftSensor ? false : true;
            const bool isRightIncidentExpected = occlusion == SingleSlitOcclusion::RightIncident ? false : true;
            const bool isRightSensorExpected = occlusion == SingleSlitOcclusion::RightSensor ? false : true;

            CHECK((utd.Legs[0] == SINGLE_SLIT_QUERY_MISS) == isDirectExpected);
            CHECK((utd.Legs[1] == SINGLE_SLIT_QUERY_MISS) == isLeftIncidentExpected);
            CHECK((utd.Legs[2] == SINGLE_SLIT_QUERY_MISS) == isLeftSensorExpected);
            CHECK((utd.Legs[3] == SINGLE_SLIT_QUERY_MISS) == isRightIncidentExpected);
            CHECK((utd.Status[0] == SINGLE_SLIT_QUERY_MISS) == isRightSensorExpected);

            CHECK(foundation::math::Abs(static_cast<foundation::float64>(utd.RightField[2]) -
                                        expected.TotalField.Real) < SINGLE_SLIT_FIELD_TOLERANCE);
            CHECK(foundation::math::Abs(static_cast<foundation::float64>(utd.RightField[3]) -
                                        expected.TotalField.Imaginary) < SINGLE_SLIT_FIELD_TOLERANCE);
            CHECK(foundation::math::Abs(static_cast<foundation::float64>(utd.PowerAndReceiver[0]) -
                                        expected.TotalPower) < SINGLE_SLIT_POWER_TOLERANCE);
            if (occlusion == SingleSlitOcclusion::DirectOnly)
            {
                // Ballistic path removed, both diffracted legs still survive with nonzero power.
                CHECK(utd.PowerAndReceiver[0] > 0.0F);
            }
        }
    }
}
} // namespace ludus::graphics::renderer::testing
