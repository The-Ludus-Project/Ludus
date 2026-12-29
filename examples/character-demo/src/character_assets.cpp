#include "character_assets.h"

#include <ludus/content/procedural/core/generation_cache.h>
#include <ludus/foundation/logging/log_format.hpp>

namespace ludus::character_demo
{
namespace
{
using foundation::BorrowedView;
using foundation::uint8;
namespace character = content::procedural;

constexpr foundation::logging::LogCategory CHARACTER_LOG{"Character"};
/// Body, weight, skeleton, binding and definition stages.
constexpr usize RIG_STAGE_COUNT = 6;
constexpr character::GenerationCacheLimits CACHE_LIMITS{RIG_STAGE_COUNT, usize{1} << 20U};
constexpr foundation::StaticArray<std::string_view, MOTION_COUNT> MOTION_PATHS{{
    "motions/idle.json",
    "motions/walk.json",
    "motions/run.json",
    "motions/run.json",
    "motions/carry.json",
    "motions/aim.json",
    "motions/reach.json",
}};

BorrowedView<const uint8> Borrow(const content::Bytes& bytes) noexcept
{
    return {bytes.Data().data(), bytes.Data().size()};
}

bool TryRead(std::string_view directory, std::string_view path, usize limit, content::Bytes& outBytes) noexcept
{
    if (content::ReadFile(directory, path, limit, outBytes) == content::Status::Ok)
    {
        return true;
    }
    LUDUS_LOG_ERROR(CHARACTER_LOG,
                    "Cannot read {}/{} (up to {} bytes). Pass --assets with a copy of the neutral-human directory.",
                    directory,
                    path,
                    limit);
    return false;
}

bool TryCookRig(std::string_view directory, std::string_view recipePath, character::HumanRig& outRig) noexcept
{
    content::Bytes family;
    content::Bytes mesh;
    content::Bytes body;
    content::Bytes targets;
    content::Bytes recipe;
    content::Bytes rig;
    content::Bytes skin;
    if (TryRead(directory, "family.json", character::MAX_HUMAN_MANIFEST_BYTES, family) == false ||
        TryRead(directory, "mesh.json", character::MAX_HUMAN_MESH_BYTES, mesh) == false ||
        TryRead(directory, "body.json", character::MAX_HUMAN_BODY_BYTES, body) == false ||
        TryRead(directory, "targets.json", character::MAX_HUMAN_TARGETS_BYTES, targets) == false ||
        TryRead(directory, recipePath, character::MAX_HUMAN_RECIPE_BYTES, recipe) == false ||
        TryRead(directory, "rig.json", character::MAX_HUMAN_RIG_BYTES, rig) == false ||
        TryRead(directory, "rig-skin.json", character::MAX_HUMAN_SKIN_BYTES, skin) == false)
    {
        return false;
    }
    character::MemoryGenerationCacheStore store(CACHE_LIMITS);
    character::GenerationCoordinator coordinator(store);
    character::GenerationTrace trace(RIG_STAGE_COUNT);
    character::HumanRigReport report;
    const character::HumanRigInputs inputs
    {
        .Body =
        {
            .Family = Borrow(family),
            .Mesh = Borrow(mesh),
            .Body = Borrow(body),
            .Targets = Borrow(targets),
            .Recipe = Borrow(recipe),
        },
        .Rig = Borrow(rig),
        .Skin = Borrow(skin),
    };
    const character::GenerationStatus status = character::TryCookHumanRig(inputs, coordinator, trace, outRig, report);
    if (status == character::GenerationStatus::Success)
    {
        return true;
    }
    LUDUS_LOG_ERROR(
        CHARACTER_LOG,
        "The rig cook rejected {} (status {}, issue {}, subject '{}'). Run ludus_inspect_human with --rig on "
        "the same directory for the repair.",
        recipePath,
        static_cast<uint32>(status),
        static_cast<uint32>(report.Issue),
        report.Subject.View());
    return false;
}
} // namespace

bool TryLoadCharacter(std::string_view directory, std::string_view recipe, CharacterAssets& outAssets) noexcept
{
    CharacterAssets assets;
    if (TryCookRig(directory, recipe, assets.Rig) == false || assets.Clips.TryEnsureCapacity(MOTION_COUNT) == false)
    {
        return false;
    }
    for (usize i = 0; i < MOTION_COUNT; ++i)
    {
        content::Bytes document;
        if (TryRead(directory, MOTION_PATHS[i], character::MAX_HUMAN_MOTION_BYTES, document) == false)
        {
            return false;
        }
        character::HumanClip clip;
        character::HumanClipOutcome outcome = character::HumanClipOutcome::Reused;
        character::HumanMotionReport report;
        const character::GenerationStatus status =
            character::TryCookHumanClip(Borrow(document), assets.Rig, clip, outcome, report);
        if (status != character::GenerationStatus::Success || assets.Clips.TryAdd(foundation::Move(clip.Clip)) == false)
        {
            LUDUS_LOG_ERROR(CHARACTER_LOG,
                            "Motion {} does not fit the rig (status {}, issue {}, subject '{}'). Regenerate it with "
                            "generate_rig.py.",
                            MOTION_PATHS[i],
                            static_cast<uint32>(status),
                            static_cast<uint32>(report.Issue),
                            report.Subject.View());
            return false;
        }
        assets.Contacts[i] = foundation::Move(clip.Contacts);
    }
    outAssets = foundation::Move(assets);
    return true;
}
} // namespace ludus::character_demo
