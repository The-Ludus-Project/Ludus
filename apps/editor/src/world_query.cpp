#include "internal/world_query.h"

#include "internal/world_document.h"
#include "internal/world_workspace.h"

#include <ludus/foundation/parsing/json.hpp>

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QTreeWidget>
#include <QVBoxLayout>

namespace ludus::editor
{
namespace
{
using namespace content::identity_records;
namespace parsing = foundation::parsing;

[[nodiscard]] bool ReadDocument(const QJsonDocument& value, parsing::JsonDocument& outDocument)
{
    const QByteArray bytes = value.toJson(QJsonDocument::Compact);
    parsing::ParseError error;
    parsing::JsonLimits limits;
    limits.MaxInputBytes = WorldDocument::MAX_BYTES;
    limits.MaxObjectMembers = parsing::MAX_JSON_OBJECT_MEMBERS;
    return outDocument.Read({bytes.constData(), static_cast<foundation::usize>(bytes.size())}, error, limits) ==
           parsing::ParseStatus::Ok;
}

[[nodiscard]] bool SetId(content::ResourceId& outId, const QString& text)
{
    const QByteArray bytes = text.toUtf8();
    return outId.Set({bytes.constData(), static_cast<foundation::usize>(bytes.size())});
}

[[nodiscard]] QString DescribeRevision(const content::Digest& revision)
{
    constexpr qsizetype DISPLAY_BYTES = 6;
    return QString::fromLatin1(QByteArray(reinterpret_cast<const char*>(revision.Data), DISPLAY_BYTES).toHex());
}

class QueryDialog final : public QDialog
{
public:
    QueryDialog(WorldWorkspace& inoutWorkspace, const QStringList& selection)
        : QDialog(&inoutWorkspace), mWorkspace(inoutWorkspace), mSelection(selection)
    {
        setObjectName(QStringLiteral("worldQuery"));
        setWindowTitle(QStringLiteral("World Query"));
        setAttribute(Qt::WA_DeleteOnClose);
        QVBoxLayout* layout = new QVBoxLayout(this);
        QFormLayout* form = new QFormLayout;
        layout->addLayout(form);
        mSource.addItem(QStringLiteral("All entities"));
        mSource.addItem(QStringLiteral("Current selection"));
        mSource.setObjectName(QStringLiteral("worldQuerySource"));
        form->addRow(QStringLiteral("Source"), &mSource);
        QLineEdit* name = new QLineEdit(this);
        name->setObjectName(QStringLiteral("worldCollectionName"));
        name->setPlaceholderText(QStringLiteral("Collection name for this window"));
        QPushButton* capture = new QPushButton(QStringLiteral("Capture selection"), this);
        capture->setObjectName(QStringLiteral("worldCaptureSelection"));
        QHBoxLayout* collection = new QHBoxLayout;
        collection->addWidget(name, 1);
        collection->addWidget(capture);
        form->addRow(QStringLiteral("Collection"), collection);
        connect(capture, &QPushButton::clicked, this, [this, name]() {
            const QString id = name->text().trimmed();
            content::ResourceId key;
            if (id.isEmpty() == true || SetId(key, id) == false || mCollections.contains(id) == true)
            {
                mStatus.setText(QStringLiteral("Enter a unique collection name up to %1 UTF-8 bytes.")
                                    .arg(content::MAX_RESOURCE_ID_BYTES));
                return;
            }
            mCollections.insert(id, QJsonArray::fromStringList(mSelection));
            mSource.addItem(QStringLiteral("Collection · %1").arg(id), id);
            mSource.setCurrentIndex(mSource.count() - 1);
            name->clear();
        });
        mComponent.setObjectName(QStringLiteral("worldQueryComponent"));
        mTag.setObjectName(QStringLiteral("worldQueryTag"));
        form->addRow(QStringLiteral("Component"), &mComponent);
        form->addRow(QStringLiteral("Required tag"), &mTag);
        mEnabled.addItems({QStringLiteral("Any"), QStringLiteral("Enabled"), QStringLiteral("Disabled")});
        form->addRow(QStringLiteral("State"), &mEnabled);
        form->addRow(QStringLiteral("Kind or shape"), &mKind);
        mSingle.setText(QStringLiteral("Exactly one"));
        mCapacity.setRange(1, WorldDocument::MAX_ENTITIES);
        mCapacity.setValue(WorldDocument::MAX_ENTITIES);
        form->addRow(&mSingle, &mCapacity);
        mCapacity.setPrefix(QStringLiteral("Array limit  "));
        mStatus.setTextFormat(Qt::PlainText);
        mStatus.setWordWrap(true);
        layout->addWidget(&mStatus);
        mRows.setRootIsDecorated(false);
        mRows.setAlternatingRowColors(true);
        mRows.setHeaderLabels({QStringLiteral("Entity / stable key"), QStringLiteral("Field revision")});
        mRows.header()->setStretchLastSection(false);
        mRows.header()->setSectionResizeMode(0, QHeaderView::Stretch);
        mRows.header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
        layout->addWidget(&mRows);
        QDialogButtonBox* buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
        layout->addWidget(buttons);
        connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
        connect(&mWorkspace, &WorldWorkspace::RenderTargetChanged, this, &QDialog::reject);
        connect(&mWorkspace, &WorldWorkspace::DocumentChanged, this, [this]() {
            const WorldDocument& document = mWorkspace.Document();
            if (document.GetHistory().Revision() != mRevision || document.Schema() != mSchema ||
                (mSource.currentIndex() == 1 && mPreviousSelection != mSelection))
            {
                refresh();
            }
        });
        connect(&mComponent, &QComboBox::currentIndexChanged, this, [this]() {
            updateFilters();
            refresh();
        });
        connect(&mSource, &QComboBox::currentIndexChanged, this, [this]() {
            if (mSource.currentIndex() == 0 && mComponent.currentIndex() == 0 && mComponent.count() > 1)
            {
                mComponent.setCurrentIndex(1);
                return;
            }
            refresh();
        });
        for (QComboBox* choice : {&mTag, &mKind, &mEnabled})
        {
            connect(choice, &QComboBox::currentIndexChanged, this, [this]() { refresh(); });
        }
        connect(&mSingle, &QCheckBox::toggled, this, [this](bool isSingle) {
            mCapacity.setEnabled(isSingle == false);
            refresh();
        });
        connect(&mCapacity, &QSpinBox::valueChanged, this, [this]() { refresh(); });
        constexpr int WIDTH = 580;
        constexpr int HEIGHT = 420;
        resize(WIDTH, HEIGHT);
        refresh();
    }

private:
    void updateFilters()
    {
        const QSignalBlocker kindBlocker(&mKind);
        const QSignalBlocker enabledBlocker(&mEnabled);
        mKind.clear();
        mKind.addItem(QStringLiteral("Any"));
        mEnabled.setCurrentIndex(0);
        mEnabled.setEnabled(false);
        const QJsonObject definition = mWorkspace.Document().Component(mComponent.currentData().toString());
        QJsonArray choices;
        for (const QJsonValue field : definition.value(QStringLiteral("properties")).toArray())
        {
            const QJsonObject property = field.toObject();
            const QString id = property.value(QStringLiteral("id")).toString();
            if (id == QStringLiteral("enabled") &&
                property.value(QStringLiteral("type")).toString() == QStringLiteral("boolean"))
            {
                mEnabled.setEnabled(true);
            }
            if (id == QStringLiteral("kind") || (choices.isEmpty() == true && id == QStringLiteral("shape")))
            {
                choices = property.value(QStringLiteral("choices")).toArray();
            }
        }
        for (const QJsonValue choice : choices)
        {
            mKind.addItem(choice.toString(), choice.toString());
        }
        mKind.setEnabled(choices.isEmpty() == false);
    }

    void updateSchema()
    {
        const WorldDocument& world = mWorkspace.Document();
        if (mSchema == world.Schema())
        {
            return;
        }
        mSchema = world.Schema();
        const QSignalBlocker componentBlocker(&mComponent);
        const QSignalBlocker tagBlocker(&mTag);
        const QString previous = mComponent.currentData().toString();
        const QString previousTag = mTag.currentData().toString();
        mComponent.clear();
        mComponent.addItem(QStringLiteral("Any (list or collection)"));
        mTag.clear();
        mTag.addItem(QStringLiteral("Any"));
        for (const QJsonValue value : mSchema.value(QStringLiteral("components")).toArray())
        {
            const QJsonObject component = value.toObject();
            const QString id = component.value(QStringLiteral("id")).toString();
            mComponent.addItem(component.value(QStringLiteral("label")).toString(), id);
            if (component.value(QStringLiteral("properties")).toArray().isEmpty() == true)
            {
                mTag.addItem(id, id);
            }
        }
        if (previousTag.isEmpty() == false)
        {
            // A renamed or deleted tag leaves the list, so it stops filtering.
            mTag.setCurrentIndex(qMax(0, mTag.findData(previousTag)));
        }
        const foundation::int32 previousIndex = mComponent.findData(previous);
        if (previous.isEmpty() == false && previousIndex >= 0)
        {
            mComponent.setCurrentIndex(previousIndex);
            return;
        }
        if (world.GetProjectTags().isEmpty() == false)
        {
            mComponent.setCurrentIndex(mComponent.findData(world.GetProjectTags().last()));
        }
        else if (mComponent.count() > 1)
        {
            mComponent.setCurrentIndex(1);
        }
        updateFilters();
    }

    void refresh()
    {
        updateSchema();
        mRevision = mWorkspace.Document().GetHistory().Revision();
        mPreviousSelection = mSelection;
        mRows.clear();
        WorldQuery query;
        parsing::JsonDocument bindings;
        if (mSource.currentIndex() == 1)
        {
            query.Source = WorldQuerySource::Entities;
            if (ReadDocument(QJsonDocument(QJsonArray::fromStringList(mSelection)), bindings) == false)
            {
                mStatus.setText(QStringLiteral("Reduce the current selection and retry."));
                return;
            }
        }
        else if (mSource.currentIndex() > 1)
        {
            query.Source = WorldQuerySource::Collection;
            if (SetId(query.Collection, mSource.currentData().toString()) == false ||
                ReadDocument(QJsonDocument(mCollections), bindings) == false)
            {
                mStatus.setText(QStringLiteral("Reopen World Query and capture fewer collections."));
                return;
            }
        }
        query.Bindings = bindings.Root();
        if (SetId(query.Component, mComponent.currentData().toString()) == false ||
            SetId(query.Tag, mTag.currentData().toString()) == false ||
            SetId(query.Kind, mKind.currentData().toString()) == false)
        {
            mStatus.setText(QStringLiteral("Choose a shorter component, tag or kind."));
            return;
        }
        query.Enabled = static_cast<WorldQueryEnabled>(mEnabled.currentIndex());
        query.Cardinality =
            mSingle.isChecked() == true ? WorldQueryCardinality::ExactlyOne : WorldQueryCardinality::Array;
        query.Capacity = static_cast<foundation::usize>(mCapacity.value());
        WorldQueryResult result;
        QString error;
        if (ResolveEditorWorldQuery(mWorkspace.Document(), query, result, error) == false)
        {
            mStatus.setText(error);
            return;
        }
        mStatus.setText(QStringLiteral("Matches %1   ·   Membership %2")
                            .arg(result.Members.GetSize())
                            .arg(DescribeRevision(result.MembershipRevision)));
        for (const WorldQueryMember& member : result.Members)
        {
            const QString key = QString::fromUtf8(member.Key.Data);
            const QString label = mWorkspace.Document().GetQualifiedEntityName(key);
            QTreeWidgetItem* row = new QTreeWidgetItem(&mRows, {label, DescribeRevision(member.FieldRevision)});
            row->setToolTip(0, label);
        }
    }

    WorldWorkspace& mWorkspace;
    const QStringList& mSelection;
    foundation::uint64 mRevision = 0;
    QStringList mPreviousSelection;
    QJsonObject mSchema;
    QJsonObject mCollections;
    QComboBox mSource;
    QComboBox mComponent;
    QComboBox mTag;
    QComboBox mKind;
    QComboBox mEnabled;
    QCheckBox mSingle;
    QSpinBox mCapacity;
    QLabel mStatus;
    QTreeWidget mRows;
};
} // namespace

bool ResolveEditorWorldQuery(const WorldDocument& document,
                             const WorldQuery& query,
                             WorldQueryResult& outResult,
                             QString& outError)
{
    parsing::JsonDocument world;
    parsing::JsonDocument schema;
    if (document.Loaded() == false || ReadDocument(QJsonDocument(document.Draft()), world) == false ||
        ReadDocument(QJsonDocument(document.Schema()), schema) == false)
    {
        outError = QStringLiteral("Open a valid World within the document limits and retry.");
        return false;
    }
    IdentityRecordError error;
    if (ResolveWorldQuery(world.Root(), schema.Root(), query, outResult, error) != IdentityRecordStatus::Success)
    {
        outError = QString::fromUtf8(error.Message.Data);
        return false;
    }
    outError.clear();
    return true;
}

void WorldWorkspace::ShowWorldQuery()
{
    if (Document_.Loaded() == false)
    {
        Changed(QStringLiteral("Create or open a World before inspecting a query."));
        return;
    }
    QueryDialog* dialog = new QueryDialog(*this, mSelectedEntities);
    dialog->show();
}
} // namespace ludus::editor
