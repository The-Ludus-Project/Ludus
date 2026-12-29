#include "internal/world_demo_editor.h"

#include "internal/assembly_preview.h"
#include "internal/building_preview.h"
#include "internal/level.h"
#include "internal/region_preview.h"
#include "internal/world_demo_adapter.h"
#include "internal/world_demo_support.h"
#include "internal/world_document.h"
#include "internal/world_scatter_panel.h"

#include <ludus/foundation/base/core.h>

#include <QDialog>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonObject>
#include <QPushButton>
#include <QStringList>
#include <QVBoxLayout>
#include <QVector>

namespace ludus::editor
{
namespace
{
/// The Scatter tab: the sample's scatter panel for the open World-demo World and its sibling rooms.
class WorldDemoScatterView final : public WorldDemoScatterTab
{
public:
    explicit WorldDemoScatterView(QWidget* parent) : WorldDemoScatterTab(parent), mPanel(new WorldScatterPanel(this))
    {
        QVBoxLayout* layout = new QVBoxLayout(this);
        layout->setContentsMargins(0, 0, 0, 0);
        QPushButton* trial = new QPushButton(QStringLiteral("Inspect courtyard building trial…"), this);
        layout->addWidget(trial);
        connect(trial, &QPushButton::clicked, this, [this] {
            QDialog* preview = CreateBuildingPreview(*this);
            preview->setAttribute(Qt::WA_DeleteOnClose);
            preview->open();
        });
        QPushButton* assemblyTrial = new QPushButton(QStringLiteral("Inspect character && assembly trial…"), this);
        layout->addWidget(assemblyTrial);
        connect(assemblyTrial, &QPushButton::clicked, this, [this] {
            QDialog* preview = CreateAssemblyPreview(*this);
            preview->setAttribute(Qt::WA_DeleteOnClose);
            preview->open();
        });
        QPushButton* region = new QPushButton(QStringLiteral("Inspect regional crossing trial…"), this);
        layout->addWidget(region);
        connect(region, &QPushButton::clicked, this, [this] {
            QDialog* preview = CreateRegionPreview(*this);
            preview->setAttribute(Qt::WA_DeleteOnClose);
            preview->open();
        });
        layout->addWidget(mPanel);
        connect(mPanel, &WorldScatterPanel::SavedRecordChanged, this, &WorldDemoScatterTab::RecordChanged);
    }

    void ShowWorld(const WorldDocument& document, const QString& path) override
    {
        bool isChanged = document.Draft() != mShownDraft;
        if (path != mRoomsPath)
        {
            // The other World-demo rooms beside the open World share its generation session, so a retry can reuse
            // their cached layers. They are read once per opened World; the open room always comes from the draft.
            mRoomsPath = path;
            isChanged = true;
            readSiblingRooms(path);
        }
        if (isChanged == false)
        {
            return;
        }
        mShownDraft = document.Draft();
        world_demo::Level level;
        QString error;
        if (ProjectWorldDemo(document, level, error) == false)
        {
            mPanel->ShowRoomsUnavailable(
                QStringLiteral("The open World's scatter cannot be generated: %1 The previous rooms are still shown.")
                    .arg(error));
            return;
        }
        mPanel->SetOpenRoom(level, QFileInfo(path).fileName());
    }

    void ForgetShownDraft() noexcept override
    {
        mShownDraft = QJsonObject{};
    }

    [[nodiscard]] bool TryGetRecord(QJsonValue& outMember, QString& outError) const override
    {
        world_demo::RoomScatterGeneration record;
        if (mPanel->TryGetOpenRoomRecord(record) == false)
        {
            outError = QStringLiteral("The open room's scatter cannot be saved: it has more overrides or accepted "
                                      "placements than a World-demo room holds. Remove overrides or lower the "
                                      "layers' candidates, then publish again.");
            return false;
        }
        outMember = MakeScatterGenerationJson(record);
        return true;
    }

    void ShowRecordRefused(const QString& reason) override
    {
        mPanel->ShowRecordRefused(reason);
    }

private:
    void readSiblingRooms(const QString& path)
    {
        QVector<world_demo::Level> siblings;
        QStringList sources;
        const QFileInfo open(path);
        const QDir directory = open.absoluteDir();
        for (const QFileInfo& file : directory.entryInfoList({QStringLiteral("*.world.json")}, QDir::Files, QDir::Name))
        {
            if (file.canonicalFilePath() == open.canonicalFilePath())
            {
                continue;
            }
            QFile source(file.filePath());
            if (source.size() > static_cast<qint64>(world_demo::LEVEL_TEXT_CAPACITY_BYTES) ||
                source.open(QIODevice::ReadOnly) == false)
            {
                continue;
            }
            const QByteArray bytes = source.readAll();
            world_demo::Level level;
            // A sibling that is not a valid World-demo room is not part of the session; it never blocks the open one.
            if (world_demo::ReadLevel({bytes.constData(), static_cast<foundation::usize>(bytes.size())}, level).Error ==
                    world_demo::LevelError::None &&
                level.HasScatter == true)
            {
                siblings.append(level);
                sources.append(file.fileName());
            }
        }
        mPanel->SetSiblingRooms(foundation::Move(siblings), foundation::Move(sources));
    }

    WorldScatterPanel* mPanel;
    /// The World whose sibling rooms the panel holds, and the draft it last generated from.
    QString mRoomsPath;
    QJsonObject mShownDraft;
};

class WorldDemoEditorSupport final : public WorldDemoSupport
{
public:
    [[nodiscard]] bool ReadSchema(QByteArray& outSchema, QString& outError) const override
    {
        QFile builtin(QStringLiteral(":/world-demo/world.schema.json"));
        if (builtin.open(QIODevice::ReadOnly) == false)
        {
            outError = QStringLiteral("The World demo schema is unavailable. Reinstall the Editor and retry.");
            return false;
        }
        outSchema = builtin.readAll();
        return true;
    }

    [[nodiscard]] bool ImportLegacy(WorldDocument& inoutDocument,
                                    const foundation::identity::EntropySource& entropy,
                                    const QByteArray& source,
                                    QString& outError) const override
    {
        return ImportWorldDemo(inoutDocument, entropy, source, outError);
    }

    [[nodiscard]] bool CheckWorld(const WorldDocument& document, QString& outError) const override
    {
        world_demo::Level projection;
        return ProjectWorldDemo(document, projection, outError);
    }

    [[nodiscard]] bool IsScatterGenerationValid(const QByteArray& member) const override
    {
        world_demo::RoomScatterGeneration record;
        return world_demo::ReadScatterGenerationRecord(
            {member.constData(), static_cast<foundation::usize>(member.size())},
            record);
    }

    [[nodiscard]] bool LoadScene(const WorldDocument& document, RenderScene& outScene, QString& outError) const override
    {
        return LoadWorldDemoScene(document, outScene, outError);
    }

    [[nodiscard]] WorldDemoScatterTab* CreateScatterTab(QWidget* parent) const override
    {
        return new WorldDemoScatterView(parent);
    }
};
} // namespace

void RegisterWorldDemoSupport() noexcept
{
    static const WorldDemoEditorSupport WORLD_DEMO_SUPPORT;
    SetWorldDemoSupport(&WORLD_DEMO_SUPPORT);
}
} // namespace ludus::editor
