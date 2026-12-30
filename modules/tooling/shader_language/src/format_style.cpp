#include "internal/format_style.hpp"

#include "internal/diagnostic_sink.hpp"

namespace ludus::tooling::shader_language
{
namespace
{
using namespace foundation;
using namespace internal;

constexpr usize MAX_STYLE_SEARCHES = 64;
constexpr usize MAX_STYLE_FILES = 16;

[[nodiscard]] bool IsApplicable(const StyleProperty& property) noexcept
{
    return property.Disposition == StyleDisposition::Compatible || property.Disposition == StyleDisposition::Translated;
}

[[nodiscard]] Status ReadCandidate(const filesystem::Directory& root,
                                   StyleProbe& inoutProbe,
                                   Array<uint8>& outBytes,
                                   FormatStyle& inoutStyle) noexcept
{
    filesystem::File file;
    const filesystem::Result opened = root.OpenRead(inoutProbe.Path.GetView(), file);
    if (opened.Code == filesystem::Status::NotFound)
    {
        return Status::Ready;
    }
    StyleProperty location;
    location.Path = inoutProbe.Path;
    location.Line = 1;
    if (opened.Succeeded() == false)
    {
        return RejectStyle(inoutStyle,
                           location,
                           "Use a readable regular configuration file inside the project without symlinks.");
    }
    if (file.Size() > MAX_STYLE_BYTES)
    {
        return RejectStyle(inoutStyle, location, "Reduce this configuration to 64 KiB or less.");
    }
    if (outBytes.TryResize(static_cast<usize>(file.Size())) == false)
    {
        return Status::OutOfMemory;
    }
    const filesystem::ReadResult read = file.ReadAt(0, {outBytes.GetData(), outBytes.GetSize()});
    if (read.Outcome.Succeeded() == false || read.BytesRead != file.Size())
    {
        return RejectStyle(inoutStyle,
                           location,
                           "The configuration changed or could not be read. Check access and retry.");
    }
    inoutProbe.IsPresent = true;
    inoutProbe.Digest = ComputeSha256({outBytes.GetData(), outBytes.GetSize()});
    return Status::Ready;
}

// Recheck negative probes as well. A nearer file can appear without any known file changing.
// The caller pins the root. Equal relative probes with identical bytes give identical results.
[[nodiscard]] bool IsCurrent(const filesystem::Directory& root, const FormatStyle& style) noexcept
{
    Array<uint8> bytes;
    FormatStyle scratch;
    for (const StyleProbe& previous : style.Probes)
    {
        StyleProbe probe;
        probe.Path = previous.Path;
        if (ReadCandidate(root, probe, bytes, scratch) != Status::Ready || probe.IsPresent != previous.IsPresent ||
            probe.Digest != previous.Digest)
        {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool Ascend(std::string_view& inoutDirectory) noexcept
{
    if (inoutDirectory.empty() == true)
    {
        return false;
    }
    inoutDirectory.remove_suffix(1);
    inoutDirectory = inoutDirectory.substr(0, inoutDirectory.rfind('/') + 1);
    return true;
}

[[nodiscard]] Status Discover(const filesystem::Directory& root,
                              Array<StyleLayer>& outLayers,
                              FormatStyle& inoutStyle,
                              BorrowedView<const char> draft,
                              Array<StyleBinding>* outBindingsOrNull) noexcept
{
    const std::string_view source = inoutStyle.Source.GetView();
    if (source.empty() == true && outBindingsOrNull == nullptr)
    {
        return Status::Ready;
    }
    std::string_view directory = source.substr(0, source.rfind('/') + 1);
    bool isClang = false;
    Array<uint8> bytes;
    // Each step moves strictly upward, except the one-way switch to clang in the declaring directory.
    // No user-specified paths, alias expansion or recursive parent calls.
    for (;;)
    {
        StyleProbe probe;
        if (probe.Path.TryAssign(directory) != StringStatus::Ok ||
            probe.Path.TryAppend(isClang == true ? ".clang-format" : ".lusl-format") != StringStatus::Ok ||
            inoutStyle.Probes.GetSize() >= MAX_STYLE_SEARCHES)
        {
            StyleProperty location;
            location.Path = inoutStyle.Source;
            return RejectStyle(inoutStyle,
                               location,
                               "Shorten the source path or start a fresh Ludus style nearer the source.");
        }
        const bool isDraft = outBindingsOrNull != nullptr && inoutStyle.Probes.IsEmpty() == true;
        if (isDraft == true)
        {
            if (draft.IsValid() == false || draft.IsEmpty() == true || draft.GetSize() > MAX_STYLE_BYTES)
            {
                StyleProperty location;
                location.Path = probe.Path;
                return RejectStyle(inoutStyle, location, "Provide a nonempty mapping up to 64 KiB.");
            }
            probe.IsPresent = true;
            probe.Digest = ComputeSha256({reinterpret_cast<const uint8*>(draft.GetDataOrNull()), draft.GetSize()});
        }
        else
        {
            const Status read = ReadCandidate(root, probe, bytes, inoutStyle);
            if (read != Status::Ready)
            {
                return read;
            }
        }
        if (inoutStyle.Probes.TryAdd(probe) == false)
        {
            return Status::OutOfMemory;
        }
        if (probe.IsPresent == true)
        {
            if (outLayers.GetSize() >= MAX_STYLE_FILES)
            {
                return RejectStyle(inoutStyle,
                                   outLayers.GetLast().Base,
                                   "Too many inherited files. Start a fresh Ludus style here.");
            }
            StyleLayer* layerOrNull = outLayers.TryAddInPlace();
            if (layerOrNull == nullptr)
            {
                return Status::OutOfMemory;
            }
            StyleLayer& layer = *layerOrNull;
            layer.IsClang = isClang;
            layer.Base.Path = probe.Path;
            layer.Base.Line = 1;
            (void)layer.Base.Key.TryAssign("BasedOnStyle");
            std::string_view text =
                bytes.IsEmpty() == true
                    ? std::string_view{}
                    : std::string_view(reinterpret_cast<const char*>(bytes.GetData()), bytes.GetSize());
            if (isDraft == true)
            {
                text = {draft.GetDataOrNull(), draft.GetSize()};
                layer.BindingsOrNull = outBindingsOrNull;
            }
            const Status parsed = ReadStyleMapping(text, layer, inoutStyle);
            if (parsed != Status::Ready)
            {
                return parsed;
            }
            const std::string_view base = layer.Base.Value.GetView();
            if (base == "InheritClangFormat" && isClang == false)
            {
                isClang = true;
                continue;
            }
            if (base != "InheritParentConfig")
            {
                if (base.empty() == true || (isClang == true ? base == "LLVM" : base == "Ludus"))
                {
                    return Status::Ready;
                }
                return RejectStyle(inoutStyle,
                                   layer.Base,
                                   isClang == true ? "Use LLVM or InheritParentConfig in .clang-format."
                                                   : "Use Ludus, InheritParentConfig or InheritClangFormat.");
            }
        }
        if (Ascend(directory) == false)
        {
            return isClang == true
                       ? RejectStyle(
                             inoutStyle,
                             outLayers.GetLast().Base,
                             "Missing .clang-format. Open folder and add the parent, or use Ludus in .lusl-format.")
                       : Status::Ready;
        }
    }
}

[[nodiscard]] Sha256Digest ComputeRevision(const FormatStyle& style) noexcept
{
    Sha256Hasher hasher;
    const auto add = [&hasher](std::string_view text) {
        (void)hasher.Add({reinterpret_cast<const uint8*>(text.data()), text.size()});
    };
    const uint8 dialect = static_cast<uint8>(style.Dialect);
    (void)hasher.Add({&dialect, 1});
    (void)hasher.Add({reinterpret_cast<const uint8*>(&FORMAT_STYLE_VERSION), sizeof(FORMAT_STYLE_VERSION)});
    add(style.Source.GetView());
    for (const StyleProbe& probe : style.Probes)
    {
        add(probe.Path.GetView());
        (void)hasher.Add(probe.Digest.Bytes);
    }
    return hasher.Finish();
}
} // namespace

Status internal::RejectStyle(FormatStyle& inoutStyle, StyleProperty property, std::string_view repair) noexcept
{
    property.Disposition = StyleDisposition::Error;
    (void)property.Repair.TryAssign(repair);
    if (inoutStyle.Diagnostics.GetSize() >= MAX_STYLE_DIAGNOSTICS)
    {
        inoutStyle.Diagnostics.RemoveLast();
    }
    return inoutStyle.Diagnostics.TryAdd(property) == true ? Status::Failed : Status::OutOfMemory;
}

StyleRowText DescribeStyleProperty(const StyleProperty& property) noexcept
{
    std::string_view disposition;
    switch (property.Disposition)
    {
        case StyleDisposition::Compatible:
            break;
        case StyleDisposition::Translated:
            disposition = " [translated] ";
            break;
        case StyleDisposition::Protected:
            disposition = " [protected] ";
            break;
        case StyleDisposition::Inapplicable:
            disposition = " [inapplicable] ";
            break;
        case StyleDisposition::Unsupported:
            disposition = " [unsupported] ";
            break;
        case StyleDisposition::Error:
            disposition = " [error] ";
            break;
    }
    const DiagnosticMessage line = ComposeMessage(":", uint64{property.Line}, ": ");
    StyleRowText row;
    (void)row.TryAssign(property.Path.GetView());
    (void)row.TryAppend(line.GetView());
    (void)row.TryAppend(property.Key.GetView());
    (void)row.TryAppend(" = ");
    (void)row.TryAppend(property.Value.GetView());
    (void)row.TryAppend(disposition);
    (void)row.TryAppend(property.Repair.GetView());
    return row;
}

const StyleProperty* FormatStyle::FindOrNull(BorrowedView<const char> key) const noexcept
{
    if (Outcome == Status::Ready && key.IsValid() == true && key.IsEmpty() == false)
    {
        const std::string_view name(key.GetDataOrNull(), key.GetSize());
        for (usize i = Properties.GetSize(); i > 0; --i)
        {
            const StyleProperty& property = Properties[i - 1];
            if (property.Key.GetView() == name && IsApplicable(property) == true)
            {
                return &property;
            }
        }
    }
    return nullptr;
}

namespace
{
Status Resolve(const filesystem::Directory& root,
               BorrowedView<const char> source,
               ShaderDialect dialect,
               FormatStyle& inoutStyle,
               BorrowedView<const char> draft,
               Array<StyleBinding>* outBindingsOrNull) noexcept
{
    const std::string_view path = source.IsValid() == true && source.IsEmpty() == false
                                      ? std::string_view(source.GetDataOrNull(), source.GetSize())
                                      : std::string_view{};
    FormatStyle candidate;
    candidate.Dialect = dialect;
    filesystem::FileStamp stamp;
    const filesystem::Status observation =
        path.empty() == true ? filesystem::Status::Ok : root.Observe(path, stamp).Code;
    if (source.IsValid() == false || candidate.Source.TryAssign(path) != StringStatus::Ok ||
        (observation != filesystem::Status::Ok && observation != filesystem::Status::NotFound))
    {
        StyleProperty location;
        location.Path = candidate.Source;
        candidate.Outcome =
            RejectStyle(candidate, location, "Provide a project-relative backing path without symlinks or '..'.");
    }
    else if (outBindingsOrNull == nullptr && inoutStyle.Outcome == Status::Ready && dialect == inoutStyle.Dialect &&
             path == inoutStyle.Source.GetView() && IsCurrent(root, inoutStyle) == true)
    {
        return Status::Ready;
    }
    else
    {
        Array<StyleLayer> layers;
        candidate.Outcome = Discover(root, layers, candidate, draft, outBindingsOrNull);
        if (candidate.Outcome == Status::Ready)
        {
            candidate.Outcome = ApplyStyleLayers(layers, candidate);
            candidate.Revision = ComputeRevision(candidate);
        }
    }
    if (candidate.Outcome != Status::Ready)
    {
        candidate.Properties.Clear();
    }
    inoutStyle = static_cast<FormatStyle&&>(candidate);
    return inoutStyle.Outcome;
}
} // namespace

Status ResolveFormatStyle(const filesystem::Directory& root,
                          BorrowedView<const char> source,
                          ShaderDialect dialect,
                          FormatStyle& inoutStyle) noexcept
{
    return Resolve(root, source, dialect, inoutStyle, {}, nullptr);
}

Status PreviewFormatStyle(const filesystem::Directory& root,
                          BorrowedView<const char> source,
                          ShaderDialect dialect,
                          BorrowedView<const char> draft,
                          Array<StyleBinding>& outBindings,
                          FormatStyle& outStyle) noexcept
{
    outBindings.Clear();
    return Resolve(root, source, dialect, outStyle, draft, &outBindings);
}
} // namespace ludus::tooling::shader_language
