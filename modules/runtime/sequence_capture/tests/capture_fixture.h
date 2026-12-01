#pragma once

#include <ludus/content/content.h>
#include <ludus/content/sequence_content/sequence_content.h>
#include <ludus/runtime/sequence_capture/plan.hpp>

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <string_view>

namespace ludus::runtime::sequence_capture::test
{
/// Track that WithObjectTrack adds to the corridor fixture.
inline constexpr foundation::uint64 OBJECT_TRACK_ID = 11;

/// Whether the fixture gains an enabled object translation track.
struct WithObjectTrack final
{
    bool IsEnabled = false;
};

/// The camera-only corridor sequence that tools/sequence-capture renders, read through
/// SequenceContent and resolved against a catalog naming its own World identity.
struct CorridorFixture final
{
    content::sequence_content::SequenceDocument Document;
    content::sequence_content::SequenceDefinitionView Definition;
    gameplay::sequencer::SequenceSceneCatalog Catalog{};

    explicit CorridorFixture(WithObjectTrack objectTrack = {})
    {
        content::Bytes bytes;
        REQUIRE(content::ReadFile(LUDUS_SEQUENCE_CAPTURE_FIXTURES,
                                  "corridor.luseq.json",
                                  content::sequence_content::MAX_SOURCE_BYTES,
                                  bytes) == content::Status::Ok);
        std::string text(bytes.String());
        if (objectTrack.IsEnabled == true)
        {
            insert(text,
                   "\"bindings\": [",
                   R"({ "id": 3, "label": "Crate", "kind": "world-object",
                        "object": "5d1f0e7a-93c2-4b8e-a4f6-1e2d3c4b5a69", "subobject": 0 },)");
            insert(text,
                   "\"tracks\": [",
                   R"({ "id": 11, "label": "Slide", "binding": 3, "channel": "translation", "enabled": true,
                        "keys": [ { "tick": 0, "interpolation": "linear", "value": [0, 0, 0] } ] },)");
        }
        content::sequence_content::SequenceContentError error;
        REQUIRE(content::sequence_content::TryReadSequenceSource(text, Document, error) ==
                content::sequence_content::SequenceContentStatus::Success);
        REQUIRE(content::sequence_content::TryMakeSequenceDefinition(Document, Definition) ==
                content::sequence_content::SequenceContentStatus::Success);
        Catalog.WorldDocument = Document.World.Document;
        Catalog.ContentDigest = Document.World.ContentDigest;
        Catalog.HasContentDigest = Document.World.HasContentDigest;
        Catalog.SceneRevision = 1;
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

private:
    static void insert(std::string& inoutText, std::string_view after, std::string_view value)
    {
        const std::string::size_type position = inoutText.find(after);
        REQUIRE(position != std::string::npos);
        inoutText.insert(position + after.size(), value);
    }
};
} // namespace ludus::runtime::sequence_capture::test
