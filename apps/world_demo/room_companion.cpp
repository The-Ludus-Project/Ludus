#include "internal/room_cues.h"

#include <ludus/foundation/math/scalar.hpp>

namespace ludus::world_demo
{
CueRequest ReadCueRequest(const input::KeyboardSnapshot& keyboard) noexcept
{
    using input::Key;
    const auto pressed = [&](Key key) noexcept {
        return keyboard.Pressed[input::KeyIndex(key)] == true && keyboard.Suppressed[input::KeyIndex(key)] == false;
    };
    if (pressed(Key::KeyX) == true)
    {
        return CueRequest::Stop;
    }
    if (pressed(Key::KeyC) == true)
    {
        return CueRequest::Repeat;
    }
    if (pressed(Key::KeyL) == true)
    {
        return CueRequest::List;
    }
    if (pressed(Key::ArrowUp) == true)
    {
        return CueRequest::North;
    }
    if (pressed(Key::ArrowRight) == true)
    {
        return CueRequest::East;
    }
    if (pressed(Key::ArrowDown) == true)
    {
        return CueRequest::South;
    }
    if (pressed(Key::ArrowLeft) == true)
    {
        return CueRequest::West;
    }
    return CueRequest::None;
}

namespace
{
// The demo's Painter layer draws unit quads. These are the strokes of the two fixed signs,
// in units of one letter half-width. A separate chevron gives the requested bearing.
struct Stroke final
{
    float32 X;
    float32 Y;
    float32 HalfLength;
    float32 Angle = 0;
};
constexpr float32 VERTICAL = math::kHalfPiF;
constexpr float32 DIAGONAL = math::kPiF / 4;
constexpr float32 DIAGONAL_LENGTH = 1.42F;
constexpr float32 LETTER_UNIT = 0.22F;
constexpr float32 HALF_WEIGHT = 0.045F;
constexpr float32 LEFT = -10;
constexpr float32 TOP = 6;
constexpr float32 ROW_SPACING = 1.2F;
constexpr float32 ARROW_OFFSET = 3.8F;
constexpr float32 ARROW_ARM = 0.24F;
constexpr float32 ARROW_CENTER = 0.16F;
constexpr float32 MARK_OFFSET = 0.64F;
constexpr float32 MARK_HALF_HEIGHT = 0.3F;
constexpr Stroke EXIT_SIGN[] = {{-1, 0, 1, VERTICAL},
                                {0, 1, 1},
                                {0, 0, 1},
                                {0, -1, 1},
                                {3, 0, DIAGONAL_LENGTH, DIAGONAL},
                                {3, 0, DIAGONAL_LENGTH, -DIAGONAL},
                                {6, 0, 1, VERTICAL},
                                {6, 1, 1},
                                {6, -1, 1},
                                {9, 0, 1, VERTICAL},
                                {9, 1, 1}};
constexpr Stroke POST_SIGN[] = {{-1, 0, 1, VERTICAL},
                                {0, 1, 1},
                                {1, 0.5F, 0.5F, VERTICAL},
                                {0, 0, 1},
                                {2, 0, 1, VERTICAL},
                                {3, 1, 1},
                                {4, 0, 1, VERTICAL},
                                {3, -1, 1},
                                {6, 1, 1},
                                {5, 0.5F, 0.5F, VERTICAL},
                                {6, 0, 1},
                                {7, -0.5F, 0.5F, VERTICAL},
                                {6, -1, 1},
                                {9, 0, 1, VERTICAL},
                                {9, 1, 1}};

float32 GetArrowAngle(CueRequest direction) noexcept
{
    switch (direction)
    {
        case CueRequest::North:
            return VERTICAL;
        case CueRequest::West:
            return math::kPiF;
        case CueRequest::South:
            return -VERTICAL;
        default:
            return 0;
    }
}
} // namespace

usize WriteCompanion(const RoomAnswer& answer, CueCompanion companion, BorrowedView<Draw> outDraws) noexcept
{
    if (companion == CueCompanion::Off || outDraws.IsValid() == false)
    {
        return 0;
    }
    usize count = 0;
    for (usize i = 0; i < answer.Count; ++i)
    {
        const RoomLabel& label = answer.Labels[i];
        const float32 y = TOP - static_cast<float32>(i) * ROW_SPACING;
        const bool isActive = companion == CueCompanion::Active && i == answer.Active;
        const auto draw = [&](Vec2 positionWorld, float32 length, float32 angle) noexcept {
            if (count < outDraws.GetSize())
            {
                outDraws[count++] =
                {
                    .Position = positionWorld,
                    .HalfExtent = {length + HALF_WEIGHT, HALF_WEIGHT},
                    .Rotation = angle,
                    .Color = {1, 1, isActive == true ? 0.0F : 1.0F, 1},
                };
            }
        };
        if (isActive == true)
        {
            draw({LEFT - MARK_OFFSET, y}, MARK_HALF_HEIGHT, VERTICAL);
        }
        const BorrowedView<const Stroke> strokes = label.Object == Landmark::Exit
                                                       ? BorrowedView<const Stroke>(EXIT_SIGN)
                                                       : BorrowedView<const Stroke>(POST_SIGN);
        for (const Stroke& stroke : strokes)
        {
            draw({LEFT + LETTER_UNIT * stroke.X, y + LETTER_UNIT * stroke.Y},
                 LETTER_UNIT * stroke.HalfLength,
                 stroke.Angle);
        }
        const float32 angle = GetArrowAngle(label.Direction);
        const Vec2 offset{-math::Sin(angle) * ARROW_CENTER, math::Cos(angle) * ARROW_CENTER};
        draw({LEFT + ARROW_OFFSET + offset.X, y + offset.Y}, ARROW_ARM, angle - DIAGONAL);
        draw({LEFT + ARROW_OFFSET - offset.X, y - offset.Y}, ARROW_ARM, angle + DIAGONAL);
    }
    return count;
}
} // namespace ludus::world_demo
