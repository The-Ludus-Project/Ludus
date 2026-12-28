#pragma once

#include <ludus/content/content.h>
#include <ludus/content/sequence_content/sequence_content.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/runtime/sequence_capture/plan.hpp>

#include <catch2/catch_test_macros.hpp>

#include <string_view>

namespace ludus::runtime::sequence_capture::test
{
/// Camera-only fixture of tools/sequence-capture.
inline constexpr std::string_view CAMERA_FIXTURE = "corridor.luseq.json";
/// Fixture with camera-position, translation, rotation and visibility tracks in flicks.
inline constexpr std::string_view OBJECT_FIXTURE = "corridor_objects.luseq.json";
/// Its landmark translation, near-object rotation and far-object visibility tracks.
inline constexpr foundation::uint64 SLIDE_TRACK_ID = 11;
inline constexpr foundation::uint64 TURN_TRACK_ID = 12;
inline constexpr foundation::uint64 HIDE_TRACK_ID = 13;

/// A corridor sequence that tools/sequence-capture renders, read through SequenceContent and resolved
/// against a catalog naming its own World identity. Each bound object becomes one writable target, in
/// binding order.
struct CorridorFixture final
{
    content::sequence_content::SequenceDocument Document;
    content::sequence_content::SequenceDefinitionView Definition;
    gameplay::sequencer::SequenceSceneCatalog Catalog{};
    foundation::Array<gameplay::sequencer::SequenceSceneTarget> Targets;

    explicit CorridorFixture(std::string_view name = CAMERA_FIXTURE)
    {
        content::Bytes bytes;
        REQUIRE(content::ReadFile(LUDUS_SEQUENCE_CAPTURE_FIXTURES,
                                  name,
                                  content::sequence_content::MAX_SOURCE_BYTES,
                                  bytes) == content::Status::Ok);
        content::sequence_content::SequenceContentError error;
        REQUIRE(content::sequence_content::TryReadSequenceSource(bytes.String(), Document, error) ==
                content::sequence_content::SequenceContentStatus::Success);
        Rebuild();
        for (const gameplay::sequencer::SequenceBinding& binding : Definition.GetDefinition().Bindings)
        {
            if (binding.Kind == gameplay::sequencer::SequenceBindingKind::WorldObject)
            {
                REQUIRE(Targets.TryAdd(
                {
                    .Object = binding.Object,
                    .SubobjectKey = binding.SubobjectKey,
                    .CanWriteLocalTransform = true,
                    .CanWriteVisibility = true,
                }) == true);
            }
        }
        Catalog.Targets = {Targets.GetData(), Targets.GetSize()};
        Catalog.WorldDocument = Document.World.Document;
        Catalog.ContentDigest = Document.World.ContentDigest;
        Catalog.HasContentDigest = Document.World.HasContentDigest;
        Catalog.SceneRevision = 1;
    }

    /// Refresh the definition after an edit of Document.
    void Rebuild()
    {
        REQUIRE(content::sequence_content::TryMakeSequenceDefinition(Document, Definition) ==
                content::sequence_content::SequenceContentStatus::Success);
    }

    SequenceCaptureStatus Prepare(SequenceCaptureSettings settings,
                                  SequenceCapturePlan& outPlan,
                                  SequenceCaptureDiagnostic* outDiagnosticOrNull = nullptr) const
    {
        settings.Limits = content::sequence_content::GetSequenceContentLimits();
        SequenceCaptureDiagnostic diagnostic;
        const SequenceCaptureStatus status =
            TryPrepareSequenceCapture(Definition.GetDefinition(), Catalog, settings, outPlan, diagnostic);
        if (outDiagnosticOrNull != nullptr)
        {
            *outDiagnosticOrNull = diagnostic;
        }
        return status;
    }
};
} // namespace ludus::runtime::sequence_capture::test
