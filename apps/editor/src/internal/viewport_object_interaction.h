#pragma once

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/fixed_array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/geometry.hpp>
#include <ludus/foundation/math/matrix.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/graphics/renderer/lighting.hpp>

#include "mesh_silhouette.h"
#include "selection_outline_request.h"
#include "terrain_probe_overlay.h"
#include "view_unprojection.h"
#include "viewport_analytic_surface.h"
#include "viewport_object_overlay.h"
#include "viewport_strip.h"
#include "world_probe_volume.h"

#include <QByteArray>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QLineF>
#include <QList>
#include <QObject>
#include <QPointF>
#include <QPointer>
#include <QRectF>
#include <QSize>
#include <QString>

class QPainter;
namespace ludus::editor
{
class RenderPreview;
struct PreviewObject;
class WorldDocument;
/// GUI-thread object picking and a transactional transform gesture. Preview destruction disables queries and drawing.
/// The selection is marked by its silhouette, and a drag previews the silhouette of the candidate; release requests one
/// validated World edit, Escape/focus loss discards it.
class ViewportObjectInteraction final : public QObject
{
    Q_OBJECT
public:
    /// Number of spatial axes exposed by the transform tools.
    static constexpr foundation::int32 AXIS_COUNT = ViewportObjectOverlay::AXIS_COUNT;
    /// Line segments in each rotation ring.
    static constexpr foundation::int32 RING_SEGMENTS = ViewportObjectOverlay::RING_SEGMENTS;
    /// Position, rotation and scale are distinct authoring properties.
    static constexpr foundation::usize TRANSFORM_PROPERTY_COUNT = 3;
    /// Bounded property names or schema prefixes, kept in their shared property order.
    using TransformPropertyNames = foundation::StaticArray<QString, TRANSFORM_PROPERTY_COUNT>;
    enum class Tool : foundation::uint8
    {
        Select,
        Move,
        Rotate,
        Scale
    };
    /// What a handle drags: one axis, a plane (move only) every axis at once (scale only), or a volume face.
    enum class HandleKind : foundation::uint8
    {
        Axis,
        Plane,
        Uniform,
        TerrainExtent,
        ProbeFace,
        ProbeSpacing
    };
    /// A handle under the pointer or being dragged. Index is the axis, from 0 for X, of an axis handle and the axis
    /// normal to a plane handle (0 for the YZ plane, 1 for XZ, 2 for XY). Probe face indices are the three
    /// maximum faces in axis order followed by the three minimum faces. A negative index means no handle.
    struct HandleTarget final
    {
        HandleKind Kind = HandleKind::Axis;
        foundation::int32 Index = -1;
        [[nodiscard]] LUDUS_INLINE bool IsValid() const noexcept
        {
            return Index >= 0;
        }
        [[nodiscard]] LUDUS_INLINE bool operator==(const HandleTarget& other) const noexcept
        {
            return Index == other.Index && (Index < 0 || Kind == other.Kind);
        }
    };
    explicit ViewportObjectInteraction(RenderPreview& inoutPreview, QObject* parentOrNull);
    /// Refresh authoring permission/placement from the authoritative World. Cancels a stale gesture.
    void SetWorld(const WorldDocument& world, const QString& selected, bool canEdit);
    [[nodiscard]] const QJsonObject& GetBasePlacement() const noexcept;
    [[nodiscard]] const QJsonObject& GetCurrentPlacement() const noexcept;
    /// Authored parent frame, which a Sequencer sample does not change.
    [[nodiscard]] const foundation::math::Affine3& GetBaseParentToWorld() const noexcept;
    /// Put the gizmo at a Sequencer sample of the selection. The authored placement stays in GetBasePlacement.
    /// A different pose cancels a drag, whose start it would invalidate.
    /// @param placement Position, rotation, scale and basis relative to the sampled parent.
    /// @param parentToWorld The parent's pose at the same sample, which the drag axes follow.
    void SetSequencePose(const QJsonObject& placement, const foundation::math::Affine3& parentToWorld);
    /// Return the gizmo to the authored placement.
    void ClearSequencePose();

    /// Draw the Add Terrain footprint and its X/Z resize handles for the current draft selection.
    /// An empty recipe removes the draft overlay.
    void SetTerrainFootprint(const QJsonObject& recipe);
    /// Draw a World climate's domain, each region's edge and each region's inner feather depth as dashed outlines
    /// on the World ground plane (Y = 0). An undefined or malformed climate removes the overlay.
    /// @param climate The Environment tool's draft climate member.
    /// @param windLinesWorld Solid polylines of the climate's wind, in World metres (WorldWindPreview::LinesWorld).
    void SetClimateOverlay(const QJsonValue& climate, const QList<QList<foundation::math::Vector3>>& windLinesWorld);
    /// Presentation only. An empty list removes the secondary view's frustum.
    void SetCameraFrustum(const QList<QList<foundation::math::Vector3>>& linesWorld);
    /// Draw the World's named map areas as dashed outlines on the World ground plane (Y = 0), beside any climate
    /// outlines. An empty list removes them.
    /// @param boundsPlan Area bounds in plan metres: x is World X and y is World Z (internal/world_map.h).
    void SetMapAreaOutlines(const QList<QRectF>& boundsPlan);
    /// Number of map area outlines the overlay draws, for tests.
    [[nodiscard]] LUDUS_INLINE foundation::usize GetMapAreaOutlineCount() const noexcept
    {
        return static_cast<foundation::usize>(mMapAreaOutlines.size());
    }
    /// Number of climate outlines the overlay draws, for tests.
    [[nodiscard]] LUDUS_INLINE foundation::usize GetClimateOutlineCount() const noexcept
    {
        return static_cast<foundation::usize>(mClimateOutlines.size());
    }
    /// Number of climate wind polylines the overlay draws, for tests.
    [[nodiscard]] LUDUS_INLINE foundation::usize GetClimateWindLineCount() const noexcept
    {
        return static_cast<foundation::usize>(mClimateWindLinesWorld.size());
    }
    /// Draw the page borders of a terrain's cooked revision over the preview object with this key.
    /// @param key Preview object of the terrain; empty removes the overlay.
    /// @param linesMesh Polylines in the terrain's local space, through the decoded heights on each page edge.
    void SetTerrainCookedPages(const QString& key,
                               const QList<QList<foundation::math::Vector3>>& linesMesh,
                               const TerrainProbeOverlay& probe = {});
    /// Draw authored terrain water over the preview object with this key: river lines, shores and constraint markers.
    /// @param key Preview object of the terrain; empty removes the overlay.
    /// @param linesMesh Polylines in the terrain's local space.
    void SetTerrainWaterLines(const QString& key, const QList<QList<foundation::math::Vector3>>& linesMesh);
    /// Draw a terrain's landform guides over the preview object with this key.
    /// @param key Preview object of the terrain; empty removes the overlay.
    /// @param linesMesh Polylines in the terrain's local space (BuildTerrainLandformLines).
    void SetTerrainLandformLines(const QString& key, const QList<QList<foundation::math::Vector3>>& linesMesh);
    /// Number of landform-guide polylines the overlay draws, for tests.
    [[nodiscard]] LUDUS_INLINE foundation::usize GetTerrainLandformLineCount() const noexcept
    {
        return static_cast<foundation::usize>(mTerrainLandformLinesMesh.size());
    }
    /// Number of authored-water polylines the overlay draws, for tests.
    [[nodiscard]] LUDUS_INLINE foundation::usize GetTerrainWaterLineCount() const noexcept
    {
        return mTerrainWaterKey.isEmpty() == true ? 0 : static_cast<foundation::usize>(mTerrainWaterLinesMesh.size());
    }
    /// Draw planned roads and trails over the preview object with this key.
    /// @param key Preview object of the terrain; empty removes the overlay.
    /// @param linesMesh Polylines in the terrain's local space.
    void SetTerrainRouteLines(const QString& key, const QList<QList<foundation::math::Vector3>>& linesMesh);
    /// Draw the last foliage stroke, the ground that refused plants in it and the inspected plant.
    /// @param key Terrain entity whose transform places the lines; empty hides them.
    /// @param linesMesh Polylines in the terrain's local space (WorldTerrainFoliageEditor::GetOverlayLines).
    void SetTerrainFoliageLines(const QString& key, const QList<QList<foundation::math::Vector3>>& linesMesh);
    /// @brief Number of foliage lines currently shown.
    [[nodiscard]] LUDUS_INLINE foundation::usize GetTerrainFoliageLineCount() const noexcept
    {
        return static_cast<foundation::usize>(mTerrainFoliageLinesMesh.size());
    }
    /// Number of planned-route polylines the overlay draws, for tests.
    [[nodiscard]] LUDUS_INLINE foundation::usize GetTerrainRouteLineCount() const noexcept
    {
        return mTerrainRouteKey.isEmpty() == true ? 0 : static_cast<foundation::usize>(mTerrainRouteLinesMesh.size());
    }
    /// Number of page-border polylines the overlay draws, for tests.
    [[nodiscard]] LUDUS_INLINE foundation::usize GetTerrainCookedPageLineCount() const noexcept
    {
        return mTerrainCookedPagesKey.isEmpty() == true
                   ? 0
                   : static_cast<foundation::usize>(mTerrainCookedPageLinesMesh.size());
    }
    /// An empty key restores normal picking. The brush radius is measured in terrain-local metres.
    /// While a key is set, left presses belong to the brush: they never select or show transform handles.
    /// When canSculpt is false (for example while the previous stroke's preview is pending), presses are
    /// consumed without starting a stroke or picking a height.
    void SetTerrainBrush(const QString& key,
                         foundation::float32 radius,
                         bool shouldPickHeight,
                         bool shouldShowSlope,
                         bool canSculpt);
    /// Make the brush drag one point instead of painting a stroke. TerrainStrokeChanged and TerrainStrokeFinished then
    /// carry the press point and, once the pointer moved, its latest point on the terrain. Call it before
    /// SetTerrainBrush; a change cancels the gesture.
    void SetTerrainPointDragging(bool isDraggingPoint);
    void SetTool(Tool tool);
    void SetStrip(const QJsonObject& screen, const StripSelection& selection, const ScreenGuides& guides);
    [[nodiscard]] bool NudgeStrip(foundation::int32 key, bool shouldResize = false);
    /// Project and pick eligible authored lights by stable identity while assigning a World rule.
    void SetLightPickTargets(const QHash<foundation::uint64, QString>& targets);
    [[nodiscard]] LUDUS_INLINE Tool GetTool() const noexcept
    {
        return mTool;
    }
    void SetActive(bool isActive);
    /// Whether the UI owner currently admits object input and drawing.
    [[nodiscard]] LUDUS_INLINE bool IsActive() const noexcept
    {
        return mIsActive;
    }
    /// Empty follows the viewport; otherwise match the presented graph image letterboxing.
    void SetImageSize(QSize size);
    /// Project picking, the wire cage and handles through the camera of the shown image instead of
    /// the live navigation camera, so they stay on its pixels while a newer camera still renders.
    /// Only clip x/y and the [0, w] depth range are read, so a conventional-depth view is accepted.
    /// @param worldToClip World-to-clip matrix of the shown image.
    /// @param cameraWorld Camera position of the shown image, in World metres; pick rays are built about it.
    void SetPresentedView(const foundation::math::Matrix4& worldToClip, foundation::math::Vector3 cameraWorld);
    /// Follow the live navigation camera again, for images rendered synchronously with it.
    void ClearPresentedView();
    /// Track the pointer without a button: the handle within reach of positionPixel is highlighted.
    /// Returns whether a handle is under the pointer. Ignored while dragging; emits Changed on a new target.
    [[nodiscard]] bool Hover(QPointF positionPixel, const QRectF& framePixel);
    /// Drop the hover highlight, as when the pointer leaves the viewport.
    void ClearHover();
    /// Axis, from 0 for X, of the axis handle under the pointer, or -1 when none, or when it is a plane or centre
    /// handle.
    [[nodiscard]] LUDUS_INLINE foundation::int32 GetHoveredAxis() const noexcept
    {
        return mHoverTarget.Kind == HandleKind::Axis ? mHoverTarget.Index : -1;
    }
    /// The handle of any kind under the pointer; its Index is negative when there is none.
    [[nodiscard]] LUDUS_INLINE HandleTarget GetHoveredHandle() const noexcept
    {
        return mHoverTarget;
    }
    /// Whether the pointer is over a handle of any kind.
    [[nodiscard]] LUDUS_INLINE bool HasHoveredHandle() const noexcept
    {
        return mHoverTarget.IsValid();
    }
    /// Whether a handle drag is in progress.
    [[nodiscard]] LUDUS_INLINE bool IsDragging() const noexcept
    {
        return mStrip.IsDragging() == true || mDragTarget.IsValid() == true || mTerrainStroke.isEmpty() == false;
    }
    /// The handle being dragged; its Index is negative when no drag is in progress.
    [[nodiscard]] LUDUS_INLINE HandleTarget GetDraggedHandle() const noexcept
    {
        return mDragTarget;
    }
    [[nodiscard]] bool Press(QPointF positionPixel, const QRectF& framePixel);
    /// Request the same selection change as clicking empty space.
    void RequestClearSelection();
    /// Request framing for the visible entity under a double-click in the edit view.
    void RequestFrameAt(QPointF positionPixel, const QRectF& framePixel);
    /// Request framing for the selected player spawn. Returns false when there is no spawn to frame.
    [[nodiscard]] bool TryRequestFramePlayer();
    /// Frame the selected probe grid, including one whose bake is disabled.
    [[nodiscard]] bool FrameProbeVolume() noexcept;
    [[nodiscard]] bool Move(QPointF positionPixel, bool shouldSnap);
    [[nodiscard]] bool Release();
    void Cancel();
    /// Paint in the same logical coordinates used by Press. No device or image readback required.
    void Paint(QPainter& inoutPainter, const QRectF& framePixel);
    /// Project the bounded silhouette outline and handle strokes on the GUI thread. Failure clears output, retaining
    /// buffer capacity. The same geometry feeds the native scene graph and the readback painter.
    /// While the GPU draws the mesh silhouette, this overlay still draws the player box, luminaire and handles.
    void BuildOverlay(const QRectF& framePixel, ViewportObjectOverlay& outOverlay);
    /// Leave the selected mesh's silhouette to the GPU, which draws it into the shown image, instead of building it on
    /// the CPU. Emits GpuOutlineChanged when the request that follows from the selection changes.
    void SetGpuOutlineEnabled(bool isEnabled);
    [[nodiscard]] LUDUS_INLINE bool IsGpuOutlineEnabled() const noexcept
    {
        return mIsGpuOutlineEnabled;
    }
    /// The outline the GPU should draw for the last overlay build: the selected object's mesh, its candidate placement
    /// during a drag, and strokes scaled to the shown image.
    /// @return False when no object with a mesh is selected and shown; outRequest is then unchanged.
    [[nodiscard]] bool TryGetGpuOutlineRequest(SelectionOutlineRequest& outRequest) const;
    /// Whether the shown image draws the World's analytic surfaces. While it does not, clicks pass through them to the
    /// meshes the user sees, and a selected one still has its outline.
    void SetAnalyticSurfacesShown(bool areShown);
    void SetVoxelsShown(bool areShown);
    void SetFieldsShown(bool areShown);
    /// Closest mesh triangle or shown analytic surface under a point; empty means background. An analytic surface it
    /// returns is described by GetAnalyticSurfacePick.
    [[nodiscard]] QString Pick(QPointF positionPixel, const QRectF& framePixel);
    /// The analytic surface the last Pick returned; Id is empty when it returned none. The overlay shows its distance,
    /// normal and source identity while it stays selected.
    [[nodiscard]] LUDUS_INLINE const AnalyticSurfacePick& GetAnalyticSurfacePick() const noexcept
    {
        return mAnalyticSurfacePick;
    }
    /// Closest triangle under a point; empty means background. Handles perspective and orthographic views.
    /// Objects whose cached mesh bounds the ray misses, or reaches only beyond the nearest hit so far,
    /// skip their triangles. The cache is rebuilt once after each scene identity change.
    [[nodiscard]] QString PickMesh(QPointF positionPixel, const QRectF& framePixel);
    /// World position of the nearest visible surface under a point: a mesh, analytic surface, voxel or distance field,
    /// through the displayed camera. Selection is unchanged. A miss leaves outPositionWorld unchanged.
    [[nodiscard]] bool
    TryPickSurfacePoint(QPointF positionPixel, const QRectF& framePixel, foundation::math::Vector3d& outPositionWorld);
    enum class ReceiverHit : foundation::uint8
    {
        Miss,
        Tilted,
        Hit,
    };
    /// Pick the nearest face using the displayed camera. Write the mesh ID and world Z for a face parallel to world XY.
    /// A miss or tilted face leaves both outputs unchanged.
    [[nodiscard]] ReceiverHit
    PickReceiver(QPointF positionPixel, const QRectF& framePixel, QString& outObjectId, foundation::float32& outZWorld);
Q_SIGNALS:
    /// The placement under a live transform drag, or an empty object when the drag ends or is cancelled.
    void PlacementGestureChanged(const QString& id, const QJsonObject& placement);
    void Changed();
    /// The selection outline the GPU should draw changed, possibly to none; read it with TryGetGpuOutlineRequest.
    void GpuOutlineChanged();
    void StripCommitted(const QString& id, const QJsonObject& screen);
    void BoundarySelected(const QString& key);
    void SelectionRequested(const QString& id);
    void FrameRequested(const QString& id);
    /// Original stable ID and absolute placement arrays (metres, Euler degrees, positive scale).
    void PlacementCommitted(const QString& id, const QJsonObject& placement);
    /// A counts-layout volume's spacing, in metres, after a centre-handle drag.
    void ProbeSpacingCommitted(const QString& id, foundation::float64 spacingMetres);
    /// A counts-layout volume's new probe count on one axis after a face drag.
    void ProbeFaceCommitted(const QString& id, foundation::int32 axis, foundation::uint32 count, bool isMinimumFace);
    /// A requested edge length, in metres, for a volume-layout resize or a drag past the probe count limit.
    void
    ProbeSizeCommitted(const QString& id, foundation::int32 axis, foundation::float64 sizeMetres, bool isMinimumFace);
    void TerrainExtentCommitted(const QString& key, foundation::float64 extent);
    void TerrainPointPicked(foundation::math::Vector3 positionMesh);
    /// The stroke being dragged gained a point: the local XZ pairs since the press, in order.
    /// The first emission of a gesture carries exactly the press point. Finished, Rejected or Cancelled ends it.
    void TerrainStrokeChanged(const QJsonArray& points);
    void TerrainStrokeFinished(const QJsonArray& points);
    void TerrainStrokeRejected(const QString& message);
    /// Cancel, or pausing sculpting, discarded the stroke being dragged; no Finished or Rejected follows for it.
    void TerrainStrokeCancelled();
    /// The terrain was pressed with a brush while sculpting is paused; no stroke or height pick started.
    void TerrainSculptRefused();

private:
    struct HandleLine
    {
        QLineF Line;
        foundation::int32 Axis = 0;
        /// Rotation ring segments farther from the camera than the pivot draw dimmer.
        bool IsBack = false;
    };
    /// BuildOverlay without the GPU outline hand-off.
    void buildOverlayGeometry(const QRectF& framePixel, ViewportObjectOverlay& outOverlay);

    /// A plane handle: a parallelogram beside the pivot, spanned by the screen directions of two axes.
    struct PlaneHandle
    {
        /// The axis normal to the plane.
        foundation::int32 NormalAxis = 0;
        ViewportHandleFill::Corners CornersPixel{};
    };
    /// The World-to-clip matrix and camera position of the shown image; unchanged when it returns false.
    [[nodiscard]] bool describe(const QRectF& framePixel,
                                foundation::math::Matrix4& outWorldToClip,
                                foundation::math::Vector3& outCameraWorld) const;
    /// False only for a described view whose projection gives positionPixel no ray.
    [[nodiscard]] bool canMakePixelRay(QPointF positionPixel, const QRectF& framePixel) const;
    /// After a gesture found nothing: when the cause is that positionPixel has no ray, show that there and return true.
    [[nodiscard]] bool reportUnavailableRay(QPointF positionPixel, const QRectF& framePixel);
    /// Show the reported problem while the shown camera still has it.
    void appendRayProblem(const QRectF& framePixel, ViewportObjectOverlay& inoutOverlay);
    [[nodiscard]] bool project(foundation::math::Vector3 positionWorld, QPointF& outPositionPixel) const;
    [[nodiscard]] QRectF resolveFrame(const QRectF& framePixel) const;
    /// Pixel position of a clip-space point whose w is positive, in the frame of the last describe.
    [[nodiscard]] QPointF convertClipToPixel(const foundation::math::Vector4& clip) const;
    /// Clip a segment to the homogeneous view volume and project its surviving endpoints into frame pixels.
    /// False for a segment that cannot be seen; outLinePixel is then unchanged.
    [[nodiscard]] bool projectSegment(const SilhouetteSegment& segment, QLineF& outLinePixel) const;
    /// Append the silhouette of object, or its bounding box when its mesh is too large for adjacency, to the overlay.
    void appendObjectOutline(const PreviewObject& object,
                             const foundation::math::Affine3& meshToWorld,
                             ViewportObjectOverlay& inoutOverlay);
    void appendBoxOutline(const foundation::math::Aabb3& bounds,
                          const foundation::math::Matrix4& boundsToClip,
                          ViewportObjectOverlay& inoutOverlay) const;
    void appendPlayerOutline(ViewportObjectOverlay& inoutOverlay) const;
    void appendLightPickMarkers(ViewportObjectOverlay& inoutOverlay) const;
    [[nodiscard]] bool projectLightPickTarget(const graphics::renderer::DirectLight& light,
                                              QPointF& outPositionPixel) const;
    [[nodiscard]] QString pickLightTarget(QPointF positionPixel) const;
    QHash<foundation::uint64, QString> mLightPickTargets;
    void appendProbeVolume(ViewportObjectOverlay& inoutOverlay) const;
    /// Whether the selected volume lays its probes out from the Transform scale.
    [[nodiscard]] bool isProbeVolumeLayout() const noexcept;
    /// The volume box and grid to draw: the authored ones, or the candidate of the drag in progress.
    void getShownProbeVolume(foundation::math::Aabb3& outBoxWorld, graphics::renderer::GiProbeGrid& outGrid) const;
    [[nodiscard]] bool projectProbeFace(const foundation::math::Aabb3& boxWorld,
                                        foundation::float32 spacing,
                                        foundation::int32 face,
                                        QPointF& outPositionPixel) const;
    [[nodiscard]] bool canEditProbeVolume() const noexcept;
    [[nodiscard]] bool projectProbeScaleHandle(const foundation::math::Aabb3& boxWorld,
                                               QPointF& outPositionPixel) const;
    [[nodiscard]] HandleTarget pickProbeHandle(QPointF positionPixel) const;
    [[nodiscard]] bool beginProbeFaceDrag(QPointF positionPixel);
    void dragProbeFace(QPointF positionPixel);
    void dragProbeSpacing(QPointF positionPixel, QPointF deltaPixel, bool shouldSnap);
    /// The selected volume, including a disabled one; zero counts when the selection has none.
    WorldGiProbeVolume mProbeVolume{};
    graphics::renderer::GiProbeGrid mProbeGrid{};
    graphics::renderer::GiProbeGrid mProbeDragGrid{};
    /// The box a face drag previews when editing the edge length.
    foundation::math::Aabb3 mProbeDragBoxWorld{};
    /// Zero when the face drag edits a probe count instead of a length.
    foundation::float64 mProbeDragSizeMetres = 0;
    QRectF mProbeDragFramePixel;
    bool mIsStandaloneProbeVolume = false;
    /// Make mSilhouette the adjacency of scene mesh meshIndex, rebuilding once per scene identity or mesh change.
    /// False when that mesh has no usable adjacency.
    [[nodiscard]] bool refreshSilhouette(foundation::int32 meshIndex);
    void buildHandles();
    void appendTerrainFootprint(ViewportObjectOverlay& inoutOverlay) const;
    void appendClimateOutlines(ViewportObjectOverlay& inoutOverlay) const;
    /// Project each polyline's segments into the overlay, up to its line capacity.
    void appendLines(const QList<QList<foundation::math::Vector3>>& lines,
                     const foundation::math::Affine3& linesToWorld,
                     ViewportObjectOverlay& inoutOverlay) const;
    void appendTerrainBrush(ViewportObjectOverlay& inoutOverlay) const;
    void appendTerrainProbe(ViewportObjectOverlay& inoutOverlay) const;
    void appendTerrainLines(const QString& key,
                            const QList<QList<foundation::math::Vector3>>& linesMesh,
                            ViewportObjectOverlay& inoutOverlay) const;
    struct ReceiverPlaneHit final
    {
        foundation::float32 ZWorld = 0;
        bool IsAligned = false;
    };
    /// Pick the projected guide of an otherwise invisible sensor or edge-on half-plane.
    [[nodiscard]] QString pickOpticalGuide(QPointF positionPixel);
    [[nodiscard]] QString pick(QPointF positionPixel,
                               const QRectF& framePixel,
                               foundation::math::Vector3& outHitMesh,
                               foundation::float32* outSlopeDegreesOrNull,
                               ReceiverPlaneHit* outReceiverOrNull,
                               foundation::float64* outDistanceOrNull = nullptr);
    /// Append mOutlineSegments as pixel lines, up to the overlay's capacity.
    void appendOutlineSegments(ViewportObjectOverlay& inoutOverlay);
    /// Append the outline of the selected analytic surface or virtual detector at its candidate placement during a
    /// drag.
    void appendAnalyticSurfaceOutline(ViewportObjectOverlay& inoutOverlay);
    AnalyticSurfacePick mAnalyticSurfacePick;
    /// Scene the pick was made in: an edit moves the surface, so its measurements then no longer hold.
    QByteArray mAnalyticSurfacePickIdentity;
    bool mAreAnalyticSurfacesShown = false;
    bool mAreVoxelsShown = false;
    bool mAreFieldsShown = false;
    [[nodiscard]] bool updateTerrainBrush(QPointF positionPixel, const QRectF& outerFramePixel);
    /// Returns true when the hit became the stroke's newest point.
    [[nodiscard]] bool appendTerrainStrokePoint();
    [[nodiscard]] HandleTarget pickTerrainHandle(QPointF positionPixel) const;
    [[nodiscard]] bool beginTerrainDrag(QPointF positionPixel);
    void dragTerrainExtent(QPointF positionPixel);
    [[nodiscard]] foundation::math::Vector3 getTerrainHandleMesh(foundation::int32 axis) const noexcept;
    QString mTerrainBrushKey;
    QJsonArray mTerrainStroke;
    foundation::math::Vector3 mTerrainBrushHitMesh;
    foundation::float32 mTerrainBrushRadius = 0;
    foundation::float32 mTerrainSlopeDegrees = 0;
    bool mHasTerrainBrushHit = false;
    bool mShouldPickTerrainHeight = false;
    bool mShouldShowTerrainSlope = false;
    bool mCanSculptTerrain = false;
    bool mIsDraggingTerrainPoint = false;
    bool mHasTerrainStrokeGap = false;
    bool mHasTerrainStrokeOverflowed = false;
    QRectF mTerrainStrokeFramePixel;
    /// One climate outline on the ground plane, in World metres.
    struct ClimateOutline final
    {
        foundation::float32 MinimumX = 0;
        foundation::float32 MinimumZ = 0;
        foundation::float32 MaximumX = 0;
        foundation::float32 MaximumZ = 0;
        bool operator==(const ClimateOutline&) const = default;
    };
    QList<QList<foundation::math::Vector3>> mCameraFrustum;
    QList<ClimateOutline> mClimateOutlines;
    QList<QList<foundation::math::Vector3>> mClimateWindLinesWorld;
    /// The World Map's named areas, drawn like climate outlines.
    QList<ClimateOutline> mMapAreaOutlines;
    TerrainProbeOverlay mTerrainProbe;
    QString mTerrainCookedPagesKey;
    QList<QList<foundation::math::Vector3>> mTerrainCookedPageLinesMesh;
    QString mTerrainLandformKey;
    QList<QList<foundation::math::Vector3>> mTerrainLandformLinesMesh;
    QString mTerrainWaterKey;
    QList<QList<foundation::math::Vector3>> mTerrainWaterLinesMesh;
    QString mTerrainRouteKey;
    QList<QList<foundation::math::Vector3>> mTerrainRouteLinesMesh;
    QString mTerrainFoliageKey;
    QList<QList<foundation::math::Vector3>> mTerrainFoliageLinesMesh;
    foundation::math::Vector2 mTerrainExtent;
    foundation::float32 mTerrainBaseElevation = 0;
    foundation::float32 mTerrainDragExtent = 0;
    /// Axis of the built handle nearest positionPixel within reach, or -1; records that handle's screen direction.
    /// The handle under positionPixel: the centre handle first, then an axis within a few pixels of its shaft, then a
    /// plane handle, then the nearest axis within reach. Records an axis handle's screen direction.
    [[nodiscard]] HandleTarget pickHandle(QPointF positionPixel);
    /// Fill mPlaneHandles for the move tool from each axis's screen direction, skipping a plane seen edge-on.
    void buildPlaneHandles(const foundation::StaticArray<QPointF, AXIS_COUNT>& axisUnitsPixel,
                           const foundation::StaticArray<bool, AXIS_COUNT>& hasAxisUnits,
                           foundation::math::Vector3 forwardWorld);
    /// Colour of a handle with hover and drag emphasis applied. colourAxis selects the axis token.
    [[nodiscard]] QRgb getHandleColour(HandleTarget target, foundation::int32 colourAxis, bool isBack) const;
    /// Append one handle's strokes and fills with hover and drag emphasis applied.
    void appendHandleGeometry(const HandleLine& handle, ViewportObjectOverlay& inoutOverlay) const;
    /// Append a plane handle's casing and solid parallelogram.
    void appendPlaneGeometry(const PlaneHandle& plane, ViewportObjectOverlay& inoutOverlay) const;
    /// Append a uniform scale handle's casing and solid cube.
    void appendUniformGeometry(HandleTarget target, QPointF centerPixel, ViewportObjectOverlay& inoutOverlay) const;
    /// Begin dragging a plane handle: fix the plane through the pivot and where the pointer meets it.
    [[nodiscard]] bool beginPlaneDrag(QPointF positionPixel);
    /// Drag results for the three kinds of handle. Each updates the placement values and the readout text, and returns
    /// false when the pointer gives no usable value.
    [[nodiscard]] bool dragAxis(QPointF deltaPixel, bool shouldSnap, QJsonArray& inoutValues);
    [[nodiscard]] bool dragPlane(QPointF positionPixel, bool shouldSnap, QJsonArray& inoutValues);
    [[nodiscard]] bool dragUniform(QPointF deltaPixel, bool shouldSnap, QJsonArray& inoutValues);
    [[nodiscard]] foundation::math::Affine3 makeTransform(const QJsonObject& placement) const;
    /// Recompute mMeshBoundsMesh for a changed scene identity; false leaves it empty (no rejection).
    [[nodiscard]] bool refreshMeshBounds();
    QPointer<RenderPreview> mPreviewOrNull;
    QString mSelected;
    QJsonObject mPlacement;
    QJsonObject mBasePlacement;
    QJsonObject mCandidate;
    foundation::math::Affine3 mParentToWorld;
    foundation::math::Affine3 mBaseParentToWorld;
    foundation::math::Matrix4 mWorldToClip;
    foundation::math::Matrix4 mPresentedWorldToClip;
    /// Camera positions of the two views above, in World metres.
    foundation::math::Vector3 mCameraWorld;
    foundation::math::Vector3 mPresentedCameraWorld;
    QRectF mFramePixel;
    QSize mImageSize;
    QPointF mPressPixel;
    QPointF mPivotPixel;
    QPointF mAxisPixel;
    foundation::float64 mPixelsPerUnit = 1;
    foundation::float64 mRotationDirection = 1;
    /// Half extent of the selected entity's luminaire panel, outlined in the overlay; zero when it has none.
    foundation::float32 mLuminaireHalfExtentWorld = 0;
    /// Width, height and depth of the selected entity's absorbing medium box before its Transform, outlined in the
    /// overlay because raster draws nothing for it; zero when it has none.
    foundation::math::Vector3 mMediumSizeBox{};
    foundation::math::Vector3d mPlayerEyeWorld{};
    bool mHasPlayerSpawn = false;
    bool mShouldPreviewPlayerMove = false;
    static constexpr foundation::usize MAX_HANDLE_LINES =
        static_cast<foundation::usize>(AXIS_COUNT) * static_cast<foundation::usize>(RING_SEGMENTS);
    foundation::FixedArray<HandleLine, MAX_HANDLE_LINES> mHandles;
    static constexpr foundation::usize MAX_PLANE_HANDLES = static_cast<foundation::usize>(AXIS_COUNT);
    foundation::FixedArray<PlaneHandle, MAX_PLANE_HANDLES> mPlaneHandles;
    /// Whether the scale tool's centre handle, at the pivot, is built.
    bool mHasUniformHandle = false;
    /// The plane a plane drag moves in: through the pivot as pressed, with the world directions of its two parent
    /// axes, and where the pointer met it when pressed.
    ViewUnprojection mDragUnprojection;
    foundation::math::Vector3 mDragPlaneOriginWorld;
    foundation::math::Vector3 mDragPlaneNormalWorld;
    foundation::math::Vector3 mDragPlaneStartWorld;
    foundation::int32 mDragPlaneFirstAxis = 0;
    foundation::int32 mDragPlaneSecondAxis = 1;
    /// Numeric readout of the drag in progress, and the pointer position it follows.
    QString mReadoutText;
    QPointF mReadoutAnchorPixel;
    ViewportObjectOverlay mPaintOverlay;
    /// Welded edge adjacency of the selected object's mesh, cached with the scene identity and mesh it was built for.
    MeshSilhouette mSilhouette;
    QByteArray mSilhouetteIdentity;
    foundation::int32 mSilhouetteMesh = -1;
    bool mHasSilhouette = false;
    /// Scratch for one object's outline, reused between builds.
    foundation::Array<SilhouetteSegment> mOutlineSegments;
    /// Padded mesh-space bounds, one per scene mesh, of the scene whose Identity is mMeshBoundsIdentity.
    foundation::Array<foundation::math::Aabb3> mMeshBoundsMesh;
    QByteArray mMeshBoundsIdentity;
    /// What the GPU outline draws, as of the last overlay build; Mesh is -1 when nothing is outlined.
    struct GpuOutline final
    {
        QByteArray SceneIdentity;
        foundation::int32 Mesh = -1;
        foundation::math::Affine3 MeshToWorld{};
        foundation::float32 StrokeScale = 1;
        [[nodiscard]] friend bool operator==(const GpuOutline&, const GpuOutline&) = default;
    };
    GpuOutline mGpuOutline;
    GpuOutline mGpuOutlineReported;
    friend class ViewportStrip;
    ViewportStrip mStrip;
    Tool mTool = Tool::Move;
    HandleTarget mDragTarget;
    HandleTarget mHoverTarget;
    bool mCanEdit = false;
    bool mIsActive = true;
    bool mHasPresentedView = false;
    /// A click that needed a ray had none at mRayProblemPixel.
    bool mHasRayProblem = false;
    QPointF mRayProblemPixel;
    bool mIsGpuOutlineEnabled = false;
    bool mHasReportedGpuOutline = false;
};
} // namespace ludus::editor
