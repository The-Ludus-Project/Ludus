#include <ludus/physics/garment/collar.h>

#include <ludus/foundation/math/scalar.hpp>

namespace ludus::physics::garment
{
namespace
{
using namespace content::garment_format;
using namespace foundation::math;
constexpr float64 CLEARANCE = static_cast<float64>(THICKNESS) / MM_PER_METRE;
constexpr float64 MAX_BEND = 0.6;
constexpr float64 MAX_TRAVEL = 0.25;
constexpr float64 MAX_ACCELERATION = 200;
constexpr float64 MAX_STEP = 1.0 / 30;
constexpr float64 MIN_STEP = 1.0 / 2000;
constexpr uint32 MAX_SWEEPS = 16;
constexpr float64 SHOULDER_CROWN = 0.018;
constexpr float64 MAX_DEFLECTION = 0.08;
constexpr float64 MAX_SLIP = 0.025;
constexpr float64 DAMPING = 18;
constexpr float64 GRAVITY = 9.81;
constexpr float64 NEIGHBOUR_WEIGHT = 0.25;
constexpr float64 SLIP_STIFFNESS = 240;
constexpr float64 MIN_NORMAL_LENGTH = 1e-10;

bool IsValidPose(ShoulderPose pose) noexcept
{
    return Abs(pose.Forward) <= MAX_TRAVEL && Abs(pose.Bend) <= MAX_BEND;
}

bool IsValidHeader(const CollarHeader& fit) noexcept
{
    return fit.Magic == MAGIC && fit.Version == VERSION && fit.Lining != 0 && fit.Shell != 0 &&
           fit.Lining != fit.Shell && fit.Seam != 0 && fit.Width >= MIN_WIDTH && fit.Width <= MAX_WIDTH &&
           fit.Drop >= MIN_DROP && fit.Drop <= MAX_DROP && fit.Stiffness > 0 && fit.Stiffness <= MAX_STIFFNESS &&
           fit.Drag <= MAX_DRAG;
}

float64 GetFraction(usize index) noexcept
{
    return static_cast<float64>(index) / (SIDE - 1);
}
} // namespace

bool CollarPlayback::TryLoad(foundation::BorrowedView<const uint8> bytes) noexcept
{
    using namespace content::procedural;
    if (bytes.GetDataOrNull() == nullptr || bytes.GetSize() != PAYLOAD_BYTES + GENERATION_DIGEST_BYTES)
    {
        return false;
    }
    GenerationByteReader reader(bytes);
    CollarPlayback candidate;
    candidate.mFit = {reader.ReadUInt32(),
                      reader.ReadUInt32(),
                      reader.ReadUInt32(),
                      reader.ReadUInt32(),
                      reader.ReadUInt32(),
                      reader.ReadUInt32(),
                      reader.ReadUInt32(),
                      reader.ReadUInt32(),
                      reader.ReadUInt32()};
    if (IsValidHeader(candidate.mFit) == false)
    {
        return false;
    }
    for (usize i = 0; i < POINTS; ++i)
    {
        const Depth depth{reader.ReadUInt32(), reader.ReadUInt32()};
        if (depth.Lining < THICKNESS || depth.Lining > MAX_DEPTH || depth.Shell > MAX_DEPTH ||
            (i < SIDE ? depth.Lining != depth.Shell : depth.Shell < depth.Lining + THICKNESS))
        {
            return false;
        }
        candidate.mLining.Rest[i] = static_cast<float64>(depth.Lining) / MM_PER_METRE;
        candidate.mShell.Rest[i] = static_cast<float64>(depth.Shell) / MM_PER_METRE;
    }
    candidate.mAsset = reader.ReadDigest();
    if (reader.IsAtEnd() == false ||
        candidate.mAsset != ComputeGenerationDigest({bytes.GetDataOrNull(), PAYLOAD_BYTES}) ||
        candidate.TryReset({}, CollarLevel::Dynamic) == false)
    {
        return false;
    }
    *this = candidate;
    return true;
}

void CollarPlayback::publish(ShoulderPose pose) noexcept
{
    mPose = pose;
    const float64 sine = Sin(pose.Bend);
    const float64 cosine = Cos(pose.Bend);
    const Vector3d normal{0, -sine, cosine};
    const Vector3d down{0, -cosine, -sine};
    for (usize i = 0; i < POINTS; ++i)
    {
        const float64 across = GetFraction(i % SIDE) - 0.5;
        const float64 along = GetFraction(i / SIDE);
        const Vector3d joint{across * mFit.Width / MM_PER_METRE, 0, pose.Forward};
        const Vector3d shoulder = joint - normal * (SHOULDER_CROWN * across * across);
        mFrame.Body[i] = shoulder + down * (along * mFit.Drop / MM_PER_METRE);
        const Vector3d base = mFrame.Body[i] + down * (along * mSlip);
        mFrame.Lining[i] = base + normal * mLining.Depth[i];
        mFrame.Shell[i] = base + normal * mShell.Depth[i];
    }
}

bool CollarPlayback::TryReset(ShoulderPose pose, CollarLevel level) noexcept
{
    if (mFit.Seam == 0 || IsValidPose(pose) == false || (level != CollarLevel::Dynamic && level != CollarLevel::Bound))
    {
        return false;
    }
    mLevel = level;
    mSlip = 0;
    mSlipSpeed = 0;
    mLining.Depth = mLining.Rest;
    mShell.Depth = mShell.Rest;
    mLining.Speed = {};
    mShell.Speed = {};
    mFrame = {};
    publish(pose);
    return true;
}

bool CollarPlayback::advance(const CollarStep& step) noexcept
{
    // In joint coordinates only axial offsets and one shared tangential mode are free.
    // Backward Euler on displacement from rest gives a diagonally dominant five-point stencil.
    const float64 dt = step.Seconds;
    const float64 stiffness = dt * dt * mFit.Stiffness;
    const float64 coupling = stiffness * NEIGHBOUR_WEIGHT;
    const float64 gravityNormal = GRAVITY * Sin(step.Pose.Bend);
    const float64 translation = (step.Pose.Forward - mPose.Forward) * Cos(step.Pose.Bend);
    const float64 rotation = Sin(step.Pose.Bend - mPose.Bend) * mFit.Drop / MM_PER_METRE;
    mFrame = {};
    const auto integrate = [&](Layer& inoutLayer, float64 pressure, float64 localPressure) {
        const Field previous = inoutLayer.Depth;
        for (uint32 sweep = 0; sweep < step.Sweeps; ++sweep)
        {
            for (usize i = SIDE; i < POINTS; ++i)
            {
                const float64 motion = translation - rotation * GetFraction(i / SIDE);
                const float64 load = pressure + gravityNormal + (i == step.LoadedSample ? localPressure : 0);
                float64 right = (previous[i] - motion - inoutLayer.Rest[i]) * (1 + dt * DAMPING) +
                                dt * (inoutLayer.Speed[i] + dt * load);
                float64 diagonal = 1 + dt * DAMPING + stiffness;
                const auto addNeighbour = [&](usize index) {
                    right += coupling * (inoutLayer.Depth[index] - inoutLayer.Rest[index]);
                    diagonal += coupling;
                };
                addNeighbour(i - SIDE);
                if (i + SIDE < POINTS)
                {
                    addNeighbour(i + SIDE);
                }
                if (i % SIDE != 0)
                {
                    addNeighbour(i - 1);
                }
                if (i % SIDE != SIDE - 1)
                {
                    addNeighbour(i + 1);
                }
                inoutLayer.Depth[i] = inoutLayer.Rest[i] + right / diagonal;
            }
        }
        return previous;
    };
    const Field lining = integrate(mLining, 0, 0);
    const Field shell = integrate(mShell, step.Pressure, step.LocalPressure);
    // With identical parameter grids the gap over each triangle is barycentric. For a linear
    // sweep in the shoulder frame it reaches its minimum at a vertex of one endpoint.
    for (usize i = SIDE; i < POINTS; ++i)
    {
        float64& inner = mLining.Depth[i];
        float64& outer = mShell.Depth[i];
        // Measure the free trial before either contact projection changes its endpoints.
        const float64 start = shell[i] - (lining[i] + CLEARANCE);
        const float64 end = outer - (inner + CLEARANCE);
        if (start <= 0)
        {
            mFrame.FirstTouch = 0;
        }
        else if (end <= 0)
        {
            mFrame.FirstTouch = Min(mFrame.FirstTouch, start / (start - end));
        }
        if (inner <= CLEARANCE)
        {
            inner = CLEARANCE;
            ++mFrame.BodyContacts;
        }
        if (outer <= inner + CLEARANCE)
        {
            outer = inner + CLEARANCE;
            ++mFrame.FoldContacts;
        }
        if (Abs(inner - mLining.Rest[i]) > MAX_DEFLECTION || Abs(outer - mShell.Rest[i]) > MAX_DEFLECTION)
        {
            return false;
        }
        const float64 motion = translation - rotation * GetFraction(i / SIDE);
        mLining.Speed[i] = (inner - lining[i] + motion) / dt;
        mShell.Speed[i] = (outer - shell[i] + motion) / dt;
        mFrame.PeakSpeed = Max(mFrame.PeakSpeed, Max(Abs(mLining.Speed[i]), Abs(mShell.Speed[i])));
    }
    const float64 drag = mFrame.BodyContacts == 0 ? 0 : mFit.Drag;
    mSlipSpeed = (mSlipSpeed + dt * (step.Pull - SLIP_STIFFNESS * mSlip)) /
                 (1 + dt * (DAMPING + drag) + dt * dt * SLIP_STIFFNESS);
    mSlip += mSlipSpeed * dt;
    if (Abs(mSlip) > MAX_SLIP)
    {
        return false;
    }
    publish(step.Pose);
    return true;
}

bool CollarPlayback::TryStep(const CollarStep& step) noexcept
{
    if (mFit.Seam == 0 || IsValidPose(step.Pose) == false || IsFinite(step.Seconds) == false ||
        step.Seconds < MIN_STEP || step.Seconds > MAX_STEP || step.Sweeps == 0 || step.Sweeps > MAX_SWEEPS ||
        IsFinite(step.Pressure) == false || Abs(step.Pressure) > MAX_ACCELERATION || IsFinite(step.Pull) == false ||
        Abs(step.Pull) > MAX_ACCELERATION || IsFinite(step.LocalPressure) == false ||
        Abs(step.LocalPressure) > MAX_ACCELERATION || step.LoadedSample < SIDE || step.LoadedSample >= POINTS)
    {
        return false;
    }
    if (mLevel == CollarLevel::Bound)
    {
        return TryReset(step.Pose, mLevel);
    }
    CollarPlayback candidate = *this;
    if (candidate.advance(step) == false)
    {
        return false;
    }
    *this = candidate;
    return true;
}

bool CollarPlayback::TrySample(const CollarBinding& binding, CollarSample& outSample) const noexcept
{
    if (mFit.Seam == 0 || binding.Asset != mAsset || (binding.Panel != mFit.Lining && binding.Panel != mFit.Shell) ||
        IsFinite(binding.U) == false || IsFinite(binding.V) == false || binding.U < 0 || binding.V < 0 ||
        binding.U > 1 || binding.V > 1)
    {
        return false;
    }
    const CollarGrid& grid = binding.Panel == mFit.Lining ? mFrame.Lining : mFrame.Shell;
    const float64 x = binding.U * (SIDE - 1);
    const float64 y = binding.V * (SIDE - 1);
    const usize column = Min(static_cast<usize>(x), SIDE - 2);
    const usize row = Min(static_cast<usize>(y), SIDE - 2);
    const usize first = row * SIDE + column;
    const float64 u = x - static_cast<float64>(column);
    const float64 v = y - static_cast<float64>(row);
    const bool isLower = u + v > 1;
    const Vector3d origin = grid[isLower == true ? first + SIDE + 1 : first];
    const Vector3d across = grid[isLower == true ? first + SIDE : first + 1] - origin;
    const Vector3d down = grid[isLower == true ? first + 1 : first + SIDE] - origin;
    const Vector3d normal = Cross(down, across);
    const float64 length = Length(normal);
    if (length < MIN_NORMAL_LENGTH)
    {
        return false;
    }
    outSample = {origin + across * (isLower == true ? 1 - u : u) + down * (isLower == true ? 1 - v : v),
                 normal * (1 / length)};
    return true;
}
} // namespace ludus::physics::garment
