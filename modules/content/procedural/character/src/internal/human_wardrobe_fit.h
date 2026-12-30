#pragma once

#include <ludus/content/procedural/character/human_wardrobe.h>

namespace ludus::content::procedural::human
{
struct SelectedGarment final
{
    const HumanGarment* Pattern;
    HumanSizeLock Selection;
    foundation::float64 Ease;
};

struct OutfitPlan final
{
    foundation::Array<SelectedGarment> Layers;
    const HumanSocket* AccessoryOrNull = nullptr;
};

GenerationStatus TryBindAndMeasure(const HumanRig& rig,
                                   const HumanWardrobeLibrary& library,
                                   const HumanWardrobeRequest& request,
                                   const OutfitPlan& plan,
                                   HumanWardrobe& inoutFit,
                                   HumanFitReport& outReport) noexcept;
} // namespace ludus::content::procedural::human
