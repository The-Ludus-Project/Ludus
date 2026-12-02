#pragma once

#include "internal/world_properties.h"

#include <QStringList>
#include <QVector>
#include <QWidget>

class QLabel;
class QLineEdit;
class QPushButton;
class QVBoxLayout;

namespace ludus::editor
{
struct EditHistoryState;

/// Properties controls for shared numeric fields and keyed list elements. On rejection the widget keeps its draft.
class WorldPropertyEditor final : public QWidget
{
    Q_OBJECT
public:
    WorldPropertyEditor(WorldDocument& inoutDocument, const QStringList& selection, QWidget& inoutParent);
    [[nodiscard]] bool HasFields() const noexcept;
    [[nodiscard]] bool HasDraft() const noexcept;
    [[nodiscard]] foundation::int32 CountChangedFields() const;
    [[nodiscard]] bool Apply();
    [[nodiscard]] const QString& GetError() const noexcept;

Q_SIGNALS:
    void DraftChanged();
    void Reordered();

private:
    struct Field final
    {
        QVector<WorldPropertyAddress> Targets;
        QJsonObject Property;
        QLineEdit* Input;
        QString InitialText;
    };

    void addField(const QVector<WorldPropertyAddress>& targets,
                  const QJsonObject& property,
                  const QString& label,
                  const QJsonValue& value,
                  bool hasMixedValues,
                  QVBoxLayout& inoutRows);
    void addList(const WorldPropertyAddress& address,
                 const QJsonObject& property,
                 const QJsonArray& elements,
                 QVBoxLayout& inoutRows);
    [[nodiscard]] bool prepare();
    void showError(const QString& error);
    void moveElement(const WorldPropertyAddress& address, qsizetype offset, QLabel& inoutOrder);

    WorldDocument& mDocument;
    QLabel* mErrorLabel;
    QPushButton* mReview;
    QVector<Field> mFields;
    PreparedWorldProperties mPrepared;
    QString mError;
    bool mHasDraft = false;
};

/// Present the accepted World changes using the same values their Undo will replay.
void AddWorldPropertyHistory(const WorldDocument& document, EditHistoryState& inoutState);
} // namespace ludus::editor
