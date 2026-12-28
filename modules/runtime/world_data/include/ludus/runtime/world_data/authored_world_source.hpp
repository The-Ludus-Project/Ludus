#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/parsing/json.hpp>

#include <ludus/runtime/world_data/source.hpp>

namespace ludus::runtime::world_data
{
/// Reads selections, parents and properties from an authored World document.
///
/// Derive from it and implement ReadPose with the poses that the host presents. Poses stay with the host
/// because simulation and interpolation change them without editing the document.
class AuthoredWorldSource : public WorldDataSource
{
public:
    /// Index a World document. Call it again after every committed edit, before the next Present.
    /// @param world Validated version-one or version-two World. Keep it alive and unchanged until the next
    /// Bind or destruction.
    /// @param schema Matching World schema with the same lifetime.
    /// @param outError Cause and repair on failure.
    /// @return Success, Malformed, InvalidIdentity, DuplicateIdentity or OutOfMemory. A failure keeps the
    /// previous index.
    [[nodiscard]] content::identity_records::IdentityRecordStatus
    Bind(foundation::parsing::JsonValue world,
         foundation::parsing::JsonValue schema,
         content::identity_records::IdentityRecordError& outError) noexcept;

    /// Forward to ResolveWorldQuery for the bound document.
    [[nodiscard]] content::identity_records::IdentityRecordStatus
    Select(const content::identity_records::WorldQuery& query,
           content::identity_records::WorldQueryResult& outResult,
           content::identity_records::IdentityRecordError& outError) noexcept override;
    /// Read the scene parent recorded on the entity.
    [[nodiscard]] WorldDataStatus ReadParent(std::string_view entity, content::ResourceId& outParent) noexcept override;
    /// Read a number, a boolean as UInt32, or an array of numbers with one element per lane. A property
    /// missing from the entity uses the schema default. Declare Float64 for decimal values, because a
    /// Float32 lane must be exactly representable.
    [[nodiscard]] WorldDataStatus
    ReadProperty(const WorldPropertyPath& path,
                 render_script_staging::HostType type,
                 BorrowedView<render_script_staging::HostValue> outLanes) noexcept override;

protected:
    /// Destroyed as the derived host source.
    ~AuthoredWorldSource() = default;

private:
    /// @cond INTERNAL
    struct Entity final
    {
        std::string_view Key;
        foundation::parsing::JsonValue Components;
        foundation::parsing::JsonValue Scene;
    };

    [[nodiscard]] const Entity* findOrNull(std::string_view key) const noexcept;

    foundation::parsing::JsonValue mWorld;
    foundation::parsing::JsonValue mSchema;
    foundation::Array<Entity> mEntities;
    /// @endcond
};
} // namespace ludus::runtime::world_data
