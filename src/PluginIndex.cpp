#include "PluginIndex.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QRegularExpression>
#include <QTimer>
#include <QUrl>
#include <QUuid>
#include <algorithm>
#include <memory>

namespace pluginindex {
namespace {
constexpr qint64 kMaxIndex = 2ll << 20;
constexpr int kTimeoutMs = 20000;

QNetworkAccessManager &net() {
    static QNetworkAccessManager *m = new QNetworkAccessManager(qApp);
    return *m;
}

QNetworkRequest request(const QUrl &url) {
    QNetworkRequest r(url);
    // Followed only to as safe a place (https stays https); and nothing about you but the request.
    r.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    r.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("QwO/%1").arg(plugins::appVersion()));
    r.setTransferTimeout(kTimeoutMs);
    return r;
}
} // namespace

const Version *Entry::best() const {
    for (const Version &v : versions) {
        const bool appOk = !v.app.startsWith(QLatin1String(">=")) ||
                           plugins::compareVersions(plugins::appVersion(), v.app.mid(2).trimmed()) >= 0;
        if (plugins::apis().contains(v.api) && appOk)
            return &v;
    }
    return nullptr;
}

bool allowedUrl(const QString &text) {
    const QUrl url(text);
    if (!url.isValid() || !url.userInfo().isEmpty())
        return false;
    const QString scheme = url.scheme().toLower(), host = url.host().toLower();
    return scheme == QLatin1String("https") || (scheme == QLatin1String("file") && url.isLocalFile()) ||
           (scheme == QLatin1String("http") && (host == QLatin1String("127.0.0.1") || host == QLatin1String("localhost")));
}

QList<Entry> parse(const QByteArray &json, const QString &indexUrl, QStringList *problems) {
    QList<Entry> out;
    QJsonParseError pe;
    const QJsonObject o = QJsonDocument::fromJson(json, &pe).object();
    if (pe.error != QJsonParseError::NoError || o.value("index").toInt() != 1) {
        *problems << QStringLiteral("%1 isn't a plugin index (format 1)").arg(indexUrl);
        return out;
    }
    static const QRegularExpression semver(QStringLiteral("^\\d+\\.\\d+\\.\\d+([-+][0-9A-Za-z.-]+)?$"));
    static const QRegularExpression sha(QStringLiteral("^[0-9a-f]{64}$"));
    for (const QJsonValue &v : o.value("plugins").toArray()) {
        const QJsonObject p = v.toObject();
        Entry e;
        const auto text = [&](const char *key, int max) { return p.value(QLatin1String(key)).toString().trimmed().left(max); };
        e.id = text("id", 102);
        e.name = text("name", 60);
        e.description = text("description", 300);
        e.author = text("author", 60);
        e.license = text("license", 60);
        e.source = text("source", 300);
        e.reviewed = text("reviewed", 20);
        e.index = indexUrl;
        if (!plugins::idPattern().match(e.id).hasMatch() || e.name.isEmpty() ||
            !e.source.startsWith(QLatin1String("https://"))) {
            *problems << QStringLiteral("%1: an entry without a valid id, name or https source (%2)").arg(indexUrl, e.id);
            continue;
        }
        for (const QJsonValue &vv : p.value("versions").toArray()) {
            const QJsonObject x = vv.toObject();
            Version ver{x.value("version").toString(), x.value("api").toString(), x.value("app").toString(),
                        x.value("url").toString(), x.value("sha256").toString().toLower(),
                        x.value("size").toVariant().toLongLong()};
            if (!semver.match(ver.version).hasMatch() || !sha.match(ver.sha256).hasMatch() || !allowedUrl(ver.url) ||
                ver.size < 0 || ver.size > plugins::MAX_PLUGIN_BYTES) {
                *problems << QStringLiteral("%1: %2 %3 is left out (its version, address, SHA-256 or size isn't right)")
                                 .arg(indexUrl, e.id, ver.version);
                continue;
            }
            e.versions << ver;
        }
        std::sort(e.versions.begin(), e.versions.end(),
                  [](const Version &a, const Version &b) { return plugins::compareVersions(a.version, b.version) > 0; });
        if (!e.versions.isEmpty())
            out << e;
    }
    return out;
}

// ---- what is kept (plugins.json) -----------------------------------------------------------------

QStringList indexes() {
    const QJsonObject r = plugins::readRecord();
    if (!r.contains("indexes"))
        return {officialIndex()};
    QStringList out;
    for (const QJsonValue &v : r.value("indexes").toArray())
        if (allowedUrl(v.toString()))
            out << v.toString();
    return out;
}

static bool setField(const char *key, const QJsonValue &value, QString *error) {
    QJsonObject r = plugins::readRecord();
    r[QLatin1String(key)] = value;
    return plugins::writeRecord(r, error);
}

bool setIndexes(const QStringList &urls, QString *error) {
    QJsonArray list;
    for (const QString &u : urls) {
        if (!allowedUrl(u.trimmed())) {
            *error = QStringLiteral("%1 isn't an address an index can be at (https, or a file on this Mac)").arg(u);
            return false;
        }
        if (!list.contains(u.trimmed()))
            list.append(u.trimmed());
    }
    return setField("indexes", list, error);
}

bool checksUpdates() { return plugins::readRecord().value("check_updates").toBool(true); }
bool setChecksUpdates(bool on, QString *error) { return setField("check_updates", on, error); }

bool dueForCheck() {
    if (!checksUpdates())
        return false;
    const QDateTime last = QDateTime::fromString(plugins::readRecord().value("checked_at").toString(), Qt::ISODate);
    return !last.isValid() || last.secsTo(QDateTime::currentDateTimeUtc()) > 24 * 3600;
}

bool markChecked(const QJsonObject &found, QString *error) {
    QJsonObject r = plugins::readRecord();
    r["checked_at"] = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
    r["updates"] = found;
    return plugins::writeRecord(r, error);
}

QJsonObject knownUpdates() { return plugins::readRecord().value("updates").toObject(); }

bool rememberIndex(const QString &id, const QString &index, QString *error) {
    QJsonObject r = plugins::readRecord();
    QJsonObject list = r.value("plugins").toObject();
    QJsonObject mine = list.value(id).toObject();
    mine["index"] = index;
    list[id] = mine;
    r["plugins"] = list;
    QJsonObject ups = r.value("updates").toObject();
    ups.remove(id);                                // what it was told of is installed now
    r["updates"] = ups;
    return plugins::writeRecord(r, error);
}

QList<Update> updates(const QList<Entry> &entries) {
    QList<Update> out;
    for (const plugins::Plugin &p : plugins::all()) {
        if (p.origin != QLatin1String("installed"))
            continue;                              // a development plugin is yours to update
        for (const Entry &e : entries) {
            const Version *best = e.id == p.m.id ? e.best() : nullptr;
            if (best && plugins::compareVersions(best->version, p.m.version) > 0) {
                out.append({p, e, *best});
                break;
            }
        }
    }
    return out;
}

// ---- fetching and downloading -----------------------------------------------------------------

void fetch(const QStringList &urls, std::function<void(const QList<Entry> &, const QStringList &)> done) {
    struct State {
        QList<QList<Entry>> found;
        QStringList errors;
        int left = 0;
        std::function<void(const QList<Entry> &, const QStringList &)> done;
    };
    auto state = std::make_shared<State>();
    state->found.resize(urls.size());
    state->left = int(urls.size());
    state->done = std::move(done);
    const auto finish = [state] {
        if (--state->left > 0)
            return;
        QList<Entry> all;
        QStringList seen;
        for (const QList<Entry> &list : state->found)          // the first index's entry wins
            for (const Entry &e : list)
                if (!seen.contains(e.id)) {
                    seen << e.id;
                    all << e;
                }
        state->done(all, state->errors);
    };
    if (urls.isEmpty()) {
        state->left = 1;
        finish();
        return;
    }
    for (int i = 0; i < urls.size(); ++i) {
        const QString url = urls[i];
        if (!allowedUrl(url)) {
            state->errors << QStringLiteral("%1: not an address an index can be at").arg(url);
            finish();
            continue;
        }
        const QUrl u(url);
        if (u.isLocalFile()) {
            QFile f(u.toLocalFile());
            if (!f.open(QIODevice::ReadOnly) || f.size() > kMaxIndex)
                state->errors << QStringLiteral("%1: can't be read").arg(url);
            else
                state->found[i] = parse(f.readAll(), url, &state->errors);
            QTimer::singleShot(0, qApp, finish);
            continue;
        }
        QNetworkReply *reply = net().get(request(u));
        QObject::connect(reply, &QNetworkReply::downloadProgress, reply, [reply](qint64 got, qint64) {
            if (got > kMaxIndex)
                reply->abort();
        });
        QObject::connect(reply, &QNetworkReply::finished, reply, [reply, state, i, url, finish] {
            reply->deleteLater();
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            if (reply->error() != QNetworkReply::NoError || status >= 400)
                state->errors << QStringLiteral("%1: %2").arg(url, status >= 400 ? QStringLiteral("HTTP %1").arg(status)
                                                                                  : reply->errorString());
            else
                state->found[i] = parse(reply->readAll(), url, &state->errors);
            finish();
        });
    }
}

void download(const Version &v, std::function<void(qint64, qint64)> progress,
              std::function<void(const QString &, const QString &)> done) {
    QDir().mkpath(plugins::stagingDir());
    const QString path = plugins::stagingDir() + QStringLiteral("/download-") +
                         QUuid::createUuid().toString(QUuid::WithoutBraces) +
                         (v.url.endsWith(QLatin1String(".zip")) ? QStringLiteral(".zip")
                          : v.url.endsWith(QLatin1String(".tar.xz")) ? QStringLiteral(".tar.xz")
                                                                       : QStringLiteral(".tar.gz"));
    const auto check = [path, v](QString *why) {
        if (plugins::sha256Of(path) != v.sha256) {
            *why = QStringLiteral("the download's SHA-256 isn't the one the index lists: it was not installed");
            QFile::remove(path);
            return false;
        }
        return true;
    };
    if (!allowedUrl(v.url)) {
        done({}, QStringLiteral("not an address a plugin can be downloaded from: %1").arg(v.url));
        return;
    }
    const QUrl u(v.url);
    if (u.isLocalFile()) {
        QString why;
        if (!QFile::copy(u.toLocalFile(), path))
            why = QStringLiteral("can't read %1").arg(u.toLocalFile());
        else if (check(&why))
            why.clear();
        QTimer::singleShot(0, qApp, [done, path, why] { done(why.isEmpty() ? path : QString(), why); });
        return;
    }
    auto file = std::make_shared<QFile>(path);
    if (!file->open(QIODevice::WriteOnly)) {
        done({}, QStringLiteral("can't write the download: %1").arg(file->errorString()));
        return;
    }
    QNetworkReply *reply = net().get(request(u));
    QObject::connect(reply, &QNetworkReply::readyRead, reply, [reply, file] {
        file->write(reply->readAll());
        if (file->size() > plugins::MAX_PLUGIN_BYTES)
            reply->abort();
    });
    QObject::connect(reply, &QNetworkReply::downloadProgress, reply, [progress](qint64 got, qint64 total) {
        if (progress)
            progress(got, total);
    });
    QObject::connect(reply, &QNetworkReply::finished, reply, [reply, file, path, done, check] {
        reply->deleteLater();
        file->write(reply->readAll());
        file->close();
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        QString why;
        if (file->size() > plugins::MAX_PLUGIN_BYTES)
            why = QStringLiteral("the download is larger than %1 MB").arg(plugins::MAX_PLUGIN_BYTES >> 20);
        else if (reply->error() != QNetworkReply::NoError || status >= 400)
            why = status >= 400 ? QStringLiteral("HTTP %1").arg(status) : reply->errorString();
        if (!why.isEmpty()) {
            QFile::remove(path);
            done({}, QStringLiteral("the download failed: %1").arg(why));
            return;
        }
        if (!check(&why)) {
            done({}, why);
            return;
        }
        done(path, {});
    });
}

} // namespace pluginindex
