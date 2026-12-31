#include <ludus_render/power.hpp>

namespace ludus_render::power
{
Status Evaluate(const Inputs& inputs, Outputs& outOutputs, const Event&, Trace& inoutTrace) noexcept
{
    using ludus::foundation::float64;
    constexpr float64 MINIMUM_WATTS = 1e-12;
    constexpr float64 PERCENT = 100;
    const ludus::foundation::usize expected = inputs.isSummary == true ? 1 : inputs.tiles.Elements.GetSize();
    if (inputs.tiles.Count != expected)
    {
        return Fail(Outcome::Unresolved, "Incomplete sensor tiles. Wait for a complete readback.");
    }
    float64 exhaustive = 0;
    float64 sampled = 0;
    for (ludus::foundation::uint32 index = 0; index < inputs.tiles.Count; ++index)
    {
        exhaustive += inputs.tiles.Elements[index].exhaustive;
        sampled += inputs.tiles.Elements[index].sampled;
    }
    if (inputs.aperturePower <= MINIMUM_WATTS || exhaustive <= MINIMUM_WATTS || inputs.sampleCount == 0 ||
        inputs.standardError < 0)
    {
        return Fail(Outcome::Unresolved, "Insufficient reference power or samples. Check illumination and rerun.");
    }
    if (inputs.slitWidth != inputs.measuredWidth)
    {
        return Fail(Outcome::InvalidInput, "Slit width changed. Remeasure the aperture and receiver before comparing.");
    }

    outOutputs.sensorPower = inputs.isSampled == true ? sampled : exhaustive;
    outOutputs.sensorError = inputs.isSampled == true ? inputs.standardError : 0;
    outOutputs.samplingPercent = PERCENT * (sampled - exhaustive) / exhaustive;
    outOutputs.balancePercent = PERCENT * (exhaustive - inputs.aperturePower) / inputs.aperturePower;
    inoutTrace.Report("Sensor (W)", outOutputs.sensorPower);
    inoutTrace.Report("Seed", inputs.seed);
    inoutTrace.Report("Samples per replica", inputs.sampleCount);
    inoutTrace.Report("Sampling (%)", outOutputs.samplingPercent);
    inoutTrace.Report("Balance (%)", outOutputs.balancePercent);
    inoutTrace.Print("Balance inconclusive. Bound missing flux and validate the near-rim field independently.");
    return Succeed();
}
} // namespace ludus_render::power
