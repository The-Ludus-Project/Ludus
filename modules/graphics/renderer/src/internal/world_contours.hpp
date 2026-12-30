#pragma once

#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/graphics/renderer/world_boundaries.hpp>

#include <bit>

namespace ludus::graphics::renderer::contour
{
using namespace foundation;
namespace data = runtime::world_data;

/// First value of every digest below. Changing a key's composition needs a new value, because projects save keys.
// NOLINTNEXTLINE(performance-enum-size): hashed as a word.
enum class DigestKind : uint64
{
    Revision = 1,
    HalfPlaneEdge = 2,
    MaskEdge = 3,
    OperandSide = 4,
    Combined = 5,
    Contributors = 6,
    Contour = 7,
    Placement = 8,
};

/// Hashes words in little-endian order, so a saved key means the same on every host.
class WordHasher final
{
public:
    explicit WordHasher(DigestKind kind) noexcept
    {
        Add(static_cast<uint64>(kind));
    }

    void Add(uint64 word) noexcept
    {
        StaticArray<uint8, sizeof(uint64)> bytes{};
        (void)TryWriteLittleEndian(word, {bytes.GetData(), bytes.GetSize()});
        (void)mHasher.Add({bytes.GetData(), bytes.GetSize()});
    }

    void Add(float64 number) noexcept
    {
        Add(std::bit_cast<uint64>(number));
    }

    void Add(math::Vector3 value) noexcept
    {
        Add(static_cast<float64>(value.X));
        Add(static_cast<float64>(value.Y));
        Add(static_cast<float64>(value.Z));
    }

    void Add(const content::Digest& digest) noexcept
    {
        (void)mHasher.Add(digest.Data);
    }

    [[nodiscard]] content::Digest Finish() const noexcept
    {
        return mHasher.Finish();
    }

private:
    content::Hasher mHasher;
};

using Operations = StaticArray<data::WorldElementOperation, WORLD_CONTOUR_OPERATIONS>;
[[nodiscard]] Operations MakeOperations(BorrowedView<const std::string_view> components) noexcept;
[[nodiscard]] geometry::GeometryStatus Evaluate(const WorldScreen& screen,
                                                EvaluatedWorldScreen& outEvaluation,
                                                geometry::GeometryDiagnostic& outDiagnostic) noexcept;
void WriteElements(const EvaluatedWorldScreen& evaluation,
                   WorldContourKind kind,
                   const math::Affine3& screenToEntity,
                   data::WorldElementWriter& inoutWriter) noexcept;
} // namespace ludus::graphics::renderer::contour
