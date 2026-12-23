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
#include "Settings.h"

// Where the app takes the things it can be extended with: MCP server presets, the code
// runner's Linux systems and its opt-in switches. Each comes from the app's own files, then
// the user's where there are any (sandbox_systems.json in the data folder). Plugins
// (docs/plugins.md) will add theirs here, and only here: the start page, the chat page,
// Settings and the code runner's arguments all ask these functions.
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
inline QJsonArray systems() {
    QJsonArray out;
    QStringList ids;
    for (const QString &path : systemFiles()) {
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly))
            continue;
        for (const QJsonValue &v : QJsonDocument::fromJson(f.readAll()).object().value("systems").toArray()) {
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
inline QJsonArray switches() {
    static const QRegularExpression idRe(QStringLiteral("^[a-z0-9][a-z0-9-]{0,31}$"));
    QJsonArray out;
    QStringList ids;
    for (const QString &path : switchFiles()) {
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly))
            continue;
        for (const QJsonValue &v : QJsonDocument::fromJson(f.readAll()).object().value("switches").toArray()) {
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

} // namespace contrib
