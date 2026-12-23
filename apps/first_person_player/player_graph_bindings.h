#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/filesystem/filesystem.hpp>
#include <ludus/foundation/parsing/json.hpp>

#include <string_view>

// The player's reader for a cooked LudusBoundGraphs table (WB5). The project tools write the table
// (scripts/python/ludus_tools/render_graph_binding_cook.py); the player admits a World's graph choice from it
// before activation, without project files, editor state or shader tools. A request outside the World's own
// choices is denied even when another World shipped the requested bytes. See
// docs/architecture/render-graph-authoring.md, "Present, play and package".
namespace ludus::first_person
{
inline constexpr std::string_view BOUND_GRAPH_FORMAT = "LudusBoundGraphs";
inline constexpr foundation::uint64 BOUND_GRAPH_VERSION = 1;
/// The table version of a cook with render scripts or callbacks. It adds the flavor, logic and scripts sections.
inline constexpr foundation::uint64 BOUND_GRAPH_LOGIC_VERSION = 2;
inline constexpr std::string_view BOUND_GRAPH_TABLE = "bindings.json";
inline constexpr std::string_view BOUND_GRAPH_ENGINE_RASTER = "engine:raster";
inline constexpr std::string_view BOUND_GRAPH_ENGINE_RASTER_CONFIGURATION = "Default";
/// The legacy binding revision a table records for a project without ludus.rendering.json.
inline constexpr std::string_view BOUND_GRAPH_LEGACY_REVISION = "legacy";
/// The table limit the cook enforces (MAX_MANIFEST_BYTES).
inline constexpr foundation::usize MAX_BOUND_GRAPH_TABLE_BYTES = foundation::usize{16} * 1024 * 1024;
/// Hexadecimal characters of one SHA-256 identity.
inline constexpr foundation::usize BOUND_GRAPH_DIGEST_CHARACTERS = 64;
/// Longest project-relative target path the resolver admits (render_graph_bindings.MAX_PATH_BYTES).
inline constexpr foundation::usize MAX_BOUND_GRAPH_PATH_BYTES = 1024;

enum class BoundGraphStatus : foundation::uint8
{
    Ok,
    Unreadable,         ///< The table or a payload cannot be read.
    Malformed,          ///< The table breaks the format's schema or references.
    UnsupportedVersion, ///< Another format or version; never guessed.
    CapacityExceeded,   ///< The table exceeds the player's reader limits.
    Stale,              ///< The table records another binding revision than the request.
    OutOfScope,         ///< The World is not a target of this table.
    Denied,             ///< The requested graph and configuration are not among the World's choices.
    Damaged,            ///< A payload's size or SHA-256 differs from the inventory and its content identity.
};

/// A short, stable name of a status for diagnostics.
[[nodiscard]] std::string_view DescribeBoundGraphStatus(BoundGraphStatus status) noexcept;

/// One admitted choice. Views borrow the owning PlayerGraphBindings.
struct BoundGraphChoice final
{
    std::string_view Graph;              ///< Project graph key, or engine:raster.
    std::string_view Configuration;      ///< Configuration ID of that graph.
    std::string_view Artifact;           ///< SHA-256 of the runtime bytes; empty for Engine Raster.
    std::string_view Runtime;            ///< Package-relative runtime path; empty for Engine Raster.
    foundation::uint64 RuntimeBytes = 0; ///< Inventory size of the runtime; zero for Engine Raster.
    std::string_view InterfaceIdentity;  ///< Recorded CPU interface identity; empty for Engine Raster.
    std::string_view Logic;              ///< SHA-256 of the render logic payload; empty without scripts.
    std::string_view LogicPath;          ///< Package-relative render logic path; empty without scripts.
    foundation::uint64 LogicBytes = 0;   ///< Inventory size of the render logic.
    [[nodiscard]] bool IsEngineRaster() const noexcept
    {
        return Artifact.empty() == true;
    }
    /// Whether render scripts or callbacks run with this choice.
    [[nodiscard]] bool HasLogic() const noexcept
    {
        return Logic.empty() == false;
    }
};

/// A requested graph and configuration; either may be empty to take the World's default.
struct BoundGraphName
{
    /// The graph key, such as "dim" or "engine:raster"; empty selects the World's default graph.
    std::string_view Graph;
    /// The configuration name; empty selects the default for the chosen graph.
    std::string_view Configuration;
};

/// A verified table. Every view it returns borrows its owned document and stays valid until Load or destruction.
class PlayerGraphBindings final
{
public:
    /// Read and validate `<directory>/bindings.json`. Failure preserves the loaded table.
    [[nodiscard]] BoundGraphStatus Load(std::string_view directory) noexcept;
    /// Validate table bytes without a directory; ReadRuntime then reports Unreadable. Failure preserves the table.
    [[nodiscard]] BoundGraphStatus Decode(std::string_view bytes) noexcept;
    [[nodiscard]] bool IsLoaded() const noexcept;
    /// The binding revision: its SHA-256, or "legacy" for a project without bindings.
    [[nodiscard]] std::string_view GetBindingRevision() const noexcept;
    /// The shader profile every artifact carries, or empty when the table names none.
    [[nodiscard]] std::string_view GetProfile() const noexcept;
    /// Admit a request for one World, as render_graph_binding_cook.select_choice does.
    /// An empty graph selects the World's default. An empty configuration selects the default's configuration for
    /// the default graph and the graph's declared default for another graph. Failure preserves outChoice.
    [[nodiscard]] BoundGraphStatus SelectWorld(std::string_view worldPath,
                                               const BoundGraphName& requested,
                                               BoundGraphChoice& outChoice) const noexcept;
    /// The World's admitted choices in table order; OutOfScope when the World is not a target.
    [[nodiscard]] BoundGraphStatus ListWorldChoices(std::string_view worldPath,
                                                    foundation::Array<BoundGraphChoice>& outChoices) const noexcept;
    /// Whether the choice's artifact was cooked for a shader profile, such as "metal".
    [[nodiscard]] bool HasProfile(const BoundGraphChoice& choice, std::string_view profile) const noexcept;
    /// Read a choice's runtime and check its inventory size and SHA-256, which is also its artifact identity.
    /// Damaged when either differs; failure preserves outBytes.
    [[nodiscard]] BoundGraphStatus ReadRuntime(const BoundGraphChoice& choice,
                                               foundation::Array<foundation::uint8>& outBytes) const noexcept;
    /// Read a choice's render logic with the same checks. Unreadable when HasLogic is false.
    [[nodiscard]] BoundGraphStatus ReadLogic(const BoundGraphChoice& choice,
                                             foundation::Array<foundation::uint8>& outBytes) const noexcept;
    /// Whether the table was cooked without development render logic. False for a table without render logic.
    [[nodiscard]] bool IsShipping() const noexcept;

private:
    [[nodiscard]] BoundGraphStatus validate() const noexcept;
    [[nodiscard]] foundation::parsing::JsonValue findWorld(std::string_view worldPath) const noexcept;
    [[nodiscard]] bool makeChoice(foundation::parsing::JsonValue choice, BoundGraphChoice& outChoice) const noexcept;

    foundation::parsing::JsonDocument mDocument;
    foundation::filesystem::Directory mDirectory;
    bool mIsLoaded = false;
    bool mHasDirectory = false;
};
} // namespace ludus::first_person
