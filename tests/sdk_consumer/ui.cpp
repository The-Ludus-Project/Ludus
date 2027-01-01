#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/filesystem/filesystem.hpp>
#include <ludus/ui/context.h>
#include <ludus/ui/document.hpp>
#include <ludus/ui/virtual_list.hpp>

int ExerciseInstalledUi() noexcept
{
    using namespace ludus::ui;
    constexpr ludus::foundation::int32 FAILURE = 10;
    constexpr WidgetId HIGH = 101;
    constexpr WidgetId RESET = 102;
    constexpr ludus::foundation::StaticArray<WidgetId, 2> ACTIONS{{HIGH, RESET}};
    constexpr Viewport VIEW{{0, 0, 320, 480}};
    constexpr ScrollTransition HEADER{50, 250};
    constexpr float32 MIDPOINT = 150;
    if (HEADER.ComputeProgress(MIDPOINT) != 0.5f)
    {
        return FAILURE;
    }
    Context context;
    if (context.TryInitialize(MAX_DOCUMENT_NODES) != Status::Ok)
    {
        return FAILURE;
    }
    Element button;
    button.Id = HIGH;
    button.SemanticRole = Role::Button;
    button.Placement.Width = {1, Unit::Fraction};
    button.Placement.Height = {1, Unit::Fraction};
    if (context.TrySetDocument({&button, 1}, VIEW) != Status::Ok || context.TryFocus(HIGH) == false ||
        context.Route({EventKind::Activate}).Activated != HIGH)
    {
        return FAILURE;
    }
    Document candidate;
    DocumentDiagnostic diagnostic;
    namespace filesystem = ludus::foundation::filesystem;
    filesystem::Directory directory;
    filesystem::File file;
    ludus::foundation::StaticArray<uint8, MAX_DOCUMENT_BYTES> bytes{};
    if (directory.Open(SETTINGS_SHARE).Succeeded() == false ||
        directory.OpenRead("ui-settings/settings.ui.json", file).Succeeded() == false || file.Size() > bytes.GetSize())
    {
        return FAILURE;
    }
    const filesystem::ReadResult read = file.ReadAt(0, {bytes.GetData(), bytes.GetSize()});
    if (read.Outcome.Succeeded() == false || read.BytesRead != file.Size())
    {
        return FAILURE;
    }
    const ludus::foundation::BorrowedView<const char> source{reinterpret_cast<const char*>(bytes.GetData()),
                                                             read.BytesRead};
    if (ReadDocument(source, { .Actions = ACTIONS, .Locale = {"de", 2} }, candidate, diagnostic) != Status::Ok ||
        PublishDocument(context, candidate, VIEW, diagnostic) != Status::Ok ||
        context.Route({EventKind::Activate}).Activated != HIGH ||
        context.Route({EventKind::FocusNext}).Focused != RESET ||
        ReadDocument(source, {}, candidate, diagnostic) != Status::InvalidDescription ||
        context.Route({EventKind::Activate}).Activated != RESET)
    {
        return FAILURE;
    }
    return 0;
}
