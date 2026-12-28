#include "internal/level.h"

#include <ludus/foundation/base/parse_number.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/identity/uuid.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/parsing/json.hpp>

#include <limits>

namespace ludus::world_demo
{
namespace
{
using foundation::identity::Uuid;
using foundation::parsing::JsonValue;
/// Envelope version whose entities carry only scoped string IDs.
constexpr uint64 WORLD_VERSION_SCOPED_IDS = 1;
/// Envelope version with a document UUID, per-entity UUIDs and labels, and UUID entity references
/// (docs/architecture/object-handles-uuid.md#stage-3-uuid-authoring-records).
constexpr uint64 WORLD_VERSION_UUID_RECORDS = 2;
/// Most authoring entities in one World: actors, collision boxes and the settings entity.
constexpr usize MAX_WORLD_ENTITIES = 49;
/// Largest magnitude of a number read from a World level document.
constexpr float64 MAX_LEVEL_NUMBER = 100000.0;
/// JSON values the entities of one World may use.
constexpr usize MAX_WORLD_ENTITY_VALUES = 4096;
/// Members of one saved scatter placement: layer, candidate, cell X and Y, position X and Y, variant, rotation, scale.
constexpr usize SCATTER_RECORD_PLACEMENT_MEMBERS = 9;
/// JSON values the `scatter_generation` member may add: each placement object and its members, plus the record's
/// own objects, arrays and scalars.
constexpr usize MAX_SCATTER_GENERATION_VALUES =
    ((MAX_ROOM_SCATTER_OVERRIDES + MAX_ROOM_PLACEMENTS) * (SCATTER_RECORD_PLACEMENT_MEMBERS + 1)) + 16;
/// Largest array of one World: its entities or a scatter record's placements.
constexpr usize MAX_WORLD_ARRAY_ELEMENTS =
    MAX_ROOM_PLACEMENTS > MAX_ROOM_SCATTER_OVERRIDES ? MAX_ROOM_PLACEMENTS : MAX_ROOM_SCATTER_OVERRIDES;
static_assert(MAX_WORLD_ARRAY_ELEMENTS >= MAX_WORLD_ENTITIES);
/// Hexadecimal digits of a saved generation digest.
constexpr usize DIGEST_HEX_DIGITS = content::procedural::GENERATION_DIGEST_BYTES * 2;
/// Bits of one hexadecimal digit.
constexpr uint32 HEX_DIGIT_BITS = 4;
/// Value of the hexadecimal digit `a`.
constexpr uint8 HEX_DIGIT_TEN = 10;
/// Largest rotation of a saved placement, in 1/65536 turns.
constexpr uint64 MAX_SCATTER_ROTATION = 65535;
bool IdentityValue(JsonValue value, Uuid& output) noexcept
{
    std::string_view text;
    return value.String(text) == true &&
           foundation::identity::TryParseUuid(text.data(),
                                              text.size(),
                                              foundation::identity::UuidPolicy::RequireVersion4,
                                              output) == foundation::identity::UuidStatus::Success;
}
bool NameValue(JsonValue value, Name& output, bool empty = false) noexcept
{
    std::string_view text;
    if (value.String(text) == false || text.size() >= sizeof(output.Text) || (empty == false && text.empty()))
    {
        return false;
    }
    for (usize i = 0; i < text.size(); ++i)
    {
        const auto ch = text[i];
        if ((ch < 'a' || ch > 'z') && (ch < '0' || ch > '9') && ch != '-')
        {
            return false;
        }
        output.Text[i] = ch;
    }
    return true;
}
bool Number(JsonValue value, float32& output) noexcept
{
    float64 number = 0;
    if (value.Number(number) == false || foundation::math::IsFinite(number) == false || number < -MAX_LEVEL_NUMBER ||
        number > MAX_LEVEL_NUMBER)
    {
        return false;
    }
    output = static_cast<float32>(number);
    return true;
}
bool Transform(JsonValue value, Recipe& recipe) noexcept
{
    return value.Fields({"x", "y", "rotation", "scale_x", "scale_y"}) && Number(value.Get("x"), recipe.Position.X) &&
           Number(value.Get("y"), recipe.Position.Y) && Number(value.Get("rotation"), recipe.Rotation) &&
           Number(value.Get("scale_x"), recipe.Scale.X) && Number(value.Get("scale_y"), recipe.Scale.Y);
}
// A version-2 enemy names its target by UUID in `outTarget`; version 1 names it by ID in `recipe`.
bool Actor(JsonValue value, Recipe& recipe, bool enemy, bool hasUuidReferences, Uuid& outTarget) noexcept
{
    uint64 health = 0;
    const JsonValue target = value.Get("target");
    const bool isTargetRead = enemy == false || (hasUuidReferences == true ? IdentityValue(target, outTarget)
                                                                           : NameValue(target, recipe.Target));
    if ((enemy == true ? value.Fields({"speed", "health", "sprite", "target"})
                       : value.Fields({"speed", "health", "sprite"})) == false ||
        Number(value.Get("speed"), recipe.Speed) == false || value.Get("health").Integer(health) == false ||
        health > 100000 || NameValue(value.Get("sprite"), recipe.Sprite) == false || isTargetRead == false)
    {
        return false;
    }
    recipe.Type = enemy ? Kind::Enemy : Kind::Player;
    recipe.Health = static_cast<uint32>(health);
    return true;
}
/// Read an unsigned integer member within [minimum, maximum].
bool BoundedInteger(JsonValue value, uint64 minimum, uint64 maximum, uint64& outValue) noexcept
{
    uint64 number = 0;
    if (value.Integer(number) == false || number < minimum || number > maximum)
    {
        return false;
    }
    outValue = number;
    return true;
}
/// Read a signed integer member within [minimum, maximum].
bool BoundedSignedInteger(JsonValue value, int64 minimum, int64 maximum, int64& outValue) noexcept
{
    int64 number = 0;
    if (value.SignedInteger(number) == false || number < minimum || number > maximum)
    {
        return false;
    }
    outValue = number;
    return true;
}
/// One saved scatter placement or override; its identity's room stays zero.
bool ScatterRecordPlacement(JsonValue value, content::procedural::ScatterPlacement& outPlacement) noexcept
{
    constexpr int64 CELL_FIRST = -32768;
    constexpr int64 CELL_LAST = 32767;
    uint64 layer = 0;
    uint64 candidate = 0;
    int64 cellX = 0;
    int64 cellY = 0;
    int64 x = 0;
    int64 y = 0;
    uint64 variant = 0;
    uint64 rotation = 0;
    uint64 scale = 0;
    if (value.Fields({"layer", "candidate", "cell_x", "cell_y", "x", "y", "variant", "rotation", "scale"}) == false ||
        BoundedInteger(value.Get("layer"), 0, MAX_SCATTER_LAYER_ID, layer) == false ||
        BoundedInteger(value.Get("candidate"), 0, MAX_ROOM_SCATTER_CANDIDATES_PER_CELL - 1, candidate) == false ||
        BoundedSignedInteger(value.Get("cell_x"), CELL_FIRST, CELL_LAST, cellX) == false ||
        BoundedSignedInteger(value.Get("cell_y"), CELL_FIRST, CELL_LAST, cellY) == false ||
        BoundedSignedInteger(value.Get("x"), -MAX_SCATTER_LATTICE_MAGNITUDE, MAX_SCATTER_LATTICE_MAGNITUDE, x) ==
            false ||
        BoundedSignedInteger(value.Get("y"), -MAX_SCATTER_LATTICE_MAGNITUDE, MAX_SCATTER_LATTICE_MAGNITUDE, y) ==
            false ||
        BoundedInteger(value.Get("variant"), 0, MAX_ROOM_SCATTER_VARIANTS - 1, variant) == false ||
        BoundedInteger(value.Get("rotation"), 0, MAX_SCATTER_ROTATION, rotation) == false ||
        BoundedInteger(value.Get("scale"), 1, MAX_SCATTER_UINT16_FIELD, scale) == false)
    {
        return false;
    }
    content::procedural::ScatterPlacement placement;
    placement.Identity.Layer = static_cast<uint8>(layer);
    placement.Identity.Candidate = static_cast<uint8>(candidate);
    placement.Identity.CellX = static_cast<int16>(cellX);
    placement.Identity.CellY = static_cast<int16>(cellY);
    placement.LatticeX = static_cast<int32>(x);
    placement.LatticeY = static_cast<int32>(y);
    placement.Variant = static_cast<uint32>(variant);
    placement.Rotation = static_cast<uint16>(rotation);
    placement.Scale = static_cast<uint16>(scale);
    outPlacement = placement;
    return true;
}
/// A digest saved as lowercase hexadecimal, most significant digit of each byte first.
bool DigestValue(JsonValue value, content::procedural::GenerationDigest& outDigest) noexcept
{
    std::string_view text;
    if (value.String(text) == false || text.size() != DIGEST_HEX_DIGITS)
    {
        return false;
    }
    content::procedural::GenerationDigest digest;
    for (usize i = 0; i < DIGEST_HEX_DIGITS; ++i)
    {
        const char digit = text[i];
        uint8 nibble = 0;
        if (digit >= '0' && digit <= '9')
        {
            nibble = static_cast<uint8>(digit - '0');
        }
        else if (digit >= 'a' && digit <= 'f')
        {
            nibble = static_cast<uint8>(HEX_DIGIT_TEN + (digit - 'a'));
        }
        else
        {
            return false;
        }
        const usize byte = i / 2;
        const uint32 shift = i % 2 == 0 ? HEX_DIGIT_BITS : 0;
        digest.Data[byte] = static_cast<uint8>(digest.Data[byte] | (static_cast<uint32>(nibble) << shift));
    }
    outDigest = digest;
    return true;
}
/// A saved placement list of at most `capacity` entries.
bool ScatterRecordPlacements(JsonValue value,
                             content::procedural::ScatterPlacement* outPlacements,
                             usize capacity,
                             usize& outCount) noexcept
{
    if (value.Array() == false || value.Count() > capacity)
    {
        return false;
    }
    for (usize i = 0; i < value.Count(); ++i)
    {
        if (ScatterRecordPlacement(value.At(i), outPlacements[i]) == false)
        {
            return false;
        }
    }
    outCount = value.Count();
    return true;
}
/// The `scatter_generation` World member: version, overrides and the optional accepted manifest.
bool ScatterGeneration(JsonValue value, RoomScatterGeneration& outRecord) noexcept
{
    uint64 version = 0;
    const JsonValue accepted = value.Get("accepted");
    const bool hasAccepted = accepted.Valid();
    if ((hasAccepted == true ? value.Fields({"version", "overrides", "accepted"})
                             : value.Fields({"version", "overrides"})) == false ||
        value.Get("version").Integer(version) == false || version != SCATTER_GENERATION_RECORD_VERSION ||
        ScatterRecordPlacements(value.Get("overrides"),
                                outRecord.Overrides,
                                MAX_ROOM_SCATTER_OVERRIDES,
                                outRecord.OverrideCount) == false)
    {
        return false;
    }
    outRecord.HasAccepted = hasAccepted;
    return hasAccepted == false || (accepted.Fields({"input", "digest", "placements"}) == true &&
                                    DigestValue(accepted.Get("input"), outRecord.Input) == true &&
                                    DigestValue(accepted.Get("digest"), outRecord.Digest) == true &&
                                    ScatterRecordPlacements(accepted.Get("placements"),
                                                            outRecord.Placements,
                                                            MAX_ROOM_PLACEMENTS,
                                                            outRecord.PlacementCount) == true);
}
/// The room-level `scatter` component: lattice conversion, region and keep-out margin.
bool Scatter(JsonValue value, RoomScatter& outScatter) noexcept
{
    uint64 units = 0;
    if (value.Fields({"units_per_metre", "min_x", "min_y", "max_x", "max_y", "keep_out_margin"}) == false ||
        BoundedInteger(value.Get("units_per_metre"), 1, MAX_SCATTER_UNITS_PER_METRE, units) == false ||
        Number(value.Get("min_x"), outScatter.Minimum.X) == false ||
        Number(value.Get("min_y"), outScatter.Minimum.Y) == false ||
        Number(value.Get("max_x"), outScatter.Maximum.X) == false ||
        Number(value.Get("max_y"), outScatter.Maximum.Y) == false ||
        Number(value.Get("keep_out_margin"), outScatter.KeepOutMargin) == false)
    {
        return false;
    }
    outScatter.UnitsPerMetre = static_cast<uint32>(units);
    return true;
}
/// A `scatter_layer` component: stable ID, cells, candidates and scale range.
bool ScatterLayer(JsonValue value, ScatterLayerRecipe& outLayer) noexcept
{
    uint64 id = 0;
    uint64 cellSize = 0;
    uint64 candidates = 0;
    uint64 minimumScale = 0;
    uint64 maximumScale = 0;
    // `harvestable` is optional so existing rooms stay valid; when present it extends the strict field set.
    bool isHarvestable = false;
    const bool hasHarvestable = value.Get("harvestable").Valid();
    const bool hasFields =
        hasHarvestable == true
            ? value.Fields({"layer", "cell_size", "candidates", "min_scale", "max_scale", "harvestable"})
            : value.Fields({"layer", "cell_size", "candidates", "min_scale", "max_scale"});
    if (hasFields == false || BoundedInteger(value.Get("layer"), 0, MAX_SCATTER_LAYER_ID, id) == false ||
        BoundedInteger(value.Get("cell_size"), 1, MAX_SCATTER_UINT16_FIELD, cellSize) == false ||
        BoundedInteger(value.Get("candidates"), 1, MAX_ROOM_SCATTER_CANDIDATES_PER_CELL, candidates) == false ||
        BoundedInteger(value.Get("min_scale"), 1, MAX_SCATTER_UINT16_FIELD, minimumScale) == false ||
        BoundedInteger(value.Get("max_scale"), 1, MAX_SCATTER_UINT16_FIELD, maximumScale) == false ||
        (hasHarvestable == true && value.Get("harvestable").Boolean(isHarvestable) == false))
    {
        return false;
    }
    outLayer.Layer = static_cast<uint8>(id);
    outLayer.CellSize = static_cast<uint16>(cellSize);
    outLayer.Candidates = static_cast<uint16>(candidates);
    outLayer.MinimumScale = static_cast<uint16>(minimumScale);
    outLayer.MaximumScale = static_cast<uint16>(maximumScale);
    outLayer.IsHarvestable = isHarvestable;
    return true;
}
/// A `scatter_variant` component; `outLayer` is the stable ID of the layer it joins.
bool ScatterVariant(JsonValue value, ScatterVariantRecipe& outVariant, uint8& outLayer) noexcept
{
    uint64 layer = 0;
    uint64 radius = 0;
    const JsonValue weightValue = value.Get("regrow_weight");
    const bool hasWeight = weightValue.Valid();
    uint64 weight = 1;
    const bool hasFields =
        hasWeight == true
            ? value.Fields({"layer", "exclusion_radius", "half_x", "half_y", "red", "green", "blue", "regrow_weight"})
            : value.Fields({"layer", "exclusion_radius", "half_x", "half_y", "red", "green", "blue"});
    if (hasFields == false ||
        (hasWeight == true && BoundedInteger(weightValue, 0, std::numeric_limits<uint32>::max(), weight) == false) ||
        BoundedInteger(value.Get("layer"), 0, MAX_SCATTER_LAYER_ID, layer) == false ||
        BoundedInteger(value.Get("exclusion_radius"), 0, MAX_SCATTER_UINT16_FIELD, radius) == false ||
        Number(value.Get("half_x"), outVariant.HalfExtent.X) == false ||
        Number(value.Get("half_y"), outVariant.HalfExtent.Y) == false ||
        Number(value.Get("red"), outVariant.Color[0]) == false ||
        Number(value.Get("green"), outVariant.Color[1]) == false ||
        Number(value.Get("blue"), outVariant.Color[2]) == false)
    {
        return false;
    }
    outVariant.ExclusionRadius = static_cast<uint32>(radius);
    outVariant.RegrowWeight = static_cast<uint32>(weight);
    outVariant.HasRegrowWeight = hasWeight;
    outLayer = static_cast<uint8>(layer);
    return true;
}
/// A `sprite_pose` component: one frame slot and whether it is mirrored.
bool ReadSpritePose(JsonValue value, SpritePose& outPose) noexcept
{
    uint64 frame = 0;
    bool isMirrored = false;
    if (value.Fields({"frame", "mirrored"}) == false ||
        BoundedInteger(value.Get("frame"), 0, MAX_SPRITE_POSE_FRAME, frame) == false ||
        value.Get("mirrored").Boolean(isMirrored) == false)
    {
        return false;
    }
    outPose = { .IsPinned = true, .Frame = static_cast<uint32>(frame), .IsMirrored = isMirrored };
    return true;
}
/// A `sprite_atlas` component: a relative path with forward slashes that stays below the World file's directory.
bool ReadSpriteAtlasPath(JsonValue value, SpriteAtlasPath& outPath) noexcept
{
    std::string_view text;
    if (value.Fields({"file"}) == false || value.Get("file").String(text) == false || text.empty() == true ||
        text.size() >= SPRITE_ATLAS_PATH_CAPACITY_BYTES)
    {
        return false;
    }
    usize segment = 0;
    for (usize i = 0; i <= text.size(); ++i)
    {
        const char character = i == text.size() ? '/' : text[i];
        if (character == '\\' || character == ':' || static_cast<uint8>(character) < static_cast<uint8>(' '))
        {
            return false;
        }
        if (character == '/')
        {
            const std::string_view name = text.substr(segment, i - segment);
            if (name.empty() == true || name == "." || name == "..")
            {
                return false;
            }
            segment = i + 1;
        }
    }
    SpriteAtlasPath path;
    for (usize i = 0; i < text.size(); ++i)
    {
        path.Text[i] = text[i];
    }
    outPath = path;
    return true;
}
/// A variant read before every layer is known; attached to its layer after the entity loop.
struct PendingVariant final
{
    ScatterVariantRecipe Variant{};
    uint8 Layer = 0;
};
/// Most variants one World may author across its layers.
constexpr usize MAX_WORLD_SCATTER_VARIANTS = MAX_ROOM_SCATTER_LAYERS * MAX_ROOM_SCATTER_VARIANTS;
bool Settings(JsonValue value, Level& level) noexcept
{
    std::string_view seed;
    return value.Fields(
               {"id", "seed", "min_x", "min_y", "max_x", "max_y", "camera_x", "camera_y", "vertical_extent"}) &&
           NameValue(value.Get("id"), level.Id) && value.Get("seed").String(seed) &&
           ParseUint64(seed.data(), seed.size(), level.Seed) == NumberParseStatus::Success &&
           Number(value.Get("min_x"), level.Minimum.X) && Number(value.Get("min_y"), level.Minimum.Y) &&
           Number(value.Get("max_x"), level.Maximum.X) && Number(value.Get("max_y"), level.Maximum.Y) &&
           Number(value.Get("camera_x"), level.Camera.X) && Number(value.Get("camera_y"), level.Camera.Y) &&
           Number(value.Get("vertical_extent"), level.VerticalExtent);
}
} // namespace
LevelResult ReadWorldLevel(std::string_view source, Level& output) noexcept
{
    namespace parsing = foundation::parsing;
    parsing::JsonDocument document;
    parsing::ParseError error;
    parsing::JsonLimits limits;
    limits.MaxInputBytes = LEVEL_TEXT_CAPACITY_BYTES;
    limits.MaxArrayElements = MAX_WORLD_ARRAY_ELEMENTS;
    limits.MaxValues = MAX_WORLD_ENTITY_VALUES + MAX_SCATTER_GENERATION_VALUES;
    limits.MaxStringBytes = 128;
    if (source.size() > limits.MaxInputBytes)
    {
        return {LevelError::Capacity, 0};
    }
    if (document.Read(source, error, limits) != parsing::ParseStatus::Ok)
    {
        return {LevelError::Syntax, 0};
    }
    const auto root = document.Root();
    uint64 version = 0;
    std::string_view schema;
    const JsonValue entities = root.Get("entities");
    if (root.Get("version").Integer(version) == false ||
        (version != WORLD_VERSION_SCOPED_IDS && version != WORLD_VERSION_UUID_RECORDS))
    {
        return {LevelError::InvalidValue, 0};
    }
    // Version 2 adds a document UUID; each entity's version-1 `id` became its `label`, and `uuid` is its identity.
    const bool hasUuidRecords = version == WORLD_VERSION_UUID_RECORDS;
    const JsonValue scatterGeneration = root.Get("scatter_generation");
    const bool hasScatterGeneration = scatterGeneration.Valid();
    bool hasRootFields = false;
    if (hasUuidRecords == true)
    {
        hasRootFields = hasScatterGeneration == true
                            ? root.Fields({"version", "schema", "document", "entities", "scatter_generation"})
                            : root.Fields({"version", "schema", "document", "entities"});
    }
    else
    {
        hasRootFields = hasScatterGeneration == true
                            ? root.Fields({"version", "schema", "entities", "scatter_generation"})
                            : root.Fields({"version", "schema", "entities"});
    }
    if (hasRootFields == false || root.Get("schema").String(schema) == false || schema != "ludus.world-demo.v1" ||
        entities.Array() == false || entities.Count() > MAX_WORLD_ENTITIES)
    {
        return {LevelError::InvalidValue, 0};
    }
    Level candidate;
    if (hasScatterGeneration == true)
    {
        if (ScatterGeneration(scatterGeneration, candidate.ScatterGeneration) == false)
        {
            return {LevelError::InvalidValue, 0};
        }
        candidate.HasScatterGeneration = true;
    }
    if (hasUuidRecords == true && IdentityValue(root.Get("document"), candidate.Document.Value) == false)
    {
        return {LevelError::InvalidValue, 0};
    }
    bool settingsSeen = false;
    foundation::StaticArray<Name, MAX_WORLD_ENTITIES> ids{};
    foundation::StaticArray<Uuid, MAX_WORLD_ENTITIES> objects{};
    // Version-2 enemy targets, resolved to labels after every entity's UUID is known.
    foundation::StaticArray<Uuid, MAX_WORLD_ENTITIES> targets{};
    foundation::StaticArray<PendingVariant, MAX_WORLD_SCATTER_VARIANTS> variants{};
    usize variantCount = 0;
    const char* const idKey = hasUuidRecords == true ? "label" : "id";
    for (usize i = 0; i < entities.Count(); ++i)
    {
        const JsonValue entity = entities.At(i);
        std::string_view displayName;
        const JsonValue components = entity.Get("components");
        const bool hasEntityFields = hasUuidRecords == true ? entity.Fields({"uuid", "label", "name", "components"})
                                                            : entity.Fields({"id", "name", "components"});
        if (hasEntityFields == false || NameValue(entity.Get(idKey), ids[i]) == false ||
            entity.Get("name").String(displayName) == false || displayName.empty() == true ||
            components.Object() == false ||
            (hasUuidRecords == true && IdentityValue(entity.Get("uuid"), objects[i]) == false))
        {
            return {LevelError::InvalidValue, 0};
        }
        for (usize prior = 0; prior < i; ++prior)
        {
            if (ids[i] == ids[prior] || (hasUuidRecords == true && objects[i] == objects[prior]))
            {
                return {LevelError::DuplicateField, 0};
            }
        }
        if (components.Get("settings").Valid())
        {
            const JsonValue spriteAtlas = components.Get("sprite_atlas");
            const bool hasSpriteAtlas = spriteAtlas.Valid();
            const bool hasSettingsFields = hasSpriteAtlas == true ? components.Fields({"settings", "sprite_atlas"})
                                                                  : components.Fields({"settings"});
            if (settingsSeen == true || hasSettingsFields == false ||
                Settings(components.Get("settings"), candidate) == false ||
                (hasSpriteAtlas == true && ReadSpriteAtlasPath(spriteAtlas, candidate.SpriteAtlas) == false))
            {
                return {LevelError::InvalidValue, 0};
            }
            candidate.SettingsObject.Value = objects[i];
            settingsSeen = true;
        }
        else if (components.Get("collision").Valid())
        {
            if (candidate.CollisionCount == 16)
            {
                return {LevelError::Capacity, 0};
            }
            auto& box = candidate.Collision[candidate.CollisionCount++];
            const auto collision = components.Get("collision");
            box.Id = ids[i];
            box.Object.Value = objects[i];
            if (components.Fields({"collision"}) == false ||
                collision.Fields({"x", "y", "half_x", "half_y"}) == false ||
                Number(collision.Get("x"), box.Center.X) == false ||
                Number(collision.Get("y"), box.Center.Y) == false ||
                Number(collision.Get("half_x"), box.HalfExtent.X) == false ||
                Number(collision.Get("half_y"), box.HalfExtent.Y) == false)
            {
                return {LevelError::InvalidValue, 0};
            }
        }
        else if (components.Get("scatter").Valid())
        {
            if (candidate.HasScatter == true)
            {
                return {LevelError::DuplicateField, 0};
            }
            if (components.Fields({"scatter"}) == false ||
                Scatter(components.Get("scatter"), candidate.Scatter) == false)
            {
                return {LevelError::InvalidValue, 0};
            }
            candidate.HasScatter = true;
            candidate.Scatter.Id = ids[i];
            candidate.Scatter.Object.Value = objects[i];
        }
        else if (components.Get("scatter_layer").Valid())
        {
            if (candidate.Scatter.LayerCount == MAX_ROOM_SCATTER_LAYERS)
            {
                return {LevelError::Capacity, 0};
            }
            ScatterLayerRecipe& layer = candidate.Scatter.Layers[candidate.Scatter.LayerCount++];
            layer.Id = ids[i];
            layer.Object.Value = objects[i];
            if (components.Fields({"scatter_layer"}) == false ||
                ScatterLayer(components.Get("scatter_layer"), layer) == false)
            {
                return {LevelError::InvalidValue, 0};
            }
        }
        else if (components.Get("scatter_variant").Valid())
        {
            if (variantCount == MAX_WORLD_SCATTER_VARIANTS)
            {
                return {LevelError::Capacity, 0};
            }
            PendingVariant& pending = variants[variantCount++];
            pending.Variant.Id = ids[i];
            pending.Variant.Object.Value = objects[i];
            if (components.Fields({"scatter_variant"}) == false ||
                ScatterVariant(components.Get("scatter_variant"), pending.Variant, pending.Layer) == false)
            {
                return {LevelError::InvalidValue, 0};
            }
        }
        else
        {
            if (candidate.EntityCount == 32)
            {
                return {LevelError::Capacity, 0};
            }
            Uuid& target = targets[candidate.EntityCount];
            auto& recipe = candidate.Entities[candidate.EntityCount++];
            recipe.Id = ids[i];
            recipe.Object.Value = objects[i];
            if (Transform(components.Get("transform"), recipe) == false)
            {
                return {LevelError::InvalidValue, 0};
            }
            if (components.Get("exit").Valid())
            {
                const auto exit = components.Get("exit");
                recipe.Type = Kind::Exit;
                if (components.Fields({"transform", "exit"}) == false ||
                    exit.Fields({"half_x", "half_y", "next_level"}) == false ||
                    Number(exit.Get("half_x"), recipe.HalfExtent.X) == false ||
                    Number(exit.Get("half_y"), recipe.HalfExtent.Y) == false ||
                    NameValue(exit.Get("next_level"), recipe.NextLevel) == false)
                {
                    return {LevelError::InvalidValue, 0};
                }
            }
            else
            {
                const bool enemy = components.Get("enemy").Valid();
                const char* const role = enemy == true ? "enemy" : "player";
                const JsonValue pose = components.Get("sprite_pose");
                const bool hasPose = pose.Valid();
                if ((hasPose == true ? components.Fields({"transform", role, "sprite_pose"})
                                     : components.Fields({"transform", role})) == false ||
                    Actor(components.Get(role), recipe, enemy, hasUuidRecords, target) == false ||
                    (hasPose == true && ReadSpritePose(pose, recipe.Pose) == false))
                {
                    return {LevelError::InvalidValue, 0};
                }
            }
        }
    }
    if (settingsSeen == false)
    {
        return {LevelError::MissingField, 0};
    }
    // Variants join their layer by stable ID in document order; a layer-less variant is an invalid reference.
    for (usize i = 0; i < variantCount; ++i)
    {
        ScatterLayerRecipe* layerOrNull = nullptr;
        for (usize layer = 0; layer < candidate.Scatter.LayerCount && layerOrNull == nullptr; ++layer)
        {
            if (candidate.Scatter.Layers[layer].Layer == variants[i].Layer)
            {
                layerOrNull = &candidate.Scatter.Layers[layer];
            }
        }
        if (layerOrNull == nullptr)
        {
            return {LevelError::InvalidReference, 0};
        }
        if (layerOrNull->VariantCount == MAX_ROOM_SCATTER_VARIANTS)
        {
            return {LevelError::Capacity, 0};
        }
        layerOrNull->Variants[layerOrNull->VariantCount++] = variants[i].Variant;
    }
    // Version 2 references are UUIDs of entities in the same document; resolve each to its label so
    // runtime lookup, validation and replay hashing are identical for both versions.
    for (usize i = 0; i < candidate.EntityCount && hasUuidRecords == true; ++i)
    {
        Recipe& recipe = candidate.Entities[i];
        if (recipe.Type != Kind::Enemy)
        {
            continue;
        }
        bool isResolved = false;
        for (usize j = 0; j < entities.Count() && isResolved == false; ++j)
        {
            if (objects[j] == targets[i])
            {
                recipe.Target = ids[j];
                isResolved = true;
            }
        }
        if (isResolved == false)
        {
            return {LevelError::InvalidReference, 0};
        }
    }
    const auto valid = ValidateLevel(candidate);
    if (valid != LevelError::None)
    {
        return {valid, 0};
    }
    output = candidate;
    return {};
}
bool ReadScatterGenerationRecord(std::string_view source, RoomScatterGeneration& outRecord) noexcept
{
    foundation::parsing::JsonDocument document;
    foundation::parsing::ParseError error;
    foundation::parsing::JsonLimits limits;
    limits.MaxInputBytes = LEVEL_TEXT_CAPACITY_BYTES;
    limits.MaxArrayElements = MAX_WORLD_ARRAY_ELEMENTS;
    limits.MaxValues = MAX_SCATTER_GENERATION_VALUES;
    if (source.size() > limits.MaxInputBytes ||
        document.Read(source, error, limits) != foundation::parsing::ParseStatus::Ok)
    {
        return false;
    }
    RoomScatterGeneration record;
    if (ScatterGeneration(document.Root(), record) == false ||
        ValidateScatterGenerationRecord(record) != LevelError::None)
    {
        return false;
    }
    outRecord = record;
    return true;
}
} // namespace ludus::world_demo
