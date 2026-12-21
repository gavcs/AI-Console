#include "SetupDialog.h"

#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QNetworkAccessManager>
#include <QProcess>
#include <QProgressBar>
#include <QPushButton>
#include <QRadioButton>
#include <QStackedWidget>
#include <QVBoxLayout>

#include "Commands.h"
#include "ProvidersPanel.h"
#include "Runtime.h"
#include "Style.h"

namespace {
const char kGreen[] = "<span style='color:#2e9e44'>●</span>";
const char kRed[]   = "<span style='color:#b33'>●</span>";

QLabel *text(const QString &t, const char *name = "subtle") {
    auto *l = new QLabel(t);
    l->setObjectName(name);
    l->setWordWrap(true);
    l->setOpenExternalLinks(true);
    return l;
}

QWidget *page(const QString &title, const QString &intro, QWidget *body = nullptr) {
    auto *w = new QWidget;
    auto *v = new QVBoxLayout(w);
    v->setContentsMargins(4, 4, 4, 4);
    v->setSpacing(12);
    v->addWidget(text(title, "pageTitle"));
    if (!intro.isEmpty())
        v->addWidget(text(intro));
    if (body)
        v->addWidget(body);
    v->addStretch(1);
    return w;
}

// The local model servers the setup offers (the presets with a start command).
QStringList localPresets() {
    QStringList ids;
    for (const ProviderPreset &p : settings::presets())
        if (!p.startCommand.isEmpty())
            ids << p.id;
    return ids;
}

bool installed(const QString &program) {
    return QFileInfo(commands::resolveProgram(program, commands::environment())).isExecutable();
}
} // namespace

QWidget *SetupDialog::providerRow(Choice &c, const QString &title, const QString &about) {
    auto *box = new QWidget;
    box->setObjectName("setupChoice");
    auto *v = new QVBoxLayout(box);
    v->setContentsMargins(0, 2, 0, 6);
    v->setSpacing(4);
    c.use = new QCheckBox(title);
    c.use->setObjectName("use-" + c.preset);
    QFont bold = c.use->font();
    bold.setBold(true);
    c.use->setFont(bold);
    v->addWidget(c.use);
    auto *details = new QWidget;
    auto *d = new QVBoxLayout(details);
    d->setContentsMargins(24, 0, 0, 0);
    d->setSpacing(4);
    d->addWidget(text(about));
    auto *row = new QHBoxLayout;
    c.status = text(QString(), "providerStatus");
    c.status->setObjectName("status-" + c.preset);
    c.status->setWordWrap(false);
    if (c.server)
        row->addWidget(c.server, 2);
    if (c.address)
        row->addWidget(c.address, 2);
    if (c.key)
        row->addWidget(c.key, 2);
    const bool fields = c.server || c.address || c.key;
    if (!fields)                              // nothing to enter: the status goes on the button's row
        row->addWidget(c.status, 1);
    c.check = new QPushButton(c.preset == QLatin1String("claude-code") ? "Look again" : "Check");
    c.check->setObjectName("check-" + c.preset);
    c.check->setAutoDefault(false);
    row->addWidget(c.check, 0);
    d->addLayout(row);
    if (fields)
        d->addWidget(c.status);
    v->addWidget(details);
    details->setEnabled(false);
    connect(c.use, &QCheckBox::toggled, details, &QWidget::setEnabled);
    const QString preset = c.preset;
    connect(c.check, &QPushButton::clicked, this, [this, preset] { checkChoice(preset); });
    for (QLineEdit *e : {c.address, c.key})
        if (e)
            connect(e, &QLineEdit::textEdited, this, [this, preset] { m_choices[preset].checked = false; });
    return box;
}

SetupDialog::SetupDialog(const AppSettings &current, QWidget *parent)
    : QDialog(parent), m_result(current), m_net(new QNetworkAccessManager(this)) {
    setWindowTitle("Set up AI Console");
    resize(660, 600);

    // ---- 0: welcome ---------------------------------------------------------------
    auto *hello = new QWidget;
    auto *hv = new QHBoxLayout(hello);
    hv->setContentsMargins(0, 0, 0, 0);
    hv->addWidget(new style::LogoLabel(64), 0, Qt::AlignTop);
    hv->addWidget(text("AI Console runs a model of your choice with the MCP tools you give it: Claude through "
                       "Claude Code, a cloud API such as OpenAI, or a model running on this Mac. It can also let "
                       "one model hand tasks to others.<br><br>"
                       "This takes a minute: pick who should answer, and the app fetches what it needs. "
                       "Everything here can be changed later in Settings.", "intro"), 1);
    auto *welcome = page("Welcome", QString(), hello);

    // ---- 1: providers ---------------------------------------------------------------
    for (const QString &id : {QStringLiteral("claude-code"), QStringLiteral("openai"), QStringLiteral("anthropic"),
                              QStringLiteral("local"), QStringLiteral("other")})
        m_choices.insert(id, Choice{id});
    Choice &openai = m_choices["openai"], &anthropic = m_choices["anthropic"], &local = m_choices["local"],
           &other = m_choices["other"];
    for (Choice *c : {&openai, &anthropic, &other}) {
        c->key = new QLineEdit;
        c->key->setObjectName("key-" + c->preset);
        c->key->setEchoMode(QLineEdit::PasswordEchoOnEdit);
        c->key->setPlaceholderText(c == &other ? "API key, if it needs one" : "API key");
    }
    other.address = new QLineEdit;
    other.address->setObjectName("address-other");
    other.address->setPlaceholderText("https://api.example.com/v1");
    local.server = new QComboBox;
    local.server->setObjectName("server-local");
    for (const QString &id : localPresets())
        local.server->addItem(settings::preset(id).name, id);
    connect(local.server, &QComboBox::currentIndexChanged, this, [this] { m_choices["local"].checked = false; });

    auto *list = new QWidget;
    auto *lv = new QVBoxLayout(list);
    lv->setContentsMargins(0, 0, 0, 0);
    lv->setSpacing(6);
    lv->addWidget(providerRow(m_choices["claude-code"], "Claude Code",
        "Your Claude subscription, through <a href='https://claude.com/claude-code'>Claude Code</a> (log in once in Terminal)."));
    lv->addWidget(providerRow(openai, "OpenAI",
        "An API key from <a href='https://platform.openai.com/api-keys'>platform.openai.com</a> · billed per use."));
    lv->addWidget(providerRow(anthropic, "Claude API",
        "A Developer API key from <a href='https://platform.claude.com/keys/api-keys'>platform.claude.com</a> · billed per use."));
    lv->addWidget(providerRow(local, "A model on this Mac",
        "A model server you have installed; the app starts and stops it."));
    lv->addWidget(providerRow(other, "Another OpenAI-compatible API",
        "Any other service or server, here or on another machine."));
    auto *providers = page("Who should answer?",
                           "Tick as many as you like; you choose between them for each session. Keys are kept in "
                           "the app’s settings file, readable by you only.", list);

    // What is set up already (this window can be opened again from Settings),
    // or on a first run, what this Mac seems to have.
    if (current.setupDone) {
        for (const ProviderConfig &p : current.providers) {
            if (p.isClaudeCode()) {
                m_choices["claude-code"].use->setChecked(true);
            } else if (p.preset == QLatin1String("openai") || p.preset == QLatin1String("anthropic")) {
                Choice &c = m_choices[p.preset];
                c.use->setChecked(true);
                c.key->setText(p.apiKey);
                c.models = p.models;
            } else if (localPresets().contains(p.preset) && !local.use->isChecked()) {
                local.use->setChecked(true);
                local.server->setCurrentIndex(qMax(0, local.server->findData(p.preset)));
                local.models = p.models;
            } else if (p.preset == QLatin1String("other") && !other.use->isChecked()) {
                other.use->setChecked(true);
                other.address->setText(p.baseUrl);
                other.key->setText(p.apiKey);
                other.models = p.models;
            }
        }
    } else {
        m_choices["claude-code"].use->setChecked(!commands::findClaude().isEmpty());
        for (const QString &id : localPresets()) {
            const QString program = QProcess::splitCommand(settings::preset(id).startCommand).value(0);
            if (installed(program)) {
                local.server->setCurrentIndex(local.server->findData(id));
                local.use->setChecked(true);
                break;
            }
        }
    }
    checkChoice("claude-code");

    // ---- 2: Python ------------------------------------------------------------------------
    m_download = new QRadioButton;
    m_download->setObjectName("downloadPython");
    m_ownPython = new QRadioButton("Use a Python of my own:");
    m_ownPython->setObjectName("ownPython");
    auto *group = new QButtonGroup(this);
    group->addButton(m_download);
    group->addButton(m_ownPython);
    m_python = new QLineEdit(current.python == QLatin1String("python3") ? QString() : current.python);
    m_python->setPlaceholderText("python3");
    m_progress = new QProgressBar;
    m_progress->setTextVisible(false);
    m_progress->setMaximumHeight(6);
    m_progress->hide();
    m_pythonStatus = text(QString(), "providerStatus");
    m_pythonStatus->setObjectName("pythonStatus");
    auto *pythonBody = new QWidget;
    auto *pv = new QVBoxLayout(pythonBody);
    pv->setContentsMargins(0, 0, 0, 0);
    pv->addWidget(m_download);
    auto *own = new QHBoxLayout;
    own->addWidget(m_ownPython);
    own->addWidget(m_python, 1);
    pv->addLayout(own);
    pv->addWidget(text("It needs Python 3.10 or newer with the packages in requirements.txt "
                       "(<code>python3 -m pip install mcp httpx</code>)."));
    pv->addSpacing(8);
    pv->addWidget(m_progress);
    pv->addWidget(m_pythonStatus);
    auto *python = page("Python",
                        "The app talks to models and MCP servers through a small Python program, so it needs a "
                        "Python with the MCP client installed.", pythonBody);
    const bool downloadable = runtime::downloadable();
    const qint64 mb = (runtime::size() + 999999) / 1000000;
    m_download->setText(mb > 0 ? QStringLiteral("Download it now (%1 MB, once)").arg(mb)
                               : QStringLiteral("Download it now (once)"));
    m_download->setEnabled(downloadable);
    (downloadable && current.python == QLatin1String("python3") ? m_download : m_ownPython)->setChecked(true);
    connect(m_download, &QRadioButton::toggled, this, &SetupDialog::updatePython);
    connect(m_python, &QLineEdit::textEdited, this, &SetupDialog::updatePython);
    m_installer = new RuntimeInstaller(this);
    connect(m_installer, &RuntimeInstaller::progress, this, [this](qint64 got, qint64 total) {
        m_progress->setRange(0, total > 0 ? 1000 : 0);
        if (total > 0)
            m_progress->setValue(int(got * 1000 / total));
    });
    connect(m_installer, &RuntimeInstaller::status, this, [this](const QString &s) {
        m_pythonStatus->setText(QStringLiteral("<span style='color:%1'>●</span> %2").arg(style::subtleColor(), s));
    });
    connect(m_installer, &RuntimeInstaller::finished, this, [this](bool ok, const QString &error) {
        m_progress->hide();
        m_next->setEnabled(true);
        m_back->setEnabled(true);
        if (ok) {
            m_pythonReady = true;
            updatePython();
            go(3);
        } else {
            m_pythonStatus->setText(QStringLiteral("%1 %2 You can try again, or use a Python of your own.")
                                        .arg(kRed, error.toHtmlEscaped()));
        }
    });

    // ---- 3: done ------------------------------------------------------------------------
    m_summary = text(QString(), "intro");
    m_summary->setTextFormat(Qt::RichText);
    auto *done = page("All set", QString(), m_summary);

    m_pages = new QStackedWidget;
    for (QWidget *w : {welcome, providers, python, done})
        m_pages->addWidget(w);

    // ---- buttons --------------------------------------------------------------------------
    m_step = text(QString());
    m_skip = new QPushButton("Skip setup");
    m_skip->setAutoDefault(false);
    m_skip->setToolTip("Keep the settings as they are; everything can be set up later in Settings");
    connect(m_skip, &QPushButton::clicked, this, [this] {
        m_result.setupDone = true;
        accept();
    });
    m_back = new QPushButton("Back");
    m_back->setAutoDefault(false);
    connect(m_back, &QPushButton::clicked, this, [this] { go(m_pages->currentIndex() - 1); });
    m_next = new QPushButton("Next");
    m_next->setObjectName("primary");
    m_next->setDefault(true);
    connect(m_next, &QPushButton::clicked, this, &SetupDialog::next);
    auto *bottom = new QHBoxLayout;
    bottom->addWidget(m_skip);
    bottom->addWidget(m_step, 1, Qt::AlignCenter);
    bottom->addWidget(m_back);
    bottom->addWidget(m_next);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(24, 20, 24, 16);
    layout->addWidget(m_pages, 1);
    layout->addLayout(bottom);
    updatePython();
    go(0);
}

void SetupDialog::go(int index) {
    index = qBound(0, index, m_pages->count() - 1);
    m_pages->setCurrentIndex(index);
    m_back->setVisible(index > 0);
    m_skip->setVisible(index < m_pages->count() - 1);
    m_next->setText(index == m_pages->count() - 1 ? "Start using AI Console" : "Next");
    m_step->setText(QStringLiteral("Step %1 of %2").arg(index + 1).arg(m_pages->count()));
    if (index == 3) {
        QStringList lines;
        for (const ProviderConfig &p : m_result.providers)
            lines << QStringLiteral("• %1").arg(p.name.toHtmlEscaped());
        const QString python = commands::bundledPythonBin().isEmpty() ? m_python->text().trimmed() : QString();
        m_summary->setText(QStringLiteral("<b>Providers</b><br>%1<br><br><b>Python</b><br>%2<br><br>"
                                          "Next: on the start page, pick a provider and a model, tick the MCP "
                                          "servers to give it (the Add dialog has presets), and press Start. "
                                          "Settings has everything from this window, and more.")
                               .arg(lines.join("<br>"),
                                    python.isEmpty() ? QStringLiteral("The app’s own")
                                                     : python.toHtmlEscaped()));
    }
}

ProviderConfig SetupDialog::providerFrom(const Choice &c) const {
    if (c.preset == QLatin1String("claude-code"))
        return settings::claudeCodeProvider();
    const QString preset = c.server ? c.server->currentData().toString() : c.preset;
    ProviderConfig p = settings::fromPreset(preset, c.server ? QStringLiteral("local") : c.preset);
    if (c.address)
        p.baseUrl = c.address->text().trimmed();
    if (c.key)
        p.apiKey = c.key->text().trimmed();
    if (!c.models.isEmpty())
        p.models = c.models;
    return p;
}

// See whether a choice works as entered: the claude command, a key, a server.
void SetupDialog::checkChoice(const QString &preset) {
    Choice &c = m_choices[preset];
    if (preset == QLatin1String("claude-code")) {
        const QString path = commands::findClaude();
        c.status->setText(path.isEmpty() ? QStringLiteral("%1 The claude command was not found yet.").arg(kRed)
                                         : QStringLiteral("%1 Found the claude command").arg(kGreen));
        c.status->setToolTip(path);
        c.checked = !path.isEmpty();
        return;
    }
    const ProviderConfig p = providerFrom(c);
    if (c.server) {
        const QString program = QProcess::splitCommand(p.startCommand).value(0);
        if (!installed(program)) {
            c.status->setText(QStringLiteral("%1 <b>%2</b> is not installed (or not on the PATH). Install it first, "
                                             "or pick another server.").arg(kRed, program.toHtmlEscaped()));
            return;
        }
    }
    const QUrl url(p.baseUrl);
    if (!url.isValid() || url.host().isEmpty()) {
        c.status->setText(QStringLiteral("%1 Enter the address of its API, e.g. https://api.example.com/v1").arg(kRed));
        return;
    }
    if (settings::preset(p.preset).cloud() && p.apiKey.isEmpty()) {
        c.status->setText(QStringLiteral("%1 Paste an API key first.").arg(kRed));
        return;
    }
    c.status->setText(QStringLiteral("<span style='color:%1'>●</span> Checking…").arg(style::subtleColor()));
    c.check->setEnabled(false);
    fetchModels(m_net, p, this, [this, preset, p](const QStringList &ids, const QString &error) {
        Choice &c = m_choices[preset];
        c.check->setEnabled(true);
        if (!error.isEmpty()) {
            c.checked = false;
            c.status->setText(c.server ? QStringLiteral("%1 Installed, not running now: that is fine, the start page "
                                                        "starts it.").arg(kGreen)
                                       : QStringLiteral("%1 %2").arg(kRed, error.toHtmlEscaped()));
            c.checked = c.server != nullptr;
            return;
        }
        c.checked = true;
        if (c.server) {                       // a local server: offer what it serves
            c.models = ids;
            c.status->setText(QStringLiteral("%1 Running, serving %2").arg(kGreen, ids.join(", ").toHtmlEscaped()));
            return;
        }
        c.status->setText(QStringLiteral("%1 It works: %2 models available.").arg(kGreen).arg(ids.size()));
        // A cloud service lists many models: let the user pick the few to offer.
        QStringList chosen = c.models;
        if (chosen.isEmpty())
            chosen = p.models;                // the preset's suggestion, if any
        bool ok = false;
        const QStringList picked = pickModels(this, QStringLiteral("Models of %1").arg(p.name), ids, chosen, &ok);
        if (ok)
            c.models = picked;
        if (!c.models.isEmpty())
            c.status->setText(QStringLiteral("%1 It works. Offering: %2").arg(kGreen, c.models.join(", ").toHtmlEscaped()));
    });
}

void SetupDialog::updatePython() {
    if (!commands::bundledPythonBin().isEmpty()) {
        m_pythonReady = true;
        m_download->hide();
        m_ownPython->hide();
        m_python->hide();
        m_pythonStatus->setText(QStringLiteral("%1 Ready: the app’s own Python is in place.").arg(kGreen));
        return;
    }
    if (m_download->isChecked()) {
        m_pythonReady = false;
        m_pythonStatus->setText(runtime::downloadable()
                                    ? QStringLiteral("It is fetched when you press Next.")
                                    : QStringLiteral("%1 This build has no download address. Use a Python of your own.")
                                          .arg(kRed));
    } else {
        m_pythonReady = false;
        m_pythonStatus->clear();
    }
}

void SetupDialog::startDownload() {
    m_next->setEnabled(false);
    m_back->setEnabled(false);
    m_progress->setRange(0, 0);
    m_progress->show();
    m_installer->start();
}

void SetupDialog::next() {
    const int index = m_pages->currentIndex();
    if (index == 1) {
        QList<ProviderConfig> chosen;
        QStringList problems;
        for (const QString &id : {QStringLiteral("claude-code"), QStringLiteral("openai"), QStringLiteral("anthropic"),
                                  QStringLiteral("local"), QStringLiteral("other")}) {
            const Choice &c = m_choices[id];
            if (!c.use->isChecked())
                continue;
            const ProviderConfig p = providerFrom(c);
            if (settings::preset(p.preset).cloud() && p.apiKey.isEmpty())
                problems << QStringLiteral("%1 needs an API key.").arg(c.use->text());
            if (id == QLatin1String("other") && QUrl(p.baseUrl).host().isEmpty())
                problems << QStringLiteral("%1 needs an address.").arg(c.use->text());
            chosen << p;
        }
        if (chosen.isEmpty())
            problems << QStringLiteral("Tick at least one provider (or Skip setup to do it later in Settings).");
        if (!problems.isEmpty()) {
            QMessageBox::warning(this, "Set up AI Console", problems.join('\n'));
            return;
        }
        // Providers the setup does not cover (set up in Settings) stay as they are.
        QList<ProviderConfig> result;
        for (const ProviderConfig &p : chosen) {
            ProviderConfig q = p;
            for (const ProviderConfig &old : m_result.providers)      // keep ids saved sessions refer to
                if ((old.isClaudeCode() && q.isClaudeCode()) || (!old.isClaudeCode() && old.preset == q.preset))
                    q.id = old.id;
            result << q;
        }
        const QStringList handled{QStringLiteral("openai"), QStringLiteral("anthropic"), QStringLiteral("other")};
        for (const ProviderConfig &old : m_result.providers) {
            const bool covered = old.isClaudeCode() || handled.contains(old.preset) || localPresets().contains(old.preset);
            const bool sameId = std::any_of(result.cbegin(), result.cend(), [&](const ProviderConfig &p) { return p.id == old.id; });
            if (!covered && !sameId)
                result << old;
        }
        m_result.providers = result;
    }
    if (index == 2 && !m_pythonReady) {
        if (m_download->isChecked()) {
            if (runtime::downloadable())
                startDownload();
            return;
        }
        const QString python = m_python->text().trimmed().isEmpty() ? QStringLiteral("python3") : m_python->text().trimmed();
        QProcess probe;
        probe.setProcessEnvironment(commands::environment());
        probe.start(commands::resolveProgram(python, commands::environment()), {"-c", "import mcp, httpx"});
        const bool ok = probe.waitForFinished(15000) && probe.exitStatus() == QProcess::NormalExit && probe.exitCode() == 0;
        if (!ok && QMessageBox::question(this, "Python",
                                         QStringLiteral("%1 can’t import mcp and httpx, so chats won’t start with it. "
                                                        "Use it anyway?").arg(python)) != QMessageBox::Yes)
            return;
        m_result.python = python;
    }
    if (index == m_pages->count() - 1) {
        finish();
        return;
    }
    go(index + 1);
}

void SetupDialog::finish() {
    if (!commands::bundledPythonBin().isEmpty() && m_download->isChecked())
        m_result.python = QStringLiteral("python3");   // = the app's own (Commands.h)
    m_result.setupDone = true;
    accept();
}
