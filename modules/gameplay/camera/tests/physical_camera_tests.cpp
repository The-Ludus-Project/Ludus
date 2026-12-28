#include <ludus/gameplay/camera/director.hpp>
#include <ludus/gameplay/camera/evaluation.hpp>
#include <ludus/gameplay/camera/physical_camera.hpp>

#include <ludus/foundation/math/scalar.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <limits>

using namespace ludus::gameplay::camera;
using ludus::foundation::BorrowedView;
using ludus::foundation::float32;
using ludus::foundation::float64;
using ludus::foundation::usize;
namespace math = ludus::foundation::math;

namespace
{
constexpr float64 MILLIMETRES_PER_METRE = 1000.0;
constexpr CameraLens PERSPECTIVE{ .Projection = CameraProjection::PerspectiveInfinite, .NearPlane = 0.1F };

/// Full frame, 50 mm, f/2.8, 1/50 s, ISO 100, focused at five metres, with physical exposure and effects.
PhysicalCameraSettings MakeFiftyMillimetre()
{
    PhysicalCameraSettings settings;
    settings.Lens.Authority = CameraFieldOfViewAuthority::FocalLength;
    settings.Lens.VerticalFov = 0;
    settings.Lens.FocalLengthMillimetres = 50;
    settings.Lens.FNumber = 2.8F;
    settings.Lens.FocusDistance = 5;
    settings.Shutter.ExposureTimeSeconds = 1.0F / 50;
    settings.Exposure.Policy = CameraExposurePolicy::Physical;
    settings.Effects.DepthOfField = CameraEffectPolicy::Physical;
    settings.Effects.MotionBlur = CameraEffectPolicy::Physical;
    return settings;
}

PhysicalCameraResolution Resolve(const PhysicalCameraSettings& settings, const PhysicalCameraView& view = {})
{
    PhysicalCameraResolution resolution;
    PhysicalCameraDiagnostic diagnostic;
    const CameraStatus status = TryResolvePhysicalCamera(settings, PERSPECTIVE, view, resolution, diagnostic);
    INFO("setting " << GetPhysicalCameraSettingName(diagnostic.Setting));
    REQUIRE(status == CameraStatus::Success);
    REQUIRE(diagnostic.Status == CameraStatus::Success);
    REQUIRE(ValidateCameraOptics(resolution.Optics) == CameraStatus::Success);
    return resolution;
}

PhysicalCameraDiagnostic Reject(const PhysicalCameraSettings& settings)
{
    PhysicalCameraDiagnostic diagnostic;
    const CameraStatus status = ValidatePhysicalCameraSettings(settings, diagnostic);
    CHECK(status != CameraStatus::Success);
    CHECK(status == diagnostic.Status);
    return diagnostic;
}

float64 Degrees(float32 radians)
{
    return math::RadiansToDegrees(static_cast<float64>(radians));
}
} // namespace

TEST_CASE("physical camera derives hand-computed lens and exposure values", "[camera][optics]")
{
    const PhysicalCameraResolution resolution = Resolve(MakeFiftyMillimetre());
    // 2 atan(24 / 100) = 26.9915 degrees.
    CHECK(Degrees(resolution.Lens.VerticalFov) == Catch::Approx(26.9915).epsilon(1e-5));
    CHECK(resolution.Lens.NearPlane == PERSPECTIVE.NearPlane);
    CHECK(resolution.Lens.Projection == PERSPECTIVE.Projection);
    // D = 50 / 2.8 = 17.857 mm.
    CHECK(resolution.Optics.ApertureDiameter == Catch::Approx(0.0178571));
    CHECK(resolution.Readout.ApertureDiameterMillimetres == Catch::Approx(17.8571));
    CHECK(resolution.Optics.FocusDistance == 5.0F);
    CHECK(resolution.Optics.IsFocusedAtInfinity == false);
    CHECK(resolution.Optics.ShutterSeconds == Catch::Approx(0.02));
    // log2(2.8^2 * 50) = log2(392) = 8.6147.
    CHECK(resolution.Optics.ExposureSource == CameraExposureSource::Camera);
    CHECK(resolution.Optics.ExposureValue100 == Catch::Approx(8.6147).epsilon(1e-5));
    CHECK(resolution.Readout.ShutterAngleDegrees == Catch::Approx(0.02 * 60 * 360));
    // c_max = hypot(36, 24) / 1500 = 0.0288444 mm; H = 50^2 / (2.8 * c_max) = 30.954 m.
    CHECK(resolution.Readout.AcceptableBlurMillimetres == Catch::Approx(0.0288444).epsilon(1e-5));
    CHECK(resolution.Readout.HyperfocalDistance == Catch::Approx(30.9542).epsilon(1e-4));
    // d_f / (1 +- d_f / H) with d_f = 5.
    CHECK(resolution.Readout.NearFocusLimit == Catch::Approx(5 / (1 + 5 / 30.9542)).epsilon(1e-4));
    CHECK(resolution.Readout.FarFocusLimit == Catch::Approx(5 / (1 - 5 / 30.9542)).epsilon(1e-4));
    CHECK(resolution.Readout.IsFarFocusLimitInfinite == false);
    const float64 acceptable = static_cast<float64>(resolution.Readout.AcceptableBlurMillimetres);
    for (const float32 limit : {resolution.Readout.NearFocusLimit, resolution.Readout.FarFocusLimit})
    {
        CHECK(ComputeBlurCircleMillimetres(resolution.Optics, static_cast<float64>(limit)) ==
              Catch::Approx(acceptable).epsilon(1e-4));
    }
    CHECK(resolution.Optics.WhitePoint == CameraWhitePoint{});
}

TEST_CASE("exposure value follows T-stop and compensation", "[camera][optics]")
{
    PhysicalCameraSettings settings = MakeFiftyMillimetre();
    settings.Lens.TStop = 4;
    PhysicalCameraResolution resolution = Resolve(settings);
    // log2(16 * 50) = 9.64386; the aperture diameter still follows the f-number.
    CHECK(resolution.Optics.ExposureValue100 == Catch::Approx(9.64386).epsilon(1e-5));
    CHECK(resolution.Optics.ApertureDiameter == Catch::Approx(0.0178571));
    settings.Sensitivity.CompensationStops = 1.5F;
    resolution = Resolve(settings);
    CHECK(resolution.Optics.ExposureValue100 == Catch::Approx(8.14386).epsilon(1e-5));
    settings.Sensitivity.Iso = 400;
    CHECK(Resolve(settings).Optics.ExposureValue100 == Catch::Approx(6.14386).epsilon(1e-5));
    settings.Exposure.Policy = CameraExposurePolicy::Manual;
    settings.Exposure.ManualExposureValue100 = 12;
    CHECK(Resolve(settings).Optics.ExposureValue100 == Catch::Approx(10.5));
}

TEST_CASE("shutter angle converts through the frame rate", "[camera][optics]")
{
    PhysicalCameraSettings settings = MakeFiftyMillimetre();
    settings.Shutter =
    {
        .Authority = CameraShutterAuthority::Angle,
        .ExposureTimeSeconds = 0,
        .AngleDegrees = 180,
        .FrameRate = 24,
        .OffsetSeconds = -0.01F,
    };
    const PhysicalCameraResolution resolution = Resolve(settings);
    CHECK(resolution.Optics.ShutterSeconds == Catch::Approx(1.0 / 48));
    CHECK(resolution.Optics.ShutterOffsetSeconds == -0.01F);
    CHECK(resolution.Readout.ShutterAngleDegrees == Catch::Approx(180));

    PhysicalCameraSettings converted;
    REQUIRE(TrySetShutterAuthority(settings, CameraShutterAuthority::ExposureTime, converted) == CameraStatus::Success);
    CHECK(converted.Shutter.ExposureTimeSeconds == Catch::Approx(1.0 / 48));
    CHECK(converted.Shutter.AngleDegrees == 0.0F);
    REQUIRE(TrySetShutterAuthority(converted, CameraShutterAuthority::Angle, converted) == CameraStatus::Success);
    CHECK(converted.Shutter.AngleDegrees == Catch::Approx(180));
    settings = MakeFiftyMillimetre();
    settings.Shutter.ExposureTimeSeconds = 1;
    const PhysicalCameraSettings before = converted;
    CHECK(TrySetShutterAuthority(settings, CameraShutterAuthority::Angle, converted) == CameraStatus::OutOfRange);
    CHECK(converted == before);
}

TEST_CASE("blur circle matches thin-lens rays including macro focus", "[camera][optics]")
{
    // f = 100 mm, N = 2: D = 50 mm. Focus at 2f, at f and inside f.
    constexpr float64 FOCAL_METRES = 0.1;
    constexpr float64 APERTURE_METRES = 0.05;
    PhysicalCameraSettings settings = MakeFiftyMillimetre();
    settings.Lens.FocalLengthMillimetres = 100;
    settings.Lens.FNumber = 2;
    const float32 fieldOfView = Resolve(settings).Lens.VerticalFov;
    for (const float64 focus : {0.2, 0.1, 0.05, 3.0})
    {
        settings.Lens.FocusDistance = static_cast<float32>(focus);
        const PhysicalCameraResolution resolution = Resolve(settings);
        CHECK(resolution.Lens.VerticalFov == fieldOfView);
        for (const float64 distance : {0.03, 0.15, 0.2, 0.4, 10.0})
        {
            // Trace PBRT's thin-lens ray from the aperture edge (D/2, 0) through the focus point of the central pinhole
            // ray (0, focus), meet the object plane at x, and image x back through the pinhole onto the sensor at f.
            const float64 edge = APERTURE_METRES * 0.5;
            const float64 x = edge * (1 - distance / focus);
            const float64 blur = 2 * math::Abs(x) / distance * FOCAL_METRES * MILLIMETRES_PER_METRE;
            INFO("focus " << focus << " distance " << distance);
            CHECK(ComputeBlurCircleMillimetres(resolution.Optics, distance) ==
                  Catch::Approx(blur).epsilon(1e-5).margin(1e-6));
        }
    }
    // Hand value at d_f = 2f, d = 4f: D * 0.2 / 0.4 * 0.1 / 0.2 = 50 / 4 = 12.5 mm. The Gaussian conjugate would
    // give 25.
    settings.Lens.FocusDistance = 0.2F;
    CHECK(ComputeBlurCircleMillimetres(Resolve(settings).Optics, 0.4) == Catch::Approx(12.5).epsilon(1e-5));
    // At d_f = f the Gaussian conjugate diverges; the non-breathing lens gives D * 0.1 / 0.2 * 1 = 25 mm.
    settings.Lens.FocusDistance = 0.1F;
    CHECK(ComputeBlurCircleMillimetres(Resolve(settings).Optics, 0.2) == Catch::Approx(25).epsilon(1e-5));
    settings.Lens.IsFocusedAtInfinity = true;
    settings.Lens.FocusDistance = 0;
    const PhysicalCameraResolution infinity = Resolve(settings);
    CHECK(infinity.Optics.IsFocusedAtInfinity == true);
    CHECK(ComputeBlurCircleMillimetres(infinity.Optics, 10) == Catch::Approx(0.5).epsilon(1e-5));
    CHECK(infinity.Readout.NearFocusLimit == infinity.Readout.HyperfocalDistance);
    CHECK(infinity.Readout.IsFarFocusLimitInfinite == true);
}

TEST_CASE("world unit scale converts only the aperture", "[camera][optics]")
{
    PhysicalCameraSettings settings = MakeFiftyMillimetre();
    settings.MetresPerWorldUnit = 0.01F;
    settings.Lens.FocusDistance = 500;
    const PhysicalCameraResolution centimetres = Resolve(settings);
    CHECK(centimetres.Optics.ApertureDiameter == Catch::Approx(1.78571));
    CHECK(centimetres.Readout.HyperfocalDistance == Catch::Approx(3095.42).epsilon(1e-4));
    const PhysicalCameraResolution metres = Resolve(MakeFiftyMillimetre());
    CHECK(centimetres.Lens == metres.Lens);
    CHECK(ComputeBlurCircleMillimetres(centimetres.Optics, 1000) ==
          Catch::Approx(ComputeBlurCircleMillimetres(metres.Optics, 10)).epsilon(1e-6));
}

TEST_CASE("gate fit and anamorphic squeeze select the imaged sensor height", "[camera][optics]")
{
    PhysicalCameraSettings settings = MakeFiftyMillimetre();
    // A 2:1 viewport is wider than the 3:2 sensor; a 1:1 viewport is narrower.
    struct Expectation final
    {
        CameraGateFit Fit;
        float32 WideHeight;
        float32 NarrowHeight;
    };
    for (const Expectation& expected : {
             Expectation{CameraGateFit::Fill, 18, 24},
             Expectation{CameraGateFit::Overscan, 24, 36},
             Expectation{CameraGateFit::Horizontal, 18, 36},
             Expectation{CameraGateFit::Vertical, 24, 24},
         })
    {
        settings.Sensor.GateFit = expected.Fit;
        for (const float32 aspect : {2.0F, 1.0F})
        {
            const float32 height = aspect > 1.5F ? expected.WideHeight : expected.NarrowHeight;
            const PhysicalCameraResolution resolution = Resolve(settings, { .ViewportAspect = aspect });
            CHECK(resolution.Optics.GateHeightMillimetres == Catch::Approx(height));
            CHECK(resolution.Optics.GateWidthMillimetres == Catch::Approx(height * aspect));
            const float64 halfTangent = static_cast<float64>(height) / 100;
            CHECK(static_cast<float64>(resolution.Lens.VerticalFov) ==
                  Catch::Approx(2 * math::Atan2(halfTangent, 1.0)));
            CHECK(static_cast<float64>(resolution.Readout.HorizontalFov) ==
                  Catch::Approx(2 * math::Atan2(halfTangent * static_cast<float64>(aspect), 1.0)));
        }
    }
    // A 2x anamorphic lens desqueezes 36 mm to 72 mm: a 3:1 viewport spans the whole sensor.
    settings.Sensor.GateFit = CameraGateFit::Horizontal;
    settings.Sensor.AnamorphicSqueeze = 2;
    const PhysicalCameraResolution anamorphic = Resolve(settings, { .ViewportAspect = 3 });
    CHECK(anamorphic.Optics.GateHeightMillimetres == Catch::Approx(24));
    CHECK(anamorphic.Optics.GateWidthMillimetres == Catch::Approx(72));
}

TEST_CASE("Simple and Physical mode conversions preserve the image", "[camera][optics]")
{
    PhysicalCameraSettings simple;
    simple.Lens.VerticalFov = 0.9F;
    simple.Sensor.GateFit = CameraGateFit::Horizontal;
    PhysicalCameraSettings physical;
    REQUIRE(TrySetFieldOfViewAuthority(simple, 2, CameraFieldOfViewAuthority::FocalLength, physical) ==
            CameraStatus::Success);
    CHECK(physical.Lens.VerticalFov == 0.0F);
    CHECK(Resolve(physical, { .ViewportAspect = 2 }).Lens.VerticalFov == Catch::Approx(0.9F).epsilon(1e-6));
    PhysicalCameraSettings back;
    REQUIRE(TrySetFieldOfViewAuthority(physical, 2, CameraFieldOfViewAuthority::VerticalFov, back) ==
            CameraStatus::Success);
    CHECK(back.Lens.FocalLengthMillimetres == 0.0F);
    CHECK(back.Lens.VerticalFov == Catch::Approx(0.9F).epsilon(1e-6));
    REQUIRE(TrySetFieldOfViewAuthority(simple, 2, CameraFieldOfViewAuthority::VerticalFov, back) ==
            CameraStatus::Success);
    CHECK(back == simple);
}

TEST_CASE("metered priorities solve the free settings and report saturation", "[camera][optics]")
{
    PhysicalCameraSettings settings = MakeFiftyMillimetre();
    settings.Exposure.Policy = CameraExposurePolicy::Metered;
    settings.Exposure.MinimumFNumber = 1.4F;
    settings.Exposure.MaximumFNumber = 16;
    settings.Exposure.MinimumExposureTimeSeconds = 1.0F / 4000;
    settings.Exposure.MaximumExposureTimeSeconds = 1.0F / 30;
    settings.Exposure.MinimumIso = 100;
    settings.Exposure.MaximumIso = 1600;

    SECTION("without a reading the view keeps its policy and the settings stay authored")
    {
        const PhysicalCameraResolution resolution = Resolve(settings);
        CHECK(resolution.Optics.ExposureSource == CameraExposureSource::View);
        CHECK(resolution.Readout.ExposureTimeSeconds == Catch::Approx(0.02));
        CHECK(resolution.Readout.FNumber == Catch::Approx(2.8));
    }
    SECTION("aperture priority solves time")
    {
        // t = 2.8^2 / 2^10 = 1/130.6 s.
        const PhysicalCameraResolution resolution =
            Resolve(settings, { .HasMeterReading = true, .MeterExposureValue100 = 10 });
        CHECK(resolution.Readout.ExposureTimeSeconds == Catch::Approx(7.84 / 1024));
        CHECK(resolution.Optics.ShutterSeconds == Catch::Approx(7.84 / 1024));
        CHECK(resolution.Readout.Iso == Catch::Approx(100));
        CHECK(resolution.Optics.ExposureValue100 == 10.0F);
        CHECK(resolution.Optics.ExposureSource == CameraExposureSource::Camera);
        CHECK(resolution.Readout.SaturatedSetting == PhysicalCameraSetting::None);
    }
    SECTION("aperture priority raises ISO once the time saturates, then misses the reading")
    {
        // At EV100 5 the time would be 0.245 s; 1/30 s needs ISO 735.
        PhysicalCameraResolution resolution = Resolve(settings,
                                                      {
                                                          .HasMeterReading = true,
                                                          .MeterExposureValue100 = 5,
                                                      });
        CHECK(resolution.Readout.ExposureTimeSeconds == Catch::Approx(1.0 / 30));
        CHECK(resolution.Readout.Iso == Catch::Approx(735));
        CHECK(resolution.Readout.SaturatedSetting == PhysicalCameraSetting::ExposureTime);
        CHECK(resolution.Readout.SecondSaturatedSetting == PhysicalCameraSetting::None);
        CHECK(resolution.Optics.ExposureValue100 == 5.0F);
        // ISO 1600 at 1/30 s and f/2.8 exposes for log2(7.84 * 30 / 16) = 3.87774.
        resolution = Resolve(settings, { .HasMeterReading = true, .MeterExposureValue100 = 0 });
        CHECK(resolution.Readout.SecondSaturatedSetting == PhysicalCameraSetting::Iso);
        CHECK(resolution.Optics.ExposureValue100 == Catch::Approx(3.87774).epsilon(1e-5));
        CHECK(resolution.Readout.MeterErrorStops == Catch::Approx(-3.87774).epsilon(1e-5));
    }
    SECTION("shutter priority solves the f-number and clamps it to the lens")
    {
        settings.Exposure.Priority = CameraExposurePriority::Shutter;
        // N = sqrt(0.02 * 2^10) = 4.52548; the aperture diameter follows the solved stop.
        PhysicalCameraResolution resolution = Resolve(settings,
                                                      {
                                                          .HasMeterReading = true,
                                                          .MeterExposureValue100 = 10,
                                                      });
        CHECK(resolution.Readout.FNumber == Catch::Approx(4.52548));
        CHECK(resolution.Optics.ApertureDiameter == Catch::Approx(0.05 / 4.52548));
        CHECK(resolution.Readout.ExposureTimeSeconds == Catch::Approx(0.02));
        // At EV100 5 N would be 0.8; f/1.4 needs ISO 306.25.
        resolution = Resolve(settings, { .HasMeterReading = true, .MeterExposureValue100 = 5 });
        CHECK(resolution.Readout.FNumber == Catch::Approx(1.4));
        CHECK(resolution.Readout.Iso == Catch::Approx(306.25));
        CHECK(resolution.Readout.SaturatedSetting == PhysicalCameraSetting::FNumber);
    }
    SECTION("ISO priority moves the time, then the aperture")
    {
        settings.Exposure.Priority = CameraExposurePriority::Iso;
        const PhysicalCameraResolution resolution =
            Resolve(settings, { .HasMeterReading = true, .MeterExposureValue100 = 6 });
        CHECK(resolution.Readout.Iso == Catch::Approx(100));
        CHECK(resolution.Readout.ExposureTimeSeconds == Catch::Approx(1.0 / 30));
        // N = sqrt(64 / 30).
        CHECK(resolution.Readout.FNumber == Catch::Approx(1.46059).epsilon(1e-5));
        CHECK(resolution.Readout.SaturatedSetting == PhysicalCameraSetting::ExposureTime);
    }
    SECTION("compensation and T-stop shift the solution")
    {
        settings.Sensitivity.CompensationStops = 1;
        settings.Lens.TStop = 4;
        const PhysicalCameraResolution resolution =
            Resolve(settings, { .HasMeterReading = true, .MeterExposureValue100 = 10 });
        CHECK(resolution.Readout.ExposureTimeSeconds == Catch::Approx(16.0 / 512));
        CHECK(resolution.Optics.ExposureValue100 == 9.0F);
    }
}

TEST_CASE("physical camera validation names the setting and its accepted range", "[camera][optics]")
{
    PhysicalCameraDiagnostic accepted;
    REQUIRE(ValidatePhysicalCameraSettings(MakeFiftyMillimetre(), accepted) == CameraStatus::Success);
    CHECK(accepted.Setting == PhysicalCameraSetting::None);

    PhysicalCameraSettings settings = MakeFiftyMillimetre();
    settings.Lens.FNumber = std::numeric_limits<float32>::quiet_NaN();
    PhysicalCameraDiagnostic diagnostic = Reject(settings);
    CHECK(diagnostic.Setting == PhysicalCameraSetting::FNumber);
    CHECK(GetPhysicalCameraSettingName(diagnostic.Setting) == "lens.f_number");
    CHECK(diagnostic.Minimum == static_cast<float64>(MIN_F_NUMBER));
    CHECK(diagnostic.Maximum == static_cast<float64>(MAX_F_NUMBER));

    for (const float32 bad : {0.0F, -1.0F, std::numeric_limits<float32>::infinity()})
    {
        settings = MakeFiftyMillimetre();
        settings.Sensor.HeightMillimetres = bad;
        CHECK(Reject(settings).Setting == PhysicalCameraSetting::SensorHeight);
        settings = MakeFiftyMillimetre();
        settings.Lens.FocalLengthMillimetres = bad;
        CHECK(Reject(settings).Setting == PhysicalCameraSetting::FocalLength);
        settings = MakeFiftyMillimetre();
        settings.Lens.FocusDistance = bad;
        CHECK(Reject(settings).Setting == PhysicalCameraSetting::FocusDistance);
        settings = MakeFiftyMillimetre();
        settings.Shutter.ExposureTimeSeconds = bad;
        CHECK(Reject(settings).Setting == PhysicalCameraSetting::ExposureTime);
        settings = MakeFiftyMillimetre();
        settings.Sensitivity.Iso = bad;
        CHECK(Reject(settings).Setting == PhysicalCameraSetting::Iso);
        settings = MakeFiftyMillimetre();
        settings.MetresPerWorldUnit = bad;
        CHECK(Reject(settings).Setting == PhysicalCameraSetting::MetresPerWorldUnit);
    }

    settings = MakeFiftyMillimetre();
    settings.Lens.VerticalFov = 1;
    diagnostic = Reject(settings);
    CHECK(diagnostic.Setting == PhysicalCameraSetting::VerticalFov);
    CHECK(diagnostic.ConflictingSetting == PhysicalCameraSetting::FocalLength);
    settings = MakeFiftyMillimetre();
    settings.Shutter.AngleDegrees = 180;
    diagnostic = Reject(settings);
    CHECK(diagnostic.Setting == PhysicalCameraSetting::ShutterAngle);
    CHECK(diagnostic.ConflictingSetting == PhysicalCameraSetting::ExposureTime);
    settings = MakeFiftyMillimetre();
    settings.Lens.BladeCount = 2;
    CHECK(Reject(settings).Setting == PhysicalCameraSetting::BladeCount);
    settings = MakeFiftyMillimetre();
    settings.Exposure.MinimumIso = 800;
    settings.Exposure.MaximumIso = 400;
    diagnostic = Reject(settings);
    CHECK(diagnostic.Setting == PhysicalCameraSetting::MinimumIso);
    CHECK(diagnostic.Maximum == 400.0);
    settings = MakeFiftyMillimetre();
    settings.Exposure.Policy = static_cast<CameraExposurePolicy>(9);
    CHECK(Reject(settings).Setting == PhysicalCameraSetting::ExposurePolicy);
    settings = MakeFiftyMillimetre();
    settings.WhiteBalance.TemperatureKelvin = 5000;
    CHECK(Reject(settings).Setting == PhysicalCameraSetting::WhiteTemperature);
    settings = MakeFiftyMillimetre();
    settings.Effects.OverrideFNumber = 1;
    CHECK(Reject(settings).ConflictingSetting == PhysicalCameraSetting::DepthOfField);

    for (usize index = 1; index < PHYSICAL_CAMERA_SETTING_COUNT; ++index)
    {
        CHECK(GetPhysicalCameraSettingName(static_cast<PhysicalCameraSetting>(index)).empty() == false);
    }
    CHECK(GetPhysicalCameraSettingName(static_cast<PhysicalCameraSetting>(PHYSICAL_CAMERA_SETTING_COUNT)).empty() ==
          true);
}

TEST_CASE("an inadmissible exposure names a repair that validates", "[camera][optics]")
{
    PhysicalCameraSettings settings = MakeFiftyMillimetre();
    // log2(1000^2 / 1e-7) = 43.2 stops at ISO 100.
    settings.Lens.FNumber = 1000;
    settings.Shutter.ExposureTimeSeconds = 1.0e-7F;
    const PhysicalCameraDiagnostic diagnostic = Reject(settings);
    CHECK(diagnostic.Status == CameraStatus::OutOfRange);
    REQUIRE(diagnostic.Setting == PhysicalCameraSetting::ExposureTime);
    // The named range is accepted at its middle in stops and rejected just outside.
    settings.Shutter.ExposureTimeSeconds =
        static_cast<float32>(math::Sqrt(diagnostic.Minimum) * math::Sqrt(diagnostic.Maximum));
    PhysicalCameraDiagnostic repaired;
    CHECK(ValidatePhysicalCameraSettings(settings, repaired) == CameraStatus::Success);
    settings.Shutter.ExposureTimeSeconds = static_cast<float32>(diagnostic.Minimum * 0.99);
    CHECK(ValidatePhysicalCameraSettings(settings, repaired) == CameraStatus::OutOfRange);

    settings = MakeFiftyMillimetre();
    settings.Sensitivity.CompensationStops = -16;
    const PhysicalCameraDiagnostic iso = Reject(settings);
    REQUIRE(iso.Setting == PhysicalCameraSetting::Iso);
    // 8.6147 + 16 - 24 = 0.6147 stops: ISO must rise to 100 * 2^0.6147 = 153.1.
    CHECK(iso.Minimum == Catch::Approx(153.125).epsilon(1e-4));
    settings.Exposure.Policy = CameraExposurePolicy::Manual;
    settings.Exposure.ManualExposureValue100 = 20;
    const PhysicalCameraDiagnostic manual = Reject(settings);
    CHECK(manual.Setting == PhysicalCameraSetting::ManualExposureValue100);
    CHECK(manual.Maximum == Catch::Approx(8));
}

TEST_CASE("failed resolution preserves its output", "[camera][optics]")
{
    PhysicalCameraResolution resolution = Resolve(MakeFiftyMillimetre());
    const CameraOptics before = resolution.Optics;
    PhysicalCameraDiagnostic diagnostic;
    const CameraLens orthographic;
    CHECK(TryResolvePhysicalCamera(MakeFiftyMillimetre(), orthographic, {}, resolution, diagnostic) ==
          CameraStatus::InvalidInput);
    CHECK(diagnostic.Setting == PhysicalCameraSetting::Projection);
    CHECK(TryResolvePhysicalCamera(MakeFiftyMillimetre(),
                                   PERSPECTIVE,
                                   {
                                       .ViewportAspect = 0,
                                   },
                                   resolution,
                                   diagnostic) == CameraStatus::InvalidInput);
    CHECK(diagnostic.Setting == PhysicalCameraSetting::ViewportAspect);
    CHECK(resolution.Optics == before);
}

TEST_CASE("effect policies shape defocus and motion blur without changing exposure", "[camera][optics]")
{
    PhysicalCameraSettings settings = MakeFiftyMillimetre();
    const PhysicalCameraResolution physical = Resolve(settings);
    settings.Effects = { .DepthOfField = CameraEffectPolicy::Off, .MotionBlur = CameraEffectPolicy::Off };
    const PhysicalCameraResolution off = Resolve(settings);
    CHECK(off.Optics.ApertureDiameter == 0.0F);
    CHECK(off.Optics.ShutterSeconds == 0.0F);
    CHECK(off.Optics.ExposureValue100 == physical.Optics.ExposureValue100);
    CHECK(off.Readout.ApertureDiameterMillimetres == physical.Readout.ApertureDiameterMillimetres);
    settings.Effects =
    {
        .DepthOfField = CameraEffectPolicy::Override,
        .OverrideFNumber = 1.4F,
        .MotionBlur = CameraEffectPolicy::Override,
        .OverrideExposureTimeSeconds = 0.005F,
    };
    const PhysicalCameraResolution overridden = Resolve(settings);
    CHECK(overridden.Optics.ApertureDiameter == Catch::Approx(2 * physical.Optics.ApertureDiameter));
    CHECK(overridden.Optics.ShutterSeconds == 0.005F);
    CHECK(overridden.Optics.ExposureValue100 == physical.Optics.ExposureValue100);
}

TEST_CASE("white balance follows the Planckian locus and a signed tint", "[camera][optics]")
{
    PhysicalCameraSettings settings = MakeFiftyMillimetre();
    struct Reference final
    {
        float32 Kelvin;
        float64 X;
        float64 Y;
    };
    // Planck's law integrated with the CIE 1931 2-degree observer; 2855.5 K is illuminant A.
    for (const Reference& reference : {
             Reference{2000, 0.52669, 0.41331},
             Reference{2855.5F, 0.44758, 0.40745},
             Reference{4000, 0.38046, 0.37677},
             Reference{6500, 0.31352, 0.32363},
             Reference{10000, 0.28063, 0.28828},
         })
    {
        settings.WhiteBalance = { .IsEnabled = true, .TemperatureKelvin = reference.Kelvin };
        const CameraWhitePoint white = Resolve(settings).Optics.WhitePoint;
        INFO("temperature " << reference.Kelvin);
        CHECK(static_cast<float64>(white.X) == Catch::Approx(reference.X).margin(1.5e-3));
        CHECK(static_cast<float64>(white.Y) == Catch::Approx(reference.Y).margin(1.5e-3));
    }
    // D65 lies 0.0032 above the locus at 6504 K, so a positive tint moves towards it, away from magenta.
    settings.WhiteBalance = { .IsEnabled = true, .TemperatureKelvin = 6504, .TintDuv = 0.0032F };
    const CameraWhitePoint daylightWhite = Resolve(settings).Optics.WhitePoint;
    CHECK(daylightWhite.X == Catch::Approx(OUTPUT_WHITE_X).margin(1e-3));
    CHECK(daylightWhite.Y == Catch::Approx(OUTPUT_WHITE_Y).margin(1e-3));
    settings.WhiteBalance.TintDuv = -0.01F;
    CHECK(Resolve(settings).Optics.WhitePoint.Y < daylightWhite.Y);
}

TEST_CASE("built-in presets validate and resolve across viewports and meter readings", "[camera][optics][presets]")
{
    const BorrowedView<const CameraPreset> presets = GetCameraPresets();
    REQUIRE(presets.GetSize() >= 3);
    for (usize index = 0; index < presets.GetSize(); ++index)
    {
        const CameraPreset& preset = presets[index];
        INFO("preset " << preset.Name);
        CHECK(preset.Name.empty() == false);
        CHECK(preset.Description.empty() == false);
        PhysicalCameraDiagnostic diagnostic;
        CHECK(ValidatePhysicalCameraSettings(preset.Settings, diagnostic) == CameraStatus::Success);
        for (const float32 aspect : {0.5F, 1.0F, 16.0F / 9, 3.5F})
        {
            static_cast<void>(Resolve(preset.Settings, { .ViewportAspect = aspect }));
            for (const float32 meter : {MIN_CAMERA_EXPOSURE_VALUE_100, 0.0F, 15.0F, MAX_CAMERA_EXPOSURE_VALUE_100})
            {
                static_cast<void>(Resolve(preset.Settings,
                                          {
                                              .ViewportAspect = aspect,
                                              .HasMeterReading = true,
                                              .MeterExposureValue100 = meter,
                                          }));
            }
        }
        // Every built-in preset works with every built-in sensor format.
        const BorrowedView<const CameraSensorFormat> formats = GetCameraSensorFormats();
        for (usize format = 0; format < formats.GetSize(); ++format)
        {
            CHECK(formats[format].Source.empty() == false);
            PhysicalCameraSettings settings = preset.Settings;
            settings.Sensor.WidthMillimetres = formats[format].WidthMillimetres;
            settings.Sensor.HeightMillimetres = formats[format].HeightMillimetres;
            static_cast<void>(Resolve(settings));
        }
    }
}

TEST_CASE("Game default reproduces a camera without physical settings", "[camera][optics][presets]")
{
    const CameraPreset& preset = GetCameraPresets()[0];
    CHECK(preset.Name == "Game default");
    CHECK(preset.Settings == PhysicalCameraSettings{});
    CameraRigDefinition plain;
    plain.Lens = PERSPECTIVE;
    CameraRigDefinition physical = plain;
    physical.HasPhysicalSettings = true;
    physical.Physical = preset.Settings;
    CameraSample expected;
    CameraSample sample;
    REQUIRE(TryEvaluateCamera(plain, {}, nullptr, expected) == CameraStatus::Success);
    REQUIRE(TryEvaluateCamera(physical, {}, nullptr, sample) == CameraStatus::Success);
    CHECK(expected.Optics == CameraOptics{});
    CHECK(sample.Lens == expected.Lens);
    CHECK(sample.Pose == expected.Pose);
    CHECK(sample.Optics.ApertureDiameter == 0.0F);
    CHECK(sample.Optics.ShutterSeconds == 0.0F);
    CHECK(sample.Optics.ExposureSource == CameraExposureSource::View);
    CHECK(sample.Optics.WhitePoint == expected.Optics.WhitePoint);
    // A supplied meter reading passes through unchanged over the whole admitted range.
    for (const float32 meter : {MIN_CAMERA_EXPOSURE_VALUE_100, -3.0F, 9.7F, MAX_CAMERA_EXPOSURE_VALUE_100})
    {
        const PhysicalCameraResolution resolution =
            Resolve(preset.Settings, { .HasMeterReading = true, .MeterExposureValue100 = meter });
        CHECK(resolution.Optics.ExposureValue100 == meter);
        CHECK(resolution.Readout.MeterErrorStops == 0.0F);
    }
}

TEST_CASE("rigs reject invalid physical settings and follow the viewport aspect", "[camera][optics]")
{
    CameraRigDefinition definition;
    definition.Lens = PERSPECTIVE;
    definition.HasPhysicalSettings = true;
    definition.Physical = MakeFiftyMillimetre();
    definition.Physical.Sensor.GateFit = CameraGateFit::Horizontal;
    CameraUpdateContext context;
    context.View.ViewportAspect = 2;
    CameraSample sample;
    REQUIRE(TryEvaluateCamera(definition, context, nullptr, sample) == CameraStatus::Success);
    CHECK(sample.Optics.GateHeightMillimetres == Catch::Approx(18));
    const CameraSample before = sample;
    definition.Physical.Lens.FNumber = 0;
    CHECK(ValidateCameraRigDefinition(definition) == CameraStatus::InvalidInput);
    CHECK(TryEvaluateCamera(definition, context, nullptr, sample) == CameraStatus::InvalidInput);
    definition.Physical = MakeFiftyMillimetre();
    definition.Lens = {};
    CHECK(ValidateCameraRigDefinition(definition) == CameraStatus::InvalidInput);
    CHECK(sample == before);
    sample.Optics.FocusDistance = -1;
    CHECK(ValidateCameraSample(sample) == CameraStatus::InvalidInput);
}

TEST_CASE("optics blend in stops and dioptres during a director transition", "[camera][optics][director]")
{
    CameraOptics near = Resolve(MakeFiftyMillimetre()).Optics;
    CameraOptics far = near;
    near.FocusDistance = 1;
    far.IsFocusedAtInfinity = true;
    far.ApertureDiameter = near.ApertureDiameter / 4;
    const CameraOptics middle = BlendCameraOptics(near, far, 0.5);
    CHECK(middle.FocusDistance == Catch::Approx(2));
    CHECK(middle.IsFocusedAtInfinity == false);
    CHECK(middle.ApertureDiameter == Catch::Approx(near.ApertureDiameter / 2));
    CHECK(BlendCameraOptics(near, far, 0) == near);
    CHECK(BlendCameraOptics(near, far, 1) == far);
    // Defocus fades in at the incoming focus when the outgoing camera is a pinhole.
    const CameraOptics fade = BlendCameraOptics({}, near, 0.5);
    CHECK(fade.FocusDistance == near.FocusDistance);
    CHECK(fade.IsFocusedAtInfinity == false);
    CHECK(fade.ApertureDiameter == Catch::Approx(near.ApertureDiameter / 2));
    // An outgoing lens fades out against its own focal length and gate.
    const CameraOptics fadeOut = BlendCameraOptics(near, {}, 0.5);
    CHECK(fadeOut.FocalLengthMillimetres == near.FocalLengthMillimetres);
    CHECK(fadeOut.GateHeightMillimetres == near.GateHeightMillimetres);
    CHECK(fadeOut.ApertureDiameter == Catch::Approx(near.ApertureDiameter / 2));

    CameraRigRequest wide;
    wide.Definition.Lens = PERSPECTIVE;
    wide.Definition.HasPhysicalSettings = true;
    wide.Definition.Physical = MakeFiftyMillimetre();
    CameraRigRequest tele = wide;
    tele.Definition.Revision = 2;
    tele.Definition.Physical.Lens.FocalLengthMillimetres = 200;
    tele.Definition.Physical.Lens.FocusDistance = 20;
    tele.Transition.DurationSeconds = 1;
    CameraDirector director;
    CameraFrameInput input;
    input.ViewportAspect = 1.5F;
    CameraSample sample;
    REQUIRE(director.SetBaseRig(wide) == CameraStatus::Success);
    REQUIRE(director.TryUpdate(input, sample) == CameraStatus::Success);
    CHECK(sample.Optics.FocusDistance == 5.0F);
    const float32 wideAperture = sample.Optics.ApertureDiameter;
    const float32 wideFocalLength = sample.Optics.FocalLengthMillimetres;
    REQUIRE(wideAperture > 0.0F);
    REQUIRE(director.SetBaseRig(tele) == CameraStatus::Success);
    input.DeltaSeconds = 0.1;
    for (usize step = 0; step < 12; ++step)
    {
        REQUIRE(director.TryUpdate(input, sample) == CameraStatus::Success);
        // Focal length stays consistent with the blended field of view at a fixed gate.
        const float64 fieldOfView = 2 * math::Atan2(12.0, static_cast<float64>(sample.Optics.FocalLengthMillimetres));
        CHECK(static_cast<float64>(sample.Lens.VerticalFov) == Catch::Approx(fieldOfView).epsilon(1e-5));
        // Both lenses are set to one f-number, so the aperture never jumps or dips between them.
        CHECK(sample.Optics.FocalLengthMillimetres / sample.Optics.ApertureDiameter ==
              Catch::Approx(wideFocalLength / wideAperture).epsilon(1e-5));
    }
    CHECK(sample.Optics.FocusDistance == 20.0F);
    CHECK(sample.Optics.FocalLengthMillimetres == Catch::Approx(200));
}
