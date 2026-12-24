#pragma once
#include <QWidget>
#include "Plugins.h"

class QLabel;
class QListWidget;
class QPushButton;

// Settings → Plugins: the plugins there are (those that come with the app, those installed,
// those in development), each on or off, what each contributes and asks for, and installing,
// updating, going back a version and removing. Each change is made at once (it is files in the
// data folder, not a setting): OK and Cancel don't undo it.
class PluginsPanel : public QWidget {
public:
    explicit PluginsPanel(QWidget *parent = nullptr);

    // The install page: everything about a plugin you are about to install or update, in words.
    static QString installPage(const plugins::Candidate &c, const plugins::Plugin *installed, const QString &clash,
                               const QString &from = QString());

    // Show a candidate's install page and, if you say yes, install it. True if it was installed.
    // `from`: where it came from, said on the page (an index).
    bool offer(const plugins::Candidate &c, const QString &from = QString());

    void refresh();

private:
    void showDetails();
    QString selectedId() const;

    QListWidget *m_list    = nullptr;
    QLabel      *m_details = nullptr;
    QPushButton *m_remove  = nullptr;
    QPushButton *m_goBack  = nullptr;
    QPushButton *m_showLog = nullptr;     // its program's log
    QPushButton *m_allow   = nullptr;     // a development plugin that asks for more: its install page again
    QLabel      *m_program = nullptr;     // its program: running, starting, why it stopped
    QWidget     *m_settings = nullptr;    // its settings form, if it has one
    void showSettings(const plugins::Plugin &p);
    void changed();                       // after a change: start or stop programs, redraw
};
