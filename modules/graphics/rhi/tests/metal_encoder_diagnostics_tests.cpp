#include "internal/metal_encoder_diagnostics.h"

#include <catch2/catch_test_macros.hpp>

#include <ludus/foundation/containers/static_array.hpp>

namespace ludus::graphics::rhi::internal
{
using namespace foundation;

TEST_CASE("Metal encoder fault records bound names and identify missing labels", "[rhi][gpu-fault]")
{
    const MetalEncoderRecord named = FormatMetalEncoderRecord(MetalEncoderState::Faulted, "World/Lighting", false);
    CHECK(named.Message.GetView() == "Metal encoder 'World/Lighting' state Faulted");
    CHECK(std::string_view{named.Label.Text.GetData()} == "World/Lighting");

    const MetalEncoderRecord affected = FormatMetalEncoderRecord(MetalEncoderState::Affected, {}, false);
    const MetalEncoderRecord completed = FormatMetalEncoderRecord(MetalEncoderState::Completed, {}, false);
    const MetalEncoderRecord pending = FormatMetalEncoderRecord(MetalEncoderState::Pending, {}, false);
    const MetalEncoderRecord unknown = FormatMetalEncoderRecord(MetalEncoderState::Unknown, {}, false);
    CHECK(affected.Message.GetView() == "Metal encoder '<unlabeled>' state Affected");
    CHECK(completed.Message.GetView().ends_with("Completed"));
    CHECK(pending.Message.GetView().ends_with("Pending"));
    CHECK(unknown.Message.GetView().ends_with("Unknown"));

    StaticArray<char, GPU_SCOPE_NAME_BYTES> label;
    for (char& character : label)
    {
        character = 'x';
    }
    // A UTF-8 scalar straddles the byte limit and must be dropped whole.
    label[GPU_SCOPE_NAME_BYTES - 2] = '\xC3';
    label[GPU_SCOPE_NAME_BYTES - 1] = '\xA9';
    const MetalEncoderRecord truncated =
        FormatMetalEncoderRecord(MetalEncoderState::Completed, {label.GetData(), label.GetSize()}, false);
    CHECK(std::string_view{truncated.Label.Text.GetData()}.size() == GPU_SCOPE_NAME_BYTES - 2);
    CHECK(truncated.Message.GetView().ends_with("Completed (label truncated)"));
    const MetalEncoderRecord nativeTruncation = FormatMetalEncoderRecord(MetalEncoderState::Unknown, "World", true);
    CHECK(nativeTruncation.Message.GetView().ends_with("Unknown (label truncated)"));
    CHECK(CountMetalEncoderRecords(0) == 0);
    CHECK(CountMetalEncoderRecords(1) == 1);
    CHECK(CountMetalEncoderRecords(MAX_METAL_ENCODER_RECORDS + 1) == MAX_METAL_ENCODER_RECORDS);
}
} // namespace ludus::graphics::rhi::internal
