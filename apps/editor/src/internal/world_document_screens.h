#pragma once

// Authored Analytic Surfaces as the screens whose boundaries World Data can enumerate (#4217).
// docs/development/render-graph-ray-passes.md, "Enumerate the boundaries of a screen".

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>

#include <ludus/graphics/renderer/world_boundaries.hpp>

#include <QHash>
#include <QJsonObject>
#include <QString>

#include <string_view>

namespace ludus::editor
{
class WorldDocumentData;
class WorldDataGraphHost;

/// Reads the World that WorldDocumentData presents, with the rules that build the viewport's analytic surfaces.
/// GUI thread only.
class WorldDocumentScreens final : public graphics::renderer::WorldScreenSource
{
public:
    /// @param world Borrowed for the lifetime of the adapter.
    explicit WorldDocumentScreens(const WorldDocumentData& world) noexcept;
    [[nodiscard]] runtime::world_data::WorldDataStatus
    ReadScreen(std::string_view entity, graphics::renderer::WorldScreen& outScreen) noexcept override;
    /// Provider that lists the boundaries of these screens.
    [[nodiscard]] LUDUS_INLINE graphics::renderer::WorldBoundaryProvider& GetProvider() noexcept
    {
        return mProvider;
    }
    /// Register separate operations for lines and finite contours. Both providers outlive their use by the host.
    void RegisterProviders(WorldDataGraphHost& inoutHost);
    /// Drop every evaluation when another World opens.
    void Reset();

private:
    const WorldDocumentData& mWorld;
    /// Entities of mDraft by key.
    QHash<QString, QJsonObject> mEntities;
    QJsonObject mDraft;
    graphics::renderer::WorldBoundaryProvider mProvider;
    graphics::renderer::WorldBoundaryProvider mContours;
};
} // namespace ludus::editor
