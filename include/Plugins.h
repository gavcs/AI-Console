#pragma once
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QProcess>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStringList>
#include <QUrl>
#include <QUuid>
#include "Commands.h"
#include "Paths.h"

// Plugins (docs/plugins.md): a folder with a plugin.json manifest and the files it needs.
//
//   <app>/plugins/<id>/                plugins that come with the app (on unless turned off)
//   <data>/plugins/<id>/               plugins you installed from an archive (pinned by hash)
//   <data>/plugin-data/<id>/           a plugin's own storage, kept apart from its files
//   <data>/plugins.json                the record: for each plugin, where it came from, its
//                                      files' SHA-256, whether it is on, what you allowed it
//
// A plugin you develop is installed from its folder, which stays where it is ("development":
// not pinned). This version takes the contributions that run nothing on this Mac by themselves:
// MCP server presets (tool-server), sandbox systems (system) and sandbox switches (switch).
// What the app does with them is Contributions.h's.
namespace plugins {

// ---- what this app supports --------------------------------------------------------------

// The plugin APIs this app takes (docs/plugin-protocol.md): 0.1, the data-only kinds; 0.2, a
// program and the kinds that need one or add to the UI.
inline QStringList apis() { return {QStringLiteral("0.1"), QStringLiteral("0.2")}; }

// The kinds of contribution this app takes, and the newest version of each.
inline const QMap<QString, int> &kinds() {
    static const QMap<QString, int> k{{"tool-server", 1}, {"system", 1}, {"switch", 1}, {"command", 1},
                                      {"file-action", 1}, {"chat-preset", 1}, {"panel", 1}, {"card", 1},
                                      {"settings", 1}, {"sandbox-backend", 1}};
    return k;
}

// The kinds a plugin written for plugin API 0.1 may use (the rest came with 0.2).
inline bool kindInApi(const QString &kind, const QString &api) {
    static const QStringList first{"tool-server", "system", "switch"};
    return api != QLatin1String("0.1") || first.contains(kind);
}

// Kinds that are planned (docs/plugins.md) but not taken by this version.
inline const QStringList &laterKinds() {
    static const QStringList k{"provider"};
    return k;
}

// The permissions a plugin may ask for (docs/plugin-protocol.md, section 4).
inline const QStringList &permissionKinds() {
    static const QStringList k{"storage", "chat.read", "chat.write", "chat.send", "workspace", "files", "app",
                               "network", "sandbox"};
    return k;
}

// The ids the app's own code runner sandboxes have (a sandbox-backend can't take them).
inline const QStringList &builtInBackends() {
    static const QStringList k{"apple", "docker", "seatbelt", "auto", "standard"};
    return k;
}

inline QString appVersion() {
    const QString v = QCoreApplication::applicationVersion();
    return v.isEmpty() ? QStringLiteral("0.1.0") : v;
}

// -1, 0 or 1, comparing "1.2.3" versions (anything after - or + is left out).
inline int compareVersions(const QString &a, const QString &b) {
    const auto parts = [](const QString &v) {
        QList<int> out;
        for (const QString &p : v.section(QRegularExpression("[-+]"), 0, 0).split('.'))
            out << p.toInt();
        while (out.size() < 3)
            out << 0;
        return out;
    };
    const QList<int> x = parts(a), y = parts(b);
    for (int i = 0; i < 3; ++i)
        if (x[i] != y[i])
            return x[i] < y[i] ? -1 : 1;
    return 0;
}

// ---- the manifest --------------------------------------------------------------------------

struct Contribution {
    QString     kind;
    int         version = 1;
    QString     id;
    bool        required = false;
    QJsonObject json;           // the whole entry, as written
};

struct Manifest {
    QString id, name, version, description, author, license, source, api, app;
    QJsonObject program;        // the program the app would start for it (none in this version)
    QJsonArray permissions;
    QJsonArray downloads;
    QStringList warnings;
    QList<Contribution> contributions;   // the ones this app takes
    QStringList skipped;                 // the ones it doesn't, and why
    bool hasProgram() const { return !program.isEmpty(); }
    QList<Contribution> of(const QString &kind) const {
        QList<Contribution> out;
        for (const Contribution &c : contributions)
            if (c.kind == kind)
                out << c;
        return out;
    }
};

inline const QRegularExpression &idPattern() {
    static const QRegularExpression re(QStringLiteral("^[a-z0-9][a-z0-9-]{0,38}\\.[a-z0-9][a-z0-9-]{0,62}$"));
    return re;
}

// Why a contribution of a kind this app takes can't be used ("" if it can).
inline QString contributionProblem(const Contribution &c) {
    if (c.kind == QLatin1String("tool-server")) {
        const QJsonObject s = c.json.value("server").toObject();
        if (s.value("command").toString().isEmpty() && s.value("locations").toArray().isEmpty() &&
            s.value("url").toString().isEmpty())
            return QStringLiteral("its server needs a command, a url or locations");
    } else if (c.kind == QLatin1String("system")) {
        const QJsonObject s = c.json.value("system").toObject();
        if (s.value("image").toString().isEmpty() || s.value("manager").toString().isEmpty())
            return QStringLiteral("its system needs an image and a manager");
    } else if (c.kind == QLatin1String("switch")) {
        if (c.json.value("name").toString().isEmpty())
            return QStringLiteral("a switch needs a name (what it allows)");
    } else if (c.kind == QLatin1String("command") || c.kind == QLatin1String("file-action")) {
        static const QRegularExpression slashRe(QStringLiteral("^[a-z0-9][a-z0-9-]{0,31}$"));
        const bool prompt = !c.json.value("prompt").toString().trimmed().isEmpty(), run = c.json.value("run").toBool();
        if (c.json.value("title").toString().trimmed().isEmpty())
            return QStringLiteral("it needs a title");
        if (prompt == run)
            return QStringLiteral("it needs a prompt or \"run\": true (one of them)");
        if (c.kind == QLatin1String("command") && c.json.contains("slash") &&
            !slashRe.match(c.json.value("slash").toString()).hasMatch())
            return QStringLiteral("its slash must be lowercase letters, digits and -");
        if (c.kind == QLatin1String("file-action")) {
            const QJsonObject match = c.json.value("match").toObject();
            static const QRegularExpression hexRe(QStringLiteral("^([0-9a-fA-F]{2}){1,16}$"));
            bool any = false;
            for (const QJsonValue &e : match.value("extensions").toArray())
                any = any || !e.toString().isEmpty();
            for (const QJsonValue &m : match.value("magic").toArray()) {
                if (!hexRe.match(m.toString()).hasMatch())
                    return QStringLiteral("its magic must be hex bytes (at most 16)");
                any = true;
            }
            if (!any)
                return QStringLiteral("its match needs extensions or magic");
        }
    } else if (c.kind == QLatin1String("chat-preset")) {
        if (c.json.value("title").toString().trimmed().isEmpty())
            return QStringLiteral("it needs a title");
    } else if (c.kind == QLatin1String("panel")) {
        if (c.json.value("title").toString().trimmed().isEmpty())
            return QStringLiteral("it needs a title");
    } else if (c.kind == QLatin1String("card")) {
        static const QStringList shows{"code", "markdown", "text"};
        if (c.json.value("tool").toString().trimmed().isEmpty())
            return QStringLiteral("it needs the tool it shows");
        if (!shows.contains(c.json.value("show").toString()))
            return QStringLiteral("its show must be code, markdown or text");
    } else if (c.kind == QLatin1String("settings")) {
        static const QStringList types{"text", "number", "checkbox", "choice", "secret"};
        static const QRegularExpression fieldRe(QStringLiteral("^[a-z0-9_-]{1,32}$"));
        const QJsonArray fields = c.json.value("fields").toArray();
        if (fields.isEmpty())
            return QStringLiteral("it needs fields");
        for (const QJsonValue &f : fields)
            if (!fieldRe.match(f["id"].toString()).hasMatch() || !types.contains(f["type"].toString()) ||
                f["label"].toString().trimmed().isEmpty())
                return QStringLiteral("each field needs an id, a label and a type (text, number, checkbox, choice, "
                                      "secret)");
    } else if (c.kind == QLatin1String("sandbox-backend")) {
        static const QStringList isolations{"vm", "container", "process"};
        if (c.json.value("title").toString().trimmed().isEmpty())
            return QStringLiteral("it needs a title");
        if (!isolations.contains(c.json.value("isolation").toString()))
            return QStringLiteral("its isolation must be vm, container or process");
        if (builtInBackends().contains(c.id))
            return QStringLiteral("%1 is one of the app's own sandboxes").arg(c.id);
    }
    return {};
}

// Whether a contribution needs the plugin's program to work.
inline bool needsProgram(const Contribution &c) {
    return c.kind == QLatin1String("panel") || c.kind == QLatin1String("sandbox-backend") ||
           ((c.kind == QLatin1String("command") || c.kind == QLatin1String("file-action")) && c.json.value("run").toBool());
}

// Read a plugin.json. False, with why, if the plugin can't be used by this app at all.
inline bool parseManifest(const QByteArray &bytes, Manifest *m, QString *error) {
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(bytes, &pe);
    if (!doc.isObject()) {
        *error = QStringLiteral("plugin.json is not a JSON object") +
                 (pe.error != QJsonParseError::NoError ? QStringLiteral(": ") + pe.errorString() : QString());
        return false;
    }
    const QJsonObject o = doc.object();
    *m = Manifest{};
    if (o.value("manifest").toInt() != 1) {
        *error = QStringLiteral("plugin.json is in format %1; this app reads format 1")
                     .arg(o.value("manifest").toVariant().toString());
        return false;
    }
    const auto text = [&](const char *key, int max) { return o.value(QLatin1String(key)).toString().trimmed().left(max); };
    m->id = text("id", 102);
    m->name = text("name", 60);
    m->version = text("version", 40);
    m->description = text("description", 300);
    m->author = text("author", 60);
    m->license = text("license", 60);
    m->source = text("source", 300);
    m->api = text("api", 10);
    m->app = text("app", 40);
    static const QRegularExpression semver(QStringLiteral("^\\d+\\.\\d+\\.\\d+([-+][0-9A-Za-z.-]+)?$"));
    if (!idPattern().match(m->id).hasMatch())
        *error = QStringLiteral("its id (%1) must be owner.name, in lowercase letters, digits and -").arg(m->id);
    else if (m->name.isEmpty() || m->description.isEmpty() || m->author.isEmpty() || m->license.isEmpty())
        *error = QStringLiteral("it needs a name, a description, an author and a license");
    else if (!semver.match(m->version).hasMatch())
        *error = QStringLiteral("its version (%1) must be like 1.2.3").arg(m->version);
    else if (!m->source.startsWith(QLatin1String("https://")))
        *error = QStringLiteral("its source must be the https address where its code can be read");
    else if (!apis().contains(m->api))
        *error = QStringLiteral("it is written for plugin API %1; this app has %2")
                     .arg(m->api.isEmpty() ? QStringLiteral("(none)") : m->api, apis().join(", "));
    else if (!m->app.isEmpty() && m->app.startsWith(QLatin1String(">=")) &&
             compareVersions(appVersion(), m->app.mid(2).trimmed()) < 0)
        *error = QStringLiteral("it needs QwO %1 or later; this is %2").arg(m->app.mid(2).trimmed(), appVersion());
    if (!error->isEmpty())
        return false;
    m->program = o.value("program").toObject();
    if (!m->program.isEmpty() && (m->api == QLatin1String("0.1") || m->program.value("command").toString().isEmpty())) {
        *error = m->api == QLatin1String("0.1") ? QStringLiteral("a program needs plugin API 0.2")
                                                : QStringLiteral("its program needs a command");
        return false;
    }
    for (const QJsonValue &p : o.value("permissions").toArray()) {
        const QString kind = p["kind"].toString();
        if (!p.isObject() || !permissionKinds().contains(kind)) {
            *error = QStringLiteral("it asks for a permission this app doesn't know: %1").arg(kind);
            return false;
        }
        if (kind == QLatin1String("app") && !QRegularExpression(QStringLiteral("^[a-z0-9][a-z0-9-]{0,31}$"))
                                                   .match(p["id"].toString()).hasMatch()) {
            *error = QStringLiteral("an app permission needs an id (lowercase letters, digits and -)");
            return false;
        }
        m->permissions.append(p);
    }
    m->downloads = o.value("downloads").toArray();
    for (const QJsonValue &w : o.value("warnings").toArray())
        if (!w.toString().trimmed().isEmpty())
            m->warnings << w.toString().trimmed().left(300);

    static const QRegularExpression kindRe(QStringLiteral("^[a-z][a-z-]{0,31}$"));
    static const QRegularExpression cidRe(QStringLiteral("^[a-z0-9][a-z0-9-]{0,31}$"));
    QStringList seen;
    const QJsonArray contributes = o.value("contributes").toArray();
    if (contributes.isEmpty()) {
        *error = QStringLiteral("it contributes nothing");
        return false;
    }
    for (const QJsonValue &v : contributes) {
        const QJsonObject e = v.toObject();
        Contribution c{e.value("kind").toString(), e.value("version").toInt(1), e.value("id").toString(),
                       e.value("required").toBool(), e};
        if (!kindRe.match(c.kind).hasMatch() || !cidRe.match(c.id).hasMatch() || c.version < 1) {
            *error = QStringLiteral("a contribution needs a kind, a version and an id (lowercase letters, digits "
                                    "and -): %1").arg(QString::fromUtf8(QJsonDocument(e).toJson(QJsonDocument::Compact)).left(80));
            return false;
        }
        const QString key = c.kind + ':' + c.id;
        if (seen.contains(key)) {
            *error = QStringLiteral("it has two %1 contributions called %2").arg(c.kind, c.id);
            return false;
        }
        seen << key;
        QString why;
        if (kinds().contains(c.kind) && !kindInApi(c.kind, m->api))
            why = QStringLiteral("%1 needs plugin API 0.2 (this plugin says %2)").arg(c.kind, m->api);
        else if (!kinds().contains(c.kind))
            why = laterKinds().contains(c.kind) ? QStringLiteral("%1 isn't supported by this version of QwO").arg(c.kind)
                                                : QStringLiteral("this app doesn't know the kind %1").arg(c.kind);
        else if (c.version > kinds().value(c.kind))
            why = QStringLiteral("needs %1 v%2; this app has v%3").arg(c.kind).arg(c.version).arg(kinds().value(c.kind));
        else
            why = contributionProblem(c);
        if (why.isEmpty() && needsProgram(c) && m->program.value("command").toString().isEmpty())
            why = QStringLiteral("it needs the plugin's program, and the plugin has none");
        if (why.isEmpty()) {
            m->contributions << c;
        } else if (c.required) {
            *error = QStringLiteral("its %1 %2 is required, but %3").arg(c.kind, c.id, why);
            return false;
        } else {
            m->skipped << QStringLiteral("%1 %2: %3").arg(c.kind, c.id, why);
        }
    }
    return true;
}

inline bool readManifest(const QString &dir, Manifest *m, QString *error) {
    QFile f(dir + QStringLiteral("/plugin.json"));
    if (!f.open(QIODevice::ReadOnly)) {
        *error = QStringLiteral("there is no plugin.json in %1").arg(QDir::toNativeSeparators(dir));
        return false;
    }
    return parseManifest(f.readAll(), m, error);
}

// ---- where plugins are -----------------------------------------------------------------------

// The plugins that come with the app (none for now). AI_CONSOLE_PLUGINS_DIR: elsewhere (tests).
inline QString bundledDir() {
    const QByteArray override = qgetenv("AI_CONSOLE_PLUGINS_DIR");
    return !override.isEmpty() ? QString::fromLocal8Bit(override)
                               : QDir::cleanPath(commands::pythonDir() + QStringLiteral("/../plugins"));
}
inline QString installDir() { return paths::dataDir() + QStringLiteral("/plugins"); }
inline QString dataFolder(const QString &id) { return paths::dataDir() + QStringLiteral("/plugin-data/") + id; }
inline QString recordPath() { return paths::dataDir() + QStringLiteral("/plugins.json"); }

inline QJsonObject readRecord() {
    QFile f(recordPath());
    return f.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(f.readAll()).object() : QJsonObject{};
}

inline bool writeRecord(const QJsonObject &r, QString *error) {
    QDir().mkpath(paths::dataDir());
    QSaveFile f(recordPath());
    if (!f.open(QIODevice::WriteOnly) || f.write(QJsonDocument(r).toJson(QJsonDocument::Indented)) < 0 || !f.commit()) {
        *error = f.errorString();
        return false;
    }
    return true;
}

// A file's SHA-256, remembered by its size and modification time so that checking plugins
// often (the start page, each chat's Run code section) costs a stat per file. `full` reads it
// again whatever: done when the app starts and before a plugin's program starts.
inline QString cachedSha256(const QString &path, bool full) {
    struct Seen { qint64 size; QDateTime modified; QString sha; };
    static QHash<QString, Seen> seen;
    const QFileInfo fi(path);
    const auto it = seen.constFind(path);
    if (!full && it != seen.cend() && it->size == fi.size() && it->modified == fi.lastModified())
        return it->sha;
    QFile f(path);
    QCryptographicHash h(QCryptographicHash::Sha256);
    const QString sha = f.open(QIODevice::ReadOnly) && h.addData(&f) ? QString::fromLatin1(h.result().toHex()) : QString();
    seen.insert(path, Seen{fi.size(), fi.lastModified(), sha});
    return sha;
}

// Every file under `dir` with its SHA-256 (paths relative to it). A link is not allowed in a
// plugin: `problem` says so.
inline QMap<QString, QString> hashFiles(const QString &dir, QString *problem = nullptr, bool full = true) {
    QMap<QString, QString> out;
    QDirIterator it(dir, QDir::Files | QDir::Dirs | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot,
                    QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString path = it.next();
        const QFileInfo fi(path);
        const QString rel = QDir(dir).relativeFilePath(path);
        // Not the plugin's files: what Finder and git keep beside them (they change by themselves).
        if (fi.fileName() == QLatin1String(".DS_Store") || rel == QLatin1String(".git") ||
            rel.startsWith(QLatin1String(".git/")))
            continue;
        if (fi.isSymLink()) {
            if (problem)
                *problem = QStringLiteral("%1 is a link (a plugin can't have links)").arg(rel);
            continue;
        }
        if (!fi.isFile())
            continue;
        out.insert(rel, cachedSha256(path, full));
    }
    return out;
}

inline QString sha256Of(const QString &file) {
    QFile f(file);
    QCryptographicHash h(QCryptographicHash::Sha256);
    return f.open(QIODevice::ReadOnly) && h.addData(&f) ? QString::fromLatin1(h.result().toHex()) : QString();
}

// ---- the plugins there are -----------------------------------------------------------------

struct Plugin {
    Manifest m;
    QString  dir;
    QString  origin;            // "app" (comes with the app), "installed", "development"
    bool     on = false;
    QString  problem;           // why it can't be used now (a changed file, a broken manifest ...)
    QString  sha256;            // of the archive it was installed from
    QJsonArray granted;         // the permissions you allowed it
    QString  installed;         // when (a reinstall of the same version is another program)
    QString  recordedVersion;   // the version you installed (a development folder may have moved on since)
    bool     asksMore = false;  // off only because it asks for more than you allowed
    bool usable() const { return on && problem.isEmpty(); }
};

// Every plugin: those that come with the app, then those installed, by id. `full`: read every
// installed file again rather than trusting what was read before (see cachedSha256).
inline QString permissionText(const QJsonObject &p);

inline QList<Plugin> all(bool full = false) {
    QList<Plugin> out;
    const QJsonObject record = readRecord();
    const QJsonObject appState = record.value("app").toObject();
    QStringList ids;
    const QDir bundled(bundledDir());
    for (const QString &sub : bundled.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name)) {
        Plugin p;
        p.dir = bundled.filePath(sub);
        p.origin = QStringLiteral("app");
        if (!readManifest(p.dir, &p.m, &p.problem))
            p.m.id = sub;
        else if (p.m.id != sub)
            p.problem = QStringLiteral("its folder is %1 but its id is %2").arg(sub, p.m.id);
        p.on = appState.value(p.m.id).toObject().value("on").toBool(true);
        p.granted = p.m.permissions;
        ids << p.m.id;
        out << p;
    }
    const QJsonObject installed = record.value("plugins").toObject();
    for (auto it = installed.begin(); it != installed.end(); ++it) {
        const QJsonObject r = it.value().toObject();
        Plugin p;
        p.origin = r.value("origin").toString() == QLatin1String("development") ? QStringLiteral("development")
                                                                                 : QStringLiteral("installed");
        p.dir = p.origin == QLatin1String("development") ? r.value("path").toString() : installDir() + '/' + it.key();
        p.on = r.value("on").toBool();
        p.sha256 = r.value("sha256").toString();
        p.granted = r.value("granted").toArray();
        p.installed = r.value("installed").toString();
        p.recordedVersion = r.value("version").toString();
        if (ids.contains(it.key()) || !idPattern().match(it.key()).hasMatch())
            continue;
        if (!readManifest(p.dir, &p.m, &p.problem)) {
            p.m.id = it.key();
            p.m.name = r.value("name").toString(it.key());
        } else if (p.m.id != it.key()) {
            p.problem = QStringLiteral("its plugin.json now says it is %1").arg(p.m.id);
            p.m.id = it.key();
        }
        if (p.problem.isEmpty() && p.origin == QLatin1String("installed")) {
            // Pinned: every file as it was when you installed it, and no more.
            QString link;
            const QMap<QString, QString> now = hashFiles(p.dir, &link, full);
            QMap<QString, QString> then;
            const QJsonObject files = r.value("files").toObject();
            for (auto f = files.begin(); f != files.end(); ++f)
                then.insert(f.key(), f.value().toString());
            if (!link.isEmpty())
                p.problem = link;
            else if (now != then) {
                QString which;
                for (auto f = then.cbegin(); f != then.cend() && which.isEmpty(); ++f)
                    if (now.value(f.key()) != f.value())
                        which = now.contains(f.key()) ? QStringLiteral("%1 changed").arg(f.key())
                                                      : QStringLiteral("%1 is gone").arg(f.key());
                for (auto f = now.cbegin(); f != now.cend() && which.isEmpty(); ++f)
                    if (!then.contains(f.key()))
                        which = QStringLiteral("%1 was added").arg(f.key());
                p.problem = QStringLiteral("its files changed since you installed it (%1): it is off until you "
                                           "install it again").arg(which);
            }
        }
        if (p.problem.isEmpty()) {
            // Asking for more than you allowed it (a development plugin can change its manifest).
            QStringList more;
            for (const QJsonValue &perm : p.m.permissions)
                if (!p.granted.contains(perm))
                    more << permissionText(perm.toObject());
            if (!more.isEmpty()) {
                p.problem = QStringLiteral("it now asks for more than you allowed (it %1): it is off until you "
                                           "allow that").arg(more.join(QStringLiteral("; it ")));
                p.asksMore = true;
            }
        }
        ids << it.key();
        out << p;
    }
    return out;
}

inline QList<Plugin> usable() {
    QList<Plugin> out;
    for (const Plugin &p : all())
        if (p.usable())
            out << p;
    return out;
}

inline bool find(const QString &id, Plugin *found) {
    for (const Plugin &p : all())
        if (p.m.id == id) {
            *found = p;
            return true;
        }
    return false;
}

// The folder of a plugin by id, on or not (for ${PLUGIN:<id>} in a server made from its preset).
inline QString folderOf(const QString &id) {
    Plugin p;
    return find(id, &p) ? p.dir : QString();
}

// ---- a plugin's settings (its "settings" contribution) --------------------------------------

inline QString settingsPath(const QString &id) { return dataFolder(id) + QStringLiteral("/settings.json"); }

// Its settings: each field's saved value, or its default.
inline QJsonObject settingsOf(const Plugin &p) {
    QJsonObject saved;
    QFile f(settingsPath(p.m.id));
    if (f.open(QIODevice::ReadOnly))
        saved = QJsonDocument::fromJson(f.readAll()).object();
    QJsonObject out;
    for (const Contribution &c : p.m.of("settings"))
        for (const QJsonValue &field : c.json.value("fields").toArray()) {
            const QString id = field["id"].toString();
            out[id] = saved.contains(id) ? saved.value(id) : field["default"];
        }
    return out;
}

inline bool saveSettings(const QString &id, const QJsonObject &values, QString *error) {
    QDir().mkpath(dataFolder(id));
    QSaveFile f(settingsPath(id));
    if (!f.open(QIODevice::WriteOnly) || f.write(QJsonDocument(values).toJson()) < 0 || !f.commit()) {
        *error = f.errorString();
        return false;
    }
    QFile::setPermissions(settingsPath(id), QFileDevice::ReadOwner | QFileDevice::WriteOwner);   // secrets
    return true;
}

// Whether the plugin was allowed a permission (for "app": that app's id).
inline bool allowed(const Plugin &p, const QString &kind, const QString &app = QString()) {
    for (const QJsonValue &g : p.granted)
        if (g["kind"].toString() == kind && (app.isEmpty() || g["id"].toString() == app))
            return true;
    return kind == QLatin1String("storage");
}

// The app permission called `app` the plugin was allowed, or {}.
inline QJsonObject appPermission(const Plugin &p, const QString &app) {
    for (const QJsonValue &g : p.granted)
        if (g["kind"].toString() == QLatin1String("app") && g["id"].toString() == app)
            return g.toObject();
    return {};
}

// The plugin library for Python programs (sdk/python: aiconsole_plugin).
inline QString sdkDir() {
    const QByteArray override = qgetenv("AI_CONSOLE_SDK_DIR");
    return !override.isEmpty() ? QString::fromLocal8Bit(override)
                               : QDir::cleanPath(commands::pythonDir() + QStringLiteral("/../sdk/python"));
}

// ---- sandbox backends' probes (docs/plugin-protocol.md section 7) ------------------------------

// One digest of every file the plugin has (as they are now): its probes hold only for these.
inline QString filesDigest(const Plugin &p) {
    QCryptographicHash h(QCryptographicHash::Sha256);
    const QMap<QString, QString> files = hashFiles(p.dir, nullptr, false);
    for (auto it = files.cbegin(); it != files.cend(); ++it)
        h.addData((it.key() + ':' + it.value() + '\n').toUtf8());
    return QString::fromLatin1(h.result().toHex());
}

// What the probes found for the plugin's backends: {"digest", "when", "backends": {id: {"ok",
// "results": [{"name", "ok", "detail"}]}}}, kept with the plugin's record.
inline QJsonObject probes(const QString &id) {
    const QJsonObject record = readRecord();
    const QJsonObject mine = record.value("plugins").toObject().value(id).toObject();
    return (mine.isEmpty() ? record.value("app").toObject().value(id).toObject() : mine).value("probes").toObject();
}

inline bool saveProbes(const Plugin &p, const QString &backend, const QJsonObject &result, QString *error) {
    QJsonObject record = readRecord();
    const char *section = p.origin == QLatin1String("app") ? "app" : "plugins";
    QJsonObject list = record.value(QLatin1String(section)).toObject();
    QJsonObject r = list.value(p.m.id).toObject();
    QJsonObject pr = r.value("probes").toObject();
    const QString digest = filesDigest(p);
    if (pr.value("digest").toString() != digest)
        pr = QJsonObject{};                        // its files changed: what was found before no longer holds
    pr["digest"] = digest;
    pr["when"] = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
    QJsonObject backends = pr.value("backends").toObject();
    backends[backend] = result;
    pr["backends"] = backends;
    r["probes"] = pr;
    list[p.m.id] = r;
    record[QLatin1String(section)] = list;
    return writeRecord(record, error);
}

// Whether a plugin's backend passed every probe, for the files the plugin has now.
inline bool backendPassed(const Plugin &p, const QString &backend) {
    const QJsonObject pr = probes(p.m.id);
    return pr.value("digest").toString() == filesDigest(p) &&
           pr.value("backends").toObject().value(backend).toObject().value("ok").toBool();
}

// ---- installing ------------------------------------------------------------------------------

// A plugin read from an archive or a folder, not installed yet: what the install page shows.
struct Candidate {
    Manifest m;
    QString  dir;               // where it is now (staged, for an archive)
    QString  origin;            // "installed" (from an archive) or "development" (a folder, in place)
    QString  sha256;            // of the archive
    QString  error;             // why it can't be installed
    QString  root;              // the staging folder it was unpacked in, removed by discard()
};

constexpr qint64 MAX_PLUGIN_BYTES = 200ll << 20;

inline QString stagingDir() { return installDir() + QStringLiteral("/.staging"); }

inline void discard(const Candidate &c) {
    if (!c.root.isEmpty() && c.root.startsWith(stagingDir() + '/'))
        QDir(c.root).removeRecursively();
}

// Unpack a plugin's archive (.zip, .tar.gz, .tgz, .tar.xz, .tar) into the staging folder and read
// it. plugin.json may be at the top or in the archive's one folder (as in GitHub's archives).
inline Candidate stageArchive(const QString &file) {
    Candidate c;
    c.origin = QStringLiteral("installed");
    const QFileInfo fi(file);
    if (!fi.isFile()) {
        c.error = QStringLiteral("%1 is not a file").arg(file);
        return c;
    }
    if (fi.size() > MAX_PLUGIN_BYTES) {
        c.error = QStringLiteral("the archive is larger than %1 MB").arg(MAX_PLUGIN_BYTES >> 20);
        return c;
    }
    c.sha256 = sha256Of(file);
    const QString name = fi.fileName().toLower();
    const bool zip = name.endsWith(QLatin1String(".zip"));
    const bool tar = name.endsWith(QLatin1String(".tar.gz")) || name.endsWith(QLatin1String(".tgz")) ||
                     name.endsWith(QLatin1String(".tar.xz")) || name.endsWith(QLatin1String(".tar"));
    if (!zip && !tar) {
        c.error = QStringLiteral("a plugin comes as a .zip, .tar.gz or .tar.xz archive");
        return c;
    }
    // What it would unpack to, before anything is unpacked: a small archive can hold far more.
    {
        QProcess list;
        if (zip)
            list.start(QStringLiteral("/usr/bin/unzip"), {"-Z", "-t", fi.absoluteFilePath()});
        else
            list.start(QStringLiteral("/usr/bin/tar"), {"-t", "-v", "-f", fi.absoluteFilePath()});
        qint64 total = -1, count = 0;
        if (list.waitForFinished(60000) && list.exitStatus() == QProcess::NormalExit && list.exitCode() == 0) {
            const QString out = QString::fromUtf8(list.readAllStandardOutput());
            if (zip) {
                // "12 files, 345678 bytes uncompressed, 12345 bytes compressed:  96.4%"
                const QRegularExpressionMatch m =
                    QRegularExpression(QStringLiteral("(\\d+) files?, (\\d+) bytes uncompressed")).match(out);
                if (m.hasMatch()) {
                    count = m.captured(1).toLongLong();
                    total = m.captured(2).toLongLong();
                }
            } else {
                // "-rw-r--r--  0 user  group  1234 Dec 23 12:00 path": the size is the fifth field.
                total = 0;
                for (const QString &line : out.split('\n', Qt::SkipEmptyParts)) {
                    const QStringList f = line.simplified().split(' ');
                    if (f.size() >= 5)
                        total += f[4].toLongLong();
                    ++count;
                }
            }
        }
        if (total < 0) {
            c.error = QStringLiteral("the archive could not be read");
            return c;
        }
        if (total > MAX_PLUGIN_BYTES || count > 20000) {
            c.error = QStringLiteral("unpacked, it would be larger than %1 MB (or more than 20 000 files)")
                          .arg(MAX_PLUGIN_BYTES >> 20);
            return c;
        }
    }
    const QString root = stagingDir() + '/' + QUuid::createUuid().toString(QUuid::WithoutBraces);
    QDir().mkpath(root);
    c.dir = c.root = root;
    QProcess unpack;
    if (zip)
        unpack.start(QStringLiteral("/usr/bin/ditto"), {"-x", "-k", fi.absoluteFilePath(), root});
    else
        unpack.start(QStringLiteral("/usr/bin/tar"), {"-x", "-f", fi.absoluteFilePath(), "-C", root});
    if (!unpack.waitForFinished(120000) || unpack.exitStatus() != QProcess::NormalExit || unpack.exitCode() != 0) {
        c.error = QStringLiteral("the archive could not be unpacked: %1")
                      .arg(QString::fromUtf8(unpack.readAllStandardError()).trimmed().left(200));
        return c;
    }
    QDir(root + QStringLiteral("/__MACOSX")).removeRecursively();   // Finder's zips carry this
    QString dir = root;
    const QStringList top = QDir(root).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot);
    if (!QFileInfo::exists(root + QStringLiteral("/plugin.json")) && top.size() == 1 &&
        QFileInfo(root + '/' + top.first()).isDir() && !QFileInfo(root + '/' + top.first()).isSymLink())
        dir = root + '/' + top.first();
    c.dir = dir;
    QString link;
    qint64 total = 0;
    const QMap<QString, QString> files = hashFiles(dir, &link);
    for (auto it = files.cbegin(); it != files.cend(); ++it)
        total += QFileInfo(dir + '/' + it.key()).size();
    if (!link.isEmpty())
        c.error = link;
    else if (total > MAX_PLUGIN_BYTES)
        c.error = QStringLiteral("unpacked, it is larger than %1 MB").arg(MAX_PLUGIN_BYTES >> 20);
    else
        readManifest(dir, &c.m, &c.error);
    return c;
}

// A plugin you are writing: read from its folder, used from there.
inline Candidate stageFolder(const QString &dir) {
    Candidate c;
    c.origin = QStringLiteral("development");
    c.dir = QDir::cleanPath(QFileInfo(dir).absoluteFilePath());
    if (c.dir.startsWith(installDir() + '/') || c.dir.startsWith(bundledDir() + '/'))
        c.error = QStringLiteral("that folder is one of the app's own plugin folders");
    else
        readManifest(c.dir, &c.m, &c.error);
    return c;
}

// What an update changes, for you to see before saying yes.
struct Changes {
    QString fromVersion;
    QStringList newPermissions, goneContributions, newContributions;
    bool any() const { return !newPermissions.isEmpty() || !goneContributions.isEmpty() || !newContributions.isEmpty(); }
};

inline Changes changes(const Plugin &old, const Manifest &now) {
    Changes ch;
    ch.fromVersion = old.recordedVersion.isEmpty() ? old.m.version : old.recordedVersion;
    for (const QJsonValue &p : now.permissions)
        if (!old.granted.contains(p))
            ch.newPermissions << permissionText(p.toObject());
    QStringList before, after;
    for (const Contribution &c : old.m.contributions)
        before << c.kind + ' ' + c.id;
    for (const Contribution &c : now.contributions)
        after << c.kind + ' ' + c.id;
    for (const QString &c : before)
        if (!after.contains(c))
            ch.goneContributions << c;
    for (const QString &c : after)
        if (!before.contains(c))
            ch.newContributions << c;
    return ch;
}

// Install (or update, or link for development) a candidate you said yes to. A new plugin starts
// off; an update keeps its state, and the version it replaces is kept to go back to.
inline bool install(const Candidate &c, QString *error) {
    if (!c.error.isEmpty()) {
        *error = c.error;
        return false;
    }
    Plugin existing;
    const bool had = find(c.m.id, &existing);
    if (had && existing.origin == QLatin1String("app")) {
        *error = QStringLiteral("%1 comes with the app").arg(c.m.id);
        return false;
    }
    QJsonObject record = readRecord();
    QJsonObject list = record.value("plugins").toObject();
    QJsonObject r;
    r["name"] = c.m.name;
    r["version"] = c.m.version;
    r["source"] = c.m.source;
    r["origin"] = c.origin;
    // Installing again what asked for more allows it: it stays on if it was on.
    r["on"] = had && existing.on && (existing.problem.isEmpty() || (existing.asksMore && c.origin == existing.origin));
    r["granted"] = c.m.permissions;
    r["installed"] = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
    if (c.origin == QLatin1String("development")) {
        r["path"] = c.dir;
        // Switching from the installed copy: it's kept, so Go back a version returns to it.
        const QString target = installDir() + '/' + c.m.id;
        const QString previous = installDir() + QStringLiteral("/.previous/") + c.m.id;
        if (had && existing.origin == QLatin1String("installed") && QFileInfo::exists(target)) {
            QDir().mkpath(installDir() + QStringLiteral("/.previous"));
            QDir(previous).removeRecursively();
            if (!QDir().rename(target, previous)) {
                *error = QStringLiteral("could not set the installed copy aside");
                return false;
            }
            QJsonObject before = list.value(c.m.id).toObject();
            before.remove("previous");
            r["previous"] = before;
        }
    } else {
        const QString target = installDir() + '/' + c.m.id;
        const QString previous = installDir() + QStringLiteral("/.previous/") + c.m.id;
        QDir().mkpath(installDir() + QStringLiteral("/.previous"));
        if (QFileInfo::exists(target)) {
            QDir(previous).removeRecursively();
            if (!QDir().rename(target, previous)) {
                *error = QStringLiteral("could not set the old version aside");
                return false;
            }
            QJsonObject before = list.value(c.m.id).toObject();
            before.remove("previous");
            r["previous"] = before;
        }
        if (!QDir().rename(c.dir, target)) {
            *error = QStringLiteral("could not move it into %1").arg(QDir::toNativeSeparators(installDir()));
            return false;
        }
        discard(c);
        QJsonObject files;
        const QMap<QString, QString> hashes = hashFiles(target);
        for (auto it = hashes.cbegin(); it != hashes.cend(); ++it)
            files[it.key()] = it.value();
        r["files"] = files;
        r["sha256"] = c.sha256;
    }
    QDir().mkpath(dataFolder(c.m.id));
    list[c.m.id] = r;
    record["plugins"] = list;
    return writeRecord(record, error);
}

inline bool setOn(const QString &id, bool on, QString *error) {
    Plugin p;
    if (!find(id, &p)) {
        *error = QStringLiteral("no plugin %1").arg(id);
        return false;
    }
    if (on && !p.problem.isEmpty()) {
        *error = p.problem;
        return false;
    }
    QJsonObject record = readRecord();
    const char *section = p.origin == QLatin1String("app") ? "app" : "plugins";
    QJsonObject list = record.value(QLatin1String(section)).toObject();
    QJsonObject r = list.value(id).toObject();
    r["on"] = on;
    list[id] = r;
    record[QLatin1String(section)] = list;
    return writeRecord(record, error);
}

// Remove an installed or development plugin (one that comes with the app can only be turned off).
// Its storage is kept unless `keepData` is false. A development plugin's folder is left alone.
inline bool remove(const QString &id, bool keepData, QString *error) {
    Plugin p;
    if (!find(id, &p) || p.origin == QLatin1String("app")) {
        *error = p.origin == QLatin1String("app") ? QStringLiteral("%1 comes with the app: it can be turned off").arg(id)
                                                   : QStringLiteral("no plugin %1").arg(id);
        return false;
    }
    if (p.origin == QLatin1String("installed")) {
        QDir(installDir() + '/' + id).removeRecursively();
        QDir(installDir() + QStringLiteral("/.previous/") + id).removeRecursively();
    }
    if (!keepData)
        QDir(dataFolder(id)).removeRecursively();
    QJsonObject record = readRecord();
    QJsonObject list = record.value("plugins").toObject();
    list.remove(id);
    record["plugins"] = list;
    return writeRecord(record, error);
}

inline bool hasPrevious(const QString &id) {
    return readRecord().value("plugins").toObject().value(id).toObject().contains("previous") &&
           QFileInfo(installDir() + QStringLiteral("/.previous/") + id + QStringLiteral("/plugin.json")).exists();
}

// Go back to the version an update replaced (the two swap places).
inline bool goBack(const QString &id, QString *error) {
    if (!hasPrevious(id)) {
        *error = QStringLiteral("there is no earlier version of %1 to go back to").arg(id);
        return false;
    }
    const QString current = installDir() + '/' + id, previous = installDir() + QStringLiteral("/.previous/") + id;
    QJsonObject record = readRecord();
    QJsonObject list = record.value("plugins").toObject();
    QJsonObject now = list.value(id).toObject();
    QJsonObject before = now.value("previous").toObject();
    now.remove("previous");
    if (now.value("origin").toString() == QLatin1String("development")) {
        // From a development folder back to the installed copy: the folder is left alone, and is
        // nothing to keep here (pick it again to go back to it).
        if (!QDir().rename(previous, current)) {
            *error = QStringLiteral("could not put the installed copy back");
            return false;
        }
    } else {
        const QString swap = previous + QStringLiteral(".swap");
        QDir(swap).removeRecursively();
        if (!QDir().rename(current, swap) || !QDir().rename(previous, current) || !QDir().rename(swap, previous)) {
            *error = QStringLiteral("could not swap the two versions");
            return false;
        }
        before["previous"] = now;
    }
    before["on"] = now.value("on");
    list[id] = before;
    record["plugins"] = list;
    return writeRecord(record, error);
}

// ---- in words --------------------------------------------------------------------------------

inline QString permissionText(const QJsonObject &p) {
    const QString kind = p.value("kind").toString();
    if (kind == QLatin1String("app")) {
        const QString name = p.value("name").toString(p.value("id").toString());
        const QString how = p.value("how").toString();
        // On this Mac only if it says so exactly: a Unix socket, a program, or this Mac's own address.
        const QUrl url(how);
        const QString host = url.host().toLower();
        const bool here = how.startsWith(QLatin1String("unix:")) || how == QLatin1String("stdio") ||
                          ((url.scheme() == QLatin1String("http") || url.scheme() == QLatin1String("https")) &&
                           url.userInfo().isEmpty() &&
                           (host == QLatin1String("127.0.0.1") || host == QLatin1String("localhost") ||
                            host == QLatin1String("::1")));
        return QStringLiteral("talks to %1 %2").arg(name, here ? QStringLiteral("on this Mac")
                                                               : QStringLiteral("over the network (%1)").arg(how));
    }
    static const QMap<QString, QString> words{
        {"storage", "its own storage folder"},
        {"chat.read", "reads your chats' messages, tool calls and run reports"},
        {"chat.write", "puts text in a chat's input box, or a note the model sees"},
        {"chat.send", "sends messages to the model (which uses your plan or API credit)"},
        {"workspace", "reads and writes a chat's workspace"},
        {"files", "reads files you attach to chats"},
        {"network", "uses the network"},
        {"sandbox", "runs code in a chat's sandbox, through the usual approval cards"}};
    return words.value(kind, QStringLiteral("%1 (not known to this version)").arg(kind));
}

inline QString contributionText(const Contribution &c) {
    if (c.kind == QLatin1String("tool-server"))
        return QStringLiteral("an MCP server preset, %1, offered when you add a server").arg(c.id);
    if (c.kind == QLatin1String("system"))
        return QStringLiteral("a sandbox system, %1 (%2)")
            .arg(c.json.value("system").toObject().value("name").toString(c.id), c.id);
    if (c.kind == QLatin1String("switch"))
        return QStringLiteral("a sandbox switch: %1 (off until you turn it on)").arg(c.json.value("name").toString(c.id));
    const QString title = c.json.value("title").toString(c.id);
    if (c.kind == QLatin1String("command"))
        return QStringLiteral("a command, /%1: %2%3").arg(c.json.value("slash").toString(c.id), title,
                                                          c.json.value("run").toBool() ? QStringLiteral(" (its program answers)")
                                                                                       : QString());
    if (c.kind == QLatin1String("file-action"))
        return QStringLiteral("a file action, %1, offered on files it matches").arg(title);
    if (c.kind == QLatin1String("chat-preset"))
        return QStringLiteral("a chat preset, %1, offered on the start page").arg(title);
    if (c.kind == QLatin1String("panel"))
        return QStringLiteral("a panel, %1, on a chat's Plugins tab").arg(title);
    if (c.kind == QLatin1String("card"))
        return QStringLiteral("a card: how results of %1 are shown").arg(c.json.value("tool").toString());
    if (c.kind == QLatin1String("settings"))
        return QStringLiteral("settings of its own, here under the plugin");
    if (c.kind == QLatin1String("sandbox-backend"))
        return QStringLiteral("a code runner sandbox, %1 (%2), offered once it passes the checks").arg(
            title, c.json.value("isolation").toString());
    return c.kind + ' ' + c.id;
}

} // namespace plugins
