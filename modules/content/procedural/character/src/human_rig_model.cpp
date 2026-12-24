#include "internal/human_rig_model.h"

#include <ludus/foundation/math/scalar.hpp>

#include <string_view>

namespace ludus::content::procedural::human
{
namespace
{
using foundation::Array;
using namespace foundation::math;
using foundation::parsing::JsonArrayReader;

constexpr uint64 RIG_VERSION = 1;
constexpr uint64 SKIN_VERSION = 1;
/// A joint index and its weight.
constexpr usize INFLUENCE_FIELDS = 2;
constexpr usize LEG_JOINTS = LIMB_CHAIN_GUIDES * 2;

GenerationStatus RejectDocument(HumanRigDocument document, GenerationStatus status, HumanRigReport& outReport) noexcept
{
    const HumanRigIssue issue =
        status == GenerationStatus::InvalidInput ? HumanRigIssue::InvalidDocument : HumanRigIssue::None;
    return RejectRig(document, issue, status, outReport);
}

GenerationStatus RejectId(HumanRigDocument document,
                          HumanRigIssue issue,
                          std::string_view subject,
                          uint64 element,
                          HumanRigReport& outReport) noexcept
{
    SetReportId(subject, outReport.Subject);
    outReport.Element = element;
    return RejectRig(document, issue, GenerationStatus::InvalidInput, outReport);
}

/// Read a JSON integer below a limit.
bool TryReadIndex(JsonValue value, usize limit, uint32& outIndex) noexcept
{
    uint64 index = 0;
    if (value.Integer(index) == false || index >= limit)
    {
        return false;
    }
    outIndex = static_cast<uint32>(index);
    return true;
}

/// Read a joint name; an empty name is allowed only when canBeEmpty and reads as NO_INDEX.
bool TryReadJoint(JsonValue value, const Array<RigJoint>& joints, bool canBeEmpty, uint32& outJoint) noexcept
{
    std::string_view name;
    if (value.String(name) == false)
    {
        return false;
    }
    if (name.empty() == true)
    {
        outJoint = NO_INDEX;
        return canBeEmpty;
    }
    const uint32 joint = FindId(joints, name);
    if (joint == NO_INDEX)
    {
        return false;
    }
    outJoint = joint;
    return true;
}

/// Read distinct canonical vertices.
bool TryReadVertices(JsonValue value, usize vertexCount, Array<uint32>& outVertices) noexcept
{
    if (value.Count() == 0 || value.Count() > vertexCount || outVertices.TryResize(value.Count()) == false)
    {
        return false;
    }
    for (usize i = 0; i < value.Count(); ++i)
    {
        if (TryReadIndex(value.At(i), vertexCount, outVertices[i]) == false)
        {
            return false;
        }
        for (usize j = 0; j < i; ++j)
        {
            if (outVertices[j] == outVertices[i])
            {
                return false;
            }
        }
    }
    return true;
}

GenerationStatus
TryReadJoints(JsonValue root, const FamilyModel& family, RigModel& inoutModel, HumanRigReport& outReport) noexcept
{
    const JsonValue records = root.Get("joints");
    Array<RigJoint>& joints = inoutModel.Joints;
    if (root.Get("jointOrder").Count() != family.Guides.GetSize() ||
        TryReadOrder(root.Get("jointOrder"), records, MAX_HUMAN_GUIDES, joints) == false)
    {
        return RejectDocument(HumanRigDocument::Rig, GenerationStatus::InvalidInput, outReport);
    }
    for (usize i = 0; i < joints.GetSize(); ++i)
    {
        RigJoint& joint = joints[i];
        const JsonValue record = records.Get(joint.Id.View());
        joint.Guide = NO_INDEX;
        for (usize g = 0; g < family.Guides.GetSize(); ++g)
        {
            if (family.Guides[g].Name == joint.Id.View())
            {
                joint.Guide = static_cast<uint32>(g);
            }
        }
        if (joint.Guide == NO_INDEX || record.Fields({"id", "aim", "pole", "offsetMetres"}) == false ||
            record.Get("id").Integer(joint.JointId) == false ||
            TryReadJoint(record.Get("aim"), joints, true, joint.Aim) == false || joint.Aim == i ||
            TryReadVector(record.Get("pole"), joint.Pole) == false ||
            TryReadVector(record.Get("offsetMetres"), joint.Offset) == false)
        {
            return RejectId(HumanRigDocument::Rig, HumanRigIssue::InvalidDocument, joint.Id.View(), 0, outReport);
        }
        bool isUnique = joint.JointId != 0;
        for (usize j = 0; j < i; ++j)
        {
            isUnique = isUnique == true && joints[j].JointId != joint.JointId;
        }
        if (isUnique == false)
        {
            return RejectId(HumanRigDocument::Rig,
                            HumanRigIssue::InvalidPersistentId,
                            joint.Id.View(),
                            joint.JointId,
                            outReport);
        }
    }
    for (RigJoint& joint : joints)
    {
        const uint32 parentGuide = family.Guides[joint.Guide].Parent;
        for (usize i = 0; i < joints.GetSize(); ++i)
        {
            if (joints[i].Guide == parentGuide)
            {
                joint.Parent = static_cast<uint32>(i);
            }
        }
    }
    return GenerationStatus::Success;
}

GenerationStatus
TryReadSockets(JsonValue root, usize vertexCount, RigModel& inoutModel, HumanRigReport& outReport) noexcept
{
    const JsonValue records = root.Get("sockets");
    Array<RigSocket>& sockets = inoutModel.Sockets;
    if (TryReadOrder(root.Get("socketOrder"), records, MAX_HUMAN_SOCKETS, sockets) == false)
    {
        return RejectDocument(HumanRigDocument::Rig, GenerationStatus::InvalidInput, outReport);
    }
    for (usize i = 0; i < sockets.GetSize(); ++i)
    {
        RigSocket& socket = sockets[i];
        const JsonValue record = records.Get(socket.Id.View());
        const JsonValue vertices = record.Get("vertices");
        Array<uint32> anchor;
        if (record.Fields({"id", "joint", "vertices", "offsetMetres"}) == false ||
            record.Get("id").Integer(socket.SocketId) == false ||
            TryReadJoint(record.Get("joint"), inoutModel.Joints, false, socket.Joint) == false ||
            vertices.Count() > MAX_HUMAN_SOCKET_VERTICES || TryReadVertices(vertices, vertexCount, anchor) == false ||
            TryReadVector(record.Get("offsetMetres"), socket.Offset) == false)
        {
            return RejectId(HumanRigDocument::Rig, HumanRigIssue::InvalidDocument, socket.Id.View(), 0, outReport);
        }
        socket.VertexCount = anchor.GetSize();
        for (usize v = 0; v < anchor.GetSize(); ++v)
        {
            socket.Vertices[v] = anchor[v];
        }
        bool isUnique = socket.SocketId != 0;
        for (usize j = 0; j < i; ++j)
        {
            isUnique = isUnique == true && sockets[j].SocketId != socket.SocketId;
        }
        if (isUnique == false)
        {
            return RejectId(HumanRigDocument::Rig,
                            HumanRigIssue::InvalidPersistentId,
                            socket.Id.View(),
                            socket.SocketId,
                            outReport);
        }
    }
    return GenerationStatus::Success;
}

bool TryReadCorrections(JsonValue records, usize vertexCount, RigModel& inoutModel) noexcept
{
    if (records.Array() == false || records.Count() > MAX_HUMAN_WEIGHT_CORRECTIONS ||
        inoutModel.Corrections.TryResize(records.Count()) == false)
    {
        return false;
    }
    for (usize i = 0; i < records.Count(); ++i)
    {
        const JsonValue record = records.At(i);
        RigCorrection& correction = inoutModel.Corrections[i];
        std::string_view id;
        if (record.Fields({"id", "from", "to", "fraction", "vertices"}) == false ||
            TryReadId(record.Get("id"), id) == false || FindId(inoutModel.Corrections, id) != NO_INDEX ||
            correction.Id.Set(id) == false ||
            TryReadJoint(record.Get("from"), inoutModel.Joints, false, correction.From) == false ||
            TryReadJoint(record.Get("to"), inoutModel.Joints, false, correction.To) == false ||
            correction.From == correction.To || TryReadFinite(record.Get("fraction"), correction.Fraction) == false ||
            correction.Fraction <= 0 || correction.Fraction > 1 ||
            TryReadVertices(record.Get("vertices"), vertexCount, correction.Vertices) == false)
        {
            return false;
        }
    }
    return true;
}

bool TryReadLoops(JsonValue root, const FamilyModel& family, RigModel& inoutModel) noexcept
{
    const JsonValue records = root.Get("loops");
    if (TryReadOrder(root.Get("loopOrder"), records, MAX_HUMAN_JOINT_LOOPS, inoutModel.Loops) == false)
    {
        return false;
    }
    for (RigLoop& loop : inoutModel.Loops)
    {
        const JsonValue record = records.Get(loop.Id.View());
        if (record.Fields({"joint", "vertices"}) == false ||
            TryReadJoint(record.Get("joint"), inoutModel.Joints, false, loop.Joint) == false ||
            TryReadVertices(record.Get("vertices"), family.Points.GetSize(), loop.Vertices) == false ||
            IsConnectedLoop(family.Faces, {loop.Vertices.GetData(), loop.Vertices.GetSize()}) == false)
        {
            return false;
        }
    }
    return true;
}

bool TryReadTolerances(JsonValue record, HumanRigTolerances& outTolerances) noexcept
{
    HumanRigTolerances tolerances;
    if (record.Fields({"bindReconstructionMetres",
                       "contactSlipMetres",
                       "groundGapMetres",
                       "socketDriftMetres",
                       "minimumLoopRatio",
                       "maximumLoopRatio",
                       "levelDistanceMetres"}) == false ||
        TryReadFinite(record.Get("bindReconstructionMetres"), tolerances.BindReconstruction) == false ||
        TryReadFinite(record.Get("contactSlipMetres"), tolerances.ContactSlip) == false ||
        TryReadFinite(record.Get("groundGapMetres"), tolerances.GroundGap) == false ||
        TryReadFinite(record.Get("socketDriftMetres"), tolerances.SocketDrift) == false ||
        TryReadFinite(record.Get("minimumLoopRatio"), tolerances.MinimumLoopRatio) == false ||
        TryReadFinite(record.Get("maximumLoopRatio"), tolerances.MaximumLoopRatio) == false ||
        TryReadFinite(record.Get("levelDistanceMetres"), tolerances.LevelDistance) == false ||
        tolerances.BindReconstruction <= 0 || tolerances.ContactSlip <= 0 || tolerances.GroundGap <= 0 ||
        tolerances.SocketDrift <= 0 || tolerances.MinimumLoopRatio <= 0 || tolerances.MinimumLoopRatio > 1 ||
        tolerances.MaximumLoopRatio < 1 || tolerances.LevelDistance <= 0)
    {
        return false;
    }
    outTolerances = tolerances;
    return true;
}

/// Read one [joint, weight, ...] row against the document's joint list.
GenerationStatus TryReadInfluences(JsonValue row,
                                   const Array<uint32>& joints,
                                   uint32 vertex,
                                   RigInfluences& outInfluences,
                                   HumanRigReport& outReport) noexcept
{
    const auto reject = [&](HumanRigIssue issue, const BrokenLimit& broken) noexcept {
        outReport.Value = broken.Value;
        outReport.Limit = broken.Limit;
        return RejectId(HumanRigDocument::Skin, issue, {}, vertex, outReport);
    };
    const usize count = row.Count() / INFLUENCE_FIELDS;
    if (count == 0 || count > MAX_HUMAN_INFLUENCES || row.Count() % INFLUENCE_FIELDS != 0)
    {
        return reject(HumanRigIssue::InvalidInfluence,
                      { .Value = static_cast<float64>(count), .Limit = MAX_HUMAN_INFLUENCES });
    }
    RigInfluences influences;
    float64 sum = 0;
    for (usize i = 0; i < count; ++i)
    {
        uint32 index = 0;
        float64 weight = 0;
        if (TryReadIndex(row.At(i * INFLUENCE_FIELDS), joints.GetSize(), index) == false ||
            TryReadFinite(row.At((i * INFLUENCE_FIELDS) + 1), weight) == false || weight <= 0 || weight > 1)
        {
            return reject(HumanRigIssue::InvalidInfluence, { .Value = weight, .Limit = 1 });
        }
        // Insert in joint order so the authored order does not change the product.
        const uint32 joint = joints[index];
        usize slot = influences.Count;
        while (slot > 0 && influences.Joints[slot - 1] > joint)
        {
            influences.Joints[slot] = influences.Joints[slot - 1];
            influences.Weights[slot] = influences.Weights[slot - 1];
            --slot;
        }
        if (slot > 0 && influences.Joints[slot - 1] == joint)
        {
            return reject(HumanRigIssue::InvalidInfluence, { .Value = weight, .Limit = 1 });
        }
        influences.Joints[slot] = joint;
        influences.Weights[slot] = weight;
        ++influences.Count;
        sum += weight;
    }
    if (Abs(sum - 1) > HUMAN_INFLUENCE_TOLERANCE)
    {
        return reject(HumanRigIssue::UnnormalizedInfluence, { .Value = sum, .Limit = 1 });
    }
    outInfluences = influences;
    return GenerationStatus::Success;
}

/// Read simplified levels whose triangles use canonical vertices.
GenerationStatus
TryReadLevels(JsonValue levels, const FamilyModel& family, RigModel& inoutModel, HumanRigReport& outReport) noexcept
{
    if (levels.Array() == false || levels.Count() >= MAX_HUMAN_LEVELS ||
        inoutModel.Levels.TryResize(levels.Count() + 1) == false)
    {
        return RejectDocument(HumanRigDocument::Skin, GenerationStatus::InvalidInput, outReport);
    }
    RigLevel& full = inoutModel.Levels[FULL_LEVEL_INDEX];
    if (full.Id.Set(FULL_LEVEL) == false ||
        full.Faces.TryAddRange({family.Faces.GetData(), family.Faces.GetSize()}) == false)
    {
        return GenerationStatus::OutOfMemory;
    }
    for (usize l = 0; l < levels.Count(); ++l)
    {
        const JsonValue record = levels.At(l);
        const JsonValue triangles = record.Get("triangles");
        RigLevel& level = inoutModel.Levels[l + 1];
        std::string_view id;
        if (record.Fields({"id", "triangles"}) == false || TryReadId(record.Get("id"), id) == false ||
            FindId(inoutModel.Levels, id) != NO_INDEX || level.Id.Set(id) == false || triangles.Count() == 0 ||
            triangles.Count() > family.Faces.GetSize() || level.Faces.TryResize(triangles.Count()) == false)
        {
            return RejectId(HumanRigDocument::Skin, HumanRigIssue::InvalidDocument, id, 0, outReport);
        }
        JsonArrayReader faces(triangles);
        for (usize f = 0; f < level.Faces.GetSize(); ++f)
        {
            const JsonValue corners = faces.ReadNext();
            Triangle& face = level.Faces[f];
            bool isValid = corners.Count() == CORNERS;
            for (usize c = 0; c < CORNERS && isValid == true; ++c)
            {
                isValid = TryReadIndex(corners.At(c), family.Points.GetSize(), face[c]);
            }
            if (isValid == false || face[0] == face[1] || face[1] == face[2] || face[2] == face[0])
            {
                return RejectId(HumanRigDocument::Skin, HumanRigIssue::InvalidDocument, id, f, outReport);
            }
        }
    }
    return GenerationStatus::Success;
}

GenerationStatus
TryReadSkin(Input skin, const FamilyModel& family, RigModel& inoutModel, HumanRigReport& outReport) noexcept
{
    JsonDocument document;
    GenerationStatus status = ReadDocument(skin, MAX_HUMAN_SKIN_BYTES, document);
    if (status != GenerationStatus::Success)
    {
        return RejectDocument(HumanRigDocument::Skin, status, outReport);
    }
    const JsonValue root = document.Root();
    const JsonValue names = root.Get("joints");
    const JsonValue influences = root.Get("influences");
    uint64 schema = 0;
    Array<uint32> joints;
    if (root.Fields({"schema", "joints", "influences", "levels"}) == false ||
        root.Get("schema").Integer(schema) == false || schema != SKIN_VERSION || names.Count() == 0 ||
        names.Count() > inoutModel.Joints.GetSize() || influences.Count() != family.Points.GetSize())
    {
        return RejectDocument(HumanRigDocument::Skin, GenerationStatus::InvalidInput, outReport);
    }
    if (joints.TryResize(names.Count()) == false || inoutModel.Influences.TryResize(influences.Count()) == false)
    {
        return GenerationStatus::OutOfMemory;
    }
    for (usize i = 0; i < joints.GetSize(); ++i)
    {
        if (TryReadJoint(names.At(i), inoutModel.Joints, false, joints[i]) == false)
        {
            return RejectDocument(HumanRigDocument::Skin, GenerationStatus::InvalidInput, outReport);
        }
    }
    JsonArrayReader rows(influences);
    for (usize v = 0; v < inoutModel.Influences.GetSize(); ++v)
    {
        status =
            TryReadInfluences(rows.ReadNext(), joints, static_cast<uint32>(v), inoutModel.Influences[v], outReport);
        if (status != GenerationStatus::Success)
        {
            return status;
        }
    }
    return TryReadLevels(root.Get("levels"), family, inoutModel, outReport);
}
} // namespace

GenerationStatus
RejectRig(HumanRigDocument document, HumanRigIssue issue, GenerationStatus status, HumanRigReport& outReport) noexcept
{
    outReport.Document = document;
    outReport.Issue = issue;
    return status;
}

GenerationStatus TryReadRig(Input rig,
                            Input skin,
                            const FamilyModel& family,
                            const BodyModel& body,
                            RigModel& outModel,
                            HumanRigReport& outReport) noexcept
{
    if (rig.GetSize() > MAX_HUMAN_RIG_BYTES)
    {
        return RejectDocument(HumanRigDocument::Rig, GenerationStatus::CapacityExceeded, outReport);
    }
    if (skin.GetSize() > MAX_HUMAN_SKIN_BYTES)
    {
        return RejectDocument(HumanRigDocument::Skin, GenerationStatus::CapacityExceeded, outReport);
    }
    {
        JsonDocument document;
        GenerationStatus status = ReadDocument(rig, MAX_HUMAN_RIG_BYTES, document);
        if (status != GenerationStatus::Success)
        {
            return RejectDocument(HumanRigDocument::Rig, status, outReport);
        }
        const JsonValue root = document.Root();
        uint64 schema = 0;
        uint64 familyRevision = 0;
        std::string_view rigId;
        std::string_view familyId;
        std::string_view attribution;
        std::string_view license;
        GenerationDigest triangles;
        GenerationDigest skinDigest;
        if (root.Fields({"schema",
                         "rig",
                         "revision",
                         "skeletonId",
                         "family",
                         "familyRevision",
                         "trianglesSha256",
                         "skinSha256",
                         "attribution",
                         "license",
                         "jointOrder",
                         "joints",
                         "socketOrder",
                         "sockets",
                         "corrections",
                         "loopOrder",
                         "loops",
                         "tolerances"}) == false ||
            root.Get("schema").Integer(schema) == false || schema != RIG_VERSION ||
            TryReadId(root.Get("rig"), rigId) == false || outModel.Rig.Set(rigId) == false ||
            root.Get("revision").Integer(outModel.Revision) == false || outModel.Revision == 0 ||
            root.Get("skeletonId").Integer(outModel.SkeletonId) == false || outModel.SkeletonId == 0 ||
            TryReadId(root.Get("family"), familyId) == false ||
            root.Get("familyRevision").Integer(familyRevision) == false || familyRevision == 0 ||
            TryReadDigest(root.Get("trianglesSha256"), triangles) == false ||
            TryReadDigest(root.Get("skinSha256"), skinDigest) == false ||
            IsReadableText(root.Get("attribution")) == false || IsReadableText(root.Get("license")) == false ||
            root.Get("attribution").String(attribution) == false || root.Get("license").String(license) == false ||
            TryReadTolerances(root.Get("tolerances"), outModel.Tolerances) == false)
        {
            return RejectDocument(HumanRigDocument::Rig, GenerationStatus::InvalidInput, outReport);
        }
        if (familyId != family.Family || familyRevision != family.Revision || triangles != family.Triangles)
        {
            return RejectRig(HumanRigDocument::Rig,
                             HumanRigIssue::StaleRig,
                             GenerationStatus::ConstraintFailed,
                             outReport);
        }
        if (skinDigest != ComputeGenerationDigest(skin))
        {
            return RejectRig(HumanRigDocument::Skin,
                             HumanRigIssue::StaleRig,
                             GenerationStatus::ConstraintFailed,
                             outReport);
        }
        GenerationByteWriter provenance;
        WriteText(attribution, provenance);
        WriteText(license, provenance);
        if (provenance.HasFailed() == true)
        {
            return GenerationStatus::OutOfMemory;
        }
        outModel.Provenance = provenance.ComputeDigest();
        status = TryReadJoints(root, family, outModel, outReport);
        if (status == GenerationStatus::Success)
        {
            status = TryReadSockets(root, family.Points.GetSize(), outModel, outReport);
        }
        if (status != GenerationStatus::Success)
        {
            return status;
        }
        if (TryReadCorrections(root.Get("corrections"), family.Points.GetSize(), outModel) == false ||
            TryReadLoops(root, family, outModel) == false)
        {
            return RejectDocument(HumanRigDocument::Rig, GenerationStatus::InvalidInput, outReport);
        }
    }
    for (usize i = 0; i < LEG_JOINTS; ++i)
    {
        // The body lists the arm chains first.
        const uint32 guide = body.LimbGuides[LIMB_GUIDE_COUNT - LEG_JOINTS + i];
        for (usize j = 0; j < outModel.Joints.GetSize(); ++j)
        {
            if (outModel.Joints[j].Guide == guide)
            {
                outModel.LegJoints[i] = static_cast<uint32>(j);
            }
        }
    }
    return TryReadSkin(skin, family, outModel, outReport);
}
} // namespace ludus::content::procedural::human
