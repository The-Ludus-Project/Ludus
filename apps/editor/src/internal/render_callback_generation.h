#pragma once

// One published build of a project's C++ render callbacks (RV4): the manifest the tools wrote beside the preview
// worker and the static replay. The Editor reads this data and never loads project code. See
// docs/development/render-graph-authoring.md#write-a-render-callback-in-c.

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>

#include <ludus/foundation/base/pointer.hpp>

#include <ludus/runtime/render_callbacks/session.hpp>

#include <QByteArray>
#include <QList>
#include <QString>

QT_BEGIN_NAMESPACE
class QJsonObject;
QT_END_NAMESPACE

namespace ludus::editor
{
/// One variable of a built plan, in slot order.
struct RenderCallbackVariable final
{
    QString Id;
    /// "Project" for an Editor-authored declaration, or the project-relative source that declares it.
    QString Owner;
    QString Scope;
    /// Declaration line in Owner, or zero for "Project".
    foundation::int32 Line = 0;
};

/// One operation of a built plan, in schedule order.
struct RenderCallbackOperation final
{
    QString Id;
    /// Project-relative source of the callback.
    QString Source;
    /// Line of its Evaluate definition.
    foundation::int32 Line = 1;
    /// False for a Luau attachment, which the native worker cannot run.
    bool IsNative = true;
};

/// Where a line of a generated file leads.
struct RenderCallbackReference final
{
    /// Path below the generated folder.
    QString File;
    foundation::int32 Line = 0;
    /// Variable or operation ID.
    QString Id;
    bool IsOperation = false;
};

/// Immutable plan tables and display data of one generation. Address-stable, because the plan views borrow from it.
class RenderCallbackGeneration final
{
public:
    /// Read manifest.json in directory. Null with a repair in outError for a missing, malformed or newer manifest.
    [[nodiscard]] static foundation::core::UniquePtr<RenderCallbackGeneration> Load(const QString& directory,
                                                                                    QString& outError);
    RenderCallbackGeneration() = default;
    RenderCallbackGeneration(const RenderCallbackGeneration&) = delete;
    RenderCallbackGeneration& operator=(const RenderCallbackGeneration&) = delete;

    /// Tables borrowed from this object.
    [[nodiscard]] runtime::render_callbacks::SessionPlan GetPlan() const noexcept;
    /// Index of a variable, or -1.
    [[nodiscard]] foundation::int32 FindVariable(const QString& id) const;
    /// Index of an operation, or -1.
    [[nodiscard]] foundation::int32 FindOperation(const QString& id) const;
    /// The reference on a generated line, or the closest one above it. Null when the file has none.
    [[nodiscard]] const RenderCallbackReference* FindReferenceOrNull(const QString& file, foundation::int32 line) const;
    /// Display text of a packed value, such as "(1, 0, 0)" or "8 of 16: 1, 2, ...". Empty bytes give an empty text.
    [[nodiscard]] QString DescribeValue(foundation::int32 variable,
                                        foundation::BorrowedView<const foundation::uint8> value) const;
    /// Absolute path of the worker or the replay program.
    [[nodiscard]] QString GetWorkerPath() const;
    [[nodiscard]] QString GetReplayPath() const;

    [[nodiscard]] LUDUS_INLINE const QString& GetDirectory() const noexcept
    {
        return mDirectory;
    }
    /// Lowercase hexadecimal identity of the plan the worker must announce.
    [[nodiscard]] LUDUS_INLINE const QByteArray& GetDigest() const noexcept
    {
        return mDigest;
    }
    [[nodiscard]] LUDUS_INLINE const QList<RenderCallbackVariable>& GetVariables() const noexcept
    {
        return mVariables;
    }
    [[nodiscard]] LUDUS_INLINE const QList<RenderCallbackOperation>& GetOperations() const noexcept
    {
        return mOperations;
    }

private:
    [[nodiscard]] bool read(const QJsonObject& document);
    [[nodiscard]] bool readSlot(const QJsonObject& row);
    [[nodiscard]] bool readOperation(const QJsonObject& row);

    QString mDirectory;
    QByteArray mDigest;
    QList<RenderCallbackVariable> mVariables;
    QList<RenderCallbackOperation> mOperations;
    QList<RenderCallbackReference> mReferences;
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
} // namespace ludus::editor
