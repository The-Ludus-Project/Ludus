#include "internal/pack_findings.h"

#include <ludus/foundation/containers/static_array.hpp>

namespace ludus::content::environment_pack
{
namespace
{
template <usize CAPACITY>
void AppendTruncated(foundation::StaticString<CAPACITY>& inoutText, std::string_view value) noexcept
{
    const usize room = CAPACITY - inoutText.GetSize();
    const foundation::StringStatus status = inoutText.TryAppend(value.substr(0, room));
    static_cast<void>(status);
}
} // namespace

UnsignedText FormatUnsigned(uint64 value) noexcept
{
    constexpr uint64 RADIX = 10;
    foundation::StaticArray<char, UnsignedText::GetCapacity()> digits{};
    usize first = digits.GetSize();
    do
    {
        --first;
        digits[first] = static_cast<char>('0' + value % RADIX);
        value /= RADIX;
    } while (value != 0);
    UnsignedText text{};
    AppendTruncated(text, std::string_view(digits.GetData() + first, digits.GetSize() - first));
    return text;
}

void AssignParts(content::MessageText& outText, TextParts parts) noexcept
{
    foundation::StaticString<content::MAX_MESSAGE_BYTES> text{};
    for (const TextPart& part : parts)
    {
        AppendTruncated(text, part.GetText());
    }
    const bool isSet = outText.Set(text.GetView());
    static_cast<void>(isSet);
}

void AssignParts(PackBindingPath& outText, TextParts parts) noexcept
{
    outText.Clear();
    for (const TextPart& part : parts)
    {
        AppendTruncated(outText, part.GetText());
    }
}

bool TryJoin(foundation::String& outText, TextParts parts) noexcept
{
    outText.Clear();
    for (const TextPart& part : parts)
    {
        if (outText.TryAppend(part.GetText()) != foundation::StringStatus::Ok)
        {
            return false;
        }
    }
    return true;
}

FindingCollector::FindingCollector(PackFindings& outFindings) noexcept : mFindings(outFindings)
{
    mFindings.Items.Clear();
    mFindings.OmittedCount = 0;
}

void FindingCollector::RejectBiome(std::string_view prefix, const procedural::BiomeDiagnostic& diagnostic) noexcept
{
    PackFindingCode code = PackFindingCode::InvalidValue;
    switch (diagnostic.Code)
    {
        case procedural::BiomeDiagnosticCode::MalformedSource:
            code = PackFindingCode::MalformedSource;
            break;
        case procedural::BiomeDiagnosticCode::UnsupportedSchema:
            code = PackFindingCode::UnsupportedSchema;
            break;
        case procedural::BiomeDiagnosticCode::DuplicateIdentifier:
            code = PackFindingCode::DuplicateIdentifier;
            break;
        case procedural::BiomeDiagnosticCode::MissingReference:
        case procedural::BiomeDiagnosticCode::MissingBinding:
        case procedural::BiomeDiagnosticCode::MissingAsset:
            code = PackFindingCode::MissingReference;
            break;
        case procedural::BiomeDiagnosticCode::IncompatibleAsset:
        case procedural::BiomeDiagnosticCode::IncompatibleUnits:
            code = PackFindingCode::IncompatibleAsset;
            break;
        default:
            break;
    }
    const std::string_view property = diagnostic.Property.GetView();
    const std::string_view separator = prefix.empty() == true || property.empty() == true ? "" : ".";
    Reject(code, {prefix, separator, property}, {diagnostic.Message}, {diagnostic.Repair.Description});
}

void FindingCollector::Append(const PackFindings& findings, std::string_view source) noexcept
{
    const PackIdentifier owner = mPack;
    for (const PackFinding& finding : findings.Items)
    {
        const bool hasPack = finding.Pack.IsEmpty() == false;
        mPack = hasPack == true ? finding.Pack : owner;
        add(finding.Code,
            finding.IsBlocking,
            {hasPack == true ? std::string_view() : source, hasPack == true ? "" : ": ", finding.Binding},
            {finding.Message},
            {finding.Repair});
    }
    mFindings.OmittedCount += findings.OmittedCount;
    mPack = owner;
}

PackStatus FindingCollector::GetStatus() const noexcept
{
    if (mHasFailedAllocation == true)
    {
        return PackStatus::AllocationFailed;
    }
    return mHasRejected == true ? PackStatus::Rejected : PackStatus::Success;
}

void FindingCollector::add(PackFindingCode code,
                           bool isBlocking,
                           // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the order of PackFinding's members.
                           TextParts binding,
                           TextParts message,
                           TextParts repair) noexcept
{
    mHasRejected = mHasRejected == true || isBlocking == true;
    if (mFindings.Items.GetSize() >= MAX_PACK_FINDINGS)
    {
        ++mFindings.OmittedCount;
        return;
    }
    PackFinding finding{};
    finding.Code = code;
    finding.IsBlocking = isBlocking;
    finding.Pack = mPack;
    AssignParts(finding.Binding, binding);
    AssignParts(finding.Message, message);
    AssignParts(finding.Repair, repair);
    if (mFindings.Items.TryAdd(finding) == false)
    {
        FailAllocation();
    }
}

bool PackFindings::HasBlocking() const noexcept
{
    for (const PackFinding& finding : Items)
    {
        if (finding.IsBlocking == true)
        {
            return true;
        }
    }
    return false;
}

std::string_view GetPackFindingCodeName(PackFindingCode code) noexcept
{
    switch (code)
    {
        case PackFindingCode::MalformedSource:
            return "MalformedSource";
        case PackFindingCode::UnsupportedSchema:
            return "UnsupportedSchema";
        case PackFindingCode::InvalidValue:
            return "InvalidValue";
        case PackFindingCode::DuplicateIdentifier:
            return "DuplicateIdentifier";
        case PackFindingCode::MissingPack:
            return "MissingPack";
        case PackFindingCode::VersionConflict:
            return "VersionConflict";
        case PackFindingCode::UnsupportedProfile:
            return "UnsupportedProfile";
        case PackFindingCode::MissingReference:
            return "MissingReference";
        case PackFindingCode::IncompatibleAsset:
            return "IncompatibleAsset";
        case PackFindingCode::IncompatibleConnector:
            return "IncompatibleConnector";
        case PackFindingCode::CorruptAsset:
            return "CorruptAsset";
        case PackFindingCode::ProjectConflict:
            return "ProjectConflict";
        case PackFindingCode::RedistributionRestricted:
            return "RedistributionRestricted";
        case PackFindingCode::StorageFailure:
            return "StorageFailure";
    }
    return "Unknown";
}

std::string_view GetPackRedistributionName(PackRedistribution terms) noexcept
{
    switch (terms)
    {
        case PackRedistribution::Permitted:
            return "permitted";
        case PackRedistribution::WithNotice:
            return "with_notice";
        case PackRedistribution::Restricted:
            return "restricted";
    }
    return "restricted";
}
} // namespace ludus::content::environment_pack
