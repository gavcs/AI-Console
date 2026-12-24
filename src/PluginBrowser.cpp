#include "PluginBrowser.h"

#include <QCheckBox>
#include <QDialogButtonBox>
#include <QFile>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QScrollArea>
#include <QVBoxLayout>

#include "PanelView.h"
#include "PluginsPanel.h"

namespace {
QString esc(const QString &s) { return s.toHtmlEscaped(); }

// Whether it is installed, and how its version compares with the index's newest it can use.
QString status(const pluginindex::Entry &e, QString *button) {
    plugins::Plugin p;
    const pluginindex::Version *best = e.best();
    if (!best) {
        *button = QString();
        return QStringLiteral("needs a newer QwO");
    }
    if (!plugins::find(e.id, &p)) {
        *button = QStringLiteral("Install");
        return QStringLiteral("not installed");
    }
    if (p.origin == QLatin1String("development")) {
        *button = QStringLiteral("Switch to %1").arg(best->version);
        return QStringLiteral("you have a development copy (%1); switching keeps its folder").arg(p.m.version);
    }
    if (plugins::compareVersions(best->version, p.m.version) > 0) {
        *button = QStringLiteral("Update to %1").arg(best->version);
        return QStringLiteral("installed %1 · %2 is out").arg(p.m.version, best->version);
    }
    *button = QString();
    return QStringLiteral("installed %1").arg(p.m.version);
}
} // namespace

PluginBrowser::PluginBrowser(PluginsPanel *panel, QWidget *parent) : QDialog(parent), m_panel(panel) {
    setWindowTitle("Browse plugins");
    resize(640, 560);
    auto *intro = new QLabel("Plugins listed by the indexes below. Being listed means whoever keeps the index "
                             "reviewed that version; nothing more. Installing downloads it, checks its SHA-256 "
                             "against the index, and shows its install page first, like any plugin.");
    intro->setObjectName("subtle");
    intro->setWordWrap(true);
    m_state = new QLabel;
    m_state->setObjectName("browserState");
    m_state->setWordWrap(true);
    m_state->setTextFormat(Qt::PlainText);
    m_list = new QListWidget;
    m_list->setObjectName("browserList");
    m_details = new QLabel;
    m_details->setObjectName("browserDetails");
    m_details->setWordWrap(true);
    m_details->setTextFormat(Qt::RichText);
    m_details->setOpenExternalLinks(true);
    m_details->setAlignment(Qt::AlignTop | Qt::AlignLeft);
    m_install = new QPushButton("Install");
    m_install->setObjectName("browserInstall");
    m_install->setEnabled(false);
    auto *again = new QPushButton("Look again");
    again->setObjectName("browserReload");
    auto *edit = new QPushButton("Indexes…");
    edit->setObjectName("browserIndexes");
    edit->setToolTip("The addresses of the plugin indexes to look in");
    m_daily = new QCheckBox("Check once a day for newer versions of installed plugins");
    m_daily->setObjectName("browserDaily");
    m_daily->setChecked(pluginindex::checksUpdates());
    m_daily->setToolTip("Fetches the indexes when the app starts, at most once a day, and says in Settings → "
                        "Plugins which have a newer version. Nothing is installed by itself.");

    connect(m_list, &QListWidget::currentRowChanged, this, [this] { showDetails(); });
    connect(again, &QPushButton::clicked, this, [this] { reload(); });
    connect(edit, &QPushButton::clicked, this, [this] { editIndexes(); });
    connect(m_daily, &QCheckBox::toggled, this, [this](bool on) {
        QString why;
        if (!pluginindex::setChecksUpdates(on, &why))
            QMessageBox::warning(this, "Browse plugins", why);
    });
    connect(m_install, &QPushButton::clicked, this, [this] {
        const int row = m_list->currentRow();
        if (row >= 0 && row < m_entries.size())
            install(m_entries[row]);
    });

    auto *buttons = new QHBoxLayout;
    buttons->addWidget(again);
    buttons->addWidget(edit);
    buttons->addStretch(1);
    buttons->addWidget(m_install);
    auto *close = new QDialogButtonBox(QDialogButtonBox::Close);
    connect(close, &QDialogButtonBox::rejected, this, &QDialog::reject);
    auto *v = new QVBoxLayout(this);
    v->addWidget(intro);
    v->addWidget(m_state);
    v->addWidget(m_list, 1);
    v->addLayout(buttons);
    auto *scroll = new QScrollArea;             // a long description scrolls
    scroll->setObjectName("browserScroll");
    scroll->setWidget(m_details);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    v->addWidget(scroll, 1);
    v->addWidget(m_daily);
    v->addWidget(close);
    reload();
}

void PluginBrowser::reload() {
    m_state->setText(QStringLiteral("Looking in %1…").arg(pluginindex::indexes().join(", ")));
    m_list->clear();
    m_details->clear();
    m_install->setEnabled(false);
    QPointer<PluginBrowser> self(this);
    pluginindex::fetch(pluginindex::indexes(), [self](const QList<pluginindex::Entry> &entries, const QStringList &errors) {
        if (!self)
            return;
        self->m_entries = entries;
        self->m_errors = errors;
        // What it found is also what the daily check would say.
        QJsonObject found;
        for (const pluginindex::Update &u : pluginindex::updates(entries))
            found[u.plugin.m.id] = QJsonObject{{"version", u.version.version}, {"index", u.entry.index}};
        QString why;
        pluginindex::markChecked(found, &why);
        self->draw();
    });
}

void PluginBrowser::draw() {
    const int keep = m_list->currentRow();
    m_list->clear();
    for (const pluginindex::Entry &e : m_entries) {
        QString button;
        const QString st = status(e, &button);
        auto *item = new QListWidgetItem(QStringLiteral("%1 — by %2 · %3").arg(e.name, e.author, st), m_list);
        item->setToolTip(plainTip(e.description));
    }
    QString state = m_entries.isEmpty() ? QStringLiteral("No plugins found.")
                                        : QStringLiteral("%1 plugin%2 listed.").arg(m_entries.size()).arg(m_entries.size() == 1 ? "" : "s");
    if (!m_errors.isEmpty())
        state += QStringLiteral("\n⚠ ") + m_errors.join(QStringLiteral("\n⚠ "));
    m_state->setText(state);
    if (m_list->count())
        m_list->setCurrentRow(qBound(0, keep, m_list->count() - 1));
    showDetails();
}

void PluginBrowser::showDetails() {
    const int row = m_list->currentRow();
    if (row < 0 || row >= m_entries.size()) {
        m_details->clear();
        m_install->setEnabled(false);
        return;
    }
    const pluginindex::Entry &e = m_entries[row];
    QString button;
    const QString st = status(e, &button);
    const pluginindex::Version *best = e.best();
    QString html = QStringLiteral("<b>%1</b> · by %2 · %3<br>%4<br>Source: <a href=\"%5\">%5</a><br>")
                       .arg(esc(e.name), esc(e.author), esc(e.license), esc(e.description), esc(e.source));
    if (best)
        html += QStringLiteral("Version %1 (plugin API %2), %3 KB, SHA-256 <tt>%4</tt><br>")
                    .arg(esc(best->version), esc(best->api)).arg(qMax<qint64>(1, best->size / 1024)).arg(esc(best->sha256));
    if (!e.reviewed.isEmpty())
        html += QStringLiteral("Reviewed for the index %1.<br>").arg(esc(e.reviewed));
    html += QStringLiteral("From %1 · %2").arg(esc(e.index), esc(st));
    m_details->setText(html);
    m_install->setText(button.isEmpty() ? QStringLiteral("Install") : button);
    m_install->setEnabled(!button.isEmpty() && !m_busy);
}

void PluginBrowser::install(const pluginindex::Entry &e) {
    const pluginindex::Version *best = e.best();
    if (!best || m_busy)
        return;
    m_busy = true;
    m_install->setEnabled(false);
    m_state->setText(QStringLiteral("Downloading %1 %2…").arg(e.name, best->version));
    QPointer<PluginBrowser> self(this);
    const pluginindex::Version v = *best;
    pluginindex::download(
        v,
        [self, e](qint64 got, qint64 total) {
            if (self)
                self->m_state->setText(QStringLiteral("Downloading %1: %2 KB%3").arg(e.name).arg(got / 1024)
                                           .arg(total > 0 ? QStringLiteral(" of %1 KB").arg(total / 1024) : QString()));
        },
        [self, e, v](const QString &file, const QString &error) {
            if (!self)
                return;
            self->m_busy = false;
            if (!error.isEmpty()) {
                self->m_state->setText(QStringLiteral("%1: %2").arg(e.name, error));
                self->showDetails();
                return;
            }
            plugins::Candidate c = plugins::stageArchive(file);
            QFile::remove(file);
            // It must be what the index says it is.
            if (c.error.isEmpty() && (c.m.id != e.id || c.m.version != v.version))
                c.error = QStringLiteral("the archive is %1 %2, but the index lists %3 %4").arg(c.m.id, c.m.version, e.id, v.version);
            const QString note = QStringLiteral("From the index %1, which lists this version with this SHA-256%2.")
                                     .arg(e.index, e.reviewed.isEmpty() ? QString()
                                                                        : QStringLiteral(" (reviewed %1)").arg(e.reviewed));
            if (self->m_panel->offer(c, note)) {
                QString why;
                pluginindex::rememberIndex(e.id, e.index, &why);
                self->m_state->setText(QStringLiteral("Installed %1 %2. Turn it on in Settings → Plugins.").arg(e.name, v.version));
            } else {
                self->m_state->setText(c.error.isEmpty() ? QStringLiteral("Not installed.")
                                                         : QStringLiteral("Not installed: %1").arg(c.error));
            }
            self->draw();
        });
}

void PluginBrowser::editIndexes() {
    bool ok = false;
    const QString text = QInputDialog::getMultiLineText(
        this, "Plugin indexes",
        "The addresses of the plugin indexes to look in, one a line (https, or a file on this Mac). The first is "
        "QwO's own; others are run by whoever runs them.",
        pluginindex::indexes().join('\n'), &ok);
    if (!ok)
        return;
    QStringList urls;
    for (const QString &line : text.split('\n'))
        if (!line.trimmed().isEmpty())
            urls << line.trimmed();
    QString why;
    if (!pluginindex::setIndexes(urls, &why)) {
        QMessageBox::warning(this, "Plugin indexes", why);
        return;
    }
    reload();
}
