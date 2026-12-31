#pragma once

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>

#include "internal/render_graph_availability.h"
#include "internal/render_graph_document.h"
#include "internal/render_graph_layout.h"
#include "internal/render_graph_minimap.h"
#include "internal/render_graph_node_ports.h"
#include "internal/render_graph_view_state.h"

#include <QGraphicsView>
#include <QHash>
#include <QJsonObject>
#include <QMap>
#include <QPointF>
#include <QSet>
#include <QSize>
#include <QString>
#include <QStringList>
#include <QVector>

QT_BEGIN_NAMESPACE
class QGraphicsPathItem;
class QGraphicsRectItem;
class QGraphicsEllipseItem;
class QGraphicsSimpleTextItem;
class QGraphicsTextItem;
class QGraphicsScene;
class QShowEvent;
class QRubberBand;
class QFocusEvent;
class QResizeEvent;
class QPaintEvent;
class QAction;
class QColor;
class QFrame;
class QLabel;
class QToolBar;
class QMenu;
QT_END_NAMESPACE

namespace ludus::editor
{
class RenderGraphNavigation;
class RenderGraphHistory;
class RenderGraphComments;
class RenderGraphReroutes;
class RenderGraphDiagnostics;
class RenderGraphExecutionPlan;
class RenderGraphStageBar;
/// Connection domain shown on the canvas (docs/architecture/render-graph-authoring.md,
/// "Node and connection contracts"). Shader functions live in build manifests, not here.
enum class RenderGraphDomain : foundation::uint8
{
    SceneView,
    Execution,
    Resource,
    Subgraph,
    Interface,
};

/// Result of the canvas pre-check of one proposed edge. Code uses the shared validator's
/// RenderGraph error names (Port, MultipleWriters, TypeMismatch, AttachmentMismatch, Cycle) without the prefix.
struct RenderGraphLinkCheck final
{
    QString Code;
    QString Reason;
    [[nodiscard]] bool IsLegal() const noexcept
    {
        return Code.isEmpty();
    }
};

/// Domain of a node kind; unknown kinds are Execution so they remain visible.
[[nodiscard]] RenderGraphDomain GetRenderGraphDomain(const QString& kind);

/// All supported authored node kinds can be disabled. Interface cards have no node kind.
[[nodiscard]] bool CanDisableRenderGraphNode(const QString& kind);

/// Explain how to bypass this kind or restore a required producer.
[[nodiscard]] QString DescribeDisabledNode(const QString& kind);

/// False only for an explicit Boolean false on an authored node.
[[nodiscard]] bool IsRenderGraphNodeEnabled(const QJsonObject& node);

/// Pre-check a `node.port` -> `node.port` edge against the draft configuration before it is
/// committed: direction, known ports, type, a single writer per input, within-frame cycles
/// and newly provable texture-contract mismatches through subgraph bindings.
/// The shared CLI validator still owns legality; this only gives the canvas immediate reasons.
/// shouldReplaceExisting allows an occupied destination; all other checks still apply.
[[nodiscard]] RenderGraphLinkCheck CheckRenderGraphLink(const RenderGraphDocument& document,
                                                        const QString& file,
                                                        const QString& configuration,
                                                        const QString& from,
                                                        const QString& to,
                                                        bool shouldReplaceExisting = false);

/// Pre-check a `from` -> `to` edge to an input of node, a complete record that is not in the draft
/// yet, exactly as CheckRenderGraphLink would once node has been added. Rejects an identity that is
/// empty or already used, and a `to` that is not on node. Used to offer and add a node together
/// with its connection (RenderGraphDocument::AddNode). Does not modify the draft.
[[nodiscard]] RenderGraphLinkCheck CheckRenderGraphLinkToNewNode(const RenderGraphDocument& document,
                                                                 const QString& file,
                                                                 const QString& configuration,
                                                                 const QJsonObject& node,
                                                                 const QString& from,
                                                                 const QString& to);

/// Pre-check a `from` -> `to` edge whose destination port does not exist yet, exactly as CheckRenderGraphLink
/// would once a port of type had been added: `to` is `node.port` for a new input of a node in the configuration,
/// or `#outputs.port` for a new configuration output. Rejects a port name the node or interface already uses.
/// Used to offer and add a port together with its connection (RenderGraphDocument::ConnectToNewInput).
/// Does not modify the draft.
[[nodiscard]] RenderGraphLinkCheck CheckRenderGraphLinkToNewInput(const RenderGraphDocument& document,
                                                                  const QString& file,
                                                                  const QString& configuration,
                                                                  const QString& from,
                                                                  const QString& to,
                                                                  const QString& type);

/// @brief Render scripts bound to one displayed node, as its badge states them.
struct RenderGraphScriptNote final
{
    /// One line, such as "meter → exposure · Live".
    QString Label;
    QString Explanation;
    /// A script needs a repair or stopped.
    bool IsProblem = false;

    [[nodiscard]] bool operator==(const RenderGraphScriptNote& other) const = default;
};

// RG3b visual node canvas over one configuration of a RenderGraphDocument draft. The canvas
// owns no graph state: it renders the draft and emits typed edit requests that the Renderer
// workspace applies through the same document operations as the inspector, so undo, save and
// validation are shared. A drag gesture reports all moved nodes once, on release, so it is one
// undo step. Nodes without an authored layout position are placed by dependency order only for
// display. Illegal links are rejected before any request with the validator's reason codes.
// GUI thread only. See docs/development/render-graph-authoring.md#node-canvas-and-preview-rg3b.
class RenderGraphCanvas final : public QGraphicsView
{
    Q_OBJECT
public:
    static constexpr foundation::int32 MAX_COORDINATE = RenderGraphDocument::MAX_COORDINATE;

    /// Expand available Scene members; connected members remain visible when collapsed.
    void SetSceneBundleExpanded(const QString& node, bool isExpanded);
    /// Current per-canvas expansion preference for this configuration and node.
    [[nodiscard]] bool IsSceneBundleExpanded(const QString& node) const;
    explicit RenderGraphCanvas(const RenderGraphDocument& document, QWidget* parentOrNull = nullptr);
    ~RenderGraphCanvas() override;
    RenderGraphCanvas(const RenderGraphCanvas&) = delete;
    RenderGraphCanvas& operator=(const RenderGraphCanvas&) = delete;

    /// Show a configuration of a draft graph file; an empty file clears the canvas.
    void ShowConfiguration(const QString& file, const QString& configuration);
    /// Re-read the draft after any document change, keeping the view and selection.
    void Rebuild();
    /// Current World drawable reference in physical pixels; empty means unavailable.
    /// Refreshes size annotations without changing drafts, selection, layout or undo history.
    void SetReferenceSize(const QSize& size);
    /// Capabilities of the device that previews graphs. Unavailable nodes are greyed with a badge
    /// naming the cause and fix, and a notice summarizes the configuration. View only: preserves
    /// drafts, selection, layout and undo history.
    void SetDeviceProfile(const RenderGraphDeviceProfile& profile);
    [[nodiscard]] LUDUS_INLINE const RenderGraphDeviceProfile& GetDeviceProfile() const noexcept
    {
        return mDeviceProfile;
    }
    /// Show which render scripts are bound to displayed nodes, by node ID. View only, like SetDeviceProfile.
    void SetScriptNotes(const QMap<QString, RenderGraphScriptNote>& notes);
    [[nodiscard]] LUDUS_INLINE const QMap<QString, RenderGraphScriptNote>& GetScriptNotes() const noexcept
    {
        return mScriptNotes;
    }
    /// Availability of a displayed node; Available for unknown IDs and nodes that can run.
    [[nodiscard]] RenderGraphAvailabilityFeedback GetNodeAvailability(const QString& node) const;
    /// The displayed configuration's availability notice; empty when every node can run.
    [[nodiscard]] LUDUS_INLINE const QString& GetAvailabilitySummary() const noexcept
    {
        return mAvailability.Summary;
    }
    /// Frame all node boxes, including configuration interfaces. View only: preserves
    /// selection, authored positions and undo. Empty graphs are a no-op; magnification is bounded.
    void FitGraph();
    /// Frame the selected authored nodes; no selection is a no-op. Never edits the draft.
    void FitSelection();
    /// Add canvas layout actions with current selection availability to a caller-owned menu.
    /// Actions use the shared MoveRequested operation; keep the menu on the GUI thread.
    void AddLayoutMenu(QMenu& inoutMenu);
    /// Center a directed port and highlight its connections until pointer movement.
    void RevealPort(const QString& endpoint, bool isOutput);
    /// Request one saved-position edit for selected authored nodes, or all authored nodes when
    /// shouldArrangeAll is true (Arrange only). Preserves selection and dependency tracing.
    /// Invalid/insufficient input or an active gesture returns false without an edit. Unchanged
    /// saved positions are a successful no-op. Arrange frames its targets after synchronous handling.
    [[nodiscard]] bool ApplyLayout(RenderGraphLayoutOperation operation, bool shouldArrangeAll = false);
    /// Restore 100% magnification around the viewport centre, preserving selection and draft.
    void ResetZoom();
    /// Overview pinned over the viewport corner; see RenderGraphMinimap. Owned by the canvas.
    [[nodiscard]] RenderGraphMinimap& GetMinimap() noexcept;
    /// Show or hide the minimap. View only; the choice is not saved with the graph.
    void SetMinimapVisible(bool isVisible);
    [[nodiscard]] bool IsMinimapVisible() const noexcept;
    /// Cards the minimap draws, in paint order: stage frames first, then every shown card. Copies; no scene pointers.
    [[nodiscard]] QVector<RenderGraphMinimapCard> GetMinimapCards() const;
    /// The scene rectangle the viewport currently shows.
    [[nodiscard]] QRectF GetVisibleSceneRectangle() const;
    /// Move the view so a scene point is at the viewport centre, keeping zoom. View only: never edits the draft.
    void CentreViewOn(QPointF scenePosition);
    /// Lay the cards out left to right by dependency order with few crossings: the selection when two or more
    /// cards are selected, otherwise every authored card. One undo step; the result is saved as layout positions.
    /// Returns false when nothing could be laid out (see ApplyLayout).
    [[nodiscard]] bool AutoLayout();
    /// Capture selection, bounded magnification, scene centre and trace mode without changing the view.
    [[nodiscard]] RenderGraphViewState CaptureViewState() const;
    /// Restore a GUI-thread snapshot in the currently displayed configuration. Returns false for
    /// nonfinite/out-of-range zoom or centre, preserving the view on failure. Missing node IDs are
    /// ignored, and no remaining selection clears tracing. Cancels pending auto-fit and notifies
    /// selection listeners; never changes the document or its undo history.
    [[nodiscard]] bool RestoreViewState(const RenderGraphViewState& state);
    /// Per-package browser navigation and breadcrumbs, owned by this canvas. GUI thread only.
    [[nodiscard]] RenderGraphHistory& GetHistory() noexcept;
    /// Canvas-owned comment editing and grouped gestures; GUI thread only.
    [[nodiscard]] RenderGraphComments& GetComments() noexcept;
    /// Apply comment stage visibility/proxy routing, retaining logical selection and trace. GUI thread only.
    void RefreshCommentPresentation();
    /// Whether either logical wire endpoint is hidden in a stage; reroutes remain saved until expansion.
    [[nodiscard]] bool IsWireCollapsed(const QString& from, const QString& to) const;
    /// Canvas-owned reroute presentation and gestures; GUI thread only, valid for canvas lifetime.
    [[nodiscard]] RenderGraphReroutes& GetReroutes() noexcept;
    /// Canvas-owned report counts, source freshness and diagnostic navigation; GUI thread only.
    [[nodiscard]] RenderGraphDiagnostics& GetDiagnostics() noexcept;
    /// Canvas-owned accepted-plan overlay and Plan page; GUI thread only.
    [[nodiscard]] RenderGraphExecutionPlan& GetExecutionPlan() noexcept;
    /// Repaint plan badges/activity without changing selection, tracing, transforms or saved coordinates.
    void RefreshPlanOverlay();
    /// Current document revision, for rejecting stale modal/gesture operations.
    [[nodiscard]] foundation::uint64 GetDocumentRevision() const noexcept;
    /// Copy authored card geometry without configuration interface boxes.
    [[nodiscard]] QVector<RenderGraphLayoutNode> GetAuthoredNodeBounds() const;
    /// Crossings and total length of the shown wires as straight port-to-port chords. movedCards measures as if
    /// those cards had these top-left positions instead, without moving anything.
    [[nodiscard]] RenderGraphWireMeasure MeasureWires(const QHash<QString, QPointF>& movedCards = {}) const;
    /// Whether the canvas is suggesting Tidy layout: the saved layout is tangled and Auto Layout would at least
    /// halve its crossings. Dismissing it lasts for this configuration until the editor restarts.
    [[nodiscard]] bool IsTidySuggested() const;
    /// Preview supplied saved integer positions without editing or changing selection/trace.
    /// Unknown nodes are ignored; callers cancel or commit the corresponding gesture afterward.
    void PreviewNodePositions(const QVector<RenderGraphNodePosition>& positions);
    [[nodiscard]] const QString& GetFile() const noexcept
    {
        return mFile;
    }
    [[nodiscard]] const QString& GetConfiguration() const noexcept
    {
        return mConfiguration;
    }
    [[nodiscard]] foundation::int32 GetNodeCount() const;
    [[nodiscard]] foundation::int32 GetEdgeCount() const;
    [[nodiscard]] bool HasNode(const QString& node) const;
    /// Displayed scene position of a node's top-left corner.
    [[nodiscard]] QPointF GetNodePosition(const QString& node) const;
    /// Scene position of a port connector or its collapsed-stage boundary proxy; outputs are on the right edge.
    [[nodiscard]] QPointF GetPortPosition(const QString& endpoint, bool isOutput) const;
    /// Type of a displayed port, such as ColorTexture; empty when the canvas does not show it.
    [[nodiscard]] QString GetPortType(const QString& endpoint, bool isOutput) const;
    /// Domain colour category of a displayed node (for tests and accessibility text).
    [[nodiscard]] RenderGraphDomain GetNodeDomain(const QString& node) const;
    /// Authored node under a viewport position, or empty.
    [[nodiscard]] QString FindNodeAt(QPoint position) const;
    void SelectNode(const QString& node);
    /// Select authored nodes without emitting a user-selection event; unknown IDs are ignored.
    void SelectNodes(const QStringList& nodes);
    /// Select every authored node of the displayed configuration and notify selection listeners. Never edits the draft.
    void SelectAllNodes();
    /// Scroll the node into view without changing the current zoom or selection.
    void RevealNode(const QString& node);
    [[nodiscard]] QStringList GetSelectedNodes() const;
    /// Remove the display marker and accessibility description without changing graph state.
    void ClearDiagnostic();
    /// Reveal a diagnostic's authored node/interface and ring its exact port when present.
    /// Missing ports fall back to their owner. Display only; cleared by the next rebuild.
    /// Returns false when no displayed owner exists; never changes document/history.
    /// isWarning selects an amber Warning outline/label instead of the error presentation.
    [[nodiscard]] bool ShowDiagnostic(const QJsonObject& location,
                                      const QString& description,
                                      bool isWarning = false,
                                      const QString& comparison = {});
    /// Current display marker, empty after a rebuild or when its owner is absent.
    [[nodiscard]] QJsonObject GetDiagnosticLocation() const;

    /// Gesture entry points shared by mouse handling and tests. A gesture moves every
    /// selected node live in the view and reports the final positions once in EndDrag.
    void BeginDrag(const QStringList& nodes);
    void UpdateDrag(QPointF delta);
    void EndDrag();
    /// Request an edge from an output to an input; rejected links emit LinkRejected.
    /// With shouldReplaceExisting, a legal drop replaces the input source in one undo step.
    [[nodiscard]] bool RequestLink(const QString& from, const QString& to, bool shouldReplaceExisting = false);
    /// Drop a wire from the output `from` on node's body, away from its ports: connect the first shown free input
    /// that accepts it, otherwise request a new matching input (ConnectNewInputRequested). A node that can take
    /// neither emits LinkRejected with the reason and returns false. Never edits the draft directly.
    [[nodiscard]] bool RequestBodyLink(const QString& from, const QString& node);
    /// Request a new input on node, or a new configuration output for `#outputs`, matching the output `from`
    /// (PlanRenderGraphNewInput). A rejected plan emits LinkRejected with the reason and returns false.
    [[nodiscard]] bool RequestNewInputLink(const QString& from, const QString& node);
    /// Activate a node as a double-click does: enter a Subgraph or request node details. Return does
    /// the same for the one selected node.
    [[nodiscard]] bool ActivateNode(const QString& node);
    /// Shader stage actions of the one selected pass (rendering workspace RW2), shown beside it while
    /// port labels are readable. Owned by the canvas; GUI thread only.
    [[nodiscard]] RenderGraphStageBar& GetStageBar() noexcept;
    /// Ask to open stage `slot` of displayed node `node`, as its stage button and context menu do:
    /// emits ShaderStageRequested. False, emitting nothing, when the node has no such stage.
    [[nodiscard]] bool RequestShaderStage(const QString& node, const QString& slot);
    /// Report why a navigation or connection the author started on the canvas failed, and the repair,
    /// beside the stage actions when they show, else in a notice over the viewport. Empty clears it, as do
    /// the next wire drag, accepted connection, selection or configuration change. Never edits the draft.
    void ShowNavigationProblem(const QString& message);
    /// The shown navigation or connection problem; empty when none.
    [[nodiscard]] QString GetNavigationProblem() const;
    /// Layout position for node, a record not in the draft yet, that puts its input connector on
    /// inputPosition once it is added with a `from` -> `node.input` connection. Uses the same port
    /// rows as the canvas, including hidden Scene bundle members. Returns inputPosition when the
    /// node has no such input.
    [[nodiscard]] QPointF
    GetNewNodePosition(const QJsonObject& node, const QString& from, const QString& input, QPointF inputPosition) const;

Q_SIGNALS:
    /// The preview device changed, including startup or detachment while a picker is open.
    void DeviceProfileChanged();
    /// Inspect a copied endpoint without selecting nodes or changing tracing.
    void ResourceInspectionRequested(const QString& endpoint, bool isOutput);
    /// Passive resource hover; no document or viewer mutation. Pinning is owned by the inspector.
    void ResourceHovered(const QString& endpoint, bool isOutput);
    /// Drawable reference for draft resource descriptions, in physical pixels.
    void ReferenceSizeChanged(const QSize& size);
    /// Open the displayed configuration interface editor (double-click an interface box).
    void InterfaceEditRequested();
    void NodeSelected(const QString& node);
    /// Complete authored-node selection after a mouse or keyboard gesture.
    void NodesSelected(const QStringList& nodes);
    void CopyRequested();
    void PasteRequested();
    void RemoveNodesRequested(const QStringList& nodes);
    /// Context target is empty on the background or configuration interface.
    void ContextMenuRequested(const QString& node, const QPoint& globalPosition);
    /// Open Quick Add at a scene position: Shift+A at the pointer (or the view centre when the
    /// pointer is outside), or a double-click on empty canvas. Never edits the draft.
    void QuickAddRequested(QPointF scenePosition);
    /// Open Quick Add filtered to nodes that accept the output `from`: a wire from it was released on
    /// empty canvas (inputPosition is the drop point), or the output was clicked without dragging
    /// (inputPosition is a column gap to its right). The new node's input belongs at inputPosition.
    /// Never edits the draft.
    void ConnectQuickAddRequested(const QString& from, QPointF inputPosition);
    void MoveRequested(const QVector<ludus::editor::RenderGraphNodePosition>& positions);
    void ConnectRequested(const QString& from, const QString& to);
    void ReplaceConnectionRequested(const QString& from, const QString& to);
    /// Give node a new input matching the output `from` and connect it, in one undo step: a wire was dropped on
    /// node's body and none of its inputs accepted it, or Connect to New Input was chosen on the output.
    /// The receiver plans the port again (PlanRenderGraphNewInput) and applies RenderGraphDocument::ConnectToNewInput.
    void ConnectNewInputRequested(const QString& from, const QString& node);
    void DisconnectRequested(const QString& from, const QString& to);
    void RemoveRequested(const QString& node);
    /// Open shared authoring controls for an ordinary node; Subgraphs keep their enter gesture.
    void NodeDetailsRequested(const QString& node);
    /// Enter the referenced configuration from this authored Subgraph instance.
    void SubgraphActivated(const QString& asset, const QString& configuration, const QString& instance);
    /// Open the source of stage `slot` of displayed node `node` at its entry function (stage button,
    /// context menu or RequestShaderStage). Never edits the draft.
    void ShaderStageRequested(const QString& node, const QString& slot);
    void ShaderBindingRequested(const QString& endpoint, bool isOutput, const QString& slot);
    /// The displayed configuration is about to be replaced; its selection and framing are still shown.
    /// Listeners capture them synchronously (RW2 pins). Never emitted for a re-render of the same one.
    void ConfigurationLeaving(const QString& file, const QString& configuration);
    void LinkRejected(const QString& reason);
    /// Layout was rejected before any document edit; reason is suitable for the status line.
    void LayoutRejected(const QString& reason);

protected:
    void contextMenuEvent(QContextMenuEvent* event) override;
    bool viewportEvent(QEvent* event) override;
    void showEvent(QShowEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void paintEvent(QPaintEvent* event) override;
    /// Scrolling moves the viewport's child widgets with the scene; the Tidy notice is pinned back to its corner.
    void scrollContentsBy(int deltaX, int deltaY) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void keyReleaseEvent(QKeyEvent* event) override;
    void focusOutEvent(QFocusEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;

private:
    struct NodeView;
    struct EdgeView;
    [[nodiscard]] QJsonObject configuration() const;
    void updateEdges();
    [[nodiscard]] foundation::int32 findRerouteSegment(const QString& from, const QString& to, QPointF position) const;
    void updateSelection();
    void updateConnectionHighlight();
    void notifySelection();
    [[nodiscard]] QString nodeAt(QPointF position) const;
    [[nodiscard]] QString portAt(QPointF position, bool& outIsOutput) const;
    [[nodiscard]] QString edgeAt(QPointF position, QString& outTo) const;
    void clearLinkTarget();
    void hideLinkFeedback();
    void cancelLink();
    void refreshFeedback();
    [[nodiscard]] QString previewAdmittedLink(const QString& endpoint);
    /// First shown input of node that accepts a wire from `from` without replacing a connection; empty when none.
    [[nodiscard]] QString findFreeInput(const QString& from, const QString& node) const;
    /// Drag feedback over node's body away from its ports: ring the free input a drop connects, or show the input a
    /// drop would add as a dashed row on the card. Returns the hint text; outColour is the accept or reject colour.
    [[nodiscard]] QString previewBodyLink(const QString& node, QColor& outColour);
    /// End the dragged wire at the input a body drop connects or adds, so the candidate edge is visible.
    void snapLinkPreview();
    /// Aim the held wire at a viewport position and preview what a release there would do.
    void previewLinkAt(QPoint pointer);
    void updateLinkFeedback(QPointF position);
    /// Frame bounds in the viewport. With shouldClearMinimap the minimap's corner is left free, so a fitted graph
    /// never starts with cards hidden under it.
    void fitBounds(const QRectF& bounds, bool shouldClearMinimap = false);
    /// Pin the minimap to the viewport's bottom-right corner, above the scene.
    void placeMinimap();
    /// Pin the availability notice to the viewport's top edge, above the scene.
    void placeAvailabilityNotice();
    /// Show the selected pass's stages, or hide the bar; clears a navigation problem when the node changes.
    void refreshStageBar();
    /// Keep the stage bar beside its node's top edge, inside the viewport; hidden in the overview and drags.
    void placeStageBar();
    void placeTidyNotice();
    /// Width the Tidy notice leaves free for the minimap's corner; zero while the minimap is hidden.
    [[nodiscard]] foundation::int32 getMinimapReserve() const;
    /// Display-only placement of cards without saved positions; saved cards and interface boxes stay put.
    void placeDisplayCards(const QSet<QString>& savedCards);
    /// View-time nudge for saved cards that touch or overlap at the current card size. The offsets are worked out
    /// once when a configuration is first shown and reapplied on later rebuilds while a card's saved position is
    /// unchanged, so a card the author moves stays exactly where it was dropped. Never edits the document.
    void settleAuthoredCards(const QHash<QString, QPointF>& authored);
    /// Offer Tidy layout when the saved layout is tangled and Auto Layout would untangle it.
    void refreshTidySuggestion();
    /// A first move in a configuration fixes every shown card where it is, so no card jumps to a new spot.
    void appendUnsavedPositions(QVector<RenderGraphNodePosition>& inoutPositions) const;
    void updateFramingControls();
    void applyViewTransform(const RenderGraphViewState& state);
    void rebuildNavigation();
    void updateSemanticZoom(bool shouldForce = false);
    /// Scroll the view so its content moves by a viewport-pixel delta; never edits the draft.
    void panBy(QPoint delta);
    void zoomAt(foundation::float64 factor, QPointF position);

    const RenderGraphDocument& mDocument;
    QGraphicsScene* mScene;
    QToolBar* mFramingToolbar;
    RenderGraphNavigation* mNavigation;
    RenderGraphHistory* mHistoryOrNull = nullptr;
    RenderGraphComments* mCommentsOrNull = nullptr;
    RenderGraphReroutes* mReroutesOrNull = nullptr;
    RenderGraphDiagnostics* mDiagnostics;
    RenderGraphExecutionPlan* mExecutionPlanOrNull = nullptr;
    QAction* mFitGraphAction;
    QAction* mFitSelectionAction;
    QAction* mAutoLayoutAction;
    QAction* mMinimapAction;
    RenderGraphMinimap* mMinimapOrNull = nullptr;
    QLabel* mZoomLabel;
    /// Viewport overlay naming why the displayed configuration cannot run here; hidden when it can.
    QLabel* mAvailabilityNotice;
    RenderGraphStageBar* mStageBar;
    /// A navigation problem shown while no stage bar is visible; hidden otherwise.
    QLabel* mNavigationNotice;
    QFrame* mTidyNotice;
    QLabel* mTidyNoticeText;
    QSet<QString> mDismissedTidyLayouts;
    /// The minimap reserve the Tidy notice was last fitted to, so it is refitted only when the minimap changes.
    foundation::int32 mTidyNoticeReserve = 0;
    /// A saved card's view-time nudge and the saved position it was worked out for.
    struct DisplayNudge final
    {
        QPointF SavedPosition;
        QPointF Offset;
    };
    /// "file#configuration" the nudges below belong to; empty before the first rebuild.
    QString mNudgeKey;
    QHash<QString, DisplayNudge> mNudges;
    /// Cards shown away from their saved position by the last rebuild.
    qsizetype mNudgedCardCount = 0;
    RenderGraphDeviceProfile mDeviceProfile;
    QMap<QString, RenderGraphScriptNote> mScriptNotes;
    RenderGraphConfigurationAvailability mAvailability;
    foundation::float64 mPresentedScale = 0;
    /// Whether the presented zoom is the overview (no port labels), where resting wires recede further.
    bool mIsOverview = false;
    QGraphicsRectItem* mDiagnosticMarkerOrNull = nullptr;
    QGraphicsSimpleTextItem* mDiagnosticLabelOrNull = nullptr;
    QGraphicsSimpleTextItem* mDiagnosticComparisonOrNull = nullptr;
    QString mDiagnosticText;
    QJsonObject mDiagnosticLocation;
    QString mFile;
    QString mConfiguration;
    QHash<QString, NodeView*> mNodes;
    QStringList mExpandedSceneBundles;
    QStringList mHiddenSelection;
    QVector<EdgeView*> mEdges;
    /// Wires per card, built lazily from mEdges and cleared with them; marks hub cards for dimming.
    QHash<QString, qsizetype> mWireCounts;
    QStringList mDragNodes;
    QHash<QString, QPointF> mDragOrigins;
    QPointF mDragOffset;
    QPointF mPressPosition;
    QString mLinkFrom;
    /// Viewport position of the pointer holding mLinkFrom's wire; scrolling moves the scene under it.
    QPoint mLinkPointer;
    QGraphicsPathItem* mLinkPreviewOrNull = nullptr;
    QGraphicsTextItem* mLinkHintOrNull = nullptr;
    QGraphicsEllipseItem* mLinkPortOrNull = nullptr;
    QString mLinkPortTooltip;
    QGraphicsPathItem* mDisplacedWireOrNull = nullptr;
    QString mLinkEndpoint;
    /// Card whose body, away from its ports, is under a dragged wire; empty over a port or the background.
    QString mLinkNode;
    /// Free input of mLinkNode that a body drop connects; empty when the drop adds a new input instead.
    QString mLinkBodyInput;
    /// Dashed row naming the input a body drop adds; a child of mLinkNode's frame, removed with the link target.
    QGraphicsRectItem* mLinkNewInputOrNull = nullptr;
    /// Scene position of the new input's connector while mLinkNewInputOrNull is shown.
    QPointF mLinkNewInputPosition;
    bool mIsLinkTargetOutput = false;
    QString mHoveredPort;
    /// Card under the pointer, empty over none; focuses its wires like a selection.
    QString mHoveredNode;
    bool mIsHoveredOutput = false;
    QSize mReferenceSize;
    QRubberBand* mSelectionBox;
    QPoint mSelectionStart;
    QPoint mPanPosition;
    QStringList mSelectionBeforeBox;
    bool mIsBoxSelecting = false;
    bool mIsPanning = false;
    bool mIsSpacePressed = false;
    bool mIsDragging = false;
    bool mShouldFitOnShow = false;
};
} // namespace ludus::editor
