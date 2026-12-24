#pragma once
#include <QFrame>

class QLabel;
class QPushButton;
class QToolButton;

// The line at the top of the window about updating QwO (AppUpdate.h): that a newer version is
// out, how its download is going, that it's ready, or why it couldn't be done. Hidden otherwise.
class UpdateBar : public QFrame {
    Q_OBJECT
public:
    explicit UpdateBar(QWidget *parent = nullptr);
    void say(const QString &text);          // a one-off note ("QwO was updated to 0.2.1.")

private:
    void refresh();
    void showNotes();

    QLabel      *m_text = nullptr;
    QPushButton *m_notes = nullptr;          // What's new
    QPushButton *m_main = nullptr;           // Update / Restart now / Try again
    QPushButton *m_cancel = nullptr;
    QPushButton *m_page = nullptr;           // the releases page, when it can't update itself
    QToolButton *m_close = nullptr;          // Later
    bool m_dismissed = false;                // Later, for what it says now
    QString m_note;
};
