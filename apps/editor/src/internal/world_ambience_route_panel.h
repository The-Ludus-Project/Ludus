#pragma once

#include <ludus/content/ambience/ambience_zones.h>
#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/gameplay/ambience/ambience_mixer.h>
#include <ludus/gameplay/ambience/ambience_route.h>

#include <QString>
#include <QTimer>
#include <QWidget>

#include <QtGlobal>

QT_BEGIN_NAMESPACE
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QPlainTextEdit;
class QPushButton;
class QSlider;
class QTreeWidget;
QT_END_NAMESPACE

namespace ludus::editor
{
class WorldAmbienceAudition;
class WorldAmbienceRoutePlot;

/// Read route points, one "x, y, z" in metres per line. Blank lines are ignored.
/// @param outPointsWorld Replaced only on success.
/// @param outError On failure, names the line and the repair.
[[nodiscard]] bool TryReadAmbienceRoute(const QString& text,
                                        foundation::Array<foundation::math::Vector3d>& outPointsWorld,
                                        QString& outError);
/// Route text through the middle of every zone that is heard, in zone order.
[[nodiscard]] QString MakeAmbienceRoute(const content::ambience::AmbienceZones& zones);

/// Walks a route through the zones and shows what a listener on it hears, with or without sound.
class WorldAmbienceRoutePanel final : public QWidget
{
    Q_OBJECT
public:
    /// @param contentDirectory The project's Audio content, for Listen.
    WorldAmbienceRoutePanel(const QString& contentDirectory, QWidget* parentOrNull);
    ~WorldAmbienceRoutePanel() override;

    /// Zones to walk through; copied. Keeps the listener's place and stops Listen, whose zones would be old.
    void SetZones(const content::ambience::AmbienceZones& zones);
    /// Time of day at the listener.
    void SetSolarHour(foundation::float64 hour);
    /// Route text, as in TryReadAmbienceRoute.
    [[nodiscard]] QString GetRoute() const;
    void SetRoute(const QString& route);
    /// Move the listener to a distance along the route.
    void SetListenerMetres(foundation::float64 metres);
    /// The last walk. Empty while the route has a problem.
    [[nodiscard]] const gameplay::ambience::AmbienceRouteTrace& GetTrace() const noexcept;

private:
    void buildFields();
    void buildResults();
    void walkRoute();
    void showTransitions();
    void showListener();
    void setListening(bool isListening);
    void setWalking(bool isWalking);
    void advance();
    [[nodiscard]] const gameplay::ambience::AmbienceRouteLeg& getLeg() const;
    [[nodiscard]] content::ambience::AmbienceConditions getConditions() const;
    [[nodiscard]] QString getCueName(foundation::uint32 cue) const;

    content::ambience::AmbienceZones mZones;
    gameplay::ambience::AmbienceRouteTrace mTrace;
    gameplay::ambience::AmbienceMixer mInspector;
    QString mContentDirectory;
    foundation::core::UniquePtr<WorldAmbienceAudition> mAudition;
    QTimer mRefreshTimer;
    QTimer mWalkTimer;
    QPlainTextEdit* mRouteOrNull = nullptr;
    QDoubleSpinBox* mSpeedOrNull = nullptr;
    QDoubleSpinBox* mHourOrNull = nullptr;
    QDoubleSpinBox* mPrecipitationOrNull = nullptr;
    QDoubleSpinBox* mWindOrNull = nullptr;
    QComboBox* mDirectionOrNull = nullptr;
    QPushButton* mWalkOrNull = nullptr;
    QPushButton* mListenOrNull = nullptr;
    WorldAmbienceRoutePlot* mPlotOrNull = nullptr;
    QSlider* mListenerOrNull = nullptr;
    QLabel* mListenerTextOrNull = nullptr;
    QTreeWidget* mContributionsOrNull = nullptr;
    QTreeWidget* mTransitionsOrNull = nullptr;
    QLabel* mStatusOrNull = nullptr;
};
} // namespace ludus::editor
