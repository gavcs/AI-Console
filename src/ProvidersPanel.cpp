#include "ProvidersPanel.h"

#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QUrl>
#include <QVBoxLayout>

#include "Commands.h"

namespace {
QLabel *hint(const QString &text) {
    auto *l = new QLabel(text);
    l->setObjectName("subtle");
    l->setWordWrap(true);
    l->setOpenExternalLinks(true);
    return l;
}
} // namespace

void fetchModels(QNetworkAccessManager *net, const ProviderConfig &provider, QObject *context,
                 std::function<void(const QStringList &, const QString &)> done) {
    QNetworkRequest req{QUrl(commands::serverBaseUrl(provider) + QStringLiteral("/models"))};
    req.setTransferTimeout(15000);
    if (!provider.apiKey.isEmpty())
        req.setRawHeader("Authorization", "Bearer " + provider.apiKey.toUtf8());
    QNetworkReply *reply = net->get(req);
    QPointer<QObject> alive(context);
    QObject::connect(reply, &QNetworkReply::finished, context, [reply, done, alive] {
        reply->deleteLater();
        if (!alive)
            return;
        const int http = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (reply->error() != QNetworkReply::NoError) {
            done({}, http == 401 || http == 403 ? QStringLiteral("The API key was not accepted.")
                     : http                      ? QStringLiteral("It answered with HTTP %1.").arg(http)
                                                 : reply->errorString());
            return;
        }
        QStringList ids;
        for (const QJsonValue &v : QJsonDocument::fromJson(reply->readAll()).object()["data"].toArray())
            if (!v.toObject()["id"].toString().isEmpty())
                ids << v.toObject()["id"].toString();
        ids.sort();
        done(ids, ids.isEmpty() ? QStringLiteral("It answered, but listed no models.") : QString());
    });
}

QStringList pickModels(QWidget *parent, const QString &title, const QStringList &ids, const QStringList &chosen,
                       bool *ok) {
    QDialog dlg(parent);
    dlg.setWindowTitle(title);
    dlg.resize(460, 520);
    auto *filter = new QLineEdit;
    filter->setPlaceholderText("Filter");
    filter->setClearButtonEnabled(true);
    auto *list = new QListWidget;
    list->setObjectName("modelChoices");
    for (const QString &id : ids) {
        auto *item = new QListWidgetItem(id, list);
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        item->setCheckState(chosen.contains(id) ? Qt::Checked : Qt::Unchecked);
    }
    QObject::connect(filter, &QLineEdit::textChanged, list, [list](const QString &text) {
        for (int i = 0; i < list->count(); ++i)
            list->item(i)->setHidden(!list->item(i)->text().contains(text, Qt::CaseInsensitive));
    });
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    auto *layout = new QVBoxLayout(&dlg);
    layout->addWidget(hint("Tick the models to offer for this provider. Others can still be typed in."));
    layout->addWidget(filter);
    layout->addWidget(list, 1);
    layout->addWidget(buttons);
    *ok = dlg.exec() == QDialog::Accepted;
    QStringList picked;
    for (int i = 0; i < list->count(); ++i)
        if (list->item(i)->checkState() == Qt::Checked)
            picked << list->item(i)->text();
    return picked;
}

ProvidersPanel::ProvidersPanel(const QList<ProviderConfig> &providers, QWidget *parent)
    : QWidget(parent), m_providers(providers), m_net(new QNetworkAccessManager(this)) {
    // ---- the list -------------------------------------------------------------
    m_list = new QListWidget;
    m_list->setObjectName("providerList");
    m_list->setFixedWidth(190);
    connect(m_list, &QListWidget::currentRowChanged, this, [this](int row) {
        store();
        m_current = row;
        showSelected();
    });

    auto *add = new QPushButton("Add…");
    add->setObjectName("addProvider");
    auto *menu = new QMenu(add);
    connect(menu, &QMenu::aboutToShow, this, [this, menu] {
        menu->clear();
        const bool haveClaude = std::any_of(m_providers.cbegin(), m_providers.cend(),
                                            [](const ProviderConfig &p) { return p.isClaudeCode(); });
        QAction *claude = menu->addAction("Claude Code", this, &ProvidersPanel::addClaudeCode);
        claude->setEnabled(!haveClaude);
        const bool haveCodex = std::any_of(m_providers.cbegin(), m_providers.cend(),
                                           [](const ProviderConfig &p) { return p.isCodex(); });
        QAction *codexAction = menu->addAction("OpenAI Codex (your ChatGPT login)", this, &ProvidersPanel::addCodex);
        codexAction->setEnabled(!haveCodex);
        menu->addSeparator();
        for (const ProviderPreset &pre : settings::presets())
            menu->addAction(pre.name, this, [this, id = pre.id] { addFromPreset(id); });
    });
    add->setMenu(menu);
    m_remove = new QPushButton("Remove");
    connect(m_remove, &QPushButton::clicked, this, [this] {
        if (m_current < 0)
            return;
        m_providers.removeAt(m_current);
        m_current = -1;
        refreshList();
        m_list->setCurrentRow(qMin(m_list->count() - 1, 0));
    });
    auto *again = new QPushButton("Set up again…");
    again->setToolTip("Open the setup window from the first start");
    connect(again, &QPushButton::clicked, this, &ProvidersPanel::setupRequested);

    auto *listButtons = new QHBoxLayout;
    listButtons->addWidget(add);
    listButtons->addWidget(m_remove);
    auto *left = new QVBoxLayout;
    left->addWidget(m_list, 1);
    left->addLayout(listButtons);
    left->addWidget(again);

    // ---- the selected provider ---------------------------------------------------
    m_about   = hint(QString());
    m_name    = new QLineEdit;
    m_baseUrl = new QLineEdit;
    m_baseUrl->setPlaceholderText("http://127.0.0.1:8000/v1");
    m_apiKey  = new QLineEdit;
    m_apiKey->setEchoMode(QLineEdit::PasswordEchoOnEdit);
    m_apiKey->setPlaceholderText("none");
    m_keyLink = hint(QString());
    m_start   = new QLineEdit;
    m_start->setPlaceholderText("nothing: the server is started somewhere else");
    m_stop    = new QLineEdit;
    m_stop->setPlaceholderText("nothing: stopping the start command stops the server");
    m_models  = new QPlainTextEdit;
    m_models->setPlaceholderText("one model id per line");
    m_models->setFixedHeight(90);
    m_models->setTabChangesFocus(true);
    m_getModels = new QPushButton("Get models…");
    m_getModels->setToolTip("Ask the provider which models it has, and pick the ones to offer");
    connect(m_getModels, &QPushButton::clicked, this, &ProvidersPanel::getModels);
    m_modelsNote = hint(QString());
    auto *modelsRow = new QVBoxLayout;
    modelsRow->addWidget(m_models);
    auto *modelsButtons = new QHBoxLayout;
    modelsButtons->addWidget(m_getModels);
    modelsButtons->addWidget(m_modelsNote, 1);
    modelsRow->addLayout(modelsButtons);

    m_editor = new QWidget;
    m_form = new QFormLayout(m_editor);
    m_form->setContentsMargins(8, 0, 0, 0);
    m_form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    m_form->addRow(QString(), m_about);
    m_form->addRow("Name:", m_name);
    m_apiRows << m_form->rowCount();
    m_form->addRow("Address:", m_baseUrl);
    m_apiRows << m_form->rowCount();
    m_form->addRow("API key:", m_apiKey);
    m_apiRows << m_form->rowCount();
    m_form->addRow(QString(), m_keyLink);
    m_serverRows << m_form->rowCount();
    m_form->addRow("Start command:", m_start);
    m_serverRows << m_form->rowCount();
    m_form->addRow(QString(), hint("What “Start server” runs. {model} becomes the model chosen on the start page; "
                                   "{port} and {host} come from the address. Empty: the server is started elsewhere, "
                                   "and the app only checks that it answers."));
    m_serverRows << m_form->rowCount();
    m_form->addRow("Stop command:", m_stop);
    m_apiRows << m_form->rowCount();
    m_form->addRow("Models:", modelsRow);

    for (QLineEdit *e : {m_name, m_baseUrl, m_apiKey, m_start, m_stop})
        connect(e, &QLineEdit::textEdited, this, [this] { store(); });
    connect(m_name, &QLineEdit::textEdited, this, [this](const QString &text) {
        if (QListWidgetItem *item = m_list->currentItem())
            item->setText(text.trimmed().isEmpty() ? QStringLiteral("(no name)") : text.trimmed());
    });
    connect(m_models, &QPlainTextEdit::textChanged, this, [this] { store(); });

    auto *layout = new QHBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addLayout(left);
    layout->addWidget(m_editor, 1);

    refreshList();
    m_list->setCurrentRow(m_list->count() ? 0 : -1);
    if (m_list->count() == 0)
        showSelected();
}

void ProvidersPanel::refreshList() {
    const QSignalBlocker block(m_list);
    m_list->clear();
    for (const ProviderConfig &p : m_providers)
        m_list->addItem(p.name.isEmpty() ? QStringLiteral("(no name)") : p.name);
    if (m_current >= 0 && m_current < m_list->count())
        m_list->setCurrentRow(m_current);
}

void ProvidersPanel::select(const QString &id) {
    for (int i = 0; i < m_providers.size(); ++i)
        if (m_providers[i].id == id)
            m_list->setCurrentRow(i);
}

void ProvidersPanel::addClaudeCode() {
    store();
    m_providers.prepend(settings::claudeCodeProvider());
    m_current = -1;
    refreshList();
    m_list->setCurrentRow(0);
}

void ProvidersPanel::addCodex() {
    store();
    m_providers.append(settings::codexProvider());
    m_current = -1;
    refreshList();
    m_list->setCurrentRow(int(m_providers.size()) - 1);
}

void ProvidersPanel::addFromPreset(const QString &presetId) {
    store();
    const QString id = settings::freeId(settings::preset(presetId).cloud() || presetId == QLatin1String("other")
                                            ? presetId : QStringLiteral("local"),
                                        m_providers);
    ProviderConfig p = settings::fromPreset(presetId, id);
    QStringList names;
    for (const ProviderConfig &q : m_providers)
        names << q.name;
    for (int n = 2; names.contains(p.name); ++n)
        p.name = settings::fromPreset(presetId, id).name + QStringLiteral(" %1").arg(n);
    m_providers.append(p);
    m_current = -1;
    refreshList();
    m_list->setCurrentRow(int(m_providers.size()) - 1);
}

void ProvidersPanel::showSelected() {
    m_loading = true;
    const bool any = m_current >= 0 && m_current < m_providers.size();
    m_editor->setEnabled(any);
    m_remove->setEnabled(any);
    const ProviderConfig p = any ? m_providers[m_current] : ProviderConfig{};
    const bool claude = any && p.isCli();       // Claude Code or Codex: nothing to fill in but a name
    const ProviderPreset &pre = settings::preset(p.preset);
    m_name->setText(p.name);
    m_baseUrl->setText(p.baseUrl);
    m_apiKey->setText(p.apiKey);
    m_start->setText(p.startCommand);
    m_start->setCursorPosition(0);
    m_stop->setText(p.stopCommand);
    m_models->setPlainText(p.models.join('\n'));
    m_about->setText(!any          ? QStringLiteral("No providers. Add one: Claude Code, OpenAI Codex, or an API.")
                     : p.isCodex() ? QStringLiteral("The codex command (npm install -g @openai/codex), with your ChatGPT "
                                                    "login (codex login; no API key). Its models are the ones Codex "
                                                    "lists for your account. It runs with the chat's MCP servers only, "
                                                    "in a read-only sandbox.")
                     : claude      ? QStringLiteral("The claude command, with your Claude Code login (no API key). Its "
                                                    "models are listed by name on the start page; where the command is "
                                                    "can be set under Programs and folders.")
                                   : pre.note);
    m_keyLink->setText(pre.cloud() ? QStringLiteral("Get a key at <a href='%1'>%2</a>. It is kept in settings.json, "
                                                    "readable by you only.")
                                         .arg(pre.keyUrl, QUrl(pre.keyUrl).host())
                                   : QStringLiteral("Only for a server that asks for one. It is kept in settings.json, "
                                                    "readable by you only."));
    m_modelsNote->clear();
    // Claude Code has nothing to fill in but its name; a cloud service is never started from here.
    for (int row : m_apiRows)
        m_form->setRowVisible(row, any && !claude);
    for (int row : m_serverRows)
        m_form->setRowVisible(row, any && !claude && !pre.cloud());
    m_loading = false;
}

void ProvidersPanel::store() {
    if (m_loading || m_current < 0 || m_current >= m_providers.size())
        return;
    ProviderConfig &p = m_providers[m_current];
    p.name = m_name->text().trimmed();
    if (p.isCli())
        return;
    p.baseUrl      = m_baseUrl->text().trimmed();
    p.apiKey       = m_apiKey->text().trimmed();
    p.startCommand = m_start->text().trimmed();
    p.stopCommand  = m_stop->text().trimmed();
    p.models.clear();
    for (const QString &line : m_models->toPlainText().split('\n', Qt::SkipEmptyParts))
        if (!line.trimmed().isEmpty() && !p.models.contains(line.trimmed()))
            p.models << line.trimmed();
}

void ProvidersPanel::getModels() {
    store();
    if (m_current < 0)
        return;
    const ProviderConfig p = m_providers[m_current];
    const int index = m_current;
    m_getModels->setEnabled(false);
    m_modelsNote->setText("Asking…");
    fetchModels(m_net, p, this, [this, index, p](const QStringList &ids, const QString &error) {
        m_getModels->setEnabled(true);
        if (!error.isEmpty()) {
            m_modelsNote->setText(error);
            return;
        }
        m_modelsNote->setText(QStringLiteral("%1 models available.").arg(ids.size()));
        bool ok = false;
        const QStringList picked = pickModels(this, QStringLiteral("Models of %1").arg(p.name), ids, p.models, &ok);
        if (!ok || index != m_current)
            return;
        QStringList keep = picked;
        for (const QString &typed : m_providers[index].models)   // typed ids the provider does not list stay
            if (!ids.contains(typed) && !keep.contains(typed))
                keep << typed;
        m_models->setPlainText(keep.join('\n'));
    });
}

bool ProvidersPanel::validate(QString *why) const {
    if (m_providers.isEmpty()) {
        *why = "Add at least one provider: Claude Code, or an API.";
        return false;
    }
    for (const ProviderConfig &p : m_providers) {
        if (p.name.isEmpty()) {
            *why = "Every provider needs a name.";
            return false;
        }
        if (p.isCli())
            continue;
        const QUrl url(p.baseUrl);
        if (!url.isValid() || url.host().isEmpty() || (url.scheme() != "http" && url.scheme() != "https")) {
            *why = QStringLiteral("The address of %1 should look like http://127.0.0.1:8000/v1 or "
                                  "https://api.example.com/v1.").arg(p.name);
            return false;
        }
    }
    return true;
}
