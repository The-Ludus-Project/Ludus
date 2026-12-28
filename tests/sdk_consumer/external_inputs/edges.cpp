#include <ludus_world/EdgeProjection.hpp>

namespace ludus_world::EdgeProjection
{
callbacks::Status Evaluate(const Input& input, Writer& inoutWriter) noexcept
{
    if (inoutWriter.Emit({input.OriginWorld, input.DirectionWorld, input.CoveredDirectionWorld}) == false)
    {
        return callbacks::Fail(callbacks::Outcome::Failed, "Reduce the edge selection to fit the output capacity.");
    }
    return callbacks::Succeed();
}
} // namespace ludus_world::EdgeProjection
