#include <ludus/content/procedural/character/human_rig.h>

#include "human_rig_test_support.h"

#include <ludus/animation/pose.hpp>

namespace
{
using namespace ludus::content::procedural;
using namespace ludus::content::procedural::human_test;
using ludus::animation::AnimationStatus;
using ludus::content::Bytes;
using ludus::foundation::Array;
using ludus::foundation::float32;
using ludus::foundation::float64;
using ludus::foundation::StaticArray;
using ludus::foundation::math::Abs;
using ludus::foundation::math::Affine3;
using ludus::foundation::math::Max;

/// Limit of the independent float64 reconstruction; float32 storage of a two-metre body rounds near 2.4e-7 m.
constexpr float64 RECONSTRUCTION_METRES = 2e-6;
constexpr float64 WEIGHT_TOLERANCE = 1e-6;
constexpr usize JOINT_COUNT = 21;
constexpr usize SOCKET_COUNT = 7;
constexpr uint64 FIRST_SOCKET_ID = 101;
constexpr usize LEVEL_COUNT = 2;
constexpr usize FULL_VERTICES = 468;
constexpr usize DISTANT_VERTICES = 352;

constexpr StaticArray<std::string_view, 4> BUILDS{{"neutral", "short", "tall", "held-out"}};
/// Muscularity and soft tissue move the surface but no joint guide.
constexpr std::string_view MUSCULAR = R"({"schema":1,"controls":{"muscularity":0.8},"measurements":{}})";

// A vertex keeps bounded, normalized influences on distinct joints in skeleton order.
void CheckInfluences(const HumanSkinLevel& level)
{
    bool isBounded = true;
    float64 worstSum = 0;
    for (const HumanSkinVertex& vertex : level.Vertices)
    {
        float64 sum = 0;
        bool hasEnded = false;
        for (usize i = 0; i < MAX_HUMAN_INFLUENCES; ++i)
        {
            const float64 weight = static_cast<float64>(vertex.Weights[i]);
            isBounded =
                isBounded == true && weight >= 0 && weight <= 1 && vertex.Palette[i] < level.Binding.GetPaletteSize();
            hasEnded = hasEnded == true || weight == 0;
            isBounded = isBounded == true && (hasEnded == false || (weight == 0 && vertex.Palette[i] == 0));
            isBounded = isBounded == true && (i == 0 || hasEnded == true || vertex.Palette[i - 1] < vertex.Palette[i]);
            sum += weight;
        }
        worstSum = Max(worstSum, Abs(sum - 1));
    }
    CHECK(isBounded == true);
    CHECK(worstSum <= WEIGHT_TOLERANCE);
}

// Skin the rest pose with the oracle and through Animation; both must return the bind positions.
void CheckBindReconstruction(const HumanRig& rig)
{
    const Array<Rigid> rest = ComposePose(rig.Skeleton, ReadRest(rig.Skeleton));
    ludus::animation::LocalPose local;
    ludus::animation::ComponentPose component;
    REQUIRE(TryPrepareLocalPose(rig.Skeleton, local) == AnimationStatus::Success);
    REQUIRE(TryPrepareComponentPose(rig.Skeleton, component) == AnimationStatus::Success);
    REQUIRE(TryEvaluateComponentPose(rig.Skeleton, local, component) == AnimationStatus::Success);
    for (const HumanSkinLevel& level : rig.Levels)
    {
        Array<Affine3> palette;
        Array<Vector3> skinned;
        palette.Resize(level.Binding.GetPaletteSize());
        skinned.Resize(level.Positions.GetSize());
        REQUIRE(TryComputeSkinningPalette(level.Binding, component, palette) == AnimationStatus::Success);
        REQUIRE(TrySkinHumanLevel(level, palette, skinned) == true);
        float64 worstEngine = 0;
        float64 worstOracle = 0;
        for (usize v = 0; v < skinned.GetSize(); ++v)
        {
            const Vector3d bind = Widen(level.Positions[v]);
            worstEngine = Max(worstEngine, Distance(Widen(skinned[v]), bind));
            worstOracle = Max(worstOracle, Distance(SkinVertex(level, rest, v, rest), bind));
        }
        INFO(level.Level.View() << ": engine " << worstEngine << " m, oracle " << worstOracle << " m");
        CHECK(worstEngine <= RECONSTRUCTION_METRES);
        CHECK(worstOracle <= RECONSTRUCTION_METRES);
        CHECK(level.BindError <= rig.Tolerances.BindReconstruction);
    }
}

struct RigSession : RigFixture
{
    RigCook Session;

    // A failed cook leaves the accepted generation and the caller's rig unchanged.
    void
    CheckRejected(std::string_view recipe, std::string_view manifest, std::string_view skin, GenerationStatus expected)
    {
        const GenerationDigest accepted = Session.Coordinator.GetAccepted().Digest;
        const uint64 revision = Session.Coordinator.GetAcceptedRevision();
        const GenerationDigest definition = Session.Rig.Definition;
        const ludus::foundation::Fingerprint128 compatibility = Session.Rig.Skeleton.GetCompatibility();
        REQUIRE(Run(Session, recipe, manifest, skin) == expected);
        CHECK(Session.Coordinator.GetAcceptedRevision() == revision);
        CHECK(Session.Coordinator.GetAccepted().Digest == accepted);
        CHECK(Session.Rig.Definition == definition);
        CHECK(Session.Rig.Skeleton.GetCompatibility() == compatibility);
        REQUIRE(Session.Rig.Levels.GetSize() == LEVEL_COUNT);
        CHECK(Session.Rig.Levels[FULL_LEVEL].Binding.GetCompatibility() == compatibility);
    }

    void CheckRejectedRig(std::string_view before, std::string_view after, GenerationStatus expected)
    {
        INFO(before << " -> " << after);
        const Bytes recipe = ReadBuild("neutral");
        const Bytes manifest = Replace(View(Manifest), before, after);
        CheckRejected(View(recipe), View(manifest), View(Skin), expected);
    }

    void CheckRejectedSkin(std::string_view before, std::string_view after, HumanRigIssue issue)
    {
        INFO(before << " -> " << after);
        const Bytes recipe = ReadBuild("neutral");
        const Bytes skin = Replace(View(Skin), before, after);
        const Bytes digest = FormatSha(Borrow(View(skin)));
        const Bytes manifest = Replace(View(Manifest), SKIN_SHA, View(digest));
        CheckRejected(View(recipe), View(manifest), View(skin), GenerationStatus::InvalidInput);
        CHECK(Session.Report.Issue == issue);
        CHECK(Session.Report.Document == HumanRigDocument::Skin);
    }
};
} // namespace

TEST_CASE_METHOD(RigSession, "Every build keeps joint and socket IDs, bounded influences and its bind shape")
{
    GenerationDigest weights;
    for (const std::string_view build : BUILDS)
    {
        INFO(build);
        Build(Session, build);
        const HumanRig& rig = Session.Rig;
        REQUIRE(rig.Joints.GetSize() == JOINT_COUNT);
        REQUIRE(rig.Skeleton.GetJointCount() == JOINT_COUNT);
        for (usize j = 0; j < JOINT_COUNT; ++j)
        {
            CHECK(rig.Skeleton.GetJoints()[j].JointId == j + 1);
        }
        CHECK(FindJoint(rig, "left-wrist") == 7);
        REQUIRE(rig.Sockets.GetSize() == SOCKET_COUNT);
        for (usize s = 0; s < SOCKET_COUNT; ++s)
        {
            CHECK(rig.Sockets[s].SocketId == FIRST_SOCKET_ID + s);
        }
        CHECK(rig.Sockets[3].Socket.View() == "left-grip");
        CHECK(rig.Joints[rig.Sockets[3].Joint].View() == "left-hand");

        REQUIRE(rig.Levels.GetSize() == LEVEL_COUNT);
        CHECK(rig.Levels[FULL_LEVEL].Level.View() == "full");
        CHECK(rig.Levels[FULL_LEVEL].Positions.GetSize() == FULL_VERTICES);
        CHECK(rig.Levels[DISTANT_LEVEL].Level.View() == "distant");
        CHECK(rig.Levels[DISTANT_LEVEL].Positions.GetSize() == DISTANT_VERTICES);
        for (const HumanSkinLevel& level : rig.Levels)
        {
            CheckInfluences(level);
        }
        CheckBindReconstruction(rig);

        // Weight transfer reads no shape.
        if (build == BUILDS[0])
        {
            weights = rig.Weights;
        }
        CHECK(rig.Weights == weights);
    }
}

TEST_CASE_METHOD(RigSession, "Simplified levels copy canonical influences by vertex correspondence")
{
    Build(Session, "held-out");
    const HumanSkinLevel& full = Session.Rig.Levels[FULL_LEVEL];
    const HumanSkinLevel& distant = Session.Rig.Levels[DISTANT_LEVEL];
    bool isCopied = true;
    for (usize v = 0; v < distant.Vertices.GetSize(); ++v)
    {
        const uint32 source = distant.SourceVertices[v];
        isCopied =
            isCopied == true && full.SourceVertices[source] == source && distant.Positions[v] == full.Positions[source];
        for (usize i = 0; i < MAX_HUMAN_INFLUENCES; ++i)
        {
            const uint32 joint = distant.Binding.GetJointIndices()[distant.Vertices[v].Palette[i]];
            const uint32 canonical = full.Binding.GetJointIndices()[full.Vertices[source].Palette[i]];
            isCopied = isCopied == true && distant.Vertices[v].Weights[i] == full.Vertices[source].Weights[i] &&
                       (distant.Vertices[v].Weights[i] == 0 || joint == canonical);
        }
    }
    CHECK(isCopied == true);

    // The authored rib correction halves the shoulder's weight and gives the rest to the chest.
    RigCook uncorrected;
    const Bytes recipe = ReadBuild("held-out");
    const Bytes manifest = Replace(View(Manifest),
                                   R"("to": "chest", "fraction": 0.5, "vertices": [62, 63, 64])",
                                   R"("to": "chest", "fraction": 0.5, "vertices": [62, 63])");
    REQUIRE(Run(uncorrected, View(recipe), View(manifest), View(Skin)) == GenerationStatus::Success);
    constexpr usize RIB_VERTEX = 64;
    const uint32 shoulder = FindJoint(Session.Rig, "left-shoulder");
    const uint32 chest = FindJoint(Session.Rig, "chest");
    const auto readWeight = [](const HumanSkinLevel& level, uint32 joint) {
        float64 weight = 0;
        for (usize i = 0; i < MAX_HUMAN_INFLUENCES; ++i)
        {
            if (level.Binding.GetJointIndices()[level.Vertices[RIB_VERTEX].Palette[i]] == joint)
            {
                weight += static_cast<float64>(level.Vertices[RIB_VERTEX].Weights[i]);
            }
        }
        return weight;
    };
    const HumanSkinLevel& before = uncorrected.Rig.Levels[FULL_LEVEL];
    const float64 moved = readWeight(before, shoulder) * 0.5;
    REQUIRE(moved > 0);
    CHECK(Abs(readWeight(full, shoulder) - moved) <= WEIGHT_TOLERANCE);
    CHECK(Abs(readWeight(full, chest) - readWeight(before, chest) - moved) <= WEIGHT_TOLERANCE);
}

TEST_CASE_METHOD(RigSession, "A proportion edit reuses the weights and a muscularity edit keeps the skeleton")
{
    Build(Session, "neutral");
    REQUIRE(Session.Trace.GetRecords().GetSize() == RIG_STAGES);
    CHECK(Session.Trace.GetRecords()[WEIGHT_RECORD].Outcome == GenerationStageOutcome::Executed);
    const ludus::foundation::Fingerprint128 neutral = Session.Rig.Skeleton.GetCompatibility();
    const GenerationDigest bindings = Session.Rig.Bindings;

    REQUIRE(Run(Session, MUSCULAR) == GenerationStatus::Success);
    CHECK(Session.Trace.GetRecords()[WEIGHT_RECORD].Outcome == GenerationStageOutcome::CacheHit);
    CHECK(Session.Rig.Skeleton.GetCompatibility() == neutral);
    CHECK(Session.Rig.Bindings != bindings);
    CheckBindReconstruction(Session.Rig);

    Build(Session, "held-out");
    REQUIRE(Session.Trace.GetRecords().GetSize() == RIG_STAGES);
    for (usize i = 0; i < RIG_STAGES; ++i)
    {
        INFO("stage " << i);
        CHECK(Session.Trace.GetRecords()[i].Outcome ==
              (i == WEIGHT_RECORD ? GenerationStageOutcome::CacheHit : GenerationStageOutcome::Executed));
    }
    CHECK(Session.Rig.Skeleton.GetCompatibility() != neutral);
}

TEST_CASE_METHOD(RigSession, "An old binding is rejected on the adapted skeleton")
{
    Build(Session, "neutral");
    RigCook other;
    Build(other, "held-out");
    const HumanSkinLevel& old = Session.Rig.Levels[FULL_LEVEL];
    ludus::animation::LocalPose local;
    ludus::animation::ComponentPose component;
    REQUIRE(TryPrepareLocalPose(other.Rig.Skeleton, local) == AnimationStatus::Success);
    REQUIRE(TryPrepareComponentPose(other.Rig.Skeleton, component) == AnimationStatus::Success);
    REQUIRE(TryEvaluateComponentPose(other.Rig.Skeleton, local, component) == AnimationStatus::Success);
    Array<Affine3> palette;
    palette.Resize(old.Binding.GetPaletteSize());
    CHECK(TryComputeSkinningPalette(old.Binding, component, palette) == AnimationStatus::IncompatibleSkeleton);

    // The fingerprint recorded with the bind transforms is checked again when a binding is prepared.
    Array<ludus::animation::SkinBindingJointRecord> records;
    for (usize p = 0; p < old.Binding.GetPaletteSize(); ++p)
    {
        const uint32 joint = old.Binding.GetJointIndices()[p];
        records.Add(
        {
            .JointId = Session.Rig.Skeleton.GetJoints()[joint].JointId,
            .InverseBindComponent = old.Binding.GetInverseBindTransforms()[p],
        });
    }
    const ludus::animation::SkinBindingPackage stale
    {
        .SkeletonCompatibility = old.Binding.GetCompatibility(),
        .Palette = {records.GetData(), records.GetSize()},
    };
    ludus::animation::SkinBinding binding;
    CHECK(TryPrepareSkinBinding(other.Rig.Skeleton, stale, {}, binding) == AnimationStatus::IncompatibleSkeleton);
    CHECK(binding.IsPrepared() == false);
}

TEST_CASE_METHOD(RigSession, "Reordered rig documents replay byte-for-byte on a cold and warm cache")
{
    Build(Session, "held-out");
    const GenerationManifest& accepted = Session.Coordinator.GetAccepted();
    const GenerationDigest digest = accepted.Digest;
    Array<Array<uint8>> products;
    for (const GenerationProduct& product : accepted.Products)
    {
        products.Add(product.Bytes);
    }
    const Bytes recipe = ReadBuild("held-out");
    // Object members, and the influences within one vertex, carry no order.
    const Bytes joints = Replace(View(Manifest),
                                 R"("id": 1, "aim": "spine", "pole": [0, 0, 1], "offsetMetres": [0, 0, 0])",
                                 R"("offsetMetres": [0, 0, 0], "pole": [0, 0, 1], "aim": "spine", "id": 1)");
    const Bytes skin = Replace(View(Skin), "[0, 0.7565, 13, 0.2435]", "[13, 0.2435, 0, 0.7565]");
    const Bytes skinDigest = FormatSha(Borrow(View(skin)));
    const Bytes manifest = Replace(View(joints), SKIN_SHA, View(skinDigest));
    const auto replay = [&](RigCook& inoutCook, GenerationStageOutcome expected) {
        REQUIRE(Run(inoutCook, View(recipe), View(manifest), View(skin)) == GenerationStatus::Success);
        REQUIRE(inoutCook.Trace.GetRecords().GetSize() == RIG_STAGES);
        const GenerationManifest& result = inoutCook.Coordinator.GetAccepted();
        CHECK(result.Digest == digest);
        REQUIRE(result.Products.GetSize() == products.GetSize());
        for (usize i = 0; i < products.GetSize(); ++i)
        {
            INFO("stage " << i);
            CHECK(inoutCook.Trace.GetRecords()[i].Outcome == expected);
            CHECK(AreEqual(result.Products[i].Bytes, products[i]) == true);
        }
    };
    RigCook cold;
    replay(cold, GenerationStageOutcome::Executed);
    replay(Session, GenerationStageOutcome::CacheHit);
}

TEST_CASE_METHOD(RigSession, "Invalid rigs preserve the accepted bindings and name the failure")
{
    Build(Session, "tall");
    const HumanRigReport& report = Session.Report;
    const Bytes neutral = ReadBuild("neutral");

    // A shape the body cook rejects keeps its own report and repair.
    CheckRejected(R"({"schema":1,"controls":{"height":1.5},"measurements":{}})",
                  View(Manifest),
                  View(Skin),
                  GenerationStatus::InvalidInput);
    CHECK(report.Issue == HumanRigIssue::RejectedBody);
    CHECK(report.Body.Issue == HumanBodyIssue::ControlOutOfRange);
    CHECK(report.Body.RepairValue == 1);

    // Stale fingerprints: the family revision, the topology and the skin bytes.
    CheckRejectedRig("\"familyRevision\": 1", "\"familyRevision\": 2", GenerationStatus::ConstraintFailed);
    CHECK(report.Issue == HumanRigIssue::StaleRig);
    CHECK(report.Document == HumanRigDocument::Rig);
    CheckRejectedRig(NEUTRAL_TRIANGLES, NEUTRAL_POSITIONS, GenerationStatus::ConstraintFailed);
    CHECK(report.Issue == HumanRigIssue::StaleRig);
    const Bytes edited = Replace(View(Skin), "0.7565, 13, 0.2435", "0.7564, 13, 0.2436");
    CheckRejected(View(neutral), View(Manifest), View(edited), GenerationStatus::ConstraintFailed);
    CHECK(report.Issue == HumanRigIssue::StaleRig);
    CHECK(report.Document == HumanRigDocument::Skin);

    CheckRejectedRig("\"spine\": {\"id\": 2", "\"spine\": {\"id\": 1", GenerationStatus::InvalidInput);
    CHECK(report.Issue == HumanRigIssue::InvalidPersistentId);
    CHECK(report.Subject.View() == "spine");
    CHECK(report.Element == 1);
    CheckRejectedRig("\"back\": {\"id\": 102", "\"back\": {\"id\": 0", GenerationStatus::InvalidInput);
    CHECK(report.Issue == HumanRigIssue::InvalidPersistentId);
    CHECK(report.Subject.View() == "back");

    // A pole along the bone leaves the frame's twist undefined.
    CheckRejectedRig(R"("aim": "chest", "pole": [0, 0, 1])",
                     R"("aim": "chest", "pole": [0, 1, 0])",
                     GenerationStatus::ConstraintFailed);
    CHECK(report.Issue == HumanRigIssue::DegenerateFrame);
    CHECK(report.Subject.View() == "spine");
    // Children listed before their parent fail in Animation's terms.
    CheckRejectedRig(R"("pelvis", "spine", "chest")",
                     R"("spine", "pelvis", "chest")",
                     GenerationStatus::ConstraintFailed);
    CHECK(report.Issue == HumanRigIssue::InvalidSkeleton);
    CHECK(report.Animation == AnimationStatus::InvalidHierarchy);
    // Interleaved branches are not contiguous subtrees.
    CheckRejectedRig(R"("left-foot", "right-hip")", R"("right-hip", "left-foot")", GenerationStatus::ConstraintFailed);
    CHECK(report.Issue == HumanRigIssue::InvalidSkeleton);

    CheckRejectedRig(R"("from": "left-shoulder")", R"("from": "right-knee")", GenerationStatus::InvalidInput);
    CHECK(report.Issue == HumanRigIssue::InvalidCorrection);
    CHECK(report.Subject.View() == "left-ribs");
    CHECK(report.Element == 62);
    CheckRejectedRig("\"bindReconstructionMetres\": 1e-05",
                     "\"bindReconstructionMetres\": 1e-12",
                     GenerationStatus::ConstraintFailed);
    CHECK(report.Issue == HumanRigIssue::BindMismatch);
    CHECK(report.Value > report.Limit);

    const auto rejectDocument = [&](std::string_view before, std::string_view after) {
        CheckRejectedRig(before, after, GenerationStatus::InvalidInput);
        CHECK(report.Issue == HumanRigIssue::InvalidDocument);
        CHECK(report.Document == HumanRigDocument::Rig);
    };
    rejectDocument("\"schema\": 1", "\"schema\": 2");
    rejectDocument("\"aim\": \"spine\"", "\"aim\": \"tail\"");
    rejectDocument("\"joint\": \"chest\"", "\"joint\": \"tail\"");
    rejectDocument("\"vertices\": [190]", "\"vertices\": [468]");
    rejectDocument("\"vertices\": [190]", "\"vertices\": []");
    rejectDocument("\"fraction\": 0.5", "\"fraction\": 1.5");
    rejectDocument("[289, 290, 291,", "[289, 291, 290,");
    rejectDocument("\"minimumLoopRatio\": 0.6", "\"minimumLoopRatio\": 0");
    rejectDocument("\"offsetMetres\": [0, 0, 0]", "\"offsetMetres\": [0, NaN, 0]");

    CheckRejectedSkin("[0, 0.7565, 13, 0.2435]", "[0, 0.7565, 13, 0.2]", HumanRigIssue::UnnormalizedInfluence);
    CHECK(report.Element == 1);
    CheckRejectedSkin("[0, 0.7565, 13, 0.2435]", "[0, 1.2435, 13, -0.2435]", HumanRigIssue::InvalidInfluence);
    CheckRejectedSkin("[0, 0.7565, 13, 0.2435]", "[0, 0.7565, 0, 0.2435]", HumanRigIssue::InvalidInfluence);
    CheckRejectedSkin("[0, 0.7565, 13, 0.2435]", "[0, 0.7565, 21, 0.2435]", HumanRigIssue::InvalidInfluence);
    CheckRejectedSkin("[0, 0.7565, 13, 0.2435]",
                      "[0, 0.2, 1, 0.2, 2, 0.2, 3, 0.2, 4, 0.2]",
                      HumanRigIssue::InvalidInfluence);
    CHECK(report.Value == 5);
    CheckRejectedSkin("[0, 0.7565, 13, 0.2435]", "[]", HumanRigIssue::InvalidInfluence);
    CheckRejectedSkin("\"id\": \"distant\"", "\"id\": \"full\"", HumanRigIssue::InvalidDocument);

    Bytes oversized;
    REQUIRE(oversized.Resize(MAX_HUMAN_RIG_BYTES + 1));
    CheckRejected(View(neutral), View(oversized), View(Skin), GenerationStatus::CapacityExceeded);
    CHECK(report.Document == HumanRigDocument::Rig);
    REQUIRE(oversized.Resize(MAX_HUMAN_SKIN_BYTES + 1));
    CheckRejected(View(neutral), View(Manifest), View(oversized), GenerationStatus::CapacityExceeded);
    CHECK(report.Document == HumanRigDocument::Skin);

    REQUIRE(Run(Session, View(neutral)) == GenerationStatus::Success);
    CHECK(report.Issue == HumanRigIssue::None);
}

TEST_CASE_METHOD(RigSession, "A level triangle that turns over on the shaped surface is rejected by name")
{
    // A canonical-vertex triangle between the torso and the right leg: upright on the neutral mesh, turned over by
    // the held-out proportions. The canonical mesh does not contain it, so only the level check can find it.
    const Bytes skin = Replace(View(Skin), "\"triangles\": [", "\"triangles\": [[35, 71, 396], ");
    const Bytes digest = FormatSha(Borrow(View(skin)));
    const Bytes manifest = Replace(View(Manifest), SKIN_SHA, View(digest));
    const Bytes neutral = ReadBuild("neutral");
    REQUIRE(Run(Session, View(neutral), View(manifest), View(skin)) == GenerationStatus::Success);
    const Bytes recipe = ReadBuild("held-out");
    CheckRejected(View(recipe), View(manifest), View(skin), GenerationStatus::ConstraintFailed);
    CHECK(Session.Report.Issue == HumanRigIssue::CollapsedLevel);
    CHECK(Session.Report.Subject.View() == "distant");
    CHECK(Session.Report.Element == 0);
    CHECK(Session.Report.Value < Session.Report.Limit);
}

TEST_CASE_METHOD(RigSession, "Skinning rejects views of the wrong size without writing")
{
    Build(Session, "neutral");
    const HumanSkinLevel& level = Session.Rig.Levels[DISTANT_LEVEL];
    Array<Affine3> palette;
    Array<Vector3> positions;
    palette.Resize(level.Binding.GetPaletteSize());
    positions.Resize(level.Positions.GetSize());
    CHECK(TrySkinHumanLevel(level, palette, positions) == true);
    positions[0] = {1, 2, 3};
    const BorrowedView<const Affine3> shortPalette{palette.GetData(), palette.GetSize() - 1};
    CHECK(TrySkinHumanLevel(level, shortPalette, positions) == false);
    const BorrowedView<Vector3> shortPositions{positions.GetData(), positions.GetSize() - 1};
    CHECK(TrySkinHumanLevel(level, palette, shortPositions) == false);
    CHECK(positions[0] == Vector3{1, 2, 3});
}
