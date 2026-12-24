#pragma once

// Audio closures of environment packs over the AudioContent definitions.

#include "pack_findings.h"

#include <ludus/content/environment_pack/environment_install.h>
#include <ludus/foundation/containers/array.hpp>

#include <string_view>

namespace ludus::content::environment_pack
{
/// Collect a cue's definition, sounds and audio sources from a store's content folder.
/// @param root Pack or project root that holds content/catalog.json.
/// @param pack Pack whose folder names the installed paths; empty for a project store.
/// @param catalog The store's catalog.
/// @param cue Sound or music binding; findings name "audio/<id>".
/// @param inoutResources Receives each resource once, with its installed path.
[[nodiscard]] bool ReadAudioClosure(std::string_view root,
                                    const PackIdentifier& pack,
                                    const content::Catalog& catalog,
                                    const PackAudio& cue,
                                    foundation::Array<EnvironmentAudioResource>& inoutResources,
                                    FindingCollector& inoutFindings) noexcept;
} // namespace ludus::content::environment_pack
