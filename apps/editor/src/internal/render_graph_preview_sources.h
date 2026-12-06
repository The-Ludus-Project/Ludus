#pragma once

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>

#include "internal/render_graph_shader_usages.h"

#include <QByteArray>
#include <QPointer>
#include <QString>
#include <QWidget>

class QLabel;
class QObject;
class QPushButton;
class QTreeWidget;
class QTreeWidgetItem;

namespace ludus::editor
{
/// The accepted preview a Shader sources list describes: the presented generation and the build
/// inputs it recorded (code editor M7). Generation 0 means no graph frame is presented.
struct RenderGraphPreviewIdentity final
{
    /// The presented activation serial; 0 when no graph frame is presented.
    foundation::uint64 Generation = 0;
    /// The recorded build input digest (ComputeRenderGraphBuildIdentity); empty when the preview
    /// carries no verified provenance, such as the engine's prebuilt default.
    QByteArray InputIdentity;
    QString RootFile;      ///< The previewed package-relative root graph.
    QString Configuration; ///< The previewed configuration ID.
    /// The draft revision the build captured; 0 when unverified.
    foundation::uint64 SourceRevision = 0;

    [[nodiscard]] bool operator==(const RenderGraphPreviewIdentity& other) const = default;
};

/// What the Shader sources list needs from the workspace that owns the render-graph package and
/// its preview. GUI thread only.
class RenderGraphPreviewSourceHost
{
public:
    virtual ~RenderGraphPreviewSourceHost() = default;
    /// The preview currently presented, read without hashing the package.
    [[nodiscard]] virtual RenderGraphPreviewIdentity GetPresentedPreview() const = 0;
    /// The current draft revision; the list refreshes when it or the preview changes.
    [[nodiscard]] virtual foundation::uint64 GetDraftRevision() const = 0;
    /// Whether `preview`'s recorded inputs equal the current draft's, so the draft's programs are
    /// the programs the preview ran. False for an unverified preview.
    [[nodiscard]] virtual bool IsPreviewCurrent(const RenderGraphPreviewIdentity& preview) const = 0;
    /// The programs `preview`'s configuration runs in the current draft.
    [[nodiscard]] virtual RenderGraphPreviewPrograms
    FindPreviewPrograms(const RenderGraphPreviewIdentity& preview) const = 0;
    /// Whether `program`, taken from `programs`, still names the same node and program.
    [[nodiscard]] virtual bool IsPreviewProgramCurrent(const RenderGraphPreviewPrograms& programs,
                                                       const RenderGraphPreviewProgram& program) const = 0;
    /// Open `program`'s source at its entry function. outHasEntryLine is false when the function
    /// was not found and the source opened at its first line.
    /// @return False, changing nothing, when the source is not part of the package.
    [[nodiscard]] virtual bool OpenPreviewSource(const RenderGraphPreviewProgram& program, bool& outHasEntryLine) = 0;
    /// Select `program`'s node on the graph canvas, in its owning graph and configuration.
    /// @return False, changing nothing, when the node cannot be shown.
    [[nodiscard]] virtual bool ShowPreviewNode(const RenderGraphPreviewProgram& program) = 0;
    /// Run Build & Preview, the repair for a preview whose inputs are not the current draft.
    virtual void RequestPreviewBuild() = 0;

protected:
    RenderGraphPreviewSourceHost() = default;
    RenderGraphPreviewSourceHost(const RenderGraphPreviewSourceHost&) = default;
    RenderGraphPreviewSourceHost& operator=(const RenderGraphPreviewSourceHost&) = default;
};

/// Whether a Shader sources list can link the presented preview to source.
enum class RenderGraphPreviewSourcesState : foundation::uint8
{
    NoPreview,  ///< No graph frame is presented.
    Unverified, ///< The preview recorded no build inputs, so its programs are unknown.
    Stale,      ///< The draft changed after the preview was built; links are unavailable.
    Linked,     ///< The rows are the programs the presented preview ran.
};

/// The Shader sources list in the Render Preview panel (code editor M7, CE14): for the presented
/// preview, every program its configuration runs, with the graph instance, slot or technique, the
/// selected variant, the entry function and the source. Activating a row opens the source at the
/// entry function; Show Node selects the node. Before either, the list checks that the same
/// preview is still presented with the current draft's inputs and that the row still names the same
/// program, so a result for an earlier preview or context never opens another program. Links are
/// unavailable while the preview is stale; Build & Preview repairs that. The list never edits a
/// document. GUI thread only.
class RenderGraphPreviewSources final : public QWidget
{
    Q_OBJECT
public:
    /// @param inoutHost Answers queries and opens results. `inoutHostLifetime` is the QObject whose
    /// destruction ends it; the list then stops querying it.
    RenderGraphPreviewSources(RenderGraphPreviewSourceHost& inoutHost,
                              QObject& inoutHostLifetime,
                              QWidget* parentOrNull = nullptr);
    /// Read the presented preview and the draft again; rebuilds the rows only when either changed.
    void Refresh();
    /// Open the source of the row at `index` at its entry function.
    /// @return False, with the reason and its repair under the list, when the preview, the draft's
    /// inputs or the row changed after the list was made.
    bool OpenSource(foundation::int32 index);
    /// Select the node of the row at `index` on the graph canvas; checked like OpenSource.
    bool ShowNode(foundation::int32 index);
    [[nodiscard]] LUDUS_INLINE RenderGraphPreviewSourcesState GetState() const noexcept
    {
        return mState;
    }
    /// The rows shown, empty unless GetState is Linked.
    [[nodiscard]] LUDUS_INLINE const RenderGraphPreviewPrograms& GetPrograms() const noexcept
    {
        return mPrograms;
    }
    /// The preview the rows describe.
    [[nodiscard]] LUDUS_INLINE const RenderGraphPreviewIdentity& GetPreview() const noexcept
    {
        return mPreview;
    }
    /// The summary line, for tests and accessibility.
    [[nodiscard]] QString GetSummary() const;
    /// The last refusal or note under the list, or empty.
    [[nodiscard]] QString GetStatus() const;

private:
    void rebuild(const RenderGraphPreviewIdentity& preview, foundation::uint64 revision);
    void report(const QString& message);
    [[nodiscard]] bool checkRow(foundation::int32 index);
    [[nodiscard]] foundation::int32 getCurrentIndex() const;
    void updateButtons();
    RenderGraphPreviewSourceHost& mHost;
    QPointer<QObject> mHostLifetime;
    QLabel* mSummary;
    QTreeWidget* mResults;
    QLabel* mStatus;
    QPushButton* mOpen;
    QPushButton* mShowNode;
    QPushButton* mBuild;
    RenderGraphPreviewSourcesState mState = RenderGraphPreviewSourcesState::NoPreview;
    RenderGraphPreviewIdentity mPreview;
    foundation::uint64 mRevision = 0;
    bool mHasRefreshed = false;
    RenderGraphPreviewPrograms mPrograms;
};
} // namespace ludus::editor
