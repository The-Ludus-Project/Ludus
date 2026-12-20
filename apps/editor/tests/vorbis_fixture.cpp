#include "internal/content_import.h"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/static_array.hpp>

#include <ludus/audio/content/loader.h>

#include <QCoreApplication>
#include <QDebug>
#include <QFile>
#include <QStringList>
#include <QThread>

#include <string_view>

namespace
{
using namespace ludus::foundation;
namespace audio = ludus::audio;
namespace content = ludus::content;
constexpr uint32 BLOCK_FRAMES = 512;
constexpr uint32 BLOCK_COUNT = 300;
constexpr uint32 MAX_POLLS = 5000;

bool Audition(const QString& root, const QString& capture)
{
    audio::AudioSystem system;
    if (system.Initialize({}) != audio::Status::Ok)
    {
        return false;
    }
    audio::content::Loader loader(system);
    audio::content::Lease lease;
    const std::string_view buses[] = {"master"};
    const std::string_view groups[] = {"default"};
    const audio::content::Routing routing{buses, groups};
    content::Diagnostic diagnostic;
    content::Status status = loader.Begin(root.toUtf8().constData(), "music/bed");
    for (uint32 attempt = 0; status == content::Status::Pending && attempt < MAX_POLLS; ++attempt)
    {
        QThread::msleep(1);
        status = loader.Poll(routing, lease, diagnostic);
    }
    audio::content::Music music;
    audio::VoiceHandle voice;
    QFile output(capture);
    if (status != content::Status::Ok || loader.GetMusic(lease, music) != content::Status::Ok ||
        music.Region.Enabled == false || music.Source.View() != "source/bed" ||
        loader.PlayMusic(lease, voice) != audio::Status::Ok || output.open(QIODevice::WriteOnly) == false)
    {
        return false;
    }
    StaticArray<float32, BLOCK_FRAMES * 2> samples;
    constexpr int64 BLOCK_BYTES = BLOCK_FRAMES * 2 * sizeof(float32);
    for (uint32 block = 0; block < BLOCK_COUNT; ++block)
    {
        if (system.RenderOffline({samples.GetData(), samples.GetSize()},
                                 audio::ChannelLayout::Stereo,
                                 audio::BufferLayout::Interleaved,
                                 BLOCK_FRAMES) != audio::Status::Ok ||
            output.write(reinterpret_cast<const char*>(samples.GetData()), BLOCK_BYTES) != BLOCK_BYTES)
        {
            return false;
        }
        loader.Service();
        QThread::msleep(1);
    }
    audio::VoiceInfo info;
    if (system.GetVoiceInfo(voice, info) != audio::Status::Ok || info.State != audio::VoiceState::Mixed ||
        info.Terminal != audio::TerminalReason::None || info.CursorFrame != BLOCK_COUNT * BLOCK_FRAMES)
    {
        return false;
    }
    qInfo() << "Mixed, no terminal reason, cursor" << info.CursorFrame << "loop" << music.Region.Begin
            << music.Region.End;
    return loader.Release(lease) == content::Status::Ok && system.BeginShutdown() == audio::Status::Ok;
}
} // namespace

int main(int argc, char* argv[])
{
    QCoreApplication application(argc, argv);
    const QStringList arguments = application.arguments();
    constexpr qsizetype PATH_INDEX = 3;
    if (arguments.size() != PATH_INDEX + 1)
    {
        return 1;
    }
    if (arguments[1] == QStringLiteral("audition"))
    {
        return Audition(arguments[2], arguments[PATH_INDEX]) == true ? 0 : 1;
    }
    ludus::editor::ContentImportGate gate;
    const ludus::editor::ContentImportResult result = ludus::editor::ImportAudioSource(
        { .Root = arguments[2], .File = arguments[PATH_INDEX], .Id = QStringLiteral("source/bed") },
        gate);
    qInfo().noquote() << result.Message << result.ReplacementGuidance;
    return result.Status == content::Status::Ok ? 0 : 1;
}
