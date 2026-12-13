#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/identity/uuid.hpp>

#include <QByteArray>
#include <QJsonValue>
#include <QString>
#include <QWidget>

namespace ludus::editor
{
struct RenderScene;
class WorldDocument;

// The seam through which the Editor reaches the optional World Demo sample
// (docs/decisions/0028-hosted-world-presentation.md#world-demo-and-the-build-boundary).
// The sample's editor library, under apps/world_demo/editor, implements these interfaces and
// registers them when the Editor is built with LUDUS_EDITOR_WORLD_DEMO=ON. The Editor itself
// compiles no sample header, codec or render item: without a registration it refuses
// World-demo Worlds and names the build option that adds the sample.

/// The `schema` identifier of World-demo Worlds and of the sample's project schema.
[[nodiscard]] QString GetWorldDemoSchemaId();
/// Whether the document was loaded against the World-demo schema, whether or not the sample is available.
[[nodiscard]] bool HasWorldDemoSchema(const WorldDocument& document) noexcept;
/// Why a World-demo World cannot open in this Editor build.
[[nodiscard]] QString DescribeWorldDemoUnavailableReason();
/// The repair for DescribeWorldDemoUnavailableReason: the build option that adds the sample, or an ordinary World.
[[nodiscard]] QString DescribeWorldDemoRepair();
/// DescribeWorldDemoUnavailableReason followed by DescribeWorldDemoRepair.
[[nodiscard]] QString DescribeWorldDemoUnavailable();

/// The World tab of the sample's room scatter. GUI thread; owned by its Qt parent.
class WorldDemoScatterTab : public QWidget
{
    Q_OBJECT

public:
    explicit WorldDemoScatterTab(QWidget* parentOrNull) : QWidget(parentOrNull) {}
    WorldDemoScatterTab(const WorldDemoScatterTab&) = delete;
    WorldDemoScatterTab& operator=(const WorldDemoScatterTab&) = delete;
    ~WorldDemoScatterTab() override = default;

    /// @brief Show the scatter of the open World-demo World.
    ///
    /// Regenerates only when the World's draft or file changed since the previous call. A World whose room cannot be
    /// generated keeps the previous rooms and shows the reason in the tab.
    /// @param document The open World; it must have the World-demo schema.
    /// @param path The World's file, whose sibling World-demo rooms share the generation session.
    virtual void ShowWorld(const WorldDocument& document, const QString& path) = 0;
    /// Forget the shown draft, so the next ShowWorld resynchronises from the World.
    virtual void ForgetShownDraft() noexcept = 0;
    /// @brief The open room's `scatter_generation` member, as its World should save it.
    /// @param outMember Replaced on success; unchanged on failure.
    /// @param outError Why the record cannot be saved and how to repair it; written only on failure.
    /// @return Whether the tab has an open room whose record fits a World-demo room.
    [[nodiscard]] virtual bool TryGetRecord(QJsonValue& outMember, QString& outError) const = 0;
    /// Show why the open World did not save the latest record; the tab resynchronises from the World next.
    virtual void ShowRecordRefused(const QString& reason) = 0;

Q_SIGNALS:
    /// The open room's overrides or accepted placements changed and its World should save TryGetRecord.
    /// @param message What changed, for the World's status.
    void RecordChanged(const QString& message);
};

/// @brief The sample's editor services. Implementations are immutable after registration.
///
/// LoadScene runs on the scene load worker; every other member runs on the GUI thread.
class WorldDemoSupport
{
public:
    WorldDemoSupport() = default;
    WorldDemoSupport(const WorldDemoSupport&) = delete;
    WorldDemoSupport& operator=(const WorldDemoSupport&) = delete;
    virtual ~WorldDemoSupport() = default;

    /// @brief The sample's built-in project schema, for a World-demo project without its own.
    /// @param outSchema Replaced on success.
    /// @param outError The repair, written only on failure.
    [[nodiscard]] virtual bool ReadSchema(QByteArray& outSchema, QString& outError) const = 0;
    /// @brief Convert a legacy World-demo level file into a World-demo World.
    ///
    /// A colliding settings-entity ID is replaced by one minted from `entropy`; when it is unavailable the import
    /// fails with `outError` and `inoutDocument` unchanged.
    [[nodiscard]] virtual bool ImportLegacy(WorldDocument& inoutDocument,
                                            const foundation::identity::EntropySource& entropy,
                                            const QByteArray& source,
                                            QString& outError) const = 0;
    /// @brief Check that the World projects to a level the sample's game accepts.
    /// @param outError The failed rule and its repair, written only on failure.
    [[nodiscard]] virtual bool CheckWorld(const WorldDocument& document, QString& outError) const = 0;
    /// Whether a `scatter_generation` member, as compact JSON, is a record the sample's game reads.
    [[nodiscard]] virtual bool IsScatterGenerationValid(const QByteArray& member) const = 0;
    /// @brief Build the World viewport's scene from the game's own first-frame extraction.
    /// @param document World-demo World to extract.
    /// @param outScene Written only on success.
    /// @param outError Reason for a rejected World, written only on failure.
    [[nodiscard]] virtual bool
    LoadScene(const WorldDocument& document, RenderScene& outScene, QString& outError) const = 0;
    /// @brief Create the Scatter tab.
    /// @param parent The tab's Qt parent, which owns it.
    [[nodiscard]] virtual WorldDemoScatterTab* CreateScatterTab(QWidget* parent) const = 0;
};

/// @brief Register the sample's services, or clear them with nullptr.
///
/// Call on the GUI thread before the first World opens and keep `supportOrNull` alive until the Editor exits;
/// the registration is read without synchronization afterwards, including from the scene load worker.
void SetWorldDemoSupport(const WorldDemoSupport* supportOrNull) noexcept;
/// The registered sample services; nullptr when the Editor was built without the World Demo sample.
[[nodiscard]] const WorldDemoSupport* GetWorldDemoSupportOrNull() noexcept;
} // namespace ludus::editor
