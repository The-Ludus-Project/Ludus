#include "internal/physical_camera_record.h"

#include <ludus/content/sequence_format/luseq.h>
#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/containers/span_compatibility.hpp>

#include <bit>

namespace ludus::content::sequence_content::internal
{
namespace format = sequence_format;
using foundation::float32;
using gameplay::camera::CameraEffectPolicy;
using gameplay::camera::CameraExposurePolicy;
using gameplay::camera::CameraExposurePriority;
using gameplay::camera::CameraFieldOfViewAuthority;
using gameplay::camera::CameraGateFit;
using gameplay::camera::CameraShutterAuthority;
using gameplay::camera::PhysicalCameraSettings;
using Word = format::PhysicalCameraWord;

namespace
{
/// A file tag is the enumerator plus one, so zero is never a tag. The assertions keep both owners in step.
template <typename EnumType>
constexpr uint32 GetTag(EnumType value) noexcept
{
    return static_cast<uint32>(value) + 1;
}
static_assert(GetTag(CameraGateFit::Fill) == format::GATE_FIT_FILL);
static_assert(GetTag(CameraGateFit::Overscan) == format::GATE_FIT_OVERSCAN);
static_assert(GetTag(CameraGateFit::Horizontal) == format::GATE_FIT_HORIZONTAL);
static_assert(GetTag(CameraGateFit::Vertical) == format::GATE_FIT_VERTICAL);
static_assert(GetTag(CameraFieldOfViewAuthority::VerticalFov) == format::FIELD_OF_VIEW_VERTICAL);
static_assert(GetTag(CameraFieldOfViewAuthority::FocalLength) == format::FIELD_OF_VIEW_FOCAL_LENGTH);
static_assert(GetTag(CameraShutterAuthority::ExposureTime) == format::SHUTTER_EXPOSURE_TIME);
static_assert(GetTag(CameraShutterAuthority::Angle) == format::SHUTTER_ANGLE);
static_assert(GetTag(CameraExposurePolicy::Physical) == format::EXPOSURE_PHYSICAL);
static_assert(GetTag(CameraExposurePolicy::Metered) == format::EXPOSURE_METERED);
static_assert(GetTag(CameraExposurePolicy::Manual) == format::EXPOSURE_MANUAL);
static_assert(GetTag(CameraExposurePriority::Aperture) == format::PRIORITY_APERTURE);
static_assert(GetTag(CameraExposurePriority::Shutter) == format::PRIORITY_SHUTTER);
static_assert(GetTag(CameraExposurePriority::Iso) == format::PRIORITY_ISO);
static_assert(GetTag(CameraEffectPolicy::Physical) == format::EFFECT_PHYSICAL);
static_assert(GetTag(CameraEffectPolicy::Off) == format::EFFECT_OFF);
static_assert(GetTag(CameraEffectPolicy::Override) == format::EFFECT_OVERRIDE);

/// Visit every stored setting with its word, so writing and reading cannot disagree about a field. An enumeration is
/// visited with its last tag.
template <typename SettingsType, typename VisitorType>
void VisitPhysicalCameraWords(SettingsType& inoutSettings, VisitorType& inoutVisitor) noexcept
{
    inoutVisitor.Visit(Word::SensorWidth, inoutSettings.Sensor.WidthMillimetres);
    inoutVisitor.Visit(Word::SensorHeight, inoutSettings.Sensor.HeightMillimetres);
    inoutVisitor.VisitTag(Word::GateFit, inoutSettings.Sensor.GateFit, format::GATE_FIT_VERTICAL);
    inoutVisitor.Visit(Word::AnamorphicSqueeze, inoutSettings.Sensor.AnamorphicSqueeze);
    inoutVisitor.VisitTag(Word::FieldOfViewAuthority, inoutSettings.Lens.Authority, format::FIELD_OF_VIEW_FOCAL_LENGTH);
    inoutVisitor.Visit(Word::FocalLength, inoutSettings.Lens.FocalLengthMillimetres);
    inoutVisitor.Visit(Word::FNumber, inoutSettings.Lens.FNumber);
    inoutVisitor.Visit(Word::TStop, inoutSettings.Lens.TStop);
    inoutVisitor.Visit(Word::FocusFlags, inoutSettings.Lens.IsFocusedAtInfinity);
    inoutVisitor.Visit(Word::FocusDistance, inoutSettings.Lens.FocusDistance);
    inoutVisitor.Visit(Word::BladeCount, inoutSettings.Lens.BladeCount);
    inoutVisitor.Visit(Word::BladeRotation, inoutSettings.Lens.BladeRotation);
    inoutVisitor.VisitTag(Word::ShutterAuthority, inoutSettings.Shutter.Authority, format::SHUTTER_ANGLE);
    inoutVisitor.Visit(Word::ExposureTime, inoutSettings.Shutter.ExposureTimeSeconds);
    inoutVisitor.Visit(Word::ShutterAngle, inoutSettings.Shutter.AngleDegrees);
    inoutVisitor.Visit(Word::FrameRate, inoutSettings.Shutter.FrameRate);
    inoutVisitor.Visit(Word::ShutterOffset, inoutSettings.Shutter.OffsetSeconds);
    inoutVisitor.Visit(Word::Iso, inoutSettings.Sensitivity.Iso);
    inoutVisitor.Visit(Word::ExposureCompensation, inoutSettings.Sensitivity.CompensationStops);
    inoutVisitor.VisitTag(Word::ExposurePolicy, inoutSettings.Exposure.Policy, format::EXPOSURE_MANUAL);
    inoutVisitor.VisitTag(Word::ExposurePriority, inoutSettings.Exposure.Priority, format::PRIORITY_ISO);
    inoutVisitor.Visit(Word::ManualExposureValue100, inoutSettings.Exposure.ManualExposureValue100);
    inoutVisitor.Visit(Word::MinimumFNumber, inoutSettings.Exposure.MinimumFNumber);
    inoutVisitor.Visit(Word::MaximumFNumber, inoutSettings.Exposure.MaximumFNumber);
    inoutVisitor.Visit(Word::MinimumExposureTime, inoutSettings.Exposure.MinimumExposureTimeSeconds);
    inoutVisitor.Visit(Word::MaximumExposureTime, inoutSettings.Exposure.MaximumExposureTimeSeconds);
    inoutVisitor.Visit(Word::MinimumIso, inoutSettings.Exposure.MinimumIso);
    inoutVisitor.Visit(Word::MaximumIso, inoutSettings.Exposure.MaximumIso);
    inoutVisitor.Visit(Word::HasWhiteBalance, inoutSettings.WhiteBalance.IsEnabled);
    inoutVisitor.Visit(Word::WhiteTemperature, inoutSettings.WhiteBalance.TemperatureKelvin);
    inoutVisitor.Visit(Word::WhiteTint, inoutSettings.WhiteBalance.TintDuv);
    inoutVisitor.VisitTag(Word::DepthOfField, inoutSettings.Effects.DepthOfField, format::EFFECT_OVERRIDE);
    inoutVisitor.Visit(Word::OverrideFNumber, inoutSettings.Effects.OverrideFNumber);
    inoutVisitor.VisitTag(Word::MotionBlur, inoutSettings.Effects.MotionBlur, format::EFFECT_OVERRIDE);
    inoutVisitor.Visit(Word::OverrideExposureTime, inoutSettings.Effects.OverrideExposureTimeSeconds);
    inoutVisitor.Visit(Word::MetresPerWorldUnit, inoutSettings.MetresPerWorldUnit);
}

class SettingWriter final
{
public:
    explicit SettingWriter(std::span<uint8> record) noexcept : mRecord(record) {}

    void Visit(Word word, float32 value) noexcept
    {
        writeWord(word, std::bit_cast<uint32>(value));
    }
    void Visit(Word word, uint32 value) noexcept
    {
        writeWord(word, value);
    }
    void Visit(Word word, bool isSet) noexcept
    {
        writeWord(word, isSet == true ? 1 : 0);
    }
    template <typename EnumType>
    void VisitTag(Word word, EnumType value, uint32) noexcept
    {
        writeWord(word, GetTag(value));
    }

private:
    void writeWord(Word word, uint32 value) noexcept
    {
        const std::span<uint8> bytes = mRecord.subspan(format::GetPhysicalCameraWordOffset(word), sizeof(uint32));
        [[maybe_unused]] const bool isWritten =
            foundation::TryWriteLittleEndian(value, foundation::MakeBorrowedView(bytes));
        LUDUS_ASSERT(isWritten == true);
    }
    std::span<uint8> mRecord;
};

class SettingReader final
{
public:
    explicit SettingReader(std::span<const uint8> record) noexcept : mRecord(record) {}

    void Visit(Word word, float32& outValue) noexcept
    {
        outValue = std::bit_cast<float32>(readWord(word));
    }
    void Visit(Word word, uint32& outValue) noexcept
    {
        outValue = readWord(word);
    }
    void Visit(Word word, bool& outIsSet) noexcept
    {
        const uint32 value = readWord(word);
        mIsWellFormed = mIsWellFormed == true && value <= 1;
        outIsSet = value == 1;
    }
    template <typename EnumType>
    void VisitTag(Word word, EnumType& outValue, uint32 lastTag) noexcept
    {
        const uint32 tag = readWord(word);
        if (tag == 0 || tag > lastTag)
        {
            mIsWellFormed = false;
            return;
        }
        outValue = static_cast<EnumType>(tag - 1);
    }
    [[nodiscard]] bool IsWellFormed() const noexcept
    {
        return mIsWellFormed;
    }

private:
    [[nodiscard]] uint32 readWord(Word word) const noexcept
    {
        const std::span<const uint8> bytes = mRecord.subspan(format::GetPhysicalCameraWordOffset(word), sizeof(uint32));
        uint32 value = 0;
        [[maybe_unused]] const bool isRead =
            foundation::TryReadLittleEndian(foundation::MakeBorrowedView(bytes), value);
        LUDUS_ASSERT(isRead == true);
        return value;
    }
    std::span<const uint8> mRecord;
    bool mIsWellFormed = true;
};
} // namespace

void WritePhysicalCameraRecord(uint64 bindingId,
                               const PhysicalCameraSettings& settings,
                               std::span<uint8> record) noexcept
{
    LUDUS_ASSERT(record.size() == format::PHYSICAL_CAMERA_RECORD_BYTES);
    [[maybe_unused]] const bool isWritten = foundation::TryWriteLittleEndian(
        bindingId,
        foundation::MakeBorrowedView(record.subspan(format::PHYSICAL_CAMERA_BINDING_FIELD, sizeof(uint64))));
    LUDUS_ASSERT(isWritten == true);
    SettingWriter writer(record);
    VisitPhysicalCameraWords(settings, writer);
}

bool TryReadPhysicalCameraRecord(std::span<const uint8> record,
                                 uint64& outBindingId,
                                 PhysicalCameraSettings& outSettings) noexcept
{
    LUDUS_ASSERT(record.size() == format::PHYSICAL_CAMERA_RECORD_BYTES);
    uint64 bindingId = 0;
    [[maybe_unused]] const bool isRead = foundation::TryReadLittleEndian(
        foundation::MakeBorrowedView(record.subspan(format::PHYSICAL_CAMERA_BINDING_FIELD, sizeof(uint64))),
        bindingId);
    LUDUS_ASSERT(isRead == true);
    PhysicalCameraSettings settings;
    settings.Lens.VerticalFov = 0;
    SettingReader reader(record);
    VisitPhysicalCameraWords(settings, reader);
    if (reader.IsWellFormed() == false)
    {
        return false;
    }
    outBindingId = bindingId;
    outSettings = settings;
    return true;
}
} // namespace ludus::content::sequence_content::internal
