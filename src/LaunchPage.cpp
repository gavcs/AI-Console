#include "LaunchPage.h"

#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QDir>
#include <QFileDialog>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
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
#include "ServerDialog.h"
#include "Style.h"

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
    auto *effortRow = new QHBoxLayout;
    effortRow->addWidget(m_effort);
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
    m_effort->setLevel(effort::clamp(settings.value("effort").toString(),
                                     currentProvider().isClaudeCode() ? LaunchConfig::Backend::ClaudeCode
                                                                      : LaunchConfig::Backend::LocalModel));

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
        const ProviderConfig *p = settings::firstApiProvider();
        addWorkerRow({p ? p->id : QString(), QString()});
        updateWorkersBox();
    });
    auto *workerButtons = new QHBoxLayout;
    workerButtons->addWidget(m_workerNote, 1);
    workerButtons->addWidget(m_addWorker, 0, Qt::AlignTop);
    m_workerLayout->addLayout(workerButtons);
    QList<WorkerChoice> savedWorkers;
    for (const QJsonValue &v : QJsonDocument::fromJson(settings.value("workers").toByteArray()).array())
        savedWorkers.append({v.toObject()["provider"].toString(), v.toObject()["model"].toString()});
    setWorkers(savedWorkers);

    // ---- tools ------------------------------------------------------------
    // Rows come from the user's mcp_servers.json; nothing is built in.
    auto *toolBox = new QGroupBox("MCP servers");
    m_toolBoxLayout = new QVBoxLayout(toolBox);
    auto *addServer    = new QPushButton("Add MCP server…");
    auto *importServer = new QPushButton("Import JSON…");
    connect(addServer,    &QPushButton::clicked, this, [this] { editServer(QString()); });
    connect(importServer, &QPushButton::clicked, this, &LaunchPage::importServers);
    auto *toolButtons = new QHBoxLayout;
    toolButtons->addWidget(addServer);
    toolButtons->addWidget(importServer);
    toolButtons->addStretch();
    m_toolBoxLayout->addLayout(toolButtons);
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
        if (confirmStart(c))
            emit startRequested(c);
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
    return currentProvider().isClaudeCode() ? claude::idFor(typed) : typed;
}

void LaunchPage::showModel(const QString &id) {
    const int listed = m_model->findData(currentProvider().isClaudeCode() ? claude::idFor(id) : id);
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
        settings.setValue("model/" + m_shownProvider, m_model->currentText().trimmed());
    m_shownProvider = p.id;

    const QSignalBlocker block(m_model);
    m_model->clear();
    if (p.isClaudeCode()) {
        m_model->addItem(QString(), QString());   // empty = Claude Code's own default
        for (const ClaudeModel &m : claude::models())
            m_model->addItem(QString::fromLatin1(m.name), QString::fromLatin1(m.id));
        m_model->lineEdit()->setPlaceholderText("Claude Code's default");
        m_model->setToolTip("Which Claude answers. Pick one by name, type any other model name or alias, "
                            "or leave it empty for Claude Code's own default.");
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
    if (!remembered.isEmpty() || p.isClaudeCode())
        showModel(remembered);
    else if (m_model->count())
        m_model->setCurrentIndex(0);
    if (m_effort)
        m_effort->setBackend(p.isClaudeCode() ? LaunchConfig::Backend::ClaudeCode : LaunchConfig::Backend::LocalModel);
    showProviderStatus();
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
}

// ---- workers ---------------------------------------------------------------------------

void LaunchPage::addWorkerRow(const WorkerChoice &w) {
    WorkerRow r;
    r.row = new QWidget;
    auto *h = new QHBoxLayout(r.row);
    h->setContentsMargins(0, 0, 0, 0);
    r.provider = new QComboBox;
    for (const ProviderConfig &p : settings::current().providers)
        if (p.isApi())
            r.provider->addItem(p.name, p.id);
    r.provider->setCurrentIndex(qMax(0, r.provider->findData(w.provider)));
    r.model = new QComboBox;
    r.model->setEditable(true);
    r.model->setInsertPolicy(QComboBox::NoInsert);
    r.model->setMinimumWidth(240);
    auto *remove = new QToolButton;
    remove->setText("✕");
    remove->setToolTip("Remove this worker");
    h->addWidget(r.provider);
    h->addWidget(r.model, 1);
    h->addWidget(remove);
    m_workerLayout->insertWidget(m_workerRows.size(), r.row);
    m_workerRows.append(r);
    const int index = m_workerRows.size() - 1;
    fillWorkerModels(index, w.model);
    QWidget *rowWidget = r.row;
    connect(r.provider, &QComboBox::currentIndexChanged, this, [this, rowWidget] {
        for (int i = 0; i < m_workerRows.size(); ++i)
            if (m_workerRows[i].row == rowWidget)
                fillWorkerModels(i, QString());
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
    const QStringList ids = providerModels().value(r.provider->currentData().toString());
    r.model->clear();
    r.model->addItems(ids);
    if (!keep.isEmpty())
        r.model->setCurrentText(keep);
}

QList<WorkerChoice> LaunchPage::workerChoices() const {
    QList<WorkerChoice> list;
    for (const WorkerRow &r : m_workerRows) {
        const WorkerChoice w{r.provider->currentData().toString(), r.model->currentText().trimmed()};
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
    for (const WorkerChoice &w : workers)
        if (const ProviderConfig *p = settings::findProvider(w.provider); p && p->isApi())
            addWorkerRow(w);
    updateWorkersBox();
}

void LaunchPage::updateWorkersBox() {
    const bool any = settings::firstApiProvider() != nullptr;
    m_addWorker->setEnabled(any);
    if (!any)
        m_workerNote->setText("Workers are models from an API provider (OpenAI, a local server, …). Set one up in "
                              "Settings to let the model above hand tasks to it.");
    else if (m_workerRows.isEmpty())
        m_workerNote->setText("Let the model above hand tasks to other models.");
    else
        m_workerNote->setText("The model above can hand tasks to these, with the same MCP servers.");
}

// Things a new user is likely to be missing, said in plain words on the start
// page instead of surfacing later as an error in a log.
void LaunchPage::checkSetup() {
    const QString python = commands::pythonProgram();
    const QProcessEnvironment env = commands::environment();
    auto *probe = new QProcess(this);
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

// (Re)create one row per configured server. Called at start and after every
// edit of the server list.
void LaunchPage::rebuildToolRows() {
    if (m_toolRows) {
        // Not `delete`: this can run from a click on a button inside the old rows.
        m_toolBoxLayout->removeWidget(m_toolRows);
        m_toolRows->hide();
        m_toolRows->deleteLater();
    }
    m_tools.clear();
    m_toolRows = new QWidget;
    m_toolBoxLayout->insertWidget(0, m_toolRows);
    auto *grid = new QFormLayout(m_toolRows);
    grid->setContentsMargins(0, 0, 0, 0);
    QSettings settings;
    if (!commands::serverState().loadError.isEmpty())
        grid->addRow(new QLabel(QStringLiteral("<b>Could not read %1:</b> %2")
                                    .arg(mcp::configPath().toHtmlEscaped(), commands::serverState().loadError.toHtmlEscaped())));
    for (const McpTool &tool : commands::allTools()) {
        ToolRow row;
        row.enabled = new QCheckBox(tool.name);
        row.enabled->setToolTip(tool.description);
        row.enabled->ensurePolished();                                   // size it with the app's style applied
        row.enabled->setMinimumWidth(row.enabled->sizeHint().width() + 2);   // never clip the server's name
        row.enabled->setChecked(settings.value("tool/" + tool.name + "/enabled", false).toBool());

        // Which location to use: the dropdown lists every place this tool's
        // service can run. Status, the Start/Log button and the session all
        // follow whatever is selected here.
        row.location = new QComboBox;
        for (const ToolLocation &loc : tool.locations)
            row.location->addItem(loc.label, loc.id);
        row.location->setEnabled(tool.locations.size() > 1);
        QString wanted = settings.value("tool/" + tool.name + "/location").toString();
        if (wanted.isEmpty() && settings.contains("tool/" + tool.name + "/remote"))   // setting from older builds
            wanted = settings.value("tool/" + tool.name + "/remote").toBool() ? "remote" : "local";
        row.location->setCurrentIndex(qMax(0, row.location->findData(wanted)));

        row.status = new QLabel;
        row.button = new QPushButton;
        const QString name = tool.name;
        connect(row.button, &QPushButton::clicked, this, [this, name] {
            emit toolPageRequested(name, toolLocationId(name), m_tools[name].up);
        });
        connect(row.location, &QComboBox::currentIndexChanged, this, [this, name] { toolLocationChanged(name); });
        connect(row.enabled, &QCheckBox::toggled, this, [name](bool on) {
            QSettings().setValue("tool/" + name + "/enabled", on);
        });
        auto *edit = new QPushButton("Edit…");
        connect(edit, &QPushButton::clicked, this, [this, name] { editServer(name); });

        auto *h = new QHBoxLayout;
        h->addWidget(row.location);
        h->addWidget(row.status, 1);
        h->addWidget(row.button);
        h->addWidget(edit);
        grid->addRow(row.enabled, h);
        m_tools.insert(tool.name, row);
    }
    if (m_tools.isEmpty())
        grid->addRow(new QLabel("<i>No MCP servers yet. Add one below; the Add dialog also offers presets.</i>"));
    for (const QString &name : m_tools.keys())
        setToolStatus(name, false);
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
    else
        all.append(dlg.server());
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

LaunchConfig LaunchPage::config() const {
    LaunchConfig c;
    const ProviderConfig p = currentProvider();
    c.provider = p.id;
    c.backend  = p.isClaudeCode() ? LaunchConfig::Backend::ClaudeCode : LaunchConfig::Backend::LocalModel;
    if (p.isClaudeCode())
        c.claudeModel = modelId();
    else
        c.model = modelId();
    c.effort  = effort::clamp(m_effort->level(), c.backend);
    c.workers = workerChoices();
    c.mode  = m_scriptMode->isChecked() ? LaunchConfig::PromptMode::Script : LaunchConfig::PromptMode::Chat;
    for (auto it = m_tools.cbegin(); it != m_tools.cend(); ++it)
        if (it->enabled->isChecked())
            c.tools.append({it.key(), it->location->currentData().toString()});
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
    if (!down.isEmpty() &&
        QMessageBox::question(this, "Service not running",
                              "Not reachable right now:\n  " + down.join("\n  ") +
                              "\n\nIts tools will be missing from this session. Start anyway?") != QMessageBox::Yes)
        return false;
    QSettings s;
    s.setValue("provider", c.provider);
    s.setValue("model/" + c.provider, m_model->currentText().trimmed());
    s.setValue("effort", m_effort->level());
    QJsonArray workers;
    for (const WorkerChoice &w : c.workers)
        workers.append(QJsonObject{{"provider", w.provider}, {"model", w.model}});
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
    for (auto it = m_tools.begin(); it != m_tools.end(); ++it) {
        const auto chosen = std::find_if(c.tools.cbegin(), c.tools.cend(),
                                         [&](const ToolChoice &t) { return t.name == it.key(); });
        it->enabled->setChecked(chosen != c.tools.cend());
        if (chosen != c.tools.cend() && it->location->findData(chosen->location) >= 0)
            it->location->setCurrentIndex(it->location->findData(chosen->location));
    }
}

void LaunchPage::setOpenConversation(bool open, const QString &title) {
    const QString shown = title.size() > 32 ? title.left(31) + "…" : title;
    m_continue->setText(shown.isEmpty() ? QStringLiteral("Continue chat") : QStringLiteral("Continue “%1”").arg(shown));
    m_continue->setVisible(open);
    m_start->setText(open ? "Start new" : "Start");
}

bool LaunchPage::validate(const LaunchConfig &c, QString *why) const {
    const bool claude = c.backend == LaunchConfig::Backend::ClaudeCode;
    if (claude && c.mode == LaunchConfig::PromptMode::Script) {
        *why = "Scripts run against an API provider (a local server, OpenAI, …). Pick one of those to run a "
               "script, or \"Chat\" to talk to Claude Code.";
        return false;
    }
    for (const WorkerChoice &w : c.workers)
        if (!settings::findProvider(w.provider)) {
            *why = "A worker uses a provider that is no longer set up. Remove it, or set the provider up again in "
                   "Settings.";
            return false;
        }
    if (claude && commands::findClaude().isEmpty()) {
        *why = "The claude command was not found. Install Claude Code, or choose it in Settings.";
        return false;
    }
    if (!claude && c.model.isEmpty()) { *why = "Pick or type a model."; return false; }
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
    auto probe = [this](const QString &key, const QString &url, const QString &apiKey, auto onDone) {
        if (m_probes.contains(key))   // previous probe still in flight
            return;
        QNetworkRequest req{QUrl(url)};
        req.setTransferTimeout(url.startsWith(QLatin1String("https")) ? 8000 : 1500);
        if (!apiKey.isEmpty())
            req.setRawHeader("Authorization", "Bearer " + apiKey.toUtf8());
        QNetworkReply *reply = m_net->get(req);
        m_probes.insert(key, reply);
        connect(reply, &QNetworkReply::finished, this, [this, key, reply, onDone] {
            if (m_probes.value(key) == reply)
                m_probes.remove(key);
            reply->deleteLater();
            onDone(reply);
        });
    };

    // The chosen provider: a local server is watched all the time (it may be
    // started or stopped at any moment); a service elsewhere is asked once.
    const ProviderConfig p = currentProvider();
    if (p.isApi() && (commands::isLocal(p) || !m_up.contains(p.id))) {
        const QString id = p.id, key = p.apiKey;
        probe("provider/" + id, commands::serverBaseUrl(p) + "/models", key, [this, id](QNetworkReply *r) {
            if (r->error() == QNetworkReply::OperationCanceledError)   // the settings changed meanwhile
                return;
            const int http = r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            if (r->error() != QNetworkReply::NoError) {
                const QString why = http == 401 || http == 403 ? QStringLiteral("the API key was not accepted")
                                  : http ? QStringLiteral("it answered with HTTP %1").arg(http)
                                         : r->errorString();
                setProviderStatus(id, false, {}, why);
                return;
            }
            QStringList ids;
            const QJsonArray data = QJsonDocument::fromJson(r->readAll()).object()["data"].toArray();
            for (const QJsonValue &v : data)
                ids << v.toObject()["id"].toString();
            setProviderStatus(id, true, ids, {});
        });
    }

    for (const McpTool &tool : commands::allTools())
        probeTool(tool.name);
}

// Empty if there is no such row (any more).
QString LaunchPage::toolLocationId(const QString &name) const {
    const auto it = m_tools.constFind(name);
    return it == m_tools.constEnd() ? QString() : it->location->currentData().toString();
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
    QSettings().setValue("tool/" + name + "/location", toolLocationId(name));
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
    if (was != up || !known)
        updateSetupNote();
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
    if (!loc || loc->healthUrl.isEmpty()) {   // the MCP server is the tool; nothing to run first
        row.status->setText(QStringLiteral("%1 starts with the session").arg(kGreenDot));
        row.button->hide();
        row.up = true;
        return;
    }
    // Name the location in the status so it is clear which one this is about.
    const QString addr = QUrl(loc->healthUrl).toString(QUrl::RemoveScheme | QUrl::RemovePath).mid(2);
    row.status->setText(up ? QStringLiteral("%1 %2 service up (%3)").arg(kGreenDot, loc->id, addr)
                           : QStringLiteral("%1 %2 service not reachable (%3)").arg(kRedDot, loc->id, addr));
    row.status->setToolTip(loc->healthUrl);
    row.button->setText(up ? "Log" : "Start");
    row.button->setVisible(up || loc->start.isValid());
    row.up = up;
}
