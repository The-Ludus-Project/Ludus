#include "internal/ui_workflow.h"
#include "panel.hpp"

#include <ludus/foundation/containers/static_array.hpp>

#include <QCheckBox>
#include <QColorDialog>
#include <QComboBox>
#include <QDialog>
#include <QFile>
#include <QFileDialog>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSaveFile>
#include <QScrollArea>
#include <QSpinBox>
#include <QTextCursor>
#include <QTextDocument>
#include <QVBoxLayout>

namespace ludus::editor
{
namespace
{
using namespace settings;
constexpr int32 DIALOG_WIDTH = 1160;
constexpr int32 DIALOG_HEIGHT = 820;
constexpr int32 MIN_WIDTH = 160;
constexpr int32 MAX_WIDTH = 3840;
constexpr int32 INSPECTION_HEIGHT = 160;
constexpr int32 PRECISION = 2;
constexpr int32 FIRST_LOCAL = 2;
constexpr int32 LAST_LOCAL = 3;
constexpr int32 STATE_COUNT = 3;
constexpr int32 CONTROL_COUNT = 2;
constexpr qint64 READ_LIMIT = ui::MAX_DOCUMENT_BYTES + 1;

QString GetToken(int32 scope)
{
    return scope == 0 ? QStringLiteral("normal") : QStringLiteral("focused");
}

usize GetButton(int32 scope)
{
    return scope == LAST_LOCAL ? LAST_BUTTON : FIRST_BUTTON;
}

QByteArray Revise(const QByteArray& source, const QString& variant, int32 scope, const QColor& color)
{
    QJsonObject root = QJsonDocument::fromJson(source).object();
    const QJsonArray rgb{color.red(), color.green(), color.blue()};
    if (scope < FIRST_LOCAL)
    {
        QJsonObject themes = root.value(QStringLiteral("themes")).toObject();
        QJsonObject theme = themes.value(variant).toObject();
        theme.insert(GetToken(scope), rgb);
        themes.insert(variant, theme);
        root.insert(QStringLiteral("themes"), themes);
    }
    else
    {
        QJsonArray nodes = root.value(QStringLiteral("nodes")).toArray();
        const qsizetype index = static_cast<qsizetype>(GetButton(scope));
        QJsonObject node = nodes.at(index).toObject();
        node.insert(GetToken(scope), rgb);
        nodes.replace(index, node);
        root.insert(QStringLiteral("nodes"), nodes);
    }
    return QJsonDocument(root).toJson();
}

class UiWorkflow final : public QDialog
{
public:
    UiWorkflow(QWidget& inoutOwner, const QString& path, const QByteArray& source)
        : QDialog(&inoutOwner), mPath(path), mAccepted(source)
    {
        setWindowTitle(QStringLiteral("UI Settings · %1").arg(path));
        resize(DIALOG_WIDTH, DIALOG_HEIGHT);
        QHBoxLayout* columns = new QHBoxLayout(this);
        QVBoxLayout* left = new QVBoxLayout();
        columns->addLayout(left, 1);
        left->addWidget(new QLabel(QStringLiteral("Editable v1 document · Undo with Ctrl/Cmd+Z")));
        left->addWidget(&mSource);
        mSource.setPlainText(QString::fromUtf8(source));
        mSource.setObjectName(QStringLiteral("uiSource"));
        QPushButton* save = new QPushButton(QStringLiteral("Save and publish"));
        save->setObjectName(QStringLiteral("uiSave"));
        mPreview.setObjectName(QStringLiteral("uiPreview"));
        mVariant.setObjectName(QStringLiteral("uiVariant"));
        mScope.setObjectName(QStringLiteral("uiScope"));
        mPick.setObjectName(QStringLiteral("uiPick"));
        mRepair.setObjectName(QStringLiteral("uiRepair"));
        mMessage.setObjectName(QStringLiteral("uiMessage"));
        left->addWidget(save);
        QPushButton* revert = new QPushButton(QStringLiteral("Restore saved revision…"));
        left->addWidget(revert);
        QVBoxLayout* right = new QVBoxLayout();
        columns->addLayout(right, 2);
        QHBoxLayout* options = new QHBoxLayout();
        right->addLayout(options);
        mVariant.addItems({QStringLiteral("Authored default"), QStringLiteral("High contrast")});
        options->addWidget(&mVariant);
        mExpanded.setText(QStringLiteral("Expanded · de"));
        options->addWidget(&mExpanded);
        mWidth.setRange(MIN_WIDTH, MAX_WIDTH);
        mWidth.setValue(DEFAULT_WIDTH);
        mWidth.setSuffix(QStringLiteral(" logical px"));
        options->addWidget(&mWidth);
        QScrollArea* scroll = new QScrollArea();
        scroll->setWidget(&mPreview);
        right->addWidget(scroll, 1);
        mMessage.setTextFormat(Qt::PlainText);
        mMessage.setWordWrap(true);
        right->addWidget(&mMessage);
        mInspector.setReadOnly(true);
        mInspector.setMaximumHeight(INSPECTION_HEIGHT);
        right->addWidget(&mInspector);
        QHBoxLayout* swatch = new QHBoxLayout();
        right->addLayout(swatch);
        mScope.addItems({QStringLiteral("Shared normal"),
                         QStringLiteral("Shared focused"),
                         QStringLiteral("Local focused · first"),
                         QStringLiteral("Local focused · second")});
        swatch->addWidget(&mScope);
        swatch->addWidget(&mPick);
        swatch->addWidget(&mRepair);
        QGridLayout* states = new QGridLayout();
        right->addLayout(states);
        for (int32 i = 0; i < CONTROL_COUNT * STATE_COUNT; ++i)
        {
            QLabel& cell = mStates[static_cast<usize>(i)];
            cell.setAutoFillBackground(true);
            cell.setAlignment(Qt::AlignCenter);
            cell.setTextFormat(Qt::PlainText);
            states->addWidget(&cell, i / STATE_COUNT, i % STATE_COUNT);
        }
        connect(&mPick, &QPushButton::clicked, this, [this]() { editSwatch(false); });
        connect(&mRepair, &QPushButton::clicked, this, [this]() { editSwatch(true); });
        connect(&mSource, &QPlainTextEdit::textChanged, this, [this]() { refresh(); });
        connect(&mWidth, &QSpinBox::valueChanged, this, [this]() { refresh(); });
        connect(&mExpanded, &QCheckBox::toggled, this, [this]() { refresh(); });
        connect(&mVariant, &QComboBox::currentIndexChanged, this, [this]() { refresh(); });
        connect(&mScope, &QComboBox::currentIndexChanged, this, [this]() { refresh(); });
        connect(save, &QPushButton::clicked, this, [this]() { saveDocument(); });
        connect(revert, &QPushButton::clicked, this, [this]() {
            if (confirmDiscard() == true)
            {
                replaceSource(mAccepted);
            }
        });
        refresh();
    }

protected:
    void reject() override
    {
        if (confirmDiscard() == true)
        {
            QDialog::reject();
        }
    }

private:
    bool confirmDiscard()
    {
        if (mSource.toPlainText().toUtf8() == mAccepted)
        {
            return true;
        }
        return QMessageBox::question(this,
                                     QStringLiteral("UI Settings"),
                                     QStringLiteral("Discard all unsaved changes to %1?").arg(mPath),
                                     QMessageBox::Discard | QMessageBox::Cancel,
                                     QMessageBox::Cancel) == QMessageBox::Discard;
    }

    void replaceSource(const QByteArray& source)
    {
        QTextCursor cursor(mSource.document());
        cursor.beginEditBlock();
        cursor.select(QTextCursor::Document);
        cursor.insertText(QString::fromUtf8(source));
        cursor.endEditBlock();
    }

    void saveDocument()
    {
        const QByteArray source = mSource.toPlainText().toUtf8();
        if (preview(source) == false)
        {
            return;
        }
        QFile disk(mPath);
        if (disk.open(QIODevice::ReadOnly) == false || disk.read(READ_LIMIT) != mAccepted)
        {
            mMessage.setText(
                QStringLiteral("The disk revision changed. Copy your draft and reopen the file before saving."));
            return;
        }
        disk.close();
        QSaveFile output(mPath);
        if (output.open(QIODevice::WriteOnly) == false || output.write(source) != source.size() ||
            output.commit() == false)
        {
            mMessage.setText(QStringLiteral("Save failed. Check available space and write access to %1.").arg(mPath));
            return;
        }
        mAccepted = source;
        refresh();
    }

    void editSwatch(bool shouldRepair)
    {
        const QByteArray source = mSource.toPlainText().toUtf8();
        if (preview(source) == false)
        {
            return;
        }
        const int32 scope = mScope.currentIndex();
        const ui::Document& document = mPreview.GetDocument();
        const QString variant = QString::fromUtf8(document.Variant.GetData());
        const ui::Color current =
            scope == 0 ? document.Theme.Normal
                       : (scope == 1 ? document.Theme.Focused : document.Nodes[GetButton(scope)].Focused);
        QColorDialog picker(EncodeColor(current), this);
        picker.setOption(QColorDialog::DontUseNativeDialog);
        picker.setWindowTitle(QStringLiteral("%1 · OK applies one draft edit").arg(mScope.currentText()));
        connect(&picker, &QColorDialog::currentColorChanged, this, [this, source, variant, scope](const QColor& color) {
            preview(Revise(source, variant, scope, color));
        });
        if (shouldRepair == true)
        {
            const ui::Color black{0, 0, 0, 1};
            picker.setCurrentColor(MeasureContrast(document.Theme.Text, black) >= TEXT_TARGET ? Qt::black : Qt::white);
        }
        if (picker.exec() == QDialog::Accepted && picker.currentColor().rgb() != EncodeColor(current).rgb())
        {
            replaceSource(Revise(source, variant, scope, picker.currentColor()));
        }
        refresh();
    }

    void refresh()
    {
        preview(mSource.toPlainText().toUtf8());
    }

    bool preview(const QByteArray& source)
    {
        const Selection selection{ .IsHigh = mVariant.currentIndex() == 1, .IsExpanded = mExpanded.isChecked() };
        const ui::Viewport viewport{{0, 0, static_cast<float32>(mWidth.value()), DEFAULT_HEIGHT}};
        const bool isValid = mPreview.Reload(source, selection, viewport);
        mPick.setEnabled(isValid);
        mRepair.setEnabled(isValid);
        const QString revision = QStringLiteral("Draft %1").arg(mSource.document()->revision());
        if (isValid == false)
        {
            mMessage.setText(revision + QStringLiteral(" rejected · ") + mPreview.GetError());
            mInspector.setPlainText(QStringLiteral("Preview retains the last valid layout. Repair the draft above."));
            for (QLabel& cell : mStates)
            {
                cell.clear();
            }
            return false;
        }
        mPreview.resize(mWidth.value(), DEFAULT_HEIGHT);
        mInspector.setPlainText(mPreview.Inspect());
        mMessage.setText((source == mAccepted ? QStringLiteral("Saved") : revision) +
                         QStringLiteral(" · * marks the selected scope. Text target 4.5, ring target 3.\n") +
                         showStates());
        return true;
    }

    QString showStates()
    {
        const ui::Document& document = mPreview.GetDocument();
        const ui::DocumentTheme& theme = document.Theme;
        const int32 scope = mScope.currentIndex();
        QString warning;
        usize cell = 0;
        for (const usize index : {FIRST_BUTTON, LAST_BUTTON})
        {
            const ui::DocumentNode& node = document.Nodes[index];
            for (int32 state = 0; state < STATE_COUNT; ++state)
            {
                const bool isFocused = state == 1;
                const bool isLocal = isFocused == true && node.HasFocusOverride == true;
                const bool isSelected = scope < FIRST_LOCAL ? state == scope && isLocal == false
                                                            : isFocused == true && index == GetButton(scope);
                const ui::Color fill = ui::ResolveFill(theme, node, state != 2, isFocused);
                const float64 ratio = MeasureContrast(theme.Text, fill);
                const float64 ring = MeasureContrast(theme.Ring, fill);
                const QString token = state == 2 ? QStringLiteral("disabled") : GetToken(state);
                const QString origin = isLocal == true ? QStringLiteral("local") : QStringLiteral("theme");
                QLabel& label = mStates[cell++];
                QPalette palette = label.palette();
                palette.setColor(QPalette::Window, EncodeColor(fill));
                palette.setColor(QPalette::WindowText, EncodeColor(theme.Text));
                label.setPalette(palette);
                label.setText(QStringLiteral("%1 #%2 %3\n%4 %5\nText %6%7")
                                  .arg(isSelected == true ? QStringLiteral("*") : QString())
                                  .arg(node.Id)
                                  .arg(GetLabel(node))
                                  .arg(origin, token)
                                  .arg(ratio, 0, 'f', PRECISION)
                                  .arg(isFocused == true ? QStringLiteral(" · Ring %1").arg(ring, 0, 'f', PRECISION)
                                                         : QString()));
                if (ratio < TEXT_TARGET || (isFocused == true && ring < RING_TARGET))
                {
                    warning += QStringLiteral("#%1 %2.%3 · text %4, ring %5. Select this scope and preview a repair. ")
                                   .arg(node.Id)
                                   .arg(origin, token)
                                   .arg(ratio, 0, 'f', PRECISION)
                                   .arg(ring, 0, 'f', PRECISION);
                }
            }
        }
        return warning;
    }

    QString mPath;
    QByteArray mAccepted;
    QPlainTextEdit mSource;
    Panel mPreview;
    QComboBox mVariant;
    QCheckBox mExpanded;
    QSpinBox mWidth;
    QLabel mMessage;
    QPlainTextEdit mInspector;
    QComboBox mScope;
    QPushButton mPick{QStringLiteral("Edit RGB…")};
    QPushButton mRepair{QStringLiteral("Preview repair…")};
    foundation::StaticArray<QLabel, CONTROL_COUNT * STATE_COUNT> mStates;
};
} // namespace

void OpenUiWorkflow(QWidget& inoutOwner, const QString& directory)
{
    const QString path = QFileDialog::getOpenFileName(&inoutOwner,
                                                      QStringLiteral("Open settings panel"),
                                                      directory,
                                                      QStringLiteral("UI documents (*.ui.json)"));
    if (path.isEmpty() == true)
    {
        return;
    }
    (void)OpenUiSourceOrNull(inoutOwner, path);
}

QDialog* OpenUiSourceOrNull(QWidget& inoutOwner, const QString& path)
{
    QFile file(path);
    if (file.open(QIODevice::ReadOnly) == false || file.size() > static_cast<qint64>(ui::MAX_DOCUMENT_BYTES))
    {
        QMessageBox::warning(
            &inoutOwner,
            QStringLiteral("UI Settings"),
            QStringLiteral("Select a readable v1 document of at most %1 bytes.").arg(ui::MAX_DOCUMENT_BYTES));
        return nullptr;
    }
    UiWorkflow* dialog = new UiWorkflow(inoutOwner, path, file.read(READ_LIMIT));
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->show();
    return dialog;
}
} // namespace ludus::editor
