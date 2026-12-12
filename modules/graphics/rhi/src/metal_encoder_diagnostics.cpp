#include "internal/metal_encoder_diagnostics.h"

#include <ludus/foundation/strings/utf8.hpp>

namespace ludus::graphics::rhi::internal
{
namespace
{
using namespace foundation;
std::string_view DescribeMetalEncoderState(MetalEncoderState state) noexcept
{
    switch (state)
    {
        case MetalEncoderState::Completed:
            return "Completed";
        case MetalEncoderState::Affected:
            return "Affected";
        case MetalEncoderState::Pending:
            return "Pending";
        case MetalEncoderState::Faulted:
            return "Faulted";
        case MetalEncoderState::Unknown:
            return "Unknown";
    }
    return "Unknown";
}
} // namespace

foundation::usize CountMetalEncoderRecords(foundation::usize available) noexcept
{
    return available < MAX_METAL_ENCODER_RECORDS ? available : MAX_METAL_ENCODER_RECORDS;
}

MetalEncoderRecord
FormatMetalEncoderRecord(MetalEncoderState state, std::string_view label, bool isNativeLabelTruncated) noexcept
{
    MetalEncoderRecord record;
    Utf8View validated;
    usize errorOffset = 0;
    bool isLabelTruncated = false;
    StaticString<GPU_SCOPE_NAME_BYTES - 1> boundedLabel;
    if (ValidateUtf8(label, validated, errorOffset) == StringStatus::Ok)
    {
        boundedLabel.AssignTruncatedUtf8(validated, isLabelTruncated);
        static_cast<void>(MakeGpuDebugName({boundedLabel.GetData(), boundedLabel.GetSize()}, record.Label));
    }
    static_cast<void>(record.Message.TryAssign("Metal encoder '"));
    static_cast<void>(record.Message.TryAppend(record.Label.Text[0] == '\0' ? std::string_view{"<unlabeled>"}
                                                                            : boundedLabel.GetView()));
    static_cast<void>(record.Message.TryAppend("' state "));
    static_cast<void>(record.Message.TryAppend(DescribeMetalEncoderState(state)));
    if (isLabelTruncated == true || isNativeLabelTruncated == true)
    {
        static_cast<void>(record.Message.TryAppend(" (label truncated)"));
    }
    return record;
}
} // namespace ludus::graphics::rhi::internal
