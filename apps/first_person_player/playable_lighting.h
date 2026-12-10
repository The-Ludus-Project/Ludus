#pragma once

#include <ludus/foundation/containers/array.hpp>
#include <ludus/graphics/renderer/scene_shader.hpp>

namespace ludus::first_person
{
struct PlayableSnapshot;

/// Optional cooked lighting. Texture views reference Bytes, whose allocation survives moves.
struct PlayableLighting final
{
    foundation::Array<foundation::uint8> Bytes;
    foundation::Array<graphics::renderer::SceneSurfaceChart> Charts;
    foundation::Array<foundation::uint64> SelectedLightIds;
    foundation::Array<foundation::uint64> ProbeReceiverIds;
    graphics::renderer::SceneGiProbeVolume ProbeVolume;
};

/// Admit an optional section against the exact manifest and already verified scene. A rejected section leaves
/// the snapshot's lighting empty. The snapshot owns accepted texels independently of the input buffer.
void DecodePlayableLighting(foundation::BorrowedView<const foundation::uint8> bytes,
                            foundation::BorrowedView<const foundation::uint8> manifest,
                            PlayableSnapshot& inoutSnapshot) noexcept;
} // namespace ludus::first_person
