#pragma once

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/wave_tracing.hpp>

#include <QAtomicInt>
#include <QSharedPointer>
#include <QString>
#include <QVector>

class QWidget;

namespace ludus::editor
{
class RenderPreview;
struct RenderScene;

namespace wave_power
{
namespace math = foundation::math;
using foundation::float64;
using foundation::int32;
using foundation::int64;
using foundation::StaticArray;
using foundation::uint32;
using foundation::usize;
using graphics::renderer::WaveField;

inline constexpr int32 FACE_COUNT = 6;
inline constexpr int32 MAX_GRID = 1024;
inline constexpr int32 MIN_GRID = 8;
inline constexpr float64 MIN_WAVELENGTH_METRES = 0.000001;
inline constexpr float64 MAX_WAVELENGTH_METRES = 1;
inline constexpr float64 DEFAULT_WAVELENGTH_METRES = 0.005;
inline constexpr float64 DEFAULT_CLEARANCE_METRES = 0.15;
inline constexpr float64 PERCENT = 100;

struct Edge final
{
    float64 Offset = 0;
    float64 Low = 0;
    float64 High = 0;
    float64 Face = 0;
    bool IsHorizontal = false;
};

struct Screen final
{
    // Local coordinates relative to the point source's projection onto z = 0.
    QVector<Edge> Edges;
    math::Vector3d Minimum{};
    math::Vector3d Maximum{};
    float64 SourceHeight = 0;
    float64 WallDistance = 0;
    QString Name;
};

struct Flux final
{
    StaticArray<float64, FACE_COUNT> Faces{};
    float64 Net = 0;
    float64 Inward = 0;
    float64 Outward = 0;
};

struct Result final
{
    QString Error;
    Flux Power;
    QString Model;
    QString Units;
    float64 Reference = 1;
    float64 Wavelength = 0;
    int32 Grid = 0;
};

using Cancellation = QSharedPointer<QAtomicInt>;

struct Settings final
{
    float64 Wavelength = DEFAULT_WAVELENGTH_METRES;
    float64 Clearance = DEFAULT_CLEARANCE_METRES;
    int32 Grid = MIN_GRID;
    bool HasSpecularReflection = true;
    Cancellation Cancelled{};
};

[[nodiscard]] QString ExtractScreen(const RenderScene& scene, Screen& outScreen);
[[nodiscard]] Result MeasureScreen(const Screen& screen, Settings settings, float64 stepDivisor);
[[nodiscard]] Result ReadFields(const QString& path, const Cancellation& cancelled = {});
[[nodiscard]] QWidget* CreateView(RenderPreview* previewOrNull, QWidget* parentOrNull);
} // namespace wave_power
} // namespace ludus::editor
