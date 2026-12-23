#pragma once

#include <QByteArray>
#include <QJsonArray>
#include <QMap>
#include <QString>
#include <QStringList>

namespace ludus::editor
{
/// Everything the LUSL language service reads for one source of a package draft, and how to serve it.
struct RenderGraphLuslContext final
{
    /// The programs that compile the source, as the `contexts` of `ludus render-graph shader-context`:
    /// `id`, `stage` and `programs`.
    QJsonArray Contexts;
    /// The program ID the context describes.
    QString Selected;
    /// Context-relative path to bytes: the program's package sources, the SDK headers and the generated headers.
    QMap<QString, QByteArray> Files;
    /// `luslc lsp` arguments after `--root`.
    QStringList Arguments;
};

/// Build the context of LUSL `source` in a package draft without the project tooling, for the browser Editor, which can
/// run neither Python nor Slang. `files` maps package-relative paths to bytes, `manifest` names the shader build
/// manifest among them and `context` one of its programs, or is empty for the first that compiles `source` and can be
/// described.
///
/// The generated headers match the ones the build generates from the same draft; graph_resources.luslh and
/// graph_payload.luslh are made only for a program that includes them. False, naming the repair in outError, when no
/// program compiles the source, the manifest cannot be read, or the program includes a header that this draft cannot
/// supply, such as a Buffer record declared in Slang (MakeRenderGraphResourcesHeader).
/// outContext then holds only the Contexts found and the Selected one that failed, so that another can be chosen.
[[nodiscard]] bool MakeRenderGraphLuslContext(const QMap<QString, QByteArray>& files,
                                              const QString& manifest,
                                              const QString& source,
                                              const QString& context,
                                              RenderGraphLuslContext& outContext,
                                              QString& outError);

/// The files of `context` that were generated from the draft rather than copied from the package or the SDK.
[[nodiscard]] QMap<QString, QByteArray> GetGeneratedHeaders(const RenderGraphLuslContext& context);
} // namespace ludus::editor
