#pragma once
#include <QCryptographicHash>
#include <QObject>
#include <QPointer>
#include <QString>

class QFile;
class QNetworkAccessManager;
class QNetworkReply;
class QProcess;

// ---------------------------------------------------------------------------
// The Python the app runs its agent with (with mcp and httpx installed). A
// release build does not carry it: it is fetched once, on first run, from the
// release that matches the app (packaging/make_app.sh builds it, and compiles
// its address, SHA-256 and size into the program), and kept in the app's data
// folder:
//
//   <data folder>/runtime/            the Python (bin/python3, lib/, ...)
//   <data folder>/runtime/.installed  written last; without it the folder is
//                                     not used (an install that did not finish)
//
// While a new one is being fetched the old one stays in place and usable.
// ---------------------------------------------------------------------------

namespace runtime {
QString dir();          // paths::dataDir() + "/runtime"
QString pythonBin();    // dir() + "/bin" when a complete install is there, else empty
QString url();          // env AI_CONSOLE_RUNTIME_URL, else the compiled-in address, else empty
QString sha256();       // env AI_CONSOLE_RUNTIME_SHA256, else the compiled-in one, else empty (lower-case hex)
qint64  size();         // the archive's size in bytes as compiled in (0 if unknown), for the UI
bool    downloadable(); // there is an address and a checksum to check it against
QString installedSha256(); // the SHA-256 the installed runtime was checked against (from .installed), else empty
bool    stale();        // one is installed, but this build expects another (an update changed the runtime)
}

// Downloads the runtime archive (.tar.xz), checks its SHA-256, unpacks it,
// checks that its python3 can import mcp and httpx, and puts it in place.
// Emits finished() exactly once per start() (also after cancel(), with
// ok == false and error "Cancelled."). Nothing is left behind on failure.
class RuntimeInstaller : public QObject {
    Q_OBJECT
public:
    explicit RuntimeInstaller(QObject *parent = nullptr);
    ~RuntimeInstaller() override;

    void start();            // download, verify, unpack, check, install
    void cancel();
    bool isRunning() const;

signals:
    void progress(qint64 received, qint64 total);  // total is -1 when not known
    void status(const QString &text);              // a short step: "Downloading…", "Checking…", "Unpacking…"
    void finished(bool ok, const QString &error);  // error: one line, plain English, when !ok

private:
    void onReadyRead();
    void onDownloaded();
    void unpack();
    void onUnpacked();
    void checkPython();
    void onChecked();
    void install();
    void fail(const QString &error);
    void cleanUp();
    QString processError(QProcess *p, const QString &what) const;

    QNetworkAccessManager *m_net = nullptr;
    QPointer<QNetworkReply> m_reply;
    QPointer<QProcess>      m_proc;
    QFile *m_file = nullptr;          // the archive being downloaded
    QCryptographicHash m_hash{QCryptographicHash::Sha256};
    QString m_archive;                // its path
    QString m_unpacked;               // the folder it is unpacked into
    bool m_running = false;
    bool m_writeFailed = false;
};
