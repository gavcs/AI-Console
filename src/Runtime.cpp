#include "Runtime.h"
#include "Paths.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcess>
#include <QProcessEnvironment>
#include <QTemporaryDir>
#include <QTemporaryFile>
#include <QTimer>
#include <QUrl>

// Set by packaging/make_app.sh for a release build (see the Makefile's EXTRA_DEFINES).
#ifndef AI_CONSOLE_RUNTIME_URL
#define AI_CONSOLE_RUNTIME_URL ""
#endif
#ifndef AI_CONSOLE_RUNTIME_SHA256
#define AI_CONSOLE_RUNTIME_SHA256 ""
#endif
#ifndef AI_CONSOLE_RUNTIME_SIZE
#define AI_CONSOLE_RUNTIME_SIZE 0
#endif

namespace {

const char *const kMarker = ".installed";   // written last, into the runtime folder
const char *const kTempPrefix = ".runtime-"; // what an install keeps in the data folder while it works

QString fromEnvOr(const char *name, const char *fallback) {
    const QByteArray v = qgetenv(name).trimmed();
    return v.isEmpty() ? QString::fromUtf8(fallback).trimmed() : QString::fromLocal8Bit(v);
}

// Leftovers of an install that was interrupted (the app quit or crashed during
// it). Only old ones: a newer one may belong to another copy of the app that is
// installing right now (a download that stalls is given up after a minute).
void removeStaleLeftovers() {
    QDir data(paths::dataDir());
    const QDateTime cutoff = QDateTime::currentDateTime().addSecs(-6 * 3600);
    const auto entries = data.entryInfoList({QString::fromLatin1(kTempPrefix) + '*'},
                                            QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot);
    for (const QFileInfo &fi : entries) {
        if (fi.lastModified() > cutoff)
            continue;
        if (fi.isDir() && !fi.isSymLink())
            QDir(fi.absoluteFilePath()).removeRecursively();
        else
            QFile::remove(fi.absoluteFilePath());
    }
}

QString lastLine(const QByteArray &text) {
    const QList<QByteArray> lines = text.trimmed().split('\n');
    QString line = QString::fromLocal8Bit(lines.isEmpty() ? QByteArray() : lines.last()).trimmed();
    if (line.size() > 200)
        line = line.left(200) + QStringLiteral("…");
    return line;
}

} // namespace

namespace runtime {

QString dir() { return paths::dataDir() + QStringLiteral("/runtime"); }

QString pythonBin() {
    const QString d = dir();
    if (QFileInfo::exists(d + '/' + kMarker) && QFileInfo(d + QStringLiteral("/bin/python3")).isExecutable())
        return d + QStringLiteral("/bin");
    return QString();
}

QString url() { return fromEnvOr("AI_CONSOLE_RUNTIME_URL", AI_CONSOLE_RUNTIME_URL); }

QString installedSha256() {
    QFile marker(dir() + '/' + kMarker);
    if (!marker.open(QIODevice::ReadOnly))
        return QString();
    for (const QByteArray &line : marker.read(4096).split('\n'))
        if (line.startsWith("sha256 "))
            return QString::fromLatin1(line.mid(7).trimmed()).toLower();
    return QString();
}

bool stale() {
    // Only when a different one is known to be expected: an install from before the marker
    // named its checksum, or a build with no address, is left alone.
    return downloadable() && !pythonBin().isEmpty() && installedSha256() != sha256();
}

QString sha256() { return fromEnvOr("AI_CONSOLE_RUNTIME_SHA256", AI_CONSOLE_RUNTIME_SHA256).toLower(); }

qint64 size() { return qint64(AI_CONSOLE_RUNTIME_SIZE); }

bool downloadable() { return !url().isEmpty() && !sha256().isEmpty(); }

} // namespace runtime

// ---------------------------------------------------------------------------

RuntimeInstaller::RuntimeInstaller(QObject *parent) : QObject(parent), m_net(new QNetworkAccessManager(this)) {}

RuntimeInstaller::~RuntimeInstaller() {
    if (m_running)
        cleanUp();          // quietly: no signals from a destructor
}

bool RuntimeInstaller::isRunning() const { return m_running; }

void RuntimeInstaller::start() {
    if (m_running)
        return;
    m_running = true;
    m_writeFailed = false;
    m_hash.reset();

    const QUrl source(runtime::url());
    if (!runtime::downloadable() || !source.isValid()) {
        fail(QStringLiteral("This build of the app has no download address for its Python runtime."));
        return;
    }
    removeStaleLeftovers();

    // Straight to a file in the data folder (the archive is ~100 MB): on the
    // same disk as where it is unpacked, so putting it in place is a rename.
    auto *file = new QTemporaryFile(paths::dataDir() + '/' + kTempPrefix + QStringLiteral("download-XXXXXX.tar.xz"), this);
    file->setAutoRemove(false);
    if (!file->open()) {
        const QString why = file->errorString();
        delete file;
        fail(QStringLiteral("Could not save the download in %1: %2").arg(paths::dataDir(), why));
        return;
    }
    m_file = file;
    m_archive = file->fileName();

    QNetworkRequest request(source);
    // A GitHub release download is a redirect to where the file is stored.
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    request.setTransferTimeout(60 * 1000);      // give up when nothing arrives for a minute
    emit status(QStringLiteral("Downloading…"));
    m_reply = m_net->get(request);
    connect(m_reply, &QNetworkReply::readyRead, this, &RuntimeInstaller::onReadyRead);
    connect(m_reply, &QNetworkReply::downloadProgress, this, [this](qint64 received, qint64 total) {
        if (total <= 0)
            total = runtime::size() > 0 ? runtime::size() : -1;
        emit progress(received, total);
    });
    connect(m_reply, &QNetworkReply::finished, this, &RuntimeInstaller::onDownloaded);
}

void RuntimeInstaller::onReadyRead() {
    if (!m_reply || !m_file || m_writeFailed)
        return;
    const QByteArray chunk = m_reply->readAll();
    if (chunk.isEmpty())
        return;
    m_hash.addData(chunk);
    if (m_file->write(chunk) != chunk.size()) {
        m_writeFailed = true;
        fail(QStringLiteral("Could not save the download: %1").arg(m_file->errorString()));
    }
}

void RuntimeInstaller::onDownloaded() {
    if (!m_running || !m_reply)
        return;
    QNetworkReply *reply = m_reply;
    onReadyRead();                                  // whatever is still buffered
    if (!m_running)
        return;
    reply->deleteLater();
    m_reply = nullptr;

    const int httpStatus = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (httpStatus >= 400) {
        const QString reason = reply->attribute(QNetworkRequest::HttpReasonPhraseAttribute).toString();
        fail(QStringLiteral("The download failed: the server answered %1%2 for %3")
                 .arg(httpStatus)
                 .arg(reason.isEmpty() ? QString() : QStringLiteral(" (%1)").arg(reason))
                 .arg(reply->url().toDisplayString()));
        return;
    }
    if (reply->error() != QNetworkReply::NoError) {
        fail(QStringLiteral("The download failed: %1").arg(reply->errorString()));
        return;
    }
    if (!m_file->flush()) {
        fail(QStringLiteral("Could not save the download: %1").arg(m_file->errorString()));
        return;
    }
    m_file->close();

    emit status(QStringLiteral("Checking…"));
    const QString got = QString::fromLatin1(m_hash.result().toHex());
    if (got != runtime::sha256()) {
        fail(QStringLiteral("The download is not the expected file (its SHA-256 checksum does not match), "
                            "so it was not installed."));
        return;
    }
    unpack();
}

void RuntimeInstaller::unpack() {
    emit status(QStringLiteral("Unpacking…"));
    QTemporaryDir tmp(paths::dataDir() + '/' + kTempPrefix + QStringLiteral("unpack-XXXXXX"));
    if (!tmp.isValid()) {
        fail(QStringLiteral("Could not make a folder to unpack into in %1: %2").arg(paths::dataDir(), tmp.errorString()));
        return;
    }
    tmp.setAutoRemove(false);
    m_unpacked = tmp.path();

    m_proc = new QProcess(this);
    m_proc->setProcessChannelMode(QProcess::SeparateChannels);
    connect(m_proc, &QProcess::finished, this, &RuntimeInstaller::onUnpacked);
    connect(m_proc, &QProcess::errorOccurred, this, [this](QProcess::ProcessError e) {
        if (e == QProcess::FailedToStart)
            fail(QStringLiteral("Could not unpack the download: /usr/bin/tar did not start."));
    });
    // macOS's tar (bsdtar) reads .tar.xz, and refuses paths that would land
    // outside the folder (absolute, or with ..).
    m_proc->start(QStringLiteral("/usr/bin/tar"), {QStringLiteral("-xf"), m_archive, QStringLiteral("-C"), m_unpacked});
}

void RuntimeInstaller::onUnpacked() {
    if (!m_running || !m_proc)
        return;
    QProcess *p = m_proc;
    m_proc = nullptr;
    p->deleteLater();
    if (p->exitStatus() != QProcess::NormalExit || p->exitCode() != 0) {
        fail(processError(p, QStringLiteral("Could not unpack the download")));
        return;
    }
    QFile::remove(m_archive);                       // not needed any more
    m_archive.clear();
    if (!QFileInfo(m_unpacked + QStringLiteral("/bin/python3")).isExecutable()) {
        fail(QStringLiteral("The download does not contain a Python runtime (no bin/python3 in it)."));
        return;
    }
    checkPython();
}

void RuntimeInstaller::checkPython() {
    emit status(QStringLiteral("Checking Python…"));
    m_proc = new QProcess(this);
    m_proc->setProcessChannelMode(QProcess::SeparateChannels);
    // -I: none of your own Python settings (PYTHONPATH, user site-packages) take part.
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    for (const char *name : {"PYTHONHOME", "PYTHONPATH", "PYTHONSTARTUP", "VIRTUAL_ENV"})
        env.remove(QString::fromLatin1(name));
    m_proc->setProcessEnvironment(env);
    m_proc->setWorkingDirectory(m_unpacked);
    connect(m_proc, &QProcess::finished, this, &RuntimeInstaller::onChecked);
    connect(m_proc, &QProcess::errorOccurred, this, [this](QProcess::ProcessError e) {
        if (e == QProcess::FailedToStart)
            fail(QStringLiteral("The downloaded Python does not start on this Mac."));
    });
    // The first start of a new program can be slow (macOS checks it), so be patient.
    QTimer::singleShot(120 * 1000, m_proc, [this] {
        if (m_proc && m_proc->state() != QProcess::NotRunning)
            fail(QStringLiteral("The downloaded Python did not answer within two minutes."));
    });
    m_proc->start(m_unpacked + QStringLiteral("/bin/python3"),
                  {QStringLiteral("-I"), QStringLiteral("-c"), QStringLiteral("import mcp, httpx")});
}

void RuntimeInstaller::onChecked() {
    if (!m_running || !m_proc)
        return;
    QProcess *p = m_proc;
    m_proc = nullptr;
    p->deleteLater();
    if (p->exitStatus() != QProcess::NormalExit || p->exitCode() != 0) {
        fail(processError(p, QStringLiteral("The downloaded Python cannot load the packages the app needs")));
        return;
    }
    install();
}

void RuntimeInstaller::install() {
    emit status(QStringLiteral("Installing…"));
    const QString target = runtime::dir();
    QString old;
    if (QFileInfo::exists(target) || QFileInfo(target).isSymLink()) {
        old = paths::dataDir() + '/' + kTempPrefix +
              QStringLiteral("old-%1-%2").arg(QCoreApplication::applicationPid()).arg(QDateTime::currentMSecsSinceEpoch());
        if (!QDir().rename(target, old)) {
            fail(QStringLiteral("Could not replace the Python runtime already in %1.").arg(target));
            return;
        }
    }
    if (!QDir().rename(m_unpacked, target)) {
        if (!old.isEmpty())
            QDir().rename(old, target);             // put the previous one back
        fail(QStringLiteral("Could not move the new Python runtime into %1.").arg(target));
        return;
    }
    m_unpacked.clear();

    QFile marker(target + '/' + kMarker);
    const bool marked = marker.open(QIODevice::WriteOnly | QIODevice::Truncate) &&
                        marker.write(QStringLiteral("sha256 %1\ninstalled %2\n")
                                         .arg(runtime::sha256(), QDateTime::currentDateTimeUtc().toString(Qt::ISODate))
                                         .toUtf8()) > 0 &&
                        marker.flush();
    marker.close();
    if (!marked) {
        QDir(target).removeRecursively();
        if (!old.isEmpty())
            QDir().rename(old, target);
        fail(QStringLiteral("Could not finish installing the Python runtime in %1.").arg(target));
        return;
    }
    if (!old.isEmpty())
        QDir(old).removeRecursively();

    cleanUp();
    m_running = false;
    emit progress(1, 1);
    emit finished(true, QString());
}

void RuntimeInstaller::cancel() {
    if (m_running)
        fail(QStringLiteral("Cancelled."));
}

void RuntimeInstaller::fail(const QString &error) {
    if (!m_running)
        return;
    cleanUp();
    m_running = false;
    emit finished(false, error);
}

void RuntimeInstaller::cleanUp() {
    if (m_reply) {
        QNetworkReply *reply = m_reply;
        m_reply = nullptr;
        reply->disconnect(this);
        reply->abort();
        reply->deleteLater();
    }
    if (m_proc) {
        QProcess *p = m_proc;
        m_proc = nullptr;
        p->disconnect(this);
        if (p->state() != QProcess::NotRunning) {
            p->kill();
            p->waitForFinished(3000);   // so that tar is not still writing into what is removed below
        }
        p->deleteLater();
    }
    if (m_file) {
        m_file->close();
        delete m_file;
        m_file = nullptr;
    }
    if (!m_archive.isEmpty()) {
        QFile::remove(m_archive);
        m_archive.clear();
    }
    if (!m_unpacked.isEmpty()) {
        QDir(m_unpacked).removeRecursively();
        m_unpacked.clear();
    }
}

QString RuntimeInstaller::processError(QProcess *p, const QString &what) const {
    const QString detail = lastLine(p->readAllStandardError());
    if (p->exitStatus() != QProcess::NormalExit)
        return what + QStringLiteral(" (it crashed).");
    return detail.isEmpty() ? QStringLiteral("%1 (exit code %2).").arg(what).arg(p->exitCode())
                            : QStringLiteral("%1: %2").arg(what, detail);
}
