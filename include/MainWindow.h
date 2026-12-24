#pragma once
#include <QHash>
#include <QMainWindow>
#include "History.h"
#include "LaunchConfig.h"

class QLineEdit;
class QListWidget;
class QVBoxLayout;
class QStackedWidget;
class LaunchPage;
class ChatPage;
class ProcessPage;
class UpdateBar;

// Top-level window: the list of saved sessions on the left, and the pages it
// switches between on the right.
//
//   LaunchPage --Start server--> ProcessPage (server log; keeps running on Back)
//   LaunchPage --tool Start----> ProcessPage per tool location (service watcher / ssh tunnel; keeps running)
//   LaunchPage --Start---------> ChatPage                      (a new chat)
//                             -> ProcessPage (script run)      (script, existing file)
//                             -> ProcessPage (generator) --Run script--> ProcessPage (script run)
//   LaunchPage --Continue------> ChatPage                      (the open chat, with the settings now selected)
//   ChatPage   --model/effort--> ChatPage                      (the open chat, with another model or effort level)
//   session list --------------> ChatPage / ProcessPage        (a saved chat / a saved script run)
//   any page   --Back----------> LaunchPage
//
// Every chat and script run is saved (History.h). One chat is "open" at a
// time: its agent keeps running while other pages are shown, so you can leave
// it, look at a log or start a service, and come back.
//
// Closing the window (or quitting) stops everything the app started: the chat
// agent and its MCP servers, scripts, the services behind MCP servers and
// their tunnels, and the model server. See shutdown().
class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    explicit MainWindow(QWidget *parent = nullptr);
    ~MainWindow() override;

    // Open a saved session as if it had been clicked in the list.
    void openSession(const QString &id);

    // Stop everything this app started. Called when the window closes and when
    // the app quits; safe to call more than once.
    void shutdown();

    // The setup window: the first time the app starts, and from Settings.
    void runSetup();
    // An update changed the Python runtime: fetch the one this version expects (the old one stays
    // until the new one is checked). True when it was updated.
    bool refreshRuntime();

protected:
    void closeEvent(QCloseEvent *event) override;
    void changeEvent(QEvent *event) override;   // another theme: redraw the sidebar buttons' icons

private:
    class PluginChats *m_pluginChats = nullptr;   // the chats, as plugins' programs see them (PluginHost.h)
    void checkPluginUpdates();                     // once a day: newer versions of installed plugins
    void buildMenus();
    void setSidebarHidden(bool hidden);   // the session list, or a narrow rail in its place (kept in QSettings)
    void refreshRail();                   // the rail's buttons for recent chats (Settings > Appearance)
    void openSettings();
    void showAbout();
    void showServerPage(const LaunchConfig &config, bool alreadyUp);
    void showToolPage(const QString &toolName, const QString &location, bool alreadyUp);
    void startSession(const LaunchConfig &config);
    void continueChat(const LaunchConfig &config);
    void changeChatSettings(const LaunchConfig &config);   // model / effort picked on the chat page
    bool restartServerFor(const LaunchConfig &config);     // true = the model server is being restarted
    void runScript(const LaunchConfig &config);
    void showLaunchPage();

    // (Re)start the agent for m_chatRecord and show it. `waitForServer`: the
    // model server was just restarted, so the first message waits for it.
    void startChat(bool waitForServer = false);
    void showChat();
    void showScriptRun();
    bool confirmLeaveChat();                  // false = a reply is in progress and the user wants to keep it
    void saveScriptRun(bool finished, int exitCode);
    void refreshSessions();                   // redraw the list from disk
    void sessionMenu(const QPoint &pos);
    void deleteSession(const SessionRecord &record);

    QLineEdit      *m_filter    = nullptr;    // narrows the session list
    QListWidget    *m_sessions  = nullptr;
    QWidget        *m_sidebar   = nullptr;
    QWidget        *m_rail      = nullptr;    // in place of the sidebar while it is hidden
    UpdateBar      *m_updateBar = nullptr;    // about updating QwO, above the pages
    QVBoxLayout    *m_railRecent = nullptr;   // ...with a button for each chat used recently
    QAction        *m_sidebarAction = nullptr;
    QStackedWidget *m_pages     = nullptr;
    LaunchPage     *m_launch    = nullptr;
    ChatPage       *m_chat      = nullptr;
    ProcessPage    *m_scriptGen = nullptr;
    ProcessPage    *m_scriptRun = nullptr;
    QHash<QString, ProcessPage *> m_toolPages;   // key: "<tool>/<location id>", one log per location

    LaunchConfig  m_pending;        // config of the script being generated
    SessionRecord m_chatRecord;     // the open chat (invalid = none)
    SessionRecord m_scriptRecord;   // the script run shown on m_scriptRun (invalid = none)

    // One model server page per provider that has one ("Start server").
    struct ServerRun {
        ProcessPage *page = nullptr;
        QString      model;            // the model its command was last started with
        bool         started = false;  // "Start server" ran here at least once (so the stop command applies)
    };
    QHash<QString, ServerRun> m_servers;    // key: ProviderConfig::id
    ProcessPage *serverPage(const QString &providerId);
    bool anyServerRunning() const;
    bool    m_shutDown      = false;
};
