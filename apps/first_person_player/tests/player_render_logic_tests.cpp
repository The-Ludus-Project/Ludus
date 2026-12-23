#include "player_render_logic.h"
#include "test_files.hpp"

#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/strings/string.hpp>

#include <catch2/catch_test_macros.hpp>

#include <ludus_render/callbacks.hpp>

#include <new>
#include <string_view>

// The payloads come from tests/render_logic_fixture.py, through the cook a project uses.
namespace
{
using namespace ludus;
using namespace ludus::first_person;
using foundation::Array;
using foundation::float64;
using foundation::uint32;
using foundation::uint64;
using foundation::uint8;
using foundation::UniquePtr;
using foundation::usize;
namespace callbacks = runtime::render_callbacks;

constexpr std::string_view NATIVE = "native.lurlogic";
constexpr RenderLogicTiming RUNNING{ .PresentationSeconds = 0.02, .SimulationSeconds = 0.02, .Epoch = 1 };

Array<uint8> ReadPayload(std::string_view name)
{
    foundation::String path;
    const std::string_view parts[] = {LUDUS_RENDER_LOGIC_FIXTURE, "/", name};
    REQUIRE(path.TryAppendMany(parts) == foundation::StringStatus::Ok);
    foundation::String text;
    REQUIRE(test_support::ReadFile(path.GetView(), text) == true);
    Array<uint8> bytes;
    const std::string_view view = text.GetView();
    REQUIRE(bytes.TryAddRange({reinterpret_cast<const uint8*>(view.data()), view.size()}) == true);
    return bytes;
}

RenderLogicProviders GetProviders()
{
    return { .RegistryOrNull = &ludus_render::GetRegistry(), .ScriptProfile = GetBuiltScriptProfile() };
}

/// Prepare and activate one World.
UniquePtr<PlayerRenderLogic> EnterWorld(std::string_view name,
                                        const RenderLogicIdentity& identity,
                                        const PlayerRenderLogic* previousOrNull = nullptr)
{
    UniquePtr<PlayerRenderLogic> logic;
    logic.Reset(new (std::nothrow) PlayerRenderLogic);
    REQUIRE(logic.Get() != nullptr);
    REQUIRE(logic->Prepare(ReadPayload(name), GetProviders()) == RenderLogicStatus::Ready);
    REQUIRE(logic->Activate(identity, previousOrNull) == RenderLogicStatus::Ready);
    return logic;
}

uint32 FindSlot(const PlayerRenderLogic& logic, std::string_view name)
{
    for (uint32 slot = 0; slot < callbacks::MAX_SLOTS; ++slot)
    {
        if (logic.GetPayload().GetSlotName(slot) == name)
        {
            return slot;
        }
    }
    FAIL("The payload has no such value.");
    return 0;
}

uint32 GetCount(const PlayerRenderLogic& logic, std::string_view name)
{
    callbacks::ValueReader reader(logic.GetSession().GetValue(FindSlot(logic, name)));
    uint32 value = 0;
    REQUIRE(reader.Transfer(value) == true);
    return value;
}

void Present(PlayerRenderLogic& inoutLogic, uint32 frames)
{
    for (uint32 frame = 0; frame < frames; ++frame)
    {
        inoutLogic.BeginRender(0, RUNNING);
        inoutLogic.OnPresented();
        inoutLogic.FinishRender(0);
    }
}

/// Whether every script still holds the bytecode that its compiler wrote. Luau does not validate bytecode, so the
/// player checks the digest of the whole payload before it decodes one.
bool HasIntactScripts(const RenderLogicPayload& payload, const RenderLogicPayload& original)
{
    const foundation::BorrowedView<const RenderLogicOperation> operations = payload.GetOperations();
    const foundation::BorrowedView<const RenderLogicOperation> expected = original.GetOperations();
    if (operations.GetSize() != expected.GetSize())
    {
        return false;
    }
    for (usize position = 0; position < operations.GetSize(); ++position)
    {
        const foundation::BorrowedView<const uint8> code = operations[position].Bytecode;
        const foundation::BorrowedView<const uint8> written = expected[position].Bytecode;
        if (code.GetSize() != written.GetSize())
        {
            return false;
        }
        for (usize i = 0; i < code.GetSize(); ++i)
        {
            if (code[i] != written[i])
            {
                return false;
            }
        }
    }
    return true;
}

struct Reports final : RenderLogicText
{
    void Write(std::string_view operation, std::string_view label, uint32, const float64* valueOrNull) noexcept override
    {
        ++Count;
        LastValue = valueOrNull == nullptr ? 0 : *valueOrNull;
        IsScript = label.empty();
        IsNamed = operation.empty() == false;
    }
    uint32 Count = 0;
    float64 LastValue = 0;
    bool IsScript = false;
    bool IsNamed = false;
};
} // namespace

TEST_CASE("Damaged render logic is rejected without reading past its bytes", "[render-logic]")
{
    const Array<uint8> original = ReadPayload(NATIVE);
    RenderLogicPayload payload;
    for (usize size = 0; size < original.GetSize(); ++size)
    {
        Array<uint8> bytes;
        REQUIRE(bytes.TryAddRange({original.GetData(), size}) == true);
        REQUIRE(payload.Decode(foundation::Move(bytes)) != RenderLogicStatus::Ready);
    }
    Array<uint8> longer = original;
    REQUIRE(longer.TryAdd(uint8{0}) == true);
    CHECK(payload.Decode(foundation::Move(longer)) == RenderLogicStatus::Damaged);
    Array<uint8> newer = original;
    newer[8] = 2;
    CHECK(payload.Decode(foundation::Move(newer)) == RenderLogicStatus::UnsupportedVersion);

    // An edited word is refused, or names only existing table rows.
    const RenderLogicProviders providers = GetProviders();
    RenderLogicPayload intact;
    REQUIRE(intact.Decode(Array<uint8>(original)) == RenderLogicStatus::Ready);
    for (usize offset = 0; offset + sizeof(uint32) <= original.GetSize(); offset += sizeof(uint32))
    {
        for (const uint8 replacement : {uint8{0xff}, uint8{0x7f}, uint8{0x03}})
        {
            Array<uint8> bytes = original;
            bytes[offset] = replacement;
            bytes[offset + sizeof(uint32) - 1] = replacement;
            UniquePtr<PlayerRenderLogic> logic;
            logic.Reset(new (std::nothrow) PlayerRenderLogic);
            REQUIRE(logic.Get() != nullptr);
            if (logic->Prepare(foundation::Move(bytes), providers) == RenderLogicStatus::Ready &&
                HasIntactScripts(logic->GetPayload(), intact) == true &&
                logic->Activate({}, nullptr) == RenderLogicStatus::Ready)
            {
                Present(*logic, 1);
            }
        }
    }
}

TEST_CASE("A player refuses required render logic it cannot run and skips development logic", "[render-logic]")
{
    PlayerRenderLogic logic;
    CHECK(logic.Prepare(ReadPayload(NATIVE), { .ScriptProfile = GetBuiltScriptProfile() }) ==
          RenderLogicStatus::MissingProvider);
    callbacks::Registry other = ludus_render::GetRegistry();
    other.Digest = "0000000000000000000000000000000000000000000000000000000000000000";
    CHECK(logic.Prepare(ReadPayload(NATIVE), { .RegistryOrNull = &other, .ScriptProfile = {} }) ==
          RenderLogicStatus::StaleProvider);
    // Its only script is a development one.
    CHECK(logic.Prepare(ReadPayload(NATIVE), { .RegistryOrNull = &ludus_render::GetRegistry(), .ScriptProfile = {} }) ==
          RenderLogicStatus::Ready);
    REQUIRE(logic.Activate({}, nullptr) == RenderLogicStatus::Ready);
    Present(logic, 2);
    CHECK(GetCount(logic, "frames") == 2);
    for (const std::string_view name : {"development.lurlogic", "shipping.lurlogic"})
    {
        CHECK(logic.Prepare(ReadPayload(name), {}) == RenderLogicStatus::MissingProvider);
        CHECK(logic.Prepare(ReadPayload(name),
                            { .ScriptProfile = "1111111111111111111111111111111111111111111111111111111111111111" }) ==
              RenderLogicStatus::StaleProvider);
    }
}

TEST_CASE("Every World activation starts from its own values and keeps only Project ones", "[render-logic]")
{
    const UniquePtr<PlayerRenderLogic> first = EnterWorld(NATIVE, { .Generation = 1 });
    CHECK(GetCount(*first, "frames") == 0);
    Present(*first, 4);
    CHECK(GetCount(*first, "frames") == 4);
    CHECK(GetCount(*first, "total") == 4);

    // A second World shares the graph. Only the project total crosses.
    const UniquePtr<PlayerRenderLogic> second = EnterWorld(NATIVE, { .Generation = 2 }, first.Get());
    CHECK(GetCount(*second, "frames") == 0);
    CHECK(GetCount(*second, "total") == 4);
    Present(*second, 1);
    CHECK(GetCount(*first, "frames") == 4);

    // Returning to the first World is a new activation, not its old state.
    const UniquePtr<PlayerRenderLogic> returned = EnterWorld(NATIVE, { .Generation = 3 }, second.Get());
    CHECK(GetCount(*returned, "frames") == 0);
    CHECK(GetCount(*returned, "total") == 5);

    // A private capture starts from defaults and changes nothing outside itself.
    const UniquePtr<PlayerRenderLogic> capture = EnterWorld(NATIVE, { .Generation = 3, .Capture = 1 });
    Present(*capture, 1);
    CHECK(GetCount(*capture, "total") == 1);
    CHECK(GetCount(*returned, "total") == 5);
}

TEST_CASE("A skipped presentation repeats its render and a failure keeps the last value", "[render-logic]")
{
    const UniquePtr<PlayerRenderLogic> logic = EnterWorld(NATIVE, {});
    logic->BeginRender(RENDER_LOGIC_CAMERA, RUNNING);
    logic->BeginRender(RENDER_LOGIC_CAMERA, RUNNING);
    CHECK(GetCount(*logic, "frames") == 1);
    CHECK(logic->HasPresentedRender() == false);
    logic->FinishRender(~uint64{0});
    CHECK(GetCount(*logic, "frames") == 1);
    logic->OnPresented();
    CHECK(logic->HasPresentedRender() == true);
    logic->FinishRender(0);
    CHECK(logic->HasPresentedRender() == false);
    CHECK(GetCount(*logic, "steady") == 1);
    Present(*logic, 1);
    CHECK(GetCount(*logic, "steady") == 2);
    Present(*logic, 1);
    CHECK(GetCount(*logic, "frames") == 3);
    CHECK(GetCount(*logic, "steady") == 2);
    Present(*logic, 1);
    CHECK(GetCount(*logic, "steady") == 4);
}

TEST_CASE("Development reports name their operation and value", "[render-logic]")
{
    const UniquePtr<PlayerRenderLogic> logic = EnterWorld(NATIVE, {});
    Reports reports;
    logic->SetText(&reports);
    Present(*logic, 1);
    CHECK(reports.Count == 1);
    CHECK(reports.LastValue == 1);
    CHECK(reports.IsScript == false);
    CHECK(reports.IsNamed == true);
    logic->SetText(nullptr);
    Present(*logic, 1);
    CHECK(reports.Count == 1);
}

#if defined(LUDUS_PLAYER_RENDER_SCRIPTS)
namespace
{
/// Present one frame whose required reader sees the given red mean, and return the exposure that frame used.
float64 PresentMeasured(PlayerRenderLogic& inoutLogic, float64 mean, bool isReady = true)
{
    inoutLogic.BeginRender(RENDER_LOGIC_CAMERA, RUNNING);
    const float64 exposure = inoutLogic.GetInput(inoutLogic.GetPayload().GetWrites()[0]);
    inoutLogic.OnPresented();
    const foundation::BorrowedView<const RenderLogicOperation> operations = inoutLogic.GetPayload().GetOperations();
    uint64 due = 0;
    for (uint32 position = 0; position < operations.GetSize(); ++position)
    {
        if (operations[position].Cadence != RenderLogicCadence::EveryRender)
        {
            continue;
        }
        RenderLogicResult result{ .Count = static_cast<uint32>(operations[position].Fields.GetSize()) };
        result.Values[0] = mean;
        result.IsReady = isReady;
        inoutLogic.SetResult(position, result);
        due |= uint64{1} << position;
    }
    inoutLogic.FinishRender(due);
    return exposure;
}
} // namespace

TEST_CASE("Development and shipping scripts drive the same exposure from the last result", "[render-logic]")
{
    const UniquePtr<PlayerRenderLogic> development = EnterWorld("development.lurlogic", {});
    const UniquePtr<PlayerRenderLogic> shipping = EnterWorld("shipping.lurlogic", {});
    CHECK(development->GetPayload().GetOperations().GetSize() == 3);
    CHECK(shipping->GetPayload().GetOperations().GetSize() == 2);
    Reports developmentText;
    Reports shippingText;
    development->SetText(&developmentText);
    shipping->SetText(&shippingText);
    struct Frame final
    {
        float64 Mean = 0;
        bool IsReady = true;
        float64 Exposure = 0;
    };
    // The authored default 0.5, then twice the previous mean. A missing result keeps the last one.
    const Frame frames[] = {{0.25, true, 1.5},
                            {0.75, true, 1.5},
                            {1.0, false, 2.5},
                            {0.125, true, 2.5},
                            {0, true, 1.25}};
    for (const Frame& frame : frames)
    {
        CHECK(PresentMeasured(*development, frame.Mean, frame.IsReady) == frame.Exposure);
        CHECK(PresentMeasured(*shipping, frame.Mean, frame.IsReady) == frame.Exposure);
    }
    CHECK(developmentText.Count != 0);
    CHECK(developmentText.IsScript == true);
    CHECK(shippingText.Count == 0);

    // A World switch resets the feedback.
    const UniquePtr<PlayerRenderLogic> next = EnterWorld("shipping.lurlogic", { .Generation = 2 }, shipping.Get());
    CHECK(PresentMeasured(*next, 0.25) == 1.5);
}
#endif
