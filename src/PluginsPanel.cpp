#include "PluginsPanel.h"

#include <QCheckBox>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QSignalBlocker>
#include <QVBoxLayout>

#include "Contributions.h"

namespace {
QString esc(const QString &s) { return s.toHtmlEscaped(); }

QString originText(const QString &origin) {
    return origin == QLatin1String("app")           ? QStringLiteral("comes with the app")
           : origin == QLatin1String("development") ? QStringLiteral("in development (not pinned)")
                                                     : QStringLiteral("installed");
}

QString list(const QStringList &items) {
    if (items.isEmpty())
        return {};
    QString out = QStringLiteral("<ul style='margin-top:2px; margin-bottom:6px'>");
    for (const QString &i : items)
        out += QStringLiteral("<li>%1</li>").arg(esc(i));
    return out + QStringLiteral("</ul>");
}

// What a plugin is, in words: shared by the install page and the details under the list.
QString about(const plugins::Manifest &m) {
    QString html = QStringLiteral("<b>%1</b> %2 · by %3 · %4<br>%5<br>Source: <a href=\"%6\">%6</a>")
                       .arg(esc(m.name), esc(m.version), esc(m.author), esc(m.license), esc(m.description), esc(m.source));
    QStringList gives, asks, needs;
    for (const plugins::Contribution &c : m.contributions)
        gives << plugins::contributionText(c);
    for (const QJsonValue &p : m.permissions)
        asks << plugins::permissionText(p.toObject());
    for (const QJsonValue &p : m.permissions)
        if (const QString companion = p["companion"].toString(); !companion.isEmpty())
            needs << QStringLiteral("%1 needs its companion: %2").arg(p["name"].toString(p["id"].toString()), companion);
    for (const QJsonValue &d : m.downloads)
        needs << QStringLiteral("downloads %1 (about %2 MB)").arg(d["what"].toString(), d["size_mb"].toVariant().toString());
    html += QStringLiteral("<p><b>Adds</b>%1").arg(list(gives));
    if (!m.skipped.isEmpty())
        html += QStringLiteral("<b>Not used by this version of AI Console</b>%1").arg(list(m.skipped));
    html += QStringLiteral("<b>Asks for</b>%1").arg(asks.isEmpty() ? QStringLiteral("<br>nothing<br>") : list(asks));
    if (!needs.isEmpty())
        html += QStringLiteral("<b>Needs</b>%1").arg(list(needs));
    if (!m.warnings.isEmpty())
        html += QStringLiteral("<b>⚠ Warnings</b>%1").arg(list(m.warnings));
    html += m.hasProgram()
                ? QStringLiteral("<b>Its program</b><br>It has a program of its own, which runs as you, with your files "
                                 "and the network, whatever it asks for here: installing it means trusting its "
                                 "author. (This version of AI Console doesn't start it yet.)")
                : QStringLiteral("<b>Its program</b><br>None: it is only data, and runs nothing on this Mac by itself. "
                                 "A server you add from one of its presets runs what you see when you add it.");
    return html + QStringLiteral("</p>");
}
} // namespace

QString PluginsPanel::installPage(const plugins::Candidate &c, const plugins::Plugin *installed, const QString &clash) {
    QString html;
    if (!c.error.isEmpty())
        return QStringLiteral("<b>This can't be installed:</b> %1").arg(esc(c.error));
    if (installed) {
        const plugins::Changes ch = plugins::changes(*installed, c.m);
        html += QStringLiteral("<p><b>Update</b> from %1 to %2.").arg(esc(ch.fromVersion), esc(c.m.version));
        if (!ch.newPermissions.isEmpty())
            html += QStringLiteral("<br><b>⚠ It asks for more than before:</b>%1").arg(list(ch.newPermissions));
        if (!ch.newContributions.isEmpty())
            html += QStringLiteral("<br>New:%1").arg(list(ch.newContributions));
        if (!ch.goneContributions.isEmpty())
            html += QStringLiteral("<br>No longer has:%1").arg(list(ch.goneContributions));
        if (!ch.any())
            html += QStringLiteral(" It asks for nothing new.");
        html += QStringLiteral(" The version it replaces is kept, to go back to.</p>");
    }
    html += about(c.m);
    if (!clash.isEmpty())
        html += QStringLiteral("<p><b>This can't be installed:</b> %1.</p>").arg(esc(clash));
    else if (c.origin == QLatin1String("development"))
        html += QStringLiteral("<p>Installed for development: it stays in %1 and is used from there, so changes "
                               "you make show at once. It isn't pinned.</p>").arg(esc(QDir::toNativeSeparators(c.dir)));
    else
        html += QStringLiteral("<p>SHA-256 of the archive: <tt>%1</tt><br>Every file is pinned: if one changes, the "
                               "plugin is turned off.%2</p>")
                    .arg(esc(c.sha256), installed ? QString() : QStringLiteral(" It installs turned off."));
    return html;
}

PluginsPanel::PluginsPanel(QWidget *parent) : QWidget(parent) {
    auto *intro = new QLabel("Plugins add to the app: MCP server presets, sandbox systems and sandbox switches, for "
                             "now. Each is off until you turn it on (those that come with the app are on). Changes "
                             "here are made at once; chats started from now on get them, and a plugin's switches "
                             "show in the Sandbox tab the next time Settings opens.");
    intro->setObjectName("subtle");
    intro->setWordWrap(true);
    m_list = new QListWidget;
    m_list->setObjectName("pluginList");
    m_list->setMinimumHeight(120);
    m_details = new QLabel;
    m_details->setObjectName("pluginDetails");
    m_details->setWordWrap(true);
    m_details->setTextFormat(Qt::RichText);
    m_details->setOpenExternalLinks(true);
    m_details->setTextInteractionFlags(Qt::TextBrowserInteraction);
    m_details->setAlignment(Qt::AlignTop | Qt::AlignLeft);

    auto *fromArchive = new QPushButton("Install from archive…");
    fromArchive->setObjectName("installArchive");
    fromArchive->setToolTip("A plugin's release archive (.zip, .tar.gz or .tar.xz), for example from its GitHub "
                            "releases page");
    auto *fromFolder = new QPushButton("Install for development…");
    fromFolder->setObjectName("installFolder");
    fromFolder->setToolTip("A plugin you are writing: used from its folder, not pinned");
    m_goBack = new QPushButton("Go back a version");
    m_goBack->setObjectName("goBackPlugin");
    m_remove = new QPushButton("Remove");
    m_remove->setObjectName("removePlugin");

    connect(fromArchive, &QPushButton::clicked, this, [this] {
        const QString file = QFileDialog::getOpenFileName(this, "Install a plugin", QDir::homePath() + "/Downloads",
                                                          "Plugin archives (*.zip *.tar.gz *.tgz *.tar.xz *.tar)");
        if (!file.isEmpty())
            offer(plugins::stageArchive(file));
    });
    connect(fromFolder, &QPushButton::clicked, this, [this] {
        const QString dir = QFileDialog::getExistingDirectory(this, "A plugin's folder (with its plugin.json)",
                                                              QDir::homePath());
        if (!dir.isEmpty())
            offer(plugins::stageFolder(dir));
    });
    connect(m_remove, &QPushButton::clicked, this, [this] {
        const QString id = selectedId();
        plugins::Plugin p;
        if (id.isEmpty() || !plugins::find(id, &p))
            return;
        QMessageBox ask(QMessageBox::Question, "Remove plugin",
                        QStringLiteral("Remove %1?").arg(p.m.name.isEmpty() ? id : p.m.name),
                        QMessageBox::NoButton, this);
        ask.setInformativeText(p.origin == QLatin1String("development")
                                   ? "Its folder is left where it is."
                                   : "Its files are deleted. A server you added from one of its presets stays in your "
                                     "MCP servers, but won't find the plugin's files.");
        auto *keep = new QCheckBox("Keep its data (to use again if you install it later)");
        keep->setChecked(true);
        ask.setCheckBox(keep);
        QPushButton *yes = ask.addButton("Remove", QMessageBox::DestructiveRole);
        ask.addButton(QMessageBox::Cancel);
        ask.exec();
        if (ask.clickedButton() != yes)
            return;
        QString why;
        if (!plugins::remove(id, keep->isChecked(), &why))
            QMessageBox::warning(this, "Remove plugin", why);
        refresh();
    });
    connect(m_goBack, &QPushButton::clicked, this, [this] {
        QString why;
        if (!plugins::goBack(selectedId(), &why))
            QMessageBox::warning(this, "Go back a version", why);
        refresh();
    });
    connect(m_list, &QListWidget::currentRowChanged, this, [this] { showDetails(); });
    connect(m_list, &QListWidget::itemChanged, this, [this](QListWidgetItem *item) {
        const QString id = item->data(Qt::UserRole).toString();
        const bool on = item->checkState() == Qt::Checked;
        QString why;
        if (!plugins::setOn(id, on, &why))
            QMessageBox::warning(this, "Plugins", why);
        refresh();
    });

    auto *buttons = new QHBoxLayout;
    buttons->addWidget(fromArchive);
    buttons->addWidget(fromFolder);
    buttons->addStretch(1);
    buttons->addWidget(m_goBack);
    buttons->addWidget(m_remove);
    auto *v = new QVBoxLayout(this);
    v->setContentsMargins(0, 0, 0, 0);
    v->addWidget(intro);
    v->addWidget(m_list);
    v->addLayout(buttons);
    v->addWidget(m_details, 1);
    refresh();
}

QString PluginsPanel::selectedId() const {
    const QListWidgetItem *item = m_list->currentItem();
    return item ? item->data(Qt::UserRole).toString() : QString();
}

void PluginsPanel::refresh() {
    const QString keep = selectedId();
    const QSignalBlocker block(m_list);
    m_list->clear();
    for (const plugins::Plugin &p : plugins::all()) {
        QString text = QStringLiteral("%1 %2 — %3").arg(p.m.name.isEmpty() ? p.m.id : p.m.name, p.m.version,
                                                        originText(p.origin));
        if (!p.problem.isEmpty())
            text += QStringLiteral("\n⚠ ") + p.problem;
        auto *item = new QListWidgetItem(text, m_list);
        item->setData(Qt::UserRole, p.m.id);
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        item->setCheckState(p.on && p.problem.isEmpty() ? Qt::Checked : Qt::Unchecked);
        item->setToolTip(p.m.description);
        if (p.m.id == keep)
            m_list->setCurrentItem(item);
    }
    if (!m_list->currentItem() && m_list->count())
        m_list->setCurrentRow(0);
    if (!m_list->count())
        m_details->setText("No plugins yet.");
    showDetails();
}

void PluginsPanel::showDetails() {
    const QString id = selectedId();
    plugins::Plugin p;
    const bool found = !id.isEmpty() && plugins::find(id, &p);
    m_remove->setEnabled(found && p.origin != QLatin1String("app"));
    m_goBack->setEnabled(found && plugins::hasPrevious(id));
    if (!found)
        return;
    QString html = about(p.m);
    const QString origin = originText(p.origin);
    html += QStringLiteral("<p>%1%2</p>").arg(esc(origin.left(1).toUpper() + origin.mid(1)),
                                              p.origin == QLatin1String("development")
                                                  ? QStringLiteral(": %1").arg(esc(QDir::toNativeSeparators(p.dir)))
                                                  : QString());
    if (!p.problem.isEmpty())
        html = QStringLiteral("<p><b>⚠ %1</b></p>").arg(esc(p.problem)) + html;
    m_details->setText(html);
}

bool PluginsPanel::offer(const plugins::Candidate &c) {
    plugins::Plugin installed;
    const bool update = c.error.isEmpty() && plugins::find(c.m.id, &installed);
    QString clash = c.error.isEmpty() ? contrib::clash(c.m) : QString();
    if (update && installed.origin == QLatin1String("app"))
        clash = QStringLiteral("a plugin with this id comes with the app");
    QMessageBox page(QMessageBox::NoIcon, update ? "Update plugin" : "Install plugin",
                     installPage(c, update ? &installed : nullptr, clash), QMessageBox::NoButton, this);
    page.setObjectName("pluginInstallPage");
    page.setTextFormat(Qt::RichText);
    QPushButton *yes = nullptr;
    if (c.error.isEmpty() && clash.isEmpty())
        yes = page.addButton(update ? "Update" : "Install", QMessageBox::AcceptRole);
    page.addButton(yes ? QMessageBox::Cancel : QMessageBox::Close);
    page.exec();
    bool done = false;
    if (yes && page.clickedButton() == yes) {
        QString why;
        done = plugins::install(c, &why);
        if (!done)
            QMessageBox::warning(this, "Install plugin", why);
    }
    if (!done)
        plugins::discard(c);
    refresh();
    for (int i = 0; done && i < m_list->count(); ++i)
        if (m_list->item(i)->data(Qt::UserRole).toString() == c.m.id)
            m_list->setCurrentRow(i);
    return done;
}
