// The chat page's part in plugins (docs/plugin-protocol.md): the Plugins tab and its panels,
// slash commands, file actions on attachments, cards for tool results, the events a chat sends
// to plugins' programs, and what a plugin may do to the chat (each marked as the plugin's).

#include "ChatPage.h"

#include <QApplication>
#include <QBoxLayout>
#include <QButtonGroup>
#include <QComboBox>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QLabel>
#include <QMenu>
#include <QPushButton>
#include <QMessageBox>
#include <QRegularExpression>
#include <QScrollArea>
#include <QStackedWidget>
#include <QTextCursor>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>

#include "ChatInput.h"
#include "Contributions.h"
#include "McpServers.h"
#include "MessageView.h"
#include "PanelView.h"
#include "PluginHost.h"

namespace {
// The plugins' contributions of one kind that can be used now: (plugin, contribution).
QList<std::pair<plugins::Plugin, plugins::Contribution>> contributions(const QString &kind) {
    QList<std::pair<plugins::Plugin, plugins::Contribution>> out;
    for (const plugins::Plugin &p : plugins::usable())
        for (const plugins::Contribution &c : p.m.of(kind))
            out.append({p, c});
    return out;
}

QString slashOf(const plugins::Contribution &c) { return c.json.value("slash").toString(c.id); }

// Whether a file matches a file action: by its extension, or the first bytes it starts with.
bool fileMatches(const QJsonObject &match, const QString &path) {
    const QString ext = QFileInfo(path).suffix().toLower();
    for (const QJsonValue &e : match.value("extensions").toArray())
        if (!ext.isEmpty() && e.toString().toLower() == ext)
            return true;
    const QJsonArray magic = match.value("magic").toArray();
    if (magic.isEmpty())
        return false;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return false;
    const QByteArray head = f.read(16);
    for (const QJsonValue &m : magic)
        if (head.startsWith(QByteArray::fromHex(m.toString().toLatin1())))
            return true;
    return false;
}

// A card's tool, "ghidra__decompile*" style, against a tool's name.
bool toolMatches(const QString &pattern, const QString &tool) {
    const QRegularExpression re(QRegularExpression::anchoredPattern(
        QRegularExpression::wildcardToRegularExpression(pattern, QRegularExpression::NonPathWildcardConversion)));
    return re.match(tool).hasMatch();
}
} // namespace

QString ChatPage::chatId() const {
    return m_messagesPath.isEmpty() ? QString() : QFileInfo(m_messagesPath).absoluteDir().dirName();
}

// ---- what a plugin may do to the chat ----------------------------------------------------------

void ChatPage::pluginDraft(const QString &text) {
    m_input->setPlainText(text);
    QTextCursor c = m_input->textCursor();
    c.movePosition(QTextCursor::End);
    m_input->setTextCursor(c);
    m_input->setFocus();
}

void ChatPage::pluginNote(const QString &plugin, const QString &text) {
    m_pendingNotes << QStringLiteral("From the %1 plugin: %2").arg(plugin, text);
    addNote(QStringLiteral("◆ The %1 plugin left a note for the model, sent with your next message.").arg(plugin));
}

void ChatPage::pluginShow(const QString &plugin, const QString &text) {
    addNote(QStringLiteral("◆ %1: %2").arg(plugin, text));
}

void ChatPage::pluginSend(const QString &plugin, const QString &text) {
    if (text.trimmed().isEmpty())
        return;
    if (!m_ready || m_turnActive || m_configuring) {
        if (m_queuedSends.size() < 5)              // a plugin can't pile up messages
            m_queuedSends.append({plugin, text});
        return;
    }
    // Its own message, not yours: what you are typing, your attachments and the slash commands
    // stay out of it, and it says whose it is (saved with the conversation, and seen by the model).
    addNote(QStringLiteral("◆ Sent by the %1 plugin:").arg(plugin));
    sendMessage(QStringLiteral("[From the %1 plugin] %2").arg(plugin, text.trimmed()), false);
}

void ChatPage::sendQueued() {
    if (m_queuedSends.isEmpty() || !m_ready || m_turnActive || m_configuring)
        return;
    const auto next = m_queuedSends.takeFirst();
    pluginSend(next.first, next.second);
}

// ---- the Plugins tab -------------------------------------------------------------------------------

void ChatPage::buildPluginsPage(QStackedWidget *pages, QHBoxLayout *tabRow) {
    m_pluginsTab = new QToolButton;
    m_pluginsTab->setObjectName("panelTab");
    m_pluginsTab->setText("Plugins");
    m_pluginsTab->setToolTip("The panels your plugins add to this chat");
    m_pluginsTab->setCheckable(true);
    QFont bold = m_pluginsTab->font();
    bold.setWeight(QFont::DemiBold);
    m_pluginsTab->setMinimumWidth(QFontMetrics(bold).horizontalAdvance(m_pluginsTab->text()) + 20);
    m_panelTabs->addButton(m_pluginsTab, PluginsTab);
    tabRow->insertWidget(tabRow->count() - 1, m_pluginsTab);    // before the stretch
    m_pluginsTab->hide();

    auto *page = new QWidget;
    page->setObjectName("pluginsPage");
    auto *col = new QVBoxLayout(page);
    col->setContentsMargins(0, 0, 0, 0);
    col->setSpacing(6);
    m_pluginPanels = new QComboBox;
    m_pluginPanels->setObjectName("pluginPanels");
    connect(m_pluginPanels, &QComboBox::currentIndexChanged, this, [this] { openPluginPanel(); });
    col->addWidget(m_pluginPanels);
    auto *content = new QWidget;
    content->setObjectName("panelColumn");
    auto *contentCol = new QVBoxLayout(content);
    contentCol->setContentsMargins(0, 0, 6, 0);
    m_pluginView = new PanelView;
    m_pluginView->setObjectName("pluginView");
    m_pluginView->onAction = [this](const QString &action, const QJsonValue &value, const QJsonObject &form) {
        pluginPanelAction(action, value, form);
    };
    m_pluginView->onLink = [this](const QString &url) {
        QMessageBox ask(QMessageBox::Question, "Open link", QStringLiteral("Open this link?\n\n%1").arg(url),
                        QMessageBox::Yes | QMessageBox::No, this);
        ask.setTextFormat(Qt::PlainText);                 // the address as it is, nothing made to look otherwise
        ask.setDefaultButton(QMessageBox::No);
        if (ask.exec() == QMessageBox::Yes)
            QDesktopServices::openUrl(QUrl(url));
    };
    contentCol->addWidget(m_pluginView);
    auto *scroll = new QScrollArea;
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidget(content);
    col->addWidget(scroll, 1);
    pages->addWidget(page);

    PluginHost &host = PluginHost::instance();
    connect(&host, &PluginHost::panelUpdated, this,
            [this](const QString &plugin, const QString &panel, const QString &chat, const QJsonObject &c) {
                const QString wanted = plugin + '\n' + panel;
                if (m_pluginPanels->currentData().toString() == wanted && (chat == QLatin1String("*") || chat == chatId()))
                    m_pluginView->setContent(c);
            });
    connect(&host, &PluginHost::notified, this, [this](const QString &plugin, const QString &title, const QString &text) {
        const QString name = PluginHost::instance().name(plugin);
        pluginShow(name, title.isEmpty() ? text : text.isEmpty() ? title : title + QStringLiteral(" — ") + text);
        QApplication::alert(window());
    });
    connect(&host, &PluginHost::statusChanged, this, [this](const QString &plugin) {
        if (m_pluginPanels->currentData().toString().section('\n', 0, 0) == plugin && isVisible())
            openPluginPanel();
    });

    // The commands: a hint as you type "/…", and a menu of them all.
    connect(m_input, &QPlainTextEdit::textChanged, this, [this] { updateCommandHint(); });
    m_workspaceTimer.setSingleShot(true);
    m_workspaceTimer.setInterval(2000);
    connect(&m_workspaceTimer, &QTimer::timeout, this, [this] {
        if (m_workspaceChanged.isEmpty())
            return;
        PluginHost::instance().event("workspace.changed", chatId(),
                                     QJsonObject{{"paths", QJsonArray::fromStringList(m_workspaceChanged)}});
        m_workspaceChanged.clear();
    });
}

void ChatPage::refreshPlugins() {
    // The panels, kept on the one shown if it is still there.
    const QString shown = m_pluginPanels->currentData().toString();
    {
        const QSignalBlocker block(m_pluginPanels);
        m_pluginPanels->clear();
        for (const auto &[p, c] : contributions("panel"))
            m_pluginPanels->addItem(QStringLiteral("%1 · %2").arg(p.m.name, c.json.value("title").toString().left(60)).replace('&', "&&"),
                                    p.m.id + '\n' + c.id);
        m_pluginPanels->setCurrentIndex(qMax(0, m_pluginPanels->findData(shown)));
    }
    const bool any = m_pluginPanels->count() > 0;
    m_pluginsTab->setVisible(any);
    // Wide enough for its tabs side by side (a seventh, Plugins, when a plugin has a panel).
    int need = 30;
    for (QAbstractButton *b : m_panelTabs->buttons())
        if (!b->isHidden())
            need += b->minimumWidth() + 4;
    m_sidePanel->setMinimumWidth(qMax(400, need));
    if (!any && m_panelPages->currentIndex() == PluginsTab)
        showPanel(ChatTab);
    if (!any)
        closePluginPanel();
    if (any)
        openPluginPanel();
    const bool commands = !contributions("command").isEmpty();
    if (m_commandsButton)
        m_commandsButton->setVisible(commands);
    updateCommandHint();
    watchWorkspace();
    drawRunCode();                                // a plugin's sandbox may have come or gone
}

void ChatPage::openPluginPanel() {
    const QStringList which = m_pluginPanels->currentData().toString().split('\n');
    if (which.size() != 2) {
        m_pluginView->setMessage("No panel.");
        return;
    }
    const QString plugin = which[0], panel = which[1];
    if (m_openPanel != plugin + '\n' + panel + '\n' + chatId())
        closePluginPanel();                        // another panel, or this one in another chat
    if (chatId().isEmpty()) {
        m_pluginView->setMessage("A panel shows once the chat has started.");
        return;
    }
    PluginHost &host = PluginHost::instance();
    if (!host.running(plugin)) {
        m_pluginView->setMessage(QStringLiteral("The plugin's program is %1.").arg(host.status(plugin)));
        return;
    }
    m_pluginView->setMessage("Opening…");
    const QString wanted = plugin + '\n' + panel, chat = chatId();
    host.call(plugin, "panel/open", QJsonObject{{"panel", panel}, {"chat", chat}},
              [this, wanted, chat](const QJsonValue &result, const QJsonObject &error) {
                  if (m_pluginPanels->currentData().toString() != wanted || chatId() != chat)
                      return;                      // you moved on meanwhile
                  if (!error.isEmpty()) {
                      m_pluginView->setMessage(QStringLiteral("The panel couldn't open: %1").arg(error["message"].toString()));
                  } else {
                      m_pluginView->setContent(result.toObject().value("content").toObject());
                      m_openPanel = wanted + '\n' + chat;
                  }
              });
}

void ChatPage::closePluginPanel() {
    const QStringList was = m_openPanel.split('\n');
    m_openPanel.clear();
    if (was.size() == 3)
        PluginHost::instance().notify(was[0], "panel/close", QJsonObject{{"panel", was[1]}, {"chat", was[2]}});
}

void ChatPage::pluginPanelAction(const QString &action, const QJsonValue &value, const QJsonObject &form) {
    const QStringList which = m_pluginPanels->currentData().toString().split('\n');
    if (which.size() != 2)
        return;
    const QString wanted = which.join('\n'), chat = chatId();
    QJsonObject params{{"panel", which[1]}, {"chat", chat}, {"action", action}, {"value", value}};
    if (!form.isEmpty())
        params["form"] = form;
    PluginHost::instance().call(which[0], "panel/action", params,
                                [this, wanted, chat, plugin = which[0]](const QJsonValue &result, const QJsonObject &error) {
                                    plugins::Plugin p;
                                    const QString name = plugins::find(plugin, &p) ? p.m.name : plugin;
                                    if (!error.isEmpty()) {
                                        pluginShow(name, QStringLiteral("that didn't work: ") + error["message"].toString());
                                        return;
                                    }
                                    const QJsonObject content = result.toObject().value("content").toObject();
                                    if (!content.isEmpty() && m_pluginPanels->currentData().toString() == wanted &&
                                        chatId() == chat)
                                        m_pluginView->setContent(content);
                                });
}

// ---- commands ----------------------------------------------------------------------------------------

bool ChatPage::runSlashCommand(QString *text) {
    static const QRegularExpression re(QStringLiteral("^/([a-z0-9][a-z0-9-]*)(?:\\s+(.*))?$"),
                                       QRegularExpression::DotMatchesEverythingOption);
    const QRegularExpressionMatch m = re.match(*text);
    if (!m.hasMatch())
        return false;
    const QString slash = m.captured(1), args = m.captured(2).trimmed();
    for (const auto &[p, c] : contributions("command")) {
        if (slashOf(c) != slash)
            continue;
        if (c.json.value("run").toBool()) {
            m_input->clear();
            addNote(QStringLiteral("◆ /%1 (the %2 plugin)…").arg(slash, p.m.name));
            const QString plugin = p.m.id;
            PluginHost::instance().call(plugin, "command/run",
                                        QJsonObject{{"command", c.id}, {"chat", chatId()}, {"args", args}},
                                        [this, plugin, chat = chatId()](const QJsonValue &result, const QJsonObject &error) {
                                            if (chatId() == chat)   // a reply for a chat that is no longer open is dropped
                                                applyOutcome(plugin, result.toObject(), error);
                                        });
            return true;
        }
        QString prompt = c.json.value("prompt").toString();
        prompt.replace(QLatin1String("{args}"), args).replace(QLatin1String("{chat}"), chatId());
        *text = prompt.trimmed();
        return false;                             // sent as your message, in place of "/…"
    }
    return false;                                 // not one of the plugins': sent as it is
}

void ChatPage::updateCommandHint() {
    if (!m_commandHint)
        return;
    const QString text = m_input->toPlainText();
    QStringList lines;
    if (text.startsWith('/') && !text.contains('\n')) {
        const QString typed = text.mid(1).section(' ', 0, 0);
        for (const auto &[p, c] : contributions("command"))
            if (slashOf(c).startsWith(typed) && lines.size() < 6)
                lines << QStringLiteral("/%1 — %2 (%3)").arg(slashOf(c), c.json.value("title").toString().left(60), p.m.name);
    }
    m_commandHint->setText(lines.join('\n'));
    m_commandHint->setVisible(!lines.isEmpty());
}

void ChatPage::showCommandsMenu() {
    QMenu menu(this);
    for (const auto &[p, c] : contributions("command")) {
        const QString slash = slashOf(c);
        QAction *a = menu.addAction(plainMenuText(QStringLiteral("/%1 — %2").arg(slash, c.json.value("title").toString().left(60))));
        a->setToolTip(plainTip(QStringLiteral("%1 (the %2 plugin)").arg(c.json.value("description").toString(), p.m.name)));
        connect(a, &QAction::triggered, this, [this, slash] { pluginDraft(QStringLiteral("/%1 ").arg(slash)); });
    }
    if (menu.isEmpty())
        menu.addAction("No commands: plugins add them")->setEnabled(false);
    menu.exec(m_commandsButton->mapToGlobal(QPoint(0, m_commandsButton->height())));
}

// What a run command or file action came back with (docs/plugin-protocol.md section 4).
void ChatPage::applyOutcome(const QString &plugin, const QJsonObject &outcome, const QJsonObject &error) {
    plugins::Plugin p;
    if (!plugins::find(plugin, &p))
        return;
    if (!error.isEmpty()) {
        pluginShow(p.m.name, QStringLiteral("that didn't work: ") + error["message"].toString());
        return;
    }
    const auto may = [&](const char *permission, const char *what) {
        if (plugins::allowed(p, QLatin1String(permission)))
            return true;
        pluginShow(p.m.name, QStringLiteral("it wanted to %1, which needs the %2 permission: you didn't allow it that")
                                 .arg(QLatin1String(what), QLatin1String(permission)));
        return false;
    };
    if (outcome.contains("send")) {
        if (may("chat.send", "send a message"))
            pluginSend(p.m.name, outcome["send"].toString().left(20000));
    } else if (outcome.contains("draft")) {
        if (may("chat.write", "write in the input box"))
            pluginDraft(outcome["draft"].toString().left(20000));
    } else if (outcome.contains("note")) {
        if (may("chat.write", "leave a note for the model"))
            pluginNote(p.m.name, outcome["note"].toString().left(20000));
    } else if (outcome.contains("show")) {
        pluginShow(p.m.name, outcome["show"].toString().left(4000));
    }
}

// ---- file actions, cards, the workspace --------------------------------------------------------------

void ChatPage::addFileActions(QHBoxLayout *chip, const QString &path) {
    QList<std::pair<plugins::Plugin, plugins::Contribution>> matching;
    for (const auto &pc : contributions("file-action"))
        if (fileMatches(pc.second.json.value("match").toObject(), path))
            matching.append(pc);
    if (matching.isEmpty())
        return;
    auto *button = new QToolButton;
    button->setObjectName("fileActions");
    button->setText("◆");
    button->setAutoRaise(true);
    button->setToolTip("What your plugins can do with this file");
    button->setPopupMode(QToolButton::InstantPopup);
    auto *menu = new QMenu(button);
    const QString name = QFileInfo(path).fileName();
    for (const auto &[p, c] : matching) {
        QAction *a = menu->addAction(plainMenuText(QStringLiteral("%1 (%2)").arg(c.json.value("title").toString().left(60), p.m.name)));
        const QJsonObject json = c.json;
        const QString plugin = p.m.id, id = c.id;
        connect(a, &QAction::triggered, this, [this, json, plugin, id, name, path] {
            if (json.value("run").toBool()) {
                PluginHost::instance().call(plugin, "file-action/run",
                                            QJsonObject{{"action", id}, {"chat", chatId()},
                                                        {"file", QJsonObject{{"name", name}, {"path", path}}}},
                                            [this, plugin, chat = chatId()](const QJsonValue &result, const QJsonObject &error) {
                                                if (chatId() == chat)   // a reply for a chat that is no longer open is dropped
                                                    applyOutcome(plugin, result.toObject(), error);
                                            });
                return;
            }
            QString prompt = json.value("prompt").toString();
            // {path}: an attachment's name (it goes with the message); its place on this Mac stays out of the prompt.
            prompt.replace(QLatin1String("{file}"), name).replace(QLatin1String("{path}"), name);
            m_input->setPlainText(prompt.trimmed());
            submit();                                 // with the file attached
        });
    }
    button->setMenu(menu);
    chip->addWidget(button);
}

bool ChatPage::showToolCard(const QString &tool, const QString &text) {
    if (tool.isEmpty() || text.isEmpty())
        return false;
    for (const auto &[p, c] : contributions("card")) {
        if (!toolMatches(c.json.value("tool").toString(), tool))
            continue;
        const QString show = c.json.value("show").toString();
        auto *view = new ChatMessageView;
        view->setObjectName("pluginCard");
        if (show == QLatin1String("markdown")) {
            view->showMarkdown(text);
        } else {
            // A fence longer than any run of backticks in the text, so the text can't end it.
            int longest = 0, run = 0;
            for (const QChar ch : text) {
                run = ch == QLatin1Char('`') ? run + 1 : 0;
                longest = qMax(longest, run);
            }
            const QString fence(qMax(3, longest + 1), QLatin1Char('`'));
            static const QRegularExpression langRe(QStringLiteral("^[A-Za-z0-9+#_-]{0,20}$"));
            QString lang = show == QLatin1String("code") ? c.json.value("language").toString() : QString();
            if (!langRe.match(lang).hasMatch())
                lang.clear();
            view->showMarkdown(fence + lang + '\n' + text + '\n' + fence);
        }
        view->setToolTip(plainTip(QStringLiteral("Shown by the %1 plugin's card for %2").arg(p.m.name, tool)));
        addWork(view);
        return true;
    }
    return false;
}

void ChatPage::watchWorkspace() {
    if (!m_workspaceWatch) {
        m_workspaceWatch = new QFileSystemWatcher(this);
        connect(m_workspaceWatch, &QFileSystemWatcher::directoryChanged, this, [this](const QString &path) {
            if (!m_workspaceChanged.contains(path))
                m_workspaceChanged << path;
            if (!m_workspaceTimer.isActive())
                m_workspaceTimer.start();
        });
    }
    if (!m_workspaceWatch->directories().isEmpty())
        m_workspaceWatch->removePaths(m_workspaceWatch->directories());
    if (m_messagesPath.isEmpty() || !PluginHost::instance().wants("workspace.changed"))
        return;
    const QString ws = commands::codeRunnerPaths(m_messagesPath).workspace;
    if (QFileInfo(ws).isDir())
        m_workspaceWatch->addPath(ws);
}

void ChatPage::applyPreset(const QJsonObject &preset) {
    const QString plugin = preset.value("plugin").toString(), title = preset.value("title").toString();
    if (const QString system = preset.value("system").toString(); !system.isEmpty()) {
        for (const QJsonValue &s : contrib::systems())
            if (s["id"].toString() == system && contrib::switchesOff(contrib::systemSwitches(s.toObject())).isEmpty())
                setChatSystem(system);
    }
    if (const QString instructions = preset.value("instructions").toString().left(4000); !instructions.isEmpty())
        m_pendingNotes << QStringLiteral("This chat started from the %1 plugin's \"%2\" preset: %3")
                              .arg(plugin, title, instructions);
    if (const QString message = preset.value("message").toString(); !message.isEmpty())
        pluginDraft(message);
    addNote(QStringLiteral("◆ Started from the %1 plugin's \"%2\" preset.").arg(plugin, title));
}
