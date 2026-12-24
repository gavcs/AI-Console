#include "PluginsPanel.h"

#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QVBoxLayout>

#include <QCheckBox>
#include <QComboBox>
#include <QDesktopServices>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QLineEdit>
#include <QScreen>
#include <QTextBrowser>
#include <QTextDocument>
#include <QUrl>

#include "Contributions.h"
#include "PanelView.h"
#include "PluginBrowser.h"
#include "PluginIndex.h"
#include "PluginHost.h"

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
    QString html = QStringLiteral("<p><b>%1</b> %2 · by %3 · %4<br>%5<br>Source: <a href=\"%6\">%6</a></p>")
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
        html += QStringLiteral("<b>Not used by this version of QwO</b>%1").arg(list(m.skipped));
    html += QStringLiteral("<b>Asks for</b>%1").arg(asks.isEmpty() ? QStringLiteral("<br>nothing<br>") : list(asks));
    if (!needs.isEmpty())
        html += QStringLiteral("<b>Needs</b>%1").arg(list(needs));
    if (!m.warnings.isEmpty())
        html += QStringLiteral("<b>⚠ Warnings</b>%1").arg(list(m.warnings));
    html += m.hasProgram()
                ? QStringLiteral("<b>Its program</b><br>It has a program of its own, which runs as you while the "
                                 "plugin is on. The app gives it only what it asks for here, but a program can open "
                                 "your files or the network by itself: installing it means trusting its author.")
                : QStringLiteral("<b>Its program</b><br>None: it is only data, and runs nothing on this Mac by itself. "
                                 "A server you add from one of its presets runs what you see when you add it.");
    return html + QStringLiteral("</p>");
}
} // namespace

QString PluginsPanel::installPage(const plugins::Candidate &c, const plugins::Plugin *installed, const QString &clash,
                                  const QString &from) {
    QString html;
    if (!from.isEmpty() && c.error.isEmpty())
        html += QStringLiteral("<p>%1</p>").arg(esc(from));
    if (!c.error.isEmpty())
        return QStringLiteral("<b>This can't be installed:</b> %1").arg(esc(c.error));
    if (installed && installed->origin == QLatin1String("development") && c.origin != installed->origin) {
        html += QStringLiteral("<p><b>Switch</b> from your development copy (%1, used from %2) to this version. "
                               "Your folder is left where it is, and the plugin's data and settings are kept.</p>")
                    .arg(esc(installed->m.version), esc(QDir::toNativeSeparators(installed->dir)));
    } else if (installed && installed->origin == QLatin1String("installed") && c.origin == QLatin1String("development")) {
        html += QStringLiteral("<p><b>Switch</b> from the installed copy (%1) to your development folder: it is used "
                               "from %2, so changes you make show at once, and it isn't pinned. The installed copy "
                               "is kept: <b>Go back a version</b> returns to it.</p>")
                    .arg(esc(installed->m.version), esc(QDir::toNativeSeparators(c.dir)));
        const QStringList more = plugins::changes(*installed, c.m).newPermissions;
        if (!more.isEmpty())
            html += QStringLiteral("<p><b>⚠ It asks for more than before:</b>%1</p>").arg(list(more));
        html += QStringLiteral("<hr>");
    } else if (installed && installed->origin == QLatin1String("development")) {
        // The same development folder picked again (or Allow): it's about what it may do now.
        const plugins::Changes ch = plugins::changes(*installed, c.m);
        html += QStringLiteral("<p>You use <b>%1</b> from %2.").arg(esc(c.m.name), esc(QDir::toNativeSeparators(c.dir)));
        if (ch.fromVersion != c.m.version)
            html += QStringLiteral(" Its folder now has %1 (you installed %2).").arg(esc(c.m.version), esc(ch.fromVersion));
        html += QStringLiteral("</p>");
        if (!ch.newPermissions.isEmpty())
            html += QStringLiteral("<p><b>⚠ It now asks for more than you allowed:</b>%1<b>Allow</b> lets it do "
                                   "that; until then it stays off.</p>").arg(list(ch.newPermissions));
        else
            html += QStringLiteral("<p>It asks for nothing you haven't allowed.</p>");
        if (!ch.newContributions.isEmpty())
            html += QStringLiteral("<p>New:%1</p>").arg(list(ch.newContributions));
        if (!ch.goneContributions.isEmpty())
            html += QStringLiteral("<p>No longer has:%1</p>").arg(list(ch.goneContributions));
        html += QStringLiteral("<hr>");
    } else if (installed) {
        const plugins::Changes ch = plugins::changes(*installed, c.m);
        if (ch.fromVersion == c.m.version)
            html += QStringLiteral("<p><b>Install</b> %1 again.").arg(esc(c.m.version));
        else
            html += QStringLiteral("<p><b>Update</b> from %1 to %2.").arg(esc(ch.fromVersion), esc(c.m.version));
        if (!ch.any())
            html += QStringLiteral(" It asks for nothing new.");
        html += QStringLiteral(" The version it replaces is kept, to go back to.</p>");
        if (!ch.newPermissions.isEmpty())
            html += QStringLiteral("<p><b>⚠ It asks for more than before:</b>%1</p>").arg(list(ch.newPermissions));
        if (!ch.newContributions.isEmpty())
            html += QStringLiteral("<p>New:%1</p>").arg(list(ch.newContributions));
        if (!ch.goneContributions.isEmpty())
            html += QStringLiteral("<p>No longer has:%1</p>").arg(list(ch.goneContributions));
        html += QStringLiteral("<hr>");
    }
    html += about(c.m);
    if (!clash.isEmpty())
        html += QStringLiteral("<p><b>This can't be installed:</b> %1.</p>").arg(esc(clash));
    else if (c.origin == QLatin1String("development") && installed)
        ;                                           // the top of the page already says where it's used from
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
    auto *intro = new QLabel("Plugins add to the app: MCP server presets, commands, file actions, chat presets, "
                             "panels in your chats, sandboxes and more. Each is off until you turn it on. Changes "
                             "here are made at once; chats started from now on get them, and a plugin's switches "
                             "and sandboxes show in the Sandbox tab the next time Settings opens.");
    intro->setObjectName("subtle");
    intro->setWordWrap(true);
    m_list = new QListWidget;
    m_list->setObjectName("pluginList");
    m_list->setMinimumHeight(90);
    m_list->setMaximumHeight(200);              // the details below get the room
    m_details = new QLabel;
    m_details->setObjectName("pluginDetails");
    m_details->setWordWrap(true);
    m_details->setTextFormat(Qt::RichText);
    m_details->setOpenExternalLinks(true);
    m_details->setTextInteractionFlags(Qt::TextBrowserInteraction);
    m_details->setAlignment(Qt::AlignTop | Qt::AlignLeft);

    auto *browse = new QPushButton("Browse plugins…");
    browse->setObjectName("browsePlugins");
    browse->setToolTip("The plugins QwO's plugin index (and any others you add) lists, to install or update");
    connect(browse, &QPushButton::clicked, this, [this] {
        PluginBrowser browser(this, this);
        browser.exec();
        refresh();
    });
    auto *fromArchive = new QPushButton("Install from archive…");
    fromArchive->setObjectName("installArchive");
    fromArchive->setToolTip("A plugin's release archive (.zip, .tar.gz or .tar.xz), for example from its GitHub "
                            "releases page");
    auto *fromFolder = new QPushButton("Install for development…");
    fromFolder->setObjectName("installFolder");
    fromFolder->setToolTip("A plugin you are writing: used from its folder, not pinned. Its install page "
                           "shows what it asks for, and installing allows that. When it asks for more later, "
                           "it is off until you allow that too.");
    m_allow = new QPushButton("Allow what it asks for…");
    m_allow->setObjectName("allowPlugin");
    m_allow->setToolTip("Shows its install page again, with what it asks for now");
    connect(m_allow, &QPushButton::clicked, this, [this] {
        plugins::Plugin p;
        if (plugins::find(selectedId(), &p) && p.origin == QLatin1String("development"))
            offer(plugins::stageFolder(p.dir));
    });
    m_goBack = new QPushButton("Go back a version");
    m_goBack->setObjectName("goBackPlugin");
    m_remove = new QPushButton("Remove");
    m_remove->setObjectName("removePlugin");
    m_showLog = new QPushButton("Show log");
    m_showLog->setObjectName("pluginLog");
    m_showLog->setToolTip("What its program printed (its stderr) and what the app did with it");
    connect(m_showLog, &QPushButton::clicked, this, [this] {
        QDesktopServices::openUrl(QUrl::fromLocalFile(PluginHost::instance().logPath(selectedId())));
    });
    m_program = new QLabel;
    m_program->setObjectName("pluginProgram");
    m_program->setTextFormat(Qt::PlainText);          // it says what the program said (event names …)
    m_program->setWordWrap(true);
    m_settings = new QWidget;
    m_settings->setObjectName("pluginSettings");
    new QVBoxLayout(m_settings);
    m_settings->layout()->setContentsMargins(0, 0, 0, 0);
    connect(&PluginHost::instance(), &PluginHost::statusChanged, this, [this](const QString &id) {
        if (id == selectedId())
            showDetails();
    });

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
        changed();
    });
    connect(m_goBack, &QPushButton::clicked, this, [this] {
        QString why;
        if (!plugins::goBack(selectedId(), &why))
            QMessageBox::warning(this, "Go back a version", why);
        changed();
    });
    connect(m_list, &QListWidget::currentRowChanged, this, [this] { showDetails(); });
    connect(m_list, &QListWidget::itemChanged, this, [this](QListWidgetItem *item) {
        const QString id = item->data(Qt::UserRole).toString();
        const bool on = item->checkState() == Qt::Checked;
        QString why;
        if (!plugins::setOn(id, on, &why))
            QMessageBox::warning(this, "Plugins", why);
        changed();
    });

    // Two rows: getting plugins, then what to do with the one selected (one row cut their text off).
    auto *getting = new QHBoxLayout;
    getting->addWidget(browse);
    getting->addWidget(fromArchive);
    getting->addWidget(fromFolder);
    getting->addStretch(1);
    auto *selected = new QHBoxLayout;
    selected->addWidget(m_allow);
    selected->addWidget(m_showLog);
    selected->addWidget(m_goBack);
    selected->addWidget(m_remove);
    selected->addStretch(1);

    // The selected plugin's details, program and settings scroll together: a plugin can say a lot.
    auto *page = new QWidget;
    page->setObjectName("pluginPage");
    auto *pv = new QVBoxLayout(page);
    pv->setContentsMargins(0, 0, 6, 0);
    pv->addWidget(m_program);
    pv->addWidget(m_details);
    pv->addWidget(m_settings);
    pv->addStretch(1);
    auto *scroll = new QScrollArea;
    scroll->setObjectName("pluginScroll");
    scroll->setWidget(page);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

    auto *v = new QVBoxLayout(this);
    v->setContentsMargins(0, 0, 0, 0);
    v->addWidget(intro);
    v->addWidget(m_list);
    v->addLayout(getting);
    v->addLayout(selected);
    v->addWidget(scroll, 1);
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
        if (const QJsonObject up = pluginindex::knownUpdates().value(p.m.id).toObject();
            !up.isEmpty() && plugins::compareVersions(up["version"].toString(), p.m.version) > 0)
            text += QStringLiteral("\n⬆ %1 is out: Browse plugins… updates it").arg(up["version"].toString());
        auto *item = new QListWidgetItem(text, m_list);
        item->setData(Qt::UserRole, p.m.id);
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        item->setCheckState(p.on && p.problem.isEmpty() ? Qt::Checked : Qt::Unchecked);
        item->setToolTip(plainTip(p.m.description));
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
    m_goBack->setText(found && p.origin == QLatin1String("development") && plugins::hasPrevious(id)
                          ? QStringLiteral("Back to the installed copy")
                          : QStringLiteral("Go back a version"));
    m_showLog->setVisible(found && QFileInfo::exists(PluginHost::instance().logPath(id)));
    m_allow->setVisible(found && p.origin == QLatin1String("development") && !p.problem.isEmpty());
    m_program->setVisible(found && p.m.hasProgram());
    if (found && p.m.hasProgram())
        m_program->setText(QStringLiteral("Its program: %1").arg(PluginHost::instance().status(id)));
    showSettings(p);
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

void PluginsPanel::changed() {
    PluginHost::instance().sync();
    refresh();
}

// The plugin's own settings (its "settings" contribution): a form, saved to its storage, and
// given to its program at once (settings/changed).
void PluginsPanel::showSettings(const plugins::Plugin &p) {
    while (QLayoutItem *item = m_settings->layout()->takeAt(0)) {
        if (QWidget *w = item->widget())
            w->deleteLater();
        delete item;
    }
    const QList<plugins::Contribution> forms = p.m.of("settings");
    m_settings->setVisible(!forms.isEmpty());
    if (forms.isEmpty())
        return;
    auto *box = new QWidget;
    auto *form = new QFormLayout(box);
    form->setContentsMargins(0, 6, 0, 0);
    form->addRow(new QLabel(QStringLiteral("<b>Its settings</b>")));
    const QJsonObject values = plugins::settingsOf(p);
    QList<std::pair<QString, QWidget *>> fields;
    for (const QJsonValue &f : forms.first().json.value("fields").toArray()) {
        const QString type = f["type"].toString(), id = f["id"].toString();
        const QJsonValue value = values.value(id);
        QWidget *input = nullptr;
        if (type == QLatin1String("checkbox")) {
            auto *c = new QCheckBox;
            c->setChecked(value.toBool());
            input = c;
        } else if (type == QLatin1String("number")) {
            auto *n = new QDoubleSpinBox;
            n->setDecimals(f["decimals"].toInt(0));
            n->setRange(f.toObject().contains("min") ? f["min"].toDouble() : -1e12,
                        f.toObject().contains("max") ? f["max"].toDouble() : 1e12);
            n->setValue(value.toDouble());
            input = n;
        } else if (type == QLatin1String("choice")) {
            auto *c = new QComboBox;
            for (const QJsonValue &ch : f["choices"].toArray())
                c->addItem(ch.toString());
            c->setCurrentText(value.toString());
            input = c;
        } else {
            auto *e = new QLineEdit(value.toString());
            if (type == QLatin1String("secret"))
                e->setEchoMode(QLineEdit::Password);
            input = e;
        }
        input->setObjectName(QStringLiteral("setting-") + id);
        auto *label = new QLabel(f["label"].toString().left(80) + ':');
        label->setTextFormat(Qt::PlainText);
        form->addRow(label, input);
        fields.append({id, input});
    }
    auto *save = new QPushButton("Save its settings");
    save->setObjectName("savePluginSettings");
    const QString pluginId = p.m.id;
    connect(save, &QPushButton::clicked, this, [this, fields, pluginId] {
        QJsonObject out;
        for (const auto &[id, input] : fields) {
            if (auto *c = qobject_cast<QCheckBox *>(input))
                out[id] = c->isChecked();
            else if (auto *n = qobject_cast<QDoubleSpinBox *>(input))
                out[id] = n->value();
            else if (auto *b = qobject_cast<QComboBox *>(input))
                out[id] = b->currentText();
            else if (auto *e = qobject_cast<QLineEdit *>(input))
                out[id] = e->text();
        }
        QString why;
        if (!plugins::saveSettings(pluginId, out, &why)) {
            QMessageBox::warning(this, "Plugin settings", why);
            return;
        }
        plugins::Plugin now;
        if (plugins::find(pluginId, &now))
            PluginHost::instance().notify(pluginId, "settings/changed", QJsonObject{{"settings", plugins::settingsOf(now)}});
    });
    form->addRow(QString(), save);
    m_settings->layout()->addWidget(box);
}

bool PluginsPanel::offer(const plugins::Candidate &c, const QString &from) {
    plugins::Plugin installed;
    const bool update = c.error.isEmpty() && plugins::find(c.m.id, &installed);
    QString clash = c.error.isEmpty() ? contrib::clash(c.m) : QString();
    if (update && installed.origin == QLatin1String("app"))
        clash = QStringLiteral("a plugin with this id comes with the app");
    const bool fromDevelopment = update && installed.origin == QLatin1String("development");
    const bool switching = update && installed.origin != QLatin1String("app") && c.origin != installed.origin;
    const bool again = fromDevelopment && !switching;
    const bool allowing = again && !plugins::changes(installed, c.m).newPermissions.isEmpty();
    const QString title = switching                  ? QStringLiteral("Switch plugin")
                          : again                    ? QStringLiteral("Install plugin again")
                          : update                   ? QStringLiteral("Update plugin")
                                                     : QStringLiteral("Install plugin");
    // A window of its own, not a message box: the page can be long, so it scrolls and can be resized.
    QDialog page(this);
    page.setObjectName("pluginInstallPage");
    page.setWindowTitle(title);
    page.setSizeGripEnabled(true);
    auto *text = new QTextBrowser;
    text->setObjectName("pluginInstallText");
    text->setOpenExternalLinks(true);
    text->document()->setIndentWidth(18);
    text->document()->setDocumentMargin(10);
    text->setHtml(installPage(c, update ? &installed : nullptr, clash, from));
    auto *buttons = new QDialogButtonBox;
    QPushButton *yes = nullptr;
    if (c.error.isEmpty() && clash.isEmpty()) {
        yes = buttons->addButton(switching  ? "Switch"
                                 : allowing ? "Allow"
                                 : again    ? "Install again"
                                 : update   ? "Update"
                                            : "Install",
                                 QDialogButtonBox::AcceptRole);
        yes->setDefault(true);
        buttons->addButton(QDialogButtonBox::Cancel);
    } else {
        buttons->addButton(QDialogButtonBox::Close);
    }
    connect(buttons, &QDialogButtonBox::accepted, &page, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &page, &QDialog::reject);
    auto *layout = new QVBoxLayout(&page);
    layout->addWidget(text, 1);
    layout->addWidget(buttons);
    page.setMinimumSize(380, 260);
    const QRect room = screen() ? screen()->availableGeometry() : QRect(0, 0, 1200, 900);
    page.resize(qMin(600, room.width() - 80), qMin(640, room.height() * 4 / 5));
    const bool accepted = page.exec() == QDialog::Accepted;
    bool done = false;
    if (yes && accepted) {
        QString why;
        done = plugins::install(c, &why);
        if (!done)
            QMessageBox::warning(this, "Install plugin", why);
    }
    if (!done)
        plugins::discard(c);
    changed();
    for (int i = 0; done && i < m_list->count(); ++i)
        if (m_list->item(i)->data(Qt::UserRole).toString() == c.m.id)
            m_list->setCurrentRow(i);
    return done;
}
