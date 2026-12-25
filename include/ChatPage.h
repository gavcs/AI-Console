#pragma once
#include <QJsonValue>
#include <QByteArray>
#include <QElapsedTimer>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QSet>
#include <QStringList>
#include <QTimer>
#include <QWidget>
#include "Commands.h"
#include "LaunchConfig.h"

class DisplayView;
class QButtonGroup;
class QFileSystemWatcher;
class QFrame;
class QCheckBox;
class QComboBox;
class QHBoxLayout;
class QLabel;
class QPlainTextEdit;
class QPushButton;
class QScrollArea;
class QStackedWidget;
class QToolButton;
class QVBoxLayout;
class ChatInput;
class PanelView;
class ChatMessageView;
class ChatThinkingBlock;
class EffortScale;

// Session screen for PromptMode::Chat. Drives `python/agent.py chat`, which
// owns the model <-> MCP tool loop, over a JSON-lines protocol on stdin/stdout
// (see the docstring at the top of agent.py). stderr goes to the log pane.
//
// The transcript is a column of blocks: who is speaking, a message (the
// model's answers are rendered as Markdown), a collapsible "Thinking" block
// for the model's reasoning, and one line per tool call / result.
//
// On the right, beside the whole chat, is the chat's panel (Panel, at the top,
// shows or hides it), with four tabs:
//   Chat     what the chat runs with: the model (any provider's), the effort,
//            its MCP servers and workers. A model or effort change applies
//            from the next message; servers and workers are applied together
//            (Apply), which starts the agent again on the same conversation.
//   Active   the reply being written, and the worker jobs running or waiting
//   History  the model's work for each prompt (see below)
//   Workers  each worker and its jobs
// Worker jobs come from the delegate server's status file (mcp_delegate.py).
//
// The model's work (its reasoning, tool calls and results, and what it wrote
// between them) is kept apart from its answers by default: the transcript
// shows each prompt, one line for the work done on it ("⚙ 7 steps · 2 min",
// a button), and the answer; the work itself is on the History tab, one page
// per prompt, which a click on that line opens. The View menu puts the work
// back in the transcript instead, for this conversation (workViewChanged; the
// owner keeps it with the conversation and calls setWorkInline when it is
// opened again).
//
// The input takes several lines (Shift+Enter for a new line, Enter sends).
// While a reply is being written the Send button is a Stop button; Esc does
// the same.
//
// Every change is only asked for (settingsChangeRequested); the owner answers
// with applySettings() when the running agent can take it (same backend, tools
// and workers), or with begin() when another one has to be started.
class ChatPage : public QWidget {
    Q_OBJECT
public:
    explicit ChatPage(QWidget *parent = nullptr);
    ~ChatPage() override;

    // Reset the view and (re)start the agent process for this session.
    // `messagesPath` is the conversation's saved messages (History.h); what is
    // already in it is shown again, and the agent continues from it.
    void begin(const LaunchConfig &config, const Command &agentCommand, const QProcessEnvironment &env,
               const QString &messagesPath = QString());

    // Stop the agent process (the transcript stays on screen).
    void stopAgent();
    bool isAgentRunning() const { return m_agent.state() != QProcess::NotRunning; }
    // A reply is being written right now.
    bool isBusy() const { return m_turnActive && isAgentRunning(); }

    // Queue files to send with the next message (used by attachFiles() after
    // the file dialog; also the headless-testable entry point).
    void addFiles(const QStringList &paths);

    // The models the picker offers for each API provider (Claude Code's are always listed).
    void setProviderModels(const QHash<QString, QStringList> &models);
    // Hand the running agent another model and/or effort level. `waitForServer`:
    // the model server is being restarted for it, so the next message waits.
    void applySettings(const LaunchConfig &config, bool waitForServer = false);
    const LaunchConfig &config() const { return m_config; }

    // Where the model's work is shown: in the transcript (true) or in the Work
    // panel (false, the default). `redraw`: show the conversation again that way now.
    void setWorkInline(bool inlineWork, bool redraw = true);
    bool workInline() const { return m_workInline; }

    // The panel on the right (the app remembers whether it is shown).
    void setPanelVisible(bool visible);
    bool panelVisible() const;

    // Plugins (PluginHost.h, src/ChatPagePlugins.cpp): the chat's id (its saved session's folder),
    // and what a plugin may do to this chat. Each is shown as the plugin's.
    QString chatId() const;
    void pluginDraft(const QString &text);                           // into the input box
    void pluginNote(const QString &plugin, const QString &text);     // for the model, with your next message
    void pluginSend(const QString &plugin, const QString &text);     // sent as your message (once not busy)
    void pluginShow(const QString &plugin, const QString &text);     // a line in the chat, not sent
    void refreshPlugins();                    // the plugins changed: their panels, commands, file actions
    // A chat preset (a plugin's chat-preset): its system, instructions for the model, a first message.
    void applyPreset(const QJsonObject &preset);

signals:
    void backRequested();
    // The user picked another model or effort level; `config` is the session's with that change.
    void settingsChangeRequested(const LaunchConfig &config);
    void settingsChanged(const LaunchConfig &config);   // ...and the agent has taken it
    void userMessageSent(const QString &text);   // the user sent a message (text may be empty: attachments only)
    void turnFinished();                         // the reply to it is complete
    void workViewChanged(bool inlineWork);       // the user chose where this conversation's work is shown
    void panelVisibilityChanged(bool visible);

private:
    void submit();
    void sendMessage(const QString &text, bool withAttachments);
    void sendQueued();                        // the next plugin message that waited, if any
    void stopTurn();                          // ask the agent to stop the reply being written
    void updateSendButton();
    void attachFiles();                       // open the file dialog, then addFiles()
    void refreshAttachStrip();                // redraw the pending-attachment chips
    void addUserAttachments(const QStringList &paths);  // show attachments in the transcript
    void onStdout();
    void onStderr();
    void handleEvent(const QJsonObject &ev);
    void setBusy(bool busy);
    void syncControls();                      // show m_config in the model picker and the effort scale
    void requestSettings(LaunchConfig config);
    void replay(const QString &messagesPath);          // show a saved conversation
    void addUserText(const QString &text);
    void log(const QString &text);            // log pane

    // transcript
    void clearTranscript();
    void addBlock(QWidget *block, int index = -1);
    void addSpeaker(const QString &who);
    void addNote(const QString &text, bool work = false);   // plain, dimmed line (errors, status; work: tool output)
    // The model's work for the current prompt: into the Work panel, or the transcript (setWorkInline).
    void addWork(QWidget *block);
    void startTurn(const QString &prompt);    // a new prompt: its own page of work
    void finishTurn();
    void moveTextsToWork();                   // what was written before a tool call is work, not the answer
    void updateChip(int turn);
    void showWork(int turn);                  // open the History tab on that prompt's page

    // the panel
    enum PanelTab { ChatTab, ActiveTab, HistoryTab, WorkersTab, RunsTab, LogTab, PluginsTab,
                    JobPage /* no tab: one job */ };
    void showPanel(PanelTab tab);
    void buildResources();                    // the Chat tab's MCP servers and workers, from m_config
    void resourcesChanged();                  // a box was ticked: enable Apply
    LaunchConfig chosenResources() const;     // m_config with the servers and workers ticked
    void refreshJobs();                       // read the delegate's status file; redraw Active and Workers
    void drawActive();
    void drawWorkers();
    QWidget *jobCard(const QJsonObject &job, bool withWorker);   // with Details, and Stop while it runs
    void showJob(int id);                     // the job page: one job in full, with its progress
    void drawJob();
    void stopJob(int id);                     // ask the delegate server to stop it
    void updateJobsChip();                    // the transcript's "worker jobs still running" line
    void drawUsage();                         // the Chat tab's Usage section
    // The code runner (python/mcp_sandbox.py). Each run has a card on the Runs
    // tab: made from the model's tool call (or, for a worker's run, from its
    // request), with the approval buttons while it waits in the chat's
    // approvals folder, and its output when it is done.
    struct Run;
    Run *findRun(const QString &callId, const QString &approvalId);
    Run &newRun(const QJsonObject &args, const QString &who);
    void addRunApproval(Run &run, const QJsonObject &request);
    void addRunResult(Run &run, const QString &result);
    void setRunOpen(Run &run, bool open);
    void foldEarlierRuns();
    void resetBox();
    void setChatSystem(const QString &id);    // "" lets the model choose
    void refreshSandboxJobs();
    void addScreenshot(const QString &path);  // one the model took of a GUI program, in the transcript
    void openScreen(const QString &socket, const QString &title, bool beside);   // DisplayOverlay
    void checkApprovals();                    // new requests -> cards; gone ones -> "no longer waiting"
    enum class Grant { Once, LikeThis, All, Danger };
    bool turnOnDanger();                      // asks once; danger mode :P: no run asks at all
    void answerApproval(const QString &id, bool allow, Grant grant);
    QJsonObject allowMode() const;            // the chat's approval mode (sandbox_allow.json)
    void setAllowMode(const QJsonObject &mode);
    void withdrawApprovals();                 // the reply was stopped: take back what still waits
    void markApprovalGone(const QString &id, const QString &why);
    void updateApprovalChip();                // the transcript's "waiting for you" line
    void drawRunCode();                       // the Chat tab's "Run code" note, the Runs tab's empty line
    void probeDocker(bool now = false);       // is Docker running? (at most every 15 s unless `now`)
    void setUpVm(bool fromKata);              // fetch Apple containers' kernel (vm_kernel.json)
    void addToolCall(const QString &name, const QJsonValue &arguments, const QString &id = QString());   // "⚙ Bash  make test"
    void addToolResult(const QJsonValue &content, const QString &id = QString());   // its first lines; Show all for the rest
    void appendAnswer(const QString &text);
    void appendThinking(const QString &text);
    void closeAnswer();
    void closeThinking();
    void render();                            // push buffered text into the open blocks

    LaunchConfig m_config;
    QProcess     m_agent;
    QByteArray   m_stdoutBuf;
    bool         m_ready = false;
    QString      m_readyStatus;               // "ready · N tools", shown again after each turn
    bool         m_turnActive = false;        // between sending a message and its "done"
    bool         m_replayed   = false;        // the transcript started from a saved conversation
    bool         m_configuring = false;       // between applySettings() and the agent's "configured"
    LaunchConfig m_pendingConfig;             // what applySettings() asked for
    bool         m_pendingWait = false;       // ...and whether the model server is being restarted for it
    QHash<QString, QStringList> m_providerModels;   // API provider id -> its models

    QLabel         *m_header = nullptr;
    QLabel         *m_status = nullptr;
    QScrollArea    *m_scroll = nullptr;
    QVBoxLayout    *m_blocks = nullptr;
    QPlainTextEdit *m_log    = nullptr;
    ChatInput      *m_input  = nullptr;
    QPushButton    *m_send   = nullptr;       // "Send", or "Stop" while a reply is being written
    QPushButton    *m_attach = nullptr;       // "Attach…" button
    QComboBox      *m_modelBox = nullptr;     // who answers; itemData: {"local" | "claude", model id}
    EffortScale    *m_effort   = nullptr;
    QCheckBox      *m_persistent = nullptr;   // Codex's Persistent mode, for this chat
    QWidget        *m_attachStrip  = nullptr; // row of chips for files queued for the next message
    QHBoxLayout    *m_attachLayout = nullptr;
    QStringList     m_pendingPaths;           // files queued for the next message (for display)
    QJsonArray      m_pendingAttachments;     // ...as protocol entries (kept in step with m_pendingPaths)
    bool            m_stickToBottom = true;   // keep following new text unless the user scrolled up

    // The blocks currently being streamed into (null = none open).
    ChatMessageView   *m_answer   = nullptr;
    QString            m_answerText;
    QElapsedTimer      m_answerClock;
    ChatThinkingBlock *m_thinking = nullptr;
    QTimer             m_renderTimer;         // batches re-rendering while text streams in

    // The model's work, kept apart from its answers (unless m_workInline).
    struct WorkTurn {
        QString      prompt;
        QWidget     *page   = nullptr;        // its page in the Work panel
        QVBoxLayout *column = nullptr;
        QWidget     *empty  = nullptr;        // "nothing yet" on that page
        QToolButton *chip   = nullptr;        // its line in the transcript (made with the first work)
        int          steps  = 0;              // tool calls
        bool         reasoned = false;
        bool         live   = false;          // being worked on now
        QElapsedTimer clock;
        qint64       ms     = -1;             // how long it took (-1: not known, e.g. a saved one)
    };
    QList<WorkTurn>         m_turns;
    QList<ChatMessageView *> m_turnTexts;     // the current turn's text since its last tool call
    bool            m_workInline   = false;
    bool            m_workWanted   = true;    // open the panel when work starts (until the user closes it)
    QString         m_messagesPath;           // to draw the conversation again in the other view
    QWidget        *m_workPanel    = nullptr; // the History tab
    QComboBox      *m_workPicker   = nullptr; // which prompt's work is shown
    QStackedWidget *m_workPages    = nullptr;
    QToolButton    *m_workToggle   = nullptr; // header: show / hide the panel ("Panel")
    QWidget        *m_sidePanel    = nullptr;
    QStackedWidget *m_panelPages   = nullptr;
    QButtonGroup   *m_panelTabs    = nullptr;
    QVBoxLayout    *m_toolRows     = nullptr; // Chat tab: one box per MCP server
    QVBoxLayout    *m_workerRows   = nullptr; // Chat tab: one row per worker
    QToolButton    *m_addWorker    = nullptr;
    QPushButton    *m_applyResources = nullptr;
    QLabel         *m_resourcesNote = nullptr;
    QList<WorkerChoice> m_chosenWorkers;      // the Chat tab's workers, until applied
    QVBoxLayout    *m_activeList   = nullptr; // Active tab
    QVBoxLayout    *m_workersList  = nullptr; // Workers tab
    QTimer          m_jobsTimer;              // reads the status file while the agent runs
    QByteArray      m_jobsSeen;               // its last content
    QJsonObject     m_jobs;                   // ...as JSON
    QVBoxLayout    *m_usageRows    = nullptr; // Chat tab: limits and tokens
    QHash<QString, QJsonObject> m_apiLimits;  // provider id -> its last rate-limit headers
    QHash<QString, qint64>      m_apiLimitsAt;
    qint64          m_tokensIn = 0, m_tokensOut = 0;   // this chat, since it was opened
    QToolButton    *m_viewButton   = nullptr; // header: View menu (work beside / in the transcript)
    QCheckBox      *m_runCode      = nullptr; // Chat tab: the code runner, for this chat
    QLabel         *m_runCodeNote  = nullptr;
    QPushButton    *m_askAgain     = nullptr; // forget "Always for this chat" / Allow all
    QPushButton    *m_allowAll     = nullptr; // Allow all runs of this chat
    QPushButton    *m_danger       = nullptr; // danger mode :P (Chat tab)
    QPushButton    *m_dangerBadge  = nullptr; // the header, while it is on: click to ask again
    QPushButton    *m_openWorkspace = nullptr;
    QLabel         *m_boxLine      = nullptr; // what the chat's box has, and its size
    QPushButton    *m_resetBox     = nullptr;
    QComboBox      *m_system       = nullptr; // the chat's Linux system: the model chooses, or one you set
    QLabel         *m_systemLabel  = nullptr;
    QStringList     m_pendingNotes;           // for the model, with your next message (the box was reset)

    // plugins (src/ChatPagePlugins.cpp)
    void buildPluginsPage(QStackedWidget *pages, QHBoxLayout *tabRow);
    void openPluginPanel();                   // ask the chosen panel's program for its content
    void closePluginPanel();                  // tell the panel shown it isn't any more (panel/close)
    QString m_openPanel;                      // that one: "plugin\npanel\nchat"
    void pluginPanelAction(const QString &action, const QJsonValue &value, const QJsonObject &form);
    bool runSlashCommand(QString *text);      // "/cmd args": true if a plugin's command took it
    void updateCommandHint();
    void showCommandsMenu();
    void applyOutcome(const QString &plugin, const QJsonObject &outcome, const QJsonObject &error);
    void addFileActions(QHBoxLayout *chip, const QString &path);
    bool showToolCard(const QString &tool, const QString &text);   // a plugin's card for this tool's result
    void watchWorkspace();
    QToolButton    *m_pluginsTab     = nullptr;
    QComboBox      *m_pluginPanels   = nullptr;   // the plugins' panels: itemData "plugin\npanel"
    PanelView      *m_pluginView     = nullptr;
    QLabel         *m_commandHint    = nullptr;   // the commands matching what you type after "/"
    QPushButton    *m_commandsButton = nullptr;
    QHash<QString, QString>     m_toolNames;      // a tool call's id -> its tool's name
    QHash<QString, QJsonObject> m_toolArgs;       // ...and its arguments
    QString         m_lastAnswer;                 // the reply as last written (chat.message)
    int             m_turnToolCalls  = 0;
    QList<std::pair<QString, QString>> m_queuedSends;   // (plugin, text): chat/send while it was busy
    QFileSystemWatcher *m_workspaceWatch = nullptr;
    QTimer          m_workspaceTimer;             // workspace.changed, at most every 2 s
    QStringList     m_workspaceChanged;
    QLabel         *m_sandboxLine  = nullptr; // which sandbox runs use, and Docker's state
    QPushButton    *m_startDocker  = nullptr;
    QProcess       *m_dockerProbe  = nullptr; // `docker info`, now and then
    QString         m_dockerState;            // "running", "stopped", "missing" ("" = not known yet)
    qint64          m_dockerCheckedAt = 0;    // ms since epoch
    int             m_dockerWatch  = 0;       // after Start Docker: checks left, every few seconds
    QPushButton    *m_setUpVm      = nullptr; // Apple containers: download the kernel
    QPushButton    *m_vmFromKata   = nullptr; // ...from Kata's archive, when the release has no kernel
    QLabel         *m_vmNote       = nullptr; // its progress, or why it failed
    QProcess       *m_vmSetup      = nullptr;
    QFileSystemWatcher *m_approvalWatch = nullptr;
    struct Run {
        QString      callId;                  // the model's tool call (empty: a worker's run)
        QString      approvalId;              // its request in the approvals folder, once it asked
        qint64       serverPid = 0;           // the code runner that asked (gone: nobody waits for it)
        QString      code;
        QFrame      *card    = nullptr;
        QVBoxLayout *layout  = nullptr;
        QLabel      *status  = nullptr;       // top right: waiting, running, exit code ...
        QLabel      *access  = nullptr;       // which sandbox, and what the run may do
        QWidget     *perms   = nullptr;       // what it asks for, line by line (and warnings)
        QWidget     *body    = nullptr;       // all but the header: folds away
        QToolButton *toggle  = nullptr;       // ▾ / ▸
        bool         userOpened = false;      // you unfolded it: a new prompt doesn't fold it
        QString      jobId;                   // a background job (start_job): its id, once started
        bool         jobEnded = false;
        QString      jobShown;                // its output as last shown
        QWidget     *jobOutput = nullptr;
        QPushButton *jobStop = nullptr;
        DisplayView *display = nullptr;       // a GUI program's screen (start_app), while it runs
        QJsonObject  request;                 // its request, once it asked
        QWidget     *buttons = nullptr;       // Allow once / Always / Deny
        QLabel      *state   = nullptr;       // what you answered
        bool         waiting = false;         // its request waits for you
        bool         done    = false;         // its result is in
    };
    QList<Run>      m_runs;                   // in the order they started (cards: newest on top)
    QVBoxLayout    *m_runsList     = nullptr; // Runs tab
    QLabel         *m_runsEmpty    = nullptr;
    QPushButton    *m_approvalChip = nullptr; // transcript: a run waits for you (its "Details" button)
    QFrame         *m_approvalBox = nullptr;  // transcript: the run waiting, answerable there
    QLabel         *m_approvalCount = nullptr;
    QString         m_approvalShown;          // which run it shows
    QSet<QString>   m_shotsSeen;              // the model's screenshots already in the transcript (jobs/shots)
    bool            m_shotsKnown = false;     // the ones from before this view are not shown again
    QSet<QString>   m_screensOpened;          // GUI programs whose screen opened by itself
    bool            m_panelBeforeScreen = false;   // the side panel was open before the screen came beside the chat
    QPushButton    *m_jobsChip     = nullptr; // transcript: worker jobs still running
    int             m_jobShown     = 0;       // the job page's job
    PanelTab        m_jobFrom      = ActiveTab;   // the tab it was opened from (Back)
    QVBoxLayout    *m_jobDetail    = nullptr;
    QScrollArea    *m_jobScroll    = nullptr;
    QByteArray      m_jobDetailSeen;          // its details file, as last drawn
    QLabel         *m_jobTime      = nullptr; // its state and time, counted up each second
    QSet<int>       m_stopping;               // jobs the user stopped, until they end
};
