#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/content/sequence_content/sequence_content.h>
#include <ludus/gameplay/camera/physical_camera.hpp>

#include <span>

namespace ludus::content::sequence_content::internal
{
/// Write one LUSEQ version 2 physical camera record. The vertical field of view is not part of it: the binding record's
/// lens holds it.
/// @param bindingId Identity of the SequenceCamera binding that owns the settings.
/// @param settings Valid settings.
/// @param record Exactly sequence_format::PHYSICAL_CAMERA_RECORD_BYTES.
void WritePhysicalCameraRecord(uint64 bindingId,
                               const gameplay::camera::PhysicalCameraSettings& settings,
                               std::span<uint8> record) noexcept;

/// Read one physical camera record. Values are not range checked; document validation does that.
/// @param record Exactly sequence_format::PHYSICAL_CAMERA_RECORD_BYTES.
/// @param outBindingId Replaced only when the record is well formed.
/// @param outSettings Replaced only when the record is well formed; its vertical field of view is zero.
/// @return False for an unknown tag or flag.
[[nodiscard]] bool TryReadPhysicalCameraRecord(std::span<const uint8> record,
                                               uint64& outBindingId,
                                               gameplay::camera::PhysicalCameraSettings& outSettings) noexcept;
} // namespace ludus::content::sequence_content::internal
