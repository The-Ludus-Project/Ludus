#include "player_graph_bindings.h"

#include "player_render_logic_payload.h"

#include <ludus/content/content.h>
#include <ludus/content/render_graph_format/runtime_package.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/strings/string.hpp>

namespace ludus::first_person
{
using namespace foundation;
using parsing::JsonValue;
namespace
{
constexpr std::string_view ARTIFACT_DIRECTORY = "graphs/";
constexpr std::string_view RUNTIME_SUFFIX = ".lurgrt";
constexpr std::string_view LOGIC_DIRECTORY = "logic/";
constexpr std::string_view LOGIC_SUFFIX = ".lurlogic";
constexpr std::string_view SCRIPT_SIDECAR = "ludus.render-scripts.json";
constexpr std::string_view DEVELOPMENT_FLAVOR = "development";
constexpr std::string_view SHIPPING_FLAVOR = "shipping";
constexpr std::string_view NAMES_SUFFIX = ".resources.json";
constexpr std::string_view ROOT_SUFFIX = ".lurender.json";
constexpr std::string_view BUILD_MANIFEST_SUFFIX = ".lushader.json";
constexpr std::string_view WORLD_KIND = "world";
constexpr std::string_view WORLD_SUFFIX = ".world.json";
constexpr std::string_view SCENE_KIND = "scene";
constexpr std::string_view SCENE_SUFFIX = ".luscene.json";
// The cook's bounds: MAX_TARGETS project files, and every root configuration plus Engine Raster per target.
constexpr usize MAX_TARGETS = 256;
constexpr usize MAX_ROOTS = 64;
constexpr usize MAX_CONFIGURATIONS = 8;
constexpr usize MAX_ARTIFACTS = MAX_ROOTS * MAX_CONFIGURATIONS;
constexpr usize MAX_CHOICES = MAX_ARTIFACTS + 1;
constexpr usize MAX_LOGIC = 256;
// Two payloads, the runtime and its resource names, per artifact, and one per render logic.
constexpr usize MAX_PAYLOADS = 2 * MAX_ARTIFACTS + MAX_LOGIC;
constexpr usize MAX_TABLE_VALUES = usize{1024} * 1024;
constexpr usize MAX_TABLE_DEPTH = 8;
constexpr usize HEX_DIGITS_PER_BYTE = 2;
constexpr uint8 NIBBLE_BITS = 4;
constexpr uint8 NIBBLE_MASK = 0xf;
constexpr usize DECIMAL_DIGITS = 10;

[[nodiscard]] bool IsDigest(std::string_view value) noexcept
{
    if (value.size() != BOUND_GRAPH_DIGEST_CHARACTERS)
    {
        return false;
    }
    for (const char character : value)
    {
        const bool isDigit = character >= '0' && character <= '9';
        const bool isLowerHex = character >= 'a' && character <= 'f';
        if (isDigit == false && isLowerHex == false)
        {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool ReadDigest(JsonValue value, std::string_view& outDigest) noexcept
{
    std::string_view text;
    if (value.String(text) == false || IsDigest(text) == false)
    {
        return false;
    }
    outDigest = text;
    return true;
}

[[nodiscard]] bool ReadNonempty(JsonValue value, std::string_view& outText) noexcept
{
    std::string_view text;
    if (value.String(text) == false || text.empty() == true || text.size() > MAX_BOUND_GRAPH_PATH_BYTES)
    {
        return false;
    }
    outText = text;
    return true;
}

[[nodiscard]] bool IsPortablePath(std::string_view path) noexcept
{
    return path.size() <= MAX_BOUND_GRAPH_PATH_BYTES && filesystem::ValidPath(path) == true;
}

/// The directory and suffix around a payload named by its content digest.
struct PayloadPattern
{
    std::string_view Directory;
    std::string_view Suffix;

    [[nodiscard]] bool IsPath(std::string_view path, std::string_view digest) const noexcept
    {
        return path.size() == Directory.size() + digest.size() + Suffix.size() && path.starts_with(Directory) == true &&
               path.ends_with(Suffix) == true && path.substr(Directory.size(), digest.size()) == digest;
    }
};
constexpr PayloadPattern RUNTIME_PATTERN{ .Directory = ARTIFACT_DIRECTORY, .Suffix = RUNTIME_SUFFIX };
constexpr PayloadPattern LOGIC_PATTERN{ .Directory = LOGIC_DIRECTORY, .Suffix = LOGIC_SUFFIX };

// A target row's sort key.
struct TargetKey
{
    std::string_view Kind;
    std::string_view Path;

    // Python compares (kind, path) tuples by code point; UTF-8 byte order is the same order.
    [[nodiscard]] bool IsAfter(const TargetKey& previous) const noexcept
    {
        const int byKind = Kind.compare(previous.Kind);
        return byKind != 0 ? byKind > 0 : Path.compare(previous.Path) > 0;
    }
};

// The table's top-level sections that artifacts and target rows are checked against.
struct TableSections
{
    JsonValue Graphs;
    JsonValue Artifacts;
    JsonValue Payloads;
    JsonValue Profile;
    JsonValue Logic; ///< Invalid in a table without render logic.
};

[[nodiscard]] std::string_view GetString(JsonValue value) noexcept
{
    std::string_view text;
    return value.String(text) == true ? text : std::string_view{};
}

[[nodiscard]] JsonValue FindPayload(JsonValue payloads, std::string_view path) noexcept
{
    for (usize i = 0; i < payloads.Count(); ++i)
    {
        const JsonValue payload = payloads.At(i);
        if (GetString(payload.Get("path")) == path)
        {
            return payload;
        }
    }
    return {};
}

[[nodiscard]] BoundGraphStatus ValidateGraphs(JsonValue graphs) noexcept
{
    for (usize i = 0; i < graphs.MemberCount(); ++i)
    {
        std::string_view key;
        JsonValue graph;
        if (graphs.MemberAt(i, key, graph) == false ||
            graph.Fields({"root", "manifest", "default_configuration", "generation", "sources"}) == false ||
            graph.Get("sources").Object() == false)
        {
            return BoundGraphStatus::Malformed;
        }
        if (key == BOUND_GRAPH_ENGINE_RASTER)
        {
            if (graph.Get("root").Null() == false || graph.Get("manifest").Null() == false ||
                GetString(graph.Get("default_configuration")) != BOUND_GRAPH_ENGINE_RASTER_CONFIGURATION ||
                graph.Get("generation").Null() == false || graph.Get("sources").MemberCount() != 0)
            {
                return BoundGraphStatus::Malformed;
            }
            continue;
        }
        std::string_view root;
        std::string_view manifest;
        std::string_view configuration;
        std::string_view generation;
        if (key.empty() == true || ReadNonempty(graph.Get("root"), root) == false ||
            root.ends_with(ROOT_SUFFIX) == false || ReadNonempty(graph.Get("manifest"), manifest) == false ||
            manifest.ends_with(BUILD_MANIFEST_SUFFIX) == false ||
            ReadNonempty(graph.Get("default_configuration"), configuration) == false ||
            ReadDigest(graph.Get("generation"), generation) == false)
        {
            return BoundGraphStatus::Malformed;
        }
        const JsonValue sources = graph.Get("sources");
        for (usize s = 0; s < sources.MemberCount(); ++s)
        {
            std::string_view source;
            JsonValue sourceDigest;
            std::string_view digest;
            if (sources.MemberAt(s, source, sourceDigest) == false || ReadDigest(sourceDigest, digest) == false)
            {
                return BoundGraphStatus::Malformed;
            }
        }
    }
    return BoundGraphStatus::Ok;
}

[[nodiscard]] BoundGraphStatus ValidatePayloads(JsonValue payloads, bool hasLogic) noexcept
{
    if (payloads.Array() == false || payloads.Count() > MAX_PAYLOADS)
    {
        return BoundGraphStatus::Malformed;
    }
    for (usize i = 0; i < payloads.Count(); ++i)
    {
        const JsonValue payload = payloads.At(i);
        std::string_view path;
        uint64 bytes = 0;
        std::string_view digest;
        if (payload.Fields({"path", "bytes", "sha256"}) == false || ReadNonempty(payload.Get("path"), path) == false ||
            payload.Get("bytes").Integer(bytes) == false || ReadDigest(payload.Get("sha256"), digest) == false ||
            IsPortablePath(path) == false)
        {
            return BoundGraphStatus::Malformed;
        }
        const bool isLogic = hasLogic == true && path.starts_with(LOGIC_DIRECTORY) == true;
        const std::string_view directory = isLogic == true ? LOGIC_DIRECTORY : ARTIFACT_DIRECTORY;
        if (path.starts_with(directory) == false || path.substr(directory.size()).find('/') != std::string_view::npos)
        {
            return BoundGraphStatus::Malformed;
        }
        for (usize j = 0; j < i; ++j)
        {
            if (GetString(payloads.At(j).Get("path")) == path)
            {
                return BoundGraphStatus::Malformed;
            }
        }
    }
    return BoundGraphStatus::Ok;
}

[[nodiscard]] BoundGraphStatus ValidateArtifacts(const TableSections& sections) noexcept
{
    const JsonValue artifacts = sections.Artifacts;
    const JsonValue payloads = sections.Payloads;
    const JsonValue profile = sections.Profile;
    std::string_view requiredProfile;
    if (profile.Null() == false && profile.String(requiredProfile) == false)
    {
        return BoundGraphStatus::Malformed;
    }
    for (usize i = 0; i < artifacts.MemberCount(); ++i)
    {
        std::string_view artifact;
        JsonValue record;
        std::string_view runtime;
        std::string_view names;
        std::string_view identity;
        if (artifacts.MemberAt(i, artifact, record) == false || IsDigest(artifact) == false ||
            record.Fields({"runtime", "names", "interface_identity", "profiles"}) == false ||
            ReadNonempty(record.Get("runtime"), runtime) == false ||
            RUNTIME_PATTERN.IsPath(runtime, artifact) == false || ReadNonempty(record.Get("names"), names) == false ||
            names.size() != runtime.size() + NAMES_SUFFIX.size() || names.starts_with(runtime) == false ||
            names.ends_with(NAMES_SUFFIX) == false || ReadDigest(record.Get("interface_identity"), identity) == false ||
            record.Get("profiles").Array() == false)
        {
            return BoundGraphStatus::Malformed;
        }
        const JsonValue profiles = record.Get("profiles");
        bool hasRequiredProfile = profile.Null() == true;
        for (usize p = 0; p < profiles.Count(); ++p)
        {
            std::string_view name;
            if (profiles.At(p).String(name) == false)
            {
                return BoundGraphStatus::Malformed;
            }
            hasRequiredProfile = hasRequiredProfile == true || name == requiredProfile;
        }
        const JsonValue runtimePayload = FindPayload(payloads, runtime);
        if (hasRequiredProfile == false || runtimePayload.Valid() == false ||
            GetString(runtimePayload.Get("sha256")) != artifact || FindPayload(payloads, names).Valid() == false)
        {
            return BoundGraphStatus::Malformed;
        }
    }
    const usize logicCount = sections.Logic.Valid() == true ? sections.Logic.MemberCount() : 0;
    return payloads.Count() == 2 * artifacts.MemberCount() + logicCount ? BoundGraphStatus::Ok
                                                                        : BoundGraphStatus::Malformed;
}

/// The version 2 sections: the flavor, one record per render logic payload and the digests of its sources.
[[nodiscard]] BoundGraphStatus ValidateLogic(JsonValue root, const TableSections& sections) noexcept
{
    const std::string_view flavor = GetString(root.Get("flavor"));
    const JsonValue scripts = root.Get("scripts");
    const JsonValue logic = sections.Logic;
    if ((flavor != DEVELOPMENT_FLAVOR && flavor != SHIPPING_FLAVOR) || scripts.Object() == false ||
        scripts.Get(SCRIPT_SIDECAR).Valid() == false || logic.Object() == false || logic.MemberCount() == 0 ||
        logic.MemberCount() > MAX_LOGIC)
    {
        return BoundGraphStatus::Malformed;
    }
    for (usize i = 0; i < scripts.MemberCount(); ++i)
    {
        std::string_view source;
        JsonValue value;
        std::string_view digest;
        if (scripts.MemberAt(i, source, value) == false || ReadDigest(value, digest) == false)
        {
            return BoundGraphStatus::Malformed;
        }
    }
    for (usize i = 0; i < logic.MemberCount(); ++i)
    {
        std::string_view name;
        JsonValue record;
        std::string_view path;
        std::string_view artifact;
        std::string_view digest;
        uint64 operations = 0;
        if (logic.MemberAt(i, name, record) == false || IsDigest(name) == false ||
            record.Fields({"path", "artifact", "plan", "registry", "operations"}) == false ||
            ReadNonempty(record.Get("path"), path) == false || LOGIC_PATTERN.IsPath(path, name) == false ||
            ReadDigest(record.Get("artifact"), artifact) == false ||
            sections.Artifacts.Get(artifact).Valid() == false || ReadDigest(record.Get("plan"), digest) == false ||
            (record.Get("registry").Null() == false && ReadDigest(record.Get("registry"), digest) == false) ||
            record.Get("operations").Integer(operations) == false || operations == 0 ||
            GetString(FindPayload(sections.Payloads, path).Get("sha256")) != name)
        {
            return BoundGraphStatus::Malformed;
        }
    }
    return BoundGraphStatus::Ok;
}

/// Whether any target's choice names a value in one of its columns: graph, artifact or logic.
struct ChoiceColumn
{
    std::string_view Name;

    [[nodiscard]] bool HasValue(JsonValue targets, std::string_view value) const noexcept
    {
        for (usize t = 0; t < targets.Count(); ++t)
        {
            const JsonValue choices = targets.At(t).Get("choices");
            for (usize c = 0; c < choices.Count(); ++c)
            {
                if (GetString(choices.At(c).Get(Name)) == value)
                {
                    return true;
                }
            }
        }
        return false;
    }

    /// Whether every member of a table section is used.
    [[nodiscard]] bool HasEveryMember(JsonValue targets, JsonValue section) const noexcept
    {
        for (usize i = 0; i < section.MemberCount(); ++i)
        {
            std::string_view key;
            JsonValue value;
            if (section.MemberAt(i, key, value) == false || HasValue(targets, key) == false)
            {
                return false;
            }
        }
        return true;
    }
};

[[nodiscard]] BoundGraphStatus ValidateChoices(JsonValue row, const TableSections& sections) noexcept
{
    const JsonValue graphs = sections.Graphs;
    const JsonValue artifacts = sections.Artifacts;
    const JsonValue choices = row.Get("choices");
    if (choices.Array() == false || choices.Count() == 0 || choices.Count() > MAX_CHOICES)
    {
        return BoundGraphStatus::Malformed;
    }
    for (usize c = 0; c < choices.Count(); ++c)
    {
        const JsonValue choice = choices.At(c);
        std::string_view graph;
        std::string_view configuration;
        const bool hasFields = sections.Logic.Valid() == true
                                   ? choice.Fields({"graph", "configuration", "artifact", "logic"})
                                   : choice.Fields({"graph", "configuration", "artifact"});
        if (hasFields == false || ReadNonempty(choice.Get("graph"), graph) == false ||
            graphs.Get(graph).Valid() == false || ReadNonempty(choice.Get("configuration"), configuration) == false)
        {
            return BoundGraphStatus::Malformed;
        }
        for (usize previous = 0; previous < c; ++previous)
        {
            const JsonValue other = choices.At(previous);
            if (GetString(other.Get("graph")) == graph && GetString(other.Get("configuration")) == configuration)
            {
                return BoundGraphStatus::Malformed;
            }
        }
        const JsonValue artifact = choice.Get("artifact");
        const JsonValue logic = choice.Get("logic");
        const bool hasLogic = sections.Logic.Valid() == true && logic.Null() == false;
        if (graph == BOUND_GRAPH_ENGINE_RASTER)
        {
            if (configuration != BOUND_GRAPH_ENGINE_RASTER_CONFIGURATION || artifact.Null() == false ||
                hasLogic == true)
            {
                return BoundGraphStatus::Malformed;
            }
            continue;
        }
        std::string_view artifactId;
        if (artifact.String(artifactId) == false || artifacts.Get(artifactId).Valid() == false ||
            (hasLogic == true && GetString(sections.Logic.Get(GetString(logic)).Get("artifact")) != artifactId))
        {
            return BoundGraphStatus::Malformed;
        }
    }
    const JsonValue defaultChoice = row.Get("default");
    if (defaultChoice.Fields({"graph", "configuration"}) == false)
    {
        return BoundGraphStatus::Malformed;
    }
    const std::string_view defaultGraph = GetString(defaultChoice.Get("graph"));
    const std::string_view defaultConfiguration = GetString(defaultChoice.Get("configuration"));
    for (usize c = 0; c < choices.Count(); ++c)
    {
        if (defaultGraph.empty() == false && GetString(choices.At(c).Get("graph")) == defaultGraph &&
            GetString(choices.At(c).Get("configuration")) == defaultConfiguration)
        {
            return BoundGraphStatus::Ok;
        }
    }
    return BoundGraphStatus::Malformed;
}

[[nodiscard]] BoundGraphStatus ValidateTargets(JsonValue targets, const TableSections& sections) noexcept
{
    if (targets.Array() == false || targets.Count() == 0 || targets.Count() > MAX_TARGETS)
    {
        return BoundGraphStatus::Malformed;
    }
    TargetKey previous;
    for (usize t = 0; t < targets.Count(); ++t)
    {
        const JsonValue row = targets.At(t);
        std::string_view kind;
        std::string_view path;
        std::string_view source;
        if (row.Fields({"kind", "path", "source", "default", "choices"}) == false ||
            row.Get("kind").String(kind) == false || ReadNonempty(row.Get("path"), path) == false ||
            row.Get("source").String(source) == false || IsPortablePath(path) == false)
        {
            return BoundGraphStatus::Malformed;
        }
        const bool isWorld = kind == WORLD_KIND && path.ends_with(WORLD_SUFFIX) == true;
        const bool isScene = kind == SCENE_KIND && path.ends_with(SCENE_SUFFIX) == true;
        const bool isKnownSource = source == "legacy" || source == "shared" || source == "target";
        if ((isWorld == false && isScene == false) || isKnownSource == false ||
            (t != 0 && TargetKey{ .Kind = kind, .Path = path }.IsAfter(previous) == false))
        {
            return BoundGraphStatus::Malformed;
        }
        previous = { .Kind = kind, .Path = path };
        const BoundGraphStatus choices = ValidateChoices(row, sections);
        if (choices != BoundGraphStatus::Ok)
        {
            return choices;
        }
    }
    return BoundGraphStatus::Ok;
}

[[nodiscard]] bool ReadTableFile(const filesystem::Directory& directory,
                                 std::string_view path,
                                 usize limit,
                                 Array<uint8>& outBytes) noexcept
{
    filesystem::File file;
    Array<uint8> bytes;
    if (directory.OpenRead(path, file).Succeeded() == false || file.Size() == 0 || file.Size() > limit ||
        bytes.TryResize(static_cast<usize>(file.Size())) == false)
    {
        return false;
    }
    const filesystem::ReadResult read = file.ReadAt(0, {bytes.GetData(), bytes.GetSize()});
    if (read.Outcome.Succeeded() == false || read.BytesRead != bytes.GetSize())
    {
        return false;
    }
    outBytes = Move(bytes);
    return true;
}

[[nodiscard]] char HexDigit(uint8 nibble) noexcept
{
    return nibble < DECIMAL_DIGITS ? static_cast<char>('0' + nibble) : static_cast<char>('a' + nibble - DECIMAL_DIGITS);
}

/// One payload as the table lists it.
struct PayloadReference
{
    std::string_view Path;
    std::string_view Digest;
    uint64 Bytes = 0;
};

/// Read a payload and check its inventory size and content identity. Failure preserves outBytes.
[[nodiscard]] BoundGraphStatus ReadPayload(const filesystem::Directory& directory,
                                           const PayloadReference& payload,
                                           usize limit,
                                           Array<uint8>& outBytes) noexcept
{
    if (payload.Bytes > limit)
    {
        return BoundGraphStatus::CapacityExceeded;
    }
    Array<uint8> bytes;
    if (ReadTableFile(directory, payload.Path, limit, bytes) == false)
    {
        return BoundGraphStatus::Unreadable;
    }
    if (bytes.GetSize() != payload.Bytes)
    {
        return BoundGraphStatus::Damaged;
    }
    const content::Digest digest = content::Hash({bytes.GetData(), bytes.GetSize()});
    StaticArray<char, BOUND_GRAPH_DIGEST_CHARACTERS> hex{};
    for (usize i = 0; i < sizeof(digest.Data); ++i)
    {
        hex[HEX_DIGITS_PER_BYTE * i] = HexDigit(static_cast<uint8>(digest.Data[i] >> NIBBLE_BITS));
        hex[HEX_DIGITS_PER_BYTE * i + 1] = HexDigit(static_cast<uint8>(digest.Data[i] & NIBBLE_MASK));
    }
    if (std::string_view(hex.GetData(), hex.GetSize()) != payload.Digest)
    {
        return BoundGraphStatus::Damaged;
    }
    outBytes = Move(bytes);
    return BoundGraphStatus::Ok;
}
} // namespace

std::string_view DescribeBoundGraphStatus(BoundGraphStatus status) noexcept
{
    switch (status)
    {
        case BoundGraphStatus::Ok:
            return "Ok";
        case BoundGraphStatus::Unreadable:
            return "Unreadable";
        case BoundGraphStatus::Malformed:
            return "Malformed";
        case BoundGraphStatus::UnsupportedVersion:
            return "UnsupportedVersion";
        case BoundGraphStatus::CapacityExceeded:
            return "CapacityExceeded";
        case BoundGraphStatus::Stale:
            return "Stale";
        case BoundGraphStatus::OutOfScope:
            return "OutOfScope";
        case BoundGraphStatus::Denied:
            return "Denied";
        case BoundGraphStatus::Damaged:
            return "Damaged";
    }
    return "Unknown";
}

BoundGraphStatus PlayerGraphBindings::Load(std::string_view directory) noexcept
{
    filesystem::Directory root;
    Array<uint8> bytes;
    if (directory.empty() == true || root.Open(directory).Succeeded() == false ||
        ReadTableFile(root, BOUND_GRAPH_TABLE, MAX_BOUND_GRAPH_TABLE_BYTES, bytes) == false)
    {
        return BoundGraphStatus::Unreadable;
    }
    PlayerGraphBindings candidate;
    const BoundGraphStatus status = candidate.Decode({reinterpret_cast<const char*>(bytes.GetData()), bytes.GetSize()});
    if (status != BoundGraphStatus::Ok)
    {
        return status;
    }
    mDocument = Move(candidate.mDocument);
    mDirectory = Move(root);
    mIsLoaded = true;
    mHasDirectory = true;
    return BoundGraphStatus::Ok;
}

BoundGraphStatus PlayerGraphBindings::Decode(std::string_view bytes) noexcept
{
    parsing::JsonDocument document;
    parsing::ParseError error;
    parsing::JsonLimits limits;
    limits.MaxInputBytes = MAX_BOUND_GRAPH_TABLE_BYTES;
    limits.MaxWorkspaceBytes = 2 * MAX_BOUND_GRAPH_TABLE_BYTES;
    limits.MaxDepth = MAX_TABLE_DEPTH;
    limits.MaxObjectMembers = parsing::MAX_JSON_OBJECT_MEMBERS;
    limits.MaxValues = MAX_TABLE_VALUES;
    limits.MaxStringBytes = MAX_BOUND_GRAPH_PATH_BYTES;
    const parsing::ParseStatus parsed = document.Read(bytes, error, limits);
    if (parsed == parsing::ParseStatus::LimitExceeded)
    {
        return BoundGraphStatus::CapacityExceeded;
    }
    if (parsed != parsing::ParseStatus::Ok)
    {
        return parsed == parsing::ParseStatus::OutOfMemory ? BoundGraphStatus::CapacityExceeded
                                                           : BoundGraphStatus::Malformed;
    }
    PlayerGraphBindings candidate;
    candidate.mDocument = Move(document);
    candidate.mIsLoaded = true;
    const BoundGraphStatus status = candidate.validate();
    if (status != BoundGraphStatus::Ok)
    {
        return status;
    }
    mDocument = Move(candidate.mDocument);
    mDirectory = filesystem::Directory{};
    mIsLoaded = true;
    mHasDirectory = false;
    return BoundGraphStatus::Ok;
}

bool PlayerGraphBindings::IsLoaded() const noexcept
{
    return mIsLoaded;
}

BoundGraphStatus PlayerGraphBindings::validate() const noexcept
{
    const JsonValue root = mDocument.Root();
    uint64 version = 0;
    if (root.Object() == false || GetString(root.Get("format")) != BOUND_GRAPH_FORMAT ||
        root.Get("version").Integer(version) == false ||
        (version != BOUND_GRAPH_VERSION && version != BOUND_GRAPH_LOGIC_VERSION))
    {
        return BoundGraphStatus::UnsupportedVersion;
    }
    const bool hasLogic = version == BOUND_GRAPH_LOGIC_VERSION;
    const bool hasFields =
        hasLogic == true
            ? root.Fields({"format",
                           "version",
                           "scope",
                           "binding",
                           "profile",
                           "targets",
                           "graphs",
                           "artifacts",
                           "payloads",
                           "flavor",
                           "logic",
                           "scripts"})
            : root.Fields(
                  {"format", "version", "scope", "binding", "profile", "targets", "graphs", "artifacts", "payloads"});
    if (hasFields == false)
    {
        return BoundGraphStatus::Malformed;
    }
    const std::string_view scope = GetString(root.Get("scope"));
    const JsonValue binding = root.Get("binding");
    const std::string_view source = GetString(binding.Get("source"));
    std::string_view revision;
    const bool isLegacy = source == "legacy" && binding.Get("sha256").Null() == true;
    const bool isFile = source == "file" && ReadDigest(binding.Get("sha256"), revision) == true;
    const JsonValue graphs = root.Get("graphs");
    const JsonValue artifacts = root.Get("artifacts");
    const JsonValue targets = root.Get("targets");
    const JsonValue payloads = root.Get("payloads");
    if ((scope != "project" && scope != "targets" && scope != "choice") ||
        binding.Fields({"source", "sha256"}) == false || (isLegacy == false && isFile == false) ||
        graphs.Object() == false || artifacts.Object() == false || artifacts.MemberCount() > MAX_ARTIFACTS)
    {
        return BoundGraphStatus::Malformed;
    }
    const TableSections sections =
    {
        .Graphs = graphs,
        .Artifacts = artifacts,
        .Payloads = payloads,
        .Profile = root.Get("profile"),
        .Logic = hasLogic == true ? root.Get("logic") : JsonValue{},
    };
    BoundGraphStatus status = ValidateGraphs(graphs);
    if (status == BoundGraphStatus::Ok)
    {
        status = ValidatePayloads(payloads, hasLogic);
    }
    if (status == BoundGraphStatus::Ok)
    {
        status = ValidateArtifacts(sections);
    }
    if (status == BoundGraphStatus::Ok && hasLogic == true)
    {
        status = ValidateLogic(root, sections);
    }
    if (status == BoundGraphStatus::Ok)
    {
        status = ValidateTargets(targets, sections);
    }
    if (status != BoundGraphStatus::Ok)
    {
        return status;
    }
    if (ChoiceColumn{ .Name = "graph" }.HasEveryMember(targets, graphs) == false ||
        ChoiceColumn{ .Name = "artifact" }.HasEveryMember(targets, artifacts) == false ||
        (hasLogic == true && ChoiceColumn{ .Name = "logic" }.HasEveryMember(targets, sections.Logic) == false))
    {
        return BoundGraphStatus::Malformed;
    }
    if (scope == "choice" && (targets.Count() != 1 || targets.At(0).Get("choices").Count() != 1))
    {
        return BoundGraphStatus::Malformed;
    }
    return BoundGraphStatus::Ok;
}

std::string_view PlayerGraphBindings::GetBindingRevision() const noexcept
{
    if (mIsLoaded == false)
    {
        return {};
    }
    const JsonValue binding = mDocument.Root().Get("binding");
    return binding.Get("sha256").Null() == true ? BOUND_GRAPH_LEGACY_REVISION : GetString(binding.Get("sha256"));
}

bool PlayerGraphBindings::IsShipping() const noexcept
{
    return mIsLoaded == true && GetString(mDocument.Root().Get("flavor")) == SHIPPING_FLAVOR;
}

std::string_view PlayerGraphBindings::GetProfile() const noexcept
{
    return mIsLoaded == true ? GetString(mDocument.Root().Get("profile")) : std::string_view{};
}

JsonValue PlayerGraphBindings::findWorld(std::string_view worldPath) const noexcept
{
    if (mIsLoaded == false)
    {
        return {};
    }
    const JsonValue targets = mDocument.Root().Get("targets");
    for (usize t = 0; t < targets.Count(); ++t)
    {
        const JsonValue row = targets.At(t);
        if (GetString(row.Get("kind")) == WORLD_KIND && GetString(row.Get("path")) == worldPath)
        {
            return row;
        }
    }
    return {};
}

bool PlayerGraphBindings::makeChoice(JsonValue choice, BoundGraphChoice& outChoice) const noexcept
{
    BoundGraphChoice result;
    result.Graph = GetString(choice.Get("graph"));
    result.Configuration = GetString(choice.Get("configuration"));
    if (choice.Get("artifact").Null() == false)
    {
        result.Artifact = GetString(choice.Get("artifact"));
        const JsonValue record = mDocument.Root().Get("artifacts").Get(result.Artifact);
        result.Runtime = GetString(record.Get("runtime"));
        result.InterfaceIdentity = GetString(record.Get("interface_identity"));
        const JsonValue payload = FindPayload(mDocument.Root().Get("payloads"), result.Runtime);
        if (payload.Get("bytes").Integer(result.RuntimeBytes) == false)
        {
            return false;
        }
    }
    const JsonValue logic = choice.Get("logic");
    if (logic.Valid() == true && logic.Null() == false)
    {
        result.Logic = GetString(logic);
        result.LogicPath = GetString(mDocument.Root().Get("logic").Get(result.Logic).Get("path"));
        const JsonValue payload = FindPayload(mDocument.Root().Get("payloads"), result.LogicPath);
        if (payload.Get("bytes").Integer(result.LogicBytes) == false)
        {
            return false;
        }
    }
    outChoice = result;
    return true;
}

BoundGraphStatus PlayerGraphBindings::SelectWorld(std::string_view worldPath,
                                                  const BoundGraphName& requested,
                                                  BoundGraphChoice& outChoice) const noexcept
{
    const std::string_view graph = requested.Graph;
    const std::string_view configuration = requested.Configuration;
    const JsonValue row = findWorld(worldPath);
    if (row.Valid() == false)
    {
        return BoundGraphStatus::OutOfScope;
    }
    const JsonValue defaultChoice = row.Get("default");
    const std::string_view defaultGraph = GetString(defaultChoice.Get("graph"));
    const std::string_view requestedGraph = graph.empty() == true ? defaultGraph : graph;
    std::string_view requestedConfiguration = configuration;
    if (requestedConfiguration.empty() == true)
    {
        requestedConfiguration =
            requestedGraph == defaultGraph
                ? GetString(defaultChoice.Get("configuration"))
                : GetString(mDocument.Root().Get("graphs").Get(requestedGraph).Get("default_configuration"));
    }
    const JsonValue choices = row.Get("choices");
    for (usize c = 0; c < choices.Count(); ++c)
    {
        const JsonValue choice = choices.At(c);
        if (requestedConfiguration.empty() == false && GetString(choice.Get("graph")) == requestedGraph &&
            GetString(choice.Get("configuration")) == requestedConfiguration)
        {
            return makeChoice(choice, outChoice) == true ? BoundGraphStatus::Ok : BoundGraphStatus::Malformed;
        }
    }
    return BoundGraphStatus::Denied;
}

BoundGraphStatus PlayerGraphBindings::ListWorldChoices(std::string_view worldPath,
                                                       Array<BoundGraphChoice>& outChoices) const noexcept
{
    const JsonValue row = findWorld(worldPath);
    if (row.Valid() == false)
    {
        return BoundGraphStatus::OutOfScope;
    }
    const JsonValue choices = row.Get("choices");
    Array<BoundGraphChoice> result;
    if (result.TryEnsureCapacity(choices.Count()) == false)
    {
        return BoundGraphStatus::CapacityExceeded;
    }
    for (usize c = 0; c < choices.Count(); ++c)
    {
        BoundGraphChoice choice;
        if (makeChoice(choices.At(c), choice) == false || result.TryAdd(choice) == false)
        {
            return BoundGraphStatus::Malformed;
        }
    }
    outChoices = Move(result);
    return BoundGraphStatus::Ok;
}

bool PlayerGraphBindings::HasProfile(const BoundGraphChoice& choice, std::string_view profile) const noexcept
{
    if (choice.IsEngineRaster() == true)
    {
        return true;
    }
    const JsonValue profiles = mDocument.Root().Get("artifacts").Get(choice.Artifact).Get("profiles");
    for (usize p = 0; p < profiles.Count(); ++p)
    {
        if (GetString(profiles.At(p)) == profile)
        {
            return true;
        }
    }
    return false;
}

BoundGraphStatus PlayerGraphBindings::ReadRuntime(const BoundGraphChoice& choice, Array<uint8>& outBytes) const noexcept
{
    if (mHasDirectory == false || choice.IsEngineRaster() == true)
    {
        return BoundGraphStatus::Unreadable;
    }
    return ReadPayload(mDirectory,
                       { .Path = choice.Runtime, .Digest = choice.Artifact, .Bytes = choice.RuntimeBytes },
                       content::render_graph_format::MAX_PACKAGE_BYTES,
                       outBytes);
}

BoundGraphStatus PlayerGraphBindings::ReadLogic(const BoundGraphChoice& choice, Array<uint8>& outBytes) const noexcept
{
    if (mHasDirectory == false || choice.HasLogic() == false)
    {
        return BoundGraphStatus::Unreadable;
    }
    return ReadPayload(mDirectory,
                       { .Path = choice.LogicPath, .Digest = choice.Logic, .Bytes = choice.LogicBytes },
                       MAX_RENDER_LOGIC_BYTES,
                       outBytes);
}
} // namespace ludus::first_person
