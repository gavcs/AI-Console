#pragma once
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QList>
#include <QMap>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <QString>
#include <QStringList>
#include "Commands.h"
#include "Contributions.h"

// ---------------------------------------------------------------------------
// The user's MCP servers.
//
// Nothing is built in: every server, including ones this project ships a
// preset for, lives in mcp_servers.json in the app's data folder and is added,
// edited and removed in the app (ServerDialog). The file uses the same
// "mcpServers" layout as other MCP clients, so a snippet from a server's README
// can be pasted in as is:
//
//   { "mcpServers": {
//       "files":  { "command": "python3", "args": ["${APP_PYTHON}/mcp_files.py"] },
//       "search": { "type": "http", "url": "https://example.com/mcp",
//                   "headers": { "Authorization": "Bearer ..." } } } }
//
// Two optional additions of this app, per server:
//
//   "service":   the server needs a background service running first (on this
//                Mac, or on another machine reached over ssh). Gives the row a
//                status light and a Start button.
//   "locations": the same tool can run in more than one place; the launch
//                screen then offers a dropdown. Each entry is a server entry
//                of its own (command/url, service) plus "id" and "label".
//
// Values may use ${HOME}, ${APP_PYTHON} (this project's python/ folder),
// ${SERVICE_PORT} and ${SERVICE_URL} (where the location's service is reached
// on this Mac).
// ---------------------------------------------------------------------------

struct ServiceConfig {
    bool    enabled = false;
    QString host;           // ssh destination the service runs on; empty = this Mac
    int     port = 0;       // port it listens on, on that machine (loopback)
    int     localPort = 0;  // remote only: port on this Mac forwarded to it (0 = same as port)
    QString start;          // shell command that starts it there (empty = never start it, only watch)
    QString healthPath;     // HTTP path used to check it is up (empty = "/")
    QString infoPath;       // HTTP path describing it; printed in the log (optional)
    QString logFile;        // its own log file there; new lines are copied to the log (optional)
    QString hint;           // shown if it has not come up after a minute (optional)

    int macPort() const { return (!host.isEmpty() && localPort > 0) ? localPort : port; }
};

struct LocationConfig {
    QString     id;                       // "local" / "remote" / ...: saved in settings
    QString     label;                    // dropdown text
    QString     transport = QStringLiteral("stdio");   // "stdio" | "http" | "sse"
    QString     command;                  // stdio
    QStringList args;
    QString     cwd;
    QMap<QString, QString> env;
    QString     url;                      // http / sse
    QMap<QString, QString> headers;
    ServiceConfig service;
};

struct ServerConfig {
    QString               name;
    QString               description;
    QList<LocationConfig> locations;      // at least one
};

namespace mcp {

inline QString configPath() {
    return paths::dataDir() + QStringLiteral("/mcp_servers.json");
}

// Ready-made entries shipped with the project (presets/*.json, contrib::presetDirs()), offered
// in the Add dialog. They are starting points to edit, not servers the app has.

inline bool validName(const QString &name) {
    static const QRegularExpression re(QStringLiteral("^[A-Za-z0-9_-]{1,32}$"));
    return re.match(name).hasMatch();
}

// ---- JSON -> config --------------------------------------------------------
inline QMap<QString, QString> stringMap(const QJsonValue &v) {
    QMap<QString, QString> m;
    const QJsonObject o = v.toObject();
    for (auto it = o.begin(); it != o.end(); ++it)
        m.insert(it.key(), it.value().isString() ? it.value().toString() : it.value().toVariant().toString());
    return m;
}

inline QJsonObject stringMapJson(const QMap<QString, QString> &m) {
    QJsonObject o;
    for (auto it = m.begin(); it != m.end(); ++it)
        o.insert(it.key(), it.value());
    return o;
}

inline ServiceConfig serviceFromJson(const QJsonObject &o) {
    ServiceConfig s;
    s.enabled    = !o.isEmpty();
    s.host       = o["host"].toString();
    s.port       = o["port"].toInt();
    s.localPort  = o["localPort"].toInt();
    s.start      = o["start"].toString();
    s.healthPath = o["healthPath"].toString();
    s.infoPath   = o["infoPath"].toString();
    s.logFile    = o["logFile"].toString();
    s.hint       = o["hint"].toString();
    return s;
}

inline LocationConfig locationFromJson(const QJsonObject &o) {
    LocationConfig l;
    l.id    = o["id"].toString();
    l.label = o["label"].toString();
    // Other clients write "type" or "transport", and spell streamable HTTP several ways.
    QString t = (o.contains("type") ? o["type"] : o["transport"]).toString().toLower();
    if (t.isEmpty())
        t = o.contains("url") ? QStringLiteral("http") : QStringLiteral("stdio");
    if (t == "streamable-http" || t == "streamablehttp" || t == "streamable_http")
        t = QStringLiteral("http");
    l.transport = t;
    l.command   = o["command"].toString();
    for (const QJsonValue &a : o["args"].toArray())
        l.args << (a.isString() ? a.toString() : a.toVariant().toString());
    l.cwd     = o["cwd"].toString();
    l.env     = stringMap(o["env"]);
    l.url     = o["url"].toString();
    l.headers = stringMap(o["headers"]);
    l.service = serviceFromJson(o["service"].toObject());
    return l;
}

// Fill in id/label where the file left them out, and keep ids unique.
inline void normalize(ServerConfig &s) {
    QStringList used;
    for (LocationConfig &l : s.locations) {
        const bool remote = l.service.enabled && !l.service.host.isEmpty();
        if (l.id.isEmpty())
            l.id = remote ? QStringLiteral("remote") : QStringLiteral("local");
        const QString base = l.id;
        for (int n = 2; used.contains(l.id); ++n)
            l.id = base + QString::number(n);
        used << l.id;
        if (l.label.isEmpty())
            l.label = remote ? QStringLiteral("Remote · ") + l.service.host : QStringLiteral("Local");
    }
}

inline ServerConfig serverFromJson(const QString &name, const QJsonObject &o) {
    ServerConfig s;
    s.name        = name;
    s.description = o["description"].toString();
    if (o["locations"].isArray()) {
        for (const QJsonValue &v : o["locations"].toArray())
            s.locations << locationFromJson(v.toObject());
    }
    if (s.locations.isEmpty())
        s.locations << locationFromJson(o);
    normalize(s);
    return s;
}

// Why a location can't work as written; empty = fine.
inline QString problem(const LocationConfig &l) {
    if (l.transport == "stdio") {
        if (l.command.trimmed().isEmpty()) return QStringLiteral("needs a command");
    } else if (l.transport == "http" || l.transport == "sse") {
        if (l.url.trimmed().isEmpty()) return QStringLiteral("needs a URL");
    } else {
        return QStringLiteral("unknown type \"%1\" (use stdio, http or sse)").arg(l.transport);
    }
    if (l.service.enabled && (l.service.port < 1 || l.service.port > 65535))
        return QStringLiteral("its service needs a port between 1 and 65535");
    return {};
}

// Parse a servers file or a pasted snippet. Accepts {"mcpServers": {...}} and
// a bare {"name": {...}} map. Returns an empty list and sets *error on failure.
inline QList<ServerConfig> parseServers(const QByteArray &json, QString *error) {
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(json, &pe);
    if (!doc.isObject()) {
        *error = pe.error != QJsonParseError::NoError
                     ? QStringLiteral("Not valid JSON: %1 (at character %2)").arg(pe.errorString()).arg(pe.offset)
                     : QStringLiteral("Expected a JSON object like {\"mcpServers\": {\"name\": {...}}}.");
        return {};
    }
    QJsonObject root = doc.object();
    // value(), not []: on an object that can be changed, [] adds the key it was asked for.
    if (root.value("mcpServers").isObject())
        root = root.value("mcpServers").toObject();
    else if (root.contains("command") || root.contains("url")) {
        *error = QStringLiteral("This is a single server without a name. Wrap it: {\"name\": { ... }}.");
        return {};
    }
    QList<ServerConfig> list;
    for (auto it = root.begin(); it != root.end(); ++it) {
        if (!it.value().isObject()) {
            *error = QStringLiteral("\"%1\" is not a server entry (expected an object).").arg(it.key());
            return {};
        }
        if (!validName(it.key())) {
            *error = QStringLiteral("\"%1\" can't be used as a server name: use letters, digits, - and _ (max 32).").arg(it.key());
            return {};
        }
        const ServerConfig s = serverFromJson(it.key(), it.value().toObject());
        for (const LocationConfig &l : s.locations) {
            const QString why = problem(l);
            if (!why.isEmpty()) {
                *error = QStringLiteral("\"%1\"%2 %3.").arg(s.name, s.locations.size() > 1 ? " (" + l.id + ")" : QString(), why);
                return {};
            }
        }
        list << s;
    }
    return list;
}

// ---- config -> JSON --------------------------------------------------------
inline QJsonObject locationToJson(const LocationConfig &l) {
    QJsonObject o;
    if (l.transport == "stdio") {
        o["command"] = l.command;
        if (!l.args.isEmpty()) o["args"] = QJsonArray::fromStringList(l.args);
        if (!l.cwd.isEmpty())  o["cwd"]  = l.cwd;
        if (!l.env.isEmpty())  o["env"]  = stringMapJson(l.env);
    } else {
        o["type"] = l.transport;
        o["url"]  = l.url;
        if (!l.headers.isEmpty()) o["headers"] = stringMapJson(l.headers);
    }
    if (l.service.enabled) {
        const ServiceConfig &s = l.service;
        QJsonObject so{{"port", s.port}};
        if (!s.host.isEmpty())       so["host"]       = s.host;
        if (s.localPort > 0)         so["localPort"]  = s.localPort;
        if (!s.start.isEmpty())      so["start"]      = s.start;
        if (!s.healthPath.isEmpty()) so["healthPath"] = s.healthPath;
        if (!s.infoPath.isEmpty())   so["infoPath"]   = s.infoPath;
        if (!s.logFile.isEmpty())    so["logFile"]    = s.logFile;
        if (!s.hint.isEmpty())       so["hint"]       = s.hint;
        o["service"] = so;
    }
    return o;
}

// A server with one plain location is written exactly as other MCP clients
// write it; "locations" only appears when there is more than one.
inline QJsonObject serverToJson(const ServerConfig &s) {
    QJsonObject o;
    if (s.locations.size() == 1) {
        o = locationToJson(s.locations.first());
        if (s.locations.first().label != QLatin1String("Local") || s.locations.first().service.enabled)
            o["label"] = s.locations.first().label;
    } else {
        QJsonArray locs;
        for (const LocationConfig &l : s.locations) {
            QJsonObject lo = locationToJson(l);
            lo["id"]    = l.id;
            lo["label"] = l.label;
            locs.append(lo);
        }
        o["locations"] = locs;
    }
    if (!s.description.isEmpty())
        o["description"] = s.description;
    return o;
}

inline QByteArray toJson(const QList<ServerConfig> &servers) {
    QJsonObject map;
    for (const ServerConfig &s : servers)
        map.insert(s.name, serverToJson(s));
    return QJsonDocument(QJsonObject{{"mcpServers", map}}).toJson(QJsonDocument::Indented);
}

// ---- file ------------------------------------------------------------------
inline QList<ServerConfig> load(QString *error = nullptr) {
    QFile f(configPath());
    if (!f.exists())
        return {};                      // first run: no servers yet
    QString err;
    QList<ServerConfig> list;
    if (!f.open(QIODevice::ReadOnly))
        err = f.errorString();
    else
        list = parseServers(f.readAll(), &err);
    if (error)
        *error = err;
    return list;
}

inline bool save(const QList<ServerConfig> &servers, QString *error) {
    QSaveFile f(configPath());          // write-then-rename: a failed save keeps the old file
    if (!f.open(QIODevice::WriteOnly) || f.write(toJson(servers)) < 0 || !f.commit()) {
        *error = f.errorString();
        return false;
    }
    return true;
}

inline QList<ServerConfig> presets() {
    QList<ServerConfig> list;
    for (const QString &folder : contrib::presetDirs()) {
        const QDir dir(folder);
        for (const QString &name : dir.entryList({QStringLiteral("*.json")}, QDir::Files, QDir::Name)) {
            QFile f(dir.filePath(name));
            QString err;
            if (f.open(QIODevice::ReadOnly))
                list << parseServers(f.readAll(), &err);
        }
    }
    for (const QByteArray &text : contrib::pluginPresets()) {      // the plugins' that are on
        QString err;
        list << parseServers(text, &err);
    }
    return list;
}

// ---- servers that need a plugin -------------------------------------------------
// The plugin a saved server's location needs: one whose command, arguments, folder or
// environment name ${PLUGIN:<id>} or ${PLUGIN_DATA:<id>} (a server made from the plugin's
// preset), or the Ghidra bridge's old path (the Reverse engineering plugin's now). "" if none.
inline QString pluginNeeded(const LocationConfig &l) {
    static const QRegularExpression var(QStringLiteral("\\$\\{PLUGIN(?:_DATA)?:([a-z0-9.-]+)\\}"));
    QStringList texts{l.command, l.cwd};
    texts << l.args << l.env.values();
    for (const QString &t : texts) {
        if (const QRegularExpressionMatch m = var.match(t); m.hasMatch())
            return m.captured(1);
        if (t.endsWith(QLatin1String("${APP_PYTHON}/ghidra_bridge.py")))
            return QStringLiteral("gavcs.reverse-engineering");
    }
    return {};
}

// Why that plugin can't serve it now ("" if it can, or none is needed): not installed, off, a
// problem (a changed file ...).
inline QString pluginMissing(const QString &id, QString *name = nullptr) {
    plugins::Plugin p;
    const bool found = !id.isEmpty() && plugins::find(id, &p);
    if (name)
        *name = found && !p.m.name.isEmpty() ? p.m.name
                : id == QLatin1String("gavcs.reverse-engineering") ? QStringLiteral("Reverse engineering") : id;
    if (id.isEmpty())
        return {};
    if (!found)
        return QStringLiteral("not installed");
    if (!p.problem.isEmpty())
        return QStringLiteral("can't be used: ") + p.problem;
    return p.on ? QString() : QStringLiteral("turned off");
}

// ---- config -> what the app runs -------------------------------------------
inline QString expand(QString s, const LocationConfig &l) {
    if (s.startsWith(QLatin1String("~/")))
        s = QDir::homePath() + s.mid(1);
    s.replace(QLatin1String("${HOME}"), QDir::homePath());
    s.replace(QLatin1String("${APP_PYTHON}"), commands::pythonDir());
    // A server made from a plugin's preset: the plugin's folder and its storage, wherever they are.
    static const QRegularExpression pluginVar(QStringLiteral("\\$\\{PLUGIN(_DATA)?:([a-z0-9.-]+)\\}"));
    for (QRegularExpressionMatch m = pluginVar.match(s); m.hasMatch(); m = pluginVar.match(s)) {
        const QString id = m.captured(2);
        s.replace(m.capturedStart(), m.capturedLength(),
                  m.captured(1).isEmpty() ? plugins::folderOf(id) : plugins::dataFolder(id));
    }
    if (l.service.enabled) {
        s.replace(QLatin1String("${SERVICE_PORT}"), QString::number(l.service.macPort()));
        s.replace(QLatin1String("${SERVICE_URL}"), QStringLiteral("http://127.0.0.1:%1").arg(l.service.macPort()));
    }
    return s;
}

inline McpTool toTool(const ServerConfig &s) {
    McpTool tool;
    tool.name        = s.name;
    tool.description = s.description;
    for (const LocationConfig &l : s.locations) {
        ToolLocation loc;
        loc.id    = l.id;
        loc.label = l.label;

        QJsonObject entry{{"name", s.name}, {"transport", l.transport}};
        if (l.transport == "stdio") {
            QJsonArray args;
            for (const QString &a : l.args)
                args.append(expand(a, l));
            QMap<QString, QString> env;
            for (auto it = l.env.begin(); it != l.env.end(); ++it)
                env.insert(it.key(), expand(it.value(), l));
            entry["command"] = expand(l.command, l);
            entry["args"]    = args;
            entry["env"]     = stringMapJson(env);
            if (!l.cwd.isEmpty())
                entry["cwd"] = expand(l.cwd, l);
        } else {
            QMap<QString, QString> headers;
            for (auto it = l.headers.begin(); it != l.headers.end(); ++it)
                headers.insert(it.key(), expand(it.value(), l));
            entry["url"]     = expand(l.url, l);
            entry["headers"] = stringMapJson(headers);
        }
        loc.mcpServer = entry;

        if (l.service.enabled) {
            const ServiceConfig &sv = l.service;
            QString path = sv.healthPath.isEmpty() ? QStringLiteral("/") : sv.healthPath;
            if (!path.startsWith('/'))
                path.prepend('/');
            loc.healthUrl = QStringLiteral("http://127.0.0.1:%1%2").arg(sv.macPort()).arg(path);
            commands::ServiceSpec spec;
            spec.name     = s.name;
            spec.port     = sv.port;
            spec.startCmd = sv.start;
            spec.infoPath = sv.infoPath;
            spec.logFile  = sv.logFile;
            spec.hint     = sv.hint;
            if (sv.host.isEmpty()) {
                loc.start = commands::localServiceCommand(spec);
            } else {
                spec.readyNote = QStringLiteral("reachable from this Mac at 127.0.0.1:%1 for as long as this stays running")
                                     .arg(sv.macPort());
                loc.start = commands::remoteServiceCommand(sv.host, sv.macPort(), spec);
            }
        }
        tool.locations << loc;
    }
    return tool;
}

} // namespace mcp

namespace commands {

// ---- the current server list ----------------------------------------------
struct ServerState {
    QList<ServerConfig> servers;    // as in mcp_servers.json
    QList<McpTool>      tools;      // the same, turned into what the app runs
    QString             loadError;  // why the file could not be read, if it couldn't
    bool                loaded = false;
};

inline ServerState &serverState() {
    static ServerState st;
    if (!st.loaded) {
        st.loaded  = true;
        st.servers = mcp::load(&st.loadError);
        for (const ServerConfig &s : st.servers)
            st.tools << mcp::toTool(s);
    }
    return st;
}

inline const QList<ServerConfig> &servers() { return serverState().servers; }
inline const QList<McpTool> &allTools()     { return serverState().tools; }

// Replace the server list and write it to disk. Pointers from findTool() are
// invalid afterwards.
inline bool setServers(const QList<ServerConfig> &list, QString *error) {
    if (!mcp::save(list, error))
        return false;
    ServerState &st = serverState();
    st.servers = list;
    st.tools.clear();
    st.loadError.clear();
    for (const ServerConfig &s : list)
        st.tools << mcp::toTool(s);
    return true;
}

inline const McpTool *findTool(const QString &name) {
    for (const McpTool &t : allTools())
        if (t.name == name)
            return &t;
    return nullptr;
}

// ---- session config for agent.py -----------------------------------------
// Writes the JSON agent.py reads and returns its path. `historyPath` (chats
// only) is where the backend keeps the conversation: see History.h.
// `waitForServer`: the model server was just (re)started, so the first message
// should wait for it to answer instead of failing.
// The delegate MCP server (python/mcp_delegate.py) for a session with
// workers: its config file (with the workers' API keys, so readable by you
// only) and the server entry for the session. Workers get the same MCP
// servers as the session's own model.
// What a worker is suited to, for the main model to share out work by: from
// the Claude model's tier, or the size in a model's name ("Qwen3.5-9B" is 9B).
// Empty when there is nothing sound to say.
inline QString workerHint(const ProviderConfig &p, const QString &model) {
    if (p.isCodex())
        return QStringLiteral("OpenAI Codex on your ChatGPT plan: coding and reasoning (%1)")
            .arg(codex::name(model).isEmpty() ? (model.isEmpty() ? QStringLiteral("its default model") : model)
                                              : codex::name(model));
    if (p.isClaudeCode()) {
        if (model.contains(QLatin1String("opus")))
            return QStringLiteral("the most capable: hard reasoning, design, large or subtle tasks");
        if (model.contains(QLatin1String("sonnet")))
            return QStringLiteral("strong and quick: most coding, analysis and writing");
        if (model.contains(QLatin1String("haiku")))
            return QStringLiteral("fast and light: simple, well-defined tasks");
        return {};
    }
    double billions = 0;
    static const QRegularExpression size(QStringLiteral("(\\d+(?:\\.\\d+)?)[bB](?![a-zA-Z])"));
    for (auto it = size.globalMatch(model.section('/', -1)); it.hasNext();)
        billions = it.next().captured(1).toDouble();
    const QString b = QString::number(billions);
    if (isLocal(p)) {
        if (billions > 0 && billions <= 15)
            return QStringLiteral("a small model (%1B) on this Mac, slower and less capable than a cloud model: "
                                  "small, simple, self-contained tasks").arg(b);
        if (billions > 0)
            return QStringLiteral("a %1B model on this Mac: routine work that does not need the strongest model").arg(b);
        return QStringLiteral("a model on this Mac: routine, self-contained tasks");
    }
    if (billions > 0 && billions <= 15)
        return QStringLiteral("a small model (%1B): simple, well-defined tasks").arg(b);
    return {};
}

// The delegate server's status file (its workers and their jobs, for the chat's panel).
inline QString delegateStatusPath(bool chat) {
    return paths::dataDir() + (chat ? "/delegate_jobs.json" : "/script_delegate_jobs.json");
}

inline QJsonObject delegateServer(const LaunchConfig &c, const QJsonArray &servers) {
    QJsonArray workers;
    QStringList names;
    for (const WorkerChoice &w : c.workers) {
        const ProviderConfig *p = settings::findProvider(w.provider);
        if (!p || w.model.isEmpty())
            continue;
        QString name = w.model.section('/', -1);
        if (names.contains(name))
            name = p->id + '/' + name;
        names << name;
        if (p->isCodex()) {        // OpenAI Codex on the user's ChatGPT login: one `codex exec` per task
            const QString shown = codex::name(w.model).isEmpty() ? w.model : codex::name(w.model);
            workers.append(QJsonObject{{"name", name},
                                       {"label", QStringLiteral("OpenAI Codex · %1").arg(shown)},
                                       {"kind", "codex"},
                                       {"codex", findCodex()},
                                       {"model", w.model},
                                       {"subagents", w.subagents},
                                       {"hint", workerHint(*p, w.model)},
                                       {"effort", QString()}});
            continue;
        }
        if (p->isClaudeCode()) {   // Claude Code on the user's login: one `claude -p` per task
            const QString shown = claude::name(w.model).isEmpty() ? w.model : claude::name(w.model);
            workers.append(QJsonObject{{"name", name},
                                       {"label", QStringLiteral("Claude Code · %1").arg(shown)},
                                       {"kind", "claude-code"},
                                       {"claude", findClaude()},
                                       {"model", w.model},
                                       {"subagents", w.subagents},
                                       {"hint", workerHint(*p, w.model)},
                                       {"effort", QString()}});
            continue;
        }
        QJsonObject worker{{"name", name},
                           {"label", QStringLiteral("%1 · %2").arg(p->name, w.model)},
                           {"base_url", serverBaseUrl(*p)},
                           {"api_key", p->apiKey},
                           {"model", w.model},
                           {"hint", workerHint(*p, w.model)},
                           {"effort", QString()}};
        // A model server on this Mac answers one request at a time (vllm-mlx
        // answers any other at once, with nothing): its jobs take turns.
        if (isLocal(*p))
            worker["max_parallel"] = 1;
        workers.append(worker);
    }
    const bool chat = c.mode == LaunchConfig::PromptMode::Chat;
    QFile::remove(delegateStatusPath(chat));   // the jobs of an earlier session are not this one's
    if (workers.isEmpty())
        return {};
    const QString path = paths::dataDir() + (chat ? "/delegate.json" : "/script_delegate.json");
    QFile f(path);
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        f.write(QJsonDocument(QJsonObject{{"workers", workers}, {"mcp_servers", servers}, {"max_jobs", 4},
                                          {"status_file", delegateStatusPath(chat)}})
                    .toJson(QJsonDocument::Indented));
    }
    return QJsonObject{{"name", "delegate"},
                       {"transport", "stdio"},
                       {"command", pythonProgram()},
                       {"args", QJsonArray{pythonDir() + "/mcp_delegate.py", "--config", path}}};
}

// The code runner (python/mcp_sandbox.py) of a chat, kept in the chat's folder
// next to its messages: the workspace its runs share, the folder where its
// requests wait for your answer, and the file that says "always for this chat".
// The sandbox can write only the first of them.
// `box` holds what installs put in the chat's sandbox system (python/sandbox.py);
// `systemFile` the Linux system you set for the chat ({"system": id}; none: the model chooses).
struct CodeRunnerPaths {
    QString workspace, approvals, allowFile, box, jobs, systemFile;
};

inline CodeRunnerPaths codeRunnerPaths(const QString &messagesPath) {
    const QString dir = QFileInfo(messagesPath).absolutePath();
    return {dir + "/sandbox", dir + "/approvals", dir + "/sandbox_allow.json", dir + "/box", dir + "/sandbox_jobs",
            dir + "/sandbox_system.json"};
}

// The user's own sandbox systems, and every system a chat's runs can use (Contributions.h).
inline QString userSandboxSystems() { return contrib::userSystemsFile(); }
inline QJsonArray sandboxSystems() { return contrib::systems(); }

inline QJsonObject codeRunnerServer(const QString &messagesPath) {
    const CodeRunnerPaths p = codeRunnerPaths(messagesPath);
    QJsonArray args{pythonDir() + "/mcp_sandbox.py", "--workspace", p.workspace, "--approvals", p.approvals,
                    "--allow-file", p.allowFile, "--box", p.box, "--system-file", p.systemFile,
                    "--systems", userSandboxSystems(), "--sandbox", settings::current().sandbox,
                    "--extras", contrib::switchesOn().join(',')};
    for (const QString &dir : contrib::codeRunnerPlugins())
        for (const QString &a : {QStringLiteral("--plugin"), dir})
            args.append(a);
    // Plugins' sandboxes that passed the probes; the code runner starts their programs itself.
    const QStringList backends = contrib::codeRunnerBackends();
    for (const QString &b : backends)
        for (const QString &a : {QStringLiteral("--backend-plugin"), b})
            args.append(a);
    for (const QString &d : contrib::codeRunnerDigests())
        for (const QString &a : {QStringLiteral("--backend-digest"), d})
            args.append(a);
    if (!backends.isEmpty())
        for (const QString &a : {QStringLiteral("--plugin-data"), paths::dataDir() + QStringLiteral("/plugin-data"),
                                 QStringLiteral("--sdk"), plugins::sdkDir()})
            args.append(a);
    if (!vmHelper().isEmpty())
        for (const QString &a : {QStringLiteral("--vm-helper"), vmHelper(), QStringLiteral("--vm-dir"), vmDir()})
            args.append(a);
    // Background jobs (GUI programs among them) end with QwO, not with the code runner (Codex ends
    // its servers between messages).
    for (const QString &a : {QStringLiteral("--owner-pid"), QString::number(QCoreApplication::applicationPid())})
        args.append(a);
    return QJsonObject{{"name", "sandbox"},
                       {"transport", "stdio"},
                       {"command", pythonProgram()},
                       {"args", args},
                       {"tool_timeout", 1000}};   // a run waits for your answer (up to 15 minutes), then runs
}

inline QString writeSessionConfig(const LaunchConfig &c, const QString &historyPath = QString(),
                                  bool waitForServer = false) {
    const ProviderConfig provider = providerFor(c);
    QJsonArray servers;
    const QList<ServerConfig> saved = mcp::load();
    for (const ToolChoice &choice : c.tools) {
        // A server that runs a plugin's files runs only while the plugin can be used (on, its files
        // as installed): the start page says why one is left out.
        bool pluginOk = true;
        for (const ServerConfig &s : saved) {
            if (s.name != choice.name || s.locations.isEmpty())
                continue;
            const LocationConfig *loc = &s.locations.first();      // as McpTool::location() picks it
            for (const LocationConfig &l : s.locations)
                if (l.id == choice.location)
                    loc = &l;
            pluginOk = mcp::pluginMissing(mcp::pluginNeeded(*loc)).isEmpty();
        }
        if (!pluginOk)
            continue;
        if (const McpTool *t = findTool(choice.name))
            if (const ToolLocation *l = t->location(choice.location))
                servers.append(l->mcpServer);
    }
    if (c.runCode && c.mode == LaunchConfig::PromptMode::Chat && !historyPath.isEmpty())
        servers.append(codeRunnerServer(historyPath));   // before the delegate: workers get it too
    const QJsonObject delegate = delegateServer(c, servers);
    if (!delegate.isEmpty())
        servers.append(delegate);
    QJsonObject cfg{{"base_url", serverBaseUrl(provider)},
                    {"model", c.model},
                    {"label", c.shortModel()},
                    {"mcp_servers", servers}};
    if (!c.effort.isEmpty())
        cfg["effort"] = c.effort;
    if (c.persistent && c.backend == LaunchConfig::Backend::Codex)
        cfg["persistent"] = true;
    if (waitForServer)
        cfg["wait_for_server"] = true;
    if (!historyPath.isEmpty())
        cfg["history"] = historyPath;
    if (provider.isApi() && !provider.apiKey.isEmpty())
        cfg["api_key"] = provider.apiKey;
    const QString path = sessionConfigPath(c.mode == LaunchConfig::PromptMode::Chat);
    QFile f(path);
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);   // it may hold an API key
        f.write(QJsonDocument(cfg).toJson(QJsonDocument::Indented));
    }
    return path;
}

} // namespace commands
