#include "internal/scene_participation.h"

#include <ludus/foundation/math/queries.hpp>
#include <ludus/foundation/memory/allocation_domain.hpp>
#include <ludus/graphics/renderer/bounded_field.hpp>
#include <ludus/graphics/renderer/voxel_query.hpp>

namespace ludus::graphics::renderer::internal
{
using namespace foundation;
namespace format = content::render_graph_format;
namespace
{
/// Service of a raster pass: the one coverage class its shader family draws, and shadow-mapped opaque blockers.
uint32 DeriveRasterService(const format::Pass& pass, bool hasForwardProfile) noexcept
{
    const format::Technique family = format::GetTechniqueFamily(pass.Program);
    const bool isMasked =
        family == format::Technique::MaskedColorAndDepth || family == format::Technique::MaskedDepthOnly;
    const format::SceneClass sceneClass = pass.Selection == format::DrawSelection::Transparent
                                              ? format::SceneClass::Transparent
                                          : isMasked == true ? format::SceneClass::Masked
                                                             : format::SceneClass::Opaque;
    uint32 service = format::GetSceneClassBit(format::SceneRole::Receiver, sceneClass);
    if (hasForwardProfile == true && family == format::Technique::ColorAndDepth)
    {
        service |= format::GetSceneClassBit(format::SceneRole::Blocker, format::SceneClass::Opaque) |
                   format::GetSceneApproximateBit(format::SceneRole::Blocker);
    }
    return service;
}
/// Service of a ray pass without cooked words: its query budgets are not in the package, so secondary roles are
/// unproved.
uint32 DeriveRayService(const format::Pass& pass, const RenderGraphPrograms& programs) noexcept
{
    uint32 service = format::GetSceneUnprovedBit(format::SceneRole::Blocker) |
                     format::GetSceneUnprovedBit(format::SceneRole::Surface);
    if (programs.HasSceneShaderInterface == true)
    {
        service |= format::GetSceneUnprovedBit(format::SceneRole::Boundary);
    }
    const bool hasCameraRays = pass.Visibility == format::ABSENT && pass.WorkItemCount == 0;
    if (hasCameraRays == false)
    {
        return service;
    }
    if (pass.Traversal == format::RayTraversal::Custom)
    {
        return service | format::GetSceneUnprovedBit(format::SceneRole::Receiver);
    }
    service |= format::GetSceneClassBit(format::SceneRole::Receiver, format::SceneClass::Opaque);
    if (programs.HasAnalyticQueries == true)
    {
        service |= format::GetSceneClassBit(format::SceneRole::Receiver, format::SceneClass::Analytic);
    }
    if (programs.HasVoxelQueries == true)
    {
        service |= format::GetSceneClassBit(format::SceneRole::Receiver, format::SceneClass::Voxel);
    }
    if (programs.HasFieldQueries == true)
    {
        service |= format::GetSceneClassBit(format::SceneRole::Receiver, format::SceneClass::Field);
    }
    return service;
}
/// Whether a pass uses the role at all, for some class or for classes it does not declare.
bool IsRoleUsed(uint32 service, format::SceneRole role) noexcept
{
    return (service & format::GetSceneRoleMask(role)) != 0 || format::IsSceneServiceUnproved(service, role) == true;
}
bool IsExcludedByIntent(uint32 intent, format::SceneRole role, format::SceneClass sceneClass) noexcept
{
    return format::IsSceneRoleDeclared(intent, role) == true &&
           format::IsSceneClassIntended(intent, role, sceneClass) == false;
}
/// Class of an item's declared coverage; false for a material no class describes.
bool TryGetSceneClass(RenderGraphMaterial coverage, format::SceneClass& outClass) noexcept
{
    switch (coverage)
    {
        case RenderGraphMaterial::Opaque:
            outClass = format::SceneClass::Opaque;
            return true;
        case RenderGraphMaterial::Masked:
            outClass = format::SceneClass::Masked;
            return true;
        case RenderGraphMaterial::Transparent:
            outClass = format::SceneClass::Transparent;
            return true;
        case RenderGraphMaterial::Unsupported:
            return false;
    }
    return false;
}
math::Aabb3
ComputeMeshBounds(const RenderGraphMesh& mesh, const KeptMeshBounds* previousOrNull, KeptMeshBounds& outKept) noexcept
{
    if (mesh.Layout != RenderGraphLayout::Static || mesh.Geometry.Positions == nullptr)
    {
        return mesh.HasDiagnosticBounds == true ? mesh.BoundsMesh : math::EmptyAabb3();
    }
    return ComputeKeptBounds(mesh, previousOrNull, outKept);
}
bool IsOutsideCameras(const SceneMember& member, BorrowedView<const ViewDescription> cameras) noexcept
{
    if (member.HasBounds == false || cameras.IsEmpty() == true)
    {
        return false;
    }
    for (const ViewDescription& camera : cameras)
    {
        math::Frustum frustum;
        math::FrustumRelation relation = math::FrustumRelation::Intersecting;
        // An unusable camera proves nothing, so the member keeps counting as in view.
        const math::FrustumMode mode = camera.InfiniteFar == true ? math::FrustumMode::InfiniteReverseZPerspective
                                                                  : math::FrustumMode::FinitePerspectiveOrOrthographic;
        if (camera.Reference == true ||
            math::TryExtractFrustum(camera.WorldToClip, mode, frustum) != math::MathStatus::Success ||
            math::TryClassifyAabb(frustum, member.BoundsWorld, camera.CullMargin, relation) !=
                math::MathStatus::Success ||
            relation != math::FrustumRelation::Outside)
        {
            return false;
        }
    }
    return true;
}
/// Participation without the camera test, which is the same for every role.
SceneParticipationRecord
ClassifyMember(const SceneRoleRules& rules, const SceneMember& member, format::SceneRole role) noexcept
{
    SceneParticipationRecord record = rules.Classify(role, member.Class);
    record.SourceId = member.SourceId;
    const auto setStatus = [&record](SceneParticipation status) noexcept {
        record.Status = status;
        record.Pass = NO_SCENE_PASS;
        record.IsApproximate = false;
    };
    if (member.IsExcluded == true || (member.IsBoundaryExcluded == true && role == format::SceneRole::Boundary))
    {
        setStatus(SceneParticipation::IntentionallyExcluded);
    }
    else if (member.IsDuplicate == true)
    {
        setStatus(SceneParticipation::Conflicting);
    }
    else if (record.Status == SceneParticipation::IntentionallyExcluded)
    {
        // Exclusion of the class holds whether or not the member's content is ready.
    }
    else if (member.IsPending == true)
    {
        setStatus(SceneParticipation::Pending);
    }
    else if (member.IsSupported == false)
    {
        setStatus(SceneParticipation::Unsupported);
    }
    return record;
}
} // namespace
bool AreSceneDomainsConsistent(BorrowedView<const format::Pass> passes) noexcept
{
    uint32 intent = 0;
    bool hasScenePass = false;
    for (const format::Pass& pass : passes)
    {
        if (format::AreSceneDomainsAdmitted(pass) == false)
        {
            return false;
        }
        if (format::IsImageTechnique(pass.Program) == true)
        {
            continue;
        }
        if (hasScenePass == true && pass.SceneIntent != intent)
        {
            return false;
        }
        intent = pass.SceneIntent;
        hasScenePass = true;
    }
    return true;
}
void SceneRoleRules::Resolve(BorrowedView<const format::Pass> passes,
                             const RenderGraphPrograms& programs,
                             bool hasForwardProfile) noexcept
{
    mPassCount = passes.GetSize();
    mIntent = 0;
    for (usize index = 0; index < mPassCount; ++index)
    {
        const format::Pass& pass = passes[index];
        const bool isImage = format::IsImageTechnique(pass.Program);
        mIsRayPass[index] = pass.Program == format::Technique::RayTracing;
        mServices[index] = isImage == true             ? 0
                           : pass.SceneService != 0    ? pass.SceneService
                           : mIsRayPass[index] == true ? DeriveRayService(pass, programs)
                                                       : DeriveRasterService(pass, hasForwardProfile);
        mIntent = isImage == true ? mIntent : pass.SceneIntent;
    }
}
uint32 SceneRoleRules::GetIntent() const noexcept
{
    return mIntent;
}
uint32 SceneRoleRules::GetService(usize pass) const noexcept
{
    return mServices[pass];
}
bool SceneRoleRules::IsReceiverExcluded(format::SceneClass sceneClass) const noexcept
{
    return IsExcludedByIntent(mIntent, format::SceneRole::Receiver, sceneClass);
}
bool SceneRoleRules::IsRaySceneExcluded(format::SceneClass sceneClass) const noexcept
{
    bool isAnyRoleExcluded = false;
    for (usize pass = 0; pass < mPassCount; ++pass)
    {
        // Boundary edges belong to surfaces a path reaches through another role, so that role decides.
        for (const format::SceneRole role :
             {format::SceneRole::Receiver, format::SceneRole::Blocker, format::SceneRole::Surface})
        {
            if (mIsRayPass[pass] == false ||
                (IsRoleUsed(mServices[pass], role) == false && format::HasSceneCollection(mIntent, role) == false))
            {
                continue;
            }
            if (IsExcludedByIntent(mIntent, role, sceneClass) == false)
            {
                return false;
            }
            isAnyRoleExcluded = true;
        }
    }
    return isAnyRoleExcluded;
}
SceneParticipationRecord SceneRoleRules::Classify(format::SceneRole role, format::SceneClass sceneClass) const noexcept
{
    SceneParticipationRecord record;
    record.Role = role;
    record.Class = sceneClass;
    record.IsDeclared = format::IsSceneRoleDeclared(mIntent, role);
    uint32 serving = NO_SCENE_PASS;
    uint32 tracing = NO_SCENE_PASS;
    uint32 unproved = NO_SCENE_PASS;
    for (usize index = 0; index < mPassCount; ++index)
    {
        const uint32 pass = static_cast<uint32>(index);
        const uint32 service = mServices[index];
        if (serving == NO_SCENE_PASS && format::IsSceneClassServed(service, role, sceneClass) == true)
        {
            serving = pass;
        }
        if (tracing == NO_SCENE_PASS && mIsRayPass[index] == true && IsRoleUsed(service, role) == true)
        {
            tracing = pass;
        }
        if (unproved == NO_SCENE_PASS && format::IsSceneServiceUnproved(service, role) == true)
        {
            unproved = pass;
        }
    }
    if (format::HasSceneRoleModel(role, sceneClass) == false)
    {
        // No pass can supply this class, whatever it declares, so the capability is missing rather than unproven. A
        // Scene that lists the role's classes leaves this one out.
        record.Pass = NO_SCENE_PASS;
        record.Status =
            record.IsDeclared == true ? SceneParticipation::IntentionallyExcluded : SceneParticipation::Unsupported;
        return record;
    }
    if (IsExcludedByIntent(mIntent, role, sceneClass) == true)
    {
        // Legacy shared traversal still hits a class another role keeps. A collection masks it per role.
        const bool isTraced = tracing != NO_SCENE_PASS && format::HasSceneCollection(mIntent, role) == false &&
                              IsRaySceneExcluded(sceneClass) == false;
        record.Pass = serving != NO_SCENE_PASS ? serving : isTraced == true ? tracing : NO_SCENE_PASS;
        record.Status =
            record.Pass != NO_SCENE_PASS ? SceneParticipation::Conflicting : SceneParticipation::IntentionallyExcluded;
        return record;
    }
    if (serving != NO_SCENE_PASS)
    {
        record.Status = SceneParticipation::Covered;
        record.Pass = serving;
        record.IsApproximate = format::IsSceneServiceApproximate(mServices[serving], role);
        return record;
    }
    // A traced role that does not declare the class may still hit its triangles, so its absence is not proven either.
    record.Pass = unproved != NO_SCENE_PASS ? unproved : role != format::SceneRole::Receiver ? tracing : NO_SCENE_PASS;
    const bool isRequired = record.IsDeclared == true || role == format::SceneRole::Receiver;
    record.Status = record.Pass != NO_SCENE_PASS || isRequired == false ? SceneParticipation::Unknown
                                                                        : SceneParticipation::Unsupported;
    return record;
}
bool TryMakeSceneMembers(BorrowedView<const RenderGraphMesh> meshes,
                         BorrowedView<const RenderGraphItem> items,
                         const SceneShaderInputs* inputsOrNull,
                         uint64 geometryRevision,
                         const SceneMemberTablePtr& previous,
                         SceneMemberTablePtr& outTable) noexcept
{
    SceneMemberTablePtr table;
    if (TryMakeShared(GetSystemAllocationDomain(), table) != OwnershipStatus::Ok)
    {
        return false;
    }
    const BorrowedView<const AnalyticSurface> surfaces =
        inputsOrNull != nullptr ? inputsOrNull->AnalyticSurfaces : BorrowedView<const AnalyticSurface>{};
    const BorrowedView<const VoxelInstance> grids =
        inputsOrNull != nullptr ? inputsOrNull->Voxels : BorrowedView<const VoxelInstance>{};
    const BorrowedView<const ScenePendingMember> pending =
        inputsOrNull != nullptr ? inputsOrNull->PendingMembers : BorrowedView<const ScenePendingMember>{};
    const usize surfaceCount = surfaces.IsValid() == true ? surfaces.GetSize() : 0;
    const usize gridCount = grids.IsValid() == true ? grids.GetSize() : 0;
    const BorrowedView<const BoundedField> fields =
        inputsOrNull != nullptr ? inputsOrNull->Fields : BorrowedView<const BoundedField>{};
    const usize fieldCount = fields.IsValid() == true ? fields.GetSize() : 0;
    const usize pendingCount = pending.IsValid() == true ? pending.GetSize() : 0;
    if (table->Members.TryEnsureCapacity(items.GetSize() + surfaceCount + gridCount + fieldCount + pendingCount) ==
        false)
    {
        return false;
    }
    table->GeometryRevision = geometryRevision;
    const bool canReuseBounds = geometryRevision != 0 && previous.Get() != nullptr &&
                                previous->GeometryRevision == geometryRevision &&
                                previous->MeshBounds.GetSize() == meshes.GetSize();
    if (canReuseBounds == true)
    {
        if (table->MeshBounds.TryAddRange(previous->MeshBounds.AsView()) == false ||
            table->KeptBounds.TryAddRange(previous->KeptBounds.AsView()) == false)
        {
            return false;
        }
    }
    else
    {
        if (table->MeshBounds.TryResize(meshes.GetSize()) == false ||
            table->KeptBounds.TryResize(meshes.GetSize()) == false)
        {
            return false;
        }
        for (usize mesh = 0; mesh < meshes.GetSize(); ++mesh)
        {
            const KeptMeshBounds* previousOrNull = previous.Get() != nullptr && mesh < previous->KeptBounds.GetSize()
                                                       ? &previous->KeptBounds[mesh]
                                                       : nullptr;
            table->MeshBounds[mesh] = ComputeMeshBounds(meshes[mesh], previousOrNull, table->KeptBounds[mesh]);
        }
    }
    for (const RenderGraphItem& item : items)
    {
        SceneMember member;
        member.SourceId = item.SourceId;
        member.IsExcluded = item.IsIntentionallyExcluded;
        member.IsSupported = TryGetSceneClass(item.Coverage, member.Class) == true &&
                             meshes[item.MeshIndex].Layout == RenderGraphLayout::Static;
        const math::Aabb3& bounds = table->MeshBounds[item.MeshIndex];
        member.HasBounds =
            math::IsFinite(bounds) == true && math::IsEmpty(bounds) == false &&
            math::TryTransformAabb(item.MeshToWorld, bounds, member.BoundsWorld) == math::MathStatus::Success;
        if (table->Members.TryAdd(member) == false)
        {
            return false;
        }
    }
    for (usize index = 0; index < surfaceCount; ++index)
    {
        const AnalyticSurface& surface = surfaces[index];
        SceneMember member;
        member.SourceId = surface.SourceId;
        member.Class = format::SceneClass::Analytic;
        const math::Aabb3 unitSphere{{-1, -1, -1}, {1, 1, 1}};
        member.HasBounds =
            surface.Kind == AnalyticSurfaceKind::Sphere &&
            math::TryTransformAabb(surface.ShapeToWorld, unitSphere, member.BoundsWorld) == math::MathStatus::Success;
        if (table->Members.TryAdd(member) == false)
        {
            return false;
        }
    }
    for (usize index = 0; index < gridCount; ++index)
    {
        const VoxelInstance& grid = grids[index];
        SceneMember member;
        member.SourceId = grid.SourceId;
        member.Class = format::SceneClass::Voxel;
        if (grid.AssetOrNull != nullptr)
        {
            const VoxelCoordinates cells = grid.AssetOrNull->GetSize();
            const float32 edge = static_cast<float32>(grid.AssetOrNull->GetCellSize());
            const math::Aabb3 gridBounds{{0, 0, 0},
                                         {static_cast<float32>(cells[0]) * edge,
                                          static_cast<float32>(cells[1]) * edge,
                                          static_cast<float32>(cells[2]) * edge}};
            member.HasBounds =
                math::TryTransformAabb(grid.ObjectToWorld, gridBounds, member.BoundsWorld) == math::MathStatus::Success;
        }
        if (table->Members.TryAdd(member) == false)
        {
            return false;
        }
    }
    for (usize index = 0; index < fieldCount; ++index)
    {
        const BoundedField& field = fields[index];
        const math::Vector3 extent = GetBoundedFieldExtent(field);
        SceneMember member;
        member.SourceId = field.SourceId;
        member.Class = format::SceneClass::Field;
        member.IsBoundaryExcluded = field.IsBoundaryExcluded;
        member.HasBounds = math::TryTransformAabb(field.FieldToWorld, {-extent, extent}, member.BoundsWorld) ==
                           math::MathStatus::Success;
        if (table->Members.TryAdd(member) == false)
        {
            return false;
        }
    }
    for (usize index = 0; index < pendingCount; ++index)
    {
        SceneMember member;
        member.SourceId = pending[index].SourceId;
        member.Class = pending[index].Class;
        member.IsPending = true;
        if (table->Members.TryAdd(member) == false)
        {
            return false;
        }
    }
    for (usize first = 0; first < table->Members.GetSize(); ++first)
    {
        for (usize second = first + 1; second < table->Members.GetSize(); ++second)
        {
            if (table->Members[first].SourceId == table->Members[second].SourceId)
            {
                table->Members[first].IsDuplicate = true;
                table->Members[second].IsDuplicate = true;
            }
        }
    }
    outTable = Move(table);
    return true;
}
SceneParticipationRecord GetMemberParticipation(const SceneRoleRules& rules,
                                                const SceneMember& member,
                                                format::SceneRole role,
                                                BorrowedView<const ViewDescription> cameras) noexcept
{
    SceneParticipationRecord record = ClassifyMember(rules, member, role);
    record.HasBounds = member.HasBounds;
    record.BoundsWorld = member.BoundsWorld;
    record.IsOutsideView = IsOutsideCameras(member, cameras);
    return record;
}
SceneParticipationReport MakeParticipationReport(const SceneRoleRules& rules,
                                                 const SceneMemberTable& table,
                                                 BorrowedView<const ViewDescription> cameras,
                                                 usize passCount) noexcept
{
    SceneParticipationReport report;
    report.Intent = rules.GetIntent();
    report.PassCount = static_cast<uint32>(passCount);
    for (usize pass = 0; pass < passCount; ++pass)
    {
        report.Passes[pass].Service = rules.GetService(pass);
    }
    for (const SceneMember& member : table.Members)
    {
        report.PendingMembers += member.IsPending == true ? 1U : 0U;
        report.Members += member.IsPending == true ? 0U : 1U;
        report.MembersOutsideView += member.IsPending == false && IsOutsideCameras(member, cameras) == true ? 1U : 0U;
        StaticArray<bool, format::MAX_PASSES> isServed{};
        for (usize index = 0; index < format::SCENE_ROLE_COUNT; ++index)
        {
            const format::SceneRole role = static_cast<format::SceneRole>(index);
            const SceneParticipationRecord record = ClassifyMember(rules, member, role);
            ++report.Counts[index][static_cast<usize>(record.Status)];
            for (usize pass = 0; pass < passCount; ++pass)
            {
                isServed[pass] = isServed[pass] == true ||
                                 (record.Status == SceneParticipation::Covered &&
                                  format::IsSceneClassServed(rules.GetService(pass), role, member.Class) == true);
            }
        }
        for (usize pass = 0; pass < passCount; ++pass)
        {
            report.Passes[pass].Members += isServed[pass] == true ? 1U : 0U;
        }
    }
    return report;
}
bool ApplySceneExclusions(const SceneRoleRules& rules,
                          SceneExclusionScope scope,
                          BorrowedView<const RenderGraphItem> items,
                          Array<RenderGraphItem>& inoutStorage,
                          BorrowedView<const RenderGraphItem>& outItems) noexcept
{
    const auto isExcluded = [&rules, scope](const RenderGraphItem& item) noexcept {
        format::SceneClass sceneClass = format::SceneClass::Opaque;
        return item.IsIntentionallyExcluded == false && TryGetSceneClass(item.Coverage, sceneClass) == true &&
               (scope == SceneExclusionScope::Raster ? rules.IsReceiverExcluded(sceneClass)
                                                     : rules.IsRaySceneExcluded(sceneClass)) == true;
    };
    bool hasExclusion = false;
    for (const RenderGraphItem& item : items)
    {
        hasExclusion = hasExclusion == true || isExcluded(item) == true;
    }
    if (hasExclusion == false)
    {
        outItems = items;
        return true;
    }
    inoutStorage.Clear();
    if (inoutStorage.TryAddRange(items) == false)
    {
        return false;
    }
    for (RenderGraphItem& item : inoutStorage)
    {
        item.IsIntentionallyExcluded = item.IsIntentionallyExcluded == true || isExcluded(item) == true;
    }
    outItems = {inoutStorage.GetData(), inoutStorage.GetSize()};
    return true;
}
ScenePassDecision ClassifyEmptyPass(const SceneRoleRules& rules,
                                    const SceneMemberTable& table,
                                    usize index,
                                    const format::Pass& pass) noexcept
{
    // An identity on both attachments preserves their previous contents for every later use, including
    // exports, probes and sampled reads. Never erase an initialization or a discard at a merge boundary.
    if (format::GetTechniqueFamily(pass.Program) != format::Technique::ColorAndDepth ||
        IsDeadWithoutDraws(pass) == false || pass.ColorStore != format::Store::Store ||
        pass.DepthStore != format::Store::Store || pass.SourceColor != format::ABSENT ||
        pass.Buffer0 != format::ABSENT || pass.Buffer1 != format::ABSENT || format::GetExternalInputCount(pass) != 0 ||
        format::GetShaderTextureCount(pass) != 0 || format::UsesStorageTexture(pass) == true ||
        pass.WorkItemCount != 0 || pass.AccumulationSamples != 0 || pass.ToneMappingExposure != 0 ||
        pass.DenoisingQuality != 0 || pass.Antialiasing != format::SpatialAntialiasing::Off)
    {
        return ScenePassDecision::ObservableEffect;
    }
    constexpr format::SceneRole ROLE = format::SceneRole::Receiver;
    const uint32 service = rules.GetService(index);
    if (service != DeriveRasterService(pass, false))
    {
        return ScenePassDecision::Unproved;
    }
    bool hasExcluded = false;
    bool isLoading = false;
    for (const SceneMember& member : table.Members)
    {
        if (format::IsSceneClassServed(service, ROLE, member.Class) == false)
        {
            continue;
        }
        switch (ClassifyMember(rules, member, ROLE).Status)
        {
            case SceneParticipation::IntentionallyExcluded:
                hasExcluded = true;
                break;
            case SceneParticipation::Pending:
                isLoading = true;
                break;
            case SceneParticipation::Covered:
                return ScenePassDecision::Participating;
            case SceneParticipation::Conflicting:
            case SceneParticipation::Unsupported:
                return ScenePassDecision::Missing;
            case SceneParticipation::Unknown:
                return ScenePassDecision::Unproved;
        }
    }
    if (isLoading == true)
    {
        return ScenePassDecision::Loading;
    }
    return hasExcluded == true ? ScenePassDecision::Excluded : ScenePassDecision::Empty;
}
bool IsDeadWithoutDraws(const format::Pass& pass) noexcept
{
    const bool isColorDead = pass.ColorLoad == format::Load::Load || pass.ColorStore == format::Store::Discard;
    const bool isDepthDead = pass.DepthLoad == format::Load::Load || pass.DepthStore == format::Store::Discard;
    return isColorDead == true && isDepthDead == true;
}
} // namespace ludus::graphics::renderer::internal
