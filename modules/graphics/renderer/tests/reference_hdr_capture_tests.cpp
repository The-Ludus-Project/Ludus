#include "../src/internal/reference_hdr_format.h"
#include "reference_hdr_check.h"
#include "reference_trace_session.h"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/projection.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/reference.hpp>
#include <ludus/graphics/renderer/renderer.hpp>
#include <ludus/graphics/rhi/raster.h>

#include <catch2/catch_test_macros.hpp>

#include <string>

using namespace ludus::foundation;
namespace math = ludus::foundation::math;
namespace rr = ludus::graphics::renderer;
namespace internal = ludus::graphics::renderer::internal;
using rr::test::CheckReferenceHdr;
using rr::test::GetSettingName;
using rr::test::MakeQuadItem;
using rr::test::Rt1TraceSession;
using S = ludus::graphics::rhi::RasterStatus;

namespace
{
constexpr uint32 WIDTH = 4;
constexpr uint32 HEIGHT = 3;
/// Not a power of two, so that a mean rounds and the file must round it as CopyReferencePixels does.
constexpr uint32 TARGET_SAMPLES = 3;
constexpr uint32 ROULETTE_DEPTH = 2;
/// Needs all 64 bits of its field.
constexpr uint64 SEED = 0xFEDCBA9876543210;
constexpr float32 SECONDARY_DISTANCE_WORLD = 100;
constexpr float32 WAVELENGTH_WORLD = 5.5e-7F;
constexpr uint64 RECEIVER_ID = 1;
constexpr uint64 EMITTER_ID = 2;

constexpr StaticArray<rr::ReferenceOpticalConnection, 4> CONNECTIONS{
    rr::ReferenceOpticalConnection::AngularSpectrum,
    rr::ReferenceOpticalConnection::UtdEdgeDiffraction,
    rr::ReferenceOpticalConnection::FraunhoferEdgeDiffraction,
    rr::ReferenceOpticalConnection::UtdMultipleEdgeDiffraction};
constexpr StaticArray<rr::ReferenceOpticalSpectrum, 2> SPECTRA{rr::ReferenceOpticalSpectrum::Monochromatic,
                                                               rr::ReferenceOpticalSpectrum::Visible};
constexpr StaticArray<rr::ReferenceOpticalPathSampling, 3> PATH_SAMPLINGS{
    rr::ReferenceOpticalPathSampling::CameraSubpaths,
    rr::ReferenceOpticalPathSampling::Bidirectional,
    rr::ReferenceOpticalPathSampling::BidirectionalLightSubpaths};
constexpr StaticArray<rr::ReferenceOpticalLightSampling, 2> LIGHT_SAMPLINGS{
    rr::ReferenceOpticalLightSampling::Classical,
    rr::ReferenceOpticalLightSampling::WaveTerms};
constexpr StaticArray<rr::ReferenceOpticalPolarization, 2> POLARIZATIONS{
    rr::ReferenceOpticalPolarization::Scalar,
    rr::ReferenceOpticalPolarization::Polarimetric};
constexpr StaticArray<rr::ReferenceOpticalEdgeBoundary, 2> EDGE_BOUNDARIES{
    rr::ReferenceOpticalEdgeBoundary::Absorbing,
    rr::ReferenceOpticalEdgeBoundary::Conducting};

/// A closed tetrahedron with outward normals, entered before the receiver.
constexpr usize MEDIUM_CORNER_COUNT = 12;
constexpr StaticArray<math::Vector3, MEDIUM_CORNER_COUNT> MEDIUM_CORNERS_WORLD{math::Vector3{-4, -4, .3F},
                                                                               math::Vector3{0, 4, .3F},
                                                                               math::Vector3{4, -4, .3F},
                                                                               math::Vector3{-4, -4, .3F},
                                                                               math::Vector3{4, -4, .3F},
                                                                               math::Vector3{0, 0, 4},
                                                                               math::Vector3{4, -4, .3F},
                                                                               math::Vector3{0, 4, .3F},
                                                                               math::Vector3{0, 0, 4},
                                                                               math::Vector3{0, 4, .3F},
                                                                               math::Vector3{-4, -4, .3F},
                                                                               math::Vector3{0, 0, 4}};

struct HdrFixture final
{
    Rt1TraceSession Session;
    rr::Snapshot Snapshot{};
    rr::ReferenceMediumDescription Medium{};

    HdrFixture()
    {
        const rr::MaterialVersion receiver = Session.CreateDiffuseMaterial({.8F, .5F, .2F});
        const rr::MaterialVersion emitter = Session.CreateEmissiveMaterial({3, 5, 7});
        // The emitter covers one corner of the image, so records differ and a transposed or flipped copy fails.
        const StaticArray<rr::SceneItem, 2> items{
            MakeQuadItem(Session.QuadMesh, receiver, {0, 0, .5F}, RECEIVER_ID),
            MakeQuadItem(Session.QuadMesh, emitter, {.75F, .75F, .2F}, EMITTER_ID, {.25F, .25F, 1})};
        REQUIRE(Session.Renderer.CreateSnapshot(items.GetData(), items.GetSize(), Snapshot) == S::Ready);
        Medium.BoundaryCornersWorld = {MEDIUM_CORNERS_WORLD.GetData(), MEDIUM_CORNERS_WORLD.GetSize()};
        Medium.AbsorptionPerWorld = {.5F, 1, 2};
        Medium.ScatteringPerWorld = {.25F, .5F, 1};
        Medium.Phase = rr::ReferenceMediumPhase::Rayleigh;
    }

    [[nodiscard]] rr::ReferenceCaptureDescription MakeDescription(bool hasMedium) const noexcept
    {
        rr::ReferenceCaptureDescription description;
        description.OrthographicCamera = true;
        description.Width = WIDTH;
        description.Height = HEIGHT;
        description.TargetSamples = TARGET_SAMPLES;
        description.MaxDepth = 2;
        description.RouletteDepth = ROULETTE_DEPTH;
        description.Seed = SEED;
        description.SecondaryDistance = SECONDARY_DISTANCE_WORLD;
        description.Environment = {2, 3, 4};
        description.MediumOrNull = hasMedium == true ? &Medium : nullptr;
        return description;
    }

    /// Require BeginReferenceCapture and the flag rules to agree, and check the files of an admitted capture.
    /// @return True when the capture was admitted.
    bool CheckAdmission(const rr::ReferenceCaptureDescription& description, const std::string& name)
    {
        CAPTURE(name);
        const uint32 completeFlags = internal::ComputeReferenceHdrFlags(description,
                                                                        rr::ReferenceTraversal::CpuOracle,
                                                                        true,
                                                                        description.MediumOrNull != nullptr);
        rr::ReferenceCapture capture;
        const S begun = Session.Renderer.BeginReferenceCapture(Snapshot, description, capture);
        const bool isAdmitted = begun == S::Ready || begun == S::Pending;
        if (isAdmitted == false)
        {
            CHECK((begun == S::InvalidDescription || begun == S::Unsupported));
        }
        CHECK(isAdmitted == internal::AreReferenceHdrFlagsValid(completeFlags));
        if (isAdmitted == false)
        {
            return false;
        }
        // Stop once some pixels have samples: the tile holds fewer pixels than the image.
        rr::ReferenceCaptureInfo info;
        for (usize step = 0; step < rr::test::MAX_CAPTURE_STEPS && info.CommittedSamples == 0; ++step)
        {
            REQUIRE(Session.Renderer.AdvanceReferenceCapture(capture) == S::Pending);
            REQUIRE(Session.Renderer.GetReferenceCaptureInfo(capture, info) == S::Ready);
        }
        REQUIRE(info.CommittedSamples > 0);
        REQUIRE(info.Complete == false);
        CheckReferenceHdr(Session.Renderer, capture, description, name + ".partial");
        Session.FinishCapture(capture);
        CheckReferenceHdr(Session.Renderer, capture, description, name + ".complete");
        REQUIRE(Session.Renderer.Release(capture) == S::Ready);
        return true;
    }
};
} // namespace

// scripts/python/check_reference_hdr.py runs this case with LUDUS_REFERENCE_HDR_DIRECTORY set and decodes the files
// with the offline tools. Without the variable the case still checks admission, flags and pixel records.
TEST_CASE("LUHDR01 flags record every optical combination that a capture admits", "[renderer][rt1][reference-hdr]")
{
    HdrFixture fixture;
    for (const bool hasMedium : {false, true})
    {
        const std::string suffix = hasMedium == true ? ".medium" : ".vacuum";
        const rr::ReferenceCaptureDescription geometric = fixture.MakeDescription(hasMedium);
        CHECK(fixture.CheckAdmission(geometric, "geometric" + suffix) == true);
        for (const rr::ReferenceOpticalConnection connection : CONNECTIONS)
        {
            for (const rr::ReferenceOpticalSpectrum spectrum : SPECTRA)
            {
                for (const rr::ReferenceOpticalPathSampling path : PATH_SAMPLINGS)
                {
                    for (const rr::ReferenceOpticalLightSampling light : LIGHT_SAMPLINGS)
                    {
                        for (const rr::ReferenceOpticalPolarization polarization : POLARIZATIONS)
                        {
                            for (const rr::ReferenceOpticalEdgeBoundary edge : EDGE_BOUNDARIES)
                            {
                                rr::ReferenceCaptureDescription description = geometric;
                                description.OpticalConnection = connection;
                                description.OpticalSpectrum = spectrum;
                                description.OpticalPathSampling = path;
                                description.OpticalLightSampling = light;
                                description.OpticalPolarization = polarization;
                                description.OpticalEdgeBoundary = edge;
                                const std::string name = std::string(GetSettingName(connection)) + "." +
                                                         GetSettingName(spectrum) + "." + GetSettingName(path) + "." +
                                                         GetSettingName(light) + "." + GetSettingName(polarization) +
                                                         "." + GetSettingName(edge) + suffix;
                                description.OpticalWavelengthWorld = WAVELENGTH_WORLD;
                                static_cast<void>(fixture.CheckAdmission(description, name));
                                // Without a wavelength only the geometric defaults remain a valid request.
                                description.OpticalWavelengthWorld = 0;
                                const bool isGeometric =
                                    internal::ComputeReferenceHdrFlags(description,
                                                                       rr::ReferenceTraversal::CpuOracle,
                                                                       true,
                                                                       hasMedium) ==
                                    internal::ComputeReferenceHdrFlags(geometric,
                                                                       rr::ReferenceTraversal::CpuOracle,
                                                                       true,
                                                                       hasMedium);
                                CHECK(fixture.CheckAdmission(description, "geometric control") == isGeometric);
                            }
                        }
                    }
                }
            }
        }
    }
}

TEST_CASE("LUHDR01 flags name both explicit traversals and reject unknown bits", "[renderer][rt1][reference-hdr]")
{
    HdrFixture fixture;
    rr::ReferenceCaptureDescription description = fixture.MakeDescription(false);
    description.OpticalWavelengthWorld = WAVELENGTH_WORLD;
    description.OpticalConnection = rr::ReferenceOpticalConnection::UtdMultipleEdgeDiffraction;
    const uint32 cpu = internal::ComputeReferenceHdrFlags(description, rr::ReferenceTraversal::CpuOracle, true, false);
    const uint32 gpu = internal::ComputeReferenceHdrFlags(description, rr::ReferenceTraversal::GpuCompute, true, false);
    const uint32 native =
        internal::ComputeReferenceHdrFlags(description, rr::ReferenceTraversal::NativeQueries, true, false);
    CHECK((cpu ^ gpu) == (internal::HDR_CPU_ORACLE_FLAG | internal::HDR_GPU_COMPUTE_FLAG));
    CHECK(internal::AreReferenceHdrFlagsValid(cpu) == true);
    CHECK(internal::AreReferenceHdrFlagsValid(gpu) == true);
    // Native queries have no optical transport, and one file has one traversal.
    CHECK(internal::AreReferenceHdrFlagsValid(native) == false);
    CHECK(internal::AreReferenceHdrFlagsValid(cpu | gpu) == false);
    // Flags fill the word from bit zero, so the first unknown bit follows the last rule.
    constexpr uint32 UNKNOWN_FLAG = uint32{1} << internal::REFERENCE_HDR_FLAG_COUNT;
    CHECK(internal::AreReferenceHdrFlagsValid(cpu | UNKNOWN_FLAG) == false);
    // Optical captures and resampled light sampling exclude each other.
    description.LightSampling = rr::ReferenceLightSampling::ResampledFormFactor;
    CHECK(fixture.CheckAdmission(description, "resampled optical") == false);
    description.OpticalWavelengthWorld = 0;
    description.OpticalConnection = rr::ReferenceOpticalConnection::AngularSpectrum;
    CHECK(fixture.CheckAdmission(description, "resampled geometric") == true);
    // An infinite far plane belongs to a reverse-Z perspective camera.
    description.InfiniteFar = true;
    CHECK(fixture.CheckAdmission(description, "infinite orthographic") == false);
}

TEST_CASE("LUHDR01 files record a thin lens and refuse it on an orthographic camera", "[renderer][rt1][reference-hdr]")
{
    HdrFixture fixture;
    constexpr float32 APERTURE_WORLD = 0.3F;
    constexpr float32 FOCUS_WORLD = 1.25F;
    rr::ReferenceCaptureDescription description = fixture.MakeDescription(false);
    description.Lens = { .ApertureDiameterWorld = APERTURE_WORLD };
    CHECK(fixture.CheckAdmission(description, "lens orthographic") == false);
    description.OrthographicCamera = false;
    description.ReverseZ = true;
    description.CameraPosition = {0, 0, -1};
    math::Matrix4 view;
    math::Matrix4 projection;
    REQUIRE(math::TryLookAt(description.CameraPosition, {0, 0, 0}, {0, 1, 0}, view) == math::MathStatus::Success);
    REQUIRE(math::TryPerspectiveReverseZ(1, float32(WIDTH) / float32(HEIGHT), .1F, 20, projection) ==
            math::MathStatus::Success);
    description.WorldToClip = projection * view;
    CHECK(fixture.CheckAdmission(description, "lens infinity") == true);
    description.Lens =
    {
        .ApertureDiameterWorld = APERTURE_WORLD,
        .IsFocusedAtInfinity = false,
        .FocusDistanceWorld = FOCUS_WORLD,
        .BladeCount = 5,
        .BladeRotationRadians = 0.4F,
    };
    CHECK(fixture.CheckAdmission(description, "lens blades") == true);
}
