#include "MainWindow.h"

#include <QCloseEvent>
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QElapsedTimer>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QFrame>
#include <QPointer>
#include <QTimer>
#include <QLocale>
#include <QRegularExpression>
#include <QIcon>
#include <QToolButton>
#include <QMenuBar>
#include <QMessageBox>
#include <QProcess>
#include <QProgressBar>
#include <QDialog>
#include <QPushButton>
#include <QScreen>
#include <QSettings>
#include <QStackedWidget>
#include <QStatusBar>
#include <QVBoxLayout>
#include <algorithm>

#include "AppUpdate.h"
#include "ChatPage.h"
#include "UpdateBar.h"
#include "PluginHost.h"
#include "PluginIndex.h"
#include "Commands.h"
#include "LaunchPage.h"
#include "McpServers.h"
#include "ProcessPage.h"
#include "Runtime.h"
#include "SettingsDialog.h"
#include "SetupDialog.h"
#include "Style.h"

namespace {
// "14:05" for today, "Nov 12" for earlier this year, "Nov 12 2025" before that.
QString when(const QDateTime &t) {
    const QDate today = QDate::currentDate();
    if (t.date() == today)
        return t.toString("HH:mm");
    return t.toString(t.date().year() == today.year() ? "MMM d" : "MMM d yyyy");
}
} // namespace

namespace {
// The chats, as plugins' programs see them: only the one open can be written to.
class ChatsForPlugins : public PluginChats {
public:
    explicit ChatsForPlugins(ChatPage *chat) : m_chat(chat) {}
    QString openChat() const override { return m_chat->chatId(); }
    bool draft(const QString &chat, const QString &text) override {
        return mine(chat) && (m_chat->pluginDraft(text), true);
    }
    bool note(const QString &chat, const QString &plugin, const QString &text) override {
        return mine(chat) && (m_chat->pluginNote(plugin, text), true);
    }
    bool send(const QString &chat, const QString &plugin, const QString &text) override {
        return mine(chat) && (m_chat->pluginSend(plugin, text), true);
    }
    bool show(const QString &chat, const QString &plugin, const QString &text) override {
        return mine(chat) && (m_chat->pluginShow(plugin, text), true);
    }

private:
    bool mine(const QString &chat) const { return !chat.isEmpty() && chat == m_chat->chatId(); }
    ChatPage *m_chat;
};
} // namespace

namespace {
// The pages, sized by the one showing: a QStackedWidget asks for the largest minimum of all its
// pages, so a wide page you aren't on (the start page) would stop a chat narrowing (beside a
// program's screen, or in a small window).
class PageStack : public QStackedWidget {
public:
    PageStack() {
        connect(this, &QStackedWidget::currentChanged, this, [this] { updateGeometry(); });
    }
    QSize minimumSizeHint() const override {
        return currentWidget() ? currentWidget()->minimumSizeHint() : QStackedWidget::minimumSizeHint();
    }
};
} // namespace

MainWindow::MainWindow(QWidget *parent) : QMainWindow(parent) {
    setWindowTitle("QwO");
    resize(1240, 780);
    restoreGeometry(QSettings().value("window/geometry").toByteArray());   // where it was last time
    // ...but never larger than the screen it is on, nor off it.
    if (QScreen *sc = screen()) {
        const QRect room = sc->availableGeometry();
        QRect g = frameGeometry();
        if (g.width() > room.width() || g.height() > room.height() || !room.intersects(g)) {
            resize(qMin(width(), room.width() - (g.width() - width())), qMin(height(), room.height() - (g.height() - height())));
            g = frameGeometry();
            move(qBound(room.left(), g.left(), qMax(room.left(), room.right() - g.width() + 1)),
                 qBound(room.top(), g.top(), qMax(room.top(), room.bottom() - g.height() + 1)));
        }
    }

    m_launch    = new LaunchPage;
    m_chat      = new ChatPage;
    // Plugins' programs (PluginHost.h): what they may do to a chat goes to the one open here.
    m_pluginChats = new ChatsForPlugins(m_chat);
    PluginHost::instance().setChats(m_pluginChats);
    QTimer::singleShot(0, this, [this] {
        // First, before any plugin program or chat runs with it: a runtime an update changed.
        const bool carried = QFileInfo(QCoreApplication::applicationDirPath() +
                                       "/../Resources/runtime/bin/python3").isExecutable();
        if (!carried && settings::current().setupDone && runtime::stale())
            refreshRuntime();
        PluginHost::instance().sync();
        m_chat->refreshPlugins();
        checkPluginUpdates();
        // A newer QwO: asked for once a day, unless turned off (Settings → Programs and folders).
        if (qEnvironmentVariableIsEmpty("AI_CONSOLE_NO_UPDATE_CHECK") && settings::current().checkUpdates &&
            appupdate::dueForCheck())
            AppUpdater::instance().check(false);
    });
    m_scriptGen = new ProcessPage;
    m_scriptRun = new ProcessPage;

    m_scriptGen->setStopOnBack(true);
    m_scriptGen->setNextAction("Run script");
    m_scriptRun->setStopOnBack(true);

    m_pages = new PageStack;
    for (QWidget *w : std::initializer_list<QWidget *>{m_launch, m_chat, m_scriptGen, m_scriptRun})
        m_pages->addWidget(w);

    // ---- sidebar: saved sessions ------------------------------------------
    auto *appTitle = new QLabel("QwO");
    appTitle->setObjectName("appTitle");
    auto *titleRow = new QHBoxLayout;
    titleRow->setContentsMargins(4, 2, 4, 8);
    titleRow->setSpacing(9);
    titleRow->addWidget(new style::LogoLabel(26));
    titleRow->addWidget(appTitle, 1);
    // A button that hides the sidebar, and one on the rail that shows it again.
    auto sidebarButton = [](const QString &objectName, const QString &tip) {
        auto *b = new QToolButton;
        b->setObjectName(objectName);
        b->setIcon(QIcon(style::glyphFile("sidebar", style::subtleColor())));
        b->setIconSize(QSize(18, 18));
        b->setToolTip(tip);
        return b;
    };
    QToolButton *hideSide = sidebarButton("sidebarToggle", "Hide the sidebar (⌃⌘S)");
    connect(hideSide, &QToolButton::clicked, this, [this] { setSidebarHidden(true); });
    titleRow->addWidget(hideSide);
    auto *newSession = new QPushButton("＋  New session");
    newSession->setToolTip("Back to the start page, to start a new chat or script run");
    connect(newSession, &QPushButton::clicked, this, &MainWindow::showLaunchPage);
    auto *saved = new QLabel("SAVED SESSIONS");
    saved->setObjectName("speaker");
    saved->setContentsMargins(6, 10, 0, 0);
    m_filter = new QLineEdit;
    m_filter->setObjectName("sessionFilter");
    m_filter->setPlaceholderText("Filter");
    m_filter->setClearButtonEnabled(true);
    m_filter->setToolTip("Show only sessions whose title or model contains this text");
    connect(m_filter, &QLineEdit::textChanged, this, &MainWindow::refreshSessions);
    m_sessions = new QListWidget;
    m_sessions->setObjectName("sessions");
    m_sessions->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_sessions->setTextElideMode(Qt::ElideRight);
    m_sessions->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_sessions, &QListWidget::itemClicked, this,
            [this](QListWidgetItem *item) { openSession(item->data(Qt::UserRole).toString()); });
    connect(m_sessions, &QListWidget::customContextMenuRequested, this, &MainWindow::sessionMenu);

    auto *sidebar = m_sidebar = new QWidget;
    sidebar->setObjectName("sidebar");
    sidebar->setAttribute(Qt::WA_StyledBackground);
    sidebar->setFixedWidth(250);
    auto *sideLayout = new QVBoxLayout(sidebar);
    sideLayout->setContentsMargins(10, 12, 10, 8);
    sideLayout->addLayout(titleRow);
    sideLayout->addWidget(newSession);
    sideLayout->addWidget(saved);
    sideLayout->addWidget(m_filter);
    sideLayout->addWidget(m_sessions, 1);
    auto *settingsButton = new QPushButton("Settings…");
    settingsButton->setFlat(true);
    settingsButton->setToolTip("Model server, Python, Claude Code and folders");
    connect(settingsButton, &QPushButton::clicked, this, &MainWindow::openSettings);
    auto *version = new QLabel("v" AI_CONSOLE_VERSION);
    version->setObjectName("subtle");
    auto *sideBottom = new QHBoxLayout;
    sideBottom->addWidget(settingsButton);
    sideBottom->addStretch(1);
    sideBottom->addWidget(version);
    sideLayout->addLayout(sideBottom);

    auto *central = new QWidget;
    auto *row = new QHBoxLayout(central);
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(0);
    // The rail: what is left of the sidebar while it is hidden.
    m_rail = new QWidget;
    m_rail->setObjectName("sidebar");
    m_rail->setAttribute(Qt::WA_StyledBackground);
    m_rail->setFixedWidth(48);
    auto *railLayout = new QVBoxLayout(m_rail);
    railLayout->setContentsMargins(6, 12, 6, 8);
    railLayout->setSpacing(6);
    QToolButton *showSide = sidebarButton("sidebarShow", "Show the sidebar (⌃⌘S)");
    showSide->setObjectName("railButton");
    connect(showSide, &QToolButton::clicked, this, [this] { setSidebarHidden(false); });
    auto *railNew = new QToolButton;
    railNew->setObjectName("railButton");
    railNew->setText("＋");
    railNew->setToolTip("New session");
    connect(railNew, &QToolButton::clicked, this, &MainWindow::showLaunchPage);
    auto *railSettings = new QToolButton;
    railSettings->setObjectName("railButton");
    railSettings->setText("⚙");
    railSettings->setToolTip("Settings…");
    connect(railSettings, &QToolButton::clicked, this, &MainWindow::openSettings);
    railLayout->addWidget(showSide, 0, Qt::AlignHCenter);
    railLayout->addWidget(railNew, 0, Qt::AlignHCenter);
    auto *railLine = new QFrame;
    railLine->setObjectName("railLine");
    railLine->setFixedSize(24, 1);
    railLayout->addSpacing(4);
    railLayout->addWidget(railLine, 0, Qt::AlignHCenter);
    railLayout->addSpacing(2);
    m_railRecent = new QVBoxLayout;
    m_railRecent->setSpacing(6);
    railLayout->addLayout(m_railRecent);
    railLayout->addStretch(1);
    // Chats drop off the rail as they get older than the setting, also while nothing else happens.
    auto *railTimer = new QTimer(this);
    railTimer->setInterval(5 * 60 * 1000);
    connect(railTimer, &QTimer::timeout, this, &MainWindow::refreshRail);
    railTimer->start();
    railLayout->addWidget(railSettings, 0, Qt::AlignHCenter);
    m_rail->hide();

    row->addWidget(sidebar);
    row->addWidget(m_rail);
    // The pages, with the line about updating QwO above them when there is one.
    auto *pagesColumn = new QWidget;
    auto *pc = new QVBoxLayout(pagesColumn);
    pc->setContentsMargins(0, 0, 0, 0);
    pc->setSpacing(0);
    m_updateBar = new UpdateBar;
    pc->addWidget(m_updateBar);
    pc->addWidget(m_pages, 1);
    row->addWidget(pagesColumn, 1);
    setCentralWidget(central);
    m_updateBar->say(appupdate::startUp(QStringLiteral(AI_CONSOLE_VERSION), appupdate::runningBundle()));

    connect(m_launch, &LaunchPage::serverPageRequested, this, &MainWindow::showServerPage);
    connect(m_launch, &LaunchPage::toolPageRequested,   this, &MainWindow::showToolPage);
    connect(m_launch, &LaunchPage::startRequested,      this, &MainWindow::startSession);
    connect(m_launch, &LaunchPage::continueRequested,   this, &MainWindow::continueChat);
    connect(m_launch, &LaunchPage::settingsRequested,   this, &MainWindow::openSettings);
    buildMenus();
    // A server or location that was edited away takes its log page (and the
    // tunnel / watcher running in it) with it.
    connect(m_launch, &LaunchPage::toolsChanged, this, [this] {
        for (auto it = m_toolPages.begin(); it != m_toolPages.end();) {
            const McpTool *tool = commands::findTool(it.key().section('/', 0, 0));
            const QString locId = it.key().section('/', 1);
            bool exists = false;
            if (tool)
                for (const ToolLocation &l : tool->locations)
                    exists = exists || l.id == locId;
            if (exists) {
                ++it;
            } else {
                delete it.value();      // ~ProcessPage stops its process
                it = m_toolPages.erase(it);
            }
        }
    });
    for (ProcessPage *p : {m_scriptGen, m_scriptRun})
        connect(p, &ProcessPage::backRequested, this, &MainWindow::showLaunchPage);
    connect(m_chat, &ChatPage::backRequested, this, &MainWindow::showLaunchPage);
    connect(m_chat, &ChatPage::workViewChanged, this, [this](bool inlineWork) {
        if (!m_chatRecord.isValid() || m_chatRecord.workInline == inlineWork)
            return;
        m_chatRecord.workInline = inlineWork;                 // kept with the conversation
        history::save(m_chatRecord);
    });
    connect(m_chat, &ChatPage::settingsChangeRequested, this, &MainWindow::changeChatSettings);
    connect(m_chat, &ChatPage::settingsChanged, this, [this](const LaunchConfig &config) {
        statusBar()->showMessage(config.summary());
        refreshSessions();
    });
    connect(qApp, &QCoreApplication::aboutToQuit, this, &MainWindow::shutdown);
    connect(m_scriptGen, &ProcessPage::nextActionRequested, this, [this] { runScript(m_pending); });

    // ---- keeping the saved sessions up to date ----------------------------
    // The messages themselves are written by the agent; the app keeps the
    // title and the "last used" time.
    connect(m_chat, &ChatPage::userMessageSent, this, [this](const QString &text) {
        if (!m_chatRecord.isValid())
            return;
        if (m_chatRecord.title.isEmpty()) {
            const QString line = text.simplified();
            m_chatRecord.title = line.isEmpty() ? QStringLiteral("Attachments") : line.left(60);
            m_launch->setOpenConversation(true, m_chatRecord.title);
        }
        m_chatRecord.updated = QDateTime::currentDateTime();
        history::save(m_chatRecord);
        refreshSessions();
    });
    connect(m_chat, &ChatPage::turnFinished, this, [this] {
        if (!m_chatRecord.isValid())
            return;
        m_chatRecord.updated = QDateTime::currentDateTime();
        history::save(m_chatRecord);
        refreshSessions();
    });
    connect(m_scriptRun, &ProcessPage::started, this, [this] { saveScriptRun(false, -1); });
    connect(m_scriptRun, &ProcessPage::finished, this,
            [this](int code, bool normal) { saveScriptRun(true, normal ? code : -1); });

    showLaunchPage();
}

// ---- menus, settings, about ---------------------------------------------------

void MainWindow::buildMenus() {
    QMenu *file = menuBar()->addMenu("File");
    QAction *newSession = file->addAction("New Session", this, &MainWindow::showLaunchPage);
    newSession->setShortcut(QKeySequence::New);
    QAction *back = file->addAction("Back to Start Page", this, &MainWindow::showLaunchPage);
    back->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_BracketLeft));
    QAction *find = file->addAction("Filter Sessions", this, [this] {
        m_filter->setFocus();
        m_filter->selectAll();
    });
    find->setShortcut(QKeySequence::Find);
    // On macOS these two move to the application menu, where they are expected.
    QAction *prefs = file->addAction("Settings…", this, &MainWindow::openSettings);
    prefs->setShortcut(QKeySequence::Preferences);
    prefs->setMenuRole(QAction::PreferencesRole);
    QAction *about = file->addAction("About QwO", this, &MainWindow::showAbout);
    about->setMenuRole(QAction::AboutRole);
    QAction *updates = file->addAction("Check for Updates…", this, [] { AppUpdater::instance().check(true); });
    updates->setObjectName("checkForUpdates");
    updates->setMenuRole(QAction::ApplicationSpecificRole);

    QMenu *view = menuBar()->addMenu("View");
    m_sidebarAction = view->addAction("Hide Sidebar", this, [this] { setSidebarHidden(m_sidebar->isVisible()); });
    m_sidebarAction->setShortcut(QKeySequence(Qt::CTRL | Qt::META | Qt::Key_S));   // ⌃⌘S, as in macOS apps
    setSidebarHidden(QSettings().value("window/sidebarHidden").toBool());
    // The chat's panel on the right: hidden and shown the same way.
    QAction *panel = view->addAction(m_chat->panelVisible() ? "Hide Panel" : "Show Panel", this,
                                     [this] { m_chat->setPanelVisible(!m_chat->panelVisible()); });
    panel->setShortcut(QKeySequence(Qt::CTRL | Qt::META | Qt::Key_P));            // ⌃⌘P
    panel->setToolTip("The chat's panel on the right: model, servers, workers, jobs and the model's work");
    connect(m_chat, &ChatPage::panelVisibilityChanged, panel,
            [panel](bool on) { panel->setText(on ? "Hide Panel" : "Show Panel"); });

    // Edit: the usual commands, for whichever text has the focus (a message in
    // the chat, the message box, a field). A text field takes these keys itself
    // first; the menu is for the mouse, for text that is only selectable, and
    // so that macOS adds its own entries (Emoji & Symbols, Dictation).
    QMenu *edit = menuBar()->addMenu("Edit");
    auto command = [edit](const QString &name, QKeySequence::StandardKey key, const char *slot) {
        QAction *a = edit->addAction(name, edit, [slot] {
            QWidget *w = QApplication::focusWidget();
            if (w && w->metaObject()->indexOfSlot(QByteArray(slot) + "()") >= 0)
                QMetaObject::invokeMethod(w, slot);
        });
        a->setShortcut(key);
    };
    command("Undo", QKeySequence::Undo, "undo");
    command("Redo", QKeySequence::Redo, "redo");
    edit->addSeparator();
    command("Cut", QKeySequence::Cut, "cut");
    command("Copy", QKeySequence::Copy, "copy");
    command("Paste", QKeySequence::Paste, "paste");
    command("Select All", QKeySequence::SelectAll, "selectAll");
}

void MainWindow::refreshRail() {
    if (!m_railRecent)
        return;
    while (QLayoutItem *item = m_railRecent->takeAt(0)) {
        // Later, not now: this may run from the click of the very button being replaced.
        if (QWidget *w = item->widget()) {
            w->hide();
            w->setParent(nullptr);
            w->deleteLater();
        }
        delete item;
    }
    const int hours = settings::current().recentHours;
    if (hours <= 0)
        return;
    const QDateTime since = QDateTime::currentDateTime().addSecs(-qint64(hours) * 3600);
    const QString open = m_pages->currentWidget() == m_chat ? m_chatRecord.id : QString();
    int shown = 0;
    for (const SessionRecord &r : history::list()) {           // most recently used first
        if (!r.chat || r.updated < since)
            continue;
        if (++shown > 10)                                       // the rail is narrow; the sidebar has them all
            break;
        // Its initials: the first letters of its first two words (":3" style, short and stable).
        QString initials;
        for (const QString &word : r.displayTitle().split(QRegularExpression(QStringLiteral("[^\\w]+")), Qt::SkipEmptyParts)) {
            initials += word.at(0).toUpper();
            if (initials.size() == 2)
                break;
        }
        auto *b = new QToolButton;
        b->setObjectName("railChat");
        b->setText(initials.isEmpty() ? QStringLiteral("•") : initials);
        b->setCheckable(true);
        b->setChecked(r.id == open);
        b->setFixedSize(34, 30);
        b->setToolTip(QStringLiteral("%1\n%2 · %3").arg(r.displayTitle(),
                                                        QLocale().toString(r.updated, QLocale::ShortFormat),
                                                        r.config.shortModel()));
        connect(b, &QToolButton::clicked, this, [this, id = r.id] { openSession(id); });
        m_railRecent->addWidget(b, 0, Qt::AlignHCenter);
    }
}

void MainWindow::setSidebarHidden(bool hidden) {
    m_sidebar->setVisible(!hidden);
    m_rail->setVisible(hidden);
    refreshRail();
    if (m_sidebarAction)
        m_sidebarAction->setText(hidden ? "Show Sidebar" : "Hide Sidebar");
    QSettings().setValue("window/sidebarHidden", hidden);
}

// Once a day, if you have plugins installed from an archive and the check is on (Settings →
// Plugins → Browse plugins…): which have a newer version in an index. Said here and in Settings;
// nothing is installed by itself. AI_CONSOLE_NO_UPDATE_CHECK turns it off (the tests).
void MainWindow::checkPluginUpdates() {
    if (!qEnvironmentVariableIsEmpty("AI_CONSOLE_NO_UPDATE_CHECK") || !pluginindex::dueForCheck())
        return;
    const QList<plugins::Plugin> all = plugins::all();
    if (std::none_of(all.cbegin(), all.cend(), [](const plugins::Plugin &p) { return p.origin == QLatin1String("installed"); }))
        return;                                    // nothing that could be updated: no request at all
    QPointer<MainWindow> self(this);
    pluginindex::fetch(pluginindex::indexes(), [self](const QList<pluginindex::Entry> &entries, const QStringList &) {
        QJsonObject found;
        QStringList said;
        for (const pluginindex::Update &u : pluginindex::updates(entries)) {
            found[u.plugin.m.id] = QJsonObject{{"version", u.version.version}, {"index", u.entry.index}};
            said << QStringLiteral("%1 %2").arg(u.plugin.m.name, u.version.version);
        }
        QString why;
        pluginindex::markChecked(found, &why);
        if (self && !said.isEmpty())
            self->statusBar()->showMessage(QStringLiteral("Newer plugin versions: %1 (Settings → Plugins → Browse "
                                                          "plugins…)").arg(said.join(", ")), 20000);
    });
}

void MainWindow::openSettings() {
    SettingsDialog dialog(settings::current(), this);
    const int answer = dialog.exec();
    // Plugins are installed, removed and turned on at once (Settings → Plugins), OK or Cancel.
    PluginHost::instance().sync();
    m_chat->refreshPlugins();
    m_launch->pluginsChanged();
    if (answer != QDialog::Accepted)
        return;
    QString error;
    if (!settings::save(dialog.settings(), &error)) {
        style::showSaved();
        QMessageBox::warning(this, "Settings", QStringLiteral("Could not write %1:\n%2").arg(settings::path(), error));
        return;
    }
    style::showSaved();
    m_launch->settingsChanged();
    refreshRail();                            // the hours for recent chats may have changed
    statusBar()->showMessage("Settings saved — they apply to sessions started from now on", 6000);
    if (dialog.setupRequested())
        runSetup();
}

bool MainWindow::refreshRuntime() {
    QDialog box(this);
    box.setObjectName("runtimeRefresh");
    box.setWindowTitle("Updating QwO's Python");
    auto *text = new QLabel("This version of QwO uses a new Python runtime. Getting it now; the one you have "
                            "stays in use until the new one is checked.");
    text->setWordWrap(true);
    auto *step = new QLabel;
    step->setObjectName("subtle");
    auto *bar = new QProgressBar;
    bar->setRange(0, 0);
    auto *later = new QPushButton("Later");
    auto *row = new QHBoxLayout;
    row->addStretch(1);
    row->addWidget(later);
    auto *layout = new QVBoxLayout(&box);
    layout->addWidget(text);
    layout->addWidget(bar);
    layout->addWidget(step);
    layout->addLayout(row);
    box.setMinimumWidth(440);

    RuntimeInstaller installer;
    bool ok = false;
    QString why;
    connect(&installer, &RuntimeInstaller::status, &box, [step](const QString &s) { step->setText(s); });
    connect(&installer, &RuntimeInstaller::progress, &box, [bar](qint64 got, qint64 total) {
        if (total > 0) {
            bar->setRange(0, 1000);
            bar->setValue(int(got * 1000 / total));
        }
    });
    connect(&installer, &RuntimeInstaller::finished, &box, [&](bool success, const QString &error) {
        ok = success;
        if (why.isEmpty())
            why = error;
        box.accept();
    });
    connect(later, &QPushButton::clicked, &box, [&] {
        why = QStringLiteral("You chose Later.");
        installer.cancel();
        box.reject();
    });
    QTimer::singleShot(0, &installer, &RuntimeInstaller::start);
    box.exec();
    if (installer.isRunning())
        installer.cancel();
    m_updateBar->say(ok ? QStringLiteral("QwO's Python runtime was updated for this version.")
                        : QStringLiteral("QwO's Python runtime wasn't updated: %1 The one you had is still used; QwO "
                                         "tries again the next time it starts.").arg(why));
    return ok;
}

// The setup window: on the first start, and from Settings. Closing it counts
// as "later": it does not come back by itself, Settings has it.
void MainWindow::runSetup() {
    SetupDialog dialog(settings::current(), this);
    AppSettings result = dialog.exec() == QDialog::Accepted ? dialog.result() : settings::current();
    result.setupDone = true;
    QString error;
    if (!settings::save(result, &error))
        QMessageBox::warning(this, "Setup", QStringLiteral("Could not write %1:\n%2").arg(settings::path(), error));
    m_launch->settingsChanged();
}

void MainWindow::showAbout() {
    QMessageBox::about(this, "About QwO",
                       QStringLiteral("<h3>QwO %1</h3>"
                                      "<p>A desktop console for running a model with MCP tools: a local model through "
                                      "any OpenAI-compatible server, or Claude Code. Chats and script runs are saved "
                                      "and can be continued with another model or other tools.</p>"
                                      "<p>Settings, MCP servers and saved sessions are kept in<br><code>%2</code></p>"
                                      "<p>MIT licence. Built with Qt %3.</p>")
                           .arg(AI_CONSOLE_VERSION, QFileInfo(settings::path()).absolutePath().toHtmlEscaped(), qVersion()));
}

void MainWindow::changeEvent(QEvent *event) {
    QMainWindow::changeEvent(event);
    if (event->type() == QEvent::PaletteChange || event->type() == QEvent::StyleChange) {
        const QIcon icon(style::glyphFile("sidebar", style::subtleColor()));
        for (QToolButton *b : findChildren<QToolButton *>())
            if (b->objectName() == "sidebarToggle" || b->toolTip().startsWith("Show the sidebar"))
                b->setIcon(icon);
    }
}

void MainWindow::closeEvent(QCloseEvent *event) {
    QSettings().setValue("window/geometry", saveGeometry());
    QMainWindow::closeEvent(event);
    if (event->isAccepted()) {
        hide();          // the window goes at once; stopping things may take a few seconds
        shutdown();
    }
}

MainWindow::~MainWindow() {
    PluginHost::instance().forgetChats(m_pluginChats);      // its chat page goes with it
    delete m_pluginChats;
    shutdown();
}

// ---- closing --------------------------------------------------------------------

// Nothing the app started is left running behind it:
//   - the chat agent, and with it the MCP servers it runs
//   - a script run or a script being written
//   - the services behind MCP servers that were started from here (their
//     watcher is told to stop them; one that was already running is left
//     alone), and the ssh tunnels to them
//   - the model server, if "Start server" started it
// What was started outside the app (a server in a terminal, a service that was
// already up) is not the app's to stop.
void MainWindow::shutdown() {
    if (m_shutDown)
        return;
    m_shutDown = true;

    AppUpdater::instance().installOnQuit();   // a prepared update goes in place once the app has quit
    m_chat->stopAgent();
    PluginHost::instance().stopAll();      // app.quitting, then each plugin's program is stopped
    m_scriptGen->stop();
    m_scriptRun->stop();

    // Ask every service watcher at once, then give them a common deadline.
    for (ProcessPage *page : std::as_const(m_toolPages))
        page->requestServiceShutdown();
    QElapsedTimer waited;
    waited.start();
    constexpr int kServiceStopMs = 10000;
    for (ProcessPage *page : std::as_const(m_toolPages)) {
        page->waitForFinished(qMax(0, kServiceStopMs - int(waited.elapsed())));
        page->stop();
    }

    for (auto it = m_servers.cbegin(); it != m_servers.cend(); ++it) {
        it->page->stop();
        // A server that runs outside the command that started it (LM Studio's
        // "lms server start" returns at once) has a command of its own to stop it.
        const ProviderConfig *p = settings::findProvider(it.key());
        const QStringList stopCommand = p ? QProcess::splitCommand(p->stopCommand) : QStringList();
        if (it->started && !stopCommand.isEmpty()) {
            const QProcessEnvironment env = commands::environment();
            QProcess stopper;
            stopper.setProcessEnvironment(env);
            stopper.start(commands::resolveProgram(stopCommand.first(), env), stopCommand.mid(1));
            if (!stopper.waitForFinished(10000))
                stopper.kill();
        }
    }
}

ProcessPage *MainWindow::serverPage(const QString &providerId) {
    ServerRun &run = m_servers[providerId];
    if (!run.page) {
        run.page = new ProcessPage;
        run.page->setStopOnBack(false);      // the server outlives the log view
        m_pages->addWidget(run.page);
        connect(run.page, &ProcessPage::backRequested, this, &MainWindow::showLaunchPage);
        connect(run.page, &ProcessPage::started, this, [this, providerId] { m_servers[providerId].started = true; });
    }
    return run.page;
}

bool MainWindow::anyServerRunning() const {
    return std::any_of(m_servers.cbegin(), m_servers.cend(), [](const ServerRun &r) { return r.page->isRunning(); });
}

void MainWindow::showServerPage(const LaunchConfig &config, bool alreadyUp) {
    // Only launch if nothing is serving — neither our own process nor one
    // started from a terminal (which we can see but don't own).
    const ProviderConfig provider = commands::providerFor(config);
    ProcessPage *page = serverPage(provider.id);
    const QString header = QStringLiteral("<b>%1</b> — %2").arg(provider.name.toHtmlEscaped(), config.model.section('/', -1));
    if (!page->isRunning()) {
        if (!alreadyUp) {
            m_servers[provider.id].model = config.model;
            page->begin(header, commands::serverCommand(config), commands::environment());
        } else if (!page->hasContent()) {
            page->showIdle(header, commands::serverCommand(config), commands::environment(),
                           QStringLiteral("[A server already answers at %1, but it was not started from this app, "
                                          "so there is no log to show here.]").arg(commands::serverBaseUrl(provider)));
        }
    }
    m_pages->setCurrentWidget(page);
    statusBar()->showMessage(QStringLiteral("Server — %1").arg(config.model));
}

void MainWindow::showToolPage(const QString &toolName, const QString &location, bool alreadyUp) {
    const McpTool *tool = commands::findTool(toolName);
    const ToolLocation *loc = tool ? tool->location(location) : nullptr;
    if (!loc)
        return;
    // One page (one process, one log) per tool *location*: the remote log and
    // the local log are different things and both may be running.
    ProcessPage *&page = m_toolPages[toolName + '/' + loc->id];
    if (!page) {
        page = new ProcessPage;
        page->setStopOnBack(false);      // tunnels/services keep running while you chat
        m_pages->addWidget(page);
        connect(page, &ProcessPage::backRequested, this, &MainWindow::showLaunchPage);
    }
    const QString header = QStringLiteral("<b>%1</b> — %2").arg(tool->name, loc->label);
    if (!page->isRunning()) {
        if (!alreadyUp) {
            page->begin(header, loc->start, commands::environment());
        } else if (!page->hasContent()) {
            // Reachable, but not through anything this page started (e.g. a
            // tunnel opened in a terminal), so there is no output to show.
            page->showIdle(header, loc->start, commands::environment(),
                           QStringLiteral("[%1 already answers at %2, but it was not started from this app, so there is "
                                          "no log to show here.]\n[\"Run again\" runs the start/watch command anyway.]")
                               .arg(loc->label, loc->healthUrl));
        }
    }
    m_pages->setCurrentWidget(page);
    statusBar()->showMessage(QStringLiteral("%1 — %2").arg(tool->name, loc->label));
}

// ---- starting, continuing and reopening sessions ---------------------------------

void MainWindow::startSession(const LaunchConfig &config) {
    if (config.mode == LaunchConfig::PromptMode::Chat) {
        if (!confirmLeaveChat())
            return;
        m_chatRecord = history::create(true, config);
        startChat();
        if (const QJsonObject preset = LaunchPage::presetJson(config.preset); !preset.isEmpty())
            m_chat->applyPreset(preset);         // a plugin's chat preset: its system, instructions, message
    } else if (config.scriptSource == LaunchConfig::ScriptSource::Generate) {
        m_pending = config;
        const QString configPath = commands::writeSessionConfig(config);
        QDir().mkpath(QFileInfo(config.scriptPath).absolutePath());
        m_scriptGen->begin(QStringLiteral("<b>Writing script with Claude</b> — %1").arg(QFileInfo(config.scriptPath).fileName()),
                           commands::generateScriptCommand(config, configPath),
                           commands::sessionEnvironment(configPath, config));
        m_pages->setCurrentWidget(m_scriptGen);
        refreshSessions();
    } else {
        runScript(config);
    }
    statusBar()->showMessage(config.summary());
}

// "Continue" on the start page: back to the open chat. If the model or the MCP
// servers were changed there, the agent is restarted with them; the
// conversation itself is in the saved messages, so nothing is lost.
void MainWindow::continueChat(const LaunchConfig &config) {
    if (!m_chatRecord.isValid())
        return;
    if (history::sameSettings(config, m_chatRecord.config) && m_chat->isAgentRunning()) {
        showChat();
        return;
    }
    if (!confirmLeaveChat())
        return;
    // Only the model or the effort changed: the running agent can take that.
    const bool live = history::sameBackendAndTools(config, m_chatRecord.config) && m_chat->isAgentRunning() &&
                      !m_chat->isBusy();
    const bool serverRestarted = restartServerFor(config);
    m_chatRecord.config  = config;
    m_chatRecord.updated = QDateTime::currentDateTime();
    history::save(m_chatRecord);
    if (live) {
        m_chat->applySettings(config, serverRestarted);
        showChat();
    } else {
        startChat(serverRestarted);
    }
}

// The model picker or the effort scale on the chat page: carry on with the
// same conversation, answered by another model or at another effort level.
void MainWindow::changeChatSettings(const LaunchConfig &config) {
    if (!m_chatRecord.isValid())
        return;
    const bool live = history::sameBackendAndTools(config, m_chatRecord.config) && m_chat->isAgentRunning();
    const bool serverRestarted = restartServerFor(config);
    m_chatRecord.config  = config;
    m_chatRecord.updated = QDateTime::currentDateTime();
    history::save(m_chatRecord);
    m_launch->setConfig(config);              // the start page shows what the chat uses
    if (live)
        m_chat->applySettings(config, serverRestarted);
    else
        startChat(serverRestarted);           // another backend: its agent takes over the saved conversation
    statusBar()->showMessage(config.summary());
    refreshSessions();
}

// A model server started from here with "{model}" in its command serves that
// one model. When the chat moves to another local model, start it again with
// the new one (the chat's next message waits for it; see agent.py).
bool MainWindow::restartServerFor(const LaunchConfig &config) {
    const ProviderConfig provider = commands::providerFor(config);
    const auto it = m_servers.constFind(provider.id);
    if (provider.isCli() || config.model.isEmpty() || it == m_servers.cend() || !it->page->isRunning() ||
        config.model == it->model || !provider.startCommand.contains(QLatin1String("{model}")))
        return false;
    m_servers[provider.id].model = config.model;
    it->page->begin(QStringLiteral("<b>%1</b> — %2").arg(provider.name.toHtmlEscaped(), config.model.section('/', -1)),
                    commands::serverCommand(config), commands::environment());
    return true;
}

void MainWindow::openSession(const QString &id) {
    const SessionRecord record = history::load(id);
    if (!record.isValid()) {
        refreshSessions();
        return;
    }
    if (record.chat) {
        if (record.id == m_chatRecord.id && m_chat->isAgentRunning()) {
            showChat();                           // it never stopped: just go back to it
            return;
        }
        if (!confirmLeaveChat()) {
            refreshSessions();                    // put the selection back
            return;
        }
        m_chatRecord = record;
        m_launch->setConfig(record.config);       // so the start page shows what this chat uses
        startChat();
    } else {
        if (record.id != m_scriptRecord.id) {
            m_scriptRun->stop();                  // a run still going is saved under its own record first
            m_scriptRecord = record;
            QFile f(history::outputPath(record));
            const QString output = f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.readAll())
                                                               : QStringLiteral("[no output was saved for this run]");
            const QString configPath = commands::writeSessionConfig(record.config);
            m_scriptRun->showIdle(QStringLiteral("<b>Script</b> — %1 · %2").arg(record.displayTitle(), record.config.summary()),
                                  commands::scriptRunCommand(record.config.scriptPath),
                                  commands::sessionEnvironment(configPath, record.config),
                                  output.trimmed());
        }
        showScriptRun();
    }
}

void MainWindow::startChat(bool waitForServer) {
    const LaunchConfig &config = m_chatRecord.config;
    const QString messages   = history::messagesPath(m_chatRecord);
    const QString configPath = commands::writeSessionConfig(config, messages, waitForServer);
    m_chat->setProviderModels(m_launch->providerModels());
    m_chat->setWorkInline(m_chatRecord.workInline, false);   // this conversation's view, before it is drawn
    const Command agent = config.backend == LaunchConfig::Backend::ClaudeCode ? commands::claudeChatCommand(configPath, config)
                        : config.backend == LaunchConfig::Backend::Codex      ? commands::codexChatCommand(configPath, config)
                                                                              : commands::agentChatCommand(configPath);
    m_chat->begin(config, agent, commands::sessionEnvironment(configPath, config), messages);
    PluginHost::instance().event("chat.opened", m_chatRecord.id, QJsonObject{{"title", m_chatRecord.title}});
    m_launch->setOpenConversation(true, m_chatRecord.title);
    showChat();
}

void MainWindow::showChat() {
    m_chat->setProviderModels(m_launch->providerModels());   // a server may have reported more since
    m_pages->setCurrentWidget(m_chat);
    statusBar()->showMessage(m_chatRecord.config.summary());
    refreshSessions();
}

void MainWindow::showScriptRun() {
    m_pages->setCurrentWidget(m_scriptRun);
    statusBar()->showMessage(m_scriptRecord.config.summary());
    refreshSessions();
}

// Starting another chat or changing the open one's settings stops its agent.
// That is harmless between turns, but would cut off a reply being written.
bool MainWindow::confirmLeaveChat() {
    if (!m_chat->isBusy())
        return true;
    return QMessageBox::question(this, "Reply in progress",
                                 QStringLiteral("“%1” is still being answered. Stop that reply?\n\n"
                                                "(To let it finish, choose No: the chat keeps running while you "
                                                "look at other pages.)")
                                     .arg(m_chatRecord.displayTitle())) == QMessageBox::Yes;
}

void MainWindow::runScript(const LaunchConfig &config) {
    m_scriptRun->stop();                          // a run still going is saved under its own record first
    m_scriptRecord = history::create(false, config, QFileInfo(config.scriptPath).fileName());
    const QString configPath = commands::writeSessionConfig(config);
    m_scriptRun->begin(QStringLiteral("<b>Script</b> — %1 · %2").arg(QFileInfo(config.scriptPath).fileName(), config.summary()),
                       commands::scriptRunCommand(config.scriptPath),
                       commands::sessionEnvironment(configPath, config));
    showScriptRun();
}

// Keep the saved copy of the script run on screen in step with the page.
void MainWindow::saveScriptRun(bool finished, int exitCode) {
    if (!m_scriptRecord.isValid())
        return;
    m_scriptRecord.finished = finished;
    m_scriptRecord.exitCode = exitCode;
    m_scriptRecord.updated  = QDateTime::currentDateTime();
    history::save(m_scriptRecord);
    QFile f(history::outputPath(m_scriptRecord));
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        f.write(m_scriptRun->output().toUtf8());
    refreshSessions();
}

void MainWindow::showLaunchPage() {
    m_pages->setCurrentWidget(m_launch);
    statusBar()->showMessage(anyServerRunning() ? "Ready — server running (started here)" : "Ready");
    refreshSessions();
}

// ---- the session list ---------------------------------------------------------

void MainWindow::refreshSessions() {
    refreshRail();
    // What is on screen decides which row is highlighted.
    QString current;
    if (m_pages->currentWidget() == m_chat)
        current = m_chatRecord.id;
    else if (m_pages->currentWidget() == m_scriptRun)
        current = m_scriptRecord.id;

    const QString filter = m_filter->text().trimmed();
    m_sessions->clear();
    for (const SessionRecord &r : history::list()) {
        if (!filter.isEmpty() && !r.displayTitle().contains(filter, Qt::CaseInsensitive) &&
            !r.config.summary().contains(filter, Qt::CaseInsensitive))
            continue;
        QString detail;
        if (r.chat) {
            detail = r.config.shortModel();
            if (r.id == m_chatRecord.id && m_chat->isAgentRunning())
                detail += m_chat->isBusy() ? " · answering…" : " · open";
        } else {
            detail = r.id == m_scriptRecord.id && m_scriptRun->isRunning() ? QStringLiteral("running…")
                     : !r.finished                                        ? QStringLiteral("did not finish")
                     : r.exitCode == 0                                    ? QStringLiteral("finished")
                     : r.exitCode < 0                                     ? QStringLiteral("stopped")
                                                                          : QStringLiteral("failed (%1)").arg(r.exitCode);
        }
        // Second line: the time first, so it survives when the line is cut short.
        auto *item = new QListWidgetItem(QStringLiteral("%1\n%2 · %3%4")
                                             .arg(r.displayTitle(), when(r.updated), r.chat ? "" : "Script ", detail));
        item->setData(Qt::UserRole, r.id);
        item->setToolTip(QStringLiteral("%1\n%2\nStarted %3")
                             .arg(r.displayTitle(), r.config.summary(), r.created.toString("yyyy-MM-dd HH:mm")));
        m_sessions->addItem(item);
        if (r.id == current)
            m_sessions->setCurrentItem(item);
    }
}

void MainWindow::sessionMenu(const QPoint &pos) {
    QListWidgetItem *item = m_sessions->itemAt(pos);
    if (!item)
        return;
    SessionRecord record = history::load(item->data(Qt::UserRole).toString());
    if (!record.isValid())
        return;
    QMenu menu(this);
    QAction *open   = menu.addAction("Open");
    QAction *rename = menu.addAction("Rename…");
    menu.addSeparator();
    QAction *remove = menu.addAction("Delete");
    QAction *chosen = menu.exec(m_sessions->viewport()->mapToGlobal(pos));
    if (chosen == open) {
        openSession(record.id);
    } else if (chosen == rename) {
        bool ok = false;
        const QString title = QInputDialog::getText(this, "Rename session", "Title:", QLineEdit::Normal,
                                                    record.displayTitle(), &ok).trimmed();
        if (!ok || title.isEmpty())
            return;
        record.title = title;
        history::save(record);
        if (record.id == m_chatRecord.id) {
            m_chatRecord.title = title;
            m_launch->setOpenConversation(true, title);
        }
        if (record.id == m_scriptRecord.id)
            m_scriptRecord.title = title;
        refreshSessions();
    } else if (chosen == remove) {
        if (QMessageBox::question(this, "Delete session",
                                  QStringLiteral("Delete “%1”? This cannot be undone.").arg(record.displayTitle())) ==
            QMessageBox::Yes)
            deleteSession(record);
    }
}

void MainWindow::deleteSession(const SessionRecord &record) {
    // Forget it before stopping what runs in it: stopping would otherwise save it again.
    if (record.id == m_chatRecord.id) {
        m_chatRecord = {};
        m_chat->stopAgent();
        m_launch->setOpenConversation(false);
        if (m_pages->currentWidget() == m_chat)
            m_pages->setCurrentWidget(m_launch);
    }
    if (record.id == m_scriptRecord.id) {
        m_scriptRecord = {};
        m_scriptRun->stop();
        if (m_pages->currentWidget() == m_scriptRun)
            m_pages->setCurrentWidget(m_launch);
    }
    history::remove(record);
    refreshSessions();
}
