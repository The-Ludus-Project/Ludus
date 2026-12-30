#include <ludus/content/procedural/character/human_wardrobe.h>

#include "internal/human_rig_model.h"
#include "internal/human_wardrobe_fit.h"

#include <ludus/foundation/math/scalar.hpp>

namespace ludus::content::procedural
{
namespace
{
using namespace human;
using namespace foundation::math;
constexpr uint32 FIT_VERSION = 1;

const HumanSocket* FindSocket(const HumanRig& rig, uint32 id) noexcept
{
    for (const HumanSocket& socket : rig.Sockets)
    {
        if (socket.SocketId == id)
        {
            return &socket;
        }
    }
    return nullptr;
}

bool IsSocketCurrent(const HumanRig& rig, const WardrobeCatalog& catalog, uint32 id) noexcept
{
    SocketFrame frame;
    for (const SocketDescriptor& socket : catalog.Sockets)
    {
        if (socket.SocketId == id)
        {
            return TryGetHumanSocketFrame(rig, id, frame) == true && frame == socket.LocalFrame;
        }
    }
    return false;
}

GenerationStatus TrySelectSize(const HumanGarment& pattern,
                               float64 breadth,
                               SelectedGarment& outSelection,
                               HumanFitReport& inoutReport) noexcept
{
    if (pattern.Sizes.GetSize() == 0 || pattern.Sizes.GetSize() > MAX_WARDROBE_REPAIR_OPTIONS)
    {
        return GenerationStatus::InvalidInput;
    }
    StaticArray<HumanGarmentSize, MAX_WARDROBE_REPAIR_OPTIONS> ordered{};
    usize count = 0;
    for (const HumanGarmentSize& size : pattern.Sizes)
    {
        if (size.SizeId == 0 || IsFinite(size.MaximumBreadth) == false || size.MaximumBreadth <= 0 ||
            IsFinite(size.Ease) == false || size.Ease <= 0 || size.Ease > MAX_COORDINATE_METRES)
        {
            return GenerationStatus::InvalidInput;
        }
        for (usize i = 0; i < count; ++i)
        {
            if (ordered[i].SizeId == size.SizeId || ordered[i].MaximumBreadth == size.MaximumBreadth)
            {
                return GenerationStatus::InvalidInput;
            }
        }
        usize index = count++;
        while (index > 0 && ordered[index - 1].MaximumBreadth > size.MaximumBreadth)
        {
            ordered[index] = ordered[index - 1];
            --index;
        }
        ordered[index] = size;
    }
    const HumanSizeLock lock = inoutReport.Requested;
    for (usize i = 0; i < count; ++i)
    {
        const HumanGarmentSize& size = ordered[i];
        if (lock.SizeId == 0 || size.SizeId == lock.SizeId)
        {
            if (breadth <= size.MaximumBreadth)
            {
                outSelection = {&pattern, {lock.SlotId, size.SizeId}, size.Ease};
                return GenerationStatus::Success;
            }
            inoutReport.Limit = size.MaximumBreadth;
        }
    }
    inoutReport.Issue = HumanFitIssue::IncompatibleSize;
    inoutReport.Value = breadth;
    for (usize i = 0; i < count; ++i)
    {
        if (breadth <= ordered[i].MaximumBreadth && inoutReport.Alternatives.TryAdd(ordered[i].SizeId) == false)
        {
            return GenerationStatus::OutOfMemory;
        }
    }
    return GenerationStatus::ConstraintFailed;
}

GenerationStatus TryPlanOutfit(const HumanRig& rig,
                               const HumanWardrobeLibrary& library,
                               const HumanWardrobeRequest& request,
                               HumanWardrobe& inoutFit,
                               OutfitPlan& outPlan,
                               HumanFitReport& inoutReport) noexcept
{
    inoutReport.Issue = HumanFitIssue::InvalidPattern;
    usize locks = 0;
    for (const ResolvedSlotBinding& binding : inoutFit.Assembly.Bindings)
    {
        inoutReport.Requested = {binding.SlotId, 0};
        inoutReport.Limit = 0;
        const WardrobePart* partOrNull = nullptr;
        for (const WardrobePart& part : library.Catalog.Parts)
        {
            if (part.PartId == binding.PartId)
            {
                partOrNull = &part;
                inoutReport.Part = part.Name;
            }
        }
        const HumanSocket* socketOrNull = FindSocket(rig, binding.SocketId);
        if (partOrNull == nullptr || socketOrNull == nullptr ||
            IsSocketCurrent(rig, library.Catalog, binding.SocketId) == false)
        {
            inoutReport.Issue = HumanFitIssue::StaleRig;
            return GenerationStatus::InvalidInput;
        }
        const HumanGarment* patternOrNull = nullptr;
        for (const HumanGarment& garment : library.Garments)
        {
            if (garment.PartId == binding.PartId)
            {
                if (patternOrNull != nullptr)
                {
                    return GenerationStatus::InvalidInput;
                }
                patternOrNull = &garment;
            }
        }
        if (binding.SlotId == library.AccessorySlot)
        {
            const SocketFrame local{socketOrNull->Local.Translation, socketOrNull->Local.Rotation};
            if (patternOrNull != nullptr || socketOrNull->Socket.View() != library.AccessorySocket.View() ||
                TryComposeSocketFrames(local, partOrNull->LocalOffset, inoutFit.AccessoryLocal) == false)
            {
                return GenerationStatus::InvalidInput;
            }
            outPlan.AccessoryOrNull = socketOrNull;
            inoutFit.AccessoryJoint = socketOrNull->Joint;
            continue;
        }
        if (patternOrNull == nullptr || patternOrNull->Layer == 0 || patternOrNull->Panels.GetSize() == 0 ||
            patternOrNull->Panels.GetSize() > MAX_HUMAN_PANELS || partOrNull->LocalOffset != SocketFrame{})
        {
            return GenerationStatus::InvalidInput;
        }
        for (const HumanSizeLock& lock : request.Locks)
        {
            if (lock.SlotId == binding.SlotId)
            {
                if (lock.SizeId == 0 || inoutReport.Requested.SizeId != 0)
                {
                    return GenerationStatus::InvalidInput;
                }
                ++locks;
                inoutReport.Requested = lock;
            }
        }
        SelectedGarment selection{patternOrNull, {}, 0};
        const GenerationStatus status =
            TrySelectSize(*patternOrNull, rig.Body.Measurements.ShoulderBreadth, selection, inoutReport);
        if (status != GenerationStatus::Success)
        {
            return status;
        }
        usize index = outPlan.Layers.GetSize();
        if (outPlan.Layers.TryAdd(selection) == false)
        {
            return GenerationStatus::OutOfMemory;
        }
        while (index > 0 && outPlan.Layers[index - 1].Pattern->Layer > patternOrNull->Layer)
        {
            outPlan.Layers[index] = outPlan.Layers[index - 1];
            --index;
        }
        if (index > 0 && outPlan.Layers[index - 1].Pattern->Layer == patternOrNull->Layer)
        {
            return GenerationStatus::InvalidInput;
        }
        outPlan.Layers[index] = selection;
    }
    if (locks != request.Locks.GetSize() || outPlan.Layers.GetSize() == 0 || outPlan.AccessoryOrNull == nullptr)
    {
        return GenerationStatus::InvalidInput;
    }
    inoutReport.Part = {};
    inoutReport.Requested = {};
    inoutReport.Limit = 0;
    return GenerationStatus::Success;
}

// Include the actual samples, not pose revision counters that restart in another editor session.
GenerationStatus TryComputeFitKey(const HumanRig& rig,
                                  const HumanWardrobeLibrary& library,
                                  const HumanWardrobeRequest& request,
                                  const OutfitPlan& plan,
                                  HumanWardrobe& inoutFit,
                                  HumanFitReport& inoutReport) noexcept
{
    GenerationByteWriter writer;
    writer.WriteUInt32(FIT_VERSION);
    writer.WriteDigest(rig.Definition);
    writer.WriteDigest(inoutFit.Assembly.GeometryDigest);
    writer.WriteUInt64(library.Revision);
    WriteFloat(library.MinimumGap, writer);
    WriteFloat(library.MaximumSeam, writer);
    writer.WriteUInt32(library.AccessorySlot);
    writer.WriteUInt32(static_cast<uint32>(plan.Layers.GetSize()));
    for (const SelectedGarment& selection : plan.Layers)
    {
        const HumanGarment& pattern = *selection.Pattern;
        inoutReport.Requested = selection.Selection;
        writer.WriteUInt32(pattern.PartId);
        writer.WriteUInt32(pattern.Layer);
        writer.WriteUInt32(selection.Selection.SizeId);
        WriteFloat(selection.Ease, writer);
        writer.WriteUInt32(static_cast<uint32>(pattern.Panels.GetSize()));
        usize remaining = rig.Levels[FULL_LEVEL_INDEX].Indices.GetSize() / CORNERS;
        for (const HumanGarmentPanel& panel : pattern.Panels)
        {
            if (panel.Faces.GetSize() == 0 || panel.Faces.GetSize() > remaining || IsFinite(panel.Offset) == false ||
                Length(panel.Offset) > MAX_COORDINATE_METRES)
            {
                return GenerationStatus::InvalidInput;
            }
            remaining -= panel.Faces.GetSize();
            WriteVector(panel.Offset, writer);
            writer.WriteUInt32(static_cast<uint32>(panel.Faces.GetSize()));
            for (uint32 face : panel.Faces)
            {
                writer.WriteUInt32(face);
            }
        }
    }
    inoutReport.Requested = {};
    writer.WriteUInt32(static_cast<uint32>(request.Poses.GetSize()));
    for (usize i = 0; i < request.Poses.GetSize(); ++i)
    {
        const animation::ComponentPose& pose = request.Poses[i];
        if (pose.GetSourceRevision() == 0 || pose.GetCompatibility() != rig.Skeleton.GetCompatibility())
        {
            inoutReport.Issue = HumanFitIssue::StaleRig;
            inoutReport.Pose = i;
            return GenerationStatus::InvalidInput;
        }
        for (const Affine3& joint : pose.GetJoints())
        {
            for (Vector3 column : joint.Columns)
            {
                WriteVector(ToDouble(column), writer);
            }
            WriteVector(ToDouble(joint.Translation), writer);
        }
    }
    if (writer.HasFailed() == true)
    {
        return GenerationStatus::OutOfMemory;
    }
    inoutFit.FitKey = writer.ComputeDigest();
    inoutReport.Issue = HumanFitIssue::None;
    return GenerationStatus::Success;
}
} // namespace

bool TryGetHumanSocketFrame(const HumanRig& rig, uint32 socketId, SocketFrame& outFrame) noexcept
{
    const HumanSocket* socketOrNull = FindSocket(rig, socketId);
    if (socketOrNull == nullptr)
    {
        return false;
    }
    SocketFrame frame{socketOrNull->Local.Translation, socketOrNull->Local.Rotation};
    const BorrowedView<const animation::SkeletonJointRecord> joints = rig.Skeleton.GetJoints();
    for (uint32 j = socketOrNull->Joint; j != animation::NO_PARENT_JOINT; j = joints[j].ParentIndex)
    {
        if (j >= joints.GetSize())
        {
            return false;
        }
        const TransformTRS& local = joints[j].RestLocal;
        if (TryComposeSocketFrames({local.Translation, local.Rotation}, frame, frame) == false)
        {
            return false;
        }
    }
    outFrame = frame;
    return true;
}

GenerationStatus TryFitHumanWardrobe(const HumanRig& rig,
                                     const HumanWardrobeLibrary& library,
                                     const HumanWardrobeRequest& request,
                                     GenerationCacheStore& inoutCache,
                                     HumanWardrobe& inoutWardrobe,
                                     HumanFitReport& outReport) noexcept
{
    outReport = {};
    if (rig.Levels.GetSize() == 0 || library.Rig.View() != rig.Rig.View() || library.RigRevision != rig.Revision ||
        library.Topology != rig.Body.Topology)
    {
        outReport.Issue = HumanFitIssue::StaleRig;
        return GenerationStatus::InvalidInput;
    }
    if (library.Revision == 0 || library.Garments.GetSize() > MAX_WARDROBE_PARTS ||
        IsFinite(library.MinimumGap) == false || library.MinimumGap <= 0 || IsFinite(library.MaximumSeam) == false ||
        library.MaximumSeam < 0 || request.Poses.IsValid() == false || request.Poses.GetSize() == 0 ||
        request.Poses.GetSize() > MAX_HUMAN_FIT_POSES || request.Locks.IsValid() == false ||
        request.Locks.GetSize() > MAX_WARDROBE_SLOTS)
    {
        outReport.Issue = HumanFitIssue::InvalidPattern;
        return GenerationStatus::InvalidInput;
    }
    HumanWardrobe candidate;
    GenerationStatus status = TryResolveWardrobeChoice(library.Catalog,
                                                       request.ChoiceId,
                                                       request.Dyes,
                                                       inoutCache,
                                                       candidate.Assembly,
                                                       outReport.Assembly,
                                                       &outReport.Stages);
    if (status != GenerationStatus::Success)
    {
        outReport.Issue = HumanFitIssue::Assembly;
        return status;
    }
    OutfitPlan plan;
    status = TryPlanOutfit(rig, library, request, candidate, plan, outReport);
    if (status == GenerationStatus::Success)
    {
        status = TryComputeFitKey(rig, library, request, plan, candidate, outReport);
    }
    if (status != GenerationStatus::Success)
    {
        return status;
    }
    if (candidate.FitKey == inoutWardrobe.FitKey && inoutWardrobe.Samples.GetSize() != 0)
    {
        inoutWardrobe.Assembly = foundation::Move(candidate.Assembly);
        outReport.HasReusedFit = true;
        return GenerationStatus::Success;
    }
    status = TryBindAndMeasure(rig, library, request, plan, candidate, outReport);
    if (status == GenerationStatus::Success)
    {
        inoutWardrobe = foundation::Move(candidate);
    }
    return status;
}
} // namespace ludus::content::procedural
