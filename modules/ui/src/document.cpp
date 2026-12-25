#include <ludus/ui/document.hpp>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/parsing/json.hpp>
#include <ludus/foundation/strings/utf8.hpp>

#include <string_view>

namespace ludus::ui
{
namespace
{
using foundation::BorrowedView;
using foundation::float64;
using foundation::StringStatus;
using foundation::math::IsFinite;
using foundation::parsing::JsonValue;
using foundation::parsing::ParseStatus;
constexpr uint64 VERSION = 1;
constexpr usize CHANNELS = 3;
constexpr uint64 BYTE_MAXIMUM = 255;
constexpr usize RECT_FIELDS = 4;
constexpr usize HEIGHT_INDEX = RECT_FIELDS - 1;
constexpr float64 MAXIMUM_PIXELS = 1048576;

std::string_view GetView(BorrowedView<const char> bytes) noexcept
{
    return bytes.IsEmpty() == true ? std::string_view{} : std::string_view{bytes.GetDataOrNull(), bytes.GetSize()};
}

bool ReadColor(JsonValue value, Color& outColor) noexcept
{
    if (value.Count() != CHANNELS)
    {
        return false;
    }
    foundation::StaticArray<float32, CHANNELS> linear{};
    for (usize i = 0; i < CHANNELS; ++i)
    {
        uint64 channel = 0;
        if (value.At(i).Integer(channel) == false || channel > BYTE_MAXIMUM)
        {
            return false;
        }
        linear[i] = foundation::math::DecodeSrgb(static_cast<float32>(channel) / BYTE_MAXIMUM);
    }
    outColor = {linear[0], linear[1], linear[2], 1};
    return true;
}

bool ReadTheme(JsonValue value, DocumentTheme& outTheme) noexcept
{
    return value.Fields({"surface", "normal", "focused", "disabled", "text", "ring"}) == true &&
           ReadColor(value.Get("surface"), outTheme.Surface) == true &&
           ReadColor(value.Get("normal"), outTheme.Normal) == true &&
           ReadColor(value.Get("focused"), outTheme.Focused) == true &&
           ReadColor(value.Get("disabled"), outTheme.Disabled) == true &&
           ReadColor(value.Get("text"), outTheme.Text) == true && ReadColor(value.Get("ring"), outTheme.Ring) == true;
}

bool ReadPixels(JsonValue value, float32& outPixels) noexcept
{
    float64 number = 0;
    if (value.Number(number) == false || IsFinite(number) == false || number < 0 || number > MAXIMUM_PIXELS)
    {
        return false;
    }
    outPixels = static_cast<float32>(number);
    return true;
}

bool ReadBounds(JsonValue value, Rect& outBounds) noexcept
{
    return value.Count() == RECT_FIELDS && ReadPixels(value.At(0), outBounds.X) == true &&
           ReadPixels(value.At(1), outBounds.Y) == true && ReadPixels(value.At(2), outBounds.Width) == true &&
           ReadPixels(value.At(HEIGHT_INDEX), outBounds.Height) == true && outBounds.Width > 0 && outBounds.Height > 0;
}

bool ReadKey(JsonValue value, DocumentKey& outKey) noexcept
{
    std::string_view key;
    return value.String(key) == true && foundation::ValidateCString(key) == StringStatus::Ok &&
           outKey.TryAssign(key) == StringStatus::Ok;
}

bool ReadLabel(JsonValue root, DocumentBindings bindings, DocumentNode& inoutNode) noexcept
{
    if (inoutNode.Kind == Role::Decoration)
    {
        return inoutNode.LabelKey.IsEmpty();
    }
    const std::string_view key = inoutNode.LabelKey.GetView();
    std::string_view text;
    if (key.empty() == true)
    {
        return false;
    }
    if (bindings.CatalogOrNull != nullptr)
    {
        const localization::Catalog& catalog = *bindings.CatalogOrNull;
        localization::MessageBinding binding;
        localization::ResolvedText resolved;
        if (catalog.BindMessage({catalog.GetDomain(), key}, binding) != localization::Status::Ok ||
            catalog.ResolveStatic(binding, resolved) != localization::Status::Ok)
        {
            return false;
        }
        text = resolved.Text;
    }
    else
    {
        const JsonValue table = bindings.Locale.IsEmpty() == true
                                    ? root.Get("source")
                                    : root.Get("translations").Get(GetView(bindings.Locale));
        if (table.Get(key).String(text) == false)
        {
            return false;
        }
    }
    return text.empty() == false && foundation::ValidateCString(text) == StringStatus::Ok &&
           inoutNode.Label.TryAssign(text) == StringStatus::Ok;
}

bool IsBound(WidgetId id, BorrowedView<const WidgetId> actions) noexcept
{
    for (const WidgetId action : actions)
    {
        if (action == id)
        {
            return true;
        }
    }
    return false;
}

Status
Reject(DocumentDiagnostic& inoutDiagnostic, const char* repair, Status status = Status::InvalidDescription) noexcept
{
    inoutDiagnostic.Repair = repair;
    return status;
}

Status ReadNode(JsonValue root,
                DocumentBindings bindings,
                Document& inoutDocument,
                DocumentDiagnostic& inoutDiagnostic) noexcept
{
    const usize index = inoutDocument.Count;
    const JsonValue value = root.Get("nodes").At(index);
    DocumentNode& node = inoutDocument.Nodes[index];
    inoutDiagnostic = { .Index = index };
    if (value.Get("id").Integer(node.Id) == false || node.Id == 0)
    {
        return Reject(inoutDiagnostic, "Give the node a nonzero integer id.");
    }
    inoutDiagnostic.Id = node.Id;
    WidgetId parent = 0;
    std::string_view role;
    if (value.Fields({"id", "parent", "role", "label", "asset", "bounds", "minimum", "gap", "enabled", "focused"}) ==
            false ||
        value.Get("parent").Integer(parent) == false || value.Get("role").String(role) == false ||
        value.Get("enabled").Boolean(node.IsEnabled) == false)
    {
        return Reject(inoutDiagnostic, "Use the v1 node fields, an integer parent, a role and a boolean enabled flag.");
    }
    for (usize i = 0; i < index; ++i)
    {
        if (inoutDocument.Nodes[i].Id == node.Id)
        {
            return Reject(inoutDiagnostic, "Duplicate id. Assign a distinct stable id.", Status::DuplicateId);
        }
        if (inoutDocument.Nodes[i].Id == parent && inoutDocument.Nodes[i].Kind == Role::Group)
        {
            node.Parent = i;
        }
    }
    if (parent != 0 && node.Parent == kRoot)
    {
        return Reject(inoutDiagnostic, "Select an earlier group id as parent or use 0 for a root.");
    }
    if (role == "button")
    {
        node.Kind = Role::Button;
    }
    else if (role == "text")
    {
        node.Kind = Role::Text;
    }
    else if (role == "group")
    {
        node.Kind = Role::Group;
    }
    else if (role != "decoration")
    {
        return Reject(inoutDiagnostic, "Use group, text, decoration or button as the role.");
    }
    if ((node.Kind == Role::Button) != IsBound(node.Id, bindings.Actions))
    {
        return Reject(inoutDiagnostic, "Bind each button to a registered action id. Reserve action ids for buttons.");
    }
    if (ReadBounds(value.Get("bounds"), node.Bounds) == false ||
        ReadPixels(value.Get("minimum"), node.Minimum) == false || ReadPixels(value.Get("gap"), node.Gap) == false)
    {
        return Reject(inoutDiagnostic,
                      "Use nonnegative logical pixels and positive bounds width and height, up to 1048576.");
    }
    if (ReadKey(value.Get("asset"), node.Asset) == false || ReadKey(value.Get("label"), node.LabelKey) == false ||
        ReadLabel(root, bindings, node) == false)
    {
        return Reject(inoutDiagnostic,
                      "Check asset and label keys. Supply a nonempty static translation up to 512 bytes or an empty "
                      "decoration key.");
    }
    node.Focused = inoutDocument.Theme.Focused;
    node.HasFocusOverride = value.Get("focused").Null() == false;
    if (node.HasFocusOverride == true &&
        (node.Kind != Role::Button || ReadColor(value.Get("focused"), node.Focused) == false))
    {
        return Reject(inoutDiagnostic, "Use null to inherit focused, or an RGB byte triple on a button.");
    }
    ++inoutDocument.Count;
    return Status::Ok;
}
} // namespace

Status ReadDocument(BorrowedView<const char> source,
                    DocumentBindings bindings,
                    Document& outDocument,
                    DocumentDiagnostic& outDiagnostic) noexcept
{
    outDiagnostic = {};
    if (source.IsValid() == false || bindings.Variant.IsValid() == false || bindings.Locale.IsValid() == false ||
        bindings.Actions.IsValid() == false)
    {
        return Reject(outDiagnostic, "Supply valid source and binding views.");
    }
    foundation::parsing::JsonDocument parsed;
    foundation::parsing::ParseError error;
    foundation::parsing::JsonLimits limits;
    limits.MaxInputBytes = MAX_DOCUMENT_BYTES;
    const ParseStatus result = parsed.Read(GetView(source), error, limits);
    if (result != ParseStatus::Ok)
    {
        outDiagnostic.Offset = error.Offset;
        if (result == ParseStatus::OutOfMemory)
        {
            return Reject(outDiagnostic, "Free parser workspace and retry.", Status::OutOfMemory);
        }
        if (result == ParseStatus::LimitExceeded)
        {
            return Reject(outDiagnostic,
                          "Reduce JSON size, depth or member count to the v1 limits.",
                          Status::CapacityExceeded);
        }
        return Reject(outDiagnostic, "Correct UTF-8 JSON syntax and remove duplicate keys.");
    }
    const JsonValue root = parsed.Root();
    uint64 version = 0;
    Document candidate;
    DocumentKey defaultKey;
    if (root.Fields({"version", "default", "themes", "source", "translations", "nodes"}) == false ||
        root.Get("version").Integer(version) == false || version != VERSION || root.Get("source").Object() == false ||
        root.Get("translations").Object() == false || ReadKey(root.Get("default"), defaultKey) == false ||
        defaultKey.IsEmpty() == true)
    {
        return Reject(outDiagnostic, "Use document version 1 with default, themes, source, translations and nodes.");
    }
    candidate.Variant = defaultKey;
    if (bindings.Variant.IsEmpty() == false &&
        candidate.Variant.TryAssign(GetView(bindings.Variant)) != StringStatus::Ok)
    {
        return Reject(outDiagnostic, "Choose a shorter theme key.");
    }
    const JsonValue themes = root.Get("themes");
    if (themes.Get(defaultKey.GetView()).Valid() == false || themes.Get(candidate.Variant.GetView()).Valid() == false)
    {
        return Reject(outDiagnostic, "Define both the default and selected variant in themes.");
    }
    for (usize i = 0; i < themes.MemberCount(); ++i)
    {
        JsonValue value;
        std::string_view key;
        DocumentTheme theme;
        if (themes.MemberAt(i, key, value) == false || key.empty() == true || key.size() > DocumentKey::GetCapacity() ||
            foundation::ValidateCString(key) != StringStatus::Ok || ReadTheme(value, theme) == false)
        {
            return Reject(
                outDiagnostic,
                "Give each theme a name and RGB byte triples for surface, normal, focused, disabled, text and ring.");
        }
        if (key == candidate.Variant.GetView())
        {
            candidate.Theme = theme;
        }
    }
    const usize count = root.Get("nodes").Count();
    if (count == 0 || count > MAX_DOCUMENT_NODES)
    {
        return Reject(outDiagnostic, "Provide between 1 and 32 nodes.", Status::CapacityExceeded);
    }
    while (candidate.Count < count)
    {
        const Status status = ReadNode(root, bindings, candidate, outDiagnostic);
        if (status != Status::Ok)
        {
            return status;
        }
    }
    outDocument = candidate;
    outDiagnostic = {};
    return Status::Ok;
}

Color ResolveFill(const DocumentTheme& theme, const DocumentNode& node, bool isEnabled, bool isFocused) noexcept
{
    if (node.Kind == Role::Button)
    {
        if (isEnabled == false)
        {
            return theme.Disabled;
        }
        return isFocused == true ? node.Focused : theme.Normal;
    }
    return node.Kind == Role::Group ? theme.Surface : Color{};
}

Status PublishDocument(Context& inoutContext,
                       const Document& document,
                       Viewport viewport,
                       DocumentDiagnostic& outDiagnostic) noexcept
{
    outDiagnostic = {};
    if (document.Count == 0 || document.Count > MAX_DOCUMENT_NODES)
    {
        return Reject(outDiagnostic, "Supply a resolved nonempty v1 document.", Status::CapacityExceeded);
    }
    foundation::StaticArray<Element, MAX_DOCUMENT_NODES> elements{};
    for (usize i = 0; i < document.Count; ++i)
    {
        const DocumentNode& node = document.Nodes[i];
        const Rect bounds = node.Bounds;
        if (node.Parent != kRoot && node.Parent >= i)
        {
            outDiagnostic = { .Index = i, .Id = node.Id };
            return Reject(outDiagnostic, "Select an earlier parent.");
        }
        if (IsFinite(node.Minimum) == false || node.Minimum < 0 || bounds.Width < node.Minimum || bounds.Width <= 0 ||
            bounds.Height <= 0 || IsFinite(bounds.Width) == false || IsFinite(bounds.Height) == false ||
            IsFinite(bounds.X) == false || IsFinite(bounds.Y) == false)
        {
            outDiagnostic = { .Index = i, .Id = node.Id };
            return Reject(outDiagnostic, "Supply finite bounds meeting the node minimum or adjust the parent layout.");
        }
        Element& element = elements[i];
        element.Id = node.Id;
        element.Parent = node.Parent;
        element.SemanticRole = node.Kind;
        element.Enabled = node.IsEnabled == true && (node.Parent == kRoot || elements[node.Parent].Enabled == true);
        element.Name = {node.Label.GetData(), node.Label.GetSize()};
        element.Placement.Width.Value = bounds.Width;
        element.Placement.Height.Value = bounds.Height;
        element.Placement.OffsetX = bounds.X;
        element.Placement.OffsetY = bounds.Y;
        element.Fill = ResolveFill(document.Theme, node, element.Enabled, inoutContext.GetFocused() == node.Id);
    }
    const Status status = inoutContext.TrySetDocument({elements.GetData(), document.Count}, viewport, {});
    if (status != Status::Ok)
    {
        return Reject(outDiagnostic, "Check the viewport, unique ids and initialized context capacity.", status);
    }
    return Status::Ok;
}
} // namespace ludus::ui
