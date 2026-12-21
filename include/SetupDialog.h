#pragma once
#include <QDialog>
#include <QHash>

#include "Settings.h"

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QNetworkAccessManager;
class QProgressBar;
class QPushButton;
class QRadioButton;
class QStackedWidget;
class RuntimeInstaller;

// The window shown the first time the app starts (and from Settings >
// Providers > Set up again…): which providers to use, with their keys checked
// on the spot, and the Python the app runs its agent with (downloaded now, or
// one of your own). Nothing is saved by the dialog: the caller saves result().
class SetupDialog : public QDialog {
    Q_OBJECT
public:
    explicit SetupDialog(const AppSettings &current, QWidget *parent = nullptr);

    AppSettings result() const { return m_result; }

    // One of the providers the setup offers (also used by the tests).
    struct Choice {
        QString      preset;      // "claude-code", or a ProviderPreset id
        QCheckBox   *use = nullptr;
        QComboBox   *server = nullptr;    // the local server kind (the "local" choice only)
        QLineEdit   *address = nullptr;   // "other" only
        QLineEdit   *key = nullptr;       // cloud services and "other"
        QPushButton *check = nullptr;
        QLabel      *status = nullptr;
        QStringList  models;              // picked after a successful check
        bool         checked = false;     // the last check succeeded with what is entered now
    };

private:
    void go(int page);
    void next();
    ProviderConfig providerFrom(const Choice &c) const;
    void checkChoice(const QString &preset);
    void finish();
    void updatePython();
    void startDownload();
    QWidget *providerRow(Choice &c, const QString &title, const QString &about);

    AppSettings m_result;
    QStackedWidget *m_pages = nullptr;
    QPushButton *m_back = nullptr, *m_next = nullptr, *m_skip = nullptr;
    QLabel *m_step = nullptr;

    QHash<QString, Choice> m_choices;     // key: Choice::preset

    // Python
    QRadioButton *m_download  = nullptr;
    QRadioButton *m_ownPython = nullptr;
    QLineEdit    *m_python    = nullptr;
    QLabel       *m_pythonStatus = nullptr;
    QProgressBar *m_progress  = nullptr;
    RuntimeInstaller *m_installer = nullptr;
    bool m_pythonReady = false;

    QLabel *m_summary = nullptr;
    QNetworkAccessManager *m_net = nullptr;
};
