#include <ludus/content/procedural/garment/collar.h>

#include <ludus/content/garment_format/collar.h>

namespace ludus::content::procedural
{
CollarIssue TryCookCollar(const CollarPattern& pattern, GenerationByteWriter& outAsset) noexcept
{
    using namespace garment_format;
    constexpr uint32 MAX_EASE = 40;
    constexpr uint32 MAX_PLACEMENT = 12;
    constexpr uint32 HEM_OPENING = 20;
    const CollarPanel& lining = pattern.Lining;
    const CollarPanel& shell = pattern.Shell;
    if (lining.Panel == 0 || shell.Panel == 0 || lining.Panel == shell.Panel || lining.Seam == 0 ||
        lining.Seam != shell.Seam || lining.IsReversed == true || shell.IsReversed == false)
    {
        return CollarIssue::Pairing;
    }
    if (pattern.Shoulder < MIN_WIDTH || pattern.Shoulder > MAX_WIDTH || pattern.Ease > MAX_EASE ||
        pattern.Shoulder + pattern.Ease > MAX_WIDTH || lining.Span != pattern.Shoulder + pattern.Ease ||
        shell.Span != lining.Span || shell.Drop != lining.Drop || lining.Drop < MIN_DROP || lining.Drop > MAX_DROP)
    {
        return CollarIssue::Fit;
    }
    if (pattern.Stiffness == 0 || pattern.Stiffness > MAX_STIFFNESS || pattern.Drag > MAX_DRAG)
    {
        return CollarIssue::Material;
    }
    // A rigid translation of the sewn pair preserves the stitch order and lengths.
    if (pattern.PlacementBudget > MAX_PLACEMENT ||
        pattern.Offset < static_cast<int32>(THICKNESS) - static_cast<int32>(pattern.PlacementBudget) ||
        pattern.Offset > static_cast<int32>(MAX_DEPTH - HEM_OPENING))
    {
        return CollarIssue::Placement;
    }
    const uint32 offset =
        pattern.Offset < static_cast<int32>(THICKNESS) ? THICKNESS : static_cast<uint32>(pattern.Offset);
    GenerationByteWriter writer;
    writer.WriteUInt32(MAGIC);
    writer.WriteUInt32(VERSION);
    writer.WriteUInt32(lining.Panel);
    writer.WriteUInt32(shell.Panel);
    writer.WriteUInt32(lining.Seam);
    writer.WriteUInt32(lining.Span);
    writer.WriteUInt32(lining.Drop);
    writer.WriteUInt32(pattern.Stiffness);
    writer.WriteUInt32(pattern.Drag);
    for (usize i = 0; i < POINTS; ++i)
    {
        const uint32 row = static_cast<uint32>(i / SIDE);
        writer.WriteUInt32(offset);
        writer.WriteUInt32(offset + HEM_OPENING * row / static_cast<uint32>(SIDE - 1));
    }
    writer.WriteDigest(writer.ComputeDigest());
    if (writer.HasFailed() == true)
    {
        return CollarIssue::Allocation;
    }
    outAsset = foundation::Move(writer);
    return CollarIssue::None;
}
} // namespace ludus::content::procedural
