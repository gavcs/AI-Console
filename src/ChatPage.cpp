#include "ChatPage.h"

#include <QAbstractTextDocumentLayout>
#include <QBuffer>
#include <QComboBox>
#include <QFile>
#include <QFileDialog>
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
#include "MessageView.h"
#include "ProcessUtil.h"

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

// The message box: grows from one line to eight as text is typed, Enter sends,
// Shift+Enter starts a new line.
class ChatInput : public QPlainTextEdit {
public:
    std::function<void()> onSubmit;

    ChatInput() {
        setObjectName("chatInput");
        setTabChangesFocus(true);
        setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
        connect(this, &QPlainTextEdit::textChanged, this, [this] { fit(); });
        fit();
    }

protected:
    void keyPressEvent(QKeyEvent *e) override {
        const bool enter = e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter;
        if (enter && !(e->modifiers() & Qt::ShiftModifier)) {
            if (onSubmit)
                onSubmit();
            return;
        }
        QPlainTextEdit::keyPressEvent(e);
    }

    void resizeEvent(QResizeEvent *e) override {
        QPlainTextEdit::resizeEvent(e);
        fit();                                    // a narrower box wraps into more lines
    }

private:
    void fit() {
        // For a plain-text document the layout's height is its number of lines.
        const int lines = qBound(1, int(document()->size().height()), 8);
        const int h = lines * fontMetrics().lineSpacing() + 2 * int(document()->documentMargin()) + 22;
        if (h != minimumHeight() || h != maximumHeight())
            setFixedHeight(h);
    }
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
    m_workToggle->setText("Work");
    m_workToggle->setCheckable(true);
    m_workToggle->setToolTip("Show or hide the model's work: its reasoning, tool calls and results, per prompt");
    connect(m_workToggle, &QToolButton::toggled, this, [this](bool on) {
        m_workPanel->setVisible(on);
        m_workWanted = on;
    });

    auto *headerRow = new QHBoxLayout;
    headerRow->addWidget(back);
    headerRow->addWidget(m_header, 1);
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

    // The Work panel: one page per prompt, picked at its top.
    m_workPanel = new QFrame;
    m_workPanel->setObjectName("workPanel");
    auto *panelLayout = new QVBoxLayout(m_workPanel);
    panelLayout->setContentsMargins(10, 8, 6, 6);
    panelLayout->setSpacing(6);
    auto *panelTitle = new QLabel("WORK");
    panelTitle->setObjectName("workTitle");
    m_workPicker = new QComboBox;
    m_workPicker->setObjectName("workPicker");
    m_workPicker->setToolTip("Which prompt's work to show");
    m_workPicker->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    m_workPicker->setMinimumContentsLength(12);
    auto *closePanel = new QToolButton;
    closePanel->setText("✕");
    closePanel->setAutoRaise(true);
    closePanel->setToolTip("Hide the Work panel (Work, at the top, shows it again)");
    connect(closePanel, &QToolButton::clicked, this, [this] { m_workToggle->setChecked(false); });
    auto *panelTop = new QHBoxLayout;
    panelTop->addWidget(panelTitle);
    panelTop->addWidget(m_workPicker, 1);
    panelTop->addWidget(closePanel);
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
    m_workPanel->setMinimumWidth(260);
    m_workPanel->hide();

    auto *chatSplit = new QSplitter(Qt::Horizontal);
    chatSplit->setChildrenCollapsible(false);
    chatSplit->addWidget(m_scroll);
    chatSplit->addWidget(m_workPanel);
    chatSplit->setStretchFactor(0, 3);
    chatSplit->setStretchFactor(1, 2);
    chatSplit->setSizes({640, 400});

    auto *split = new QSplitter(Qt::Vertical);
    split->addWidget(chatSplit);
    split->addWidget(m_log);
    split->setStretchFactor(0, 4);
    split->setStretchFactor(1, 1);
    split->setSizes({500, 120});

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
    auto *optionsRow = new QHBoxLayout;
    optionsRow->setSpacing(18);
    optionsRow->addWidget(m_modelBox);
    optionsRow->addWidget(m_effort);
    optionsRow->addStretch(1);

    auto *layout = new QVBoxLayout(this);
    layout->addLayout(headerRow);
    layout->addWidget(split, 1);
    layout->addWidget(m_attachStrip);
    layout->addLayout(inputRow);
    layout->addLayout(optionsRow);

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
    m_turnActive = false;
    m_configuring = false;
    syncControls();
    m_header->setText(QStringLiteral("<b>Chat</b> — %1").arg(config.summary().toHtmlEscaped()));
    m_readyStatus.clear();
    m_status->setText("starting agent…");
    clearTranscript();
    m_messagesPath = messagesPath;
    replay(messagesPath);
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
    const QString text = m_input->toPlainText().trimmed();
    if ((text.isEmpty() && m_pendingAttachments.isEmpty()) || !m_ready || m_turnActive || m_configuring)
        return;
    m_input->clear();
    m_stickToBottom = true;
    addSpeaker("You");
    if (!m_pendingPaths.isEmpty())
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
    if (!m_pendingAttachments.isEmpty())
        msg["attachments"] = m_pendingAttachments;
    m_agent.write(QJsonDocument(msg).toJson(QJsonDocument::Compact) + '\n');

    m_pendingPaths.clear();
    m_pendingAttachments = QJsonArray();
    refreshAttachStrip();
}

// Ask the agent to stop writing. It answers with "stopped" and "done" (see
// agent.py); until then the page stays busy.
void ChatPage::stopTurn() {
    if (!isBusy())
        return;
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
            for (const ClaudeModel &m : claude::models())
                m_modelBox->addItem(QStringLiteral("Claude %1").arg(QLatin1String(m.name)),
                                    QStringList{p.id, QString::fromLatin1(m.id)});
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
}

void ChatPage::requestSettings(LaunchConfig config) {
    config.effort = effort::clamp(config.effort, config.backend);   // "off" means nothing to Claude, "max" nothing locally
    const bool same = config.provider == m_config.provider && config.model == m_config.model &&
                      config.claudeModel == m_config.claudeModel && config.effort == m_config.effort;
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
                    {"effort", config.effort}};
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
        addToolCall(ev["name"].toString(), ev["arguments"]);
    } else if (type == "tool_result") {
        addToolResult(ev["content"]);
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
    }
}

void ChatPage::setBusy(bool busy) {
    m_input->setEnabled(!busy && m_ready);
    m_attach->setEnabled(!busy && m_ready);
    m_modelBox->setEnabled(!busy && m_ready);     // a change applies between messages, not during a reply
    m_effort->setEnabled(!busy && m_ready);
    m_viewButton->setEnabled(!m_turnActive);    // the view is drawn again from the saved conversation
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
                addToolCall(fn["name"].toString(), fn["arguments"]);
            }
        } else if (role == "tool") {
            addToolResult(m["content"]);
        }
    }
    m_replayed = !messages.isEmpty();
}

// A tool call, by its name and the argument that says what it does (the
// command, the file, the pattern ...); all of its arguments are in the tooltip.
void ChatPage::addToolCall(const QString &name, const QJsonValue &arguments) {
    QJsonObject args = arguments.toObject();
    if (arguments.isString())                       // a saved conversation keeps them as JSON text
        args = QJsonDocument::fromJson(arguments.toString().toUtf8()).object();
    QString shown = name;
    shown.replace(QLatin1String("__"), QStringLiteral(" · "));   // an MCP server's tool: "files · read_file"
    QString what;
    static const char *const keys[] = {"command", "file_path", "notebook_path", "path", "pattern", "url",
                                       "query", "task", "description", "prompt", "name"};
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
}

// What a tool answered: its first few lines, and a button that shows the rest.
void ChatPage::addToolResult(const QJsonValue &content) {
    QString text = (content.isString() ? content.toString() : compactJson(content, 1 << 20)).trimmed();
    // MCP servers often wrap a tool's text answer as {"result": "..."}: show the text.
    if (text.startsWith(QLatin1Char('{'))) {
        const QJsonObject o = QJsonDocument::fromJson(text.toUtf8()).object();
        if (o.size() == 1 && o.value(QLatin1String("result")).isString())
            text = o.value(QLatin1String("result")).toString().trimmed();
    }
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
    m_workToggle->setVisible(!inlineWork);
    if (inlineWork)
        m_workPanel->hide();
    else
        m_workPanel->setVisible(m_workToggle->isChecked());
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
    if (t.live && m_workWanted && !m_workPanel->isVisible()) {
        m_workToggle->setChecked(true);         // opens the panel while the model works...
        m_workPicker->setCurrentIndex(i);       // ...on this prompt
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
