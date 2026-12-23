#include "SettingsDialog.h"

#include <QButtonGroup>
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
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QShowEvent>
#include <QTabWidget>
#include <tuple>
#include <QUrl>
#include <QVBoxLayout>

#include "Commands.h"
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
    m_sandbox = new QComboBox;
    m_sandbox->setObjectName("sandboxChoice");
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

    // Emulation: each is off until you turn it on, as each downloads a lot and runs code another way.
    auto *emulation = new QLabel("<b>Emulation</b>");
    sandboxForm->addRow(emulation);
    sandboxForm->addRow(QString(), hint(
        "Each is off until you turn it on. While one is off, the model is told so and its runs and installs "
        "are refused. Apple containers only."));
    m_intel = new QCheckBox("Intel (x86_64) programs, through Rosetta");
    m_intel->setObjectName("extraIntel");
    sandboxForm->addRow(m_intel);
    auto *rosetta = hint("Rosetta for Linux: checking…");
    rosetta->setObjectName("rosettaState");
    sandboxForm->addRow(QString(), hint(
        "Runs an Intel build of a system (and Arch Linux, which is Intel only) through Apple's Rosetta for "
        "Linux. Each system's Intel image is a separate download the first time it is used (a few hundred MB "
        "each), and each chat gets a separate Intel box. Slower than this Mac's own programs."));
    sandboxForm->addRow(QString(), rosetta);
    m_cpus = new QCheckBox("Other CPUs' programs (ARM 32-bit, MIPS, RISC-V, PowerPC …), through emulators");
    m_cpus->setObjectName("extraCpus");
    sandboxForm->addRow(m_cpus);
    sandboxForm->addRow(QString(), hint(
        "Lets the model install an emulator (QEMU's user mode, box64, FEX) in a chat's box, which you approve "
        "like any install: up to about 500 MB in that box. Much slower than this Mac's own programs."));
    m_windows = new QCheckBox("Windows programs, through Wine");
    m_windows->setObjectName("extraWindows");
    sandboxForm->addRow(m_windows);
    sandboxForm->addRow(QString(), hint(
        "⚠ Lets the model install Wine in the windows system (Arch Linux, Intel, so it needs Intel programs "
        "on): about 900 MB in each chat that uses it, besides Arch's Intel image. 64-bit console programs "
        "only: not 32-bit, .NET or programs with windows. Wine is not a sandbox: the virtual machine is."));
    m_intel->setChecked(current.sandboxExtras.contains("intel"));
    m_cpus->setChecked(current.sandboxExtras.contains("cpus"));
    m_windows->setChecked(current.sandboxExtras.contains("windows") && m_intel->isChecked());
    connect(m_windows, &QCheckBox::toggled, this, [this](bool on) { if (on) m_intel->setChecked(true); });
    connect(m_intel, &QCheckBox::toggled, this, [this](bool on) { if (!on) m_windows->setChecked(false); });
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
        m_intel->setChecked(d.sandboxExtras.contains("intel"));
        m_cpus->setChecked(d.sandboxExtras.contains("cpus"));
        m_windows->setChecked(d.sandboxExtras.contains("windows"));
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
    resize(660, 0);
    auto *layout = new QVBoxLayout(this);
    layout->addWidget(tabs);
    layout->addWidget(hint("Changes apply to sessions started from now on. A chat that is open keeps what it was "
                           "started with until you use Continue on the start page."));
    layout->addLayout(bottom);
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
    m_result.theme      = pickedTheme();
    m_result.appearance = m_appearance->currentData().toString();
    m_result.recentHours = m_recentHours->value();
    m_result.sandbox     = m_sandbox->currentData().toString();
    m_result.sandboxExtras.clear();
    for (auto [box, id] : {std::pair{m_intel, "intel"}, std::pair{m_cpus, "cpus"}, std::pair{m_windows, "windows"}})
        if (box->isChecked())
            m_result.sandboxExtras << QString::fromLatin1(id);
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
