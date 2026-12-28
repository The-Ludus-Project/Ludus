#pragma once

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/base/pointer.hpp>

#include <ludus/content/procedural/biome/habitat_plan.h>
#include <ludus/content/procedural/climate/climate_profile.h>
#include <ludus/content/procedural/core/generation_bytes.h>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>

namespace ludus::gameplay::wildlife
{
namespace procedural = content::procedural;
using foundation::uint32;
using foundation::uint64;
using foundation::usize;

/// Hard limit on resident identities, including sleeping and retired animals, per regional session.
inline constexpr usize MAX_WILDLIFE_MEMBERS = 64;

/// One region's EG5 calendar. Map profile seasons explicitly because their authored names are free text.
struct RegionalCalendar final
{
    /// In profile order, including repeated habitat seasons if needed. Borrowed during mounting only.
    foundation::BorrowedView<const procedural::BiomeSeason> Seasons;
    uint32 StartSeason = 0; ///< EG5 ClimateGenerationParameters::StartSeason.
    uint32 SeasonTicks = 0; ///< EG5 ClimateGenerationParameters::SeasonTicks.
    uint32 DayTicks = 0;    ///< Fixed ticks from one dawn to the next, starting at tick zero.
    uint32 LightTicks = 0;  ///< Ticks of daylight from dawn, positive and less than DayTicks.
};

/// Desired counts by BiomeSeason for one entry in HabitatPlan::GetSpecies().
struct PopulationPolicy final
{
    /// Counts above the plan's site, group or species limits are clipped. Zero suspends the whole population.
    foundation::StaticArray<uint32, procedural::BIOME_SEASON_COUNT> Counts{};
    uint32 StepsPerEdge = 1;  ///< Positive movement updates per planning edge, including diagonal edges.
    bool IsNocturnal = false; ///< Whether to travel at night instead of by day.
};

/// Stable individual within this regional plan. Use both fields for game-owned encounter records.
struct IndividualId final
{
    uint64 Refuge = 0;  ///< HabitatSite::Key of the home refuge.
    uint32 Ordinal = 0; ///< Zero-based within the refuge.
    /// Whether both fields match.
    [[nodiscard]] bool operator==(const IndividualId&) const noexcept = default;
};

/// Read-only observation at a completed tick. Retirement preserves identity, progress and the encounter latch.
struct Individual final
{
    IndividualId Id{};                         ///< Persistent identity.
    usize Species = 0;                         ///< Index into HabitatPlan::GetSpecies().
    procedural::HabitatPoint PositionMetres{}; ///< Horizontal World position, even while suspended.
    bool IsPresent = false;                    ///< Passed placement collision and within the current cap.
    bool IsActive = false;                     ///< Present during its activity period.
    bool IsBlocked = false;    ///< Last attempted placement or movement was obstructed, or no route was available.
    bool HasEncounter = false; ///< The game consumed this individual's one-shot encounter.
};

/// Check the complete swept segment in World X/Z metres, including zero-length placement and re-entry queries.
/// Resolve ground height and body shape in the game. Return false on collision or unavailable geometry.
/// Called synchronously on the simulation thread. Do not mutate the session from this callback.
using CanTraverse = bool (*)(void* contextOrNull, const Individual& animal, procedural::HabitatPoint target) noexcept;

/// One submission to the regional clock.
struct PopulationTick final
{
    uint64 Tick = 0;  ///< Absolute fixed tick immediately following the last completed tick.
    usize Budget = 0; ///< Maximum number of placement and movement queries combined.
};

/// Work and occupancy after one completed tick.
struct PopulationTrace final
{
    uint64 Tick = 0;                                                  ///< Absolute regional tick.
    procedural::BiomeSeason Season = procedural::BiomeSeason::Spring; ///< Current mapped season.
    bool IsDay = false;                                               ///< Whether the regional clock is in daylight.
    usize Active = 0;                                                 ///< Present animals in their activity period.
    usize Updated = 0;  ///< Placement or movement queries issued this tick.
    usize Deferred = 0; ///< Eligible queries held for lack of budget.
};

/// Fixed-tick wildlife for one regional habitat plan. Single simulation thread. No allocation during advances.
class Population final
{
public:
    /// Construct an unmounted population.
    Population() noexcept;
    /// Release all agents and outstanding actions.
    ~Population() noexcept;

    /// Start or restart at a completed tick. Keep plan alive and unchanged until replacement or destruction.
    /// Policies are copied in species order. Returns false on invalid inputs, more than MAX_WILDLIFE_MEMBERS
    /// after habitat clipping, or allocation failure. Failure preserves the old session.
    [[nodiscard]] bool TryStart(const procedural::HabitatPlan& plan,
                                RegionalCalendar calendar,
                                foundation::BorrowedView<const PopulationPolicy> policies,
                                uint64 completedTick = 0) noexcept;

    /// Whether the population has accepted a plan, including an empty plan.
    [[nodiscard]] LUDUS_INLINE bool IsStarted() const noexcept
    {
        return mStateOrNull.Get() != nullptr;
    }

    /// Advance exactly one consecutive tick. At most budget animals attempt placement or one collision-checked
    /// step. Zero still applies the calendar and suspensions. Reject a missing query or wrong tick unchanged.
    [[nodiscard]] bool
    TryAdvance(PopulationTick input, CanTraverse canTraverseOrNull, void* contextOrNull = nullptr) noexcept;
    /// Last completed tick and work counts, or defaults before mounting.
    [[nodiscard]] PopulationTrace GetTrace() const noexcept;
    /// Session and allocated payload bytes, excluding allocator overhead, the borrowed plan and game storage.
    [[nodiscard]] usize GetReservedBytes() const noexcept;
    /// All identities, borrowed until the next mutation or destruction. Empty before mounting.
    [[nodiscard]] foundation::BorrowedView<const Individual> GetMembers() const noexcept;
    /// Change regional residency. Retirement immediately suspends an individual. Return queues collision
    /// validation at its saved position. False for an unknown identity.
    [[nodiscard]] bool TrySetRetired(IndividualId id, bool isRetired) noexcept;
    /// Consume once while present. The game decides the consequences and saves them with this session.
    [[nodiscard]] bool TryClaimEncounter(IndividualId id) noexcept;
    /// Write a versioned checkpoint, replacing outBytes only on success. False before mounting or on allocation
    /// failure.
    [[nodiscard]] bool TrySave(procedural::GenerationByteWriter& outBytes) const noexcept;
    /// Restore into a session started with the same plan, calendar and policies. Borrow bytes for the call.
    /// Reject incompatible or malformed records unchanged. Restore the game's collision world alongside this record.
    [[nodiscard]] bool TryRestore(foundation::BorrowedView<const foundation::uint8> bytes) noexcept;

private:
    struct State;
    foundation::UniquePtr<State> mStateOrNull;
};
} // namespace ludus::gameplay::wildlife
