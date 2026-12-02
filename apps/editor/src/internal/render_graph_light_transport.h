#pragma once

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>

#include <QJsonObject>
#include <QString>
#include <QStringList>

namespace ludus::editor
{
/// A graph file's `light_transport` declaration: the configuration each World viewport
/// render mode builds. Both names are empty when the graph declares no render modes.
/// See docs/development/render-graph-authoring.md, "Switch between RGB and wave rendering".
struct RenderGraphLightTransport final
{
    /// Configuration the World viewport builds for **RGB**.
    QString Rgb;
    /// Configuration the World viewport builds for **Wave**.
    QString Wave;
    /// True when both names are set.
    [[nodiscard]] LUDUS_INLINE bool IsComplete() const noexcept
    {
        return Rgb.isEmpty() == false && Wave.isEmpty() == false;
    }
    /// True when neither name is set, which clears the declaration.
    [[nodiscard]] LUDUS_INLINE bool IsEmpty() const noexcept
    {
        return Rgb.isEmpty() == true && Wave.isEmpty() == true;
    }
    [[nodiscard]] LUDUS_INLINE bool operator==(const RenderGraphLightTransport& other) const noexcept
    {
        return Rgb == other.Rgb && Wave == other.Wave;
    }
};

/// One of the World viewport's render modes.
enum class RenderGraphLightTransportMode : foundation::uint8
{
    Rgb,
    Wave,
};

/// The declaration after assigning configuration to mode, as the Editor's controls apply it.
/// An empty configuration clears both modes, because a declaration needs both. Assigning the
/// configuration the other mode uses swaps the two, which keeps them different and loses no
/// choice; the other mode then takes this mode's previous configuration, which may be empty.
[[nodiscard]] RenderGraphLightTransport AssignRenderGraphLightTransport(const RenderGraphLightTransport& current,
                                                                        RenderGraphLightTransportMode mode,
                                                                        const QString& configuration);

/// Read graph's authored `light_transport` names as they are, without validating them.
/// A missing or malformed declaration reads as empty names. No side effects.
[[nodiscard]] RenderGraphLightTransport ReadRenderGraphLightTransport(const QJsonObject& graph);

/// Configuration identities of graph in file order. Records without a string id are skipped.
[[nodiscard]] QStringList ListRenderGraphConfigurations(const QJsonObject& graph);

/// True when the declaration offers the World viewport's Render mode menu: two different
/// names that are both configurations in configurations.
[[nodiscard]] bool IsRenderGraphLightTransportUsable(const RenderGraphLightTransport& transport,
                                                     const QStringList& configurations);
} // namespace ludus::editor
