#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/content/render_graph_format/scene_domains.h>
#include <ludus/foundation/containers/static_array.hpp>

#include <QString>
#include <QWidget>

class QCheckBox;
class QLabel;
class QPushButton;

namespace ludus::editor
{
/// Per-role class choices of one Scene node, shared by Properties and the canvas's modal node Details. A role's own box
/// declares it; its class boxes say what the Scene supplies. The widget writes no files: the workspace's document owns
/// undo, save and validation. GUI thread only.
class RenderGraphSceneDomainsEditor final : public QWidget
{
    Q_OBJECT
public:
    /// @param intent Authored intent word; zero when the Scene declares nothing.
    /// @param suggestedIntent Declaration that the drawing graph satisfies, or zero to offer none.
    /// @param problem Why the authored declaration could not be read; empty when it was.
    RenderGraphSceneDomainsEditor(foundation::uint32 intent,
                                  foundation::uint32 suggestedIntent,
                                  const QString& problem,
                                  QWidget* parentOrNull = nullptr);
    /// The choices shown, as an intent word.
    [[nodiscard]] foundation::uint32 GetIntent() const noexcept;
    /// Show why the document rejected the last request, beside the controls, which keep the rejected choice.
    void ShowProblem(const QString& message);

Q_SIGNALS:
    /// Requests a new declaration, or none for a zero intent; no files are written by this widget.
    void IntentEdited(ludus::foundation::uint32 intent);

private:
    void edit(foundation::uint32 intent);
    void showIntent();

    foundation::uint32 mIntent;
    foundation::uint32 mSuggestedIntent;
    foundation::StaticArray<QCheckBox*, content::render_graph_format::SCENE_ROLE_COUNT> mRoles{};
    foundation::StaticArray<foundation::StaticArray<QCheckBox*, content::render_graph_format::SCENE_CLASS_COUNT>,
                            content::render_graph_format::SCENE_ROLE_COUNT>
        mClasses{};
    QPushButton* mSuggest;
    QPushButton* mClear;
    QLabel* mMessage;
};
} // namespace ludus::editor
