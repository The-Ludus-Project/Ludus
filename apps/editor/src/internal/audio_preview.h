#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/audio/content/definitions.h>

#include <QByteArray>
#include <QObject>
#include <QString>
#include <QVector>

namespace ludus::editor
{
inline constexpr std::string_view PREVIEW_BUSES[] = {"master", "sfx", "music"};
inline constexpr std::string_view PREVIEW_GROUPS[] = {"default", "impacts", "accents"};
inline constexpr audio::content::Routing PREVIEW_ROUTING{PREVIEW_BUSES, PREVIEW_GROUPS};

struct ContentImportSource;

struct ScoreRequest final
{
    QByteArray Root;
    QByteArray Id;
    QByteArray Json;
    QByteArray Destination;
    foundation::uint64 Run = 0;
    foundation::float32 Intensity = 0;
    bool IsLate = false;
};
struct ScoreControl final
{
    enum class Action : foundation::uint8
    {
        State,
        Intensity,
        Stinger
    };
    Action Operation = Action::State;
    QByteArray Id;
    foundation::float32 Intensity = 0;
    foundation::uint64 Run = 0;
};

class AudioPreview final : public QObject
{
    Q_OBJECT
public:
    explicit AudioPreview(QObject* parent = nullptr);
    ~AudioPreview() override;
    void Play(const QString& root, const audio::content::Sound& sound);
    void Play(const QString& root, const audio::content::Music& music);
    void Audition(const ScoreRequest& request);
    void Control(const ScoreControl& control);
    void Import(const ContentImportSource& source);
    void Stop();
    void Shutdown();
    [[nodiscard]] bool Reset();
    [[nodiscard]] bool Finished() const noexcept;
Q_SIGNALS:
    void Message(const QString& message);
    void Waveform(const QString& root, const QVector<foundation::float32>& peaks, foundation::uint64 frames);
    void Meter(foundation::float32 peak, foundation::uint64 starvations);
    void Transport(foundation::uint64 run, const QString& result, bool isPreparing = false);
    void Rejected(foundation::uint64 run, foundation::uint64 retainedRun);
    void Imported(const QString& root);

private:
    [[nodiscard]] bool start();
    struct Impl;
    Impl* Impl_ = nullptr;
};
} // namespace ludus::editor
