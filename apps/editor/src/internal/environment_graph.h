#pragma once

#include "internal/environment_graph_document.h"

#include <QDialog>
#include <QString>

class QComboBox;
class QLabel;
class QPushButton;
class QScrollArea;

namespace ludus::editor
{
class EnvironmentCanvas;

/// Native editor for the same project sources used by biome classify and inspect.
class EnvironmentGraph final : public QDialog
{
public:
    EnvironmentGraph(QWidget* parentOrNull, const QString& root);
    [[nodiscard]] const EnvironmentGraphDocument& GetDocument() const;
    void reject() override;

private:
    friend class EnvironmentCanvas;
    void openRecipe(int row);
    void refresh();
    void updateActions();
    bool canLeave();

    QString mRoot;
    EnvironmentGraphDocument mDocument;
    int mSelected = -1;
    QComboBox* mRecipes;
    QScrollArea* mView;
    QLabel* mStatus;
    QPushButton* mSave;
    QPushButton* mUndo;
    QPushButton* mRedo;
};

/// Open a modeless graph for the selected project's biome recipes.
void OpenEnvironmentGraph(QWidget& inoutParent, const QString& root);
} // namespace ludus::editor
