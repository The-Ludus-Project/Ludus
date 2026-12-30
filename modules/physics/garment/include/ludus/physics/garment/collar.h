#pragma once

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <ludus/content/garment_format/collar.h>
#include <ludus/content/procedural/core/generation_bytes.h>

namespace ludus::physics::garment
{
using foundation::float64;
using foundation::uint32;
using foundation::uint8;
using foundation::usize;

/// Pose of the shoulder joint in avatar space, shared by both pins and body.
struct ShoulderPose final
{
    /// Forward translation in metres, from -0.25 through 0.25.
    float64 Forward = 0;
    /// Rotation about local X in radians, from -0.6 through 0.6.
    float64 Bend = 0;
};

/// One fixed integration interval, in SI units. Each acceleration must be within ±200 m/s².
struct CollarStep final
{
    /// Accepted end pose.
    ShoulderPose Pose;
    /// Duration from 1/2000 through 1/30 second.
    float64 Seconds = 0;
    /// External acceleration of the shell along the outward normal in m/s².
    float64 Pressure = 0;
    /// Downward tangential acceleration in m/s².
    float64 Pull = 0;
    /// Number of implicit Gauss-Seidel sweeps, from 1 through 16.
    uint32 Sweeps = 1;
    /// Additional outward acceleration at one free shell sample in m/s².
    float64 LocalPressure = 0;
    /// Row-major sample receiving LocalPressure. Row zero is pinned.
    usize LoadedSample = content::garment_format::SIDE;
};

/// Distance policy of the cosmetic garment.
enum class CollarLevel : uint8
{
    /// Integrate the paired grid.
    Dynamic,
    /// Follow the shoulder rigidly at rest.
    Bound,
};

/// Positions in avatar space in metres, row-major with the seam first.
using CollarGrid = foundation::StaticArray<foundation::math::Vector3d, content::garment_format::POINTS>;

/// Accepted mesh and contact evidence for one interval.
struct CollarFrame final
{
    /// Inner simulation surface.
    CollarGrid Lining{};
    /// Outer simulation surface.
    CollarGrid Shell{};
    /// Fitted body proxy.
    CollarGrid Body{};
    /// Number of distinct lining samples clamped to the body.
    uint32 BodyContacts = 0;
    /// Number of distinct shell samples clamped to the lining.
    uint32 FoldContacts = 0;
    /// Earliest layer contact on the linear unconstrained trial, as a fraction of the step, or one.
    float64 FirstTouch = 1;
    /// Greatest absolute local normal speed in m/s.
    float64 PeakSpeed = 0;
};

/// Render or decoration binding in normalized pattern coordinates.
struct CollarBinding final
{
    /// Digest of the cooked payload used when binding.
    content::procedural::GenerationDigest Asset;
    /// Persistent panel identity.
    uint32 Panel = 0;
    /// Left to right in [0,1].
    float64 U = 0;
    /// From seam to hem in [0,1].
    float64 V = 0;
};

/// Point on the published piecewise-linear surface.
struct CollarSample final
{
    /// Position in avatar space in metres.
    foundation::math::Vector3d Position;
    /// Unit outward triangle normal in avatar space.
    foundation::math::Vector3d Normal;
};

/// Single-owner cosmetic playback. Calls are synchronous, retain no input views and preserve state on failure.
class CollarPlayback final
{
public:
    /// Validate a complete LCOL asset and reset to its dynamic neutral pose. False on corrupt or incompatible data.
    [[nodiscard]] bool TryLoad(foundation::BorrowedView<const uint8> bytes) noexcept;
    /// Rebuild rest positions and clear velocities and contact history, including at either LOD transition.
    /// Returns false before loading or for an invalid pose or level.
    [[nodiscard]] bool TryReset(ShoulderPose pose, CollarLevel level) noexcept;
    /// Advance and publish together. False before loading or on an invalid step, exhausted budget or excessive strain.
    [[nodiscard]] bool TryStep(const CollarStep& step) noexcept;
    /// Interpolate the named triangle. False for stale or invalid bindings, preserving outSample.
    [[nodiscard]] bool TrySample(const CollarBinding& binding, CollarSample& outSample) const noexcept;
    /// Borrow the latest accepted frame until mutation. Zero before loading.
    [[nodiscard]] LUDUS_INLINE const CollarFrame& GetFrame() const noexcept
    {
        return mFrame;
    }
    /// Borrow the decoded fit and identities until the next load. Panel IDs are zero before loading.
    [[nodiscard]] LUDUS_INLINE const content::garment_format::CollarHeader& GetFit() const noexcept
    {
        return mFit;
    }
    /// Payload identity for render bindings. Valid after a successful load.
    [[nodiscard]] LUDUS_INLINE content::procedural::GenerationDigest GetAsset() const noexcept
    {
        return mAsset;
    }

private:
    using Field = foundation::StaticArray<float64, content::garment_format::POINTS>;
    /// Per-panel state on the fixed simulation grid. Row zero remains pinned.
    struct Layer final
    {
        /// Cooked axial offsets above the shoulder proxy in metres.
        Field Rest{};
        /// Current axial offsets above the shoulder proxy in metres.
        Field Depth{};
        /// Normal velocity in metres per second, including shoulder motion.
        Field Speed{};
    };
    content::garment_format::CollarHeader mFit;
    content::procedural::GenerationDigest mAsset{};
    CollarFrame mFrame;
    Layer mLining;
    Layer mShell;
    ShoulderPose mPose;
    CollarLevel mLevel = CollarLevel::Dynamic;
    float64 mSlip = 0;
    float64 mSlipSpeed = 0;

    void publish(ShoulderPose pose) noexcept;
    [[nodiscard]] bool advance(const CollarStep& step) noexcept;
};
} // namespace ludus::physics::garment
