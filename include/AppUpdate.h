#pragma once
#include <QObject>
#include <QPointer>
#include <QString>
#include <functional>
#include <memory>

class QFile;
class QNetworkReply;
class QProcess;

// ---------------------------------------------------------------------------
// Updating QwO itself (0.2.1). The newest published release of gavcs/QwO (never a draft or a
// pre-release) is asked for at start, at most once a day, and from "Check for Updates…". If it
// is newer, the window says so; nothing is downloaded until you say Update, or unless "Install
// updates automatically" is on.
//
// An update is put in place in three steps, and stops at the first that fails:
//   1. download   its DMG and the release's SHA256SUMS into <data folder>/updates, and check
//                 the DMG's SHA-256 against it
//   2. prepare    mount the DMG read-only, copy QwO.app out beside the running app (as
//                 .QwO-update.app), and check its signature, bundle id and version; when the
//                 running app is signed with a Developer ID, the new one must have the same team
//   3. swap       once QwO has quit, a small helper moves the running app aside (as
//                 .QwO-previous.app) and the new one in its place, and opens it if asked to.
//                 The new copy says it started; the old one is deleted only then. If it doesn't
//                 start within a minute and a half, the old one is put back.
//
// The SHA-256 is the release's own, so it guards against a broken download, not against
// someone who controls the release; with a Developer ID the team check covers that.
// The address is AI_CONSOLE_UPDATE_URL when set (tests); AI_CONSOLE_NO_UPDATE_CHECK turns the
// daily check off.
// ---------------------------------------------------------------------------

namespace appupdate {

struct Release {
    QString version;            // "0.2.2": the tag, without its v
    QString tag, name, notes;   // notes: the release's description (Markdown)
    QString page;               // the release's page on GitHub
    QString dmgName, dmgUrl, sumsUrl;
    qint64 dmgSize = 0;
    bool valid() const { return !version.isEmpty() && !dmgUrl.isEmpty() && !sumsUrl.isEmpty(); }
};

inline constexpr const char *kBundleId = "io.github.gavcs.ai-console";

QString latestUrl();            // AI_CONSOLE_UPDATE_URL, else GitHub's "latest release" for gavcs/QwO
QString releasesPage();         // where to download it by hand
Release parse(const QByteArray &json, QString *error);
// A release's notes for What's new: its Markdown with HTML tags and comments taken out (outside code
// blocks), so <details> and the like don't show as text. <summary>X</summary> becomes **X**.
QString readableNotes(const QString &markdown);
bool isNewer(const Release &r, const QString &than);

QString updatesDir();           // <data folder>/updates
bool dueForCheck();             // not checked in the last 24 hours
void markChecked();

QString runningBundle();        // the QwO.app this is, or "" (not run from a bundle)
// Why an update can't replace `bundle` ("" = it can): run from its disk image, from App
// Translocation, from a folder you can't write to, or a development build.
QString cantReplace(const QString &bundle, bool developmentBuild);
QString bundleValue(const QString &bundle, const QString &key);   // from its Info.plist
QString teamId(const QString &bundle);                            // "" = ad hoc or unsigned

// The SHA-256 SHA256SUMS lists for `name` ("" = not listed).
QString listedSha256(const QByteArray &sums, const QString &name);

// The helper that swaps the copies (step 3), written to updatesDir() when it is needed.
QString swapScript();
// At start: when this copy is the result of a swap, say it started and delete the old copy.
// Returns what to tell you about the last update ("" = nothing).
QString startUp(const QString &version, const QString &bundle);

} // namespace appupdate

class AppUpdater : public QObject {
    Q_OBJECT
public:
    enum class State { Idle, Checking, UpToDate, Available, Downloading, Preparing, Ready, Failed };

    static AppUpdater &instance();

    // Ask for the newest release. `manual` (from the menu) also says when it's up to date.
    void check(bool manual);
    // Download, check and prepare the release found (steps 1 and 2).
    void download();
    void cancel();
    // Step 3: start the helper. With `reopen` QwO quits now and the new one opens; without, the
    // helper waits for QwO to quit. False (with why in error()) when nothing could be started.
    bool install(bool reopen);
    // At quit: if an update is ready, start the helper (without reopening it).
    void installOnQuit();

    State state() const { return m_state; }
    bool manual() const { return m_manual; }
    appupdate::Release release() const { return m_release; }
    QString error() const { return m_error; }
    QString staged() const { return m_staged; }

    // Tests: the bundle to update in place of the running one, and the version that counts as running.
    void setBundle(const QString &bundle, const QString &version);
    void reset();                    // tests: back to Idle, forgetting what was found and prepared

signals:
    void changed();
    void progress(qint64 received, qint64 total);

private:
    AppUpdater() = default;
    void set(State s, const QString &error = {});
    void fail(const QString &error);
    void fetchSums();
    void fetchDmg(const QString &sha256);
    void prepare(const QString &dmg);
    void prepared(const QString &dmg, int exitCode, const QString &output);
    QString bundle() const;
    QString version() const;

    State m_state = State::Idle;
    bool m_manual = false;
    appupdate::Release m_release;
    QString m_error, m_staged, m_bundle, m_version;
    QPointer<QNetworkReply> m_reply;
    QPointer<QProcess> m_proc;
    std::shared_ptr<QFile> m_file;
    bool m_installStarted = false;
};
