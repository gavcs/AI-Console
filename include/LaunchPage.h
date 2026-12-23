#pragma once
#include <QHash>
#include <QPointer>
#include <QProcess>
#include <QTimer>
#include <QWidget>
#include "LaunchConfig.h"
#include "Settings.h"

struct ServerConfig;

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QMenu;
class QNetworkAccessManager;
class QNetworkReply;
class QPlainTextEdit;
class QPushButton;
class QRadioButton;
class QVBoxLayout;
class QWidget;
class EffortScale;

// First screen: who answers (a provider from the settings and one of its
// models), the workers it may hand tasks to, MCP tools (and which location of
// each to use), and how to prompt. Checks the chosen provider (polls a local
// model server) and, for each tool, the health URL of the location currently
// selected in its dropdown.
class LaunchPage : public QWidget {
    Q_OBJECT
public:
    explicit LaunchPage(QWidget *parent = nullptr);
    ~LaunchPage() override;

    LaunchConfig config() const;

    // Put a saved session's model and MCP server choices into the controls.
    void setConfig(const LaunchConfig &config);
    // The chat that is currently open (empty title = none). While there is one,
    // a second button offers to continue it with the settings shown here.
    void setOpenConversation(bool open, const QString &title = QString());
    // The app's settings were edited: show the new providers and their models.
    void settingsChanged();
    void pluginsChanged();            // plugins turned on or off: their presets, the servers' ◆ marks
    // A plugin's chat preset, as ChatPage::applyPreset takes it ({} if none or gone).
    static QJsonObject presetJson(const QString &key);
    // The models on offer for each API provider: the ones in the settings, what
    // a running local server reports, and whatever was typed.
    QHash<QString, QStringList> providerModels() const;

signals:
    void startRequested(const LaunchConfig &config);
    // Continue the open chat with these settings (model / MCP servers may have changed).
    void continueRequested(const LaunchConfig &config);
    // `alreadyUp` is what the last probe saw, so the caller doesn't launch a
    // second copy of something started from a terminal.
    void serverPageRequested(const LaunchConfig &config, bool alreadyUp);
    void toolPageRequested(const QString &toolName, const QString &location, bool alreadyUp);
    // The server list was edited (added / changed / removed).
    void toolsChanged();
    // The link in the setup note was clicked.
    void settingsRequested();

protected:
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;

private:
    // One configured MCP server. Only the ones chosen for the session get a
    // row on the page (the widgets below); the others are in the Add menu.
    struct ToolRow {
        bool         chosen   = false;     // in this session
        QString      location;             // ToolLocation::id in use
        QComboBox   *where    = nullptr;   // itemData: ToolLocation::id (only with several locations)
        QLabel      *status   = nullptr;
        QPushButton *button   = nullptr;   // Start / Log, for a server with a service
        bool         up       = false;
    };

    void rebuildToolRows();          // reload mcp_servers.json, keep what is chosen
    void layoutToolRows();           // redraw the rows of the servers in the session
    void setToolChosen(const QString &name, bool chosen);
    void fillAddToolMenu();
    void editServer(const QString &name);   // empty name = add a new one
    void importServers();
    void applyServers(const QList<ServerConfig> &servers);
    void probeAll();
    void showPersistent();               // the Persistent box: only for a Codex model that has it
    void probeProvider(const ProviderConfig &p);
    void showWorkerStatus();             // each worker row: is its model server up, and a Start button if not
    LaunchConfig workerConfig(const WorkerChoice &w) const;   // the settings that start that worker's server
    void setProviderStatus(const QString &providerId, bool up, const QStringList &models, const QString &error);
    void showProviderStatus();
    void setToolStatus(const QString &name, bool up);
    void probeTool(const QString &name);
    void toolLocationChanged(const QString &name);
    QString toolLocationId(const QString &name) const;
    void updateScriptWidgets();
    void fillProviders();               // the provider dropdown, from the settings
    void providerChanged();             // another provider picked: its models, status and effort levels
    ProviderConfig currentProvider() const;
    QString modelId() const;            // the model box's text, as the id the provider takes
    void    showModel(const QString &id);
    void addWorkerRow(const WorkerChoice &w);
    void fillWorkerModels(int row, const QString &keep);
    bool takenByOtherRow(int row, const QString &provider, const QString &model) const;
    WorkerChoice unusedWorker() const;
    QList<WorkerChoice> workerChoices() const;
    void setWorkers(const QList<WorkerChoice> &workers);
    void updateWorkersBox();
    void checkSetup();        // look for what would stop a session from working
    void updateSetupNote();
    bool validate(const LaunchConfig &c, QString *why) const;
    bool confirmStart(const LaunchConfig &c);   // validate, warn about services that are down, remember the choices

    // who answers: a provider and one of its models
    QComboBox    *m_provider       = nullptr;   // itemData: ProviderConfig::id
    QComboBox    *m_model          = nullptr;   // itemData: the model id; other text = typed as is
    QLabel       *m_providerStatus = nullptr;
    QPushButton  *m_serverButton   = nullptr;   // Start server / Server log (local servers only)
    EffortScale  *m_effort         = nullptr;   // how hard the model thinks (levels follow the provider's kind)
    QCheckBox    *m_persistent     = nullptr;   // Codex's Persistent mode: off for every new session
    QCheckBox *m_runCode = nullptr;   // the code runner, for a chat
    QComboBox *m_preset  = nullptr;   // a plugin's chat preset to start from (itemData "<plugin>\n<preset>")
    QLabel    *m_presetNote = nullptr;
    void fillPresets();               // the plugins' chat presets that are on
    void presetChosen();
    QHash<QString, bool>        m_up;           // provider id -> answered the last check
    QHash<QString, QStringList> m_served;       // provider id -> the models it reported
    QHash<QString, QString>     m_problem;      // provider id -> why it did not answer
    QString                     m_shownProvider;

    // workers: models the session's model may hand tasks to
    struct WorkerRow {
        QWidget   *row      = nullptr;
        QComboBox *provider = nullptr;
        QComboBox *model    = nullptr;
        QLabel      *status = nullptr;
        QPushButton *server = nullptr;   // Start server / Server log, for a local server
        QCheckBox   *subagents = nullptr;   // Claude Code: may use its own sub-agents
    };
    QList<WorkerRow> m_workerRows;
    QVBoxLayout     *m_workerLayout = nullptr;
    QLabel          *m_workerNote   = nullptr;
    QPushButton     *m_addWorker    = nullptr;

    // tools: rows are rebuilt from mcp_servers.json whenever it is edited
    QHash<QString, ToolRow> m_tools;
    QVBoxLayout            *m_toolBoxLayout = nullptr;
    QWidget                *m_toolRows      = nullptr;
    QLabel                 *m_toolNote      = nullptr;
    QPushButton            *m_addTool       = nullptr;
    QMenu                  *m_addToolMenu   = nullptr;

    // prompt mode
    QRadioButton   *m_chatMode     = nullptr;
    QRadioButton   *m_scriptMode   = nullptr;
    QWidget        *m_scriptBox    = nullptr;
    QRadioButton   *m_scriptFile   = nullptr;
    QRadioButton   *m_scriptGen    = nullptr;
    QLineEdit      *m_scriptPath   = nullptr;
    QPushButton    *m_browse       = nullptr;
    QPlainTextEdit *m_scriptPrompt = nullptr;

    // what is missing on this machine, if anything (hidden when nothing is)
    QLabel  *m_setupNote = nullptr;
    QString  m_pythonProblem;
    QPointer<QProcess> m_pythonProbe;     // the check that Python can import mcp, while it runs

    QPushButton *m_start    = nullptr;
    QPushButton *m_continue = nullptr;   // shown while a chat is open

    // probing
    QNetworkAccessManager            *m_net = nullptr;
    QHash<QString, QNetworkReply *>   m_probes;   // key: "provider/<id>" or "<tool>/<location id>"
    QTimer                            m_probeTimer;
};
