#pragma once

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/math/vector.hpp>

#include <QJsonArray>
#include <QJsonObject>
#include <QLatin1StringView>
#include <QString>
#include <QWidget>

QT_BEGIN_NAMESPACE
class QComboBox;
class QDoubleSpinBox;
class QFormLayout;
class QPushButton;
QT_END_NAMESPACE

// Wind group of the Environment tool: the height profile, speed cap, travelling gust and wind sources of the World
// climate (WORLD_CLIMATE_WIND). See docs/modules/gameplay/weather.md#edit-a-climate-in-the-environment-tool.
namespace ludus::editor
{
/// Edits a copy of the climate's wind and reports every change. It validates nothing: the Environment tool cooks the
/// changed climate and shows failures with their repair.
class WorldWindFields final : public QWidget
{
    Q_OBJECT

public:
    explicit WorldWindFields(QWidget* parentOrNull = nullptr);

    /// Show a climate's wind.
    /// @param wind Wind object, or an empty object for a climate without wind, which shows the default wind.
    /// @param newSourceCenterWorld Where Add places a new source.
    void SetWind(const QJsonObject& wind, const foundation::math::Vector3d& newSourceCenterWorld);

Q_SIGNALS:
    /// The user changed the wind. An empty object removes it from the climate.
    void WindEdited(const QJsonObject& wind);
    /// The user's action was refused; the message names the repair.
    void Refused(const QString& message);

private:
    void rebuildProfile();
    void rebuildSources(int selected);
    void rebuildSourceFields();
    void editWind(const QJsonObject& wind);
    void editSource(QLatin1StringView key, const QJsonValue& value);
    void changeSourceKind(bool isRadial);
    void addSource();
    void removeSource();
    [[nodiscard]] QJsonArray getSources() const;

    QJsonObject mWind;
    foundation::math::Vector3d mNewSourceCenterWorld;
    bool mHasWind = false;

    QFormLayout* mProfileForm;
    QPushButton* mReset;
    QComboBox* mSources;
    QWidget* mSourceFields;
    QFormLayout* mSourceForm;
};
} // namespace ludus::editor
