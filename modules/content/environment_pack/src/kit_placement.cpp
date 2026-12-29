#include "internal/kit_source.h"

#include <ludus/foundation/math/scalar.hpp>

namespace ludus::content::environment_pack
{
namespace
{
namespace math = foundation::math;

constexpr float64 PERCENT = 100.0;
constexpr float64 HALF_TURN_DEGREES = 180.0;
constexpr float64 QUARTER_TURN_DEGREES = 90.0;

/// Cosine and sine of a yaw. Quarter turns are exact, so grid-aligned pieces meet without rounding.
struct YawRotation final
{
    float64 Cosine = 1;
    float64 Sine = 0;
};

[[nodiscard]] YawRotation MakeYawRotation(float64 degrees) noexcept
{
    const float64 wrapped = WrapDegrees(degrees);
    if (wrapped == 0)
    {
        return {};
    }
    if (wrapped == QUARTER_TURN_DEGREES)
    {
        return { .Cosine = 0, .Sine = 1 };
    }
    if (wrapped == HALF_TURN_DEGREES)
    {
        return { .Cosine = -1, .Sine = 0 };
    }
    if (wrapped == HALF_TURN_DEGREES + QUARTER_TURN_DEGREES)
    {
        return { .Cosine = 0, .Sine = -1 };
    }
    const float64 radians = math::DegreesToRadians(wrapped);
    return { .Cosine = math::Cos(radians), .Sine = math::Sin(radians) };
}

/// Rotate a piece-space vector by a yaw after shearing it to a grade.
[[nodiscard]] math::Vector3d
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the units are in the names.
RotatePiecePoint(const math::Vector3d& point, float64 yawDegrees, float64 gradePercent) noexcept
{
    const YawRotation rotation = MakeYawRotation(yawDegrees);
    return {point.X * rotation.Cosine + point.Z * rotation.Sine,
            point.Y - point.Z * gradePercent / PERCENT,
            point.Z * rotation.Cosine - point.X * rotation.Sine};
}

/// Smallest angle between two directions, in [0, 180] degrees.
[[nodiscard]] float64 GetTurnDegrees(float64 first, float64 second) noexcept
{
    const float64 turn = WrapDegrees(first - second);
    return turn > HALF_TURN_DEGREES ? 2 * HALF_TURN_DEGREES - turn : turn;
}

[[nodiscard]] bool AreSocketsEqual(const KitSocket& left, const KitSocket& right) noexcept
{
    return AreSameId(left.Connector, right.Connector) == true &&
           math::Length(left.PositionPiece - right.PositionPiece) <= KIT_JOINT_TOLERANCE_METRES &&
           GetTurnDegrees(left.FacingDegrees, right.FacingDegrees) <= KIT_JOINT_TOLERANCE_DEGREES;
}

/// Places one assembly and reports each problem under "placements[id]", "joints[i]" or "route[i]".
class AssemblyPlacer final
{
public:
    AssemblyPlacer(const ConstructionKit& kit, const KitAssembly& assembly, FindingCollector& inoutFindings) noexcept
        : mKit(kit), mAssembly(assembly), mFindings(inoutFindings)
    {
    }

    [[nodiscard]] bool Place(KitLayout& outLayout) noexcept
    {
        for (usize i = 0; i < mAssembly.Placements.GetSize(); ++i)
        {
            if (placePiece(i) == false)
            {
                return false;
            }
        }
        for (usize i = 0; i < mAssembly.Joints.GetSize(); ++i)
        {
            checkJoint(i);
        }
        if (mFindings.IsOk() == false || followRoute() == false)
        {
            return false;
        }
        outLayout = std::move(mLayout);
        return true;
    }

private:
    /// The piece a placement uses: the named one, or its variant in the wanted condition.
    [[nodiscard]] bool findPiece(const KitPlacement& placement, const PackBindingPath& path, usize& outPiece) noexcept
    {
        const usize named = FindById(mKit.Pieces, placement.Piece.GetView());
        if (named == mKit.Pieces.GetSize())
        {
            mFindings.Reject(PackFindingCode::MissingReference,
                             {path, ".piece"},
                             {"The kit has no piece '", placement.Piece, "'."},
                             {"Name a piece of a selected pack or of the project's kit."});
            return false;
        }
        const KitCondition condition = placement.HasCondition == true ? placement.Condition : mAssembly.Condition;
        outPiece = named;
        if (condition == KitCondition::Intact || mKit.Pieces[named].VariantOf.IsEmpty() == false)
        {
            return true;
        }
        for (usize i = 0; i < mKit.Pieces.GetSize(); ++i)
        {
            const KitPiece& candidate = mKit.Pieces[i];
            if (candidate.Condition == condition && AreSameId(candidate.VariantOf, placement.Piece) == true)
            {
                outPiece = i;
                return true;
            }
        }
        if (placement.HasCondition == false)
        {
            return true;
        }
        mFindings.Reject(PackFindingCode::MissingReference,
                         {path, ".condition"},
                         {"Piece '", placement.Piece, "' has no ", GetKitConditionName(condition), " variant."},
                         {"Remove 'condition', or add a piece with 'variant_of': '", placement.Piece, "'."});
        return false;
    }

    [[nodiscard]] bool
    checkGrade(const KitPlacement& placement, const KitPiece& piece, const PackBindingPath& path) noexcept
    {
        if (placement.GradePercent >= piece.MinimumGradePercent && placement.GradePercent <= piece.MaximumGradePercent)
        {
            return true;
        }
        mFindings.Reject(PackFindingCode::InvalidValue,
                         {path, ".grade_percent"},
                         {"'",
                          piece.Id,
                          "' can be laid at ",
                          FormatDecimal(piece.MinimumGradePercent),
                          "% to ",
                          FormatDecimal(piece.MaximumGradePercent),
                          "%, not ",
                          FormatDecimal(placement.GradePercent),
                          "%."},
                         {"Spread the rise over more pieces, or use a stepped piece."});
        return false;
    }

    [[nodiscard]] const KitSocket*
    findSocket(usize piece, const PackIdentifier& socket, const PackBindingPath& path) noexcept
    {
        const KitPiece& owner = mKit.Pieces[piece];
        const usize index = FindById(owner.Sockets, socket.GetView());
        if (index < owner.Sockets.GetSize())
        {
            return &owner.Sockets[index];
        }
        mFindings.Reject(PackFindingCode::MissingReference,
                         {path},
                         {"Piece '", owner.Id, "' has no socket '", socket, "'."},
                         {owner.Sockets.IsEmpty() == true ? "The piece has no sockets; give the placement a position."
                                                          : "Use one of its sockets, such as '",
                          owner.Sockets.IsEmpty() == true ? std::string_view() : owner.Sockets[0].Id.GetView(),
                          owner.Sockets.IsEmpty() == true ? "" : "'."});
        return nullptr;
    }

    /// Index of a placement before `end`, or the placement count with a finding.
    [[nodiscard]] usize
    findPlacement(const PackIdentifier& id, usize end, const PackBindingPath& path, std::string_view repair) noexcept
    {
        const usize index = FindById(mAssembly.Placements, id.GetView());
        if (index < end)
        {
            return index;
        }
        const bool isMissing = index == mAssembly.Placements.GetSize();
        mFindings.Reject(PackFindingCode::MissingReference,
                         {path},
                         {isMissing == true ? "There is no placement '" : "The placement comes later: '", id, "'."},
                         {repair});
        return mAssembly.Placements.GetSize();
    }

    /// Whether both sockets use one connector. Names an adapter piece when the kit has one.
    [[nodiscard]] bool checkConnectors(const KitPiece& firstPiece,
                                       const KitSocket& first,
                                       const KitPiece& secondPiece,
                                       const KitSocket& second,
                                       const PackBindingPath& path) noexcept
    {
        if (AreSameId(first.Connector, second.Connector) == true)
        {
            return true;
        }
        const usize firstIndex = FindById(mKit.Connectors, first.Connector.GetView());
        const usize secondIndex = FindById(mKit.Connectors, second.Connector.GetView());
        if (firstIndex == mKit.Connectors.GetSize() || secondIndex == mKit.Connectors.GetSize())
        {
            // ValidateConstructionKit rejects such a kit; PlaceKitAssembly still must not read past the list.
            mFindings.Reject(PackFindingCode::MissingReference,
                             {path},
                             {"The kit does not define both connectors."},
                             {"Check the kit before placing an assembly."});
            return false;
        }
        const KitPiece* adapterOrNull = nullptr;
        for (const KitPiece& piece : mKit.Pieces)
        {
            bool hasFirst = false;
            bool hasSecond = false;
            for (const KitSocket& socket : piece.Sockets)
            {
                hasFirst = hasFirst == true || AreSameId(socket.Connector, first.Connector) == true;
                hasSecond = hasSecond == true || AreSameId(socket.Connector, second.Connector) == true;
            }
            const bool isAdapter = hasFirst == true && hasSecond == true && piece.VariantOf.IsEmpty() == true;
            adapterOrNull = adapterOrNull == nullptr && isAdapter == true ? &piece : adapterOrNull;
        }
        const KitConnector& firstConnector = mKit.Connectors[firstIndex];
        const KitConnector& secondConnector = mKit.Connectors[secondIndex];
        mFindings.Reject(PackFindingCode::IncompatibleConnector,
                         {path},
                         {"'",          firstPiece.Id,
                          "' socket '", first.Id,
                          "' is ",      first.Connector,
                          " (",         FormatDecimal(firstConnector.WidthMetres),
                          " x ",        FormatDecimal(firstConnector.ClearHeightMetres),
                          " m); '",     secondPiece.Id,
                          "' socket '", second.Id,
                          "' is ",      second.Connector,
                          " (",         FormatDecimal(secondConnector.WidthMetres),
                          " x ",        FormatDecimal(secondConnector.ClearHeightMetres),
                          " m)."},
                         {adapterOrNull != nullptr ? "Put an adapter between them: '" : "Join sockets that both use '",
                          adapterOrNull != nullptr ? adapterOrNull->Id.GetView() : second.Connector.GetView(),
                          adapterOrNull != nullptr ? "' has both connectors." : "', or add a piece with both."});
        return false;
    }

    [[nodiscard]] math::Vector3d getSocketWorld(usize placement, const KitSocket& socket) const noexcept
    {
        return TransformKitPoint(mLayout.Pieces[placement], socket.PositionPiece);
    }

    [[nodiscard]] float64 getFacingWorld(usize placement, const KitSocket& socket) const noexcept
    {
        return WrapDegrees(mLayout.Pieces[placement].YawDegrees + socket.FacingDegrees);
    }

    /// Set the pose that brings an attached placement's socket to its target.
    [[nodiscard]] bool attachPiece(usize index, KitPlacedPiece& inoutPlaced, const PackBindingPath& path) noexcept
    {
        const KitPlacement& placement = mAssembly.Placements[index];
        PackBindingPath targetPath{};
        AssignParts(targetPath, {path, ".to"});
        const usize target =
            findPlacement(placement.Target, index, targetPath, "Attach the piece to a placement listed before it.");
        if (target == mAssembly.Placements.GetSize() || mIsPlaced[target] == false)
        {
            return false;
        }
        PackBindingPath socketPath{};
        AssignParts(socketPath, {path, ".socket"});
        const KitSocket* socketOrNull = findSocket(inoutPlaced.Piece, placement.Socket, socketPath);
        const usize targetPiece = mLayout.Pieces[target].Piece;
        const KitSocket* targetSocketOrNull = findSocket(targetPiece, placement.TargetSocket, targetPath);
        if (socketOrNull == nullptr || targetSocketOrNull == nullptr ||
            checkConnectors(mKit.Pieces[inoutPlaced.Piece],
                            *socketOrNull,
                            mKit.Pieces[targetPiece],
                            *targetSocketOrNull,
                            path) == false)
        {
            return false;
        }
        inoutPlaced.YawDegrees =
            WrapDegrees(getFacingWorld(target, *targetSocketOrNull) + HALF_TURN_DEGREES - socketOrNull->FacingDegrees);
        inoutPlaced.PositionWorld =
            getSocketWorld(target, *targetSocketOrNull) -
            RotatePiecePoint(socketOrNull->PositionPiece, inoutPlaced.YawDegrees, inoutPlaced.GradePercent);
        return true;
    }

    /// Place one piece; false only when storage is unavailable. A failed placement is skipped by those attached to it,
    /// so one mistake yields one finding.
    [[nodiscard]] bool placePiece(usize index) noexcept
    {
        const KitPlacement& placement = mAssembly.Placements[index];
        PackBindingPath path{};
        AssignParts(path, {"placements[", placement.Id, "]"});
        KitPlacedPiece placed
        {
            .Placement = index,
            .YawDegrees = WrapDegrees(placement.YawDegrees),
            .GradePercent = placement.GradePercent,
            .PositionWorld = placement.PositionWorld,
        };
        bool isPlaced = findPiece(placement, path, placed.Piece) == true &&
                        checkGrade(placement, mKit.Pieces[placed.Piece], path) == true;
        if (isPlaced == true && placement.IsAttached == true)
        {
            isPlaced = attachPiece(index, placed, path);
        }
        if (mLayout.Pieces.TryAdd(placed) == false || mIsPlaced.TryAdd(isPlaced) == false)
        {
            mFindings.FailAllocation();
            return false;
        }
        return true;
    }

    void checkJoint(usize index) noexcept
    {
        const KitJoint& joint = mAssembly.Joints[index];
        const PackBindingPath path = MakeElementPath("joints", index);
        const usize count = mAssembly.Placements.GetSize();
        const usize first = findPlacement(joint.First, count, path, "Name a placement of this assembly.");
        const usize second = findPlacement(joint.Second, count, path, "Name a placement of this assembly.");
        if (first == count || second == count || mIsPlaced[first] == false || mIsPlaced[second] == false)
        {
            return;
        }
        const usize firstPiece = mLayout.Pieces[first].Piece;
        const usize secondPiece = mLayout.Pieces[second].Piece;
        const KitSocket* firstOrNull = findSocket(firstPiece, joint.FirstSocket, path);
        const KitSocket* secondOrNull = findSocket(secondPiece, joint.SecondSocket, path);
        if (firstOrNull == nullptr || secondOrNull == nullptr ||
            checkConnectors(mKit.Pieces[firstPiece], *firstOrNull, mKit.Pieces[secondPiece], *secondOrNull, path) ==
                false)
        {
            return;
        }
        const float64 gapMetres =
            math::Length(getSocketWorld(first, *firstOrNull) - getSocketWorld(second, *secondOrNull));
        const float64 turnDegrees = GetTurnDegrees(getFacingWorld(first, *firstOrNull) + HALF_TURN_DEGREES,
                                                   getFacingWorld(second, *secondOrNull));
        if (gapMetres > KIT_JOINT_TOLERANCE_METRES || turnDegrees > KIT_JOINT_TOLERANCE_DEGREES)
        {
            mFindings.Reject(PackFindingCode::IncompatibleConnector,
                             {path},
                             {"'",
                              joint.First,
                              "' and '",
                              joint.Second,
                              "' do not meet: ",
                              FormatDecimal(gapMetres),
                              " m apart and ",
                              FormatDecimal(turnDegrees),
                              " degrees from facing each other."},
                             {"Move the fixed placement, or change the length or grade of the pieces between them."});
        }
    }

    /// Add the joint between two placements to the walk; false when they are not joined.
    [[nodiscard]] bool walkJoint(usize from, usize to, bool& outIsJoined) noexcept
    {
        const auto add = [&](usize owner, const PackIdentifier& id) noexcept {
            const KitPiece& piece = mKit.Pieces[mLayout.Pieces[owner].Piece];
            outIsJoined = true;
            return mLayout.Walk.TryAdd(getSocketWorld(owner, piece.Sockets[FindById(piece.Sockets, id.GetView())]));
        };
        const KitPlacement& first = mAssembly.Placements[from];
        const KitPlacement& second = mAssembly.Placements[to];
        outIsJoined = false;
        if (second.IsAttached == true && AreSameId(second.Target, first.Id) == true)
        {
            return add(from, second.TargetSocket);
        }
        if (first.IsAttached == true && AreSameId(first.Target, second.Id) == true)
        {
            return add(from, first.Socket);
        }
        for (const KitJoint& joint : mAssembly.Joints)
        {
            if (AreSameId(joint.First, first.Id) == true && AreSameId(joint.Second, second.Id) == true)
            {
                return add(from, joint.FirstSocket);
            }
            if (AreSameId(joint.Second, first.Id) == true && AreSameId(joint.First, second.Id) == true)
            {
                return add(from, joint.SecondSocket);
            }
        }
        return true;
    }

    [[nodiscard]] bool followRoute() noexcept
    {
        const usize count = mAssembly.Placements.GetSize();
        usize previous = count;
        for (usize i = 0; i < mAssembly.Route.GetSize(); ++i)
        {
            const PackBindingPath path = MakeElementPath("route", i);
            const usize current = findPlacement(mAssembly.Route[i], count, path, "Name a placement of this assembly.");
            if (current == count)
            {
                return false;
            }
            const KitPlacedPiece& placed = mLayout.Pieces[current];
            const KitPiece& piece = mKit.Pieces[placed.Piece];
            bool isJoined = true;
            if (previous < count && walkJoint(previous, current, isJoined) == false)
            {
                mFindings.FailAllocation();
                return false;
            }
            if (isJoined == false)
            {
                mFindings.Reject(PackFindingCode::MissingReference,
                                 {path},
                                 {"'", mAssembly.Route[i - 1], "' and '", mAssembly.Route[i], "' are not joined."},
                                 {"List the placements between them, or join the two in 'joints'."});
                return false;
            }
            if (piece.HasAccess == false)
            {
                mFindings.Reject(PackFindingCode::InvalidValue,
                                 {path},
                                 {"'", mAssembly.Route[i], "' cannot be walked: '", piece.Id, "' has no access point."},
                                 {"Lead the route around it, or place its intact piece."});
                return false;
            }
            if (mLayout.Walk.TryAdd(TransformKitPoint(placed, piece.AccessPiece)) == false)
            {
                mFindings.FailAllocation();
                return false;
            }
            previous = current;
        }
        return true;
    }

    const ConstructionKit& mKit;
    const KitAssembly& mAssembly;
    FindingCollector& mFindings;
    KitLayout mLayout{};
    foundation::Array<bool> mIsPlaced; ///< Parallel to mLayout.Pieces.
};

void CheckVariant(const ConstructionKit& kit, const KitPiece& piece, FindingCollector& inoutFindings) noexcept
{
    const usize originalIndex = FindById(kit.Pieces, piece.VariantOf.GetView());
    if (originalIndex == kit.Pieces.GetSize() || kit.Pieces[originalIndex].VariantOf.IsEmpty() == false)
    {
        inoutFindings.Reject(PackFindingCode::MissingReference,
                             {"pieces[", piece.Id, "].variant_of"},
                             {"'", piece.VariantOf, "' is not an original piece of the kit."},
                             {"Name the intact piece this one stands in for."});
        return;
    }
    const KitPiece& original = kit.Pieces[originalIndex];
    CheckSameSockets(original, piece, "variant", inoutFindings);
    if (piece.MinimumGradePercent > original.MinimumGradePercent ||
        piece.MaximumGradePercent < original.MaximumGradePercent)
    {
        inoutFindings.Reject(PackFindingCode::InvalidValue,
                             {"pieces[", piece.Id, "].grade_percent"},
                             {"The variant cannot be laid at every grade of '", original.Id, "'."},
                             {"Widen its grade range to that of the original."});
    }
    for (const KitPiece& other : kit.Pieces)
    {
        // Each pair is reported once, for the later ID.
        if (AreSameId(other.VariantOf, piece.VariantOf) == true && other.Condition == piece.Condition &&
            other.Id.GetView() < piece.Id.GetView())
        {
            inoutFindings.Reject(PackFindingCode::DuplicateIdentifier,
                                 {"pieces[", piece.Id, "]"},
                                 {"'",
                                  original.Id,
                                  "' already has the ",
                                  GetKitConditionName(piece.Condition),
                                  " variant '",
                                  other.Id,
                                  "'."},
                                 {"Keep one variant per condition, or give this one another condition."});
        }
    }
}
} // namespace

void CheckSameSockets(const KitPiece& original,
                      const KitPiece& piece,
                      std::string_view reason,
                      FindingCollector& inoutFindings) noexcept
{
    for (const KitSocket& socket : original.Sockets)
    {
        const usize index = FindById(piece.Sockets, socket.Id.GetView());
        if (index == piece.Sockets.GetSize())
        {
            inoutFindings.Reject(
                PackFindingCode::IncompatibleConnector,
                {"pieces[", piece.Id, "].sockets"},
                {"The ", reason, " lacks socket '", socket.Id, "' of '", original.Id, "'."},
                {"Add the socket with connector '", socket.Connector, "' at the original's position."});
        }
        else if (AreSocketsEqual(socket, piece.Sockets[index]) == false)
        {
            const KitSocket& changed = piece.Sockets[index];
            const math::Vector3d& position = socket.PositionPiece;
            inoutFindings.Reject(PackFindingCode::IncompatibleConnector,
                                 {"pieces[", piece.Id, "].sockets[", socket.Id, "]"},
                                 {"The ",
                                  reason,
                                  " uses connector '",
                                  changed.Connector,
                                  "' or another position; '",
                                  original.Id,
                                  "' needs '",
                                  socket.Connector,
                                  "' at (",
                                  FormatDecimal(position.X),
                                  ", ",
                                  FormatDecimal(position.Y),
                                  ", ",
                                  FormatDecimal(position.Z),
                                  ") facing ",
                                  FormatDecimal(socket.FacingDegrees),
                                  "."},
                                 {"Restore that socket, or give the piece a new ID and place it where it fits."});
        }
    }
    for (const KitSocket& socket : piece.Sockets)
    {
        if (FindById(original.Sockets, socket.Id.GetView()) == original.Sockets.GetSize())
        {
            inoutFindings.Reject(PackFindingCode::IncompatibleConnector,
                                 {"pieces[", piece.Id, "].sockets[", socket.Id, "]"},
                                 {"The ", reason, " adds a socket that '", original.Id, "' does not have."},
                                 {"Remove the socket, or give the piece a new ID."});
        }
    }
}

void CheckKitPiece(const ConstructionKit& kit, const KitPiece& piece, FindingCollector& inoutFindings) noexcept
{
    for (const KitSocket& socket : piece.Sockets)
    {
        if (FindById(kit.Connectors, socket.Connector.GetView()) == kit.Connectors.GetSize())
        {
            inoutFindings.Reject(PackFindingCode::MissingReference,
                                 {"pieces[", piece.Id, "].sockets[", socket.Id, "].connector"},
                                 {"The kit has no connector '", socket.Connector, "'."},
                                 {"Use a connector of the kit, or add it to 'connectors'."});
        }
    }
    for (const KitPart& part : piece.Parts)
    {
        if (FindById(kit.Surfaces, part.Surface.GetView()) == kit.Surfaces.GetSize())
        {
            inoutFindings.Reject(PackFindingCode::MissingReference,
                                 {"pieces[", piece.Id, "].parts"},
                                 {"The kit has no surface '", part.Surface, "'."},
                                 {"Use a surface of the kit, or add it to 'surfaces'."});
        }
    }
    if (piece.VariantOf.IsEmpty() == false)
    {
        CheckVariant(kit, piece, inoutFindings);
    }
}

PackStatus ValidateConstructionKit(const ConstructionKit& kit, PackFindings& outFindings) noexcept
{
    FindingCollector findings(outFindings);
    for (const KitPiece& piece : kit.Pieces)
    {
        CheckKitPiece(kit, piece, findings);
    }
    return findings.GetStatus();
}

PackStatus PlaceKitAssembly(const ConstructionKit& kit,
                            const KitAssembly& assembly,
                            KitLayout& outLayout,
                            PackFindings& outFindings) noexcept
{
    FindingCollector findings(outFindings);
    AssemblyPlacer placer(kit, assembly, findings);
    static_cast<void>(placer.Place(outLayout));
    return findings.GetStatus();
}

void GetKitGradeBasis(const KitPlacedPiece& piece,
                      foundation::StaticArray<float64, KIT_BASIS_ELEMENTS>& outBasis) noexcept
{
    // A point rises by the grade along the piece's -Z axis. The yaw comes first, so that axis is a turned one here.
    constexpr usize X_AXIS_Y_ELEMENT = 1;
    constexpr usize Z_AXIS_Y_ELEMENT = 7;
    outBasis = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    if (piece.GradePercent != 0)
    {
        const YawRotation rotation = MakeYawRotation(piece.YawDegrees);
        const float64 risePerMetre = -piece.GradePercent / PERCENT;
        // Adding zero turns a negative zero into zero, which keeps the written text canonical.
        outBasis[X_AXIS_Y_ELEMENT] = risePerMetre * rotation.Sine + 0.0;
        outBasis[Z_AXIS_Y_ELEMENT] = risePerMetre * rotation.Cosine + 0.0;
    }
}

math::Vector3d TransformKitPoint(const KitPlacedPiece& piece, const math::Vector3d& pointPiece) noexcept
{
    return piece.PositionWorld + RotatePiecePoint(pointPiece, piece.YawDegrees, piece.GradePercent);
}
} // namespace ludus::content::environment_pack
