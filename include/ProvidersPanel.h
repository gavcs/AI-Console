#pragma once
#include <QList>
#include <QWidget>
#include <functional>

#include "Settings.h"

class QFormLayout;
class QLabel;
class QLineEdit;
class QListWidget;
class QNetworkAccessManager;
class QPlainTextEdit;
class QPushButton;

// Ask an API provider which models it has (GET <address>/models, with its
// key). `done` gets the ids, or an error in plain words. Runs `done` on
// `context`'s thread; nothing happens if `context` is gone by then.
void fetchModels(QNetworkAccessManager *net, const ProviderConfig &provider, QObject *context,
                 std::function<void(const QStringList &ids, const QString &error)> done);

// Let the user tick which of `ids` to offer (those in `chosen` start ticked).
// Returns the ticked ones, in `ids` order; `*ok` is false if cancelled.
QStringList pickModels(QWidget *parent, const QString &title, const QStringList &ids, const QStringList &chosen,
                       bool *ok);

// The providers in Settings: a list on the left, the selected one's fields on
// the right, and buttons to add one (Claude Code, or from a preset) or remove
// one. Edits stay here until providers() is read (the dialog saves on OK).
class ProvidersPanel : public QWidget {
    Q_OBJECT
public:
    explicit ProvidersPanel(const QList<ProviderConfig> &providers, QWidget *parent = nullptr);

    QList<ProviderConfig> providers() const { return m_providers; }
    bool validate(QString *why) const;    // every provider usable as entered

    void addClaudeCode();
    void addCodex();
    void addFromPreset(const QString &presetId);
    void select(const QString &id);

signals:
    void setupRequested();                // "Set up again…"

private:
    void showSelected();                  // fill the fields from the selected provider
    void store();                         // the fields back into it
    void refreshList();
    void getModels();

    QList<ProviderConfig> m_providers;
    int                   m_current = -1;
    bool                  m_loading = false;

    QListWidget    *m_list     = nullptr;
    QPushButton    *m_remove   = nullptr;
    QWidget        *m_editor   = nullptr;
    QFormLayout    *m_form     = nullptr;
    QLabel         *m_about    = nullptr;   // what this provider is (the preset's note, or Claude Code's)
    QLineEdit      *m_name     = nullptr;
    QLineEdit      *m_baseUrl  = nullptr;
    QLineEdit      *m_apiKey   = nullptr;
    QLabel         *m_keyLink  = nullptr;
    QLineEdit      *m_start    = nullptr;
    QLineEdit      *m_stop     = nullptr;
    QPlainTextEdit *m_models   = nullptr;
    QPushButton    *m_getModels = nullptr;
    QLabel         *m_modelsNote = nullptr;
    QNetworkAccessManager *m_net = nullptr;
    QList<int> m_apiRows;      // form rows for an API provider only
    QList<int> m_serverRows;   // ...and only for one that is not a cloud service (start/stop)
};
