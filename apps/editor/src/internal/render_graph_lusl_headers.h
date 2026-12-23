#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QMap>
#include <QString>

namespace ludus::editor
{
/// Generate `graph_resources.luslh` for LUSL program source `module` of the shader build manifest object `manifest`, at
/// package path `manifestFile`: the resource struct of each of its functions with a `<Function>Resources` parameter,
/// and the Buffer views and records these name. `files` holds the package draft and the SDK headers below
/// `sdkDirectory`.
///
/// Port names, directions and record types come from the manifest's sibling graph and the graphs it imports, so
/// neither a compiled plan nor shader reflection is needed. False, with a clause in outError that names the reason and
/// the repair, when a port's record cannot be known from the draft alone: its struct is declared in Slang, or its
/// Buffer enters from another graph while the package uses record types. outHeader is then empty.
[[nodiscard]] bool MakeRenderGraphResourcesHeader(const QMap<QString, QByteArray>& files,
                                                  const QString& sdkDirectory,
                                                  const QString& manifestFile,
                                                  const QJsonObject& manifest,
                                                  const QString& module,
                                                  QByteArray& outHeader,
                                                  QString& outError);

/// Generate `graph_payload.luslh`, the ScenePayload struct and trace helpers of the ray technique of `manifest`, from
/// the authored payload source in `files`. False, with a clause in outError that names the repair, when the manifest
/// names no payload or its source is not one flat struct. outHeader is then empty.
[[nodiscard]] bool MakeRenderGraphPayloadHeader(const QMap<QString, QByteArray>& files,
                                                const QJsonObject& manifest,
                                                QByteArray& outHeader,
                                                QString& outError);
} // namespace ludus::editor
