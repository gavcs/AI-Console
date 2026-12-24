#include "AppUpdate.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcess>
#include <QRegularExpression>
#include <QSaveFile>
#include <QTimer>
#include <QUrl>

#include "Paths.h"
#include "PluginIndex.h"
#include "Plugins.h"
#include "Runtime.h"
#include "Settings.h"

namespace {
constexpr qint64 kMaxRelease = 2ll << 20;       // the release's JSON (its notes and assets)
constexpr qint64 kMaxSums = 64ll << 10;
constexpr qint64 kMaxDmg = 1ll << 30;
constexpr int kTimeoutMs = 30000;               // with nothing received for this long, it gives up
} // namespace

namespace appupdate {
namespace {
const char kPrevious[] = ".QwO-previous.app";
const char kStaged[] = ".QwO-update.app";
const char kFailed[] = ".QwO-failed.app";

QString beside(const QString &bundle, const char *name) {
    return QFileInfo(bundle).absolutePath() + '/' + QLatin1String(name);
}

// Deletes only the app's own leftovers beside it, never anything else.
void removeLeftover(const QString &path) {
    const QString name = QFileInfo(path).fileName();
    if (name == QLatin1String(kPrevious) || name == QLatin1String(kStaged) || name == QLatin1String(kFailed))
        QDir(path).removeRecursively();
}

QString readText(const QString &path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.read(4096)).trimmed() : QString();
}

void writeText(const QString &path, const QString &text) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QSaveFile f(path);
    if (f.open(QIODevice::WriteOnly)) {
        f.write(text.toUtf8() + '\n');
        f.commit();
    }
}

QString run(const QString &program, const QStringList &args, bool stderrToo = false) {
    QProcess p;
    if (stderrToo)
        p.setProcessChannelMode(QProcess::MergedChannels);
    p.start(program, args);
    if (!p.waitForFinished(20000)) {
        p.kill();
        p.waitForFinished(2000);
        return {};
    }
    return QString::fromUtf8(p.readAllStandardOutput());
}
} // namespace

QString latestUrl() {
    const QByteArray env = qgetenv("AI_CONSOLE_UPDATE_URL");
    return env.isEmpty() ? QStringLiteral("https://api.github.com/repos/gavcs/QwO/releases/latest")
                         : QString::fromLocal8Bit(env);
}

QString releasesPage() { return QStringLiteral("https://github.com/gavcs/QwO/releases"); }

QString readableNotes(const QString &markdown) {
    static const QRegularExpression comment(QStringLiteral("<!--.*?-->"),
                                            QRegularExpression::DotMatchesEverythingOption);
    static const QRegularExpression summary(QStringLiteral("<summary>(.*?)</summary>"),
                                            QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression tag(QStringLiteral("</?[A-Za-z][A-Za-z0-9-]*(\\s[^<>]*)?/?>"));
    QStringList out;
    bool code = false;
    QString text = markdown;
    text.remove(comment);
    for (QString line : text.split('\n')) {
        if (line.trimmed().startsWith(QLatin1String("```"))) {
            code = !code;
            out << line;
            continue;
        }
        if (!code) {
            line.replace(summary, QStringLiteral("**\\1**"));
            line.remove(tag);
            if (line.trimmed().isEmpty() && !out.isEmpty() && out.last().trimmed().isEmpty())
                continue;                           // a removed tag leaves no extra blank line
        }
        out << line;
    }
    return out.join('\n').trimmed();
}

Release parse(const QByteArray &json, QString *error) {
    Release r;
    QJsonParseError pe;
    const QJsonObject o = QJsonDocument::fromJson(json, &pe).object();
    if (pe.error != QJsonParseError::NoError || o.isEmpty()) {
        *error = QStringLiteral("GitHub's answer couldn't be read");
        return r;
    }
    if (o["draft"].toBool() || o["prerelease"].toBool()) {
        *error = QStringLiteral("the newest release is a draft or a pre-release");
        return r;
    }
    static const QRegularExpression tag(QStringLiteral("^v?(\\d+\\.\\d+\\.\\d+)$"));
    const QRegularExpressionMatch m = tag.match(o["tag_name"].toString());
    if (!m.hasMatch()) {
        *error = QStringLiteral("the newest release's tag (%1) isn't a version").arg(o["tag_name"].toString());
        return r;
    }
    r.version = m.captured(1);
    r.tag = o["tag_name"].toString();
    r.name = o["name"].toString();
    r.notes = o["body"].toString();
    r.page = o["html_url"].toString();
    r.dmgName = QStringLiteral("QwO-%1-universal.dmg").arg(r.version);
    for (const QJsonValue &a : o["assets"].toArray()) {
        const QString name = a["name"].toString(), url = a["browser_download_url"].toString();
        if (!pluginindex::allowedUrl(url))
            continue;
        if (name == r.dmgName) {
            r.dmgUrl = url;
            r.dmgSize = a["size"].toVariant().toLongLong();
        } else if (name == QLatin1String("SHA256SUMS")) {
            r.sumsUrl = url;
        }
    }
    if (!r.valid())
        *error = QStringLiteral("QwO %1's release has no %2 and SHA256SUMS to update from").arg(r.version, r.dmgName);
    return r;
}

bool isNewer(const Release &r, const QString &than) {
    return !r.version.isEmpty() && plugins::compareVersions(r.version, than) > 0;
}

QString updatesDir() { return paths::dataDir() + QStringLiteral("/updates"); }

bool dueForCheck() {
    const QDateTime last = QDateTime::fromString(readText(updatesDir() + "/checked"), Qt::ISODate);
    return !last.isValid() || last.secsTo(QDateTime::currentDateTimeUtc()) >= 24 * 3600 ||
           last > QDateTime::currentDateTimeUtc().addSecs(3600);      // a clock that went back
}

void markChecked() { writeText(updatesDir() + "/checked", QDateTime::currentDateTimeUtc().toString(Qt::ISODate)); }

QString runningBundle() {
    QDir d(QCoreApplication::applicationDirPath());        // …/QwO.app/Contents/MacOS
    if (d.dirName() != QLatin1String("MacOS") || !d.cdUp() || d.dirName() != QLatin1String("Contents") || !d.cdUp())
        return {};
    return d.absolutePath().endsWith(QLatin1String(".app")) ? d.absolutePath() : QString();
}

QString cantReplace(const QString &bundle, bool developmentBuild) {
    if (developmentBuild)
        return QStringLiteral("this is a development build: it updates from its source, not from GitHub");
    if (bundle.isEmpty())
        return QStringLiteral("QwO isn't running from its app, so there is nothing to replace");
    if (bundle.contains(QLatin1String("/AppTranslocation/")))
        return QStringLiteral("macOS is running QwO from a temporary copy. Move QwO to your Applications folder, "
                              "open it from there, and update again");
    if (bundle.startsWith(QLatin1String("/Volumes/")) && !QFileInfo(QFileInfo(bundle).absolutePath()).isWritable())
        return QStringLiteral("QwO is running from its disk image. Drag it to your Applications folder, open it "
                              "from there, and update again");
    if (!QFileInfo(QFileInfo(bundle).absolutePath()).isWritable())
        return QStringLiteral("QwO can't write to %1, where it is. Download the new version from %2 instead")
            .arg(QDir::toNativeSeparators(QFileInfo(bundle).absolutePath()), releasesPage());
    return {};
}

QString bundleValue(const QString &bundle, const QString &key) {
    return run(QStringLiteral("/usr/libexec/PlistBuddy"),
               {QStringLiteral("-c"), QStringLiteral("Print :%1").arg(key), bundle + "/Contents/Info.plist"}).trimmed();
}

QString teamId(const QString &bundle) {
    const QString out = run(QStringLiteral("/usr/bin/codesign"), {"-dv", "--verbose=2", bundle}, true);
    static const QRegularExpression team(QStringLiteral("^TeamIdentifier=(\\S+)$"), QRegularExpression::MultilineOption);
    const QString id = team.match(out).captured(1);
    return id == QLatin1String("not") || id == QLatin1String("not set") ? QString() : id;
}

QString listedSha256(const QByteArray &sums, const QString &name) {
    static const QRegularExpression line(QStringLiteral("^([0-9a-fA-F]{64})\\s+\\*?(.+)$"));
    for (const QByteArray &raw : sums.split('\n')) {
        const QRegularExpressionMatch m = line.match(QString::fromUtf8(raw).trimmed());
        if (m.hasMatch() && m.captured(2).trimmed() == name)
            return m.captured(1).toLower();
    }
    return {};
}

QString swapScript() {
    // Arguments: QwO's pid, the app, the new copy, the updates folder, the new version, reopen (1 or 0),
    // and for tests: how long to wait for the new copy to start (in 0.2 s steps; 450 = 90 s) and what
    // opens an app (open).
    return QStringLiteral(R"SH(#!/bin/sh
# QwO's updater (src/AppUpdate.cpp): puts a checked new copy of QwO in place once QwO has quit.
pid=$1 app=$2 new=$3 dir=$4 ver=$5 reopen=$6 wait=${7:-450} opener=${8:-open}
parent=${app%/*}
old="$parent/.QwO-previous.app"
log() { printf '%s %s\n' "$(date -u +%Y-%m-%dT%H:%M:%SZ)" "$*" >> "$dir/update.log"; }
failed() { printf 'failed %s\n' "$*" > "$dir/result"; log "failed: $*"; exit 1; }
log "waiting for QwO ($pid) to quit, to put $ver in place"
i=0
while kill -0 "$pid" 2>/dev/null; do
    sleep 0.2; i=$((i + 1))
    [ "$i" -lt 1500 ] || failed "QwO didn't quit within five minutes"
done
[ -d "$new/Contents" ] || failed "the new copy ($new) is gone"
[ -e "$parent/.QwO-previous.app" ] && rm -rf "$parent/.QwO-previous.app"
mv "$app" "$old" || failed "QwO couldn't be moved aside in $parent"
if ! mv "$new" "$app"; then
    mv "$old" "$app"
    failed "the new copy couldn't be put in place in $parent"
fi
rm -f "$dir/started"
printf '%s\n' "$ver" > "$dir/swapped"
log "QwO $ver is in place"
[ "$reopen" = 1 ] || exit 0
"$opener" "$app"
i=0
while [ ! -e "$dir/started" ] && [ "$i" -lt "$wait" ]; do sleep 0.2; i=$((i + 1)); done
[ -e "$dir/started" ] && exit 0
# It didn't start: the old copy goes back.
[ -e "$parent/.QwO-failed.app" ] && rm -rf "$parent/.QwO-failed.app"
mv "$app" "$parent/.QwO-failed.app" && mv "$old" "$app"
rm -f "$dir/swapped"
"$opener" "$app"
failed "QwO $ver didn't start, so the version you had is back"
)SH");
}

QString startUp(const QString &version, const QString &bundle) {
    const QString dir = updatesDir();
    QString said;
    if (QFileInfo::exists(dir + "/swapped")) {
        if (readText(dir + "/swapped") == version) {
            writeText(dir + "/started", version);
            if (!bundle.isEmpty())
                removeLeftover(beside(bundle, kPrevious));
            said = QStringLiteral("QwO was updated to %1.").arg(version);
        }
        QFile::remove(dir + "/swapped");
    }
    if (const QString result = readText(dir + "/result"); result.startsWith(QLatin1String("failed ")))
        said = QStringLiteral("The last update didn't finish: %1.").arg(result.mid(7));
    QFile::remove(dir + "/result");
    if (!bundle.isEmpty()) {                 // what an update that never finished left beside the app
        removeLeftover(beside(bundle, kStaged));
        removeLeftover(beside(bundle, kFailed));
    }
    for (const QString &f : QDir(dir).entryList({QStringLiteral("*.dmg"), QStringLiteral("*.part")}, QDir::Files))
        QFile::remove(dir + '/' + f);
    return said;
}

} // namespace appupdate

// ---- the updater ----------------------------------------------------------------------------

namespace {
QNetworkAccessManager &net() {
    static QNetworkAccessManager *m = new QNetworkAccessManager(qApp);
    return *m;
}

QNetworkRequest request(const QString &url) {
    QNetworkRequest r{QUrl(url)};
    r.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    r.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("QwO/%1").arg(AI_CONSOLE_VERSION));
    r.setRawHeader("Accept", "application/vnd.github+json");
    r.setTransferTimeout(kTimeoutMs);
    return r;
}

QString replyError(QNetworkReply *reply) {
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (status >= 400)
        return QStringLiteral("HTTP %1").arg(status);
    return reply->error() == QNetworkReply::NoError ? QString() : reply->errorString();
}
} // namespace

AppUpdater &AppUpdater::instance() {
    static AppUpdater *u = new AppUpdater;
    return *u;
}

void AppUpdater::setBundle(const QString &bundle, const QString &version) {
    m_bundle = bundle;
    m_version = version;
}

void AppUpdater::reset() {
    cancel();
    m_release = {};
    m_staged.clear();
    m_installStarted = false;
    m_manual = false;
    set(State::Idle);
}

QString AppUpdater::bundle() const { return m_bundle.isEmpty() ? appupdate::runningBundle() : m_bundle; }
QString AppUpdater::version() const { return m_version.isEmpty() ? QStringLiteral(AI_CONSOLE_VERSION) : m_version; }

void AppUpdater::set(State s, const QString &error) {
    m_state = s;
    m_error = error;
    emit changed();
}

void AppUpdater::fail(const QString &error) {
    if (m_file) {
        m_file->remove();
        m_file.reset();
    }
    set(State::Failed, error);
}

void AppUpdater::check(bool manual) {
    if (m_state == State::Checking || m_state == State::Downloading || m_state == State::Preparing ||
        m_state == State::Ready) {
        m_manual = m_manual || manual;
        emit changed();                       // it shows what it is doing already
        return;
    }
    m_manual = manual;
    set(State::Checking);
    QNetworkReply *reply = net().get(request(appupdate::latestUrl()));
    m_reply = reply;
    connect(reply, &QNetworkReply::downloadProgress, reply, [reply](qint64 got, qint64) {
        if (got > kMaxRelease)
            reply->abort();
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        reply->deleteLater();
        if (const QString why = replyError(reply); !why.isEmpty()) {
            fail(QStringLiteral("couldn't ask GitHub for the newest version (%1)").arg(why));
            return;
        }
        QString why;
        const appupdate::Release r = appupdate::parse(reply->readAll(), &why);
        appupdate::markChecked();
        if (!why.isEmpty()) {
            fail(why);
            return;
        }
        m_release = r;
        if (!appupdate::isNewer(r, version())) {
            set(State::UpToDate);
            return;
        }
        set(State::Available);
        if (!m_manual && settings::current().autoUpdate)
            download();
    });
}

void AppUpdater::download() {
    if (m_state != State::Available && m_state != State::Failed)
        return;
    if (!m_release.valid()) {
        fail(QStringLiteral("there is no release to download"));
        return;
    }
    const QString why = appupdate::cantReplace(bundle(), m_bundle.isEmpty() && runtime::url().isEmpty());
    if (!why.isEmpty()) {
        fail(why);
        return;
    }
    set(State::Downloading);
    fetchSums();
}

void AppUpdater::fetchSums() {
    QNetworkReply *reply = net().get(request(m_release.sumsUrl));
    m_reply = reply;
    connect(reply, &QNetworkReply::downloadProgress, reply, [reply](qint64 got, qint64) {
        if (got > kMaxSums)
            reply->abort();
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        reply->deleteLater();
        if (m_state != State::Downloading)
            return;                                   // cancelled
        if (const QString why = replyError(reply); !why.isEmpty()) {
            fail(QStringLiteral("couldn't download SHA256SUMS (%1)").arg(why));
            return;
        }
        const QString sha = appupdate::listedSha256(reply->readAll(), m_release.dmgName);
        if (sha.isEmpty()) {
            fail(QStringLiteral("the release's SHA256SUMS doesn't list %1").arg(m_release.dmgName));
            return;
        }
        fetchDmg(sha);
    });
}

void AppUpdater::fetchDmg(const QString &sha256) {
    QDir().mkpath(appupdate::updatesDir());
    const QString path = appupdate::updatesDir() + '/' + m_release.dmgName + QStringLiteral(".part");
    m_file = std::make_shared<QFile>(path);
    if (!m_file->open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        fail(QStringLiteral("can't write %1: %2").arg(QDir::toNativeSeparators(path), m_file->errorString()));
        return;
    }
    auto hash = std::make_shared<QCryptographicHash>(QCryptographicHash::Sha256);
    QNetworkReply *reply = net().get(request(m_release.dmgUrl));
    m_reply = reply;
    const std::shared_ptr<QFile> file = m_file;
    connect(reply, &QNetworkReply::readyRead, reply, [reply, file, hash] {
        const QByteArray chunk = reply->readAll();
        hash->addData(chunk);
        if (file->write(chunk) != chunk.size() || file->size() > kMaxDmg)
            reply->abort();
    });
    connect(reply, &QNetworkReply::downloadProgress, this, [this](qint64 got, qint64 total) {
        emit progress(got, total > 0 ? total : m_release.dmgSize);
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply, file, hash, sha256, path] {
        reply->deleteLater();
        if (m_state != State::Downloading || file != m_file)
            return;                                   // cancelled
        const QByteArray rest = reply->readAll();
        hash->addData(rest);
        file->write(rest);
        file->close();
        if (file->size() > kMaxDmg) {
            fail(QStringLiteral("the download is larger than 1 GB"));
            return;
        }
        if (const QString why = replyError(reply); !why.isEmpty()) {
            fail(QStringLiteral("the download failed (%1)").arg(why));
            return;
        }
        if (QString::fromLatin1(hash->result().toHex()) != sha256) {
            fail(QStringLiteral("the download's SHA-256 isn't the one the release lists, so it wasn't used"));
            return;
        }
        const QString dmg = path.chopped(5);              // without .part
        QFile::remove(dmg);
        if (!QFile::rename(path, dmg)) {
            fail(QStringLiteral("can't keep the download in %1").arg(QDir::toNativeSeparators(appupdate::updatesDir())));
            return;
        }
        m_file.reset();
        prepare(dmg);
    });
}

void AppUpdater::prepare(const QString &dmg) {
    set(State::Preparing);
    const QString dest = QFileInfo(bundle()).absolutePath() + QStringLiteral("/.QwO-update.app");
    QDir(dest).removeRecursively();                       // an earlier one that wasn't used
    // Mount it read-only and out of sight, copy the app out, unmount it, check the copy's signature.
    static const QString script = QStringLiteral(R"SH(
dmg=$1 dest=$2 dir=$3
mnt=$(mktemp -d "$dir/mount.XXXXXX") || exit 1
if ! hdiutil attach -nobrowse -readonly -noautoopen -mountpoint "$mnt" "$dmg" >/dev/null 2>&1; then
    rmdir "$mnt"; echo "the disk image couldn't be opened"; exit 1
fi
ok=0
[ -d "$mnt/QwO.app" ] && ditto "$mnt/QwO.app" "$dest" && ok=1
hdiutil detach "$mnt" -quiet >/dev/null 2>&1 || hdiutil detach "$mnt" -force -quiet >/dev/null 2>&1
rmdir "$mnt" 2>/dev/null
[ "$ok" = 1 ] || { echo "the disk image has no QwO.app"; exit 1; }
codesign --verify --deep --strict "$dest" >/dev/null 2>&1 || { echo "its signature doesn't check out"; exit 1; }
)SH");
    auto *p = new QProcess(this);
    m_proc = p;
    p->setProcessChannelMode(QProcess::MergedChannels);
    connect(p, &QProcess::finished, this, [this, p, dmg](int code, QProcess::ExitStatus status) {
        p->deleteLater();
        prepared(dmg, status == QProcess::NormalExit ? code : -1, QString::fromUtf8(p->readAll()).trimmed());
    });
    p->start(QStringLiteral("/bin/sh"), {"-c", script, "qwo-prepare", dmg, dest, appupdate::updatesDir()});
}

void AppUpdater::prepared(const QString &dmg, int exitCode, const QString &output) {
    QFile::remove(dmg);
    const QString dest = QFileInfo(bundle()).absolutePath() + QStringLiteral("/.QwO-update.app");
    if (m_state != State::Preparing) {
        QDir(dest).removeRecursively();
        return;                                           // cancelled
    }
    QString why;
    if (exitCode != 0)
        why = output.isEmpty() ? QStringLiteral("the new copy couldn't be taken out of its disk image") : output;
    const QString id = why.isEmpty() ? appupdate::bundleValue(dest, "CFBundleIdentifier") : QString();
    const QString ver = why.isEmpty() ? appupdate::bundleValue(dest, "CFBundleShortVersionString") : QString();
    if (why.isEmpty() && id != QLatin1String(appupdate::kBundleId))
        why = QStringLiteral("the app in the disk image isn't QwO (%1)").arg(id.isEmpty() ? QStringLiteral("no bundle id") : id);
    else if (why.isEmpty() && ver != m_release.version)
        why = QStringLiteral("the app in the disk image is %1, not %2").arg(ver, m_release.version);
    if (why.isEmpty()) {
        const QString mine = appupdate::teamId(bundle());
        if (!mine.isEmpty() && appupdate::teamId(dest) != mine)
            why = QStringLiteral("the new copy isn't signed by the same developer (team %1)").arg(mine);
    }
    if (!why.isEmpty()) {
        QDir(dest).removeRecursively();
        fail(why);
        return;
    }
    m_staged = dest;
    set(State::Ready);
}

void AppUpdater::cancel() {
    if (m_state != State::Checking && m_state != State::Downloading && m_state != State::Preparing)
        return;
    const State was = m_state;
    m_state = State::Idle;                                // the replies see it and stop
    if (m_reply)
        m_reply->abort();
    if (m_proc)
        m_proc->kill();
    if (m_file) {
        m_file->close();
        m_file->remove();
        m_file.reset();
    }
    set(was == State::Checking ? State::Idle : State::Available);
}

bool AppUpdater::install(bool reopen) {
    if (m_state != State::Ready || m_installStarted)
        return m_installStarted;
    if (!QFileInfo(m_staged + "/Contents").isDir()) {
        fail(QStringLiteral("the prepared copy is gone; download it again"));
        return false;
    }
    const QString script = appupdate::updatesDir() + QStringLiteral("/swap.sh");
    QSaveFile f(script);
    if (!f.open(QIODevice::WriteOnly) || f.write(appupdate::swapScript().toUtf8()) < 0 || !f.commit()) {
        fail(QStringLiteral("can't write the updater to %1").arg(QDir::toNativeSeparators(script)));
        return false;
    }
    QFile::setPermissions(script, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
    const bool started = QProcess::startDetached(
        QStringLiteral("/bin/sh"),
        {script, QString::number(QCoreApplication::applicationPid()), bundle(), m_staged, appupdate::updatesDir(),
         m_release.version, reopen ? QStringLiteral("1") : QStringLiteral("0")});
    if (!started) {
        fail(QStringLiteral("the updater couldn't be started"));
        return false;
    }
    m_installStarted = true;
    if (reopen)
        QTimer::singleShot(0, qApp, &QCoreApplication::quit);
    return true;
}

void AppUpdater::installOnQuit() {
    if (m_state == State::Ready && !m_installStarted)
        install(false);
}
