#include <ludus/foundation/math/vector.hpp>
#include <ludus_world/Distance.hpp>

namespace ludus_world::Distance
{
callbacks::Status Evaluate(BorrowedView<const Input> inputs, Writer& inoutWriter) noexcept
{
    // Intentionally emit in reverse order. Each knife contributes a near and an optional far element.
    for (usize i = inputs.GetSize(); i > 0; --i)
    {
        const Input& input = inputs[i - 1];
        const ludus::foundation::math::Vector3 deltaWorld{input.OriginWorld[0] - input.SourceWorld[0],
                                                          input.OriginWorld[1] - input.SourceWorld[1],
                                                          input.OriginWorld[2] - input.SourceWorld[2]};
        const ludus::foundation::float32 distance = ludus::foundation::math::Length(deltaWorld);
        const uint32 source = static_cast<uint32>(i - 1);
        if ((distance > 1 && inoutWriter.Emit(source, 1, {distance * 2}) == false) ||
            inoutWriter.Emit(source, 0, {distance}) == false)
        {
            return callbacks::Fail(callbacks::Outcome::Failed, "Reduce the knife count to fit the element capacity.");
        }
    }
    return callbacks::Succeed();
}
} // namespace ludus_world::Distance
