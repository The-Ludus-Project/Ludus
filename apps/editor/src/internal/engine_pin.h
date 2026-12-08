#pragma once

// Engine pin status and engine install validation.
//
// Private editor header (not installed). A version-2 project builds against a
// machine-local engine install recorded in ignored `.ludus/local.json`. The
// trusted tooling backend (scripts/python/ludus_tools/engine_pin.py) compares
// that install's manifest revision with the editor's checkout and reports the
// result through the `engine_pin` protocol event. This header holds the parsed
// status and the folder checks the Repair dialog runs before it accepts a path,
// so nobody needs to hand-edit `.ludus/local.json`. The dialog also offers
// compatible engines from the shared SDK store (scripts/python/ludus_tools/sdkstore.py).

#include <ludus/foundation/base/types.h>

#include <QList>
#include <QString>
#include <QStringList>

#include <optional>

namespace ludus::editor
{
/// How the project's selected engine install relates to this editor's engine.
enum class EnginePinState : foundation::uint8
{
    None,    ///< Not checked yet, or the project selects no local install.
    Current, ///< Built from the same revision as this editor's checkout.
    Stale,   ///< Built from another revision; games build against different engine code.
    Invalid, ///< The selection is not a usable install (for example a build folder).
    Unknown, ///< A revision is missing, so the install cannot be compared.
};

/// Parsed `engine_pin` report for the open project.
struct EnginePinStatus
{
    EnginePinState State = EnginePinState::None;
    QString Installation;       ///< Selected install folder as recorded by the project.
    QString PinnedRevision;     ///< Revision recorded in the install's manifest; may be empty.
    QString EditorRevision;     ///< Revision of this editor's tooling checkout; may be empty.
    QString Message;            ///< Human explanation including the available action.
    bool IsEditorOwned = false; ///< True when the install lives below this checkout's out/install.
};

/// A move of the project's CI pin (`config/ludus-tools-revision.txt`) to this editor's engine revision.
///
/// The tooling (scripts/python/ludus_tools/ci_pin.py) reports it through the
/// `ci_pin_offer` protocol event when a repair moves the project to this editor's
/// engine and its CI still builds another Ludus revision. It is also reported
/// when that repair failed to configure a project that checks its engine against
/// the pin (IsAfterFailedVerification); the project cannot build until the pin
/// moves. The editor shows `Message` in a confirmation dialog and, when the user
/// confirms, echoes `ToolsRef`, `ShouldRefresh` and `Files` in a `project_ci_pin`
/// request, so the tooling changes exactly the files the dialog named or refuses
/// with Conflict. After a failed verification, a moved pin repairs the project again.
struct CiPinOffer
{
    QString ToolsRef;           ///< 40-character Ludus commit CI would build; this editor's checkout.
    QString Previous;           ///< Commit CI builds now; empty when the project has no pin file.
    bool ShouldRefresh = false; ///< Also regenerate the unedited generated workflow.
    QStringList Files;          ///< Project-relative files the move writes; never empty in a valid offer.
    QString Message;            ///< What the move changes, including an edited workflow left as it is.
    /// True when the repair that offers the move failed to configure the project because the
    /// project checks its engine against the pin it would move.
    bool IsAfterFailedVerification = false;
};

/// Map a protocol state string to its enum value.
/// @return The state, or no value for an unrecognized string (a protocol error).
[[nodiscard]] std::optional<EnginePinState> ParseEnginePinState(const QString& text) noexcept;

/// True when the editor should offer "Use this editor's engine": the selected
/// install is stale or unusable. Current and unknown states need no action.
[[nodiscard]] bool ShouldOfferEditorEngine(const EnginePinStatus& status) noexcept;

/// Map a native profile such as `macos-clang-development` to its SDK build flavor.
/// @return `Debug`, `Development` or `Release`; empty for an unrecognized profile.
[[nodiscard]] QString GetFlavorForProfile(const QString& profile);

/// Result of checking a folder the user offered as an engine install.
struct EngineInstallCheck
{
    bool IsInstall = false; ///< True when the folder holds an installed engine of the expected flavor.
    QString Flavor;         ///< Flavor recorded in the install's manifest, when readable.
    QString Revision;       ///< Revision recorded in the install's manifest, when readable.
    QString Message;        ///< Why the folder was rejected, or a short identity summary.
};

/// Check that `folder` is an installed Ludus engine before repair records it.
///
/// Reads only `share/Ludus/LudusSdkManifest.json` (bounded) and looks for CMake
/// build-tree markers, so a build folder is rejected with a message that names
/// the mistake. The tooling backend repeats the full ABI/version validation.
/// @param folder Absolute folder path chosen by the user.
/// @param expectedFlavor Required build flavor, or empty to accept any flavor.
[[nodiscard]] EngineInstallCheck CheckEngineInstallFolder(const QString& folder, const QString& expectedFlavor);

/// List installs below `<toolingRoot>/out/install` whose manifest matches `expectedFlavor`.
/// @return Absolute install folders sorted by name; empty when none exist.
[[nodiscard]] QStringList DiscoverEngineInstalls(const QString& toolingRoot, const QString& expectedFlavor);

/// What an engine in the shared SDK store must match to be offered for a project.
/// Empty fields accept any value.
struct EngineInstallRequirement
{
    QString Flavor;        ///< Build flavor, for example `Development`.
    QString EngineVersion; ///< Exact engine version the project requires.
    QString TargetTriple;  ///< Target triple, for example `arm64-apple-darwin`.
};

/// An engine in the shared SDK store that the Repair dialog can offer.
struct StoreEngineInstall
{
    QString Folder;   ///< Absolute store entry folder (the install prefix).
    QString Revision; ///< Source revision recorded in the manifest; may be empty.
    QString Origin;   ///< `tooling-checkout`, `selected-install`, or `release` for an archive install.
};

/// Default shared SDK store root, mirroring `ludus_tools.sdkstore.default_store_root`:
/// `LUDUS_SDK_STORE`, else `$XDG_DATA_HOME/ludus`, else `~/Library/Application Support/Ludus`
/// on macOS and `~/.local/share/ludus` elsewhere.
[[nodiscard]] QString GetDefaultSdkStoreRoot();

/// Map a native profile to the SDK target triple the tooling expects for it on
/// this machine, mirroring `ludus_tools.native.target_for_profile`.
/// @return The triple, or empty for an unrecognized profile or CPU architecture.
[[nodiscard]] QString GetTargetTripleForProfile(const QString& profile);

/// List published entries of the shared SDK store at `storeRoot` that match `requirement`.
///
/// Reads only each entry's bounded manifest and origin record. Staging and
/// corrupt entries are skipped. Nothing is written.
/// @return Entries sorted by folder name; empty when the store is empty or absent.
[[nodiscard]] QList<StoreEngineInstall> DiscoverStoreEngineInstalls(const QString& storeRoot,
                                                                    const EngineInstallRequirement& requirement);

/// Short label for a store entry: its origin, abbreviated revision and digest suffix.
[[nodiscard]] QString DescribeStoreEngineInstall(const StoreEngineInstall& install);
} // namespace ludus::editor
