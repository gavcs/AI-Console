#include "ChatPage.h"
#include "DisplayView.h"

#include <QFontDatabase>

#include <QAbstractTextDocumentLayout>
#include <QBuffer>
#include <QComboBox>
#include <QFile>
#include <QApplication>
#include <QDesktopServices>
#include <QDir>
#include <QFileDialog>
#include <QFileSystemWatcher>
#include <QSaveFile>
#include <QGridLayout>
#include <QMessageBox>
#include <QUrl>
#include <csignal>
#include <cerrno>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QKeyEvent>
#include <QLabel>
#include <QMimeDatabase>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QActionGroup>
#include <QButtonGroup>
#include <QCheckBox>
#include <QDateTime>
#include <QLocale>
#include <QProgressBar>
#include <QSettings>
#include <QMenu>
#include <QShortcut>
#include <QStackedWidget>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStandardItemModel>
#include <QStringConverter>
#include <QTextBrowser>
#include <QTextDocument>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <cmath>
#include <functional>

#include "EffortScale.h"
#include "ChatInput.h"
#include "MarkdownInput.h"
#include "History.h"
#include "Contributions.h"
#include "McpServers.h"
#include "PluginHost.h"
#include "MessageView.h"
#include "Style.h"
#include "ProcessUtil.h"

#include <sys/stat.h>

namespace {
QString compactJson(const QJsonValue &v, int maxChars) {
    QString s = v.isString() ? v.toString()
                             : QString::fromUtf8(QJsonDocument(v.toObject()).toJson(QJsonDocument::Compact));
    if (s.size() > maxChars)
        s = s.left(maxChars) + "…";
    return s;
}

// Is this file's content UTF-8 text (so it can be inlined for the model)?
bool looksTextual(const QByteArray &bytes, const QString &mime) {
    if (mime.startsWith(QLatin1String("text/")))
        return true;
    if (bytes.left(8192).contains('\0'))            // a NUL byte means binary
        return false;
    QStringDecoder dec(QStringConverter::Utf8);
    const QString s = dec.decode(bytes);
    (void)s;
    return !dec.hasError();
}

// Describe a file for the model (see the attachment shapes in agent.py):
// an image becomes a data: URL, a textual file is inlined (capped), and
// anything else is referenced by its path. Returns {} and sets *err on failure.
QJsonObject fileAttachment(const QString &path, QString *err) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        *err = f.errorString();
        return {};
    }
    const QByteArray bytes = f.readAll();
    const QFileInfo fi(path);
    const QString mime = QMimeDatabase().mimeTypeForFileNameAndData(path, bytes).name();
    QJsonObject o{{"name", fi.fileName()}, {"mime", mime}, {"path", fi.absoluteFilePath()}};
    if (mime.startsWith(QLatin1String("image/"))) {
        o["kind"] = "image";
        // Vision models bill by pixels, so shrink anything bigger than the long
        // edge most models downsample to anyway. Re-encode only when we scale;
        // an image already within the cap is sent byte-for-byte.
        constexpr int kMaxImageEdge = 1568;
        QByteArray outBytes = bytes;
        QString    outMime  = mime;
        QImage img;
        if (img.loadFromData(bytes) && qMax(img.width(), img.height()) > kMaxImageEdge) {
            const QImage small = (img.width() >= img.height())
                                     ? img.scaledToWidth(kMaxImageEdge, Qt::SmoothTransformation)
                                     : img.scaledToHeight(kMaxImageEdge, Qt::SmoothTransformation);
            const bool alpha = small.hasAlphaChannel();
            QByteArray enc;
            QBuffer buf(&enc);
            buf.open(QIODevice::WriteOnly);
            if (small.save(&buf, alpha ? "PNG" : "JPEG", alpha ? -1 : 85)) {
                outBytes = enc;
                outMime  = alpha ? QStringLiteral("image/png") : QStringLiteral("image/jpeg");
                o["mime"] = outMime;
                o["downscaled"] = QStringLiteral("%1x%2 → %3x%4")
                                      .arg(img.width()).arg(img.height())
                                      .arg(small.width()).arg(small.height());
            }
        }
        o["data_url"] = QStringLiteral("data:%1;base64,%2").arg(outMime, QString::fromLatin1(outBytes.toBase64()));
    } else if (looksTextual(bytes, mime)) {
        constexpr int kMaxChars = 100000;           // keep a big file from swamping the context
        QString text = QString::fromUtf8(bytes);
        o["kind"] = "text";
        if (text.size() > kMaxChars) {
            text.truncate(kMaxChars);
            o["truncated"] = true;
        }
        o["text"] = text;
    } else {
        o["kind"] = "binary";
        o["size"] = bytes.size();
    }
    return o;
}
} // namespace

// The model's reasoning: one line ("Thinking." -> ".." -> "..." while it is
// still coming in, then "Thought for N s") that opens to show the text.
class ChatThinkingBlock : public QWidget {
public:
    ChatThinkingBlock() {
        m_toggle = new QToolButton;
        m_toggle->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        m_toggle->setArrowType(Qt::RightArrow);
        m_toggle->setCheckable(true);
        m_toggle->setAutoRaise(true);
        m_body = new ChatMessageView;
        m_body->dim();
        m_body->hide();

        auto *bodyRow = new QHBoxLayout;
        bodyRow->setContentsMargins(18, 0, 0, 0);
        bodyRow->addWidget(m_body);
        auto *layout = new QVBoxLayout(this);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(0);
        layout->addWidget(m_toggle, 0, Qt::AlignLeft);
        layout->addLayout(bodyRow);

        connect(m_toggle, &QToolButton::toggled, this, [this](bool open) {
            m_toggle->setArrowType(open ? Qt::DownArrow : Qt::RightArrow);
            m_body->setVisible(open);
            if (open)
                m_body->showPlain(m_text.trimmed());
        });
        m_dots.setInterval(450);
        connect(&m_dots, &QTimer::timeout, this, [this] { tick(); });
        m_clock.start();
        m_dots.start();
        tick();
    }

    void append(const QString &text) {
        m_text += text;
        m_dirty = true;
    }

    void render() {
        if (m_dirty && m_toggle->isChecked())
            m_body->showPlain(m_text.trimmed());
        m_dirty = false;
    }

    // Reasoning is over. `elapsedMs` overrides the block's own clock (used when
    // the text was first shown as answer and reclassified).
    void finish(qint64 elapsedMs = -1) {
        if (!m_dots.isActive())
            return;
        m_dots.stop();
        const qint64 ms = elapsedMs >= 0 ? elapsedMs : m_clock.elapsed();
        setFinished(QStringLiteral("Thought for %1 s").arg(qMax<qint64>(1, (ms + 500) / 1000)));
    }

    // Reasoning from a saved conversation: how long it took is not known.
    void finishSaved() {
        m_dots.stop();
        setFinished(QStringLiteral("Thought"));
    }

    QString text() const { return m_text; }

private:
    // Some models only say that they reasoned, not what (Claude Code can do
    // this): then there is nothing to open.
    void setFinished(const QString &label) {
        if (m_text.trimmed().isEmpty()) {
            m_toggle->setChecked(false);
            m_toggle->setCheckable(false);
            m_toggle->setArrowType(Qt::NoArrow);
            m_toggle->setText(label + QStringLiteral(" · reasoning not shown"));
            m_toggle->setToolTip(QStringLiteral("The model reasoned before answering, but the text of its reasoning was not provided."));
        } else {
            m_toggle->setText(label);
        }
        render();
    }

    void tick() {
        m_step = m_step % 3 + 1;                                  // 1, 2, 3, 1, ...
        m_toggle->setText(QStringLiteral("Thinking") + QString(m_step, QLatin1Char('.')));
    }

    QToolButton     *m_toggle;
    ChatMessageView *m_body;
    QString          m_text;
    bool             m_dirty = false;
    int              m_step  = 0;
    QTimer           m_dots;
    QElapsedTimer    m_clock;
};


ChatPage::ChatPage(QWidget *parent) : QWidget(parent) {
    auto *back = new QPushButton("← Back");
    back->setFlat(true);
    back->setToolTip("Back to the start page. The conversation stays open: change the model or the MCP servers "
                     "there and continue it, or just come back to it.");
    connect(back, &QPushButton::clicked, this, &ChatPage::backRequested);

    m_header = new QLabel;
    m_header->setObjectName("pageHeader");
    m_status = new QLabel;
    m_status->setObjectName("subtle");
    // Both may be cut short (their whole text in a tooltip): a long model name must not stop the chat
    // narrowing, beside a program's screen or in a small window.
    m_header->setMinimumWidth(60);
    m_status->setMinimumWidth(24);

    // Where the model's work goes, for this conversation.
    m_viewButton = new QToolButton;
    m_viewButton->setObjectName("chatView");
    m_viewButton->setText("View");
    m_viewButton->setPopupMode(QToolButton::InstantPopup);
    m_viewButton->setToolTip("How this conversation is shown");
    auto *viewMenu = new QMenu(m_viewButton);
    auto *viewGroup = new QActionGroup(viewMenu);
    QAction *beside = viewMenu->addAction("Work beside the answers");
    beside->setToolTip("Answers in the transcript; the model's reasoning and tool calls in the Work panel");
    QAction *inlined = viewMenu->addAction("Work in the transcript");
    inlined->setToolTip("Everything in the transcript, in the order it happened");
    for (QAction *a : {beside, inlined}) {
        a->setCheckable(true);
        viewGroup->addAction(a);
    }
    beside->setChecked(true);
    beside->setObjectName("viewWorkBeside");
    inlined->setObjectName("viewWorkInline");
    connect(beside, &QAction::triggered, this, [this] { setWorkInline(false); emit workViewChanged(false); });
    connect(inlined, &QAction::triggered, this, [this] { setWorkInline(true); emit workViewChanged(true); });
    m_viewButton->setMenu(viewMenu);
    m_workToggle = new QToolButton;
    m_workToggle->setObjectName("workToggle");
    m_workToggle->setText("Panel");
    m_workToggle->setCheckable(true);
    m_workToggle->setToolTip("Show or hide the chat's panel: its model, servers and workers, what is running, "
                             "and the model's work for each prompt");
    connect(m_workToggle, &QToolButton::toggled, this, [this](bool on) {
        m_sidePanel->setVisible(on);
        m_workWanted = on;
        QSettings().setValue("chat/panelHidden", !on);
        if (on)
            refreshJobs();
        emit panelVisibilityChanged(on);
    });

    m_dangerBadge = new QPushButton("⚠ danger mode :P");
    m_dangerBadge->setObjectName("dangerBadge");
    m_dangerBadge->setCursor(Qt::PointingHandCursor);
    m_dangerBadge->setToolTip("Every run of this chat goes ahead without asking, even one that wants one of your "
                              "folders or root in Docker. Click to turn it off: runs ask you again.");
    m_dangerBadge->hide();
    connect(m_dangerBadge, &QPushButton::clicked, this, [this] {
        if (!m_messagesPath.isEmpty())
            QFile::remove(commands::codeRunnerPaths(m_messagesPath).allowFile);
        drawRunCode();
    });
    auto *headerRow = new QHBoxLayout;
    headerRow->addWidget(back);
    headerRow->addWidget(m_header, 1);
    headerRow->addWidget(m_dangerBadge);
    headerRow->addWidget(m_status);
    headerRow->addWidget(m_workToggle);
    headerRow->addWidget(m_viewButton);

    // Transcript: a scrolling column of blocks, with a stretch at the bottom.
    auto *column = new QWidget;
    column->setObjectName("transcriptColumn");
    m_blocks = new QVBoxLayout(column);
    m_blocks->setContentsMargins(16, 10, 16, 14);
    m_blocks->setSpacing(4);
    m_blocks->addStretch(1);
    m_scroll = new QScrollArea;
    m_scroll->setObjectName("transcript");
    m_scroll->setWidgetResizable(true);
    m_scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_scroll->setWidget(column);
    QScrollBar *bar = m_scroll->verticalScrollBar();
    connect(bar, &QScrollBar::valueChanged, this, [this, bar](int v) { m_stickToBottom = v >= bar->maximum() - 4; });
    connect(bar, &QScrollBar::rangeChanged, this, [this, bar](int, int max) {
        if (m_stickToBottom)
            bar->setValue(max);
    });

    m_log = new QPlainTextEdit;
    m_log->setReadOnly(true);
    m_log->setMaximumBlockCount(2000);
    m_log->setPlaceholderText("agent log (stderr)");
    m_log->setObjectName("log");

    // History tab: the model's work, one page per prompt, picked at its top.
    m_workPanel = new QWidget;
    m_workPanel->setObjectName("workPanel");
    auto *panelLayout = new QVBoxLayout(m_workPanel);
    panelLayout->setContentsMargins(0, 0, 0, 0);
    panelLayout->setSpacing(6);
    m_workPicker = new QComboBox;
    m_workPicker->setObjectName("workPicker");
    m_workPicker->setToolTip("Which prompt's work to show");
    m_workPicker->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    m_workPicker->setMinimumContentsLength(12);
    auto *panelTop = new QHBoxLayout;
    panelTop->addWidget(m_workPicker, 1);
    m_workPages = new QStackedWidget;
    auto *nothing = new QLabel("The model's reasoning, tool calls and their results show here, one page per "
                               "prompt.");
    nothing->setObjectName("subtle");
    nothing->setWordWrap(true);
    nothing->setAlignment(Qt::AlignTop | Qt::AlignLeft);
    m_workPages->addWidget(nothing);                 // page 0: before any prompt
    connect(m_workPicker, &QComboBox::currentIndexChanged, this, [this](int i) {
        m_workPages->setCurrentIndex(i < 0 ? 0 : i + 1);
    });
    panelLayout->addLayout(panelTop);
    panelLayout->addWidget(m_workPages, 1);


    // Files queued for the next message show as a row of chips above the input;
    // the row is hidden while empty.
    m_attachStrip = new QWidget;
    m_attachLayout = new QHBoxLayout(m_attachStrip);
    m_attachLayout->setContentsMargins(0, 0, 0, 0);
    m_attachLayout->setSpacing(4);
    m_attachLayout->addStretch(1);
    m_attachStrip->hide();

    m_attach = new QPushButton("Attach…");
    m_attach->setToolTip("Attach file(s) to send with your next message "
                         "(images go to a vision model; text files are inlined; other files are referenced by path)");
    connect(m_attach, &QPushButton::clicked, this, &ChatPage::attachFiles);

    m_input = new ChatInput;
    m_input->setPlaceholderText("Message  ·  ⏎ to send, ⇧⏎ for a new line");
    m_input->onSubmit = [this] { submit(); };

    // One button: Send while idle, Stop while a reply is being written.
    m_send = new QPushButton("Send");
    m_send->setObjectName("primary");
    connect(m_send, &QPushButton::clicked, this, [this] {
        if (m_turnActive)
            stopTurn();
        else
            submit();
    });
    // Esc stops a reply too (the input is disabled meanwhile, so it cannot take the key itself).
    auto *esc = new QShortcut(QKeySequence(Qt::Key_Escape), this);
    esc->setContext(Qt::WidgetWithChildrenShortcut);
    connect(esc, &QShortcut::activated, this, &ChatPage::stopTurn);

    auto *inputRow = new QHBoxLayout;
    inputRow->setAlignment(Qt::AlignBottom);
    inputRow->addWidget(m_attach, 0, Qt::AlignBottom);
    m_commandsButton = new QPushButton("Commands…");
    m_commandsButton->setObjectName("pluginCommands");
    m_commandsButton->setToolTip("Your plugins' commands (or type / in the message box)");
    connect(m_commandsButton, &QPushButton::clicked, this, [this] { showCommandsMenu(); });
    m_commandsButton->hide();
    inputRow->addWidget(m_commandsButton, 0, Qt::AlignBottom);
    inputRow->addWidget(m_input, 1);
    inputRow->addWidget(m_send, 0, Qt::AlignBottom);

    // Who answers and how hard it thinks, for the messages that follow.
    m_modelBox = new QComboBox;
    m_modelBox->setObjectName("chatModel");
    m_modelBox->setToolTip("Who answers from the next message on. The conversation stays as it is: "
                           "the model you switch to gets all of it.");
    // activated, not currentIndexChanged: only a choice made by hand asks for a change.
    connect(m_modelBox, &QComboBox::activated, this, [this](int index) {
        const QStringList choice = m_modelBox->itemData(index).toStringList();
        if (choice.size() != 2)
            return;
        LaunchConfig c = m_config;
        c.provider = choice[0];
        c = commands::resolved(c);
        if (c.backend == LaunchConfig::Backend::ClaudeCode)
            c.claudeModel = choice[1];
        else
            c.model = choice[1];
        requestSettings(c);
    });
    m_effort = new EffortScale;
    m_effort->setObjectName("chatEffort");
    connect(m_effort, &EffortScale::levelChanged, this, [this](const QString &level) {
        LaunchConfig c = m_config;
        c.effort = level;
        requestSettings(c);
    });

    // ---- the panel on the right: tabs at its top ----------------------------------
    m_sidePanel = new QFrame;
    m_sidePanel->setObjectName("sidePanel");
    auto *side = new QVBoxLayout(m_sidePanel);
    side->setContentsMargins(10, 8, 8, 8);
    side->setSpacing(8);
    auto *tabRow = new QHBoxLayout;
    tabRow->setSpacing(2);
    m_panelTabs = new QButtonGroup(this);
    m_panelPages = new QStackedWidget;
    const char *tabNames[] = {"Chat", "Active", "History", "Workers", "Runs", "Log"};
    const char *tabTips[] = {"What this chat runs with: model, effort, MCP servers and workers",
                             "The reply being written, and the worker jobs running or waiting",
                             "The model's reasoning, tool calls and results, for each prompt",
                             "Each worker and its jobs",
                             "The code this chat ran in the sandbox: what it was, your answer, and its output",
                             "What the agent and its MCP servers print: start-up, connections, errors"};
    for (int i = 0; i < 6; ++i) {
        auto *tab = new QToolButton;
        tab->setObjectName("panelTab");
        tab->setText(QString::fromLatin1(tabNames[i]));
        tab->setToolTip(QString::fromLatin1(tabTips[i]));
        tab->setCheckable(true);
        // Wide enough for the name in bold (the chosen tab), so it is never cut short.
        QFont bold = tab->font();
        bold.setWeight(QFont::DemiBold);
        tab->setMinimumWidth(QFontMetrics(bold).horizontalAdvance(tab->text()) + 20);
        m_panelTabs->addButton(tab, i);
        tabRow->addWidget(tab);
    }
    tabRow->addStretch(1);
    auto *closePanel = new QToolButton;
    closePanel->setText("✕");
    closePanel->setAutoRaise(true);
    closePanel->setToolTip("Hide the panel (Panel, at the top, shows it again)");
    connect(closePanel, &QToolButton::clicked, this, [this] { m_workToggle->setChecked(false); });
    tabRow->addWidget(closePanel);
    connect(m_panelTabs, &QButtonGroup::idClicked, this, [this](int id) { showPanel(PanelTab(id)); });

    // A tab's page: a scrolling column (the History tab scrolls each prompt's page itself).
    auto scrolling = [](QWidget *content) {
        auto *area = new QScrollArea;
        area->setObjectName("panelPage");
        area->setWidgetResizable(true);
        area->setFrameShape(QFrame::NoFrame);
        area->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        area->setWidget(content);
        return area;
    };
    auto section = [](QVBoxLayout *to, const QString &title) {
        auto *label = new QLabel(title.toUpper());
        label->setObjectName("workTitle");
        label->setContentsMargins(0, 8, 0, 0);
        to->addWidget(label);
    };

    // Chat tab: the model, the effort, the MCP servers and the workers.
    auto *chatTab = new QWidget;
    chatTab->setObjectName("panelColumn");
    auto *chatCol = new QVBoxLayout(chatTab);
    chatCol->setContentsMargins(0, 0, 6, 0);
    chatCol->setSpacing(6);
    section(chatCol, "Model");
    m_modelBox->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);   // fits the panel
    m_modelBox->setMinimumContentsLength(14);
    m_modelBox->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    chatCol->addWidget(m_modelBox);
    chatCol->addWidget(m_effort);
    // Persistent mode (Codex, on a model that has it): a box of its own, never the end of the effort scale.
    m_persistent = new QCheckBox("Persistent (runs for hours)");
    m_persistent->setObjectName("chatPersistent");
    m_persistent->setToolTip("Persistent mode: Codex works on this one task for hours (up to a day or two), iterating and testing without waiting for you, and it keeps using your ChatGPT plan meanwhile. Stop ends it. Only GPT-6.3-Astra has it; it is never turned on by itself.");
    m_persistent->hide();
    connect(m_persistent, &QCheckBox::clicked, this, [this](bool on) {
        LaunchConfig c = m_config;
        c.persistent = on;
        requestSettings(c);
    });
    chatCol->addWidget(m_persistent);
    section(chatCol, "Usage");
    m_usageRows = new QVBoxLayout;
    m_usageRows->setSpacing(3);
    chatCol->addLayout(m_usageRows);
    section(chatCol, "MCP servers");
    m_toolRows = new QVBoxLayout;
    m_toolRows->setSpacing(4);
    chatCol->addLayout(m_toolRows);
    section(chatCol, "Workers");
    m_workerRows = new QVBoxLayout;
    m_workerRows->setSpacing(4);
    chatCol->addLayout(m_workerRows);
    m_addWorker = new QToolButton;
    m_addWorker->setObjectName("addWorker");
    m_addWorker->setText("＋  Add worker");
    m_addWorker->setPopupMode(QToolButton::InstantPopup);
    m_addWorker->setMenu(new QMenu(m_addWorker));
    connect(m_addWorker->menu(), &QMenu::aboutToShow, this, [this] {
        // The models that are not workers yet: Claude Code's, and every API provider's.
        QMenu *menu = m_addWorker->menu();
        menu->clear();
        for (const ProviderConfig &p : settings::current().providers) {
            QList<QPair<QString, QString>> models;
            if (p.isClaudeCode()) {
                for (const ClaudeModel &m : claude::models())
                    models.append({QStringLiteral("Claude %1").arg(QLatin1String(m.name)), QString::fromLatin1(m.id)});
            } else if (p.isCodex()) {
                for (const codex::Model &m : codex::models())
                    models.append({QStringLiteral("Codex %1%2").arg(m.name, m.older ? QStringLiteral(" (older)") : QString()), m.id});
            } else if (p.isApi()) {
                QStringList ids = m_providerModels.contains(p.id) ? m_providerModels.value(p.id) : p.models;
                ids.removeAll(QString());
                for (const QString &id : ids)
                    models.append({id.section('/', -1), id});
            }
            bool any = false;
            for (const auto &[name, id] : models) {
                if (m_chosenWorkers.contains(WorkerChoice{p.id, id}))
                    continue;
                if (!any)
                    menu->addSection(p.name);
                any = true;
                menu->addAction(name, this, [this, provider = p.id, id = id] {
                    m_chosenWorkers.append({provider, id});
                    buildResources();
                    resourcesChanged();
                });
            }
        }
        if (menu->isEmpty())
            menu->addAction("Every model is a worker already")->setEnabled(false);
    });
    chatCol->addWidget(m_addWorker, 0, Qt::AlignLeft);
    section(chatCol, "Run code");
    m_runCode = new QCheckBox("Run code in a sandbox");
    m_runCode->setObjectName("chatRunCode");
    m_runCode->setToolTip("Lets the model (and its workers) run Python, shell, JavaScript, Ruby or Perl in a sandbox "
                          "on this Mac (macOS Seatbelt): no network, none of your files, writes only to this chat's "
                          "own workspace. Each run is shown to you first.");
    connect(m_runCode, &QCheckBox::toggled, this, &ChatPage::resourcesChanged);
    chatCol->addWidget(m_runCode);
    m_runCodeNote = new QLabel;
    m_runCodeNote->setObjectName("subtle");
    m_runCodeNote->setWordWrap(true);
    chatCol->addWidget(m_runCodeNote);
    m_askAgain = new QPushButton("Ask again");
    m_askAgain->setObjectName("askAgain");
    m_askAgain->setFlat(true);
    m_askAgain->setToolTip("Forget \"Always for this chat\" and \"Allow all\": the next run asks you again");
    connect(m_askAgain, &QPushButton::clicked, this, [this] {
        if (!m_messagesPath.isEmpty())
            QFile::remove(commands::codeRunnerPaths(m_messagesPath).allowFile);
        drawRunCode();
    });
    m_allowAll = new QPushButton("Allow all");
    m_allowAll->setObjectName("allowAll");
    m_allowAll->setFlat(true);
    m_allowAll->setToolTip("Let every run of this chat go ahead without asking, whatever it asks for: network, "
                           "root, powers. Runs that want one of your folders, or root in Docker, still ask. "
                           "Each run still shows on the Runs tab with what it ran with.");
    connect(m_allowAll, &QPushButton::clicked, this, [this] {
        if (QMessageBox::question(this, "Allow all runs?",
                                  "Every run of this chat will go ahead without asking, including runs that want "
                                  "the network (the internet and your local network), root or special powers.\n\n"
                                  "Runs that want one of your folders, or root in Docker, will still ask. "
                                  "Ask again undoes this.") == QMessageBox::Yes)
            setAllowMode(QJsonObject{{"mode", "all"}});
    });
    m_danger = new QPushButton("danger mode :P");
    m_danger->setObjectName("dangerMode");
    m_danger->setFlat(true);
    m_danger->setToolTip("No run of this chat asks you at all, not even one that wants one of your folders or "
                         "root in Docker. Runs still happen in the sandbox, with what they ask for, and show on "
                         "the Runs tab. The header says it's on; click it there, or Ask again, to turn it off.");
    connect(m_danger, &QPushButton::clicked, this, [this] { turnOnDanger(); });
    m_openWorkspace = new QPushButton("Show workspace");
    m_openWorkspace->setObjectName("openWorkspace");
    m_openWorkspace->setFlat(true);
    m_openWorkspace->setToolTip("Open this chat's workspace folder in Finder: what its runs wrote");
    connect(m_openWorkspace, &QPushButton::clicked, this, [this] {
        if (!m_messagesPath.isEmpty())
            QDesktopServices::openUrl(QUrl::fromLocalFile(commands::codeRunnerPaths(m_messagesPath).workspace));
    });
    m_boxLine = new QLabel;
    m_boxLine->setObjectName("boxLine");
    m_boxLine->setWordWrap(true);
    m_resetBox = new QPushButton("Reset box");
    m_resetBox->setObjectName("resetBox");
    m_resetBox->setFlat(true);
    m_resetBox->setToolTip("Delete what was installed in this chat's box: later runs start from the plain image "
                           "again. The workspace's files stay.");
    connect(m_resetBox, &QPushButton::clicked, this, &ChatPage::resetBox);
    m_systemLabel = new QLabel("System:");
    m_systemLabel->setObjectName("subtle");
    m_system = new QComboBox;
    m_system->setObjectName("chatSystem");
    m_system->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    m_system->setToolTip("The Linux system this chat's runs use. \"The model chooses\": the standard image unless "
                         "the model names a system for a run (shown on its card). Any other: every run uses that "
                         "one. Each system has its own box. Add your own in sandbox_systems.json in the app's data "
                         "folder.");
    connect(m_system, &QComboBox::activated, this, [this](int i) {
        setChatSystem(m_system->itemData(i).toString());
    });
    m_sandboxLine = new QLabel;
    m_sandboxLine->setObjectName("sandboxLine");
    m_sandboxLine->setWordWrap(true);
    m_sandboxLine->setTextFormat(Qt::RichText);
    chatCol->addWidget(m_sandboxLine);
    m_startDocker = new QPushButton("Start Docker");
    m_startDocker->setObjectName("startDocker");
    m_startDocker->setFlat(true);
    m_startDocker->setToolTip("Open Docker Desktop (the app never starts it by itself). Runs use Docker once it "
                              "is running; until then they use macOS Seatbelt.");
    connect(m_startDocker, &QPushButton::clicked, this, [this] {
        QProcess::startDetached(QStringLiteral("/usr/bin/open"), {QStringLiteral("-a"), QStringLiteral("Docker")});
        m_dockerWatch = 30;                   // look every 3 s for a minute and a half
        m_startDocker->setText("Starting Docker…");
        m_startDocker->setEnabled(false);
    });
    m_vmNote = new QLabel;
    m_vmNote->setObjectName("subtle");
    m_vmNote->setWordWrap(true);
    m_vmNote->hide();
    chatCol->addWidget(m_vmNote);
    m_setUpVm = new QPushButton("Set up Apple containers");
    m_setUpVm->setObjectName("setUpVm");
    m_setUpVm->setFlat(true);
    connect(m_setUpVm, &QPushButton::clicked, this, [this] { setUpVm(false); });
    m_vmFromKata = new QPushButton("Get it from Kata Containers instead");
    m_vmFromKata->setObjectName("vmFromKata");
    m_vmFromKata->setFlat(true);
    m_vmFromKata->hide();
    connect(m_vmFromKata, &QPushButton::clicked, this, [this] { setUpVm(true); });
    auto *vmButtons = new QHBoxLayout;
    vmButtons->setContentsMargins(0, 0, 0, 0);
    vmButtons->addWidget(m_setUpVm);
    vmButtons->addWidget(m_vmFromKata);
    vmButtons->addStretch(1);
    chatCol->addLayout(vmButtons);
    auto *runCodeButtons = new QHBoxLayout;
    runCodeButtons->setContentsMargins(0, 0, 0, 0);
    runCodeButtons->addWidget(m_startDocker);
    runCodeButtons->addWidget(m_askAgain);
    runCodeButtons->addWidget(m_allowAll);
    runCodeButtons->addWidget(m_danger);
    runCodeButtons->addWidget(m_openWorkspace);
    runCodeButtons->addStretch(1);
    chatCol->addLayout(runCodeButtons);
    auto *systemRow = new QHBoxLayout;
    systemRow->setContentsMargins(0, 0, 0, 0);
    systemRow->addWidget(m_systemLabel);
    systemRow->addWidget(m_system);
    systemRow->addStretch(1);
    chatCol->addLayout(systemRow);
    auto *boxRow = new QHBoxLayout;
    boxRow->setContentsMargins(0, 0, 0, 0);
    boxRow->addWidget(m_boxLine, 1);
    boxRow->addWidget(m_resetBox, 0, Qt::AlignTop);
    chatCol->addLayout(boxRow);
    m_resourcesNote = new QLabel;
    m_resourcesNote->setObjectName("subtle");
    m_resourcesNote->setWordWrap(true);
    m_applyResources = new QPushButton("Apply");
    m_applyResources->setObjectName("primary");
    m_applyResources->setToolTip("Start the agent again with these MCP servers and workers. The conversation is kept.");
    connect(m_applyResources, &QPushButton::clicked, this, [this] { requestSettings(chosenResources()); });
    auto *undo = new QPushButton("Undo");
    undo->setObjectName("undoResources");
    connect(undo, &QPushButton::clicked, this, [this] {
        m_chosenWorkers = m_config.workers;
        {
            const QSignalBlocker block(m_runCode);
            m_runCode->setChecked(m_config.runCode);
        }
        buildResources();
        resourcesChanged();
    });
    auto *applyRow = new QHBoxLayout;
    applyRow->addStretch(1);
    applyRow->addWidget(undo);
    applyRow->addWidget(m_applyResources);
    chatCol->addWidget(m_resourcesNote);
    chatCol->addLayout(applyRow);
    chatCol->addStretch(1);

    // Active tab: the reply being written, and the worker jobs running or waiting.
    auto *activeTab = new QWidget;
    activeTab->setObjectName("panelColumn");
    m_activeList = new QVBoxLayout(activeTab);
    m_activeList->setContentsMargins(0, 0, 6, 0);
    m_activeList->setSpacing(8);
    drawActive();
    // Workers tab: each worker and its jobs.
    auto *workersTab = new QWidget;
    workersTab->setObjectName("panelColumn");
    m_workersList = new QVBoxLayout(workersTab);
    m_workersList->setContentsMargins(0, 0, 6, 0);
    m_workersList->setSpacing(8);

    m_panelPages->addWidget(scrolling(chatTab));
    m_panelPages->addWidget(scrolling(activeTab));
    m_panelPages->addWidget(m_workPanel);
    m_panelPages->addWidget(scrolling(workersTab));
    // Runs tab: one card per run of the code runner, newest on top.
    auto *runsTab = new QWidget;
    runsTab->setObjectName("panelColumn");
    m_runsList = new QVBoxLayout(runsTab);
    m_runsList->setContentsMargins(0, 0, 6, 0);
    m_runsList->setSpacing(8);
    m_runsEmpty = new QLabel;
    m_runsEmpty->setObjectName("subtle");
    m_runsEmpty->setWordWrap(true);
    m_runsList->addWidget(m_runsEmpty);
    m_runsList->addStretch(1);
    m_panelPages->addWidget(scrolling(runsTab));
    m_panelPages->addWidget(m_log);           // Log tab
    buildPluginsPage(m_panelPages, tabRow);   // Plugins tab (its button shows when a plugin has a panel)
    // The job page (no tab of its own): one worker job in full, opened from its card.
    auto *jobPage = new QWidget;
    jobPage->setObjectName("jobPage");
    auto *jobCol = new QVBoxLayout(jobPage);
    jobCol->setContentsMargins(0, 0, 0, 0);
    jobCol->setSpacing(6);
    auto *jobBack = new QToolButton;
    jobBack->setObjectName("jobBack");
    jobBack->setText("← Back");
    jobBack->setAutoRaise(true);
    connect(jobBack, &QToolButton::clicked, this, [this] {
        m_jobShown = 0;
        showPanel(m_jobFrom);
    });
    jobCol->addWidget(jobBack, 0, Qt::AlignLeft);
    auto *jobContent = new QWidget;
    jobContent->setObjectName("panelColumn");
    m_jobDetail = new QVBoxLayout(jobContent);
    m_jobDetail->setContentsMargins(0, 0, 6, 0);
    m_jobDetail->setSpacing(6);
    m_jobScroll = scrolling(jobContent);
    jobCol->addWidget(m_jobScroll, 1);
    m_panelPages->addWidget(jobPage);
    side->addLayout(tabRow);
    side->addWidget(m_panelPages, 1);
    m_sidePanel->setMinimumWidth(400);   // its six tabs side by side

    auto *chatColumn = new QWidget;
    auto *layout = new QVBoxLayout(chatColumn);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addLayout(headerRow);
    layout->addWidget(m_scroll, 1);
    layout->addWidget(m_attachStrip);
    m_commandHint = new QLabel;
    m_commandHint->setObjectName("commandHint");
    m_commandHint->setTextFormat(Qt::PlainText);
    m_commandHint->setStyleSheet(QStringLiteral("color: %1; padding: 0 4px;").arg(style::subtleColor()));
    m_commandHint->hide();
    layout->addWidget(m_commandHint);
    layout->addLayout(inputRow);

    auto *page = new QSplitter(Qt::Horizontal);
    page->setObjectName("chatSplit");
    page->setChildrenCollapsible(false);
    page->addWidget(chatColumn);
    page->addWidget(m_sidePanel);
    page->setStretchFactor(0, 3);
    page->setStretchFactor(1, 1);
    page->setSizes({760, 360});
    auto *outer = new QVBoxLayout(this);
    outer->addWidget(page);

    m_jobsTimer.setInterval(1000);
    connect(&m_jobsTimer, &QTimer::timeout, this, &ChatPage::refreshJobs);
    m_approvalWatch = new QFileSystemWatcher(this);
    connect(m_approvalWatch, &QFileSystemWatcher::directoryChanged, this, &ChatPage::checkApprovals);
    showPanel(ChatTab);
    m_workToggle->setChecked(!QSettings().value("chat/panelHidden").toBool());
    m_sidePanel->setVisible(m_workToggle->isChecked());

    // Re-rendering Markdown on every token would be wasteful; do it at most
    // every 60 ms while text is streaming in.
    m_renderTimer.setSingleShot(true);
    m_renderTimer.setInterval(60);
    connect(&m_renderTimer, &QTimer::timeout, this, &ChatPage::render);

    m_agent.setProcessChannelMode(QProcess::SeparateChannels);
    proc::ownGroup(m_agent);   // so that stopAgent() reaches the MCP servers the agent runs
    connect(&m_agent, &QProcess::readyReadStandardOutput, this, &ChatPage::onStdout);
    connect(&m_agent, &QProcess::readyReadStandardError,  this, &ChatPage::onStderr);
    connect(&m_agent, &QProcess::finished, this, [this](int code, QProcess::ExitStatus st) {
        m_ready = false;
        m_status->setText(st == QProcess::NormalExit ? QStringLiteral("agent exited (%1)").arg(code)
                                                     : QStringLiteral("agent killed"));
        closeThinking();
        closeAnswer();
        addNote(QStringLiteral("[agent stopped — the conversation is saved; reopen it from the list on the left, "
                               "or use Continue on the start page]"));
        for (const Run &r : std::as_const(m_runs))
            if (r.waiting)
                markApprovalGone(r.approvalId, QStringLiteral("No longer waiting: the agent stopped."));
        const bool wasAnswering = m_turnActive;
        if (wasAnswering)
            finishTurn();
        m_turnActive = false;
        m_configuring = false;
        setBusy(true);
        syncControls();
        if (wasAnswering)
            emit turnFinished();
    });
    connect(&m_agent, &QProcess::errorOccurred, this, [this](QProcess::ProcessError) {
        log("[error] " + m_agent.errorString());
        if (m_agent.state() == QProcess::NotRunning) {
            m_status->setText("agent failed to start");
            setBusy(true);
        }
    });
}

ChatPage::~ChatPage() {
    stopAgent();
}

void ChatPage::begin(const LaunchConfig &config, const Command &agentCommand, const QProcessEnvironment &env,
                     const QString &messagesPath) {
    stopAgent();
    m_config = config;
    m_queuedSends.clear();                    // a plugin's message or note was for the chat before
    m_pendingNotes.clear();
    m_turnActive = false;
    m_configuring = false;
    syncControls();
    m_chosenWorkers = config.workers;
    {
        const QSignalBlocker block(m_runCode);
        m_runCode->setChecked(config.runCode);
    }
    buildResources();
    m_jobs = {};
    m_shotsSeen.clear();
    m_shotsKnown = false;
    m_screensOpened.clear();
    m_jobsSeen.clear();
    m_jobsTimer.start();
    m_tokensIn = m_tokensOut = 0;
    drawUsage();
    m_header->setText(QStringLiteral("<b>Chat</b> — %1").arg(config.summary().toHtmlEscaped()));
    m_header->setToolTip(config.summary());
    m_readyStatus.clear();
    m_status->setText("starting agent…");
    clearTranscript();
    m_messagesPath = messagesPath;
    if (!m_approvalWatch->directories().isEmpty())
        m_approvalWatch->removePaths(m_approvalWatch->directories());
    if (config.runCode && !messagesPath.isEmpty()) {
        const QString dir = commands::codeRunnerPaths(messagesPath).approvals;
        QDir().mkpath(dir);
        for (const QString &old : QDir(dir).entryList({"*.json"}, QDir::Files))
            QFile::remove(dir + '/' + old);   // left by an agent that is gone
        m_approvalWatch->addPath(dir);
    }
    drawRunCode();
    replay(messagesPath);
    refreshPlugins();
    m_log->clear();
    m_stdoutBuf.clear();
    m_input->clear();
    m_pendingPaths.clear();
    m_pendingAttachments = QJsonArray();
    refreshAttachStrip();
    setBusy(true);

    log("$ " + agentCommand.toString());
    m_agent.setProcessEnvironment(env);
    m_agent.setWorkingDirectory(agentCommand.cwd);
    m_agent.start(commands::resolveProgram(agentCommand.program, env), agentCommand.args);
}

void ChatPage::submit() {
    QString text = m_input->toPlainText().trimmed();
    if ((text.isEmpty() && m_pendingAttachments.isEmpty()) || !m_ready || m_turnActive || m_configuring)
        return;
    if (text.startsWith('/') && runSlashCommand(&text))
        return;                               // a plugin's command that its program answers
    m_input->clear();
    sendMessage(text, true);
}

// Send a message to the model: yours (with the files queued for it), or a plugin's (no files,
// and the box you type in left alone).
void ChatPage::sendMessage(const QString &text, bool withAttachments) {
    if (!withAttachments && text.isEmpty())
        return;
    m_turnToolCalls = 0;
    m_lastAnswer.clear();
    m_stickToBottom = true;
    addSpeaker("You");
    if (withAttachments && !m_pendingPaths.isEmpty())
        addUserAttachments(m_pendingPaths);
    if (!text.isEmpty())
        addUserText(text);
    addSpeaker(m_config.shortModel());   // the reply's blocks follow
    startTurn(text);
    m_turns.last().live = true;
    m_turns.last().clock.start();
    m_turnActive = true;
    setBusy(true);
    emit userMessageSent(text);

    QJsonObject msg{{"type", "user"}, {"content", text}};
    if (withAttachments && !m_pendingAttachments.isEmpty())
        msg["attachments"] = m_pendingAttachments;
    if (!m_pendingNotes.isEmpty()) {          // the app's own, for the model only (see history.py)
        msg["notes"] = QJsonArray::fromStringList(m_pendingNotes);
        m_pendingNotes.clear();
    }
    m_agent.write(QJsonDocument(msg).toJson(QJsonDocument::Compact) + '\n');
    PluginHost::instance().event("chat.message", chatId(), QJsonObject{{"role", "user"}, {"text", text}});

    if (withAttachments) {
        m_pendingPaths.clear();
        m_pendingAttachments = QJsonArray();
        refreshAttachStrip();
    }
}

// Ask the agent to stop writing. It answers with "stopped" and "done" (see
// agent.py); until then the page stays busy.
void ChatPage::stopTurn() {
    if (!isBusy())
        return;
    withdrawApprovals();                      // a run waiting for you would hold the stop up
    m_agent.write("{\"type\":\"stop\"}\n");
    m_status->setText("stopping…");
    m_send->setEnabled(false);
}

void ChatPage::updateSendButton() {
    m_send->setText(m_turnActive ? "Stop" : "Send");
    m_send->setToolTip(m_turnActive ? "Stop this reply (Esc)" : "Send (Enter)");
    m_send->setEnabled(m_turnActive ? isAgentRunning() : m_ready && !m_configuring);
}

// ---- model and effort ------------------------------------------------------------

void ChatPage::setProviderModels(const QHash<QString, QStringList> &models) {
    m_providerModels = models;
    syncControls();
}

// Fill the model picker and set both controls to what is in use (or, while a
// change is being applied, to what was asked for).
void ChatPage::syncControls() {
    const LaunchConfig shown = commands::resolved(m_configuring ? m_pendingConfig : m_config);
    const bool claudeNow = shown.backend == LaunchConfig::Backend::ClaudeCode;
    const QSignalBlocker block(m_modelBox);
    m_modelBox->clear();
    auto *items = qobject_cast<QStandardItemModel *>(m_modelBox->model());

    // Every provider's models, under its name. itemData: {provider id, model id}.
    const auto heading = [&](const QString &name) {
        if (m_modelBox->count())
            m_modelBox->insertSeparator(m_modelBox->count());
        m_modelBox->addItem(name);
        if (items) {
            QStandardItem *item = items->item(m_modelBox->count() - 1);
            item->setEnabled(false);
            QFont bold = item->font();
            bold.setBold(true);
            item->setFont(bold);
        }
    };
    for (const ProviderConfig &p : settings::current().providers) {
        if (p.isClaudeCode()) {
            heading(p.name);
            const int first = m_modelBox->count();
            m_modelBox->addItem("Claude Code · its default model", QStringList{p.id, QString()});
            for (const ClaudeModel &m : claude::models()) {
                m_modelBox->addItem(QStringLiteral("Claude %1").arg(QLatin1String(m.name)),
                                    QStringList{p.id, QString::fromLatin1(m.id)});
                if (m.note)
                    m_modelBox->setItemData(m_modelBox->count() - 1, QString::fromLatin1(m.note), Qt::ToolTipRole);
            }
            if (claudeNow && shown.provider == p.id && !shown.claudeModel.isEmpty() &&
                claude::name(shown.claudeModel).isEmpty())
                m_modelBox->addItem(shown.shortModel(), QStringList{p.id, shown.claudeModel});
            // Without the claude CLI its models can be seen but not chosen.
            if (commands::findClaude().isEmpty() && !claudeNow && items)
                for (int i = first; i < m_modelBox->count(); ++i) {
                    items->item(i)->setEnabled(false);
                    items->item(i)->setToolTip("The claude command was not found: install Claude Code, or choose it in Settings.");
                }
            continue;
        }
        if (p.isCodex()) {
            const bool codexNow = shown.backend == LaunchConfig::Backend::Codex;
            heading(p.name);
            const int first = m_modelBox->count();
            m_modelBox->addItem("Codex · its default model", QStringList{p.id, QString()});
            for (const codex::Model &m : codex::models()) {
                m_modelBox->addItem(QStringLiteral("Codex %1%2").arg(m.name, m.older ? QStringLiteral(" (older)") : QString()),
                                    QStringList{p.id, m.id});
                m_modelBox->setItemData(m_modelBox->count() - 1, m.description, Qt::ToolTipRole);
            }
            if (codexNow && shown.provider == p.id && !shown.model.isEmpty() && codex::name(shown.model).isEmpty())
                m_modelBox->addItem(shown.shortModel(), QStringList{p.id, shown.model});
            if (commands::findCodex().isEmpty() && !codexNow && items)
                for (int i = first; i < m_modelBox->count(); ++i) {
                    items->item(i)->setEnabled(false);
                    items->item(i)->setToolTip("The codex command was not found: npm install -g @openai/codex, "
                                               "then codex login.");
                }
            continue;
        }
        QStringList ids = m_providerModels.contains(p.id) ? m_providerModels.value(p.id) : p.models;
        ids.removeAll(QString());
        if (!claudeNow && shown.provider == p.id && !shown.model.isEmpty() && !ids.contains(shown.model))
            ids.prepend(shown.model);
        if (ids.isEmpty())
            continue;
        heading(p.name);
        for (const QString &id : ids) {
            m_modelBox->addItem(id.section('/', -1), QStringList{p.id, id});
            m_modelBox->setItemData(m_modelBox->count() - 1, id, Qt::ToolTipRole);
        }
    }

    const QStringList current{shown.provider, claudeNow ? shown.claudeModel : shown.model};
    m_modelBox->setCurrentIndex(m_modelBox->findData(current));

    m_effort->setBackend(shown.backend);
    m_effort->setLevel(shown.effort);
    if (m_persistent) {
        const bool can = shown.backend == LaunchConfig::Backend::Codex && codex::hasPersistent(shown.model);
        m_persistent->setVisible(can);
        m_persistent->setChecked(can && shown.persistent);
    }
}

void ChatPage::requestSettings(LaunchConfig config) {
    config.effort = effort::clamp(config.effort, config.backend);   // "off" means nothing to Claude, "max" nothing locally
    const bool same = history::sameSettings(config, m_config);
    if (same || !m_ready || m_turnActive || m_configuring) {
        syncControls();
        return;
    }
    emit settingsChangeRequested(config);
    // Until the change is confirmed ("configured", or a restart through begin()), show what is in effect.
    if (!m_configuring)
        syncControls();
}

void ChatPage::applySettings(const LaunchConfig &config, bool waitForServer) {
    if (!m_ready || m_turnActive || m_configuring || config.provider != m_config.provider) {
        syncControls();
        return;
    }
    const bool claude = config.backend == LaunchConfig::Backend::ClaudeCode;
    m_pendingConfig = config;
    m_pendingWait   = waitForServer;
    m_configuring   = true;
    m_status->setText("switching…");
    setBusy(true);
    QJsonObject msg{{"type", "configure"},
                    {"model", claude ? config.claudeModel : config.model},
                    {"label", config.shortModel()},
                    {"effort", config.effort},
                    {"persistent", config.persistent}};
    if (waitForServer)
        msg["wait_for_server"] = true;
    m_agent.write(QJsonDocument(msg).toJson(QJsonDocument::Compact) + '\n');
}

void ChatPage::onStdout() {
    m_stdoutBuf += m_agent.readAllStandardOutput();
    int nl;
    while ((nl = m_stdoutBuf.indexOf('\n')) >= 0) {
        const QByteArray line = m_stdoutBuf.left(nl).trimmed();
        m_stdoutBuf.remove(0, nl + 1);
        if (line.isEmpty())
            continue;
        const QJsonDocument doc = QJsonDocument::fromJson(line);
        if (doc.isObject())
            handleEvent(doc.object());
        else
            log(QString::fromUtf8(line));   // not protocol: show it
    }
}

void ChatPage::onStderr() {
    const QString text = QString::fromLocal8Bit(m_agent.readAllStandardError());
    for (const QString &line : text.split('\n', Qt::SkipEmptyParts))
        log(line);
}

void ChatPage::handleEvent(const QJsonObject &ev) {
    const QString type = ev["type"].toString();
    if (type == "ready") {
        m_ready = true;
        const int n = ev["tools"].toArray().size();
        m_readyStatus = n == 1 ? QStringLiteral("ready · 1 tool")
                      : n    ? QStringLiteral("ready · %1 tools").arg(n) : QStringLiteral("ready · no tools");
        m_status->setText(m_readyStatus);
        addNote(m_replayed ? QStringLiteral("Continuing with: %1").arg(m_config.summary())
                           : QStringLiteral("Session started: %1").arg(m_config.summary()));
        setBusy(false);
        QTimer::singleShot(0, this, [this] { sendQueued(); });   // one a plugin sent while it was starting
    } else if (type == "configured") {
        // The answer to applySettings(): the agent now uses what was asked for.
        if (!m_configuring)
            return;
        QStringList changed;
        if (m_pendingConfig.shortModel() != m_config.shortModel())
            changed << QStringLiteral("now answering: %1").arg(m_pendingConfig.shortModel());
        if (m_pendingConfig.effort != m_config.effort)
            changed << QStringLiteral("effort: %1").arg(effort::label(m_pendingConfig.effort).toLower());
        m_config = m_pendingConfig;
        m_configuring = false;
        resourcesChanged();
        drawUsage();
        m_header->setText(QStringLiteral("<b>Chat</b> — %1").arg(m_config.summary().toHtmlEscaped()));
        const int n = ev["tools"].toArray().size();
        m_readyStatus = n == 1 ? QStringLiteral("ready · 1 tool")
                      : n    ? QStringLiteral("ready · %1 tools").arg(n) : QStringLiteral("ready · no tools");
        m_status->setText(m_readyStatus);
        if (!changed.isEmpty())
            addNote(QStringLiteral("Changed — %1").arg(changed.join(" · ")));
        if (m_pendingWait)
            addNote(QStringLiteral("The model server is restarting with this model. Your next message waits until it "
                                   "is ready (its log is behind “Server log” on the start page)."));
        syncControls();
        setBusy(false);
        emit settingsChanged(m_config);
    } else if (type == "usage") {
        // Limits and token counts, as the backend reports them (claude_agent.py, agent.py).
        if (ev.contains("plan")) {                 // the Claude plan's windows: kept, also for the next chat
            QSettings().setValue("usage/claudePlan", QJsonDocument(ev["plan"].toObject()).toJson(QJsonDocument::Compact));
            QSettings().setValue("usage/claudePlanAt", QDateTime::currentSecsSinceEpoch());
        }
        if (ev.contains("codex_plan")) {          // the ChatGPT plan's limits, as Codex recorded them
            QSettings().setValue("usage/codexPlan", QJsonDocument(ev["codex_plan"].toObject()).toJson(QJsonDocument::Compact));
            QSettings().setValue("usage/codexPlanAt", QDateTime::currentSecsSinceEpoch());
        }
        if (ev.contains("limits")) {
            m_apiLimits[m_config.provider] = ev["limits"].toObject();
            m_apiLimitsAt[m_config.provider] = QDateTime::currentSecsSinceEpoch();
        }
        if (ev.contains("tokens")) {
            m_tokensIn += ev["tokens"].toObject()["input"].toInteger();
            m_tokensOut += ev["tokens"].toObject()["output"].toInteger();
        }
        drawUsage();
    } else if (type == "status") {
        if (m_turnActive)
            m_status->setText(ev["message"].toString());
    } else if (type == "delta") {
        appendAnswer(ev["content"].toString());
    } else if (type == "thinking") {
        appendThinking(ev["content"].toString());
    } else if (type == "answer_was_thinking") {
        // What streamed in as answer so far was the model's reasoning (see
        // "Thinking" in agent.py): swap the answer block for a thinking block.
        if (m_answer) {
            auto *block = new ChatThinkingBlock;
            block->append(m_answerText);
            block->finish(m_answerClock.elapsed());
            if (m_workInline) {
                addBlock(block, m_blocks->indexOf(m_answer));
            } else {
                addWork(block);
                if (!m_turns.isEmpty())
                    m_turns.last().reasoned = true;
            }
            m_turnTexts.removeAll(m_answer);
            delete m_answer;
            m_answer = nullptr;
            m_answerText.clear();
            if (!m_turns.isEmpty())
                updateChip(int(m_turns.size()) - 1);
        }
        closeThinking();
    } else if (type == "thinking_was_answer") {
        // The reverse: what was shown as reasoning was the whole answer.
        if (m_thinking) {
            const QString text = m_thinking->text();
            const int index = m_blocks->indexOf(m_thinking);   // -1 when it is in the Work panel
            delete m_thinking;
            m_thinking = nullptr;
            m_answer = new ChatMessageView;
            m_answerText = text;
            addBlock(m_answer, index);
            m_turnTexts.append(m_answer);
            render();
        }
    } else if (type == "tool_call") {
        closeThinking();
        closeAnswer();
        moveTextsToWork();
        addToolCall(ev["name"].toString(), ev["arguments"], ev["id"].toString());
        ++m_turnToolCalls;
    } else if (type == "tool_result") {
        addToolResult(ev["content"], ev["id"].toString());
        if (const QString id = ev["id"].toString(); m_toolNames.contains(id)) {
            const QJsonValue c = ev["content"];
            QString result = c.isString() ? c.toString() : QString::fromUtf8(QJsonDocument(c.toObject()).toJson());
            PluginHost::instance().event("chat.tool_call", chatId(),
                                         QJsonObject{{"tool", m_toolNames.value(id)}, {"arguments", m_toolArgs.value(id)},
                                                     {"result", result.left(64 * 1024)}});
        }
    } else if (type == "error") {
        closeThinking();
        closeAnswer();
        addNote("[error] " + ev["message"].toString());
    } else if (type == "stopped") {
        closeThinking();
        closeAnswer();
        addNote("[stopped]");
    } else if (type == "done") {
        closeThinking();
        closeAnswer();
        finishTurn();
        m_turnActive = false;
        m_status->setText(m_readyStatus);
        setBusy(false);
        emit turnFinished();
        PluginHost &host = PluginHost::instance();
        if (!m_lastAnswer.isEmpty())
            host.event("chat.message", chatId(), QJsonObject{{"role", "assistant"}, {"text", m_lastAnswer}});
        host.event("chat.turn_done", chatId(), QJsonObject{{"tool_calls", m_turnToolCalls}});
        QTimer::singleShot(0, this, [this] { sendQueued(); });   // a plugin's message that waited for this reply
    }
}

void ChatPage::setBusy(bool busy) {
    m_input->setEnabled(!busy && m_ready);
    m_attach->setEnabled(!busy && m_ready);
    m_modelBox->setEnabled(!busy && m_ready);     // a change applies between messages, not during a reply
    m_effort->setEnabled(!busy && m_ready);
    m_persistent->setEnabled(!busy && m_ready);
    m_viewButton->setEnabled(!m_turnActive);    // the view is drawn again from the saved conversation
    resourcesChanged();
    updateSendButton();
    if (!busy && m_ready)
        m_input->setFocus();
}

// ---- image attachments ----------------------------------------------------------

void ChatPage::attachFiles() {
    const QStringList files = QFileDialog::getOpenFileNames(
        this, QStringLiteral("Attach file(s)"), QString(), QStringLiteral("All files (*)"));
    addFiles(files);
}

void ChatPage::addFiles(const QStringList &paths) {
    for (const QString &path : paths) {
        QString err;
        const QJsonObject a = fileAttachment(path, &err);
        if (a.isEmpty()) {
            log(QStringLiteral("[attach] %1: %2").arg(QFileInfo(path).fileName(), err));
            continue;
        }
        if (a.contains("downscaled"))
            log(QStringLiteral("[attach] %1: downscaled %2 to save tokens")
                    .arg(QFileInfo(path).fileName(), a["downscaled"].toString()));
        m_pendingPaths << path;
        m_pendingAttachments.append(a);
        PluginHost::instance().event("file.attached", chatId(),
                                     QJsonObject{{"name", QFileInfo(path).fileName()}, {"path", path},
                                                 {"size", QFileInfo(path).size()}});
    }
    refreshAttachStrip();
    if (m_ready)
        m_input->setFocus();
}

void ChatPage::refreshAttachStrip() {
    while (m_attachLayout->count() > 1) {        // keep the trailing stretch
        QLayoutItem *item = m_attachLayout->takeAt(0);
        delete item->widget();
        delete item;
    }
    for (int i = 0; i < m_pendingPaths.size(); ++i) {
        const QString path = m_pendingPaths.at(i);
        const QString name = QFileInfo(path).fileName();
        auto *chip = new QFrame;
        chip->setObjectName("chip");
        auto *row = new QHBoxLayout(chip);
        row->setContentsMargins(2, 2, 2, 2);
        row->setSpacing(2);
        auto *thumb = new QLabel;
        const QPixmap pm(path);
        if (!pm.isNull())
            thumb->setPixmap(pm.scaled(44, 44, Qt::KeepAspectRatio, Qt::SmoothTransformation));
        else
            thumb->setText(QStringLiteral("📄 %1").arg(name));
        thumb->setToolTip(name);
        auto *rm = new QToolButton;
        rm->setText(QStringLiteral("✕"));
        rm->setAutoRaise(true);
        rm->setToolTip(QStringLiteral("Remove"));
        connect(rm, &QToolButton::clicked, this, [this, path] {
            const int idx = m_pendingPaths.indexOf(path);
            if (idx >= 0) {
                m_pendingPaths.removeAt(idx);
                m_pendingAttachments.removeAt(idx);
                refreshAttachStrip();
            }
        });
        row->addWidget(thumb);
        addFileActions(row, path);            // what plugins can do with it
        row->addWidget(rm);
        m_attachLayout->insertWidget(i, chip);
    }
    m_attachStrip->setVisible(!m_pendingPaths.isEmpty());
}

void ChatPage::addUserAttachments(const QStringList &paths) {
    auto *strip = new QWidget;
    auto *row = new QHBoxLayout(strip);
    row->setContentsMargins(0, 2, 0, 2);
    row->setSpacing(4);
    for (const QString &path : paths) {
        auto *lbl = new QLabel;
        const QPixmap pm(path);
        if (!pm.isNull())
            lbl->setPixmap(pm.scaled(160, 160, Qt::KeepAspectRatio, Qt::SmoothTransformation));
        else
            lbl->setText(QStringLiteral("📄 %1").arg(QFileInfo(path).fileName()));
        lbl->setToolTip(path);
        row->addWidget(lbl);
    }
    row->addStretch(1);
    addBlock(strip);
}

void ChatPage::stopAgent() {
    m_ready = false;
    if (m_agent.state() == QProcess::NotRunning)
        return;
    const qint64 pid = m_agent.processId();
    m_agent.closeWriteChannel();            // EOF on stdin: the agent closes its MCP servers and exits
    if (!m_agent.waitForFinished(4000))
        proc::stop(m_agent, 500);
    proc::sweepGroup(pid);                  // an MCP server that outlived the agent
}

void ChatPage::log(const QString &text) {
    m_log->appendPlainText(text);
}

// ---- transcript -----------------------------------------------------------------

void ChatPage::clearTranscript() {
    m_renderTimer.stop();
    m_answer = nullptr;
    m_thinking = nullptr;
    m_answerText.clear();
    while (m_blocks->count() > 1) {          // keep the stretch at the end
        QLayoutItem *item = m_blocks->takeAt(0);
        delete item->widget();
        delete item;
    }
    m_stickToBottom = true;
    m_turnTexts.clear();
    m_approvalChip = nullptr;                 // (they were among the blocks)
    m_approvalBox = nullptr;
    m_approvalCount = nullptr;
    m_approvalShown.clear();
    m_jobsChip = nullptr;
    for (const Run &r : std::as_const(m_runs))
        delete r.card;
    m_runs.clear();
    {
        const QSignalBlocker block(m_workPicker);
        m_workPicker->clear();
    }
    for (const WorkTurn &t : std::as_const(m_turns))
        delete t.page;
    m_turns.clear();
    m_workPages->setCurrentIndex(0);
}

// Insert before the bottom stretch (index < 0), or at `index`.
void ChatPage::addBlock(QWidget *block, int index) {
    m_blocks->insertWidget(index < 0 ? m_blocks->count() - 1 : index, block);
}

void ChatPage::addSpeaker(const QString &who) {
    auto *label = new QLabel(who.toUpper());
    label->setTextFormat(Qt::PlainText);
    label->setObjectName("speaker");
    label->setContentsMargins(0, 10, 0, 0);
    addBlock(label);
}

// What the user wrote, in a tinted bubble that is only as wide as it needs to be.
void ChatPage::addUserText(const QString &text) {
    auto *bubble = new QFrame;
    bubble->setObjectName("userBubble");
    auto *inner = new QVBoxLayout(bubble);
    inner->setContentsMargins(10, 6, 10, 6);
    auto *mine = new ChatMessageView;
    mine->showPlain(text);
    inner->addWidget(mine);
    addBlock(bubble);
}

// Show the conversation saved in `messagesPath` (format: python/history.py).
void ChatPage::replay(const QString &messagesPath) {
    m_replayed = false;
    QFile f(messagesPath);
    if (messagesPath.isEmpty() || !f.open(QIODevice::ReadOnly))
        return;
    const QJsonArray messages = QJsonDocument::fromJson(f.readAll()).object()["messages"].toArray();
    bool inReply = false;                    // the speaker label of the current reply is already up
    for (const QJsonValue &v : messages) {
        const QJsonObject m = v.toObject();
        const QString role = m["role"].toString();
        if (role == "user") {
            inReply = false;
            if (!m_turns.isEmpty())
                m_turns.last().live = false;
            addSpeaker("You");
            QStringList paths;
            for (const QJsonValue &a : m["_attachments"].toArray())
                paths << a.toObject()["path"].toString(a.toObject()["name"].toString());
            if (!paths.isEmpty())
                addUserAttachments(paths);
            QString text = m["_text"].toString();
            if (!m.contains("_text")) {      // not written by this app's backends: show what the model was sent
                if (m["content"].isString())
                    text = m["content"].toString();
                for (const QJsonValue &part : m["content"].toArray())
                    text += part.toObject()["text"].toString();
            }
            if (!text.isEmpty())
                addUserText(text);
            startTurn(text);
        } else if (role == "assistant") {
            if (!inReply)
                addSpeaker(m["_model"].toString(QStringLiteral("Assistant")));
            inReply = true;
            if (m.contains("_error")) {
                addNote(m["_stopped"].toBool() ? QStringLiteral("[stopped]") : "[error] " + m["_error"].toString());
                continue;
            }
            if (!m["_thinking"].toString().isEmpty() || m["_thinking_hidden"].toBool()) {
                auto *block = new ChatThinkingBlock;
                block->append(m["_thinking"].toString());
                block->finishSaved();
                addWork(block);
                if (!m_turns.isEmpty()) {
                    m_turns.last().reasoned = true;
                    updateChip(int(m_turns.size()) - 1);
                }
            }
            if (!m["content"].toString().isEmpty()) {
                // Text that comes with tool calls is the model working; without, it is the answer.
                auto *answer = new ChatMessageView;
                if (m["tool_calls"].toArray().isEmpty())
                    addBlock(answer);
                else
                    addWork(answer);
                answer->showMarkdown(m["content"].toString());
            }
            if (m["_stopped"].toBool())
                addNote("[stopped]");
            for (const QJsonValue &call : m["tool_calls"].toArray()) {
                const QJsonObject fn = call.toObject()["function"].toObject();
                addToolCall(fn["name"].toString(), fn["arguments"], call.toObject()["id"].toString());
            }
        } else if (role == "tool") {
            addToolResult(m["content"], m["tool_call_id"].toString());
        }
    }
    m_replayed = !messages.isEmpty();
}

// A tool call, by its name and the argument that says what it does (the
// command, the file, the pattern ...); all of its arguments are in the tooltip.
// The code runner's tool, as each backend names it ("sandbox__run_code", "mcp__sandbox__run_code").
static bool isRunCode(const QString &name) {
    return name.endsWith(QLatin1String("sandbox__run_code")) || name.endsWith(QLatin1String("sandbox__install_tools")) ||
           name.endsWith(QLatin1String("sandbox__run_shell")) || name.endsWith(QLatin1String("sandbox__start_job")) ||
           name.endsWith(QLatin1String("sandbox__start_app"));
}

// "apt install nmap binwalk": an install, in a line (its card's code, and how a request finds its card).
static QString installLine(const QJsonObject &o) {
    QStringList packages;
    const QJsonValue v = o.value("packages");
    if (v.isString())
        packages = v.toString().split(QRegularExpression(QStringLiteral("[,\\s]+")), Qt::SkipEmptyParts);
    for (const QJsonValue &p : v.toArray())
        packages << p.toString();
    return o.value("manager").toString().trimmed().toLower() + QStringLiteral(" install ") + packages.join(' ');
}

void ChatPage::addToolCall(const QString &name, const QJsonValue &arguments, const QString &id) {
    QJsonObject args = arguments.toObject();
    if (arguments.isString())                       // a saved conversation keeps them as JSON text
        args = QJsonDocument::fromJson(arguments.toString().toUtf8()).object();
    if (!id.isEmpty()) {                            // for its result: a plugin's card, chat.tool_call
        m_toolNames.insert(id, name);
        m_toolArgs.insert(id, args);
    }
    QString shown = name;
    shown.replace(QLatin1String("__"), QStringLiteral(" · "));   // an MCP server's tool: "files · read_file"
    QString what;
    static const char *const keys[] = {"command", "file_path", "notebook_path", "path", "pattern", "url",
                                       "query", "task", "purpose", "description", "prompt", "name"};
    for (const char *key : keys) {
        const QJsonValue v = args.value(QLatin1String(key));
        if (v.isString() && !v.toString().trimmed().isEmpty()) {
            what = v.toString().simplified();
            break;
        }
    }
    if (what.isEmpty() && !args.isEmpty()) {
        // Short arguments read as "job 1 · wait_seconds 60"; anything else stays JSON.
        QStringList pairs;
        for (auto it = args.constBegin(); it != args.constEnd(); ++it) {
            const QJsonValue v = it.value();
            if (v.isString() || v.isDouble() || v.isBool())
                pairs << it.key() + QLatin1Char(' ') + v.toVariant().toString().simplified();
            else
                pairs.clear();
            if (pairs.isEmpty())
                break;
        }
        what = pairs.isEmpty() ? compactJson(args, 300) : pairs.join(QStringLiteral(" · "));
    }
    if (what.size() > 300)
        what = what.left(300) + QStringLiteral("…");
    auto *note = new ChatMessageView;
    note->setObjectName("note");
    note->dim();
    note->showPlain(what.isEmpty() ? QStringLiteral("⚙ %1").arg(shown) : QStringLiteral("⚙ %1  %2").arg(shown, what));
    if (!args.isEmpty())
        note->setToolTip(QString::fromUtf8(QJsonDocument(args).toJson(QJsonDocument::Indented)).left(4000));
    if (!m_turns.isEmpty())
        ++m_turns.last().steps;
    addWork(note);
    if (isRunCode(name)) {
        QJsonObject shown = args;
        if (name.endsWith(QLatin1String("install_tools")))
            shown["kind"] = QStringLiteral("install");
        if (name.endsWith(QLatin1String("start_job")) || name.endsWith(QLatin1String("start_app"))) {
            shown["kind"] = name.endsWith(QLatin1String("start_app")) ? QStringLiteral("app") : QStringLiteral("job");
            shown["code"] = args.value("command");
            shown["language"] = QStringLiteral("bash");
        }
        if (name.endsWith(QLatin1String("run_shell"))) {   // its command is the code the card shows
            shown["kind"] = QStringLiteral("shell");
            shown["code"] = args.value("command");
            shown["language"] = QStringLiteral("bash");
        }
        Run &run = newRun(shown, QString());
        run.callId = id;
    }
}

// What a tool answered: its first few lines, and a button that shows the rest.
void ChatPage::addToolResult(const QJsonValue &content, const QString &id) {
    refreshSandboxJobs();                     // a screenshot it took shows now, before the reply goes on
    QString text = (content.isString() ? content.toString() : compactJson(content, 1 << 20)).trimmed();
    // MCP servers often wrap a tool's text answer as {"result": "..."}: show the text.
    if (text.startsWith(QLatin1Char('{'))) {
        const QJsonObject o = QJsonDocument::fromJson(text.toUtf8()).object();
        if (o.size() == 1 && o.value(QLatin1String("result")).isString())
            text = o.value(QLatin1String("result")).toString().trimmed();
    }
    Run *run = id.isEmpty() ? nullptr : findRun(id, QString());
    if (!run && !id.isEmpty())                // its card may have its report already (from the result file)
        for (auto it = m_runs.rbegin(); it != m_runs.rend() && !run; ++it)
            if (it->callId == id)
                run = &*it;
    if (run) {
        // A sandbox run: its output is on the Runs tab; here, one line.
        if (!run->done && run->jobId.isEmpty())   // (a job's start is on its card already)
            addRunResult(*run, text);
        addNote(QStringLiteral("↳ %1 (output on the Runs tab)").arg(run->status->text()), true);
        return;
    }
    if (showToolCard(m_toolNames.value(id), text))   // a plugin shows this tool's results its own way
        return;
    if (text.isEmpty()) {
        addNote(QStringLiteral("↳ (no output)"), true);
        return;
    }
    const QStringList lines = text.split(QLatin1Char('\n'));
    constexpr int kLines = 4, kChars = 400;
    QString preview = lines.mid(0, kLines).join(QLatin1Char('\n'));
    if (preview.size() > kChars)
        preview = preview.left(kChars) + QStringLiteral("…");
    if (preview == text) {
        addNote(QStringLiteral("↳ ") + text, true);
        return;
    }
    auto *box = new QWidget;
    auto *layout = new QVBoxLayout(box);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    auto *note = new ChatMessageView;
    note->setObjectName("note");
    note->dim();
    note->showPlain(QStringLiteral("↳ ") + preview);
    auto *more = new QToolButton;
    more->setObjectName("showMore");
    more->setAutoRaise(true);
    more->setCheckable(true);
    const QString all = lines.size() > kLines ? QStringLiteral("Show all %1 lines").arg(lines.size())
                                              : QStringLiteral("Show all");
    more->setText(all);
    connect(more, &QToolButton::toggled, note, [note, more, preview, text, all](bool open) {
        note->showPlain(QStringLiteral("↳ ") + (open ? text : preview));
        more->setText(open ? QStringLiteral("Show less") : all);
    });
    layout->addWidget(note);
    layout->addWidget(more, 0, Qt::AlignLeft);
    addWork(box);
}

void ChatPage::addNote(const QString &text, bool work) {
    auto *note = new ChatMessageView;
    note->setObjectName("note");
    note->dim();
    note->showPlain(text);
    if (work)
        addWork(note);
    else
        addBlock(note);
}

// ---- the model's work, apart from its answers ----------------------------------

void ChatPage::setWorkInline(bool inlineWork, bool redraw) {
    for (QAction *a : m_viewButton->menu()->actions())
        a->setChecked(a->objectName() == (inlineWork ? "viewWorkInline" : "viewWorkBeside"));
    m_panelTabs->button(HistoryTab)->setVisible(!inlineWork);   // the work is in the transcript instead
    if (inlineWork && m_panelPages->currentIndex() == HistoryTab)
        showPanel(ActiveTab);
    if (inlineWork == m_workInline)
        return;
    m_workInline = inlineWork;
    if (redraw && !m_turnActive && !m_messagesPath.isEmpty()) {
        const bool stick = m_stickToBottom;
        clearTranscript();
        replay(m_messagesPath);
        m_stickToBottom = stick;
    }
}

void ChatPage::startTurn(const QString &prompt) {
    foldEarlierRuns();
    m_turnTexts.clear();
    if (m_workInline)
        return;
    WorkTurn t;
    t.prompt = prompt.simplified();
    auto *scroll = new QScrollArea;
    scroll->setObjectName("workPage");
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto *column = new QWidget;
    column->setObjectName("workColumn");
    t.column = new QVBoxLayout(column);
    t.column->setContentsMargins(0, 2, 4, 6);
    t.column->setSpacing(4);
    auto *asked = new QLabel(t.prompt.isEmpty() ? QStringLiteral("(attachments)") : t.prompt.left(400));
    asked->setObjectName("workPrompt");
    asked->setWordWrap(true);
    asked->setTextFormat(Qt::PlainText);
    auto *empty = new QLabel("Nothing yet: no reasoning or tool calls for this prompt.");
    empty->setObjectName("subtle");
    empty->setWordWrap(true);
    t.empty = empty;
    t.column->addWidget(asked);
    t.column->addWidget(empty);
    t.column->addStretch(1);
    scroll->setWidget(column);
    QScrollBar *bar = scroll->verticalScrollBar();
    connect(bar, &QScrollBar::rangeChanged, scroll, [this, bar, scroll](int, int max) {
        // While its prompt is being worked on, its page follows the new work.
        for (const WorkTurn &w : std::as_const(m_turns))
            if (w.page == scroll && w.live)
                bar->setValue(max);
    });
    t.page = scroll;
    m_workPages->addWidget(scroll);
    m_turns.append(t);
    const int n = int(m_turns.size());
    const QString label = t.prompt.isEmpty() ? QStringLiteral("(attachments)") : t.prompt;
    m_workPicker->addItem(QStringLiteral("%1 · %2").arg(n).arg(label.left(60)));
    m_workPicker->setItemData(n - 1, label.left(400), Qt::ToolTipRole);
    m_workPicker->setCurrentIndex(n - 1);      // the newest prompt's page
}

void ChatPage::addWork(QWidget *block) {
    if (m_workInline || m_turns.isEmpty()) {
        addBlock(block);
        return;
    }
    const int i = int(m_turns.size()) - 1;
    WorkTurn &t = m_turns[i];
    if (!t.chip) {
        // Its line in the transcript, where the work happened.
        t.chip = new QToolButton;
        t.chip->setObjectName("workChip");
        t.chip->setCursor(Qt::PointingHandCursor);
        t.chip->setToolTip("Show the model's work on this prompt");
        connect(t.chip, &QToolButton::clicked, this, [this, chip = t.chip] {
            for (int k = 0; k < m_turns.size(); ++k)
                if (m_turns[k].chip == chip)
                    showWork(k);
        });
        addBlock(t.chip);
        m_blocks->setAlignment(t.chip, Qt::AlignLeft);
    }
    if (t.empty) {
        t.empty->hide();
        t.empty = nullptr;
    }
    t.column->insertWidget(t.column->count() - 1, block);
    if (t.live) {
        // While the model works, the panel opens (unless it was closed) and shows
        // what is going on, instead of the settings it was left on.
        if (m_workWanted && !m_sidePanel->isVisible())
            m_workToggle->setChecked(true);
        if (m_panelPages->currentIndex() == ChatTab)
            showPanel(ActiveTab);
        m_workPicker->setCurrentIndex(i);
        drawActive();
    }
    updateChip(i);
}

void ChatPage::updateChip(int turn) {
    if (turn < 0 || turn >= m_turns.size() || !m_turns[turn].chip)
        return;
    const WorkTurn &t = m_turns[turn];
    QStringList parts;
    if (t.steps)
        parts << (t.steps == 1 ? QStringLiteral("1 tool call") : QStringLiteral("%1 tool calls").arg(t.steps));
    if (t.reasoned)
        parts << QStringLiteral("reasoning");
    if (parts.isEmpty())
        parts << QStringLiteral("notes");
    QString text = QStringLiteral("⚙  ") + parts.join(QStringLiteral(" · "));
    if (t.live)
        text += QStringLiteral("  ·  working…");
    else if (t.ms >= 0)
        text += QStringLiteral("  ·  %1").arg(t.ms < 60000 ? QStringLiteral("%1 s").arg(qMax<qint64>(1, t.ms / 1000))
                                                           : QStringLiteral("%1 min %2 s").arg(t.ms / 60000).arg(t.ms / 1000 % 60));
    t.chip->setText(text + QStringLiteral("  ›"));
}

void ChatPage::finishTurn() {
    m_turnTexts.clear();
    if (m_turns.isEmpty() || !m_turns.last().live)
        return;
    WorkTurn &t = m_turns.last();
    t.live = false;
    t.ms = t.clock.isValid() ? t.clock.elapsed() : -1;
    updateChip(int(m_turns.size()) - 1);
}

void ChatPage::moveTextsToWork() {
    if (m_workInline) {
        m_turnTexts.clear();
        return;
    }
    const QList<ChatMessageView *> texts = m_turnTexts;
    m_turnTexts.clear();
    for (ChatMessageView *v : texts) {
        m_blocks->removeWidget(v);
        addWork(v);
    }
}

void ChatPage::showWork(int turn) {
    if (m_workInline || turn < 0 || turn >= m_turns.size())
        return;
    m_workPicker->setCurrentIndex(turn);
    m_workToggle->setChecked(true);
    showPanel(HistoryTab);
}

// ---- the panel ------------------------------------------------------------------

void ChatPage::setPanelVisible(bool visible) {
    m_workToggle->setChecked(visible);
}

bool ChatPage::panelVisible() const {
    return m_workToggle->isChecked();
}

void ChatPage::showPanel(PanelTab tab) {
    if (tab != JobPage)
        m_jobShown = 0;
    m_panelPages->setCurrentIndex(tab);
    if (QAbstractButton *b = m_panelTabs->button(tab))
        b->setChecked(true);
    if (tab == ActiveTab || tab == WorkersTab || tab == JobPage)
        refreshJobs();
}

// The Chat tab's MCP servers (a box each, ticked if the chat has it) and
// workers (the chat's, plus any added and not applied yet).
void ChatPage::buildResources() {
    for (QVBoxLayout *rows : {m_toolRows, m_workerRows})
        while (QLayoutItem *item = rows->takeAt(0)) {
            delete item->widget();
            delete item;
        }
    const QList<McpTool> &tools = commands::allTools();
    for (const McpTool &tool : tools) {
        auto *box = new QCheckBox(tool.name);
        box->setObjectName("chatTool");
        box->setProperty("tool", tool.name);
        const auto chosen = std::find_if(m_config.tools.cbegin(), m_config.tools.cend(),
                                         [&](const ToolChoice &t) { return t.name == tool.name; });
        box->setChecked(chosen != m_config.tools.cend());
        QString where = chosen != m_config.tools.cend() ? chosen->location : QString();
        if (where.isEmpty())
            where = QSettings().value("tool/" + tool.name + "/location", tool.locations.first().id).toString();
        box->setProperty("location", where);
        const ToolLocation *loc = tool.location(where);
        box->setToolTip(tool.description + (loc ? QStringLiteral("\n%1").arg(loc->label) : QString()));
        connect(box, &QCheckBox::toggled, this, &ChatPage::resourcesChanged);
        m_toolRows->addWidget(box);
    }
    if (tools.isEmpty()) {
        auto *none = new QLabel("No MCP servers are set up (Add…, on the start page).");
        none->setObjectName("subtle");
        none->setWordWrap(true);
        m_toolRows->addWidget(none);
    }
    for (int i = 0; i < m_chosenWorkers.size(); ++i) {
        const WorkerChoice w = m_chosenWorkers[i];
        const ProviderConfig *p = settings::findProvider(w.provider);
        auto *row = new QWidget;
        row->setObjectName("chatWorker");
        auto *h = new QHBoxLayout(row);
        h->setContentsMargins(0, 0, 0, 0);
        const QString model = !claude::name(w.model).isEmpty() ? QStringLiteral("Claude %1").arg(claude::name(w.model))
                            : !codex::name(w.model).isEmpty()  ? QStringLiteral("Codex %1").arg(codex::name(w.model))
                                                               : w.model.section('/', -1);
        auto *name = new QLabel(QStringLiteral("%1<br><span style='color:%2'>%3</span>")
                                    .arg(model.toHtmlEscaped(), style::subtleColor(),
                                         p ? p->name.toHtmlEscaped() : QStringLiteral("?")));
        name->setMinimumWidth(80);
        name->setToolTip(w.model);
        h->addWidget(name, 1);
        if (p && p->isCli()) {
            auto *sub = new QCheckBox("Sub-agents");
            sub->setChecked(w.subagents);
            sub->setToolTip(p->isCodex() ? "Let this Codex worker split a task among Codex's own sub-agents. "
                                           "Each one uses your ChatGPT plan too."
                                         : "Let this Claude worker split a task among Claude Code's own sub-agents. "
                                           "Each one uses your Claude plan too.");
            connect(sub, &QCheckBox::toggled, this, [this, i](bool on) {
                if (i < m_chosenWorkers.size())
                    m_chosenWorkers[i].subagents = on;
                resourcesChanged();
            });
            h->addWidget(sub);
        }
        auto *remove = new QToolButton;
        remove->setText("✕");
        remove->setToolTip("Take this worker out of the chat");
        connect(remove, &QToolButton::clicked, this, [this, w] {
            m_chosenWorkers.removeAll(w);
            buildResources();
            resourcesChanged();
        });
        h->addWidget(remove);
        m_workerRows->addWidget(row);
    }
    if (m_chosenWorkers.isEmpty()) {
        auto *none = new QLabel("No workers: the model does every task itself.");
        none->setObjectName("subtle");
        m_workerRows->addWidget(none);
    }
    resourcesChanged();
}

LaunchConfig ChatPage::chosenResources() const {
    LaunchConfig c = m_config;
    c.tools.clear();
    for (int i = 0; i < m_toolRows->count(); ++i)
        if (auto *box = qobject_cast<QCheckBox *>(m_toolRows->itemAt(i)->widget()); box && box->isChecked())
            c.tools.append({box->property("tool").toString(), box->property("location").toString()});
    c.workers = m_chosenWorkers;
    c.runCode = m_runCode->isChecked();
    return c;
}

void ChatPage::resourcesChanged() {
    const bool changed = !history::sameSettings(chosenResources(), m_config);
    const bool can = m_ready && !m_turnActive && !m_configuring;
    m_applyResources->setEnabled(changed && can);
    if (QPushButton *undo = findChild<QPushButton *>("undoResources"))
        undo->setEnabled(changed);
    m_resourcesNote->setText(!changed ? QString()
                             : can   ? QStringLiteral("Apply starts the agent again with these; the conversation is kept.")
                                     : QStringLiteral("Can be applied when the reply is finished."));
}

namespace { QString seconds(double s); bool processAlive(qint64 pid); }

static bool pidAlive(qint64 pid) {
    return pid > 0 && (::kill(pid_t(pid), 0) == 0 || errno == EPERM);
}

static QWidget *foldedCode(const QString &text, const QString &lang, const char *name);   // (below)

// A program's screen, large (DisplayOverlay). While the chat is beside it, the side panel closes, so
// the chat has the room the screen leaves; it comes back as it was.
void ChatPage::openScreen(const QString &socket, const QString &title, bool beside) {
    DisplayOverlay *big = DisplayOverlay::open(this, socket, title);
    if (!big)
        return;
    connect(big, &DisplayOverlay::besideChanged, this, [this](bool on) {
        if (on) {
            m_panelBeforeScreen = m_workToggle->isChecked();
            m_workToggle->setChecked(false);
        } else if (m_panelBeforeScreen) {
            m_workToggle->setChecked(true);
            m_panelBeforeScreen = false;
        }
    });
    if (beside)
        big->setBeside(true);
}

// A screenshot the model took of a GUI program's screen, in the transcript: click it to open it.
void ChatPage::addScreenshot(const QString &path) {
    const QPixmap pm(path);
    if (pm.isNull())
        return;
    auto *box = new QWidget;
    box->setObjectName("screenshotInChat");
    auto *v = new QVBoxLayout(box);
    v->setContentsMargins(0, 2, 0, 2);
    v->setSpacing(4);
    const QString job = QFileInfo(path).completeBaseName().section(QLatin1Char('-'), 3);
    auto *caption = new QLabel(QStringLiteral("📷  A screenshot of %1's screen").arg(job.isEmpty() ? QStringLiteral("the program") : job));
    caption->setObjectName("subtle");
    auto *picture = new QPushButton;
    picture->setObjectName("screenshotPicture");
    picture->setFlat(true);
    picture->setCursor(Qt::PointingHandCursor);
    picture->setToolTip("Open it full size");
    const QPixmap small = pm.scaledToWidth(qMin(pm.width(), 560), Qt::SmoothTransformation);
    picture->setIcon(QIcon(small));
    picture->setIconSize(small.size());
    picture->setFixedSize(small.size() + QSize(4, 4));
    connect(picture, &QPushButton::clicked, this, [path] { QDesktopServices::openUrl(QUrl::fromLocalFile(path)); });
    v->addWidget(caption);
    v->addWidget(picture, 0, Qt::AlignLeft);
    m_stickToBottom = true;
    addBlock(box);
}

// Background jobs (python/mcp_sandbox.py start_job): each running one's card shows its
// latest output, and how it ended once it has.
void ChatPage::refreshSandboxJobs() {
    if (m_messagesPath.isEmpty())
        return;
    const QString dir = commands::codeRunnerPaths(m_messagesPath).jobs;
    // The model's screenshots of a GUI program (python/mcp_sandbox.py screenshot): in the chat.
    const QStringList shots = QDir(dir + QStringLiteral("/shots")).entryList({QStringLiteral("*.png")}, QDir::Files,
                                                                           QDir::Name);
    for (const QString &name : shots) {
        if (m_shotsSeen.contains(name))
            continue;
        m_shotsSeen.insert(name);
        if (m_shotsKnown)
            addScreenshot(dir + QStringLiteral("/shots/") + name);
    }
    m_shotsKnown = true;
    for (Run &r : m_runs) {
        if (r.jobId.isEmpty() || r.jobEnded)
            continue;
        QFile st(dir + '/' + r.jobId + ".json");
        QJsonObject info = st.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(st.readAll()).object()
                                                              : QJsonObject();
        QFile out(dir + '/' + r.jobId + ".out");
        QByteArray tail;
        if (out.open(QIODevice::ReadOnly)) {
            if (out.size() > 20000)
                out.seek(out.size() - 20000);
            tail = out.readAll();
        }
        QStringList shown;
        for (const QString &ln : QString::fromUtf8(tail).split(QLatin1Char('\n')))
            if (!ln.startsWith(QLatin1String("aiconsole-vm:")))
                shown << ln;
        while (shown.size() > 40)
            shown.removeFirst();
        const QString text = shown.join(QLatin1Char('\n')).trimmed();
        if (text != r.jobShown) {
            r.jobShown = text;
            if (r.jobOutput) {
                r.jobOutput->hide();
                r.jobOutput->deleteLater();
            }
            r.jobOutput = text.isEmpty() ? nullptr : foldedCode(text, QStringLiteral("output"), "jobOutput");
            if (r.jobOutput)
                r.layout->insertWidget(r.layout->indexOf(r.jobStop), r.jobOutput);
        }
        QString state = info.value("state").toString();
        if (state == QLatin1String("running") && info.value("pid").toInteger() > 0 &&
            !processAlive(info.value("pid").toInteger())) {
            // Its helper is gone and no code runner wrote how it ended (one was ended, or QwO was).
            QFile vm(dir + '/' + r.jobId + ".vm.json");
            const QJsonObject how = vm.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(vm.readAll()).object()
                                                                 : QJsonObject();
            state = QStringLiteral("stopped");
            info["state"] = state;
            info["why"] = how.value("stopped").toString(how.value("error").toString(QStringLiteral("it ended")))
                              .remove(QRegularExpression(QStringLiteral("^stopped: ")));
            info["seconds"] = how.value("seconds").toDouble(QDateTime::currentSecsSinceEpoch() -
                                                             info.value("started").toDouble());
        }
        // A GUI program's screen: shown on its card while it runs (python/display.py).
        if (state == QLatin1String("running") && !r.display && !info.value("display").toString().isEmpty()) {
            const QString socket = info.value("display").toString();
            r.display = new DisplayView(socket);
            auto *larger = new QPushButton(QStringLiteral("⤢ Larger view"));
            larger->setObjectName("displayLarger");
            larger->setToolTip("Shows the screen over the whole window, at up to its real size (1280×800)");
            const QString title = QStringLiteral("GUI program · ") + r.jobId;
            connect(larger, &QPushButton::clicked, this, [this, socket, title] { openScreen(socket, title, false); });
            auto *detach = new QPushButton(QStringLiteral("⧉ Detach"));
            detach->setObjectName("displayDetach");
            detach->setToolTip("The screen in a window of its own, to put on another monitor; the chat stays here");
            connect(detach, &QPushButton::clicked, this, [socket, title] { DisplayWindow::open(socket, title); });
            auto *row = new QHBoxLayout;
            row->setContentsMargins(0, 0, 0, 0);
            row->addStretch(1);
            row->addWidget(detach);
            row->addWidget(larger);
            auto *screen = new QWidget;
            screen->setObjectName("displayBox");
            auto *col = new QVBoxLayout(screen);
            col->setContentsMargins(0, 0, 0, 0);
            col->setSpacing(4);
            col->addLayout(row);
            col->addWidget(r.display);
            r.layout->insertWidget(r.layout->indexOf(r.jobStop), screen);
            // The first time a program's screen is up: it opens, with the chat beside it.
            if (!m_screensOpened.contains(r.jobId)) {
                m_screensOpened.insert(r.jobId);
                openScreen(socket, title, true);
            }
        }
        if (!state.isEmpty() && state != QLatin1String("running")) {
            r.jobEnded = r.done = true;
            const int secs = qRound(info.value("seconds").toDouble());
            QString status = state == QLatin1String("stopped")
                                 ? QStringLiteral("Stopped: %1 · %2 s").arg(info.value("why").toString()).arg(secs)
                                 : QStringLiteral("Exit code %1 · %2 s").arg(info.value("exit_code").toInt()).arg(secs);
            if (const QString err = info.value("error").toString(); !err.isEmpty())
                status += QStringLiteral(" · ") + err;
            r.status->setText(status);
            r.status->setProperty("failed", state != QLatin1String("done"));
            r.status->style()->unpolish(r.status);
            r.status->style()->polish(r.status);
            if (r.jobStop)
                r.jobStop->hide();
        } else if (state == QLatin1String("running")) {
            const qint64 started = qint64(info.value("started").toDouble());
            r.status->setText(QStringLiteral("Running in the background · %1 s")
                                  .arg(QDateTime::currentSecsSinceEpoch() - started));
        }
    }
}

void ChatPage::refreshJobs() {
    checkApprovals();                         // (the folder watcher can miss a change)
    refreshSandboxJobs();
    QFile f(commands::delegateStatusPath(true));
    QByteArray data;
    if (f.open(QIODevice::ReadOnly))
        data = f.readAll();
    if (data != m_jobsSeen) {
        m_jobsSeen = data;
        m_jobs = QJsonDocument::fromJson(data).object();
    }
    // A delegate server that is gone runs nothing, whatever its file still says.
    if (m_jobs.contains("pid") && !pidAlive(m_jobs["pid"].toInteger())) {
        QJsonArray jobs = m_jobs["jobs"].toArray();
        bool changed = false;
        for (QJsonValueRef v : jobs) {
            QJsonObject j = v.toObject();
            if (j["state"] == "running" || j["state"] == "queued") {
                j["state"] = "cancelled";
                j["error"] = "the delegate server ended (the chat's agent stopped)";
                j["finished_at"] = QDateTime::currentMSecsSinceEpoch() / 1000.0;
                v = j;
                changed = true;
            }
        }
        if (changed)
            m_jobs["jobs"] = jobs;
    }
    for (const QJsonValue &v : m_jobs["jobs"].toArray())   // a stopped job that has ended
        if (v["state"] != "running" && v["state"] != "queued")
            m_stopping.remove(v["id"].toInt());
    updateJobsChip();
    if (m_sidePanel->isVisible()) {
        if (m_panelPages->currentIndex() == ActiveTab)
            drawActive();
        else if (m_panelPages->currentIndex() == WorkersTab)
            drawWorkers();
        else if (m_panelPages->currentIndex() == JobPage)
            drawJob();
    }
}

// One line at the end of the transcript while worker jobs run or wait: work
// goes on after the reply, and this says so (with the time, counting up).
void ChatPage::updateJobsChip() {
    int running = 0, queued = 0;
    double longest = 0;
    QString who;
    const double now = QDateTime::currentMSecsSinceEpoch() / 1000.0;
    for (const QJsonValue &v : m_jobs["jobs"].toArray()) {
        if (v["state"] == "running") {
            ++running;
            if (now - v["started_at"].toDouble() > longest) {
                longest = now - v["started_at"].toDouble();
                who = v["worker"].toString();
            }
        } else if (v["state"] == "queued") {
            ++queued;
        }
    }
    if (!running && !queued) {
        if (m_jobsChip) {
            m_jobsChip->hide();
            m_jobsChip->deleteLater();
            m_jobsChip = nullptr;
        }
        return;
    }
    if (!m_jobsChip) {
        m_jobsChip = new QPushButton;
        m_jobsChip->setObjectName("jobsChip");
        m_jobsChip->setCursor(Qt::PointingHandCursor);
        m_jobsChip->setToolTip("Open the Active tab: the jobs, their progress, and Stop");
        connect(m_jobsChip, &QPushButton::clicked, this, [this] {
            m_workToggle->setChecked(true);
            showPanel(ActiveTab);
        });
        addBlock(m_jobsChip);
        m_blocks->setAlignment(m_jobsChip, Qt::AlignLeft);
    } else if (m_blocks->indexOf(m_jobsChip) != m_blocks->count() - 2) {
        m_blocks->removeWidget(m_jobsChip);   // it stays the last thing in the chat
        addBlock(m_jobsChip);
        m_blocks->setAlignment(m_jobsChip, Qt::AlignLeft);
    }
    QStringList bits;
    for (const QJsonValue &w : m_jobs["workers"].toArray())   // by the name the panel shows it under
        if (w["name"].toString() == who && !w["label"].toString().isEmpty())
            who = w["label"].toString();
    if (running == 1)
        bits << QStringLiteral("%1 is working on a task · %2").arg(who, seconds(longest));
    else if (running)
        bits << QStringLiteral("%1 worker jobs running · the longest %2").arg(running).arg(seconds(longest));
    if (queued)
        bits << (queued == 1 ? QStringLiteral("1 waiting") : QStringLiteral("%1 waiting").arg(queued));
    // The dot pulses with the seconds, so that the line looks alive.
    const bool on = (QDateTime::currentSecsSinceEpoch() % 2) == 0;
    m_jobsChip->setText(QStringLiteral("%1  %2").arg(on ? QStringLiteral("●") : QStringLiteral("○"),
                                                    bits.join(QStringLiteral(" · "))));
}

namespace {
QString seconds(double s) {
    const qint64 n = qMax<qint64>(0, qint64(s));
    return n < 120 ? QStringLiteral("%1 s").arg(n) : QStringLiteral("%1 min %2 s").arg(n / 60).arg(n % 60);
}

void clearList(QVBoxLayout *list) {
    while (QLayoutItem *item = list->takeAt(0)) {
        delete item->widget();
        delete item;
    }
}

QLabel *subtleLine(const QString &text) {
    auto *l = new QLabel(text);
    l->setObjectName("subtle");
    l->setWordWrap(true);
    return l;
}

QLabel *heading(const QString &text) {
    auto *l = new QLabel(text.toUpper());
    l->setObjectName("workTitle");
    l->setContentsMargins(0, 6, 0, 0);
    return l;
}
} // namespace

void ChatPage::drawUsage() {
    clearList(m_usageRows);
    const QLocale locale;
    auto line = [this](const QString &label, const QString &detail, int percentUsed = -1) {
        auto *row = new QWidget;
        row->setObjectName("usageRow");
        auto *v = new QVBoxLayout(row);
        v->setContentsMargins(0, 0, 0, 2);
        v->setSpacing(2);
        auto *text = new QLabel(QStringLiteral("%1 <span style='color:%2'>%3</span>")
                                    .arg(label.toHtmlEscaped(), style::subtleColor(), detail.toHtmlEscaped()));
        text->setWordWrap(true);
        v->addWidget(text);
        if (percentUsed >= 0) {
            auto *bar = new QProgressBar;
            bar->setObjectName("usageBar");
            bar->setRange(0, 100);
            bar->setValue(qBound(0, percentUsed, 100));
            bar->setTextVisible(false);
            bar->setFixedHeight(6);
            v->addWidget(bar);
        }
        m_usageRows->addWidget(row);
    };
    auto ago = [](qint64 at) {
        const qint64 s = QDateTime::currentSecsSinceEpoch() - at;
        return s < 90 ? QStringLiteral("just now") : s < 5400 ? QStringLiteral("%1 min ago").arg(s / 60)
                                                              : QStringLiteral("%1 h ago").arg(s / 3600);
    };
    bool any = false;

    // The Claude plan: Claude Code reports its 5-hour and 7-day windows after each reply.
    const bool claudeUsed = m_config.backend == LaunchConfig::Backend::ClaudeCode ||
                            std::any_of(m_config.workers.cbegin(), m_config.workers.cend(), [](const WorkerChoice &w) {
                                const ProviderConfig *p = settings::findProvider(w.provider);
                                return p && p->isClaudeCode();
                            });
    const QJsonObject plan = QJsonDocument::fromJson(QSettings().value("usage/claudePlan").toByteArray()).object();
    if (claudeUsed && !plan.isEmpty()) {
        any = true;
        auto *head = new QLabel(QStringLiteral("Claude plan <span style='color:%1'>· %2</span>")
                                    .arg(style::subtleColor(), ago(QSettings().value("usage/claudePlanAt").toLongLong())));
        m_usageRows->addWidget(head);
        const QJsonObject windows = plan["windows"].toObject();
        const std::pair<const char *, const char *> names[] = {{"five_hour", "5-hour window"}, {"seven_day", "7-day window"}};
        for (const auto &[key, name] : names) {
            const QJsonObject w = windows[QLatin1String(key)].toObject();
            if (w.isEmpty())
                continue;
            const int used = qRound(w["used"].toDouble() * 100);
            const QDateTime resets = QDateTime::fromSecsSinceEpoch(w["resets_at"].toInteger());
            const QString when = resets.date() == QDate::currentDate() ? locale.toString(resets.time(), QLocale::ShortFormat)
                                                                       : locale.toString(resets, QStringLiteral("ddd h:mm ap"));
            line(QString::fromLatin1(name), QStringLiteral("%1% used · resets %2").arg(used).arg(when), used);
        }
        if (plan["status"].toString() == "rejected")
            line("Limit reached", "Claude Code waits until the window resets");
    } else if (claudeUsed) {
        any = true;
        line("Claude plan", "shown after Claude's first reply");
    }

    // The ChatGPT plan, for Codex: its windows as Codex recorded them after its last reply.
    const bool codexUsed = m_config.backend == LaunchConfig::Backend::Codex ||
                           std::any_of(m_config.workers.cbegin(), m_config.workers.cend(), [](const WorkerChoice &w) {
                               const ProviderConfig *p = settings::findProvider(w.provider);
                               return p && p->isCodex();
                           });
    const QJsonObject cplan = QJsonDocument::fromJson(QSettings().value("usage/codexPlan").toByteArray()).object();
    if (codexUsed && !cplan.isEmpty()) {
        any = true;
        const QString planName = cplan["plan"].toString();
        m_usageRows->addWidget(new QLabel(QStringLiteral("ChatGPT plan%1 <span style='color:%2'>· %3</span>")
                                              .arg(planName.isEmpty() ? QString() : QStringLiteral(" (%1)").arg(planName.toHtmlEscaped()),
                                                   style::subtleColor(), ago(QSettings().value("usage/codexPlanAt").toLongLong()))));
        const QJsonObject windows = cplan["windows"].toObject();
        for (const char *key : {"primary", "secondary"}) {
            const QJsonObject w = windows[QLatin1String(key)].toObject();
            if (w.isEmpty())
                continue;
            const int minutes = w["minutes"].toInt();
            const QString span = minutes >= 1440 ? QStringLiteral("%1-day window").arg(minutes / 1440)
                               : minutes >= 60   ? QStringLiteral("%1-hour window").arg(minutes / 60)
                                                 : QStringLiteral("%1-minute window").arg(minutes);
            const int used = qRound(w["used"].toDouble() * 100);
            const QDateTime resets = QDateTime::fromSecsSinceEpoch(w["resets_at"].toInteger());
            const QString when = resets.date() == QDate::currentDate() ? locale.toString(resets.time(), QLocale::ShortFormat)
                                                                       : locale.toString(resets, QStringLiteral("MMM d, h:mm ap"));
            line(span, QStringLiteral("%1% used · resets %2").arg(used).arg(when), used);
        }
        if (!cplan["reached"].toString().isEmpty())
            line("Limit reached", "Codex waits until the window resets");
    } else if (codexUsed) {
        any = true;
        line("ChatGPT plan", "shown after Codex's first reply");
    }

    // An API provider: its rate limits, from the headers of its last reply.
    const ProviderConfig provider = commands::providerFor(m_config);
    if (provider.isApi() && m_apiLimits.contains(provider.id)) {
        any = true;
        const QJsonObject h = m_apiLimits.value(provider.id);
        m_usageRows->addWidget(new QLabel(QStringLiteral("%1 <span style='color:%2'>· %3</span>")
                                              .arg(provider.name.toHtmlEscaped(), style::subtleColor(),
                                                   ago(m_apiLimitsAt.value(provider.id)))));
        auto limit = [&](const QString &what, const QString &prefix) {
            for (const QString &p : {QStringLiteral("x-ratelimit-"), QStringLiteral("anthropic-ratelimit-")}) {
                const QString lim = h[p + "limit-" + prefix].toString(h[p + prefix + "-limit"].toString());
                const QString left = h[p + "remaining-" + prefix].toString(h[p + prefix + "-remaining"].toString());
                const QString reset = h[p + "reset-" + prefix].toString(h[p + prefix + "-reset"].toString());
                if (lim.isEmpty() || left.isEmpty())
                    continue;
                const double l = lim.toDouble(), r = left.toDouble();
                QString detail = QStringLiteral("%1 of %2 left").arg(locale.toString(qint64(r)), locale.toString(qint64(l)));
                if (!reset.isEmpty())
                    detail += QStringLiteral(" · resets %1").arg(reset.contains('T') ? reset : QStringLiteral("in ") + reset);
                line(what, detail, l > 0 ? qRound((l - r) * 100 / l) : -1);
                return;
            }
        };
        limit("Requests", "requests");
        limit("Tokens", "tokens");
        limit("Input tokens", "input-tokens");
        limit("Output tokens", "output-tokens");
    }

    if (m_tokensIn || m_tokensOut) {
        any = true;
        line("This chat", QStringLiteral("%1 tokens in · %2 out, since it was opened")
                              .arg(locale.toString(m_tokensIn), locale.toString(m_tokensOut)));
    }
    if (!any)
        m_usageRows->addWidget(subtleLine("Limits and token counts show here after the first reply."));
}

void ChatPage::drawActive() {
    clearList(m_activeList);
    m_activeList->addWidget(heading("Reply"));
    if (m_turnActive && !m_turns.isEmpty()) {
        const WorkTurn &t = m_turns.last();
        QStringList bits;
        if (t.steps)
            bits << (t.steps == 1 ? QStringLiteral("1 tool call") : QStringLiteral("%1 tool calls").arg(t.steps));
        if (t.reasoned)
            bits << QStringLiteral("reasoning");
        if (t.clock.isValid())
            bits << seconds(t.clock.elapsed() / 1000.0);
        auto *now = new QLabel(QStringLiteral("<b>%1</b><br><span style='color:%2'>%3</span>")
                                   .arg(t.prompt.left(200).toHtmlEscaped(), style::subtleColor(),
                                        bits.isEmpty() ? QStringLiteral("starting…") : bits.join(QStringLiteral(" · "))));
        now->setObjectName("jobCard");
        now->setWordWrap(true);
        m_activeList->addWidget(now);
        if (!m_workInline) {
            auto *open = new QToolButton;
            open->setObjectName("showMore");
            open->setText("Show its work");
            connect(open, &QToolButton::clicked, this, [this] { showWork(int(m_turns.size()) - 1); });
            m_activeList->addWidget(open, 0, Qt::AlignLeft);
        }
    } else {
        m_activeList->addWidget(subtleLine(m_turnActive ? QStringLiteral("Starting…") : QStringLiteral("No reply is being written.")));
    }
    m_activeList->addWidget(heading("Worker jobs"));
    int shown = 0;
    for (const QJsonValue &v : m_jobs["jobs"].toArray()) {
        const QJsonObject j = v.toObject();
        if (j["state"] == "running" || j["state"] == "queued") {
            m_activeList->addWidget(jobCard(j, true));
            ++shown;
        }
    }
    if (!shown)
        m_activeList->addWidget(subtleLine(m_config.workers.isEmpty() ? QStringLiteral("This chat has no workers (add some on the Chat tab).")
                                                                    : QStringLiteral("None running or waiting.")));
    m_activeList->addStretch(1);
}

void ChatPage::drawWorkers() {
    clearList(m_workersList);
    QJsonArray workers = m_jobs["workers"].toArray();
    if (workers.isEmpty())                       // the delegate server has not started yet
        for (const WorkerChoice &w : m_config.workers)
            workers.append(QJsonObject{{"name", w.model.section('/', -1)}, {"label", w.model}});
    if (workers.isEmpty()) {
        m_workersList->addWidget(subtleLine("This chat has no workers. Add some on the Chat tab."));
        m_workersList->addStretch(1);
        return;
    }
    const QJsonArray jobs = m_jobs["jobs"].toArray();
    for (const QJsonValue &wv : workers) {
        const QJsonObject w = wv.toObject();
        const QString name = w["name"].toString();
        QList<QJsonObject> mine;
        QHash<QString, int> counts;
        for (const QJsonValue &jv : jobs)
            if (jv.toObject()["worker"].toString() == name) {
                mine.prepend(jv.toObject());     // newest first
                ++counts[jv.toObject()["state"].toString()];
            }
        QStringList tally;
        for (const char *st : {"running", "queued", "done", "failed", "cancelled"})
            if (counts.value(QLatin1String(st)))
                tally << QStringLiteral("%1 %2").arg(counts.value(QLatin1String(st))).arg(QLatin1String(st));
        auto *head = new QLabel(QStringLiteral("<b>%1</b><br><span style='color:%2'>%3</span>")
                                    .arg(w["label"].toString(name).toHtmlEscaped(), style::subtleColor(),
                                         (w["hint"].toString().isEmpty() ? QString() : w["hint"].toString().toHtmlEscaped() + "<br>") +
                                             (tally.isEmpty() ? QStringLiteral("no jobs yet") : tally.join(QStringLiteral(" · ")))));
        head->setObjectName("workerCard");
        head->setWordWrap(true);
        m_workersList->addWidget(head);
        for (const QJsonObject &j : std::as_const(mine))
            m_workersList->addWidget(jobCard(j, false));
    }
    m_workersList->addStretch(1);
}

void ChatPage::appendAnswer(const QString &text) {
    closeThinking();                         // answer text means the reasoning is over
    if (!m_answer) {
        m_answer = new ChatMessageView;
        m_answerText.clear();
        m_answerClock.start();
        addBlock(m_answer);
        m_turnTexts.append(m_answer);   // until a tool call shows it was the model working
    }
    m_answerText += text;
    if (!m_renderTimer.isActive())
        m_renderTimer.start();
}

void ChatPage::appendThinking(const QString &text) {
    if (!m_thinking) {
        closeAnswer();                       // reasoning after some answer text starts a new block
        m_thinking = new ChatThinkingBlock;
        addWork(m_thinking);
        if (!m_turns.isEmpty()) {
            m_turns.last().reasoned = true;
            updateChip(int(m_turns.size()) - 1);
        }
    }
    m_thinking->append(text);
    if (!m_renderTimer.isActive())
        m_renderTimer.start();
}

void ChatPage::closeAnswer() {
    if (!m_answer)
        return;
    if (!m_answerText.trimmed().isEmpty())
        m_lastAnswer = m_answerText;
    render();
    m_answer = nullptr;
    m_answerText.clear();
}

void ChatPage::closeThinking() {
    if (!m_thinking)
        return;
    m_thinking->finish();
    m_thinking = nullptr;
}

void ChatPage::render() {
    if (m_answer)
        m_answer->showMarkdown(m_answerText);
    if (m_thinking)
        m_thinking->render();
}

// ---- the code runner's approvals ----------------------------------------------
//
// python/mcp_sandbox.py writes each run it wants to make to the chat's
// approvals folder and waits; the answer is written next to it. See there.

namespace {

// The runner's name for a language (python/sandbox.py ALIASES).
QString sandboxLanguage(const QString &language) {
    const QString l = language.trimmed().toLower();
    if (l == "py" || l == "python3") return QStringLiteral("python");
    if (l == "js" || l == "node")    return QStringLiteral("javascript");
    if (l == "shell")                return QStringLiteral("bash");
    return l;
}

const char *languageName(const QString &lang) {
    if (lang == "python")     return "Python";
    if (lang == "javascript") return "JavaScript";
    if (lang == "bash")       return "a bash script";
    if (lang == "sh")         return "a shell script";
    if (lang == "zsh")        return "a zsh script";
    if (lang == "ruby")       return "Ruby";
    if (lang == "perl")       return "Perl";
    if (lang == "install")    return "Install tools";
    if (lang == "shell")      return "Shell";
    if (lang == "job")        return "Background job";
    if (lang == "app")        return "GUI program";
    return nullptr;
}

QString homeShort(const QString &path) {
    const QString home = QDir::homePath();
    return path.startsWith(home + '/') ? QStringLiteral("~") + path.mid(home.size()) : path;
}

bool processAlive(qint64 pid) {
    return pid > 0 && (::kill(pid_t(pid), 0) == 0 || errno == EPERM);
}

} // namespace

void ChatPage::drawRunCode() {
    const bool on = m_config.runCode && !m_messagesPath.isEmpty();
    const commands::CodeRunnerPaths p = commands::codeRunnerPaths(m_messagesPath);
    const QJsonObject mode = on ? allowMode() : QJsonObject();
    const QString how = mode.value("mode").toString();
    QString granted;
    if (how == QLatin1String("like")) {
        const QJsonObject g = mode.value("granted").toObject();
        QStringList what;
        if (g.value("network").toBool())
            what << QStringLiteral("the network");
        else if (!g.value("hosts").toArray().isEmpty()) {
            QStringList hosts;
            for (const QJsonValue &v : g.value("hosts").toArray())
                hosts << v.toString();
            what << QStringLiteral("the network to ") + hosts.join(QStringLiteral(", "));
        }
        if (g.value("root").toBool())
            what << QStringLiteral("root");
        for (const QJsonValue &v : g.value("powers").toArray())
            what << v.toString();
        granted = what.isEmpty() ? QStringLiteral("no network, as you, no special powers")
                                 : QStringLiteral("at most: ") + what.join(QStringLiteral(", "));
    }
    m_runCodeNote->setText(
        !on ? QStringLiteral("Off: the model can't run code in this chat.")
        : how == QLatin1String("danger")
            ? QStringLiteral("⚠ Danger mode :P: every run goes ahead without asking, whatever it asks for, one of "
                             "your folders and root in Docker included. Runs still happen in the sandbox and show "
                             "on the Runs tab. Ask again turns it off.")
        : how == QLatin1String("all")
            ? QStringLiteral("Allow all: runs go ahead without asking, whatever they ask for. One of your folders, "
                             "or root in Docker, still asks.")
        : how == QLatin1String("like")
            ? QStringLiteral("Runs like the ones you allowed for this chat go ahead without asking (%1). "
                             "Anything more, one of your folders, or root in Docker, still asks.").arg(granted)
            : QStringLiteral("Each run asks you first, on the Runs tab, showing what it asks for. By default: no "
                             "network, as you with no special powers, writes only to this chat's workspace."));
    m_askAgain->setVisible(on && (how == QLatin1String("like") || how == QLatin1String("all") ||
                                  how == QLatin1String("danger")));
    m_allowAll->setVisible(on && how != QLatin1String("all") && how != QLatin1String("danger"));
    m_danger->setVisible(on && how != QLatin1String("danger"));
    m_dangerBadge->setVisible(on && how == QLatin1String("danger"));
    m_openWorkspace->setVisible(on && QFileInfo(p.workspace).isDir());
    // The chat's system: the model chooses, or the one you set (sandbox_system.json).
    const QJsonArray systems = commands::sandboxSystems();
    QHash<QString, QString> systemNames;
    {
        QStringList want{QString(), QStringLiteral("standard")};
        for (const QJsonValue &v : systems)
            want << v.toObject().value("id").toString().toLower();
        QStringList have;
        for (int i = 0; i < m_system->count(); ++i)
            have << m_system->itemData(i).toString();
        if (have != want) {
            const QSignalBlocker block(m_system);
            m_system->clear();
            m_system->addItem(QStringLiteral("The model chooses"), QString());
            m_system->addItem(QStringLiteral("Standard: Debian with the language"), QStringLiteral("standard"));
            for (const QJsonValue &v : systems) {
                const QJsonObject o = v.toObject();
                m_system->addItem(o.value("name").toString(), o.value("id").toString().toLower());
                m_system->setItemData(m_system->count() - 1,
                                      o.value("image").toString() +
                                          (o.value("about").toString().isEmpty()
                                               ? QString() : QStringLiteral("\n") + o.value("about").toString()),
                                      Qt::ToolTipRole);
            }
        }
        for (const QJsonValue &v : systems)
            systemNames.insert(v.toObject().value("id").toString().toLower(), v.toObject().value("name").toString());
        // A system whose emulation is off (Settings → Sandbox) stays listed, greyed, saying so.
        if (auto *model = qobject_cast<QStandardItemModel *>(m_system->model()))
            for (const QJsonValue &v : systems) {
                const QJsonObject o = v.toObject();
                const int i = m_system->findData(o.value("id").toString().toLower());
                QStandardItem *item = model->item(i);
                if (!item)
                    continue;
                const bool off = !contrib::switchesOff(contrib::systemSwitches(o)).isEmpty();
                item->setEnabled(!off);
                item->setText(o.value("name").toString() + (off ? QStringLiteral(" (off in Settings → Sandbox)")
                                                                : QString()));
            }
        QString chosen;
        QFile sf(p.systemFile);
        if (on && sf.open(QIODevice::ReadOnly))
            chosen = QJsonDocument::fromJson(sf.readAll()).object().value("system").toString();
        const QSignalBlocker block(m_system);
        m_system->setCurrentIndex(qMax(0, m_system->findData(chosen)));
    }
    m_system->setVisible(on);
    m_systemLabel->setVisible(on);
    // The chat's box: what was installed in it, and what it takes on disk (its layers are sparse).
    QStringList installed;
    qint64 used = 0;
    if (on && QFileInfo(p.box).isDir()) {
        QFile f(p.box + "/installed.json");
        if (f.open(QIODevice::ReadOnly))
            for (const QJsonValue &v : QJsonDocument::fromJson(f.readAll()).array()) {
                const QJsonObject o = v.toObject();
                const QString sys = o.value("system").toString();
                const bool intel = o.value("arch").toString() == QLatin1String("x86_64");
                QString where = sys.isEmpty() ? QString() : systemNames.value(sys, sys);
                if (intel && !where.contains(QLatin1String("Intel")))
                    where += where.isEmpty() ? QStringLiteral("Intel") : QStringLiteral(", Intel");
                for (const QJsonValue &pk : o.value("packages").toArray()) {
                    const QString item = where.isEmpty() ? pk.toString()
                                                         : QStringLiteral("%1 (%2)").arg(pk.toString(), where);
                    if (!installed.contains(item))
                        installed << item;
                }
            }
        for (const QFileInfo &fi : QDir(p.box).entryInfoList(QDir::Files)) {
            struct stat st;
            if (::stat(QFile::encodeName(fi.absoluteFilePath()).constData(), &st) == 0)
                used += qint64(st.st_blocks) * 512;
        }
    }
    const bool hasBox = on && (!installed.isEmpty() || used > 0);
    m_boxLine->setVisible(hasBox);
    m_resetBox->setVisible(hasBox);
    if (hasBox)
        m_boxLine->setText(QStringLiteral("Box: %1 · %2 MB")
                               .arg(installed.isEmpty() ? QStringLiteral("changes from earlier runs")
                                                        : installed.join(QStringLiteral(", ")))
                               .arg(qMax<qint64>(1, used / 1000000)));
    // Which sandbox the runs use (Settings → Sandbox), and whether Docker is up.
    const QString pref = settings::current().sandbox;
    const QString vm = commands::vmState();
    const bool vmFirst = vm == QLatin1String("ready") && (pref == QLatin1String("auto") || pref == QLatin1String("apple"));
    static const QStringList ownSandboxes{"auto", "apple", "docker", "seatbelt"};
    const bool pluginSandbox = !ownSandboxes.contains(pref);    // a plugin's (Settings → Sandbox)
    if (on && !vmFirst && !pluginSandbox && pref != QLatin1String("seatbelt") && pref != QLatin1String("apple"))
        probeDocker();
    const QString sub = style::subtleColor();
    QString line;
    bool offerStart = false;
    const bool settingUp = m_vmSetup && m_vmSetup->state() != QProcess::NotRunning;
    const bool offerVm = on && vm == QLatin1String("not set up") &&
                         (pref == QLatin1String("auto") || pref == QLatin1String("apple"));
    m_setUpVm->setVisible(offerVm && !settingUp);
    if (offerVm) {
        const double mb = commands::vmKernel().value("size").toDouble() / 1048576.0;
        m_setUpVm->setText(QStringLiteral("Set up Apple containers (%1 MB, once)").arg(qRound(mb)));
        m_setUpVm->setToolTip("Downloads the Linux kernel that Apple containers boot (once, checked against its "
                              "checksum). Each language's image is fetched the first time it is used, about "
                              "30-50 MB each.");
    }
    if (!offerVm && !settingUp) {
        m_vmFromKata->hide();
        if (!m_vmNote->text().startsWith(QLatin1String("✕")))
            m_vmNote->hide();
    }
    if (!on) {
        line.clear();
    } else if (pluginSandbox) {
        const QList<contrib::Backend> backends = contrib::sandboxBackends();
        const auto b = std::find_if(backends.cbegin(), backends.cend(),
                                    [&](const contrib::Backend &x) { return x.c.id == pref; });
        if (b != backends.cend() && b->passed)
            line = QStringLiteral("Sandbox: <b>%1</b> <span style='color:%2'>(from the %3 plugin; %4 isolation)</span>")
                       .arg(b->c.json.value("title").toString(pref).toHtmlEscaped(), sub, b->plugin.m.name.toHtmlEscaped(),
                            b->c.json.value("isolation").toString());
        else
            line = QStringLiteral("Sandbox: <b>%1</b>, a plugin's, can't be used now (%2): runs are refused. Choose "
                                  "another in Settings → Sandbox.")
                       .arg(pref.toHtmlEscaped(), b == backends.cend() ? QStringLiteral("its plugin is off or gone")
                                                                       : QStringLiteral("it hasn't passed the checks"));
    } else if (vmFirst) {
        line = QStringLiteral("Sandbox: <b>Apple container</b> <span style='color:%1'>(a small Linux VM of its "
                              "own for each run; zsh in Seatbelt)</span>").arg(sub);
    } else if (pref == QLatin1String("apple")) {
        line = vm.isEmpty() ? QStringLiteral("Sandbox: <b>Apple containers only</b>, but this Mac can't run them "
                                             "(they need macOS 26 or later on Apple silicon): runs are refused.")
                            : QStringLiteral("Sandbox: <b>Apple containers only</b>, not set up yet: runs are "
                                             "refused until they are.");
    } else if (pref == QLatin1String("seatbelt")) {
        line = QStringLiteral("Sandbox: <b>macOS Seatbelt</b> <span style='color:%1'>(chosen in Settings)</span>").arg(sub);
    } else if (m_dockerState.isEmpty()) {
        line = QStringLiteral("<span style='color:%1'>Sandbox: looking for Docker…</span>").arg(sub);
    } else if (m_dockerState == QLatin1String("running")) {
        line = QStringLiteral("Sandbox: <b>Docker</b> <span style='color:%1'>(running: each run in a Linux "
                              "container; zsh in Seatbelt)</span>").arg(sub);
    } else if (pref == QLatin1String("docker")) {
        line = m_dockerState == QLatin1String("stopped")
                   ? QStringLiteral("Sandbox: <b>Docker only</b>, and Docker is not running: runs are refused "
                                    "until it is.")
                   : QStringLiteral("Sandbox: <b>Docker only</b>, but Docker is not installed: runs are refused. "
                                    "Choose Automatic in Settings.");
        offerStart = m_dockerState == QLatin1String("stopped");
    } else {
        line = m_dockerState == QLatin1String("stopped")
                   ? QStringLiteral("Sandbox: <b>macOS Seatbelt</b> <span style='color:%1'>(Docker is installed "
                                    "but not running)</span>").arg(sub)
                   : QStringLiteral("Sandbox: <b>macOS Seatbelt</b>");
        offerStart = m_dockerState == QLatin1String("stopped");
    }
    m_sandboxLine->setText(line);
    m_sandboxLine->setVisible(!line.isEmpty());
    m_startDocker->setVisible(offerStart || m_dockerWatch > 0);
    m_runsEmpty->setVisible(m_runs.isEmpty());
    m_runsEmpty->setText(on ? QStringLiteral("No runs yet. When the model runs code in the sandbox, it shows here "
                                             "first, for you to allow or deny, and then with its output.")
                            : QStringLiteral("Run code is off for this chat. Turn it on under Run code, on the Chat tab."));
}

ChatPage::Run *ChatPage::findRun(const QString &callId, const QString &approvalId) {
    // The newest first: a chat saved by an older Codex chat may use one id in several messages.
    for (auto it = m_runs.rbegin(); it != m_runs.rend(); ++it)
        if ((!callId.isEmpty() && it->callId == callId && !it->done) ||
            (!approvalId.isEmpty() && it->approvalId == approvalId))
            return &*it;
    return nullptr;
}

// A code block for a card, with a fence longer than any run of backticks in it.
static QString fenced(const QString &text, const QString &lang) {
    int fence = 3;
    static const QRegularExpression ticks(QStringLiteral("`{3,}"));
    for (auto m = ticks.globalMatch(text); m.hasNext();)
        fence = std::max(fence, int(m.next().capturedLength()) + 1);
    const QString bar(fence, QLatin1Char('`'));
    return bar + lang + '\n' + text + '\n' + bar;
}

// A code block that shows its first lines, and the rest on request.
static QWidget *foldedCode(const QString &text, const QString &lang, const char *name) {
    constexpr int kLines = 14;
    auto *box = new QWidget;
    auto *v = new QVBoxLayout(box);
    v->setContentsMargins(0, 0, 0, 0);
    v->setSpacing(0);
    const QStringList lines = text.split(QLatin1Char('\n'));
    const QString start = lines.mid(0, kLines).join(QLatin1Char('\n'));
    auto *view = new ChatMessageView;
    view->setObjectName(QLatin1String(name));
    view->showMarkdown(fenced(start, lang));
    v->addWidget(view);
    if (lines.size() > kLines) {
        auto *more = new QToolButton;
        more->setObjectName("showMore");
        more->setAutoRaise(true);
        more->setCheckable(true);
        const QString all = QStringLiteral("Show all %1 lines").arg(lines.size());
        more->setText(all);
        QObject::connect(more, &QToolButton::toggled, view, [view, more, start, text, lang, all](bool open) {
            view->showMarkdown(fenced(open ? text : start, lang));
            more->setText(open ? QStringLiteral("Show less") : all);
        });
        v->addWidget(more, 0, Qt::AlignLeft);
    }
    return box;
}

static QString accessLine(const QString &sandbox, bool network, const QString &folder, int timeout) {
    QStringList access;
    if (!sandbox.isEmpty())
        access << sandbox;
    if (!network)
        access << QStringLiteral("no network");
    if (folder.isEmpty())
        access << QStringLiteral("writes only to this chat's workspace");
    if (timeout > 0)
        access << QStringLiteral("stops after %1 s").arg(timeout);
    return access.join(QStringLiteral(" · "));
}

void ChatPage::resetBox() {
    if (m_messagesPath.isEmpty())
        return;
    const commands::CodeRunnerPaths p = commands::codeRunnerPaths(m_messagesPath);
    if (QMessageBox::question(this, "Reset this chat's box?",
                              QStringLiteral("%1\n\nThis deletes what was installed in this chat's box. Later runs "
                                             "start from the plain image again; the workspace's files stay.")
                                  .arg(m_boxLine->text())) != QMessageBox::Yes)
        return;
    // Docker keeps a box as images of its own: remove those too.
    QFile f(p.box + "/docker_images.json");
    QStringList tags;
    if (f.open(QIODevice::ReadOnly))
        for (const QJsonValue &v : QJsonDocument::fromJson(f.readAll()).array())
            if (v.toString().startsWith(QLatin1String("aiconsole-box-")))
                tags << v.toString();
    f.close();
    if (!tags.isEmpty())
        if (const QString docker = commands::findDocker(); !docker.isEmpty())
            QProcess::startDetached(docker, QStringList{"rmi", "-f"} + tags);
    // The model is told: with your next message, and (should it be mid-reply) with its next run's result.
    QStringList had;
    {
        QFile inst(p.box + "/installed.json");
        if (inst.open(QIODevice::ReadOnly))
            for (const QJsonValue &v : QJsonDocument::fromJson(inst.readAll()).array())
                for (const QJsonValue &pk : v.toObject().value("packages").toArray())
                    if (!had.contains(pk.toString()))
                        had << pk.toString();
    }
    QDir(p.box).removeRecursively();
    {
        QSaveFile marker(QFileInfo(p.box).absolutePath() + "/box_reset.json");
        if (marker.open(QIODevice::WriteOnly)) {
            marker.write(QJsonDocument(QJsonObject{{"when", QDateTime::currentDateTime().toString(Qt::ISODate)},
                                                   {"had", QJsonArray::fromStringList(had)}})
                             .toJson(QJsonDocument::Compact));
            marker.commit();
        }
    }
    m_pendingNotes << QStringLiteral("The user reset this chat's sandbox box at %1: what was installed in it%2 is "
                                     "gone, and runs start from the plain image again. Ask with install_tools if "
                                     "you need a tool again.")
                          .arg(QTime::currentTime().toString(QStringLiteral("HH:mm")),
                               had.isEmpty() ? QString() : QStringLiteral(" (%1)").arg(had.join(", ")));
    drawRunCode();
}

void ChatPage::setChatSystem(const QString &id) {
    if (m_messagesPath.isEmpty())
        return;
    const commands::CodeRunnerPaths p = commands::codeRunnerPaths(m_messagesPath);
    QString was;
    {
        QFile f(p.systemFile);
        if (f.open(QIODevice::ReadOnly))
            was = QJsonDocument::fromJson(f.readAll()).object().value("system").toString();
    }
    if (was == id)
        return;
    if (id.isEmpty()) {
        QFile::remove(p.systemFile);
    } else {
        QDir().mkpath(QFileInfo(p.systemFile).absolutePath());
        QSaveFile f(p.systemFile);
        if (f.open(QIODevice::WriteOnly)) {
            f.write(QJsonDocument(QJsonObject{{"system", id}}).toJson(QJsonDocument::Compact));
            f.commit();
        }
    }
    // The model is told with your next message (its runs are refused another system until then too).
    QString name = id;
    for (const QJsonValue &v : commands::sandboxSystems())
        if (v.toObject().value("id").toString().toLower() == id)
            name = QStringLiteral("%1 (%2)").arg(v.toObject().value("name").toString(),
                                                 v.toObject().value("image").toString());
    m_pendingNotes.removeIf([](const QString &n) { return n.startsWith(QLatin1String("The user set this chat's")); });
    m_pendingNotes << (id.isEmpty()
                           ? QStringLiteral("The user set this chat's sandbox system back to \"the model chooses\": "
                                            "runs use the standard image unless you name a `system`.")
                       : id == QLatin1String("standard")
                           ? QStringLiteral("The user set this chat's sandbox system to the standard images (Debian "
                                            "with the run's language): every run uses them; leave `system` out.")
                           : QStringLiteral("The user set this chat's sandbox system to %1: every run, shell, job "
                                            "and install uses it; leave `system` out. It starts small: install what "
                                            "a task needs (list_systems says how).").arg(name));
    drawRunCode();
}

void ChatPage::setRunOpen(Run &run, bool open) {
    run.body->setVisible(open);
    run.toggle->setText(open ? QStringLiteral("▾") : QStringLiteral("▸"));
    run.toggle->setToolTip(open ? QStringLiteral("Fold this run") : QStringLiteral("Show this run"));
    run.card->setProperty("folded", !open);
}

// A new prompt: the runs so far fold away, but not one you opened yourself,
// nor one that waits for your answer.
void ChatPage::foldEarlierRuns() {
    for (Run &r : m_runs)
        if (!r.waiting && !r.userOpened)
            setRunOpen(r, false);
}

ChatPage::Run &ChatPage::newRun(const QJsonObject &args, const QString &who) {
    Run run;
    const bool install = args.value("kind").toString() == QLatin1String("install");
    const bool app = args.value("kind").toString() == QLatin1String("app");
    const bool job = app || args.value("kind").toString() == QLatin1String("job");
    const bool shell = job || args.value("kind").toString() == QLatin1String("shell");
    run.code = install ? installLine(args) : args.value("code").toString();
    const QString lang = install ? QStringLiteral("install")
                       : app     ? QStringLiteral("app")
                       : job     ? QStringLiteral("job")
                       : shell   ? QStringLiteral("shell")
                                 : sandboxLanguage(args.value("language").toString());
    auto *card = new QFrame;
    card->setObjectName("runCard");
    run.card = card;
    // The header (title, purpose, status) always shows; the body (what it asks
    // for, the code, the buttons, the output) folds away under the chevron.
    auto *outer = new QVBoxLayout(card);
    outer->setContentsMargins(12, 10, 12, 10);
    outer->setSpacing(6);
    auto *top = new QHBoxLayout;
    top->setContentsMargins(0, 0, 0, 0);
    top->setSpacing(6);
    run.toggle = new QToolButton;
    run.toggle->setObjectName("runToggle");
    run.toggle->setAutoRaise(true);
    run.toggle->setCursor(Qt::PointingHandCursor);
    run.toggle->setText(QStringLiteral("▾"));
    run.toggle->setToolTip(QStringLiteral("Fold this run"));
    connect(run.toggle, &QToolButton::clicked, this, [this, card] {
        for (Run &r : m_runs)
            if (r.card == card) {
                const bool open = r.body->isHidden();
                r.userOpened = open;          // opened by you: a new prompt leaves it open
                setRunOpen(r, open);
            }
    });
    top->addWidget(run.toggle, 0, Qt::AlignTop);
    const char *named = languageName(lang);
    auto *title = new QLabel(QStringLiteral("<b>%1</b>%2")
                                 .arg(named ? QString::fromLatin1(named) : lang.toHtmlEscaped(),
                                      who.isEmpty() ? QString()
                                                    : QStringLiteral(" <span style='color:%1'>· %2</span>")
                                                          .arg(style::subtleColor(), who.toHtmlEscaped())));
    title->setObjectName("runTitle");
    title->setWordWrap(true);
    top->addWidget(title, 1);
    run.status = new QLabel(QStringLiteral("Starting…"));
    run.status->setObjectName("runStatus");
    top->addWidget(run.status, 0, Qt::AlignTop);
    outer->addLayout(top);
    if (const QString purpose = args.value("purpose").toString(); !purpose.isEmpty()) {
        auto *why = new QLabel(purpose);
        why->setObjectName("runPurpose");
        why->setTextFormat(Qt::PlainText);
        why->setWordWrap(true);
        outer->addWidget(why);
    }
    run.body = new QWidget;
    run.body->setObjectName("runBody");
    run.layout = new QVBoxLayout(run.body);
    run.layout->setContentsMargins(0, 0, 0, 0);
    run.layout->setSpacing(6);
    outer->addWidget(run.body);
    const bool network = args.value("network").toBool();
    const QString folder = args.value("folder").toString();
    const int timeout = args.value("timeout_seconds").toInt(args.value("timeout").toInt(60));
    run.perms = new QWidget;
    auto *pv = new QVBoxLayout(run.perms);
    pv->setContentsMargins(0, 0, 0, 0);
    pv->setSpacing(4);
    run.access = new QLabel(accessLine(QString(), network, folder, timeout));
    run.access->setObjectName("subtle");
    run.access->setWordWrap(true);
    pv->addWidget(run.access);
    auto warn = [pv](const QString &text) {
        auto *w = new QLabel(text);
        w->setObjectName("approvalWarning");
        w->setWordWrap(true);
        pv->addWidget(w);
    };
    if (network)
        warn(QStringLiteral("⚠ It wants the network for this run: it could send data anywhere."));
    if (!folder.isEmpty())
        warn(QStringLiteral("⚠ It wants to read and change your folder %1.").arg(homeShort(folder)));
    if (args.value("root").toBool())
        warn(QStringLiteral("⚠ It wants to run as root in the box."));
    QStringList powers;
    for (const QJsonValue &v : args.value("powers").toArray())
        powers << v.toString();
    if (!powers.isEmpty())
        warn(QStringLiteral("⚠ It wants special powers: %1.").arg(powers.join(", ")));
    run.layout->addWidget(run.perms);
    QStringList files;
    const QJsonValue given = args.value("files");
    if (given.isObject())
        files = given.toObject().keys();
    else
        for (const QJsonValue &f : given.toArray())
            files << f.toString();
    if (!files.isEmpty()) {
        auto *also = new QLabel(QStringLiteral("Also puts in the workspace: %1").arg(files.join(", ")));
        also->setObjectName("subtle");
        also->setWordWrap(true);
        run.layout->addWidget(also);
    }
    QString code = run.code;
    if (args.value("code_cut").toBool())
        code += QStringLiteral("\n… (cut short here; the full program runs)");
    run.layout->addWidget(foldedCode(code, install ? QStringLiteral("sh") : shell ? QStringLiteral("bash") : lang,
                                     "runCode"));
    m_runsList->insertWidget(0, card);        // newest on top
    m_runs.append(run);
    drawRunCode();
    return m_runs.last();
}

void ChatPage::addRunApproval(Run &run, const QJsonObject &req) {
    const QString id = req.value("id").toString();
    run.approvalId = id;
    run.serverPid = req.value("pid").toInteger();
    run.waiting = true;
    run.card->setProperty("request", id);
    run.card->setObjectName("runCardWaiting");
    run.card->style()->unpolish(run.card);
    run.card->style()->polish(run.card);
    run.status->setText(QStringLiteral("Waiting for you"));
    setRunOpen(run, true);                    // it needs you: never folded while it waits
    run.request = req;
    const QJsonArray perms = req.value("permissions").toArray();
    if (perms.isEmpty()) {                    // (a server from before permissions were listed)
        run.access->setText(accessLine(req.value("sandbox").toString(), req.value("network").toBool(),
                                       req.value("folder").toString(), req.value("timeout").toInt()));
    } else {
        // Every thing it asks for, one line each: what's risky in bold with ⚠.
        auto *grid = new QWidget;
        grid->setObjectName("runPermissions");
        auto *g = new QGridLayout(grid);
        g->setContentsMargins(0, 2, 0, 2);
        g->setHorizontalSpacing(10);
        g->setVerticalSpacing(3);
        int row = 0;
        QString previous;
        for (const QJsonValue &v : perms) {
            const QJsonObject line = v.toObject();
            const bool risky = line.value("warn").toBool();
            // Several lines under one heading (one per power): the heading once.
            const QString heading = line.value("label").toString();
            auto *label = new QLabel(heading == previous ? QString() : heading);
            previous = heading;
            label->setObjectName("subtle");
            auto *value = new QLabel((risky ? QStringLiteral("⚠ ") : QString()) + line.value("value").toString());
            value->setObjectName(risky ? "approvalWarning" : "permissionValue");
            value->setProperty("permission", line.value("label").toString());
            value->setWordWrap(true);
            value->setTextFormat(Qt::PlainText);
            g->addWidget(label, row, 0, Qt::AlignTop);
            g->addWidget(value, row, 1);
            ++row;
        }
        g->setColumnStretch(1, 1);
        // Instead of the guess made from the tool call: the server's own list.
        auto *pv = static_cast<QVBoxLayout *>(run.perms->layout());
        while (QLayoutItem *item = pv->takeAt(0)) {
            if (QWidget *w = item->widget(); w && w != run.access)
                w->deleteLater();
            delete item;
        }
        run.access->hide();
        pv->addWidget(run.access);
        pv->addWidget(grid);
    }
    auto *buttons = new QWidget;
    buttons->setObjectName("approvalButtons");
    // Two rows, so the card fits the panel: this run (Allow once, Deny), then the
    // chat's runs from now on (Always for this chat, Allow all).
    auto *rows = new QVBoxLayout(buttons);
    rows->setContentsMargins(0, 2, 0, 0);
    rows->setSpacing(6);
    auto *h = new QHBoxLayout;
    auto *later = new QHBoxLayout;
    rows->addLayout(h);
    rows->addLayout(later);
    auto *once = new QPushButton("Allow once");
    once->setObjectName("approveOnce");
    once->setDefault(true);
    connect(once, &QPushButton::clicked, this, [this, id] { answerApproval(id, true, Grant::Once); });
    h->addWidget(once);
    if (req.value("can_always").toBool()) {
        auto *always = new QPushButton("Always for this chat");
        always->setObjectName("approveAlways");
        QStringList asked;
        if (req.value("network").toBool())
            asked << QStringLiteral("the network");
        if (req.value("root").toBool())
            asked << QStringLiteral("root");
        for (const QJsonValue &v : req.value("powers").toArray())
            asked << v.toString();
        always->setToolTip(asked.isEmpty()
                               ? QStringLiteral("Let this chat's runs that ask for no more than this one (no network, "
                                                "as you, no special powers) go ahead without asking. Ask again, on "
                                                "the Chat tab, undoes it.")
                               : QStringLiteral("Let this chat's runs that ask for no more than this one (%1) go "
                                                "ahead without asking. Ask again, on the Chat tab, undoes it.")
                                     .arg(asked.join(", ")));
        connect(always, &QPushButton::clicked, this, [this, id] { answerApproval(id, true, Grant::LikeThis); });
        later->addWidget(always);
        auto *all = new QPushButton("Allow all");
        all->setObjectName("approveAll");
        all->setToolTip("Let every run of this chat go ahead without asking, whatever it asks for. One of your "
                        "folders, or root in Docker, still asks. Ask again, on the Chat tab, undoes it.");
        connect(all, &QPushButton::clicked, this, [this, id] { answerApproval(id, true, Grant::All); });
        later->addWidget(all);
        later->addStretch(1);
    }
    {
        auto *danger = new QPushButton("danger mode :P");
        danger->setObjectName("approveDanger");
        danger->setFlat(true);
        danger->setToolTip("Allow this run, and let every run of this chat go ahead without asking, even one that "
                           "wants one of your folders or root in Docker");
        connect(danger, &QPushButton::clicked, this, [this, id] { answerApproval(id, true, Grant::Danger); });
        later->addWidget(danger);
    }
    auto *deny = new QPushButton("Deny");
    deny->setObjectName("approveDeny");
    connect(deny, &QPushButton::clicked, this, [this, id] { answerApproval(id, false, Grant::Once); });
    h->addWidget(deny);
    h->addStretch(1);
    run.buttons = buttons;
    if (req.value("kind").toString() == QLatin1String("install")) {
        auto *exact = new QLabel(QStringLiteral("It runs, as root, in this chat's box: ") + req.value("code").toString());
        exact->setObjectName("installCommand");
        exact->setTextFormat(Qt::PlainText);
        exact->setWordWrap(true);
        exact->setTextInteractionFlags(Qt::TextSelectableByMouse);
        run.perms->layout()->addWidget(exact);
    }
    if (const QString why = req.value("always_asks").toString(); !why.isEmpty()) {
        auto *note = new QLabel(QStringLiteral("Runs like this one always ask: %1.").arg(why));
        note->setObjectName("alwaysAsks");
        note->setWordWrap(true);
        run.perms->layout()->addWidget(note);
    }
    run.layout->addWidget(buttons);
    run.state = new QLabel;
    run.state->setObjectName("approvalState");
    run.state->hide();
    run.layout->addWidget(run.state);
}

// The runner's report (python/sandbox.py report()): a line naming the sandbox,
// a status line, then the output. Or "NOT RUN: why".
void ChatPage::addRunResult(Run &run, const QString &result) {
    run.done = true;
    {
        static const QRegularExpression exitRe(QStringLiteral("exit code (-?\\d+)"));
        const QRegularExpressionMatch m = exitRe.match(result);
        PluginHost::instance().event("run.finished", chatId(),
                                     QJsonObject{{"language", run.request["language"].toString()},
                                                 {"purpose", run.request["purpose"].toString()},
                                                 {"exit_code", m.hasMatch() ? QJsonValue(m.captured(1).toInt()) : QJsonValue()},
                                                 {"report", result.left(64 * 1024)}});
    }
    QStringList lines = result.split(QLatin1Char('\n'));
    // The runner's notes for the model (the box was reset): on the card too, above the rest.
    while (!lines.isEmpty() && lines.first().startsWith(QLatin1String("NOTE: "))) {
        auto *note = new QLabel(lines.takeFirst().mid(6));
        note->setObjectName("runNote");
        note->setTextFormat(Qt::PlainText);
        note->setWordWrap(true);
        run.layout->insertWidget(run.layout->indexOf(run.perms) + 1, note);
    }
    QString head = lines.isEmpty() ? QString() : lines.takeFirst();
    if (head.startsWith(QLatin1String("sandbox: "))) {
        // "Apple container · python:3.13-slim (no network, writes only to its workspace) · allowed once":
        // what the run actually ran with, and how it was allowed.
        auto *with = new QLabel(QStringLiteral("Ran with: ") + head.mid(9));
        with->setObjectName("ranWith");
        with->setTextFormat(Qt::PlainText);
        with->setWordWrap(true);
        run.layout->insertWidget(run.layout->indexOf(run.perms) + 1, with);
        if (run.request.isEmpty())
            run.access->hide();               // no card asked: drop the guess from the tool call
    }
    QString status;
    if (!lines.isEmpty() && lines.first().startsWith(QLatin1String("NOT RUN: "))) {
        status = QStringLiteral("Not run");
        run.access->setText(run.access->text() + QStringLiteral(" · ") + lines.first().mid(9));
        lines.clear();
    } else if (!lines.isEmpty() && (lines.first().startsWith(QLatin1String("JOB STARTED: ")) ||
                                    lines.first().startsWith(QLatin1String("APP STARTED: ")) ||
                                    lines.first().startsWith(QLatin1String("NOT STARTED: ")))) {
        if (lines.first().startsWith(QLatin1String("NOT STARTED: "))) {
            run.status->setText(QStringLiteral("Not started"));
            run.access->setText(run.access->text() + QStringLiteral(" · ") + lines.first().mid(13));
            run.access->show();
        } else if (run.jobId.isEmpty()) {     // (its report can come twice: the call's and the file's)
            // It runs on: its card follows it (refreshSandboxJobs), with a Stop button.
            run.jobId = lines.first().mid(13).section(QLatin1Char(','), 0, 0).trimmed();
            run.done = false;
            run.status->setText(QStringLiteral("Running in the background"));
            auto *stop = new QPushButton(QStringLiteral("Stop"));
            stop->setObjectName("stopSandboxJob");
            const QString jobsDir = commands::codeRunnerPaths(m_messagesPath).jobs, id = run.jobId;
            connect(stop, &QPushButton::clicked, this, [jobsDir, id, stop] {
                QFile f(jobsDir + '/' + id + ".stop");
                f.open(QIODevice::WriteOnly);
                stop->setEnabled(false);
                stop->setText(QStringLiteral("Stopping…"));
            });
            run.jobStop = stop;
            run.layout->addWidget(stop, 0, Qt::AlignLeft);
            refreshSandboxJobs();
        }
        if (run.waiting)
            markApprovalGone(run.approvalId, QString());
        return;
    } else if (!lines.isEmpty() && lines.first().startsWith(QLatin1String("NOT INSTALLED"))) {
        status = QStringLiteral("Not installed");
        run.access->setText(run.access->text() + QStringLiteral(" · ") + lines.first().section(QStringLiteral(": "), 1));
        run.access->show();
        lines.clear();
    } else if (!lines.isEmpty()) {
        status = lines.takeFirst();               // "exit code 0 · 0.11 s", "stopped: time limit (60 s) · …"
        status[0] = status[0].toUpper();
    } else {
        status = QStringLiteral("Done");
    }
    run.status->setText(status);
    run.status->setProperty("failed", !status.startsWith(QLatin1String("Exit code 0")));
    run.status->style()->unpolish(run.status);
    run.status->style()->polish(run.status);
    if (run.waiting)
        markApprovalGone(run.approvalId, QString());
    // Only standard output: no need for its "--- stdout ---" heading.
    if (!lines.isEmpty() && lines.first() == QLatin1String("--- stdout ---") &&
        !lines.contains(QStringLiteral("--- stderr ---")))
        lines.removeFirst();
    const QString output = lines.join(QLatin1Char('\n')).trimmed();
    if (!output.isEmpty() && output != QLatin1String("(no output)"))
        run.layout->addWidget(foldedCode(output, QStringLiteral("output"), "runOutput"));
}

void ChatPage::checkApprovals() {
    if (!m_config.runCode || m_messagesPath.isEmpty())
        return;
    const QString dir = commands::codeRunnerPaths(m_messagesPath).approvals;
    QStringList waiting;
    bool arrived = false;
    for (const QString &name : QDir(dir).entryList({"*.json"}, QDir::Files, QDir::Name)) {
        if (name.endsWith(QLatin1String(".result.json"))) {
            // An approved run's report: on its card, even if the model stopped waiting for it.
            QFile rf(dir + '/' + name);
            const QString rid = name.chopped(12);
            if (rf.open(QIODevice::ReadOnly)) {
                const QString report = QJsonDocument::fromJson(rf.readAll()).object()["report"].toString();
                if (Run *r = findRun(QString(), rid); r && !r->done && r->jobId.isEmpty() && !report.isEmpty())
                    addRunResult(*r, report);
            }
            if (const Run *r = findRun(QString(), rid); !r || r->done || !r->jobId.isEmpty())
                rf.remove();
            continue;
        }
        if (name.endsWith(QLatin1String(".answer.json")))
            continue;
        const QString id = name.chopped(5);
        waiting << id;
        if (findRun(QString(), id))
            continue;
        QFile f(dir + '/' + name);
        if (!f.open(QIODevice::ReadOnly))
            continue;
        const QJsonObject req = QJsonDocument::fromJson(f.readAll()).object();
        if (req.isEmpty())
            continue;                         // still being written: next time
        if (!processAlive(req.value("pid").toInteger())) {
            f.remove();                       // its server is gone
            continue;
        }
        // The model's own run has a card already (from its tool call); a worker's run gets one now.
        Run *run = nullptr;
        const bool install = req.value("kind").toString() == QLatin1String("install");
        const QString code = install ? installLine(req) : req.value("code").toString();
        for (Run &r : m_runs)
            if (!r.done && r.approvalId.isEmpty() && !r.callId.isEmpty() &&
                (install ? r.code == code : r.code.startsWith(code)))
                run = &r;
        if (!run)
            run = &newRun(req, req.value("who").toString());
        addRunApproval(*run, req);
        arrived = true;
    }
    QStringList gone;
    for (const Run &r : std::as_const(m_runs))
        if (r.waiting && (!waiting.contains(r.approvalId) || !processAlive(r.serverPid)))
            gone << r.approvalId;
    for (const QString &id : gone) {
        const Run *r = findRun(QString(), id);
        const bool died = r && waiting.contains(id);
        QFile::remove(dir + '/' + id + ".json");          // its server is gone: nobody will read these
        QFile::remove(dir + '/' + id + ".answer.json");
        markApprovalGone(id, !died ? QStringLiteral("No longer waiting: the run was withdrawn or timed out.")
                             : r->callId.isEmpty() ? QStringLiteral("No longer waiting: the worker that asked has stopped.")
                                                   : QStringLiteral("No longer waiting: the model stopped waiting for it, "
                                                                    "so it was not run."));
    }
    if (arrived) {
        m_status->setText("waiting for you to approve a run…");
        m_workToggle->setChecked(true);       // it needs you: open the panel on it
        showPanel(RunsTab);
        if (QWidget *w = window(); w && !w->isActiveWindow())
            QApplication::alert(w);           // the Dock icon bounces
    }
    updateApprovalChip();
    drawRunCode();
}

// The run waiting for you, in the transcript too, where you can answer it: what it is for, what it
// asks for, the start of its code, and Allow once / Always for this chat / Deny. Its full card is on
// the Runs tab (Details). With several waiting, the oldest, and how many more.
void ChatPage::updateApprovalChip() {
    const Run *first = nullptr;
    int n = 0;
    for (const Run &r : std::as_const(m_runs))
        if (r.waiting) {
            ++n;
            if (!first)
                first = &r;
        }
    const auto drop = [this] {
        if (m_approvalChip)
            m_approvalChip->hide();
        if (m_approvalBox) {
            m_approvalBox->hide();
            m_approvalBox->deleteLater();
        }
        m_approvalBox = nullptr;
        m_approvalChip = nullptr;
        m_approvalCount = nullptr;
        m_approvalShown.clear();
    };
    if (!n) {
        drop();
        return;
    }
    const QString more = n > 1 ? QStringLiteral("%1 more wait on the Runs tab").arg(n - 1) : QString();
    if (m_approvalBox && m_approvalShown == first->approvalId) {
        m_approvalCount->setText(more);
        m_approvalCount->setVisible(!more.isEmpty());
        return;
    }
    drop();
    const QJsonObject req = first->request;
    const QString id = first->approvalId;
    const QString kind = req.value("kind").toString();
    const QString what = kind == QLatin1String("install") ? QStringLiteral("install tools")
                         : kind == QLatin1String("app")   ? QStringLiteral("start a GUI program")
                         : kind == QLatin1String("job")   ? QStringLiteral("start a background job")
                         : kind == QLatin1String("shell") ? QStringLiteral("run a shell command")
                                                          : QStringLiteral("run code");
    auto *box = new QFrame;
    box->setObjectName("approvalInChat");
    auto *v = new QVBoxLayout(box);
    v->setContentsMargins(12, 10, 12, 10);
    v->setSpacing(6);
    const QString who = req.value("who").toString();
    auto *head = new QLabel(QStringLiteral("⏳  %1 wants to %2").arg(who.isEmpty() ? QStringLiteral("The model") : who, what));
    head->setObjectName("approvalInChatTitle");
    head->setTextFormat(Qt::PlainText);
    v->addWidget(head);
    if (const QString purpose = req.value("purpose").toString(); !purpose.isEmpty()) {
        auto *why = new QLabel(purpose);
        why->setTextFormat(Qt::PlainText);
        why->setWordWrap(true);
        v->addWidget(why);
    }
    // What it asks for: the lines marked ⚠, and the network line whatever it says.
    QStringList asks;
    for (const QJsonValue &line : req.value("permissions").toArray()) {
        const QJsonObject l = line.toObject();
        if (l.value("warn").toBool() || l.value("label").toString() == QLatin1String("Network"))
            asks << (l.value("warn").toBool() ? QStringLiteral("⚠ ") : QString()) + l.value("label").toString() +
                        QStringLiteral(": ") + l.value("value").toString();
    }
    if (!asks.isEmpty()) {
        auto *a = new QLabel(asks.join(QLatin1Char('\n')));
        a->setObjectName("subtle");
        a->setTextFormat(Qt::PlainText);
        a->setWordWrap(true);
        v->addWidget(a);
    }
    QStringList code = req.value("code").toString().split(QLatin1Char('\n'));
    const bool cut = code.size() > 4;
    while (code.size() > 4)
        code.removeLast();
    if (!code.join(QString()).trimmed().isEmpty()) {
        auto *c = new QLabel(code.join(QLatin1Char('\n')) + (cut ? QStringLiteral("\n…") : QString()));
        c->setObjectName("approvalInChatCode");
        c->setTextFormat(Qt::PlainText);
        c->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        c->setTextInteractionFlags(Qt::TextSelectableByMouse);
        v->addWidget(c);
    }
    auto *row = new QHBoxLayout;
    row->setSpacing(6);
    auto *once = new QPushButton("Allow once");
    once->setObjectName("approveOnceInChat");
    connect(once, &QPushButton::clicked, this, [this, id] { answerApproval(id, true, Grant::Once); });
    row->addWidget(once);
    if (req.value("can_always").toBool()) {
        auto *always = new QPushButton("Always for this chat");
        always->setObjectName("approveAlwaysInChat");
        always->setToolTip("Let this chat's runs that ask for no more than this one go ahead without asking. Ask "
                           "again, on the Chat tab, undoes it.");
        connect(always, &QPushButton::clicked, this, [this, id] { answerApproval(id, true, Grant::LikeThis); });
        row->addWidget(always);
    }
    auto *deny = new QPushButton("Deny");
    deny->setObjectName("approveDenyInChat");
    connect(deny, &QPushButton::clicked, this, [this, id] { answerApproval(id, false, Grant::Once); });
    row->addWidget(deny);
    auto *danger = new QPushButton("danger mode :P");
    danger->setObjectName("approveDangerInChat");
    danger->setFlat(true);
    danger->setToolTip("Allow this run, and let every run of this chat go ahead without asking, even one that "
                       "wants one of your folders or root in Docker");
    connect(danger, &QPushButton::clicked, this, [this, id] { answerApproval(id, true, Grant::Danger); });
    row->addWidget(danger);
    row->addStretch(1);
    m_approvalCount = new QLabel(more);
    m_approvalCount->setObjectName("subtle");
    m_approvalCount->setVisible(!more.isEmpty());
    row->addWidget(m_approvalCount);
    m_approvalChip = new QPushButton("Details on the Runs tab");
    m_approvalChip->setObjectName("approvalChip");
    m_approvalChip->setFlat(true);
    m_approvalChip->setCursor(Qt::PointingHandCursor);
    m_approvalChip->setToolTip("The run's full card: everything it asks for, its whole code, and Allow all");
    connect(m_approvalChip, &QPushButton::clicked, this, [this] {
        m_workToggle->setChecked(true);
        showPanel(RunsTab);
    });
    row->addWidget(m_approvalChip);
    v->addLayout(row);
    m_approvalBox = box;
    m_approvalShown = id;
    m_stickToBottom = true;
    addBlock(box);
}

QJsonObject ChatPage::allowMode() const {
    if (m_messagesPath.isEmpty())
        return {};
    QFile f(commands::codeRunnerPaths(m_messagesPath).allowFile);
    if (!f.open(QIODevice::ReadOnly))
        return {{"mode", "ask"}};
    QJsonObject a = QJsonDocument::fromJson(f.readAll()).object();
    if (a.value("mode").toString().isEmpty())     // {"runs": true}, from before modes
        a = QJsonObject{{"mode", a.value("runs").toBool() ? "like" : "ask"}};
    return a;
}

void ChatPage::setAllowMode(const QJsonObject &mode) {
    if (m_messagesPath.isEmpty())
        return;
    QSaveFile f(commands::codeRunnerPaths(m_messagesPath).allowFile);
    if (f.open(QIODevice::WriteOnly)) {
        f.write(QJsonDocument(mode).toJson(QJsonDocument::Compact));
        f.commit();
    }
    drawRunCode();
}

bool ChatPage::turnOnDanger() {
    if (m_messagesPath.isEmpty())
        return false;
    if (allowMode().value("mode").toString() != QLatin1String("danger")) {
        QMessageBox ask(QMessageBox::Warning, "Danger mode :P",
                        "No run of this chat will ask you again, whatever it asks for: the network, root, "
                        "special powers, one of your folders (read and write), root in Docker.\n\n"
                        "Runs still happen in the sandbox and show on the Runs tab. The chat's header says it's "
                        "on; click it there to turn it off.",
                        QMessageBox::Cancel, this);
        ask.setObjectName("dangerConfirm");
        QPushButton *yes = ask.addButton("Turn it on", QMessageBox::AcceptRole);
        ask.exec();
        if (ask.clickedButton() != yes)
            return false;
        setAllowMode(QJsonObject{{"mode", "danger"}});
    }
    // The runs already waiting go ahead too.
    QStringList waiting;
    for (const Run &r : std::as_const(m_runs))
        if (r.waiting)
            waiting << r.approvalId;
    for (const QString &id : waiting)
        answerApproval(id, true, Grant::Once);
    return true;
}

void ChatPage::answerApproval(const QString &id, bool allow, Grant grant) {
    Run *run = findRun(QString(), id);
    if (!run || !run->waiting || m_messagesPath.isEmpty())
        return;
    const commands::CodeRunnerPaths p = commands::codeRunnerPaths(m_messagesPath);
    if (!QFile::exists(p.approvals + '/' + id + ".json")) {
        markApprovalGone(id, QStringLiteral("No longer waiting: the run was withdrawn or timed out."));
        updateApprovalChip();
        return;
    }
    if (allow && grant == Grant::Danger) {
        turnOnDanger();                       // (once on, it answers the runs waiting, this one included)
        return;
    }
    // The mode first, so that the runs after this one find it.
    if (allow && grant == Grant::All) {
        setAllowMode(QJsonObject{{"mode", "all"}});
    } else if (allow && grant == Grant::LikeThis) {
        // What was granted before, and what this run asks for: runs asking for no more go ahead.
        const QJsonObject before = allowMode();
        if (before.value("mode").toString() != QLatin1String("all")) {
            QJsonObject g = before.value("mode").toString() == QLatin1String("like")
                                ? before.value("granted").toObject() : QJsonObject();
            const QJsonObject &req = run->request;
            g["network"] = g.value("network").toBool() || req.value("network").toBool();
            // A network scope's hosts add up; once the network everywhere is allowed, they don't matter.
            QStringList hosts;
            for (const QJsonValue &v : g.value("hosts").toArray())
                hosts << v.toString();
            for (const QJsonValue &v : req.value("hosts").toArray())
                if (!hosts.contains(v.toString()))
                    hosts << v.toString();
            g["hosts"] = QJsonArray::fromStringList(g.value("network").toBool() ? QStringList() : hosts);
            g["root"] = g.value("root").toBool() || req.value("root").toBool();
            QStringList powers;
            for (const QJsonValue &v : g.value("powers").toArray())
                powers << v.toString();
            for (const QJsonValue &v : req.value("powers").toArray())
                if (!powers.contains(v.toString()))
                    powers << v.toString();
            powers.sort();
            g["powers"] = QJsonArray::fromStringList(powers);
            setAllowMode(QJsonObject{{"mode", "like"}, {"granted", g}});
        }
    }
    QSaveFile f(p.approvals + '/' + id + ".answer.json");
    if (f.open(QIODevice::WriteOnly)) {
        const QJsonValue always = grant == Grant::All ? QJsonValue("all") : QJsonValue(grant == Grant::LikeThis);
        f.write(QJsonDocument(QJsonObject{{"decision", allow ? "allow" : "deny"}, {"always", allow ? always : false}})
                    .toJson(QJsonDocument::Compact));
        f.commit();
    }
    markApprovalGone(id, !allow ? QStringLiteral("✕ You denied it: it was not run.")
                         : grant == Grant::All ? QStringLiteral("✓ Allowed, and Allow all is on for this chat.")
                         : grant == Grant::LikeThis ? QStringLiteral("✓ Allowed, and runs like it for the rest of this chat.")
                                                    : QStringLiteral("✓ Allowed once."));
    if (!run->done)
        run->status->setText(allow ? QStringLiteral("Running…") : QStringLiteral("Denied"));
    m_status->setText(allow ? QStringLiteral("running in the sandbox…") : QStringLiteral("working…"));
    updateApprovalChip();
    drawRunCode();
}

// The card stops waiting: `why` says what happened (empty: its result says it).
void ChatPage::markApprovalGone(const QString &id, const QString &why) {
    Run *run = findRun(QString(), id);
    if (!run || !run->waiting)
        return;
    run->waiting = false;
    run->card->setObjectName("runCard");
    run->card->style()->unpolish(run->card);
    run->card->style()->polish(run->card);
    run->buttons->hide();
    if (!why.isEmpty()) {
        run->state->setText(why);
        run->state->show();
        if (!run->done && why.startsWith(QLatin1String("No longer")))
            run->status->setText(QStringLiteral("Not run"));
    }
    updateApprovalChip();
}

void ChatPage::withdrawApprovals() {
    if (m_messagesPath.isEmpty())
        return;
    const QString dir = commands::codeRunnerPaths(m_messagesPath).approvals;
    QStringList ids;
    for (const Run &r : std::as_const(m_runs))
        if (r.waiting)
            ids << r.approvalId;
    for (const QString &id : ids) {
        QFile::remove(dir + '/' + id + ".json");   // the server sees it gone: not run
        markApprovalGone(id, QStringLiteral("Withdrawn: you stopped the reply."));
    }
}

// ---- worker jobs: their cards, the job page, Stop -----------------------------------

// One job, for the Active and Workers tabs: state, times and the task, with
// Details (the job page) and, while it runs or waits, Stop.
QWidget *ChatPage::jobCard(const QJsonObject &j, bool withWorker) {
    const int id = j["id"].toInt();
    const QString state = j["state"].toString();
    const double now = QDateTime::currentMSecsSinceEpoch() / 1000.0;
    const double started = j["started_at"].toDouble(), finished = j["finished_at"].toDouble();
    const bool live = state == "running" || state == "queued";
    QString when;
    if (state == "queued")
        when = QStringLiteral("waiting %1").arg(seconds(now - j["created_at"].toDouble()));
    else if (state == "running")
        when = QStringLiteral("running %1").arg(seconds(now - started));
    else if (state == "cancelled" && j["stopped_by_user"].toBool())
        when = started > 0 ? QStringLiteral("stopped by you after %1").arg(seconds(finished - started))
                           : QStringLiteral("stopped by you");
    else if (started > 0)
        when = QStringLiteral("%1 in %2").arg(state, seconds(finished - started));
    else
        when = state;
    const QString dot = state == "running" ? QStringLiteral("#3fb950") : state == "queued" ? style::subtleColor()
                      : state == "done"    ? QStringLiteral("#3fb950") : QStringLiteral("#d1453b");
    QStringList bits{QStringLiteral("<b>job %1</b>").arg(id)};
    if (withWorker)
        bits << j["worker"].toString().toHtmlEscaped();
    bits << when;
    if (!j["effort"].toString().isEmpty())
        bits << QStringLiteral("effort %1").arg(j["effort"].toString());
    if (j["tool_calls"].toInt())
        bits << QStringLiteral("%1 tool call(s)").arg(j["tool_calls"].toInt());
    QString task = j["task"].toString().simplified();
    if (task.size() > 160)
        task = task.left(160) + QStringLiteral("…");

    auto *box = new QFrame;
    box->setObjectName("jobBox");
    box->setProperty("job", id);
    auto *v = new QVBoxLayout(box);
    v->setContentsMargins(8, 6, 8, 4);
    v->setSpacing(2);
    auto *text = new QLabel(QStringLiteral("<span style='color:%1'>●</span> %2<br><span style='color:%3'>%4</span>")
                                .arg(dot, bits.join(QStringLiteral(" · ")), style::subtleColor(), task.toHtmlEscaped()));
    text->setObjectName("jobCard");
    text->setWordWrap(true);
    text->setTextFormat(Qt::RichText);
    const QString more = state == "failed" ? j["error"].toString() : j["answer"].toString();
    text->setToolTip(more.isEmpty() ? j["task"].toString() : more.left(600));
    v->addWidget(text);
    auto *row = new QHBoxLayout;
    row->setContentsMargins(0, 0, 0, 0);
    auto *details = new QPushButton(live ? "Progress and details" : "Details");
    details->setObjectName("jobDetails");
    details->setFlat(true);
    connect(details, &QPushButton::clicked, this, [this, id] { showJob(id); });
    row->addWidget(details);
    if (live) {
        auto *stop = new QPushButton(m_stopping.contains(id) ? "Stopping…" : "Stop");
        stop->setObjectName("jobStop");
        stop->setFlat(true);
        stop->setEnabled(!m_stopping.contains(id));
        stop->setToolTip("Stop this job now. Its worker (and any claude or codex it runs) is ended, "
                         "and the model is told you stopped it.");
        connect(stop, &QPushButton::clicked, this, [this, id] { stopJob(id); });
        row->addWidget(stop);
    }
    row->addStretch(1);
    v->addLayout(row);
    return box;
}

void ChatPage::showJob(int id) {
    if (m_panelPages->currentIndex() != JobPage)
        m_jobFrom = PanelTab(m_panelPages->currentIndex());
    m_jobShown = id;
    m_jobDetailSeen.clear();
    m_workToggle->setChecked(true);
    showPanel(JobPage);
    m_jobScroll->verticalScrollBar()->setValue(0);
}

void ChatPage::stopJob(int id) {
    const QString path = m_jobs["control_file"].toString();
    if (path.isEmpty())
        return;                               // (a delegate server too old to be told)
    QJsonArray ids;
    QFile in(path);
    if (in.open(QIODevice::ReadOnly))
        ids = QJsonDocument::fromJson(in.readAll()).object()["cancel"].toArray();
    in.close();
    if (!ids.contains(id))
        ids.append(id);
    QSaveFile out(path);
    if (out.open(QIODevice::WriteOnly)) {
        out.write(QJsonDocument(QJsonObject{{"cancel", ids}}).toJson(QJsonDocument::Compact));
        out.commit();
    }
    m_stopping.insert(id);
    refreshJobs();
}

// The job page: the job's state, task and context, every step it has taken
// (from the delegate's jobs/<id>.json), what it is writing now, and its answer.
void ChatPage::drawJob() {
    if (!m_jobShown)
        return;
    QJsonObject j;                            // its line in the status file
    for (const QJsonValue &v : m_jobs["jobs"].toArray())
        if (v["id"].toInt() == m_jobShown)
            j = v.toObject();
    QByteArray data;
    if (const QString dir = m_jobs["details_dir"].toString(); !dir.isEmpty()) {
        QFile f(dir + QStringLiteral("/%1.json").arg(m_jobShown));
        if (f.open(QIODevice::ReadOnly))
            data = f.readAll();
    }
    const QJsonObject d = QJsonDocument::fromJson(data).object();
    const QString state = j["state"].toString(d["state"].toString());
    const bool live = state == "running" || state == "queued";
    const double now = QDateTime::currentMSecsSinceEpoch() / 1000.0;
    const auto timeLine = [&] {
        const double started = j["started_at"].toDouble(), finished = j["finished_at"].toDouble();
        QStringList bits;
        if (state == "queued")
            bits << QStringLiteral("waiting %1").arg(seconds(now - j["created_at"].toDouble()));
        else if (state == "running")
            bits << QStringLiteral("running %1").arg(seconds(now - started));
        else if (state == "cancelled" && (j["stopped_by_user"].toBool() || d["stopped_by_user"].toBool()))
            bits << QStringLiteral("stopped by you");
        else
            bits << (started > 0 ? QStringLiteral("%1 in %2").arg(state, seconds(finished - started)) : state);
        if (!j["effort"].toString().isEmpty())
            bits << QStringLiteral("effort %1").arg(j["effort"].toString());
        if (j["tool_calls"].toInt())
            bits << QStringLiteral("%1 tool call(s)").arg(j["tool_calls"].toInt());
        return bits.join(QStringLiteral(" · "));
    };
    // Unchanged: only the time moves.
    const QByteArray seen = data + state.toUtf8() + QByteArray::number(m_stopping.contains(m_jobShown));
    if (seen == m_jobDetailSeen && m_jobTime) {
        m_jobTime->setText(timeLine());
        return;
    }
    m_jobDetailSeen = seen;
    QScrollBar *bar = m_jobScroll->verticalScrollBar();
    const bool atEnd = bar->value() >= bar->maximum() - 4 && bar->maximum() > 0;
    const int at = bar->value();
    clearList(m_jobDetail);
    m_jobTime = nullptr;

    if (j.isEmpty() && d.isEmpty()) {
        m_jobDetail->addWidget(subtleLine(QStringLiteral("Job %1 is not in this chat's list any more.").arg(m_jobShown)));
        m_jobDetail->addStretch(1);
        return;
    }
    const QString label = d["label"].toString(j["worker"].toString());
    auto *title = new QLabel(QStringLiteral("<b>Job %1</b> · %2").arg(m_jobShown).arg(label.toHtmlEscaped()));
    title->setObjectName("jobTitle");
    title->setWordWrap(true);
    m_jobDetail->addWidget(title);
    m_jobTime = new QLabel(timeLine());
    m_jobTime->setObjectName("jobTime");
    m_jobTime->setWordWrap(true);
    m_jobDetail->addWidget(m_jobTime);
    if (live) {
        auto *stop = new QPushButton(m_stopping.contains(m_jobShown) ? "Stopping…" : "Stop this job");
        stop->setObjectName("jobStop");
        stop->setEnabled(!m_stopping.contains(m_jobShown));
        connect(stop, &QPushButton::clicked, this, [this] { stopJob(m_jobShown); });
        m_jobDetail->addWidget(stop, 0, Qt::AlignLeft);
    }
    const auto section = [this](const QString &name) {
        auto *l = new QLabel(name.toUpper());
        l->setObjectName("workTitle");
        l->setContentsMargins(0, 8, 0, 0);
        m_jobDetail->addWidget(l);
    };
    const auto plain = [this](const QString &text, bool dim) {
        auto *view = new ChatMessageView;
        view->setObjectName(dim ? "note" : "jobText");
        if (dim)
            view->dim();
        view->showPlain(text);
        m_jobDetail->addWidget(view);
        return view;
    };
    section(QStringLiteral("Task"));
    plain(d["task"].toString(j["task"].toString()), false);
    if (const QString context = d["context"].toString(); !context.trimmed().isEmpty()) {
        auto *toggle = new QToolButton;
        toggle->setObjectName("showMore");
        toggle->setAutoRaise(true);
        toggle->setCheckable(true);
        toggle->setText(QStringLiteral("Context the model gave it (%1 lines)").arg(context.count('\n') + 1));
        m_jobDetail->addWidget(toggle, 0, Qt::AlignLeft);
        ChatMessageView *view = plain(context, true);
        view->hide();
        connect(toggle, &QToolButton::toggled, view, &QWidget::setVisible);
    }

    section(QStringLiteral("Progress"));
    const QJsonArray steps = d["progress"].toArray();
    constexpr int kShown = 120;
    if (steps.size() > kShown)
        m_jobDetail->addWidget(subtleLine(QStringLiteral("%1 earlier steps not shown.").arg(steps.size() - kShown)));
    for (qsizetype i = std::max<qsizetype>(0, steps.size() - kShown); i < steps.size(); ++i) {
        const QJsonObject s = steps[i].toObject();
        const QString kind = s["kind"].toString(), text = s["text"].toString();
        if (kind == "tool") {
            QString shown = text;
            shown.replace(QLatin1String("__"), QStringLiteral(" · "));
            plain(QStringLiteral("⚙ ") + shown.left(600), true);
        } else if (kind == "result") {
            const QStringList lines = text.split('\n');
            QString preview = lines.mid(0, 4).join('\n').left(400);
            if (preview != text)
                preview += QStringLiteral("…");
            plain(QStringLiteral("↳ ") + preview, true);
        } else if (kind == "thinking") {
            plain(QStringLiteral("Thinking: ") + text.simplified().left(400) + (text.size() > 400 ? "…" : ""), true);
        } else if (kind == "text") {
            auto *view = new ChatMessageView;
            view->setObjectName("jobText");
            view->showMarkdown(text);
            m_jobDetail->addWidget(view);
        } else {
            plain(text, true);
        }
    }
    if (const QString writing = d["writing"].toString(); live && !writing.trimmed().isEmpty()) {
        m_jobDetail->addWidget(subtleLine(QStringLiteral("Writing now:")));
        auto *view = new ChatMessageView;
        view->setObjectName("jobText");
        view->showMarkdown(writing);
        m_jobDetail->addWidget(view);
    }
    if (steps.isEmpty() && d["writing"].toString().trimmed().isEmpty())
        m_jobDetail->addWidget(subtleLine(data.isEmpty() ? QStringLiteral("No details were kept for this job.")
                                          : live       ? QStringLiteral("Nothing yet: its steps show here as it takes them.")
                                                       : QStringLiteral("It took no steps worth showing.")));
    if (state == "done") {
        section(QStringLiteral("Answer"));
        auto *view = new ChatMessageView;
        view->setObjectName("jobAnswer");
        view->showMarkdown(d["answer"].toString(j["answer"].toString()));
        m_jobDetail->addWidget(view);
    } else if (!d["error"].toString(j["error"].toString()).isEmpty()) {
        section(QStringLiteral("Why it ended"));
        plain(d["error"].toString(j["error"].toString()), false);
    }
    m_jobDetail->addStretch(1);
    // Keep the reader's place; follow the end while it is being followed.
    QTimer::singleShot(0, this, [this, atEnd, at] {
        QScrollBar *b = m_jobScroll->verticalScrollBar();
        b->setValue(atEnd ? b->maximum() : at);
    });
}

// Docker's state, for the Chat tab's Run code section: `docker info` answers
// only while its daemon runs. Never starts it.
void ChatPage::probeDocker(bool now) {
    const qint64 at = QDateTime::currentMSecsSinceEpoch();
    const int every = m_dockerWatch > 0 ? 3000 : 15000;
    if ((m_dockerProbe && m_dockerProbe->state() != QProcess::NotRunning) || (!now && at - m_dockerCheckedAt < every))
        return;
    m_dockerCheckedAt = at;
    const QString cli = commands::findDocker();
    if (cli.isEmpty()) {
        m_dockerState = QStringLiteral("missing");
        return;
    }
    if (!m_dockerProbe) {
        m_dockerProbe = new QProcess(this);
        connect(m_dockerProbe, &QProcess::finished, this, [this](int code, QProcess::ExitStatus st) {
            const bool up = st == QProcess::NormalExit && code == 0 &&
                            !m_dockerProbe->readAllStandardOutput().trimmed().isEmpty();
            m_dockerProbe->readAllStandardError();
            m_dockerState = up ? QStringLiteral("running") : QStringLiteral("stopped");
            if (m_dockerWatch > 0 && (up || --m_dockerWatch == 0)) {
                m_dockerWatch = 0;
                m_startDocker->setText("Start Docker");
                m_startDocker->setEnabled(true);
            }
            drawRunCode();
        });
    }
    m_dockerProbe->start(cli, {QStringLiteral("info"), QStringLiteral("--format"), QStringLiteral("{{.ServerVersion}}")});
}

// Apple containers' kernel: from the app's release (a single checked file), or,
// if that release has none, out of Kata Containers' archive (much bigger; only
// the kernel is kept). The helper downloads, checks and writes it.
void ChatPage::setUpVm(bool fromKata) {
    const QJsonObject k = commands::vmKernel();
    const QString helper = commands::vmHelper();
    if (helper.isEmpty() || k.isEmpty() || (m_vmSetup && m_vmSetup->state() != QProcess::NotRunning))
        return;
    QStringList args{QStringLiteral("fetch-kernel"), QStringLiteral("--out"), commands::vmDir() + '/' + k["file"].toString()};
    if (fromKata)
        args << "--url" << k["kata_url"].toString() << "--digest" << k["kata_digest"].toString()
             << "--member" << k["kata_member"].toString();
    else
        args << "--url" << k["release_url"].toString() << "--digest" << "sha256:" + k["sha256"].toString();
    if (!m_vmSetup) {
        m_vmSetup = new QProcess(this);
        connect(m_vmSetup, &QProcess::readyReadStandardError, this, [this] {
            // "aiconsole-vm: downloaded 12 of 29 MB"
            const QStringList lines = QString::fromUtf8(m_vmSetup->readAllStandardError()).split('\n', Qt::SkipEmptyParts);
            for (const QString &l : lines) {
                const QString said = l.section(QStringLiteral("aiconsole-vm: "), 1).trimmed();
                if (said.startsWith(QLatin1String("downloaded")))
                    m_vmNote->setText(QStringLiteral("Setting up Apple containers: %1…").arg(said));
                else if (!said.isEmpty())
                    m_vmNote->setProperty("lastError", said);
            }
        });
        connect(m_vmSetup, &QProcess::finished, this, [this](int code, QProcess::ExitStatus st) {
            const bool ok = st == QProcess::NormalExit && code == 0;
            const QString why = m_vmSetup->property("fromKata").toBool() ? QString() : m_vmNote->property("lastError").toString();
            m_vmNote->setText(ok ? QStringLiteral("✓ Apple containers are set up: new runs use them.")
                                 : QStringLiteral("✕ Could not set up Apple containers: %1")
                                       .arg(m_vmNote->property("lastError").toString().left(300)));
            // The release may not have the kernel yet: Kata's archive has it too (much bigger).
            const bool missing = !ok && (why.contains(QLatin1String("404")) || why.contains(QLatin1String("server")));
            const double mb = commands::vmKernel().value("kata_size").toDouble() / 1048576.0;
            m_vmFromKata->setText(QStringLiteral("Get it from Kata Containers instead (%1 MB download, keeps %2 MB)")
                                      .arg(qRound(mb)).arg(qRound(commands::vmKernel().value("size").toDouble() / 1048576.0)));
            m_vmFromKata->setVisible(missing);
            m_vmNote->show();
            drawRunCode();
        });
    }
    m_vmSetup->setProperty("fromKata", fromKata);
    m_vmNote->setProperty("lastError", QString());
    m_vmNote->setText(QStringLiteral("Setting up Apple containers…"));
    m_vmNote->show();
    m_vmFromKata->hide();
    m_setUpVm->hide();
    m_vmSetup->start(helper, args);
}
