#pragma once
#include <QDialog>
#include "Settings.h"

class QButtonGroup;
class QCheckBox;
class QComboBox;
class QSpinBox;
class QTabWidget;
class ProvidersPanel;
class QLabel;
class QLineEdit;
class QPlainTextEdit;

// Edit the app's settings (Settings.h): the look (theme and light/dark), the
// model server and how to start it, and where Python, the claude CLI and
// generated scripts are. A theme is shown as soon as it is picked; Cancel puts
// the saved one back.
//
// Choosing a provider fills in its address, start command and an example
// model; all three can then be changed. Nothing is saved by the dialog itself:
// the caller saves settings() if the dialog was accepted.
class SettingsDialog : public QDialog {
public:
    explicit SettingsDialog(const AppSettings &current, QWidget *parent = nullptr);

    AppSettings settings() const { return m_result; }
    bool setupRequested() const { return m_runSetup; }   // "Set up again…" closed it

private:
    void accept() override;
    void reject() override;
    void showEvent(QShowEvent *e) override;
    void preview();                          // show the theme and appearance picked so far
    QString pickedTheme() const;

    QTabWidget     *m_tabs     = nullptr;
    QButtonGroup   *m_themes   = nullptr;
    QComboBox      *m_appearance = nullptr;
    QSpinBox       *m_recentHours = nullptr;   // recent chats on the folded sidebar
    QComboBox      *m_sandbox     = nullptr;   // the code runner's sandbox
    QCheckBox      *m_intel       = nullptr;   // emulation, each off until turned on (Settings.h sandboxExtras)
    QCheckBox      *m_cpus        = nullptr;
    QCheckBox      *m_windows     = nullptr;
    ProvidersPanel *m_providers = nullptr;
    bool            m_runSetup  = false;
    QLineEdit      *m_python   = nullptr;
    QLineEdit      *m_claude   = nullptr;
    QLineEdit      *m_scripts  = nullptr;
    AppSettings     m_result;
};
