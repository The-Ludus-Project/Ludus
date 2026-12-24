#pragma once

#include "player_render_logic_payload.h"
#include "player_render_script.h"

#include <ludus/foundation/containers/fixed_array.hpp>

#include <ludus/runtime/render_callbacks/registry.hpp>
#include <ludus/runtime/render_callbacks/session.hpp>

// Render scripts and C++ render callbacks of one World in a player (RS6). One instance serves one activation:
// a World switch builds another, so values, script state and pending results never cross. It needs no graphics
// device; player_render_results.h connects it to the World's graph. See
// docs/development/render-graph-authoring.md, "Run render scripts in a player".
namespace ludus::first_person
{
// Host changes since the last render, with the numbers of render_logic_cook.CHANGE_BITS.
inline constexpr foundation::uint32 RENDER_LOGIC_TIME = 1;
inline constexpr foundation::uint32 RENDER_LOGIC_CAMERA = 2;
inline constexpr foundation::uint32 RENDER_LOGIC_LIGHTS = 8;
inline constexpr foundation::uint32 RENDER_LOGIC_INSTANCES = 16;
inline constexpr foundation::uint32 RENDER_LOGIC_GEOMETRY = 32;

/// Code this player can run.
struct RenderLogicProviders final
{
    /// C++ callbacks linked into the player for one project plan.
    const runtime::render_callbacks::Registry* RegistryOrNull = nullptr;
    /// Identity of the paired Luau compiler as lowercase hex. Empty disables scripts.
    std::string_view ScriptProfile;
};

/// Whether an activation writes its values to the log, for comparing two players. See --trace-render-logic.
enum class RenderLogicTrace : foundation::uint8
{
    Off,
    On,
};

class PlayerRenderLogic final : private runtime::render_callbacks::Executor,
                                private runtime::render_callbacks::TraceSink
{
public:
    PlayerRenderLogic() noexcept = default;
    ~PlayerRenderLogic() noexcept;
    PlayerRenderLogic(const PlayerRenderLogic&) = delete;
    PlayerRenderLogic& operator=(const PlayerRenderLogic&) = delete;

    /// Decode a payload and check that this player can run every Required operation. Logs the operation and the
    /// repair on failure. A Development operation without a provider is reported and skipped.
    /// @pre The bytes match the content identity in the bound graph table, as PlayerGraphBindings::ReadLogic checks.
    /// The tables are range-checked here, but Luau runs its bytecode without validating it.
    [[nodiscard]] RenderLogicStatus Prepare(foundation::Array<foundation::uint8>&& bytes,
                                            const RenderLogicProviders& providers) noexcept;
    /// Start from default values and evaluate the activation and derived operations.
    /// @param previousOrNull The outgoing World's logic. Only compatible Project values are kept from it.
    /// @return Failed when a Required operation failed. The World must then not replace the outgoing one.
    [[nodiscard]] RenderLogicStatus Activate(const RenderLogicIdentity& identity,
                                             const PlayerRenderLogic* previousOrNull,
                                             RenderLogicTrace trace = RenderLogicTrace::Off) noexcept;
    [[nodiscard]] const RenderLogicPayload& GetPayload() const noexcept;
    /// Whether this player runs without the Development operation at a plan position.
    [[nodiscard]] bool IsSkipped(foundation::uint32 operation) const noexcept;
    /// Borrow a receiver for development reports until the next call. Ignored by a shipping payload.
    void SetText(RenderLogicText* textOrNull) noexcept;

    /// Run the operations before one render. While a prepared render was not presented yet, this only collects
    /// the changes and the elapsed time, so a skipped presentation repeats the same values.
    void BeginRender(foundation::uint32 changes, const RenderLogicTiming& timing) noexcept;
    /// The prepared render was presented. Its completion can now run.
    void OnPresented() noexcept;
    /// Whether a presented render waits for FinishRender.
    [[nodiscard]] bool HasPresentedRender() const noexcept;
    /// Supply the values an operation reads, before FinishRender. Without them a due reader fails.
    void SetResult(foundation::uint32 operation, const RenderLogicResult& result) noexcept;
    /// Run the due completion operations of the presented render and carry their results to the next one.
    /// @param operations Bit i selects the operation at plan position i.
    void FinishRender(foundation::uint64 operations) noexcept;
    /// Current value of a graph input. The write comes from GetPayload().GetWrites().
    [[nodiscard]] foundation::float64 GetInput(const RenderLogicWrite& write) const noexcept;

    /// Values and operation states, for tests.
    [[nodiscard]] const runtime::render_callbacks::Session& GetSession() const noexcept;

private:
    /// One operation's code and failure report.
    struct Unit final
    {
        PlayerRenderScript Script;
        RenderLogicResult Result;
        bool HasResult = false;
        bool IsSkipped = false;
        bool HasReportedFailure = false;
    };

    [[nodiscard]] bool Start(const runtime::render_callbacks::Request& request,
                             foundation::BorrowedView<foundation::uint8> outOutputs,
                             runtime::render_callbacks::Status& outStatus) noexcept override;
    void Stop(foundation::uint64 run) noexcept override;
    void Write(const runtime::render_callbacks::TraceRecord& record) noexcept override;

    [[nodiscard]] runtime::render_callbacks::Status
    evaluate(const runtime::render_callbacks::Request& request,
             foundation::BorrowedView<foundation::uint8> outOutputs) noexcept;
    [[nodiscard]] bool copyOutputs(foundation::uint32 operation,
                                   foundation::BorrowedView<foundation::uint8> outOutputs) const noexcept;
    void advance() noexcept;
    void reportFailures() noexcept;
    void writeTrace(std::string_view event) const noexcept;

    RenderLogicPayload mPayload;
    RenderLogicProviders mProviders;
    foundation::Array<foundation::UniquePtr<Unit>> mUnits;
    RenderLogicIdentity mIdentity;
    RenderLogicTiming mTiming;
    RenderLogicTiming mSkippedTiming;
    RenderLogicText* mTextOrNull = nullptr;
    foundation::uint32 mActiveOperation = 0;
    foundation::uint32 mActiveReports = 0;
    foundation::uint32 mChanges = 0;
    foundation::uint64 mRenders = 0;
    bool mIsPrepared = false;
    bool mHasPresented = false;
    RenderLogicTrace mTrace = RenderLogicTrace::Off;
    // Declared last: it calls Stop on this executor while it is destroyed.
    runtime::render_callbacks::Session mSession;
};
} // namespace ludus::first_person
