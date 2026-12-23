#include "PluginHost.h"

#include <QApplication>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QMessageBox>
#include <QSaveFile>
#include <QStringDecoder>
#include <QTcpSocket>
#include <QUrl>

#include "History.h"
#include "McpServers.h"

namespace {
constexpr qint64 kMaxLine = 8ll << 20;          // a message's largest line
constexpr qint64 kMaxFile = 8ll << 20;          // workspace/read and workspace/write
constexpr qint64 kMaxPanel = 2ll << 20;         // a panel's content
constexpr qint64 kMaxLog = 1ll << 20;           // a program's log, kept
constexpr int kTimeoutMs = 30000;
constexpr int kCrashes = 5;                     // crashes within kCrashWindow: left stopped
constexpr qint64 kCrashWindowMs = 10 * 60 * 1000;

// The permission each event needs (docs/plugin-protocol.md section 6).
const QHash<QString, QString> &eventPermissions() {
    static const QHash<QString, QString> e{{"chat.opened", "chat.read"},   {"chat.message", "chat.read"},
                                           {"chat.turn_done", "chat.read"}, {"chat.tool_call", "chat.read"},
                                           {"run.finished", "chat.read"},   {"file.attached", "files"},
                                           {"workspace.changed", "workspace"}, {"app.quitting", ""}};
    return e;
}

QJsonObject error(int code, const QString &message, const QJsonObject &data = {}) {
    QJsonObject e{{"code", code}, {"message", message}};
    if (!data.isEmpty())
        e["data"] = data;
    return e;
}

QString expand(QString s, const plugins::Plugin &p) {
    s.replace(QLatin1String("${PLUGIN_DIR}"), p.dir);
    s.replace(QLatin1String("${PLUGIN_DATA}"), plugins::dataFolder(p.m.id));
    s.replace(QLatin1String("${HOME}"), QDir::homePath());
    return s;
}

// A chat's id is its saved session's folder name: letters, digits, - and _ only.
bool validChat(const QString &chat) {
    static const QRegularExpression re(QStringLiteral("^[A-Za-z0-9_-]{1,80}$"));
    return re.match(chat).hasMatch() && QFileInfo(history::rootDir() + '/' + chat).isDir();
}

// `rel` inside the workspace `ws`, or "" if it would leave it (.., an absolute path, a link out).
QString inside(const QString &ws, const QString &rel, bool forWriting) {
    if (rel.isEmpty() || QDir::isAbsolutePath(rel) || rel.contains(QChar(0)))
        return {};
    const QString root = QFileInfo(ws).canonicalFilePath();
    if (root.isEmpty())
        return {};
    const QString clean = QDir::cleanPath(root + '/' + rel);
    if (clean != root && !clean.startsWith(root + '/'))
        return {};
    // What it really is: a link in the workspace can point out of it. For a file to be written,
    // the nearest folder above it that exists (the rest is made inside that).
    QString real;
    if (QFileInfo::exists(clean)) {
        real = QFileInfo(clean).canonicalFilePath();
    } else if (forWriting) {
        QString up = QFileInfo(clean).absolutePath();
        while (!QFileInfo::exists(up) && up.size() > root.size())
            up = QFileInfo(up).absolutePath();
        real = QFileInfo(up).canonicalFilePath();
    }
    if (real.isEmpty() || (real != root && !real.startsWith(root + '/')))
        return {};
    return clean;
}

// The text of one saved message (its content, a string or OpenAI-style parts).
QString messageText(const QJsonValue &content) {
    if (content.isString())
        return content.toString();
    QStringList parts;
    for (const QJsonValue &p : content.toArray())
        if (p["type"].toString() == QLatin1String("text"))
            parts << p["text"].toString();
    return parts.join('\n');
}
} // namespace

PluginHost &PluginHost::instance() {
    static PluginHost *host = new PluginHost(qApp);
    return *host;
}

PluginHost::PluginHost(QObject *parent) : QObject(parent) {}

// ---- starting and stopping ---------------------------------------------------------------------

void PluginHost::sync() {
    QHash<QString, plugins::Plugin> wanted;
    for (const plugins::Plugin &p : plugins::usable())
        if (p.m.hasProgram())
            wanted.insert(p.m.id, p);
    for (const QString &id : m_programs.keys()) {
        const Program &prog = m_programs[id];
        const bool keep = wanted.contains(id) && wanted[id].dir == prog.plugin.dir &&
                          wanted[id].m.version == prog.plugin.m.version && wanted[id].granted == prog.plugin.granted;
        if (!keep) {
            stop(id, QString());
            if (QTimer *restart = m_programs[id].restart)
                restart->deleteLater();
            m_programs.remove(id);
            emit statusChanged(id);
        }
    }
    for (auto it = wanted.cbegin(); it != wanted.cend(); ++it)
        if (!m_programs.contains(it.key())) {
            m_programs[it.key()].plugin = it.value();
            start(it.key());
        }
}

void PluginHost::start(const QString &id) {
    Program &prog = m_programs[id];
    prog.problem.clear();
    prog.ready = false;
    prog.stopping = false;
    prog.buffer.clear();
    // Its files in full, now (pinning), not as remembered: it is about to run.
    plugins::Plugin p;
    bool found = false;
    for (const plugins::Plugin &q : plugins::all(true))
        if (q.m.id == id) {
            p = q;
            found = true;
        }
    if (!found || !p.usable() || !p.m.hasProgram()) {
        prog.problem = found && !p.problem.isEmpty() ? p.problem : QStringLiteral("it is off or gone");
        emit statusChanged(id);
        return;
    }
    prog.plugin = p;
    const QString data = plugins::dataFolder(id);
    QDir().mkpath(data + QStringLiteral("/tmp"));
    QString command = expand(p.m.program.value("command").toString(), p);
    QStringList args;
    for (const QJsonValue &a : p.m.program.value("args").toArray())
        args << expand(a.toString(), p);
    QProcessEnvironment env;
    env.insert("PATH", "/usr/bin:/bin:/usr/sbin:/sbin:/opt/homebrew/bin:/usr/local/bin");
    env.insert("HOME", QDir::homePath());
    env.insert("LANG", "en_US.UTF-8");
    env.insert("TMPDIR", data + QStringLiteral("/tmp"));
    env.insert("AICONSOLE_PLUGIN_ID", id);
    env.insert("AICONSOLE_PLUGIN_DIR", p.dir);
    env.insert("AICONSOLE_PLUGIN_DATA", data);
    env.insert("AICONSOLE_API", p.m.api);
    if (command == QLatin1String("python3")) {
        command = commands::pythonProgram();
        env.insert("PYTHONPATH", plugins::sdkDir());
        env.insert("PYTHONUNBUFFERED", "1");
        env.insert("PYTHONDONTWRITEBYTECODE", "1");
    } else if (!QDir::isAbsolutePath(command)) {
        command = QDir::cleanPath(p.dir + '/' + command);
        if (!command.startsWith(p.dir + '/')) {
            prog.problem = QStringLiteral("its program is outside its folder");
            emit statusChanged(id);
            return;
        }
    }
    auto *process = new QProcess(this);
    prog.process = process;
    process->setProgram(command);
    process->setArguments(args);
    process->setWorkingDirectory(p.dir);
    process->setProcessEnvironment(env);
    connect(process, &QProcess::readyReadStandardOutput, this, [this, id] { onOutput(id); });
    connect(process, &QProcess::readyReadStandardError, this, [this, id, process] {
        log(id, process->readAllStandardError());
    });
    connect(process, &QProcess::finished, this, [this, id, process] {
        if (m_programs.contains(id) && m_programs[id].process == process)
            onFinished(id);
        process->deleteLater();
    });
    connect(process, &QProcess::errorOccurred, this, [this, id, process](QProcess::ProcessError e) {
        if (e == QProcess::FailedToStart && m_programs.contains(id) && m_programs[id].process == process) {
            log(id, QStringLiteral("[app] could not start %1: %2\n").arg(process->program(), process->errorString()).toUtf8());
            onFinished(id);
            process->deleteLater();
        }
    });
    log(id, QStringLiteral("[app] starting %1 %2\n").arg(command, args.join(' ')).toUtf8());
    process->start();

    QJsonObject kinds, widgets;
    for (auto it = plugins::kinds().cbegin(); it != plugins::kinds().cend(); ++it)
        kinds[it.key()] = QJsonArray{it.value()};
    for (const char *w : {"column", "row", "text", "code", "hex", "list", "table", "tree", "button", "form",
                          "separator", "link"})
        widgets[QLatin1String(w)] = 1;
    QJsonArray events;
    for (auto it = eventPermissions().cbegin(); it != eventPermissions().cend(); ++it)
        events.append(it.key());
    const QJsonObject params{{"app", plugins::appVersion()},
                             {"api", QJsonArray::fromStringList(plugins::apis())},
                             {"kinds", kinds},
                             {"widgets", widgets},
                             {"events", events},
                             {"permissions", p.granted},
                             {"plugin", QJsonObject{{"id", id}, {"dir", p.dir}, {"data", data}}},
                             {"settings", plugins::settingsOf(p)}};
    send(id, QStringLiteral("initialize"), params, [this, id](const QJsonValue &result, const QJsonObject &err) {
        if (!m_programs.contains(id))
            return;
        Program &prog = m_programs[id];
        const QJsonObject r = result.toObject();
        QString why;
        if (!err.isEmpty())
            why = QStringLiteral("it didn't answer initialize: %1").arg(err["message"].toString());
        else if (!plugins::apis().contains(r["api"].toString()))
            why = QStringLiteral("it chose plugin API %1, which this app doesn't have").arg(r["api"].toString());
        QStringList subscribed;
        for (const QJsonValue &e : r["events"].toArray()) {
            const QString name = e.toString();
            if (!why.isEmpty())
                break;
            if (!eventPermissions().contains(name))
                why = QStringLiteral("it asked for the event %1, which this app doesn't have").arg(name);
            else if (const QString need = eventPermissions().value(name);
                     !need.isEmpty() && !plugins::allowed(prog.plugin, need))
                why = QStringLiteral("it asked for the event %1, which needs %2: you didn't allow it that")
                          .arg(name, need);
            else
                subscribed << name;
        }
        if (!why.isEmpty()) {
            log(id, ("[app] " + why + '\n').toUtf8());
            stop(id, why);
            return;
        }
        prog.events = subscribed;
        prog.ready = true;
        log(id, QStringLiteral("[app] ready (API %1; events: %2)\n")
                    .arg(r["api"].toString(), subscribed.isEmpty() ? QStringLiteral("none") : subscribed.join(", "))
                    .toUtf8());
        const auto queued = prog.queued;
        prog.queued.clear();
        for (const Program::Queued &q : queued)
            send(id, q.method, q.params, q.reply, q.timeoutMs);
        emit statusChanged(id);
    }, kTimeoutMs);
    emit statusChanged(id);
}

void PluginHost::stop(const QString &id, const QString &why) {
    if (!m_programs.contains(id))
        return;
    Program &prog = m_programs[id];
    prog.stopping = true;
    prog.ready = false;
    prog.problem = why;
    if (prog.restart)
        prog.restart->stop();
    // What still waits for an answer gets one now.
    const auto pending = prog.pending;
    prog.pending.clear();
    for (const Pending &w : pending) {
        if (w.timer)
            w.timer->deleteLater();
        if (w.reply)
            w.reply({}, error(-32603, QStringLiteral("the plugin's program stopped")));
    }
    for (const Program::Queued &q : prog.queued)
        if (q.reply)
            q.reply({}, error(-32603, QStringLiteral("the plugin's program isn't running")));
    prog.queued.clear();
    QProcess *process = prog.process;
    if (process && process->state() != QProcess::NotRunning) {
        log(id, QStringLiteral("[app] stopping%1\n").arg(why.isEmpty() ? QString() : QStringLiteral(": ") + why).toUtf8());
        process->write(QJsonDocument(QJsonObject{{"jsonrpc", "2.0"}, {"id", -1}, {"method", "shutdown"}})
                           .toJson(QJsonDocument::Compact) + '\n');
        process->closeWriteChannel();
        QPointer<QProcess> guard(process);
        QTimer::singleShot(3000, this, [guard] {
            if (guard && guard->state() != QProcess::NotRunning)
                guard->kill();
        });
    }
    emit statusChanged(id);
}

void PluginHost::stopAll() {
    event(QStringLiteral("app.quitting"), QString(), {});
    for (const QString &id : m_programs.keys())
        stop(id, QStringLiteral("the app is quitting"));
    // The app is going: wait for them here rather than leave them behind.
    for (Program &prog : m_programs)
        if (prog.process && !prog.process->waitForFinished(3000))
            prog.process->kill();
}

void PluginHost::onFinished(const QString &id) {
    Program &prog = m_programs[id];
    const int code = prog.process ? prog.process->exitCode() : -1;
    prog.process = nullptr;
    if (prog.stopping) {
        log(id, "[app] stopped\n");
        emit statusChanged(id);
        return;
    }
    // A crash: answer what waited, and start it again after a wait that grows.
    const auto pending = prog.pending;
    prog.pending.clear();
    for (const Pending &w : pending) {
        if (w.timer)
            w.timer->deleteLater();
        if (w.reply)
            w.reply({}, error(-32603, QStringLiteral("the plugin's program stopped")));
    }
    prog.ready = false;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    prog.crashes << now;
    while (!prog.crashes.isEmpty() && now - prog.crashes.first() > kCrashWindowMs)
        prog.crashes.removeFirst();
    log(id, QStringLiteral("[app] it stopped by itself (exit code %1)\n").arg(code).toUtf8());
    if (prog.crashes.size() >= kCrashes) {
        prog.problem = QStringLiteral("its program stopped by itself %1 times in 10 minutes: see its log").arg(kCrashes);
        emit statusChanged(id);
        return;
    }
    prog.problem = QStringLiteral("its program stopped by itself; starting it again");
    if (!prog.restart) {
        prog.restart = new QTimer(this);
        prog.restart->setSingleShot(true);
        connect(prog.restart, &QTimer::timeout, this, [this, id] {
            if (m_programs.contains(id) && !m_programs[id].process)
                start(id);
        });
    }
    prog.restart->start(1000 << (prog.crashes.size() - 1));    // 1, 2, 4, 8 s
    emit statusChanged(id);
}

bool PluginHost::running(const QString &plugin) const {
    return m_programs.contains(plugin) && m_programs[plugin].ready;
}

bool PluginHost::wants(const QString &event) const {
    for (const Program &prog : m_programs)
        if (prog.ready && prog.events.contains(event))
            return true;
    return false;
}

QString PluginHost::status(const QString &plugin) const {
    if (!m_programs.contains(plugin))
        return QStringLiteral("not running");
    const Program &prog = m_programs[plugin];
    if (prog.ready)
        return QStringLiteral("running");
    if (prog.process)
        return QStringLiteral("starting");
    return prog.problem.isEmpty() ? QStringLiteral("not running") : QStringLiteral("not running: ") + prog.problem;
}

QString PluginHost::logPath(const QString &plugin) const { return plugins::dataFolder(plugin) + QStringLiteral("/log"); }

void PluginHost::log(const QString &id, const QByteArray &text) {
    if (text.isEmpty())
        return;
    const QString path = logPath(id);
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    if (f.size() > kMaxLog) {
        // Keep the newer half.
        if (f.open(QIODevice::ReadOnly)) {
            const QByteArray keep = f.readAll().right(kMaxLog / 2);
            f.close();
            QSaveFile out(path);
            if (out.open(QIODevice::WriteOnly)) {
                out.write(keep);
                out.commit();
            }
        }
    }
    if (f.open(QIODevice::Append))
        f.write(text);
}

// ---- messages ----------------------------------------------------------------------------------

void PluginHost::write(const QString &id, const QJsonObject &message) {
    Program &prog = m_programs[id];
    // (While it is still starting, QProcess keeps what is written until it runs.)
    if (prog.process && prog.process->state() != QProcess::NotRunning)
        prog.process->write(QJsonDocument(message).toJson(QJsonDocument::Compact) + '\n');
}

void PluginHost::send(const QString &id, const QString &method, const QJsonObject &params, Reply reply,
                      int timeoutMs) {
    Program &prog = m_programs[id];
    const qint64 rid = prog.nextId++;
    Pending w;
    w.reply = std::move(reply);
    w.timer = new QTimer(this);
    w.timer->setSingleShot(true);
    connect(w.timer, &QTimer::timeout, this, [this, id, rid, method] {
        if (!m_programs.contains(id) || !m_programs[id].pending.contains(rid))
            return;
        Pending late = m_programs[id].pending.take(rid);
        late.timer->deleteLater();
        log(id, QStringLiteral("[app] no answer to %1 in time\n").arg(method).toUtf8());
        if (late.reply)
            late.reply({}, error(-32603, QStringLiteral("the plugin didn't answer %1 in time").arg(method)));
    });
    w.timer->start(timeoutMs > 0 ? timeoutMs : kTimeoutMs);
    prog.pending.insert(rid, w);
    write(id, QJsonObject{{"jsonrpc", "2.0"}, {"id", rid}, {"method", method}, {"params", params}});
}

void PluginHost::call(const QString &plugin, const QString &method, const QJsonObject &params, Reply reply,
                      int timeoutMs) {
    if (!m_programs.contains(plugin) || (!m_programs[plugin].process && !m_programs[plugin].ready)) {
        if (reply)
            reply({}, error(-32603, QStringLiteral("the plugin's program isn't running")));
        return;
    }
    Program &prog = m_programs[plugin];
    if (!prog.ready) {
        prog.queued << Program::Queued{method, params, std::move(reply), timeoutMs};
        return;
    }
    send(plugin, method, params, std::move(reply), timeoutMs);
}

void PluginHost::notify(const QString &plugin, const QString &method, const QJsonObject &params) {
    if (running(plugin))
        write(plugin, QJsonObject{{"jsonrpc", "2.0"}, {"method", method}, {"params", params}});
}

void PluginHost::event(const QString &name, const QString &chat, const QJsonObject &data) {
    for (auto it = m_programs.begin(); it != m_programs.end(); ++it)
        if (it->ready && it->events.contains(name))
            write(it.key(), QJsonObject{{"jsonrpc", "2.0"},
                                        {"method", "event"},
                                        {"params", QJsonObject{{"name", name}, {"chat", chat}, {"data", data}}}});
}

void PluginHost::onOutput(const QString &id) {
    Program &prog = m_programs[id];
    if (!prog.process)
        return;
    prog.buffer += prog.process->readAllStandardOutput();
    qsizetype nl;
    while ((nl = prog.buffer.indexOf('\n')) >= 0) {
        const QByteArray line = prog.buffer.left(nl).trimmed();
        prog.buffer.remove(0, nl + 1);
        if (line.isEmpty())
            continue;
        QJsonParseError pe;
        const QJsonDocument doc = QJsonDocument::fromJson(line, &pe);
        if (!doc.isObject() || doc.object().value("jsonrpc").toString() != QLatin1String("2.0")) {
            log(id, "[app] not a JSON-RPC message, ignored: " + line.left(300) + '\n');
            continue;
        }
        handle(id, doc.object());
        if (!m_programs.contains(id) || !m_programs[id].process)
            return;                              // handling it stopped the program
    }
    if (prog.buffer.size() > kMaxLine) {
        prog.buffer.clear();
        stop(id, QStringLiteral("it sent a line longer than 8 MB"));
    }
}

void PluginHost::handle(const QString &id, const QJsonObject &message) {
    if (message.contains("method")) {
        if (message.contains("id")) {
            request(id, message);
        } else if (message["method"].toString() == QLatin1String("log")) {
            const QJsonObject p = message["params"].toObject();
            log(id, QStringLiteral("[%1] %2\n").arg(p["level"].toString("info"), p["text"].toString().left(4000)).toUtf8());
        }
        return;                                   // other notifications: none the app takes
    }
    const qint64 rid = message["id"].toVariant().toLongLong();
    Program &prog = m_programs[id];
    if (!prog.pending.contains(rid))
        return;                                   // late, or not ours
    Pending w = prog.pending.take(rid);
    if (w.timer)
        w.timer->deleteLater();
    if (w.reply)
        w.reply(message["result"], message["error"].toObject());
}

void PluginHost::respond(const QString &id, const QJsonValue &requestId, const QJsonValue &result) {
    write(id, QJsonObject{{"jsonrpc", "2.0"}, {"id", requestId}, {"result", result}});
}

void PluginHost::fail(const QString &id, const QJsonValue &requestId, int code, const QString &message,
                      const QJsonObject &data) {
    write(id, QJsonObject{{"jsonrpc", "2.0"}, {"id", requestId}, {"error", error(code, message, data)}});
}

bool PluginHost::ask(const QString &title, const QString &text) {
    if (m_ask)
        return m_ask(title, text);
    return QMessageBox::question(QApplication::activeWindow(), title, text) == QMessageBox::Yes;
}

QString PluginHost::chatWorkspace(const QString &chat) const {
    if (!validChat(chat))
        return {};
    return commands::codeRunnerPaths(history::rootDir() + '/' + chat + QStringLiteral("/messages.json")).workspace;
}

// ---- what a program asks of the app -------------------------------------------------------------

void PluginHost::request(const QString &id, const QJsonObject &message) {
    const QJsonValue rid = message["id"];
    const QString method = message["method"].toString();
    const QJsonObject params = message["params"].toObject();
    const plugins::Plugin &p = m_programs[id].plugin;
    const QString name = p.m.name;
    const auto needs = [&](const QString &permission) {
        if (plugins::allowed(p, permission))
            return true;
        fail(id, rid, -32001, QStringLiteral("not allowed: %1 needs the %2 permission").arg(method, permission),
             QJsonObject{{"permission", permission}});
        return false;
    };
    const QString chat = params["chat"].toString();
    const auto chatOk = [&] {
        if (validChat(chat))
            return true;
        fail(id, rid, -32003, QStringLiteral("no chat %1").arg(chat));
        return false;
    };

    if (method == QLatin1String("ui/notify")) {
        emit notified(id, params["title"].toString().left(60), params["text"].toString().left(300));
        respond(id, rid, QJsonObject{});
    } else if (method == QLatin1String("panel/update")) {
        const QString panel = params["panel"].toString();
        bool mine = false;
        for (const plugins::Contribution &c : p.m.of("panel"))
            mine = mine || c.id == panel;
        const QJsonObject content = params["content"].toObject();
        if (!mine)
            fail(id, rid, -32003, QStringLiteral("no panel %1").arg(panel));
        else if (QJsonDocument(content).toJson(QJsonDocument::Compact).size() > kMaxPanel)
            fail(id, rid, -32004, QStringLiteral("a panel's content is at most 2 MB"));
        else {
            emit panelUpdated(id, panel, chat.isEmpty() ? QStringLiteral("*") : chat, content);
            respond(id, rid, QJsonObject{});
        }
    } else if (method == QLatin1String("chat/list")) {
        if (!needs("chat.read"))
            return;
        QJsonArray chats;
        const QString open = m_chats ? m_chats->openChat() : QString();
        for (const SessionRecord &r : history::list())
            if (r.chat)
                chats.append(QJsonObject{{"id", r.id}, {"title", r.title}, {"open", r.id == open}});
        respond(id, rid, QJsonObject{{"chats", chats}});
    } else if (method == QLatin1String("chat/messages")) {
        if (!needs("chat.read") || !chatOk())
            return;
        QFile f(history::rootDir() + '/' + chat + QStringLiteral("/messages.json"));
        const QJsonArray all = f.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(f.readAll()).object()["messages"].toArray()
                                                            : QJsonArray{};
        QJsonArray out;
        for (const QJsonValue &m : all) {
            const QString role = m["role"].toString();
            const QString text = messageText(m["content"]);
            if ((role == QLatin1String("user") || role == QLatin1String("assistant")) && !text.trimmed().isEmpty())
                out.append(QJsonObject{{"role", role}, {"text", text}});
        }
        const int last = qBound(1, params["last"].toInt(20), 200);
        while (out.size() > last)
            out.removeFirst();
        respond(id, rid, QJsonObject{{"messages", out}});
    } else if (method == QLatin1String("chat/draft") || method == QLatin1String("chat/note") ||
               method == QLatin1String("chat/send")) {
        if (!needs(method == QLatin1String("chat/send") ? "chat.send" : "chat.write") || !chatOk())
            return;
        const QString text = params["text"].toString().left(20000);
        bool done = false;
        if (m_chats)
            done = method == QLatin1String("chat/draft")  ? m_chats->draft(chat, text)
                   : method == QLatin1String("chat/note") ? m_chats->note(chat, name, text)
                                                          : m_chats->send(chat, name, text);
        if (done)
            respond(id, rid, QJsonObject{});
        else
            fail(id, rid, -32003, QStringLiteral("chat %1 isn't the one open").arg(chat));
    } else if (method.startsWith(QLatin1String("workspace/"))) {
        if (!needs("workspace") || !chatOk())
            return;
        const QString ws = chatWorkspace(chat);
        QDir().mkpath(ws);
        const QString rel = params["path"].toString(QStringLiteral("."));
        const QString path = rel == QLatin1String(".") ? QFileInfo(ws).canonicalFilePath()
                                                       : inside(ws, rel, method == QLatin1String("workspace/write"));
        if (path.isEmpty()) {
            fail(id, rid, -32003, QStringLiteral("%1 is not in the chat's workspace").arg(rel));
            return;
        }
        if (method == QLatin1String("workspace/list")) {
            QJsonArray entries;
            for (const QFileInfo &fi : QDir(path).entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden,
                                                                QDir::DirsFirst | QDir::Name))
                entries.append(QJsonObject{{"name", fi.fileName()}, {"dir", fi.isDir()}, {"size", fi.isDir() ? 0 : fi.size()}});
            respond(id, rid, QJsonObject{{"entries", entries}});
        } else if (method == QLatin1String("workspace/read")) {
            QFile f(path);
            if (!f.open(QIODevice::ReadOnly)) {
                fail(id, rid, -32003, QStringLiteral("can't read %1").arg(rel));
                return;
            }
            const qint64 offset = qMax<qint64>(0, params["offset"].toVariant().toLongLong());
            const qint64 limit = qBound<qint64>(1, params["limit"].toVariant().toLongLong() > 0
                                                       ? params["limit"].toVariant().toLongLong() : kMaxFile, kMaxFile);
            f.seek(offset);
            const QByteArray bytes = f.read(limit);
            QStringDecoder utf8(QStringDecoder::Utf8);
            const QString text = utf8.decode(bytes);
            QJsonObject r{{"size", f.size()}};
            if (!utf8.hasError() && !bytes.contains('\0'))
                r["text"] = text;
            else
                r["base64"] = QString::fromLatin1(bytes.toBase64());
            respond(id, rid, r);
        } else if (method == QLatin1String("workspace/write")) {
            const QByteArray bytes = params.contains("base64") ? QByteArray::fromBase64(params["base64"].toString().toLatin1())
                                                               : params["text"].toString().toUtf8();
            if (bytes.size() > kMaxFile) {
                fail(id, rid, -32004, QStringLiteral("at most 8 MB at a time"));
                return;
            }
            QDir().mkpath(QFileInfo(path).absolutePath());
            QSaveFile f(path);
            if (!f.open(QIODevice::WriteOnly) || f.write(bytes) < 0 || !f.commit()) {
                fail(id, rid, -32603, QStringLiteral("can't write %1: %2").arg(rel, f.errorString()));
                return;
            }
            respond(id, rid, QJsonObject{{"size", bytes.size()}});
        } else {
            fail(id, rid, -32601, QStringLiteral("no method %1").arg(method));
        }
    } else if (method == QLatin1String("app/check") || method == QLatin1String("app/start")) {
        const QString app = params["app"].toString();
        const QJsonObject link = plugins::appPermission(p, app);
        if (link.isEmpty()) {
            fail(id, rid, -32001, QStringLiteral("not allowed: no app permission %1").arg(app),
                 QJsonObject{{"permission", "app"}, {"app", app}});
            return;
        }
        const QString how = link["how"].toString();
        if (method == QLatin1String("app/start")) {
            const QString start = link["start"].toString();
            const QString appName = link["name"].toString(app);
            if (start.isEmpty()) {
                fail(id, rid, -32602, QStringLiteral("%1 has no start command in the plugin's manifest").arg(appName));
                return;
            }
            const bool yes = ask(QStringLiteral("Start %1?").arg(appName),
                                 QStringLiteral("The %1 plugin wants to start %2. It would run:\n\n%3")
                                     .arg(name, appName, start));
            const bool started = yes && QProcess::startDetached(QStringLiteral("/bin/sh"), {QStringLiteral("-c"), start});
            if (!yes)
                fail(id, rid, -32002, QStringLiteral("you said no"));
            else
                respond(id, rid, QJsonObject{{"started", started}});
            return;
        }
        // app/check: can it be reached the way the manifest says?
        if (how.startsWith(QLatin1String("unix:"))) {
            auto *sock = new QLocalSocket(this);
            auto *timer = new QTimer(sock);
            timer->setSingleShot(true);
            const auto answer = [this, id, rid, how, sock, timer](bool up) {
                if (sock->property("answered").toBool())
                    return;
                sock->setProperty("answered", true);
                timer->stop();
                respond(id, rid, QJsonObject{{"up", up}, {"how", how}});
                sock->abort();
                sock->deleteLater();
            };
            connect(sock, &QLocalSocket::connected, this, [answer] { answer(true); });
            connect(sock, &QLocalSocket::errorOccurred, this, [answer] { answer(false); });
            connect(timer, &QTimer::timeout, this, [answer] { answer(false); });
            timer->start(2000);
            sock->connectToServer(expand(how.mid(5), p));
        } else if (const QUrl url(how); url.scheme() == QLatin1String("http") || url.scheme() == QLatin1String("https")) {
            auto *sock = new QTcpSocket(this);
            auto *timer = new QTimer(sock);
            timer->setSingleShot(true);
            const auto answer = [this, id, rid, how, sock, timer](bool up) {
                if (sock->property("answered").toBool())
                    return;
                sock->setProperty("answered", true);
                timer->stop();
                respond(id, rid, QJsonObject{{"up", up}, {"how", how}});
                sock->abort();
                sock->deleteLater();
            };
            connect(sock, &QTcpSocket::connected, this, [answer] { answer(true); });
            connect(sock, &QTcpSocket::errorOccurred, this, [answer] { answer(false); });
            connect(timer, &QTimer::timeout, this, [answer] { answer(false); });
            timer->start(2000);
            sock->connectToHost(url.host(), quint16(url.port(url.scheme() == QLatin1String("https") ? 443 : 80)));
        } else {
            respond(id, rid, QJsonObject{{"up", false}, {"how", how}});   // stdio, ssh: the plugin's to check
        }
    } else if (method == QLatin1String("app/open")) {
        const QString url = params["url"].toString(), path = params["path"].toString();
        QUrl target;
        if (!url.isEmpty() && QUrl(url).scheme() == QLatin1String("https"))
            target = QUrl(url);
        else if (!path.isEmpty() && QDir::isAbsolutePath(path) && QFileInfo::exists(path))
            target = QUrl::fromLocalFile(path);
        if (!target.isValid() || target.isEmpty()) {
            fail(id, rid, -32602, QStringLiteral("app/open takes an https url or an existing path"));
            return;
        }
        const bool yes = ask(QStringLiteral("Open this?"), QStringLiteral("The %1 plugin wants to open:\n\n%2")
                                                               .arg(name, target.toDisplayString()));
        if (!yes)
            fail(id, rid, -32002, QStringLiteral("you said no"));
        else
            respond(id, rid, QJsonObject{{"opened", QDesktopServices::openUrl(target)}});
    } else {
        fail(id, rid, -32601, QStringLiteral("no method %1").arg(method));
    }
}
