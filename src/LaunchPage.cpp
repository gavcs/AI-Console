#include "LaunchPage.h"

#include <QStandardItemModel>

#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QDir>
#include <QFileDialog>
#include <QFormLayout>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QRadioButton>
#include <QSettings>
#include <QSignalBlocker>
#include <QToolButton>
#include <QVBoxLayout>
#include <algorithm>

#include "Commands.h"
#include "EffortScale.h"
#include "McpServers.h"
#include "PanelView.h"
#include "ServerDialog.h"
#include "Style.h"

// The plugin a server's location needs (its name), and why it can't serve now ("" if it can).
static std::pair<QString, QString> neededPlugin(const QString &server, const QString &locationId) {
    for (const ServerConfig &s : mcp::load()) {
        if (s.name != server || s.locations.isEmpty())
            continue;
        const LocationConfig *loc = &s.locations.first();
        for (const LocationConfig &l : s.locations)
            if (l.id == locationId)
                loc = &l;
        const QString id = mcp::pluginNeeded(*loc);
        QString pluginName;
        const QString why = mcp::pluginMissing(id, &pluginName);
        return {id.isEmpty() ? QString() : pluginName, why};
    }
    return {};
}

namespace {
constexpr int     kProbeIntervalMs = 2000;
const char        kGreenDot[] = "<span style='color:#2e9e44'>●</span>";
const char        kRedDot[]   = "<span style='color:#b33'>●</span>";
} // namespace

LaunchPage::LaunchPage(QWidget *parent)
    : QWidget(parent), m_net(new QNetworkAccessManager(this)) {
    QSettings settings;

    auto *title = new QLabel("Start a session");
    title->setObjectName("pageTitle");

    // ---- model + server ---------------------------------------------------
    // What is missing on this machine (see checkSetup); hidden when nothing is.
    m_setupNote = new QLabel;
    m_setupNote->setObjectName("notice");
    m_setupNote->setWordWrap(true);
    m_setupNote->setTextFormat(Qt::RichText);
    m_setupNote->hide();
    connect(m_setupNote, &QLabel::linkActivated, this, &LaunchPage::settingsRequested);

    // Who answers: one of the providers set up in the settings, and one of
    // its models. Only that provider's models are offered.
    m_provider = new QComboBox;
    m_provider->setObjectName("providerPicker");
    m_provider->setToolTip("Who answers: Claude Code, or one of the APIs and model servers set up in Settings.");
    m_model = new QComboBox;
    m_model->setObjectName("modelPicker");
    m_model->setEditable(true);               // any model id can be typed in
    m_model->setInsertPolicy(QComboBox::NoInsert);
    m_model->setMinimumWidth(260);
    m_providerStatus = new QLabel;
    m_providerStatus->setObjectName("providerStatus");
    m_serverButton = new QPushButton;
    connect(m_serverButton, &QPushButton::clicked, this, [this] {
        emit serverPageRequested(config(), m_up.value(currentProvider().id));
    });
    auto *providerRow = new QHBoxLayout;
    providerRow->setSpacing(10);
    providerRow->addWidget(m_provider);
    providerRow->addWidget(m_providerStatus, 1);
    providerRow->addWidget(m_serverButton);

    m_effort = new EffortScale(false);
    // Persistent mode (Codex, on a model that has it): a box of its own, off for
    // every new session, so that a run of hours is never started by accident.
    m_persistent = new QCheckBox("Persistent (runs for hours)");
    m_persistent->setObjectName("persistent");
    m_persistent->setToolTip("Persistent mode: Codex works on this one task for hours (up to a day or two), iterating and testing without waiting for you, and it keeps using your ChatGPT plan meanwhile. Stop ends it. Only GPT-6.3-Astra has it; it is never turned on by itself.");
    m_persistent->hide();
    connect(m_model, &QComboBox::currentTextChanged, this, [this] { showPersistent(); });
    auto *effortRow = new QHBoxLayout;
    effortRow->addWidget(m_effort);
    effortRow->addWidget(m_persistent);
    effortRow->addStretch(1);

    auto *form = new QFormLayout;
    form->setVerticalSpacing(10);
    form->addRow("Provider:", providerRow);
    form->addRow("Model:", m_model);
    form->addRow("Effort:", effortRow);
    fillProviders();
    const int saved = m_provider->findData(settings.value("provider").toString());
    m_provider->setCurrentIndex(qMax(0, saved));
    providerChanged();
    connect(m_provider, &QComboBox::currentIndexChanged, this, &LaunchPage::providerChanged);
    {
        const ProviderConfig p = currentProvider();
        m_effort->setLevel(effort::clamp(settings.value("effort").toString(),
                                         p.isClaudeCode() ? LaunchConfig::Backend::ClaudeCode
                                         : p.isCodex()    ? LaunchConfig::Backend::Codex
                                                          : LaunchConfig::Backend::LocalModel));
    }

    // ---- workers ------------------------------------------------------------
    // Other models the session's model may hand tasks to (python/mcp_delegate.py).
    auto *workerBox = new QGroupBox("Workers");
    m_workerLayout = new QVBoxLayout(workerBox);
    m_workerNote = new QLabel;
    m_workerNote->setObjectName("subtle");
    m_workerNote->setWordWrap(true);
    m_addWorker = new QPushButton("Add worker");
    m_addWorker->setToolTip("Another model the one above can hand tasks to. It gets a delegate tool, and the "
                            "worker runs the task with the same MCP servers.");
    connect(m_addWorker, &QPushButton::clicked, this, [this] {
        const WorkerChoice next = unusedWorker();
        if (next.provider.isEmpty())
            return;
        addWorkerRow(next);
        updateWorkersBox();
    });
    auto *workerButtons = new QHBoxLayout;
    workerButtons->addWidget(m_workerNote, 1);
    workerButtons->addWidget(m_addWorker, 0, Qt::AlignTop);
    m_workerLayout->addLayout(workerButtons);
    QList<WorkerChoice> savedWorkers;
    for (const QJsonValue &v : QJsonDocument::fromJson(settings.value("workers").toByteArray()).array())
        savedWorkers.append(WorkerChoice::fromJson(v.toObject()));
    setWorkers(savedWorkers);

    // ---- tools ------------------------------------------------------------
    // The servers come from the user's mcp_servers.json (nothing is built in).
    // Only the ones chosen for this session are listed; Add offers the rest,
    // and a new one.
    auto *toolBox = new QGroupBox("MCP servers");
    m_toolBoxLayout = new QVBoxLayout(toolBox);
    m_toolBoxLayout->setSpacing(8);
    m_toolNote = new QLabel;
    m_toolNote->setObjectName("subtle");
    m_toolNote->setWordWrap(true);
    m_addTool = new QPushButton("Add…");
    m_addTool->setObjectName("addTool");
    m_addTool->setToolTip("Give this session another of your MCP servers, or set up a new one");
    m_addToolMenu = new QMenu(m_addTool);
    m_addToolMenu->setToolTipsVisible(true);
    connect(m_addToolMenu, &QMenu::aboutToShow, this, &LaunchPage::fillAddToolMenu);
    m_addTool->setMenu(m_addToolMenu);
    auto *toolButtons = new QHBoxLayout;
    toolButtons->addWidget(m_toolNote, 1);
    toolButtons->addWidget(m_addTool, 0, Qt::AlignTop);
    m_toolBoxLayout->addLayout(toolButtons);
    // The code runner is the app's own, not one of your servers: a box of its own.
    m_runCode = new QCheckBox("Run code in a sandbox (asks you before each run)");
    m_runCode->setObjectName("runCode");
    m_runCode->setToolTip("Lets the model run Python, shell, JavaScript, Ruby or Perl in a sandbox on this Mac "
                          "(macOS Seatbelt): no network, none of your files, writes only to the chat's own "
                          "workspace. Each run is shown to you first: Allow once, Always for this chat, or Deny. "
                          "Chats only.");
    m_runCode->setChecked(QSettings().value("runCode", false).toBool());
    connect(m_runCode, &QCheckBox::toggled, this, [](bool on) { QSettings().setValue("runCode", on); });
    m_toolBoxLayout->addWidget(m_runCode);
    // A plugin's chat preset: its servers and Run code, here; its system, instructions and first
    // message once the chat starts (ChatPage::applyPreset).
    m_preset = new QComboBox;
    m_preset->setObjectName("chatPreset");
    m_preset->setToolTip("Start from one of your plugins' chat presets: it picks the servers, Run code and the "
                         "sandbox system, and tells the model what the chat is for");
    m_presetNote = new QLabel;
    m_presetNote->setObjectName("subtle");
    m_presetNote->setTextFormat(Qt::PlainText);        // a plugin's words
    m_presetNote->setWordWrap(true);
    m_presetNote->hide();
    auto *presetRow = new QHBoxLayout;
    auto *presetLabel = new QLabel("Start from:");
    presetLabel->setObjectName("presetLabel");
    presetRow->addWidget(presetLabel);
    presetRow->addWidget(m_preset, 1);
    m_toolBoxLayout->insertLayout(0, presetRow);
    m_toolBoxLayout->insertWidget(1, m_presetNote);
    connect(m_preset, &QComboBox::activated, this, [this] { presetChosen(); });
    fillPresets();
    rebuildToolRows();

    // ---- prompt mode ------------------------------------------------------
    m_chatMode   = new QRadioButton("Chat — type prompts interactively");
    m_scriptMode = new QRadioButton("Python script");
    m_chatMode->setChecked(true);

    m_scriptFile   = new QRadioButton("Existing file:");
    m_scriptGen    = new QRadioButton("Write a new one with Claude:");
    m_scriptFile->setChecked(true);
    m_scriptPath   = new QLineEdit(settings.value("scriptPath").toString());
    m_scriptPath->setPlaceholderText("/path/to/script.py");
    m_browse       = new QPushButton("Browse…");
    connect(m_browse, &QPushButton::clicked, this, [this] {
        const QString start = m_scriptPath->text().isEmpty() ? commands::scriptsDir() : m_scriptPath->text();
        const QString f = QFileDialog::getOpenFileName(this, "Choose a Python script", start, "Python (*.py)");
        if (!f.isEmpty())
            m_scriptPath->setText(f);
    });
    m_scriptPrompt = new QPlainTextEdit(settings.value("scriptPrompt").toString());
    m_scriptPrompt->setPlaceholderText("What should the script do? e.g. “List every function in the loaded "
                                       "binary that calls strcpy and write a one-line summary of each.”");
    m_scriptPrompt->setFixedHeight(70);

    auto *fileRow = new QHBoxLayout;
    fileRow->addWidget(m_scriptFile);
    fileRow->addWidget(m_scriptPath, 1);
    fileRow->addWidget(m_browse);

    m_scriptBox = new QWidget;
    auto *scriptLayout = new QVBoxLayout(m_scriptBox);
    scriptLayout->setContentsMargins(24, 0, 0, 0);
    scriptLayout->addLayout(fileRow);
    scriptLayout->addWidget(m_scriptGen);
    scriptLayout->addWidget(m_scriptPrompt);

    auto *modeBox    = new QGroupBox("Prompt via");
    auto *modeLayout = new QVBoxLayout(modeBox);
    modeLayout->addWidget(m_chatMode);
    modeLayout->addWidget(m_scriptMode);
    modeLayout->addWidget(m_scriptBox);

    // Explicit groups: left to themselves, radio buttons that share a parent
    // can be un-ticked by clicking the ticked one, leaving none selected.
    auto *modeGroup = new QButtonGroup(this);
    modeGroup->addButton(m_chatMode);
    modeGroup->addButton(m_scriptMode);
    auto *sourceGroup = new QButtonGroup(this);
    sourceGroup->addButton(m_scriptFile);
    sourceGroup->addButton(m_scriptGen);
    for (QRadioButton *r : {m_chatMode, m_scriptMode, m_scriptFile, m_scriptGen})
        connect(r, &QRadioButton::toggled, this, &LaunchPage::updateScriptWidgets);
    updateScriptWidgets();

    // ---- start ------------------------------------------------------------
    m_start = new QPushButton("Start");
    m_start->setDefault(true);
    m_start->setObjectName("primary");
    connect(m_start, &QPushButton::clicked, this, [this] {
        const LaunchConfig c = config();
        if (confirmStart(c)) {
            m_persistent->setChecked(false);   // the next session asks for it again
            emit startRequested(c);
        }
    });
    // Only while a chat is open: carry on with it, using whatever is selected above.
    m_continue = new QPushButton("Continue chat");
    m_continue->setToolTip("Go back to the open conversation. If you changed the model or the MCP servers above, "
                           "it continues with those.");
    m_continue->hide();
    connect(m_continue, &QPushButton::clicked, this, [this] {
        LaunchConfig c = config();
        c.mode = LaunchConfig::PromptMode::Chat;
        if (confirmStart(c))
            emit continueRequested(c);
    });
    auto *startRow = new QHBoxLayout;
    startRow->addStretch(1);
    startRow->addWidget(m_continue);
    startRow->addWidget(m_start);

    // ---- layout: a fixed-width card ---------------------------------------
    auto *card       = new QWidget;
    card->setMaximumWidth(860);
    auto *cardLayout = new QVBoxLayout(card);
    cardLayout->addWidget(title);
    cardLayout->addWidget(m_setupNote);
    auto *modelBox = new QGroupBox("Model");
    modelBox->setLayout(form);
    cardLayout->addWidget(modelBox);
    cardLayout->addWidget(workerBox);
    cardLayout->addWidget(toolBox);
    cardLayout->addWidget(modeBox);
    cardLayout->addLayout(startRow);

    auto *row = new QHBoxLayout;
    row->addStretch(1);
    row->addWidget(card, 100);   // take the width, up to the card's maximum
    row->addStretch(1);

    auto *layout = new QVBoxLayout(this);
    layout->addStretch();
    layout->addLayout(row);
    layout->addStretch();

    m_probeTimer.setInterval(kProbeIntervalMs);
    connect(&m_probeTimer, &QTimer::timeout, this, &LaunchPage::probeAll);
    showProviderStatus();
    checkSetup();
}

// ---- provider and model ------------------------------------------------------------

void LaunchPage::fillProviders() {
    const QSignalBlocker block(m_provider);
    const QString was = m_provider->currentData().toString();
    m_provider->clear();
    for (const ProviderConfig &p : settings::current().providers)
        m_provider->addItem(p.name, p.id);
    if (m_provider->findData(was) >= 0)
        m_provider->setCurrentIndex(m_provider->findData(was));
}

ProviderConfig LaunchPage::currentProvider() const {
    LaunchConfig c;
    c.provider = m_provider->currentData().toString();
    return commands::providerFor(c);
}

// The model box's text as the id the provider takes: for Claude Code a listed
// name ("Opus 5.5") or bare alias ("opus") is its numbered model.
QString LaunchPage::modelId() const {
    const int i = m_model->currentIndex();
    if (i >= 0 && m_model->itemText(i) == m_model->currentText())
        return m_model->itemData(i).toString();
    const QString typed = m_model->currentText().trimmed();
    // A model's name typed (or remembered) instead of picked: its id, if it is listed.
    for (int k = 0; k < m_model->count(); ++k)
        if (!m_model->itemData(k).toString().isEmpty() &&
            m_model->itemText(k).compare(typed, Qt::CaseInsensitive) == 0)
            return m_model->itemData(k).toString();
    return currentProvider().isClaudeCode() ? claude::idFor(typed)
         : currentProvider().isCodex()      ? codex::idFor(typed)
                                            : typed;
}

void LaunchPage::showModel(const QString &id) {
    int listed = m_model->findData(currentProvider().isClaudeCode() ? claude::idFor(id) : id);
    if (listed < 0 && !id.isEmpty())          // remembered by its name (as older versions did)
        listed = m_model->findText(id, Qt::MatchFixedString);
    if (listed >= 0)
        m_model->setCurrentIndex(listed);
    else
        m_model->setEditText(id);
}

// Another provider: only its models, its status, and the effort levels its kind has.
void LaunchPage::providerChanged() {
    const ProviderConfig p = currentProvider();
    QSettings settings;
    if (!m_shownProvider.isEmpty() && m_shownProvider != p.id)   // remember the model chosen for the one we leave
        settings.setValue("model/" + m_shownProvider, modelId());   // (the box still shows the one we leave)
    m_shownProvider = p.id;

    const QSignalBlocker block(m_model);
    m_model->clear();
    if (p.isClaudeCode()) {
        m_model->addItem(QString(), QString());   // empty = Claude Code's own default
        for (const ClaudeModel &m : claude::models()) {
            m_model->addItem(QString::fromLatin1(m.name), QString::fromLatin1(m.id));
            if (m.note)
                m_model->setItemData(m_model->count() - 1, QString::fromLatin1(m.note), Qt::ToolTipRole);
        }
        m_model->lineEdit()->setPlaceholderText("Claude Code's default");
        m_model->setToolTip("Which Claude answers. Pick one by name, type any other model name or alias, "
                            "or leave it empty for Claude Code's own default.");
    } else if (p.isCodex()) {
        m_model->addItem(QString(), QString());   // empty = Codex's own default
        for (const codex::Model &m : codex::models()) {
            m_model->addItem(m.older ? m.name + QStringLiteral(" (older)") : m.name, m.id);
            m_model->setItemData(m_model->count() - 1, m.description, Qt::ToolTipRole);
        }
        m_model->lineEdit()->setPlaceholderText("Codex's default");
        m_model->setToolTip("Which model Codex uses: the ones it lists for your ChatGPT account, any other model "
                            "id typed in, or empty for Codex's own default.");
    } else {
        QStringList ids = p.models;
        for (const QString &id : m_served.value(p.id))
            if (!ids.contains(id))
                ids << id;
        for (const QString &id : ids)
            m_model->addItem(id, id);
        m_model->lineEdit()->setPlaceholderText(ids.isEmpty() ? "type a model id, or add some in Settings" : QString());
        m_model->setToolTip(QStringLiteral("A model %1 serves. Any other model id can be typed.").arg(p.name));
    }
    const QString remembered = settings.value("model/" + p.id).toString();
    if (!remembered.isEmpty() || p.isCli())
        showModel(remembered);
    else if (m_model->count())
        m_model->setCurrentIndex(0);
    if (m_effort)
        m_effort->setBackend(p.isClaudeCode() ? LaunchConfig::Backend::ClaudeCode
                             : p.isCodex()    ? LaunchConfig::Backend::Codex
                                              : LaunchConfig::Backend::LocalModel);
    showProviderStatus();
    showPersistent();
    if (!m_start)                         // still being built: the constructor does the rest
        return;
    updateSetupNote();
    probeAll();
}

QHash<QString, QStringList> LaunchPage::providerModels() const {
    QHash<QString, QStringList> all;
    for (const ProviderConfig &p : settings::current().providers) {
        if (!p.isApi())
            continue;
        QStringList ids = p.models;
        for (const QString &id : m_served.value(p.id))
            if (!ids.contains(id))
                ids << id;
        all.insert(p.id, ids);
    }
    const ProviderConfig now = currentProvider();
    const QString typed = m_model->currentText().trimmed();
    if (now.isApi() && !typed.isEmpty() && !all[now.id].contains(typed))
        all[now.id].prepend(typed);
    return all;
}

void LaunchPage::settingsChanged() {
    for (QNetworkReply *inFlight : std::as_const(m_probes))   // answers from old addresses or keys
        inFlight->abort();
    m_up.clear();
    m_served.clear();
    m_problem.clear();
    const QList<WorkerChoice> workers = workerChoices();
    fillProviders();
    m_shownProvider.clear();
    providerChanged();
    setWorkers(workers);
    checkSetup();
    fillPresets();
}

void LaunchPage::pluginsChanged() {
    fillPresets();
    rebuildToolRows();
}

QJsonObject LaunchPage::presetJson(const QString &key) {
    const QStringList which = key.split('\n');
    if (which.size() != 2)
        return {};
    for (const plugins::Plugin &p : plugins::usable())
        if (p.m.id == which[0])
            for (const plugins::Contribution &c : p.m.of("chat-preset"))
                if (c.id == which[1]) {
                    QJsonObject o = c.json;
                    o["plugin"] = p.m.name;
                    return o;
                }
    return {};
}

void LaunchPage::fillPresets() {
    const QString kept = m_preset->currentData().toString();
    const QSignalBlocker block(m_preset);
    m_preset->clear();
    m_preset->addItem("Nothing: choose the servers yourself", QString());
    for (const plugins::Plugin &p : plugins::usable())
        for (const plugins::Contribution &c : p.m.of("chat-preset")) {
            m_preset->addItem(QStringLiteral("%1 (%2)").arg(c.json.value("title").toString().left(60), p.m.name),
                              p.m.id + '\n' + c.id);
            m_preset->setItemData(m_preset->count() - 1, plainTip(c.json.value("description").toString()), Qt::ToolTipRole);
        }
    m_preset->setCurrentIndex(qMax(0, m_preset->findData(kept)));
    const bool any = m_preset->count() > 1;
    m_preset->parentWidget()->findChild<QLabel *>("presetLabel")->setVisible(any);
    m_preset->setVisible(any);
    if (!any)
        m_presetNote->hide();
}

void LaunchPage::presetChosen() {
    const QJsonObject preset = presetJson(m_preset->currentData().toString());
    if (preset.isEmpty()) {
        m_presetNote->hide();
        return;
    }
    QStringList missing;
    for (const QJsonValue &v : preset.value("servers").toArray()) {
        const QString name = v.toString();
        if (m_tools.contains(name))
            setToolChosen(name, true);
        else
            missing << name;
    }
    if (preset.contains("run_code"))
        m_runCode->setChecked(preset.value("run_code").toBool());
    QStringList note;
    if (const QString d = preset.value("description").toString(); !d.isEmpty())
        note << d;
    if (!missing.isEmpty())
        note << QStringLiteral("Not set up here, so left out: %1 (Add… sets a server up).").arg(missing.join(", "));
    m_presetNote->setText(note.join(' '));
    m_presetNote->setVisible(!note.isEmpty());
}

// ---- workers ---------------------------------------------------------------------------

// Who can be a worker: any provider (an API's models, Claude Code's, Codex's).
static bool canWork(const ProviderConfig &) {
    return true;
}

// The models a worker of `p` can be: (shown name, model id).
static QList<QPair<QString, QString>> workerModels(const ProviderConfig &p, const QStringList &apiModels) {
    QList<QPair<QString, QString>> list;
    if (p.isClaudeCode()) {
        for (const ClaudeModel &m : claude::models())
            list.append({QString::fromLatin1(m.name), QString::fromLatin1(m.id)});
    } else if (p.isCodex()) {
        for (const codex::Model &m : codex::models())
            list.append({m.older ? m.name + QStringLiteral(" (older)") : m.name, m.id});
    } else {
        for (const QString &id : apiModels)
            list.append({id, id});
    }
    return list;
}

// The model id a worker row's model box stands for: the chosen entry's, or what was typed.
static QString chosenModel(const QComboBox *box) {
    const QString text = box->currentText().trimmed();
    const int i = box->currentIndex();
    if (i >= 0 && box->itemText(i) == text && box->itemData(i).isValid())
        return box->itemData(i).toString();
    return text;
}


void LaunchPage::addWorkerRow(const WorkerChoice &w) {
    WorkerRow r;
    r.row = new QWidget;
    auto *h = new QHBoxLayout(r.row);
    h->setContentsMargins(0, 0, 0, 0);
    r.provider = new QComboBox;
    for (const ProviderConfig &p : settings::current().providers)
        if (canWork(p))
            r.provider->addItem(p.name, p.id);
    r.provider->setCurrentIndex(qMax(0, r.provider->findData(w.provider)));
    r.model = new QComboBox;
    r.model->setEditable(true);
    r.model->setInsertPolicy(QComboBox::NoInsert);
    r.model->setMinimumWidth(240);
    r.status = new QLabel;
    r.status->setObjectName("workerStatus");
    r.status->setMinimumWidth(90);
    r.server = new QPushButton("Start server");
    r.server->setObjectName("workerServer");
    r.server->hide();                          // until the server's state is known (showWorkerStatus)
    r.subagents = new QCheckBox("Sub-agents");
    r.subagents->setObjectName("workerSubagents");
    r.subagents->setChecked(w.subagents);
    r.subagents->setToolTip("Let this Claude worker split a task among Claude Code's own sub-agents (Claude "
                            "models, one level: they cannot start more). Each one uses your Claude plan too.");
    auto *remove = new QToolButton;
    remove->setText("✕");
    remove->setToolTip("Remove this worker");
    h->addWidget(r.provider);
    h->addWidget(r.model, 1);
    h->addWidget(r.subagents);
    h->addWidget(r.status);
    h->addWidget(r.server);
    h->addWidget(remove);
    m_workerLayout->insertWidget(m_workerRows.size(), r.row);
    m_workerRows.append(r);
    const int index = m_workerRows.size() - 1;
    fillWorkerModels(index, w.model);
    if (const ProviderConfig *p = settings::findProvider(r.provider->currentData().toString()); p && p->isApi())
        probeProvider(*p);
    showWorkerStatus();
    QWidget *rowWidget = r.row;
    connect(r.provider, &QComboBox::currentIndexChanged, this, [this, rowWidget] {
        for (int i = 0; i < m_workerRows.size(); ++i)
            if (m_workerRows[i].row == rowWidget)
                fillWorkerModels(i, QString());
        probeAll();                            // a provider not asked about yet
        updateWorkersBox();
    });
    connect(r.model, &QComboBox::currentTextChanged, this, [this] { updateWorkersBox(); });
    connect(r.server, &QPushButton::clicked, this, [this, rowWidget] {
        for (const WorkerRow &row : std::as_const(m_workerRows))
            if (row.row == rowWidget) {
                const WorkerChoice w{row.provider->currentData().toString(), chosenModel(row.model)};
                emit serverPageRequested(workerConfig(w), m_up.value(w.provider));
            }
    });
    connect(remove, &QToolButton::clicked, this, [this, rowWidget] {
        for (int i = 0; i < m_workerRows.size(); ++i)
            if (m_workerRows[i].row == rowWidget) {
                m_workerRows.removeAt(i);
                break;
            }
        rowWidget->hide();
        rowWidget->deleteLater();
        updateWorkersBox();
    });
}

void LaunchPage::fillWorkerModels(int row, const QString &keep) {
    WorkerRow &r = m_workerRows[row];
    r.model->clear();
    if (const ProviderConfig *p = settings::findProvider(r.provider->currentData().toString()))
        for (const auto &[name, id] : workerModels(*p, providerModels().value(p->id)))
            r.model->addItem(name, id);
    // The first model no other row has, unless one was asked for.
    int pick = keep.isEmpty() ? -1 : r.model->findData(keep);
    for (int i = 0; pick < 0 && keep.isEmpty() && i < r.model->count(); ++i)
        if (!takenByOtherRow(row, r.provider->currentData().toString(), r.model->itemData(i).toString()))
            pick = i;
    if (pick >= 0)
        r.model->setCurrentIndex(pick);
    else if (!keep.isEmpty())
        r.model->setCurrentText(keep);
}

// Is (provider, model) the choice of a worker row other than `row`?
bool LaunchPage::takenByOtherRow(int row, const QString &provider, const QString &model) const {
    for (int i = 0; i < m_workerRows.size(); ++i)
        if (i != row && m_workerRows[i].provider->currentData().toString() == provider &&
            chosenModel(m_workerRows[i].model) == model)
            return true;
    return false;
}

// A provider and model no row has yet, for Add worker; empty if every one is taken.
WorkerChoice LaunchPage::unusedWorker() const {
    for (const ProviderConfig &p : settings::current().providers) {
        if (!canWork(p))
            continue;
        for (const auto &pair : workerModels(p, providerModels().value(p.id)))
            if (!takenByOtherRow(-1, p.id, pair.second))
                return {p.id, pair.second};
    }
    return {};
}

QList<WorkerChoice> LaunchPage::workerChoices() const {
    QList<WorkerChoice> list;
    for (const WorkerRow &r : m_workerRows) {
        const ProviderConfig *p = settings::findProvider(r.provider->currentData().toString());
        const WorkerChoice w{r.provider->currentData().toString(), chosenModel(r.model),
                             p && p->isCli() && r.subagents->isChecked()};
        if (!w.provider.isEmpty() && !w.model.isEmpty() && !list.contains(w))
            list.append(w);
    }
    return list;
}

void LaunchPage::setWorkers(const QList<WorkerChoice> &workers) {
    for (const WorkerRow &r : std::as_const(m_workerRows)) {
        r.row->hide();
        r.row->deleteLater();
    }
    m_workerRows.clear();
    QList<WorkerChoice> added;
    for (const WorkerChoice &w : workers)
        if (const ProviderConfig *p = settings::findProvider(w.provider); p && canWork(*p) && !added.contains(w)) {
            added << w;
            addWorkerRow(w);
        }
    updateWorkersBox();
}

void LaunchPage::updateWorkersBox() {
    const bool any = std::any_of(settings::current().providers.cbegin(), settings::current().providers.cend(),
                                 [](const ProviderConfig &p) { return canWork(p); });
    // A model that is already a worker is greyed out in the other rows' lists.
    for (int row = 0; row < m_workerRows.size(); ++row) {
        const WorkerRow &r = m_workerRows[row];
        auto *items = qobject_cast<QStandardItemModel *>(r.model->model());
        const QString typed = r.model->currentText();   // a change to an entry resets the box's text to it
        for (int i = 0; items && i < r.model->count(); ++i) {
            QStandardItem *item = items->item(i);
            const bool free = !takenByOtherRow(row, r.provider->currentData().toString(), r.model->itemData(i).toString());
            if (item && item->isEnabled() != free)
                item->setEnabled(free);
        }
        if (r.model->currentText() != typed) {
            const QSignalBlocker block(r.model);
            r.model->setEditText(typed);
        }
    }
    const bool more = any && !unusedWorker().provider.isEmpty();
    m_addWorker->setEnabled(more);
    m_addWorker->setToolTip(more ? "Another model the one above can hand tasks to. It gets a delegate tool, and the "
                                   "worker runs the task with the same MCP servers."
                                 : "Every model there is is a worker already.");
    if (!any)
        m_workerNote->setText("Workers are other models: Claude Code, or one from an API provider (OpenAI, a local "
                              "server, …). Set one up in Settings to let the model above hand tasks to it.");
    else if (m_workerRows.isEmpty())
        m_workerNote->setText("Let the model above hand tasks to other models (Claude Code or an API provider's).");
    else
        m_workerNote->setText("The model above can hand tasks to these, with the same MCP servers.");
    showWorkerStatus();
}

// Things a new user is likely to be missing, said in plain words on the start
// page instead of surfacing later as an error in a log.
// Before the widgets go: a check still running would otherwise report back,
// from its own destructor, to a page that is half taken apart.
LaunchPage::~LaunchPage() {
    if (m_pythonProbe) {
        m_pythonProbe->disconnect(this);
        m_pythonProbe->kill();
    }
    for (QNetworkReply *reply : std::as_const(m_probes)) {
        reply->disconnect(this);
        reply->abort();
    }
    m_probes.clear();
}

void LaunchPage::checkSetup() {
    const QString python = commands::pythonProgram();
    const QProcessEnvironment env = commands::environment();
    if (m_pythonProbe) {                       // a check still running: drop it, this one is newer
        m_pythonProbe->disconnect(this);
        m_pythonProbe->kill();
        m_pythonProbe->deleteLater();
    }
    auto *probe = new QProcess(this);
    m_pythonProbe = probe;
    probe->setProcessEnvironment(env);
    const auto done = [this, probe](const QString &problem) {
        m_pythonProblem = problem;
        probe->deleteLater();
        updateSetupNote();
    };
    connect(probe, &QProcess::finished, this, [done, python](int code, QProcess::ExitStatus status) {
        const bool ok = status == QProcess::NormalExit && code == 0;
        done(ok ? QString()
                : QStringLiteral("<b>%1</b> can’t import the <b>mcp</b> package, which chats with a local model and "
                                 "scripts need. Install it with <code>%1 -m pip install -r requirements.txt</code>, "
                                 "or choose another Python in <a href='settings'>Settings</a>.")
                      .arg(python.toHtmlEscaped()));
    });
    connect(probe, &QProcess::errorOccurred, this, [done, python](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart)
            done(QStringLiteral("Python was not found (<b>%1</b>). Install Python 3, or choose the interpreter in "
                                "<a href='settings'>Settings</a>.").arg(python.toHtmlEscaped()));
    });
    probe->start(commands::resolveProgram(python, env), {"-c", "import mcp, httpx"});
}

void LaunchPage::updateSetupNote() {
    QStringList problems;
    if (!m_pythonProblem.isEmpty())
        problems << m_pythonProblem;
    // The provider's server start command, unless a server is answering anyway.
    const Command server = commands::serverCommand(config());
    if (server.isValid() && !m_up.value(currentProvider().id)) {
        const QString resolved = commands::resolveProgram(server.program, commands::environment());
        if (!QFileInfo(resolved).isExecutable())
            problems << QStringLiteral("The model server command <b>%1</b> is not installed (or not on the PATH), so "
                                       "“Start server” can’t work. Install it, or change this provider in "
                                       "<a href='settings'>Settings</a>.")
                            .arg(server.program.toHtmlEscaped());
    }
    m_setupNote->setText(problems.join("<br><br>"));
    m_setupNote->setVisible(!problems.isEmpty());
}

// Reload the configured servers. What was chosen (and which location) is
// kept in the preferences, per server name.
void LaunchPage::rebuildToolRows() {
    QSettings settings;
    QHash<QString, ToolRow> rows;
    for (const McpTool &tool : commands::allTools()) {
        ToolRow row;
        row.chosen = settings.value("tool/" + tool.name + "/enabled", false).toBool();
        QString wanted = settings.value("tool/" + tool.name + "/location").toString();
        if (wanted.isEmpty() && settings.contains("tool/" + tool.name + "/remote"))   // setting from older builds
            wanted = settings.value("tool/" + tool.name + "/remote").toBool() ? "remote" : "local";
        const ToolLocation *loc = tool.location(wanted);
        row.location = loc ? loc->id : QString();
        row.up = m_tools.value(tool.name).up && m_tools.value(tool.name).location == row.location;
        rows.insert(tool.name, row);
    }
    m_tools = rows;
    layoutToolRows();
}

// One row per server in the session, in aligned columns: name, where it runs,
// status, Start/Log, Edit, remove. Widths follow the text, so nothing is cut off.
void LaunchPage::layoutToolRows() {
    if (m_toolRows) {
        // Not `delete`: this can run from a click on a button inside the old rows.
        m_toolBoxLayout->removeWidget(m_toolRows);
        m_toolRows->hide();
        m_toolRows->deleteLater();
    }
    for (ToolRow &row : m_tools) {
        row.where  = nullptr;
        row.status = nullptr;
        row.button = nullptr;
    }
    m_toolRows = new QWidget;
    m_toolBoxLayout->insertWidget(0, m_toolRows);
    auto *grid = new QGridLayout(m_toolRows);
    grid->setContentsMargins(0, 0, 0, 0);
    grid->setHorizontalSpacing(12);
    grid->setVerticalSpacing(6);

    int line = 0;
    if (!commands::serverState().loadError.isEmpty())
        grid->addWidget(new QLabel(QStringLiteral("<b>Could not read %1:</b> %2")
                                       .arg(mcp::configPath().toHtmlEscaped(),
                                            commands::serverState().loadError.toHtmlEscaped())),
                        line++, 0, 1, 6);

    QStringList names = m_tools.keys();
    names.sort(Qt::CaseInsensitive);
    QFont nameFont = font();
    nameFont.setWeight(QFont::DemiBold);
    const QFontMetrics fm(nameFont);
    constexpr int kNameMax = 260;   // a longer name is shortened in the middle, in full in its tooltip
    int nameWidth = 0;
    for (const QString &name : names)
        if (m_tools[name].chosen)
            nameWidth = qMax(nameWidth, qMin(kNameMax, fm.horizontalAdvance(name) + 6));

    int chosen = 0;
    for (const QString &name : names) {
        ToolRow &row = m_tools[name];
        const McpTool *tool = commands::findTool(name);
        if (!row.chosen || !tool)
            continue;
        ++chosen;
        auto *label = new QLabel(fm.elidedText(name, Qt::ElideMiddle, kNameMax));
        label->setFont(nameFont);
        label->setObjectName("toolName");
        label->setMinimumWidth(nameWidth);
        label->setToolTip(tool->description.isEmpty() ? name : QStringLiteral("%1 — %2").arg(name, tool->description));
        if (const QString plugin = neededPlugin(name, row.location).first; !plugin.isEmpty()) {
            label->setText(label->text() + QStringLiteral(" ◆"));
            label->setToolTip(label->toolTip() + QStringLiteral("\nUses the %1 plugin (◆).").arg(plugin));
        }

        // Where it runs, in a word ("Local", "Remote"): the rest of a location's
        // label ("Local · Ghidra on this Mac") repeats the name, so it is in the tooltip.
        const auto shortLabel = [](const ToolLocation &loc) { return loc.label.section(QStringLiteral(" · "), 0, 0); };
        QWidget *where = nullptr;
        if (tool->locations.size() > 1) {
            row.where = new QComboBox;
            row.where->setSizeAdjustPolicy(QComboBox::AdjustToContents);
            for (const ToolLocation &loc : tool->locations) {
                row.where->addItem(shortLabel(loc), loc.id);
                row.where->setItemData(row.where->count() - 1, loc.label, Qt::ToolTipRole);
            }
            row.where->setCurrentIndex(qMax(0, row.where->findData(row.location)));
            row.where->setToolTip("Where this server runs: " + tool->location(row.location)->label);
            row.where->ensurePolished();       // the stylesheet's arrow padding is not in the size hint
            row.where->setMinimumWidth(row.where->sizeHint().width() + 16);
            connect(row.where, &QComboBox::currentIndexChanged, this, [this, name] { toolLocationChanged(name); });
            where = row.where;
        } else {
            const ToolLocation *loc = tool->location(row.location);
            auto *only = new QLabel(loc ? shortLabel(*loc) : QString());
            only->setObjectName("subtle");
            only->setToolTip(loc ? loc->label : QString());
            where = only;
        }

        row.status = new QLabel;
        row.status->setTextFormat(Qt::RichText);
        row.button = new QPushButton;
        connect(row.button, &QPushButton::clicked, this, [this, name] {
            emit toolPageRequested(name, toolLocationId(name), m_tools[name].up);
        });
        auto *edit = new QToolButton;
        edit->setText("Edit");
        edit->setToolTip("Change this server's settings");
        connect(edit, &QToolButton::clicked, this, [this, name] { editServer(name); });
        auto *remove = new QToolButton;
        remove->setText("✕");
        remove->setObjectName("removeTool");
        remove->setToolTip("Leave this server out of the session (it stays in the Add menu)");
        connect(remove, &QToolButton::clicked, this, [this, name] { setToolChosen(name, false); });

        grid->addWidget(label, line, 0);
        grid->addWidget(where, line, 1);
        grid->addWidget(row.status, line, 2);
        grid->addWidget(row.button, line, 3);
        grid->addWidget(edit, line, 4);
        grid->addWidget(remove, line, 5);
        ++line;
        setToolStatus(name, row.up);
    }
    grid->setColumnStretch(2, 1);

    const int total = int(m_tools.size());
    if (total == 0)
        m_toolNote->setText("No MCP servers set up yet. Add one: the New server form has presets.");
    else if (chosen == 0)
        m_toolNote->setText(QStringLiteral("None in this session. Add the ones it should use (%1 set up).").arg(total));
    else
        m_toolNote->setText(chosen == total ? QStringLiteral("All your servers are in this session.")
                                            : QStringLiteral("%1 more set up, in the Add menu.").arg(total - chosen));
    m_toolRows->setVisible(chosen > 0 || !commands::serverState().loadError.isEmpty());
}

void LaunchPage::setToolChosen(const QString &name, bool chosen) {
    if (!m_tools.contains(name))
        return;
    m_tools[name].chosen = chosen;
    QSettings().setValue("tool/" + name + "/enabled", chosen);
    layoutToolRows();
    if (chosen)
        probeTool(name);
}

// The Add menu: the servers not in the session, then new ones, then editing any.
void LaunchPage::fillAddToolMenu() {
    m_addToolMenu->clear();
    QStringList names = m_tools.keys();
    names.sort(Qt::CaseInsensitive);
    const QFontMetrics fm(m_addToolMenu->font());
    int offered = 0;
    for (const QString &name : names) {
        if (m_tools[name].chosen)
            continue;
        const McpTool *tool = commands::findTool(name);
        const QString about = tool ? tool->description : QString();
        QAction *a = m_addToolMenu->addAction(
            about.isEmpty() ? name : QStringLiteral("%1   —   %2").arg(name, fm.elidedText(about, Qt::ElideRight, 320)),
            this, [this, name] { setToolChosen(name, true); });
        a->setToolTip(about);
        ++offered;
    }
    if (offered == 0) {
        QAction *none = m_addToolMenu->addAction(m_tools.isEmpty() ? "No servers set up yet"
                                                                   : "All your servers are in this session");
        none->setEnabled(false);
    }
    m_addToolMenu->addSeparator();
    m_addToolMenu->addAction("New MCP server…", this, [this] { editServer(QString()); });
    m_addToolMenu->addAction("Import JSON…", this, &LaunchPage::importServers);
    if (!names.isEmpty()) {
        QMenu *editMenu = m_addToolMenu->addMenu("Edit a server");
        for (const QString &name : names)
            editMenu->addAction(name, this, [this, name] { editServer(name); });
    }
}

void LaunchPage::editServer(const QString &name) {
    QList<ServerConfig> all = commands::servers();
    int index = -1;
    QStringList others;
    for (int i = 0; i < all.size(); ++i) {
        if (all[i].name == name && !name.isEmpty())
            index = i;
        else
            others << all[i].name;
    }
    ServerDialog dlg(index >= 0 ? all[index] : ServerConfig{}, others, index < 0, this);
    if (dlg.exec() != QDialog::Accepted)
        return;
    if (dlg.deleteRequested())
        all.removeAt(index);
    else if (index >= 0)
        all[index] = dlg.server();
    else {
        all.append(dlg.server());
        QSettings().setValue("tool/" + dlg.server().name + "/enabled", true);   // a new server joins the session
    }
    applyServers(all);
}

void LaunchPage::importServers() {
    const QList<ServerConfig> imported = ServerDialog::importJson(this);
    if (imported.isEmpty())
        return;
    QList<ServerConfig> all = commands::servers();
    for (const ServerConfig &s : imported) {
        int existing = -1;
        for (int i = 0; i < all.size(); ++i)
            if (all[i].name == s.name)
                existing = i;
        if (existing < 0) {
            all.append(s);
        } else if (QMessageBox::question(this, "Replace server",
                                         QStringLiteral("There is already a server called \"%1\". Replace it?").arg(s.name)) ==
                   QMessageBox::Yes) {
            all[existing] = s;
        }
    }
    applyServers(all);
}

// Save the edited list (mcp_servers.json) and show it.
void LaunchPage::applyServers(const QList<ServerConfig> &servers) {
    // Keep the on-screen order the same as the file's (JSON objects are sorted by key).
    QList<ServerConfig> sorted = servers;
    std::sort(sorted.begin(), sorted.end(), [](const ServerConfig &a, const ServerConfig &b) { return a.name < b.name; });
    QString error;
    if (!commands::setServers(sorted, &error)) {
        QMessageBox::warning(this, "Can't save", QStringLiteral("Could not write %1:\n%2").arg(mcp::configPath(), error));
        return;
    }
    rebuildToolRows();
    emit toolsChanged();
    probeAll();
}

void LaunchPage::showPersistent() {
    if (!m_persistent)
        return;
    const bool can = currentProvider().isCodex() && codex::hasPersistent(modelId());
    m_persistent->setVisible(can);
    if (!can)
        m_persistent->setChecked(false);
}

LaunchConfig LaunchPage::config() const {
    LaunchConfig c;
    const ProviderConfig p = currentProvider();
    c.provider = p.id;
    c.backend  = p.isClaudeCode() ? LaunchConfig::Backend::ClaudeCode
               : p.isCodex()      ? LaunchConfig::Backend::Codex
                                  : LaunchConfig::Backend::LocalModel;
    if (p.isClaudeCode())
        c.claudeModel = modelId();
    else
        c.model = modelId();
    c.effort  = effort::clamp(m_effort->level(), c.backend);
    c.persistent = c.backend == LaunchConfig::Backend::Codex && !m_persistent->isHidden() && m_persistent->isChecked();
    c.workers = workerChoices();
    c.mode  = m_scriptMode->isChecked() ? LaunchConfig::PromptMode::Script : LaunchConfig::PromptMode::Chat;
    c.runCode = c.mode == LaunchConfig::PromptMode::Chat && m_runCode->isChecked();
    if (c.mode == LaunchConfig::PromptMode::Chat && m_preset && !m_preset->isHidden())
        c.preset = m_preset->currentData().toString();
    for (auto it = m_tools.cbegin(); it != m_tools.cend(); ++it)
        if (it->chosen)
            c.tools.append({it.key(), it->location});
    if (m_scriptGen->isChecked()) {
        c.scriptSource = LaunchConfig::ScriptSource::Generate;
        c.scriptPrompt = m_scriptPrompt->toPlainText().trimmed();
        c.scriptPath   = commands::scriptsDir() + "/gen_" +
                         QDateTime::currentDateTime().toString("yyyyMMdd_HHmmss") + ".py";
    } else {
        c.scriptSource = LaunchConfig::ScriptSource::ExistingFile;
        c.scriptPath   = m_scriptPath->text().trimmed();
    }
    return c;
}

// Checks, questions and bookkeeping shared by Start and Continue.
bool LaunchPage::confirmStart(const LaunchConfig &c) {
    QString why;
    if (!validate(c, &why)) {
        QMessageBox::warning(this, "Can't start", why);
        return false;
    }
    // A ticked tool whose service isn't reachable would give a session
    // with (almost) none of its tools: say so before starting.
    QStringList down;
    for (const ToolChoice &choice : c.tools) {
        const McpTool *tool = commands::findTool(choice.name);
        const ToolLocation *loc = tool ? tool->location(choice.location) : nullptr;
        if (loc && !loc->healthUrl.isEmpty() && !m_tools[choice.name].up)
            down << QStringLiteral("%1 (%2)").arg(choice.name, loc->label);
    }
    // A worker whose model server is not running would fail every task it is given.
    QStringList idle;
    for (const WorkerChoice &w : c.workers)
        if (const ProviderConfig *p = settings::findProvider(w.provider);
            p && commands::isLocal(*p) && m_up.contains(p->id) && !m_up.value(p->id))
            idle << QStringLiteral("%1 (%2)").arg(w.model.section('/', -1), p->name);
    if (!idle.isEmpty() &&
        QMessageBox::question(this, "Worker not running",
                              "The model server of this worker is not running:\n  " + idle.join("\n  ") +
                              "\n\nTasks handed to it will fail until it is started (Start server, next to it). "
                              "Start the session anyway?") != QMessageBox::Yes)
        return false;
    if (!down.isEmpty() &&
        QMessageBox::question(this, "Service not running",
                              "Not reachable right now:\n  " + down.join("\n  ") +
                              "\n\nIts tools will be missing from this session. Start anyway?") != QMessageBox::Yes)
        return false;
    QSettings s;
    s.setValue("provider", c.provider);
    s.setValue("model/" + c.provider, modelId());   // the id: a name can't be told apart from a typed id
    s.setValue("effort", m_effort->level());
    QJsonArray workers;
    for (const WorkerChoice &w : c.workers)
        workers.append(w.toJson());
    s.setValue("workers", QJsonDocument(workers).toJson(QJsonDocument::Compact));
    s.setValue("scriptPath", m_scriptPath->text());
    s.setValue("scriptPrompt", m_scriptPrompt->toPlainText());
    return true;
}

void LaunchPage::setConfig(const LaunchConfig &config) {
    const LaunchConfig c = commands::resolved(config);
    if (m_provider->findData(c.provider) >= 0 && m_provider->currentData().toString() != c.provider)
        m_provider->setCurrentIndex(m_provider->findData(c.provider));   // fills its models
    showModel(c.backend == LaunchConfig::Backend::ClaudeCode ? c.claudeModel : c.model);
    m_effort->setBackend(c.backend);
    m_effort->setLevel(c.effort);
    setWorkers(c.workers);
    if (c.mode == LaunchConfig::PromptMode::Chat)
        m_runCode->setChecked(c.runCode);
    QSettings settings;
    for (auto it = m_tools.begin(); it != m_tools.end(); ++it) {
        const auto chosen = std::find_if(c.tools.cbegin(), c.tools.cend(),
                                         [&](const ToolChoice &t) { return t.name == it.key(); });
        it->chosen = chosen != c.tools.cend();
        settings.setValue("tool/" + it.key() + "/enabled", it->chosen);
        const McpTool *tool = commands::findTool(it.key());
        if (it->chosen && tool && tool->location(chosen->location) &&
            tool->location(chosen->location)->id == chosen->location && it->location != chosen->location) {
            it->location = chosen->location;
            it->up = false;
            settings.setValue("tool/" + it.key() + "/location", it->location);
        }
    }
    layoutToolRows();
}

void LaunchPage::setOpenConversation(bool open, const QString &title) {
    const QString shown = title.size() > 32 ? title.left(31) + "…" : title;
    m_continue->setText(shown.isEmpty() ? QStringLiteral("Continue chat") : QStringLiteral("Continue “%1”").arg(shown));
    m_continue->setVisible(open);
    m_start->setText(open ? "Start new" : "Start");
}

bool LaunchPage::validate(const LaunchConfig &c, QString *why) const {
    const bool cli = c.backend != LaunchConfig::Backend::LocalModel;
    if (cli && c.mode == LaunchConfig::PromptMode::Script) {
        *why = "Scripts run against an API provider (a local server, OpenAI, …). Pick one of those to run a "
               "script, or \"Chat\" to talk to Claude Code or Codex.";
        return false;
    }
    for (const WorkerChoice &w : c.workers)
        if (!settings::findProvider(w.provider)) {
            *why = "A worker uses a provider that is no longer set up. Remove it, or set the provider up again in "
                   "Settings.";
            return false;
        }
    if (c.backend == LaunchConfig::Backend::ClaudeCode && commands::findClaude().isEmpty()) {
        *why = "The claude command was not found. Install Claude Code, or choose it in Settings.";
        return false;
    }
    if (c.backend == LaunchConfig::Backend::Codex && commands::findCodex().isEmpty()) {
        *why = "The codex command was not found. Install it (npm install -g @openai/codex) and sign in with "
               "codex login.";
        return false;
    }
    if (!cli && c.model.isEmpty()) { *why = "Pick or type a model."; return false; }
    if (c.mode == LaunchConfig::PromptMode::Script) {
        if (c.scriptSource == LaunchConfig::ScriptSource::ExistingFile && !QFile::exists(c.scriptPath)) {
            *why = c.scriptPath.isEmpty() ? "Choose the script to run." : "Script not found:\n" + c.scriptPath;
            return false;
        }
        if (c.scriptSource == LaunchConfig::ScriptSource::Generate && c.scriptPrompt.isEmpty()) {
            *why = "Describe what the script should do.";
            return false;
        }
    }
    return true;
}

void LaunchPage::updateScriptWidgets() {
    const bool script = m_scriptMode->isChecked();
    m_scriptBox->setVisible(script);          // only what the chosen way of prompting needs
    if (m_runCode)
        m_runCode->setVisible(!script);       // the code runner asks you in the chat: chats only
    const bool gen = m_scriptGen->isChecked();
    m_scriptPath->setEnabled(!gen);
    m_browse->setEnabled(!gen);
    m_scriptPrompt->setEnabled(gen);
}

// ---- probing ------------------------------------------------------------------

void LaunchPage::showEvent(QShowEvent *event) {
    QWidget::showEvent(event);
    probeAll();
    m_probeTimer.start();
}

void LaunchPage::hideEvent(QHideEvent *event) {
    QWidget::hideEvent(event);
    m_probeTimer.stop();
}

void LaunchPage::probeAll() {
    // The chosen provider and the workers' ones: a local server is watched all
    // the time (it may be started or stopped at any moment); a service
    // elsewhere is asked once.
    QStringList asked;
    QList<ProviderConfig> providers{currentProvider()};
    for (const WorkerChoice &w : workerChoices())
        if (const ProviderConfig *p = settings::findProvider(w.provider))
            providers.append(*p);
    for (const ProviderConfig &p : providers) {
        if (asked.contains(p.id) || !p.isApi() || (!commands::isLocal(p) && m_up.contains(p.id)))
            continue;
        asked << p.id;
        probeProvider(p);
    }

    for (auto it = m_tools.cbegin(); it != m_tools.cend(); ++it)   // only the servers in the session
        if (it->chosen)
            probeTool(it.key());
}

void LaunchPage::probeProvider(const ProviderConfig &p) {
    const QString key = "provider/" + p.id;
    if (m_probes.contains(key))   // previous probe still in flight
        return;
    const QString url = commands::serverBaseUrl(p) + "/models";
    QNetworkRequest req{QUrl(url)};
    req.setTransferTimeout(url.startsWith(QLatin1String("https")) ? 8000 : 1500);
    if (!p.apiKey.isEmpty())
        req.setRawHeader("Authorization", "Bearer " + p.apiKey.toUtf8());
    QNetworkReply *reply = m_net->get(req);
    m_probes.insert(key, reply);
    const QString id = p.id;
    connect(reply, &QNetworkReply::finished, this, [this, key, reply, id] {
        if (m_probes.value(key) == reply)
            m_probes.remove(key);
        reply->deleteLater();
        if (reply->error() == QNetworkReply::OperationCanceledError)   // the settings changed meanwhile
            return;
        const int http = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (reply->error() != QNetworkReply::NoError) {
            const QString why = http == 401 || http == 403 ? QStringLiteral("the API key was not accepted")
                              : http ? QStringLiteral("it answered with HTTP %1").arg(http)
                                     : reply->errorString();
            setProviderStatus(id, false, {}, why);
            return;
        }
        QStringList ids;
        const QJsonArray data = QJsonDocument::fromJson(reply->readAll()).object()["data"].toArray();
        for (const QJsonValue &v : data)
            ids << v.toObject()["id"].toString();
        setProviderStatus(id, true, ids, {});
    });
}

// Empty if there is no such server (any more).
QString LaunchPage::toolLocationId(const QString &name) const {
    const auto it = m_tools.constFind(name);
    return it == m_tools.constEnd() ? QString() : it->location;
}

// Probe the location currently selected for `name`. The reply is keyed by
// tool AND location, and dropped if the dropdown moved on meanwhile, so one
// location's answer can never be shown as another's status.
void LaunchPage::probeTool(const QString &name) {
    const McpTool *tool = commands::findTool(name);
    const ToolLocation *loc = tool ? tool->location(toolLocationId(name)) : nullptr;
    if (!loc || loc->healthUrl.isEmpty())   // nothing to probe: starts with the session
        return;
    const QString locId = loc->id;
    const QString key   = name + '/' + locId;
    if (m_probes.contains(key))             // previous probe still in flight
        return;
    QNetworkRequest req{QUrl(loc->healthUrl)};
    req.setTransferTimeout(1500);
    QNetworkReply *reply = m_net->get(req);
    m_probes.insert(key, reply);
    connect(reply, &QNetworkReply::finished, this, [this, key, name, locId, reply] {
        m_probes.remove(key);
        reply->deleteLater();
        if (toolLocationId(name) != locId)   // dropdown moved on, or the row is gone
            return;
        // Any HTTP status means something answered on the port; only
        // transport-level failures (refused, timeout) count as down.
        const bool answered = reply->error() == QNetworkReply::NoError ||
                              reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).isValid();
        setToolStatus(name, answered);
    });
}

void LaunchPage::toolLocationChanged(const QString &name) {
    ToolRow &row = m_tools[name];
    if (row.where) {
        row.location = row.where->currentData().toString();
        row.where->setToolTip("Where this server runs: " + row.where->currentData(Qt::ToolTipRole).toString());
    }
    QSettings().setValue("tool/" + name + "/location", row.location);
    setToolStatus(name, false);   // not known to be up until the new location answers
    probeTool(name);
}

void LaunchPage::setProviderStatus(const QString &providerId, bool up, const QStringList &models,
                                   const QString &error) {
    const bool was = m_up.value(providerId);
    const bool known = m_up.contains(providerId);
    m_up[providerId] = up;
    m_problem[providerId] = error;
    if (up) {
        m_served[providerId] = models;
        const ProviderConfig p = currentProvider();
        // down→up: a local server's models go into the list (a cloud service's
        // can be many: Settings > Get models picks the ones to show).
        if (p.id == providerId && (!was || !known) && (commands::isLocal(p) || p.models.isEmpty())) {
            const QSignalBlocker block(m_model);
            const QString typed = m_model->currentText().trimmed();
            for (const QString &id : models)
                if (m_model->findData(id) < 0)
                    m_model->addItem(id, id);
            if (commands::isLocal(p) && !models.isEmpty() && !models.contains(typed))
                showModel(models.first());
        }
    }
    if (providerId == currentProvider().id)
        showProviderStatus();
    showWorkerStatus();
    if (was != up || !known)
        updateSetupNote();
}

LaunchConfig LaunchPage::workerConfig(const WorkerChoice &w) const {
    LaunchConfig c = config();
    c.provider = w.provider;
    c.model = w.model;
    c.workers.clear();
    return commands::resolved(c);
}

void LaunchPage::showWorkerStatus() {
    for (int row = 0; row < m_workerRows.size(); ++row) {
        const WorkerRow &r = m_workerRows[row];
        const ProviderConfig *p = settings::findProvider(r.provider->currentData().toString());
        r.subagents->setVisible(p && p->isCli());   // Claude Code and Codex have sub-agents of their own
        if (!p) {
            r.status->clear();
            r.server->hide();
            continue;
        }
        // Typed into the box: the list greys out models already taken, typing does not.
        bool twice = false;
        for (int i = 0; i < row && !twice; ++i)
            twice = m_workerRows[i].provider->currentData() == r.provider->currentData() &&
                    chosenModel(m_workerRows[i].model) == chosenModel(r.model);
        if (twice) {
            r.status->setText(QStringLiteral("%1 already a worker").arg(kRedDot));
            r.status->setToolTip(QStringLiteral("Another row has this model: it counts once."));
            r.server->hide();
            continue;
        }
        if (p->isCodex()) {
            const QString path = commands::findCodex();
            r.status->setText(path.isEmpty() ? QStringLiteral("%1 codex not found").arg(kRedDot)
                                             : QStringLiteral("%1 on your ChatGPT login").arg(kGreenDot));
            r.status->setToolTip(path.isEmpty() ? QStringLiteral("Install it: npm install -g @openai/codex, then codex login.")
                                                : QStringLiteral("Runs as OpenAI Codex (%1), on your ChatGPT login, with "
                                                                 "the session's MCP servers.").arg(path));
            r.server->hide();
            continue;
        }
        if (p->isClaudeCode()) {
            const QString path = commands::findClaude();
            r.status->setText(path.isEmpty() ? QStringLiteral("%1 claude not found").arg(kRedDot)
                                             : QStringLiteral("%1 on your login").arg(kGreenDot));
            r.status->setToolTip(path.isEmpty() ? QStringLiteral("Install Claude Code, or set where it is in Settings.")
                                                : QStringLiteral("Runs as Claude Code (%1), on your Claude login, "
                                                                 "with the session's MCP servers.").arg(path));
            r.server->hide();
            continue;
        }
        const bool local = commands::isLocal(*p);
        const QString model = chosenModel(r.model);
        const QStringList served = m_served.value(p->id);
        QString text, tip = served.join('\n');
        if (!m_up.contains(p->id)) {
            text = QStringLiteral("<span style='color:%1'>●</span> checking…").arg(style::subtleColor());
        } else if (m_up.value(p->id)) {
            // A local server serves the model it was started with: say if that is another one.
            if (local && !model.isEmpty() && !served.isEmpty() && !served.contains(model)) {
                text = QStringLiteral("%1 running %2").arg(kGreenDot, served.first().section('/', -1).toHtmlEscaped());
                tip = QStringLiteral("The server at %1 serves %2, not %3. Stop it (Server log > Stop) and start it "
                                     "with this model, or pick the model it serves.")
                          .arg(commands::serverBaseUrl(*p), served.join(", "), model);
            } else {
                text = QStringLiteral("%1 %2").arg(kGreenDot, local ? QStringLiteral("running") : QStringLiteral("connected"));
            }
        } else {
            text = QStringLiteral("%1 %2").arg(kRedDot, local ? QStringLiteral("not running") : QStringLiteral("can’t reach"));
            tip = local ? QStringLiteral("Nothing answers at %1.").arg(commands::serverBaseUrl(*p))
                        : m_problem.value(p->id);
        }
        r.status->setText(text);
        r.status->setToolTip(tip);
        const bool up = m_up.value(p->id);
        r.server->setText(up ? "Server log" : "Start server");
        // Nothing to start for a service elsewhere, or without a start command.
        r.server->setVisible(local && m_up.contains(p->id) && (up || !p->startCommand.trimmed().isEmpty()));
    }
}

void LaunchPage::showProviderStatus() {
    const ProviderConfig p = currentProvider();
    if (p.isClaudeCode()) {
        const QString path = commands::findClaude();
        m_providerStatus->setText(path.isEmpty() ? QStringLiteral("%1 claude command not found").arg(kRedDot)
                                                 : QStringLiteral("%1 claude command found").arg(kGreenDot));
        m_providerStatus->setToolTip(path);   // the path can be long (e.g. inside a VS Code extension)
        m_serverButton->hide();
        return;
    }
    if (p.isCodex()) {
        const QString path = commands::findCodex();
        m_providerStatus->setText(path.isEmpty() ? QStringLiteral("%1 codex command not found").arg(kRedDot)
                                                 : QStringLiteral("%1 codex command found").arg(kGreenDot));
        m_providerStatus->setToolTip(path.isEmpty() ? QStringLiteral("npm install -g @openai/codex, then codex login")
                                                    : path);
        m_serverButton->hide();
        return;
    }
    const bool local = commands::isLocal(p);
    const QString where = local ? QStringLiteral("%1:%2").arg(commands::serverHost(p)).arg(commands::serverPort(p))
                                : commands::serverHost(p);
    const QStringList models = m_served.value(p.id);
    if (!m_up.contains(p.id)) {
        m_providerStatus->setText(QStringLiteral("<span style='color:%1'>●</span> checking %2…")
                                      .arg(style::subtleColor(), where));
    } else if (m_up.value(p.id)) {
        // Some servers serve one model, others list everything they have.
        const QString serving = models.size() <= 2 ? models.join(", ") : QStringLiteral("%1 models").arg(models.size());
        m_providerStatus->setText(local ? QStringLiteral("%1 running on %2 — %3").arg(kGreenDot, where, serving)
                                        : QStringLiteral("%1 connected to %2 · %3").arg(kGreenDot, where, serving));
    } else if (local) {
        m_providerStatus->setText(QStringLiteral("%1 not running on %2").arg(kRedDot, where));
    } else {
        m_providerStatus->setText(QStringLiteral("%1 can’t reach %2: %3")
                                      .arg(kRedDot, where, m_problem.value(p.id).toHtmlEscaped()));
    }
    m_providerStatus->setToolTip(models.join('\n'));
    const bool up = m_up.value(p.id);
    m_serverButton->setText(up ? "Server log" : "Start server");
    // Nothing to start for a service elsewhere, or without a start command.
    m_serverButton->setVisible(local && (up || !p.startCommand.trimmed().isEmpty()));
}

void LaunchPage::setToolStatus(const QString &name, bool up) {
    if (!m_tools.contains(name))
        return;
    ToolRow &row = m_tools[name];
    const McpTool *tool = commands::findTool(name);
    const ToolLocation *loc = tool ? tool->location(toolLocationId(name)) : nullptr;
    // A server made from a plugin's preset needs the plugin: said on its row, with ⚠ if it can't.
    const auto [plugin, missing] = neededPlugin(name, toolLocationId(name));
    const auto pluginNote = [&, plugin = plugin, missing = missing] {
        if (!row.status || plugin.isEmpty())
            return;
        if (!missing.isEmpty()) {
            // Short on the row (a long plugin name cut it off); the whole of it in the tooltip.
            row.status->setText(QStringLiteral("%1 ⚠ needs a plugin").arg(kRedDot));
            row.status->setToolTip(plainTip(QStringLiteral("This server runs files of the %1 plugin (%2). Settings "
                                                           "→ Plugins installs it or turns it on.").arg(plugin, missing)));
        } else {
            row.status->setToolTip((row.status->toolTip().isEmpty() ? QString() : row.status->toolTip() + '\n') +
                                   QStringLiteral("Uses the %1 plugin.").arg(plugin));
        }
    };
    if (!loc || loc->healthUrl.isEmpty()) {   // the MCP server is the tool; nothing to run first
        row.up = true;
        if (row.status) {
            row.status->setText(QStringLiteral("%1 starts with the session").arg(kGreenDot));
            row.status->setToolTip(QString());
            row.button->hide();
            pluginNote();
        }
        return;
    }
    row.up = up;
    if (!row.status)                          // not in the session: nothing on screen
        return;
    // Short, so it is never cut off; the address is in the tooltip.
    const QString addr = QUrl(loc->healthUrl).toString(QUrl::RemoveScheme | QUrl::RemovePath).mid(2);
    row.status->setText(up ? QStringLiteral("%1 service running").arg(kGreenDot)
                           : QStringLiteral("%1 service not running").arg(kRedDot));
    row.status->setToolTip(QStringLiteral("%1 service at %2").arg(loc->label, addr));
    row.button->setText(up ? "Log" : "Start");
    row.button->setVisible(up || loc->start.isValid());
    pluginNote();
}
