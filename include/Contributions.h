#pragma once
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QStringList>
#include "Commands.h"
#include "Paths.h"
#include "Plugins.h"
#include "Settings.h"

// Where the app takes the things it can be extended with: MCP server presets, the code
// runner's Linux systems and its opt-in switches. Each comes from the app's own files, then
// from the plugins that are on (Plugins.h, docs/plugins.md), then the user's where there are
// any (sandbox_systems.json in the data folder). The start page, the chat page, Settings and
// the code runner's arguments all ask these functions, and only these.
namespace contrib {

// ---- files ---------------------------------------------------------------------------------

// The folders of MCP server presets (presets/*.json), offered in the Add dialog.
inline QStringList presetDirs() {
    return {QDir::cleanPath(commands::pythonDir() + QStringLiteral("/../presets"))};
}

// The user's own sandbox systems, added to the app's.
inline QString userSystemsFile() { return paths::dataDir() + QStringLiteral("/sandbox_systems.json"); }

// The files of sandbox systems, in order: a later file's system replaces an earlier one's of the
// same id (python/sandbox.py systems() reads the same files: the app's, then --systems).
inline QStringList systemFiles() {
    return {commands::pythonDir() + QStringLiteral("/sandbox_systems.json"), userSystemsFile()};
}

// The files of sandbox switches (python/sandbox_switches.json, which python/sandbox.py reads too).
inline QStringList switchFiles() {
    return {commands::pythonDir() + QStringLiteral("/sandbox_switches.json")};
}

// ---- systems -------------------------------------------------------------------------------

// The Linux systems a chat's runs can use: [{id, name, image, ...}], from systemFiles().
inline QJsonArray fileArray(const QString &path, const char *key) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(f.readAll()).object().value(QLatin1String(key)).toArray()
                                       : QJsonArray{};
}

// A plugin's systems, as sandbox_systems.json entries (with "plugin": its name).
inline QJsonArray pluginSystems(const plugins::Plugin &p) {
    QJsonArray out;
    for (const plugins::Contribution &c : p.m.of("system")) {
        QJsonObject o = c.json.value("system").toObject();
        o["id"] = c.id;
        o["plugin"] = p.m.name;
        out.append(o);
    }
    return out;
}

inline QJsonArray systems() {
    QJsonArray out;
    QStringList ids;
    QList<QJsonArray> sources{fileArray(systemFiles().first(), "systems")};
    for (const plugins::Plugin &p : plugins::usable())
        sources << pluginSystems(p);
    for (const QString &path : systemFiles().mid(1))
        sources << fileArray(path, "systems");
    for (const QJsonArray &source : sources) {
        for (const QJsonValue &v : source) {
            const QJsonObject o = v.toObject();
            const QString id = o.value("id").toString().trimmed().toLower();
            if (id.isEmpty() || id == QLatin1String("standard") || o.value("image").toString().isEmpty())
                continue;
            if (const qsizetype at = ids.indexOf(id); at >= 0)
                out[at] = o;
            else {
                ids << id;
                out.append(o);
            }
        }
    }
    return out;
}

// ---- switches ------------------------------------------------------------------------------

// Every switch: [{id, name, title, about, warn, requires, arch, packages, except}], from
// switchFiles() (a later file's replaces an earlier one's of the same id).
// A plugin's switches, as sandbox_switches.json entries (with "plugin": its name).
inline QJsonArray pluginSwitches(const plugins::Plugin &p) {
    QJsonArray out;
    for (const plugins::Contribution &c : p.m.of("switch")) {
        QJsonObject o = c.json;
        for (const char *k : {"kind", "version", "required"})
            o.remove(QLatin1String(k));
        o["plugin"] = p.m.name;
        out.append(o);
    }
    return out;
}

inline QJsonArray switches() {
    static const QRegularExpression idRe(QStringLiteral("^[a-z0-9][a-z0-9-]{0,31}$"));
    QJsonArray out;
    QStringList ids;
    QList<QJsonArray> sources;
    for (const QString &path : switchFiles())
        sources << fileArray(path, "switches");
    for (const plugins::Plugin &p : plugins::usable())
        sources << pluginSwitches(p);
    for (const QJsonArray &source : sources) {
        for (const QJsonValue &v : source) {
            const QJsonObject o = v.toObject();
            const QString id = o.value("id").toString();
            if (!idRe.match(id).hasMatch() || o.value("name").toString().isEmpty())
                continue;
            if (const qsizetype at = ids.indexOf(id); at >= 0)
                out[at] = o;
            else {
                ids << id;
                out.append(o);
            }
        }
    }
    return out;
}

inline QStringList strings(const QJsonValue &v) {
    QStringList out;
    for (const QJsonValue &x : v.toArray())
        out << x.toString();
    return out;
}

// The switches that are on: those in `asked` (Settings) that exist, each only with all it requires.
inline QStringList switchesOn(const QStringList &asked = settings::current().sandboxExtras) {
    QHash<QString, QStringList> requires;
    for (const QJsonValue &v : switches())
        requires.insert(v["id"].toString(), strings(v["requires"]));
    QStringList on;
    for (const QString &id : asked)
        if (requires.contains(id) && !on.contains(id))
            on << id;
    for (bool changed = true; changed;) {
        changed = false;
        for (const QString &id : QStringList(on))
            for (const QString &r : requires.value(id))
                if (!on.contains(r)) {
                    on.removeAll(id);
                    changed = true;
                }
    }
    return on;
}

// Whether a package name matches a switch's shell patterns (as fnmatch does in python/sandbox.py).
inline bool packageMatches(const QJsonObject &sw, const QString &package) {
    const auto any = [&](const QJsonValue &patterns) {
        for (const QString &p : strings(patterns))
            if (QRegularExpression(QRegularExpression::anchoredPattern(QRegularExpression::wildcardToRegularExpression(
                                       p, QRegularExpression::NonPathWildcardConversion)))
                    .match(package)
                    .hasMatch())
                return true;
        return false;
    };
    return any(sw.value("packages")) && !any(sw.value("except"));
}

// The switches a system needs (python/sandbox.py system_extras()): one for its CPU (intel, if it
// is Intel only), and one for any package it needs (windows, if it needs Wine).
inline QStringList systemSwitches(const QJsonObject &system) {
    static const QStringList intelNames{"x86_64", "amd64", "x64", "intel", "x86-64"};
    QString arch = system.value("arch").toString().toLower();
    arch = intelNames.contains(arch) ? QStringLiteral("x86_64") : arch;
    QStringList need;
    for (const QJsonValue &v : switches()) {
        const QJsonObject sw = v.toObject();
        bool needs = !sw.value("arch").toString().isEmpty() && sw.value("arch").toString() == arch;
        for (const QString &n : strings(system.value("needs")))
            needs = needs || packageMatches(sw, n.toLower());
        if (needs)
            need << sw.value("id").toString();
    }
    return need;
}

// Those of `need` that are off.
inline QStringList switchesOff(const QStringList &need) {
    const QStringList on = switchesOn();
    QStringList off;
    for (const QString &id : need)
        if (!on.contains(id))
            off << id;
    return off;
}

// ---- plugins' MCP server presets and their checks --------------------------------------------

// The plugins' MCP server presets that are on, as presets/*.json text ({"mcpServers": {...}}).
// ${PLUGIN_DIR} and ${PLUGIN_DATA} become ${PLUGIN:<id>} and ${PLUGIN_DATA:<id>}, which a server
// made from the preset still finds when the app (or the plugin) moves (McpServers.h expand()).
inline QList<QByteArray> pluginPresets() {
    QList<QByteArray> out;
    for (const plugins::Plugin &p : plugins::usable())
        for (const plugins::Contribution &c : p.m.of("tool-server")) {
            QJsonObject server = c.json.value("server").toObject();
            const QString about = server.value("description").toString();
            server["description"] = (about.isEmpty() ? QString() : about + QStringLiteral(" ")) +
                                    QStringLiteral("(from the %1 plugin)").arg(p.m.name);
            QByteArray text = QJsonDocument(QJsonObject{{"mcpServers", QJsonObject{{c.id, server}}}}).toJson();
            text.replace("${PLUGIN_DIR}", ("${PLUGIN:" + p.m.id + "}").toUtf8());
            text.replace("${PLUGIN_DATA}", ("${PLUGIN_DATA:" + p.m.id + "}").toUtf8());
            out << text;
        }
    return out;
}

// The folders of the plugins that are on and give the code runner something (systems, switches):
// passed to it as --plugin, so python/sandbox.py reads the same ones.
inline QStringList codeRunnerPlugins() {
    QStringList out;
    for (const plugins::Plugin &p : plugins::usable())
        if (!p.m.of("system").isEmpty() || !p.m.of("switch").isEmpty())
            out << p.dir;
    return out;
}

// ---- plugins' sandbox backends --------------------------------------------------------------

struct Backend {
    plugins::Plugin plugin;
    plugins::Contribution c;
    bool passed = false;                          // every probe held, for its files as they are
};

// The sandbox backends of the plugins that are on.
inline QList<Backend> sandboxBackends() {
    QList<Backend> out;
    for (const plugins::Plugin &p : plugins::usable())
        for (const plugins::Contribution &c : p.m.of("sandbox-backend"))
            out.append({p, c, plugins::backendPassed(p, c.id)});
    return out;
}

// For the code runner: "<backend id>=<plugin folder>", each backend that passed (--backend-plugin),
// and "<backend id>=<digest of its files>" (--backend-digest): it checks them again before it
// starts the plugin's program, as the probes held only for those files.
inline QStringList codeRunnerBackends() {
    QStringList out;
    for (const Backend &b : sandboxBackends())
        if (b.passed)
            out << b.c.id + '=' + b.plugin.dir;
    return out;
}

inline QStringList codeRunnerDigests() {
    QStringList out;
    for (const Backend &b : sandboxBackends())
        if (b.passed)
            out << b.c.id + '=' + plugins::filesDigest(b.plugin);
    return out;
}

// Why a plugin's names would clash with the app's own or another plugin's ("" if none): the
// names the model sees (a preset's server name, a system's id) and switch ids must be unique.
inline QString clash(const plugins::Manifest &m) {
    QMap<QString, QString> taken;   // "kind:id" -> whose
    for (const QString &folder : presetDirs())
        for (const QString &name : QDir(folder).entryList({QStringLiteral("*.json")}, QDir::Files)) {
            QFile f(folder + '/' + name);
            if (f.open(QIODevice::ReadOnly))
                for (const QString &k : QJsonDocument::fromJson(f.readAll()).object().value("mcpServers").toObject().keys())
                    taken.insert(QStringLiteral("tool-server:") + k.toLower(), QStringLiteral("the app's own presets"));
        }
    for (const QJsonValue &v : fileArray(systemFiles().first(), "systems"))
        taken.insert(QStringLiteral("system:") + v["id"].toString().toLower(), QStringLiteral("the app's own systems"));
    taken.insert(QStringLiteral("system:standard"), QStringLiteral("the app's own systems"));
    for (const QString &path : switchFiles())
        for (const QJsonValue &v : fileArray(path, "switches"))
            taken.insert(QStringLiteral("switch:") + v["id"].toString(), QStringLiteral("the app's own switches"));
    for (const QString &b : plugins::builtInBackends())
        taken.insert(QStringLiteral("sandbox-backend:") + b, QStringLiteral("the app's own sandboxes"));
    // A command is known by its slash, the rest by their ids.
    const auto key = [](const plugins::Contribution &c) {
        return c.kind == QLatin1String("command") ? QStringLiteral("command:") + c.json.value("slash").toString(c.id)
                                                  : c.kind + ':' + c.id.toLower();
    };
    for (const plugins::Plugin &p : plugins::all())
        if (p.m.id != m.id)
            for (const plugins::Contribution &c : p.m.contributions)
                taken.insert(key(c), QStringLiteral("the %1 plugin").arg(p.m.name));
    for (const plugins::Contribution &c : m.contributions)
        if (const QString whose = taken.value(key(c)); !whose.isEmpty())
            return QStringLiteral("its %1 %2 has the same name as one of %3").arg(c.kind, c.id, whose);
    return {};
}

} // namespace contrib
