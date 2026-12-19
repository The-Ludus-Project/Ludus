#include <ludus/content/voxel/voxel_source.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/parsing/json.hpp>

#include "internal/voxel_detail.h"

#include <initializer_list>

namespace ludus::content::voxel
{
namespace
{
using detail::AXIS_COUNT;
using detail::MakeFailure;
using foundation::float64;
using foundation::int64;
using foundation::uint64;
using foundation::parsing::JsonArrayReader;
using foundation::parsing::JsonValue;
using Coordinates = foundation::StaticArray<uint32, AXIS_COUNT>;

/// Deepest value: root (0), palette (1), entry (2), baseColor (3), channel (4).
constexpr usize SOURCE_MAX_DEPTH = 4;
/// Most members of any source object (the root has seven).
constexpr usize SOURCE_MAX_OBJECT_MEMBERS = 8;
/// Longest key or string value; the only string value is the format name.
constexpr usize SOURCE_MAX_STRING_BYTES = 64;
/// Parser workspace per input byte; the pinned yyjson needs about nine in the worst case.
constexpr usize SOURCE_WORKSPACE_BYTES_PER_INPUT_BYTE = 10;
/// Values in one "cells" entry: x, y, z and the palette index.
constexpr usize CELL_ENTRY_VALUES = AXIS_COUNT + 1;
/// Channels in a base color.
constexpr usize RGB_CHANNELS = 3;
/// Largest 8-bit channel value.
constexpr uint64 MAXIMUM_CHANNEL = 255;
/// Offset that turns truncation into rounding to the nearest code.
constexpr float64 ROUND_TO_NEAREST = 0.5;

/// Read an unsigned integer in [minimum, maximum]; a negative integer is out of range, anything else the wrong type.
[[nodiscard]] VoxelResult ReadInteger(JsonValue value,
                                      uint64 minimum,
                                      uint64 maximum,
                                      std::string_view field,
                                      usize index,
                                      uint64& outValue) noexcept
{
    uint64 integer = 0;
    if (value.Integer(integer) == false)
    {
        int64 signedInteger = 0;
        const bool isNegativeInteger = value.SignedInteger(signedInteger) == true;
        return MakeFailure(isNegativeInteger == true ? VoxelStatus::OutOfRange : VoxelStatus::WrongType,
                           field,
                           VOXEL_UNKNOWN_OFFSET,
                           index);
    }
    if (integer < minimum || integer > maximum)
    {
        return MakeFailure(VoxelStatus::OutOfRange, field, VOXEL_UNKNOWN_OFFSET, index);
    }
    outValue = integer;
    return VoxelResult{};
}

/// Read a finite number in [0, maximum].
[[nodiscard]] VoxelResult
ReadNumber(JsonValue value, float64 maximum, std::string_view field, usize index, float64& outValue) noexcept
{
    float64 number = 0.0;
    if (value.Number(number) == false)
    {
        return MakeFailure(VoxelStatus::WrongType, field, VOXEL_UNKNOWN_OFFSET, index);
    }
    if (foundation::math::IsFinite(number) == false || number < 0.0 || number > maximum)
    {
        return MakeFailure(VoxelStatus::OutOfRange, field, VOXEL_UNKNOWN_OFFSET, index);
    }
    outValue = number;
    return VoxelResult{};
}

/// Read a JSON array of exactly `count` unsigned integers, element i in [minimums[i], maximums[i]].
template <usize Count>
[[nodiscard]] VoxelResult ReadIntegers(JsonValue value,
                                       const foundation::StaticArray<uint64, Count>& minimums,
                                       const foundation::StaticArray<uint64, Count>& maximums,
                                       std::string_view field,
                                       usize index,
                                       foundation::StaticArray<uint64, Count>& outValues) noexcept
{
    if (value.Array() == false || value.Count() != Count)
    {
        return MakeFailure(VoxelStatus::WrongType, field, VOXEL_UNKNOWN_OFFSET, index);
    }
    foundation::StaticArray<uint64, Count> values{};
    JsonArrayReader reader(value);
    for (usize i = 0; i < Count; ++i)
    {
        const VoxelResult result = ReadInteger(reader.ReadNext(), minimums[i], maximums[i], field, index, values[i]);
        if (result.IsSuccess() == false)
        {
            return result;
        }
    }
    outValues = values;
    return VoxelResult{};
}

/// Reject members outside `allowed`, so misspelled fields do not silently take defaults.
[[nodiscard]] VoxelResult CheckMembers(JsonValue object,
                                       std::initializer_list<std::string_view> allowed,
                                       std::string_view field,
                                       usize index) noexcept
{
    for (usize i = 0; i < object.MemberCount(); ++i)
    {
        std::string_view key;
        JsonValue member;
        if (object.MemberAt(i, key, member) == false)
        {
            return MakeFailure(VoxelStatus::InvalidSyntax, field, VOXEL_UNKNOWN_OFFSET, index);
        }
        bool isAllowed = false;
        for (const std::string_view name : allowed)
        {
            isAllowed = isAllowed == true || key == name;
        }
        if (isAllowed == false)
        {
            return MakeFailure(VoxelStatus::UnknownField, field, VOXEL_UNKNOWN_OFFSET, index);
        }
    }
    return VoxelResult{};
}

/// Round a [0, 1] number to the nearest 8-bit unorm code, ties upward.
[[nodiscard]] uint8 QuantizeUnorm(float64 unit) noexcept
{
    return static_cast<uint8>(foundation::math::Floor(unit * voxel_format::UNORM_MAXIMUM + ROUND_TO_NEAREST));
}

[[nodiscard]] VoxelResult MapParseFailure(foundation::parsing::ParseStatus status,
                                          const foundation::parsing::ParseError& error) noexcept
{
    const usize offset = error.Offset == foundation::parsing::UNKNOWN_BYTE_OFFSET ? VOXEL_UNKNOWN_OFFSET : error.Offset;
    switch (status)
    {
        case foundation::parsing::ParseStatus::DuplicateKey:
            return MakeFailure(VoxelStatus::DuplicateEntry, "text", offset);
        case foundation::parsing::ParseStatus::LimitExceeded:
            return MakeFailure(VoxelStatus::CapacityExceeded, "text", offset);
        case foundation::parsing::ParseStatus::OutOfMemory:
            return MakeFailure(VoxelStatus::AllocationFailed, "text", offset);
        case foundation::parsing::ParseStatus::Ok:
        case foundation::parsing::ParseStatus::InvalidSyntax:
        case foundation::parsing::ParseStatus::InvalidEncoding:
        case foundation::parsing::ParseStatus::InvalidState:
            break;
    }
    return MakeFailure(VoxelStatus::InvalidSyntax, "text", offset);
}

[[nodiscard]] VoxelResult ParsePaletteEntry(JsonValue entry, usize index, VoxelMaterial& outMaterial) noexcept
{
    if (entry.Object() == false)
    {
        return MakeFailure(VoxelStatus::WrongType, "palette", VOXEL_UNKNOWN_OFFSET, index);
    }
    VoxelResult result = CheckMembers(entry, {"baseColor", "roughness", "metallic", "emission"}, "palette", index);
    if (result.IsSuccess() == false)
    {
        return result;
    }
    const JsonValue baseColor = entry.Get("baseColor");
    if (baseColor.Valid() == false)
    {
        return MakeFailure(VoxelStatus::MissingField, "palette.baseColor", VOXEL_UNKNOWN_OFFSET, index);
    }
    foundation::StaticArray<uint64, RGB_CHANNELS> channels{};
    result = ReadIntegers<RGB_CHANNELS>(baseColor,
                                        {{0, 0, 0}},
                                        {{MAXIMUM_CHANNEL, MAXIMUM_CHANNEL, MAXIMUM_CHANNEL}},
                                        "palette.baseColor",
                                        index,
                                        channels);
    if (result.IsSuccess() == false)
    {
        return result;
    }
    VoxelMaterial material;
    material.Red = static_cast<uint8>(channels[0]);
    material.Green = static_cast<uint8>(channels[1]);
    material.Blue = static_cast<uint8>(channels[2]);
    float64 number = 0.0;
    if (const JsonValue roughness = entry.Get("roughness"); roughness.Valid() == true)
    {
        result = ReadNumber(roughness, 1.0, "palette.roughness", index, number);
        if (result.IsSuccess() == false)
        {
            return result;
        }
        material.Roughness = QuantizeUnorm(number);
    }
    if (const JsonValue metallic = entry.Get("metallic"); metallic.Valid() == true)
    {
        result = ReadNumber(metallic, 1.0, "palette.metallic", index, number);
        if (result.IsSuccess() == false)
        {
            return result;
        }
        material.Metallic = QuantizeUnorm(number);
    }
    if (const JsonValue emission = entry.Get("emission"); emission.Valid() == true)
    {
        result = ReadNumber(emission,
                            static_cast<float64>(voxel_format::MAX_EMISSION_NITS),
                            "palette.emission",
                            index,
                            number);
        if (result.IsSuccess() == false)
        {
            return result;
        }
        material.EmissionNits = static_cast<float32>(number);
    }
    outMaterial = material;
    return VoxelResult{};
}

/// Set one cell, rejecting a second assignment.
[[nodiscard]] bool TryAssignCell(VoxelGrid& inoutGrid, const Coordinates& cell, uint16 material) noexcept
{
    uint16& value = inoutGrid.Cells[GetVoxelCellIndex(inoutGrid, cell[0], cell[1], cell[2])];
    if (value != voxel_format::EMPTY_CELL)
    {
        return false;
    }
    value = material;
    return true;
}

[[nodiscard]] VoxelResult ParseBoxes(JsonValue boxes, VoxelGrid& inoutGrid) noexcept
{
    if (boxes.Array() == false)
    {
        return MakeFailure(VoxelStatus::WrongType, "boxes");
    }
    if (boxes.Count() > MAX_VOXEL_SOURCE_BOXES)
    {
        return MakeFailure(VoxelStatus::CapacityExceeded, "boxes");
    }
    const foundation::StaticArray<uint64, AXIS_COUNT> sizes = {{inoutGrid.SizeX, inoutGrid.SizeY, inoutGrid.SizeZ}};
    const foundation::StaticArray<uint64, AXIS_COUNT> zeros = {{0, 0, 0}};
    const foundation::StaticArray<uint64, AXIS_COUNT> ones = {{1, 1, 1}};
    const uint64 paletteCount = inoutGrid.Palette.GetSize();
    JsonArrayReader reader(boxes);
    for (usize index = 0; index < boxes.Count(); ++index)
    {
        const JsonValue box = reader.ReadNext();
        if (box.Object() == false)
        {
            return MakeFailure(VoxelStatus::WrongType, "boxes", VOXEL_UNKNOWN_OFFSET, index);
        }
        VoxelResult result = CheckMembers(box, {"minimum", "maximum", "material"}, "boxes", index);
        if (result.IsSuccess() == false)
        {
            return result;
        }
        const JsonValue minimumValue = box.Get("minimum");
        const JsonValue maximumValue = box.Get("maximum");
        const JsonValue materialValue = box.Get("material");
        if (minimumValue.Valid() == false || maximumValue.Valid() == false || materialValue.Valid() == false)
        {
            return MakeFailure(VoxelStatus::MissingField, "boxes", VOXEL_UNKNOWN_OFFSET, index);
        }
        foundation::StaticArray<uint64, AXIS_COUNT> minimum{};
        foundation::StaticArray<uint64, AXIS_COUNT> maximum{};
        uint64 material = 0;
        result = ReadIntegers<AXIS_COUNT>(minimumValue, zeros, sizes, "boxes.minimum", index, minimum);
        if (result.IsSuccess() == true)
        {
            result = ReadIntegers<AXIS_COUNT>(maximumValue, ones, sizes, "boxes.maximum", index, maximum);
        }
        if (result.IsSuccess() == true)
        {
            result = ReadInteger(materialValue, 1, paletteCount, "boxes.material", index, material);
        }
        if (result.IsSuccess() == false)
        {
            return result;
        }
        for (usize axis = 0; axis < AXIS_COUNT; ++axis)
        {
            if (minimum[axis] >= maximum[axis])
            {
                return MakeFailure(VoxelStatus::OutOfRange, "boxes.maximum", VOXEL_UNKNOWN_OFFSET, index);
            }
        }
        // Each cell is assigned at most once, so the total fill work is bounded by the cell count.
        for (uint64 z = minimum[2]; z < maximum[2]; ++z)
        {
            for (uint64 y = minimum[1]; y < maximum[1]; ++y)
            {
                for (uint64 x = minimum[0]; x < maximum[0]; ++x)
                {
                    const Coordinates cell = {{static_cast<uint32>(x), static_cast<uint32>(y), static_cast<uint32>(z)}};
                    if (TryAssignCell(inoutGrid, cell, static_cast<uint16>(material)) == false)
                    {
                        return MakeFailure(VoxelStatus::DuplicateEntry, "boxes", VOXEL_UNKNOWN_OFFSET, index);
                    }
                }
            }
        }
    }
    return VoxelResult{};
}

[[nodiscard]] VoxelResult ParseCells(JsonValue cells, VoxelGrid& inoutGrid) noexcept
{
    if (cells.Array() == false)
    {
        return MakeFailure(VoxelStatus::WrongType, "cells");
    }
    if (cells.Count() > MAX_VOXEL_SOURCE_CELLS)
    {
        return MakeFailure(VoxelStatus::CapacityExceeded, "cells");
    }
    const uint64 paletteCount = inoutGrid.Palette.GetSize();
    const foundation::StaticArray<uint64, CELL_ENTRY_VALUES> minimums = {{0, 0, 0, 1}};
    const foundation::StaticArray<uint64, CELL_ENTRY_VALUES> maximums = {
        {uint64{inoutGrid.SizeX} - 1, uint64{inoutGrid.SizeY} - 1, uint64{inoutGrid.SizeZ} - 1, paletteCount}};
    JsonArrayReader reader(cells);
    for (usize index = 0; index < cells.Count(); ++index)
    {
        foundation::StaticArray<uint64, CELL_ENTRY_VALUES> entry{};
        const VoxelResult result =
            ReadIntegers<CELL_ENTRY_VALUES>(reader.ReadNext(), minimums, maximums, "cells", index, entry);
        if (result.IsSuccess() == false)
        {
            return result;
        }
        const Coordinates cell = {
            {static_cast<uint32>(entry[0]), static_cast<uint32>(entry[1]), static_cast<uint32>(entry[2])}};
        if (TryAssignCell(inoutGrid, cell, static_cast<uint16>(entry[AXIS_COUNT])) == false)
        {
            return MakeFailure(VoxelStatus::DuplicateEntry, "cells", VOXEL_UNKNOWN_OFFSET, index);
        }
    }
    return VoxelResult{};
}
} // namespace

VoxelResult TryParseVoxelSource(std::string_view text, VoxelGrid& outGrid) noexcept
{
    if (text.size() > MAX_VOXEL_SOURCE_BYTES)
    {
        return MakeFailure(VoxelStatus::CapacityExceeded, "text");
    }
    foundation::parsing::JsonLimits limits;
    limits.MaxInputBytes = MAX_VOXEL_SOURCE_BYTES;
    limits.MaxWorkspaceBytes = MAX_VOXEL_SOURCE_BYTES * SOURCE_WORKSPACE_BYTES_PER_INPUT_BYTE;
    limits.MaxDepth = SOURCE_MAX_DEPTH;
    limits.MaxObjectMembers = SOURCE_MAX_OBJECT_MEMBERS;
    // Every value takes at least one input byte, so the byte ceiling bounds element and value counts.
    limits.MaxArrayElements = MAX_VOXEL_SOURCE_BYTES;
    limits.MaxValues = MAX_VOXEL_SOURCE_BYTES;
    limits.MaxStringBytes = SOURCE_MAX_STRING_BYTES;
    foundation::parsing::JsonDocument document;
    foundation::parsing::ParseError error;
    const foundation::parsing::ParseStatus status = document.Read(text, error, limits);
    if (status != foundation::parsing::ParseStatus::Ok)
    {
        return MapParseFailure(status, error);
    }
    const JsonValue root = document.Root();
    if (root.Object() == false)
    {
        return MakeFailure(VoxelStatus::WrongType, "root");
    }
    VoxelResult result = CheckMembers(root,
                                      {"format", "version", "cellSizeMetres", "size", "palette", "boxes", "cells"},
                                      "root",
                                      VOXEL_NO_INDEX);
    if (result.IsSuccess() == false)
    {
        return result;
    }

    std::string_view format;
    const JsonValue formatValue = root.Get("format");
    if (formatValue.Valid() == false)
    {
        return MakeFailure(VoxelStatus::MissingField, "format");
    }
    if (formatValue.String(format) == false)
    {
        return MakeFailure(VoxelStatus::WrongType, "format");
    }
    if (format != VOXEL_SOURCE_FORMAT)
    {
        return MakeFailure(VoxelStatus::Unsupported, "format");
    }
    const JsonValue versionValue = root.Get("version");
    if (versionValue.Valid() == false)
    {
        return MakeFailure(VoxelStatus::MissingField, "version");
    }
    uint64 version = 0;
    result = ReadInteger(versionValue, 0, ~uint64{0}, "version", VOXEL_NO_INDEX, version);
    if (result.IsSuccess() == false)
    {
        return result;
    }
    if (version != VOXEL_SOURCE_VERSION_1)
    {
        return MakeFailure(VoxelStatus::UnsupportedVersion, "version");
    }

    VoxelGrid grid;
    const JsonValue cellSizeValue = root.Get("cellSizeMetres");
    if (cellSizeValue.Valid() == false)
    {
        return MakeFailure(VoxelStatus::MissingField, "cellSizeMetres");
    }
    float64 cellSizeMetres = 0.0;
    if (cellSizeValue.Number(cellSizeMetres) == false)
    {
        return MakeFailure(VoxelStatus::WrongType, "cellSizeMetres");
    }
    const float64 micrometres =
        foundation::math::Floor(cellSizeMetres * voxel_format::CELL_SIZE_UNITS_PER_METRE + ROUND_TO_NEAREST);
    if (foundation::math::IsFinite(cellSizeMetres) == false || micrometres < voxel_format::MIN_CELL_SIZE_MICROMETRES ||
        micrometres > voxel_format::MAX_CELL_SIZE_MICROMETRES)
    {
        return MakeFailure(VoxelStatus::OutOfRange, "cellSizeMetres");
    }
    grid.CellSizeMicrometres = static_cast<uint32>(micrometres);

    const JsonValue sizeValue = root.Get("size");
    if (sizeValue.Valid() == false)
    {
        return MakeFailure(VoxelStatus::MissingField, "size");
    }
    foundation::StaticArray<uint64, AXIS_COUNT> size{};
    const uint64 maximumEdge = voxel_format::MAX_GRID_EDGE_CELLS;
    result = ReadIntegers<AXIS_COUNT>(sizeValue,
                                      {{1, 1, 1}},
                                      {{maximumEdge, maximumEdge, maximumEdge}},
                                      "size",
                                      VOXEL_NO_INDEX,
                                      size);
    if (result.IsSuccess() == false)
    {
        return result;
    }
    grid.SizeX = static_cast<uint32>(size[0]);
    grid.SizeY = static_cast<uint32>(size[1]);
    grid.SizeZ = static_cast<uint32>(size[2]);
    result = detail::ValidateGridSize(grid.SizeX, grid.SizeY, grid.SizeZ, "size");
    if (result.IsSuccess() == false)
    {
        return result;
    }

    const JsonValue palette = root.Get("palette");
    if (palette.Valid() == false)
    {
        return MakeFailure(VoxelStatus::MissingField, "palette");
    }
    if (palette.Array() == false)
    {
        return MakeFailure(VoxelStatus::WrongType, "palette");
    }
    if (palette.Count() > voxel_format::MAX_PALETTE_ENTRIES)
    {
        return MakeFailure(VoxelStatus::CapacityExceeded, "palette");
    }
    if (grid.Palette.TryResize(palette.Count()) == false ||
        grid.Cells.TryResize(usize{grid.SizeX} * grid.SizeY * grid.SizeZ, uint16{0}) == false)
    {
        return MakeFailure(VoxelStatus::AllocationFailed, "cells");
    }
    JsonArrayReader paletteReader(palette);
    for (usize index = 0; index < palette.Count(); ++index)
    {
        result = ParsePaletteEntry(paletteReader.ReadNext(), index, grid.Palette[index]);
        if (result.IsSuccess() == false)
        {
            return result;
        }
    }

    if (const JsonValue boxes = root.Get("boxes"); boxes.Valid() == true)
    {
        result = ParseBoxes(boxes, grid);
        if (result.IsSuccess() == false)
        {
            return result;
        }
    }
    if (const JsonValue cells = root.Get("cells"); cells.Valid() == true)
    {
        result = ParseCells(cells, grid);
        if (result.IsSuccess() == false)
        {
            return result;
        }
    }

    outGrid.SizeX = grid.SizeX;
    outGrid.SizeY = grid.SizeY;
    outGrid.SizeZ = grid.SizeZ;
    outGrid.CellSizeMicrometres = grid.CellSizeMicrometres;
    outGrid.Palette.Swap(grid.Palette);
    outGrid.Cells.Swap(grid.Cells);
    return VoxelResult{};
}
} // namespace ludus::content::voxel
