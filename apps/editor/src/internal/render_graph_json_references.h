#pragma once

#include <ludus/foundation/base/types.h>

#include "internal/code_reference_assistance.h"

#include <QList>
#include <QString>

namespace ludus::editor
{
class RenderGraphDocument;

/// What render-graph references need from the workspace that owns the package. GUI thread only.
class RenderGraphReferenceHost
{
public:
    virtual ~RenderGraphReferenceHost() = default;
    /// Open package file `file` as text at one-based `line`; 0 opens it at its first line.
    /// @return False, changing nothing, when the file cannot be opened.
    [[nodiscard]] virtual bool OpenReferencedFile(const QString& file, foundation::int32 line) = 0;

protected:
    RenderGraphReferenceHost() = default;
    RenderGraphReferenceHost(const RenderGraphReferenceHost&) = default;
    RenderGraphReferenceHost& operator=(const RenderGraphReferenceHost&) = default;
};

/// What a render-graph package reference names.
enum class RenderGraphReferenceKind : foundation::uint8
{
    Graph,         ///< A Subgraph node's `asset`: a package `.lurender.json`.
    Configuration, ///< A Subgraph's `configuration`, or a graph's `default`.
    Program,       ///< A shader slot's `program`, or a technique's `vertex` or `fragment`.
    Source,        ///< A manifest program's `source`: a package `.slang` or `.lusl`.
};

/// Whether `file` is a package file whose references RenderGraphJsonReferences checks: a
/// `.lurender.json` graph or a `.lushader.json` manifest.
[[nodiscard]] bool IsRenderGraphReferenceDocument(const QString& file);

/// The references of one render-graph package JSON file (code editor M7, CE14), checked against
/// the package's current drafts:
/// - in a graph, a Subgraph node's `asset` and `configuration`, the graph's `default`, and each
///   shader slot's `program`, which must have the slot's stage;
/// - in a manifest, each program's `source` and each technique's `vertex` and `fragment`.
/// A missing target is reported with its repair; suggestions list the package's graphs,
/// configurations, programs of the right stage, or shader sources. Opening goes to the graph
/// file, the configuration's line, the program's entry function, or the source. The document
/// and host must outlive this provider; GUI thread only.
class RenderGraphJsonReferences final : public CodeReferenceProvider
{
public:
    RenderGraphJsonReferences(const RenderGraphDocument& document,
                              const QString& file,
                              RenderGraphReferenceHost& inoutHost);

    [[nodiscard]] QList<CodeReference> FindReferences(const QString& text) const override;
    [[nodiscard]] QList<CodeReferenceCandidate> ListCandidates(const CodeReference& reference) const override;
    [[nodiscard]] QString DescribeReference(const CodeReference& reference) const override;
    [[nodiscard]] bool OpenReference(const CodeReference& reference, QString& outMessage) override;

    /// The kind of `reference`, which this provider found.
    [[nodiscard]] static RenderGraphReferenceKind GetKind(const CodeReference& reference);

private:
    const RenderGraphDocument& mDocument;
    QString mFile;
    RenderGraphReferenceHost& mHost;
};
} // namespace ludus::editor
