#pragma once

// Plan tables that the project tools wrote as JSON: the manifest of a C++ callback build (RV4) and the `logic` member
// of describe-scripts (RV3). Both feed the render_callbacks session that a cooked player also runs.

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>

#include <ludus/runtime/render_callbacks/session.hpp>

#include <QByteArray>
#include <QList>
#include <QString>

QT_BEGIN_NAMESPACE
class QJsonObject;
QT_END_NAMESPACE

namespace ludus::editor
{
/// Immutable numeric tables of one plan. Keep the object in place while a session uses GetPlan.
class RenderLogicTables final
{
public:
    RenderLogicTables() = default;
    RenderLogicTables(const RenderLogicTables&) = delete;
    RenderLogicTables& operator=(const RenderLogicTables&) = delete;

    /// Read slots, operations, channel_slots and dependents of an empty object. False for malformed tables, which a
    /// session must not receive.
    [[nodiscard]] bool Read(const QJsonObject& document);
    /// Tables borrowed from this object.
    [[nodiscard]] runtime::render_callbacks::SessionPlan GetPlan() const noexcept;
    /// Display text of a packed value, such as "(1, 0, 0)" or "8 of 16: 1, 2, ...". Empty bytes give an empty text.
    [[nodiscard]] QString DescribeValue(foundation::int32 slot,
                                        foundation::BorrowedView<const foundation::uint8> value) const;
    /// Kind of a scalar slot. False for a vector, array or record.
    [[nodiscard]] bool GetScalarKind(foundation::int32 slot,
                                     runtime::render_callbacks::LayoutKind& outKind) const noexcept;

private:
    [[nodiscard]] bool readSlot(const QJsonObject& row);
    [[nodiscard]] bool readOperation(const QJsonObject& row);

    QList<runtime::variables::Operation> mSchedule;
    QList<foundation::uint32> mChannelReferences;
    QList<foundation::uint32> mDependentStart;
    QList<foundation::uint32> mDependents;
    QList<foundation::uint32> mChannelSlots;
    QList<runtime::render_callbacks::SlotPlan> mSlots;
    QList<runtime::render_callbacks::OperationPlan> mPlans;
    QList<foundation::uint32> mSlotReferences;
    QList<runtime::render_callbacks::LayoutNode> mNodes;
    QList<foundation::uint8> mDefaults;
    QList<foundation::uint8> mBounds;
};

/// Packed size of a scalar, zero for a vector, array or record.
[[nodiscard]] foundation::usize GetLogicScalarBytes(runtime::render_callbacks::LayoutKind kind) noexcept;
/// Read a packed scalar as a number, with Boolean as zero or one. False for another size.
[[nodiscard]] bool ReadLogicScalar(runtime::render_callbacks::LayoutKind kind,
                                   foundation::BorrowedView<const foundation::uint8> value,
                                   foundation::float64& outNumber);
/// Pack a number as a scalar of the given kind. Empty when the kind cannot hold it exactly enough: a fraction or an
/// out-of-range value for an integer, or a nonfinite result.
[[nodiscard]] QByteArray PackLogicScalar(runtime::render_callbacks::LayoutKind kind, foundation::float64 number);
} // namespace ludus::editor
