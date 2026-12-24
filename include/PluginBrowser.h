#pragma once
#include <QDialog>
#include "PluginIndex.h"

class QCheckBox;
class QLabel;
class QListWidget;
class QPushButton;
class PluginsPanel;

// Settings → Plugins → Browse plugins…: what the plugin indexes list (PluginIndex.h), whether each
// is installed or has a newer version, its details, and Install / Update: the download's SHA-256
// is checked against the index, then it has the install page every plugin has. Also which indexes
// to look in, and whether to check once a day for newer versions of installed plugins.
class PluginBrowser : public QDialog {
public:
    explicit PluginBrowser(PluginsPanel *panel, QWidget *parent = nullptr);

    void reload();                              // fetch the indexes again
    // Download and offer an entry's best version (for tests: no button needed).
    void install(const pluginindex::Entry &e);
    const QList<pluginindex::Entry> &entries() const { return m_entries; }

private:
    void draw();
    void showDetails();
    void editIndexes();

    PluginsPanel *m_panel;
    QList<pluginindex::Entry> m_entries;
    QStringList m_errors;
    QListWidget *m_list = nullptr;
    QLabel *m_details = nullptr;
    QLabel *m_state = nullptr;
    QPushButton *m_install = nullptr;
    QCheckBox *m_daily = nullptr;
    bool m_busy = false;
};
