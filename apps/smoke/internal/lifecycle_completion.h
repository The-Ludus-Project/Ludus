#pragma once

#include <ludus/foundation/base/types.h>

#include <mutex>

namespace ludus::smoke::lifecycle
{
/// A bounded, one-shot result record for one adapter operation per generation.
/// The adapter owns the record and keeps its storage live through callback
/// retirement. It also owns disposal of resources named by a result. Use a
/// separate record for each independently completing operation. Cancellation
/// that retires an armed operation also supplies a terminal result.
template <typename Result>
class CompletionRecord final
{
public:
    /// Arms the record for a newer generation. Any earlier result must have
    /// been taken before the next operation is submitted.
    [[nodiscard]] bool Arm(foundation::uint64 generation) noexcept
    {
        const std::lock_guard<std::mutex> lock(mMutex);
        if (generation <= mGeneration || (mState != State::Empty && mState != State::Taken))
        {
            return false;
        }
        mGeneration = generation;
        mState = State::Waiting;
        return true;
    }

    /// Records completion from a worker or owner callback. False leaves the
    /// record untouched and the producer responsible for disposing its result.
    [[nodiscard]] bool TryPublish(foundation::uint64 generation, const Result& result) noexcept
    {
        const std::lock_guard<std::mutex> lock(mMutex);
        if (mState != State::Waiting || generation != mGeneration)
        {
            return false;
        }
        mResult = result;
        mState = State::Complete;
        return true;
    }

    /// Takes a matching result once. False preserves outResult. No notification
    /// is required to advance the record. Result is an adapter-owned value type
    /// whose copies are bounded, nonthrowing and invoke no external code.
    [[nodiscard]] bool TryTake(foundation::uint64 generation, Result& outResult) noexcept
    {
        const std::lock_guard<std::mutex> lock(mMutex);
        if (mState != State::Complete || generation != mGeneration)
        {
            return false;
        }
        outResult = mResult;
        mState = State::Taken;
        return true;
    }

private:
    enum class State : foundation::uint8
    {
        Empty,
        Waiting,
        Complete,
        Taken
    };

    std::mutex mMutex;
    foundation::uint64 mGeneration = 0;
    State mState = State::Empty;
    Result mResult{};
};
} // namespace ludus::smoke::lifecycle
