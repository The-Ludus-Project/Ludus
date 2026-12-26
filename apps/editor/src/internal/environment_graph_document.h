#pragma once

#include "internal/document_history.h"

#include <ludus/content/procedural/biome/biome_classification.h>
#include <ludus/content/procedural/biome/biome_definition.h>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>

#include <QByteArray>
#include <QJsonObject>
#include <QList>
#include <QPoint>
#include <QString>
#include <QStringList>

class QDir;

namespace ludus::editor
{
/// EG7. Each source stays in its original file. Only the recipe's editor sidecar knows about positions and pins.
class EnvironmentGraphDocument final
{
public:
    /// Open an existing recipe and its project library. Keep the previous document if validation fails.
    bool Open(const QDir& root, const QString& recipePath);
    bool Save();
    bool Undo();
    bool Redo();
    [[nodiscard]] bool CanUndo() const;
    [[nodiscard]] bool CanRedo() const;
    [[nodiscard]] bool IsModified() const;
    [[nodiscard]] QString GetError() const;
    [[nodiscard]] const content::procedural::BiomeClassificationRecipe& GetRecipe() const;
    [[nodiscard]] const content::procedural::BiomeClassifier& GetClassifier() const;
    [[nodiscard]] foundation::BorrowedView<const content::procedural::BiomeDefinition> GetDefinitions() const;

    /// Replace a rule or recipe through the same validation and history transaction as its exposed controls.
    bool SetRule(foundation::usize index, const content::procedural::BiomeDefinition& rule);
    bool SetRecipe(const content::procedural::BiomeClassificationRecipe& recipe);
    [[nodiscard]] QPoint GetPosition(const QString& node, QPoint fallback) const;
    bool MoveNode(const QString& node, QPoint position);
    [[nodiscard]] bool IsWeightExposed(const QString& node) const;
    bool ExposeWeight(const QString& node, bool isExposed);

private:
    // Qt shares unchanged source bytes across history entries, including the original spelling on Undo.
    struct Snapshot final
    {
        QList<QByteArray> Sources; // Definitions in project order followed by the recipe.
        QJsonObject Layout;
        bool operator==(const Snapshot&) const = default;
    };

    bool compile(const Snapshot& candidate);
    bool commit(const Snapshot& candidate, const char* name);
    bool restore(bool isUndo);
    bool setLayout(const QString& node, const QJsonObject& data);

    QStringList mPaths;
    Snapshot mCurrent;
    Snapshot mSaved;
    QByteArray mLayoutBytes;
    DocumentHistory<Snapshot> mHistory;
    foundation::Array<content::procedural::BiomeDefinition> mDefinitions;
    content::procedural::BiomeClassificationRecipe mRecipe;
    content::procedural::BiomeClassifier mClassifier;
    QString mError;
};
} // namespace ludus::editor
