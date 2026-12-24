#include "SettingsDialog.h"

#include <QButtonGroup>
#include <QHash>
#include <algorithm>
#include <QCheckBox>
#include <QProcess>
#include <QComboBox>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QSpinBox>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonDocument>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QShowEvent>
#include <QTabWidget>
#include <tuple>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

#include "Commands.h"
#include "Contributions.h"
#include "PluginsPanel.h"
#include "ProvidersPanel.h"
#include "Style.h"

namespace {
QLabel *hint(const QString &text) {
    auto *l = new QLabel(text);
    l->setObjectName("subtle");
    l->setWordWrap(true);
    return l;
}

// A line edit with a Browse… button that fills it.
QHBoxLayout *withBrowse(QLineEdit *edit, QWidget *parent, bool folder) {
    auto *browse = new QPushButton("Browse…");
    QObject::connect(browse, &QPushButton::clicked, parent, [edit, parent, folder] {
        const QString start = edit->text().isEmpty() ? QDir::homePath() : edit->text();
        const QString picked = folder ? QFileDialog::getExistingDirectory(parent, "Choose a folder", start)
                                      : QFileDialog::getOpenFileName(parent, "Choose a program", start);
        if (!picked.isEmpty())
            edit->setText(picked);
    });
    auto *row = new QHBoxLayout;
    row->addWidget(edit, 1);
    row->addWidget(browse);
    return row;
}
} // namespace

SettingsDialog::SettingsDialog(const AppSettings &current, QWidget *parent) : QDialog(parent), m_result(current) {
    setWindowTitle("Settings");
    setMinimumWidth(640);

    // ---- providers --------------------------------------------------------
    m_providers = new ProvidersPanel(current.providers);
    connect(m_providers, &ProvidersPanel::setupRequested, this, [this] {
        m_runSetup = true;                    // the caller opens the setup window once this closes
        accept();
    });

    // ---- appearance ---------------------------------------------------------
    // One button per theme, showing its logo; picking one shows it at once.
    m_themes = new QButtonGroup(this);
    m_themes->setExclusive(true);
    auto *themeGrid = new QGridLayout;
    themeGrid->setSpacing(6);
    int slot = 0;
    for (const style::Theme &t : style::themes()) {
        auto *b = new QPushButton(QString::fromLatin1(t.name));
        b->setObjectName("themeSwatch");
        b->setCheckable(true);
        b->setProperty("themeId", QString::fromLatin1(t.id));
        QIcon icon;
        icon.addPixmap(style::logo(36, t.light));
        b->setIcon(icon);
        b->setIconSize(QSize(18, 18));
        b->setChecked(style::theme(current.theme).id == t.id);
        b->setMinimumWidth(b->sizeHint().width() + 12);   // the stylesheet's padding is not in the hint
        m_themes->addButton(b);
        themeGrid->addWidget(b, slot / 3, slot % 3);
        ++slot;
    }
    themeGrid->setColumnStretch(3, 1);
    connect(m_themes, &QButtonGroup::buttonClicked, this, [this] { preview(); });
    m_appearance = new QComboBox;
    m_appearance->setObjectName("appearance");
    m_appearance->addItem("Same as macOS", "system");
    m_appearance->addItem("Light", "light");
    m_appearance->addItem("Dark", "dark");
    m_appearance->setCurrentIndex(qMax(0, m_appearance->findData(current.appearance)));
    connect(m_appearance, &QComboBox::currentIndexChanged, this, [this] { preview(); });

    auto *lookBox  = new QWidget;
    auto *lookForm = new QFormLayout(lookBox);
    lookForm->addRow("Theme:", themeGrid);
    lookForm->addRow("Light or dark:", m_appearance);
    m_recentHours = new QSpinBox;
    m_recentHours->setObjectName("recentHours");
    m_recentHours->setRange(0, 24 * 30);
    m_recentHours->setSuffix(" hours");
    m_recentHours->setSpecialValueText("none");
    m_recentHours->setValue(current.recentHours);
    m_recentHours->setToolTip("When the sidebar is folded, it keeps a button for each chat used in this many hours");
    lookForm->addRow("Recent chats:", m_recentHours);
    lookForm->addRow(QString(), hint("The folded sidebar keeps a button for each chat used this recently."));
    lookForm->addRow(QString(), hint("The theme colours the whole app, and its :3 icon in the Dock while it runs."));

    // ---- programs ---------------------------------------------------------
    m_python = new QLineEdit(current.python);
    m_python->setPlaceholderText(commands::bundledPythonBin().isEmpty()
                                     ? QStringLiteral("python3")
                                     : QStringLiteral("python3 (the Python that comes with the app)"));
    m_claude = new QLineEdit(current.claude);
    const QString found = commands::findClaude();
    m_claude->setPlaceholderText(found.isEmpty() ? QStringLiteral("not found: install Claude Code or choose it here")
                                                 : QStringLiteral("found automatically: %1").arg(found));
    m_scripts = new QLineEdit(current.scriptsDir);
    m_scripts->setPlaceholderText(commands::defaultScriptsDir());

    auto *programBox  = new QWidget;
    auto *programForm = new QFormLayout(programBox);
    programForm->addRow("Python:", withBrowse(m_python, this, false));
    programForm->addRow(QString(), hint(commands::bundledPythonBin().isEmpty()
        ? QStringLiteral("Runs the agent and your scripts; it needs the mcp package "
                         "(pip install -r requirements.txt). Point it at a virtual environment's "
                         "python if that is where you installed it.")
        : QStringLiteral("Runs the agent and your scripts. Left as python3, that is the Python that comes with "
                         "the app, which has everything the agent needs. For scripts that need packages of "
                         "your own, choose a Python that has them (and the mcp package).")));
    programForm->addRow("Claude Code:", withBrowse(m_claude, this, false));
    programForm->addRow("Scripts folder:", withBrowse(m_scripts, this, true));
    m_checkUpdates = new QCheckBox("Check once a day for a newer QwO");
    m_checkUpdates->setObjectName("checkUpdates");
    m_checkUpdates->setChecked(current.checkUpdates);
    m_autoUpdate = new QCheckBox("Install updates automatically");
    m_autoUpdate->setObjectName("autoUpdate");
    m_autoUpdate->setChecked(current.autoUpdate);
    m_autoUpdate->setEnabled(current.checkUpdates);
    connect(m_checkUpdates, &QCheckBox::toggled, m_autoUpdate, &QWidget::setEnabled);
    programForm->addRow("Updates:", m_checkUpdates);
    programForm->addRow(QString(), m_autoUpdate);
    programForm->addRow(QString(), hint("Asks GitHub for QwO's newest release, sending nothing but the request. "
                                        "Automatically, the new version is downloaded and checked in the "
                                        "background, and put in place when you quit. QwO → Check for Updates… "
                                        "asks at any time."));
    m_sandbox = new QComboBox;
    m_sandbox->setObjectName("sandboxChoice");
    // Not as wide as its longest entry (a plugin's can be long): its label keeps its room.
    m_sandbox->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    m_sandbox->setMinimumContentsLength(28);
    m_sandbox->addItem("Automatic: Apple containers, else Docker if running, else macOS Seatbelt", "auto");
    m_sandbox->addItem("Apple containers only (macOS 26 or later, Apple silicon)", "apple");
    m_sandbox->addItem("Docker only", "docker");
    m_sandbox->addItem("macOS Seatbelt only", "seatbelt");
    m_sandbox->setCurrentIndex(qMax(0, m_sandbox->findData(current.sandbox)));

    // ---- sandbox ------------------------------------------------------------
    auto *sandboxBox  = new QWidget;
    auto *sandboxForm = new QFormLayout(sandboxBox);
    sandboxForm->addRow("Code runner sandbox:", m_sandbox);
    sandboxForm->addRow(QString(), hint(
        "Where the model's code runs when a chat has Run code on. An Apple container is a small Linux virtual "
        "machine of its own for each run (macOS 26 or later on Apple silicon; set it up once from a chat's Run "
        "code section: a 29 MB download). Docker (if you have Docker Desktop, and only while it is running: the "
        "app never starts it) runs each program in a Linux container. macOS Seatbelt needs nothing. All of them: "
        "no network unless you allow it for a run, none of your files. New chats, and chats started again, use "
        "the new choice."));

    // Plugins' sandboxes: offered in the menu above once they passed the probes (Check).
    sandboxForm->addRow(new QLabel("<b>Sandboxes from plugins</b>"));
    auto *backendBox = new QWidget;
    m_backendRows = new QVBoxLayout(backendBox);
    m_backendRows->setContentsMargins(0, 0, 0, 0);
    sandboxForm->addRow(backendBox);
    fillBackends();

    // Emulation: each is off until you turn it on, as each downloads a lot and runs code another way.
    auto *emulation = new QLabel("<b>Emulation</b>");
    sandboxForm->addRow(emulation);
    sandboxForm->addRow(QString(), hint(
        "Each is off until you turn it on. While one is off, the model is told so and its runs and installs "
        "are refused. Apple containers only."));
    auto *rosetta = hint("Rosetta for Linux: checking…");
    rosetta->setObjectName("rosettaState");
    QHash<QString, QStringList> requires;
    for (const QJsonValue &v : contrib::switches()) {
        const QString id = v["id"].toString();
        auto *box = new QCheckBox(v["title"].toString().isEmpty() ? v["name"].toString() : v["title"].toString());
        box->setObjectName(QStringLiteral("switch-") + id);
        box->setChecked(current.sandboxExtras.contains(id));
        sandboxForm->addRow(box);
        if (const QString about = v["about"].toString(); !about.isEmpty())
            sandboxForm->addRow(QString(), hint((v["warn"].toBool() ? QStringLiteral("⚠ ") : QString()) + about));
        if (v["arch"].toString() == QLatin1String("x86_64"))
            sandboxForm->addRow(QString(), rosetta);       // what Intel programs need on this Mac
        requires.insert(id, contrib::strings(v["requires"]));
        m_switches.append({id, box});
    }
    // A switch needs those it requires: turning it on turns them on, turning one of them off turns it off.
    const auto find = [this](const QString &id) -> QCheckBox * {
        for (const auto &[i, b] : m_switches)
            if (i == id)
                return b;
        return nullptr;
    };
    for (const auto &[id, box] : m_switches) {
        const QStringList needs = requires.value(id);
        for (const QString &r : needs)
            if (QCheckBox *other = find(r)) {
                connect(box, &QCheckBox::toggled, this, [other](bool on) { if (on) other->setChecked(true); });
                connect(other, &QCheckBox::toggled, this, [box](bool on) { if (!on) box->setChecked(false); });
            }
        if (std::any_of(needs.cbegin(), needs.cend(), [&](const QString &r) { return !find(r) || !find(r)->isChecked(); }))
            box->setChecked(false);
    }
    sandboxForm->addRow(QString(), hint("Chats started from now on, and chats started again, get the new choice."));
    // Whether this Mac has Rosetta for Linux (the helper asks Virtualization), without holding the dialog up.
    if (const QString helper = commands::vmHelper(); helper.isEmpty()) {
        rosetta->setText("Rosetta for Linux: this Mac can't run Apple containers, so Intel programs can't run.");
    } else {
        auto *ask = new QProcess(this);
        connect(ask, &QProcess::finished, this, [ask, rosetta] {
            const QString state = QString::fromUtf8(ask->readAllStandardOutput()).trimmed();
            rosetta->setText(state == QLatin1String("installed")
                ? QStringLiteral("Rosetta for Linux is installed on this Mac.")
                : state == QLatin1String("not installed")
                    ? QStringLiteral("Rosetta for Linux is not installed on this Mac. To install it, run this in "
                                     "Terminal: softwareupdate --install-rosetta")
                    : QStringLiteral("Rosetta for Linux: this Mac can't run it, so Intel programs can't run."));
            ask->deleteLater();
        });
        connect(ask, &QProcess::errorOccurred, this, [ask, rosetta](QProcess::ProcessError) {
            rosetta->setText(QStringLiteral("Rosetta for Linux: couldn't check."));
            ask->deleteLater();
        });
        ask->start(helper, {QStringLiteral("rosetta")});
    }

    // ---- buttons ----------------------------------------------------------
    auto *dataFolder = new QPushButton("Open data folder");
    dataFolder->setToolTip("Where settings.json, mcp_servers.json and the saved sessions are kept");
    connect(dataFolder, &QPushButton::clicked, this,
            [] { QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(settings::path()).absolutePath())); });
    auto *reset = new QPushButton("Defaults");
    reset->setToolTip("Put the original values back in every field (nothing is saved until OK)");
    reset->setToolTip("Put the original appearance, programs, folders and sandbox back (providers are left as they are; "
                      "nothing is saved until OK)");
    connect(reset, &QPushButton::clicked, this, [this] {
        const AppSettings d = settings::defaults();
        m_python->setText(d.python);
        m_claude->clear();
        m_scripts->clear();
        for (QAbstractButton *b : m_themes->buttons())
            b->setChecked(b->property("themeId").toString() == d.theme);
        m_appearance->setCurrentIndex(qMax(0, m_appearance->findData(d.appearance)));
        m_recentHours->setValue(d.recentHours);
        m_sandbox->setCurrentIndex(qMax(0, m_sandbox->findData(d.sandbox)));
        for (const auto &[id, box] : m_switches)
            box->setChecked(d.sandboxExtras.contains(id));
        preview();
    });
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    connect(buttons, &QDialogButtonBox::accepted, this, &SettingsDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &SettingsDialog::reject);
    auto *bottom = new QHBoxLayout;
    bottom->addWidget(dataFolder);
    bottom->addWidget(reset);
    bottom->addStretch(1);
    bottom->addWidget(buttons);

    // One tab per kind of setting, so the dialog fits on a small screen.
    auto *tabs = m_tabs = new QTabWidget;
    for (auto [page, form, title] : {std::tuple{lookBox, lookForm, "Appearance"},
                                     std::tuple{programBox, programForm, "Programs and folders"},
                                     std::tuple{sandboxBox, sandboxForm, "Sandbox"}}) {
        form->setContentsMargins(16, 16, 16, 16);
        form->setVerticalSpacing(10);
        form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
        auto *scroll = new QWidget;
        auto *v = new QVBoxLayout(scroll);
        v->setContentsMargins(0, 0, 0, 0);
        v->addWidget(page);
        v->addStretch(1);
        tabs->addTab(scroll, QString::fromLatin1(title));
    }
    auto *providersPage = new QWidget;
    auto *pv = new QVBoxLayout(providersPage);
    pv->setContentsMargins(16, 16, 16, 16);
    pv->addWidget(m_providers);
    tabs->insertTab(1, providersPage, "Providers");
    auto *pluginsPage = new QWidget;
    auto *plv = new QVBoxLayout(pluginsPage);
    plv->setContentsMargins(16, 16, 16, 16);
    plv->addWidget(new PluginsPanel);
    tabs->addTab(pluginsPage, "Plugins");
    resize(660, 0);
    auto *layout = new QVBoxLayout(this);
    layout->addWidget(tabs);
    layout->addWidget(hint("Changes apply to sessions started from now on. A chat that is open keeps what it was "
                           "started with until you use Continue on the start page."));
    layout->addLayout(bottom);
}

namespace {
QString isolationWords(const QString &isolation) {
    return isolation == QLatin1String("vm")          ? QStringLiteral("a virtual machine")
           : isolation == QLatin1String("container") ? QStringLiteral("a container")
                                                     : QStringLiteral("a process on this Mac");
}
} // namespace

// The plugins' sandboxes: a row each (its isolation, whether it passed the probes, Check), and
// in the sandbox menu those that passed. One chosen before that can't be used now stays in the
// menu, saying so, until you choose another.
void SettingsDialog::fillBackends() {
    while (QLayoutItem *item = m_backendRows->takeAt(0)) {
        if (QWidget *w = item->widget())
            w->deleteLater();
        delete item;
    }
    const QString chosen = m_sandbox->currentData().toString();
    for (int i = m_sandbox->count() - 1; i >= 0; --i)
        if (m_sandbox->itemData(i, Qt::UserRole + 1).toBool())
            m_sandbox->removeItem(i);
    const QList<contrib::Backend> backends = contrib::sandboxBackends();
    if (backends.isEmpty())
        m_backendRows->addWidget(hint("None. A plugin can add one (a virtual machine, another computer …): it is "
                                      "offered here once it passes the checks that it keeps code from your Mac."));
    bool chosenThere = false;
    for (const contrib::Backend &b : backends) {
        const QString title = b.c.json.value("title").toString(b.c.id).left(40);
        const QString isolation = isolationWords(b.c.json.value("isolation").toString());
        const QJsonObject found = plugins::probes(b.plugin.m.id).value("backends").toObject().value(b.c.id).toObject();
        QString state = b.passed ? QStringLiteral("passed the checks")
                        : found.isEmpty() || plugins::probes(b.plugin.m.id).value("digest").toString() !=
                                                 plugins::filesDigest(b.plugin)
                            ? QStringLiteral("not checked yet")
                            : QStringLiteral("⚠ failed the checks");
        auto *row = new QWidget;
        auto *h = new QHBoxLayout(row);
        h->setContentsMargins(0, 0, 0, 0);
        auto *label = new QLabel(QStringLiteral("%1 — the %2 plugin · runs code in %3 · %4")
                                     .arg(title, b.plugin.m.name, isolation, state));
        label->setWordWrap(true);
        label->setTextFormat(Qt::PlainText);
        label->setObjectName(QStringLiteral("backendState-") + b.c.id);
        auto *check = new QPushButton(b.passed ? "Check again" : "Check");
        check->setObjectName(QStringLiteral("checkBackend-") + b.c.id);
        check->setToolTip("Run code through it that tries to reach the network, read and write your files, outlast "
                          "its time limit and see the app's environment: it is offered only if all of that fails");
        const QString pluginId = b.plugin.m.id, backendId = b.c.id;
        connect(check, &QPushButton::clicked, this, [this, pluginId, backendId, check] {
            checkBackend(pluginId, backendId, check);
        });
        h->addWidget(label, 1);
        h->addWidget(check);
        m_backendRows->addWidget(row);
        if (b.passed) {
            m_sandbox->addItem(QStringLiteral("From a plugin: %1 (the %2 plugin; %3)").arg(title, b.plugin.m.name, isolation),
                               b.c.id);
            m_sandbox->setItemData(m_sandbox->count() - 1, true, Qt::UserRole + 1);
            chosenThere = chosenThere || chosen == b.c.id;
        }
    }
    static const QStringList own{"auto", "apple", "docker", "seatbelt"};
    if (!own.contains(chosen) && !chosen.isEmpty() && !chosenThere) {
        m_sandbox->addItem(QStringLiteral("%1 (a plugin's sandbox that can't be used now)").arg(chosen), chosen);
        m_sandbox->setItemData(m_sandbox->count() - 1, true, Qt::UserRole + 1);
    }
    m_sandbox->setCurrentIndex(qMax(0, m_sandbox->findData(chosen)));
}

void SettingsDialog::checkBackend(const QString &plugin, const QString &backend, QPushButton *button) {
    plugins::Plugin p;
    if (!plugins::find(plugin, &p))
        return;
    button->setEnabled(false);
    button->setText("Checking…");
    auto *run = new QProcess(this);
    // The app's environment for its own Python (no __pycache__ in the signed app or the plugin),
    // with the library; and a time limit, as a plugin's program might never answer.
    QProcessEnvironment env = commands::environment();
    env.insert("PYTHONPATH", plugins::sdkDir());
    env.insert("PYTHONDONTWRITEBYTECODE", "1");
    run->setProcessEnvironment(env);
    auto *limit = new QTimer(run);
    limit->setSingleShot(true);
    connect(limit, &QTimer::timeout, run, [run] { run->kill(); });
    limit->start(240000);
    connect(run, &QProcess::finished, this, [this, run, p, backend] {
        const QJsonObject result = QJsonDocument::fromJson(run->readAllStandardOutput()).object();
        run->deleteLater();
        QString why;
        QJsonObject saved{{"ok", result.value("ok").toBool()}, {"results", result.value("results")}};
        if (result.isEmpty())
            saved = QJsonObject{{"ok", false}, {"results", QJsonArray{QJsonObject{
                {"name", "check"}, {"ok", false}, {"detail", "the check didn't finish: see its plugin's log"}}}}};
        plugins::saveProbes(p, backend, saved, &why);
        QStringList lines;
        for (const QJsonValue &r : saved["results"].toArray())
            lines << QStringLiteral("%1 %2%3").arg(r["ok"].toBool() ? QStringLiteral("✓") : QStringLiteral("✗"),
                                                    r["name"].toString(),
                                                    r["detail"].toString().isEmpty() ? QString()
                                                                                     : QStringLiteral(": ") + r["detail"].toString());
        if (!result.value("error").toString().isEmpty())
            lines.prepend(result.value("error").toString());
        QMessageBox::information(this, "Check the sandbox",
                                 (saved["ok"].toBool() ? QStringLiteral("It passed: it is now offered in the menu.\n\n")
                                                       : QStringLiteral("It didn't pass, so it isn't offered.\n\n")) +
                                     lines.join('\n'));
        fillBackends();
    });
    run->start(commands::pythonProgram(),
               {commands::pythonDir() + QStringLiteral("/backend_check.py"), QStringLiteral("--plugin"), p.dir,
                QStringLiteral("--backend"), backend, QStringLiteral("--data"), plugins::dataFolder(p.m.id)});
}

void SettingsDialog::accept() {
    QString why;
    if (!m_providers->validate(&why)) {
        m_tabs->setCurrentIndex(1);
        QMessageBox::warning(this, "Settings", why);
        return;
    }
    m_result.providers  = m_providers->providers();
    m_result.python     = m_python->text().trimmed().isEmpty() ? QStringLiteral("python3") : m_python->text().trimmed();
    m_result.claude     = m_claude->text().trimmed();
    m_result.scriptsDir = m_scripts->text().trimmed();
    m_result.checkUpdates = m_checkUpdates->isChecked();
    m_result.autoUpdate   = m_autoUpdate->isChecked();
    m_result.theme      = pickedTheme();
    m_result.appearance = m_appearance->currentData().toString();
    m_result.recentHours = m_recentHours->value();
    m_result.sandbox     = m_sandbox->currentData().toString();
    m_result.sandboxExtras.clear();
    for (const auto &[id, box] : m_switches)
        if (box->isChecked())
            m_result.sandboxExtras << id;
    QDialog::accept();
}

// A tab does not tell the dialog how tall its wrapped hints need it to be at
// the width it gets, so work that out once the dialog has its width.
void SettingsDialog::showEvent(QShowEvent *e) {
    QDialog::showEvent(e);
    const int width = m_tabs->currentWidget()->width();
    int need = 0;
    for (int i = 0; i < m_tabs->count(); ++i)
        need = qMax(need, m_tabs->widget(i)->layout()->totalHeightForWidth(width));
    const int grow = need - m_tabs->currentWidget()->height();
    if (grow > 0)
        resize(this->width(), height() + grow);
}

void SettingsDialog::reject() {
    style::showSaved();                      // nothing changes on Cancel, the look included
    QDialog::reject();
}

QString SettingsDialog::pickedTheme() const {
    QAbstractButton *b = m_themes->checkedButton();
    return b ? b->property("themeId").toString() : QString::fromLatin1(style::themes().first().id);
}

void SettingsDialog::preview() {
    style::show(pickedTheme(), m_appearance->currentData().toString());
}
