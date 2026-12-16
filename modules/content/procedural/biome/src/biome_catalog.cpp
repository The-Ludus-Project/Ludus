// Project asset catalog inventory for palette checks. A catalog maps thousands of resource IDs to entries, beyond the
// object-member ceiling of the DOM reader, so this bounded scanner walks the text once and keeps only (ID, kind).

#include <ludus/content/procedural/biome/biome_source.h>

#include "internal/biome_text.h"

#include <ludus/foundation/containers/sort.hpp>

namespace ludus::content::procedural
{
namespace
{
/// Deepest nesting of a skipped catalog value; entries are shallow, so this only bounds recursion.
constexpr usize MAX_CATALOG_DEPTH = 64;

/// Bounded single-pass scanner over JSON text. It validates structure but decodes only escape-free strings, which is
/// all a resource ID or kind needs.
class CatalogScanner final
{
public:
    explicit CatalogScanner(std::string_view text) noexcept : mText(text) {}

    [[nodiscard]] usize GetOffset() const noexcept
    {
        return mOffset;
    }

    [[nodiscard]] bool IsAtEnd() noexcept
    {
        skipWhitespace();
        return mOffset == mText.size();
    }

    [[nodiscard]] bool TryConsume(char expected) noexcept
    {
        skipWhitespace();
        if (mOffset < mText.size() && mText[mOffset] == expected)
        {
            ++mOffset;
            return true;
        }
        return false;
    }

    /// Read a string. outHasEscapes reports whether outRaw holds escape sequences rather than the decoded text.
    [[nodiscard]] bool TryReadString(std::string_view& outRaw, bool& outHasEscapes) noexcept
    {
        if (TryConsume('"') == false)
        {
            return false;
        }
        const usize start = mOffset;
        bool hasEscapes = false;
        while (mOffset < mText.size())
        {
            const char character = mText[mOffset];
            if (character == '"')
            {
                outRaw = mText.substr(start, mOffset - start);
                outHasEscapes = hasEscapes;
                ++mOffset;
                return true;
            }
            if (static_cast<unsigned char>(character) < static_cast<unsigned char>(' '))
            {
                return false;
            }
            if (character == '\\')
            {
                hasEscapes = true;
                ++mOffset;
                if (mOffset == mText.size())
                {
                    return false;
                }
            }
            ++mOffset;
        }
        return false;
    }

    /// Skip one value of any kind, checking its structure.
    [[nodiscard]] bool TrySkipValue(usize depth) noexcept
    {
        skipWhitespace();
        if (mOffset == mText.size() || depth > MAX_CATALOG_DEPTH)
        {
            return false;
        }
        const char first = mText[mOffset];
        if (first == '"')
        {
            std::string_view ignored;
            bool hasEscapes = false;
            return TryReadString(ignored, hasEscapes);
        }
        if (first == '{' || first == '[')
        {
            const bool isObject = first == '{';
            const char closing = isObject == true ? '}' : ']';
            ++mOffset;
            if (TryConsume(closing) == true)
            {
                return true;
            }
            do
            {
                if (isObject == true)
                {
                    std::string_view key;
                    bool hasEscapes = false;
                    if (TryReadString(key, hasEscapes) == false || TryConsume(':') == false)
                    {
                        return false;
                    }
                }
                if (TrySkipValue(depth + 1) == false)
                {
                    return false;
                }
            } while (TryConsume(',') == true);
            return TryConsume(closing);
        }
        // Numbers and the literals true, false and null.
        const usize start = mOffset;
        while (mOffset < mText.size() && isScalarCharacter(mText[mOffset]) == true)
        {
            ++mOffset;
        }
        return mOffset > start;
    }

private:
    [[nodiscard]] static bool isScalarCharacter(char character) noexcept
    {
        return (character >= '0' && character <= '9') || (character >= 'a' && character <= 'z') || character == '-' ||
               character == '+' || character == '.' || character == 'E';
    }

    void skipWhitespace() noexcept
    {
        while (mOffset < mText.size() &&
               (mText[mOffset] == ' ' || mText[mOffset] == '\n' || mText[mOffset] == '\r' || mText[mOffset] == '\t'))
        {
            ++mOffset;
        }
    }

    std::string_view mText;
    usize mOffset = 0;
};

// NOLINTBEGIN(bugprone-easily-swappable-parameters): the texts are message segments in reading order.
[[nodiscard]] BiomeStatus FailCatalog(BiomeSourceReport& outReport,
                                      std::string_view property,
                                      std::string_view message,
                                      std::string_view detail,
                                      std::string_view repair,
                                      BiomeStatus status = BiomeStatus::InvalidSource) noexcept
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    BiomeDiagnostic& failure = outReport.Failure;
    failure = {};
    failure.Code = status == BiomeStatus::CapacityExceeded ? BiomeDiagnosticCode::InvalidValue
                                                           : BiomeDiagnosticCode::MalformedSource;
    BiomeMessageBuffer path{};
    AppendBiomeText(path, property);
    const foundation::StringStatus isPathSet = failure.Property.TryAssign(path.GetView());
    static_cast<void>(isPathSet);
    BiomeMessageBuffer text{};
    AppendBiomeText(text, message);
    AppendBiomeText(text, detail);
    SetBiomeMessage(failure.Message, text);
    BiomeMessageBuffer next{};
    AppendBiomeText(next, repair);
    SetBiomeMessage(failure.Repair.Description, next);
    return status;
}

[[nodiscard]] BiomeStatus FailSyntax(BiomeSourceReport& outReport, const CatalogScanner& scanner) noexcept
{
    BiomeMessageBuffer detail{};
    AppendBiomeUnsigned(detail, scanner.GetOffset());
    AppendBiomeText(detail, ".");
    return FailCatalog(outReport,
                       {},
                       "The asset catalog is not valid JSON near byte ",
                       detail.GetView(),
                       "Restore assets/catalog.json from version control, or re-import the project's content.");
}

/// Read one resource entry's "kind", skipping its other members.
[[nodiscard]] BiomeStatus ReadEntryKind(CatalogScanner& inoutScanner,
                                        std::string_view resource,
                                        BiomeCatalogKind& outKind,
                                        BiomeSourceReport& outReport) noexcept
{
    if (inoutScanner.TryConsume('{') == false)
    {
        return FailSyntax(outReport, inoutScanner);
    }
    bool hasKind = false;
    if (inoutScanner.TryConsume('}') == false)
    {
        do
        {
            std::string_view key;
            bool hasEscapes = false;
            if (inoutScanner.TryReadString(key, hasEscapes) == false || inoutScanner.TryConsume(':') == false)
            {
                return FailSyntax(outReport, inoutScanner);
            }
            if (key != "kind" || hasEscapes == true)
            {
                if (inoutScanner.TrySkipValue(1) == false)
                {
                    return FailSyntax(outReport, inoutScanner);
                }
                continue;
            }
            std::string_view kind;
            if (inoutScanner.TryReadString(kind, hasEscapes) == false || hasEscapes == true || hasKind == true ||
                outKind.TryAssign(kind) != foundation::StringStatus::Ok)
            {
                return FailCatalog(outReport,
                                   "resources",
                                   "Resource entry needs one short, plain text 'kind': ",
                                   resource,
                                   "Re-import the resource so the catalog records its kind.");
            }
            hasKind = true;
        } while (inoutScanner.TryConsume(',') == true);
        if (inoutScanner.TryConsume('}') == false)
        {
            return FailSyntax(outReport, inoutScanner);
        }
    }
    if (hasKind == false)
    {
        return FailCatalog(outReport,
                           "resources",
                           "Resource entry has no 'kind': ",
                           resource,
                           "Re-import the resource so the catalog records its kind.");
    }
    return BiomeStatus::Success;
}

[[nodiscard]] BiomeStatus ReadResources(CatalogScanner& inoutScanner,
                                        foundation::Array<BiomeAssetRecord>& inoutInventory,
                                        BiomeSourceReport& outReport) noexcept
{
    if (inoutScanner.TryConsume('{') == false)
    {
        return FailCatalog(outReport,
                           "resources",
                           "A project asset catalog maps resource IDs to entries.",
                           {},
                           "Restore assets/catalog.json from version control, or re-import the project's content.");
    }
    if (inoutScanner.TryConsume('}') == true)
    {
        return BiomeStatus::Success;
    }
    do
    {
        std::string_view resource;
        bool hasEscapes = false;
        if (inoutScanner.TryReadString(resource, hasEscapes) == false || inoutScanner.TryConsume(':') == false)
        {
            return FailSyntax(outReport, inoutScanner);
        }
        BiomeAssetRecord record{};
        if (hasEscapes == true || record.Resource.Set(resource) == false)
        {
            return FailCatalog(outReport,
                               "resources",
                               "A resource ID is not plain text within the resource ID limit: ",
                               resource,
                               "Rename the resource in the Content browser.");
        }
        const BiomeStatus status = ReadEntryKind(inoutScanner, resource, record.Kind, outReport);
        if (status != BiomeStatus::Success)
        {
            return status;
        }
        if (inoutInventory.GetSize() >= MAX_BIOME_INVENTORY_ASSETS)
        {
            BiomeMessageBuffer detail{};
            AppendBiomeUnsigned(detail, MAX_BIOME_INVENTORY_ASSETS);
            AppendBiomeText(detail, ".");
            return FailCatalog(outReport,
                               "resources",
                               "The catalog lists more resources than a palette check reads: ",
                               detail.GetView(),
                               "Split the project's content into smaller projects.",
                               BiomeStatus::CapacityExceeded);
        }
        if (inoutInventory.TryAdd(record) == false)
        {
            return BiomeStatus::AllocationFailed;
        }
    } while (inoutScanner.TryConsume(',') == true);
    return inoutScanner.TryConsume('}') == true ? BiomeStatus::Success : FailSyntax(outReport, inoutScanner);
}
} // namespace

BiomeStatus TryReadBiomeAssetInventory(std::string_view text,
                                       foundation::Array<BiomeAssetRecord>& outInventory,
                                       BiomeSourceReport& outReport) noexcept
{
    outReport = {};
    if (text.size() > MAX_BIOME_CATALOG_SOURCE_BYTES)
    {
        BiomeMessageBuffer detail{};
        AppendBiomeUnsigned(detail, MAX_BIOME_CATALOG_SOURCE_BYTES);
        AppendBiomeText(detail, " bytes.");
        return FailCatalog(outReport,
                           {},
                           "The asset catalog exceeds ",
                           detail.GetView(),
                           "Split the project's content into smaller projects.",
                           BiomeStatus::CapacityExceeded);
    }
    CatalogScanner scanner(text);
    foundation::Array<BiomeAssetRecord> inventory;
    bool hasResources = false;
    if (scanner.TryConsume('{') == false)
    {
        return FailSyntax(outReport, scanner);
    }
    if (scanner.TryConsume('}') == false)
    {
        do
        {
            std::string_view key;
            bool hasEscapes = false;
            if (scanner.TryReadString(key, hasEscapes) == false || scanner.TryConsume(':') == false)
            {
                return FailSyntax(outReport, scanner);
            }
            if (key == "resources" && hasEscapes == false && hasResources == false)
            {
                hasResources = true;
                const BiomeStatus status = ReadResources(scanner, inventory, outReport);
                if (status != BiomeStatus::Success)
                {
                    return status;
                }
            }
            else if (scanner.TrySkipValue(1) == false)
            {
                return FailSyntax(outReport, scanner);
            }
        } while (scanner.TryConsume(',') == true);
        if (scanner.TryConsume('}') == false)
        {
            return FailSyntax(outReport, scanner);
        }
    }
    if (scanner.IsAtEnd() == false)
    {
        return FailSyntax(outReport, scanner);
    }
    if (hasResources == false)
    {
        return FailCatalog(outReport,
                           "resources",
                           "The asset catalog has no 'resources'.",
                           {},
                           "Import a mesh or material into the project's Content to create its catalog.");
    }
    foundation::Sort(inventory.GetData(),
                     inventory.GetSize(),
                     [](const BiomeAssetRecord& left, const BiomeAssetRecord& right) {
                         return left.Resource.View() < right.Resource.View();
                     });
    for (usize i = 1; i < inventory.GetSize(); ++i)
    {
        if (inventory[i].Resource.View() == inventory[i - 1].Resource.View())
        {
            return FailCatalog(outReport,
                               "resources",
                               "The asset catalog lists a resource twice: ",
                               inventory[i].Resource.View(),
                               "Remove the duplicate entry from assets/catalog.json.");
        }
    }
    outInventory.Swap(inventory);
    return BiomeStatus::Success;
}
} // namespace ludus::content::procedural
