#pragma once
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QSettings>
#include <QStandardPaths>
#include <QString>

// ---------------------------------------------------------------------------
// Where the app keeps things, following Apple's conventions for a Mac app
// (the same on every macOS version it runs on):
//
//   ~/Library/Application Support/<bundle id>/   what it creates and manages for
//                                                you: settings, MCP servers, saved
//                                                sessions, working files
//   ~/Library/Caches/<bundle id>/                things it can make again
//   ~/Library/Preferences/<bundle id>.plist      small choices (QSettings): the
//                                                last model, ticked servers, the
//                                                window's size
//   ~/Documents/AI Console/scripts               scripts you ask it to write (yours
//                                                to keep; Settings > Scripts folder)
//
// The bundle id is also the app's CFBundleIdentifier (packaging/make_app.sh
// reads it from here).
// ---------------------------------------------------------------------------

#define AI_CONSOLE_BUNDLE_ID "io.github.gavcs.ai-console"

namespace paths {

// QSettings names its file after the organization's domain and the app's name:
// "gavcs.github.io" + "ai-console" gives io.github.gavcs.ai-console.plist.
inline void setIdentity() {
    QCoreApplication::setOrganizationName(QStringLiteral("AI Console"));
    QCoreApplication::setOrganizationDomain(QStringLiteral("gavcs.github.io"));
    QCoreApplication::setApplicationName(QStringLiteral("ai-console"));
}

inline QString ensured(const QString &dir) {
    QDir().mkpath(dir);
    return dir;
}

// AI_CONSOLE_DATA_DIR moves everything elsewhere (the tests use a temp folder).
inline QString dataDir() {
    const QByteArray override = qgetenv("AI_CONSOLE_DATA_DIR");
    if (!override.isEmpty())
        return ensured(QString::fromLocal8Bit(override));
    return ensured(QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) +
                   QStringLiteral("/" AI_CONSOLE_BUNDLE_ID));
}

inline QString cacheDir() {
    const QByteArray override = qgetenv("AI_CONSOLE_DATA_DIR");
    if (!override.isEmpty())
        return ensured(QString::fromLocal8Bit(override) + QStringLiteral("/cache"));
    return ensured(QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation) +
                   QStringLiteral("/" AI_CONSOLE_BUNDLE_ID));
}

// Move what is in `old` into `now`, entry by entry: anything `now` already has
// is left where it is (in `old`), and `old` (then its parent, `oldParent`) is
// removed only once it is empty.
inline void moveFolder(const QString &old, const QString &now, const QString &oldParent = QString()) {
    if (!QFileInfo(old).isDir())
        return;
    QDir().mkpath(now);
    QDir from(old);
    for (const QString &name : from.entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot))
        if (!QFileInfo::exists(now + '/' + name))
            QDir().rename(old + '/' + name, now + '/' + name);       // same disk: a move, not a copy
    if (from.isEmpty(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot)) {
        QDir().rmdir(old);
        if (!oldParent.isEmpty())
            QDir().rmdir(oldParent);                                   // only if nothing else is in it
    }
}

// Copy the choices kept by QSettings, if the new place has none yet, and empty the old one.
inline void moveSettings(QSettings &before, QSettings &after) {
    if (before.allKeys().isEmpty() || !after.allKeys().isEmpty())
        return;
    for (const QString &key : before.allKeys())
        after.setValue(key, before.value(key));
    after.sync();
    before.clear();
    before.sync();
}

// Earlier builds kept their data in ~/Library/Application Support/AI
// Console/AI Console and their choices in com.ai-console.AI Console.plist.
// Move them to the places above, once.
inline void migrateOldData() {
    if (!qEnvironmentVariableIsEmpty("AI_CONSOLE_DATA_DIR"))
        return;
    const QString base = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
    moveFolder(base + QStringLiteral("/AI Console/AI Console"), dataDir(), base + QStringLiteral("/AI Console"));
    QSettings before(QStringLiteral("AI Console"), QStringLiteral("AI Console"));
    QSettings after;
    moveSettings(before, after);
}

} // namespace paths
