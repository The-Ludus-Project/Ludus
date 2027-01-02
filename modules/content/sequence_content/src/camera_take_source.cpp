// Reader, writer and validation for the recorded camera take document.
// The schema is documented in docs/architecture/phone-performance-capture.md#handheld-direction.

#include <ludus/content/sequence_content/camera_take.h>

#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/parsing/json.hpp>

#include <initializer_list>

#include "internal/sequence_content_common.h"
#include "internal/source_writer.h"

namespace ludus::content::sequence_content
{
namespace camera = gameplay::camera;
namespace math = foundation::math;
namespace parsing = foundation::parsing;
using foundation::float32;
using foundation::float64;
using internal::FieldPath;
using internal::SourceWriter;
using parsing::JsonValue;
using Status = SequenceContentStatus;

namespace
{
/// Parser workspace for a maximal take, as for a sequence source.
constexpr usize MAX_TAKE_WORKSPACE_BYTES = MAX_CAMERA_TAKE_BYTES * 16; // ludus-style: magic-number yyjson estimate
/// Deepest nesting: root, calibrations, calibration, lens_to_device, position, number.
constexpr usize MAX_TAKE_DEPTH = 6;
constexpr usize VECTOR3_COMPONENTS = 3;
constexpr usize QUATERNION_COMPONENTS = 4;
constexpr usize QUATERNION_W_INDEX = 3;
constexpr std::string_view SEQUENCE_LENS = "sequence";
constexpr std::string_view DEVICE_LENS = "device";

bool IsValidPose(const camera::CameraPose& pose) noexcept
{
    return camera::ValidateCameraSample({ .Pose = pose }) == camera::CameraStatus::Success;
}

/// Reads one take, recording the first failure and its field.
class TakeReader final
{
public:
    TakeReader(CameraTake& outTake, SequenceContentError& outError) noexcept : mTake(outTake), mError(outError) {}

    [[nodiscard]] Status ReadRoot(JsonValue root) noexcept
    {
        std::string_view format;
        uint64 version = 0;
        if (root.Get("format").String(format) == false || format != CAMERA_TAKE_FORMAT ||
            root.Get("version").Integer(version) == false || version != CAMERA_TAKE_VERSION)
        {
            return internal::FailWithReason(mError,
                                            Status::UnsupportedVersion,
                                            FieldPath("format"),
                                            "Choose a version 1 Ludus camera take.");
        }
        if (readMembers(root,
                        {"format", "version", "device", "lens", "calibrations", "samples"},
                        {"start_to_world", "subject", "marks"},
                        FieldPath("take")) == false ||
            readDevice(root.Get("device")) == false || readLens(root.Get("lens")) == false ||
            readPlacement(root) == false || readCalibrations(root.Get("calibrations")) == false ||
            readSamples(root.Get("samples")) == false ||
            (root.Get("marks").Valid() == true && readMarks(root.Get("marks")) == false))
        {
            return mError.Status;
        }
        return Status::Success;
    }

private:
    bool fail(Status status, const FieldPath& path, std::string_view reason) noexcept
    {
        static_cast<void>(internal::FailWithReason(mError, status, path, reason));
        return false;
    }

    /// Require every member of `required`, allow those of `optional` and reject all others.
    bool readMembers(JsonValue object,
                     std::initializer_list<std::string_view> required,
                     std::initializer_list<std::string_view> optional,
                     const FieldPath& path) noexcept
    {
        if (object.Object() == false)
        {
            return fail(Status::Malformed, path, "Record an object here.");
        }
        for (const std::string_view name : required)
        {
            if (object.Get(name).Valid() == false)
            {
                return fail(Status::Malformed, path.Member(name), "Add this required member.");
            }
        }
        for (usize index = 0; index < object.MemberCount(); ++index)
        {
            std::string_view key;
            JsonValue value;
            bool isKnown = object.MemberAt(index, key, value) == false;
            for (const std::string_view name : required)
            {
                isKnown = isKnown == true || name == key;
            }
            for (const std::string_view name : optional)
            {
                isKnown = isKnown == true || name == key;
            }
            if (isKnown == false)
            {
                return fail(Status::Malformed, path.Member(key), "Remove this unknown member.");
            }
        }
        return true;
    }

    bool readInteger(JsonValue object, std::string_view key, const FieldPath& path, uint64& outValue) noexcept
    {
        return object.Get(key).Integer(outValue) == true ||
               fail(Status::Malformed, path.Member(key), "Use a nonnegative integer.");
    }

    bool readLabel(JsonValue object, std::string_view key, const FieldPath& path, SequenceLabel& outValue) noexcept
    {
        std::string_view text;
        return (object.Get(key).String(text) == true && outValue.Set(text) == true) ||
               fail(Status::Malformed, path.Member(key), "Use text of at most 128 bytes.");
    }

    bool readPosition(JsonValue array, const FieldPath& path, math::Vector3d& outValue) noexcept
    {
        math::Vector3d value;
        if (array.Array() == false || array.Count() != VECTOR3_COMPONENTS || array.At(0).Number(value.X) == false ||
            array.At(1).Number(value.Y) == false || array.At(2).Number(value.Z) == false)
        {
            return fail(Status::Malformed, path, "Use three finite numbers.");
        }
        outValue = value;
        return true;
    }

    bool readRotation(JsonValue array, const FieldPath& path, math::Quaternion& outValue) noexcept
    {
        float64 x = 0;
        float64 y = 0;
        float64 z = 0;
        float64 w = 0;
        math::Quaternion value;
        if (array.Array() == false || array.Count() != QUATERNION_COMPONENTS || array.At(0).Number(x) == false ||
            array.At(1).Number(y) == false || array.At(2).Number(z) == false ||
            array.At(QUATERNION_W_INDEX).Number(w) == false || math::TryConvertToFloat32(x, value.X) == false ||
            math::TryConvertToFloat32(y, value.Y) == false || math::TryConvertToFloat32(z, value.Z) == false ||
            math::TryConvertToFloat32(w, value.W) == false)
        {
            return fail(Status::Malformed, path, "Use a unit quaternion as four finite numbers: x, y, z, w.");
        }
        outValue = value;
        return true;
    }

    bool readPose(JsonValue object, const FieldPath& path, camera::CameraPose& outPose) noexcept
    {
        return readPosition(object.Get("position"), path.Member("position"), outPose.Position) == true &&
               readRotation(object.Get("rotation"), path.Member("rotation"), outPose.Orientation) == true;
    }

    bool readDevice(JsonValue device) noexcept
    {
        const FieldPath path("device");
        if (readMembers(device, {"name", "method", "synthetic", "maximum_gap_us", "timing_uncertainty_us"}, {}, path) ==
                false ||
            readLabel(device, "name", path, mTake.Device) == false ||
            readLabel(device, "method", path, mTake.Method) == false ||
            readInteger(device, "maximum_gap_us", path, mTake.MaximumGapUs) == false ||
            readInteger(device, "timing_uncertainty_us", path, mTake.TimingUncertaintyUs) == false)
        {
            return false;
        }
        return device.Get("synthetic").Boolean(mTake.IsSynthetic) == true ||
               fail(Status::Malformed, path.Member("synthetic"), "State true or false.");
    }

    bool readLens(JsonValue lens) noexcept
    {
        const FieldPath path("lens");
        std::string_view policy;
        if (readMembers(lens, {"policy"}, {"vertical_fov_radians"}, path) == false)
        {
            return false;
        }
        if (lens.Get("policy").String(policy) == false || (policy != SEQUENCE_LENS && policy != DEVICE_LENS))
        {
            return fail(Status::Malformed, path.Member("policy"), "Use `sequence` or `device`.");
        }
        const JsonValue angle = lens.Get("vertical_fov_radians");
        float64 value = 0;
        mTake.Lens = policy == DEVICE_LENS ? CameraTakeLens::Device : CameraTakeLens::Sequence;
        if (angle.Valid() != (mTake.Lens == CameraTakeLens::Device) ||
            (angle.Valid() == true &&
             (angle.Number(value) == false || math::TryConvertToFloat32(value, mTake.VerticalFov) == false)))
        {
            return fail(Status::Malformed,
                        path.Member("vertical_fov_radians"),
                        "Record the measured vertical field of view only with the `device` lens policy.");
        }
        return true;
    }

    bool readPlacement(JsonValue root) noexcept
    {
        const JsonValue start = root.Get("start_to_world");
        const FieldPath path("start_to_world");
        mTake.HasStart = start.Valid();
        if (mTake.HasStart == true && (readMembers(start, {"position", "rotation"}, {}, path) == false ||
                                       readPose(start, path, mTake.StartToWorld) == false))
        {
            return false;
        }
        const JsonValue subject = root.Get("subject");
        mTake.HasSubject = subject.Valid();
        return mTake.HasSubject == false || readPosition(subject, FieldPath("subject"), mTake.SubjectStart) == true;
    }

    /// Check an array's extent and reserve its elements.
    template <typename ElementType>
    bool
    reserve(JsonValue array, const FieldPath& path, usize maximum, foundation::Array<ElementType>& outElements) noexcept
    {
        if (array.Array() == false)
        {
            return fail(Status::Malformed, path, "Record an array here.");
        }
        if (array.Count() > maximum)
        {
            return fail(Status::Limit, path, "Split the recording into shorter takes.");
        }
        return outElements.TryResize(array.Count()) == true ||
               fail(Status::OutOfMemory, path, "Free memory and open the take again.");
    }

    bool readCalibrations(JsonValue array) noexcept
    {
        const FieldPath path("calibrations");
        if (reserve(array, path, MAX_CAMERA_TAKE_CALIBRATIONS, mTake.Calibrations) == false)
        {
            return false;
        }
        parsing::JsonArrayReader reader(array);
        for (usize index = 0; index < mTake.Calibrations.GetSize(); ++index)
        {
            const JsonValue value = reader.ReadNext();
            const FieldPath element = path.Element(index);
            const JsonValue pose = value.Get("lens_to_device");
            CameraTakeCalibration& calibration = mTake.Calibrations[index];
            if (readMembers(value, {"origin", "lens_to_device"}, {}, element) == false ||
                readInteger(value, "origin", element, calibration.Origin) == false ||
                readMembers(pose, {"position", "rotation"}, {}, element.Member("lens_to_device")) == false ||
                readPose(pose, element.Member("lens_to_device"), calibration.LensToDevice) == false)
            {
                return false;
            }
        }
        return true;
    }

    bool readSamples(JsonValue array) noexcept
    {
        const FieldPath path("samples");
        if (reserve(array, path, MAX_CAMERA_TAKE_SAMPLES, mTake.Samples) == false)
        {
            return false;
        }
        parsing::JsonArrayReader reader(array);
        for (usize index = 0; index < mTake.Samples.GetSize(); ++index)
        {
            const JsonValue value = reader.ReadNext();
            const FieldPath element = path.Element(index);
            CameraTakeSample& sample = mTake.Samples[index];
            if (value.Get("lost").Valid() == true)
            {
                bool isLost = false;
                if (readMembers(value, {"capture_us", "lost"}, {}, element) == false ||
                    readInteger(value, "capture_us", element, sample.CaptureUs) == false)
                {
                    return false;
                }
                if (value.Get("lost").Boolean(isLost) == false || isLost == false)
                {
                    return fail(Status::Malformed, element.Member("lost"), "Use true, or record a pose instead.");
                }
                continue;
            }
            if (readMembers(value, {"capture_us", "origin", "position", "rotation"}, {}, element) == false ||
                readInteger(value, "capture_us", element, sample.CaptureUs) == false ||
                readInteger(value, "origin", element, sample.Origin) == false ||
                readPose(value, element, sample.DeviceToTracking) == false)
            {
                return false;
            }
            if (sample.Origin == 0)
            {
                return fail(Status::Malformed, element.Member("origin"), "Name the calibration of this pose.");
            }
        }
        return true;
    }

    bool readMarks(JsonValue array) noexcept
    {
        const FieldPath path("marks");
        if (reserve(array, path, MAX_CAMERA_TAKE_MARKS, mTake.Marks) == false)
        {
            return false;
        }
        parsing::JsonArrayReader reader(array);
        for (usize index = 0; index < mTake.Marks.GetSize(); ++index)
        {
            const JsonValue value = reader.ReadNext();
            const FieldPath element = path.Element(index);
            CameraTakeMark& mark = mTake.Marks[index];
            mark.HasRotation = value.Get("rotation").Valid();
            if (readMembers(value, {"label", "capture_us", "position"}, {"rotation"}, element) == false ||
                readLabel(value, "label", element, mark.Label) == false ||
                readInteger(value, "capture_us", element, mark.CaptureUs) == false ||
                readPosition(value.Get("position"), element.Member("position"), mark.LensToStart.Position) == false ||
                (mark.HasRotation == true &&
                 readRotation(value.Get("rotation"), element.Member("rotation"), mark.LensToStart.Orientation) ==
                     false))
            {
                return false;
            }
        }
        return true;
    }

    CameraTake& mTake;
    SequenceContentError& mError;
};

void WritePosition(SourceWriter& inoutWriter, std::string_view name, const math::Vector3d& value) noexcept
{
    inoutWriter.Member(name);
    inoutWriter.Open('[', true);
    for (const float64 component : {value.X, value.Y, value.Z})
    {
        inoutWriter.Element();
        inoutWriter.Number(component);
    }
    inoutWriter.Close(']');
}

void WriteRotation(SourceWriter& inoutWriter, const math::Quaternion& value) noexcept
{
    inoutWriter.Member("rotation");
    inoutWriter.Open('[', true);
    for (const float32 component : {value.X, value.Y, value.Z, value.W})
    {
        inoutWriter.Element();
        inoutWriter.Number(static_cast<float64>(component));
    }
    inoutWriter.Close(']');
}

void WritePose(SourceWriter& inoutWriter, std::string_view name, const camera::CameraPose& pose) noexcept
{
    inoutWriter.Member(name);
    inoutWriter.Open('{', true);
    WritePosition(inoutWriter, "position", pose.Position);
    WriteRotation(inoutWriter, pose.Orientation);
    inoutWriter.Close('}');
}

void WriteTake(SourceWriter& inoutWriter, const CameraTake& take) noexcept
{
    inoutWriter.Open('{');
    inoutWriter.Member("format");
    inoutWriter.String(CAMERA_TAKE_FORMAT);
    inoutWriter.Member("version");
    inoutWriter.Integer(CAMERA_TAKE_VERSION);
    inoutWriter.Member("device");
    inoutWriter.Open('{');
    inoutWriter.Member("name");
    inoutWriter.String(take.Device.View());
    inoutWriter.Member("method");
    inoutWriter.String(take.Method.View());
    inoutWriter.Member("synthetic");
    inoutWriter.Boolean(take.IsSynthetic);
    inoutWriter.Member("maximum_gap_us");
    inoutWriter.Integer(take.MaximumGapUs);
    inoutWriter.Member("timing_uncertainty_us");
    inoutWriter.Integer(take.TimingUncertaintyUs);
    inoutWriter.Close('}');
    inoutWriter.Member("lens");
    inoutWriter.Open('{', true);
    inoutWriter.Member("policy");
    inoutWriter.String(take.Lens == CameraTakeLens::Device ? DEVICE_LENS : SEQUENCE_LENS);
    if (take.Lens == CameraTakeLens::Device)
    {
        inoutWriter.Member("vertical_fov_radians");
        inoutWriter.Number(static_cast<float64>(take.VerticalFov));
    }
    inoutWriter.Close('}');
    if (take.HasStart == true)
    {
        WritePose(inoutWriter, "start_to_world", take.StartToWorld);
    }
    if (take.HasSubject == true)
    {
        WritePosition(inoutWriter, "subject", take.SubjectStart);
    }
    inoutWriter.Member("calibrations");
    inoutWriter.Open('[');
    for (const CameraTakeCalibration& calibration : take.Calibrations)
    {
        inoutWriter.Element();
        inoutWriter.Open('{', true);
        inoutWriter.Member("origin");
        inoutWriter.Integer(calibration.Origin);
        WritePose(inoutWriter, "lens_to_device", calibration.LensToDevice);
        inoutWriter.Close('}');
    }
    inoutWriter.Close(']');
    inoutWriter.Member("samples");
    inoutWriter.Open('[');
    for (const CameraTakeSample& sample : take.Samples)
    {
        inoutWriter.Element();
        inoutWriter.Open('{', true);
        inoutWriter.Member("capture_us");
        inoutWriter.Integer(sample.CaptureUs);
        if (sample.Origin == 0)
        {
            inoutWriter.Member("lost");
            inoutWriter.Boolean(true);
        }
        else
        {
            inoutWriter.Member("origin");
            inoutWriter.Integer(sample.Origin);
            WritePosition(inoutWriter, "position", sample.DeviceToTracking.Position);
            WriteRotation(inoutWriter, sample.DeviceToTracking.Orientation);
        }
        inoutWriter.Close('}');
    }
    inoutWriter.Close(']');
    inoutWriter.Member("marks");
    inoutWriter.Open('[');
    for (const CameraTakeMark& mark : take.Marks)
    {
        inoutWriter.Element();
        inoutWriter.Open('{', true);
        inoutWriter.Member("label");
        inoutWriter.String(mark.Label.View());
        inoutWriter.Member("capture_us");
        inoutWriter.Integer(mark.CaptureUs);
        WritePosition(inoutWriter, "position", mark.LensToStart.Position);
        if (mark.HasRotation == true)
        {
            WriteRotation(inoutWriter, mark.LensToStart.Orientation);
        }
        inoutWriter.Close('}');
    }
    inoutWriter.Close(']');
    inoutWriter.Close('}');
    inoutWriter.Raw("\n");
}
} // namespace

SequenceContentStatus TryValidateCameraTake(const CameraTake& take, SequenceContentError& outError) noexcept
{
    outError = {};
    const auto reject = [&outError](const FieldPath& path, std::string_view reason) noexcept {
        return internal::FailWithReason(outError, Status::Malformed, path, reason);
    };
    if (take.Samples.GetSize() > MAX_CAMERA_TAKE_SAMPLES ||
        take.Calibrations.GetSize() > MAX_CAMERA_TAKE_CALIBRATIONS || take.Marks.GetSize() > MAX_CAMERA_TAKE_MARKS)
    {
        return internal::FailWithReason(outError,
                                        Status::Limit,
                                        FieldPath("take"),
                                        "Split the recording into shorter takes.");
    }
    if (take.Device.View().empty() == true || take.Method.View().empty() == true)
    {
        return reject(FieldPath("device"), "Name the recording device and its tracking method.");
    }
    if (take.MaximumGapUs == 0 || take.MaximumGapUs > MAX_CAMERA_TAKE_GAP_US)
    {
        return reject(FieldPath("device").Member("maximum_gap_us"), "Use 1 to 1000000 microseconds.");
    }
    if (take.Lens == CameraTakeLens::Device &&
        (math::IsFinite(take.VerticalFov) == false || take.VerticalFov <= 0 || take.VerticalFov >= math::kPiF))
    {
        return reject(FieldPath("lens").Member("vertical_fov_radians"), "Measure an angle between 0 and pi radians.");
    }
    if ((take.HasStart == true && IsValidPose(take.StartToWorld) == false) ||
        (take.HasSubject == true && math::IsFinite(take.SubjectStart) == false))
    {
        return reject(FieldPath("start_to_world"), "Use finite positions and unit rotations.");
    }
    uint64 previousOrigin = 0;
    for (usize index = 0; index < take.Calibrations.GetSize(); ++index)
    {
        const CameraTakeCalibration& calibration = take.Calibrations[index];
        if (calibration.Origin <= previousOrigin || IsValidPose(calibration.LensToDevice) == false)
        {
            return reject(FieldPath("calibrations").Element(index),
                          "Use increasing nonzero origins, finite positions and unit rotations.");
        }
        previousOrigin = calibration.Origin;
    }
    usize calibrationIndex = 0;
    usize trackedCount = 0;
    for (usize index = 0; index < take.Samples.GetSize(); ++index)
    {
        const CameraTakeSample& sample = take.Samples[index];
        const FieldPath path = FieldPath("samples").Element(index);
        if (index != 0 && sample.CaptureUs <= take.Samples[index - 1].CaptureUs)
        {
            return reject(path.Member("capture_us"), "Capture times must increase. Export the take again.");
        }
        if (sample.CaptureUs - take.Samples[0].CaptureUs > MAX_CAMERA_TAKE_DURATION_US)
        {
            return reject(path.Member("capture_us"), "Keep a take within one hour.");
        }
        if (sample.Origin == 0)
        {
            continue;
        }
        while (calibrationIndex < take.Calibrations.GetSize() &&
               take.Calibrations[calibrationIndex].Origin < sample.Origin)
        {
            ++calibrationIndex;
        }
        if (calibrationIndex == take.Calibrations.GetSize() ||
            take.Calibrations[calibrationIndex].Origin != sample.Origin)
        {
            return reject(path.Member("origin"), "Record a calibration for every origin and keep origins in order.");
        }
        if (IsValidPose(sample.DeviceToTracking) == false)
        {
            return reject(path, "Use finite positions and unit rotations.");
        }
        ++trackedCount;
    }
    if (trackedCount < 2)
    {
        return reject(FieldPath("samples"), "Record at least two tracked poses.");
    }
    for (usize index = 0; index < take.Marks.GetSize(); ++index)
    {
        const CameraTakeMark& mark = take.Marks[index];
        if (IsValidPose(mark.LensToStart) == false || (index != 0 && mark.CaptureUs <= take.Marks[index - 1].CaptureUs))
        {
            return reject(FieldPath("marks").Element(index),
                          "Use increasing times, finite positions and unit rotations.");
        }
    }
    return Status::Success;
}

SequenceContentStatus
TryReadCameraTake(std::string_view json, CameraTake& outTake, SequenceContentError& outError) noexcept
{
    outError = {};
    if (json.size() > MAX_CAMERA_TAKE_BYTES)
    {
        return internal::FailWithReason(outError,
                                        Status::Limit,
                                        FieldPath("take"),
                                        "Split the recording into shorter takes.");
    }
    parsing::JsonLimits limits;
    limits.MaxInputBytes = MAX_CAMERA_TAKE_BYTES;
    limits.MaxWorkspaceBytes = MAX_TAKE_WORKSPACE_BYTES;
    limits.MaxDepth = MAX_TAKE_DEPTH;
    limits.MaxArrayElements = MAX_CAMERA_TAKE_SAMPLES;
    parsing::JsonDocument parsed;
    parsing::ParseError parseError;
    const parsing::ParseStatus status = parsed.Read(json, parseError, limits);
    if (status != parsing::ParseStatus::Ok)
    {
        outError.Offset = parseError.Offset;
        const Status failure =
            status == parsing::ParseStatus::OutOfMemory
                ? Status::OutOfMemory
                : (status == parsing::ParseStatus::LimitExceeded ? Status::Limit : Status::Malformed);
        return internal::FailWithReason(outError,
                                        failure,
                                        FieldPath("take"),
                                        "Choose a complete Ludus camera take document.");
    }
    CameraTake candidate;
    TakeReader reader(candidate, outError);
    Status result = reader.ReadRoot(parsed.Root());
    if (result == Status::Success)
    {
        result = TryValidateCameraTake(candidate, outError);
    }
    if (result == Status::Success)
    {
        outTake = foundation::Move(candidate);
    }
    return result;
}

SequenceContentStatus
TryWriteCameraTake(const CameraTake& take, Bytes& outBytes, SequenceContentError& outError) noexcept
{
    const Status valid = TryValidateCameraTake(take, outError);
    if (valid != Status::Success)
    {
        return valid;
    }
    Bytes scratch;
    if (scratch.Resize(MAX_CAMERA_TAKE_BYTES) == false)
    {
        return internal::Fail(outError, Status::OutOfMemory, "take");
    }
    SourceWriter writer(scratch.Data());
    WriteTake(writer, take);
    std::span<const uint8> text;
    if (writer.Finish(text) != parsing::ParseStatus::Ok)
    {
        return internal::FailWithReason(outError,
                                        Status::Limit,
                                        FieldPath("take"),
                                        "Split the recording into shorter takes.");
    }
    Bytes result;
    if (result.Resize(text.size()) == false)
    {
        return internal::Fail(outError, Status::OutOfMemory, "take");
    }
    for (usize index = 0; index < text.size(); ++index)
    {
        result.Data()[index] = text[index];
    }
    outBytes = foundation::Move(result);
    return Status::Success;
}
} // namespace ludus::content::sequence_content
