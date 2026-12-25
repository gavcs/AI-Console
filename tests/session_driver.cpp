// session_driver — a headless walk through the app, for tests.
//
// Drives the real MainWindow by clicking its widgets: start a chat with the
// local model, leave it, continue it with Claude Code, pick another Claude
// model and then the local model again from the chat page itself, change the
// effort level, stop a reply half-way, run a script, then "restart the app" (a
// second MainWindow) and reopen both from the session list. It also checks the
// settings (provider presets, how the server command is built) and that
// closing the window stops what the app started.
//
// Nothing real is used and nothing of the user's is touched:
//   AI_CONSOLE_SERVER_PORT   port of tests/fake_model.py (instead of the model server)
//   AI_CONSOLE_CLAUDE        tests/fake_claude.py (instead of the claude CLI)
//   AI_CONSOLE_HISTORY_DIR   where the sessions are saved (a temp folder)
//   AI_CONSOLE_DATA_DIR      the app's data folder (a temp folder)
//   AI_CONSOLE_PYTHON_DIR    the project's python/ folder
// and settings go to a separate "AI Console Test" organisation.
//
// Usage:  session_driver --script hello.py [--shots DIR]
// Exit code 0 if every step did what it should; each failure is printed.
// What the backends were sent is asserted on by run_tests.sh afterwards.

#include "temp_data.h"
#include <QDialog>
#include <QMainWindow>
#include <QVBoxLayout>
#include <QMessageBox>
#include <QPointer>
#include <QMouseEvent>
#include <QKeyEvent>
#include <QTemporaryDir>
#include "ChatPage.h"
#include "Commands.h"
#include "EffortScale.h"
#include "History.h"
#include "LaunchPage.h"
#include "MainWindow.h"
#include "McpServers.h"
#include "MarkdownInput.h"
#include "ProcessPage.h"
#include "SettingsDialog.h"
#include "Contributions.h"
#include "PluginsPanel.h"
#include "PluginBrowser.h"
#include "UpdateBar.h"
#include "AppUpdate.h"
#include "DisplayView.h"
#include "PluginIndex.h"
#include "MessageView.h"
#include "PanelView.h"
#include "PluginHost.h"
#include "Style.h"
#include "ProvidersPanel.h"
#include "SetupDialog.h"

#include <QApplication>
#include <QComboBox>
#include <QHostAddress>
#include <QStandardItemModel>
#include <QTabWidget>
#include <sys/stat.h>
#include <QElapsedTimer>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QProcess>
#include <QClipboard>
#include <QMimeData>
#include <QTextCursor>
#include <QOperatingSystemVersion>
#include <QSysInfo>
#include <QPushButton>
#include <QScrollArea>
#include <QRadioButton>
#include <QCheckBox>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QMenu>
#include <QToolButton>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <algorithm>
#include <QSettings>
#include <QSlider>
#include <QStackedWidget>
#include <QTcpServer>
#include <QTextBrowser>
#include <QTimer>
#include <QToolButton>
#include <arpa/inet.h>
#include <cstdio>
#include <functional>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

static int failures = 0;
static QString shots;

static void check(bool ok, const char *what) {
    fprintf(stderr, "  %s: %s\n", ok ? "ok" : "FAILED", what);
    if (!ok)
        ++failures;
}

static bool waitFor(const std::function<bool()> &done, int ms = 20000) {
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < ms) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        if (done())
            return true;
    }
    return false;
}

static void shot(QWidget &w, const char *name) {
    waitFor([] { return false; }, 250);          // let layout and rendering settle
    if (!shots.isEmpty())
        w.grab().save(shots + '/' + name + ".png");
}

template <class T> static T *byText(QWidget *root, const QString &prefix) {
    for (T *w : root->findChildren<T *>())
        if (w->text().startsWith(prefix))
            return w;
    return nullptr;
}

// The start page's main button. Found by isDefault(), never by text: other
// buttons on that page are also called "Start".
static QPushButton *startButton(LaunchPage *launch) {
    for (QPushButton *b : launch->findChildren<QPushButton *>())
        if (b->isDefault())
            return b;
    return nullptr;
}

// Type `text` into the chat and press Enter.
static bool type(ChatPage *chat, const QString &text) {
    auto *input = chat->findChild<QPlainTextEdit *>("chatInput");
    if (!waitFor([&] { return input->isEnabled(); }))
        return false;
    input->setPlainText(text);
    QKeyEvent press(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
    QCoreApplication::sendEvent(input, &press);
    return true;
}

// ...and wait for the reply to finish.
static bool say(ChatPage *chat, const QString &text) {
    auto *input = chat->findChild<QPlainTextEdit *>("chatInput");
    return type(chat, text) && waitFor([&] { return input->isEnabled() && !chat->isBusy(); });
}

static int speakers(ChatPage *chat) {
    return int(chat->findChildren<QLabel *>("speaker").size());
}

static int notes(ChatPage *chat, const QString &text) {
    int n = 0;
    for (QTextBrowser *b : chat->findChildren<QTextBrowser *>("note"))
        n += b->toPlainText() == text;
    return n;
}

// Choose a provider on the start page, as a click on it would.
static void pickProvider(LaunchPage *launch, const QString &id) {
    auto *box = launch->findChild<QComboBox *>("providerPicker");
    box->setCurrentIndex(box->findData(id));
}

// Choose an entry of the chat page's model picker, as a click on it would.
static bool pickModel(ChatPage *chat, const QString &backend, const QString &model) {
    auto *box = chat->findChild<QComboBox *>("chatModel");
    const int index = box ? box->findData(QStringList{backend, model}) : -1;
    if (index < 0 || !box->isEnabled())
        return false;
    box->setCurrentIndex(index);
    emit box->activated(index);
    return true;
}

static QString header(ChatPage *chat) {
    return chat->findChild<QLabel *>("pageHeader")->text();
}

static int freePort() {
    QTcpServer s;
    s.listen(QHostAddress::LocalHost, 0);
    return s.serverPort();
}

// Is something listening on `port`? Asked with a plain socket: it must not
// take the port itself, even for a moment, while a service is about to bind it.
static bool listening(int port) {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return false;
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(uint16_t(port));
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    const bool up = ::connect(fd, reinterpret_cast<sockaddr *>(&addr), sizeof addr) == 0;
    ::close(fd);
    return up;
}

// ---- closing the app: nothing it started is left behind -----------------------

static ProviderConfig &localProvider();
static QJsonObject readJson(const QString &path);

// A little HTTP server that starts listening at once (tests/quick_server.py;
// `python3 -m http.server` can take ~35 s to on GitHub's macOS runners).
static QString quickServer() {
    return QDir::cleanPath(commands::pythonDir() + "/../tests/quick_server.py");
}

static void checkShutdown() {
    fprintf(stderr, "closing the window\n");
    const QList<ServerConfig> before = commands::servers();
    const AppSettings saved = settings::current();
    const int servicePort = freePort(), keptPort = freePort(), workerPort = freePort();

    // A service the app is asked to start, and one that is already running.
    QString error;
    const QString json = QStringLiteral(
        R"({"started": {"command": "true", "service": {"port": %1, "start": "exec python3 '%3' %1"}},
            "kept":    {"command": "true", "service": {"port": %2, "start": "false"}}})")
            .arg(servicePort).arg(keptPort).arg(quickServer());
    const QList<ServerConfig> servers = mcp::parseServers(json.toUtf8(), &error);
    check(servers.size() == 2 && commands::setServers(servers, &error), "two servers with a service configured");
    if (!error.isEmpty())
        fprintf(stderr, "    %s\n", qPrintable(error));
    QProcess already;
    already.start("python3", {quickServer(), QString::number(keptPort)});
    // A "model server" that is a shell with a worker of its own: stopping the shell must stop the worker.
    localProvider().startCommand =
        QStringLiteral("sh -c \"python3 '%2' %1 & wait\"").arg(workerPort).arg(quickServer());
    check(waitFor([&] { return listening(keptPort); }, 8000), "a service is already running before the app starts");
    {
        MainWindow window;
        window.show();
        auto *launch = window.findChild<LaunchPage *>();

        // The MCP section lists only the session's servers; Add offers the others.
        const auto listed = [&] {
            QStringList names;
            for (QLabel *l : launch->findChildren<QLabel *>("toolName"))
                if (l->isVisibleTo(launch))
                    names << l->text();
            return names;
        };
        const auto addFromMenu = [&](const QString &name) {
            QMenu *menu = launch->findChild<QPushButton *>("addTool")->menu();
            emit menu->aboutToShow();
            for (QAction *a : menu->actions())
                if (a->text().section(' ', 0, 0) == name && a->isEnabled()) {
                    a->trigger();
                    return true;
                }
            return false;
        };
        launch->setConfig(LaunchConfig{});           // a session with no servers
        QCoreApplication::processEvents();
        check(listed().isEmpty() && !launch->config().tools.size(), "no MCP servers in the session: none listed");
        check(addFromMenu("kept") && listed() == QStringList{"kept"} && launch->config().tools.size() == 1 &&
                  launch->config().tools.first().name == "kept",
              "Add puts a server in the session, and only that one is listed");
        check(!addFromMenu("kept") && addFromMenu("started") && listed().size() == 2,
              "the Add menu offers only servers not in the session yet");
        for (QToolButton *b : launch->findChildren<QToolButton *>("removeTool"))
            if (b->isVisibleTo(launch)) {
                b->click();
                break;
            }
        QCoreApplication::processEvents();
        check(listed().size() == 1 && launch->config().tools.size() == 1, "✕ takes a server out of the session");

        emit launch->toolPageRequested("started", "local", false);
        emit launch->toolPageRequested("kept", "local", true);
        for (ProcessPage *page : window.findChildren<ProcessPage *>())      // the page of "kept" was only shown idle
            if (page->output().contains("already answers"))
                byText<QPushButton>(page, "Run again")->click();
        // The model server is started from a worker's row: the model answering is
        // Claude Code, and a worker runs on the local server, which is not up yet.
        const QByteArray portOverride = qgetenv("AI_CONSOLE_SERVER_PORT");
        qunsetenv("AI_CONSOLE_SERVER_PORT");     // so the worker's server is looked for on its own port
        localProvider().baseUrl = QStringLiteral("http://127.0.0.1:%1/v1").arg(workerPort);
        pickProvider(launch, "claude-code");
        LaunchConfig withWorker = launch->config();
        withWorker.workers = {{"local", "worker-model"}};
        launch->setConfig(withWorker);
        auto workerButton = [&] { return launch->findChild<QPushButton *>("workerServer"); };
        auto workerStatus = [&] {
            QLabel *l = launch->findChild<QLabel *>("workerStatus");
            return l ? l->text() : QString();
        };
        check(waitFor([&] { return workerButton() && workerButton()->isVisibleTo(launch) &&
                                   workerButton()->text() == "Start server" && workerStatus().contains("not running"); },
                      5000),
              "a worker whose local model server is down: \"not running\", and Start server next to it");
        for (ProcessPage *page : window.findChildren<ProcessPage *>())   // back to the start page, for the picture
            if (page->isVisible())
                emit page->backRequested();
        shot(window, "0-worker-not-running");
        if (workerButton())
            workerButton()->click();
        qputenv("AI_CONSOLE_SERVER_PORT", portOverride);

        // Workers: never the same one twice, and Claude Code can be one.
        LaunchConfig twice = launch->config();
        twice.workers = {{"claude-code", "claude-sonnet-5-5"}, {"claude-code", "claude-sonnet-5-5"}, {"local", "worker-model"}};
        launch->setConfig(twice);
        waitFor([] { return false; }, 100);
        int rows = 0;
        for (QLabel *l : launch->findChildren<QLabel *>("workerStatus"))
            rows += l->isVisibleTo(launch);
        check(launch->config().workers.size() == 2 && rows == 2,
              "the same worker given twice is added once");
        QPushButton *addWorker = byText<QPushButton>(launch, "Add worker");
        const int before = int(launch->config().workers.size());
        addWorker->click();
        waitFor([] { return false; }, 100);
        const QList<WorkerChoice> now = launch->config().workers;
        check(now.size() == before + 1 && QSet<QString>{now[0].model, now[1].model, now[2].model}.size() == 3,
              "Add worker picks a model that is not a worker yet");
        check(now.contains(WorkerChoice{"local", "worker-model"}), "a model typed into a worker's box is kept");
        bool claudeStatus = false;
        for (QLabel *l : launch->findChildren<QLabel *>("workerStatus"))
            claudeStatus |= l->isVisibleTo(launch) && l->text().contains("on your login");
        check(claudeStatus && now.first().provider == "claude-code", "Claude Code can be a worker, on your login");
        int subagentBoxes = 0;
        for (QCheckBox *b : launch->findChildren<QCheckBox *>("workerSubagents"))
            subagentBoxes += b->isVisibleTo(launch) && !b->isChecked();
        check(subagentBoxes == 2, "Claude Code workers (only) have a Sub-agents option, off at first");
        for (ProcessPage *page : window.findChildren<ProcessPage *>())   // back to the start page, for the picture
            if (page->isVisible())
                emit page->backRequested();
        shot(window, "0b-workers");
        LaunchConfig withClaude = launch->config();
        withClaude.workers = {{"claude-code", "claude-sonnet-5-5", true}, {"local", "mlx-community/Qwen3.5-9B-MLX-4bit"}};
        const QJsonObject delegate = commands::delegateServer(withClaude, {});
        const QJsonObject written = readJson(paths::dataDir() + "/delegate.json");
        const QJsonObject worker = written["workers"].toArray().first().toObject();
        const QJsonObject local = written["workers"].toArray().last().toObject();
        check(!delegate.isEmpty() && worker["kind"] == "claude-code" && worker["model"] == "claude-sonnet-5-5" &&
                  worker["label"] == "Claude Code · Sonnet 5.5" && !worker["claude"].toString().isEmpty() &&
                  worker["subagents"].toBool(),
              "a Claude Code worker is handed to the delegate server with the claude command to run, and sub-agents");
        check(worker["hint"].toString().startsWith("strong and quick") &&
                  local["hint"].toString().startsWith("a small model (9B) on this Mac") &&
                  local["max_parallel"].toInt() == 1 && !worker.contains("max_parallel"),
              "each worker comes with what it is suited to: Sonnet strong and quick, a 9B local model small tasks");
        launch->setConfig(withClaude);
        check(launch->config().workers.first().subagents, "the Sub-agents choice is kept with the worker");
        check(waitFor([&] { return listening(servicePort); }, 15000), "the service is started from the app");
        check(waitFor([&] { return listening(workerPort); }, 15000), "the model server is started, and starts its worker");
        if (!listening(servicePort) || !listening(workerPort))
            for (ProcessPage *page : window.findChildren<ProcessPage *>())
                fprintf(stderr, "---- page output ----\n%s\n", qPrintable(page->output()));
        waitFor([] { return false; }, 1500);          // let the watcher of "kept" see that it is running
        QElapsedTimer t;
        t.start();
        window.close();
        // (a process that was just killed may take a moment to let go of its port)
        check(waitFor([&] { return !listening(servicePort); }, 2000),
              "closing the window stops a service that was started from the app");
        check(waitFor([&] { return !listening(workerPort); }, 2000),
              "...and the model server together with what it started");
        check(listening(keptPort), "...but not a service that was already running");
        check(t.elapsed() < 12000, "closing does not take long");
    }
    already.kill();
    already.waitForFinished(2000);
    settings::current() = saved;
    commands::setServers(before, &error);
}

// ---- settings: no window needed ---------------------------------------------

// The "local" API provider of the settings in use (the defaults have one).
static ProviderConfig &localProvider() {
    for (ProviderConfig &p : settings::current().providers)
        if (p.id == "local")
            return p;
    settings::current().providers.append(settings::fromPreset("vllm-mlx", "local"));
    return settings::current().providers.last();
}

static QJsonObject readJson(const QString &path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(f.readAll()).object() : QJsonObject();
}

// ---- Codex's Persistent mode: a box of its own, off unless ticked --------------

static void checkPersistent() {
    fprintf(stderr, "codex persistent mode\n");
    const AppSettings saved = settings::current();
    const QByteArray home = qgetenv("CODEX_HOME");
    const QString dir = QDir::tempPath() + QStringLiteral("/ai-console-test-codex-home");
    QDir().mkpath(dir);
    QFile cache(dir + "/models_cache.json");
    cache.open(QIODevice::WriteOnly | QIODevice::Truncate);
    cache.write(R"({"models": [
        {"slug": "gpt-6.3-astra", "display_name": "GPT-6.3-Astra", "visibility": "list",
         "supported_reasoning_levels": [{"effort": "max"}, {"effort": "ultra"}, {"effort": "persistent"}]},
        {"slug": "gpt-6-luna", "display_name": "GPT-6-Luna", "visibility": "list",
         "supported_reasoning_levels": [{"effort": "max"}]}]})");
    cache.close();
    qputenv("CODEX_HOME", dir.toUtf8());
    settings::current().providers.append(settings::codexProvider());
    {
        LaunchPage page;
        page.show();
        pickProvider(&page, "codex");
        auto *model = page.findChild<QComboBox *>("modelPicker");
        auto *box = page.findChild<QCheckBox *>("persistent");
        model->setCurrentIndex(model->findData("gpt-6.3-astra"));
        check(box && box->isVisibleTo(&page) && !box->isChecked() && !page.config().persistent,
              "a Codex model with Persistent mode shows its box, unticked");
        check(!effort::levels(LaunchConfig::Backend::Codex).contains("persistent"),
              "Persistent is not a level on the effort scale");
        box->setChecked(true);
        check(page.config().persistent && page.config().summary().contains("persistent"),
              "ticked, the session asks for Persistent mode");
        model->setCurrentIndex(model->findData("gpt-6-luna"));
        check(!box->isVisibleTo(&page) && !box->isChecked() && !page.config().persistent,
              "a model without it hides the box, and untick it");
    }
    {
        // An older start page remembered the model by its name, and a chat may be saved with it.
        QSettings().setValue("provider", "codex");
        QSettings().setValue("model/codex", "GPT-6-Luna");
        LaunchPage page;
        pickProvider(&page, "codex");
        check(page.config().model == "gpt-6-luna",
              "a Codex model remembered by its name is started by its id");
        LaunchConfig saved;
        saved.provider = "codex";
        saved.model = "GPT-6-Luna";
        check(commands::resolved(saved).model == "gpt-6-luna", "...and so is a chat saved with the name");
        QSettings().remove("model/codex");
        QSettings().remove("provider");
    }
    if (home.isEmpty())
        qunsetenv("CODEX_HOME");
    else
        qputenv("CODEX_HOME", home);
    settings::current() = saved;
}

// ---- the code runner: a box per chat, and a card in the chat for each run ---------

static void writeRequest(const QString &dir, const QString &id, const QJsonObject &extra) {
    QJsonObject req{{"id", id}, {"pid", qint64(QCoreApplication::applicationPid())}, {"language", "python"},
                    {"code", "print('hi')"}, {"purpose", "say hi"}, {"network", false}, {"folder", ""},
                    {"timeout", 60}, {"can_always", true}, {"who", ""}, {"sandbox", "macOS Seatbelt"}};
    for (auto it = extra.begin(); it != extra.end(); ++it)
        req[it.key()] = it.value();
    QFile f(dir + '/' + id + ".json");
    f.open(QIODevice::WriteOnly);
    f.write(QJsonDocument(req).toJson());
}

static QFrame *card(ChatPage *chat, const QString &id) {
    for (QFrame *c : chat->findChildren<QFrame *>())
        if (c->property("request").toString() == id)
            return c;
    return nullptr;
}

static bool inside(QWidget *w, const char *name) {
    for (QWidget *p = w; p; p = p->parentWidget())
        if (p->objectName() == QLatin1String(name))
            return true;
    return false;
}

static QString tabShown(ChatPage *chat) {
    for (QToolButton *b : chat->findChildren<QToolButton *>("panelTab"))
        if (b->isChecked())
            return b->text();
    return {};
}

// A stand-in agent whose one reply calls the code runner, waits for `go`, then gets its result.
static const char *kRunAgent = R"PY(
import json, os, sys, time
def emit(o): print(json.dumps(o), flush=True)
emit({"type": "ready", "model": "test-model", "tools": ["sandbox__run_code"]})
for line in sys.stdin:
    if os.environ.get("RUN_AGENT_LOG"):
        open(os.environ["RUN_AGENT_LOG"], "a").write(line)
    if json.loads(line).get("type") != "user":
        continue
    emit({"type": "tool_call", "id": "call1", "name": "sandbox__run_code",
          "arguments": {"language": "python", "code": "print('hi')", "purpose": "say hi"}})
    while not os.path.exists(os.environ["GO_FILE"]):
        time.sleep(0.05)
    emit({"type": "tool_result", "id": "call1", "name": "sandbox__run_code",
          "content": "sandbox: macOS Seatbelt (no network, writes only to its workspace) · allowed once\nexit code 0 · 0.11 s\n--- stdout ---\nhi"})
    emit({"type": "done", "content": "It printed hi."})
)PY";

// Whether the chat shows a note (a dimmed line) starting with `text`.
static bool hasNote(ChatPage *chat, const QString &text) {
    for (QTextBrowser *b : chat->findChildren<QTextBrowser *>("note"))
        if (b->toPlainText().startsWith(text))
            return true;
    return false;
}

// A stand-in agent for the plugin checks: each message gets a tool call whose result a plugin's
// card shows, and a short answer. What it was sent is logged (PLUGIN_AGENT_LOG).
static const char *kPluginAgent = R"PY(
import json, os, sys
def emit(o): print(json.dumps(o), flush=True)
emit({"type": "ready", "model": "test-model", "tools": ["ghidra__decompile_function"]})
for line in sys.stdin:
    open(os.environ["PLUGIN_AGENT_LOG"], "a").write(line)
    if json.loads(line).get("type") != "user":
        continue
    emit({"type": "tool_call", "id": "c1", "name": "ghidra__decompile_function", "arguments": {"name": "main"}})
    emit({"type": "tool_result", "id": "c1", "name": "ghidra__decompile_function",
          "content": "int main(void) { return 0; }"})
    emit({"type": "delta", "content": "Done."})
    emit({"type": "done"})
)PY";

// Plugins' programs (PluginHost) and what they add to a chat (ChatPagePlugins.cpp).
static void checkPluginHost() {
    fprintf(stderr, "plugin host\n");
    const auto write = [](const QString &path, const QByteArray &text) {
        QDir().mkpath(QFileInfo(path).absolutePath());
        QFile f(path);
        if (f.open(QIODevice::WriteOnly))
            f.write(text);
    };
    const auto readLines = [](const QString &path) {
        QList<QJsonObject> out;
        QFile f(path);
        if (f.open(QIODevice::ReadOnly))
            for (const QByteArray &l : f.readAll().split('\n'))
                if (!l.trimmed().isEmpty())
                    out << QJsonDocument::fromJson(l).object();
        return out;
    };
    QString why;
    PluginHost &host = PluginHost::instance();
    QTcpServer service;                                  // the "outside app" it may check
    service.listen(QHostAddress::LocalHost);
    const QString touched = QDir::cleanPath(paths::dataDir() + "/../started-by-plugin");
    QFile::remove(touched);

    // A test plugin, in development from a folder: its program, and what it may do.
    const QString src = QDir::cleanPath(paths::dataDir() + "/../plugin-src/tester");
    QDir(src).removeRecursively();
    QDir().mkpath(src);
    QFile::copy(QString::fromLocal8Bit(qgetenv("AI_CONSOLE_PYTHON_DIR")) + "/../tests/plugins/host-tester/main.py",
                src + "/main.py");
    const auto manifest = [&](const QJsonArray &permissions) {
        return QJsonDocument(QJsonObject{
            {"manifest", 1}, {"id", "tester.host"}, {"name", "Host tester"}, {"version", "1.0.0"},
            {"description", "Checks the plugin host."}, {"author", "tester"}, {"license", "MIT"},
            {"source", "https://example.com/tester"}, {"api", "0.2"},
            {"program", QJsonObject{{"command", "python3"}, {"args", QJsonArray{"${PLUGIN_DIR}/main.py"}}}},
            {"permissions", permissions},
            {"contributes", QJsonArray{
                QJsonObject{{"kind", "panel"}, {"version", 1}, {"id", "main"}, {"title", "Main"}},
                QJsonObject{{"kind", "command"}, {"version", 1}, {"id", "t"}, {"title", "Test"}, {"run", true}},
                QJsonObject{{"kind", "command"}, {"version", 1}, {"id", "greet"}, {"title", "Greet"},
                            {"prompt", "Say hello to {args} in {chat}."}},
                QJsonObject{{"kind", "file-action"}, {"version", 1}, {"id", "elf"}, {"title", "Look at this ELF"},
                            {"match", QJsonObject{{"magic", QJsonArray{"7f454c46"}}}}, {"run", true}},
                QJsonObject{{"kind", "card"}, {"version", 1}, {"id", "decompiled"}, {"tool", "ghidra__decompile*"},
                            {"show", "code"}, {"language", "c"}},
                QJsonObject{{"kind", "chat-preset"}, {"version", 1}, {"id", "re"}, {"title", "Reverse engineer"},
                            {"instructions", "Record findings."}, {"message", "Start with a triage."}},
                QJsonObject{{"kind", "settings"}, {"version", 1}, {"id", "main"},
                            {"fields", QJsonArray{QJsonObject{{"id", "bad_events"}, {"label", "Ask for too much"},
                                                              {"type", "checkbox"}, {"default", false}}}}}}}})
            .toJson();
    };
    const QJsonArray allowed{QJsonObject{{"kind", "chat.read"}}, QJsonObject{{"kind", "chat.write"}},
                             QJsonObject{{"kind", "workspace"}}, QJsonObject{{"kind", "files"}},
                             QJsonObject{{"kind", "app"}, {"id", "svc"}, {"name", "Test service"},
                                         {"how", QStringLiteral("http://127.0.0.1:%1").arg(service.serverPort())},
                                         {"start", "touch '" + touched + "'"}}};
    write(src + "/plugin.json", manifest(allowed));
    const plugins::Candidate cand = plugins::stageFolder(src);
    check(cand.error.isEmpty() && cand.m.api == "0.2" && cand.m.contributions.size() == 7 && cand.m.skipped.isEmpty(),
          "plugin API 0.2: a program, and panels, commands, file actions, cards, chat presets and settings");
    check(plugins::install(cand, &why) && plugins::setOn("tester.host", true, &why), "...installed and turned on");
    host.sync();
    check(waitFor([&] { return host.running("tester.host"); }, 15000) && host.status("tester.host") == "running",
          "its program starts and answers the handshake");
    const QJsonObject init = readJson(plugins::dataFolder("tester.host") + "/init.json");
    check(init["api"].toArray().contains("0.2") && init["kinds"].toObject().contains("panel") &&
              init["permissions"].toArray().size() == 5 && init["plugin"].toObject()["id"] == "tester.host" &&
              init["settings"].toObject()["bad_events"] == false,
          "...which gives it the APIs, kinds, what you allowed it and its settings");

    // Calls, and what a program may ask of the app.
    const auto call = [&](const QString &method, const QJsonObject &params, int timeoutMs = 0) {
        QJsonValue result;
        QJsonObject error;
        bool done = false;
        host.call("tester.host", method, params, [&](const QJsonValue &r, const QJsonObject &e) {
            result = r;
            error = e;
            done = true;
        }, timeoutMs);
        waitFor([&] { return done; }, 20000);
        return std::pair{result.toObject(), error};
    };
    const auto ask = [&](const QString &method, const QJsonObject &params) -> const QJsonObject {
        const auto [r, e] = call("command/run", QJsonObject{{"command", "t"}, {"args", "ask " + method + " " +
                                                                                        QJsonDocument(params).toJson(QJsonDocument::Compact)}});
        return QJsonDocument::fromJson(r["show"].toString().toUtf8()).object();
    };
    check(call("panel/open", {{"panel", "main"}, {"chat", "x"}}).first["content"].toObject()["type"] == "column",
          "the host calls its program and gets the answer");
    check(call("nothing/here", {}).second["code"] == -32601, "...and its error for a method it doesn't know");
    check(call("command/run", {{"command", "t"}, {"args", "sleep 3"}}, 500).second["message"].toString().contains("in time"),
          "a call it doesn't answer in time gets an error");
    check(call("command/run", {{"command", "t"}, {"args", "junk"}}).first["show"] == "junk sent",
          "a line that isn't JSON-RPC is ignored (and logged)");

    // A chat for it to work in.
    LaunchConfig c;
    c.provider = "local";
    c.model = "test-model";
    c.runCode = true;
    const SessionRecord rec = history::create(true, c, "plugin chat");
    const QString messages = history::messagesPath(rec);
    write(messages, QJsonDocument(QJsonObject{{"version", 1}, {"messages", QJsonArray{
        QJsonObject{{"role", "user"}, {"content", "earlier question"}},
        QJsonObject{{"role", "assistant"}, {"content", "earlier answer"}}}}}).toJson());
    const QString ws = commands::codeRunnerPaths(messages).workspace;
    QDir().mkpath(ws);
    const QJsonObject listed = ask("chat/list", {});
    bool found = false;
    for (const QJsonValue &v : listed["chats"].toArray())
        found = found || v["id"] == rec.id;
    const QJsonObject said = ask("chat/messages", {{"chat", rec.id}});
    check(found && said["messages"].toArray().size() == 2 && said["messages"][1]["text"] == "earlier answer",
          "with chat.read, it lists chats and reads one's messages");
    const QJsonObject wrote = ask("workspace/write", {{"chat", rec.id}, {"path", "notes/a.txt"}, {"text", "hello"}});
    const QJsonObject read = ask("workspace/read", {{"chat", rec.id}, {"path", "notes/a.txt"}});
    const QJsonObject ls = ask("workspace/list", {{"chat", rec.id}, {"path", "notes"}});
    QFile::link("/etc/hosts", ws + "/out");
    check(wrote["size"] == 5 && read["text"] == "hello" && ls["entries"][0]["name"] == "a.txt" &&
              ask("workspace/read", {{"chat", rec.id}, {"path", "../messages.json"}})["error"]["code"] == -32003 &&
              ask("workspace/read", {{"chat", rec.id}, {"path", "out"}})["error"]["code"] == -32003 &&
              ask("workspace/write", {{"chat", rec.id}, {"path", "/tmp/x"}, {"text", "x"}})["error"]["code"] == -32003,
          "with workspace, it reads and writes the chat's workspace, and nothing outside it (.., a link, a path)");
    {
        // Links put in the workspace (by code the sandbox ran, say): none is followed, even dangling ones.
        const QString outside = QDir::cleanPath(paths::dataDir() + "/../outside");
        QDir(outside).removeRecursively();
        QDir().mkpath(outside);
        QFile::link(outside + "/escaped.txt", ws + "/dangling.md");          // a link to a file not there yet
        QFile::link(outside, ws + "/folderlink");                            // a link to a folder
        ::mkfifo(QFile::encodeName(ws + "/pipe").constData(), 0644);
        QElapsedTimer t;
        t.start();
        const QJsonObject fifo = ask("workspace/read", {{"chat", rec.id}, {"path", "pipe"}});
        check(ask("workspace/write", {{"chat", rec.id}, {"path", "dangling.md"}, {"text", "x"}})["error"]["code"] == -32003 &&
                  ask("workspace/write", {{"chat", rec.id}, {"path", "folderlink/sub/f.txt"}, {"text", "x"}})["error"]["code"] ==
                      -32003 &&
                  ask("workspace/list", {{"chat", rec.id}, {"path", "folderlink"}})["error"]["code"] == -32003 &&
                  !QFileInfo::exists(outside + "/escaped.txt") && !QFileInfo::exists(outside + "/sub"),
              "a link in the workspace is never followed: not a dangling one, not one to a folder");
        check(fifo["error"]["code"] == -32003 && t.elapsed() < 5000, "...and a FIFO there can't hold the app up");
        bool linkListed = false;
        for (const QJsonValue &e : ask("workspace/list", {{"chat", rec.id}})["entries"].toArray())
            linkListed = linkListed || (e["name"] == "dangling.md" && e["link"] == true);
        check(linkListed, "...links are listed as links");
        QFile::remove(ws + "/dangling.md");
        QFile::remove(ws + "/folderlink");
        QFile::remove(ws + "/pipe");
        QDir(outside).removeRecursively();
    }
    check(ask("ui/notify", {{"title", "a"}})["error"].isUndefined() && ask("ui/notify", {{"title", "b"}})["error"]["code"] == -32004,
          "notifications: at most one every 2 seconds");
    check(ask("chat/send", {{"chat", rec.id}, {"text", "x"}})["error"]["code"] == -32001 &&
              ask("chat/send", {{"chat", rec.id}, {"text", "x"}})["error"]["data"].toObject()["permission"] == "chat.send" &&
              ask("chat/messages", {{"chat", "../../etc"}})["error"]["code"] == -32003,
          "what it wasn't allowed is refused, naming the permission; a chat that isn't one is not found");
    check(ask("app/check", {{"app", "svc"}})["up"] == true && ask("app/check", {{"app", "other"}})["error"]["code"] == -32001,
          "app/check reaches an outside app it declared, and no other");
    host.setAsker([](const QString &, const QString &) { return false; });
    const bool refusedStart = ask("app/start", {{"app", "svc"}})["error"]["code"] == -32002;
    host.setAsker([](const QString &, const QString &text) { return text.contains("touch"); });
    const bool started = ask("app/start", {{"app", "svc"}})["started"] == true;
    host.setAsker({});
    check(refusedStart && started && waitFor([&] { return QFileInfo::exists(touched); }, 5000),
          "app/start asks you first, says so if you say no, and starts it if you say yes");

    // The chat: its Plugins tab, commands, file actions, cards, events, what a plugin may do.
    ChatPage chat;
    chat.resize(1200, 760);
    chat.show();
    const QString agentLog = paths::dataDir() + "/plugin_agent.jsonl";
    QFile::remove(agentLog);
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert("PLUGIN_AGENT_LOG", agentLog);
    chat.begin(c, Command{"python3", {"-c", kPluginAgent}, {}, {}}, env, messages);
    // What a plugin may do to the chat goes to this page (the main window does the same with its own).
    struct Chats : PluginChats {
        ChatPage *page;
        explicit Chats(ChatPage *p) : page(p) {}
        QString openChat() const override { return page->chatId(); }
        bool draft(const QString &c, const QString &t) override { return c == page->chatId() && (page->pluginDraft(t), true); }
        bool note(const QString &c, const QString &p, const QString &t) override {
            return c == page->chatId() && (page->pluginNote(p, t), true);
        }
        bool send(const QString &c, const QString &p, const QString &t) override {
            return c == page->chatId() && (page->pluginSend(p, t), true);
        }
        bool show(const QString &c, const QString &p, const QString &t) override {
            return c == page->chatId() && (page->pluginShow(p, t), true);
        }
    } chats(&chat);
    host.setChats(&chats);
    auto *tab = byText<QToolButton>(&chat, "Plugins");
    auto *panels = chat.findChild<QComboBox *>("pluginPanels");
    auto *view = static_cast<PanelView *>(chat.findChild<QWidget *>("pluginView"));
    check(chat.chatId() == rec.id && tab && !tab->isHidden() && panels && panels->count() == 1 &&
              panels->itemText(0) == "Host tester · Main",
          "a chat's Plugins tab lists the plugins' panels");
    tab->click();
    check(view && waitFor([&] { return byText<QLabel>(view, "Hello " + rec.id) != nullptr; }, 10000),
          "...and shows one, drawn from what its program sends");
    shot(chat, "plugin-panel-open");
    auto *list = view->findChild<QListWidget *>("panelList");
    if (list && list->count() == 2)
        emit list->itemClicked(list->item(1));
    check(waitFor([&] { return byText<QLabel>(view, "picked b") != nullptr; }, 10000),
          "clicking an item sends its action; the answer redraws the panel");
    host.call("tester.host", "command/run", {{"command", "t"}, {"args", "ask panel/update " + QString::fromUtf8(
        QJsonDocument(QJsonObject{{"panel", "main"}, {"chat", rec.id}, {"content", QJsonObject{{"type", "text"}, {"text", "pushed"}}}})
            .toJson(QJsonDocument::Compact))}}, {});
    check(waitFor([&] { return byText<QLabel>(view, "pushed") != nullptr; }, 10000),
          "a program can update its panel whenever it likes");
    shot(chat, "plugin-panel");

    auto *input = chat.findChild<QPlainTextEdit *>("chatInput");
    auto *hint = chat.findChild<QLabel *>("commandHint");
    waitFor([&] { return input->isEnabled(); }, 10000);
    input->setPlainText("/gr");
    check(hint && !hint->isHidden() && hint->text().contains("/greet — Greet (Host tester)"),
          "typing / shows the plugins' commands that match");
    check(type(&chat, "/greet the team"), "a prompt command typed");
    const auto sent = [&] {
        QStringList texts;
        for (const QJsonObject &m : readLines(agentLog))
            if (m["type"] == "user")
                texts << m["content"].toString();
        return texts;
    };
    check(waitFor([&] { return sent().contains("Say hello to the team in " + rec.id + "."); }, 10000),
          "...is sent as your message, its {args} and {chat} filled in");
    check(waitFor([&] { return !chat.isBusy(); }, 10000), "...and answered");
    bool card = false;
    for (QTextBrowser *v : chat.findChildren<QTextBrowser *>("pluginCard"))
        card = card || v->toPlainText().contains("int main(void)");
    check(card, "a tool result a plugin has a card for is shown its way (a code card)");
    const auto events = [&] { return readLines(plugins::dataFolder("tester.host") + "/events.jsonl"); };
    const auto sawEvent = [&](const QString &name, const std::function<bool(const QJsonObject &)> &ok) {
        for (const QJsonObject &e : events())
            if (e["name"] == name && e["chat"] == rec.id && ok(e["data"].toObject()))
                return true;
        return false;
    };
    check(waitFor([&] {
              return sawEvent("chat.message", [](const QJsonObject &d) { return d["role"] == "user"; }) &&
                     sawEvent("chat.message", [](const QJsonObject &d) { return d["text"] == "Done."; }) &&
                     sawEvent("chat.tool_call", [](const QJsonObject &d) {
                         return d["tool"] == "ghidra__decompile_function" && d["result"].toString().contains("main");
                     }) &&
                     sawEvent("chat.turn_done", [](const QJsonObject &d) { return d["tool_calls"] == 1; });
          }, 10000),
          "its program gets the events it asked for: messages, tool calls, the reply done");

    // A run command's outcomes, each as the plugin's (and only with its permission).
    check(type(&chat, "/t show hi there") && waitFor([&] { return hasNote(&chat, "◆ Host tester: hi there"); }, 10000),
          "a run command's program answers; show is a line in the chat, as the plugin's");
    check(type(&chat, "/t draft some text") && waitFor([&] { return input->toPlainText() == "some text"; }, 10000),
          "...draft puts text in the input box");
    input->clear();
    check(type(&chat, "/t note remember this") &&
              waitFor([&] { return hasNote(&chat, "◆ The Host tester plugin left a note"); }, 10000),
          "...note is for the model, with your next message");
    check(type(&chat, "/t send please") &&
              waitFor([&] { return hasNote(&chat, "◆ Host tester: it wanted to send a message"); }, 10000) &&
              !sent().contains("please"),
          "...and send without chat.send is refused, saying so");
    {
        // With chat.send: its message is its own (marked), and what you are typing stays.
        write(src + "/plugin.json", manifest(QJsonArray(allowed) << QJsonObject{{"kind", "chat.send"}}));
        plugins::install(plugins::stageFolder(src), &why);   // the install page is where you'd allow it
        plugins::setOn("tester.host", true, &why);
        host.sync();
        waitFor([&] { return host.running("tester.host"); }, 15000);
    }
    check(type(&chat, "next") && waitFor([&] {
              for (const QJsonObject &m : readLines(agentLog))
                  if (m["type"] == "user" && m["content"] == "next" &&
                      m["notes"].toArray().contains("From the Host tester plugin: remember this"))
                      return true;
              return false;
          }, 10000),
          "the plugin's note goes to the model with that message");
    waitFor([&] { return !chat.isBusy(); }, 10000);
    input->setPlainText("my half-typed message");
    host.call("tester.host", "command/run", {{"command", "t"}, {"args", "ask chat/send " + QString::fromUtf8(
        QJsonDocument(QJsonObject{{"chat", rec.id}, {"text", "/greet nobody"}}).toJson(QJsonDocument::Compact))}}, {});
    check(waitFor([&] { return sent().contains("[From the Host tester plugin] /greet nobody"); }, 10000) &&
              input->toPlainText() == "my half-typed message",
          "a plugin's message is sent as its own, marked, never as a slash command, and leaves your typing alone");
    waitFor([&] { return !chat.isBusy(); }, 10000);
    input->clear();

    // A file action on an attachment that matches.
    const QString elf = paths::dataDir() + "/sample.bin";
    write(elf, QByteArray::fromHex("7f454c46020101") + QByteArray(64, '\0'));
    chat.addFiles({elf});
    auto *actions = chat.findChild<QToolButton *>("fileActions");
    check(actions && actions->menu() && actions->menu()->actions().size() == 1 &&
              actions->menu()->actions().first()->text() == "Look at this ELF (Host tester)",
          "an attached file a plugin's file action matches (its first bytes) offers it");
    if (actions)
        actions->menu()->actions().first()->trigger();
    check(waitFor([&] { return hasNote(&chat, "◆ Host tester: file sample.bin"); }, 10000) &&
              waitFor([&] { return sawEvent("file.attached", [](const QJsonObject &d) { return d["name"] == "sample.bin"; }); }, 10000),
          "...which its program runs; attaching it was an event too");

    // A chat preset: its instructions go to the model, its message into the box.
    chat.applyPreset(QJsonObject{{"plugin", "Host tester"}, {"title", "Reverse engineer"},
                                 {"instructions", "Record findings."}, {"message", "Start with a triage."}});
    check(input->toPlainText() == "Start with a triage." && hasNote(&chat, "◆ Started from the Host tester"),
          "a chat preset puts its message in the box and says where the chat started from");
    input->clear();

    // Its own settings, given to the program; asking for more than it may at the handshake stops it.
    plugins::Plugin hp;
    plugins::find("tester.host", &hp);
    plugins::saveSettings("tester.host", QJsonObject{{"bad_events", true}}, &why);
    host.notify("tester.host", "settings/changed", QJsonObject{{"settings", plugins::settingsOf(hp)}});
    check(waitFor([&] { return !readLines(plugins::dataFolder("tester.host") + "/settings.jsonl").isEmpty(); }, 10000),
          "its settings are saved and sent to its program when they change");
    check(call("command/run", {{"command", "t"}, {"args", "crash"}}).second["message"].toString().contains("stopped") &&
              waitFor([&] { return host.running("tester.host"); }, 1000) == false,
          "a program that crashes: what waited gets an error");
    check(waitFor([&] { return host.status("tester.host").contains("asked for the event made.up"); }, 15000),
          "...it is started again; asking for an event it may not see stops it, saying why");
    plugins::saveSettings("tester.host", QJsonObject{{"bad_events", false}}, &why);

    // Turned off, its program stops, its panel goes.
    plugins::setOn("tester.host", false, &why);
    host.sync();
    chat.refreshPlugins();
    check(!host.running("tester.host") && tab->isHidden(), "turned off: its program stops and the Plugins tab goes");
    chat.stopAgent();
    host.forgetChats(&chats);
    plugins::remove("tester.host", false, &why);
    QFile::remove(plugins::recordPath());
    history::remove(rec);
}

// A plugin's sandbox: offered in Settings → Sandbox only once it passed the probes (Check), and
// then given to the code runner (--backend-plugin).
static void checkPluginSandbox() {
    fprintf(stderr, "plugin sandbox\n");
    QString why;
    const QString box = QString::fromLocal8Bit(qgetenv("AI_CONSOLE_PYTHON_DIR")) + "/../sdk/examples/seatbelt-box";
    const plugins::Candidate cand = plugins::stageFolder(QDir::cleanPath(box));
    check(cand.error.isEmpty() && !cand.m.of("sandbox-backend").isEmpty() && plugins::install(cand, &why) &&
              plugins::setOn(cand.m.id, true, &why),
          "the SDK's reference sandbox plugin installs (for development) and turns on");
    const QString bid = cand.m.of("sandbox-backend").value(0).id;
    const auto runnerArgs = [] {
        return QVariant(commands::codeRunnerServer(paths::dataDir() + "/x/messages.json")["args"].toArray().toVariantList())
            .toStringList();
    };
    QList<contrib::Backend> backends = contrib::sandboxBackends();
    check(backends.size() == 1 && !backends.first().passed && !runnerArgs().contains("--backend-plugin"),
          "until it passes the checks it isn't offered, and the code runner isn't given it");
    {
        SettingsDialog dialog(settings::defaults());
        auto *checkButton = dialog.findChild<QPushButton *>("checkBackend-" + bid);
        auto *menu = dialog.findChild<QComboBox *>("sandboxChoice");
        check(checkButton && menu && menu->findData(bid) < 0, "Settings → Sandbox lists it with Check, not in the menu");
        if (auto *tabs = dialog.findChild<QTabWidget *>())
            for (int i = 0; i < tabs->count(); ++i)
                if (tabs->tabText(i) == "Sandbox")
                    tabs->setCurrentIndex(i);
        dialog.resize(700, 760);
        dialog.show();
        shot(dialog, "settings-sandbox-plugin");
        if (auto *tabs = dialog.findChild<QTabWidget *>())
            for (int i = 0; i < tabs->count(); ++i)
                if (tabs->tabText(i) == "Plugins")
                    tabs->setCurrentIndex(i);
        shot(dialog, "settings-plugins");
        if (auto *tabs = dialog.findChild<QTabWidget *>())
            for (int i = 0; i < tabs->count(); ++i)
                if (tabs->tabText(i) == "Sandbox")
                    tabs->setCurrentIndex(i);
        bool told = false;
        QTimer closer;
        QObject::connect(&closer, &QTimer::timeout, [&] {
            if (auto *b = qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
                told = b->text().startsWith("It passed");
                b->accept();
            }
        });
        closer.start(200);
        if (checkButton)
            checkButton->click();
        check(waitFor([&] { return told; }, 120000) && waitFor([&] { return menu->findData(bid) >= 0; }, 5000),
              "Check runs the probes through it: it passed, and is in the menu now");
    }
    backends = contrib::sandboxBackends();
    const QStringList args = runnerArgs();
    check(backends.first().passed && args.contains(bid + '=' + backends.first().plugin.dir) &&
              args.contains("--plugin-data") && args.contains("--sdk"),
          "...and the code runner is given it, with where plugins keep their data and the library");
    const QJsonArray results = plugins::probes(cand.m.id)["backends"].toObject()[bid].toObject()["results"].toArray();
    check(results.size() == 7, "what each probe found is kept with the plugin");
    {
        QProcess py;
        py.start("python3", {"-c", "import sys; sys.path.insert(0, sys.argv[1]); import sandbox; "
                                   "print(sandbox.files_digest(sys.argv[2]))",
                             commands::pythonDir(), backends.first().plugin.dir});
        py.waitForFinished(30000);
        const QStringList digests = contrib::codeRunnerDigests();
        check(QString::fromUtf8(py.readAllStandardOutput()).trimmed() == plugins::filesDigest(backends.first().plugin) &&
                  digests.size() == 1 && digests.first() == bid + '=' + plugins::filesDigest(backends.first().plugin) &&
                  args.contains("--backend-digest"),
              "the code runner gets its files' digest, and computes the same one before starting its program");
    }
    {
        // A change to its files: it must pass again.
        QFile f(backends.first().plugin.dir + "/plugin.json");
        const QByteArray was = f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
        f.close();
        QFile w(backends.first().plugin.dir + "/plugin.json");
        if (w.open(QIODevice::WriteOnly))
            w.write(was + "\n");
        w.close();
        const bool stale = !contrib::sandboxBackends().first().passed;
        if (w.open(QIODevice::WriteOnly))
            w.write(was);
        w.close();
        check(stale && contrib::sandboxBackends().first().passed, "a change to its files means it must pass again");
    }
    {
        ChatPage chat;
        const QString saved = settings::current().sandbox;
        settings::current().sandbox = bid;
        LaunchConfig c;
        c.provider = "local";
        c.runCode = true;
        const SessionRecord rec = history::create(true, c, "sandbox chat");
        chat.begin(c, Command{"python3", {"-c", "import time; time.sleep(30)"}, {}, {}}, QProcessEnvironment::systemEnvironment(),
                   history::messagesPath(rec));
        auto *line = chat.findChild<QLabel *>("sandboxLine");
        check(line && waitFor([&] { return line->text().contains("from the"); }, 5000) &&
                  line->text().contains("process isolation"),
              "a chat's sandbox line names the plugin's sandbox when it is the one chosen");
        settings::current().sandbox = "gone-box";
        chat.refreshPlugins();
        check(waitFor([&] { return line->text().contains("can't be used now"); }, 5000),
              "...and says runs are refused when the one chosen can't be used");
        settings::current().sandbox = saved;
        chat.stopAgent();
        history::remove(rec);
    }
    plugins::remove(cand.m.id, false, &why);
    QFile::remove(plugins::recordPath());
}

// Updating QwO itself (AppUpdate.h, UpdateBar): reading GitHub's answer, where it can't update,
// downloading and checking a release (its SHA-256, the app's signature, bundle id and version),
// and the helper that swaps the copies. Offline: the release, its DMG and SHA256SUMS are files here,
// and the "installed" QwO is a stand-in app in a folder of the test's own.
static void checkAppUpdate() {
    fprintf(stderr, "app updates\n");
    using appupdate::Release;
    QString why;
    const QString root = QDir::cleanPath(paths::dataDir() + "/../update-test");
    QDir(root).removeRecursively();
    QDir().mkpath(root + "/Applications");
    const auto write = [](const QString &path, const QByteArray &text) {
        QDir().mkpath(QFileInfo(path).absolutePath());
        QFile f(path);
        if (f.open(QIODevice::WriteOnly))
            f.write(text);
    };
    // A stand-in QwO.app: a real (ad hoc) signature over a copy of /usr/bin/true.
    const auto makeApp = [&](const QString &dir, const QString &id, const QString &version) {
        QDir(dir).removeRecursively();
        QDir().mkpath(dir + "/Contents/MacOS");
        QFile::copy("/usr/bin/true", dir + "/Contents/MacOS/ai_console");
        write(dir + "/Contents/Info.plist", QStringLiteral(
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<plist version=\"1.0\"><dict>"
            "<key>CFBundleIdentifier</key><string>%1</string><key>CFBundleExecutable</key><string>ai_console</string>"
            "<key>CFBundlePackageType</key><string>APPL</string>"
            "<key>CFBundleShortVersionString</key><string>%2</string></dict></plist>\n").arg(id, version).toUtf8());
        QProcess::execute("/usr/bin/codesign", {"--force", "--sign", "-", dir});
    };
    const auto makeDmg = [&](const QString &name, const QString &id, const QString &version, bool tamper) {
        const QString src = root + "/dmg-" + name;
        makeApp(src + "/QwO.app", id, version);
        if (tamper) {                                  // after signing: the signature no longer matches
            QFile f(src + "/QwO.app/Contents/MacOS/ai_console");
            if (f.open(QIODevice::Append))
                f.write("x");
        }
        const QString dmg = root + "/" + name + ".dmg";
        QFile::remove(dmg);
        QProcess::execute("/usr/bin/hdiutil", {"create", "-quiet", "-fs", "HFS+", "-srcfolder", src, "-volname", "QwO", "-format", "UDZO", dmg});
        return dmg;
    };
    // A release as GitHub's API gives it, its files here; `sumsFor` is what SHA256SUMS says the DMG is.
    const auto release = [&](const QString &version, const QString &dmg, const QString &sumsFor) {
        const QString dmgName = QStringLiteral("QwO-%1-universal.dmg").arg(version);
        const QString dir = root + "/release-" + version;
        QDir(dir).removeRecursively();
        QDir().mkpath(dir);
        QFile::copy(dmg, dir + "/" + dmgName);
        write(dir + "/SHA256SUMS", (sumsFor + "  " + dmgName + "\n" + QString(64, 'b') + "  python-runtime.tar.xz\n").toUtf8());
        write(root + "/latest.json", QJsonDocument(QJsonObject{
            {"tag_name", "v" + version}, {"name", "QwO " + version}, {"draft", false}, {"prerelease", false},
            {"html_url", "https://github.com/gavcs/QwO/releases/tag/v" + version},
            {"body", "**New** in " + version + "\n\n<script>alert(1)</script>"},
            {"assets", QJsonArray{
                QJsonObject{{"name", dmgName}, {"size", QFileInfo(dmg).size()},
                            {"browser_download_url", QUrl::fromLocalFile(dir + "/" + dmgName).toString()}},
                QJsonObject{{"name", "SHA256SUMS"}, {"size", 100},
                            {"browser_download_url", QUrl::fromLocalFile(dir + "/SHA256SUMS").toString()}}}}}).toJson());
    };

    // GitHub's answer.
    {
        QString e1, e2, e3, e4;
        const Release draft = appupdate::parse(R"({"tag_name": "v9.0.0", "draft": true})", &e1);
        const Release odd = appupdate::parse(R"({"tag_name": "nightly", "assets": []})", &e2);
        const Release bare = appupdate::parse(R"({"tag_name": "v0.3.0", "assets": []})", &e3);
        const Release good = appupdate::parse(R"({"tag_name": "v0.3.0", "body": "notes", "assets": [
            {"name": "QwO-0.3.0-universal.dmg", "size": 5, "browser_download_url": "https://github.com/gavcs/QwO/releases/download/v0.3.0/QwO-0.3.0-universal.dmg"},
            {"name": "SHA256SUMS", "browser_download_url": "https://github.com/gavcs/QwO/releases/download/v0.3.0/SHA256SUMS"},
            {"name": "QwO-0.3.0-universal.dmg.evil", "browser_download_url": "ftp://x/y"}]})", &e4);
        check(!draft.valid() && e1.contains("draft") && !odd.valid() && e2.contains("isn't a version") &&
                  !bare.valid() && e3.contains("SHA256SUMS") && good.valid() && e4.isEmpty() &&
                  good.version == "0.3.0" && good.dmgSize == 5 && good.notes == "notes" &&
                  appupdate::isNewer(good, "0.2.1") && !appupdate::isNewer(good, "0.3.0") &&
                  !appupdate::isNewer(good, "1.0.0"),
              "app updates: GitHub's latest release is read (never a draft; a version tag, its DMG and SHA256SUMS)");
        const QByteArray sums = QByteArray(64, 'A') + "  QwO-0.3.0-universal.dmg\n" + QByteArray(64, 'c') + " *other\n";
        check(appupdate::listedSha256(sums, "QwO-0.3.0-universal.dmg") == QString(64, 'a') &&
                  appupdate::listedSha256(sums, "other") == QString(64, 'c') && appupdate::listedSha256(sums, "nope").isEmpty(),
              "app updates: SHA256SUMS is read");
    check(appupdate::readableNotes("Hi.\n\n<!-- a note -->\n<details><summary>Commits since v0.2.0</summary>\n\n- one\n\n"
                                   "</details>\n\n```\n<kept>\n```") ==
              "Hi.\n\n**Commits since v0.2.0**\n\n- one\n\n```\n<kept>\n```",
          "app updates: What's new takes HTML tags and comments out of the notes, but not out of code blocks");
    }
    // Where it can't replace the app.
    {
        const QString ro = root + "/read-only";
        QDir().mkpath(ro + "/QwO.app");
        QFile::setPermissions(ro, QFileDevice::ReadOwner | QFileDevice::ExeOwner);
        check(appupdate::cantReplace(root + "/Applications/QwO.app", true).contains("development build") &&
                  appupdate::cantReplace("", false).contains("isn't running from its app") &&
                  appupdate::cantReplace("/private/var/folders/x/AppTranslocation/ABC/d/QwO.app", false).contains("temporary copy") &&
                  appupdate::cantReplace(ro + "/QwO.app", false).contains("can't write to") &&
                  appupdate::cantReplace(root + "/Applications/QwO.app", false).isEmpty(),
              "app updates: not from a development build, App Translocation or a folder it can't write to");
        QFile::setPermissions(ro, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
    }

    // The flow, against a stand-in QwO 0.2.1.
    const QString app = root + "/Applications/QwO.app";
    makeApp(app, appupdate::kBundleId, "0.2.1");
    qputenv("AI_CONSOLE_UPDATE_URL", QUrl::fromLocalFile(root + "/latest.json").toString().toUtf8());
    AppUpdater &u = AppUpdater::instance();
    u.reset();
    u.setBundle(app, "0.2.1");
    UpdateBar bar;
    auto *barMain = bar.findChild<QPushButton *>("updateMain");
    auto *barText = bar.findChild<QLabel *>("updateText");
    const auto settle = [&] {
        return waitFor([&] {
            const auto st = u.state();
            return st != AppUpdater::State::Checking && st != AppUpdater::State::Downloading &&
                   st != AppUpdater::State::Preparing;
        }, 60000);
    };
    const QString good = makeDmg("good", appupdate::kBundleId, "0.3.0", false);

    release("0.2.0", good, plugins::sha256Of(good));
    u.check(true);
    settle();
    check(u.state() == AppUpdater::State::UpToDate && !bar.isHidden() && barText->text().contains("newest version"),
          "app updates: an older release: up to date, said so when you asked");

    release("0.3.0", good, QString(64, 'a'));
    u.check(true);
    settle();
    check(u.state() == AppUpdater::State::Available && !bar.isHidden() && barMain->text() == "Update" &&
              barText->text() == "QwO 0.3.0 is out." && bar.findChild<QPushButton *>("updateNotes")->isVisible() == !bar.isHidden(),
          "app updates: a newer release is offered, with What's new");
    u.download();
    settle();
    check(u.state() == AppUpdater::State::Failed && u.error().contains("SHA-256 isn't the one") &&
              !QFileInfo::exists(root + "/Applications/.QwO-update.app") &&
              QDir(appupdate::updatesDir()).entryList({"*.dmg", "*.part"}, QDir::Files).isEmpty() &&
              barText->text().startsWith("Couldn't update QwO") && barMain->text() == "Try again",
          "app updates: a download whose SHA-256 isn't the release's is thrown away");

    const QString tampered = makeDmg("tampered", appupdate::kBundleId, "0.3.0", true);
    release("0.3.0", tampered, plugins::sha256Of(tampered));
    u.reset();
    u.check(true);
    settle();
    u.download();
    settle();
    check(u.state() == AppUpdater::State::Failed && u.error().contains("signature") &&
              !QFileInfo::exists(root + "/Applications/.QwO-update.app"),
          "app updates: an app whose signature doesn't check out is refused");

    const QString other = makeDmg("other", "com.example.other", "0.3.0", false);
    release("0.3.0", other, plugins::sha256Of(other));
    u.reset();
    u.check(true);
    settle();
    u.download();
    settle();
    check(u.state() == AppUpdater::State::Failed && u.error().contains("isn't QwO"),
          "app updates: an app that isn't QwO (another bundle id) is refused");

    release("0.3.0", good, plugins::sha256Of(good));
    u.reset();
    u.check(true);
    settle();
    u.download();
    settle();
    const QString staged = root + "/Applications/.QwO-update.app";
    check(u.state() == AppUpdater::State::Ready && u.staged() == staged &&
              appupdate::bundleValue(staged, "CFBundleShortVersionString") == "0.3.0" &&
              appupdate::bundleValue(app, "CFBundleShortVersionString") == "0.2.1" && barMain->text() == "Restart now" &&
              QDir(appupdate::updatesDir()).entryList({"*.dmg", "*.part"}, QDir::Files).isEmpty(),
          "app updates: a good release is downloaded, checked and prepared beside the app, which is untouched");

    // The swap, run as it would be once QwO has quit (a stand-in process quits instead).
    const QString script = appupdate::updatesDir() + "/swap-test.sh";
    write(script, appupdate::swapScript().toUtf8());
    {
        QProcess quitter;
        quitter.start("/bin/sleep", {"1"});
        quitter.waitForStarted();
        QProcess swap;
        swap.start("/bin/sh", {script, QString::number(quitter.processId()), app, staged, appupdate::updatesDir(), "0.3.0", "0"});
        swap.waitForFinished(20000);
        quitter.waitForFinished(5000);
        check(swap.exitCode() == 0 && appupdate::bundleValue(app, "CFBundleShortVersionString") == "0.3.0" &&
                  appupdate::bundleValue(root + "/Applications/.QwO-previous.app", "CFBundleShortVersionString") == "0.2.1" &&
                  !QFileInfo::exists(staged),
              "app updates: once QwO has quit, the new copy is put in place and the old one set aside");
        const QString said = appupdate::startUp("0.3.0", app);
        check(said == "QwO was updated to 0.3.0." && !QFileInfo::exists(root + "/Applications/.QwO-previous.app") &&
                  QFileInfo::exists(appupdate::updatesDir() + "/started") && appupdate::startUp("0.3.0", app).isEmpty(),
              "...and the new copy, starting, says so once and deletes the old one");
    }
    {
        QProcess swap;
        swap.start("/bin/sh", {script, "999999", app, root + "/Applications/.QwO-gone.app", appupdate::updatesDir(), "0.4.0", "0"});
        swap.waitForFinished(20000);
        const QString said = appupdate::startUp("0.3.0", app);
        check(swap.exitCode() != 0 && appupdate::bundleValue(app, "CFBundleShortVersionString") == "0.3.0" &&
                  said.startsWith("The last update didn't finish") && said.contains("is gone"),
              "app updates: a swap that can't be done leaves the app as it was, and says why at the next start");
    }
    // 0.2.2: reopening. The new copy is opened and must say it started; if it doesn't in time,
    // the old one goes back and is opened instead. A stand-in opener runs the bundle's program,
    // so nothing is registered with macOS; the wait is 5 s here (90 s in the app).
    {
        const QString opener = root + "/opener.sh", opened = root + "/opened.log";
        const auto readFile = [](const QString &path) {
            QFile f(path);
            return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
        };
        write(opener, QStringLiteral("#!/bin/sh\necho \"$1\" >> '%1'\n"
                                     "exe=$(/usr/libexec/PlistBuddy -c 'Print :CFBundleExecutable' \"$1/Contents/Info.plist\")\n"
                                     "\"$1/Contents/MacOS/$exe\" &\n").arg(opened).toUtf8());
        QFile::setPermissions(opener, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
        const QString exe = appupdate::bundleValue(app, "CFBundleExecutable");
        const auto newCopy = [&](const QString &version, const QByteArray &program) {
            const QString copy = root + "/Applications/.QwO-update.app";
            QDir(copy).removeRecursively();
            QProcess::execute("/usr/bin/ditto", {app, copy});
            QProcess::execute("/usr/libexec/PlistBuddy",
                              {"-c", "Set :CFBundleShortVersionString " + version, copy + "/Contents/Info.plist"});
            QFile::remove(copy + "/Contents/MacOS/" + exe);
            write(copy + "/Contents/MacOS/" + exe, program);
            QFile::setPermissions(copy + "/Contents/MacOS/" + exe,
                                  QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
            return copy;
        };
        const auto runSwap = [&](const QString &copy, const QString &version) {
            QProcess quitter;
            quitter.start("/bin/sleep", {"1"});
            quitter.waitForStarted();
            QProcess swap;
            swap.start("/bin/sh", {script, QString::number(quitter.processId()), app, copy, appupdate::updatesDir(),
                                   version, "1", "25", opener});
            swap.waitForFinished(30000);
            quitter.waitForFinished(5000);
            return swap.exitCode();
        };
        const QString parent = root + "/Applications";
        QFile::remove(opened);
        // One that never says it started: rolled back, and the old one opened again.
        const int failedRun = runSwap(newCopy("0.4.0", "#!/bin/sh\nexit 0\n"), "0.4.0");
        const QStringList openedApps = QString::fromUtf8(readFile(opened)).split('\n', Qt::SkipEmptyParts);
        check(failedRun != 0 && appupdate::bundleValue(app, "CFBundleShortVersionString") == "0.3.0" &&
                  appupdate::bundleValue(parent + "/.QwO-failed.app", "CFBundleShortVersionString") == "0.4.0" &&
                  !QFileInfo::exists(parent + "/.QwO-previous.app") &&
                  !QFileInfo::exists(appupdate::updatesDir() + "/swapped") && openedApps == QStringList{app, app},
              "app updates: a new copy that doesn't start in time is rolled back, and the old one is opened again");
        const QString saidBack = appupdate::startUp("0.3.0", app);
        check(saidBack.contains("didn't start, so the version you had is back") &&
                  !QFileInfo::exists(parent + "/.QwO-failed.app"),
              "...which the next start says, and it removes the copy that failed");
        // One that does: it stays, the old one set aside until it starts.
        QFile::remove(opened);
        const int goodRun = runSwap(newCopy("0.4.0", QStringLiteral("#!/bin/sh\ntouch '%1/started'\n")
                                                         .arg(appupdate::updatesDir()).toUtf8()),
                                    "0.4.0");
        check(goodRun == 0 && appupdate::bundleValue(app, "CFBundleShortVersionString") == "0.4.0" &&
                  appupdate::bundleValue(parent + "/.QwO-previous.app", "CFBundleShortVersionString") == "0.3.0" &&
                  readFile(appupdate::updatesDir() + "/swapped").trimmed() == "0.4.0" &&
                  QString::fromUtf8(readFile(opened)).trimmed() == app,
              "app updates: a new copy that starts is kept, opened once");
    }
    u.reset();
    u.setBundle({}, {});
    qunsetenv("AI_CONSOLE_UPDATE_URL");
    QDir(root).removeRecursively();
}

// A GUI program's screen on its card (DisplayView): a VNC client on the box's relayed socket. A
// stand-in display (tests/fake_vnc.py) is red above the middle and blue below, and notes what it gets.
static void checkDisplayView() {
    fprintf(stderr, "display view\n");
    const QString dir = QDir::cleanPath(paths::dataDir() + "/../display-test");
    QDir(dir).removeRecursively();
    QDir().mkpath(dir);
    // A short path: a Unix socket's is at most 104 bytes.
    QTemporaryDir short_(QDir::tempPath() + "/qwo-dv-XXXXXX");
    const QString sock = short_.path() + "/vnc.sock", events = dir + "/events.jsonl";
    DisplayView view(sock);                    // before the display is up: it waits for it
    view.resize(640, 400);
    view.show();
    waitFor([] { return false; }, 400);
    const bool waited = !view.connected();
    QProcess fake;
    fake.start("python3", {QString::fromLocal8Bit(qgetenv("AI_CONSOLE_PYTHON_DIR")) + "/../tests/fake_vnc.py", sock,
                           events, "64", "40"});
    fake.waitForStarted();
    const bool drew = waitFor([&] {
        return view.connected() && view.screenSize() == QSize(64, 40) &&
               view.screen().pixelColor(10, 5) == QColor(255, 0, 0) && view.screen().pixelColor(10, 35) == QColor(0, 0, 255);
    }, 10000);
    check(waited && drew, "a program's screen waits for the box's display, then shows what it shows");
    // 64×40 drawn in 640×400: 10× each way, so the widget's middle is the screen's (32, 20).
    QMouseEvent press(QEvent::MouseButtonPress, QPointF(325, 205), view.mapToGlobal(QPointF(325, 205)), Qt::LeftButton,
                      Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(&view, &press);
    QMouseEvent release(QEvent::MouseButtonRelease, QPointF(325, 205), view.mapToGlobal(QPointF(325, 205)),
                        Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QCoreApplication::sendEvent(&view, &release);
    QKeyEvent keyDown(QEvent::KeyPress, Qt::Key_A, Qt::NoModifier, "a");
    QCoreApplication::sendEvent(&view, &keyDown);
    QKeyEvent keyUp(QEvent::KeyRelease, Qt::Key_A, Qt::NoModifier, "a");
    QCoreApplication::sendEvent(&view, &keyUp);
    QKeyEvent ctrlC(QEvent::KeyPress, Qt::Key_C, Qt::ControlModifier, QString(QChar(3)));
    QCoreApplication::sendEvent(&view, &ctrlC);
    const auto lines = [&] {
        QFile f(events);
        return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.readAll()) : QString();
    };
    check(waitFor([&] {
              const QString got = lines();
              return got.contains("{\"x\": 32, \"y\": 20, \"buttons\": 1}") && got.contains("{\"x\": 32, \"y\": 20, \"buttons\": 0}") &&
                     got.contains("{\"key\": 97, \"down\": true}") && got.contains("{\"key\": 97, \"down\": false}") &&
                     got.contains("{\"key\": 99, \"down\": true}");
          }, 5000),
          "...and passes clicks (at the right place) and keys to the program, Control+letter as the letter");
    // The larger view: over the window, then beside the chat (which moves over to make room), then back.
    {
        QMainWindow window;
        auto *content = new QWidget;
        new QVBoxLayout(content);
        window.setCentralWidget(content);
        content->setMinimumWidth(600);         // a chat that needs room: the window must not grow for it
        window.resize(1000, 700);
        window.show();
        DisplayOverlay *big = DisplayOverlay::open(&window, sock, "GUI program · test");
        const bool over = big && big->geometry() == window.rect() && big->isVisible() &&
                          waitFor([&] { return big->view()->connected(); }, 5000);
        QList<bool> said;
        if (big) {
            QObject::connect(big, &DisplayOverlay::besideChanged, [&said](bool on) { said << on; });
            big->setBeside(true);
        }
        waitFor([] { return false; }, 200);
        const bool beside = big && big->x() > 0 && big->x() + big->width() == window.width() && big->width() < 1000 &&
                            content->maximumWidth() == window.width() - big->width() && window.width() == 1000 &&
                            content->width() <= window.width() - big->width();
        QPointer<DisplayOverlay> gone(big);
        if (big)
            big->close();
        waitFor([&] {
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            return gone.isNull();
        }, 2000);
        check(over && beside && gone.isNull() && !window.isFullScreen() && content->maximumWidth() == QWIDGETSIZE_MAX &&
                  said == QList<bool>{true, false} && window.width() == 1000,
              "⤢ Larger view shows the screen over the window, or beside the chat (which makes room for it), and goes back");
    }
    // Detached: a window of its own (for another monitor); opening it again brings back the same one;
    // closing it leaves the program running.
    {
        DisplayWindow *own = DisplayWindow::open(sock, "GUI program · test");
        const bool up = own && own->isWindow() && !own->parentWidget() &&
                        waitFor([&] { return own->view()->connected(); }, 5000) && DisplayWindow::open(sock, "x") == own &&
                        !own->testAttribute(Qt::WA_QuitOnClose);
        QPointer<DisplayWindow> gone(own);
        if (own)
            own->close();
        waitFor([&] {
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            return gone.isNull();
        }, 2000);
        check(up && gone.isNull() && fake.state() == QProcess::Running && view.connected(),
              "⧉ Detach puts the screen in a window of its own; closing it leaves the program (and its card) running");
    }
    view.clearFocus();
    QWidget other;
    other.show();
    other.setFocus();
    fake.kill();
    fake.waitForFinished(3000);
    check(waitFor([&] { return !view.connected(); }, 5000), "...and says so when the screen closes");
    QDir(dir).removeRecursively();
}

// Plugin indexes (PluginIndex.h, PluginBrowser): reading one, browsing, installing from it with its
// SHA-256 checked, updates. Offline: the index and the archives are files here. With
// QWO_NETWORK_TESTS=1, also installs the Reverse engineering plugin from GitHub, as QwO's index lists it.
static void checkPluginIndex() {
    fprintf(stderr, "plugin index\n");
    QString why;
    const QString root = QDir::cleanPath(paths::dataDir() + "/../index-test");
    QDir(root).removeRecursively();
    QDir().mkpath(root);
    const auto write = [](const QString &path, const QByteArray &text) {
        QDir().mkpath(QFileInfo(path).absolutePath());
        QFile f(path);
        if (f.open(QIODevice::WriteOnly))
            f.write(text);
    };
    const auto makePlugin = [&](const QString &version) {
        const QString dir = root + "/src-" + version + "/indexed";
        write(dir + "/plugin.json", QJsonDocument(QJsonObject{
            {"manifest", 1}, {"id", "tester.indexed"}, {"name", "Indexed"}, {"version", version},
            {"description", "From an index."}, {"author", "tester"}, {"license", "MIT"},
            {"source", "https://example.com/indexed"}, {"api", "0.1"},
            {"contributes", QJsonArray{QJsonObject{{"kind", "tool-server"}, {"version", 1}, {"id", "indexed-tool"},
                                                   {"server", QJsonObject{{"command", "true"}}}}}}}).toJson());
        const QString zip = root + "/indexed-" + version + ".zip";
        QProcess::execute("/usr/bin/ditto", {"-c", "-k", "--keepParent", dir, zip});
        return zip;
    };
    const QString zip1 = makePlugin("0.1.0"), zip2 = makePlugin("0.2.0");
    const auto entry = [&](const QJsonArray &versions) {
        return QJsonDocument(QJsonObject{{"index", 1}, {"name", "Test index"}, {"plugins", QJsonArray{QJsonObject{
            {"id", "tester.indexed"}, {"name", "Indexed"}, {"description", "From an index."}, {"author", "tester"},
            {"license", "MIT"}, {"source", "https://example.com/indexed"}, {"reviewed", "2026-12-23"},
            {"versions", versions}}}}}).toJson();
    };
    const auto version = [](const QString &v, const QString &zip, const QString &sha, const QString &api = "0.1") {
        return QJsonObject{{"version", v}, {"api", api}, {"url", QUrl::fromLocalFile(zip).toString()},
                           {"sha256", sha}, {"size", QFileInfo(zip).size()}};
    };
    const QString indexFile = root + "/index.json";
    write(indexFile, entry(QJsonArray{version("0.1.0", zip1, plugins::sha256Of(zip1)),
                                       version("9.0.0", zip2, plugins::sha256Of(zip2), "9.9")}));
    QStringList problems;
    QFile f(indexFile);
    f.open(QIODevice::ReadOnly);
    const QList<pluginindex::Entry> parsed = pluginindex::parse(f.readAll(), "test", &problems);
    QStringList bad;
    pluginindex::parse(R"({"index": 1, "plugins": [{"id": "x", "name": "X"}, {"id": "a.b", "name": "B", "source": "https://e",
        "versions": [{"version": "1.0.0", "api": "0.2", "url": "ftp://e/x.zip", "sha256": "00", "size": 1}]}]})", "bad", &bad);
    check(parsed.size() == 1 && parsed.first().versions.size() == 2 && parsed.first().best() &&
              parsed.first().best()->version == "0.1.0" && bad.size() == 2 &&
              !pluginindex::allowedUrl("http://example.com/x") && pluginindex::allowedUrl("http://127.0.0.1:8/x") &&
              !pluginindex::allowedUrl("https://user@evil.com/x"),
          "an index is read: its newest version this app can use; malformed entries and addresses left out, said so");
    {
        QFile official(QString::fromLocal8Bit(qgetenv("AI_CONSOLE_PYTHON_DIR")) + "/../index/plugins.json");
        official.open(QIODevice::ReadOnly);
        QStringList p;
        const QList<pluginindex::Entry> listed = pluginindex::parse(official.readAll(), "official", &p);
        check(p.isEmpty() && listed.size() == 1 && listed.first().id == "gavcs.reverse-engineering" &&
                  listed.first().best() && listed.first().best()->api == "0.2" &&
                  pluginindex::indexes() == QStringList{pluginindex::officialIndex()},
              "QwO's own index (index/plugins.json) lists the Reverse engineering plugin, and is the default");
    }
    check(pluginindex::setIndexes({QUrl::fromLocalFile(indexFile).toString()}, &why) &&
              !pluginindex::setIndexes({"http://example.com/i.json"}, &why),
          "the indexes can be changed (https, or a file here: nothing else)");

    PluginsPanel panel;
    {
        PluginBrowser browser(&panel);
        check(waitFor([&] { return browser.entries().size() == 1; }, 10000) &&
                  browser.findChild<QListWidget *>("browserList")->item(0)->text() == "Indexed — by tester · not installed",
              "Browse plugins lists what the index has, and that it isn't installed");
        QTimer::singleShot(300, [] {
            if (QWidget *box = QApplication::activeModalWidget())
                for (QPushButton *b : box->findChildren<QPushButton *>())
                    if (b->text() == "Install")
                        b->click();
        });
        browser.install(browser.entries().first());
        plugins::Plugin p;
        check(waitFor([&] { return plugins::find("tester.indexed", &p); }, 10000) && p.m.version == "0.1.0" &&
                  plugins::readRecord()["plugins"].toObject()["tester.indexed"].toObject()["index"] ==
                      QUrl::fromLocalFile(indexFile).toString() &&
                  waitFor([&] { return browser.findChild<QListWidget *>("browserList")->item(0)->text().endsWith("installed 0.1.0"); }, 5000),
              "Install downloads it, checks its SHA-256, shows its install page and installs it, remembering the index");
    }
    // A newer version in the index: it is offered as an update, and said in the Plugins tab.
    write(indexFile, entry(QJsonArray{version("0.2.0", zip2, plugins::sha256Of(zip2)), version("0.1.0", zip1, plugins::sha256Of(zip1))}));
    {
        PluginBrowser browser(&panel);
        waitFor([&] { return browser.entries().size() == 1; }, 10000);
        auto *install = browser.findChild<QPushButton *>("browserInstall");
        check(browser.findChild<QListWidget *>("browserList")->item(0)->text().endsWith("installed 0.1.0 · 0.2.0 is out") &&
                  install->text() == "Update to 0.2.0" && pluginindex::updates(browser.entries()).size() == 1 &&
                  pluginindex::knownUpdates().contains("tester.indexed"),
              "a newer version in the index: Update is offered, and remembered as known");
        panel.refresh();
        auto *list = panel.findChild<QListWidget *>("pluginList");
        bool said = false;
        for (int i = 0; list && i < list->count(); ++i)
            said = said || list->item(i)->text().contains("⬆ 0.2.0 is out");
        check(said, "...and the Plugins tab says it is out");
    }
    // A download whose SHA-256 isn't the index's is refused.
    write(indexFile, entry(QJsonArray{version("0.3.0", zip2, QString(64, 'a'))}));
    {
        PluginBrowser browser(&panel);
        waitFor([&] { return browser.entries().size() == 1; }, 10000);
        browser.install(browser.entries().first());
        auto *state = browser.findChild<QLabel *>("browserState");
        plugins::Plugin p;
        plugins::find("tester.indexed", &p);
        check(waitFor([&] { return state->text().contains("SHA-256 isn't the one the index lists"); }, 10000) &&
                  p.m.version == "0.1.0",
              "a download whose SHA-256 isn't the index's is refused, and nothing is installed");
    }
    // 0.2.1: a development copy no longer blocks the index's version: it is offered as a switch.
    plugins::remove("tester.indexed", false, &why);
    write(indexFile, entry(QJsonArray{version("0.2.0", zip2, plugins::sha256Of(zip2))}));
    {
        const QString devDir = root + "/src-0.1.0/indexed";
        check(plugins::install(plugins::stageFolder(devDir), &why), "a development copy of an indexed plugin installs");
        PluginBrowser browser(&panel);
        waitFor([&] { return browser.entries().size() == 1; }, 10000);
        auto *install = browser.findChild<QPushButton *>("browserInstall");
        check(install->text() == "Switch to 0.2.0" && install->isEnabled() &&
                  browser.findChild<QListWidget *>("browserList")->item(0)->text().contains("development copy (0.1.0)"),
              "Browse plugins offers to switch a development copy to the index's version");
        QTimer::singleShot(300, [] {
            if (QWidget *box = QApplication::activeModalWidget())
                for (QPushButton *b : box->findChildren<QPushButton *>())
                    if (b->text() == "Switch")
                        b->click();
        });
        browser.install(browser.entries().first());
        plugins::Plugin p;
        check(waitFor([&] { return plugins::find("tester.indexed", &p) && p.origin == "installed"; }, 10000) &&
                  p.m.version == "0.2.0" && QFileInfo(devDir + "/plugin.json").isFile(),
              "...and switching installs it, pinned, leaving the development folder where it was");
    }
    plugins::remove("tester.indexed", false, &why);

    if (qEnvironmentVariableIsSet("QWO_NETWORK_TESTS")) {
        // The real thing: QwO's index entry for the Reverse engineering plugin, downloaded from GitHub.
        pluginindex::setIndexes({QUrl::fromLocalFile(QString::fromLocal8Bit(qgetenv("AI_CONSOLE_PYTHON_DIR")) +
                                                     "/../index/plugins.json").toString()}, &why);
        PluginBrowser browser(&panel);
        waitFor([&] { return browser.entries().size() == 1; }, 10000);
        QTimer::singleShot(3000, [] {
            if (QWidget *box = QApplication::activeModalWidget())
                for (QPushButton *b : box->findChildren<QPushButton *>())
                    if (b->text() == "Install")
                        b->click();
        });
        if (!browser.entries().isEmpty())
            browser.install(browser.entries().first());
        plugins::Plugin re;
        check(waitFor([&] { return plugins::find("gavcs.reverse-engineering", &re); }, 60000) && re.origin == "installed" &&
                  re.m.version == "0.2.0" && re.problem.isEmpty() && re.m.contributions.size() == 14,
              "network: the Reverse engineering plugin installs from QwO's index, downloaded from GitHub, pinned");
        if (QFile marker(shots + "/network-install.txt"); !shots.isEmpty() && marker.open(QIODevice::WriteOnly))
            marker.write(QStringLiteral("%1 %2 %3 %4\n").arg(re.m.id, re.m.version, re.origin, re.sha256).toUtf8());
        plugins::remove("gavcs.reverse-engineering", false, &why);
    }
    QFile::remove(plugins::recordPath());
    QDir(root).removeRecursively();
}

static void checkCodeRunner() {
    fprintf(stderr, "code runner\n");
    {
        LaunchPage page;
        page.show();
        auto *box = page.findChild<QCheckBox *>("runCode");
        box->setChecked(true);
        check(page.config().runCode && page.config().summary().contains("runs code"),
              "the start page's Run code box turns the code runner on for the chat");
        byText<QRadioButton>(&page, "Python script")->click();
        check(!box->isVisibleTo(&page) && !page.config().runCode, "...and is not offered for a script run");
        byText<QRadioButton>(&page, "Chat")->click();
        box->setChecked(false);
    }
    const QString dir = QDir::tempPath() + "/ai-console-test-coderunner";
    QDir(dir).removeRecursively();
    QDir().mkpath(dir);
    const QString messages = dir + "/messages.json";
    LaunchConfig c;
    c.provider = "local";
    c.model = "test-model";
    c.runCode = true;
    QJsonArray servers = readJson(commands::writeSessionConfig(c, messages))["mcp_servers"].toArray();
    QJsonObject runner;
    for (const QJsonValue &s : servers)
        if (s["name"] == "sandbox")
            runner = s.toObject();
    const commands::CodeRunnerPaths p = commands::codeRunnerPaths(messages);
    check(runner["args"].toArray().contains(p.workspace) && runner["args"].toArray().contains(p.approvals) &&
              runner["tool_timeout"].toInt() >= 900 && runner["args"][0].toString().endsWith("mcp_sandbox.py"),
          "a chat with Run code gets the code runner, with its workspace and approvals in the chat's folder");
    {
        const QJsonArray a = runner["args"].toArray();
        const QStringList args = QVariant(a.toVariantList()).toStringList();
        check(args.contains("--sandbox") && args.value(args.indexOf("--sandbox") + 1) == "auto",
              "...and the sandbox chosen in Settings (Automatic at first)");
        check(args.contains("--extras") && args.value(args.indexOf("--extras") + 1).isEmpty(),
              "...and no emulation until it is turned on in Settings");
        const AppSettings before = settings::current();
        settings::current().sandboxExtras = QStringList{"intel", "cpus"};
        const QStringList on = QVariant(commands::codeRunnerServer(messages)["args"].toArray().toVariantList()).toStringList();
        settings::current() = before;
        check(on.value(on.indexOf("--extras") + 1) == "intel,cpus", "...and then the emulation turned on");
    }
    c.runCode = false;
    servers = readJson(commands::writeSessionConfig(c, messages))["mcp_servers"].toArray();
    check(std::none_of(servers.begin(), servers.end(), [](const QJsonValue &s) { return s["name"] == "sandbox"; }),
          "...and one without it doesn't");
    c.runCode = true;
    check(history::configFromJson(history::configToJson(c), true).runCode &&
              !history::configFromJson(history::configToJson(c), false).runCode,
          "the choice is saved with the chat");

    ChatPage chat;
    chat.resize(1200, 760);
    chat.show();
    const QString go = dir + "/go";
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert("GO_FILE", go);
    const QString agentLog = dir + "/agent_stdin.jsonl";
    env.insert("RUN_AGENT_LOG", agentLog);
    chat.begin(c, Command{"python3", {"-c", kRunAgent}, {}, {}}, env, messages);
    auto *box = chat.findChild<QCheckBox *>("chatRunCode");
    check(box && box->isChecked() && QFileInfo(p.approvals).isDir(), "the Chat tab shows Run code ticked");
    {
        auto *line = chat.findChild<QLabel *>("sandboxLine");
        auto *start = chat.findChild<QPushButton *>("startDocker");
        check(waitFor([&] { return line->text().contains("Docker is installed but not running"); }, 5000) &&
                  !start->isHidden() && line->text().contains("macOS Seatbelt"),
              "with Docker installed but not running, runs use Seatbelt, and Start Docker is offered");
        const QString saved = settings::current().sandbox;
        settings::current().sandbox = "seatbelt";
        check(waitFor([&] { return line->text().contains("chosen in Settings"); }, 3000) && start->isHidden(),
              "with Seatbelt chosen in Settings, it says so, and offers no Docker");
        settings::current().sandbox = "docker";
        check(waitFor([&] { return line->text().contains("Docker only") && line->text().contains("refused"); }, 3000) &&
                  !start->isHidden(),
              "with Docker only and Docker not running, it says runs are refused");
        settings::current().sandbox = saved;

        // Apple containers (a stand-in helper): Set up downloads their kernel, and then runs use them.
        const bool canVm = QOperatingSystemVersion::current() >= QOperatingSystemVersion(QOperatingSystemVersion::MacOS, 26) &&
                           QSysInfo::currentCpuArchitecture() == QLatin1String("arm64");
        if (!canVm) {
            fprintf(stderr, "  (Apple containers: not checked, this Mac can't run them)\n");
        } else {
            QFile::remove(commands::vmDir() + '/' + commands::vmKernel()["file"].toString());
            auto *setUp = chat.findChild<QPushButton *>("setUpVm");
            auto *note = chat.findChild<QLabel *>("subtle");
            Q_UNUSED(note);
            check(waitFor([&] { return !setUp->isHidden(); }, 3000) && setUp->text().contains("29 MB, once"),
                  "where this Mac can run Apple containers, Set up is offered, with its size");
            qputenv("FAKE_VM_404", "1");
            setUp->click();
            auto *kata = chat.findChild<QPushButton *>("vmFromKata");
            check(waitFor([&] { return !kata->isHidden(); }, 5000) && kata->text().contains("645 MB download"),
                  "if the release has no kernel, it offers Kata's archive instead, saying how big it is");
            qunsetenv("FAKE_VM_404");
            setUp->click();
            check(waitFor([&] { return line->text().contains("Apple container"); }, 5000) &&
                      QFileInfo(commands::vmDir() + '/' + commands::vmKernel()["file"].toString()).isFile(),
                  "Set up downloads the kernel; then runs use Apple containers, and it says so");
            shot(chat, "coderunner-apple");
            QJsonArray a = readJson(commands::writeSessionConfig(c, messages))["mcp_servers"].toArray();
            QStringList args;
            for (const QJsonValue &s : a)
                if (s["name"] == "sandbox")
                    args = QVariant(s["args"].toArray().toVariantList()).toStringList();
            check(args.value(args.indexOf("--vm-helper") + 1) == commands::vmHelper() &&
                      args.value(args.indexOf("--vm-dir") + 1) == commands::vmDir() &&
                      args.value(args.indexOf("--owner-pid") + 1) == QString::number(QCoreApplication::applicationPid()),
                  "the code runner is told where the helper and its kernel are, and that its jobs end with QwO");
            QFile::remove(commands::vmDir() + '/' + commands::vmKernel()["file"].toString());
        }
    }
    {
        // Beside a program's screen the chat narrows: a long header must not stop it.
        QWidget *side = chat.findChild<QWidget *>("sidePanel");
        const bool shown = side && !side->isHidden();
        if (side)
            side->hide();
        waitFor([] { return false; }, 150);   // (sizes are worked out again once its events have run)
        const int narrow = chat.minimumSizeHint().width();
        if (side && shown)
            side->show();
        fprintf(stderr, "chat minimum width without its panel: %d\n", narrow);
        QByteArray said = "the chat can narrow to 640 px or less (without its panel), long header or not: " +
                          QByteArray::number(narrow);
        if (narrow > 640)                      // what holds it wide
            for (QWidget *w : chat.findChildren<QWidget *>(QString(), Qt::FindChildrenRecursively))
                if (const int m = w->minimumWidth() > 0 ? w->minimumWidth() : w->minimumSizeHint().width();
                    w->isVisibleTo(&chat) && m > 120 && !inside(w, "sidePanel") && !inside(w, "transcriptScroll"))
                    said += " | " + QByteArray(w->metaObject()->className()) + " " + w->objectName().toUtf8() + " " +
                            QByteArray::number(m) + (w->parentWidget() ? " in " + w->parentWidget()->objectName().toUtf8() : QByteArray());
        check(narrow > 0 && narrow <= 640, said.constData());
    }
    auto *log = chat.findChild<QPlainTextEdit *>("log");
    check(log && inside(log, "sidePanel") && !inside(log, "transcriptColumn"),
          "the agent's log is on the panel's Log tab, not under the chat");

    // The model's own run: a card on the Runs tab from its tool call; the request finds it.
    check(type(&chat, "run something"), "a message sent");
    QFrame *run = nullptr;
    waitFor([&] { run = chat.findChild<QFrame *>("runCard"); return run != nullptr; }, 5000);
    check(run && inside(run, "sidePanel") && byText<QLabel>(run, "say hi"),
          "the run gets a card on the Runs tab as soon as the model asks for it");
    writeRequest(p.approvals, "r1", {});
    check(waitFor([&] { return card(&chat, "r1") == run; }, 5000) && tabShown(&chat) == "Runs" &&
              chat.findChild<QPushButton *>("approvalChip") &&
              inside(chat.findChild<QPushButton *>("approvalChip"), "transcriptColumn"),
          "its approval request lands on that card, the panel opens on Runs, the chat says a run waits");
    bool shows = false;
    for (QTextBrowser *b : run->findChildren<QTextBrowser *>())
        shows |= b->toPlainText().contains("print('hi')");
    check(shows && run->findChild<QPushButton *>("approveAlways") && run->findChild<QPushButton *>("approveAll") &&
              run->findChild<QLabel *>("runStatus")->text() == "Waiting for you",
          "it shows the code, and Allow once / Always for this chat / Allow all / Deny");
    QFrame *inChat = chat.findChild<QFrame *>("approvalInChat");
    check(inChat && inside(inChat, "transcriptColumn") && inChat->findChild<QPushButton *>("approveOnceInChat") &&
              inChat->findChild<QPushButton *>("approveAlwaysInChat") && inChat->findChild<QPushButton *>("approveDenyInChat") &&
              inChat->findChild<QLabel *>("approvalInChatCode") &&
              inChat->findChild<QLabel *>("approvalInChatCode")->text().contains("print('hi')"),
          "the chat shows the run too, with its code, and Allow once / Always for this chat / Deny there");
    shot(chat, "coderunner-card");
    run->findChild<QPushButton *>("approveOnce")->click();
    const QJsonObject a1 = readJson(p.approvals + "/r1.answer.json");
    check(a1["decision"] == "allow" && !a1["always"].toBool() && !QFile::exists(p.allowFile) &&
              !run->findChild<QWidget *>("approvalButtons")->isVisibleTo(run) &&
              run->findChild<QLabel *>("approvalState")->text().contains("Allowed once") &&
              (!chat.findChild<QPushButton *>("approvalChip") || chat.findChild<QPushButton *>("approvalChip")->isHidden()),
          "Allow once answers the request; the card says so; the chat's line goes");
    QFile::remove(p.approvals + "/r1.json");
    QFile::remove(p.approvals + "/r1.answer.json");
    // Answered in the chat: the same answer, and the card says so.
    writeRequest(p.approvals, "r1b", {});
    QPushButton *denyInChat = nullptr;
    waitFor([&] {
        denyInChat = nullptr;
        for (QFrame *box : chat.findChildren<QFrame *>("approvalInChat"))
            if (!box->isHidden())
                denyInChat = box->findChild<QPushButton *>("approveDenyInChat");
        return denyInChat && card(&chat, "r1b");
    }, 5000);
    if (denyInChat)
        denyInChat->click();
    QFrame *r1b = card(&chat, "r1b");
    check(denyInChat && readJson(p.approvals + "/r1b.answer.json")["decision"] == "deny" && r1b &&
              r1b->findChild<QLabel *>("approvalState") &&
              r1b->findChild<QLabel *>("approvalState")->text().contains("denied"),
          "a run answered in the chat is answered (Deny here), and its card on the Runs tab says so");
    QFile::remove(p.approvals + "/r1b.json");
    QFile::remove(p.approvals + "/r1b.answer.json");
    // danger mode :P, from the chat: one question, then nothing asks; the header says so; clicking it ends it.
    writeRequest(p.approvals, "r1c", QJsonObject{{"folder", "/tmp"}, {"can_always", false}});
    QPushButton *dangerInChat = nullptr;
    waitFor([&] {
        dangerInChat = nullptr;
        for (QFrame *box : chat.findChildren<QFrame *>("approvalInChat"))
            if (!box->isHidden())
                dangerInChat = box->findChild<QPushButton *>("approveDangerInChat");
        return dangerInChat && card(&chat, "r1c");
    }, 5000);
    QTimer::singleShot(200, [] {
        if (auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget()))
            for (QAbstractButton *b : box->buttons())
                if (b->text() == "Turn it on")
                    b->click();
    });
    if (dangerInChat)
        dangerInChat->click();
    auto *badge = chat.findChild<QPushButton *>("dangerBadge");
    check(dangerInChat && readJson(p.approvals + "/r1c.answer.json")["decision"] == "allow" &&
              readJson(p.allowFile)["mode"] == "danger" && badge && !badge->isHidden() &&
              chat.findChild<QPushButton *>("dangerMode") && chat.findChild<QPushButton *>("dangerMode")->isHidden(),
          "danger mode :P, from a run in the chat (one that wants a folder): it goes ahead, and the header says it's on");
    badge->click();
    check(!QFile::exists(p.allowFile) && badge->isHidden(), "...and clicking the header's badge turns it off");
    QFile::remove(p.approvals + "/r1c.json");
    QFile::remove(p.approvals + "/r1c.answer.json");
    // A screenshot the model took of a GUI program's screen shows in the chat.
    {
        QDir().mkpath(p.jobs + "/shots");
        QImage pic(320, 200, QImage::Format_RGB32);
        pic.fill(QColor(40, 90, 200));
        pic.save(p.jobs + "/shots/20261224-120000-ab12-job-abc123.png");
        QWidget *shotBox = nullptr;
        waitFor([&] { shotBox = chat.findChild<QWidget *>("screenshotInChat"); return shotBox != nullptr; }, 5000);
        check(shotBox && inside(shotBox, "transcriptColumn") && byText<QLabel>(shotBox, "📷  A screenshot of job-abc123") &&
                  shotBox->findChild<QPushButton *>("screenshotPicture"),
              "a screenshot the model takes of a program's screen shows in the chat");
        QFile::remove(p.jobs + "/shots/20261224-120000-ab12-job-abc123.png");
    }
    QFile(go).open(QIODevice::WriteOnly);
    check(waitFor([&] { return !chat.isBusy(); }, 8000), "the reply finishes");
    bool output = false;
    for (QTextBrowser *b : run->findChildren<QTextBrowser *>("runOutput"))
        output |= b->toPlainText().contains("hi");
    check(output && run->findChild<QLabel *>("runStatus")->text().startsWith("Exit code 0") &&
              notes(&chat, "↳ Exit code 0 · 0.11 s (output on the Runs tab)") == 1,
          "its output is on the card; the chat's work shows one line for it");
    shot(chat, "coderunner-done");

    // Runs asked for by workers: a card each, from the request alone.
    writeRequest(p.approvals, "r2", {});
    waitFor([&] { return card(&chat, "r2") != nullptr; }, 5000);
    card(&chat, "r2")->findChild<QPushButton *>("approveAlways")->click();
    auto *askAgain = chat.findChild<QPushButton *>("askAgain");
    auto *allowAll = chat.findChild<QPushButton *>("allowAll");
    {
        const QJsonObject m = readJson(p.allowFile), g = m["granted"].toObject();
        check(m["mode"] == "like" && !g["network"].toBool() && !g["root"].toBool() && g["powers"].toArray().isEmpty() &&
                  readJson(p.approvals + "/r2.answer.json")["always"].toBool() && !askAgain->isHidden() &&
                  !allowAll->isHidden(),
              "Always for this chat remembers what that run asked for (nothing more); Ask again is offered");
    }
    // Always on a run that wants root and a power adds those to what is granted.
    writeRequest(p.approvals, "r2b", {{"root", false}, {"powers", QJsonArray{"net_raw"}}, {"network", true}});
    waitFor([&] { return card(&chat, "r2b") != nullptr; }, 5000);
    card(&chat, "r2b")->findChild<QPushButton *>("approveAlways")->click();
    {
        const QJsonObject g = readJson(p.allowFile)["granted"].toObject();
        check(g["network"].toBool() && !g["root"].toBool() && g["powers"].toArray() == QJsonArray{"net_raw"},
              "...and Always on a run with the network and net_raw grants those too");
    }
    askAgain->click();
    check(!QFile::exists(p.allowFile) && askAgain->isHidden(), "Ask again forgets it");
    QFile::remove(p.approvals + "/r2.json");
    QFile::remove(p.approvals + "/r2b.json");
    // Allow all, from a card: the chat's mode, its answer, and the Chat tab offers Ask again only.
    writeRequest(p.approvals, "r2c", {});
    waitFor([&] { return card(&chat, "r2c") != nullptr; }, 5000);
    card(&chat, "r2c")->findChild<QPushButton *>("approveAll")->click();
    check(readJson(p.allowFile)["mode"] == "all" && readJson(p.approvals + "/r2c.answer.json")["always"] == "all" &&
              allowAll->isHidden() && !askAgain->isHidden() &&
              card(&chat, "r2c")->findChild<QLabel *>("approvalState")->text().contains("Allow all is on"),
          "Allow all on a card turns it on for the chat; the card and the Chat tab say so");
    askAgain->click();
    QFile::remove(p.approvals + "/r2c.json");
    check(!QFile::exists(p.allowFile) && !allowAll->isHidden(), "Ask again turns Allow all off");

    // The server's list of what a run asks for: every line on the card, the risky ones marked.
    writeRequest(p.approvals, "r8", {{"root", true}, {"use", "docker"}, {"can_always", false},
                                     {"always_asks", "it wants root in Docker"},
                                     {"permissions", QJsonArray{
                                         QJsonObject{{"label", "Sandbox"}, {"value", "Docker · python:3.13-slim"}, {"warn", false}},
                                         QJsonObject{{"label", "Network"}, {"value", "none"}, {"warn", false}},
                                         QJsonObject{{"label", "Runs as"}, {"value", "root"}, {"warn", true}},
                                         QJsonObject{{"label", "Powers"}, {"value", "root's usual powers in a container"}, {"warn", false}},
                                         QJsonObject{{"label", "Powers"}, {"value", "trace and debug other programs"}, {"warn", true}},
                                         QJsonObject{{"label", "Note"}, {"value", "root in Docker is a weaker wall"}, {"warn", true}},
                                         QJsonObject{{"label", "Your files"}, {"value", "none: only this chat's workspace"}, {"warn", false}},
                                         QJsonObject{{"label", "Limits"}, {"value", "stops after 60 s, 2048 MB of memory"}, {"warn", false}}}}});
    waitFor([&] { return card(&chat, "r8") != nullptr; }, 5000);
    {
        QFrame *c8 = card(&chat, "r8");
        auto value = [c8](const QString &label) -> QLabel * {
            for (QLabel *l : c8->findChildren<QLabel *>())
                if (l->property("permission").toString() == label)
                    return l;
            return nullptr;
        };
        check(value("Sandbox") && value("Network") && value("Runs as") && value("Your files") && value("Limits") &&
                  value("Runs as")->text().startsWith("⚠ root") && value("Runs as")->objectName() == "approvalWarning" &&
                  value("Network")->text() == "none" && value("Network")->objectName() == "permissionValue" &&
                  value("Note")->objectName() == "approvalWarning",
              "the card lists every permission the run asks for, the risky ones marked");
        {
            QStringList headings, marked;
            for (QLabel *l : c8->findChildren<QLabel *>())
                if (l->property("permission").toString() == "Powers")
                    marked << (l->text().startsWith("⚠ ") ? "⚠" : "-");
            for (QLabel *l : c8->findChild<QWidget *>("runPermissions")->findChildren<QLabel *>())
                if (l->text() == "Powers")
                    headings << l->text();
            check(marked == QStringList({"-", "⚠"}) && headings.size() == 1,
                  "each power is a line of its own, only the risky one marked, under one Powers heading");
        }
        check(!c8->findChild<QPushButton *>("approveAlways") && !c8->findChild<QPushButton *>("approveAll") &&
                  byText<QLabel>(c8, "Runs like this one always ask: it wants root in Docker"),
              "root in Docker has no Always or Allow all, and the card says it always asks");
        shot(chat, "coderunner-permissions");
        c8->findChild<QPushButton *>("approveDeny")->click();
        QFile::remove(p.approvals + "/r8.json");
    }

    writeRequest(p.approvals, "r3", {{"network", true}, {"can_always", false}, {"who", "Claude Code · Haiku 5.5"}});
    waitFor([&] { return card(&chat, "r3") != nullptr; }, 5000);
    QFrame *c3 = card(&chat, "r3");
    check(c3 && !c3->findChild<QPushButton *>("approveAlways") && byText<QLabel>(c3, "⚠ It wants the network") &&
              c3->findChild<QLabel *>("runTitle")->text().contains("Claude Code · Haiku 5.5"),
          "a worker's run that wants the network warns, says which worker asks, and has no Always");
    shot(chat, "coderunner-network");
    c3->findChild<QPushButton *>("approveDeny")->click();
    check(readJson(p.approvals + "/r3.answer.json")["decision"] == "deny", "Deny answers no");

    writeRequest(p.approvals, "r4", {});
    waitFor([&] { return card(&chat, "r4") != nullptr; }, 5000);
    QFile::remove(p.approvals + "/r4.json");
    check(waitFor([&] { return card(&chat, "r4")->findChild<QLabel *>("approvalState")->text().contains("No longer waiting"); }, 5000),
          "a request taken back (timed out) says it is no longer waiting");

    writeRequest(p.approvals, "r5", {{"pid", 999999}});
    waitFor([] { return false; }, 1500);
    check(!card(&chat, "r5") && !QFile::exists(p.approvals + "/r5.json"),
          "a request whose server is gone is cleared, not shown");

    // A run allowed after nobody waits for it any more: its report comes in a file, onto its card.
    writeRequest(p.approvals, "r6", {});
    waitFor([&] { return card(&chat, "r6") != nullptr; }, 5000);
    card(&chat, "r6")->findChild<QPushButton *>("approveOnce")->click();
    QFile::remove(p.approvals + "/r6.json");
    QFile::remove(p.approvals + "/r6.answer.json");
    {
        QFile f(p.approvals + "/r6.result.json");
        f.open(QIODevice::WriteOnly);
        f.write(QJsonDocument(QJsonObject{{"report", "sandbox: macOS Seatbelt (no network, writes only to its "
                                                     "workspace) · allowed once\nexit code 0 · 0.05 s\n--- stdout ---\nlate hi"}}).toJson());
    }
    bool late = waitFor([&] {
        for (QTextBrowser *b : card(&chat, "r6")->findChildren<QTextBrowser *>("runOutput"))
            if (b->toPlainText().contains("late hi"))
                return true;
        return false;
    }, 5000);
    check(late && card(&chat, "r6")->findChild<QLabel *>("runStatus")->text().startsWith("Exit code 0") &&
              !QFile::exists(p.approvals + "/r6.result.json"),
          "a run's report left in a file reaches its card, even when the model did not wait for it");

    // The server that asked goes away while its card waits (a worker stopped, a reply that ended).
    QProcess asker;
    asker.start("/bin/sleep", {"30"});
    asker.waitForStarted();
    writeRequest(p.approvals, "r7", {{"pid", qint64(asker.processId())}, {"who", "Claude Code · Sonnet 5.5"}});
    waitFor([&] { return card(&chat, "r7") != nullptr; }, 5000);
    asker.kill();
    asker.waitForFinished();
    check(waitFor([&] {
              return card(&chat, "r7") &&
                     card(&chat, "r7")->findChild<QLabel *>("approvalState")->text().contains("the worker that asked has stopped");
          }, 5000) && !QFile::exists(p.approvals + "/r7.json"),
          "when the server that asked is gone, its card stops waiting and says why");

    // A shell command: a card titled Shell, showing the command and where the shell starts.
    writeRequest(p.approvals, "r12", {{"kind", "shell"}, {"language", "bash"}, {"code", "cd proj && make"},
                                      {"cwd", "~/src"},
                                      {"permissions", QJsonArray{
                                          QJsonObject{{"label", "Sandbox"}, {"value", "Apple container · python:3.13-slim"}, {"warn", false}},
                                          QJsonObject{{"label", "Starts in"}, {"value", "~/src (the shell's folder: where the last command ended)"}, {"warn", false}}}}});
    waitFor([&] { return card(&chat, "r12") != nullptr; }, 5000);
    {
        QFrame *c12 = card(&chat, "r12");
        bool shown = false, starts = false;
        for (QTextBrowser *b : c12->findChildren<QTextBrowser *>())
            shown |= b->toPlainText().contains("cd proj && make");
        for (QLabel *l : c12->findChildren<QLabel *>())
            starts |= l->property("permission").toString() == "Starts in" && l->text().startsWith("~/src");
        check(c12->findChild<QLabel *>("runTitle")->text().contains("Shell") && shown && starts,
              "a shell command gets a Shell card with the command and where the shell starts");
        c12->findChild<QPushButton *>("approveDeny")->click();
        QFile::remove(p.approvals + "/r12.json");
        QFile::remove(p.approvals + "/r12.answer.json");
    }

    // A background job: once started, its card follows it (output, Stop) until it ends.
    writeRequest(p.approvals, "r13", {{"kind", "job"}, {"language", "bash"}, {"code", "nc -l 4444"},
                                      {"purpose", "listen for the callback"}});
    waitFor([&] { return card(&chat, "r13") != nullptr; }, 5000);
    {
        QFrame *c13 = card(&chat, "r13");
        check(c13->findChild<QLabel *>("runTitle")->text().contains("Background job"),
              "a job asks on a card titled Background job");
        c13->findChild<QPushButton *>("approveOnce")->click();
        QFile::remove(p.approvals + "/r13.json");
        QFile::remove(p.approvals + "/r13.answer.json");
        QDir().mkpath(p.jobs);
        auto put = [](const QString &file, const QByteArray &data) {
            QFile f(file);
            f.open(QIODevice::WriteOnly);
            f.write(data);
        };
        put(p.jobs + "/job-abc123.json", QJsonDocument(QJsonObject{{"id", "job-abc123"}, {"state", "running"},
            {"started", double(QDateTime::currentSecsSinceEpoch() - 3)}}).toJson());
        put(p.jobs + "/job-abc123.out", "aiconsole-vm: starting\nlistening on 4444\n");
        put(p.approvals + "/r13.result.json", QJsonDocument(QJsonObject{{"report",
            "sandbox: Apple container · python:3.13-slim (no network, writes only to its workspace) · allowed once\n"
            "JOB STARTED: job-abc123, running in the background for up to 30 min."}}).toJson());
        auto shows = [c13](const QString &text) {
            for (QTextBrowser *b : c13->findChildren<QTextBrowser *>("jobOutput"))
                if (b->toPlainText().contains(text))
                    return true;
            return false;
        };
        QPushButton *stop = nullptr;
        check(waitFor([&] {
                  stop = c13->findChild<QPushButton *>("stopSandboxJob");
                  return stop && shows("listening on 4444") &&
                         c13->findChild<QLabel *>("runStatus")->text().startsWith("Running in the background");
              }, 5000) && !shows("aiconsole-vm"),
              "a started job's card shows it running, its output as it comes, and a Stop button");
        const int stops = c13->findChildren<QPushButton *>("stopSandboxJob").size();
        shot(chat, "coderunner-job");
        stop->click();
        check(QFileInfo::exists(p.jobs + "/job-abc123.stop") && stops == 1, "Stop asks the code runner to end it");
        put(p.jobs + "/job-abc123.json", QJsonDocument(QJsonObject{{"id", "job-abc123"}, {"state", "stopped"},
            {"why", "stopped by the user"}, {"exit_code", -15}, {"seconds", 7.0}}).toJson());
        check(waitFor([&] {
                  return c13->findChild<QLabel *>("runStatus")->text() == "Stopped: stopped by the user · 7 s" &&
                         stop->isHidden();
              }, 5000),
              "once it has ended, the card says how, and Stop goes");
    }

    // An install request: its own card, every line of what it asks for, the exact command, no Always.
    writeRequest(p.approvals, "r10", {{"kind", "install"}, {"manager", "apt"}, {"packages", QJsonArray{"nmap", "binwalk"}},
                                      {"code", "apt-get update -qq && apt-get install -y nmap binwalk"},
                                      {"root", true}, {"network", true}, {"can_always", false}, {"use", "apple"},
                                      {"purpose", "scan the test network"},
                                      {"permissions", QJsonArray{
                                          QJsonObject{{"label", "Sandbox"}, {"value", "Apple container · python:3.13-slim"}, {"warn", false}},
                                          QJsonObject{{"label", "Installs"}, {"value", "nmap (apt)"}, {"warn", false}},
                                          QJsonObject{{"label", "Installs"}, {"value", "binwalk (apt)"}, {"warn", false}},
                                          QJsonObject{{"label", "From"}, {"value", "Debian's package servers (deb.debian.org)"}, {"warn", false}},
                                          QJsonObject{{"label", "Network"}, {"value", "the internet and your local network, for the install only"}, {"warn", true}},
                                          QJsonObject{{"label", "Runs as"}, {"value", "root, for the install only"}, {"warn", true}}}}});
    waitFor([&] { return card(&chat, "r10") != nullptr; }, 5000);
    {
        QFrame *c10 = card(&chat, "r10");
        int installs = 0;
        for (QLabel *l : c10->findChildren<QLabel *>())
            installs += l->property("permission").toString() == "Installs";
        check(c10 && c10->findChild<QLabel *>("runTitle")->text().contains("Install tools") && installs == 2 &&
                  c10->findChild<QLabel *>("installCommand") &&
                  c10->findChild<QLabel *>("installCommand")->text().contains("apt-get install -y nmap binwalk") &&
                  !c10->findChild<QPushButton *>("approveAlways") && !c10->findChild<QPushButton *>("approveAll"),
              "an install asks on a card of its own: each package, where from, root and the network, the exact "
              "command; Allow once or Deny only");
        shot(chat, "coderunner-install");
        c10->findChild<QPushButton *>("approveDeny")->click();
        QFile::remove(p.approvals + "/r10.json");
        QFile::remove(p.approvals + "/r10.answer.json");
    }
    // The chat's box on the Chat tab: what it has and its size; Reset box empties it.
    {
        QDir().mkpath(p.box);
        QFile f(p.box + "/installed.json");
        f.open(QIODevice::WriteOnly);
        f.write(R"([{"manager": "apt", "packages": ["nmap", "binwalk"], "when": "2026-12-22 11:40"},
                    {"manager": "apk", "packages": ["nmap"], "system": "alpine", "when": "2026-12-22 11:50"}])");
        f.close();
        QFile layer(p.box + "/python-3.13-slim.ext4");
        layer.open(QIODevice::WriteOnly);
        layer.write(QByteArray(3 * 1000 * 1000, 'x'));
        layer.close();
        writeRequest(p.approvals, "r11", {});       // (the Chat tab is drawn again when a request comes)
        waitFor([&] { return card(&chat, "r11") != nullptr; }, 5000);
        auto *boxLine = chat.findChild<QLabel *>("boxLine");
        auto *reset = chat.findChild<QPushButton *>("resetBox");
        check(boxLine && !boxLine->isHidden() && boxLine->text().contains("nmap, binwalk, nmap (Alpine Linux)") &&
                  boxLine->text().contains("3 MB") && !reset->isHidden(),
              "the Chat tab shows what the chat's box has (by system) and what it takes on disk");
        QTimer::singleShot(300, [] {
            if (auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget()))
                box->button(QMessageBox::Yes)->click();
        });
        reset->click();
        check(!QFileInfo::exists(p.box) && boxLine->isHidden() && reset->isHidden() &&
                  readJson(QFileInfo(p.box).absolutePath() + "/box_reset.json")["had"].toArray() ==
                      QJsonArray({"nmap", "binwalk"}),
              "Reset box (once you say yes) deletes it, and leaves word of it for the code runner");
        // The chat's system: the model chooses, or one you set (its runs then all use it).
        auto *system = chat.findChild<QComboBox *>("chatSystem");
        const auto pick = [system](const QString &id) {
            const int i = system->findData(id);
            system->setCurrentIndex(i);
            emit system->activated(i);
        };
        check(system && !system->isHidden() && system->currentData().toString().isEmpty() &&
                  system->findData("kali") >= 0 && system->findData("standard") == 1 &&
                  system->itemText(system->findData("alpine")) == "Alpine Linux",
              "the Chat tab offers the systems; by default the model chooses");
        {
            auto *items = qobject_cast<QStandardItemModel *>(system->model());
            const auto item = [&](const char *id) { return items->item(system->findData(QString::fromLatin1(id))); };
            check(items && !item("windows")->isEnabled() && !item("arch")->isEnabled() && item("kali")->isEnabled() &&
                      item("windows")->text() == "Windows programs (Wine) (off in Settings → Sandbox)",
                  "a system whose emulation is off is listed greyed, saying where to turn it on");
            const AppSettings before = settings::current();
            settings::current().sandboxExtras = QStringList{"intel"};
            pick("ubuntu");
            check(item("arch")->isEnabled() && item("arch")->text() == "Arch Linux (Intel)" &&
                      !item("windows")->isEnabled(),
                  "...and offered once it is on (Windows needs its own switch)");
            settings::current() = before;
        }
        pick("ubuntu");
        pick("kali");
        check(readJson(p.systemFile)["system"] == "kali", "a system you pick is kept for the chat");
        pick("");
        check(!QFileInfo::exists(p.systemFile), "\"The model chooses\" lets it choose again");
        pick("kali");
        card(&chat, "r11")->findChild<QPushButton *>("approveDeny")->click();
        QFile::remove(p.approvals + "/r11.json");
        QFile::remove(p.approvals + "/r11.answer.json");
    }

    // Folding: each run folds under its chevron; a new prompt folds the runs so far,
    // but not one you opened yourself, nor one still waiting for you.
    {
        auto body = [](QFrame *c) { return c->findChild<QWidget *>("runBody"); };
        auto toggle = [](QFrame *c) { return c->findChild<QToolButton *>("runToggle"); };
        check(toggle(run) && !body(run)->isHidden() && byText<QLabel>(run, "say hi"),
              "a run's card starts open, with a fold button");
        toggle(run)->click();
        check(body(run)->isHidden() && toggle(run)->text() == "▸" && byText<QLabel>(run, "say hi")->isVisibleTo(run),
              "folded, only its header shows: what it is, what it is for, how it ended");
        toggle(run)->click();
        check(!body(run)->isHidden(), "...and it opens again");
        QFrame *c6 = card(&chat, "r6");
        check(!body(c6)->isHidden(), "a run you never touched is open too");
        writeRequest(p.approvals, "r9", {});
        waitFor([&] { return card(&chat, "r9") != nullptr; }, 5000);
        const int before = chat.findChildren<QToolButton *>("runToggle").size();
        check(type(&chat, "run something again"), "a second message sent");
        check(body(c6)->isHidden() && !body(run)->isHidden() && !body(card(&chat, "r9"))->isHidden(),
              "a new prompt folds the earlier runs, but not one you opened, nor one waiting for you");
        check(waitFor([&] { return chat.findChildren<QToolButton *>("runToggle").size() == before + 1 && !chat.isBusy(); }, 8000),
              "the new prompt's run gets a card of its own, open");
        {
            QFile f(agentLog);
            f.open(QIODevice::ReadOnly);
            const QList<QByteArray> sent = f.readAll().trimmed().split('\n');
            const QJsonObject last = QJsonDocument::fromJson(sent.last()).object();
            const QJsonObject first = QJsonDocument::fromJson(sent.first()).object();
            check(last["content"] == "run something again" && last["notes"].toArray().size() == 2 &&
                      last["notes"][0].toString().contains("reset this chat's sandbox box") &&
                      last["notes"][0].toString().contains("nmap, binwalk") && !first.contains("notes"),
                  "after a reset, the next message carries a note for the model saying so (once)");
            check(last["notes"][1].toString().contains("sandbox system to Kali Linux (kalilinux/kali-rolling:latest)"),
                  "...and one saying which system you set (only the last of your picks)");
        }
        shot(chat, "coderunner-folded");
        card(&chat, "r9")->findChild<QPushButton *>("approveDeny")->click();
        QFile::remove(p.approvals + "/r9.json");
        QFile::remove(p.approvals + "/r9.answer.json");
    }
    // Markdown while typing a message: lists go on, indent, and end; ⌘B; a pasted list keeps its numbers.
    {
        auto *in = chat.findChild<QPlainTextEdit *>("chatInput");
        const auto press = [in](int key, Qt::KeyboardModifiers mods = Qt::NoModifier, const QString &text = {}) {
            QKeyEvent e(QEvent::KeyPress, key, mods, text);
            QCoreApplication::sendEvent(in, &e);
        };
        const auto typed = [in](const QString &text, int cursorAt = -1) {
            in->setPlainText(text);
            QTextCursor c = in->textCursor();
            c.setPosition(cursorAt < 0 ? int(text.size()) : cursorAt);
            in->setTextCursor(c);
        };
        typed("1. first");
        press(Qt::Key_Return, Qt::ShiftModifier);
        in->insertPlainText("second");
        press(Qt::Key_Return, Qt::ShiftModifier);
        const QString three = in->toPlainText();
        press(Qt::Key_Return, Qt::ShiftModifier);
        check(three == "1. first\n2. second\n3. " && in->toPlainText() == "1. first\n2. second\n",
              "⇧⏎ in a numbered list starts the next number; on an empty item it ends the list");
        typed("- a");
        press(Qt::Key_Return, Qt::ShiftModifier);
        const QString bullet = in->toPlainText();
        typed("- [x] done");
        press(Qt::Key_Return, Qt::ShiftModifier);
        check(bullet == "- a\n- " && in->toPlainText() == "- [x] done\n- [ ] ", "...bullets and checkboxes too");
        typed("1. a\n2. b", 4);
        press(Qt::Key_Return, Qt::ShiftModifier);
        check(in->toPlainText() == "1. a\n2. \n3. b", "an item put in between renumbers the ones after it");
        typed("1. a\n2. b\n3. c", 9);
        press(Qt::Key_Tab);
        const QString in1 = in->toPlainText();
        press(Qt::Key_Backtab, Qt::ShiftModifier);
        check(in1 == "1. a\n   1. b\n2. c" && in->toPlainText() == "1. a\n2. b\n3. c",
              "Tab makes an item a sub-item (numbered anew), ⇧Tab moves it back");
        typed("plain words");
        press(Qt::Key_Tab);
        check(in->toPlainText() == "plain words", "Tab outside a list adds nothing");
        typed("a word here");
        QTextCursor c = in->textCursor();
        c.setPosition(2);
        c.setPosition(6, QTextCursor::KeepAnchor);
        in->setTextCursor(c);
        press(Qt::Key_B, Qt::ControlModifier);
        check(in->toPlainText() == "a **word** here", "⌘B makes the selection bold (Markdown)");
        in->clear();
        QMimeData mime;
        mime.setHtml("<p>Steps:</p><ol><li>one</li><li>two</li></ol>");
        mime.setText("Steps:\none\ntwo");
        const QString md = mdinput::pastedMarkdown(&mime);
        in->insertPlainText(md);
        check(in->toPlainText() == "Steps:\n\n1. one\n2. two",
              "a list pasted from a web page or another app keeps its numbers");
        in->clear();
    }
    chat.stopAgent();
    QDir(dir).removeRecursively();
}

static void checkSettings() {
    fprintf(stderr, "settings\n");
    const AppSettings saved = settings::current();
    const AppSettings d = settings::defaults();
    check(d.providers.size() == 2 && d.providers[0].isClaudeCode() && d.providers[1].id == "local" &&
              d.providers[1].preset == "vllm-mlx" && d.providers[1].baseUrl == "http://127.0.0.1:8000/v1" &&
              d.providers[1].startCommand.startsWith("vllm-mlx serve {model}") &&
              d.providers[1].models == QStringList{"mlx-community/Qwen3.5-9B-MLX-4bit"} && d.python == "python3" &&
              !d.setupDone,
          "with nothing saved: Claude Code and a local server, and the setup window still to come");

    LaunchConfig c;
    c.provider = "local";
    c.model = "org/some model";                  // a space must not split the argument
    localProvider().startCommand = settings::preset("llama.cpp").startCommand;
    const Command llama = commands::serverCommand(c);
    check(llama.program == "llama-server" &&
              llama.args == QStringList({"-hf", "org/some model", "--jinja", "--port",
                                         QString::number(commands::serverPort(localProvider()))}),
          "start command: {model} and {port} filled in, one argument each");
    localProvider().startCommand.clear();
    check(!commands::serverCommand(c).isValid(), "no start command: nothing to start");
    settings::current().python = "/opt/venv/bin/python";
    check(commands::agentChatCommand("x.json").program == "/opt/venv/bin/python" &&
              commands::scriptRunCommand("/tmp/s.py").program == "/opt/venv/bin/python",
          "the chosen Python runs the agent and scripts");
    settings::current() = saved;

    // Install folders are added to the PATH before the system ones, never
    // ahead of a virtual environment (or CI's Python) that is already on it.
    const QStringList finder = commands::withInstallDirs({"/usr/bin", "/bin", "/usr/sbin", "/sbin"}, "/h");
    const QStringList venv = commands::withInstallDirs({"/v/bin", "/opt/homebrew/bin", "/usr/bin", "/bin"}, "/h");
    check(finder == QStringList({"/h/.local/bin", "/usr/local/bin", "/opt/homebrew/bin", "/usr/bin", "/bin", "/usr/sbin", "/sbin"}) &&
              venv == QStringList({"/v/bin", "/opt/homebrew/bin", "/h/.local/bin", "/usr/local/bin", "/usr/bin", "/bin"}) &&
              commands::withInstallDirs({"/v/bin"}, "/h").first() == "/v/bin",
          "PATH: install folders go before the system ones, after a virtual environment");
    check(commands::withInstallDirs({"/v/bin", "/usr/bin"}, "/h", "/App/runtime/bin") ==
              QStringList({"/v/bin", "/App/runtime/bin", "/h/.local/bin", "/usr/local/bin", "/opt/homebrew/bin", "/usr/bin"}),
          "PATH: the packaged app's Python comes before the install folders");
    settings::current().python = "python3";
    const QString bundled = commands::bundledPythonBin();   // set when the driver runs inside a built app
    check(commands::pythonProgram() == (bundled.isEmpty() ? QStringLiteral("python3") : bundled + "/python3"),
          bundled.isEmpty() ? "a development build uses the python3 on the PATH"
                            : "the packaged app uses the Python it carries");
    settings::current() = saved;

    // Sessions saved before there were providers still find theirs.
    LaunchConfig old;
    old.backend = LaunchConfig::Backend::LocalModel;
    check(commands::resolved(old).provider == "local", "an older local-model session uses the first API provider");
    old.backend = LaunchConfig::Backend::ClaudeCode;
    check(commands::resolved(old).provider == "claude-code", "an older Claude Code session uses Claude Code");

    // settings.json from before providers: one model server becomes the "local" provider.
    {
        QFile f(settings::path());
        f.open(QIODevice::WriteOnly | QIODevice::Truncate);
        f.write(R"({"provider": "ollama", "baseUrl": "http://127.0.0.1:11434/v1", "startCommand": "ollama serve",
                    "models": ["qwen3:8b"], "apiKey": "k1", "python": "/x/python", "theme": "rose"})");
        f.close();
        const AppSettings migrated = settings::load();
        QFile::remove(settings::path());
        check(migrated.providers.size() == 2 && migrated.providers[0].isClaudeCode() &&
                  migrated.providers[1].id == "local" && migrated.providers[1].preset == "ollama" &&
                  migrated.providers[1].apiKey == "k1" && migrated.providers[1].models == QStringList{"qwen3:8b"} &&
                  migrated.python == "/x/python" && migrated.theme == "rose" && migrated.setupDone,
              "settings from an earlier version: its server becomes a provider, nothing is asked again");
    }
    {
        QFile f(settings::path());
        f.open(QIODevice::WriteOnly | QIODevice::Truncate);
        f.write(R"({"sandboxExtras": ["windows", "cpus", "beos", "cpus"]})");
        f.close();
        const AppSettings noIntel = settings::load();
        f.open(QIODevice::WriteOnly | QIODevice::Truncate);
        f.write(R"({"sandboxExtras": ["intel", "windows"]})");
        f.close();
        const AppSettings both = settings::load();
        QFile::remove(settings::path());
        check(settings::defaults().sandboxExtras.isEmpty() &&
                  contrib::switchesOn(noIntel.sandboxExtras) == QStringList{"cpus"} &&
                  contrib::switchesOn(both.sandboxExtras) == (QStringList{"intel", "windows"}),
              "settings: emulation is off by default; Windows is on only with Intel; unknown switches are ignored");
        QStringList ids;
        for (const QJsonValue &v : contrib::switches())
            ids << v["id"].toString();
        const QJsonObject win{{"arch", "x86_64"}, {"needs", QJsonArray{"wine"}}};
        const QJsonObject tools{{"needs", QJsonArray{"winexe", "qemu-utils"}}};
        check(ids == (QStringList{"intel", "cpus", "windows"}) &&
                  contrib::systemSwitches(win) == (QStringList{"intel", "windows"}) &&
                  contrib::systemSwitches(tools).isEmpty() &&
                  contrib::systemFiles().last() == contrib::userSystemsFile() && !contrib::presetDirs().isEmpty(),
              "contributions: the switches come from sandbox_switches.json, and what a system needs from them");
    }

    // Workers: the session gets the delegate MCP server, with the workers' keys in a file only you can read.
    {
        AppSettings withCloud = settings::current();
        ProviderConfig cloud = settings::fromPreset("openai", "openai");
        cloud.apiKey = "sk-worker";
        withCloud.providers.append(cloud);
        settings::current() = withCloud;
        LaunchConfig w;
        w.provider = "claude-code";
        w.backend  = LaunchConfig::Backend::ClaudeCode;
        w.workers  = {{"openai", "gpt-x"}, {"local", "test-model"}};
        const QJsonObject cfg = readJson(commands::writeSessionConfig(w));
        const QJsonArray servers = cfg["mcp_servers"].toArray();
        const QJsonObject delegate = servers.isEmpty() ? QJsonObject() : servers.last().toObject();
        const QString path = delegate["args"].toArray().last().toString();
        const QJsonObject dcfg = readJson(path);
        const QJsonArray workers = dcfg["workers"].toArray();
        check(delegate["name"] == "delegate" && delegate["args"].toArray().first().toString().endsWith("mcp_delegate.py") &&
                  workers.size() == 2 && workers[0].toObject()["api_key"] == "sk-worker" &&
                  workers[0].toObject()["base_url"] == "https://api.openai.com/v1" &&
                  workers[1].toObject()["model"] == "test-model" &&
                  QFile::permissions(path) == (QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ReadUser |
                                               QFileDevice::WriteUser),
              "workers: the delegate MCP server is added, with each worker's address and key (file readable by you only)");
        check(!QJsonDocument(cfg).toJson().contains("sk-worker"), "...and the session config itself has no worker key");
        settings::current() = saved;
    }

    // The dialog: a provider added from a preset gets its address, command and a model.
    SettingsDialog dialog(d);
    auto *panel = dialog.findChild<ProvidersPanel *>();
    panel->addFromPreset("ollama");
    static_cast<QDialog &>(dialog).accept();
    const AppSettings picked = dialog.settings();
    const ProviderConfig added = picked.providers.value(2);
    check(picked.providers.size() == 3 && added.preset == "ollama" && added.id == "local-2" &&
              added.baseUrl == "http://127.0.0.1:11434/v1" && added.startCommand == "ollama serve" &&
              added.models == QStringList{"qwen3:8b"} && picked.python == "python3",
          "Settings: a provider added from a preset (Ollama) gets its address, command and a model");
    check(settings::presets().size() >= 7 && settings::preset("openai").cloud() && settings::preset("anthropic").cloud(),
          "presets for cloud APIs and local servers");

    // The Sandbox tab: the code runner's sandbox, and emulation, each off until turned on.
    {
        SettingsDialog sb(d);
        auto *tabs = sb.findChild<QTabWidget *>();
        QStringList titles;
        for (int i = 0; tabs && i < tabs->count(); ++i)
            titles << tabs->tabText(i);
        auto *intel = sb.findChild<QCheckBox *>("switch-intel");
        auto *cpus = sb.findChild<QCheckBox *>("switch-cpus");
        auto *windows = sb.findChild<QCheckBox *>("switch-windows");
        check(titles.contains("Sandbox") && titles.contains("Plugins") && sb.findChild<QListWidget *>("pluginList") &&
                  sb.findChild<QComboBox *>("sandboxChoice") && intel && cpus && windows &&
                  !intel->isChecked() && !cpus->isChecked() && !windows->isChecked() &&
                  sb.findChild<QLabel *>("rosettaState"),
              "Settings has a Sandbox tab: the sandbox, and Intel, other CPUs and Windows, all off at first");
        windows->setChecked(true);
        const bool pulled = intel->isChecked();
        intel->setChecked(false);
        const bool dropped = !windows->isChecked();
        windows->setChecked(true);
        cpus->setChecked(true);
        static_cast<QDialog &>(sb).accept();
        check(pulled && dropped && sb.settings().sandboxExtras == (QStringList{"intel", "cpus", "windows"}),
              "...Windows turns Intel on (Wine runs Intel programs), Intel off turns Windows off; OK keeps them");
    }

    // Plugins (Plugins.h, Contributions.h, PluginsPanel): what comes with the app, installing
    // from a folder or an archive, pinning, turning on and off, clashes, updates, removing.
    {
        const auto write = [](const QString &path, const QByteArray &text) {
            QDir().mkpath(QFileInfo(path).absolutePath());
            QFile f(path);
            if (f.open(QIODevice::WriteOnly))
                f.write(text);
        };
        const auto presetNames = [] {
            QStringList names;
            for (const ServerConfig &c : mcp::presets())
                names << c.name;
            return names;
        };
        const auto presetNamed = [](const QString &name) {
            for (const ServerConfig &c : mcp::presets())
                if (c.name == name)
                    return c;
            return ServerConfig{};
        };
        QString why;
        check(plugins::all().isEmpty() && !presetNames().contains("ghidra") && !presetNames().contains("hexstrike") &&
                  presetNames().contains("files"),
              "plugins: none comes with the app; Ghidra and HexStrike are no longer the app's presets");

        // A plugin that comes with the app (none does now, but the app keeps the way): on, can't be removed.
        const QString bundled = QDir::cleanPath(paths::dataDir() + "/../bundled-plugins");
        QDir(bundled).removeRecursively();
        write(bundled + "/tester.bundled/plugin.json", QJsonDocument(QJsonObject{
            {"manifest", 1}, {"id", "tester.bundled"}, {"name", "Bundled"}, {"version", "1.0.0"},
            {"description", "Comes with the app."}, {"author", "tester"}, {"license", "MIT"},
            {"source", "https://example.com/bundled"}, {"api", "0.1"},
            {"contributes", QJsonArray{QJsonObject{{"kind", "tool-server"}, {"version", 1}, {"id", "bundled-tool"},
                                                   {"server", QJsonObject{{"command", "true"}}}}}}}).toJson());
        qputenv("AI_CONSOLE_PLUGINS_DIR", bundled.toLocal8Bit());
        plugins::Plugin b;
        const bool hasBundled = plugins::find("tester.bundled", &b);
        const ServerConfig bundledTool = presetNamed("bundled-tool");
        plugins::setOn("tester.bundled", false, &why);
        const bool offWhenOff = !presetNames().contains("bundled-tool");
        plugins::setOn("tester.bundled", true, &why);
        check(hasBundled && b.origin == "app" && b.usable() &&
                  bundledTool.description == "(from the Bundled plugin)" && offWhenOff &&
                  presetNames().contains("bundled-tool") && !plugins::remove("tester.bundled", true, &why),
              "plugins: one that comes with the app is on, its preset offered (marked); off, it isn't; "
              "it can't be removed");
        qunsetenv("AI_CONSOLE_PLUGINS_DIR");
        QDir(bundled).removeRecursively();
        QFile::remove(plugins::recordPath());

        // Servers that need a plugin: the Ghidra server set up before the plugin moved out of the app.
        LocationConfig oldGhidra;
        oldGhidra.command = "python3";
        oldGhidra.args = QStringList{"${APP_PYTHON}/ghidra_bridge.py", "--bridge-dir", "x"};
        QString needName;
        check(mcp::pluginNeeded(oldGhidra) == "gavcs.reverse-engineering" &&
                  mcp::pluginMissing("gavcs.reverse-engineering", &needName) == "not installed" &&
                  needName == "Reverse engineering" && mcp::pluginNeeded(LocationConfig{}).isEmpty(),
              "plugins: a server using the Ghidra bridge's old path needs the Reverse engineering plugin");
        {
            QProcess shim;
            QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
            env.insert("AI_CONSOLE_DATA_DIR", paths::dataDir());
            shim.setProcessEnvironment(env);
            shim.start("python3", {commands::pythonDir() + "/ghidra_bridge.py", "--help"});
            shim.waitForFinished(20000);
            check(shim.exitCode() == 2 && QString::fromUtf8(shim.readAllStandardError())
                                              .contains("the Reverse engineering plugin is not installed"),
                  "...and the old path says so when it isn't installed");
        }

        // A plugin of our own, written in a folder.
        const QString src = QDir::cleanPath(paths::dataDir() + "/../plugin-src/toolbox");
        QDir(src).removeRecursively();
        const auto manifest = [](const QString &version, const QString &extraPermission) {
            QJsonArray perms{QJsonObject{{"kind", "chat.read"}}};
            if (!extraPermission.isEmpty())
                perms.append(QJsonObject{{"kind", extraPermission}});
            return QJsonDocument(QJsonObject{
                {"manifest", 1}, {"id", "tester.toolbox"}, {"name", "Toolbox"}, {"version", version},
                {"description", "Tools for tests."}, {"author", "tester"}, {"license", "MIT"},
                {"source", "https://example.com/toolbox"}, {"api", "0.1"}, {"permissions", perms},
                {"contributes", QJsonArray{
                    QJsonObject{{"kind", "system"}, {"version", 1}, {"id", "re-tools"},
                                {"system", QJsonObject{{"name", "RE tools"}, {"image", "debian:stable-slim"},
                                                       {"manager", "apt"}}}},
                    QJsonObject{{"kind", "switch"}, {"version", 1}, {"id", "gpu"}, {"name", "GPU programs"},
                                {"title", "GPU programs"}},
                    QJsonObject{{"kind", "tool-server"}, {"version", 1}, {"id", "notes"},
                                {"server", QJsonObject{{"command", "python3"},
                                                       {"args", QJsonArray{"${PLUGIN_DIR}/notes.py", "${PLUGIN_DATA}"}}}}},
                    QJsonObject{{"kind", "panel"}, {"version", 1}, {"id", "functions"}}}}}).toJson();
        };
        write(src + "/plugin.json", manifest("0.1.0", ""));
        write(src + "/notes.py", "print('notes')\n");
        const plugins::Candidate dev = plugins::stageFolder(src);
        const QString devPage = PluginsPanel::installPage(dev, nullptr, contrib::clash(dev.m));
        check(dev.error.isEmpty() && dev.m.contributions.size() == 3 && dev.m.skipped.size() == 1 &&
                  dev.m.skipped.first().startsWith("panel functions: panel needs plugin API 0.2 (this plugin says 0.1)") &&
                  devPage.contains("a sandbox system, RE tools (re-tools)") && devPage.contains("Not used by this version") &&
                  devPage.contains("reads your chats") &&
                  devPage.contains("for development") && devPage.contains("runs nothing on this Mac by itself"),
              "plugins: a folder is read as a development plugin; the install page says what it adds, skips and asks for");

        // 0.2.1: a development plugin that later asks for more names what, and offers to allow it;
        // switching it to a release archive says it's a switch, not an update.
        {
            QString why;
            check(plugins::install(dev, &why) && plugins::setOn("tester.toolbox", true, &why),
                  "plugins: a development plugin installs");
            write(src + "/plugin.json", manifest("0.1.0", "network"));
            plugins::Plugin more;
            plugins::find("tester.toolbox", &more);
            const QString net = plugins::permissionText(QJsonObject{{"kind", "network"}});
            PluginsPanel panel;
            auto *allow = panel.findChild<QPushButton *>("allowPlugin");
            auto *scroll = panel.findChild<QScrollArea *>("pluginScroll");
            auto *details = panel.findChild<QLabel *>("pluginDetails");
            check(!more.problem.isEmpty() && more.problem.contains(net) && more.problem.contains("than you allowed (it " + net + ")") &&
                      allow && !allow->isHidden() && scroll && details && scroll->widget()->isAncestorOf(details),
                  "plugins: a development plugin that asks for more names it, offers Allow, and its details scroll");
            const plugins::Candidate again = plugins::stageFolder(src);
            const QString againPage = PluginsPanel::installPage(again, &more, QString());
            check(againPage.contains("now asks for more than you allowed") && againPage.contains(net) &&
                      againPage.contains("<b>Allow</b> lets it do that") && !againPage.contains("kept, to go back to") &&
                      !againPage.contains("<b>Update</b>"),
                  "...and picking its folder again says what it would allow, with no version kept to go back to");
            {
                // The page is a window of its own that scrolls and resizes; its button says Allow.
                QString seen;
                bool scrolls = false, resizable = false;
                QTimer::singleShot(300, [&] {
                    auto *page = qobject_cast<QDialog *>(QApplication::activeModalWidget());
                    if (!page || page->objectName() != "pluginInstallPage")
                        return;
                    auto *text = page->findChild<QTextBrowser *>("pluginInstallText");
                    scrolls = text != nullptr;
                    resizable = page->isSizeGripEnabled() && page->maximumWidth() > page->width();
                    for (QPushButton *b : page->findChildren<QPushButton *>())
                        seen += b->text() + "|";
                    page->reject();
                });
                const bool done = panel.offer(plugins::stageFolder(src));
                check(!done && scrolls && resizable && seen.contains("Allow|") && seen.contains("Cancel"),
                      "...in a resizable window that scrolls, whose button is Allow; Cancel leaves it as it was");
            }
            {
                // Allowing it, when its folder has moved on to 0.1.1: the page says the version you
                // installed, and it stays on.
                write(src + "/plugin.json", manifest("0.1.1", "network"));
                plugins::Plugin was;
                plugins::find("tester.toolbox", &was);
                const plugins::Candidate newer = plugins::stageFolder(src);
                const QString newerPage = PluginsPanel::installPage(newer, &was, QString());
                plugins::Plugin after;
                check(newerPage.contains("now has 0.1.1 (you installed 0.1.0)") && plugins::install(newer, &why) &&
                          plugins::find("tester.toolbox", &after) && after.usable() && after.m.version == "0.1.1",
                      "...and allowing it says the version you installed, and keeps it on");
            }
            write(src + "/plugin.json", manifest("0.1.0", ""));
            plugins::find("tester.toolbox", &more);
            const QString zip0 = QDir::cleanPath(paths::dataDir() + "/../plugin-src/toolbox-switch.zip");
            QFile::remove(zip0);
            QProcess::execute("/usr/bin/ditto", {"-c", "-k", "--keepParent", src, zip0});
            const plugins::Candidate rel = plugins::stageArchive(zip0);
            const QString switchPage = PluginsPanel::installPage(rel, &more, QString());
            check(rel.error.isEmpty() && switchPage.contains("<b>Switch</b> from your development copy") &&
                      switchPage.contains("folder is left where it is") && !switchPage.contains("<b>Update</b>"),
                  "plugins: an archive over a development copy is a switch, keeping the folder");
            plugins::discard(rel);
            QFile::remove(zip0);
            plugins::discard(again);
            check(plugins::remove("tester.toolbox", false, &why) && QFileInfo(src + "/plugin.json").isFile(),
                  "...and removing the development copy leaves its folder");
        }

        // The same plugin as a release archive: unpacked, pinned, off until turned on.
        const QString zip = QDir::cleanPath(paths::dataDir() + "/../plugin-src/toolbox-0.1.0.zip");
        QFile::remove(zip);
        QProcess::execute("/usr/bin/ditto", {"-c", "-k", "--keepParent", src, zip});
        const plugins::Candidate arch = plugins::stageArchive(zip);
        check(arch.error.isEmpty() && arch.m.id == "tester.toolbox" && arch.sha256.size() == 64 &&
                  arch.dir.startsWith(plugins::stagingDir()) &&
                  PluginsPanel::installPage(arch, nullptr, QString()).contains(arch.sha256) &&
                  PluginsPanel::installPage(arch, nullptr, QString()).contains("installs turned off"),
              "plugins: an archive is unpacked to a staging folder, with its SHA-256 on the install page");
        {
            PluginsPanel panel;
            QTimer::singleShot(300, [] {
                if (QWidget *box = QApplication::activeModalWidget())
                    for (QPushButton *b : box->findChildren<QPushButton *>())
                        if (b->text() == "Install")
                            b->click();
            });
            const bool installed = panel.offer(arch);
            plugins::Plugin tb;
            plugins::find("tester.toolbox", &tb);
            auto *list = panel.findChild<QListWidget *>("pluginList");
            check(installed && tb.origin == "installed" && !tb.on && tb.problem.isEmpty() &&
                      QFileInfo(plugins::installDir() + "/tester.toolbox/notes.py").isFile() &&
                      !QFileInfo::exists(arch.root) && QFileInfo(plugins::dataFolder("tester.toolbox")).isDir() &&
                      list && list->count() == 1 && list->currentItem() &&
                      list->currentItem()->data(Qt::UserRole).toString() == "tester.toolbox" &&
                      list->currentItem()->checkState() == Qt::Unchecked,
                  "plugins: Install puts it in the data folder, off, with a storage folder; the Plugins tab lists it");
        }
        const auto systemIds = [] {
            QStringList ids;
            for (const QJsonValue &v : contrib::systems())
                ids << v["id"].toString();
            return ids;
        };
        const auto switchIds = [] {
            QStringList ids;
            for (const QJsonValue &v : contrib::switches())
                ids << v["id"].toString();
            return ids;
        };
        const bool offHasNothing = !systemIds().contains("re-tools") && !switchIds().contains("gpu") &&
                                   !presetNames().contains("notes") && contrib::codeRunnerPlugins().isEmpty();
        check(plugins::setOn("tester.toolbox", true, &why), "...and can be turned on");
        const ServerConfig notes = presetNamed("notes");
        QStringList runnerArgs = QVariant(commands::codeRunnerServer(paths::dataDir() + "/x/messages.json")["args"]
                                              .toArray().toVariantList()).toStringList();
        check(offHasNothing && systemIds().contains("re-tools") && switchIds().contains("gpu") &&
                  !notes.locations.isEmpty() &&
                  mcp::expand(notes.locations.first().args.value(0), notes.locations.first()) ==
                      plugins::installDir() + "/tester.toolbox/notes.py" &&
                  mcp::expand(notes.locations.first().args.value(1), notes.locations.first()) ==
                      plugins::dataFolder("tester.toolbox") &&
                  runnerArgs.contains("--plugin") &&
                  runnerArgs.value(runnerArgs.indexOf("--plugin") + 1) == plugins::installDir() + "/tester.toolbox",
              "plugins: off, it adds nothing; on, its system, switch and preset are there, and the code runner gets it");
        {
            LocationConfig fromPreset = notes.locations.value(0);
            const bool needsOn = mcp::pluginNeeded(fromPreset) == "tester.toolbox" &&
                                 mcp::pluginMissing("tester.toolbox").isEmpty();
            plugins::setOn("tester.toolbox", false, &why);
            const bool saysOff = mcp::pluginMissing("tester.toolbox") == "turned off";
            plugins::setOn("tester.toolbox", true, &why);
            check(needsOn && saysOff, "plugins: a server made from its preset needs it, and says when it is off");
        }
        {
            // The Ghidra bridge's old path runs the plugin's, wherever it is installed.
            const QString re = QDir::cleanPath(paths::dataDir() + "/../plugin-src/re");
            QDir(re).removeRecursively();
            QJsonObject m = QJsonDocument::fromJson(manifest("0.1.0", "")).object();
            m["id"] = "gavcs.reverse-engineering";
            m["name"] = "Reverse engineering";
            m["contributes"] = QJsonArray{QJsonObject{{"kind", "tool-server"}, {"version", 1}, {"id", "ghidra"},
                                                      {"server", QJsonObject{{"command", "python3"}}}}};
            write(re + "/plugin.json", QJsonDocument(m).toJson());
            write(re + "/ghidra_bridge.py", "import sys\nprint('bridge', *sys.argv[1:])\n");
            const bool linked = plugins::install(plugins::stageFolder(re), &why) &&
                                plugins::setOn("gavcs.reverse-engineering", true, &why);
            QProcess shim;
            QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
            env.insert("AI_CONSOLE_DATA_DIR", paths::dataDir());
            shim.setProcessEnvironment(env);
            shim.start("python3", {commands::pythonDir() + "/ghidra_bridge.py", "--url", "u"});
            shim.waitForFinished(20000);
            const QString ran = QString::fromUtf8(shim.readAllStandardOutput()).trimmed();
            plugins::setOn("gavcs.reverse-engineering", false, &why);
            shim.start("python3", {commands::pythonDir() + "/ghidra_bridge.py"});
            shim.waitForFinished(20000);
            const QString off = QString::fromUtf8(shim.readAllStandardError());
            plugins::remove("gavcs.reverse-engineering", false, &why);
            check(linked && ran == "bridge --url u" && off.contains("plugin is off"),
                  "...and runs the plugin's bridge once it is installed and on (and says so when it is off)");
        }

        // Pinned: a changed file turns it off until it is installed again.
        write(plugins::installDir() + "/tester.toolbox/notes.py", "print('changed')\n");
        plugins::Plugin changed;
        plugins::find("tester.toolbox", &changed);
        const bool refusedOn = !plugins::setOn("tester.toolbox", true, &why);
        write(plugins::installDir() + "/tester.toolbox/notes.py", "print('notes')\n");
        plugins::Plugin back;
        plugins::find("tester.toolbox", &back);
        check(!changed.usable() && changed.problem.contains("notes.py changed") && !systemIds().isEmpty() && refusedOn &&
                  back.usable(),
              "plugins: pinned: a changed file turns it off (it can't be turned on), until the file is as installed");

        // Clashes: a name the model sees can't be the app's or another plugin's.
        plugins::Manifest bad = dev.m;
        bad.id = "tester.other";
        check(contrib::clash(bad).contains("the Toolbox plugin") && contrib::clash(dev.m).isEmpty(),
              "plugins: names that clash with another plugin's are refused");
        bad.contributions = {plugins::Contribution{"system", 1, "kali", false, {}}};
        check(contrib::clash(bad).contains("the app's own systems"), "...or with the app's own");

        // An update that asks for more: said so, kept to go back to.
        write(src + "/plugin.json", manifest("0.2.0", "network"));
        const QString zip2 = QDir::cleanPath(paths::dataDir() + "/../plugin-src/toolbox-0.2.0.zip");
        QProcess::execute("/usr/bin/ditto", {"-c", "-k", "--keepParent", src, zip2});
        const plugins::Candidate upd = plugins::stageArchive(zip2);
        plugins::Plugin now;
        plugins::find("tester.toolbox", &now);
        const QString updPage = PluginsPanel::installPage(upd, &now, QString());
        const bool updated = plugins::install(upd, &why);
        plugins::Plugin v2;
        plugins::find("tester.toolbox", &v2);
        check(updPage.contains("Update</b> from 0.1.0 to 0.2.0") && updPage.contains("asks for more than before") &&
                  updPage.contains("uses the network") && updated && v2.m.version == "0.2.0" && v2.on &&
                  plugins::hasPrevious("tester.toolbox"),
              "plugins: an update says what it asks for that's new, keeps it on, and keeps the version before");
        plugins::goBack("tester.toolbox", &why);
        plugins::Plugin v1;
        plugins::find("tester.toolbox", &v1);
        check(v1.m.version == "0.1.0" && v1.usable(), "...which Go back a version puts back");

        // 0.2.1: switching the installed copy to a development folder keeps the installed copy,
        // and going back returns to it, leaving the folder alone.
        {
            const plugins::Candidate dev2 = plugins::stageFolder(src);
            const QString devSwitch = PluginsPanel::installPage(dev2, &v1, QString());
            plugins::Plugin d;
            check(devSwitch.contains("<b>Switch</b> from the installed copy (0.1.0)") &&
                      devSwitch.contains("Go back a version") && !devSwitch.contains("<b>Install</b>") &&
                      plugins::install(dev2, &why) && plugins::find("tester.toolbox", &d) &&
                      d.origin == "development" && d.usable() && plugins::hasPrevious("tester.toolbox"),
                  "plugins: switching to a development folder is a switch that keeps the installed copy");
            plugins::Plugin back;
            check(plugins::goBack("tester.toolbox", &why) && plugins::find("tester.toolbox", &back) &&
                      back.origin == "installed" && back.m.version == "0.1.0" && back.usable() &&
                      QFileInfo(src + "/plugin.json").isFile() && !plugins::hasPrevious("tester.toolbox"),
                  "...and going back returns to the installed copy, leaving the folder");
        }

        // What can't be installed.
        const auto refused = [](const QByteArray &json) {
            plugins::Manifest m;
            QString e;
            return plugins::parseManifest(json, &m, &e) ? QString() : e;
        };
        QJsonObject base = QJsonDocument::fromJson(manifest("0.1.0", "")).object();
        QJsonObject later = base;
        later["api"] = "9.0";
        QJsonObject plain = base;
        plain["source"] = "http://example.com";
        QJsonObject needsPanel = base;
        needsPanel["contributes"] = QJsonArray{QJsonObject{{"kind", "panel"}, {"version", 1}, {"id", "p"}, {"required", true}}};
        check(refused(QJsonDocument(later).toJson()).contains("plugin API 9.0") &&
                  refused(QJsonDocument(plain).toJson()).contains("https") &&
                  refused(QJsonDocument(needsPanel).toJson()).contains("is required") &&
                  refused("{\"manifest\": 2}").contains("format 2"),
              "plugins: refused: another plugin API, a source that isn't https, a required kind this app lacks, "
              "another manifest format");
        QFile::link(src + "/notes.py", src + "/link.py");
        const QString zip3 = QDir::cleanPath(paths::dataDir() + "/../plugin-src/toolbox-link.zip");
        QProcess::execute("/usr/bin/ditto", {"-c", "-k", "--keepParent", src, zip3});
        const plugins::Candidate linked = plugins::stageArchive(zip3);
        plugins::discard(linked);
        check(linked.error.contains("is a link"), "...and an archive with a link in it");
        {
            const QString bombDir = QDir::cleanPath(paths::dataDir() + "/../plugin-src/bomb");
            QDir().mkpath(bombDir);
            write(bombDir + "/plugin.json", manifest("0.1.0", ""));
            QFile big(bombDir + "/zeros.bin");
            big.open(QIODevice::WriteOnly);
            big.resize(qint64(201) << 20);          // sparse: nothing is really written
            big.close();
            const QString bombZip = QDir::cleanPath(paths::dataDir() + "/../plugin-src/bomb.zip");
            QProcess::execute("/usr/bin/ditto", {"-c", "-k", "--keepParent", bombDir, bombZip});
            QDir(bombDir).removeRecursively();
            const plugins::Candidate bomb = plugins::stageArchive(bombZip);
            QFile::remove(bombZip);
            check(bomb.error.contains("would be larger than 200 MB") && bomb.root.isEmpty(),
                  "...and one that would unpack to too much, before anything is unpacked");
        }
        check(plugins::permissionText(QJsonObject{{"kind", "app"}, {"name", "X"}, {"how", "http://127.0.0.1:8089"}})
                      .contains("on this Mac") &&
                  plugins::permissionText(QJsonObject{{"kind", "app"}, {"name", "X"}, {"how", "http://127.0.0.1.evil.net"}})
                      .contains("over the network") &&
                  plugins::permissionText(QJsonObject{{"kind", "app"}, {"name", "X"}, {"how", "http://localhost@evil.com"}})
                      .contains("over the network"),
              "an outside app is called \"on this Mac\" only for this Mac's own address, exactly");

        // Removing: its files go, its storage stays unless you say otherwise.
        write(plugins::dataFolder("tester.toolbox") + "/kept.txt", "x");
        check(plugins::remove("tester.toolbox", true, &why) && !plugins::find("tester.toolbox", &v1) &&
                  !QFileInfo::exists(plugins::installDir() + "/tester.toolbox") &&
                  QFileInfo(plugins::dataFolder("tester.toolbox") + "/kept.txt").isFile() &&
                  !systemIds().contains("re-tools"),
              "plugins: Remove deletes its files and what it added, and keeps its storage");
        QDir(plugins::dataFolder("tester.toolbox")).removeRecursively();
        QFile::remove(plugins::recordPath());
    }

    // First start: the setup window. Pick OpenAI with a key, use this Python.
    {
        SetupDialog setup(d);
        byText<QPushButton>(&setup, "Next")->click();
        setup.findChild<QCheckBox *>("use-openai")->setChecked(true);
        setup.findChild<QLineEdit *>("key-openai")->setText("sk-setup");
        setup.findChild<QCheckBox *>("use-local")->setChecked(false);
        byText<QPushButton>(&setup, "Next")->click();
        if (auto *own = setup.findChild<QRadioButton *>("ownPython"); own && own->isVisible())
            own->setChecked(true);
        byText<QPushButton>(&setup, "Next")->click();
        QPushButton *finish = byText<QPushButton>(&setup, "Start using");
        if (finish)
            finish->click();
        const AppSettings r = setup.result();
        const ProviderConfig *openai = nullptr;
        for (const ProviderConfig &p : r.providers)
            if (p.preset == "openai")
                openai = &p;
        check(finish && setup.result().setupDone && openai && openai->apiKey == "sk-setup" &&
                  openai->baseUrl == "https://api.openai.com/v1" &&
                  std::none_of(r.providers.cbegin(), r.providers.cend(), [](const ProviderConfig &p) { return p.id == "local"; }),
              "setup window: the providers ticked, with their keys; the others left out");
    }

    // The look: a theme is shown as soon as it is picked, kept on OK, put back on Cancel.
    const auto swatch = [](SettingsDialog &dlg, const char *id) -> QPushButton * {
        for (QPushButton *b : dlg.findChildren<QPushButton *>("themeSwatch"))
            if (b->property("themeId").toString() == QLatin1String(id))
                return b;
        return nullptr;
    };
    check(style::themes().size() >= 5 && QString(style::theme("no such theme").id) == style::themes().first().id,
          "several themes; an unknown one falls back to the first");
    const QString before = QString::fromLatin1(style::colors().accent);
    {
        SettingsDialog look(d);
        swatch(look, "forest")->click();
        auto *mode = look.findChild<QComboBox *>("appearance");
        mode->setCurrentIndex(mode->findData("dark"));
        check(style::isDark() && QString(style::colors().accent) == style::theme("forest").dark.accent &&
                  qApp->styleSheet().contains(style::theme("forest").dark.accent),
              "a theme picked in Settings is shown at once, in the light or dark chosen");
        static_cast<QDialog &>(look).reject();
        check(QString(style::colors().accent) == before, "Cancel puts the saved theme back");
    }
    {
        SettingsDialog look(d);
        swatch(look, "rose")->click();
        auto *mode = look.findChild<QComboBox *>("appearance");
        mode->setCurrentIndex(mode->findData("light"));
        static_cast<QDialog &>(look).accept();
        check(look.settings().theme == "rose" && look.settings().appearance == "light", "OK keeps the theme picked");
        style::showSaved();
    }
    check(QString(style::colors().accent) == before, "the saved theme is shown again");
    // Data from earlier builds moves to the new data folder, without overwriting anything there.
    {
        const QString t = QDir::tempPath() + "/ai_console_migrate_" + QString::number(QCoreApplication::applicationPid());
        QDir(t).removeRecursively();
        const QString oldParent = t + "/AI Console", old = oldParent + "/AI Console", now = t + "/new";
        const auto write = [](const QString &file, const QByteArray &text) {
            QDir().mkpath(QFileInfo(file).absolutePath());
            QFile f(file);
            return f.open(QIODevice::WriteOnly) && f.write(text) == text.size();
        };
        const auto read = [](const QString &file) {
            QFile f(file);
            return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
        };
        write(old + "/settings.json", "old settings");
        write(old + "/history/abc/meta.json", "a session");
        write(now + "/mcp_servers.json", "already there");
        write(old + "/mcp_servers.json", "older servers");
        paths::moveFolder(old, now, oldParent);
        check(read(now + "/settings.json") == "old settings" && read(now + "/history/abc/meta.json") == "a session" &&
                  read(now + "/mcp_servers.json") == "already there" && read(old + "/mcp_servers.json") == "older servers",
              "old data moves to the new folder; what is already there is kept, the old copy left in place");
        QFile::remove(old + "/mcp_servers.json");
        paths::moveFolder(old, now, oldParent);
        check(!QFileInfo::exists(oldParent), "the old folder goes once it is empty");

        QSettings before(t + "/before.ini", QSettings::IniFormat), after(t + "/after.ini", QSettings::IniFormat);
        before.setValue("window/geometry", "here");
        before.setValue("tool/files/enabled", true);
        paths::moveSettings(before, after);
        check(after.value("window/geometry").toString() == "here" && after.value("tool/files/enabled").toBool() &&
                  before.allKeys().isEmpty(),
              "the start page's choices and the window size come along");
        QDir(t).removeRecursively();
    }
    const QPixmap mark = style::logo(64, style::theme("indigo").light);
    check(!mark.isNull() && mark.toImage().pixelColor(32, 32).alpha() == 255 &&
              mark.toImage().pixelColor(0, 0).alpha() == 0,
          "the :3 logo is drawn on a rounded tile");
}

int main(int argc, char **argv) {
    useTempData();                        // never the user's own data (temp_data.h)
    QApplication app(argc, argv);
    QCoreApplication::setOrganizationName("AI Console Test");
    QCoreApplication::setApplicationName("AI Console");
    style::apply(app);

    QString script;
    for (int i = 1; i + 1 < argc; ++i) {
        if (QString::fromLocal8Bit(argv[i]) == "--script") script = QString::fromLocal8Bit(argv[i + 1]);
        if (QString::fromLocal8Bit(argv[i]) == "--shots")  shots  = QString::fromLocal8Bit(argv[i + 1]);
    }
    // A question box nobody can click would hang the run: give up instead.
    QTimer::singleShot(300000, [] { fprintf(stderr, "session_driver: timed out\n"); _exit(3); });

    // Choices an earlier run left behind would change what this one starts with.
    for (const char *key : {"effort", "claudeModel", "backend", "model", "provider", "workers"})
        QSettings().remove(key);                  // "model" is also a group: model/<provider>

    checkSettings();
    checkPersistent();
    checkCodeRunner();
    checkPluginHost();
    checkPluginSandbox();
    checkPluginIndex();
    checkAppUpdate();
    checkDisplayView();
    checkShutdown();

    QString chatId;
    {
        MainWindow window;
        window.show();
        auto *launch = window.findChild<LaunchPage *>();
        auto *chat   = window.findChild<ChatPage *>();
        auto *pages  = window.findChild<QStackedWidget *>();
        auto *list   = window.findChild<QListWidget *>("sessions");
        shot(window, "1-start");

        // The sidebar hides to a rail, and comes back; the choice is kept.
        auto *sidebarToggle = window.findChild<QToolButton *>("sidebarToggle");
        auto *sessionsList = window.findChild<QListWidget *>("sessions");
        sidebarToggle->click();
        check(!sessionsList->isVisibleTo(&window) && QSettings().value("window/sidebarHidden").toBool() &&
                  byText<QToolButton>(&window, "＋") != nullptr,
              "the sidebar hides, leaving a rail with New session");
        for (QToolButton *b : window.findChildren<QToolButton *>("railButton"))
            if (b->toolTip().startsWith("Show the sidebar"))
                b->click();
        check(sessionsList->isVisibleTo(&window) && !QSettings().value("window/sidebarHidden").toBool(),
              "...and shows again");
        sidebarToggle->click();
        check(window.findChildren<QToolButton *>("railChat").isEmpty(), "with no chats yet the rail lists none");
        for (QToolButton *b : window.findChildren<QToolButton *>("railButton"))
            if (b->toolTip().startsWith("Show the sidebar"))
                b->click();

        fprintf(stderr, "new chat, local model\n");
        pickProvider(launch, "local");
        byText<QRadioButton>(launch, "Chat")->click();
        check(!byText<QPushButton>(launch, "Continue")->isVisibleTo(launch), "no Continue button before a chat is open");
        startButton(launch)->click();
        check(pages->currentWidget() == chat, "chat page shown");
        check(say(chat, "first question"), "first turn answered");
        auto usageText = [&] {
            QStringList t;
            for (QWidget *row : chat->findChildren<QWidget *>("usageRow"))
                for (QLabel *l : row->findChildren<QLabel *>())
                    t << l->text();
            return t.join(" | ");
        };
        check(usageText().contains("Requests") && usageText().contains("499 of 500 left") &&
                  usageText().contains("29,000 of 30,000 left") && usageText().contains("127") == false &&
                  usageText().contains("120 tokens in"),
              "the Chat tab shows the API's rate limits and this chat's tokens");
        check(list->count() == 1 && list->item(0)->text().startsWith("first question"), "chat listed under its first message");
        {
            window.findChild<QToolButton *>("sidebarToggle")->click();
            const QList<QToolButton *> recent = window.findChildren<QToolButton *>("railChat");
            check(recent.size() == 1 && recent.first()->text() == "FQ" && recent.first()->isChecked() &&
                      recent.first()->toolTip().startsWith("first question"),
                  "the folded sidebar keeps a button for the chat just used, its initials, marked as open");
            shot(window, "1b-rail-recent");
            recent.first()->click();                  // opens it (and redraws the rail under the click)
            waitFor([] { return false; }, 100);
            check(pages->currentWidget() == chat && window.findChildren<QToolButton *>("railChat").size() == 1,
                  "clicking it opens that chat");
            const int hours = settings::current().recentHours;
            settings::current().recentHours = 0;
            QMetaObject::invokeMethod(&window, [&window] {}, Qt::DirectConnection);
            for (QToolButton *b : window.findChildren<QToolButton *>("railButton"))
                if (b->toolTip().startsWith("Show the sidebar"))
                    b->click();
            window.findChild<QToolButton *>("sidebarToggle")->click();
            check(window.findChildren<QToolButton *>("railChat").isEmpty(), "...and none when the setting is 0 hours");
            settings::current().recentHours = hours;
            for (QToolButton *b : window.findChildren<QToolButton *>("railButton"))
                if (b->toolTip().startsWith("Show the sidebar"))
                    b->click();
        }
        chatId = list->count() ? list->item(0)->data(Qt::UserRole).toString() : QString();
        shot(window, "2-chat-local");

        fprintf(stderr, "leave, switch to Claude Code, continue\n");
        byText<QPushButton>(chat, "← Back")->click();
        check(pages->currentWidget() == launch, "back on the start page");
        QPushButton *cont = byText<QPushButton>(launch, "Continue");
        check(cont->isVisibleTo(launch) && chat->isAgentRunning(), "Continue offered, agent still running");
        shot(window, "3-start-with-open-chat");
        cont->click();
        check(pages->currentWidget() == chat && speakers(chat) == 2, "Continue with nothing changed returns to the same chat");
        byText<QPushButton>(chat, "← Back")->click();
        pickProvider(launch, "claude-code");
        cont->click();
        check(pages->currentWidget() == chat, "chat page shown again");
        check(speakers(chat) == 2, "earlier turn shown again after the restart");
        check(say(chat, "second question"), "second turn answered by Claude Code");
        check(byText<QToolButton>(chat, "Thought for") != nullptr, "Claude's reasoning shown as a Thinking block");
        check(usageText().contains("5-hour window") && usageText().contains("16% used") &&
                  usageText().contains("7-day window") && usageText().contains("21% used"),
              "the Chat tab shows how much of the Claude plan's 5-hour and 7-day windows is used");
        check(notes(chat, "⚙ demo · lookup  q x") == 1 && notes(chat, "↳ found x") == 1,
              "Claude's tool call shown by its server and tool, then its answer");

        // The work is beside the answer: the transcript has the answer and one
        // line for the work; the Work panel has the reasoning and the tool call.
        auto inTranscript = [&](const QString &text) {
            int n = 0;
            for (QTextBrowser *b : chat->findChild<QWidget *>("transcriptColumn")->findChildren<QTextBrowser *>())
                n += b->toPlainText() == text;
            return n;
        };
        auto inPanel = [&](const QString &text) {
            int n = 0;
            for (QTextBrowser *b : chat->findChild<QWidget *>("workPanel")->findChildren<QTextBrowser *>())
                n += b->toPlainText() == text;
            return n;
        };
        const QString call = "⚙ demo · lookup  q x";
        QToolButton *chip = nullptr;
        for (QToolButton *b : chat->findChild<QWidget *>("transcriptColumn")->findChildren<QToolButton *>("workChip"))
            chip = b;
        check(inTranscript(call) == 0 && inPanel(call) == 1 && inPanel("↳ found x") == 1 &&
                  inTranscript("ok, seen.") == 2,            // (the local model's first answer is the same)
              "the tool call and its result are in the Work panel; the answer is in the transcript");
        check(chip && chip->text().contains("1 tool call") && chip->text().contains("reasoning") &&
                  !chip->text().contains("working"),
              "the transcript has one line for the work done on the prompt");
        auto *panelPages = chat->findChild<QWidget *>("sidePanel")->findChild<QStackedWidget *>();
        check(chat->findChild<QWidget *>("sidePanel")->isVisibleTo(chat) && panelPages->currentIndex() == 1,
              "while Claude worked the panel showed what was going on (Active)");
        chip->click();
        check(chat->findChild<QWidget *>("workPanel")->isVisibleTo(chat), "the line for the work opens it (History)");
        shot(window, "4a-work-beside");
        auto viewAction = [&](const char *name) {
            for (QAction *a : chat->findChild<QToolButton *>("chatView")->menu()->actions())
                if (a->objectName() == name)
                    return a;
            return static_cast<QAction *>(nullptr);
        };
        viewAction("viewWorkInline")->trigger();
        waitFor([] { return false; }, 100);
        const SessionRecord open = history::list().first();
        check(inTranscript(call) == 1 && inTranscript("ok, seen.") == 2 && open.workInline,
              "View > Work in the transcript puts it back there, and is kept with the conversation");
        viewAction("viewWorkBeside")->trigger();
        waitFor([] { return false; }, 100);
        check(inTranscript(call) == 0 && inPanel(call) == 1 && !history::list().first().workInline,
              "...and View > Work beside the answers moves it out again");

        // The Chat tab: the chat's MCP servers and workers, applied together.
        QToolButton *chatTab = nullptr;
        for (QToolButton *b : chat->findChildren<QToolButton *>("panelTab"))
            if (b->text() == "Chat")
                chatTab = b;
        chatTab->click();
        auto *apply = byText<QPushButton>(chat->findChild<QWidget *>("sidePanel"), "Apply");
        const QList<QCheckBox *> toolBoxes = chat->findChildren<QCheckBox *>("chatTool");
        check(int(toolBoxes.size()) == int(commands::allTools().size()) &&
                  chat->findChild<QComboBox *>("chatModel")->isVisibleTo(chat) && apply && !apply->isEnabled(),
              "the Chat tab has the model, a box for each MCP server, and nothing to apply yet");
        if (!toolBoxes.isEmpty()) {
            toolBoxes.first()->toggle();
            check(apply->isEnabled(), "ticking a server makes the change ready to apply");
            byText<QPushButton>(chat->findChild<QWidget *>("sidePanel"), "Undo")->click();
            check(!apply->isEnabled(), "Undo takes it back");
        }
        QToolButton *addWorker = chat->findChild<QToolButton *>("addWorker");
        addWorker->menu()->aboutToShow();
        QAction *haiku = nullptr;
        for (QAction *a : addWorker->menu()->actions())
            if (a->text() == "Claude Haiku 5.5")
                haiku = a;
        if (haiku)
            haiku->trigger();
        check(haiku && apply->isEnabled() && chat->findChildren<QWidget *>("chatWorker").size() >= 1,
              "a worker can be added from the Chat tab (Claude Haiku), ready to apply");
        shot(window, "4c-chat-tab");
        byText<QPushButton>(chat->findChild<QWidget *>("sidePanel"), "Undo")->click();
        check(!apply->isEnabled(), "...and Undo takes that back too");

        // Active and Workers draw what the delegate server's status file says.
        {
            const double now = QDateTime::currentMSecsSinceEpoch() / 1000.0;
            QFile f(commands::delegateStatusPath(true));
            f.open(QIODevice::WriteOnly | QIODevice::Truncate);
            f.write(QJsonDocument(QJsonObject{
                {"max_jobs", 4},
                {"workers", QJsonArray{QJsonObject{{"name", "qwen"}, {"label", "vllm-mlx · Qwen3.5-9B"},
                                                   {"hint", "a small model (9B) on this Mac"}},
                                       QJsonObject{{"name", "claude-opus-5-5"}, {"label", "Claude Code · Opus 5.5"}}}},
                {"jobs", QJsonArray{
                    QJsonObject{{"id", 1}, {"worker", "qwen"}, {"state", "done"}, {"task", "Capital of Australia?"},
                                {"effort", "off"}, {"created_at", now - 30}, {"started_at", now - 30},
                                {"finished_at", now - 27}, {"answer", "Canberra"}},
                    QJsonObject{{"id", 2}, {"worker", "claude-opus-5-5"}, {"state", "running"},
                                {"task", "Design a rate limiter"}, {"created_at", now - 20}, {"started_at", now - 20},
                                {"tool_calls", 2}},
                    QJsonObject{{"id", 3}, {"worker", "qwen"}, {"state", "queued"}, {"task", "Write a haiku"},
                                {"created_at", now - 5}}}}}).toJson());
        }
        QToolButton *workersTab = nullptr, *activeTab = nullptr;
        for (QToolButton *b : chat->findChildren<QToolButton *>("panelTab")) {
            if (b->text() == "Workers")
                workersTab = b;
            if (b->text() == "Active")
                activeTab = b;
        }
        workersTab->click();
        waitFor([] { return false; }, 300);
        auto cards = [&] {
            QStringList texts;
            for (QLabel *l : chat->findChildren<QLabel *>("jobCard"))
                if (l->isVisibleTo(chat))
                    texts << l->text();
            return texts;
        };
        QStringList shownCards = cards();
        check(shownCards.size() == 3 && shownCards.join(" ").contains("Canberra") == false &&
                  shownCards.join(" ").contains("done in 3 s") && shownCards.join(" ").contains("running 2"),
              "Workers lists each worker's jobs, with their state and times");
        shot(window, "4d-workers-tab");
        activeTab->click();
        waitFor([] { return false; }, 300);
        shownCards = cards();
        check(shownCards.size() == 2 && shownCards.join(" ").contains("job 2") && shownCards.join(" ").contains("job 3") &&
                  !shownCards.join(" ").contains("job 1"),
              "Active lists the jobs running or waiting");
        shot(window, "4e-active-tab");

        // While jobs run, the chat says so; a job's page shows its steps; Stop asks the delegate to stop it.
        auto *jobsChip = chat->findChild<QPushButton *>("jobsChip");
        check(jobsChip && jobsChip->isVisibleTo(chat) && jobsChip->text().contains("Claude Code · Opus 5.5 is working on a task")
                  && jobsChip->text().contains("1 waiting"),
              "the chat shows a line while worker jobs run or wait");
        {
            const QString dir = QDir::tempPath() + "/ai-console-test-jobs";
            QDir(dir).removeRecursively();
            QDir().mkpath(dir + "/jobs");
            QFile d(dir + "/jobs/2.json");
            d.open(QIODevice::WriteOnly);
            d.write(QJsonDocument(QJsonObject{
                {"id", 2}, {"label", "Claude Code · Opus 5.5"}, {"state", "running"},
                {"task", "Design a rate limiter for the API"}, {"context", "The API is small."},
                {"progress", QJsonArray{QJsonObject{{"kind", "text"}, {"text", "Looking at the code first."}},
                                        QJsonObject{{"kind", "tool"}, {"text", "files__read_file  path: api.py"}},
                                        QJsonObject{{"kind", "result"}, {"text", "def handler(): ..."}}}},
                {"writing", "So far: a token bucket"}}).toJson());
            d.close();
            QJsonObject status = readJson(commands::delegateStatusPath(true));
            status["details_dir"] = dir + "/jobs";
            status["control_file"] = dir + "/control.json";
            QFile f(commands::delegateStatusPath(true));
            f.open(QIODevice::WriteOnly | QIODevice::Truncate);
            f.write(QJsonDocument(status).toJson());
            f.close();
            waitFor([] { return false; }, 1200);
            QPushButton *open = nullptr;
            for (QFrame *b : chat->findChildren<QFrame *>("jobBox"))
                if (b->property("job").toInt() == 2 && b->isVisibleTo(chat))
                    open = b->findChild<QPushButton *>("jobDetails");
            check(open && open->text() == "Progress and details", "a running job's card offers its progress and details");
            if (open)
                open->click();
            waitFor([] { return false; }, 300);
            QWidget *page = chat->findChild<QWidget *>("jobPage");
            QStringList texts;
            for (QTextBrowser *b : page->findChildren<QTextBrowser *>())
                texts << b->toPlainText();
            const QString all = texts.join(" | ");
            check(page->isVisibleTo(chat) && all.contains("Design a rate limiter for the API") &&
                      all.contains("Looking at the code first.") && all.contains("⚙ files · read_file  path: api.py") &&
                      all.contains("↳ def handler()") && all.contains("So far: a token bucket"),
                  "its page shows the whole task, each step so far, and what it is writing now");
            shot(window, "4f-job-page");
            auto *stop = page->findChild<QPushButton *>("jobStop");
            check(stop != nullptr, "...with Stop while it runs");
            if (stop)
                stop->click();
            check(readJson(dir + "/control.json")["cancel"].toArray().contains(2) &&
                      page->findChild<QPushButton *>("jobStop") && !page->findChild<QPushButton *>("jobStop")->isEnabled(),
                  "Stop asks the delegate server to stop that job, and says it is stopping");
            page->findChild<QToolButton *>("jobBack")->click();
            check(activeTab->isChecked() && !page->isVisibleTo(chat), "Back returns to the tab it was opened from");

            status["pid"] = 999999;               // a delegate server that is gone
            f.open(QIODevice::WriteOnly | QIODevice::Truncate);
            f.write(QJsonDocument(status).toJson());
            f.close();
            waitFor([] { return false; }, 1200);
            check(!chat->findChild<QPushButton *>("jobsChip") || chat->findChild<QPushButton *>("jobsChip")->isHidden(),
                  "jobs of a delegate server that is gone are not shown as running");
            QDir(dir).removeRecursively();
        }
        QFile::remove(commands::delegateStatusPath(true));
        chatTab->click();
        check(list->count() == 1, "still one saved chat");
        shot(window, "4-chat-claude");

        fprintf(stderr, "another Claude model, from the chat page\n");
        auto *input = chat->findChild<QPlainTextEdit *>("chatInput");
        check(pickModel(chat, "claude-code", "claude-opus-5-5"), "Claude models are listed by name and number");
        check(waitFor([&] { return input->isEnabled(); }) && header(chat).contains("Claude Opus 5.5") &&
                  notes(chat, "Changed — now answering: Claude Opus 5.5") == 1 && speakers(chat) == 4,
              "the model changes in the running chat, with the conversation as it was");
        check(say(chat, "opus question"), "next turn answered by the new Claude model");
        check(launch->config().claudeModel == "claude-opus-5-5", "the start page shows the model the chat uses now");

        fprintf(stderr, "back to the local model, from the chat page\n");
        check(pickModel(chat, "local", "test-model"), "the local model is offered in the chat's model picker");
        check(waitFor([&] { return input->isEnabled(); }) && speakers(chat) == 6 && !header(chat).contains("Claude"),
              "the local model's agent takes over the conversation");
        check(say(chat, "third question"), "third turn answered by the local model");
        check(speakers(chat) == 8, "four questions and four answers on screen");

        fprintf(stderr, "effort\n");
        auto *scale = chat->findChild<EffortScale *>("chatEffort");
        check(scale && scale->level().isEmpty() && effort::levels(LaunchConfig::Backend::LocalModel).value(2) == "low",
              "the effort scale starts at Default");
        scale->findChild<QSlider *>()->setValue(2);
        check(waitFor([&] { return input->isEnabled() && notes(chat, "Changed — effort: low") == 1; }) &&
                  header(chat).contains("effort: low") && scale->level() == "low",
              "moving the scale changes the effort in the running chat");
        shot(window, "4b-model-and-effort");

        fprintf(stderr, "stop a reply half-way\n");
        check(type(chat, "a slow question"), "slow question sent");
        QPushButton *send = nullptr;              // the chat's Send/Stop button (not a job's Stop)
        for (QPushButton *b : chat->findChildren<QPushButton *>())
            if (b->text() == "Stop" && b->isVisibleTo(chat))
                send = b;
        check(send != nullptr && chat->isBusy(), "Send turns into Stop while the reply is written");
        waitFor([] { return false; }, 700);       // let some of the reply arrive
        if (send)
            send->click();
        check(waitFor([&] { return !chat->isBusy(); }, 5000), "the reply stops");
        check(notes(chat, "[stopped]") == 1 && byText<QPushButton>(chat, "Send") != nullptr, "marked as stopped; Send is back");
        shot(window, "5-stopped");

        fprintf(stderr, "script run\n");
        byText<QPushButton>(chat, "← Back")->click();
        byText<QRadioButton>(launch, "Python script")->click();
        byText<QRadioButton>(launch, "Existing file")->click();
        for (QLineEdit *e : launch->findChildren<QLineEdit *>())
            if (e->placeholderText().endsWith("script.py"))
                e->setText(script);
        startButton(launch)->click();
        auto *run = qobject_cast<ProcessPage *>(pages->currentWidget());
        check(run != nullptr, "script page shown");
        check(run && waitFor([&] { return !run->isRunning(); }), "script finished");
        check(run && run->output().contains("hello from the script"), "script output on the page");
        check(list->count() == 2 && list->item(0)->text().contains("finished"), "script run listed as finished");
        check(chat->isAgentRunning(), "the chat is still open behind the script run");
        shot(window, "6-script");

        auto *filter = window.findChild<QLineEdit *>("sessionFilter");
        filter->setText("HELLO");
        check(list->count() == 1 && list->item(0)->text().startsWith("hello.py"), "filter narrows the session list");
        filter->clear();
        check(list->count() == 2, "clearing the filter shows everything again");
    }

    fprintf(stderr, "restart, reopen the chat\n");
    {
        MainWindow window;
        window.show();
        auto *chat  = window.findChild<ChatPage *>();
        auto *pages = window.findChild<QStackedWidget *>();
        auto *list  = window.findChild<QListWidget *>("sessions");
        check(list->count() == 2, "both sessions listed after a restart");
        window.openSession(chatId);
        check(pages->currentWidget() == chat && speakers(chat) == 10, "saved conversation shown again");
        check(chat->findChild<EffortScale *>("chatEffort")->level() == "low", "with the effort level it was left at");
        check(notes(chat, "[stopped]") == 1 && byText<QToolButton>(chat, "Thought") != nullptr,
              "with the stopped reply and the reasoning");
        check(say(chat, "fourth question"), "conversation continues after a restart");
        shot(window, "7-reopened");

        // the saved script run: its output is shown without running it again
        for (int i = 0; i < list->count(); ++i)
            if (list->item(i)->text().startsWith("hello.py"))
                window.openSession(list->item(i)->data(Qt::UserRole).toString());
        auto *run = qobject_cast<ProcessPage *>(pages->currentWidget());
        check(run && !run->isRunning() && run->output().contains("hello from the script"), "saved script output shown");
        shot(window, "8-saved-script");
    }

    printf("%s\n", qPrintable(chatId));
    fprintf(stderr, "session_driver: %d failure(s)\n", failures);
    return failures ? 1 : 0;
}
