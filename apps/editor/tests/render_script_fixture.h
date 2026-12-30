#pragma once

// A project graph and stand-ins for the optional Luau provider (issue 3894). The project tools, endpoint checks and
// Editor scheduling are the real ones: only compiling and running the callback text is replaced, so the authoring path
// is covered in every build. render_script_provider_tests.cpp runs the same project with the real provider.

#include <ludus/foundation/base/types.h>

#include "internal/controller.h"
#include "internal/render_graph_document.h"
#include "internal/render_graph_scripts.h"
#include "internal/render_script_controller.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QTest>
#include <QtGlobal>
#include <catch2/catch_test_macros.hpp>

namespace ludus::editor::render_script_tests
{
/// Python start-up plus one graph check on a loaded host.
inline constexpr foundation::int32 CHECK_TIMEOUT_MILLISECONDS = 60000;
inline const QString WORLD_A = QStringLiteral("title.world.json");
inline const QString WORLD_B = QStringLiteral("slit.world.json");
inline const QString ROOT_FILE = QStringLiteral("main.lurender.json");
inline const QString ROOT_PATH = QStringLiteral("graphs/Main/main.lurender.json");

inline void WriteFixture(const QString& path, const QByteArray& bytes)
{
    REQUIRE(QDir().mkpath(QFileInfo(path).absolutePath()) == true);
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly | QIODevice::Truncate) == true);
    REQUIRE(file.write(bytes) == bytes.size());
}

inline QByteArray ReadFixture(const QString& path)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    return file.readAll();
}

/// Write a project whose Main graph tone-maps through `map` and exports `result`; it has no scripts or endpoints.
inline void WriteGraphProject(const QDir& project)
{
    QJsonObject root = QJsonDocument::fromJson(ReadFixture(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT
                                                                          "/tests/fixtures/world_graph_bindings.json")))
                           .object()
                           .value(QStringLiteral("root"))
                           .toObject();
    QJsonArray configurations = root.value(QStringLiteral("configurations")).toArray();
    QJsonObject record = configurations.at(0).toObject();
    record.remove(QStringLiteral("script_endpoints"));
    configurations.replace(0, record);
    root.insert(QStringLiteral("configurations"), configurations);
    WriteFixture(project.filePath(ROOT_PATH), EncodeCanonicalJson(root));
}

/// The real project tools of this checkout.
inline ToolingPaths GetRealTooling()
{
    const QString root = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT);
    ToolingPaths tooling;
    tooling.PythonPath = QString::fromUtf8(LUDUS_TEST_PYTHON);
    tooling.AdapterPath = QDir(root).filePath(QStringLiteral("scripts/python/editor_tool.py"));
    tooling.ToolingRoot = root;
    return tooling;
}

#if defined(Q_OS_UNIX)
/// Replaces the Luau compiler and worker. It runs the small subset that the catalog of ready-made events generates, one
/// statement per line, by translating it to Python. `error(...)` faults, and a line with `broken` does not compile.
class StandInProvider final
{
public:
    explicit StandInProvider(bool isAvailable = true)
    {
        const QString realTools = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/scripts/python");
        const QByteArray provider =
            isAvailable == true ? QByteArrayLiteral("((compile_body, None), {'available': True})")
                                : QByteArrayLiteral("(None, {'available': False, 'setup': session.SETUP, "
                                                    "'message': 'Render scripts need the paired Luau tools.'})");
        WriteFixture(mFolder.filePath(QStringLiteral("scripts/python/ludus_tools/__init__.py")), {});
        // RenderGraphJob recognizes the tools by this file; the shim below runs the real one.
        WriteFixture(mFolder.filePath(QStringLiteral("scripts/python/ludus_tools/render_graph.py")), {});
        WriteFixture(mFolder.filePath(QStringLiteral("scripts/python/ludus_tools/__main__.py")),
                     QByteArrayLiteral("import runpy, sys\n"
                                       "del sys.modules['ludus_tools']\n"
                                       "sys.path.insert(0, '") +
                         realTools.toUtf8() +
                         QByteArrayLiteral("')\n"
                                           "from ludus_tools import render_graph_script_session as session\n"
                                           "def compile_body(source, tools):\n"
                                           "    for number, line in enumerate(source.split('\\n'), 1):\n"
                                           "        if 'broken' in line:\n"
                                           "            raise ValueError(f'callback.luau({number + 1},3): "
                                           "SyntaxError: broken line')\n"
                                           "    return source.encode()\n"
                                           "session._provider = lambda: ") +
                         provider + QByteArrayLiteral("\nrunpy.run_module('ludus_tools', run_name='__main__')\n"));
        WriteFixture(
            mFolder.filePath(QStringLiteral("worker.py")),
            QByteArrayLiteral(
                "import base64, json, re, sys\n"
                "hosts = {}\n"
                "class List(list):\n"
                "    def __getitem__(self, index): return list.__getitem__(self, int(index) - 1)\n"
                "class Math:\n"
                "    min, max, abs = staticmethod(min), staticmethod(max), staticmethod(abs)\n"
                "class Event: pass\n"
                "class Api:\n"
                "    def __init__(self): self.commands = []\n"
                "    def WriteFloat32(self, port, value): self.commands.append({'port': port, 'value': value})\n"
                "    def WriteUInt32(self, port, value): self.commands.append({'port': port, 'value': int(value)})\n"
                "    def Report(self, value): self.commands.append({'port': 0, 'value': value})\n"
                "def error(message): raise ValueError(message)\n"
                "def translate(text):\n"
                "    lines, depth = [], 0\n"
                "    for line in text.split('\\n'):\n"
                "        line = line.split('--')[0].strip()\n"
                "        if line == 'end':\n"
                "            depth -= 1\n"
                "            continue\n"
                "        line = line.removeprefix('local ').replace('~=', '!=').replace('or {}', 'or List()')\n"
                "        line = re.sub(r'#(\\w+)', r'len(\\1)', line)\n"
                "        line = re.sub(r'^for (\\w+), (\\w+) in (\\w+) do$', r'for \\1, \\2 in enumerate(\\3, 1):', "
                "line)\n"
                "        line = re.sub(r'^if (.*) then$', r'if \\1:', line)\n"
                "        lines.append('    ' * depth + line)\n"
                "        depth += line.endswith(':')\n"
                "    return '\\n'.join(lines)\n"
                "def run(text, message):\n"
                "    event, api = Event(), Api()\n"
                "    event.Inputs = List(message.get('inputs', []))\n"
                "    event.Results = List(message['results']) if 'results' in message else None\n"
                "    try: exec(translate(text), {'event': event, 'api': api, 'math': Math, 'error': error})\n"
                "    except Exception: return 'Fault', []\n"
                "    return 'Committed', api.commands\n"
                "for line in sys.stdin:\n"
                "    request = json.loads(line)\n"
                "    status, commands, name = 'Committed', [], request['host']\n"
                "    if request['type'] == 'apply':\n"
                "        hosts[name] = base64.b64decode(request['bytecode']).decode()\n"
                "        if request['trigger'] == 'Activated': status, commands = run(hosts[name], request)\n"
                "    elif name not in hosts: status = 'Stale'\n"
                "    elif request['type'] == 'retire': del hosts[name]\n"
                "    else: status, commands = run(hosts[name], request['events'][-1])\n"
                "    print(json.dumps({'id': request['id'], 'status': status, 'commands': commands,\n"
                "                      'bytes': 1000}), flush=True)\n"));
        const QString worker = mFolder.filePath(QStringLiteral("worker"));
        WriteFixture(worker,
                     QByteArrayLiteral("#!/bin/sh\nexec '") + QByteArray(LUDUS_TEST_PYTHON) + QByteArrayLiteral("' '") +
                         mFolder.filePath(QStringLiteral("worker.py")).toUtf8() + QByteArrayLiteral("'\n"));
        REQUIRE(
            QFile::setPermissions(worker, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner) ==
            true);
        qputenv(WORKER_VARIABLE, worker.toUtf8());
    }
    ~StandInProvider()
    {
        if (mPreviousWorker.isNull() == true)
        {
            qunsetenv(WORKER_VARIABLE);
        }
        else
        {
            qputenv(WORKER_VARIABLE, mPreviousWorker);
        }
    }
    StandInProvider(const StandInProvider&) = delete;
    StandInProvider& operator=(const StandInProvider&) = delete;

    [[nodiscard]] ToolingPaths GetTooling() const
    {
        ToolingPaths tooling = GetRealTooling();
        tooling.ToolingRoot = mFolder.path();
        return tooling;
    }

private:
    static constexpr const char* WORKER_VARIABLE = "LUDUS_RENDER_SCRIPT_WORKER";
    QTemporaryDir mFolder;
    QByteArray mPreviousWorker = qgetenv(WORKER_VARIABLE);
};
#endif

/// A preview that records what the scripts asked for. Its renders are only revisions.
class RecordingPreview final : public RenderScriptPreview
{
public:
    foundation::uint64 Revision = 0;
    QVector<QVector<RenderScriptValue>> Values;
    QVector<foundation::uint64> Reads;
    QVector<foundation::uint64> CancelledReads;
    foundation::int32 WakeCount = 0;
    /// What a frozen result reports as drawn.
    RenderResultSource Drawn;

    [[nodiscard]] foundation::uint64 RenderPassValues(const QVector<RenderScriptValue>& values) override
    {
        Values.append(values);
        return ++Revision;
    }
    [[nodiscard]] bool RequestResults(foundation::uint64 request, const QJsonArray&, QString&) override
    {
        Reads.append(request);
        return true;
    }
    void CancelResults(foundation::uint64 request) override
    {
        CancelledReads.append(request);
    }
    void Wake() override
    {
        ++WakeCount;
    }
    [[nodiscard]] RenderResultSource DescribeResult() const override
    {
        return Drawn;
    }
};

inline RenderScriptRow FindRow(const RenderScriptController& controller, const QString& id)
{
    for (const RenderScriptRow& row : controller.GetRows())
    {
        if (row.Attachment.Id == id)
        {
            return row;
        }
    }
    return {};
}

/// Wait until the script reaches a state.
[[nodiscard]] inline bool
WaitForState(const RenderScriptController& controller, const QString& id, RenderScriptState state)
{
    return QTest::qWaitFor(
        [&controller, &id, state]() {
            const RenderScriptRow row = FindRow(controller, id);
            return row.Attachment.Id == id && row.Report.State == state && controller.IsChecking() == false;
        },
        CHECK_TIMEOUT_MILLISECONDS);
}
} // namespace ludus::editor::render_script_tests
