#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>

#include <ludus/runtime/render_callbacks/session.hpp>

#include <string_view>

// The player's reader for one cooked render logic payload (RS6). scripts/python/ludus_tools/render_logic_cook.py
// writes it. The reader checks every range again and never trusts an index from the file. See
// docs/development/render-graph-authoring.md, "Run render scripts in a player".
namespace ludus::first_person
{
/// Why render logic cannot run. Every value other than Ready stops before a World is activated.
enum class RenderLogicStatus : foundation::uint8
{
    Ready,
    Damaged,            ///< The payload breaks its own layout.
    UnsupportedVersion, ///< Another format or version.
    Stale,              ///< Cooked for another graph artifact or flavor.
    MissingProvider,    ///< A Required operation needs a provider this player was built without.
    StaleProvider,      ///< The player's native registry or Luau profile differs from the cooked one.
    Capacity,           ///< Memory ran out while decoding or loading.
    Failed,             ///< A Required operation failed while the World was prepared.
};

/// A short, stable name of a status for diagnostics.
[[nodiscard]] std::string_view DescribeRenderLogicStatus(RenderLogicStatus status) noexcept;

inline constexpr foundation::usize RENDER_LOGIC_DIGEST_BYTES = 32;
/// Largest payload the cook writes (render_logic_cook.MAX_BYTES).
inline constexpr foundation::usize MAX_RENDER_LOGIC_BYTES = foundation::usize{16} * 1024 * 1024;
using RenderLogicDigest = foundation::StaticArray<foundation::uint8, RENDER_LOGIC_DIGEST_BYTES>;

/// Whose code evaluates an operation.
enum class RenderLogicProvider : foundation::uint8
{
    Luau,
    Native,
};

/// When a Completion operation runs. Every other operation is Phase.
enum class RenderLogicCadence : foundation::uint8
{
    Phase,
    EveryRender,
    AfterAccumulation,
    OnDemand,
};

/// Graph input that receives a value.
enum class RenderLogicInput : foundation::uint8
{
    Exposure,
    Samples,
};

/// One value slot published to a graph pass.
struct RenderLogicWrite final
{
    foundation::uint32 Slot = 0;
    foundation::uint32 Pass = 0;
    RenderLogicInput Input = RenderLogicInput::Exposure;
};

/// Storage a result copy reads.
enum class RenderLogicSource : foundation::uint8
{
    Export,
    Buffer,
};

/// One GPU copy of a Completion operation. Width and Height apply to Export, Offset and Size to Buffer.
struct RenderLogicRead final
{
    RenderLogicSource Source = RenderLogicSource::Export;
    foundation::uint32 Resource = 0;
    foundation::uint32 Offset = 0;
    foundation::uint32 Size = 0;
    foundation::uint32 Width = 0;
    foundation::uint32 Height = 0;
};

/// Element type of a result value.
enum class RenderLogicElement : foundation::uint8
{
    Float32,
    UInt32,
    Int32,
    Unorm8,
};

/// One result value: an element, or the sum of Count elements over Divisor.
struct RenderLogicField final
{
    foundation::uint32 Source = 0;
    RenderLogicElement Element = RenderLogicElement::Float32;
    bool IsSum = false;
    foundation::uint32 Offset = 0;
    foundation::uint32 Stride = 0;
    foundation::uint32 Count = 1;
    foundation::uint32 Divisor = 1;
};

/// One operation at its schedule position. Views borrow the payload.
struct RenderLogicOperation final
{
    std::string_view Id;     ///< Attachment ID.
    std::string_view Source; ///< Project source path; empty in a shipping payload.
    RenderLogicProvider Provider = RenderLogicProvider::Luau;
    bool IsDevelopment = false;
    RenderLogicCadence Cadence = RenderLogicCadence::Phase;
    foundation::uint32 Interval = 1;
    foundation::BorrowedView<const foundation::uint8> Bytecode;
    foundation::BorrowedView<const RenderLogicWrite> Writes;
    foundation::BorrowedView<const RenderLogicRead> Reads;
    foundation::BorrowedView<const RenderLogicField> Fields;
};

/// Decoded, range-checked tables of one payload. Owns its bytes; every view stays valid until the next Decode,
/// a move or destruction.
class RenderLogicPayload final
{
public:
    /// Take the payload bytes and decode them. Failure leaves the payload empty.
    [[nodiscard]] RenderLogicStatus Decode(foundation::Array<foundation::uint8>&& bytes) noexcept;
    /// Tables for a render_callbacks::Session, which checks their relations again on Activate.
    [[nodiscard]] runtime::render_callbacks::SessionPlan GetPlan() const noexcept;
    [[nodiscard]] foundation::BorrowedView<const RenderLogicOperation> GetOperations() const noexcept;
    /// Every graph input the operations write.
    [[nodiscard]] foundation::BorrowedView<const RenderLogicWrite> GetWrites() const noexcept;
    /// Host changes that can move a channel, as RENDER_LOGIC_* bits; one per schedule channel.
    [[nodiscard]] foundation::BorrowedView<const foundation::uint32> GetChangeMasks() const noexcept;
    /// One bit per slot whose value a World switch keeps.
    [[nodiscard]] foundation::uint64 GetProjectSlots() const noexcept;
    /// Project variable ID, empty in a shipping payload.
    [[nodiscard]] std::string_view GetSlotName(foundation::uint32 slot) const noexcept;
    [[nodiscard]] bool IsShipping() const noexcept;
    /// Digest of the runtime graph the payload was cooked with.
    [[nodiscard]] const RenderLogicDigest& GetArtifact() const noexcept;
    /// Digest of the plan a native registry must state; zero without native operations.
    [[nodiscard]] const RenderLogicDigest& GetRegistry() const noexcept;
    /// Identity of the paired Luau compiler; zero without bytecode.
    [[nodiscard]] const RenderLogicDigest& GetScriptProfile() const noexcept;

private:
    [[nodiscard]] RenderLogicStatus decode() noexcept;

    foundation::Array<foundation::uint8> mBytes;
    foundation::Array<runtime::render_callbacks::SlotPlan> mSlots;
    foundation::Array<std::string_view> mSlotNames;
    foundation::Array<runtime::render_callbacks::LayoutNode> mNodes;
    foundation::Array<foundation::uint32> mChannelSlots;
    foundation::Array<foundation::uint32> mChangeMasks;
    foundation::Array<foundation::uint32> mReferences;
    foundation::Array<foundation::uint32> mDependentStart;
    foundation::Array<foundation::uint32> mDependents;
    foundation::Array<foundation::uint32> mSlotReferences;
    foundation::Array<runtime::variables::Operation> mSchedule;
    foundation::Array<runtime::render_callbacks::OperationPlan> mOperationPlans;
    foundation::Array<RenderLogicOperation> mOperations;
    foundation::Array<RenderLogicWrite> mWrites;
    foundation::Array<RenderLogicRead> mReads;
    foundation::Array<RenderLogicField> mFields;
    foundation::BorrowedView<const foundation::uint8> mDefaults;
    foundation::BorrowedView<const foundation::uint8> mBounds;
    RenderLogicDigest mArtifact{};
    RenderLogicDigest mRegistry{};
    RenderLogicDigest mScriptProfile{};
    foundation::uint64 mProjectSlots = 0;
    bool mIsShipping = false;
};
} // namespace ludus::first_person
