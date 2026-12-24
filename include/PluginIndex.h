#pragma once
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>
#include <functional>
#include "Plugins.h"

// Plugin indexes (docs/plugins.md, phase 4): JSON lists of plugins, each version with where to
// download it and its SHA-256. The app fetches an index only when you browse plugins, and once a
// day to say which installed plugins have a newer version (that can be turned off); it sends
// nothing but the request. A download is installed only if its SHA-256 is the index's, and only
// after its install page, like any other archive. What an index is and says:
//
//   {"index": 1, "name": "QwO plugins",
//    "plugins": [{"id": "gavcs.reverse-engineering", "name", "description", "author", "license",
//                 "source": "https://…", "reviewed": "2026-12-23",
//                 "versions": [{"version": "0.2.0", "api": "0.2", "app": ">=0.1.0",
//                               "url": "https://…/v0.2.0.tar.gz", "sha256": "…", "size": 17203}]}]}
//
// An entry being listed means whoever keeps that index reviewed that version; the app trusts it no
// further than that. Indexes and these choices are kept in plugins.json.
namespace pluginindex {

inline QString officialIndex() { return QStringLiteral("https://raw.githubusercontent.com/gavcs/QwO/main/index/plugins.json"); }

struct Version {
    QString version, api, app, url, sha256;
    qint64 size = 0;
};

struct Entry {
    QString id, name, description, author, license, source, reviewed;
    QString index;                      // the index it is from
    QList<Version> versions;            // newest first
    // The newest version this app can install (its plugin API and app version), or nullptr.
    const Version *best() const;
};

// Where an index or a download may come from: https; a file on this Mac; http only to this Mac.
bool allowedUrl(const QString &url);

// Read an index. Entries that are malformed are left out, each named in `problems`.
QList<Entry> parse(const QByteArray &json, const QString &indexUrl, QStringList *problems);

// The indexes to look in, and the choices about them (plugins.json).
QStringList indexes();
bool setIndexes(const QStringList &urls, QString *error);
bool checksUpdates();
bool setChecksUpdates(bool on, QString *error);
bool dueForCheck();                     // the daily check: on, and not in the last 24 hours
bool markChecked(const QJsonObject &updates, QString *error);   // when, and what was newer
QJsonObject knownUpdates();             // {id: {"version", "index"}} from the last check

// Installed plugins (from an archive, not in development) that an index has a newer version of.
struct Update {
    plugins::Plugin plugin;
    Entry entry;
    Version version;
};
QList<Update> updates(const QList<Entry> &entries);

// Fetch the indexes (all of them, at once): `done` gets every entry, newest index first when two
// list one id, and what went wrong with each that couldn't be read.
void fetch(const QStringList &urls, std::function<void(const QList<Entry> &, const QStringList &errors)> done);

// Download a version to the staging folder: `done` gets the file (its SHA-256 is the index's) or
// why not. `progress` gets bytes so far. At most the plugin size limit.
void download(const Version &v, std::function<void(qint64 received, qint64 total)> progress,
              std::function<void(const QString &file, const QString &error)> done);

// After it was installed from an index: where it came from (for updates), in its record.
bool rememberIndex(const QString &id, const QString &index, QString *error);

} // namespace pluginindex
